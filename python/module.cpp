// Python bindings for puke (module name: puke).
//
//   import puke, numpy as np
//   g = puke.Graph()
//   read = g.create("Read", file="plate.####.exr", first=1001, last=1100)
//   grade = g.create("Grade", gain=(1.2, 1.1, 1.0, 1.0))
//   g.connect(read, grade)
//   engine = puke.Engine()
//   img = engine.render(grade, frame=1001)
//   pixels = np.asarray(img)          # shape (height, width, channels), float32
//   g.save("shot.puke")               # puke.Graph.load("shot.puke") reads it back
//
// Notes on the design:
//   - Graphs own their nodes. Python only ever holds a handle (graph + node
//     id) that is checked on every use, so using a node after
//     Graph.remove() raises puke.Error instead of crashing.
//   - Images expose their pixels through the buffer protocol, read-only and
//     without copying; numpy is not needed to build or import the module.
//   - Engine.render() and .info() snapshot the graph (with the GIL held),
//     then release the GIL while rendering: other Python threads keep
//     running and may edit the graph without affecting that render. One
//     Engine renders one thing at a time; a second call waits its turn.
//   - Ctrl+C stops a render, Write.execute() or Node.track() within about
//     a tile's work (or a frame's tracking) and raises KeyboardInterrupt:
//     they run on a thread of their own while the calling thread waits,
//     checking for it (interruptible()).

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/stl/filesystem.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "puke/color/ColorConfig.h"
#include "puke/color/Display.h"
#include "puke/engine/Engine.h"
#include "puke/engine/Snapshot.h"
#include "puke/graph/Graph.h"
#include "puke/nodes/GrainNodes.h"
#include "puke/nodes/ReadNode.h"
#include "puke/nodes/Registry.h"
#include "puke/nodes/PlanarTrackerNode.h"
#include "puke/nodes/TrackerNode.h"
#include "puke/nodes/WriteNode.h"
#include "puke/project/CameraFile.h"
#include "puke/project/Project.h"

namespace py = pybind11;
using namespace py::literals;

namespace {

using puke::Box;
using puke::Color;
using puke::Engine;
using puke::Error;
using puke::Graph;
using puke::Image;
using puke::ImageInfo;
using puke::Node;
using puke::ParamValue;
using puke::Vec2;

// ---------------------------------------------------------------- parameters

bool isNumber(py::handle v) {
    if (py::isinstance<py::bool_>(v)) return false;
    return py::hasattr(v, "__index__") || py::hasattr(v, "__float__");
}

// Python value -> parameter, by explicit rules rather than pybind11's
// variant conversion, so the stored type is always predictable:
//   bool -> bool, int -> int, float -> float, str -> string,
//   a sequence of 2 numbers -> Vec2, of 4 numbers -> Color.
ParamValue toParam(const std::string& key, py::handle v) {
    if (py::isinstance<py::bool_>(v)) return v.cast<bool>();
    if (py::isinstance<py::str>(v)) return v.cast<std::string>();
    // Sequences first: numpy arrays also define __index__.
    if (py::isinstance<py::sequence>(v) && !py::isinstance<py::bytes>(v)) {
        const auto seq = py::reinterpret_borrow<py::sequence>(v);
        const std::size_t n = seq.size();
        bool numbers = true;
        for (std::size_t i = 0; numbers && i < n; ++i) numbers = isNumber(seq[i]);
        if (numbers && n == 2) return Vec2{seq[0].cast<double>(), seq[1].cast<double>()};
        if (numbers && n == 4)
            return Color{seq[0].cast<double>(), seq[1].cast<double>(), seq[2].cast<double>(),
                         seq[3].cast<double>()};
        throw py::type_error("parameter '" + key + "': a sequence must be 2 numbers (Vec2) or 4 (Color), got " +
                             std::to_string(n) + (numbers ? " numbers" : " values, not all numbers"));
    }
    if (py::hasattr(v, "__index__")) {  // int, numpy integers
        const auto i = py::reinterpret_steal<py::int_>(PyNumber_Index(v.ptr()));
        if (!i) throw py::error_already_set();
        const long long n = i.cast<long long>();
        if (n < std::numeric_limits<int>::min() || n > std::numeric_limits<int>::max())
            throw py::value_error("parameter '" + key + "': " + std::to_string(n) +
                                  " doesn't fit in a 32-bit int");
        return static_cast<int>(n);
    }
    if (py::hasattr(v, "__float__")) return v.cast<double>();  // float, numpy floats
    throw py::type_error("parameter '" + key +
                         "' must be a bool, int, float, str, or a sequence of 2 or 4 numbers, not " +
                         std::string(py::str(py::type::of(v).attr("__name__"))));
}

py::object fromParam(const ParamValue& v) {
    return std::visit(
        [](const auto& x) -> py::object {
            using T = std::decay_t<decltype(x)>;
            if constexpr (std::is_same_v<T, Vec2>) return py::make_tuple(x[0], x[1]);
            else if constexpr (std::is_same_v<T, Color>) return py::make_tuple(x[0], x[1], x[2], x[3]);
            else return py::cast(x);
        },
        v);
}

// ---------------------------------------------------------------- node handles

// What Python holds for a node: the owning graph, plus the node's pointer and
// id. get() checks the node is still in the graph, and is still the same node
// (a new node could reuse a removed one's address; ids are never reused).
struct NodeRef {
    std::shared_ptr<Graph> graph;
    Node* node;
    std::uint64_t id;

