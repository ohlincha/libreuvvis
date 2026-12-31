// LibreUVVis: the graphical program.
//   LibreUVVis [--server NAME] [--settings FILE] [--data-root DIR] [--theme dark|light]
//              [--demo lambda750|uv2101pc|gbc920|uv3100pc [--mode single|series|queue]] [FILE.SPC|FILE.csv]
// Environment: LIBREUVVIS_SHOT=file.png[,seconds[,menu entry]] saves a picture of the window (and of the dialog the
// menu entry opens, as file-dialog.png) and quits (tests, documentation).
#include <cstdio>
#include <QGuiApplication>
#include <QDir>
#include <QScreen>
#include <algorithm>
#include "gui/mainwindow.h"
#include "gui/onscreen.h"
#include "gui/theme.h"
#include "gui/uilog.h"
#include "core/applog.h"

#include <QAction>
#include <QApplication>
#include <QMessageBox>
#include <QHelpEvent>
#include <QTextDocument>
#include <QToolTip>
#include <QCommandLineParser>
#include <QStyleFactory>
#include <QTimer>

// Every tooltip: wrapped to a readable width and shown for 30 s (Qt's default is one line, a few seconds).
class ToolTips : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject* o, QEvent* e) override {
        if (e->type() != QEvent::ToolTip) return false;
        auto* w = qobject_cast<QWidget*>(o);
        if (!w || w->toolTip().isEmpty()) return false;
        QString t = w->toolTip();
        if (!Qt::mightBeRichText(t)) t = t.toHtmlEscaped().replace('\n', "<br>");
        t = "<table width=380><tr><td>" + t + "</td></tr></table>";
        QToolTip::showText(static_cast<QHelpEvent*>(e)->globalPos(), t, w, {}, 30000);
        return true;
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName("LibreUVVis");
    QApplication::setOrganizationName("LibreUVVis");
    QApplication::setApplicationVersion(LIBREUVVIS_VERSION);
    uvvis::AppLog::instance().installHandlers();   // Qt warnings and crashes into the log (opened below)
    QCommandLineParser cl;
    cl.setApplicationDescription("UV/Vis spectrophotometers: PerkinElmer Lambda 750/900, Shimadzu UV-2101PC, GBC UV/VIS 920, VWR UV-3100PC");
    cl.addHelpOption();
    cl.addVersionOption();
    QCommandLineOption server("server", "Local API name for agents (default libreuvvis-<user>).", "name",
                              uvvis::defaultServerName());
    QCommandLineOption settings("settings", "Settings file (default: the program's settings.ini).", "file");
    QCommandLineOption dataRoot("data-root", "Where measurements are saved (default: the setting, ~/LibreUVVis).", "dir");
    QCommandLineOption theme("theme", "dark, light or system (default: as chosen in Settings → Appearance).", "name");
    QCommandLineOption demo("demo", "Connect to a simulator, measure a blank and samples (lambda750, uv2101pc, gbc920 or uv3100pc).",
                            "instrument");
    QCommandLineOption mode("mode", "With --demo: single, wavelength, series, spectra, spectra-split, queue or calibration.", "mode", "single");
    for (const auto& o : {server, settings, dataRoot, theme, demo, mode}) cl.addOption(o);
    cl.addPositionalArgument("file", "A spectrum to open (.SPC, .UVD, .csv).");
    cl.process(app);

