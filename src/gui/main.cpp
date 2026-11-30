// LibreUVVis: the graphical program.
//   LibreUVVis [--server NAME] [--demo lambda750|uv2101pc] [FILE.SPC|FILE.csv]
// Environment: LIBREUVVIS_SHOT=file.png[,seconds] saves a picture of the window and quits (tests, documentation).
#include "gui/mainwindow.h"

#include <QApplication>
#include <QCommandLineParser>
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
    QCommandLineOption demo("demo", "Connect to a simulator and scan (lambda750 or uv2101pc).", "instrument");
    cl.addOption(server);
    cl.addOption(demo);
    cl.addPositionalArgument("file", "A spectrum to open (.SPC, .csv).");
    cl.process(app);

    MainWindow w(cl.value(server));
    w.show();
    if (!cl.positionalArguments().isEmpty())
        w.session()->handle({{"cmd", "open"}, {"path", cl.positionalArguments().first()}});
    if (cl.isSet(demo)) QTimer::singleShot(100, &w, [&w, &cl, &demo] { w.runDemo(cl.value(demo)); });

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
