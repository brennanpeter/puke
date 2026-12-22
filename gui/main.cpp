// puke_gui: the puke desktop application.
//
//   puke_gui [--listen] [project.puke]
//
// --listen: let AI assistants connect (Assistant menu), through puke's MCP
// server: python/puke_mcp.py --gui.

#include <QApplication>

#include "MainWindow.h"

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName("puke");

    pukegui::applyTheme();

    pukegui::MainWindow window;
    window.show();
    QStringList args = QApplication::arguments().mid(1);
    if (args.removeAll("--listen") > 0) window.setAssistantListening(true);
    if (!args.isEmpty()) window.openProject(args[0]);
    return QApplication::exec();
}
