// The troubleshooting log: a session's events.jsonl has the context, UI actions, dialogs with their answers and
// setting changes; the report's zip writer makes files that unzip reads.
#include "core/applog.h"
#include "core/session.h"
#include "core/workflow.h"
#include "core/zipwriter.h"
#include "gui/uilog.h"

#include <QApplication>
#include <QJsonDocument>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

using namespace uvvis;

static QList<QJsonObject> readJsonl(const QString& path) {
    QList<QJsonObject> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return out;
    for (const QByteArray& l : f.readAll().split('\n'))
        if (!l.trimmed().isEmpty()) out << QJsonDocument::fromJson(l).object();
    return out;
}

class TestLogging : public QObject {
    Q_OBJECT
private slots:
    void sessionLogHasEverything() {
        QTemporaryDir dir;
        qApp->installEventFilter(new UiLog(qApp));
        const bool crashed = AppLog::instance().open(dir.filePath("logs"));
        QVERIFY(!crashed);
        Session session;
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        session.setLogDir(dir.filePath("sessions"));
        Workflow wf(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        QVERIFY(session.handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}})["ok"].toBool());
        QVERIFY(session.waitIdle(30000));
        const QString log = session.state()["log_file"].toString();
        QVERIFY(QFile::exists(log));

        QPushButton b("Measure");
        b.show();
        QTest::mouseClick(&b, Qt::LeftButton);
        QMessageBox m(QMessageBox::Question, "Disconnect", "Disconnect? The time series stops.",
                      QMessageBox::Yes | QMessageBox::No);
        QTimer::singleShot(200, &m, [&m] { m.button(QMessageBox::No)->click(); });
        m.exec();
        wf.settings().setValue("gui/theme", "light");
        wf.settings().setValue("gui/theme", "dark");

        const QList<QJsonObject> ev = readJsonl(log);
        auto find = [&](const std::function<bool(const QJsonObject&)>& f) {
            for (const QJsonObject& o : ev)
                if (f(o)) return o;
            return QJsonObject();
        };
        for (const QJsonObject& o : ev) QVERIFY2(o["t"].toDouble() > 1.7e9, qPrintable(QJsonDocument(o).toJson()));
        const QJsonObject ctx = find([](const QJsonObject& o) { return o["kind"] == "context"; });
        QCOMPARE(ctx["version"].toString(), QStringLiteral(LIBREUVVIS_VERSION));
        QVERIFY(ctx.contains("commit") && ctx.contains("os") && ctx["simulated"].toBool());
        QVERIFY(!find([](const QJsonObject& o) { return o["kind"] == "identity"; }).isEmpty());
        const QJsonObject job = find([](const QJsonObject& o) { return o["kind"] == "job" && o["job"] == "connect"; });
        QVERIFY(job["ok"].toBool() && job.contains("duration_s"));
        QVERIFY(!find([](const QJsonObject& o) { return o["kind"] == "ui" && o["text"] == "Measure"; }).isEmpty());
        const QJsonObject dlg = find([](const QJsonObject& o) { return o["kind"] == "dialog"; });
#ifndef Q_OS_MACOS   // macOS message boxes have no title
        QCOMPARE(dlg["title"].toString(), QStringLiteral("Disconnect"));
#endif
        QCOMPARE(dlg["text"].toString(), QStringLiteral("Disconnect? The time series stops."));
        QCOMPARE(find([](const QJsonObject& o) { return o["kind"] == "dialog_answer"; })["answer"].toString(),
                 QStringLiteral("No"));
        const QJsonObject set = find([](const QJsonObject& o) { return o["kind"] == "setting" && o["new"] == "dark"; });
        QCOMPARE(set["old"].toString(), QStringLiteral("light"));
        QVERIFY(find([](const QJsonObject& o) { return o["kind"] == "setting" && o["new"] == "light"; })["simulated"].toBool());
        // the app log has them too, and a refused connect (no session folder) lands there
        Session other;
        QVERIFY(!other.handle({{"cmd", "connect"}, {"instrument", "nonsense"}, {"port", "sim"}})["ok"].toBool());
        const QList<QJsonObject> app = readJsonl(AppLog::instance().file());
        QCOMPARE(app.first()["kind"].toString(), QStringLiteral("start"));
        QCOMPARE(app[1]["kind"].toString(), QStringLiteral("context"));
        QVERIFY(std::any_of(app.begin(), app.end(), [](const QJsonObject& o) { return o["kind"] == "dialog"; }));
        QVERIFY(std::any_of(app.begin(), app.end(), [](const QJsonObject& o) {
            return o["kind"] == "command" && !o["ok"].toBool() && o["request"].toObject()["instrument"] == "nonsense"; }));
        // a run that did not end normally is reported once at the next start
        QVERIFY(AppLog::instance().open(dir.filePath("logs")));
        AppLog::instance().close();
        QVERIFY(!QFile::exists(dir.filePath("logs/running")));
        QVERIFY(!AppLog::instance().open(dir.filePath("logs")));
        AppLog::instance().close();
    }

    void zipRoundTrip() {
        QCOMPARE(crc32("123456789"), quint32(0xCBF43926));
        QTemporaryDir dir;
        const QString zip = dir.filePath("r.zip");
        QByteArray big(70000, 'x');
        QVERIFY(writeZip(zip, {{"README.txt", "hello\n"}, {"sessions/a/events.jsonl", big}, {"empty.txt", {}}}));
        QFile f(zip);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray z = f.readAll();
        QVERIFY(z.startsWith("PK\x03\x04"));
        QVERIFY(z.right(22).startsWith("PK\x05\x06"));
        QCOMPARE(int(uchar(z[z.size() - 22 + 10])), 3);   // three entries
        const QString unzip = QStandardPaths::findExecutable("unzip");
        if (unzip.isEmpty()) QSKIP("unzip not installed: structure checked only");
        QProcess p;
        p.start(unzip, {"-t", zip});
        QVERIFY(p.waitForFinished(10000));
        const QString out = QString::fromUtf8(p.readAllStandardOutput());
        QVERIFY2(p.exitCode() == 0 && out.contains("No errors"), qPrintable(out));
        p.start(unzip, {"-p", zip, "sessions/a/events.jsonl"});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.readAllStandardOutput(), big);
    }
};

QTEST_MAIN(TestLogging)
#include "test_logging.moc"