    QApplication::setStyle(QStyleFactory::create("Fusion"));
    app.installEventFilter(new ToolTips(&app));
    Theme::apply(&app, cl.isSet(theme) ? cl.value(theme) : QStringLiteral("dark"));
    app.installEventFilter(new UiLog(&app));   // before the window: it sees every menu entry being added
    // a demo never uses the user's settings, data or API name: its own in temp unless given
    QString serverName = cl.value(server), settingsFile = cl.value(settings), root = cl.value(dataRoot);
    if (cl.isSet(demo)) {
        const QString tmp = QDir(QDir::tempPath()).filePath(QStringLiteral("LibreUVVis-demo"));
        if (settingsFile.isEmpty()) settingsFile = tmp + QStringLiteral("/settings.ini");
        if (root.isEmpty()) root = tmp + QStringLiteral("/data");
        if (!cl.isSet(server)) serverName = QStringLiteral("libreuvvis-demo");   // (the option has a default)
        if (!qEnvironmentVariableIsSet("LIBREUVVIS_SHOT_USER")) qputenv("LIBREUVVIS_SHOT_USER", "guest");
    }
    MainWindow w(serverName, settingsFile, root);
    // the troubleshooting log, always on: <data folder>/logs/app-<date>.jsonl, and each session's events.jsonl
    uvvis::AppLog::instance().setContextProvider([&w] { return w.logContext(); });
    const bool crashed = uvvis::AppLog::instance().open(w.workflow()->store().root() + "/logs");
    // applied again once the window exists: on X11 the font set before it (Inter) was replaced by the desktop's
    w.setTheme(cl.isSet(theme) ? cl.value(theme) : w.workflow()->settings().value("gui/theme", "dark").toString(), false);
    // never larger than the screen (selenium: 1536x864 at 125 %); small screens start maximised
    if (const QString scr = qEnvironmentVariable("LIBRE_SCREEN"); !scr.isEmpty())   // demonstrations: on this screen
        for (QScreen* sc : QGuiApplication::screens())
            if (sc->name() == scr) w.move(sc->availableGeometry().topLeft() + QPoint(40, 40));
    if (qEnvironmentVariableIsSet("LIBRE_MAXIMIZED")) {   // demonstrations: the whole screen
        w.showMaximized();
        // again once mapped: some window managers drop the first request
        QTimer::singleShot(400, &w, [&w] { w.setWindowState(w.windowState() | Qt::WindowMaximized); });
    } else if (QScreen* scr = w.screen()) {
        const QRect avail = scr->availableGeometry();
        if (w.width() > avail.width() - 40 || w.height() > avail.height() - 40) {
            w.resize(std::min(w.width(), avail.width() - 40), std::min(w.height(), avail.height() - 60));
            w.showMaximized();
        } else {
            uvvis::keepOnScreen(&w);
            w.show();
        }
        // again once the window manager has added the title bar (or refused to maximise): its top never above the screen
        // (and once more for a slow window manager whose decorations come later)
        for (int ms : {400, 1500}) QTimer::singleShot(ms, &w, [&w] { uvvis::keepOnScreen(&w); });
    } else {
        w.show();
    }
    if (!cl.positionalArguments().isEmpty())
        QTimer::singleShot(0, &w, [&w, f = cl.positionalArguments().first()] { w.openPath(f); });
    if (cl.isSet(demo))
        QTimer::singleShot(100, &w, [&w, k = cl.value(demo), m = cl.value(mode)] { w.runDemo(k, m); });

    if (crashed && !cl.isSet(demo))
        QTimer::singleShot(300, &w, [&w] {
            QMessageBox::information(&w, "LibreUVVis", "LibreUVVis closed unexpectedly last time. Its log was kept.");
        });

    const QString shot = qEnvironmentVariable("LIBREUVVIS_SHOT");
    if (!shot.isEmpty()) {
        const QStringList p = shot.split(',');
        const int ms = int((p.size() > 1 ? p[1].toDouble() : 3) * 1000);
        if (p.size() > 2)   // a menu entry to open first (its text without &, e.g. "Connect"): the dialog is saved too
            QTimer::singleShot(std::max(200, ms - 1500), &w, [&w, p] {
                for (QAction* a : w.findChildren<QAction*>())
                    if (a->text().remove('&').startsWith(p[2])) return a->trigger();
            });
        QTimer::singleShot(ms, &w, [&w, p] {
            w.grab().save(p[0]);
            if (qEnvironmentVariableIsSet("LIBREUVVIS_DUMP"))
                for (QWidget* x : w.findChildren<QWidget*>())
                    if (x->objectName() == "sidePanel" || x->inherits("QStackedWidget"))
                        fprintf(stderr, "%s %s %d,%d %dx%d vis=%d\n", x->metaObject()->className(),
                                qPrintable(x->objectName()), x->x(), x->y(), x->width(), x->height(), x->isVisible());
            fprintf(stderr, "window %dx%d, minimum %dx%d\n", w.width(), w.height(), w.minimumSizeHint().width(),
                    w.minimumSizeHint().height());
            for (QWidget* t : QApplication::topLevelWidgets())   // an open dialog too: x-dialog.png
                if (t != &w && t->isVisible() && t->inherits("QDialog")) t->grab().save(QString(p[0]).replace(".png", "-dialog.png"));
            w.quitWithoutAsking();   // a running demo measurement must not ask "Quit?"
        });
    }
    const int rc = app.exec();
    uvvis::AppLog::instance().setContextProvider({});
    uvvis::AppLog::instance().close();
    return rc;
}
