// End to end: the Session with the simulators, the local API with the command line as client, the command line on
// its own, safety (nothing sent without approval; dry run), and (Linux/macOS) a real serial port on a pseudo-terminal.
#include "core/api.h"
#include "core/session.h"
#include "core/lambda.h"
#include "core/vwr.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QtTest>
#include "core/trafficlog.h"
#include "core/transport.h"
#ifdef Q_OS_LINUX
#include <pty.h>
#include <unistd.h>
#endif

using namespace uvvis;

static QJsonObject runCli(const QStringList& args, int timeoutMs = 60000, int* exitCode = nullptr) {
    QProcess p;
    QEventLoop loop;   // keep this process's event loop running (an API server may be in it)
    QObject::connect(&p, &QProcess::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    p.start(CLI_PATH, args);
    loop.exec();
    if (p.state() != QProcess::NotRunning) {
        p.kill();
        p.waitForFinished();
    }
    if (exitCode) *exitCode = p.exitCode();
    const QList<QByteArray> lines = p.readAllStandardOutput().trimmed().split('\n');
    return QJsonDocument::fromJson(lines.last()).object();
}

static bool waitJob(Session& s, int ms = 60000) { return s.waitIdle(ms); }

class TestSession : public QObject {
    Q_OBJECT
private slots:
    void logFoldsRuns() {
        QCOMPARE(uvvis::TrafficLog::render(QByteArray(5, '\0') + "A"), QStringLiteral("<NUL> ×5A"));
        QCOMPARE(uvvis::TrafficLog::render(QByteArray(3, '\0')), QStringLiteral("<NUL><NUL><NUL>"));
        QCOMPARE(uvvis::TrafficLog::render("AAAAA"), QStringLiteral("AAAAA"));
    }
    void adapterGarbage() {   // Frankie's PL2303 flooded NUL after ESC EOT: say "replug", don't wait for an answer
#ifdef Q_OS_LINUX
        int master = -1, slave = -1;
        char name[256];
        QVERIFY(openpty(&master, &slave, name, nullptr, nullptr) == 0);
        uvvis::SerialSettings ss;
        ss.dataBits = 7;
        ss.parity = 'O';
        uvvis::SerialTransport io(QString::fromLatin1(name), ss);
        uvvis::TrafficLog log;
        io.setLog(&log);
        QString e;
        QVERIFY2(io.open(&e), qPrintable(e));
        // honest data that waited in the buffer while nobody read is not a flood (a slow reader on the Lambda)
        QByteArray ascii(1500, 'A');
        QCOMPARE(int(::write(master, ascii.constData(), ascii.size())), ascii.size());
        QTest::qWait(1600);
        for (int i = 0; i < 12; ++i) {
            QVERIFY(::write(master, "B\r", 2) == 2);
            io.receive(150);
        }
        QVERIFY2(io.fault().isEmpty(), qPrintable(io.fault()));
        QByteArray junk(600, '\0');
        QCOMPARE(int(::write(master, junk.constData(), junk.size())), junk.size());
        for (int i = 0; i < 20 && io.fault().isEmpty(); ++i) io.receive(100);
        QVERIFY(io.fault().contains("Unplug it"));
        io.close();
        ::close(slave);
        ::close(master);
#else
        QSKIP("needs a pty");
#endif
    }
    void initialiseOnlyWhenAsked() {   // Frankie, 2026-12-02: Photometer On is the operator's decision
        Session s;
        s.setSimTimeScale(0.005);
        QJsonObject r = s.handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}, {"sim_cold", true}});
        QVERIFY(r["ok"].toBool());
        QVERIFY(waitJob(s));
        QVERIFY(!s.state()["last_ok"].toBool());
        QVERIFY(!s.isConnected());
        QJsonObject in = s.state()["initialise"].toObject();
        QVERIFY(in["needed"].toBool());
        QVERIFY(s.state()["last_error"].toString().startsWith(kNotInitialised));
        r = s.handle({{"cmd", "initialise"}, {"sim_cold", true}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(waitJob(s));
        QVERIFY(s.isConnected());
        in = s.state()["initialise"].toObject();
        QVERIFY(!in["needed"].toBool() && !in["running"].toBool());
        QCOMPARE(in["steps"].toArray().size(), 12);
        s.handle({{"cmd", "disconnect"}});
        r = s.handle({{"cmd", "reconnect"}});   // a reconnect does not initialise by itself
        QVERIFY(waitJob(s));
        QVERIFY(!s.state()["last_ok"].toBool());
        QVERIFY(s.state()["initialise"].toObject()["needed"].toBool());
    }
    void shimadzuThroughSession() {
        QTemporaryDir dir;
        Session s;
        s.setSimTimeScale(0.005);
        s.setLogDir(dir.path());
        QJsonObject r = s.handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(waitJob(s));
        QVERIFY(s.isConnected());
        QJsonObject st = s.state();
        QCOMPARE(st["instrument"].toString(), QStringLiteral("uv2101pc"));
        QVERIFY(st["simulated"].toBool());
        // a busy session refuses a second job
        r = s.handle({{"cmd", "scan"}, {"start", 800}, {"end", 700}});
        QVERIFY(r["ok"].toBool());
        QVERIFY(!s.handle({{"cmd", "scan"}})["ok"].toBool());
        QVERIFY(waitJob(s));
        QVERIFY2(s.state()["last_ok"].toBool(), qPrintable(s.state()["last_error"].toString()));
        r = s.handle({{"cmd", "spectrum"}, {"ordinate", "%T"}});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(r["spectrum"].toObject()["points"].toInt(), 101);   // the session's default data interval, 1 nm
        QCOMPARE(r["spectrum"].toObject()["ordinate"].toString(), QStringLiteral("%T"));
        r = s.handle({{"cmd", "save"}, {"path", dir.filePath("x.jdx")}});
        QVERIFY(r["ok"].toBool());
        QVERIFY(QFile::exists(dir.filePath("x.jdx")));
        // log: both directions, readable, and written to <logdir>/<date>-uv2101pc-sim/events.jsonl
        r = s.handle({{"cmd", "log"}, {"tail", 5000}});
        int out = 0, in = 0;
        for (const QJsonValue& v : r["entries"].toArray()) {
            out += v.toObject()["kind"].toString() == "out";
            in += v.toObject()["kind"].toString() == "in";
        }
        QVERIFY(out > 10 && in > 10);
        QVERIFY(QFile::exists(r["log_file"].toString()));
        QVERIFY(r["log_file"].toString().contains("uv2101pc-sim"));
        // settable on the UV-2101PC since 2026-12-01: slit, interval, speed; only its own values
        r = s.handle({{"cmd", "set"}, {"start", 800}, {"end", 400}, {"slit", 2}, {"speed", "slow"}});
        QVERIFY(r["ok"].toBool());
        QVERIFY(!r.contains("not_settable_on_this_instrument"));
        QVERIFY(!s.handle({{"cmd", "set"}, {"slit", 1.5}})["ok"].toBool());
        r = s.handle({{"cmd", "set"}, {"integration", 1}});
        QCOMPARE(r["not_settable_on_this_instrument"].toArray().first().toString(), QStringLiteral("integration"));
        s.handle({{"cmd", "set"}, {"integration", QJsonValue()}});
        QVERIFY(!s.handle({{"cmd", "set"}, {"start", 400}, {"end", 800}})["ok"].toBool());
        QVERIFY(s.handle({{"cmd", "disconnect"}})["ok"].toBool());
        QVERIFY(!s.isConnected());
        // open a file
        r = s.handle({{"cmd", "open"}, {"path", TEST_DATA "/synthetic.SPC"}});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(s.spectrum().size(), 21);
    }

    void lambdaBaselineThenSample() {
        Session s;
        s.setSimTimeScale(0.01);
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}})["ok"].toBool());
        QVERIFY(waitJob(s));
        QVERIFY(s.handle({{"cmd", "set"}, {"start", 1000}, {"end", 900}, {"step", 2}})["ok"].toBool());
        QVERIFY(s.handle({{"cmd", "scan"}})["ok"].toBool());
        QVERIFY(waitJob(s));
        QCOMPARE(s.spectrum().ordinate, kRaw);   // no background yet
        QVERIFY(s.handle({{"cmd", "baseline"}})["ok"].toBool());
        QVERIFY(waitJob(s));
        QCOMPARE(s.background().size(), 51);
        QVERIFY(s.handle({{"cmd", "sim"}, {"key", "sample"}, {"value", true}})["ok"].toBool());
        QVERIFY(s.handle({{"cmd", "scan"}})["ok"].toBool());
        QVERIFY(waitJob(s));
        const Spectrum a = s.spectrum();
        QCOMPARE(a.ordinate, kAbs);
        QCOMPARE(a.x[15], 970.0);
        QVERIFY(std::abs(a.y[15] - 0.27) < 0.01);
        QVERIFY(!s.spectrum().meta["blank_id"].toString().isEmpty());
        // a background from another range does not apply: refused, unless it is said to be uncorrected
        const QJsonObject no = s.handle({{"cmd", "scan"}, {"start", 800}, {"end", 790}, {"step", 1}});
        QVERIFY(!no["ok"].toBool());
        QVERIFY2(no["error"].toString().contains("the range changed"), qPrintable(no["error"].toString()));
        QCOMPARE(s.params().startNm, 1000.0);
        QVERIFY(s.handle({{"cmd", "scan"}, {"start", 800}, {"end", 790}, {"step", 1}, {"no_baseline", true}})["ok"].toBool());
        QVERIFY(waitJob(s));
        QCOMPARE(s.spectrum().ordinate, kRaw);
        QVERIFY(s.spectrum().meta["uncorrected"].toBool());
        // the settings are those of the job until it is done
        s.handle({{"cmd", "sim"}, {"key", "time_scale"}, {"value", 1}});
        QVERIFY(s.handle({{"cmd", "scan"}, {"no_baseline", true}})["ok"].toBool());
        QVERIFY(s.handle({{"cmd", "set"}, {"step", 1}})["ok"].toBool());   // (nothing changed)
        QVERIFY(s.handle({{"cmd", "set"}, {"step", 2}})["error"].toString().contains("during a measurement"));
        QVERIFY(!s.handle({{"cmd", "background"}, {"clear", true}})["ok"].toBool());
        s.handle({{"cmd", "stop"}});
        QVERIFY(waitJob(s));
        QCOMPARE(s.params().stepNm, 1.0);
        QVERIFY(s.handle({{"cmd", "set"}, {"step", 2}})["ok"].toBool());
    }

    void lambdaDetectorModule() {   // Banshee: 60 mm sphere until 2026-12-03, standard 2D module from 2026-12-07
        Session s;
        s.setSimTimeScale(0.01);
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}})["ok"].toBool());
        QVERIFY(waitJob(s));
        QCOMPARE(s.state()["identity"].toObject()["module"].toString(), QStringLiteral("2d"));
        QCOMPARE(s.state()["identity"].toObject()["accessories"].toString(),
                 QStringLiteral("RBeamAtt,SBeamAtt,uv/vis/nir detector"));
        QCOMPARE(s.state()["identity"].toObject()["d2_hours"].toDouble(), 2704.1);   // lamp hours, read only
        QCOMPARE(s.state()["identity"].toObject()["wi_hours"].toDouble(), 4111.1);
        QVERIFY(lambda::checkLine("SERV:UVLA:LIFET?", nullptr) && lambda::checkLine("REG:FILT:DEP:WAV? STA", nullptr));
        QVERIFY(!lambda::checkLine("SERV:IICB:READ?", nullptr));
        s.handle({{"cmd", "disconnect"}});
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}, {"sim_module", "sphere"}})["ok"].toBool());
        QVERIFY(waitJob(s));
        QCOMPARE(s.state()["identity"].toObject()["module"].toString(), QStringLiteral("sphere"));
        QVERIFY(!s.handle({{"cmd", "sim"}, {"key", "module"}, {"value", "lid"}})["ok"].toBool());
        s.handle({{"cmd", "disconnect"}});
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}, {"sim_module", "x"}})["ok"].toBool());
        QVERIFY(!waitJob(s) || !s.isConnected());   // an unknown module fails the connect
    }

    void realPortNeedsApproval() {
        Session s;
        QJsonObject r = s.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "/dev/does-not-exist"}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY(r["error"].toString().contains("yes=true"));
        bool asked = false;
        s.setConfirm([&](const QString&, const QString& text) {
            asked = true;
            return !text.contains("SYST:STAT?");   // the plan is shown; the operator says no
        });
        r = s.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "/dev/does-not-exist"}});
        QVERIFY(asked);
        QVERIFY(!r["ok"].toBool());
        for (const auto& e : s.log()->since(0, 1000)) QVERIFY(e.kind != "out");   // nothing sent
        QVERIFY(!s.isBusy());
    }

    void dryRun() {
        int rc = -1;
        const QJsonObject r = runCli({"scan", "--instrument", "lambda750", "--dry-run", "--time-scale", "0.01",
                                      "--start", "800", "--end", "790", "--step", "1"}, 60000, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(r["ok"].toBool());
        const QJsonArray sent = r["would_send"].toArray();
        QVERIFY(sent.contains(QJsonValue("REG:SCAN:STA 800.000000\\n")));
        QVERIFY(sent.contains(QJsonValue("REG:SCAN:RUN\\n")));
        QVERIFY(r["state"].toObject()["dry_run"].toBool());
    }

    void cliLocal() {
        QTemporaryDir dir;
        int rc = -1;
        QJsonObject r = runCli({"scan", "--instrument", "uv2101pc", "--port", "sim", "--time-scale", "0.005", "--start",
                                "800", "--end", "780", "--out", dir.filePath("a.csv")}, 60000, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(r["saved"].toObject()["ok"].toBool());
        QCOMPARE(r["saved"].toObject()["points"].toInt(), 21);
        r = runCli({"connect", "--instrument", "uv2101pc", "--port", "/dev/does-not-exist"}, 20000, &rc);
        QCOMPARE(rc, 1);
        QVERIFY(r["error"].toString().contains("yes=true"));
        r = runCli({"check-recording", TEST_DATA "/sim-uv2101pc", "--instrument", "uv2101pc", "--compare",
                    dir.filePath("a.csv")}, 20000, &rc);
        QCOMPARE(rc, 0);
        QCOMPARE(r["scans"].toArray().size(), 1);
        r = runCli({"spc", TEST_DATA "/synthetic.SPC", "--points", "false"});
        QCOMPARE(r["spectrum"].toObject()["points"].toInt(), 21);
    }

    // VWR from the CLI: answer_no waits for its job (its failure is its own result); a serial of digits stays text.
    void remoteVwr() {
        Session s;
        s.setSimTimeScale(0.01);
        ApiServer api(&s);
        const QString name = QStringLiteral("libreuvvis-test-vwr-%1").arg(QCoreApplication::applicationPid());
        QString e;
        QVERIFY2(api.listen(name, &e), qPrintable(e));
        QJsonObject r = runCli({"--server", name, "connect", "--instrument", "uv3100pc", "--port", "sim"});
        QVERIFY2(r["ok"].toBool(), qPrintable(QJsonDocument(r).toJson()));
        r = runCli({"--server", name, "answer_no", "--question", "7"});   // nothing asked: the job fails, and says so
        QVERIFY2(!r["ok"].toBool(), qPrintable(QJsonDocument(r).toJson()));
        QVERIFY(!s.isBusy());
        QTemporaryDir dir;
        vwr::setNumbersFile(dir.filePath("vwr-instruments.ini"));
        r = runCli({"--server", name, "vwr_number", "--number", "4", "--serial", "0012345"});
        QVERIFY2(r["ok"].toBool(), qPrintable(QJsonDocument(r).toJson()));
        QCOMPARE(vwr::numberOf("0012345"), 4);
        vwr::setNumbersFile(QString());
        runCli({"--server", name, "disconnect"});
    }

    void remoteApi() {
        // the CLI drives a session served here, as an agent drives the GUI
        Session s;
        s.setSimTimeScale(0.005);
        ApiServer api(&s);
        const QString name = QStringLiteral("libreuvvis-test-%1").arg(QCoreApplication::applicationPid());
        QString e;
        QVERIFY2(api.listen(name, &e), qPrintable(e));
        QJsonObject r = runCli({"--server", name, "connect", "--instrument", "uv2101pc", "--port", "sim"});
        QVERIFY2(r["ok"].toBool(), qPrintable(QJsonDocument(r).toJson()));
        QVERIFY(s.isConnected());   // the same session
        r = runCli({"--server", name, "scan", "--start", "800", "--end", "790"});
        QVERIFY2(r["ok"].toBool(), qPrintable(QJsonDocument(r).toJson()));
        QCOMPARE(s.spectrum().size(), 11);
        r = runCli({"--server", name, "state"});
        QCOMPARE(r["state"].toObject()["spectrum"].toObject()["points"].toInt(), 11);
        r = runCli({"--server", name, "log", "--tail", "3"});
        QCOMPARE(r["entries"].toArray().size(), 3);
        // an agent can't connect a real port behind the operator's back: the GUI asks; here nobody approves
        QVERIFY(runCli({"--server", name, "disconnect"})["ok"].toBool());
        s.setConfirm([](const QString&, const QString&) { return false; });
        r = runCli({"--server", name, "connect", "--instrument", "uv2101pc", "--port", "/dev/does-not-exist", "--yes"});
        QVERIFY(!r["ok"].toBool());
        QVERIFY(r["error"].toString().contains("operator"));
        // quit: refused in the window, the end of serve
        QVERIFY(runCli({"--server", name, "quit"})["error"].toString().contains("serve"));
        bool ended = false;
        api.setQuit([&] { ended = true; });
        s.setConfirm(nullptr);
        QVERIFY(runCli({"--server", name, "connect", "--instrument", "uv2101pc", "--port", "sim"})["ok"].toBool());
        QVERIFY(runCli({"--server", name, "quit"})["ok"].toBool());
        QVERIFY(ended && !s.isConnected());
        // a job that waits, started without waiting, then "wait"
        s.setConfirm({});
        QVERIFY(runCli({"--server", name, "connect", "--instrument", "lambda750", "--port", "sim"})["ok"].toBool());
        r = runCli({"--server", name, "scan", "--start", "800", "--end", "780", "--step", "1", "--no-wait"});
        QVERIFY(r["started"].toBool());
        r = runCli({"--server", name, "wait", "--timeout", "60"});
        QVERIFY2(r["ok"].toBool(), qPrintable(QJsonDocument(r).toJson()));
        QCOMPARE(s.spectrum().size(), 21);
    }

#ifdef Q_OS_LINUX
    void unplugThenOtherInstrument() {
        // 2026-12-02: run on Frankie, unplug the adapter, plug it into Banshee, connect: failed
        QProcess a;
        a.start(CLI_PATH, {"simulate", "--instrument", "uv2101pc", "--time-scale", "0.01"});
        QVERIFY(a.waitForReadyRead(5000));
        const QString portA = QJsonDocument::fromJson(a.readLine()).object()["port"].toString();
        Session s;
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", portA}, {"yes", true}})["ok"].toBool());
        QVERIFY(waitJob(s, 30000));
        QVERIFY(s.isConnected());
        a.kill();                      // the adapter is pulled out
        a.waitForFinished();
        QElapsedTimer t;
        t.start();
        while (s.isConnected() && t.elapsed() < 8000) QTest::qWait(100);
        QVERIFY2(!s.isConnected(), "still 'connected' 8 s after the adapter went away");
        QProcess b;
        b.start(CLI_PATH, {"simulate", "--instrument", "lambda750", "--time-scale", "0.01"});
        QVERIFY(b.waitForReadyRead(5000));
        const QString portB = QJsonDocument::fromJson(b.readLine()).object()["port"].toString();
        QJsonObject r = s.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", portB}, {"yes", true}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(waitJob(s, 60000));
        QVERIFY2(s.isConnected(), qPrintable(s.state()["last_error"].toString()));
        s.handle({{"cmd", "disconnect"}});
        b.kill();
        b.waitForFinished();
    }
    void serialPortOnPseudoTerminal() {
        // LibreUVVisCLI simulate puts a simulator behind a pty: the real QSerialPort path, 7O1 included
        QProcess sim;
        sim.start(CLI_PATH, {"simulate", "--instrument", "uv2101pc", "--time-scale", "0.01"});
        QVERIFY(sim.waitForReadyRead(5000));
        const QJsonObject info = QJsonDocument::fromJson(sim.readLine()).object();
        const QString port = info["port"].toString();
        QVERIFY2(!port.isEmpty(), "no pty");
        Session s;
        QJsonObject r = s.handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", port}, {"yes", true}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(waitJob(s, 30000));
        QVERIFY2(s.isConnected(), qPrintable(s.state()["last_error"].toString()));
        QVERIFY(s.handle({{"cmd", "scan"}, {"start", 800}, {"end", 790}})["ok"].toBool());
        QVERIFY(waitJob(s, 30000));
        QVERIFY2(s.state()["last_ok"].toBool(), qPrintable(s.state()["last_error"].toString()));
        QCOMPARE(s.spectrum().size(), 11);
        s.handle({{"cmd", "disconnect"}});
        sim.kill();
        sim.waitForFinished();
    }
#endif
};

QTEST_GUILESS_MAIN(TestSession)
#include "test_session.moc"