    Node& get() const {
        for (const auto& n : graph->nodes())
            if (n.get() == node && n->id() == id) return *node;
        throw Error("this node was removed from its graph");
    }
};

NodeRef refTo(const std::shared_ptr<Graph>& g, Node& n) { return {g, &n, n.id()}; }

std::optional<NodeRef> optionalRef(const std::shared_ptr<Graph>& g, Node* n) {
    if (!n) return std::nullopt;
    return refTo(g, *n);
}

// Graph.create() names: "Grade1", "Grade2", ... first one not taken. OFX
// types ("ofx:net.sf.openfx.GammaPlugin") use the identifier's last part.
std::string freeName(const Graph& g, const std::string& type) {
    std::string base = type;
    if (base.rfind("ofx:", 0) == 0) base = base.substr(base.find_last_of(".:") + 1);
    for (int i = 1;; ++i) {
        std::string name = base + std::to_string(i);
        if (!g.find(name)) return name;
    }
}

std::string reprBox(const Box& b) {
    return "Box(" + std::to_string(b.x0) + ", " + std::to_string(b.y0) + ", " + std::to_string(b.x1) +
           ", " + std::to_string(b.y1) + ")";
}

std::string reprChannels(const puke::ChannelList& c) {
    std::string s = "[";
    for (std::size_t i = 0; i < c.size(); ++i) s += (i ? ", '" : "'") + c[i] + "'";
    return s + "]";
}

// A render at `frame` of a node in `graph`, in the graph's project format.
puke::RenderContext context(const Graph& graph, double frame, double scale = 1.0) {
    return graph.settings().context(frame, scale);
}

// Runs work(cancel) on a thread of its own and waits for it, without the
// GIL, checking for Ctrl+C every 50 ms (Python only sees signals on the
// main thread, between bytecodes, so a long call made there would
// otherwise not stop until it's done). On Ctrl+C: sets the flag, waits for
// work to stop (puke::Cancelled, within about a tile's work) and raises
// KeyboardInterrupt. Called with the GIL held.
template <class Work>
auto interruptible(Work work) {
    using Result = decltype(work(static_cast<const std::atomic<bool>*>(nullptr)));
    std::atomic<bool> cancel{false};
    std::optional<Result> result;
    std::exception_ptr error;
    std::mutex mutex;
    std::condition_variable doneChanged;
    bool done = false;
    std::thread worker([&] {
        try {
            result.emplace(work(&cancel));
        } catch (...) {
            error = std::current_exception();
        }
        std::lock_guard lock(mutex);
        done = true;
        doneChanged.notify_one();
    });
    for (;;) {
        {
            py::gil_scoped_release nogil;
            std::unique_lock lock(mutex);
            if (doneChanged.wait_for(lock, std::chrono::milliseconds(50), [&] { return done; })) break;
        }
        if (PyErr_CheckSignals() != 0) {  // KeyboardInterrupt (or whatever a handler raised) is set
            cancel = true;
            {
                py::gil_scoped_release nogil;
                worker.join();
            }
            throw py::error_already_set();
        }
    }
    worker.join();
    if (error) std::rethrow_exception(error);
    return std::move(*result);
}

// What Python's Engine wraps: an engine plus a lock, because renders run
// without the GIL and an Engine renders one thing at a time.
struct PyEngine {
    explicit PyEngine(puke::EngineOptions o) : engine(o) {}
    Engine engine;
    std::mutex mutex;
};

}  // namespace

