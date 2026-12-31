#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "puke/core/Box.h"
#include "puke/core/Hash.h"
#include "puke/core/Format.h"
#include "puke/core/Image.h"
#include "puke/graph/Curve.h"
#include "puke/graph/Param.h"

namespace puke {

// Read's "auto" color space for float files that don't say what they're in:
// linear Rec.709, as Blender, Houdini and most "linear" EXRs are.
inline constexpr const char* kDefaultFloatColorSpace = "Linear Rec.709 (sRGB)";

// Everything a render request needs besides the region.
// Time is a double: motion blur (TimeBlur) renders inputs between frames,
// where curves are evaluated as they are at that time.
struct RenderContext {
    double frame = 1.0;
    // The project's format: what generators (nodes with nothing to read
    // their size from) produce. Callers fill it from Graph::settings().
    Format format;
    // Proxy rendering: images are this many times full size (0.5: half).
    // Every pixel coordinate (windows, regions) is at this scale, while
    // parameters stay in full-size units: nodes scale the distances they
    // read (a Transform's translate, a Blur's size) by it. Like OFX's render
    // scale. In (0, 1].
    double scale = 1.0;
    // Set to true (from any thread) to stop the render early: the engine
    // checks before each node and tile, and throws Cancelled. Nodes that
    // take long over one tile can check cancelled() as they go and throw
    // Cancelled (or stop: what they return isn't kept). Not part of
    // what's rendered: two contexts differing only here give the same image.
    const std::atomic<bool>* cancel = nullptr;
    // The color space Read's "auto" takes float files to be in when they
    // don't say (no chromaticities). Callers fill it from Graph::settings().
    std::string floatColorSpace = kDefaultFloatColorSpace;
    // The folder relative file paths (a Read's or Write's file) are taken
    // from: the project file's. Callers fill it from Graph::settings().
    // Empty: the working directory.
    std::filesystem::path folder{};

    // A file parameter's path as one to open: relative paths from `folder`.
    std::string filePath(const std::string& path) const {
        if (path.empty() || folder.empty()) return path;
        return (folder / path).string();  // an absolute path stays as it is
    }

    // The project's frame range, which OFX plugins see as their clips'.
    // Callers fill it from Graph::settings().
    double firstFrame = 1, lastFrame = 1;

    // The format's box at this scale.
    Box frameBox() const { return format.box().scaled(scale); }
    bool cancelled() const { return cancel && cancel->load(std::memory_order_relaxed); }
};

// Describes one parameter of a node type, for user interfaces (a properties
// panel builds its controls from these) and documentation. Rendering never
// depends on them: nodes read parameters by name, with their own defaults.
struct ParamSpec {
    // Path: a shape outline, stored as a string of SVG path data (see Path.h).
    enum class Kind { Bool, Int, Double, String, File, Choice, Vec2, Color, Path };

    std::string name;
    Kind kind = Kind::Double;
    ParamValue defaultValue;  // what the node uses when the parameter isn't set
    std::string label;        // empty: use the name
    std::string hint;         // a sentence for tooltips
    std::vector<std::string> options;  // Choice: the values offered (stored as strings)
    bool openChoice = false;  // Choice: other values are allowed too (e.g. OCIO roles)
    double min = 0, max = 1;  // numbers: the range a slider should cover (not a limit)
    bool optional = false;    // may be left unset, which means something different from any value
};

// An input's image at a frame other than the one rendering, which the node
// asked for with Node::inputFrames(). The engine binds these for compute(),
// and for computeInfo() with the info alone (no image yet).
struct InputAtFrame {
    int index = 0;
    double frame = 0;
    const Image* image = nullptr;
    const ImageInfo* info = nullptr;
};

class Node;

// An input node and its parameters as the render sees them (at its frame),
// for nodes that read another node's settings: a Card reads its Camera's.
struct InputParams {
    const Node* node = nullptr;
    const ParamMap* params = nullptr;
};

// While one of these is alive, params() on `node` *in this thread* returns
// `params` instead of the node's live values. The engine sets one around
// every hook it calls, so a render only ever sees the parameter values of
// the snapshot it started from, even while the graph is being edited.
//
// It also binds the node's inputs' infos for inputRegion() and compute(),
// which can read them with Node::inputInfo() (a Reformat needs its input's
// display window to know how much it scales); the snapshot's curves, for
// Node::paramAt(); and its inputs at other frames, for Node::inputAt() (in
// compute()) and Node::inputInfoAt() (in computeInfo() and compute());
// and its inputs' parameters, for Node::inputParams().
class ParamScope {
public:
    ParamScope(const Node& node, const ParamMap& params, std::span<const ImageInfo* const> inputInfos = {},
               const CurveMap* curves = nullptr, std::span<const InputAtFrame> otherFrames = {},
               std::span<const InputParams> inputParams = {});
    ~ParamScope();
    ParamScope(const ParamScope&) = delete;
    ParamScope& operator=(const ParamScope&) = delete;

private:
    const Node* prevNode_;
    const ParamMap* prevParams_;
    std::span<const ImageInfo* const> prevInputs_;
    const CurveMap* prevCurves_;
    std::span<const InputAtFrame> prevOtherFrames_;
    std::span<const InputParams> prevInputParams_;
};

// Base class for all nodes.
//
// Nodes never call their inputs themselves. The Engine walks the graph and
// calls these three hooks, handing each node its inputs' results:
//
//   computeInfo()  What this node produces (data window, format, channels),
//                  given its inputs' infos. No pixel work; must be cheap.
//
//   inputRegion()  Which region of input `index` is needed to produce
//                  `outputRegion`. Default: the same region (pixel-wise ops).
//                  A blur pads it; a transform maps it through the inverse.
//
//   compute()      Produce pixels for exactly `region` with exactly the
//                  channels from computeInfo(). `region` is never empty and
//                  always lies inside this node's data window.
//                  Each inputs[i] covers at least inputRegion(i, region)
//                  clipped to that input's data window (everything outside
//                  a data window is zero by definition). Read input pixels
//                  with Image::at(), which returns 0 outside the image.
//
// Unconnected optional inputs arrive as nullptr.
//
// Threading: the engine splits each node's region into tiles and calls
// compute() for several tiles at once, from different threads. All hooks are
// const, and nodes must not change any state while rendering. Each tile's
// pixels must depend only on the inputs and parameters, not on how the
// region was split, so tiled and untiled renders match exactly.
//
// Caching: the engine may reuse tiles from an earlier render. A node's cache
// key covers its type, parameters (as they are at the frame, so animation is
// covered), inputs, the node's id (so two nodes never share tiles) and,
// unless dependsOnFrame() says otherwise, the frame. If a node's output can
// change for any other reason after it's created (a file on disk, say), it
// must add that to the key in appendHash(), or stale tiles will be reused.
//
// Editing while rendering: parameters are copy-on-write (each change makes
// a new map), so a render can keep the map it started with; see Snapshot.
// Edit a graph from one thread only.
class Node : public std::enable_shared_from_this<Node> {
public:
    explicit Node(std::string name);
    virtual ~Node() = default;

    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    const std::string& name() const { return name_; }
    // Use Graph::rename(), which keeps names unique within a graph.
    void setName(std::string name) { name_ = std::move(name); }

