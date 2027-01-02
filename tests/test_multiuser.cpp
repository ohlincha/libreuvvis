#include <QFile>
#include <QDir>
// Users and the usage log (as in LibreIR, without an administrator): files in the user's folder, the old
// <date>/<operator> folders still read, the usage row and the session log of a signed-in user on the simulator, the
// session log's grading, and Settings ▸ Sign-in and usage log off: no sign-in page and no usage.csv.
#include "core/applog.h"
#include "core/methods.h"
#include "core/session.h"
#include "core/usage.h"
#include "core/users.h"
#include "core/workflow.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

using namespace uvvis;

static void writeLines(const QString& path, const QList<QJsonObject>& lines) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::Append));
    for (const QJsonObject& o : lines) f.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n");
}

class TestMultiUser : public QObject {
    Q_OBJECT
private slots:
    void folders() {
        QTemporaryDir dir;
        DataStore store(dir.path());
        const QDate day(2026, 12, 1);
        store.setFolderName("Søren Æbelø", "soren-aebelo");   // a user's folder, fixed at creation
        QCOMPARE(store.folder(day, "Søren Æbelø"), dir.path() + "/soren-aebelo/2026-12-01");
        QCOMPARE(store.folder(day, "Anna Berg"), dir.path() + "/anna-berg/2026-12-01");
        QCOMPARE(store.folder(day, "logs"), dir.path() + "/logs_/2026-12-01");   // never the logs folder
        // the old layout is read with the new one; nothing moves
        QString e;
        QVERIFY(DataStore::appendLog(store.legacyFolder(day, "Anna Berg"),
                                     {{"time", "2026-12-01T09:00:00"}, {"name", "old_001"}, {"kind", "spectrum"}, {"file", "old_001.csv"}}, &e));
        QVERIFY(DataStore::appendLog(store.folder(day, "Anna Berg"),
                                     {{"time", "2026-12-01T10:00:00"}, {"name", "new_001"}, {"kind", "spectrum"}, {"file", "new_001.csv"}}, &e));
        QVERIFY(DataStore::appendLog(store.folder(day, "Chen Wei"),
                                     {{"time", "2026-12-01T11:00:00"}, {"name", "c_001"}, {"kind", "spectrum"}, {"file", "c_001.csv"}}, &e));
        const QList<QJsonObject> mine = store.dayLog(day, "Anna Berg");
        QCOMPARE(mine.size(), 2);
        QCOMPARE(mine[0]["name"].toString(), QString("new_001"));   // newest first
        QCOMPARE(store.dayLog(day).size(), 3);                       // everyone, both layouts
        QVERIFY(QFile::exists(dir.path() + "/2026-12-01/anna-berg/log.csv"));
    }

