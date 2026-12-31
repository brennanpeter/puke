// Drives the real puke_gui window offscreen (QT_QPA_PLATFORM=offscreen):
// creating and connecting nodes, editing parameters through the properties
// panel, the viewer's pixels, saving and loading.
//
// With PUKE_GUI_SCREENSHOT=path.png set, saves a picture of the window at
// the end.

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QGraphicsItem>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QLabel>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QStatusBar>
#include <QToolButton>
#include <QKeySequenceEdit>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QUndoStack>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>

#include "Document.h"
#include "ReadWatcher.h"
#include "Shortcuts.h"
#include "MainWindow.h"
#include "NodeGraphView.h"
#include "ParamInteractWidget.h"
#include <QLocalSocket>
#include <nlohmann/json.hpp>
#include "AssistantServer.h"
#include "CurveEditor.h"
#include "ProjectSettingsDialog.h"
#include <QMimeData>
#include <QUrl>
#include <QDropEvent>
#include "PropertiesPanel.h"
#include "puke/color/ColorConfig.h"
#include "RenderDialog.h"
#include "RotoTool.h"
#include "TestUtil.h"
#include "Timeline.h"
#include "CornerPinTool.h"
#include "TransformTool.h"
#include "TrackerTool.h"
#include "Viewer.h"
#include "puke/core/Path.h"
#include "puke/engine/Engine.h"
#include "puke/nodes/Registry.h"
#include "puke/nodes/TransformNode.h"
#include "puke/project/Project.h"

using namespace pukegui;
namespace fs = std::filesystem;

namespace {

// Project settings apart from the folder (which is wherever the file is).
puke::ProjectSettings withoutFolder(puke::ProjectSettings s) {
    s.folder.clear();
    return s;
}

// Runs the event loop until `done` or the timeout.
bool waitFor(const std::function<bool()>& done, int ms = 10000) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > ms) return false;
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return true;
}

// Runs the event loop for `ms`.
void runEventsFor(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 10);
}

// Waits for the viewer to show the result of everything asked so far.
bool waitForRender(Viewer& viewer) {
    int count = 0;
    bool ok = false;
    auto conn = QObject::connect(&viewer, &Viewer::renderFinished, [&](bool good) {
        ++count;
        ok = good;
    });
    viewer.requestRender();  // a fresh request; earlier ones are dropped
    const bool arrived = waitFor([&] { return count > 0; });
    QApplication::processEvents();
    QObject::disconnect(conn);
    return arrived && ok;
}

template <typename T>
T* find(QWidget& root, const QString& name) {
    return root.findChild<T*>(name);
}

// The n-th widget of type T inside the properties row for `param`.
template <typename T>
T* paramWidget(MainWindow& w, const char* param, int n = 0) {
    QWidget* row = find<QWidget>(w.properties(), QString("param_") + param);
    if (!row) return nullptr;
    const auto all = row->findChildren<T*>();
    return n < all.size() ? all[n] : nullptr;
}

// A pixel's working-space value in the viewer. A frame shown from the cache
// gets those values a moment later (only pictures are cached): wait for them.
float viewerPixel(Viewer& v, int x, int y, int c) {
    waitFor([&] { return v.canvas()->result().working != nullptr; });
    const auto& w = v.canvas()->result().working;
    return w ? w->at(x, y, c) : std::nanf("");
}

float plate(int x, int y, int c) { return c == 3 ? 1.0f : 0.004f * x + 0.006f * y + 0.2f * c; }

}  // namespace

