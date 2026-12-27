#include "AssistantServer.h"

#include <QDateTime>
#include <QDir>
#include <QUndoStack>
#include <QLocalServer>
#include <QLocalSocket>

#include <algorithm>
#include <nlohmann/json.hpp>
#include <unistd.h>

#include "Document.h"
#include "Viewer.h"
#include "puke/color/ColorConfig.h"
#include "puke/graph/Graph.h"
#include "puke/nodes/TrackerNode.h"
#include "puke/project/Project.h"

namespace pukegui {

using Json = nlohmann::json;

namespace {

constexpr int kProtocol = 1;
constexpr const char* kPrefix = "Assistant: ";

// A request's mistake: becomes {"error": ...}.
struct Refused : std::runtime_error {
    using std::runtime_error::runtime_error;
};

const Json& need(const Json& params, const char* key) {
    auto it = params.find(key);
    if (it == params.end() || it->is_null()) throw Refused(std::string("missing '") + key + "'");
    return *it;
}

std::string str(const Json& params, const char* key) {
    const Json& j = need(params, key);
    if (!j.is_string()) throw Refused(std::string("'") + key + "' must be a string");
    return j.get<std::string>();
}

template <typename T>
std::optional<T> opt(const Json& params, const char* key) {
    auto it = params.find(key);
    if (it == params.end() || it->is_null()) return std::nullopt;
    try {
        return it->get<T>();
    } catch (const Json::exception&) {
        throw Refused(std::string("'") + key + "' has the wrong type");
    }
}

puke::Node& node(Document& doc, const std::string& name) {
    if (puke::Node* n = doc.graph().find(name)) return *n;
    std::string names;
    for (const auto& n : doc.graph().nodes()) names += (names.empty() ? "" : ", ") + n->name();
    throw Refused("no node called '" + name + "' (nodes: " + (names.empty() ? "none" : names) + ")");
}

puke::ParamValue value(const std::string& key, const Json& j) {
    return puke::paramFromJsonText(key, j.dump(), "assistant");
}

// An undo step for one request, closed however the request ends. A
// request that fails part way is rolled back, so it leaves nothing.
class Step {
public:
    Step(Document& doc, const QString& text) : doc_(doc), before_(doc.undoStack().index()) {
        doc_.beginEdit(kPrefix + text);
    }
    void done() { ok_ = true; }
    ~Step() {
        doc_.endEdit();
        QUndoStack& undo = doc_.undoStack();
        if (!ok_ && undo.index() > before_) undo.undo();
        // An empty macro still counts as a step: take it off again.
        if (ok_ && undo.index() > before_ && undo.command(undo.index() - 1)->childCount() == 0) undo.undo();
    }

private:
    Document& doc_;
    int before_;
    bool ok_ = false;
};

}  // namespace

AssistantServer::AssistantServer(Document& doc, Viewer& viewer, QObject* parent)
    : QObject(parent), doc_(doc), viewer_(viewer) {
    instance_ = std::to_string(::getpid()) + "-" + std::to_string(QDateTime::currentMSecsSinceEpoch());
    for (auto sig : {&Document::structureChanged, &Document::settingsChanged, &Document::pathChanged})
        connect(&doc_, sig, this, [this] { ++revision_; });
    connect(&doc_, &Document::paramChanged, this, [this] { ++revision_; });
    connect(&doc_, &Document::nodeMoved, this, [this] { ++revision_; });
}

AssistantServer::~AssistantServer() { stop(); }

QString AssistantServer::socketPath() {
    if (const QByteArray p = qgetenv("PUKE_SOCKET"); !p.isEmpty()) return QString::fromLocal8Bit(p);
    if (const QByteArray d = qgetenv("XDG_RUNTIME_DIR"); !d.isEmpty() && QDir(QString::fromLocal8Bit(d)).exists())
        return QString::fromLocal8Bit(d) + "/puke.sock";
    const QByteArray user = qgetenv("USER");
    return QString("/tmp/puke-%1.sock").arg(user.isEmpty() ? QString::number(::getuid()) : QString::fromLocal8Bit(user));
}

bool AssistantServer::listening() const { return server_ && server_->isListening(); }

bool AssistantServer::listen(QString* error) {
    if (listening()) return true;
    const QString path = socketPath();
    {
        // Someone already there? Then it's another puke_gui: don't take its socket.
        QLocalSocket probe;
        probe.connectToServer(path);
        if (probe.waitForConnected(200)) {
            if (error) *error = "another puke_gui is already listening at " + path;
            return false;
        }
    }
    QLocalServer::removeServer(path);  // a stale file from a crash
    server_ = new QLocalServer(this);
    server_->setSocketOptions(QLocalServer::UserAccessOption);
    if (!server_->listen(path)) {
        if (error) *error = "can't listen at " + path + ": " + server_->errorString();
        delete server_;
        server_ = nullptr;
        return false;
    }
    connect(server_, &QLocalServer::newConnection, this, &AssistantServer::onConnection);
    emit statusChanged();
    return true;
}

void AssistantServer::stop() {
    if (!server_) return;
    for (QLocalSocket* s : server_->findChildren<QLocalSocket*>()) s->disconnectFromServer();
    server_->close();
    delete server_;
    server_ = nullptr;
    clients_ = 0;
    emit statusChanged();
}

void AssistantServer::onConnection() {
    while (QLocalSocket* s = server_->nextPendingConnection()) {
        ++clients_;
        connect(s, &QLocalSocket::readyRead, this, [this, s] { onReadyRead(s); });
        connect(s, &QLocalSocket::disconnected, this, [this, s] {
            clients_ = std::max(0, clients_ - 1);
            s->deleteLater();
            emit statusChanged();
        });
        emit statusChanged();
    }
}

void AssistantServer::onReadyRead(QLocalSocket* socket) {
    while (socket->canReadLine()) {
        const QByteArray line = socket->readLine();
        const std::string answer = handle(line.trimmed().toStdString()) + "\n";
        socket->write(answer.data(), qint64(answer.size()));
    }
}

std::string AssistantServer::handle(const std::string& line) {
    Json req, res;
    try {
        req = Json::parse(line);
    } catch (const Json::exception& e) {
        return Json{{"id", nullptr}, {"error", std::string("not JSON: ") + e.what()}}.dump();
    }
    res["id"] = req.contains("id") ? req["id"] : Json(nullptr);
    try {
        const std::string method = req.value("method", "");
        const Json params = req.contains("params") && req["params"].is_object() ? req["params"] : Json::object();
        Json result = Json::object();

        if (method == "hello") {
            result = {{"app", "puke_gui"}, {"protocol", kProtocol}, {"project_file", doc_.path().toStdString()}};
        } else if (method == "project") {
            const puke::DisplaySettings d = viewer_.displaySettings();
            result = {{"json", puke::projectToJson(doc_.graph())},
                      {"file", doc_.path().isEmpty() ? Json(nullptr) : Json(doc_.path().toStdString())},
                      {"folder", doc_.settings().folder.string()},
                      {"unsaved_changes", doc_.dirty()},
                      {"revision", revision_},
                      {"instance", instance_},
                      {"frame", doc_.frame()},
                      {"viewed", doc_.viewed() ? Json(doc_.viewed()->name()) : Json(nullptr)},
                      {"selected", doc_.selected() ? Json(doc_.selected()->name()) : Json(nullptr)},
                      {"display", d.display},
                      {"view", d.view},
                      {"exposure", d.exposure}};
        } else if (method == "create_node") {
            const std::string type = str(params, "type");
            std::vector<puke::Node*> inputs;
            if (auto it = params.find("inputs"); it != params.end() && it->is_array())
                for (const Json& in : *it) inputs.push_back(in.is_null() ? nullptr : &node(doc_, in.get<std::string>()));
            puke::Node* first = inputs.empty() ? nullptr : inputs[0];
            // Where it goes: as asked, else below its first input, else right of everything.
            QPointF pos(0, 0);
            if (auto p = opt<std::vector<double>>(params, "position"); p && p->size() == 2) {
                pos = {(*p)[0], (*p)[1]};
            } else if (first && first->position()) {
                pos = {(*first->position())[0], (*first->position())[1] + 80};
            } else {
                double right = -150;
                for (const auto& n : doc_.graph().nodes())
                    if (n->position()) right = std::max(right, (*n->position())[0]);
                pos = {right + 150, 0};
            }
            Step step(doc_, QString("create %1").arg(QString::fromStdString(type)));
            puke::Node& n = doc_.createNode(type, pos, first);
            if (auto name = opt<std::string>(params, "name")) doc_.renameNode(n, *name);
            for (std::size_t i = 1; i < inputs.size(); ++i)
                if (inputs[i]) doc_.connectNodes(*inputs[i], n, int(i));
            if (auto it = params.find("params"); it != params.end() && it->is_object())
                for (const auto& [k, v] : it->items()) doc_.setParam(n, k, value(k, v));
            step.done();
            result = {{"name", n.name()}};
            emit nodeTouched(&n);
        } else if (method == "set_params") {
            puke::Node& n = node(doc_, str(params, "node"));
            const Json& ps = need(params, "params");
            if (!ps.is_object()) throw Refused("'params' must be an object");
            Step step(doc_, QString("set %1").arg(QString::fromStdString(n.name())));
            for (const auto& [k, v] : ps.items()) doc_.setParam(n, k, value(k, v));
            step.done();
        } else if (method == "reset_params") {
            puke::Node& n = node(doc_, str(params, "node"));
            Step step(doc_, QString("reset %1").arg(QString::fromStdString(n.name())));
            for (const Json& k : need(params, "names")) doc_.clearParam(n, k.get<std::string>());
            step.done();
        } else if (method == "set_keys") {
            // One parameter's keys (param, keys), or several's at once
            // (curves: {param: keys}), as one undo step.
            puke::Node& n = node(doc_, str(params, "node"));
            const auto interp = puke::Curve::parseInterp(opt<std::string>(params, "interpolation").value_or("smooth"));
            std::vector<std::pair<std::string, const Json*>> wanted;
            if (auto it = params.find("curves"); it != params.end()) {
                if (!it->is_object()) throw Refused("'curves' must be an object of parameter: keys");
                for (const auto& [k, keys] : it->items()) wanted.emplace_back(k, &keys);
            } else {
                wanted.emplace_back(str(params, "param"), &need(params, "keys"));
            }
            std::vector<std::pair<std::string, puke::Curve>> curves;
            for (const auto& [key, keys] : wanted) {
                puke::Curve c = n.curve(key) ? *n.curve(key) : puke::Curve{};
                if (!keys->is_array()) throw Refused("keys must be a list of [frame, value]");
                for (const Json& k : *keys) {
                    if (!k.is_array() || k.size() != 2 || !k[0].is_number())
                        throw Refused("each key must be [frame, value]");
                    c.setKey(k[0].get<double>(), value(key, k[1]), interp);
                }
                curves.emplace_back(key, std::move(c));
            }
            const std::string what = wanted.size() == 1 ? n.name() + "." + wanted[0].first : n.name();
            Step step(doc_, QString("animate %1").arg(QString::fromStdString(what)));
            for (auto& [key, c] : curves) doc_.editCurve(n, key, std::move(c), QString("Animate %1").arg(QString::fromStdString(key)));
            step.done();
        } else if (method == "import_camera") {
            double right = -150;
            for (const auto& n : doc_.graph().nodes())
                if (n->position()) right = std::max(right, (*n->position())[0]);
            Step step(doc_, "import a camera");
            puke::Node& cam = doc_.importCamera(str(params, "path"), QPointF(right + 150, 0));
            if (auto name = opt<std::string>(params, "name")) doc_.renameNode(cam, *name);
            step.done();
            result = {{"name", cam.name()}};
            emit nodeTouched(&cam);
        } else if (method == "make_corner_pin") {
            puke::Node& t = node(doc_, str(params, "tracker"));
            const auto* tracker = dynamic_cast<const puke::TrackingNode*>(&t);
            if (!tracker) throw Refused(t.name() + " isn't a Tracker or PlanarTracker");
            Step step(doc_, QString("make a CornerPin from %1").arg(QString::fromStdString(t.name())));
            puke::Node& pin = doc_.cornerPinFromTracker(*tracker);
            if (auto name = opt<std::string>(params, "name")) doc_.renameNode(pin, *name);
            step.done();
            result = {{"name", pin.name()}};
            emit nodeTouched(&pin);
        } else if (method == "connect") {
            puke::Node& src = node(doc_, str(params, "source"));
            puke::Node& dst = node(doc_, str(params, "target"));
            Step step(doc_, QString("connect %1").arg(QString::fromStdString(dst.name())));
            doc_.connectNodes(src, dst, opt<int>(params, "input").value_or(0));
            step.done();
        } else if (method == "disconnect") {
            puke::Node& dst = node(doc_, str(params, "target"));
            Step step(doc_, QString("disconnect %1").arg(QString::fromStdString(dst.name())));
            doc_.disconnect(dst, opt<int>(params, "input").value_or(0));
            step.done();
        } else if (method == "rename_node") {
            puke::Node& n = node(doc_, str(params, "node"));
            Step step(doc_, QString("rename %1").arg(QString::fromStdString(n.name())));
            doc_.renameNode(n, str(params, "new_name"));
            step.done();
        } else if (method == "delete_node") {
            puke::Node& n = node(doc_, str(params, "node"));
            Json users = Json::array();
            for (puke::Node* u : doc_.graph().consumers(n)) users.push_back(u->name());
            Step step(doc_, QString("delete %1").arg(QString::fromStdString(n.name())));
            doc_.removeNode(n);
            step.done();
            result = {{"users", users}};
        } else if (method == "set_project") {
            puke::ProjectSettings s = doc_.settings();
            if (auto v = opt<int>(params, "first_frame")) s.firstFrame = *v;
            if (auto v = opt<int>(params, "last_frame")) s.lastFrame = *v;
            if (auto v = opt<double>(params, "fps")) s.fps = *v;
            if (auto v = opt<int>(params, "width")) s.format.width = *v;
            if (auto v = opt<int>(params, "height")) s.format.height = *v;
            if (auto v = opt<std::string>(params, "float_colorspace")) {
                if (!puke::ColorConfig::current()->has(*v)) throw Refused("no color space '" + *v + "' in the OCIO config");
                s.floatColorSpace = *v;
            }
            if (s.lastFrame < s.firstFrame) throw Refused("the last frame is before the first");
            if (s.format.width <= 0 || s.format.height <= 0 || s.fps <= 0)
                throw Refused("the format and fps must be more than 0");
            Step step(doc_, "project settings");
            doc_.setSettings(s);
            step.done();
        } else if (method == "undo") {
            QUndoStack& undo = doc_.undoStack();
            if (!undo.canUndo()) throw Refused("nothing to undo");
            if (!undo.undoText().startsWith(kPrefix))
                throw Refused("the latest edit is the user's (\"" + undo.undoText().toStdString() +
                              "\"), not yours: ask them to undo it if it should go");
            const std::string text = undo.undoText().toStdString();
            undo.undo();
            result = {{"undone", text}};
        } else if (method == "show") {
            if (auto name = opt<std::string>(params, "node")) {
                puke::Node& n = node(doc_, *name);
                doc_.setSelected(&n);
                doc_.setViewed(&n);
                emit nodeTouched(&n);
            }
            if (auto f = opt<int>(params, "frame")) doc_.setFrame(*f);
        } else if (method == "save_project") {
            const QString path = opt<std::string>(params, "path") ? QString::fromStdString(*opt<std::string>(params, "path"))
                                                                  : doc_.path();
            if (path.isEmpty()) throw Refused("the project has no file yet: give a path ending in .puke");
            QString error;
            if (!doc_.save(path, &error)) throw Refused(error.toStdString());
            result = {{"file", path.toStdString()}};
        } else if (method == "load_project" || method == "new_project") {
            if (doc_.dirty() && !opt<bool>(params, "discard_changes").value_or(false))
                throw Refused("the open project has unsaved changes: ask the user whether to save or discard them "
                              "(then save_project, or pass discard_changes)");
            if (method == "new_project") {
                doc_.newDocument();
            } else {
                QString error;
                if (!doc_.load(QString::fromStdString(str(params, "path")), &error)) throw Refused(error.toStdString());
            }
        } else {
            throw Refused("unknown method '" + method + "'");
        }
        res["result"] = result;
    } catch (const std::exception& e) {  // Refused, puke::Error, a JSON type mismatch
        res["error"] = e.what();
    }
    return res.dump();
}

}  // namespace pukegui