    void sessionLogLevels() {
        QTemporaryDir dir;
        const QString root = dir.filePath("data"), traffic = dir.filePath("connections");
        UsageRow r;
        r.start = QDateTime::fromSecsSinceEpoch(1000);
        r.end = QDateTime::fromSecsSinceEpoch(1000 + 85 * 60);
        r.user = "Anna Berg";
        r.slug = "anna-berg";
        r.log = "1970-01-01_001640-anna-berg.jsonl";
        writeLines(usage::sessionsDir(root) + "/" + r.log,
                   {{{"t", 1000}, {"kind", "sign_in"}, {"user", "Anna Berg"}},
                    {{"t", 1030}, {"kind", "measurement"}, {"type", "spectrum"}, {"name", "dye_001"}, {"blank_skipped", true}}});
        // the troubleshooting log: a button (normal), before the sign-in (left out), a warning dialog
        const QString app = usage::logsDir(root) + "/app-" + r.start.date().toString("yyyy-MM-dd") + ".jsonl";
        writeLines(app, {{{"t", 900}, {"kind", "ui"}, {"control", "button"}, {"text", "Before"}},
                         {{"t", 1010}, {"kind", "ui"}, {"control", "button"}, {"text", "Measure"}},
                         {{"t", 1040}, {"kind", "dialog"}, {"title", "Connection failed"}, {"text", "no answer"}},
                         {{"t", 1041}, {"kind", "sign_in"}, {"user", "copy"}}});
        // a connection: polling (left out), a scan command, a failed job, its copy of an app entry (left out)
        auto data = [](double t, const char* d, const QByteArray& b) {
            return QJsonObject{{"t", t}, {"kind", "data"}, {"dir", d}, {"hex", QString::fromLatin1(b.toHex())}};
        };
        writeLines(traffic + "/" + QDateTime::fromSecsSinceEpoch(990).toString("yyyyMMdd-HHmmss") + "-lambda750/events.jsonl",
                   {data(1001, "out", "SYST:STAT?\n"), data(1002, "in", "IDLE\n"), data(1020, "out", "REG:SCAN:DATA?\n"),
                    {{"t", 1021}, {"kind", "job"}, {"job", "scan"}, {"ok", false}, {"error", "no answer"}},
                    {{"t", 1022}, {"kind", "ui"}, {"control", "button"}, {"text", "Copy"}}});
        const QVector<QJsonObject> v = usage::readSession(root, r, traffic);
        QStringList lines;
        for (const QJsonObject& e : v) lines << usage::describe(e);
        QVERIFY2(lines.first().startsWith("Signed in: Anna Berg"), qPrintable(lines.join('\n')));
        QVERIFY(lines.contains("Pressed: Measure"));
        QVERIFY(!lines.contains("Pressed: Before"));
        QVERIFY(!lines.contains("Pressed: Copy"));
        QVERIFY(lines.contains("→ REG:SCAN:DATA?\\n"));
        QVERIFY(!lines.join('\n').contains("SYST:STAT"));   // the idle polling
        QCOMPARE(lines.filter("Signed in").size(), 1);
        int errors = 0, warnings = 0;
        for (const QJsonObject& e : v) {
            const int l = usage::level(e);
            errors += l == 2;
            warnings += l == 1;
        }
        QCOMPARE(errors, 1);     // the failed scan
        QCOMPARE(warnings, 2);   // no blank, the warning dialog
        QCOMPARE(usage::worstLevel(v), 2);
        QCOMPARE(usage::level(QJsonObject{{"kind", "job"}, {"job", "scan"}, {"ok", false}, {"error", "stopped"}}), 0);
        QCOMPARE(usage::level(QJsonObject{{"kind", "problem"}, {"note", "x"}}), 1);
        // the usage row keeps the worst level and the duration
        r.worst = usage::worstLevel(v);
        QVERIFY(usage::upsert(root, r));
        const UsageRow back = usage::read(root).first();
        QCOMPARE(back.level(), 2);
        QCOMPARE(back.minutes(), 85);
        QVERIFY(usage::toCsv({back}).contains(",85,"));
    }

