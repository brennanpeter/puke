#pragma once

#include <QObject>
#include <QString>

#include <string>

namespace puke {
class Node;
}

class QLocalServer;
class QLocalSocket;

namespace pukegui {

class Document;
class Viewer;

// Lets an AI assistant work on the open project, through puke's MCP server
// (python/puke_mcp.py --gui). It listens on a local socket that only this
// user can open, and takes one JSON request per line:
//
//     {"id": 1, "method": "create_node", "params": {"type": "Grade", ...}}
//
// and answers each with one line: {"id": 1, "result": ...} or
// {"id": 1, "error": "..."}. Edits go through the Document, each as one undo
// step named "Assistant: ...", so they show in the node graph as they
// happen and the user can undo them like their own. An assistant's undo
// only undoes the assistant's own latest step.
//
// Methods (params in brackets):
//   hello                     the protocol version, the project file
//   project                   the project as project-file JSON, its file and
//                             unsaved state, a revision number (changes with
//                             every edit), the current frame, the viewed and
//                             selected nodes, and the viewer's display settings
//   create_node   [type, name?, inputs?, params?, position?]   -> {name}
//   set_params    [node, params]
//   reset_params  [node, names]
//   set_keys      [node, param, keys: [[frame, value], ...], interpolation?]
//   connect       [source, target, input?]
//   disconnect    [target, input?]
//   rename_node   [node, new_name]
//   delete_node   [node]                                        -> {users}
//   set_project   [first_frame?, last_frame?, fps?, width?, height?]
//   undo
//   show          [node?, frame?]   view and select a node, go to a frame
//   save_project  [path?]
//   load_project  [path, discard_changes?]
//   new_project   [discard_changes?]
// Parameter values are JSON as in project files. Opening or starting a
// project with unsaved changes needs discard_changes (the assistant should
// ask first).
class AssistantServer : public QObject {
    Q_OBJECT
public:
    AssistantServer(Document& doc, Viewer& viewer, QObject* parent = nullptr);
    ~AssistantServer() override;

    // Where it listens: $PUKE_SOCKET, else $XDG_RUNTIME_DIR/puke.sock, else
    // /tmp/puke-<user>.sock. The MCP server looks in the same places.
    static QString socketPath();

    // Starts or stops listening. False, with a message, if it can't (another
    // puke_gui is listening there, say).
    bool listen(QString* error = nullptr);
    void stop();
    bool listening() const;
    int clients() const { return clients_; }

    // Handles one request line and returns the answer line (without the
    // newline). Public so tests can drive it without a socket.
    std::string handle(const std::string& line);

signals:
    void statusChanged();  // listening started or stopped, a client came or went
    // The assistant made or showed this node: worth bringing into view.
    void nodeTouched(puke::Node* node);

private:
    void onConnection();
    void onReadyRead(QLocalSocket* socket);

    Document& doc_;
    Viewer& viewer_;
    QLocalServer* server_ = nullptr;
    int clients_ = 0;
    unsigned long long revision_ = 0;  // bumped by every change to the project
    std::string instance_;             // tells this run from another (revisions start again at 0)
};

}  // namespace pukegui
