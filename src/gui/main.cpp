// LibreUVVis: the graphical program.
//   LibreUVVis [--server NAME] [--settings FILE] [--data-root DIR] [--theme dark|light]
//              [--demo lambda750|uv2101pc [--mode single|series|queue]] [FILE.SPC|FILE.csv]
// Environment: LIBREUVVIS_SHOT=file.png[,seconds] saves a picture of the window and quits (tests, documentation).
#include "gui/mainwindow.h"
#include "gui/theme.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QStyleFactory>
#include <QTimer>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName("LibreUVVis");
    QApplication::setOrganizationName("LibreUVVis");
    QApplication::setApplicationVersion(LIBREUVVIS_VERSION);
    QCommandLineParser cl;
    cl.setApplicationDescription("UV/Vis spectrophotometers: PerkinElmer Lambda 750/900, Shimadzu UV-2101PC");
    cl.addHelpOption();
    cl.addVersionOption();
    QCommandLineOption server("server", "Local API name for agents (default libreuvvis-<user>).", "name",
                              uvvis::defaultServerName());
    QCommandLineOption settings("settings", "Settings file (default: the program's settings.ini).", "file");
    QCommandLineOption dataRoot("data-root", "Where measurements are saved (default: the setting, ~/LibreUVVis).", "dir");
    QCommandLineOption theme("theme", "dark (default) or light.", "name", "dark");
    QCommandLineOption demo("demo", "Connect to a simulator, measure a blank and samples (lambda750 or uv2101pc).",
                            "instrument");
    QCommandLineOption mode("mode", "With --demo: single, series or queue.", "mode", "single");
    for (const auto& o : {server, settings, dataRoot, theme, demo, mode}) cl.addOption(o);
    cl.addPositionalArgument("file", "A spectrum to open (.SPC, .csv).");
    cl.process(app);

    QApplication::setStyle(QStyleFactory::create("Fusion"));
    Theme::apply(&app, cl.value(theme));
    MainWindow w(cl.value(server), cl.value(settings), cl.value(dataRoot));
    w.show();
    if (!cl.positionalArguments().isEmpty())
        w.session()->handle({{"cmd", "open"}, {"path", cl.positionalArguments().first()}});
    if (cl.isSet(demo))
        QTimer::singleShot(100, &w, [&w, k = cl.value(demo), m = cl.value(mode)] { w.runDemo(k, m); });

    const QString shot = qEnvironmentVariable("LIBREUVVIS_SHOT");
    if (!shot.isEmpty()) {
        const QStringList p = shot.split(',');
        const int ms = int((p.size() > 1 ? p[1].toDouble() : 3) * 1000);
        QTimer::singleShot(ms, &w, [&w, p] {
            w.grab().save(p[0]);
            QApplication::quit();
        });
    }
    return app.exec();
}