    void usageLog() {
        QTemporaryDir dir;
        AppLog::instance().open(dir.filePath("data/logs"));
        Session session;
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        session.setLogDir(dir.filePath("connections"));
        Workflow wf(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        wf.setTickInterval(0);
        UsageRecorder rec(&session, &wf);
        rec.setTrafficDir(dir.filePath("connections"));
        QString e;
        QVERIFY2(rec.signIn("Anna Berg", "anna-berg", "Ohlin group", &e), qPrintable(e));
        wf.setUser("Anna Berg", "anna-berg");
        QVERIFY(rec.active());
        QCOMPARE(usage::read(wf.store().root()).size(), 1);   // the row is there from the start
        session.handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});
        QVERIFY(session.waitIdle(30000));
        auto h = [&](const QJsonObject& r) {
            const QJsonObject o = session.handle(r);
            session.waitIdle(60000);
            return o;
        };
        h({{"cmd", "preset_set"}, {"name", "vis"}});
        h({{"cmd", "blank"}, {"name", "water"}});
        h({{"cmd", "sample"}, {"name", "dye"}});
        QVERIFY2(h({{"cmd", "measure"}})["ok"].toBool(), "measure");
        QVERIFY(QFile::exists(wf.store().root() + "/anna-berg/" + QDate::currentDate().toString("yyyy-MM-dd") + "/dye_001.csv"));
        rec.problem("Noisy baseline below 300 nm");
        QTest::qWait(50);
        rec.signOut("auto sign-out");
        QVERIFY(!rec.active());
        const QVector<UsageRow> rows = usage::read(wf.store().root());
        QCOMPARE(rows.size(), 1);
        const UsageRow r = rows[0];
        QCOMPARE(r.user, QString("Anna Berg"));
        QCOMPARE(r.group, QString("Ohlin group"));
        QCOMPARE(r.slug, QString("anna-berg"));
        QVERIFY2(r.spectra >= 2, qPrintable(QString::number(r.spectra)));   // the blank and the sample
        QCOMPARE(r.instrument, QString("UV-2101PC (simulator)"));
        QCOMPARE(r.problems, QStringList({"Noisy baseline below 300 nm"}));
        QCOMPARE(r.ended, QString("auto sign-out"));
        QVERIFY(r.flagged());
        // the session log: sign-in, connection, measurements with files, the problem, sign-out, and the traffic
        const QVector<QJsonObject> ev = usage::readSession(wf.store().root(), r, dir.filePath("connections"));
        QStringList kinds;
        for (const QJsonObject& o : ev) kinds << o["kind"].toString();
        for (const char* k : {"sign_in", "connect", "measurement", "problem", "sign_out", "traffic", "command"})
            QVERIFY2(kinds.contains(k), k);
        QVERIFY(kinds.indexOf("sign_in") < kinds.indexOf("measurement"));   // (the app log of the same second may come first)
        bool withFile = false;
        for (const QJsonObject& o : ev)
            if (o["kind"] == "measurement") withFile |= o["file"].toString() == "dye_001.csv" && o["settings"].toString().contains("nm");
        QVERIFY(withFile);
        // the troubleshooting log knows who signed in (not copied into the usage log)
        QFile app(AppLog::instance().file());
        QVERIFY(app.open(QIODevice::ReadOnly));
        QVERIFY(app.readAll().contains("\"kind\":\"sign_in\""));
        session.handle({{"cmd", "disconnect"}});
        session.waitIdle(10000);
        AppLog::instance().close();
    }

    void switchedOff() {
        QTemporaryDir dir;
        Session session;
        Workflow wf(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        QVERIFY(wf.settings().signInEnabled());   // on by default
        QCOMPARE(wf.settings().autoSignOutMin(), 15);
        QVERIFY(session.handle({{"cmd", "settings"}, {"sign_in", false}, {"auto_signout_min", 0}})["ok"].toBool());
        QVERIFY(!wf.settings().signInEnabled());
        QCOMPARE(wf.settings().autoSignOutMin(), 0);
        UsageRecorder rec(&session, &wf);
        QString e;
        QVERIFY(!rec.signIn("Anna Berg", "anna-berg", "", &e));
        QVERIFY(!rec.active());
        QVERIFY(!QFile::exists(usage::csvFile(wf.store().root())));
        // the operator box as before
        QVERIFY(session.handle({{"cmd", "operator_set"}, {"name", "Chen Wei"}})["ok"].toBool());
        QVERIFY(wf.currentFolder().contains("/chen-wei/"));
    }

    void resumeKeepsBlank() {   // after an automatic sign-out the same user's settings come back, so the blank counts
        QTemporaryDir dir;
        Session session;
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        Workflow wf(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        wf.setTickInterval(0);
        wf.setUser("Anna Berg", "anna-berg");
        session.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}});
        QVERIFY(session.waitIdle(60000));
        session.handle({{"cmd", "set"}, {"start", 700}, {"end", 450}, {"step", 2}});
        session.handle({{"cmd", "blank"}, {"name", "water"}});
        QVERIFY(session.waitIdle(60000));
        QVERIFY2(wf.blankReason().isEmpty(), qPrintable(wf.blankReason()));
        const QJsonObject kept = wf.resumeState();
        QString e;
        QVERIFY(wf.applyMethodSettings({}, &e));         // what any other sign-in does: the defaults
        QVERIFY(!wf.blankReason().isEmpty());
        QVERIFY2(wf.resume(kept, &e), qPrintable(e));    // the same user again
        QVERIFY2(wf.blankReason().isEmpty(), qPrintable(wf.blankReason()));
        QCOMPARE(session.params().endNm, 450.0);
    }

    void methodRoundTripLambda() {   // the Lambda 750's ordinate and every instrument setting in a method
        QTemporaryDir dir;
        Session session;
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        Workflow wf(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        wf.setTickInterval(0);
        wf.setUser("Anna Berg", "anna-berg");
        session.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}});
        QVERIFY(session.waitIdle(60000));
        auto h = [&](const QJsonObject& r) {
            const QJsonObject o = session.handle(r);
            session.waitIdle(30000);
            return o;
        };
        auto sent = [&](const char* k) { return session.state()["instrument_settings"].toObject()[k]; };
        const QJsonObject other{{"cmd", "instrument"}, {"sample_beam", "rear"}, {"sample_attenuator", "1"},
                                {"reference_attenuator", "10"}, {"beam_mask_pct", 50}, {"nir_slit", "fixed"},
                                {"nir_slit_nm", 5.0}, {"nir_response_s", 0.48}, {"pmt_gain", 50}, {"nir_gain", 3},
                                {"grating_change_nm", 850.0}, {"detector_change_nm", 840.0},
                                {"lamp_change_nm", 340.0}, {"filters", "table"}};
        QJsonObject r = h({{"cmd", "set"}, {"start", 700}, {"end", 300}, {"ordinate", "E2"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        r = h(other);
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(sent("nir_response_s").toDouble(), 0.48);   // two decimals kept
        r = h({{"cmd", "method_save"}, {"name", "NIR energy"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QString path = r["path"].toString();
        r = h({{"cmd", "method_defaults"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        session.waitIdle(30000);
        QVERIFY(session.params().ordinate.isEmpty());
        QCOMPARE(sent("sample_beam").toString(), QStringLiteral("front"));
        QCOMPARE(sent("grating_change_nm").toDouble(), 860.8);
        QCOMPARE(sent("filters").toString(), QStringLiteral("default"));
        r = h({{"cmd", "method_load"}, {"path", path}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        session.waitIdle(30000);
        const QString ord = session.params().ordinate;
        const QJsonObject now = session.state()["instrument_settings"].toObject();
        QStringList wrong;
        for (auto it = other.begin(); it != other.end(); ++it)
            if (it.key() != "cmd" && now[it.key()] != it.value())
                wrong << it.key() + "=" + QJsonDocument(QJsonArray{now[it.key()]}).toJson(QJsonDocument::Compact);
        const bool refused = !h({{"cmd", "set"}, {"ordinate", "E3"}})["ok"].toBool();
        session.handle({{"cmd", "disconnect"}});
        session.waitIdle(10000);
        QCOMPARE(ord, QStringLiteral("E2"));
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(", ")));
        QVERIFY(refused);
    }

    void methodRoundTrip() {   // save, change, Defaults, load: scan parameters, an instrument setting, a mode's set-up
        QTemporaryDir dir;
        Session session;
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        Workflow wf(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        wf.setTickInterval(0);
        wf.setUser("Anna Berg", "anna-berg");
        session.handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});
        QVERIFY(session.waitIdle(30000));
        auto h = [&](const QJsonObject& r) {
            const QJsonObject o = session.handle(r);
            session.waitIdle(30000);
            return o;
        };
        auto sent = [&](const char* k) { return session.state()["instrument_settings"].toObject()[k]; };
        QVERIFY(h({{"cmd", "set"}, {"start", 700}, {"end", 300}})["ok"].toBool());
        QVERIFY2(h({{"cmd", "instrument"}, {"source_change_nm", 340}})["ok"].toBool(), "instrument");
        QCOMPARE(sent("source_change_nm").toDouble(), 340.0);
        wf.settings().setValue("gui/single_nm", 600.0);
        QJsonObject r = h({{"cmd", "method_save"}, {"name", "Dye in water"}, {"note", "visible"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QString path = dir.filePath("data/anna-berg/methods/dye-in-water.json");
        QCOMPARE(r["path"].toString(), path);
        QVERIFY(!h({{"cmd", "method_save"}, {"name", "Dye in water"}})["ok"].toBool());   // exists
        QVERIFY(h({{"cmd", "method_save"}, {"name", "Lab UV"}, {"shared", true}})["ok"].toBool());
        QVERIFY(QFile::exists(dir.filePath("data/methods/lab-uv.json")));
        r = h({{"cmd", "methods"}});
        QCOMPARE(r["mine"].toArray().size(), 1);
        QCOMPARE(r["shared"].toArray().size(), 1);
        // Defaults (as at sign-in and sign-out): everything back, the instrument setting sent before the next scan
        r = h({{"cmd", "method_defaults"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        session.waitIdle(30000);
        QCOMPARE(session.params().startNm, 800.0);
        QCOMPARE(session.params().endNm, 400.0);
        QCOMPARE(sent("source_change_nm").toDouble(), 360.0);
        QVERIFY(!wf.settings().value("gui/single_nm").isValid());
        // load
        r = h({{"cmd", "method_load"}, {"path", path}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        session.waitIdle(30000);
        QCOMPARE(session.params().startNm, 700.0);
        QCOMPARE(session.params().endNm, 300.0);
        QCOMPARE(sent("source_change_nm").toDouble(), 340.0);
        QCOMPARE(wf.settings().value("gui/single_nm").toDouble(), 600.0);
        QCOMPARE(h({{"cmd", "methods"}})["loaded"].toObject()["name"].toString(), QString("Dye in water"));
        // an older method without instrument settings: they take their defaults
        Method old;
        old.name = "Old";
        old.settings = QJsonObject{{"params", QJsonObject{{"start", 650}, {"end", 350}}}};
        QString e;
        QVERIFY(saveMethod(dir.filePath("elsewhere/old.json"), old, &e));
        QVERIFY(h({{"cmd", "method_load"}, {"path", dir.filePath("elsewhere/old.json")}})["ok"].toBool());
        session.waitIdle(30000);
        QCOMPARE(session.params().startNm, 650.0);
        QCOMPARE(sent("source_change_nm").toDouble(), 360.0);
        session.handle({{"cmd", "disconnect"}});
        session.waitIdle(10000);
    }

#ifdef GUI_PATH
    void guiSwitchedOff() {   // the program itself: no sign-in page, measurements as before, no usage.csv
        QTemporaryDir dir;
        {
            QSettings s(dir.filePath("settings.ini"), QSettings::IniFormat);
            s.setValue("users/sign_in", false);
        }
        auto run = [&](const QString& shot) {
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("QT_QPA_PLATFORM", "offscreen");
            env.insert("LIBREUVVIS_SHOT", shot + ",8");
            p.setProcessEnvironment(env);
            p.start(GUI_PATH, {"--demo", "uv2101pc", "--settings", dir.filePath("settings.ini"), "--data-root", dir.filePath("data"),
                               "--server", "libreuvvis-test-" + QString::number(QCoreApplication::applicationPid())});
            QVERIFY(p.waitForFinished(90000));
        };
        run(dir.filePath("off.png"));
        QVERIFY(QFile::exists(dir.filePath("off.png")));
        QVERIFY(!QFile::exists(dir.filePath("data/logs/usage.csv")));
        QVERIFY(!QFile::exists(dir.filePath("data/users.json")));
        QVERIFY(!QDir(dir.filePath("data/logs")).entryList({"app-*.jsonl"}).isEmpty());   // the troubleshooting log stays on
        // on: the program starts at the sign-in page; a user signed in (LIBREUVVIS_SHOT_USER) gets a usage row
        {
            QSettings s(dir.filePath("settings.ini"), QSettings::IniFormat);
            s.setValue("users/sign_in", true);
        }
        qputenv("LIBREUVVIS_SHOT_USER", "guest");
        run(dir.filePath("on.png"));
        qunsetenv("LIBREUVVIS_SHOT_USER");
        QVERIFY(QFile::exists(dir.filePath("data/users.json")));
        QCOMPARE(usage::read(dir.filePath("data")).size(), 1);
        // the session started from the defaults
        bool defaults = false;
        for (const QString& f : QDir(dir.filePath("data/logs")).entryList({"app-*.jsonl"})) {
            QFile a(dir.filePath("data/logs/" + f));
            QVERIFY(a.open(QIODevice::ReadOnly));
            defaults |= a.readAll().contains("method_defaults");
        }
        QVERIFY(defaults);
    }
#endif
    void usageLogSemicolons() {   // saved again by a spreadsheet: ';', Windows-1252, dates with a space; read, and the next row added
        QTemporaryDir tmp;
        QDir().mkpath(uvvis::usage::logsDir(tmp.path()));
        QFile f(uvvis::usage::csvFile(tmp.path()));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("start;end;user;folder;group;errors;ended;log\r\n"
                "2027-01-02 09:00;2027-01-02 10:00;G\xf6ran;goran;\"lab; a\";0;signed out;a.jsonl\r\n");
        f.close();
        bool readable = false;
        QVector<uvvis::UsageRow> r = uvvis::usage::read(tmp.path(), &readable);
        QVERIFY(readable);
        QCOMPARE(int(r.size()), 1);
        QCOMPARE(r[0].user, QStringLiteral("G\u00f6ran"));
        QCOMPARE(r[0].group, QStringLiteral("lab; a"));
        QCOMPARE(r[0].start, QDateTime(QDate(2027, 1, 2), QTime(9, 0)));
        uvvis::UsageRow b = r[0];
        b.log = "b.jsonl";
        QVERIFY(uvvis::usage::upsert(tmp.path(), b));
        QCOMPARE(int(uvvis::usage::read(tmp.path()).size()), 2);
    }
    void usageLogUnreadableKept() {   // a log that can't be read is never overwritten
        QTemporaryDir tmp;
        QDir().mkpath(uvvis::usage::logsDir(tmp.path()));
        const QList<QByteArray> bad = {"Date;Who\n02/01/2027;X\n",
                                       "start,end,user,folder,log\n02/01/2027 09:00,,X,x,a.jsonl\n"};
        for (const QByteArray& b : bad) {
            QFile f(uvvis::usage::csvFile(tmp.path()));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(b);
            f.close();
            uvvis::UsageRow n;
            n.start = n.end = QDateTime(QDate(2027, 1, 3), QTime(8, 0));
            n.log = "n.jsonl";
            QString e;
            QVERIFY(!uvvis::usage::upsert(tmp.path(), n, &e));
            QVERIFY(e.contains("kept as it is"));
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), b);
            f.close();
            bool readable = true;
            uvvis::usage::read(tmp.path(), &readable);
            QVERIFY(!readable);
        }
    }
    void usageLogKeptWhenUnsure() {   // review: open quote, short or shifted row, a column added, a name twice: kept as it is
        QTemporaryDir tmp;
        QDir().mkpath(uvvis::usage::logsDir(tmp.path()));
        const QList<QByteArray> bad = {"start,user,log\n2027-01-02 09:00,\"Alice,a.jsonl\n2027-01-02 10:00,Bob,b.jsonl\n",
                                       "start;user;log\n2027-01-02 09:00;Alice\n",
                                       "start;user;log\n2027-01-02 09:00;Alice;Smith;a.jsonl\n",
                                       "start;log;invoice\n2027-01-02 09:00;a.jsonl;4711\n",
                                       "start;log;log\n2027-01-02 09:00;a.jsonl;b\n"};
        for (const QByteArray& b : bad) {
            QFile f(uvvis::usage::csvFile(tmp.path()));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(b);
            f.close();
            uvvis::UsageRow n;
            n.start = n.end = QDateTime(QDate(2027, 1, 3), QTime(8, 0));
            n.log = "n.jsonl";
            QVERIFY2(!uvvis::usage::upsert(tmp.path(), n), b.constData());
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), b);
            f.close();
        }
        // Windows-1252 punctuation; a ';' header whose names are not split by commas
        QFile f(uvvis::usage::csvFile(tmp.path()));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("start;user;log\n2027-01-02 09:00;O\x92" "Brien \x80" ";a.jsonl\n");
        f.close();
        const QVector<uvvis::UsageRow> r = uvvis::usage::read(tmp.path());
        QCOMPARE(int(r.size()), 1);
        QCOMPARE(r[0].user, QStringLiteral("O\u2019Brien \u20ac"));
    }
    void usageLogReviewTwo() {   // review: BOM with ';', a lone quote, a bad date keeps no rows, Windows-1252 beside U+FFFD text
        QTemporaryDir tmp;
        QDir().mkpath(uvvis::usage::logsDir(tmp.path()));
        QFile f(uvvis::usage::csvFile(tmp.path()));
        auto put = [&](const QByteArray& b) { QVERIFY(f.open(QIODevice::WriteOnly)); f.write(b); f.close(); };
        put("\xEF\xBB\xBFstart;user;log\r\n2027-01-02 09:00;Alice;a.jsonl\r\n");
        bool readable = false;
        QCOMPARE(int(uvvis::usage::read(tmp.path(), &readable).size()), 1);
        QVERIFY(readable);
        for (const QByteArray& b : {QByteArray("\""), QByteArray("\"\n")}) {
            put(b);
            uvvis::UsageRow n;
            n.start = n.end = QDateTime(QDate(2027, 1, 3), QTime(8, 0));
            n.log = "n.jsonl";
            QVERIFY(!uvvis::usage::upsert(tmp.path(), n));
        }
        put("start,end,log\n2027-01-02T09:00:00,,a.jsonl\n02/01/2027 09:00,,b.jsonl\n");
        QVERIFY(uvvis::usage::read(tmp.path(), &readable).isEmpty());
        QVERIFY(!readable);
        put("start;user;log\n2027-01-02 09:00;M\xFC" "ller \xEF\xBF\xBD;a.jsonl\n");
        QCOMPARE(uvvis::usage::read(tmp.path()).value(0).user, QStringLiteral("M\u00fcller \u00ef\u00bf\u00bd"));
    }
    void usageLogQuoteInsideACell() {   // review: a quote inside an unquoted cell is a character, not the start of a quoted cell
        QTemporaryDir tmp;
        QDir().mkpath(uvvis::usage::logsDir(tmp.path()));
        QFile f(uvvis::usage::csvFile(tmp.path()));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("start,user,log\n2027-01-02 09:00,Al\"ice,a.jsonl\n2027-01-02 10:00,Bo\"b,b.jsonl\n");
        f.close();
        const QVector<uvvis::UsageRow> r = uvvis::usage::read(tmp.path());
        QCOMPARE(int(r.size()), 2);
        QCOMPARE(r[0].user, QStringLiteral("Al\"ice"));
        QCOMPARE(r[1].log, QStringLiteral("b.jsonl"));
    }
    void usageLogEndUnreadableKept() {   // review: an end time that can't be read keeps the file as it is
        QTemporaryDir tmp;
        QDir().mkpath(uvvis::usage::logsDir(tmp.path()));
        QFile f(uvvis::usage::csvFile(tmp.path()));
        const QByteArray b = "start,end,log\n2027-01-02 09:00,02/01/2027 10:00,a.jsonl\n";
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(b);
        f.close();
        uvvis::UsageRow n;
        n.start = n.end = QDateTime(QDate(2027, 1, 3), QTime(8, 0));
        n.log = "n.jsonl";
        QVERIFY(!uvvis::usage::upsert(tmp.path(), n));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), b);
    }
};

QTEST_MAIN(TestMultiUser)
#include "test_multiuser.moc"
