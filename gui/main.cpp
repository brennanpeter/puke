// puke_gui: the puke desktop application.
//
//   puke_gui [--listen] [project.puke]
//
// --listen: let AI assistants connect (Assistant menu), through puke's MCP
// server: python/puke_mcp.py --gui (puke-mcp --gui, installed).
// --version: print the version and stop.

#include <QApplication>
#include <cstdio>
#include <cstring>

#include "MainWindow.h"

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--version") == 0) {  // before Qt, which needs a display
            std::printf("puke_gui %s\n", PUKE_VERSION);
            return 0;
        }
    QApplication app(argc, argv);
    QApplication::setApplicationName("puke");
    QApplication::setApplicationVersion(PUKE_VERSION);

    pukegui::applyTheme();

    pukegui::MainWindow window;
    window.show();
    QStringList args = QApplication::arguments().mid(1);
    if (args.removeAll("--listen") > 0) window.setAssistantListening(true);
    if (!args.isEmpty()) window.openProject(args[0]);
    return QApplication::exec();
}