PYBIND11_MODULE(puke, m) {
    m.doc() = "puke: a node-based VFX compositor (Python bindings for the C++ library)";
    m.attr("__version__") = PUKE_VERSION;

    py::register_exception<Error>(m, "Error");

    m.def("node_types", &puke::nodeTypes, "Every node type Graph.create() accepts.");

    m.def(
        "preview_png",
        [](const Image& image, const std::string& display, const std::string& view, double exposure,
           const std::string& channel) {
            static const char* names[] = {"rgb", "r", "g", "b", "a"};
            int pick = -1;
            for (int i = 0; i < 5; ++i)
                if (channel == names[i]) pick = i;
            if (pick < 0) throw Error("preview_png: channel must be rgb, r, g, b or a, not '" + channel + "'");
            puke::DisplaySettings s{display, view, exposure, static_cast<puke::DisplaySettings::Channel>(pick)};
            std::vector<std::uint8_t> png;
            {
                py::gil_scoped_release nogil;
                png = puke::encodePng(image.region().width(), image.region().height(), puke::toDisplay8(image, s));
            }
            return py::bytes(reinterpret_cast<const char*>(png.data()), png.size());
        },
        "image"_a, "display"_a = "", "view"_a = "", "exposure"_a = 0.0, "channel"_a = "rgb",
        "A rendered (working-space) image as PNG bytes, looking as it does in puke's viewer: exposure in "
        "stops, then the OCIO display and view (empty: the config's defaults). channel: rgb, or r, g, b or "
        "a shown as gray.");

    m.def(
        "measure_grain",
        [](const Image& image, std::optional<Box> region) {
            const Box r = region.value_or(image.region());
            if (image.region().intersect(r) != r) throw Error("measure_grain: the region isn't inside the image");
            puke::GrainMeasure g;
            {
                py::gil_scoped_release nogil;
                g = puke::measureGrain(image, r);
            }
            py::dict out;
            static const char* names[] = {"R", "G", "B"};
            for (int k = 0; k < 3; ++k) {
                if (image.channelIndex(names[k]) < 0) continue;
                py::dict d;
                d["mean"] = g.channels[k].mean;
                d["noise"] = g.channels[k].noise;
                d["size"] = g.channels[k].size;
                out[names[k]] = d;
            }
            return out;
        },
        "image"_a, "region"_a = py::none(),
        "The grain in a flat patch of `image` (default: all of it), per channel R, G, B: its mean, the "
        "grain's standard deviation ('noise') and its width in pixels ('size'), as AddGrain's parameters "
        "mean them. The patch should have no detail of its own; at least 24 pixels each way.");

    // ------------------------------------------------------------ Box

    py::class_<Box>(m, "Box", R"(Half-open integer pixel region [x0, x1) x [y0, y1).
Y increases downward, as in EXR data windows. A plain 4-tuple works anywhere a Box is expected.)")
        .def(py::init<>())
        .def(py::init([](int x0, int y0, int x1, int y1) { return Box{x0, y0, x1, y1}; }), "x0"_a,
             "y0"_a, "x1"_a, "y1"_a)
        .def(py::init([](const py::tuple& t) {
                 if (t.size() != 4) throw py::value_error("a Box needs 4 numbers: (x0, y0, x1, y1)");
                 return Box{t[0].cast<int>(), t[1].cast<int>(), t[2].cast<int>(), t[3].cast<int>()};
             }),
             "xyxy"_a)
        .def_readwrite("x0", &Box::x0)
        .def_readwrite("y0", &Box::y0)
        .def_readwrite("x1", &Box::x1)
        .def_readwrite("y1", &Box::y1)
        .def_property_readonly("width", &Box::width)
        .def_property_readonly("height", &Box::height)
        .def_property_readonly("area", &Box::area)
        .def("empty", &Box::empty)
        .def("contains", &Box::contains, "x"_a, "y"_a)
        .def("intersect", &Box::intersect, "other"_a)
        .def("unite", &Box::unite, "other"_a)
        .def("padded", &Box::padded, "pixels"_a)
        .def("__eq__", [](const Box& a, const Box& b) { return a == b; })
        .def("__hash__", [](const Box& b) { return py::hash(py::make_tuple(b.x0, b.y0, b.x1, b.y1)); })
        .def("__iter__", [](const Box& b) { return py::iter(py::make_tuple(b.x0, b.y0, b.x1, b.y1)); })
        .def("__repr__", &reprBox);
    py::implicitly_convertible<py::tuple, Box>();

    // ------------------------------------------------------------ ImageInfo

    py::class_<ImageInfo>(m, "ImageInfo", "What a node produces, without computing any pixels.")
        .def_readonly("data_window", &ImageInfo::dataWindow, "Where pixels actually exist.")
        .def_readonly("display_window", &ImageInfo::displayWindow, "The nominal frame (format).")
        .def_readonly("channels", &ImageInfo::channels)
        .def("__repr__", [](const ImageInfo& i) {
            return "ImageInfo(data_window=" + reprBox(i.dataWindow) +
                   ", display_window=" + reprBox(i.displayWindow) + ", channels=" + reprChannels(i.channels) +
                   ")";
        });

    // ------------------------------------------------------------ Image

    py::class_<Image>(m, "Image", py::buffer_protocol(), R"(A block of float32 pixels covering `region`.

numpy.asarray(img) gives a read-only view, shape (height, width, channels),
without copying. Array index [row, col] is pixel (region.x0 + col, region.y0 + row).)")
        .def_property_readonly("region", &Image::region)
        .def_property_readonly("channels", &Image::channels)
        .def_property_readonly("width", [](const Image& i) { return i.region().width(); })
        .def_property_readonly("height", [](const Image& i) { return i.region().height(); })
        .def("channel_index", &Image::channelIndex, "name"_a, "Index of a channel, or -1 if absent.")
        .def(
            "stats",
            [](const Image& img) {
                const int nc = img.numChannels();
                std::vector<double> lo(nc, std::numeric_limits<double>::infinity()), hi(nc, -lo[0]), sum(nc, 0.0);
                std::vector<long long> bad(nc, 0);
                const Box& r = img.region();
                {
                    py::gil_scoped_release nogil;
                    for (int y = r.y0; y < r.y1; ++y) {
                        const float* p = img.pixel(r.x0, y);
                        for (int x = 0; x < r.width(); ++x)
                            for (int c = 0; c < nc; ++c, ++p) {
                                if (!std::isfinite(*p)) {
                                    ++bad[c];
                                    continue;
                                }
                                lo[c] = std::min(lo[c], double(*p));
                                hi[c] = std::max(hi[c], double(*p));
                                sum[c] += *p;
                            }
                    }
                }
                py::dict out;
                const double n = double(r.area());
                for (int c = 0; c < nc; ++c) {
                    py::dict d;
                    const double good = n - double(bad[c]);
                    d["min"] = good > 0 ? lo[c] : 0.0;
                    d["max"] = good > 0 ? hi[c] : 0.0;
                    d["mean"] = good > 0 ? sum[c] / good : 0.0;
                    d["nonfinite"] = bad[c];
                    out[py::str(img.channels()[c])] = d;
                }
                return out;
            },
            "Per channel: min, max and mean of the finite values, and how many aren't finite (NaN, inf).")
        .def(
            "pixel",
            [](const Image& img, int x, int y) {
                py::tuple t(img.numChannels());
                for (int c = 0; c < img.numChannels(); ++c) t[c] = img.at(x, y, c);
                return t;
            },
            "x"_a, "y"_a, "All channels of pixel (x, y), in absolute coordinates; zeros outside the region.")
        .def_buffer([](const Image& img) {
            static const float empty = 0.0f;  // numpy wants a pointer even for 0 elements
            const auto h = static_cast<py::ssize_t>(img.region().height());
            const auto w = static_cast<py::ssize_t>(img.region().width());
            const auto c = static_cast<py::ssize_t>(img.numChannels());
            const py::ssize_t f = sizeof(float);
            return py::buffer_info(const_cast<float*>(img.data() ? img.data() : &empty), f,
                                   py::format_descriptor<float>::format(), 3, {h, w, c},
                                   {w * c * f, c * f, f}, /*readonly=*/true);
        })
        .def("__repr__", [](const Image& i) {
            return "Image(region=" + reprBox(i.region()) + ", channels=" + reprChannels(i.channels()) + ")";
        });

    // ------------------------------------------------------------ RenderStats

    py::class_<puke::RenderStats>(m, "RenderStats", "Counters from an Engine's most recent render.")
        .def_readonly("nodes_computed", &puke::RenderStats::nodesComputed)
        .def_readonly("pixels_computed", &puke::RenderStats::pixelsComputed)
        .def_readonly("tiles_computed", &puke::RenderStats::tilesComputed)
        .def_readonly("tiles_from_cache", &puke::RenderStats::tilesFromCache)
        .def("__repr__", [](const puke::RenderStats& s) {
            return "RenderStats(nodes_computed=" + std::to_string(s.nodesComputed) +
                   ", pixels_computed=" + std::to_string(s.pixelsComputed) +
                   ", tiles_computed=" + std::to_string(s.tilesComputed) +
                   ", tiles_from_cache=" + std::to_string(s.tilesFromCache) + ")";
        });

    // ------------------------------------------------------------ Engine

    py::class_<PyEngine>(m, "Engine", R"(Renders node graphs.

threads:     0 = one per core, 1 = the calling thread only
tile_size:   tile edge in pixels
cache_bytes: memory for the tile cache; 0 turns it off.

Renders release the GIL: the graph is snapshotted first, so other threads
may keep editing it. One Engine renders one thing at a time.)")
        .def(py::init([](int threads, int tileSize, std::size_t cacheBytes) {
                 if (threads < 0) throw py::value_error("threads must be 0 or more");
                 return std::make_unique<PyEngine>(puke::EngineOptions{threads, tileSize, cacheBytes});
             }),
             "threads"_a = 0, "tile_size"_a = 64, "cache_bytes"_a = 0)
        .def_property_readonly("threads", [](const PyEngine& e) { return e.engine.threads(); })
        .def_property_readonly("tile_size", [](const PyEngine& e) { return e.engine.options().tileSize; })
        .def_property(
            "cache_bytes", [](const PyEngine& e) { return e.engine.options().cacheBytes; },
            [](PyEngine& e, std::size_t bytes) {
                py::gil_scoped_release nogil;
                std::lock_guard lock(e.mutex);
                e.engine.setCacheBytes(bytes);
            })
        .def_property_readonly("cache_bytes_used", [](const PyEngine& e) { return e.engine.cacheBytesUsed(); })
        .def("clear_cache",
             [](PyEngine& e) {
                 py::gil_scoped_release nogil;
                 std::lock_guard lock(e.mutex);
                 e.engine.clearCache();
             })
        .def_property_readonly("last_stats", [](const PyEngine& e) { return e.engine.lastStats(); })
        .def(
            "info",
            [](PyEngine& e, const NodeRef& n, double frame, double scale) {
                const auto snap = puke::Snapshot::of(n.get());  // with the GIL: nothing edits meanwhile
                const auto ctx = context(*n.graph, frame, scale);
                py::gil_scoped_release nogil;
                std::lock_guard lock(e.mutex);
                return e.engine.info(snap, ctx);
            },
            "node"_a, "frame"_a = 1.0, "scale"_a = 1.0)
        .def(
            "render",
            [](PyEngine& e, const NodeRef& n, std::optional<Box> region, double frame, double scale) {
                const auto snap = puke::Snapshot::of(n.get());
                const auto ctx = context(*n.graph, frame, scale);
                return interruptible([&](const std::atomic<bool>* cancel) {
                    std::lock_guard lock(e.mutex);
                    puke::RenderContext c = ctx;
                    c.cancel = cancel;
                    return e.engine.render(snap, c, region ? *region : e.engine.info(snap, c).dataWindow);
                });
            },
            "node"_a, "region"_a = py::none(), "frame"_a = 1.0, "scale"_a = 1.0,
            "Renders `region` (default: the node's data window). Pixels outside the data window are zero. "
            "scale < 1 renders a proxy: images that many times full size (regions in those pixels).");

    // ------------------------------------------------------------ Node

    py::class_<NodeRef>(m, "Node", R"(A node in a Graph. Create nodes with Graph.create().

Parameters work like a dict: node["gain"] = 1.2, node["gain"], "gain" in node.
Values are bool, int, float, str, or a sequence of 2 (Vec2) or 4 (Color) numbers.)")
        .def_property(
            "name", [](const NodeRef& n) { return n.get().name(); },
            [](const NodeRef& n, const std::string& name) { n.graph->rename(n.get(), name); },
            "Unique in its graph. Setting it renames the node (Error if the name is taken or empty).")
        .def_property_readonly("description", [](const NodeRef& n) { return n.get().description(); },
                               "What this kind of node does, in a sentence or two.")
        .def("input_label", [](const NodeRef& n, int i) { return n.get().inputLabel(i); }, "index"_a,
             "Input `index`'s short name (Merge: \"B\", \"A\"), or \"\".")
        .def_property_readonly("type", [](const NodeRef& n) { return std::string(n.get().typeName()); })
        .def_property_readonly("id", [](const NodeRef& n) { return n.get().id(); })
        .def_property_readonly("graph", [](const NodeRef& n) { return n.graph; })
        .def_property_readonly("max_inputs", [](const NodeRef& n) { return n.get().maxInputs(); })
        .def("input_optional", [](const NodeRef& n, int i) { return n.get().inputOptional(i); }, "index"_a)
        .def("input", [](const NodeRef& n, int i) { return optionalRef(n.graph, n.get().input(i)); }, "index"_a,
             "The node connected to input `index`, or None.")
        .def_property_readonly("inputs",
                               [](const NodeRef& n) {
                                   std::vector<std::optional<NodeRef>> out;
                                   for (int i = 0; i < n.get().maxInputs(); ++i)
                                       out.push_back(optionalRef(n.graph, n.get().input(i)));
                                   return out;
                               })
        .def("__getitem__",
             [](const NodeRef& n, const std::string& key) {
                 if (n.get().animated(key))
                     throw puke::Error(n.get().name() + ": '" + key + "' is animated; read it with value_at(key, frame)");
                 const auto& params = n.get().params();
                 auto it = params.find(key);
                 if (it == params.end()) throw py::key_error(key);
                 return fromParam(it->second);
             })
        .def("__setitem__", [](const NodeRef& n, const std::string& key,
                               py::handle value) { n.get().setParam(key, toParam(key, value)); })
        .def("__contains__",
             [](const NodeRef& n, const std::string& key) { return n.get().hasParam(key) || n.get().animated(key); })
        // --- animation
        .def(
            "set_key",
            [](const NodeRef& n, const std::string& key, double frame, py::handle value, const std::string& interp) {
                Node& node = n.get();
                puke::Curve c = node.curve(key) ? *node.curve(key) : puke::Curve{};
                c.setKey(frame, toParam(key, value), puke::Curve::parseInterp(interp));
                node.setCurve(key, std::move(c));
            },
            "key"_a, "frame"_a, "value"_a, "interp"_a = "smooth",
            "Sets a keyframe, animating the parameter (its plain value is replaced). interp: smooth, linear or "
            "constant, for the segment after this key.")
        .def(
            "remove_key",
            [](const NodeRef& n, const std::string& key, double frame) {
                Node& node = n.get();
                if (!node.curve(key)) return false;
                puke::Curve c = *node.curve(key);
                const bool had = c.removeKey(frame);
                node.setCurve(key, std::move(c));  // the last key gone: unset
                return had;
            },
            "key"_a, "frame"_a, "Removes the key at frame; returns whether there was one.")
        .def(
            "keys",
            [](const NodeRef& n, const std::string& key) {
                py::list out;
                if (const puke::Curve* c = n.get().curve(key))
                    for (const auto& k : c->keys())
                        out.append(py::make_tuple(k.frame, fromParam(k.value), puke::Curve::interpName(k.interp)));
                return out;
            },
            "key"_a, "The keys of an animated parameter, as (frame, value, interp); [] if it isn't animated.")
        .def("animated", [](const NodeRef& n, const std::string& key) { return n.get().animated(key); }, "key"_a)
        .def(
            "set_slope",
            [](const NodeRef& n, const std::string& key, double frame, py::object slope) {
                Node& node = n.get();
                if (!node.curve(key)) throw puke::Error(node.name() + ": '" + key + "' isn't animated");
                std::vector<double> s;
                if (!slope.is_none()) {
                    if (py::isinstance<py::float_>(slope) || py::isinstance<py::int_>(slope)) s.push_back(slope.cast<double>());
                    else s = slope.cast<std::vector<double>>();
                }
                puke::Curve c = *node.curve(key);
                c.setSlope(frame, std::move(s));
                node.setCurve(key, std::move(c));
            },
            "key"_a, "frame"_a, "slope"_a,
            "Sets a key's tangent (value per frame: a number, or one per component); None for automatic.")
        .def(
            "slope",
            [](const NodeRef& n, const std::string& key, double frame) -> py::object {
                const puke::Curve* c = n.get().curve(key);
                const puke::Curve::Key* k = c ? c->keyAt(frame) : nullptr;
                if (!k) throw py::key_error(key + " has no key at that frame");
                if (k->slope.empty()) return py::none();
                if (k->slope.size() == 1) return py::float_(k->slope[0]);
                return py::tuple(py::cast(k->slope));
            },
            "key"_a, "frame"_a, "A key's own tangent, or None if it's automatic.")
        .def(
            "value_at",
            [](const NodeRef& n, const std::string& key, double frame) {
                const auto v = n.get().valueAt(key, frame);
                if (!v) throw py::key_error(key);
                return fromParam(*v);
            },
            "key"_a, "frame"_a, "The parameter's value at frame, animated or not.")
        .def(
            "track",
            [](const NodeRef& n, int first, int last, bool apply) {
                const auto* tracker = dynamic_cast<const puke::TrackingNode*>(&n.get());
                if (!tracker) throw puke::Error(n.get().name() + ": only Tracker and PlanarTracker nodes track");
                const puke::TrackPlan plan = puke::planTrack(*tracker, first, last);  // with the GIL
                const puke::ProjectSettings project = n.graph->settings();  // a copy: other threads may edit
                const puke::TrackResult r = interruptible(
                    [&](const std::atomic<bool>* cancel) { return puke::runTrack(plan, project, cancel); });
                if (apply)
                    for (auto& [key, curve] : puke::trackedCurves(*tracker, r)) n.get().setCurve(key, std::move(curve));
                py::list keys;
                for (const auto& k : r.keys) {
                    py::list positions;
                    for (const auto& p : k.positions) positions.append(py::make_tuple(p[0], p[1]));
                    keys.append(py::make_tuple(k.frame, positions, k.score));
                }
                py::list params;
                for (std::size_t i = 0; i < (r.keys.empty() ? 0 : r.keys[0].positions.size()); ++i)
                    params.append(tracker->pointParam(int(i)));
                py::dict out;
                out["keys"] = keys;
                out["params"] = params;
                out["stopped"] = r.stopped;
                return out;
            },
            "first"_a, "last"_a, "apply"_a = true,
            "Tracker and PlanarTracker only: follows its features (`points` of them), or its surface, from frame "
            "`first` to `last` (either way), from where they are at `first`. With apply, keys their parameters "
            "(track, track2... or corner1..corner4) on every frame tracked (linear). Returns {'keys': [(frame, "
            "[(x, y) per point], worst score)], 'params': the parameters, in that order, 'stopped': why it stopped "
            "short, or ''}.")
        .def(
            "get",
            [](const NodeRef& n, const std::string& key, py::object fallback) {
                if (n.get().animated(key))
                    throw puke::Error(n.get().name() + ": '" + key + "' is animated; read it with value_at(key, frame)");
                const auto& params = n.get().params();
                auto it = params.find(key);
                return it == params.end() ? fallback : fromParam(it->second);
            },
            "key"_a, "default"_a = py::none())
        .def(
            "set",
            [](const NodeRef& n, const py::kwargs& params) {
                Node& node = n.get();
                // Convert everything first, so a bad value changes nothing.
                std::vector<std::pair<std::string, ParamValue>> values;
                for (const auto& [k, v] : params) {
                    const auto key = k.cast<std::string>();
                    values.emplace_back(key, toParam(key, v));
                }
                for (auto& [key, value] : values) node.setParam(key, std::move(value));
                return n;
            },
            "Sets several parameters: node.set(gain=1.2, mix=0.5). Returns the node.")
        .def_property_readonly(
            "param_specs",
            [](const NodeRef& n) {
                static const char* kinds[] = {"bool", "int", "float", "str", "file", "choice", "vec2", "color", "path"};
                py::list out;
                for (const auto& s : n.get().paramSpecs()) {
                    py::dict d;
                    d["name"] = s.name;
                    d["kind"] = kinds[static_cast<int>(s.kind)];
                    d["default"] = fromParam(s.defaultValue);
                    d["label"] = s.label.empty() ? s.name : s.label;
                    d["hint"] = s.hint;
                    if (s.kind == puke::ParamSpec::Kind::Choice) {
                        d["options"] = s.options;
                        d["open_choice"] = s.openChoice;
                    }
                    d["range"] = py::make_tuple(s.min, s.max);
                    d["optional"] = s.optional;
                    out.append(d);
                }
                return out;
            },
            "The parameters this node type understands, as dicts: name, kind, default, label, hint, ...")
        .def("clear", [](const NodeRef& n, const std::string& key) { n.get().clearParam(key); }, "key"_a,
             "Removes a parameter, so the node uses its default again.")
        .def_property(
            "position",
            [](const NodeRef& n) -> py::object {
                const auto& p = n.get().position();
                return p ? py::object(py::make_tuple((*p)[0], (*p)[1])) : py::object(py::none());
            },
            [](const NodeRef& n, py::object v) {
                if (v.is_none()) return n.get().setPosition(std::nullopt);
                const auto t = v.cast<std::pair<double, double>>();
                n.get().setPosition(Vec2{t.first, t.second});
            },
            "Where the node sits in a node graph editor, or None. Saved in projects.")
        .def_property_readonly("params",
                               [](const NodeRef& n) {
                                   py::dict d;
                                   for (const auto& [k, v] : n.get().params()) d[py::str(k)] = fromParam(v);
                                   return d;
                               },
                               "A copy of all parameters as a dict.")
        .def(
            "execute",
            [](const NodeRef& n, PyEngine& engine, double frame) {
                const auto* write = dynamic_cast<const puke::WriteNode*>(&n.get());
                if (!write) throw py::type_error(n.get().name() + " is a " + n.get().typeName() +
                                                 " node; only Write nodes can be executed");
                const auto snap = puke::Snapshot::of(*write);  // with the GIL: nothing edits meanwhile
                const auto ctx = context(*n.graph, frame);
                return interruptible([&](const std::atomic<bool>* cancel) {
                    std::lock_guard lock(engine.mutex);
                    puke::RenderContext c = ctx;
                    c.cancel = cancel;
                    return write->execute(engine.engine, snap, c);
                });
            },
            "engine"_a, "frame"_a = 1.0, "Write nodes only: renders and writes one frame. Returns the path written.")
        .def(
            "auto_colorspace",
            [](const NodeRef& n, double frame) -> py::object {
                const auto* read = dynamic_cast<const puke::ReadNode*>(&n.get());
                if (!read) return py::none();
                const auto chosen = read->autoColorSpace(context(*n.graph, frame));
                if (!chosen) return py::none();
                py::dict d;
                d["colorspace"] = chosen->colorspace;
                d["reason"] = chosen->reason;
                return d;
            },
            "frame"_a = 1.0,
            "Read nodes with colorspace \"auto\": what auto chose for the file at `frame`, as a dict "
            "(colorspace, reason). None for other nodes, another colorspace, or no file.")
        .def(
            "reload",
            [](const NodeRef& n) {
                auto* read = dynamic_cast<puke::ReadNode*>(&n.get());
                if (!read) throw py::type_error(n.get().name() + " is a " + n.get().typeName() +
                                                " node; only Read nodes can be reloaded");
                read->reload();
            },
            "Read nodes only: reads the files from disk again on the next render, even ones that look "
            "unchanged (the same size and time).")
        .def("__eq__", [](const NodeRef& a, const NodeRef& b) { return a.node == b.node && a.id == b.id; })
        .def("__hash__", [](const NodeRef& n) { return py::hash(py::int_(n.id)); })
        .def("__repr__", [](const NodeRef& n) {
            try {
                const Node& node = n.get();
                return "<" + std::string(node.typeName()) + " node '" + node.name() + "'>";
            } catch (const Error&) {
                return std::string("<removed node>");
            }
        });

    // ------------------------------------------------------------ ColorConfig

    using ConfigPtr = std::shared_ptr<puke::ColorConfig>;
    auto mut = [](std::shared_ptr<const puke::ColorConfig> c) { return std::const_pointer_cast<puke::ColorConfig>(c); };
    py::class_<puke::ColorConfig, ConfigPtr>(m, "ColorConfig", R"(An OpenColorIO config.

Pixels inside a graph are in the working space (the config's scene_linear
role). Read converts into it, Write out of it, the ColorSpace node between
any two spaces. The current config is $OCIO if set, else puke's built-in one.
Color space names may also be OCIO roles ("scene_linear", "matte_paint").)")
        .def_static("builtin", [mut] { return mut(puke::ColorConfig::builtin()); })
        .def_static("from_file", [mut](const std::string& path) { return mut(puke::ColorConfig::fromFile(path)); },
                    "path"_a)
        .def_static("from_environment", [mut] { return mut(puke::ColorConfig::fromEnvironment()); },
                    "$OCIO if set and not empty, otherwise the built-in config.")
        .def_static("current", [mut] { return mut(puke::ColorConfig::current()); }, "The config nodes use.")
        .def_static(
            "set_current", [](const ConfigPtr& c) { puke::ColorConfig::setCurrent(c); }, "config"_a,
            "Makes `config` current. None: reload from the environment on next use.")
        .def_property_readonly("source", &puke::ColorConfig::source, "The file it came from, or 'built-in'.")
        .def_property_readonly("color_spaces", &puke::ColorConfig::colorSpaces)
        .def_property_readonly("working_space", &puke::ColorConfig::workingSpace)
        .def("has", &puke::ColorConfig::has, "name"_a)
        .def("resolve", &puke::ColorConfig::resolve, "name"_a, "The color space a name or role refers to.")
        .def_property_readonly("displays", &puke::ColorConfig::displays)
        .def_property_readonly("default_display", &puke::ColorConfig::defaultDisplay)
        .def("views", &puke::ColorConfig::views, "display"_a)
        .def("default_view", &puke::ColorConfig::defaultView, "display"_a)
        .def("__repr__", [](const puke::ColorConfig& c) { return "<ColorConfig '" + c.source() + "'>"; });

    // ------------------------------------------------------------ Graph

    py::class_<Graph, std::shared_ptr<Graph>>(m, "Graph", "Owns nodes and their connections.")
        .def(py::init<>())
        .def_static(
            "load",
            [](const std::filesystem::path& path) { return std::make_shared<Graph>(puke::loadProject(path)); },
            "path"_a, "Reads a project file (.puke).")
        .def_static(
            "from_json",
            [](const std::string& text) { return std::make_shared<Graph>(puke::projectFromJson(text)); },
            "text"_a, "Reads a project from a JSON string.")
        .def(
            "save",
            [](Graph& g, const std::filesystem::path& path) {
                puke::saveProject(g, path);
                puke::ProjectSettings s = g.settings();
                s.folder = puke::projectFolder(path);
                g.setSettings(s);
            },
            "path"_a,
            "Writes the graph as a project file. The file is replaced only once fully written.\n"
            "Relative file paths are then taken from its folder (see folder).")
        .def("to_json", &puke::projectToJson, "The project file text for this graph.")
        .def_property(
            "frame_range", [](const Graph& g) { return std::make_pair(g.settings().firstFrame, g.settings().lastFrame); },
            [](Graph& g, std::pair<int, int> r) {
                puke::ProjectSettings s = g.settings();
                s.firstFrame = r.first;
                s.lastFrame = r.second;
                g.setSettings(s);
            },
            "The project's (first, last) frame, inclusive. puke_render renders it by default.")
        .def_property(
            "fps", [](const Graph& g) { return g.settings().fps; },
            [](Graph& g, double fps) {
                puke::ProjectSettings s = g.settings();
                s.fps = fps;
                g.setSettings(s);
            },
            "Playback speed in frames per second.")
        .def_property(
            "format", [](const Graph& g) { return std::make_pair(g.settings().format.width, g.settings().format.height); },
            [](Graph& g, std::pair<int, int> wh) {
                puke::ProjectSettings s = g.settings();
                s.format = {wh.first, wh.second};
                g.setSettings(s);
            },
            "The project's (width, height): what generators such as Constant produce. Renders use it.")
        .def_property(
            "float_colorspace", [](const Graph& g) { return g.settings().floatColorSpace; },
            [](Graph& g, const std::string& cs) {
                puke::ProjectSettings s = g.settings();
                s.floatColorSpace = cs;
                g.setSettings(s);
            },
            "The color space Read's \"auto\" takes float files to be in when they don't say (no\n"
            "chromaticities). Default \"Linear Rec.709 (sRGB)\".")
        .def_property(
            "folder", [](const Graph& g) { return g.settings().folder; },
            [](Graph& g, const std::filesystem::path& folder) {
                puke::ProjectSettings s = g.settings();
                s.folder = folder;
                g.setSettings(s);
            },
            "The folder relative file paths (a Read's or Write's file) are taken from: the project\n"
            "file's, once loaded or saved. Not saved in the file. Empty: the working directory.")
        .def(
            "create",
            [](const std::shared_ptr<Graph>& g, const std::string& type, std::optional<std::string> name,
               const py::kwargs& params) {
                auto node = puke::createNode(type, name ? *name : freeName(*g, type));
                for (const auto& [k, v] : params) {
                    const auto key = k.cast<std::string>();
                    node->setParam(key, toParam(key, v));
                }
                return refTo(g, g->add(std::move(node)));
            },
            "type"_a, "name"_a = py::none(),
            R"(Adds a node of `type` (see puke.node_types()). Without a name it gets the
first free one of "Type1", "Type2", ... Keyword arguments set parameters.)")
        .def(
            "import_camera",
            [](const std::shared_ptr<Graph>& g, const std::filesystem::path& path, std::optional<std::string> name) {
                const auto file = puke::readCameraFile(path.is_absolute() || g->settings().folder.empty()
                                                           ? path
                                                           : g->settings().folder / path);
                auto node = puke::createNode("Camera", name ? *name : freeName(*g, "Camera"));
                for (const auto& [k, v] : file.values) node->setParam(k, v);
                for (const auto& [k, c] : file.curves) node->setCurve(k, c);
                return refTo(g, g->add(std::move(node)));
            },
            "path"_a, "name"_a = py::none(),
            R"(Adds a Camera node from a camera exported from Blender with puke's script
(tools/blender/puke_export_camera.py): its position, rotation and lens, keyed
on every frame that moves. A relative path is taken from the project's folder.)")
        .def("find", [](const std::shared_ptr<Graph>& g, const std::string& name) { return optionalRef(g, g->find(name)); },
             "name"_a, "The node called `name`, or None.")
        .def("__getitem__",
             [](const std::shared_ptr<Graph>& g, const std::string& name) {
                 Node* n = g->find(name);
                 if (!n) throw py::key_error(name);
                 return refTo(g, *n);
             })
        .def("__contains__", [](const Graph& g, const std::string& name) { return g.find(name) != nullptr; })
        .def("__len__", [](const Graph& g) { return g.nodes().size(); })
        .def_property_readonly("nodes",
                               [](const std::shared_ptr<Graph>& g) {
                                   std::vector<NodeRef> out;
                                   for (const auto& n : g->nodes()) out.push_back(refTo(g, *n));
                                   return out;
                               })
        .def(
            "connect",
            [](Graph& g, const NodeRef& source, const NodeRef& target, int input) {
                g.connect(source.get(), target.get(), input);
            },
            "source"_a, "target"_a, "input"_a = 0, "Feeds `source` into input `input` of `target`.")
        .def(
            "disconnect", [](Graph& g, const NodeRef& target, int input) { g.disconnect(target.get(), input); },
            "target"_a, "input"_a = 0)
        .def(
            "remove", [](Graph& g, const NodeRef& node) { g.remove(node.get()); }, "node"_a,
            "Deletes the node, disconnecting anything that used it. Handles to it stop working.")
        .def(
            "consumers",
            [](const std::shared_ptr<Graph>& g, const NodeRef& node) {
                std::vector<NodeRef> out;
                for (Node* c : g->consumers(node.get())) out.push_back(refTo(g, *c));
                return out;
            },
            "node"_a, "Nodes that use `node` as an input.");
}