    // Unique for the life of the program, never reused, even after the node
    // is destroyed. Part of every cache key.
    std::uint64_t id() const { return id_; }
    virtual const char* typeName() const = 0;

    // --- inputs ---
    virtual int maxInputs() const { return 0; }
    virtual bool inputOptional(int /*index*/) const { return false; }
    // A short name for an input, for node graph editors ("B", "Mask"). Default: none.
    virtual std::string inputLabel(int /*index*/) const { return {}; }
    // What this node does, in a sentence or two: for tooltips, help, and
    // AI assistants choosing nodes. Default: none.
    virtual std::string description() const { return {}; }
    void setInput(int index, Node* node);  // nullptr disconnects
    Node* input(int index) const;
    // Like input(), but throws if unconnected.
    Node& requireInput(int index) const;

    // --- parameters ---
    void setParam(const std::string& key, ParamValue value);
    // Removes a parameter, so the node uses its default again.
    void clearParam(const std::string& key);
    bool hasParam(const std::string& key) const { return params().count(key) > 0; }
    // The live values, or inside a render the snapshot's (see ParamScope).
    const ParamMap& params() const;
    // The current values, shared: they never change once taken.
    std::shared_ptr<const ParamMap> paramsSnapshot() const { return params_; }

    // --- animation ---
    // A parameter is either a plain value (above) or animated: a Curve of
    // keyframes. Renders see animated parameters evaluated at the frame
    // being rendered, like plain ones. Outside a render, params() and
    // param() see only plain values: read animated ones with valueAt().
    //
    // setParam() and clearParam() replace any animation.
    const CurveMap& curves() const { return *curves_; }
    std::shared_ptr<const CurveMap> curvesSnapshot() const { return curves_; }
    bool animated(const std::string& key) const { return curves_->count(key) > 0; }
    const Curve* curve(const std::string& key) const;
    // Animates `key` with `curve` (replacing its plain value); an empty
    // curve removes the animation, leaving the parameter unset.
    void setCurve(const std::string& key, Curve curve);
    // The value at `frame`, animated or not; nullopt if unset.
    std::optional<ParamValue> valueAt(const std::string& key, double frame) const;
    // A parameter at any frame, animated or not; nullopt if unset. Inside a
    // render, from the snapshot being rendered (its curves, else its value),
    // so a node can read its parameters at other frames than the one it's
    // rendering; anywhere else, valueAt().
    std::optional<ParamValue> paramAt(const std::string& key, double frame) const;
    // All parameters, animated ones evaluated at `frame`.
    ParamMap paramsAt(double frame) const;
    // `params` with `curves` evaluated at `frame` on top. Shares `params`
    // when there's no animation.
    static std::shared_ptr<const ParamMap> evaluate(const std::shared_ptr<const ParamMap>& params,
                                                    const CurveMap& curves, double frame);