int main(int argc, char** argv) {
    // Settings (keyboard shortcuts) in a folder of the test's, never the user's.
    const fs::path config = fs::current_path() / "test_gui_config";
    fs::remove_all(config);
    qputenv("XDG_CONFIG_HOME", QByteArray::fromStdString(config.string()));
    QApplication app(argc, argv);
    applyTheme();
    const fs::path dir = fs::current_path() / "test_gui_tmp";
    fs::remove_all(dir);
    fs::create_directories(dir);
    test::ExrOptions o;
    o.dataWindow = o.displayWindow = {0, 0, 160, 90};
    test::writeImage((dir / "plate.exr").string(), o, plate);
    for (int f = 1001; f <= 1003; ++f)  // a short sequence: each frame a different flat value
        test::writeImage((dir / ("seq." + std::to_string(f) + ".exr")).string(), o,
                         [f](int, int, int c) { return c == 3 ? 1.0f : 0.1f * (f - 1000); });

    MainWindow w;
    w.resize(1400, 900);
    w.show();
    Document& doc = w.document();
    Viewer& viewer = w.viewer();
    // Off for the checks that count renders or cached frames; its own
    // section below turns it on.
    CHECK(viewer.cacheAhead());
    viewer.setCacheAhead(false);
    QApplication::processEvents();

    try {
        // --- A Read, viewed: the viewer shows exactly what the engine renders.
        puke::Node& read = doc.createNode("Read", {0, 0});
        doc.setParam(read, "file", (dir / "plate.exr").string());
        doc.setViewed(&read);
        CHECK(waitForRender(viewer));
        CHECK(viewer.canvas()->result().displayWindow == (puke::Box{0, 0, 160, 90}));
        CHECK(std::fabs(viewerPixel(viewer, 10, 20, 1) - plate(10, 20, 1)) < 1e-6f);
        CHECK(!viewer.canvas()->result().image.isNull());
        CHECK(w.windowTitle().startsWith("untitled*"));

        // --- A Grade, created with the Read selected: connected below it.
        puke::Node& grade = doc.createNode("Grade", {0, 90}, &read);
        CHECK(grade.input(0) == &read && doc.selected() == &grade);
        doc.setViewed(&grade);
        CHECK(waitForRender(viewer));

        // Edit through the properties panel, as a user would.
        auto* mulR = paramWidget<QDoubleSpinBox>(w, "multiply", 0);
        CHECK(mulR != nullptr);
        if (mulR) mulR->setValue(2.0);
        CHECK(grade.hasParam("multiply"));
        CHECK(waitForRender(viewer));
        CHECK(std::fabs(viewerPixel(viewer, 10, 20, 0) - 2 * plate(10, 20, 0)) < 1e-5f);
        CHECK(std::fabs(viewerPixel(viewer, 10, 20, 1) - plate(10, 20, 1)) < 1e-5f);  // only R

        auto* channels = paramWidget<QComboBox>(w, "channels");
        CHECK(channels && channels->currentText() == "rgb");
        if (channels) {
            channels->setCurrentText("rgba");
            emit channels->activated(channels->currentIndex());
        }
        CHECK(grade.hasParam("channels") && std::get<std::string>(grade.params().at("channels")) == "rgba");

        auto* reset = find<QToolButton>(w, "reset_multiply");
        CHECK(reset && reset->isEnabled());
        if (reset) reset->click();
        CHECK(!grade.hasParam("multiply"));
        CHECK(waitForRender(viewer));
        CHECK(std::fabs(viewerPixel(viewer, 10, 20, 0) - plate(10, 20, 0)) < 1e-5f);

        // --- Dragging up or down on a number box changes it, one step of its
        // arrows every 4 pixels (Shift: ten times finer), as one undo step.
        {
            auto drag = [](QAbstractSpinBox* box, std::initializer_list<QPoint> path,
                           Qt::KeyboardModifiers mods = Qt::NoModifier) {
                QLineEdit* edit = box->findChild<QLineEdit*>();
                auto send = [&](QEvent::Type t, QPoint p, Qt::MouseButtons held) {
                    QMouseEvent e(t, QPointF(p), QPointF(edit->mapToGlobal(p)), Qt::LeftButton, held, mods);
                    QApplication::sendEvent(edit, &e);
                };
                const QPoint start(20, 10);
                send(QEvent::MouseButtonPress, start, Qt::LeftButton);
                for (QPoint p : path) send(QEvent::MouseMove, start + p, Qt::LeftButton);
                send(QEvent::MouseButtonRelease, start + *(path.end() - 1), Qt::NoButton);
            };
            auto* red = paramWidget<QDoubleSpinBox>(w, "multiply", 0);
            CHECK(red != nullptr);
            if (red) {
                const double step = red->singleStep(), before = red->value();
                const int steps = doc.undoStack().index();
                // Not until it's clearly moving up or down (3 pixels), then from there.
                drag(red, {{0, -2}, {0, -5}, {0, -45}});
                CHECK(std::fabs(red->value() - (before + 10 * step)) < 1e-9);
                CHECK(grade.hasParam("multiply") && doc.undoStack().index() == steps + 1);
                drag(red, {{0, -5}, {0, 35}}, Qt::ShiftModifier);  // down 40 pixels, finely
                CHECK(std::fabs(red->value() - (before + 9 * step)) < 1e-9);
                drag(red, {{30, -2}, {60, -4}});  // sideways: selecting text, not changing it
                CHECK(std::fabs(red->value() - (before + 9 * step)) < 1e-9);
                // Straight after, the same parameter again: still the one step,
                // as for a slider.
                CHECK(doc.undoStack().index() == steps + 1);
                doc.undoStack().undo();
                CHECK(!grade.hasParam("multiply") && doc.undoStack().index() == steps);
            }
            // Whole numbers too.
            puke::Node& tracker = doc.createNode("PlanarTracker", {300, 0});
            doc.setSelected(&tracker);
            auto* reference = paramWidget<QSpinBox>(w, "reference_frame");
            CHECK(reference != nullptr);
            if (reference) {
                const int before = reference->value();
                drag(reference, {{0, -5}, {0, -25}});
                CHECK(reference->value() == before + 5 && tracker.numberParam("reference_frame", 0) == before + 5);
            }
            doc.removeNodes({&tracker});
            doc.setSelected(&grade);
        }

        // --- Transform pivots at the middle of its input's frame.
        puke::Node& xf = doc.createNode("Transform", {0, 180}, &grade);
        CHECK((std::get<puke::Vec2>(xf.params().at("center")) == puke::Vec2{80, 45}));

        // --- A FrameHold holds the frame the user is on (undone after).
        {
            const int was = doc.frame();
            doc.setFrame(7);
            puke::Node& hold = doc.createNode("FrameHold", {200, 180}, &grade);
            CHECK(hold.hasParam("frame") && hold.numberParam("frame", 0) == 7);
            doc.undoStack().undo();
            CHECK(!doc.graph().find("FrameHold1"));
            // So does a VectorWarp's reference frame: paint is made on the frame you're on.
            puke::Node& warp = doc.createNode("VectorWarp", {200, 180}, &grade);
            CHECK(warp.numberParam("reference_frame", 0) == 7);
            doc.undoStack().undo();
            doc.setFrame(was);
        }

        // --- Left and Right step frames in the node graph and curve editor
        // too, as in the viewer; the properties keep their arrow keys.
        {
            auto frameKey = [](QWidget& place, Qt::Key key) -> QAction* {
                for (QAction* a : place.actions())
                    if (a->shortcut() == QKeySequence(key) && a->shortcutContext() == Qt::WidgetWithChildrenShortcut)
                        return a;
                return nullptr;
            };
            const puke::ProjectSettings before = doc.settings();
            const int was = doc.frame(), first = 1;
            puke::ProjectSettings range = before;
            range.firstFrame = first, range.lastFrame = 10;
            doc.setSettings(range);
            doc.setFrame(first);
            for (QWidget* place : {static_cast<QWidget*>(&w.graphView()), static_cast<QWidget*>(&w.curveEditor())}) {
                QAction* next = frameKey(*place, Qt::Key_Right);
                QAction* previous = frameKey(*place, Qt::Key_Left);
                CHECK(next && previous);
                if (next && previous) {
                    next->trigger();
                    CHECK(doc.frame() == first + 1);
                    previous->trigger();
                    CHECK(doc.frame() == first);
                }
            }
            doc.undoStack().undo();  // the frame range
            CHECK(doc.settings().lastFrame == before.lastFrame);
            doc.setFrame(was);
            CHECK(!frameKey(w.properties(), Qt::Key_Right) && !frameKey(w.properties(), Qt::Key_Left));
        }

        // --- Keyboard shortcuts: the menus' actions with their defaults, the
        // user's own saved per user, and clashes where both act.
        {
            Shortcuts& keys = w.shortcuts();
            CHECK(Shortcuts::settingsFile().startsWith(QString::fromStdString(config.string())));
            const auto& entries = keys.entries();
            auto entry = [&](const QString& id) {
                for (int i = 0; i < int(entries.size()); ++i)
                    if (entries[i].id == id) return i;
                return -1;
            };
            const int create = entry("Nodes > Create..."), duplicate = entry("Edit > Duplicate"),
                      fitGraph = entry("View > Fit node graph"), fitViewer = entry("View > Fit viewer"),
                      save = entry("File > Save"), grade = entry("Nodes > Grade");
            CHECK(create >= 0 && duplicate >= 0 && fitGraph >= 0 && fitViewer >= 0 && save >= 0 && grade >= 0);
            if (create >= 0 && duplicate >= 0 && fitGraph >= 0 && fitViewer >= 0 && save >= 0 && grade >= 0) {
                CHECK(entries[create].defaults == KeyList{QKeySequence(Qt::Key_Tab)});
                CHECK(entries[grade].defaults.isEmpty());
                std::vector<KeyList> now;
                for (const auto& e : entries) now.push_back(e.action->shortcuts());
                // F fits the node graph or the viewer, wherever it's pressed: no clash.
                CHECK(keys.clashes(fitGraph, QKeySequence(Qt::Key_F), now).empty());
                // In the same place (the node graph), or anywhere (Save's): a clash.
                std::vector<KeyList> edited = now;
                edited[duplicate] = {QKeySequence(Qt::Key_Tab)};
                CHECK(keys.clashes(duplicate, QKeySequence(Qt::Key_Tab), edited) == std::vector<int>{create});
                edited[duplicate] = {QKeySequence(QKeySequence::Save)};
                CHECK(keys.clashes(duplicate, QKeySequence(QKeySequence::Save), edited) == std::vector<int>{save});

                // The dialog: G for Grade, and a clash shown.
                {
                    ShortcutsDialog dialog(keys, &w);
                    auto* table = dialog.findChild<QTableWidget*>("shortcutsTable");
                    auto* edit = dialog.findChild<QKeySequenceEdit*>("shortcutEdit");
                    auto* clash = dialog.findChild<QLabel*>("shortcutClash");
                    CHECK(table && edit && clash && table->rowCount() == int(entries.size()));
                    if (table && edit && clash) {
                        table->selectRow(grade);
                        edit->setKeySequence(QKeySequence(Qt::Key_G));
                        CHECK(table->item(grade, 1)->text() == "G" && clash->text().isEmpty());
                        table->selectRow(duplicate);
                        edit->setKeySequence(QKeySequence(Qt::Key_F2));  // Rename's, in the node graph
                        CHECK(clash->text().contains("Edit > Rename..."));
                        dialog.findChild<QPushButton*>("shortcutDefault")->click();
                        CHECK(clash->text().isEmpty() && table->item(duplicate, 1)->text() ==
                                                             QKeySequence(Qt::CTRL | Qt::Key_D).toString(QKeySequence::NativeText));
                        dialog.accept();
                    }
                }
                CHECK(entries[grade].action->shortcuts() == KeyList{QKeySequence(Qt::Key_G)});
                // Pressing it makes a Grade.
                const std::size_t before = doc.graph().nodes().size();
                w.graphView().setFocus();
                QKeyEvent g(QEvent::KeyPress, Qt::Key_G, Qt::NoModifier, "g");
                QApplication::sendEvent(&w.graphView(), &g);
                CHECK(doc.graph().nodes().size() == before + 1);
                doc.undoStack().undo();
                // Saved, and only what isn't a default: loaded again.
                {
                    QSettings saved("puke", "puke");
                    saved.beginGroup("shortcuts");
                    CHECK(saved.childKeys() == QStringList{"Nodes > Grade"});
                }
                entries[grade].action->setShortcuts({});
                keys.load();
                CHECK(entries[grade].action->shortcuts() == KeyList{QKeySequence(Qt::Key_G)});
                // Cleared is saved as no key, not the default.
                std::vector<KeyList> cleared = now;
                cleared[create] = {};
                keys.apply(cleared);
                entries[create].action->setShortcut(QKeySequence(Qt::Key_Tab));
                keys.load();
                CHECK(entries[create].action->shortcuts().isEmpty());
                // Reset All: every default back, nothing saved.
                {
                    ShortcutsDialog dialog(keys, &w);
                    dialog.findChild<QPushButton*>("shortcutsResetAll")->click();
                    dialog.accept();
                }
                CHECK(entries[create].action->shortcuts() == KeyList{QKeySequence(Qt::Key_Tab)});
                CHECK(entries[grade].action->shortcuts().isEmpty());
                QSettings saved("puke", "puke");
                saved.beginGroup("shortcuts");
                CHECK(saved.childKeys().isEmpty());
            }
        }

        // --- The Tab search creates a node connected to the selection.
        doc.setSelected(&xf);
        w.graphView().setFocus();
        QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
        QApplication::sendEvent(&w.graphView(), &tab);
        QWidget* popup = nullptr;
        CHECK(waitFor([&] { return (popup = w.graphView().findChild<QWidget*>("createNodePopup")) != nullptr; }));
        if (popup) {
            auto* edit = popup->findChild<QLineEdit*>();
            auto* list = popup->findChild<QListWidget*>();
            CHECK(list && list->count() >= 6);
            edit->setText("merg");
            emit edit->returnPressed();
        }
        puke::Node* merge = doc.graph().find("Merge1");
        CHECK(merge && merge->input(0) == &xf);

        // --- Errors show in the viewer instead of a picture.
        puke::Node& lonely = doc.createNode("Grade", {300, 0});
        doc.setViewed(&lonely);
        CHECK(!waitForRender(viewer));
        CHECK(viewer.canvas()->result().error.contains("Grade2: input 0 is not connected"));
        doc.removeNode(lonely);
        CHECK(doc.viewed() == nullptr && !waitForRender(viewer));

        // --- Editing while the viewer renders: only the last edit counts.
        doc.connectNodes(read, *merge, 1);
        doc.setViewed(merge);
        merge->setParam("operation", std::string("plus"));
        for (int i = 0; i < 50; ++i) doc.setParam(grade, "multiply", 1.0 + i);
        CHECK(waitForRender(viewer));
        puke::Engine e;
        const puke::Image expected = e.render(*merge, {}, {0, 0, 160, 90});
        CHECK(std::fabs(viewerPixel(viewer, 30, 40, 2) - expected.at(30, 40, 2)) < 1e-5f);

        // --- An OFX plugin: its parameters come from the plugin.
        puke::Node& gain = doc.createNode("ofx:org.puke.test.Gain", {0, 360}, merge);
        CHECK(gain.name() == "Gain1");
        CHECK(paramWidget<QDoubleSpinBox>(w, "gain") != nullptr);
        CHECK(paramWidget<QComboBox>(w, "mode") != nullptr);
        doc.setViewed(&gain);
        CHECK(waitForRender(viewer));

        // --- Save, then open it again.
        const QString path = QString::fromStdString((dir / "shot.puke").string());
        QString error;
        CHECK(doc.save(path, &error));
        CHECK(!doc.dirty() && w.windowTitle() == "shot.puke - puke");
        doc.newDocument();
        CHECK(doc.graph().nodes().empty() && doc.viewed() == nullptr);
        CHECK(w.openProject(path));
        CHECK(doc.graph().nodes().size() == 5);  // Read, Grade, Transform, Merge, Gain
        CHECK(doc.graph().find("Merge1")->input(1) == doc.graph().find("Read1"));
        CHECK((doc.graph().find("Grade1")->position() == puke::Vec2{0, 90}));
        CHECK(doc.viewed() == doc.graph().find("Gain1"));
        CHECK(waitForRender(viewer));

        // --- Relative file paths are taken from the project's folder.
        {
            CHECK(doc.settings().folder == dir);
            puke::Node& rel = doc.createNode("Read", {300, 0});
            doc.setReadFile(rel, "seq.####.exr", false);  // found there, and kept relative
            CHECK(rel.param<std::string>("file") == "seq.####.exr");
            CHECK(rel.numberParam("first", 0) == 1001 && rel.numberParam("last", 0) == 1003);
            puke::Engine e;
            CHECK(std::fabs(e.render(rel, doc.settings().context(1002), {0, 0, 4, 4}).at(1, 1, 0) - 0.2f) < 1e-3f);

            // Save As somewhere else moves the folder; undo doesn't move it back.
            puke::ProjectSettings s = doc.settings();
            s.fps = 25;
            doc.setSettings(s);
            fs::create_directories(dir / "sub");
            QString error;
            CHECK(doc.save(QString::fromStdString((dir / "sub/moved.puke").string()), &error));
            CHECK(doc.settings().folder == dir / "sub");
            doc.undoStack().undo();
            CHECK(doc.settings().fps == 24 && doc.settings().folder == dir / "sub");
            bool threw = false;  // seq.####.exr isn't in sub/
            try {
                e.render(rel, doc.settings().context(1002), {0, 0, 4, 4});
            } catch (const puke::Error&) {
                threw = true;
            }
            CHECK(threw);
            CHECK(w.openProject(path));  // back to the project as saved
        }

        // --- Undo and redo: every kind of edit, back to the saved project
        // exactly, then forward again exactly.
        {
            QUndoStack& undo = doc.undoStack();
            CHECK(!doc.dirty() && undo.count() == 0);  // loading starts a fresh history
            const std::string saved = puke::projectToJson(doc.graph());
            puke::Node& g1 = *doc.graph().find("Grade1");
            puke::Node& m1 = *doc.graph().find("Merge1");
            puke::Node& r1 = *doc.graph().find("Read1");

            for (int i = 0; i < 20; ++i) doc.setParam(g1, "mix", 0.05 * i);  // a slider drag...
            CHECK(undo.count() == 1);                                         // ...is one step
            doc.clearParam(g1, "multiply");
            doc.renameNode(g1, "Hero");
            CHECK_THROWS(doc.renameNode(g1, "Read1"), "a node named 'Read1' already exists");
            doc.moveNodes({{&g1, QPointF(300, 90)}, {&r1, QPointF(300, 0)}});
            doc.disconnect(m1, 1);
            CHECK_THROWS(doc.connectNodes(*doc.graph().find("Gain1"), r1, 0), "Read1");  // a cycle, and Read has no inputs
            puke::Node& extra = doc.createNode("ColorSpace", {500, 0}, &m1);
            doc.setParam(extra, "out", std::string("ACEScct"));
            doc.setViewed(&g1);
            doc.removeNodes({&g1, doc.graph().find("Transform1")});  // viewed, mid-chain
            CHECK(doc.graph().nodes().size() == 4 && doc.viewed() == nullptr);
            CHECK(doc.dirty());
            const std::string edited = puke::projectToJson(doc.graph());

            const int steps = undo.count();
            CHECK(steps == 8);
            while (undo.canUndo()) undo.undo();
            CHECK(puke::projectToJson(doc.graph()) == saved);
            CHECK(!doc.dirty() && doc.viewed() == doc.graph().find("Grade1"));  // the deleted, viewed node is back
            CHECK(doc.graph().find("Transform1")->input(0) == doc.graph().find("Grade1"));
            CHECK(waitForRender(viewer));
            while (undo.canRedo()) undo.redo();
            CHECK(puke::projectToJson(doc.graph()) == edited);
            while (undo.canUndo()) undo.undo();
            CHECK(puke::projectToJson(doc.graph()) == saved);

            // A new edit after undoing drops the redo history, as usual.
            doc.setParam(*doc.graph().find("Grade1"), "mix", 0.5);
            CHECK(!undo.canRedo());
            undo.undo();
            CHECK(!doc.dirty());
        }

        // --- Copy and paste, duplicate, rename, backdrops.
        {
            QUndoStack& undo = doc.undoStack();
            NodeGraphView& gv = w.graphView();
            auto find = [&](const char* n) { return doc.graph().find(n); };
            puke::Node& g1 = *find("Grade1");
            puke::Node& x1 = *find("Transform1");
            const std::string saved = puke::projectToJson(doc.graph());

            // Two connected nodes, pasted: renamed, still connected to each
            // other, but not to Read1, which wasn't copied.
            const auto pasted = doc.pasteNodes(doc.copyNodes({&x1, &g1}), {200, 10});
            CHECK(pasted.size() == 2 && pasted[0]->name() == "Grade2" && pasted[1]->name() == "Transform2");
            CHECK(pasted[1]->input(0) == pasted[0] && pasted[0]->input(0) == nullptr);
            CHECK(pasted[0]->params() == g1.params());
            CHECK((pasted[0]->position() == puke::Vec2{200, 100}));
            CHECK(undo.count() == 1);
            undo.undo();
            CHECK(puke::projectToJson(doc.graph()) == saved);
            CHECK_THROWS(doc.pasteNodes("not a project", {}), "pasted nodes");
            CHECK(undo.count() == 1);  // nothing recorded

            // Through the view and the clipboard.
            gv.selectNodes({&g1});
            gv.copySelection();
            CHECK(QGuiApplication::clipboard()->text().contains("\"Grade1\""));
            gv.paste();
            CHECK(find("Grade2") && doc.selected() == find("Grade2"));
            CHECK(gv.selectedNodes() == std::vector<puke::Node*>{find("Grade2")});
            gv.duplicateSelection();
            CHECK(find("Grade3") && doc.selected() == find("Grade3"));
            gv.cutSelection();
            CHECK(!find("Grade3") && QGuiApplication::clipboard()->text().contains("Grade3"));
            gv.paste();  // back, under its own name again
            CHECK(find("Grade3"));

            // Rename through the properties panel's name field.
            gv.selectNodes({&g1});
            QApplication::processEvents();
            auto* name = w.findChild<QLineEdit*>("nodeName");
            CHECK(name && name->text() == "Grade1");
            if (name) {
                name->setText("Hero");
                emit name->editingFinished();
            }
            CHECK(waitFor([&] { return g1.name() == "Hero"; }));
            CHECK(x1.input(0) == &g1);

            // A backdrop around two nodes: sized to hold them.
            doc.removeNodes({find("Grade2"), find("Grade3")});  // the copies, out of the way
            puke::Node& read1 = *find("Read1");
            gv.selectNodes({&read1, &g1});
            CHECK(gv.selectedNodes().size() == 2);
            const int stepsBefore = undo.count();
            gv.createAt("Backdrop", {});
            puke::Node* bd = find("Backdrop1");
            CHECK(bd && undo.count() == stepsBefore + 1);
            if (bd) {
                const puke::Vec2 at = *bd->position(), size = bd->vec2Param("size", {});
                for (puke::Node* n : {&read1, &g1}) {
                    const puke::Vec2 p = *n->position();
                    CHECK(p[0] > at[0] && p[0] < at[0] + size[0] && p[1] > at[1] && p[1] < at[1] + size[1]);
                }

                // Dragging it by its title bar carries the nodes on it, as
                // one undo step.
                gv.resetTransform();
                gv.centerOn(at[0] + size[0] / 2, at[1] + size[1] / 2);
                QApplication::processEvents();
                QWidget* vp = gv.viewport();
                auto mouse = [&](QEvent::Type t, QPointF scene, Qt::MouseButtons held) {
                    const QPoint p = gv.mapFromScene(scene);
                    QMouseEvent e(t, QPointF(p), QPointF(vp->mapToGlobal(p)), Qt::LeftButton, held, Qt::NoModifier);
                    QApplication::sendEvent(vp, &e);
                };
                gv.selectNodes({});
                const QPointF grab(at[0] + 30, at[1] + 10);
                const puke::Vec2 heroBefore = *g1.position();
                const int s0 = undo.count();
                mouse(QEvent::MouseButtonPress, grab, Qt::LeftButton);
                mouse(QEvent::MouseMove, grab + QPointF(20, 10), Qt::LeftButton);
                mouse(QEvent::MouseMove, grab + QPointF(60, 40), Qt::LeftButton);
                mouse(QEvent::MouseButtonRelease, grab + QPointF(60, 40), Qt::NoButton);
                CHECK((*bd->position() == puke::Vec2{at[0] + 60, at[1] + 40}));
                CHECK((*g1.position() == puke::Vec2{heroBefore[0] + 60, heroBefore[1] + 40}));
                CHECK(undo.count() == s0 + 1);

                // Its bottom-right corner resizes it.
                const QPointF corner(at[0] + 60 + size[0] - 4, at[1] + 40 + size[1] - 4);
                gv.centerOn(corner);
                QApplication::processEvents();
                mouse(QEvent::MouseButtonPress, corner, Qt::LeftButton);
                mouse(QEvent::MouseMove, corner + QPointF(50, 30), Qt::LeftButton);
                mouse(QEvent::MouseButtonRelease, corner + QPointF(50, 30), Qt::NoButton);
                CHECK((bd->vec2Param("size", {}) == puke::Vec2{size[0] + 50, size[1] + 30}));
                CHECK((*g1.position() == puke::Vec2{heroBefore[0] + 60, heroBefore[1] + 40}));  // nodes stay
                CHECK(undo.count() == s0 + 2);
            }

            while (undo.canUndo()) undo.undo();
            CHECK(puke::projectToJson(doc.graph()) == saved);
        }

        // --- Frame range, the timeline, playback and the viewer's frame cache.
        {
            QUndoStack& undo = doc.undoStack();
            Timeline& tl = w.timeline();
            const int steps0 = undo.index();
            puke::Node& seq = doc.createNode("Read", {400, 0});
            doc.setParam(seq, "file", (dir / "seq.####.exr").string());
            doc.setViewed(&seq);

            // The range, through the timeline's fields: undoable project edits.
            auto* first = find<QSpinBox>(tl, "timelineFirst");
            auto* last = find<QSpinBox>(tl, "timelineLast");
            CHECK(first && last);
            last->setValue(1003);
            first->setValue(1001);
            CHECK((withoutFolder(doc.settings()) == puke::ProjectSettings{1001, 1003, 24}));
            CHECK(undo.index() == steps0 + 4);
            first->setValue(1005);  // past the last: the last follows
            CHECK((withoutFolder(doc.settings()) == puke::ProjectSettings{1005, 1005, 24}));
            undo.undo();
            CHECK((withoutFolder(doc.settings()) == puke::ProjectSettings{1001, 1003, 24}) && first->value() == 1001);

            tl.goToStart();
            CHECK(doc.frame() == 1001 && find<QSpinBox>(tl, "timelineFrame")->value() == 1001);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            CHECK(std::fabs(viewerPixel(viewer, 5, 5, 0) - 0.1f) < 1e-6f);

            // Playback shows every frame in order, wrapping, and leaves them
            // all cached.
            std::vector<int> shown;
            auto conn = QObject::connect(&doc, &Document::frameChanged, [&](int f) { shown.push_back(f); });
            tl.play();
            CHECK(tl.playing());
            CHECK(waitFor([&] { return shown.size() >= 5; }));
            tl.stop();
            QObject::disconnect(conn);
            CHECK(shown.size() >= 5 && shown[0] == 1002 && shown[1] == 1003 && shown[2] == 1001 && shown[3] == 1002);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            CHECK((viewer.cachedFrames() == std::vector<int>{1001, 1002, 1003}));

            // A cached frame shows at once: its picture. Only pictures are
            // cached, so its working-space pixels (for the readout) come
            // from rendering it again, once it stays on screen.
            doc.setFrame(1003);
            CHECK(!viewer.busy() && !viewer.canvas()->result().image.isNull());
            CHECK(!viewer.canvas()->result().working);
            CHECK(std::fabs(viewerPixel(viewer, 5, 5, 0) - 0.3f) < 1e-6f);
            CHECK(viewer.isCached(1003));
            // Not while playing: frames that follow each other quickly
            // aren't rendered again.
            {
                int renders = 0;
                auto counting = QObject::connect(&viewer, &Viewer::renderFinished, [&] { ++renders; });
                for (int f : {1001, 1002, 1003, 1001, 1002, 1003}) {
                    doc.setFrame(f);
                    runEventsFor(40);  // 25 fps
                }
                const int whilePlaying = renders;
                CHECK(whilePlaying == 6);  // each shown from the cache, none rendered
                CHECK(waitFor([&] { return viewer.canvas()->result().working != nullptr; }));  // stopped: rendered
                QObject::disconnect(counting);
            }
            tl.step(1);  // wraps
            CHECK(doc.frame() == 1001 && !viewer.busy());
            tl.step(-1);
            CHECK(doc.frame() == 1003);

            // An edit drops the frames it changes, and only those.
            puke::Node& g = doc.createNode("Grade", {400, 90}, &seq);
            CHECK((viewer.cachedFrames() == std::vector<int>{1001, 1002, 1003}));  // not upstream of the viewed Read
            doc.setViewed(&g);  // a different node: different pictures
            CHECK(viewer.cachedFrames().empty());
            CHECK(waitFor([&] { return !viewer.busy(); }));
            CHECK((viewer.cachedFrames() == std::vector<int>{1003}));
            doc.setParam(g, "multiply", 2.0);
            CHECK(viewer.cachedFrames().empty());
            CHECK(waitFor([&] { return !viewer.busy(); }));
            CHECK(std::fabs(viewerPixel(viewer, 5, 5, 0) - 0.6f) < 1e-6f);
            for (int f : {1001, 1002}) {
                doc.setFrame(f);
                CHECK(waitFor([&] { return !viewer.busy(); }));
            }
            // A node off to the side, and edits to it: the cache stays, and
            // the current frame shows without a render.
            puke::Node& side = doc.createNode("Grade", {600, 90}, &seq);
            doc.setParam(side, "multiply", 5.0);
            CHECK(!viewer.busy() && (viewer.cachedFrames() == std::vector<int>{1001, 1002, 1003}));
            // Animating it: a key at 1002 with the same value changes no
            // frame; a second key at 1003 changes 1003 only (frames before
            // the first key hold its value).
            doc.setKey(g, "multiply", 2.0);  // at 1002
            CHECK(!viewer.busy() && (viewer.cachedFrames() == std::vector<int>{1001, 1002, 1003}));
            doc.setFrame(1003);
            CHECK(!viewer.busy());
            doc.setKey(g, "multiply", 3.0);
            CHECK((viewer.cachedFrames() == std::vector<int>{1001, 1002}));
            CHECK(waitFor([&] { return !viewer.busy(); }));
            CHECK(std::fabs(viewerPixel(viewer, 5, 5, 0) - 0.9f) < 1e-6f);
            undo.undo();          // the keys
            undo.undo();
            CHECK(waitFor([&] { return !viewer.busy(); }));
            CHECK((viewer.cachedFrames() == std::vector<int>{1001, 1002, 1003}));
            doc.removeNode(side);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            // A display setting is part of every frame's key.
            auto* exposure = find<QDoubleSpinBox>(viewer, "viewerExposure");
            CHECK(exposure);
            if (exposure) {
                exposure->setValue(1);
                CHECK((viewer.cachedFrames().size() <= 1));  // only what was rendered since
                CHECK(waitFor([&] { return !viewer.busy(); }));
                exposure->setValue(0);
                CHECK(waitFor([&] { return !viewer.busy(); }));
            }

            // Caching ahead fills the range in the background, from the
            // current frame on, without changing what's shown.
            doc.setFrame(1001);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            const float shownPixel = viewerPixel(viewer, 5, 5, 0);
            auto* ahead = find<QToolButton>(tl, "timelineCacheAhead");
            CHECK(ahead && ahead->isCheckable() && !ahead->isChecked());
            if (ahead) ahead->click();
            CHECK(viewer.cacheAhead());
            CHECK(waitFor([&] { return viewer.cachedFrames().size() == 3 && !viewer.cachingAhead(); }));
            CHECK(doc.frame() == 1001 && viewerPixel(viewer, 5, 5, 0) == shownPixel);
            // A cached-ahead frame shows at once, with its own pixels.
            doc.setFrame(1003);
            CHECK(!viewer.busy() && std::fabs(viewerPixel(viewer, 5, 5, 0) - 0.6f) < 1e-6f);
            // After an edit it fills again.
            doc.setParam(g, "multiply", 1.0);
            CHECK(waitFor([&] { return viewer.cachedFrames().size() == 3 && !viewer.cachingAhead() && !viewer.busy(); }));
            doc.setFrame(1002);
            CHECK(!viewer.busy() && std::fabs(viewerPixel(viewer, 5, 5, 0) - 0.2f) < 1e-6f);
            // A frame that fails isn't tried again and again.
            puke::ProjectSettings wide = doc.settings();
            wide.lastFrame = 1005;  // seq.1004 and 1005 don't exist
            doc.setSettings(wide);
            const int asked = viewer.backgroundRequests();
            runEventsFor(1000);
            CHECK(!viewer.cachingAhead() && (viewer.cachedFrames() == std::vector<int>{1001, 1002, 1003}));
            CHECK(viewer.backgroundRequests() == asked + 2);  // 1004 and 1005, once each
            runEventsFor(300);
            CHECK(viewer.backgroundRequests() == asked + 2);
            undo.undo();
            ahead->click();
            CHECK(!viewer.cacheAhead());
            doc.setParam(g, "multiply", 2.0);
            doc.setFrame(1003);
            CHECK(waitFor([&] { return !viewer.busy(); }));

            // The cache's default limit: a quarter of the computer's memory,
            // at least 1 GB.
            CHECK(viewer.cacheLimit() >= (std::size_t(1) << 30));
            // A tiny cache limit keeps only the most recent frames.
            const std::size_t defaultLimit = viewer.cacheLimit();
            viewer.setCacheLimit(2 * 160 * 90 * 4 + 1000);  // about two frames' pictures (32-bit pixels)
            for (int f : {1001, 1002, 1003}) {
                doc.setFrame(f);
                CHECK(waitFor([&] { return !viewer.busy(); }));
            }
            CHECK((viewer.cachedFrames() == std::vector<int>{1002, 1003}));
            viewer.setCacheLimit(defaultLimit);

            // Saved and loaded with the project; a loaded project starts at
            // its first frame.
            const QString path = QString::fromStdString((dir / "ranged.puke").string());
            QString error;
            CHECK(doc.save(path, &error));
            doc.newDocument();
            CHECK((doc.settings() == puke::ProjectSettings{}) && doc.frame() == 1);
            CHECK(first->value() == 1 && last->value() == 1);
            CHECK(w.openProject(path));
            CHECK((withoutFolder(doc.settings()) == puke::ProjectSettings{1001, 1003, 24}) && doc.frame() == 1001);
            CHECK(last->value() == 1003);
        }

        // --- Rendering Write nodes from the GUI.
        {
            RenderDialog& rd = w.renderDialog();
            int finishedCount = 0, lastFailures = -1;
            bool lastCancelled = false;
            QObject::connect(&rd, &RenderDialog::renderFinished, [&](int failures, bool cancelled) {
                ++finishedCount;
                lastFailures = failures;
                lastCancelled = cancelled;
            });
            auto renderAndWait = [&] {
                const int before = finishedCount;
                rd.startRender();
                return waitFor([&] { return finishedCount > before; }, 60000);
            };
            auto* log = find<QPlainTextEdit>(rd, "renderLog");
            auto* writes = find<QListWidget>(rd, "renderWrites");

            // Read2 (the sequence) -> Grade2 (x2) -> Write. The dialog offers
            // the selected Write and the project's range.
            puke::Node& g2 = *doc.graph().find("Grade2");
            puke::Node& write = doc.createNode("Write", {400, 180}, &g2);
            doc.setParam(write, "file", (dir / "out/r.####.exr").string());
            doc.setParam(write, "datatype", std::string("float"));
            puke::Node& other = doc.createNode("Write", {600, 180}, &g2);
            doc.setParam(other, "file", (dir / "out/other.####.exr").string());
            doc.setSelected(&write);
            w.showRenderDialog();
            CHECK(rd.isVisible() && writes && writes->count() == 2);
            CHECK(writes->item(0)->checkState() == Qt::Checked && writes->item(1)->checkState() == Qt::Unchecked);
            CHECK(find<QSpinBox>(rd, "renderFirst")->value() == 1001 && find<QSpinBox>(rd, "renderLast")->value() == 1003);

            // Edits made once it has started don't change what's written.
            const int before = finishedCount;
            rd.startRender();
            CHECK(rd.rendering() && !find<QPushButton>(rd, "renderStart")->isEnabled());
            doc.setParam(g2, "multiply", 10.0);
            doc.setParam(write, "file", (dir / "out/moved.####.exr").string());
            CHECK(waitFor([&] { return finishedCount > before; }, 60000));
            CHECK(lastFailures == 0 && !lastCancelled && !rd.rendering());
            CHECK(find<QProgressBar>(rd, "renderProgress")->value() == 3);
            CHECK(log && log->toPlainText().contains("frame 1002 Write1 -> "));
            CHECK(find<QLabel>(rd, "renderStatus")->text() == "Finished: 3 files written.");
            puke::Engine e;
            for (int f = 1001; f <= 1003; ++f) {
                puke::Graph check;
                puke::Node& r = check.add(puke::createNode("Read", "R"));
                r.setParam("file", (dir / ("out/r." + std::to_string(f) + ".exr")).string());
                CHECK(std::fabs(e.render(r, {}, {5, 5, 6, 6}).pixel(5, 5)[0] - 0.2f * (f - 1000)) < 1e-6f);
            }
            CHECK(!fs::exists(dir / "out/moved.1001.exr") && !fs::exists(dir / "out/other.1001.exr"));

            // Failures are reported and don't stop the rest: frame 1004
            // doesn't exist.
            find<QSpinBox>(rd, "renderLast")->setValue(1004);
            CHECK(renderAndWait());
            CHECK(lastFailures == 1 && log->toPlainText().contains("frame 1004 Write1 failed: "));
            CHECK(fs::exists(dir / "out/moved.1003.exr"));  // a new render sees the edits

            // Cancelling stops before the next file and leaves no partial one.
            doc.setParam(write, "file", (dir / "many/m.####.exr").string());
            doc.setParam(*doc.graph().find("Read2"), "file", (dir / "plate.exr").string());  // a still: any frame
            rd.reset();
            find<QSpinBox>(rd, "renderFirst")->setValue(1);
            find<QSpinBox>(rd, "renderLast")->setValue(2000);
            QObject::connect(find<QProgressBar>(rd, "renderProgress"), &QProgressBar::valueChanged, &rd,
                             [&](int v) {
                                 if (v == 1) rd.cancelRender();
                             });
            CHECK(renderAndWait());
            CHECK(lastCancelled);
            int written = 0;
            for (const auto& entry : fs::directory_iterator(dir / "many")) {
                CHECK(entry.path().extension() == ".exr");  // no .partial files
                ++written;
            }
            CHECK(written >= 1 && written < 2000);
            CHECK(find<QLabel>(rd, "renderStatus")->text().startsWith("Cancelled after"));

            // Cancelling also stops the frame being rendered: a slow plugin
            // (Stall, which waits from frame 2 on) stops when told, well
            // before it would give up, and nothing is written for the frame.
            {
                puke::Node& stall = doc.createNode("ofx:org.puke.test.Stall", {400, 120}, &g2);
                doc.connectNodes(stall, write, 0);
                doc.setParam(write, "file", (dir / "stalled/s.####.exr").string());
                rd.reset();
                find<QSpinBox>(rd, "renderFirst")->setValue(2);
                find<QSpinBox>(rd, "renderLast")->setValue(3);
                QElapsedTimer took;
                took.start();
                QTimer::singleShot(200, &rd, [&] { rd.cancelRender(); });
                CHECK(renderAndWait());
                CHECK(lastCancelled && lastFailures == 0 && took.elapsed() < 5000);  // the plugin waits 10 s
                CHECK(!fs::exists(dir / "stalled") || fs::is_empty(dir / "stalled"));
                doc.connectNodes(g2, write, 0);
                doc.removeNode(stall);
            }

            // Nothing to render: said in the log, nothing starts.
            for (int i = 0; i < writes->count(); ++i) writes->item(i)->setCheckState(Qt::Unchecked);
            rd.startRender();
            CHECK(!rd.rendering() && log->toPlainText().contains("no Write nodes to render"));
            rd.close();
        }

        // --- The viewer renders only what's on screen.
        {
            test::ExrOptions big;
            big.dataWindow = big.displayWindow = {0, 0, 1600, 900};
            test::writeImage((dir / "big.exr").string(), big, plate);
            puke::Node& r = doc.createNode("Read", {800, 0});
            doc.setParam(r, "file", (dir / "big.exr").string());
            ViewerCanvas* canvas = viewer.canvas();
            doc.setViewed(&r);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            const puke::Box full = canvas->result().full;
            CHECK((full == puke::Box{0, 0, 1600, 900}));
            canvas->fit();  // the whole frame on screen: all of it rendered
            CHECK(waitFor([&] { return !viewer.busy() && canvas->result().region == full; }));

            // Zooming in on a picture that's all there renders nothing new.
            int renders = 0;
            auto conn = QObject::connect(&viewer, &Viewer::renderFinished, [&](bool) { ++renders; });
            canvas->oneToOne();
            canvas->centerOn({800, 450});
            runEventsFor(100);
            CHECK(renders == 0);
            // But the next render (here another frame: an edit that didn't
            // change the picture would show the cached one) does only
            // what's on screen, plus a margin.
            doc.setFrame(doc.frame() + 1);
            CHECK(waitFor([&] { return renders > 0 && !viewer.busy(); }));
            auto visible = canvas->visibleRegion();
            CHECK(visible && visible->width() < 1600);
            const puke::Box region = canvas->result().region;
            CHECK(region.area() < full.area() && visible->padded(200).intersect(region) == region);
            CHECK(region.intersect(*visible) == visible->intersect(full));  // all of what's on screen
            CHECK(std::fabs(viewerPixel(viewer, 800, 450, 1) - plate(800, 450, 1)) < 1e-6f);
            CHECK(canvas->visibleRegion() == visible);  // and the view stayed where it was

            // A small pan stays inside the margin: no new render.
            const int before = renders;
            canvas->centerOn({810, 452});
            QApplication::processEvents();
            runEventsFor(100);
            CHECK(renders == before);
            // A big one renders what's newly on screen.
            canvas->centerOn({100, 100});
            CHECK(waitFor([&] { return renders > before && !viewer.busy(); }));
            visible = canvas->visibleRegion();
            CHECK(canvas->result().region.intersect(*visible) == visible->intersect(full));
            CHECK(std::fabs(viewerPixel(viewer, 50, 60, 0) - plate(50, 60, 0)) < 1e-6f);

            // Cached frames that don't cover the screen are rendered again;
            // fitting brings the whole frame back.
            canvas->fit();
            CHECK(waitFor([&] { return !viewer.busy() && canvas->result().region == full; }));
            QObject::disconnect(conn);
            doc.removeNode(r);
        }

        // --- Project format: the settings dialog, and generators following it.
        {
            QUndoStack& undo = doc.undoStack();
            puke::Node& c = doc.createNode("Constant", {1000, 0});
            doc.setParam(c, "color", puke::Color{0.5, 0.25, 0.125, 1});
            doc.setViewed(&c);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            CHECK((viewer.canvas()->result().full == puke::Box{0, 0, 1920, 1080}));

            const puke::ProjectSettings before = doc.settings();
            ProjectSettingsDialog dlg(doc);
            auto* preset = find<QComboBox>(dlg, "settingsPreset");
            auto* width = find<QSpinBox>(dlg, "settingsWidth");
            auto* height = find<QSpinBox>(dlg, "settingsHeight");
            CHECK(preset && width && height && preset->currentText().startsWith("HD"));
            preset->setCurrentIndex(1);  // a preset fills the size
            CHECK(width->value() == 3840 && height->value() == 2160);
            width->setValue(2048);
            height->setValue(858);  // a size that is a preset selects it
            CHECK(preset->currentText().startsWith("2K Scope"));
            width->setValue(200);
            height->setValue(100);
            CHECK(preset->currentText() == "Custom");

            const int steps = undo.index();
            CHECK(dlg.apply());
            CHECK((doc.settings().format == puke::Format{200, 100}) && undo.index() == steps + 1);
            CHECK(doc.settings().firstFrame == before.firstFrame && doc.settings().fps == before.fps);
            // The viewer renders again in the new format.
            CHECK(waitFor([&] { return !viewer.busy() && viewer.canvas()->result().full == puke::Box{0, 0, 200, 100}; }));
            CHECK(std::fabs(viewerPixel(viewer, 199, 99, 1) - 0.25f) < 1e-6f);
            // Nodes that start from their input's frame see the project format.
            puke::Node& crop = doc.createNode("Crop", {1000, 90}, &c);
            CHECK((crop.vec2Param("box_min", {}) == puke::Vec2{0, 0}) && (crop.vec2Param("box_max", {}) == puke::Vec2{200, 100}));
            puke::Node& xf2 = doc.createNode("Transform", {1100, 90}, &c);
            CHECK((xf2.vec2Param("center", {}) == puke::Vec2{100, 50}));
            undo.undo();
            undo.undo();
            undo.undo();
            CHECK(doc.settings() == before);
            CHECK(waitFor([&] { return !viewer.busy() && viewer.canvas()->result().full == puke::Box{0, 0, 1920, 1080}; }));
            // Range and fps alone don't need a render.
            puke::ProjectSettings s = doc.settings();
            s.fps = 30;
            doc.setSettings(s);
            CHECK(!viewer.busy() && !viewer.cachedFrames().empty());
            undo.undo();
            doc.removeNode(c);
        }

        // --- A Read's file changing on disk shows again by itself: written
        // over, replaced by a rename (as many programs save), or appearing.
        {
            auto flat = [&](const fs::path& path, float v) {
                test::ExrOptions fo;
                fo.dataWindow = fo.displayWindow = {0, 0, 16, 16};
                test::writeImage(path.string(), fo, [v](int, int, int c) { return c == 3 ? 1.0f : v; });
            };
            auto shows = [&](float v) {
                return waitFor([&] {
                    const auto& r = viewer.canvas()->result();
                    return r.working && std::fabs(r.working->at(4, 4, 1) - v) < 1e-4f;
                }, 5000);
            };
            const fs::path watched = dir / "watched.exr";
            flat(watched, 0.25f);
            puke::Node& rd = doc.createNode("Read", {600, 0});
            doc.setParam(rd, "file", watched.string());
            doc.setViewed(&rd);
            CHECK(shows(0.25f));
            QApplication::processEvents();
            const ReadWatcher& rw = doc.readWatcher();
            CHECK(rw.watchedFiles().contains(QString::fromStdString(watched.string())));
            CHECK(rw.watchedFolders().contains(QString::fromStdString(dir.string())));

            flat(watched, 0.75f);  // written over
            CHECK(shows(0.75f));

            flat(dir / "watched_new.exr", 0.5f);  // replaced by a rename
            fs::rename(dir / "watched_new.exr", watched);
            CHECK(shows(0.5f));
            runEventsFor(ReadWatcher::kSettleMs + 100);
            CHECK(rw.watchedFiles().contains(QString::fromStdString(watched.string())));  // still watched

            // Other files in the folder (a Write's renders, say) don't count.
            int asked = 0;
            auto counting = QObject::connect(&doc, &Document::renderNeeded, [&] { ++asked; });
            flat(dir / "unrelated.exr", 0.9f);
            runEventsFor(ReadWatcher::kSettleMs + 300);
            CHECK(asked == 0);
            QObject::disconnect(counting);

            const fs::path later = dir / "later.exr";  // a file that isn't there yet
            doc.setParam(rd, "file", later.string());
            CHECK(waitFor([&] { return !viewer.busy(); }));
            flat(later, 0.125f);
            CHECK(shows(0.125f));

            // A copy that keeps the old file's size and time looks unchanged,
            // so it isn't shown, until it's reloaded: with the button by the
            // Read's file, or File > Reload All Reads. Neither is an edit.
            // (Uncompressed, so every copy is the same size.)
            auto uncompressed = [&](const fs::path& path, float v) {
                test::ExrOptions fo;
                fo.dataWindow = fo.displayWindow = {0, 0, 16, 16};
                fo.compression = "none";
                test::writeImage(path.string(), fo, [v](int, int, int c) { return c == 3 ? 1.0f : v; });
            };
            auto copyKeepingTime = [&](float v) {
                const auto stamp = fs::last_write_time(later);
                uncompressed(dir / "later_new.exr", v);
                fs::last_write_time(dir / "later_new.exr", stamp);
                fs::rename(dir / "later_new.exr", later);
                runEventsFor(ReadWatcher::kSettleMs + 300);
            };
            uncompressed(later, 0.25f);
            CHECK(shows(0.25f));
            const int edits = doc.undoStack().index();
            copyKeepingTime(0.375f);
            CHECK(shows(0.25f));
            doc.setSelected(&rd);
            QApplication::processEvents();
            auto* reload = find<QToolButton>(w, "reload_file");
            CHECK(reload != nullptr);
            if (reload) reload->click();
            CHECK(shows(0.375f));
            copyKeepingTime(0.625f);
            auto* reloadAll = w.findChild<QAction*>("reloadAllReads");
            CHECK(reloadAll != nullptr);
            if (reloadAll) reloadAll->trigger();
            int reads = 0;
            for (const auto& n : doc.graph().nodes()) reads += std::string(n->typeName()) == "Read";
            CHECK(reads > 1 && w.statusBar()->currentMessage() == QString("Reloaded %1 Reads").arg(reads));
            CHECK(shows(0.625f));
            CHECK(doc.undoStack().index() == edits);

            doc.removeNode(rd);  // no Reads of it: not watched
            QApplication::processEvents();
            CHECK(!rw.watchedFiles().contains(QString::fromStdString(later.string())));
        }

        // --- Float files that don't say what they're in: the project's float
        // color space, shown under the Read's colorspace, and set in the
        // project settings.
        {
            QUndoStack& undo = doc.undoStack();
            test::ExrOptions untagged = o;
            untagged.chromaticities.reset();
            test::writeImage((dir / "untagged.exr").string(), untagged, plate);
            puke::Image asRec709(puke::Box{10, 20, 11, 21}, {"R", "G", "B", "A"});
            for (int c = 0; c < 4; ++c) asRec709.pixel(10, 20)[c] = plate(10, 20, c);
            puke::ColorConfig::builtin()->convert(asRec709, "Linear Rec.709 (sRGB)", "ACEScg");

            puke::Node& r = doc.createNode("Read", {1400, 0});
            doc.setParam(r, "file", (dir / "untagged.exr").string());
            doc.setSelected(&r);
            doc.setViewed(&r);
            CHECK(waitForRender(viewer));
            CHECK(std::fabs(viewerPixel(viewer, 10, 20, 0) - asRec709.pixel(10, 20)[0]) < 1e-4f);
            auto note = [&] {
                auto* label = find<QLabel>(w.properties(), "autoColorSpace");
                return label && !label->isHidden() ? label->text() : QString();
            };
            CHECK(note().contains("Linear Rec.709 (sRGB)") && note().contains("doesn't say"));

            ProjectSettingsDialog dlg(doc);
            auto* floats = find<QComboBox>(dlg, "settingsFloatColorSpace");
            CHECK(floats && floats->currentText() == "Linear Rec.709 (sRGB)");
            if (floats) floats->setCurrentText("ACEScg");
            const int steps = undo.index();
            CHECK(dlg.apply());
            CHECK(doc.settings().floatColorSpace == "ACEScg" && undo.index() == steps + 1);
            CHECK(note().contains("ACEScg") && !note().contains("Rec.709"));
            CHECK(waitFor([&] {
                return !viewer.busy() && std::fabs(viewerPixel(viewer, 10, 20, 0) - plate(10, 20, 0)) < 1e-6f;
            }));

            // A file that says (tagged ACEScg, like the other test plates)
            // wins over the setting; an explicit colorspace needs no note.
            undo.undo();
            CHECK(doc.settings().floatColorSpace == "Linear Rec.709 (sRGB)" && note().contains("Rec.709"));
            doc.setParam(r, "file", (dir / "plate.exr").string());
            CHECK(note().contains("ACEScg") && note().contains("chromaticities"));
            doc.setParam(r, "colorspace", std::string("ACEScct"));
            CHECK(note().isEmpty());
            doc.removeNode(r);
        }

        // --- Drawing and editing a Roto shape in the viewer.
        {
            QUndoStack& undo = doc.undoStack();
            ViewerCanvas* canvas = viewer.canvas();
            RotoTool* tool = viewer.rotoTool();
            auto* draw = find<QToolButton>(viewer, "rotoDraw");
            puke::Node& roto = doc.createNode("Roto", {1200, 0});
            doc.setSelected(nullptr);
            CHECK(draw && draw->isHidden() && !tool->node());
            doc.setSelected(&roto);
            doc.setViewed(&roto);
            CHECK(!draw->isHidden() && tool->node() == &roto);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            canvas->oneToOne();
            canvas->centerOn({50, 40});
            QApplication::processEvents();

            // Mouse events at image positions.
            auto mouse = [&](QEvent::Type t, QPointF image, Qt::MouseButtons held) {
                const QPointF w = canvas->toWidget(image);
                QMouseEvent e(t, w, canvas->mapToGlobal(w), Qt::LeftButton, held, Qt::NoModifier);
                QApplication::sendEvent(canvas, &e);
            };
            auto click = [&](QPointF p) {
                mouse(QEvent::MouseButtonPress, p, Qt::LeftButton);
                mouse(QEvent::MouseButtonRelease, p, Qt::NoButton);
            };
            auto dragTo = [&](QPointF from, QPointF to) {
                mouse(QEvent::MouseButtonPress, from, Qt::LeftButton);
                mouse(QEvent::MouseMove, (from + to) / 2, Qt::LeftButton);
                mouse(QEvent::MouseMove, to, Qt::LeftButton);
                mouse(QEvent::MouseButtonRelease, to, Qt::NoButton);
            };
            auto shape = [&] { return roto.param<std::string>("shape", ""); };

            // Draw: three clicks and a click-drag (a smooth point), then
            // click the first point to finish. One undo step per point.
            draw->click();
            CHECK(tool->drawing());
            const int steps = undo.index();
            click({20, 20});
            click({80, 20});
            dragTo({80, 60}, {90, 60});
            click({20, 60});
            CHECK(undo.index() == steps + 4);
            click({20, 20});  // finishes; changes nothing
            CHECK(undo.index() == steps + 4);
            CHECK(shape() == "M 20 20 L 80 20 C 80 20 70 60 80 60 C 90 60 20 60 20 60 Z");
            // The viewer shows the matte.
            CHECK(waitFor([&] { return !viewer.busy(); }));
            CHECK(viewerPixel(viewer, 50, 40, 3) == 1.0f && viewerPixel(viewer, 50, 10, 3) == 0.0f);
            draw->click();
            CHECK(!tool->drawing());

            // Drag a point; then the smooth point's handle, which turns the
            // other handle too (keeping its length).
            dragTo({80, 20}, {85, 25});
            CHECK(shape().starts_with("M 20 20 L 85 25 C"));
            click({80, 60});
            CHECK((tool->selection() == std::pair{0, 2}));
            dragTo({90, 60}, {80, 70});
            const puke::Path p = puke::Path::parse(shape());
            const auto& k = p.curves()[0][2];
            CHECK((k.out == puke::Path::Point{80, 70}) && (k.in == puke::Path::Point{80, 50}));
            CHECK(undo.index() == steps + 6);

            // Double-click: smooth <-> corner.
            mouse(QEvent::MouseButtonDblClick, {20, 20}, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, {20, 20}, Qt::NoButton);
            CHECK(puke::Path::parse(shape()).curves()[0][0].out != puke::Path::Point({20, 20}));
            CHECK(undo.index() == steps + 7);

            // Delete removes the selected point, and the viewer claims the key
            // from the window's Delete-node shortcut.
            QKeyEvent over(QEvent::ShortcutOverride, Qt::Key_Delete, Qt::NoModifier);
            QApplication::sendEvent(canvas, &over);
            CHECK(over.isAccepted());
            QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
            QApplication::sendEvent(canvas, &del);
            CHECK(puke::Path::parse(shape()).curves()[0].size() == 3 && doc.graph().find("Roto1"));
            CHECK(!tool->selection());
            QKeyEvent over2(QEvent::ShortcutOverride, Qt::Key_Delete, Qt::NoModifier);
            QApplication::sendEvent(canvas, &over2);
            CHECK(!over2.isAccepted());  // nothing selected: Delete is the window's again

            // Undo goes back point by point.
            undo.undo();
            CHECK(puke::Path::parse(shape()).curves()[0].size() == 4);
            while (undo.index() > steps) undo.undo();
            CHECK(shape().empty());

            // A second shape in the same node, finished with Enter.
            draw->click();
            for (QPointF q : {QPointF(30, 30), QPointF(40, 30), QPointF(40, 40)}) click(q);
            QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(canvas, &enter);
            click({60, 60});  // a new curve
            click({70, 60});
            click({70, 70});
            CHECK(puke::Path::parse(shape()).curves().size() == 2);
            doc.setSelected(nullptr);  // leaving the node ends drawing
            CHECK(!tool->drawing() && draw->isHidden());
            doc.removeNode(roto);
        }

        // --- Animation: keys from the properties panel, values per frame.
        {
            QUndoStack& undo = doc.undoStack();
            puke::Node& g1 = *doc.graph().find("Grade1");
            doc.setSelected(&g1);
            doc.setViewed(&g1);
            doc.setFrame(1001);
            const std::string before = puke::projectToJson(doc.graph());
            doc.setParam(g1, "multiply", 2.0);  // something for mix to blend
            QApplication::processEvents();
            auto* key = find<QToolButton>(w.properties(), "key_mix");
            auto* mix = paramWidget<QDoubleSpinBox>(w, "mix");
            CHECK(key && mix && key->text() == QString::fromUtf8("◇"));
            const int steps = undo.index();

            // The key button animates at this frame, with the value shown.
            mix->setValue(0.2);
            key->click();
            CHECK(g1.animated("mix") && g1.curve("mix")->keys().size() == 1 && key->text() == QString::fromUtf8("◆"));
            CHECK(std::get<double>(g1.curve("mix")->keys()[0].value) == 0.2);
            // At another frame, editing the value sets a key there.
            doc.setFrame(1003);
            CHECK(key->text() == QString::fromUtf8("◇"));
            mix->setValue(1.0);
            CHECK(g1.curve("mix")->keys().size() == 2 && undo.index() == steps + 3);
            // Between keys the panel shows the curve's value; linear makes it exact.
            doc.setFrame(1001);
            doc.setInterp(g1, "mix", puke::Curve::Interp::Linear);
            doc.setFrame(1002);
            CHECK(std::fabs(mix->value() - 0.6) < 1e-9);
            // The timeline marks the keys.
            auto* bar = w.findChild<TimeBar*>("timeBar");
            CHECK(bar && (bar->keyFrames() == std::vector<double>{1001, 1003}));

            // The viewer renders each frame's value (mix blends Grade1's x2 on
            // R back towards the input).
            for (int f : {1001, 1002, 1003}) {
                doc.setFrame(f);
                CHECK(waitFor([&] { return !viewer.busy(); }));
                const double m = 0.2 + 0.4 * (f - 1001);
                CHECK(std::fabs(viewerPixel(viewer, 10, 20, 0) - plate(10, 20, 0) * (1 + m)) < 1e-5f);
            }

            // Removing keys with the button; the last one leaves its value.
            doc.setFrame(1003);
            key->click();
            CHECK(g1.curve("mix")->keys().size() == 1);
            doc.setFrame(1001);
            key->click();
            CHECK(!g1.animated("mix") && std::get<double>(g1.params().at("mix")) == 0.2);
            while (puke::projectToJson(doc.graph()) != before && undo.canUndo()) undo.undo();
            CHECK(puke::projectToJson(doc.graph()) == before && undo.index() >= steps - 1);

            // An animated Roto shape: dragging a point at another frame keys
            // the shape there, and frames between move the point part way.
            puke::Node& roto = doc.createNode("Roto", {1300, 0});
            doc.setParam(roto, "shape", std::string("M 20 20 L 60 20 L 60 60 L 20 60 Z"));
            doc.setSelected(&roto);
            doc.setViewed(&roto);
            QApplication::processEvents();
            find<QToolButton>(w.properties(), "key_shape")->click();
            CHECK(roto.animated("shape"));
            doc.setFrame(1003);
            RotoTool* tool = viewer.rotoTool();
            CHECK(tool->press({60, 60}, 1));
            tool->move({70, 80});
            tool->release({70, 80});
            CHECK(roto.curve("shape")->keys().size() == 2);
            doc.setFrame(1002);
            const puke::Path mid = puke::Path::parse(std::get<std::string>(*roto.valueAt("shape", 1002)));
            const auto p2 = mid.curves()[0][2].point;
            CHECK(p2[0] > 60 && p2[0] < 70 && p2[1] > 60 && p2[1] < 80);
            // The tool edits what's on screen at this frame.
            CHECK(tool->press({p2[0], p2[1]}, 0.5));
            tool->release({p2[0], p2[1]});
            doc.removeNode(roto);
        }

        // --- Placing a Tracker's track in the viewer, and tracking.
        {
            QUndoStack& undo = doc.undoStack();
            const puke::ProjectSettings settingsBefore = doc.settings();
            puke::ProjectSettings range = settingsBefore;
            range.firstFrame = 1001;
            range.lastFrame = 1009;
            doc.setSettings(range);
            doc.setFrame(1001);

            // A soft disc moving 2 pixels right and 1 down a frame.
            puke::Node& bg = doc.createNode("Constant", {1500, 0});
            puke::Node& disc = doc.createNode("Roto", {1500, 50}, &bg);
            doc.setParam(disc, "output", std::string("rgba"));
            doc.setParam(disc, "feather", 4.0);
            doc.setParam(disc, "shape", std::string("M 50 30 C 50 35.5 45.5 40 40 40 C 34.5 40 30 35.5 30 30 "
                                                    "C 30 24.5 34.5 20 40 20 C 45.5 20 50 24.5 50 30 Z"));
            puke::Node& move = doc.createNode("Transform", {1500, 100}, &disc);
            puke::Curve slide;
            slide.setKey(1001, puke::Vec2{0, 0}, puke::Curve::Interp::Linear);
            slide.setKey(1009, puke::Vec2{16, 8}, puke::Curve::Interp::Linear);
            doc.editCurve(move, "translate", slide, "Slide");

            TrackerTool* tool = viewer.trackerTool();
            auto* back = find<QToolButton>(viewer, "trackBackward");
            auto* forward = find<QToolButton>(viewer, "trackForward");
            auto* stop = find<QToolButton>(viewer, "trackStop");
            auto* status = find<QLabel>(viewer, "trackStatus");
            CHECK(back && forward && stop && status && forward->isHidden() && !tool->node());

            // A new Tracker starts on this frame, tracking the middle of its
            // input; selecting it shows the Track buttons.
            puke::Node& tracker = doc.createNode("Tracker", {1500, 150}, &move);
            const puke::Box f = puke::Engine().info(move, doc.settings().context(1001)).displayWindow;
            CHECK(tracker.param<int>("reference_frame", 0) == 1001);
            CHECK((tracker.param<puke::Vec2>("track", {}) == puke::Vec2{(f.x0 + f.x1) / 2.0, (f.y0 + f.y1) / 2.0}));
            CHECK(doc.selected() == &tracker && tool->node() == &tracker);
            CHECK(!forward->isHidden() && !back->isHidden() && forward->isEnabled() && !stop->isEnabled());
            doc.setSelected(&move);
            CHECK(forward->isHidden() && !tool->node());
            doc.setSelected(&tracker);
            doc.setViewed(&tracker);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            ViewerCanvas* canvas = viewer.canvas();
            canvas->oneToOne();
            canvas->centerOn({50, 40});
            QApplication::processEvents();

            auto mouse = [&](QEvent::Type t, QPointF image, Qt::MouseButtons held) {
                const QPointF wp = canvas->toWidget(image);
                QMouseEvent e(t, wp, canvas->mapToGlobal(wp), Qt::LeftButton, held, Qt::NoModifier);
                QApplication::sendEvent(canvas, &e);
            };
            auto dragTo = [&](QPointF from, QPointF to) {
                mouse(QEvent::MouseButtonPress, from, Qt::LeftButton);
                mouse(QEvent::MouseMove, (from + to) / 2, Qt::LeftButton);
                mouse(QEvent::MouseMove, to, Qt::LeftButton);
                mouse(QEvent::MouseButtonRelease, to, Qt::NoButton);
            };
            auto track = [&] { return tracker.param<puke::Vec2>("track", {}); };

            // Drag inside the pattern square to move the track; drag the
            // squares' edges to resize them. One undo step each.
            doc.setParam(tracker, "track", puke::Vec2{30, 20});
            int steps = undo.index();
            dragTo({31, 21}, {41, 31});
            CHECK((track() == puke::Vec2{40, 30}) && undo.index() == steps + 1);
            dragTo({40 + 12.5, 30}, {40 + 15, 30});  // the pattern square's right edge
            CHECK(tracker.param<int>("pattern_size", 0) == 30 && undo.index() == steps + 2);
            dragTo({40, 30 - 37.5}, {40, 30 - 40});  // the search square's top edge
            CHECK(tracker.param<int>("search_size", 0) == 80 && undo.index() == steps + 3);
            // The search square stays wider than the pattern's.
            dragTo({40, 30 - 40}, {40, 30 - 5});
            CHECK(tracker.param<int>("search_size", 0) == 32);
            undo.undo();
            CHECK(tracker.param<int>("search_size", 0) == 80 && (track() == puke::Vec2{40, 30}));
            // Clicking away from the squares leaves it alone.
            steps = undo.index();
            dragTo({140, 80}, {150, 85});
            CHECK((track() == puke::Vec2{40, 30}) && undo.index() == steps);

            // Track forwards from the first frame: keyed on every frame as
            // one undo step, ending on the last frame tracked.
            forward->click();
            CHECK(tool->tracking() && !forward->isEnabled() && !back->isEnabled() && stop->isEnabled());
            CHECK(status->text().startsWith("Tracking Tracker"));
            canvas->grab();  // paints the track as it goes
            CHECK(waitFor([&] { return !tool->tracking(); }));
            CHECK(status->text() == "Tracked 8 frames");
            CHECK(forward->isEnabled() && !stop->isEnabled());
            CHECK(undo.index() == steps + 1 && undo.text(undo.index() - 1) == "Track Tracker1 forward");
            const puke::Curve* c = tracker.curve("track");
            CHECK(c && c->keys().size() == 9 && doc.frame() == 1009);
            bool close = true;
            for (const auto& k : c->keys()) {
                const auto p = std::get<puke::Vec2>(k.value);
                close = close && k.interp == puke::Curve::Interp::Linear &&
                        std::fabs(p[0] - (40 + 2 * (k.frame - 1001))) < 0.05 &&
                        std::fabs(p[1] - (30 + (k.frame - 1001))) < 0.05;
            }
            CHECK(close);
            canvas->grab();  // the keyed path
            undo.undo();
            CHECK(!tracker.animated("track") && (track() == puke::Vec2{40, 30}));
            undo.redo();
            CHECK(tracker.curve("track")->keys().size() == 9);

            // Drawn, and dragged, where the track is in a stabilized view of
            // the Tracker itself: on frame 1009 the disc (and its track) is
            // back where it was on frame 1001.
            doc.setParam(tracker, "mode", std::string("stabilize"));
            doc.setFrame(1009);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            canvas->grab();
            steps = undo.index();
            const puke::Vec2 before = std::get<puke::Vec2>(*tracker.valueAt("track", 1009));
            dragTo({40.5, 30.5}, {42.5, 30.5});  // where the view shows it, not (56, 38)
            const puke::Vec2 after = std::get<puke::Vec2>(*tracker.valueAt("track", 1009));
            CHECK(undo.index() == steps + 1 && std::fabs(after[0] - before[0] - 2) < 1e-6 && after[1] == before[1]);
            undo.undo();
            doc.setParam(tracker, "mode", std::string("none"));

            // Four points: the CornerPin button makes a CornerPin that follows
            // them, as one undo step. A new Tracker's extra points make a
            // square with the first.
            auto* pinButton = find<QToolButton>(viewer, "trackCornerPin");
            CHECK(pinButton && pinButton->isHidden());
            const puke::Vec2 p3 = tracker.param<puke::Vec2>("track3", {});
            CHECK(p3[0] > f.x0 && p3[1] > (f.y0 + f.y1) / 2.0);
            doc.setParam(tracker, "points", 4);
            CHECK(!pinButton->isHidden());
            canvas->grab();  // all four points
            steps = undo.index();
            pinButton->click();
            puke::Node* pin = doc.graph().find("CornerPin1");
            CHECK(pin && undo.index() == steps + 1 && pin->animated("to1") && !pin->animated("to2"));
            CHECK((pin->param<puke::Vec2>("from1", {}) == std::get<puke::Vec2>(*tracker.valueAt("track", 1001))));
            CHECK(status->text().startsWith("Made CornerPin1"));
            undo.undo();
            CHECK(!doc.graph().find("CornerPin1"));
            doc.setParam(tracker, "points", 1);
            CHECK(pinButton->isHidden());
            doc.setSelected(&tracker);

            // Backwards from the last frame, to the first; at the first frame
            // there's nowhere to go.
            back->click();
            CHECK(waitFor([&] { return !tool->tracking(); }));
            CHECK(status->text() == "Tracked 8 frames" && doc.frame() == 1001);
            CHECK(undo.text(undo.index() - 1) == "Track Tracker1 backward");
            CHECK(std::fabs(std::get<puke::Vec2>(*tracker.valueAt("track", 1001))[0] - 40) < 0.05);
            steps = undo.index();
            back->click();
            CHECK(!tool->tracking() && status->text() == "already at the start of the frame range" &&
                  undo.index() == steps);

            // Stopping keeps what's been tracked (unless it got to the end first).
            forward->click();
            stop->click();
            CHECK(waitFor([&] { return !tool->tracking(); }));
            CHECK(status->text().startsWith("Stopped after") || status->text() == "Tracked 8 frames");

            // Something it can't follow: a flat patch. Nothing's keyed.
            doc.setFrame(1001);
            doc.removeAnimation(tracker, "track");
            doc.setParam(tracker, "track", puke::Vec2{120, 70});
            steps = undo.index();
            forward->click();
            CHECK(waitFor([&] { return !tool->tracking(); }));
            CHECK(status->text().startsWith("Tracked 0 frames, then stopped: frame 1002:"));
            CHECK(undo.index() == steps && !tracker.animated("track") && doc.frame() == 1001);
            // A long message doesn't widen the window.
            QApplication::processEvents();
            CHECK(w.width() == 1400);

            // The Tracker deleted while it tracks: nothing's keyed, and undoing
            // the delete brings it back as it was.
            doc.setParam(tracker, "track", puke::Vec2{40, 30});
            forward->click();
            doc.removeNode(tracker);
            CHECK(!forward->isHidden() && stop->isEnabled());  // still tracking: Stop stays
            CHECK(waitFor([&] { return !tool->tracking(); }));
            CHECK(status->text() == "Tracked, but the Tracker is gone: nothing keyed" && forward->isHidden());
            undo.undo();
            CHECK(doc.graph().find("Tracker1") == &tracker && !tracker.animated("track"));

            // Nothing to track.
            doc.disconnect(tracker, 0);
            doc.setSelected(&tracker);
            forward->click();
            CHECK(!tool->tracking() && status->text().contains("nothing to track"));

            doc.removeNodes({&tracker, &move, &disc, &bg});
            doc.setSettings(settingsBefore);
        }

        // --- A PlanarTracker: its corners dragged in the viewer, tracked,
        // and a CornerPin made from them.
        {
            QUndoStack& undo = doc.undoStack();
            const puke::ProjectSettings settingsBefore = doc.settings();
            puke::ProjectSettings range = settingsBefore;
            range.firstFrame = 1001;
            range.lastFrame = 1009;
            doc.setSettings(range);
            doc.setFrame(1001);

            // A grainy (textured) frame moving 1 pixel right and half a pixel down a frame.
            puke::Node& bg = doc.createNode("Constant", {1600, 0});
            doc.setParam(bg, "color", puke::Color{0.5, 0.5, 0.5, 1});
            puke::Node& grain = doc.createNode("AddGrain", {1600, 50}, &bg);
            doc.setParam(grain, "size", puke::Color{4, 4, 4, 0});
            doc.setParam(grain, "intensity", puke::Color{0.3, 0.3, 0.3, 0});
            puke::Node& still = doc.createNode("FrameHold", {1600, 100}, &grain);
            puke::Node& move = doc.createNode("Transform", {1600, 150}, &still);
            puke::Curve slide;
            slide.setKey(1001, puke::Vec2{0, 0}, puke::Curve::Interp::Linear);
            slide.setKey(1009, puke::Vec2{8, 4}, puke::Curve::Interp::Linear);
            doc.editCurve(move, "translate", slide, "Slide");

            // A new one starts on this frame, its corners a rectangle in the
            // middle of its input; the Track and CornerPin buttons show.
            TrackerTool* tool = viewer.trackerTool();
            auto* forward = find<QToolButton>(viewer, "trackForward");
            auto* status = find<QLabel>(viewer, "trackStatus");
            auto* pinButton = find<QToolButton>(viewer, "trackCornerPin");
            puke::Node& planar = doc.createNode("PlanarTracker", {1600, 200}, &move);
            const puke::Box f = puke::Engine().info(move, doc.settings().context(1001)).displayWindow;
            CHECK(planar.param<int>("reference_frame", 0) == 1001);
            CHECK((planar.param<puke::Vec2>("corner3", {}) ==
                   puke::Vec2{f.x1 - f.width() / 4.0, f.y1 - f.height() / 4.0}));
            CHECK(tool->node() == &planar && !forward->isHidden() && !pinButton->isHidden());

            const puke::Vec2 corners[4] = {{100, 100}, {300, 100}, {300, 250}, {100, 250}};
            for (int i = 0; i < 4; ++i) doc.setParam(planar, "corner" + std::to_string(i + 1), corners[i]);
            doc.setViewed(&planar);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            ViewerCanvas* canvas = viewer.canvas();
            canvas->oneToOne();
            canvas->centerOn({200, 175});
            QApplication::processEvents();
            canvas->grab();  // the outline and corners
            auto mouse = [&](QEvent::Type t, QPointF image, Qt::MouseButtons held) {
                const QPointF wp = canvas->toWidget(image);
                QMouseEvent e(t, wp, canvas->mapToGlobal(wp), Qt::LeftButton, held, Qt::NoModifier);
                QApplication::sendEvent(canvas, &e);
            };
            auto dragTo = [&](QPointF from, QPointF to) {
                mouse(QEvent::MouseButtonPress, from, Qt::LeftButton);
                mouse(QEvent::MouseMove, (from + to) / 2, Qt::LeftButton);
                mouse(QEvent::MouseMove, to, Qt::LeftButton);
                mouse(QEvent::MouseButtonRelease, to, Qt::NoButton);
            };

            // Drag a corner (near it is enough): one undo step. Away from
            // the corners, nothing.
            int steps = undo.index();
            dragTo({301, 251}, {306, 253});
            CHECK((planar.param<puke::Vec2>("corner3", {}) == puke::Vec2{305, 252}) && undo.index() == steps + 1);
            CHECK(undo.text(undo.index() - 1) == "Move corner");
            undo.undo();
            dragTo({200, 175}, {210, 180});
            CHECK(undo.index() == steps && (planar.param<puke::Vec2>("corner1", {}) == puke::Vec2{100, 100}));

            // Track forwards: every corner keyed on every frame, as one undo step.
            forward->click();
            CHECK(tool->tracking());
            canvas->grab();
            CHECK(waitFor([&] { return !tool->tracking(); }));
            CHECK(status->text() == "Tracked 8 frames");
            CHECK(undo.index() == steps + 1 && undo.text(undo.index() - 1) == "Track PlanarTracker1 forward");
            CHECK(doc.frame() == 1009 && planar.curve("corner4") && planar.curve("corner4")->keys().size() == 9);
            const auto end = std::get<puke::Vec2>(*planar.valueAt("corner2", 1009));
            CHECK(std::fabs(end[0] - 308) < 0.1 && std::fabs(end[1] - 104) < 0.1);
            canvas->grab();  // the corners' paths

            // The CornerPin button: one undo step, from the reference frame's corners.
            steps = undo.index();
            pinButton->click();
            puke::Node* pin = doc.graph().find("CornerPin1");
            CHECK(pin && undo.index() == steps + 1 && pin->animated("to1") && pin->animated("to4"));
            CHECK((pin->param<puke::Vec2>("from3", {}) == puke::Vec2{300, 250}));
            CHECK(status->text().startsWith("Made CornerPin1"));
            undo.undo();
            undo.undo();  // the tracking
            CHECK(!planar.animated("corner1"));

            doc.removeNodes({&planar, &move, &still, &grain, &bg});
            doc.setSettings(settingsBefore);
        }

        // --- Importing a camera from Blender: one undo step, keyed where it moves.
        {
            QUndoStack& undo = doc.undoStack();
            const fs::path file = dir / "cam.json";
            std::ofstream(file) << R"({"puke_camera": 1, "frames": [
                {"frame": 1, "translate": [0, -5, 0], "rotate": [90, 0, 0], "focal_length": 35, "sensor_width": 36},
                {"frame": 2, "translate": [1, -5, 0], "rotate": [90, 0, 0], "focal_length": 35, "sensor_width": 36}]})";
            const int steps = undo.index();
            puke::Node& cam = doc.importCamera(file.string(), {1800, 0});
            CHECK(cam.typeName() == std::string("Camera") && cam.animated("translate_x") && !cam.animated("rotate_x"));
            CHECK(cam.param<double>("translate_y", 0) == -5 && cam.param<double>("focal_length", 0) == 35);
            CHECK(undo.index() == steps + 1 && undo.text(undo.index() - 1) == "Import camera cam.json");
            undo.undo();
            CHECK(!doc.graph().find("Camera1"));
            std::ofstream(file) << "{}";
            CHECK_THROWS(doc.importCamera(file.string(), {0, 0}), "not a puke camera");
            CHECK(undo.index() == steps);  // nothing changed
        }

        // --- Dragging a CornerPin's corners in the viewer.
        {
            QUndoStack& undo = doc.undoStack();
            puke::Node& bg = doc.createNode("Constant", {1700, 0});
            // A new CornerPin's corners are its input's, set so they can be dragged.
            puke::Node& pin = doc.createNode("CornerPin", {1700, 50}, &bg);
            const puke::Box f = puke::Engine().info(bg, doc.settings().context(doc.frame())).displayWindow;
            auto at = [&](const char* key) { return pin.param<puke::Vec2>(key, {-1, -1}); };
            CHECK((at("to1") == puke::Vec2{double(f.x0), double(f.y0)}));
            CHECK((at("to3") == puke::Vec2{double(f.x1), double(f.y1)} && at("from3") == at("to3")));
            CornerPinTool* tool = viewer.cornerPinTool();
            CHECK(doc.selected() == &pin && tool->node() == &pin);
            viewer.canvas()->grab();  // paints the corners

            // Dragging a corner moves it, as one undo step.
            const int steps = undo.index();
            CHECK(tool->press({f.x0 + 1.0, f.y0 + 1.0}, 3));
            tool->move({f.x0 + 6.0, f.y0 + 3.0});
            tool->move({f.x0 + 11.0, f.y0 + 6.0});
            tool->release({f.x0 + 11.0, f.y0 + 6.0});
            CHECK((at("to1") == puke::Vec2{f.x0 + 10.0, f.y0 + 5.0}) && undo.index() == steps + 1);
            CHECK(at("from1") == (puke::Vec2{double(f.x0), double(f.y0)}));
            // Away from every corner, nothing happens.
            CHECK(!tool->press({(f.x0 + f.x1) / 2.0, (f.y0 + f.y1) / 2.0}, 3));
            undo.undo();
            CHECK((at("to1") == puke::Vec2{double(f.x0), double(f.y0)}));

            // Animated, a drag keys the corner at the current frame.
            puke::Curve c;
            c.setKey(doc.frame(), puke::Vec2{double(f.x1), double(f.y0)});
            doc.editCurve(pin, "to2", c, "Animate");
            CHECK(tool->press({double(f.x1), double(f.y0)}, 3));
            tool->move({f.x1 - 20.0, f.y0 + 0.0});
            tool->release({f.x1 - 20.0, f.y0 + 0.0});
            const puke::Curve* keyed = pin.curve("to2");
            CHECK(keyed && keyed->keys().size() == 1 &&
                  (std::get<puke::Vec2>(keyed->keys()[0].value) == puke::Vec2{f.x1 - 20.0, double(f.y0)}));

            // Not a CornerPin: nothing to drag.
            doc.setSelected(&bg);
            CHECK(!tool->node() && !tool->press({double(f.x0), double(f.y0)}, 3));
            doc.removeNodes({&pin, &bg});
        }

        // --- Moving, scaling and rotating a Transform in the viewer.
        {
            QUndoStack& undo = doc.undoStack();
            puke::Node& bg = doc.createNode("Constant", {1900, 0});
            auto& xf = static_cast<puke::TransformNode&>(doc.createNode("Transform", {1900, 50}, &bg));
            const puke::Box f = puke::Engine().info(bg, doc.settings().context(doc.frame())).displayWindow;
            const QPointF mid((f.x0 + f.x1) / 2.0, (f.y0 + f.y1) / 2.0);
            TransformTool* tool = viewer.transformTool();
            CHECK(doc.selected() == &xf && tool->node() == &xf);
            viewer.canvas()->grab();  // paints the frame, ring and pivot
            auto vec = [&](const char* key) {
                return xf.param<puke::Vec2>(key, std::string(key) == "scale" ? puke::Vec2{1, 1} : puke::Vec2{0, 0});
            };
            const QString name = QString::fromStdString(xf.name());
            auto near = [](puke::Vec2 a, puke::Vec2 b) { return std::hypot(a[0] - b[0], a[1] - b[1]) < 1e-6; };
            auto drag = [&](QPointF from, QPointF to) {
                if (!tool->press(from, 1)) return false;
                tool->move((from + to) / 2);
                tool->move(to);
                tool->release(to);
                return true;
            };
            const int steps = undo.index();

            // Inside the picture: moves it, as one undo step.
            const QPointF inside(f.x0 + f.width() / 4.0, f.y0 + f.height() / 4.0);
            CHECK(drag(inside, inside + QPointF(10, 5)));
            CHECK(near(vec("translate"), {10, 5}) && undo.index() == steps + 1 && undo.text(steps) == "Move " + name);
            undo.undo();
            // A corner: scales evenly about the pivot (the middle).
            const QPointF corner(f.x1, f.y1);
            CHECK(drag(corner, mid + 2 * (corner - mid)));
            CHECK(near(vec("scale"), {2, 2}) && near(vec("translate"), {0, 0}));
            undo.undo();
            // A side: scales across it only.
            const QPointF right(f.x1, mid.y());
            CHECK(drag(right, right + QPointF(f.x1 - mid.x(), 0)));
            CHECK(near(vec("scale"), {2, 1}));
            undo.undo();
            // The ring (12 hit distances round the pivot): a quarter turn up
            // is 90 degrees counter-clockwise.
            CHECK(drag(mid + QPointF(TransformTool::kRingRadius, 0), mid + QPointF(0, -TransformTool::kRingRadius)));
            CHECK(std::fabs(xf.param<double>("rotate", 0) - 90) < 1e-9);
            undo.undo();
            CHECK(undo.index() == steps && near(vec("scale"), {1, 1}));

            // The pivot: moves, and the picture stays where it is.
            doc.setParam(xf, "rotate", 30.0);
            doc.setParam(xf, "scale", puke::Vec2{2, 0.5});
            const auto before = xf.matrix().apply(f.x0, f.y0);
            CHECK(drag(mid, mid + QPointF(20, 10)));
            const auto after = xf.matrix().apply(f.x0, f.y0);
            const puke::Vec2 c = vec("center"), t = vec("translate");
            CHECK(near({c[0] + t[0], c[1] + t[1]}, {mid.x() + 20, mid.y() + 10}));
            CHECK(std::hypot(after[0] - before[0], after[1] - before[1]) < 1e-6);
            CHECK(undo.text(undo.index() - 1) == "Move pivot of " + name);
            for (int i = 0; i < 3; ++i) undo.undo();  // the pivot, scale and rotate
            CHECK(near(vec("center"), {mid.x(), mid.y()}) && undo.index() == steps);

            // Animated, a drag keys it at the current frame.
            puke::Curve k;
            k.setKey(doc.frame(), puke::Vec2{0, 0});
            doc.editCurve(xf, "translate", k, "Animate");
            const QPointF inside2 = inside + QPointF(1, 1);
            CHECK(drag(inside2, inside2 + QPointF(-4, 3)));
            const puke::Curve* keyed = xf.curve("translate");
            CHECK(keyed && keyed->keys().size() == 1 &&
                  near(std::get<puke::Vec2>(keyed->keys()[0].value), {-4, 3}));

            // Away from it all, nothing happens; inverted, or not a
            // Transform, there's no handle.
            CHECK(!tool->press({f.x1 + 500.0, f.y1 + 500.0}, 1));
            doc.setParam(xf, "invert", true);
            CHECK(!tool->press(inside, 1));
            doc.setSelected(&bg);
            CHECK(!tool->node() && !tool->press(inside, 1));
            doc.removeNodes({&xf, &bg});
        }

        // --- The curve editor.
        {
            QUndoStack& undo = doc.undoStack();
            puke::Node& g1 = *doc.graph().find("Grade1");
            const std::string before = puke::projectToJson(doc.graph());
            doc.setSelected(&g1);
            doc.setFrame(1001);
            doc.setKey(g1, "mix", 0.0);
            doc.setFrame(1003);
            doc.setKey(g1, "mix", 1.0);
            doc.setKey(g1, "gain", puke::Color{1, 1, 1, 1});
            w.bottomTabs().setCurrentWidget(&w.curveEditor());
            QApplication::processEvents();
            CurveEditor& ce = w.curveEditor();
            CurveView* view = ce.view();
            // A row per component: gain.r .. gain.a, then mix.
            CHECK(ce.list()->count() == 5 && ce.list()->item(0)->text() == "gain.r" && ce.list()->item(4)->text() == "mix");
            CHECK(view->curves().size() == 5);
            // Unchecking hides a curve.
            for (int i = 0; i < 4; ++i) ce.list()->item(i)->setCheckState(Qt::Unchecked);
            CHECK((view->curves() == std::vector<CurveRef>{{"mix", 0}}));
            view->frameAll();

            auto mouse = [&](QEvent::Type t, QPointF at, Qt::MouseButtons held, Qt::KeyboardModifiers mods = {}) {
                QMouseEvent e(t, at, view->mapToGlobal(at), Qt::LeftButton, held, mods);
                QApplication::sendEvent(view, &e);
            };
            auto drag = [&](QPointF from, QPointF to) {
                mouse(QEvent::MouseButtonPress, from, Qt::LeftButton);
                mouse(QEvent::MouseMove, (from + to) / 2, Qt::LeftButton);
                mouse(QEvent::MouseMove, to, Qt::LeftButton);
                mouse(QEvent::MouseButtonRelease, to, Qt::NoButton);
            };
            const int steps = undo.index();

            // Click a key to select it; drag it later in time and up.
            const QPointF k1 = view->toWidget(1003, 1.0);
            mouse(QEvent::MouseButtonPress, k1, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, k1, Qt::NoButton);
            CHECK(view->selection().size() == 1 && view->selection()[0].frame == 1003);
            CHECK(undo.index() == steps);  // selecting isn't an edit
            const QPointF to = view->toWidget(1005, 1.5);
            drag(k1, to);
            const puke::Curve* c = g1.curve("mix");
            CHECK(c->keys().size() == 2 && c->keys()[1].frame == 1005);  // whole frames
            CHECK(std::fabs(std::get<double>(c->keys()[1].value) - 1.5) < 0.05);
            CHECK(undo.index() == steps + 1 && view->selection()[0].frame == 1005);

            // Its tangent handle sets a slope; flat and automatic from the menu's actions.
            const QPointF handle = view->toWidget(1005, std::get<double>(c->keys()[1].value)) + QPointF(40, 0);
            drag(handle, handle + QPointF(0, -40));  // up: a positive slope
            CHECK(!g1.curve("mix")->keys()[1].slope.empty() && g1.curve("mix")->keys()[1].slope[0] > 0);
            view->setTangents(true);
            CHECK((g1.curve("mix")->keys()[1].slope == std::vector<double>{0}));
            view->setTangents(false);
            CHECK(g1.curve("mix")->keys()[1].slope.empty());
            view->setInterp(puke::Curve::Interp::Constant);
            CHECK(g1.curve("mix")->keys()[1].interp == puke::Curve::Interp::Constant);
            CHECK(undo.index() == steps + 5);

            // Shift-click adds the other key; dragging moves both.
            mouse(QEvent::MouseButtonPress, view->toWidget(1001, 0.0), Qt::LeftButton, Qt::ShiftModifier);
            mouse(QEvent::MouseButtonRelease, view->toWidget(1001, 0.0), Qt::NoButton, Qt::ShiftModifier);
            CHECK(view->selection().size() == 2);
            drag(view->toWidget(1001, 0.0), view->toWidget(1000, 0.0));
            CHECK(g1.curve("mix")->keys()[0].frame == 1000 && g1.curve("mix")->keys()[1].frame == 1004);

            // Double-click on the curve adds a key; Delete removes the selected
            // ones, taking the key from the window's delete-node shortcut.
            const double mid = std::get<double>(g1.curve("mix")->valueAt(1002));
            mouse(QEvent::MouseButtonDblClick, view->toWidget(1002, mid), Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, view->toWidget(1002, mid), Qt::NoButton);
            CHECK(g1.curve("mix")->keys().size() == 3 && view->selection().size() == 1);
            QKeyEvent over(QEvent::ShortcutOverride, Qt::Key_Delete, Qt::NoModifier);
            QApplication::sendEvent(view, &over);
            CHECK(over.isAccepted());
            QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
            QApplication::sendEvent(view, &del);
            CHECK(g1.curve("mix")->keys().size() == 2 && view->selection().empty() && doc.graph().find("Grade1"));

            // Undo takes it all back, step by step.
            while (puke::projectToJson(doc.graph()) != before && undo.canUndo()) undo.undo();
            CHECK(puke::projectToJson(doc.graph()) == before);
            QApplication::processEvents();
            CHECK(ce.list()->count() == 0 && view->curves().empty());
            w.bottomTabs().setCurrentIndex(0);
        }

        // --- Proxy in the viewer.
        {
            puke::Node& read1 = *doc.graph().find("Read1");
            doc.setViewed(&read1);
            ViewerCanvas* canvas = viewer.canvas();
            CHECK(waitFor([&] { return !viewer.busy(); }));
            canvas->fit();
            CHECK(waitFor([&] { return !viewer.busy(); }));
            const auto visibleBefore = canvas->visibleRegion();
            auto* proxy = find<QComboBox>(viewer, "viewerProxy");
            CHECK(proxy && proxy->currentText() == "Full");
            proxy->setCurrentText("1/2");
            CHECK(waitFor([&] { return !viewer.busy() && canvas->result().scale == 0.5; }));
            // Half-size pixels: each the average of four full-size ones.
            CHECK((canvas->result().displayWindow == puke::Box{0, 0, 80, 45}));
            CHECK((canvas->result().fullFrame == puke::Box{0, 0, 160, 90}));  // the full-size frame, for drawing
            const float avg = (plate(20, 10, 1) + plate(21, 10, 1) + plate(20, 11, 1) + plate(21, 11, 1)) / 4;
            CHECK(std::fabs(viewerPixel(viewer, 10, 5, 1) - avg) < 1e-5f);
            // The view didn't move: drawing and editing stay in full-size pixels.
            CHECK(canvas->visibleRegion() == visibleBefore);

            // Roto points are picked at full-size positions in a proxy view.
            puke::Node& roto = doc.createNode("Roto", {1400, 0}, &read1);
            doc.setParam(roto, "shape", std::string("M 20 20 L 60 20 L 60 60 Z"));
            doc.setSelected(&roto);
            doc.setViewed(&roto);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            CHECK(viewer.rotoTool()->press({60, 20}, 1));
            viewer.rotoTool()->release({60, 20});
            CHECK((viewer.rotoTool()->selection() == std::pair{0, 1}));
            // At half size the matte's pixel (15, 15) is the average of full-size
            // (30..31, 30..31), inside the triangle.
            CHECK(viewerPixel(viewer, 15, 15, 3) == 1.0f);
            doc.removeNode(roto);
            proxy->setCurrentText("Full");
            CHECK(waitFor([&] { return !viewer.busy() && canvas->result().scale == 1.0; }));
        }

        // --- Picking a color from the viewer into a Color parameter.
        {
            QUndoStack& undo = doc.undoStack();
            puke::Node& read1 = *doc.graph().find("Read1");
            puke::Node& keyer = doc.createNode("Keyer", {1600, 0}, &read1);
            doc.setParam(keyer, "screen_color", puke::Color{0, 1, 0, 0.5});
            doc.setSelected(&keyer);
            doc.setViewed(&read1);  // the plate, not the key
            CHECK(waitForRender(viewer));
            ViewerCanvas* canvas = viewer.canvas();
            canvas->oneToOne();
            canvas->centerOn({80, 45});
            CHECK(waitFor([&] { return !viewer.busy(); }));
            auto mouse = [&](QEvent::Type t, QPointF image, Qt::MouseButtons held) {
                const QPointF at = canvas->toWidget(image);
                QMouseEvent e(t, at, canvas->mapToGlobal(at), Qt::LeftButton, held, Qt::NoModifier);
                QApplication::sendEvent(canvas, &e);
            };
            auto color = [&] { return std::get<puke::Color>(keyer.params().at("screen_color")); };

            auto* pick = find<QToolButton>(w.properties(), "pick_screen_color");
            CHECK(pick && !pick->isChecked() && !canvas->picking());
            if (pick) pick->click();
            CHECK(doc.colorPick() == "screen_color" && canvas->picking() && pick && pick->isChecked());

            // A click: that pixel's R, G and B; the parameter keeps its alpha.
            const int steps = undo.index();
            mouse(QEvent::MouseButtonPress, {10.5, 20.5}, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, {10.5, 20.5}, Qt::NoButton);
            CHECK(undo.index() == steps + 1 && undo.undoText() == "Pick Keyer1 screen_color");
            CHECK(std::fabs(color()[0] - plate(10, 20, 0)) < 1e-6 && std::fabs(color()[2] - plate(10, 20, 2)) < 1e-6);
            CHECK(color()[3] == 0.5);

            // A drag: the average of the box (3x3 pixels around (11, 21)),
            // as its own undo step; still picking afterwards.
            mouse(QEvent::MouseButtonPress, {10.5, 20.5}, Qt::LeftButton);
            mouse(QEvent::MouseMove, {11.5, 21.5}, Qt::LeftButton);
            mouse(QEvent::MouseMove, {12.5, 22.5}, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, {12.5, 22.5}, Qt::NoButton);
            CHECK(undo.index() == steps + 2);
            for (int c = 0; c < 3; ++c) CHECK(std::fabs(color()[c] - plate(11, 21, c)) < 1e-6);
            CHECK(canvas->picking());
            undo.undo();
            CHECK(std::fabs(color()[0] - plate(10, 20, 0)) < 1e-6);

            // Outside the picture: nothing.
            mouse(QEvent::MouseButtonPress, {-50, -50}, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, {-50, -50}, Qt::NoButton);
            CHECK(undo.index() == steps + 1);

            // Escape in the viewer stops, and so does selecting another node
            // or clicking the button again.
            QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(canvas, &esc);
            CHECK(doc.colorPick().empty() && !canvas->picking() && pick && !pick->isChecked());
            if (pick) pick->click();
            CHECK(canvas->picking());
            if (pick) pick->click();
            CHECK(!canvas->picking());
            if (pick) pick->click();
            doc.setSelected(&read1);
            CHECK(doc.colorPick().empty() && !canvas->picking());
            mouse(QEvent::MouseButtonPress, {30.5, 30.5}, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, {30.5, 30.5}, Qt::NoButton);
            CHECK(undo.index() == steps + 1);

            // The average itself: clipped to the image, nothing without RGB.
            puke::Image img(puke::Box{0, 0, 2, 1}, {"R", "G", "B"});
            img.pixel(0, 0)[0] = 1;
            img.pixel(1, 0)[0] = 3;
            const auto avg = averageColor(img, puke::Box{-5, -5, 5, 5});
            CHECK(avg && (*avg)[0] == 2 && (*avg)[3] == 1);
            CHECK(!averageColor(img, puke::Box{5, 5, 6, 6}));
            CHECK(!averageColor(puke::Image(puke::Box{0, 0, 1, 1}, {"A"}), puke::Box{0, 0, 1, 1}));
            doc.removeNode(keyer);
        }

        // --- An OFX overlay: the selected node's plugin takes the mouse first.
        {
            QUndoStack& undo = doc.undoStack();
            puke::Node& read1 = *doc.graph().find("Read1");
            puke::Node& point = doc.createNode("ofx:org.puke.test.Point", {1500, 0}, &read1);
            doc.setSelected(&point);
            doc.setViewed(&point);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            ViewerCanvas* canvas = viewer.canvas();
            canvas->fit();
            QApplication::processEvents();
            const int steps = undo.index();
            // The point defaults to canonical (10, 10): puke (10, 90 - 10).
            auto mouse = [&](QEvent::Type t, QPointF image, Qt::MouseButtons held) {
                const QPointF w = canvas->toWidget(image);
                QMouseEvent e(t, w, canvas->mapToGlobal(w), Qt::LeftButton, held, Qt::NoModifier);
                QApplication::sendEvent(canvas, &e);
            };
            mouse(QEvent::MouseButtonPress, {10, 80}, Qt::LeftButton);
            mouse(QEvent::MouseMove, {20, 70}, Qt::LeftButton);
            mouse(QEvent::MouseMove, {40, 50}, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, {40, 50}, Qt::NoButton);
            CHECK(point.hasParam("point") && (std::get<puke::Vec2>(point.params().at("point")) == puke::Vec2{40, 40}));
            CHECK(undo.index() == steps + 1);  // the whole drag, one step
            // A key the plugin handles: R resets.
            QKeyEvent r(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier, "r");
            QApplication::sendEvent(canvas, &r);
            CHECK((std::get<puke::Vec2>(point.params().at("point")) == puke::Vec2{10, 10}) && undo.index() == steps + 2);
            // A click away from the point isn't the plugin's.
            mouse(QEvent::MouseButtonPress, {100, 20}, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, {100, 20}, Qt::NoButton);
            CHECK(undo.index() == steps + 2);
            undo.undo();
            undo.undo();
            CHECK(!point.hasParam("point"));
            // Another node selected: no overlay.
            doc.setSelected(&read1);
            mouse(QEvent::MouseButtonPress, {10, 80}, Qt::LeftButton);
            mouse(QEvent::MouseMove, {40, 50}, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, {40, 50}, Qt::NoButton);
            CHECK(!point.hasParam("point"));

            // --- An OFX parameter interact: the plugin's "level" bar, in the
            // properties panel instead of the usual slider.
            doc.setSelected(&point);
            QApplication::processEvents();
            auto* area = find<ParamInteractWidget>(w.properties(), "interact_level");
            CHECK(area != nullptr);
            CHECK(!paramWidget<QDoubleSpinBox>(w, "level") && paramWidget<QDoubleSpinBox>(w, "point"));
            if (area) {
                CHECK(area->height() == 20 && area->width() >= 40);  // the plugin's preferred height and minimum width
                const double wide = area->width();
                auto press = [&](QEvent::Type t, QPointF at, Qt::MouseButtons held) {
                    QMouseEvent e(t, at, area->mapToGlobal(at), Qt::LeftButton, held, Qt::NoModifier);
                    QApplication::sendEvent(area, &e);
                };
                // The bar is the bottom half (y 10..20, y down here).
                press(QEvent::MouseButtonPress, {wide / 4, 15}, Qt::LeftButton);
                press(QEvent::MouseMove, {wide / 2, 15}, Qt::LeftButton);
                press(QEvent::MouseMove, {wide * 3 / 4, 15}, Qt::LeftButton);
                press(QEvent::MouseButtonRelease, {wide * 3 / 4, 15}, Qt::NoButton);
                CHECK(point.hasParam("level") && std::get<double>(point.params().at("level")) == 0.75);
                CHECK(undo.index() == steps + 1);  // the whole drag, one step
                CHECK(undo.undoText() == "Edit Point1 level");
                // The top half isn't the plugin's: nothing changes.
                press(QEvent::MouseButtonPress, {wide / 4, 5}, Qt::LeftButton);
                press(QEvent::MouseButtonRelease, {wide / 4, 5}, Qt::NoButton);
                CHECK(undo.index() == steps + 1);
                // A key the plugin handles: Z zeroes it.
                QKeyEvent z(QEvent::KeyPress, Qt::Key_Z, Qt::NoModifier, "z");
                QApplication::sendEvent(area, &z);
                CHECK(std::get<double>(point.params().at("level")) == 0.0 && undo.index() == steps + 2);
                undo.undo();
                undo.undo();
                CHECK(!point.hasParam("level"));
            }
            // Deleting the node while its interact is shown: the panel lets go of it.
            doc.removeNode(point);
            QApplication::processEvents();
            CHECK(!find<ParamInteractWidget>(w.properties(), "interact_level"));
        }

        // --- An OFX 1.5 overlay drawn with the Draw suite: painted with a
        // QPainter, so it shows even here, with no OpenGL.
        {
            puke::Node& read1 = *doc.graph().find("Read1");
            puke::Node& marker = doc.createNode("ofx:org.puke.test.Marker", {1600, 0}, &read1);
            doc.setViewed(&marker);
            doc.setSelected(&read1);  // no overlay yet
            CHECK(waitFor([&] { return !viewer.busy(); }));
            ViewerCanvas* canvas = viewer.canvas();
            canvas->fit();
            QApplication::processEvents();
            // The marker's point is canonical (20, 20): puke (20, 90 - 20). Its
            // square (17..23 each way) is white; its line strip red, from the
            // point 10 right, then 10 up (puke: y 70 to 60).
            auto pixel = [&](const QImage& img, QPointF image) {
                return img.pixelColor((canvas->toWidget(image) * img.devicePixelRatio()).toPoint());
            };
            auto anyRed = [&](const QImage& img) {
                for (double y = 69; y > 61; y -= 0.25)
                    if (const QColor c = pixel(img, {30, y}); c.red() > 200 && c.green() < 60 && c.blue() < 60) return true;
                return false;
            };
            const QImage before = canvas->grab().toImage();
            doc.setSelected(&marker);
            QApplication::processEvents();
            const QImage after = canvas->grab().toImage();
            CHECK(pixel(after, {18, 72}) == QColor(Qt::white) && pixel(before, {18, 72}) != QColor(Qt::white));
            CHECK(anyRed(after) && !anyRed(before));
            doc.removeNode(marker);
            QApplication::processEvents();
        }

        // --- Caching ahead gives way to the screen: a background frame stuck
        // in a slow plugin (Stall, from frame 2 on) is cancelled when an edit
        // needs the viewer, rather than making it wait for the frame.
        {
            const puke::ProjectSettings saved = doc.settings();
            puke::ProjectSettings range = saved;
            range.firstFrame = 1;
            range.lastFrame = 3;
            doc.setSettings(range);
            doc.setFrame(1);
            puke::Node& source = doc.createNode("Constant", {1700, 0});
            puke::Node& stall = doc.createNode("ofx:org.puke.test.Stall", {1700, 80}, &source);
            puke::Node& grade = doc.createNode("Grade", {1700, 160}, &stall);
            doc.setViewed(&grade);
            CHECK(waitFor([&] { return !viewer.busy(); }));
            viewer.setCacheAhead(true);
            CHECK(waitFor([&] { return viewer.cachingAhead(); }));
            runEventsFor(200);
            CHECK(viewer.cachingAhead());  // frame 2, waiting in the plugin
            QElapsedTimer took;
            took.start();
            doc.setParam(grade, "multiply", 2.0);
            CHECK(waitFor([&] { return !viewer.busy(); }, 5000) && took.elapsed() < 5000);  // not the plugin's 10 s
            CHECK(viewer.canvas()->result().error.isEmpty());
            viewer.setCacheAhead(false);
            doc.setParam(grade, "multiply", 1.0);  // and lets go of any frame it was on
            CHECK(waitFor([&] { return !viewer.busy() && !viewer.cachingAhead(); }, 5000));
            doc.removeNode(grade);
            doc.removeNode(stall);
            doc.removeNode(source);
            doc.setSettings(saved);
        }

        // --- An AI assistant working on the open project (AssistantServer).
        {
            AssistantServer& as = w.assistant();
            QUndoStack& undo = doc.undoStack();
            auto ask = [&](const std::string& line) { return nlohmann::json::parse(as.handle(line)); };
            auto ok = [](const nlohmann::json& r) { return r.contains("result") && !r.contains("error"); };
            doc.newDocument();
            const auto hello = ask(R"({"id": 7, "method": "hello"})");
            CHECK(hello["id"] == 7 && hello["result"]["protocol"] == 1);
            const auto p0 = ask(R"({"id": 1, "method": "project"})");
            CHECK(ok(p0) && p0["result"]["unsaved_changes"] == false && p0["result"]["viewed"].is_null());

            // Edits, each one undo step named for the assistant.
            std::vector<std::string> touched;
            auto touch = QObject::connect(&as, &AssistantServer::nodeTouched, [&](puke::Node* n) { touched.push_back(n->name()); });
            const std::string platePath = (dir / "plate.exr").string();
            auto r = ask(R"({"id": 2, "method": "create_node", "params": {"type": "Read", "name": "Plate",
                            "params": {"file": ")" + platePath + R"("}, "position": [0, 0]}})");
            CHECK(ok(r) && r["result"]["name"] == "Plate" && undo.undoText() == "Assistant: create Read");
            puke::Node* plate = doc.graph().find("Plate");
            CHECK(plate && plate->param<std::string>("file", "") == platePath);
            const int afterRead = undo.index();
            r = ask(R"({"id": 3, "method": "create_node", "params": {"type": "Transform", "inputs": ["Plate"],
                       "params": {"rotate": 10, "scale": [2, 2]}}})");
            puke::Node* xf = doc.graph().find(r["result"]["name"].get<std::string>());
            CHECK(ok(r) && xf && xf->input(0) == plate && undo.index() == afterRead + 1);
            if (xf) {
                CHECK((xf->param<puke::Vec2>("center", {}) == puke::Vec2{80, 45}));  // as a user's Transform: centred
                CHECK((xf->position() && (*xf->position())[1] == 80));            // below its input
            }
            r = ask(R"({"id": 4, "method": "set_keys", "params": {"node": "Plate", "param": "first",
                       "keys": [[1001, 1], [1010]]}})");
            CHECK(r.contains("error") && undo.index() == afterRead + 1 && !plate->animated("first"));  // nothing recorded
            r = ask(R"({"method": "set_keys", "params": {"node": ")" + (xf ? xf->name() : "") +
                    R"(", "param": "rotate", "keys": [[1001, 0], [1010, 90]], "interpolation": "linear"}})");
            CHECK(ok(r) && xf && xf->animated("rotate") && xf->curve("rotate")->keys().size() == 2);
            const auto p1 = ask(R"({"method": "project"})");
            CHECK(p1["result"]["revision"] != p0["result"]["revision"] && p1["result"]["unsaved_changes"] == true);
            CHECK(puke::projectFromJson(p1["result"]["json"].get<std::string>(), "test").find("Plate"));

            // A request that fails part way leaves nothing behind.
            const std::size_t count = doc.graph().nodes().size();
            const int steps = undo.index();
            r = ask(R"({"method": "create_node", "params": {"type": "Grade", "name": "Plate"}})");  // name taken
            CHECK(r.contains("error") && doc.graph().nodes().size() == count && undo.index() == steps);
            r = ask(R"({"method": "create_node", "params": {"type": "Grade", "params": {"gain": [1, 2, 3]}}})");
            CHECK(r.contains("error") && std::string(r["error"]).find("gain") != std::string::npos);
            CHECK(doc.graph().nodes().size() == count && undo.index() == steps);
            r = ask(R"({"method": "set_params", "params": {"node": "Nobody", "params": {}}})");
            CHECK(r.contains("error") && std::string(r["error"]).find("Plate") != std::string::npos);  // lists the nodes
            CHECK(ask("{not json")["error"].get<std::string>().find("not JSON") == 0);
            CHECK(ask(R"({"method": "fly"})").contains("error"));

            // Undo: the assistant's own steps only.
            r = ask(R"({"method": "undo"})");
            CHECK(ok(r) && r["result"]["undone"].get<std::string>().find("Assistant: animate") == 0);
            doc.setParam(*plate, "outside", std::string("black"));  // the user, meanwhile
            r = ask(R"({"method": "undo"})");
            CHECK(r.contains("error") && std::string(r["error"]).find("the user's") != std::string::npos);
            CHECK(plate->param<std::string>("outside", "") == "black");
            undo.undo();  // the user's own undo

            // Showing a node; renaming and deleting.
            r = ask(R"({"method": "show", "params": {"node": "Plate", "frame": 1002}})");
            CHECK(ok(r) && doc.viewed() == plate && doc.selected() == plate && doc.frame() == 1002);
            // Made and shown nodes are brought into view in the graph.
            QObject::disconnect(touch);
            CHECK(touched.size() == 3 && touched[0] == "Plate" && touched[2] == "Plate");
            r = ask(R"({"method": "rename_node", "params": {"node": "Plate", "new_name": "BG"}})");
            CHECK(ok(r) && plate->name() == "BG");
            r = ask(R"({"method": "delete_node", "params": {"node": "BG"}})");
            CHECK(ok(r) && r["result"]["users"].size() == 1 && !doc.graph().find("BG"));
            ask(R"({"method": "undo"})");
            CHECK(doc.graph().find("BG"));

            // Unsaved work isn't thrown away without saying so.
            r = ask(R"({"method": "new_project"})");
            CHECK(r.contains("error") && std::string(r["error"]).find("unsaved") != std::string::npos);
            CHECK(doc.graph().find("BG"));
            const std::string saved = (dir / "assistant.puke").string();
            r = ask(R"({"method": "save_project", "params": {"path": ")" + saved + R"("}})");
            CHECK(ok(r) && fs::exists(saved) && !doc.dirty());
            r = ask(R"({"method": "set_project", "params": {"first_frame": 10, "last_frame": 5}})");
            CHECK(r.contains("error") && !doc.dirty());
            r = ask(R"({"method": "new_project"})");
            CHECK(ok(r) && doc.graph().nodes().empty());
            r = ask(R"({"method": "load_project", "params": {"path": ")" + saved + R"("}})");
            CHECK(ok(r) && doc.graph().find("BG") && doc.path() == QString::fromStdString(saved));

            // Over a socket, as the MCP server talks to it; one listener at a time.
            const QString sock = QString::fromStdString((dir / "assistant.sock").string());
            qputenv("PUKE_SOCKET", sock.toLocal8Bit());
            auto* listen = w.findChild<QAction*>("actionAssistantListen");
            CHECK(listen && !listen->isChecked() && !as.listening());
            if (listen) listen->trigger();
            CHECK(as.listening() && listen && listen->isChecked() && fs::exists(sock.toStdString()));
            auto* status = w.findChild<QLabel*>("assistantStatus");
            CHECK(status && status->text() == "Assistant: listening");
            {
                QLocalSocket client;
                client.connectToServer(sock);
                CHECK(client.waitForConnected(2000));
                CHECK(waitFor([&] { return as.clients() == 1; }) && status && status->text() == "Assistant: connected");
                client.write(R"({"id": 9, "method": "set_params", "params": {"node": "BG", "params": {"first": 1001}}})"
                             "\n" R"({"id": 10, "method": "hello"})" "\n");
                CHECK(waitFor([&] {
                    if (client.canReadLine()) return true;
                    client.waitForReadyRead(10);
                    return false;
                }));
                const auto a1 = nlohmann::json::parse(client.readLine().toStdString());
                CHECK(a1["id"] == 9 && a1.contains("result") && doc.graph().find("BG")->param<int>("first", 0) == 1001);
                CHECK(waitFor([&] {
                    if (client.canReadLine()) return true;
                    client.waitForReadyRead(10);
                    return false;
                }));
                CHECK(nlohmann::json::parse(client.readLine().toStdString())["id"] == 10);
                // Another puke_gui can't take the socket while this one has it.
                AssistantServer other(doc, viewer);
                QString why;
                CHECK(!other.listen(&why) && why.contains("already listening"));
                client.disconnectFromServer();
            }
            CHECK(waitFor([&] { return as.clients() == 0; }));
            listen->trigger();
            CHECK(!as.listening() && status->text().isEmpty());
            qunsetenv("PUKE_SOCKET");
            doc.newDocument();
        }

        // --- Bringing in images: sequences found on disk, typed paths,
        // and files dropped on the node graph.
        {
            QUndoStack& undo = doc.undoStack();
            const std::string seqPattern = (dir / "seq.####.exr").string();
            auto has = [](const puke::Node& n, const char* key, const puke::ParamValue& v) {
                auto it = n.params().find(key);
                return it != n.params().end() && it->second == v;
            };
            // Importing: two frames of one sequence and a still make two Reads.
            const std::size_t before = doc.graph().nodes().size();
            const int steps = undo.index();
            std::vector<puke::Node*> made = doc.importFiles(
                {QString::fromStdString((dir / "seq.1002.exr").string()), QString::fromStdString((dir / "seq.1001.exr").string()),
                 QString::fromStdString((dir / "plate.exr").string()), QString::fromStdString(dir.string()),  // a folder: skipped
                 QString::fromStdString((dir / "nothing.exr").string())},
                {2000, 0});
            CHECK(made.size() == 2 && doc.graph().nodes().size() == before + 2);
            if (made.size() == 2) {
                CHECK(std::string(made[0]->typeName()) == "Read" && has(*made[0], "file", seqPattern));
                CHECK(has(*made[0], "first", 1001) && has(*made[0], "last", 1003));
                CHECK(has(*made[1], "file", (dir / "plate.exr").string()) && !made[1]->hasParam("first"));
                CHECK((made[1]->position() == puke::Vec2{2130, 0}) && made[0]->input(0) == nullptr);
            }
            CHECK(undo.index() == steps + 1);  // one step
            undo.undo();
            CHECK(doc.graph().nodes().size() == before);
            CHECK(doc.importFiles({QString::fromStdString((dir / "plate.exr").string() + ".txt")}, {}).empty());
            CHECK(undo.index() == steps);  // nothing to import: no step

            // A Read's file typed as a pattern fills in its range; browsing to
            // one frame (setReadFile as the dialog does) picks the sequence.
            puke::Node& r = doc.createNode("Read", {2000, 200});
            doc.setSelected(&r);
            QApplication::processEvents();
            auto* fileEdit = paramWidget<QLineEdit>(w, "file");
            CHECK(fileEdit && paramWidget<QToolButton>(w, "file"));
            if (fileEdit) {
                fileEdit->setText(QString::fromStdString(seqPattern));
                emit fileEdit->editingFinished();
                CHECK(has(r, "file", seqPattern) && has(r, "first", 1001) && has(r, "last", 1003));
                undo.undo();  // file and range together
                CHECK(!r.hasParam("first") && !has(r, "file", seqPattern));
                // A plain file leaves the range alone.
                doc.setParam(r, "first", 5);
                fileEdit->setText(QString::fromStdString((dir / "seq.1002.exr").string()));
                emit fileEdit->editingFinished();
                CHECK(has(r, "file", (dir / "seq.1002.exr").string()) && has(r, "first", 5));
            }
            doc.setReadFile(r, (dir / "seq.1003.exr").string(), true);
            CHECK(has(r, "file", seqPattern) && has(r, "first", 1001) && has(r, "last", 1003));
            doc.setReadFile(r, (dir / "plate.exr").string(), true);  // not part of a sequence
            CHECK(has(r, "file", (dir / "plate.exr").string()));
            doc.removeNode(r);

            // Dropping on the graph: Reads where the drop is, selected.
            NodeGraphView& gv = w.graphView();
            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(QString::fromStdString((dir / "seq.1001.exr").string()))});
            const QPoint at = gv.viewport()->rect().center();
            QDragEnterEvent enter(at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            enter.setAccepted(false);  // (events start accepted)
            QApplication::sendEvent(gv.viewport(), &enter);
            CHECK(enter.isAccepted());
            QDropEvent drop(at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            drop.setAccepted(false);  // (events start accepted)
            QApplication::sendEvent(gv.viewport(), &drop);
            CHECK(drop.isAccepted() && doc.graph().nodes().size() == before + 1);
            const std::vector<puke::Node*> selected = gv.selectedNodes();
            CHECK(selected.size() == 1 && selected[0] && has(*selected[0], "file", seqPattern));
            if (!selected.empty() && selected[0]) {
                const QPointF scene = gv.mapToScene(at);
                const auto p = selected[0]->position();
                CHECK(p && std::fabs((*p)[0] - (scene.x() - 50)) < 1 && std::fabs((*p)[1] - (scene.y() - 15)) < 1);
            }
            // Something that isn't a file (text, a web link) isn't taken.
            QMimeData text;
            text.setText("hello");
            QDragEnterEvent other(at, Qt::CopyAction, &text, Qt::LeftButton, Qt::NoModifier);
            other.setAccepted(false);  // (events start accepted)
            QApplication::sendEvent(gv.viewport(), &other);
            CHECK(!other.isAccepted());
            undo.undo();
            CHECK(doc.graph().nodes().size() == before);
        }

        if (const char* shot = std::getenv("PUKE_GUI_SCREENSHOT")) {
            doc.setParam(*doc.graph().find("Grade1"), "multiply", puke::Color{1.4, 1.1, 0.8, 1});
            doc.setParam(*doc.graph().find("Transform1"), "rotate", 12.0);
            doc.setParam(*doc.graph().find("Transform1"), "scale", puke::Vec2{0.6, 0.6});
            doc.setParam(*doc.graph().find("Merge1"), "operation", std::string("over"));
            doc.setSelected(doc.graph().find("Grade1"));
            w.graphView().selectNodes({doc.graph().find("Read1"), doc.graph().find("Grade1"), doc.graph().find("Transform1")});
            w.graphView().createAt("Backdrop", {});
            doc.setParam(*doc.graph().find("Backdrop1"), "label", std::string("Plate prep"));
            // A Roto over the result, selected, so its shape shows in the viewer.
            puke::Node& roto = doc.createNode("Roto", {0, 400}, doc.graph().find("Merge1"));
            doc.setParam(roto, "shape", std::string("M 30 20 C 70 5 120 20 125 45 L 95 80 C 60 85 20 70 30 20 Z"));
            doc.setParam(roto, "feather", 6.0);
            doc.setParam(roto, "output", std::string("rgba"));
            doc.setParam(roto, "color", puke::Color{0.9, 0.5, 0.2, 0.6});
            doc.setSelected(&roto);
            doc.setViewed(&roto);
            CHECK(waitForRender(viewer));
            // Animated: keys on the timeline and filled key buttons.
            doc.setFrame(1001);
            doc.setKey(roto, "opacity", 1.0);
            doc.setFrame(1003);
            doc.setKey(roto, "opacity", 0.5);
            doc.setFrame(1002);
            doc.setKey(roto, "feather", 6.0);
            CHECK(waitForRender(viewer));
            viewer.rotoTool()->press({125, 45}, 2);  // select a point, to show its handles
            viewer.rotoTool()->release({125, 45});
            w.graphView().fitAll();
            QApplication::processEvents();
            w.grab().save(QString::fromUtf8(shot));
        }
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "unexpected exception: %s\n", ex.what());
        ++test::failures;
    }
    if (test::failures == 0) fs::remove_all(dir);
    return test::finish("GUI");
}
