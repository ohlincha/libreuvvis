// The measuring workflow: autosave naming and the counter, the day log and the one-sheet export, blank staleness,
// series scheduling (with a fake clock), the queue state machine, dropped connections, and the API/CLI commands,
// all driven against the simulators.
#include "core/api.h"
#include "core/datastore.h"
#include "core/session.h"
#include "core/workflow.h"
#include "core/openfile.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <random>
#include <QtTest>

using namespace uvvis;

static void touch(const QString& path) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
}

static QJsonObject readJson(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

static int dataRows(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return -1;
    int n = 0;
    bool header = false;
    for (const QByteArray& l : f.readAll().split('\n')) {
        if (l.isEmpty() || l.startsWith('#')) continue;
        if (!header) { header = true; continue; }
        ++n;
    }
    return n;
}

static QJsonObject runCli(const QStringList& args, int timeoutMs = 60000) {
    QProcess p;
    QEventLoop loop;
    QObject::connect(&p, &QProcess::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    p.start(CLI_PATH, args);
    loop.exec();
    if (p.state() != QProcess::NotRunning) {
        p.kill();
        p.waitForFinished();
    }
    const QList<QByteArray> lines = p.readAllStandardOutput().trimmed().split('\n');
    return QJsonDocument::fromJson(lines.last()).object();
}

// A session + workflow on a simulator, with a fake clock that tests move by hand.
struct Rig {
    QTemporaryDir dir;
    Session session;
    std::unique_ptr<Workflow> wf;
    QDateTime clock = QDateTime(QDate(2026, 12, 1), QTime(14, 0, 0));
    explicit Rig(const QString& kind) {
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        wf = std::make_unique<Workflow>(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        wf->setClock([this] { return clock; });
        wf->setTickInterval(0);
        wf->setRetryDelay(0);
        const QJsonObject r = session.handle({{"cmd", "connect"}, {"instrument", kind}, {"port", "sim"}});
        if (!r["ok"].toBool()) qWarning() << r;
        session.waitIdle(30000);
    }
    QJsonObject h(QJsonObject r) {
        const QJsonObject o = session.handle(r);
        session.waitIdle(60000);
        return o;
    }
    void advance(int s) { clock = clock.addSecs(s); }
    QString folder() const { return wf->currentFolder(); }
};

class TestWorkflow : public QObject {
    Q_OBJECT
private slots:
    // A VWR measurement's record names its own hardware testing (not the Lambda's).
    void vwrSidecarTesting() {
        Rig rig("uv3100pc");
        QVERIFY(rig.session.isConnected());
        rig.h({{"cmd", "set"}, {"start", 520}, {"end", 480}, {"step", 2}});
        rig.h({{"cmd", "operator_set"}, {"name", "Test Person"}});
        rig.h({{"cmd", "sample"}, {"name", "dye"}});
        QJsonObject r = rig.h({{"cmd", "measure"}});
        QCOMPARE(r["waiting"].toString(), QStringLiteral("blank"));
        r = rig.h({{"cmd", "continue"}, {"blank", "water"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        r = rig.h({{"cmd", "measure"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QJsonObject side = readJson(rig.folder() + "/dye_001.json");
        QVERIFY2(side["hardware_testing"].toString().contains("UV-3100PC"), qPrintable(side["hardware_testing"].toString()));
    }

    void calibrationStatistics() {
        // Miller & Miller's fluorescence example: b 1.93, a 1.52, s(y/x) 0.4329, s(b) 0.0409, s(a) 0.2950;
        // y0 2.9 -> x0 0.72 +- 0.26, y0 13.5 -> 6.21 +- 0.24 (one reading each)
        const LineFit f = fitLine({0, 2, 4, 6, 8, 10, 12}, {2.1, 5.0, 9.0, 12.6, 17.3, 21.0, 24.7}, false);
        QVERIFY(f.ok);
        QVERIFY(std::abs(f.slope - 1.93) < 0.005);
        QVERIFY(std::abs(f.intercept - 1.52) < 0.005);
        QVERIFY(std::abs(f.syx - 0.4329) < 0.0005);
        QVERIFY(std::abs(f.sSlope - 0.0409) < 0.0005);
        QVERIFY(std::abs(f.sIntercept - 0.2950) < 0.0005);
        QVERIFY(std::abs(concentrationSd(f, 2.9, 1) - 0.26) < 0.005);
        QVERIFY(std::abs(concentrationSd(f, 13.5, 1) - 0.24) < 0.005);
        QVERIFY(concentrationSd(f, 13.5, 3) < concentrationSd(f, 13.5, 1));   // replicates narrow it
        QVERIFY(std::isnan(fitLine({1, 2}, {2, 4}, false).syx));             // no degrees of freedom
        // tabulated quantiles: t (95 %, two-sided)
        for (const auto& [dof, t] : {std::pair{1.0, 12.706}, {2.0, 4.303}, {3.0, 3.182}, {5.0, 2.571}, {10.0, 2.228}, {30.0, 2.042}, {120.0, 1.980}})
            QVERIFY(std::abs(studentT95(dof) - t) < 0.001);
        QVERIFY(std::isnan(studentT95(0)));
        // three replicates that scatter as the standards do: the same ±; t between that of 7 and of 3 degrees of freedom
        const ConcError same = concentrationError(f, 13.5, 3, f.syx);
        QVERIFY(std::abs(same.se - concentrationSd(f, 13.5, 3)) < 1e-9 * same.se);
        QVERIFY(same.ci95() > 2.364 * same.se && same.ci95() < 3.182 * same.se);
        {   // few standards, few replicates: a larger scatter of the sample is never left out
            const LineFit few = fitLine({0, 5, 10}, {0.0, 0.5 + 0.00122474, 1.0}, false);   // s(y/x) = 0.001
            QVERIFY(std::abs(few.syx - 0.001) < 1e-6);
            for (double sd : {0.004, 0.0126, 0.0128})
                for (int m : {2, 3})
                    QVERIFY(concentrationError(few, 0.5, m, sd).se > 0.99 * sd / std::sqrt(double(m)) / few.slope);
            // the 95 % range holds the true value in at least 90 of 100 calculated calibrations, however much the sample scatters
            std::mt19937 rng(5);
            std::normal_distribution<double> noise(0, 0.002);
            for (int n : {3, 4, 6})
                for (int m : {2, 3, 5})
                    for (double times : {1.0, 3.0, 10.0}) {
                        const int runs = 3000;
                        int held = 0;
                        for (int r = 0; r < runs; ++r) {
                            QVector<double> x, y;
                            for (int i = 0; i < n; ++i) x << 10.0 * i / (n - 1), y << 0.1 * x.last() + noise(rng);
                            double sum = 0, squares = 0;
                            for (int i = 0; i < m; ++i) { const double v = times * noise(rng); sum += v, squares += v * v; }
                            const LineFit line = fitLine(x, y, false);
                            const double y0 = 0.5 + sum / m, sd = std::sqrt((squares - sum * sum / m) / (m - 1));
                            held += std::abs((y0 - line.intercept) / line.slope - 5) <= concentrationError(line, y0, m, sd).ci95();
                        }
                        QVERIFY2(held >= 0.9 * runs, qPrintable(QString("%1 standards, %2 replicates, scatter x%3: %4 of %5").arg(n).arg(m).arg(times).arg(held).arg(runs)));
                    }
        }
        // replicates that scatter ten times as much (SD 4.3): their own scatter counts
        const ConcError own = concentrationError(f, 13.5, 3, 4.3);
        QVERIFY(own.se > 4.3 / std::sqrt(3.0) / f.slope && own.se < 1.02 * 4.3 / std::sqrt(3.0) / f.slope);
        QVERIFY(own.dof > 2 && own.dof < 2.1);
        // one sample, the mean of 16 readings: SD 4 gives 1 for the mean, more than s(y/x) = 0.43
        const ConcError mean = concentrationErrorOfMean(f, 13.5, 4, 16);
        QVERIFY(mean.se > 1 / f.slope && mean.se < 1.05 / f.slope);
        QCOMPARE(concentrationErrorOfMean(f, 13.5, 0.4, 16).se, concentrationSd(f, 13.5, 1));
        const LineFit g = fitLine({2, 4, 6}, {0.4, 0.8, 1.2}, false);
        QVERIFY(concentrationNote(g, 1.0, 2, 6).isEmpty() && concentrationNote(g, 1.21, 2, 6).isEmpty());
        QVERIFY(concentrationNote(g, 1.5, 2, 6).startsWith("Above the highest"));
        QVERIFY(concentrationNote(g, 0.2, 2, 6).startsWith("Below the lowest"));
        QVERIFY(concentrationNote(g, 2.3, 2, 6).startsWith("A is above 2"));
        QVERIFY(concentrationNote(fitLine({2, 4, 6}, {0.4, 0.8, 1.2}, true), 0.2, 2, 6).isEmpty());
    }
    // ---------------------------------------------------------------- naming, counter, log, export
    void names() {
        QCOMPARE(sanitizeSampleName("caffeine"), QStringLiteral("caffeine"));
        QCOMPARE(sanitizeSampleName(" caffeine 2/3 "), QStringLiteral("caffeine_2-3"));
        QCOMPARE(sanitizeSampleName("a:b*c?\"<>|"), QStringLiteral("a-bc"));
        QCOMPARE(sanitizeSampleName(""), QStringLiteral("sample"));
        QCOMPARE(sanitizeSampleName("../x"), QStringLiteral("x"));
        QCOMPARE(sanitizeSampleName("CON"), QStringLiteral("CON_"));
        QCOMPARE(operatorFolderName("Jöns Svensson"), QStringLiteral("jons-svensson"));
        QCOMPARE(operatorFolderName("Guest"), QStringLiteral("guest"));
        QCOMPARE(operatorFolderName("  "), QStringLiteral("guest"));
        QCOMPARE(DataStore::numbered("caffeine", 4), QStringLiteral("caffeine_004"));
        QCOMPARE(DataStore::numbered("x", 1234), QStringLiteral("x_1234"));
    }

    void counterContinuesAndNeverOverwrites() {
        QTemporaryDir d;
        const QString dir = d.path();
        QCOMPARE(DataStore::nextNumber(dir, "caffeine"), 1);
        touch(dir + "/caffeine_001.csv");
        touch(dir + "/caffeine_007.jdx");
        touch(dir + "/caffeine_extra_010.csv");   // another name
        touch(dir + "/Caffeine_003_series.csv");   // case-insensitive, any suffix
        touch(dir + "/caffeine2_050.csv");
        QCOMPARE(DataStore::nextNumber(dir, "caffeine"), 8);
        QCOMPARE(DataStore::nextNumber(dir, "caffeine2"), 51);
        DataStore store(d.path());
        Spectrum s;
        s.x = {500, 400};
        s.y = {0.1, 0.2};
        DataStore::Saved a, b;
        QString e;
        QVERIFY2(store.saveMeasurement(dir, "caffeine", s, {{"k", 1}}, &a, &e), qPrintable(e));
        QVERIFY(store.saveMeasurement(dir, "caffeine", s, {}, &b, &e));
        QCOMPARE(a.name, QStringLiteral("caffeine_008"));
        QCOMPARE(b.name, QStringLiteral("caffeine_009"));
        for (const char* ext : {".csv", ".jdx", ".json"}) QVERIFY(QFile::exists(dir + "/caffeine_008" + ext));
        const QJsonObject side = readJson(dir + "/caffeine_008.json");
        QCOMPARE(side["k"].toInt(), 1);
        QCOMPARE(side["name"].toString(), QStringLiteral("caffeine_008"));
        QCOMPARE(side["files"].toArray().size(), 3);
        // a stray sidecar with the next number is not overwritten either
        touch(dir + "/caffeine_010.json");
        DataStore::Saved c;
        QVERIFY(store.saveMeasurement(dir, "caffeine", s, {}, &c, &e));
        QCOMPARE(c.name, QStringLiteral("caffeine_011"));
        // a sidecar-only record (a baseline kept in the instrument)
        DataStore::Saved bl;
        QVERIFY(store.saveMeasurement(dir, "blank_water", Spectrum(), {}, &bl, &e, false));
        QVERIFY(QFile::exists(dir + "/blank_water_001.json"));
        QVERIFY(!QFile::exists(dir + "/blank_water_001.csv"));
        // reserving a number with a file of its own
        DataStore::Saved r;
        QVERIFY(store.reserve(dir, "caffeine", "_series.csv", &r, &e));
        QCOMPARE(r.name, QStringLiteral("caffeine_012"));
        QVERIFY(QFile::exists(dir + "/caffeine_012_series.csv"));
    }

    void dayLogAndExport() {
        QTemporaryDir d;
        DataStore store(d.path());
        const QDate day(2026, 12, 1);
        const QString f = store.folder(day, "Test Person");
        QVERIFY(f.endsWith("/test-person/2026-12-01"));
        Spectrum a, b;
        a.x = {500, 450, 400};
        a.y = {0.1, 0.5, 0.2};
        b.x = {450, 400, 350};
        b.y = {0.3, 0.4, 0.9};
        DataStore::Saved sa, sb;
        QString e;
        QVERIFY(store.saveMeasurement(f, "x", a, {}, &sa, &e));
        QVERIFY(store.saveMeasurement(f, "y", b, {}, &sb, &e));
        QVERIFY(DataStore::appendLog(f, {{"time", "2026-12-01T10:00:00"}, {"name", "x_001"}, {"kind", "spectrum"},
                                         {"file", "x_001.csv"}, {"note", "comma, and \"quotes\""}}, &e));
        QVERIFY(DataStore::appendLog(f, {{"time", "2026-12-01T10:05:00"}, {"name", "blank_water_001"}, {"kind", "blank"},
                                         {"file", "blank_water_001.json"}}, &e));
        QVERIFY(DataStore::appendLog(f, {{"time", "2026-12-01T10:10:00"}, {"name", "y_001"}, {"kind", "spectrum"},
                                         {"file", "y_001.csv"}, {"lambda_max_nm", 350.0}}, &e));
        const QList<QJsonObject> rows = store.dayLog(day, "Test Person");
        QCOMPARE(rows.size(), 3);
        QCOMPARE(rows[0]["name"].toString(), QStringLiteral("y_001"));   // newest first
        QCOMPARE(rows[0]["lambda_max_nm"].toDouble(), 350.0);
        QCOMPARE(rows[2]["note"].toString(), QStringLiteral("comma, and \"quotes\""));
        QCOMPARE(store.dayLog(day).size(), 3);   // all operators
        QString path;
        int cols = 0;
        QVERIFY2(store.exportDay(day, "Test Person", &path, &cols, &e), qPrintable(e));
        QCOMPARE(cols, 2);   // the blank is left out
        QFile out(path);
        QVERIFY(out.open(QIODevice::ReadOnly));
        const QList<QByteArray> lines = out.readAll().trimmed().split('\n');
        QVERIFY(lines[0].startsWith("# LibreUVVis ") && lines[0].endsWith(" all spectra"));   // the marker File > Open knows
        QCOMPARE(lines[1], QByteArray("wavelength_nm,x_001,y_001"));
        QCOMPARE(lines.size(), 6);   // 350, 400, 450, 500
        QCOMPARE(lines[2], QByteArray("350,,0.9"));
        QCOMPARE(lines[5], QByteArray("500,0.1,"));
        // a second export doesn't overwrite the first
        QString path2;
        QVERIFY(store.exportDay(day, "Test Person", &path2, &cols, &e));
        QVERIFY(path2 != path);
    }

    // ---------------------------------------------------------------- blanks
    void blankStaleness() {
        const QDateTime t0(QDate(2026, 12, 1), QTime(9, 0));
        ScanParams p;
        p.startNm = 800;
        p.endNm = 400;
        p.stepNm = 1;
        BlankInfo b;
        const auto reason = [&b](const QString& kind, const ScanParams& q, const QDateTime& t, int max) {
            Blank n = b;
            n.instrument = kind;
            n.params = q;
            const QString why = blankMisfit(b, n);
            return why.isEmpty() ? blankAgeReason(b, t, max) : why;
        };
        QCOMPARE(reason("uv2101pc", p, t0, 60), QStringLiteral("no blank yet"));
        b.valid = true;
        b.name = "water";
        b.time = t0;
        b.instrument = "uv2101pc";
        b.params = p;
        QVERIFY(reason("uv2101pc", p, t0.addSecs(59 * 60), 60).isEmpty());
        QVERIFY(reason("uv2101pc", p, t0.addSecs(61 * 60), 60).contains("older than 60 min"));
        QVERIFY(reason("uv2101pc", p, t0.addSecs(600 * 60), 0).isEmpty());   // no age limit
        QVERIFY(reason("lambda750", p, t0, 60).contains("another instrument"));
        ScanParams q = p;
        q.endNm = 200;
        QCOMPARE(reason("uv2101pc", q, t0, 60), QStringLiteral("the range changed"));
        q = p;
        q.slitNm = 2;
        QCOMPARE(reason("uv2101pc", q, t0, 60), QStringLiteral("the settings changed"));
        q = p;
        q.stepNm = 0.5;
        QCOMPARE(reason("uv2101pc", q, t0, 60), QStringLiteral("the settings changed"));
    }

    // ---------------------------------------------------------------- series scheduling (pure)
    void seriesSchedule() {
        SeriesSchedule s;
        s.start = QDateTime(QDate(2026, 12, 1), QTime(12, 0));
        s.everyS = 30;
        s.total = 5;
        QCOMPARE(s.end(), s.start.addSecs(120));
        int missed = -1;
        QCOMPARE(s.slotNow(0, s.start.addSecs(-1)), -1);
        QCOMPARE(s.slotNow(0, s.start, &missed), 0);
        QCOMPARE(missed, 0);
        QCOMPARE(s.slotNow(1, s.start.addSecs(29)), -1);
        QCOMPARE(s.slotNow(1, s.start.addSecs(30)), 1);
        QCOMPARE(s.slotNow(1, s.start.addSecs(95), &missed), 3);   // slots 1 and 2 were missed
        QCOMPARE(missed, 2);
        QCOMPARE(s.slotNow(4, s.start.addSecs(3600), &missed), 4);   // the last one is always measured
        QCOMPARE(missed, 0);
        QCOMPARE(s.slotNow(1, s.start.addSecs(3600), &missed), 4);
        QCOMPARE(missed, 3);
        QCOMPARE(s.slotNow(5, s.start.addSecs(3600)), -1);   // over

        double v = 0;
        QVERIFY(parseDuration("30 s", &v) && v == 30);
        QVERIFY(parseDuration("2 h", &v) && v == 7200);
        QVERIFY(parseDuration("5min", &v) && v == 300);
        QVERIFY(parseDuration("1:30", &v) && v == 90);
        QVERIFY(parseDuration("90", &v) && v == 90);
        QVERIFY(parseDuration("0,5 h", &v) && v == 1800);
        QVERIFY(!parseDuration("soon", &v));
        QVector<double> wl;
        QVERIFY(parseWavelengths("A at 273, 350 nm", &wl));
        QCOMPARE(wl, (QVector<double>{273, 350}));
        QVERIFY(!parseWavelengths("full scan", &wl));
        const QDateTime now(QDate(2026, 12, 1), QTime(14, 0));
        QDateTime t;
        QVERIFY(parseStartTime("now", now, &t) && t == now);
        QVERIFY(parseStartTime("15:30", now, &t) && t == QDateTime(QDate(2026, 12, 1), QTime(15, 30)));
        QVERIFY(parseStartTime("09:00", now, &t) && t == QDateTime(QDate(2026, 12, 2), QTime(9, 0)));   // tomorrow
        QVERIFY(!parseStartTime("whenever", now, &t));
    }

    // ---------------------------------------------------------------- settings
    void settingsAndOperators() {
        QTemporaryDir d;
        {
            QFile f(d.filePath("operators.txt"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("# names\nPerson One\n\nPerson Two\n");
        }
        WorkflowSettings s(d.filePath("settings.ini"));
        QCOMPARE(s.operators(), (QStringList{"Guest", "Person One", "Person Two"}));
        QCOMPARE(s.currentOperator(), QStringLiteral("Guest"));
        QCOMPARE(s.nickname("lambda750"), QStringLiteral("PerkinElmer Lambda 750"));
        QCOMPARE(s.nickname("uv2101pc"), QStringLiteral("Shimadzu UV-2101PC"));
        QCOMPARE(s.blankMaxAgeMin(), 60);
        s.setCurrentOperator("Someone New");
        QVERIFY(s.operators().contains("Someone New"));
        s.setNickname("uv2101pc", "Frank");
        WorkflowSettings s2(d.filePath("settings.ini"));
        QCOMPARE(s2.currentOperator(), QStringLiteral("Someone New"));
        QCOMPARE(s2.nickname("uv2101pc"), QStringLiteral("Frank"));
    }

    void presets() {
        Rig rig("uv2101pc");
        QJsonObject r = rig.h({{"cmd", "preset_set"}, {"name", "uvvis"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(rig.session.params().startNm, 800.0);
        QCOMPARE(rig.session.params().endNm, 200.0);
        QCOMPARE(r["preset"].toString(), QStringLiteral("uvvis"));
        r = rig.h({{"cmd", "preset_set"}, {"name", "sphere"}});
        QVERIFY(!r["ok"].toBool());   // Lambda 750 only
        r = rig.h({{"cmd", "preset_set"}, {"name", "custom"}, {"start", 700}, {"end", 300}});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(r["preset"].toString(), QStringLiteral("custom"));
        Rig lambda("lambda750");                       // the ordinate goes through a custom preset too
        r = lambda.h({{"cmd", "preset_set"}, {"name", "custom"}, {"start", 700}, {"end", 300}, {"ordinate", "%T"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(lambda.session.params().ordinate, QStringLiteral("%T"));
        // %R (sphere): refused with the standard detector module, offered with the sphere
        r = lambda.h({{"cmd", "preset_set"}, {"name", "sphere"}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY(r["error"].toString().contains("integrating sphere"));
        lambda.h({{"cmd", "disconnect"}});
        lambda.session.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}, {"sim_module", "sphere"}});
        QVERIFY(lambda.session.waitIdle(60000));
        r = lambda.h({{"cmd", "preset_set"}, {"name", "sphere"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(lambda.session.params().ordinate, QStringLiteral("%R"));
        QCOMPARE(r["preset"].toString(), QStringLiteral("sphere"));
    }

    void strictBooleans() {
        // 1 or "true" must not be read as false: a lamp switched off, or a real port instead of a dry run
        Rig rig("uv2101pc");
        QJsonObject r = rig.h({{"cmd", "lamp"}, {"name", "d2_lamp"}, {"on", 1}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY(r["error"].toString().contains("on=true|false"));
        rig.h({{"cmd", "disconnect"}});
        r = rig.h({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "/dev/ttyS0"}, {"dry_run", "true"}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY(r["error"].toString().contains("dry_run"));
    }

    void methodFromOtherInstrument() {
        // a method saved on the Lambda 750 does not send its instrument settings to the UV-2101PC
        Rig rig("uv2101pc");
        QString e;
        QVERIFY(rig.wf->applyMethodSettings(
            {{"instrument", "lambda750"}, {"instrument_settings", QJsonObject{{"detector_change_nm", 790.0}}}}, &e));
        QVERIFY(!rig.wf->pendingInstrumentSettings().contains("detector_change_nm"));
        QVERIFY(!rig.session.state()["instrument_settings"].toObject().contains("detector_change_nm") ||
                rig.session.state()["instrument_settings"].toObject()["detector_change_nm"].toDouble() != 790.0);
    }


    // ---------------------------------------------------------------- calibration
    void lineFit() {
        LineFit f = fitLine({0.1, 0.2, 0.4}, {0.11, 0.21, 0.41}, false);   // A = 1.0 c + 0.01
        QVERIFY(f.ok);
        QVERIFY(std::abs(f.slope - 1.0) < 1e-9 && std::abs(f.intercept - 0.01) < 1e-9);
        QVERIFY(std::abs(f.r2 - 1.0) < 1e-12);
        f = fitLine({1, 2}, {2, 4}, true);
        QVERIFY(f.ok && std::abs(f.slope - 2) < 1e-12 && f.intercept == 0);
        QVERIFY(!fitLine({1}, {2}, false).ok);                             // one point needs a zero intercept
        QVERIFY(fitLine({1}, {2}, true).ok);
        // ferrocene in mM, 1 cm: slope 0.0956 per mM -> 95.6 L mol-1 cm-1
        QVERIFY(std::abs(absorptivity(0.0956, 1.0, "mM") - 95.6) < 1e-9);
        QVERIFY(std::abs(absorptivity(0.5, 0.5, "M") - 1.0) < 1e-12);
        QVERIFY(std::abs(absorptivity(0.002, 1.0, "uM") - 2000) < 1e-9);
    }

    void calibrationWithSimulator() {
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        rig.h({{"cmd", "blank"}, {"name", "water"}});
        QJsonObject r = rig.h({{"cmd", "calib_standard"}, {"conc", 0.1}});
        QVERIFY(!r["ok"].toBool());                                          // no wavelength yet
        r = rig.h({{"cmd", "calib_set"}, {"nm", 520}, {"unit", "mM"}, {"path_cm", 1.0}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        rig.h({{"cmd", "sim"}, {"key", "sample"}, {"value", true}});
        for (double c : {0.2, 0.5, 1.0}) {
            rig.h({{"cmd", "sim"}, {"key", "concentration"}, {"value", c}});
            r = rig.h({{"cmd", "calib_standard"}, {"conc", c}, {"prompt", false}});
            QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        }
        rig.h({{"cmd", "sim"}, {"key", "concentration"}, {"value", 0.7}});
        r = rig.h({{"cmd", "calib_unknown"}, {"name", "unknown_A"}, {"prompt", false}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QJsonObject cal = rig.h({{"cmd", "calib_status"}})["calibration"].toObject();
        QCOMPARE(cal["standards"].toArray().size(), 3);
        const QJsonObject fit = cal["fit"].toObject();
        QVERIFY(fit["ok"].toBool());
        QVERIFY2(fit["r2"].toDouble() > 0.999, qPrintable(QString::number(fit["r2"].toDouble())));
        const double found = cal["unknowns"].toArray()[0].toObject()["conc"].toDouble();
        QVERIFY2(std::abs(found - 0.7) < 0.02, qPrintable(QString::number(found)));
        // the calibration file: header, three standards, the unknown
        QFile f(cal["file"].toString());
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(f.readAll());
        QVERIFY(text.contains("wavelength_nm: 520"));
        QVERIFY(text.contains("# SIMULATED"));   // standards from the simulator: the calibration's file is marked too
        QCOMPARE(text.count("\nstandard,"), 3);
        QVERIFY(text.contains("\nunknown,unknown_A_001,"));
        // leaving a standard out refits
        r = rig.h({{"cmd", "calib_use"}, {"index", 0}, {"use", false}});
        QCOMPARE(r["calibration"].toObject()["fit"].toObject()["n"].toInt(), 2);
        {   // opened again (File > Open) elsewhere: the same standards, unknown and fit
            Rig other("uv2101pc");
            QString e;
            QVERIFY2(other.wf->openCalibration(cal["file"].toString(), &e), qPrintable(e));
            const auto& c = other.wf->calibration();
            QCOMPARE(c.standards.size(), 3);
            QCOMPARE(c.unknowns.size(), 1);
            QVERIFY(!c.standards[0].use);
            QCOMPARE(c.fit.n, 2);
            QCOMPARE(c.nm, 520.0);
            QCOMPARE(c.unit, QStringLiteral("mM"));
            QVERIFY(c.file.isEmpty());   // the opened file is never rewritten: a change makes a new one
            QCOMPARE(uvvis::openKind(cal["file"].toString(), nullptr, &e), QStringLiteral("calibration"));
        }
        {   // one way of measuring per calibration: by readings here, so whole spectra are refused; no file is written
            const QString f = cal["file"].toString();
            QFile a(f);
            QVERIFY(a.open(QIODevice::ReadOnly));
            const QByteArray before = a.readAll();
            a.close();
            const QJsonObject b = rig.h({{"cmd", "calib_set"}, {"by", "scan"}});
            QVERIFY(!b["ok"].toBool());
            QVERIFY(b["error"].toString().contains("start a new calibration"));
            QVERIFY(rig.h({{"cmd", "calib_set"}, {"by", "reading"}, {"unit", "mM"}})["ok"].toBool());   // unchanged
            QVERIFY(a.open(QIODevice::ReadOnly));
            QCOMPARE(a.readAll(), before);
        }
        // the wavelength can't change under existing standards
        QVERIFY(!rig.h({{"cmd", "calib_set"}, {"nm", 450}})["ok"].toBool());
    }
    void calibrationTypedNumbers() {   // a decimal comma is read; text that is no number changes nothing
        Rig rig("lambda750");
        QVERIFY(rig.h({{"cmd", "calib_set"}, {"nm", 520}, {"unit", "mM"}, {"path_cm", "0,5"}})["ok"].toBool());
        QCOMPARE(rig.wf->calibration().pathCm, 0.5);   // was 1
        for (const QJsonValue& v : {QJsonValue(0), QJsonValue(-1), QJsonValue("ten")})
            QVERIFY(!rig.h({{"cmd", "calib_set"}, {"path_cm", v}})["ok"].toBool());
        QCOMPARE(rig.wf->calibration().pathCm, 0.5);
        QVERIFY(!rig.h({{"cmd", "calib_standard"}, {"conc", "abc"}, {"prompt", false}})["ok"].toBool());   // was a standard of 0
    }
    void calibrationNeedsAbsorbance() {   // a single-beam energy scan was put on the line as if it were A
        Rig rig("lambda750");
        rig.h({{"cmd", "set"}, {"start", 560}, {"end", 480}, {"step", 5}, {"ordinate", "E1"}});
        rig.h({{"cmd", "calib_set"}, {"nm", 520}, {"by", "scan"}});
        const QJsonObject r = rig.h({{"cmd", "calib_standard"}, {"conc", 0.2}, {"prompt", false}});
        QVERIFY2(r["ok"].toBool(), QJsonDocument(r).toJson());
        QVERIFY(rig.wf->calibration().standards.isEmpty());
        QVERIFY(rig.wf->state()["last_error"].toString().contains("not absorbance"));
    }
    void calibrationOwnScatter() {   // from a file: replicates that scatter, a value outside, two standards only
        Rig rig("lambda750");
        auto open = [&rig](const QByteArray& rows) {
            const QString path = rig.dir.filePath("c_calibration.csv");
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly)) return QJsonObject();
            f.write("# wavelength_nm: 525, path_cm: 0.5, unit: mM, through_zero: no, by: reading\nkind,name,conc_mM,A,used_in_fit\n" + rows);
            f.close();
            QString e;
            if (!rig.wf->openCalibration(path, &e)) qWarning() << e;
            return rig.h({{"cmd", "calib_status"}})["calibration"].toObject();
        };
        QJsonObject c = open("standard,s,0.1,0.121,yes\nstandard,s,0.2,0.239,yes\nstandard,s,0.3,0.361,yes\nstandard,s,0.4,0.479,yes\n"
                             "unknown,x_001,,0.25,\nunknown,x_002,,0.30,\nunknown,x_003,,0.35,\nunknown,y_001,,0.9,\n");
        const QJsonObject fit = c["fit"].toObject();
        QVERIFY(std::abs(fit["absorptivity"].toDouble() - 2392) < 1);    // A = 1.196 c, 0.5 cm, mM
        QVERIFY(std::abs(fit["absorptivity_sd"].toDouble() - fit["s_slope"].toDouble() * 2000) < 1e-6);
        QVERIFY(std::abs(fit["absorptivity_ci95"].toDouble() / fit["absorptivity_sd"].toDouble() - 4.303) < 1e-3);
        const QJsonObject x = c["unknowns"].toArray()[0].toObject(), y = c["unknowns"].toArray()[3].toObject();
        QVERIFY(std::abs(x["mean_conc_sd"].toDouble() - 0.05 / std::sqrt(3.0) / 1.196) < 2e-4);   // was 0.0006
        QVERIFY(!x.contains("note"));
        QVERIFY(y["note"].toString().startsWith("Above the highest standard"));
        c = open("standard,s,0.1,0.121,yes\nstandard,s,0.2,0.239,yes\nunknown,x_001,,0.2,\n");
        QVERIFY(c["unknowns"].toArray()[0].toObject()["conc_sd"].isNull());
        QVERIFY(c["fit"].toObject()["absorptivity_sd"].isNull());
    }
    void calibrationBySpectrumChangesWavelength() {   // spectra are read again at the new wavelength
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        rig.h({{"cmd", "blank"}, {"name", "water"}});
        rig.h({{"cmd", "calib_set"}, {"nm", 450}, {"by", "scan"}});
        rig.h({{"cmd", "sim"}, {"key", "sample"}, {"value", true}});
        for (double c : {0.2, 0.5, 1.0}) {
            rig.h({{"cmd", "sim"}, {"key", "concentration"}, {"value", c}});
            const QJsonObject r = rig.h({{"cmd", "calib_standard"}, {"conc", c}, {"prompt", false}});
            QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        }
        auto lastA = [&] {
            const QJsonArray st = rig.h({{"cmd", "calib_status"}})["calibration"].toObject()["standards"].toArray();
            return st.last().toObject()["A"].toDouble();
        };
        const double at450 = lastA();
        const QJsonObject r = rig.h({{"cmd", "calib_set"}, {"nm", 520}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const double at520 = lastA();
        QVERIFY2(at520 > at450 * 1.5, qPrintable(QStringLiteral("%1 %2").arg(at450).arg(at520)));   // the dye peaks near 520 nm
        QVERIFY(r["calibration"].toObject()["fit"].toObject()["ok"].toBool());
        {   // the fit and the file follow the new wavelength; a refused change changes nothing
            const QJsonObject cal = r["calibration"].toObject();
            QFile f(cal["file"].toString());
            QVERIFY(f.open(QIODevice::ReadOnly));
            QVERIFY(QString::fromUtf8(f.readAll()).contains("wavelength_nm: 520"));
            const QJsonObject bad = rig.h({{"cmd", "calib_set"}, {"nm", 450}, {"by", "reading"}});
            QVERIFY(!bad["ok"].toBool());
            QCOMPARE(rig.h({{"cmd", "calib_status"}})["calibration"].toObject()["nm"].toDouble(), 520.0);
            QVERIFY(!rig.h({{"cmd", "calib_set"}, {"nm", QJsonValue()}})["ok"].toBool());   // not a wavelength
            QCOMPARE(rig.h({{"cmd", "calib_status"}})["calibration"].toObject()["nm"].toDouble(), 520.0);
        }
    }

    // ---------------------------------------------------------------- measure, blank, autosave
    void lambdaMeasureAsksForBlankThenMeasures() {   // Banshee, 2026-12-02: Measure without a blank
        Rig rig("lambda750");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        QJsonObject r = rig.h({{"cmd", "measure"}});
        QCOMPARE(r["waiting"].toString(), QStringLiteral("blank"));
        QVERIFY(!r["skippable"].toBool());   // the Lambda needs its blank
        r = rig.h({{"cmd", "continue"}});   // the blank is in: it is measured, then back to idle
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(!rig.wf->hasPrompt());
        QVERIFY(rig.wf->blank().valid);
        r = rig.h({{"cmd", "measure"}});      // the operator presses Measure when the sample is in
        QVERIFY2(r["started"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY2(rig.session.state()["last_ok"].toBool(), qPrintable(rig.session.state()["last_error"].toString()));
        QCOMPARE(rig.session.spectrum().ordinate, QStringLiteral("A"));
    }
    void lambdaArmedScanRecovers() {   // Banshee, 2026-12-02: ERROR 140 "Scan already running" after a stop
        Rig rig("lambda750");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        rig.h({{"cmd", "sim"}, {"key", "armed"}, {"value", true}});
        rig.h({{"cmd", "blank"}});   // RUN -> 140 -> SYST:STOP, set up again, RUN once more
        QVERIFY2(rig.session.state()["last_ok"].toBool(), qPrintable(rig.session.state()["last_error"].toString()));
        QVERIFY(rig.wf->blank().valid);
        rig.h({{"cmd", "sim"}, {"key", "stuck"}, {"value", true}});   // SYST:STOP does not help: say so, Stop/Reset
        rig.h({{"cmd", "blank"}});
        QJsonObject st = rig.session.state();
        QVERIFY(!st["last_ok"].toBool());
        QVERIFY(st["last_error"].toString().startsWith(kScanArmed));
        QVERIFY(st["scan_armed"].toBool());
        rig.h({{"cmd", "sim"}, {"key", "stuck"}, {"value", false}});
        QJsonObject r = rig.h({{"cmd", "reset"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(rig.session.state()["last_ok"].toBool());
        QVERIFY(!rig.session.state()["scan_armed"].toBool());
        rig.h({{"cmd", "blank"}});
        QVERIFY(rig.session.state()["last_ok"].toBool());
    }
    void nirOnTheLambdaOnly() {   // the Lambda 750's NIR range (PbS detector above 860.8 nm)
        Rig rig("lambda750");
        QJsonObject r = rig.h({{"cmd", "preset_set"}, {"name", "nir"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(rig.session.params().startNm, 2500.0);
        rig.h({{"cmd", "blank"}});
        QVERIFY2(rig.session.state()["last_ok"].toBool(), qPrintable(rig.session.state()["last_error"].toString()));
        Rig uv("uv2101pc");
        r = uv.h({{"cmd", "preset_set"}, {"name", "nir"}});
        QVERIFY(!r["ok"].toBool());   // the UV-2101PC stops at 900 nm
    }
    void blankBelongsToItsConnection() {   // Frankie, 2026-12-02: a dry-run blank was reused on the real scan
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        rig.h({{"cmd", "blank"}});
        QVERIFY(rig.wf->blank().valid);
        rig.h({{"cmd", "disconnect"}});
        rig.h({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});   // the same connection again
        QVERIFY(rig.wf->blank().valid);
        rig.h({{"cmd", "disconnect"}});
        rig.h({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}, {"dry_run", true}});   // another one
        QVERIFY(rig.session.isConnected());
        QVERIFY(!rig.wf->blank().valid);
        QCOMPARE(rig.wf->blankReason(), QStringLiteral("no blank yet"));
    }
    void measureWithBlankPrompt() {
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        rig.h({{"cmd", "operator_set"}, {"name", "Test Person"}});
        rig.h({{"cmd", "sample"}, {"name", "caffeine"}});
        // without a blank, measure asks for one (or refuses, without prompts)
        QJsonObject r = rig.h({{"cmd", "measure"}, {"prompt", false}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY(r["error"].toString().contains("blank"));
        r = rig.h({{"cmd", "measure"}});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(r["waiting"].toString(), QStringLiteral("blank"));
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("blank"));
        r = rig.h({{"cmd", "continue"}, {"blank", "buffer"}});   // the blank is in
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(rig.wf->blank().valid);
        QCOMPARE(rig.wf->blank().name, QStringLiteral("buffer"));
        QVERIFY(rig.wf->blank().autoZeroed);   // UV-2101PC: auto zero with the blank in
        QVERIFY(!rig.wf->hasPrompt());          // back to idle: "Blank done"; the operator presses Measure
        r = rig.h({{"cmd", "measure"}});        // the sample is in
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(!rig.wf->hasPrompt());
        const QString f = rig.folder();
        QVERIFY(f.endsWith("/test-person/2026-12-01"));
        for (const char* ext : {".csv", ".jdx", ".json"}) QVERIFY2(QFile::exists(f + "/caffeine_001" + ext), ext);
        QVERIFY(QFile::exists(f + "/blank_buffer_001.json"));
        const QJsonObject side = readJson(f + "/caffeine_001.json");
        QCOMPARE(side["operator"].toString(), QStringLiteral("Test Person"));
        QCOMPARE(side["instrument"].toObject()["kind"].toString(), QStringLiteral("uv2101pc"));
        QCOMPARE(side["instrument"].toObject()["nickname"].toString(), QStringLiteral("Shimadzu UV-2101PC"));
        QCOMPARE(side["blank"].toObject()["name"].toString(), QStringLiteral("buffer"));
        QCOMPARE(side["software"].toString(), QStringLiteral("LibreUVVis " LIBREUVVIS_VERSION));
        QVERIFY(side.contains("started") && side.contains("finished") && side.contains("params"));
        QVERIFY(std::abs(side["lambda_max_nm"].toDouble() - 520) < 3);
        // the blank is reused: the next measure starts right away
        r = rig.h({{"cmd", "measure"}});
        QVERIFY(r["started"].toBool());
        QVERIFY(QFile::exists(f + "/caffeine_002.csv"));
        QJsonObject wst = rig.session.state()["workflow"].toObject();
        QCOMPARE(wst["next_name"].toString(), QStringLiteral("caffeine_003"));
        QCOMPARE(wst["last_measurement"].toObject()["name"].toString(), QStringLiteral("caffeine_002"));
        // the day log
        r = rig.h({{"cmd", "log_today"}});
        const QJsonArray e = r["entries"].toArray();
        QCOMPARE(e.size(), 3);
        QCOMPARE(e[0].toObject()["name"].toString(), QStringLiteral("caffeine_002"));
        QCOMPARE(e[0].toObject()["blank"].toString(), QStringLiteral("buffer"));
        QCOMPARE(e[2].toObject()["kind"].toString(), QStringLiteral("blank"));
        // stale: an hour later, and after a range change
        rig.advance(61 * 60);
        r = rig.h({{"cmd", "measure"}});
        QCOMPARE(r["waiting"].toString(), QStringLiteral("blank"));
        QVERIFY(r["reason"].toString().contains("older"));
        rig.h({{"cmd", "cancel"}});
        QVERIFY(!rig.wf->hasPrompt());
        rig.h({{"cmd", "blank"}});   // measure a new blank now
        QVERIFY(rig.wf->blankReason().isEmpty());
        rig.h({{"cmd", "preset_set"}, {"name", "uvvis"}});
        QCOMPARE(rig.wf->blankReason(), QStringLiteral("the range changed"));
        // one sheet
        r = rig.h({{"cmd", "export_day"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(r["spectra"].toInt(), 2);
        // a blank is best practice, not a requirement: the operator may scan without one, and the files say so
        r = rig.h({{"cmd", "measure"}});
        QCOMPARE(r["waiting"].toString(), QStringLiteral("blank"));
        QVERIFY(r["skippable"].toBool());
        r = rig.h({{"cmd", "skip_blank"}});
        QVERIFY2(r["started"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(!rig.wf->hasPrompt());
        const QJsonObject s3 = readJson(f + "/caffeine_003.json");
        QCOMPARE(s3["blank_skipped"].toString(), QStringLiteral("the range changed"));
        QVERIFY(s3["blank"].toObject()["skipped"].toBool());   // the stale blank is not named
        QVERIFY(s3.contains("SIMULATED"));   // simulated data is marked in every file
        QFile csv(f + "/caffeine_003.csv");
        QVERIFY(csv.open(QIODevice::ReadOnly));
        QVERIFY(csv.readAll().contains("# SIMULATED:"));
        QVERIFY(!rig.h({{"cmd", "skip_blank"}})["ok"].toBool());   // nothing to skip now
        r = rig.h({{"cmd", "measure"}, {"skip_blank", true}});        // agents: without asking
        QVERIFY(r["started"].toBool());
        QVERIFY(readJson(f + "/caffeine_004.json").contains("blank_skipped"));
    }

    void lambdaMeasureAndRead() {
        Rig rig("lambda750");
        rig.h({{"cmd", "preset_set"}, {"name", "custom"}, {"start", 700}, {"end", 400}, {"step", 2}});
        QJsonObject r = rig.h({{"cmd", "blank"}, {"name", "water"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(QFile::exists(rig.folder() + "/blank_water_001.csv"));   // the background scan (raw)
        QVERIFY(!rig.wf->blank().autoZeroed);
        rig.h({{"cmd", "sample"}, {"name", "dye"}});
        r = rig.h({{"cmd", "measure"}});
        QVERIFY(r["started"].toBool());
        const QJsonObject side = readJson(rig.folder() + "/dye_001.json");
        QCOMPARE(side["ordinate"].toString(), QStringLiteral("A"));   // A from the blank
        QVERIFY(side["auto_zero_before"].toBool());                   // Lambda: 0 %T before each scan
        QVERIFY(std::abs(side["lambda_max_nm"].toDouble() - 520) < 4);
        // single wavelengths and their ratio
        r = rig.h({{"cmd", "read"}, {"nm", "520, 600"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QJsonArray rd = rig.session.readings();
        QCOMPARE(rd.size(), 2);
        QVERIFY(std::abs(rd[0].toObject()["A"].toDouble() - 0.62) < 0.05);
        const QJsonObject rs = readJson(rig.folder() + "/dye_002.json");
        QVERIFY(rs["ratio"].toDouble() > 5);
        // outside the blank: a new blank is asked for
        r = rig.h({{"cmd", "read"}, {"nm", 300}, {"prompt", false}});
        QVERIFY(!r["ok"].toBool());
    }

    // ---------------------------------------------------------------- time series with a fake clock
    void seriesWithFakeClock() {
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        rig.h({{"cmd", "blank"}});
        QJsonObject r = rig.h({{"cmd", "series_start"}, {"every", "30 s"}, {"count", 5}, {"wavelengths", "520"},
                               {"name", "kin"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(rig.wf->series().running);
        // measuring between points is refused
        QVERIFY(!rig.session.handle({{"cmd", "measure"}})["ok"].toBool());
        const QString file = rig.wf->series().file;
        QVERIFY(file.endsWith("/kin_001_series.csv"));
        rig.wf->tick();   // slot 0 is due now
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().points, 1);
        rig.advance(10);
        rig.wf->tick();   // not yet
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().points, 1);
        rig.advance(20);
        rig.wf->tick();
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().points, 2);
        QCOMPARE(rig.wf->series().next, 2);
        r = rig.h({{"cmd", "series_status"}});
        QCOMPARE(r["series"].toObject()["done"].toInt(), 2);
        QCOMPARE(r["series"].toObject()["next_in_s"].toInt(), 30);
        // the program was busy for a while: slots 2 and 3 pass, slot 4 (the last) is measured
        rig.advance(95);
        rig.wf->tick();
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().missed, 2);
        QCOMPARE(rig.wf->series().points, 3);
        QVERIFY(!rig.wf->series().running);
        QCOMPARE(dataRows(file), 3);
        const QJsonObject side = readJson(file.left(file.size() - 11) + ".json");
        QCOMPARE(side["points"].toInt(), 3);
        QCOMPARE(side["end_reason"].toString(), QStringLiteral("done"));
        // A at 520 nm, as a series of readings: the simulator's reaction starts without product (the fake clock does not
        // move the simulator's own time, so no rise is checked here)
        QVERIFY2(rig.wf->series().data[0].values[0] < 0.6 && rig.wf->series().data[0].values[0] > -0.05, qPrintable(QString::number(rig.wf->series().data[0].values[0])));
        QVERIFY(!rig.session.handle({{"cmd", "series_stop"}})["ok"].toBool());
    }

    // ---------------------------------------------------------------- single wavelength: the blank is one reading
    void singleWavelengthBlankIsAReading() {
        for (const QString kind : {QStringLiteral("lambda750"), QStringLiteral("uv2101pc")}) {
            Rig rig(kind);
            rig.h({{"cmd", "sample"}, {"name", "dye"}});
            QJsonObject r = rig.h({{"cmd", "sample_read"}, {"nm", 520}, {"seconds", 2}});
            QCOMPARE(r["waiting"].toString(), QStringLiteral("blank"));   // no blank yet: asked for
            const qint64 seqBefore = rig.session.log()->lastSeq();
            r = rig.h({{"cmd", "continue"}});
            QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
            QCOMPARE(rig.wf->blank().nms, QVector<double>{520});
            QVERIFY(rig.session.background().isEmpty());   // no background scan
            // no scan: a handful of commands (the wavelength, UV-2101PC auto zero, the reading), not hundreds of points
            int out = 0;
            for (const TrafficEntry& e : rig.session.log()->since(seqBefore, 100000)) out += e.kind == "out";
            QVERIFY2(out > 0 && out < 25, qPrintable(QString::number(out)));
            // the same wavelength: no new blank; another one: asked again (only that reading)
            QVERIFY(rig.wf->state()["blank"].toObject().contains("at_nm"));
            r = rig.h({{"cmd", "sample_read"}, {"nm", 520}, {"seconds", 1}});
            QVERIFY2(r["started"].toBool(), qPrintable(QJsonDocument(r).toJson()));
            r = rig.h({{"cmd", "sample_read"}, {"nm", 600}, {"prompt", false}});
            QVERIFY(!r["ok"].toBool());
            QVERIFY(r["error"].toString().contains("wavelength changed"));
            QVERIFY(std::abs(rig.wf->samples().last().a - (kind == "lambda750" ? 0.62 : 0.85)) < 0.06);
            // a full scan still needs a full blank
            r = rig.h({{"cmd", "measure"}, {"prompt", false}});
            QVERIFY(!r["ok"].toBool());
        }
    }

    void samplesTable() {
        Rig rig("lambda750");
        rig.h({{"cmd", "sample"}, {"name", "dye"}});
        rig.h({{"cmd", "blank"}, {"nm", 520}});
        QCOMPARE(rig.wf->blank().nms.size(), 1);
        for (int i = 0; i < 3; ++i) {
            const QJsonObject r = rig.h({{"cmd", "sample_read"}, {"nm", 520}, {"seconds", 3}});
            QVERIFY2(r["started"].toBool(), qPrintable(r["error"].toString()));
        }
        const auto& rows = rig.wf->samples();
        QCOMPARE(rows.size(), 3);
        QCOMPARE(rows[0].name, QStringLiteral("dye_001"));
        QCOMPARE(rows[2].name, QStringLiteral("dye_003"));   // auto-increment
        QVERIFY(rows[0].n >= 1);   // how many fit in 3 s depends on the machine (slow CI runners)
        if (rows[0].n > 1) QVERIFY(std::isfinite(rows[0].sd) && rows[0].sd < 0.05);   // one reading: no SD
        QVERIFY(std::abs(rows[1].a - 0.62) < 0.05);
        QCOMPARE(rows[0].seconds, 3.0);
        const QString file = rig.wf->samplesFile();
        QVERIFY(file.endsWith("/samples_001.csv"));
        QCOMPARE(dataRows(file), 3);
        {   // opened again (File > Open): the same rows, and new readings go on in the same table
            Rig other("lambda750");
            QString e;
            QCOMPARE(uvvis::openKind(file, nullptr, &e), QStringLiteral("samples"));
            QVERIFY2(other.wf->openSamples(file, &e), qPrintable(e));
            QCOMPARE(other.wf->samples().size(), 3);
            QCOMPARE(other.wf->samples()[2].name, QStringLiteral("dye_003"));
            QVERIFY(std::abs(other.wf->samples()[1].a - rows[1].a) < 1e-5);   // 5 decimals in the file
            QCOMPARE(other.wf->samples()[0].nm, 520.0);
            QVERIFY(other.wf->samplesFile().isEmpty());   // the opened table stays as it is
            QFile tf(file);
            QVERIFY(tf.open(QIODevice::ReadOnly));
            const QByteArray before = tf.readAll();
            tf.close();
            other.h({{"cmd", "blank"}, {"nm", 520}});
            const QJsonObject r2 = other.h({{"cmd", "sample_read"}, {"nm", 520}, {"seconds", 1}});
            QVERIFY2(r2["started"].toBool(), qPrintable(r2["error"].toString()));
            QCOMPARE(other.wf->samples().size(), 4);
            QVERIFY(!other.wf->samplesFile().isEmpty() && other.wf->samplesFile() != file);
            QCOMPARE(dataRows(other.wf->samplesFile()), 4);
            QVERIFY(tf.open(QIODevice::ReadOnly));
            QCOMPARE(tf.readAll(), before);
        }
        // delete the second row
        QJsonObject r = rig.h({{"cmd", "samples_delete"}, {"index", 2}});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(rig.wf->samples().size(), 2);
        QCOMPARE(rig.wf->samples()[1].name, QStringLiteral("dye_003"));
        QCOMPARE(dataRows(file), 2);
        // repeat the first row: same name, new values, its own file
        rig.h({{"cmd", "sim"}, {"key", "concentration"}, {"value", 0.5}});
        r = rig.h({{"cmd", "sample_read"}, {"nm", 520}, {"repeat", 1}});
        QVERIFY2(r["started"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(rig.wf->samples().size(), 2);
        QCOMPARE(rig.wf->samples()[0].name, QStringLiteral("dye_001"));
        QVERIFY(rig.wf->samples()[0].a < 0.45);
        QVERIFY(rig.wf->samples()[0].file.startsWith("dye_001_repeat_001"));
        // the next new sample continues the counter
        rig.h({{"cmd", "sample_read"}, {"nm", 520}, {"seconds", 1}});
        QCOMPARE(rig.wf->samples().last().name, QStringLiteral("dye_004"));
        // the CSV: sample, A, SD, n, time, wavelength, blank
        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString csv = QString::fromUtf8(f.readAll());
        QVERIFY(csv.contains("sample,A,SD,n,time,wavelength_nm,blank,read_s"));
        QVERIFY(csv.contains("\ndye_001,"));
        QVERIFY(csv.contains(",520,water,"));
        r = rig.h({{"cmd", "samples_export"}, {"path", rig.dir.filePath("out.csv")}});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(dataRows(rig.dir.filePath("out.csv")), 3);
        // the day log has one line per sample
        int readings = 0;
        for (const QJsonObject& o : rig.wf->today()) readings += o["kind"].toString() == "reading";
        QCOMPARE(readings, 5);
        // with a calibration at the same wavelength: a concentration and its SE
        rig.h({{"cmd", "calib_set"}, {"nm", 520}, {"unit", "mM"}});
        for (double c : {0.5, 1.0, 1.5}) {
            rig.h({{"cmd", "sim"}, {"key", "concentration"}, {"value", c}});
            rig.h({{"cmd", "calib_standard"}, {"conc", c}});
        }
        QVERIFY(rig.wf->calibration().fit.ok);
        QVERIFY(std::isfinite(rig.wf->samples()[0].conc));
        QVERIFY(std::abs(rig.wf->samples().last().conc - 0.5) < 0.1);   // read at concentration 0.5
        rig.h({{"cmd", "samples_export"}, {"path", rig.dir.filePath("out2.csv")}});
        QFile f2(rig.dir.filePath("out2.csv"));
        QVERIFY(f2.open(QIODevice::ReadOnly));
        QVERIFY(f2.readAll().contains("conc_mM,conc_SE_mM"));
    }

    // ---------------------------------------------------------------- series interval, real time on the simulator
    void seriesIntervalRespected() {
        // wall-clock timing: meaningless on shared build machines (GitHub sets CI=true)
        if (qEnvironmentVariableIsSet("CI")) QSKIP("timing is not checked on build machines");
        for (const QString kind : {QStringLiteral("lambda750"), QStringLiteral("uv2101pc")}) {
            Rig rig(kind);
            rig.h({{"cmd", "sim"}, {"key", "time_scale"}, {"value", 0.1}});
            rig.wf->setClock(nullptr);   // the real clock
            rig.wf->setTickInterval(50);
            rig.h({{"cmd", "blank"}, {"nm", 520}});
            QJsonObject r = rig.h({{"cmd", "series_start"}, {"every", 0.5}, {"count", 6}, {"wavelengths", "520"}});
            QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
            QTRY_VERIFY_WITH_TIMEOUT(!rig.wf->series().running, 10000);
            const auto& d = rig.wf->series().data;
            QCOMPARE(d.size(), 6);
            QCOMPARE(rig.wf->series().missed, 0);
            // the schedule, not the machine, sets the pace: the mean interval is 0.5 s (single intervals jitter on CI)
            const double mean = (d.last().t - d.first().t) / (d.size() - 1);
            QVERIFY2(std::abs(mean - 0.5) < 0.1, qPrintable(QString::number(mean)));
            for (int i = 1; i < d.size(); ++i)
                QVERIFY2(d[i].t - d[i - 1].t > 0.3 && d[i].t - d[i - 1].t < 1.0, qPrintable(QString::number(d[i].t - d[i - 1].t)));
            QVERIFY(std::abs(rig.wf->seriesRate() - 2.0) < 0.5);
            // as fast as possible, until Stop: faster than the interval above, rate reported
            r = rig.h({{"cmd", "series_start"}, {"every", "fast"}, {"wavelengths", "520"}});
            QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
            QVERIFY(rig.wf->series().untilStop);
            QTRY_VERIFY_WITH_TIMEOUT(rig.wf->series().points >= 20, 10000);
            rig.h({{"cmd", "series_stop"}});
            QVERIFY(rig.wf->seriesRate() > 2);   // faster than the 0.5 s schedule above
            QVERIFY(rig.wf->state()["series"].toObject().contains("rate_per_s"));
        }
    }

    // The achieved rate "as fast as possible" in real time on the simulators (LIBREUVVIS_RATE=1; skipped otherwise)
    void seriesRateRealTime() {
        if (qEnvironmentVariableIsEmpty("LIBREUVVIS_RATE")) QSKIP("set LIBREUVVIS_RATE=1");
        for (const QString kind : {QStringLiteral("lambda750"), QStringLiteral("uv2101pc")}) {
            Rig rig(kind);
            rig.h({{"cmd", "sim"}, {"key", "time_scale"}, {"value", 1}});
            rig.wf->setClock(nullptr);
            rig.wf->setTickInterval(50);
            rig.h({{"cmd", "blank"}, {"nm", 520}});
            rig.h({{"cmd", "series_start"}, {"every", "fast"}, {"wavelengths", "520"}});
            QTest::qWait(10000);
            rig.h({{"cmd", "series_stop"}});
            qInfo().noquote() << kind << "readings/s:" << rig.wf->seriesRate() << "points:" << rig.wf->series().points;
        }
    }

    void seriesFullScansAndStop() {
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "custom"}, {"start", 600}, {"end", 450}});
        rig.h({{"cmd", "blank"}});
        QJsonObject r = rig.h({{"cmd", "series_start"}, {"every", 60}, {"for", "10 min"}, {"scan", true},
                               {"wavelengths", QJsonArray{520}}, {"name", "kin"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(rig.wf->series().schedule.total, 10);
        rig.wf->tick();
        rig.session.waitIdle(30000);
        rig.advance(60);
        rig.wf->tick();
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().points, 2);
        QVERIFY(QFile::exists(rig.folder() + "/kin_001_t0001_001.csv"));
        QVERIFY(QFile::exists(rig.folder() + "/kin_001_t0002_001.csv"));
        r = rig.h({{"cmd", "series_stop"}});
        QVERIFY(r["ok"].toBool());
        QVERIFY(!rig.wf->series().running);
        QCOMPARE(dataRows(rig.wf->series().file), 2);
        // a wavelength outside the range of the spectra is refused
        r = rig.h({{"cmd", "series_start"}, {"every", 60}, {"count", 3}, {"scan", true}, {"wavelengths", "300"}});
        QVERIFY(!r["ok"].toBool());
    }

    void seriesSurvivesDroppedConnection() {
        Rig rig("lambda750");
        rig.h({{"cmd", "preset_set"}, {"name", "custom"}, {"start", 600}, {"end", 450}, {"step", 5}});
        rig.h({{"cmd", "blank"}});
        QJsonObject r = rig.h({{"cmd", "series_start"}, {"every", 10}, {"count", 4}, {"wavelengths", "520"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        rig.wf->tick();
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().points, 1);
        // the cable is pulled
        QVERIFY(rig.session.handle({{"cmd", "sim"}, {"key", "unplugged"}, {"value", true}})["ok"].toBool());
        rig.advance(10);
        rig.wf->tick();
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().points, 1);
        QCOMPARE(rig.wf->series().failures, 1);
        QVERIFY(!rig.wf->series().lastError.isEmpty());
        QVERIFY(rig.wf->series().running);   // it goes on
        rig.wf->tick();   // reconnect (a fresh simulator: plugged in again)
        rig.session.waitIdle(30000);
        QVERIFY(rig.session.isConnected());
        rig.wf->tick();   // the same slot again
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().points, 2);
        QCOMPARE(rig.wf->series().failures, 0);
        rig.advance(10);
        rig.wf->tick();
        rig.session.waitIdle(30000);
        rig.advance(10);
        rig.wf->tick();
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().points, 4);
        QVERIFY(!rig.wf->series().running);
        // the log records the reconnect
        bool reconnected = false;
        for (const auto& e : rig.session.log()->tail(5000)) reconnected = reconnected || e.text.contains("reconnecting");
        QVERIFY(reconnected);
    }

    // ---------------------------------------------------------------- a blank is used only where it belongs
    void gbcSeriesSuspendedWithoutItsBlank() {
        Rig rig("gbc920");
        rig.h({{"cmd", "blank"}, {"nm", 520}});
        QVERIFY(rig.h({{"cmd", "series_start"}, {"every", 10}, {"count", 3}, {"wavelengths", "520"}})["ok"].toBool());
        const auto tick = [&rig] { rig.wf->tick(); rig.session.waitIdle(30000); };
        tick();
        QCOMPARE(rig.wf->series().points, 1);
        rig.h({{"cmd", "reconnect"}});
        rig.advance(10);
        tick();
        tick();
        QCOMPARE(rig.wf->series().points, 1);   // not measured with another zero
        QVERIFY(rig.wf->series().running);
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("blank"));
        QVERIFY2(rig.wf->prompt().text.contains("suspended"), qPrintable(rig.wf->prompt().text));
        rig.h({{"cmd", "continue"}});   // the blank
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("sample"));
        rig.h({{"cmd", "continue"}});
        tick();
        QCOMPARE(rig.wf->series().points, 2);
        QFile side(QString(rig.wf->series().file).replace("_series.csv", ".json"));   // the file names the second blank
        QVERIFY(side.open(QIODevice::ReadOnly));
        const QJsonArray later = QJsonDocument::fromJson(side.readAll()).object()["later_blanks"].toArray();
        QCOMPARE(later.size(), 1);
        QCOMPARE(later[0].toObject()["from_point"].toInt(), 2);
        // the slit changed between two points; no new blank: the series ends
        QVERIFY(rig.h({{"cmd", "set"}, {"slit", 0.5}})["ok"].toBool());
        rig.advance(10);
        tick();
        QCOMPARE(rig.wf->series().points, 2);
        QVERIFY(rig.wf->prompt().text.contains("the slit changed"));
        rig.h({{"cmd", "cancel"}});
        QVERIFY(!rig.wf->series().running && !rig.wf->hasPrompt());
    }
    void lambdaReadBlankOverAReconnect() {   // raw energies: still good on the same connection
        Rig rig("lambda750");
        rig.h({{"cmd", "blank"}, {"nm", 520}});
        rig.h({{"cmd", "reconnect"}});
        QCOMPARE(rig.wf->readBlankReason({520}), QString());
        QVERIFY(rig.h({{"cmd", "read"}, {"nm", 520}})["ok"].toBool());
        QVERIFY(rig.session.readings().last().toObject()["A"].isDouble());
        QCOMPARE(rig.session.usedBlank(), rig.wf->blank().id);
        // another blank read past the workflow is not used for its reading in silence
        const QJsonObject no = rig.h({{"cmd", "read_at"}, {"nm", 520}, {"blank_id", "x"}});
        QVERIFY(!no["ok"].toBool() && no["error"].toString().contains("not kept"));
        Blank b, n;   // another detector module: not the same blank
        b.valid = n.valid = true;
        b.instrument = n.instrument = "lambda750";
        b.module = "2d";
        n.module = "sphere";
        QCOMPARE(blankMisfit(b, n), QStringLiteral("the detector module changed"));
        rig.h({{"cmd", "set"}, {"slit", 1.5}});
        QCOMPARE(rig.wf->readBlankReason({520}), QStringLiteral("the slit changed"));
    }
    void readBlankFitsSlitAndHolder() {
        Rig rig("gbc920");
        rig.h({{"cmd", "set"}, {"slit", 2.0}, {"start", 600}, {"end", 500}});
        for (const bool scan : {false, true}) {
            rig.h(scan ? QJsonObject{{"cmd", "blank"}} : QJsonObject{{"cmd", "blank"}, {"nm", 520}});
            QVERIFY2(rig.session.state()["last_ok"].toBool(), qPrintable(rig.session.state()["last_error"].toString()));
            QCOMPARE(rig.wf->readBlankReason({520}), QString());
            rig.h({{"cmd", "set"}, {"slit", 0.2}});
            QCOMPARE(rig.wf->readBlankReason({520}), QStringLiteral("the slit changed"));
            QVERIFY(!rig.h({{"cmd", "read"}, {"nm", 520}, {"prompt", false}})["ok"].toBool());
            QVERIFY(rig.session.handle({{"cmd", "read_at"}, {"nm", 520}})["error"].toString().contains("the slit changed"));
            rig.h({{"cmd", "set"}, {"slit", 2.0}});
            QCOMPARE(rig.wf->readBlankReason({520}), QString());
            rig.h({{"cmd", "instrument"}, {"cell_holder", "standard"}});
            QCOMPARE(rig.wf->readBlankReason({520}), QStringLiteral("the cell holder changed"));
            rig.h({{"cmd", "instrument"}, {"cell_holder", "thermostatted"}});
        }
    }
    void clearedOrReplacedBlank() {
        Rig rig("gbc920");
        rig.h({{"cmd", "set"}, {"start", 600}, {"end", 500}});
        rig.h({{"cmd", "blank"}, {"name", "water"}});
        QCOMPARE(rig.wf->blankReason(), QString());
        rig.h({{"cmd", "background"}, {"clear", true}});
        QCOMPARE(rig.wf->blankReason(), QStringLiteral("no blank yet"));
        QVERIFY(!rig.h({{"cmd", "measure"}, {"prompt", false}})["ok"].toBool());
        rig.h({{"cmd", "blank"}, {"name", "water"}});
        rig.h({{"cmd", "baseline"}});   // not the one the workflow would name
        QCOMPARE(rig.wf->blankReason(), QStringLiteral("another blank was taken since"));
        rig.h({{"cmd", "blank"}, {"name", "buffer"}});
        QVERIFY(rig.h({{"cmd", "measure"}, {"name", "s"}, {"prompt", false}})["ok"].toBool());
        QFile f(rig.folder() + "/s_001.json");
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject side = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(side["blank"].toObject()["name"].toString(), QStringLiteral("buffer"));
        QCOMPARE(side["blank"].toObject()["id"].toString(), rig.session.spectrum().meta["blank_id"].toString());
    }
    void settingsStayDuringAMeasurement() {
        Rig rig("gbc920");
        rig.h({{"cmd", "set"}, {"start", 600}, {"end", 500}, {"slit", 1.0}});
        rig.h({{"cmd", "blank"}});
        QVERIFY(rig.session.handle({{"cmd", "measure"}, {"name", "s"}, {"prompt", false}})["ok"].toBool());
        QVERIFY(!rig.session.handle({{"cmd", "set"}, {"slit", 0.2}})["ok"].toBool());
        rig.session.waitIdle(60000);
        QFile f(rig.folder() + "/s_001.json");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(f.readAll()).object()["params"].toObject()["slit"].toDouble(), 1.0);
        QCOMPARE(rig.session.spectrum().meta["slit_nm"].toDouble(), 1.0);
    }
    void queueAsksForANewBlank() {   // changed while it asks for the cuvette
        Rig rig("gbc920");
        rig.h({{"cmd", "set"}, {"start", 600}, {"end", 500}});
        rig.h({{"cmd", "blank"}});
        rig.h({{"cmd", "queue_set"}, {"names", "a,b"}});
        rig.h({{"cmd", "queue_run"}});
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("queue"));
        rig.h({{"cmd", "set"}, {"slit", 0.5}});
        rig.h({{"cmd", "continue"}});
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("blank"));
        QVERIFY(!QFile::exists(rig.folder() + "/a_001.json"));
    }

    // ---------------------------------------------------------------- the queue
    void queueStateMachine() {
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        QJsonObject r = rig.h({{"cmd", "queue_set"}, {"text", "a\nb\tc"}});
        QCOMPARE(r["queue"].toObject()["items"].toArray().size(), 3);
        r = rig.h({{"cmd", "queue_run"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(rig.wf->queueRunning());
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("blank"));   // no blank yet: that first
        QVERIFY(!rig.session.handle({{"cmd", "measure"}})["ok"].toBool());
        rig.h({{"cmd", "queue_next"}});
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("queue"));
        QCOMPARE(rig.wf->prompt().sample, QStringLiteral("a"));
        QCOMPARE(rig.wf->queue()[0].status, QStringLiteral("insert"));
        QCOMPARE(rig.wf->queue()[1].status, QStringLiteral("waiting"));
        rig.h({{"cmd", "next"}});
        QCOMPARE(rig.wf->queue()[0].status, QStringLiteral("done"));
        QCOMPARE(rig.wf->queue()[0].file, QStringLiteral("a_001"));
        QCOMPARE(rig.wf->prompt().sample, QStringLiteral("b"));
        r = rig.h({{"cmd", "queue_skip"}});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(rig.wf->queue()[1].status, QStringLiteral("skipped"));
        QCOMPARE(rig.wf->prompt().sample, QStringLiteral("c"));
        // the cable is pulled before c: it fails, the program reconnects and asks again
        rig.session.handle({{"cmd", "sim"}, {"key", "unplugged"}, {"value", true}});
        rig.h({{"cmd", "continue"}});
        QVERIFY(rig.wf->queue()[2].status.startsWith("failed"));
        QVERIFY(rig.session.isConnected());
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("queue"));
        QVERIFY(rig.wf->prompt().text.contains("try again"));
        rig.h({{"cmd", "continue"}});
        QCOMPARE(rig.wf->queue()[2].status, QStringLiteral("done"));
        QVERIFY(!rig.wf->queueRunning());
        QVERIFY(!rig.wf->hasPrompt());
        QVERIFY(QFile::exists(rig.folder() + "/a_001.csv"));
        QVERIFY(QFile::exists(rig.folder() + "/c_001.csv"));
        QVERIFY(!QFile::exists(rig.folder() + "/b_001.csv"));
        // statuses are kept for unchanged names; run again does only what is left
        r = rig.h({{"cmd", "queue_set"}, {"names", QJsonArray{"a", "b", "c", "d"}}});
        QCOMPARE(rig.wf->queue()[0].status, QStringLiteral("done"));
        QCOMPARE(rig.wf->queue()[3].status, QStringLiteral("waiting"));
        rig.h({{"cmd", "queue_run"}});
        QCOMPARE(rig.wf->prompt().sample, QStringLiteral("d"));
        rig.h({{"cmd", "cancel"}});
        QVERIFY(!rig.wf->queueRunning());
        QCOMPARE(rig.wf->queue()[3].status, QStringLiteral("waiting"));
        // an hour later the blank is stale: the queue asks for it before the next sample
        rig.advance(3 * 3600);
        rig.h({{"cmd", "queue_run"}});
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("blank"));
    }

    // ---------------------------------------------------------------- the simulator and the instrument kept apart
    // A table read with the simulator stays marked SIMULATED when it is written again while not connected
    void simulatedTableStaysMarked() {
        Rig rig("lambda750");
        rig.h({{"cmd", "sample"}, {"name", "dye"}});
        rig.h({{"cmd", "blank"}, {"nm", 520}});
        for (int i = 0; i < 2; ++i) QVERIFY(rig.h({{"cmd", "sample_read"}, {"nm", 520}, {"seconds", 1}})["started"].toBool());
        QCOMPARE(rig.wf->samples().size(), 2);
        QVERIFY(rig.wf->samples()[0].simulated);
        rig.h({{"cmd", "disconnect"}});
        QVERIFY(rig.h({{"cmd", "samples_delete"}, {"index", 1}})["ok"].toBool());
        QFile f(rig.wf->samplesFile());
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains("# SIMULATED"));
        QCOMPARE(dataRows(rig.wf->samplesFile()), 1);
    }
    // Concentrations from a simulated calibration opened with File > Open: the samples' file is marked SIMULATED
    void aSimulatedCalibrationMarksTheSamples() {
        Rig rig("uv2101pc");
        const QString cal = rig.dir.filePath("sim_calibration.csv"), samples = rig.dir.filePath("real_samples.csv");
        auto put = [](const QString& path, const QString& t) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(t.toUtf8());
        };
        put(samples, "# LibreUVVis single wavelength samples\n"
                     "sample,A,SD,n,time,wavelength_nm,blank,read_s\n"
                     "s1,0.40000,0.00100,10,2026-12-01T14:00:00,520,water,1\n");
        const QString calText = "# LibreUVVis calibration 1\n%1"
                                "# wavelength_nm: 520, path_cm: 1, unit: mM, through_zero: no, by: reading\n"
                                "kind,name,conc_mM,A,used_in_fit\n"
                                "standard,a,0.5,0.25,yes\nstandard,b,1.0,0.50,yes\nstandard,c,1.5,0.751,yes\n";
        for (const bool sim : {false, true}) {
            put(cal, calText.arg(sim ? "# SIMULATED: not a measurement\n" : ""));
            QString e;
            QVERIFY2(rig.wf->openSamples(samples, &e), qPrintable(e));
            QVERIFY2(rig.wf->openCalibration(cal, &e), qPrintable(e));
            QCOMPARE(rig.wf->calibration().simulated, sim);
            QVERIFY(!rig.wf->samples()[0].simulated && std::isfinite(rig.wf->samples()[0].conc));
            const QString out = rig.dir.filePath(sim ? "out_sim.csv" : "out_real.csv");
            QVERIFY(rig.h({{"cmd", "samples_export"}, {"path", out}})["ok"].toBool());
            QFile f(out);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll().contains("# SIMULATED"), sim);
        }
    }
    // Between the points of a series, or while a queue waits, no other connection is made (also from outside); a
    // disconnect and a reconnect to the same connection still are
    void noOtherConnectionUnderASeriesOrQueue() {
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        rig.h({{"cmd", "blank"}});
        QVERIFY(rig.h({{"cmd", "series_start"}, {"every", "30 s"}, {"count", 5}, {"wavelengths", "520"}})["ok"].toBool());
        rig.wf->tick();
        rig.session.waitIdle(30000);
        QCOMPARE(rig.wf->series().points, 1);
        QVERIFY(rig.h({{"cmd", "disconnect"}})["ok"].toBool());
        QJsonObject r = rig.h({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY2(r["error"].toString().contains("time series"), qPrintable(r["error"].toString()));
        QVERIFY(!rig.h({{"cmd", "select"}, {"instrument", "lambda750"}})["ok"].toBool());
        QVERIFY(!rig.session.isConnected());
        QCOMPARE(rig.session.kind(), QStringLiteral("uv2101pc"));
        rig.advance(30);
        rig.wf->tick();   // the series connects again to the same connection, and goes on
        rig.session.waitIdle(30000);
        QVERIFY(rig.session.isConnected());
        QVERIFY(rig.h({{"cmd", "series_stop"}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "queue_set"}, {"names", QJsonArray{"a", "b"}}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "queue_run"}})["ok"].toBool());
        QVERIFY(rig.wf->queueRunning());
        QVERIFY(rig.h({{"cmd", "disconnect"}})["ok"].toBool());
        r = rig.h({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}, {"dry_run", true}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY2(r["error"].toString().contains("queue"), qPrintable(r["error"].toString()));
        rig.h({{"cmd", "cancel"}, {"all", true}});
        QVERIFY(!rig.wf->queueRunning());
        QVERIFY(rig.h({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}})["ok"].toBool());
        QVERIFY(rig.session.isConnected());
    }
    // A series that cannot start (no blank, and no prompt for one) does not wait: nothing takes it for a running one
    void aSeriesThatDidNotStartWaitsNoMore() {
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        const QJsonObject r = rig.h({{"cmd", "series_start"}, {"every", 10}, {"count", 3}, {"wavelengths", "520"}, {"prompt", false}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY(!rig.wf->series().waitingToStart && !rig.wf->series().running);
        QVERIFY(rig.h({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}})["error"].toString().contains("connected"));
    }
#ifdef Q_OS_LINUX
    // The simulator's calibration, samples table, queue statuses and blank name never reach the instrument's work, and
    // the instrument's come back after it. (The instrument: the command line's simulator behind a pty, a real port to
    // the program.)
    void simulatorWorkStaysApart() {
        QProcess sim;
        sim.start(CLI_PATH, {"simulate", "--instrument", "uv2101pc", "--time-scale", "0.01"});
        QVERIFY(sim.waitForReadyRead(5000));
        const QString port = QJsonDocument::fromJson(sim.readLine()).object()["port"].toString();
        QVERIFY2(!port.isEmpty(), "no pty");
        const QJsonObject real{{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", port}, {"yes", true}};
        Rig rig("uv2101pc");
        rig.h({{"cmd", "disconnect"}});
        QVERIFY(rig.h(real)["ok"].toBool());
        QVERIFY2(rig.session.isConnected() && !rig.session.isSimulated(), qPrintable(rig.session.state()["last_error"].toString()));
        // the instrument's work: a calibration at 520 nm, a queue
        QVERIFY(rig.h({{"cmd", "calib_set"}, {"nm", 520}, {"unit", "mM"}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "queue_set"}, {"names", QJsonArray{"a", "b"}}})["ok"].toBool());
        const QString blankName = rig.wf->settings().lastBlankName();
        rig.h({{"cmd", "disconnect"}});
        // the simulator: none of it, except the queue's names (nothing done)
        rig.h({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});
        QVERIFY(rig.session.isSimulated());
        QVERIFY(!std::isfinite(rig.wf->calibration().nm));
        QCOMPARE(rig.wf->queue().size(), 2);
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        rig.h({{"cmd", "blank"}, {"name", "test-dye"}});
        QCOMPARE(rig.wf->blank().name, QStringLiteral("test-dye"));
        QCOMPARE(rig.wf->settings().lastBlankName(), blankName);   // the simulator's blank name is not kept
        QVERIFY(rig.h({{"cmd", "calib_set"}, {"nm", 450}, {"unit", "mM"}})["ok"].toBool());
        rig.h({{"cmd", "sim"}, {"key", "sample"}, {"value", true}});
        for (double c : {0.2, 0.5, 1.0}) {
            rig.h({{"cmd", "sim"}, {"key", "concentration"}, {"value", c}});
            QVERIFY(rig.h({{"cmd", "calib_standard"}, {"conc", c}, {"prompt", false}})["ok"].toBool());
        }
        QVERIFY(rig.wf->calibration().fit.ok && rig.wf->calibration().simulated);
        QVERIFY(rig.h({{"cmd", "sample_read"}, {"nm", 450}, {"seconds", 1}})["started"].toBool());
        QCOMPARE(rig.wf->samples().size(), 1);
        QVERIFY(std::isfinite(rig.wf->samples()[0].conc));   // the simulated line gives the simulated sample its value
        QVERIFY(rig.h({{"cmd", "queue_run"}})["ok"].toBool());
        rig.h({{"cmd", "next"}});
        QCOMPARE(rig.wf->queue()[0].status, QStringLiteral("done"));
        rig.h({{"cmd", "cancel"}, {"all", true}});
        rig.h({{"cmd", "disconnect"}});
        // back on the instrument: its own calibration and queue, nothing of the simulator's
        QVERIFY(rig.h(real)["ok"].toBool());
        QVERIFY(rig.session.isConnected() && !rig.session.isSimulated());
        QCOMPARE(rig.wf->calibration().nm, 520.0);
        QVERIFY(rig.wf->calibration().standards.isEmpty() && !rig.wf->calibration().fit.ok && !rig.wf->calibration().simulated);
        QVERIFY(rig.wf->samples().isEmpty() && rig.wf->samplesFile().isEmpty());
        QCOMPARE(rig.wf->queue().size(), 2);
        QCOMPARE(rig.wf->queue()[0].status, QStringLiteral("waiting"));
        QVERIFY(!rig.wf->blank().valid);
        QCOMPARE(rig.wf->settings().lastBlankName(), blankName);
        // and the simulator once more: it starts empty again (its earlier work is gone)
        rig.h({{"cmd", "disconnect"}});
        rig.h({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});
        QVERIFY(rig.wf->calibration().standards.isEmpty() && rig.wf->samples().isEmpty());
        rig.h({{"cmd", "disconnect"}});
        sim.kill();
        sim.waitForFinished();
    }
#endif

    // ---------------------------------------------------------------- the local API and the command line
    void apiAndCli() {
        Rig rig("uv2101pc");
        rig.h({{"cmd", "preset_set"}, {"name", "vis"}});
        ApiServer api(&rig.session);
        QString e;
        const QString name = "libreuvvis-test-wf-" + QString::number(QCoreApplication::applicationPid());
        QVERIFY2(api.listen(name, &e), qPrintable(e));
        QJsonObject r = runCli({"--server", name, "blank", "--name", "water"});
        QVERIFY2(r["ok"].toBool(), qPrintable(QJsonDocument(r).toJson()));
        // measure waits for the whole procedure (scan and autosave), not just the first job
        r = runCli({"--server", name, "measure", "--name", "remote"});
        QVERIFY2(r["ok"].toBool(), qPrintable(QJsonDocument(r).toJson()));
        QCOMPARE(r["job"].toString(), QStringLiteral("measure"));
        QVERIFY(QFile::exists(rig.folder() + "/remote_001.csv"));
        r = runCli({"--server", name, "log", "today"});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(r["entries"].toArray().size(), 2);
        r = runCli({"--server", name, "operator", "set", "--name", "Agent Test"});
        QCOMPARE(r["operator"].toString(), QStringLiteral("Agent Test"));
        r = runCli({"--server", name, "queue", "set", "--text", "x,y"});
        QCOMPARE(r["queue"].toObject()["items"].toArray().size(), 2);
        r = runCli({"--server", name, "series", "status"});
        QVERIFY(r["ok"].toBool());
        QVERIFY(!r["series"].toObject()["running"].toBool());
        r = runCli({"--server", name, "help"});
        // the CLI in-process: a batch with its own settings and data folder
        QTemporaryDir d;
        QFile b(d.filePath("steps.json"));
        QVERIFY(b.open(QIODevice::WriteOnly));
        b.write(R"([{"cmd":"connect","instrument":"uv2101pc","port":"sim"},{"cmd":"preset_set","name":"vis"},
                    {"cmd":"blank"},{"cmd":"measure","name":"cli"},{"cmd":"export_day"}])");
        b.close();
        r = runCli({"batch", d.filePath("steps.json"), "--time-scale", "0.005", "--settings", d.filePath("s.ini"),
                    "--data-root", d.filePath("data")});
        QVERIFY2(r["ok"].toBool(), qPrintable(QJsonDocument(r).toJson()));
        QVERIFY(r["path"].toString().endsWith("_all_spectra.csv"));
        QVERIFY(QFile::exists(QFileInfo(r["path"].toString()).absolutePath() + "/cli_001.csv"));
    }
};

QTEST_MAIN(TestWorkflow)
#include "test_workflow.moc"