    template <typename T>
    T param(const std::string& key) const {
        const ParamMap& ps = params();
        auto it = ps.find(key);
        if (it == ps.end()) throw Error(name_ + ": missing parameter '" + key + "'");
        if (const T* v = std::get_if<T>(&it->second)) return *v;
        throw Error(name_ + ": parameter '" + key + "' has the wrong type");
    }

    template <typename T>
    T param(const std::string& key, T fallback) const {
        return hasParam(key) ? param<T>(key) : fallback;
    }

    // The parameters this node type understands, in display order. Default:
    // none described (the node still reads whatever parameters it's given).
    virtual std::vector<ParamSpec> paramSpecs() const { return {}; }

    // Lenient getters for numeric parameters, so callers needn't care whether
    // a value was stored as 2 or 2.0, or as one number or per-component.
    double numberParam(const std::string& key, double fallback) const;  // int or double
    Vec2 vec2Param(const std::string& key, Vec2 fallback) const;         // Vec2, or one number for both
    Color colorParam(const std::string& key, double fallback) const;     // Color, or one number for all

    // Input `index`'s info for the current render: only inside the engine's
    // calls to inputRegion() and compute(). Throws if it's unconnected, or
    // called anywhere else.
    const ImageInfo& inputInfo(int index) const;
    // Input `index` at another frame than the one rendering, as asked for
    // with inputFrames(): only inside the engine's calls to compute().
    // nullptr if it wasn't asked for, or the input is unconnected. The
    // image covers at least the input region (inputRegion()) clipped to its
    // data window at that frame, which inputInfoAt() gives.
    const Image* inputAt(int index, double frame) const;
    // Its info at that frame: inside computeInfo() as well as compute(), so
    // a node showing another frame (a time offset) can take its data window
    // from there. nullptr like inputAt().
    const ImageInfo* inputInfoAt(int index, double frame) const;
    // Input `index`'s node and its parameters at the frame rendering
    // (animated ones evaluated), for a node that reads another's settings:
    // only inside the engine's calls to computeInfo(), inputRegion() and
    // compute(). Throws if it's unconnected, or called anywhere else. The
    // cache key already covers them (they're upstream).
    InputParams inputParams(int index) const;

    // --- evaluation hooks (called by Engine) ---
    virtual ImageInfo computeInfo(const RenderContext& ctx,
                                  std::span<const ImageInfo* const> inputs) const = 0;

    virtual Box inputRegion(const RenderContext& /*ctx*/, int /*index*/,
                            const Box& outputRegion) const {
        return outputRegion;
    }

    virtual Image compute(const RenderContext& ctx, const Box& region,
                          std::span<const Image* const> inputs) const = 0;

    // Whether the engine may split this node's region into tiles. Return
    // false when each compute() call has a large fixed cost that tiling
    // would repeat (e.g. opening a file); the node then gets its whole
    // region in one call, on one thread.
    virtual bool supportsTiles() const { return true; }
    // With tiles: whether each should be a band of rows across the whole
    // region rather than a square. For nodes that get their pixels a whole
    // row at a time (Read, decoding a file by scanlines), where square
    // tiles would each decode the same rows again.
    virtual bool tilesAreRows() const { return false; }

    // The frames of input `index` this node reads to make ctx.frame.
    // Default: ctx.frame alone. A node that reads others (a frame blend, a
    // retime) lists them: the engine renders the input at each, over the
    // same region (inputRegion()), and compute() reads them with inputAt().
    // When ctx.frame isn't listed (a time offset, say), inputs[index] is
    // empty. Called with the node's parameters bound, before compute() and
    // also when working out cache keys, so it can't use inputInfo().
    // At most kMaxInputFrames per input.
    virtual std::vector<double> inputFrames(const RenderContext& ctx, int /*index*/) const { return {ctx.frame}; }
    static constexpr std::size_t kMaxInputFrames = 1000;

    // Whether this node's output can change from frame to frame by itself:
    // besides its parameters, which the engine evaluates at the frame, and
    // its inputs. When it can't, the frame stays out of its cache key, so a
    // still part of a comp (a background, say) is rendered once and its tiles
    // reused on every frame. Default true, the safe answer for a node that
    // reads ctx.frame (an OFX plugin may); nodes that never do return false.
    virtual bool dependsOnFrame() const { return true; }

    // Adds anything besides parameters and inputs that this node's output
    // depends on to its cache key. Called once per render, before compute.
    // The key covers parameters as they are at the frame rendering: a node
    // that reads them at other frames (paramAt()) adds those values here.
    // Default: nothing.
    virtual void appendHash(Hasher& /*h*/, const RenderContext& /*ctx*/) const {}

    // --- user interface ---
    // Where the node sits in a node graph editor, if it's been placed.
    // Saved in project files; never affects rendering.
    const std::optional<Vec2>& position() const { return position_; }
    void setPosition(std::optional<Vec2> p) { position_ = p; }

private:
    std::string name_;
    std::uint64_t id_;
    std::vector<Node*> inputs_;  // non-owning; the Graph owns nodes
    std::shared_ptr<const ParamMap> params_;  // never null; replaced, never modified
    std::shared_ptr<const CurveMap> curves_;  // the same
    std::optional<Vec2> position_;
};

}  // namespace puke
