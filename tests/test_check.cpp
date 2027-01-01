// The instrument check: the calculations (peak centre, dichromate expectations, noise and drift, verdicts) and a
// simulated run of each check through the session's commands (as the local API and the command line send them).
#include "core/gbc920.h"
#include "core/instrumentcheck.h"
#include "core/session.h"
#include "core/trafficlog.h"
#include "core/workflow.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <random>
#include <QtTest>

using namespace uvvis;
using namespace uvvis::check;

namespace {
struct Rig {
    QTemporaryDir dir;
    Session session;
    std::unique_ptr<Workflow> wf;
    explicit Rig(const QString& kind, const QJsonObject& simState = {}) {
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        wf = std::make_unique<Workflow>(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        wf->setTickInterval(0);
        QJsonObject c{{"cmd", "connect"}, {"instrument", kind}, {"port", "sim"}};
        if (!simState.isEmpty()) c["sim_state"] = simState;
        const QJsonObject r = session.handle(c);
        if (!r["ok"].toBool()) qWarning() << r;
        session.waitIdle(30000);
    }
    QJsonObject h(QJsonObject r) {
        const QJsonObject o = session.handle(r);
        session.waitIdle(120000);
        return o;
    }
    QString root() const { return dir.filePath("data"); }
};

QVector<double> gaussian(const QVector<double>& x, double centre, double sigma, double height, double base) {
    QVector<double> y;
    for (double v : x) y << base + height * std::exp(-0.5 * std::pow((v - centre) / sigma, 2));
    return y;
}
}  // namespace

class TestCheck : public QObject {
    Q_OBJECT
private slots:
    void verdicts() {
        QCOMPARE(grade(0.5, 1, 2), Verdict::Pass);
        QCOMPARE(grade(1.5, 1, 2), Verdict::Borderline);
        QCOMPARE(grade(2.5, 1, 2), Verdict::Fail);
        QCOMPARE(grade(NAN, 1, 2), Verdict::None);
        QCOMPARE(worst(Verdict::Pass, Verdict::Fail), Verdict::Fail);
        QCOMPARE(worst(Verdict::None, Verdict::Borderline), Verdict::Borderline);
        QCOMPARE(verdictName(Verdict::Borderline), QStringLiteral("borderline"));
    }

    void peakCentreFit() {
        QVector<double> x;
        for (double v = 490; v >= 482 - 1e-9; v -= 0.1) x << v;
        QVERIFY(std::abs(peakCentre(x, gaussian(x, 486.23, 0.15, 30000, 2000)) - 486.23) < 0.02);
        QVERIFY(std::abs(peakCentre(x, gaussian(x, 485.74, 0.3, 5000, 100)) - 485.74) < 0.02);
        QVERIFY(std::isnan(peakCentre(x, gaussian(x, 490.5, 0.2, 100, 0))));   // the top at the edge
        QVERIFY(std::isnan(peakCentre(x, QVector<double>(x.size(), 5.0))));    // no peak
    }

    void wavelengthVerdicts() {
        QCOMPARE(phEurTolerance(300), 1.0);
        QCOMPARE(phEurTolerance(486), 3.0);
        WavelengthResult r = evaluateWavelength({486.2, 655.9}, {NAN, NAN});
        QCOMPARE(r.overall, Verdict::Pass);
        QVERIFY(std::abs(r.lines[1].error + 0.2) < 1e-9);
        r = evaluateWavelength({488.0, 656.1}, {486.0, 656.1});
        QCOMPARE(r.overall, Verdict::Borderline);
        QVERIFY(std::abs(r.lines[0].shift - 2.0) < 1e-9);
        QVERIFY2(r.meaning.contains("Moved 2.0 nm"), qPrintable(r.meaning));
        QCOMPARE(evaluateWavelength({489.5, 656.1}, {}).overall, Verdict::Fail);
        QCOMPARE(evaluateWavelength({NAN, 656.1}, {}).overall, Verdict::Fail);
    }

    void dichromateExpectations() {
        QVERIFY(std::abs(dichromateGramsPer100mL(60, 1000) - 0.006) < 1e-12);
        QVERIFY(std::abs(expectedAbsorbance(124.5, 60, 1000, 1) - 0.747) < 1e-9);
        QVERIFY(std::abs(expectedAbsorbance(144.5, 60, 1000, 1) - 0.867) < 1e-9);
        QVERIFY(std::abs(expectedAbsorbance(48.6, 30, 500, 1) - 0.2916) < 1e-9);
        QVERIFY(dichromateInputError(60, 1000, 1).isEmpty());
        QVERIFY(dichromateInputError(57, 1000, 1).isEmpty());
        QVERIFY(!dichromateInputError(50, 1000, 1).isEmpty());
        QVERIFY(!dichromateInputError(60, 1000, 0).isEmpty());
        QVector<double> a;
        for (const auto& d : dichromateLines()) a << expectedAbsorbance(d.specific, 60, 1000, 1);
        DichromateResult r = evaluateDichromate(a, 60, 1000, 1);
        QCOMPARE(r.overall, Verdict::Pass);
        QVERIFY(std::abs(r.points[2].specific - 48.6) < 1e-9);
        a[1] = 146.0 * 0.006;   // 257 nm: within 142.8-146.2, near the top
        QCOMPARE(evaluateDichromate(a, 60, 1000, 1).overall, Verdict::Borderline);
        a[1] = 147.0 * 0.006;   // above the range
        r = evaluateDichromate(a, 60, 1000, 1);
        QCOMPARE(r.overall, Verdict::Fail);
        QCOMPARE(r.points[1].verdict, Verdict::Fail);
        QVERIFY2(r.meaning.contains("high at 257 nm"), qPrintable(r.meaning));
    }

    void noiseAndDrift() {
        std::mt19937 rng(7);
        std::normal_distribution<double> n(0, 0.0003);
        QVector<double> t, a;
        for (int i = 0; i <= 300; ++i) { t << 2.0 * i; a << 0.0005 * t.last() / 3600 + n(rng); }
        const NoiseLimits lim = noiseLimits("lambda750");
        QCOMPARE(lim.source, QStringLiteral("generic"));
        NoiseResult r = evaluateNoise(t, a, lim);
        QVERIFY(r.ok);
        QCOMPARE(r.nNoise, 31);
        QVERIFY2(r.rms > 0.0002 && r.rms < 0.0004, qPrintable(QString::number(r.rms)));
        QVERIFY(r.pp > 3 * r.rms);
        QVERIFY2(std::abs(r.driftPerH - 0.0005) < 0.0004, qPrintable(QString::number(r.driftPerH)));
        QCOMPARE(r.overall, Verdict::Pass);
        QVERIFY(r.maxReliableA > 1.3 && r.maxReliableA < 1.8);
        for (int i = 0; i < a.size(); ++i) a[i] += 0.01 * t[i] / 3600;   // 0.01 A per hour more
        r = evaluateNoise(t, a, lim);
        QCOMPARE(r.drift, Verdict::Fail);
        QVERIFY2(r.advice.contains("warm up for 1 h"), qPrintable(r.advice));
        r = evaluateNoise(t.mid(0, 40), a.mid(0, 40), lim);   // 78 s: no drift
        QCOMPARE(r.drift, Verdict::None);
        QVERIFY(r.meaning.contains("Drift not measured"));
        QCOMPARE(evaluateNoise({0, 1}, {0, 0}, lim).overall, Verdict::Fail);
    }

    // ---- simulated runs through the session's commands

    void simulatedNoise() {
        Rig rig("uv2101pc");
        QVERIFY(rig.session.isConnected());
        QJsonObject c = rig.h({{"cmd", "check"}})["check"].toObject();
        QCOMPARE(c["available"].toObject()["noise"].toString(), QString());
        QVERIFY(!c["available"].toObject()["wavelength"].toString().isEmpty());   // no single-beam readings
        QJsonObject r = rig.h({{"cmd", "check_noise"}, {"nm", 500}, {"minutes", 2}});   // 2 min: drift too
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        c = rig.wf->checkJson();
        QCOMPARE(c["phase"].toString(), QStringLiteral("done"));
        const QJsonObject res = c["result"].toObject();
        QVERIFY2(!res["verdict"].toString().isEmpty(), qPrintable(c["error"].toString()));
        QCOMPARE(res["simulated"].toBool(), true);
        const QJsonObject nr = res["result"].toObject();
        QVERIFY2(nr["noise_rms_A"].toDouble() > 0 && nr["noise_rms_A"].toDouble() < 0.002, qPrintable(QString::number(nr["noise_rms_A"].toDouble())));
        QVERIFY(nr["drift_A_per_h"].isDouble());
        QCOMPARE(nr["limits"].toObject()["source"].toString(), QStringLiteral("generic"));
        QFile f(res["file"].toString());
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().startsWith("# SIMULATED"));
        QCOMPARE(rig.h({{"cmd", "check_history"}})["history"].toArray().size(), 1);
        QCOMPARE(c["last"].toObject()["noise"].toObject()["check"].toString(), QStringLiteral("noise"));
        QVERIFY(!rig.h({{"cmd", "check_noise"}, {"minutes", 0.1}})["ok"].toBool());
    }

    void simulatedWavelength() {
        Rig rig("gbc920");
        QCOMPARE(rig.wf->checkJson()["available"].toObject()["wavelength"].toString(), QString());
        for (int run = 0; run < 2; ++run) {
            const QJsonObject r = rig.h({{"cmd", "check_wavelength"}});
            QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
            const QJsonObject c = rig.wf->checkJson();
            QVERIFY2(c["phase"].toString() == "done", qPrintable(c["error"].toString()));
            const QJsonObject res = c["result"].toObject()["result"].toObject();
            QCOMPARE(res["verdict"].toString(), QStringLiteral("pass"));
            const QJsonArray lines = res["lines"].toArray();
            QCOMPARE(lines.size(), 2);
            QVERIFY2(std::abs(lines[0].toObject()["found_nm"].toDouble() - 485.74) < 0.1, qPrintable(QString::number(lines[0].toObject()["found_nm"].toDouble())));
            QVERIFY(std::abs(lines[1].toObject()["found_nm"].toDouble() - 655.68) < 0.1);
            // no serial number: the second run is not compared with the first (it may be another GBC 920)
            QVERIFY(!lines[0].toObject()["previous_nm"].isDouble());
            QCOMPARE(res.contains("shift_note"), run == 1);
            if (run == 1) QVERIFY2(res["meaning"].toString().contains("instrument not identified"), qPrintable(res["meaning"].toString()));
        }
    }

    // Lambda 750: the lamp change goes to 700 nm for the line scans and back to what the instrument had (340 nm here)
    void lambdaWavelength() {
        Rig rig("lambda750");
        QVERIFY(rig.h({{"cmd", "instrument"}, {"lamp_change_nm", 340}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "scan"}, {"start", 400}, {"end", 395}, {"step", 1}})["ok"].toBool());   // sends it
        QVERIFY2(rig.session.state()["last_ok"].toBool(), qPrintable(rig.session.state()["last_error"].toString()));
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "lamp_change"}})["value"].toDouble(), 340.0);
        QCOMPARE(rig.wf->checkJson()["available"].toObject()["wavelength"].toString(), QString());
        const QJsonObject r = rig.h({{"cmd", "check_wavelength"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QJsonObject c = rig.wf->checkJson();
        QVERIFY2(c["phase"].toString() == "done", qPrintable(c["error"].toString() + " " + c["lamp"].toString()));
        const QJsonObject res = c["result"].toObject()["result"].toObject();
        QCOMPARE(res["verdict"].toString(), QStringLiteral("pass"));
        const QJsonArray lines = res["lines"].toArray();
        QVERIFY2(std::abs(lines[0].toObject()["found_nm"].toDouble() - 486.08) < 0.1, qPrintable(QString::number(lines[0].toObject()["found_nm"].toDouble())));
        QVERIFY2(std::abs(lines[1].toObject()["found_nm"].toDouble() - 656.22) < 0.1, qPrintable(QString::number(lines[1].toObject()["found_nm"].toDouble())));
        QVERIFY2(res["lamp"].toString().contains("up to 700 nm") && res["lamp"].toString().contains("back at 340.0 nm"),
                 qPrintable(res["lamp"].toString()));
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "lamp_change"}})["value"].toDouble(), 340.0);
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "beam"}})["value"].toString(), QStringLiteral("DB"));
        // the UV lamp off: not available, and said why
        QVERIFY(rig.h({{"cmd", "lamp"}, {"name", "d2_lamp"}, {"on", false}})["ok"].toBool());
        QVERIFY2(rig.wf->checkJson()["available"].toObject()["wavelength"].toString().contains("UV lamp"),
                 qPrintable(rig.wf->checkJson()["available"].toObject()["wavelength"].toString()));
    }

    // Lambda 750: Stop during the line scan, a failure, and a dropped connection: the lamp change goes back (or, with
    // the connection gone, is said not to be, and the next connect sends the normal table)
    void lambdaWavelengthRestored() {
        Rig rig("lambda750");
        const QByteArray at700 = "REG:LAMP:DEP:WAV[2]  700.000000", back = "REG:LAMP:DEP:WAV[2]  319.200000";
        const auto lastOut = [&rig](const QByteArray& what) {
            int i = 0, last = -1;
            for (const auto& e : rig.session.log()->tail(100000)) {
                if (e.kind == "out" && e.bytes.contains(what)) last = i;
                ++i;
            }
            return last;
        };
        // Stop
        QVERIFY(rig.session.handle({{"cmd", "check_wavelength"}})["ok"].toBool());
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 60000 && !(lastOut(at700) >= 0 && lastOut("REG:SCAN:RUN") > lastOut(at700))) QTest::qWait(5);
        QVERIFY(lastOut("REG:SCAN:RUN") > lastOut(at700));
        rig.session.handle({{"cmd", "stop"}});
        QVERIFY(rig.session.waitIdle(120000));
        QJsonObject c = rig.wf->checkJson();
        QCOMPARE(c["phase"].toString(), QStringLiteral("failed"));
        QVERIFY2(c["lamp"].toString().contains("back at 319.2 nm"), qPrintable(c["lamp"].toString()));
        QVERIFY(lastOut(back) > lastOut(at700));
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "lamp_change"}})["value"].toDouble(), 319.2);
        // a failure: the instrument refuses the scan
        QVERIFY(rig.h({{"cmd", "sim"}, {"key", "error_on"}, {"value", "REG:SCAN:RUN"}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "check_wavelength"}})["ok"].toBool());
        c = rig.wf->checkJson();
        QCOMPARE(c["phase"].toString(), QStringLiteral("failed"));
        QVERIFY2(c["lamp"].toString().contains("back at 319.2 nm"), qPrintable(c["error"].toString() + " / " + c["lamp"].toString()));
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "lamp_change"}})["value"].toDouble(), 319.2);
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "beam"}})["value"].toString(), QStringLiteral("DB"));
        // the lamp table's EN fails when it goes back: a reading at one wavelength puts it back first, or refuses
        QVERIFY(rig.h({{"cmd", "sim"}, {"key", "error_on"}, {"value", QJsonObject{{"line", "REG:LAMP:EN"}, {"nth", 2}}}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "check_wavelength"}})["ok"].toBool());
        QCOMPARE(rig.wf->checkJson()["phase"].toString(), QStringLiteral("failed"));
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "lamp_change"}})["value"].toDouble(), 700.0);
        QVERIFY(rig.h({{"cmd", "sim"}, {"key", "error_on"}, {"value", "REG:LAMP:EN"}})["ok"].toBool());
        rig.h({{"cmd", "read_at"}, {"nm", 500}});
        QVERIFY(!rig.session.state()["last_ok"].toBool());
        QVERIFY2(rig.session.state()["last_error"].toString().contains("not put back"),
                 qPrintable(rig.session.state()["last_error"].toString()));
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "lamp_change"}})["value"].toDouble(), 700.0);
        rig.h({{"cmd", "read_at"}, {"nm", 500}});
        QVERIFY2(rig.session.state()["last_ok"].toBool(), qPrintable(rig.session.state()["last_error"].toString()));
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "lamp_change"}})["value"].toDouble(), 319.2);
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "beam"}})["value"].toString(), QStringLiteral("DB"));
        // the connection drops after the lamp change went out
        QVERIFY(rig.h({{"cmd", "sim"}, {"key", "gone_on"}, {"value", "REG:BEAM:MOD SBS"}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "check_wavelength"}})["ok"].toBool());
        c = rig.wf->checkJson();
        QCOMPARE(c["phase"].toString(), QStringLiteral("failed"));
        QVERIFY(!rig.session.isConnected());
        QVERIFY2(c["lamp"].toString().contains("could not be put back") && c["lamp"].toString().contains("connect again"),
                 qPrintable(c["lamp"].toString()));
        const int dropped = lastOut(at700);
        QVERIFY(dropped > lastOut(back));
        // the instrument still has the change at 700 nm (a fresh simulator would start at 319.2 nm anyway)
        QVERIFY(rig.h({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"},
                       {"sim_state", QJsonObject{{"lamp_change", 700.0}}}})["ok"].toBool());
        QVERIFY(rig.session.isConnected());
        QVERIFY(!rig.session.state().contains("line_scan_note"));   // the old note no longer holds
        QVERIFY(lastOut(back) > dropped);   // the normal lamp table at connect, whole and in order, with its EN
        QList<QByteArray> out;
        int i = 0;
        for (const auto& e : rig.session.log()->tail(100000))
            if (i++ > dropped && e.kind == "out") out << e.bytes.trimmed();
        const QList<QByteArray> table = {"REG:LAMP:MOD auto", "REG:LAMP:DEP:NUM 3", "REG:LAMP:DEP:WAV[1]  3350.000000",
                                         "REG:LAMP:DEP:POS[1]  vis", back, "REG:LAMP:DEP:POS[2]  uv",
                                         "REG:LAMP:DEP:WAV[3]  150.000000", "REG:LAMP:DEP:POS[3]  vis", "REG:LAMP:EN"};
        const int at = int(out.lastIndexOf(table.first()));   // (the restore tried once before, unanswered)
        QVERIFY(at >= 0 && at + table.size() <= out.size());
        QCOMPARE(out.mid(at, table.size()), table);
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "lamp_change"}})["value"].toDouble(), 319.2);
    }

    // Lambda 750: the UV lamp reported off at connect: the wavelength check is not available and sends nothing
    void lambdaWavelengthD2OffAtConnect() {
        Rig rig("lambda750", QJsonObject{{"d2_lamp", "off"}});
        QVERIFY(rig.session.isConnected());
        QCOMPARE(rig.session.state()["identity"].toObject()["d2_lamp"].toString(), QStringLiteral("off"));
        QVERIFY2(rig.wf->checkJson()["available"].toObject()["wavelength"].toString().contains("UV lamp"),
                 qPrintable(rig.wf->checkJson()["available"].toObject()["wavelength"].toString()));
        rig.h({{"cmd", "check_wavelength"}});
        for (const auto& e : rig.session.log()->tail(100000))
            QVERIFY(!(e.kind == "out" && e.bytes.contains("REG:LAMP:DEP:WAV[2]  700.000000")));
        QCOMPARE(rig.h({{"cmd", "sim"}, {"key", "lamp_change"}})["value"].toDouble(), 319.2);
        // switched on here: available again
        QVERIFY(rig.h({{"cmd", "lamp"}, {"name", "d2_lamp"}, {"on", true}})["ok"].toBool());
        QCOMPARE(rig.wf->checkJson()["available"].toObject()["wavelength"].toString(), QString());
    }

    void simulatedDichromate() {
        for (const QString kind : {"lambda750", "uv3100pc"}) {
            Rig rig(kind);
            QVERIFY(!rig.h({{"cmd", "check_dichromate"}, {"mass_mg", 40}})["ok"].toBool());   // not Ph. Eur.
            QJsonObject r = rig.h({{"cmd", "check_dichromate"}, {"mass_mg", 60.0}, {"volume_ml", 1000}});
            QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
            QCOMPARE(rig.wf->checkJson()["phase"].toString(), QStringLiteral("waiting"));
            QCOMPARE(rig.wf->prompt().kind, QStringLiteral("check"));
            r = rig.h({{"cmd", "continue"}});
            QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
            const QJsonObject c = rig.wf->checkJson();
            QVERIFY2(c["phase"].toString() == "done", qPrintable(kind + ": " + c["error"].toString()));
            const QJsonObject res = c["result"].toObject()["result"].toObject();
            QVERIFY2(res["verdict"].toString() == "pass", qPrintable(kind + ": " + res["meaning"].toString()));
            const QJsonArray pts = res["points"].toArray();
            QCOMPARE(pts.size(), 4);
            QVERIFY2(std::abs(pts[0].toObject()["A"].toDouble() - 0.749) < 0.01, qPrintable(QString::number(pts[0].toObject()["A"].toDouble())));
            QCOMPARE(rig.session.handle({{"cmd", "sim"}, {"key", "dichromate"}})["value"].toDouble(), 0.0);   // back to the usual sample
        }
        Rig rig("gbc920");   // cancelled while the solution is awaited
        QJsonObject r = rig.h({{"cmd", "check_dichromate"}, {"mass_mg", 60.0}});
        QVERIFY2(r["ok"].toBool() && r["started"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(rig.wf->checkJson()["phase"].toString(), QStringLiteral("waiting"));
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("check"));
        QCOMPARE(rig.wf->prompt().text, QStringLiteral("Put the dichromate solution in the beam."));
        r = rig.h({{"cmd", "cancel"}});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(r["cancelled"].toBool(), true);
        const QJsonObject c = rig.wf->checkJson();
        QCOMPARE(c["phase"].toString(), QStringLiteral("failed"));
        QCOMPARE(c["error"].toString(), QStringLiteral("cancelled"));
        QVERIFY(c["result"].toObject().isEmpty());
        QCOMPARE(rig.h({{"cmd", "check_history"}})["history"].toArray().size(), 0);
    }

    // exact Ph. Eur. limits are inside (borderline), three quarters of the way is still a pass
    void dichromateBoundaries() {
        const double c = dichromateGramsPer100mL(60, 1000);
        const auto at = [&](int i, double specific) {
            QVector<double> a;
            for (const auto& d : dichromateLines()) a << d.specific * c;
            a[i] = specific * c;
            return evaluateDichromate(a, 60, 1000, 1).points[i].verdict;
        };
        for (int i = 0; i < dichromateLines().size(); ++i) {
            const auto& d = dichromateLines()[i];
            QCOMPARE(at(i, d.lo), Verdict::Borderline);
            QCOMPARE(at(i, d.hi), Verdict::Borderline);
            QCOMPARE(at(i, d.specific - 0.75 * (d.specific - d.lo)), Verdict::Pass);
            QCOMPARE(at(i, d.specific + 0.75 * (d.hi - d.specific)), Verdict::Pass);
            QCOMPARE(at(i, d.lo - 0.01), Verdict::Fail);
            QCOMPARE(at(i, d.hi + 0.01), Verdict::Fail);
        }
        QVector<double> a;   // as measured: 0.2820 and 0.3018 A at 313 nm (47.0 and 50.3 with rounding errors)
        for (const auto& d : dichromateLines()) a << d.specific * c;
        a[2] = 0.2820;
        QCOMPARE(evaluateDichromate(a, 60, 1000, 1).points[2].verdict, Verdict::Borderline);
        a[2] = 0.3018;
        QCOMPARE(evaluateDichromate(a, 60, 1000, 1).points[2].verdict, Verdict::Borderline);
        QCOMPARE(grade(1.0000000000000002, 1, 2), Verdict::Pass);
    }

    // a missing reading is named; the worst point is the one furthest into its own Ph. Eur. range
    void dichromateMissingAndWorst() {
        const double c = dichromateGramsPer100mL(60, 1000);
        QVector<double> a;
        for (const auto& d : dichromateLines()) a << d.specific * c;
        QVector<double> none(4, NAN);
        DichromateResult r = evaluateDichromate(none, 60, 1000, 1);
        QCOMPARE(r.overall, Verdict::Fail);
        QVERIFY2(r.meaning == "No reading at 235, 257, 313, 350 nm.", qPrintable(r.meaning));
        QVERIFY2(!r.meaning.contains("nan") && !r.meaning.contains("0.0 %"), qPrintable(r.meaning));
        QVERIFY2(r.advice.contains("light reaches the detector"), qPrintable(r.advice));
        QVector<double> one = a;
        one[0] = NAN;   // 235 nm missing, the others fine
        r = evaluateDichromate(one, 60, 1000, 1);
        QCOMPARE(r.overall, Verdict::Fail);
        QCOMPARE(r.points[0].verdict, Verdict::Fail);
        QVERIFY2(r.meaning == "No reading at 235 nm.", qPrintable(r.meaning));
        QVERIFY(toJson(r)["points"].toArray()[0].toObject()["A"].isNull());
        // 313 nm +1.5 % (inside its +-3.4 %: pass), 257 nm +1.3 % (outside its +1.2 %: fail): 257 nm is named
        QVector<double> b = a;
        b[2] = 48.6 * 1.015 * c;
        b[1] = 144.5 * 1.013 * c;
        r = evaluateDichromate(b, 60, 1000, 1);
        QCOMPARE(r.overall, Verdict::Fail);
        QCOMPARE(r.points[2].verdict, Verdict::Pass);
        QVERIFY2(r.meaning.contains("1.3 % high at 257 nm"), qPrintable(r.meaning));
        // both borderline: the one nearer its limit, not the larger percentage
        b = a;
        b[2] = (48.6 + 0.8 * (50.3 - 48.6)) * c;   // +2.8 %, 80 % of its range
        b[1] = (144.5 + 0.95 * (146.2 - 144.5)) * c;   // +1.1 %, 95 % of its range
        r = evaluateDichromate(b, 60, 1000, 1);
        QCOMPARE(r.overall, Verdict::Borderline);
        QVERIFY2(r.meaning.contains("at 257 nm"), qPrintable(r.meaning));
    }

    // the last check of an instrument: exactly its serial ("" only with "")
    void lastResultExactSerial() {
        QTemporaryDir dir;
        const auto add = [&](const QString& serial, const QString& verdict) {
            QVERIFY(appendHistory(dir.path(), {{"check", "wavelength"}, {"instrument", "uv3100pc"}, {"serial", serial},
                                               {"simulated", false}, {"verdict", verdict}}, nullptr));
        };
        add("123", "pass");
        add("", "fail");
        QCOMPARE(lastResult(dir.path(), "wavelength", "uv3100pc", "123", false)["verdict"].toString(), QStringLiteral("pass"));
        QCOMPARE(lastResult(dir.path(), "wavelength", "uv3100pc", "", false)["verdict"].toString(), QStringLiteral("fail"));
        QVERIFY(lastResult(dir.path(), "wavelength", "uv3100pc", "456", false).isEmpty());
    }

    // single beam energy: the dichromate check reads in A all the same (also when set so while it waited)
    void dichromateFromEnergyMode() {
        Rig rig("lambda750");
        QVERIFY(rig.h({{"cmd", "set"}, {"ordinate", "E1"}})["ok"].toBool());
        QJsonObject r = rig.h({{"cmd", "check_dichromate"}, {"mass_mg", 60.0}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY2(rig.wf->checkJson()["phase"].toString() == "waiting", qPrintable(rig.wf->checkJson()["error"].toString()));
        QVERIFY(rig.h({{"cmd", "set"}, {"ordinate", "E1"}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "continue"}})["ok"].toBool());
        const QJsonObject c = rig.wf->checkJson();
        QVERIFY2(c["phase"].toString() == "done", qPrintable(c["error"].toString()));
        const QJsonObject res = c["result"].toObject()["result"].toObject();
        QVERIFY2(res["verdict"].toString() == "pass", qPrintable(res["meaning"].toString()));
        QVERIFY(rig.h({{"cmd", "set"}, {"ordinate", "E1"}})["ok"].toBool());   // the noise check too
        r = rig.h({{"cmd", "check_noise"}, {"minutes", 1}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QJsonObject n = rig.wf->checkJson();
        QVERIFY2(n["phase"].toString() == "done", qPrintable(n["error"].toString()));
        QVERIFY(n["result"].toObject()["result"].toObject()["noise_rms_A"].isDouble());
    }

    // availability from the connected instrument's capabilities; not connected: the kind's
    void liveCapabilities() {
        Rig rig("gbc920");
        QVERIFY(rig.session.isConnected());
        const Capabilities live = rig.session.capabilities();
        QVERIFY(live.gotoWavelength);
        QCOMPARE(rig.wf->checkJson()["available"].toObject()["dichromate"].toString(),
                 live.minNm > 235 ? QStringLiteral("Not available: the instrument does not reach 235 nm.") : QString());
        QVERIFY(rig.h({{"cmd", "disconnect"}})["ok"].toBool());
        QVERIFY(!rig.session.isConnected());
        QCOMPARE(rig.session.capabilities().maxNm, makeDriver("gbc920")->capabilities().maxNm);
        QCOMPARE(rig.wf->checkJson()["available"].toObject()["noise"].toString(), QStringLiteral("Connect first."));
    }

    void noiseRms() {   // the RMS of the detrended readings: sqrt(SSE / k)
        const NoiseResult r = evaluateNoise({0, 1, 2, 3, 4}, {0.001, -0.001, 0, -0.001, 0.001}, noiseLimits("x"));
        QVERIFY2(std::abs(r.rms - std::sqrt(4e-6 / 5)) < 1e-12, qPrintable(QString::number(r.rms, 'g', 10)));
    }

    void simulatedDichromatePath() {   // a 0.5 cm cuvette: half the absorbance, still a pass
        Rig rig("lambda750");
        QVERIFY(rig.h({{"cmd", "check_dichromate"}, {"mass_mg", 60.0}, {"path_cm", 0.5}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "continue"}})["ok"].toBool());
        const QJsonObject res = rig.wf->checkJson()["result"].toObject()["result"].toObject();
        QVERIFY2(res["verdict"].toString() == "pass", qPrintable(res["meaning"].toString()));
        const double a = res["points"].toArray()[0].toObject()["A"].toDouble();
        QVERIFY2(std::abs(a - 0.3745) < 0.006, qPrintable(QString::number(a)));
    }

    // the solution is read against the acid's blank of this connection, or not at all
    void dichromateSameBlankAndConnection() {
        Rig rig("lambda750");
        QJsonObject r;
        QVERIFY(rig.h({{"cmd", "check_dichromate"}, {"mass_mg", 60.0}})["ok"].toBool());
        QVERIFY(rig.h({{"cmd", "read_at"}, {"nm", QJsonArray{235, 257, 313, 350}}, {"blank", true}})["ok"].toBool());   // someone else's blank
        rig.h({{"cmd", "continue"}});
        QJsonObject c = rig.wf->checkJson();
        QCOMPARE(c["phase"].toString(), QStringLiteral("failed"));
        QVERIFY2(c["error"].toString().contains("not kept"), qPrintable(c["error"].toString()));
        QCOMPARE(rig.h({{"cmd", "check_history"}})["history"].toArray().size(), 0);

        QVERIFY(rig.h({{"cmd", "check_dichromate"}, {"mass_mg", 60.0}})["ok"].toBool());
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("check"));
        QVERIFY(rig.h({{"cmd", "disconnect"}})["ok"].toBool());
        r = rig.h({{"cmd", "connect"}, {"instrument", "uv3100pc"}, {"port", "sim"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(!rig.wf->hasPrompt());
        QCOMPARE(rig.wf->checkJson()["phase"].toString(), QString());
        QVERIFY(!rig.h({{"cmd", "continue"}})["ok"].toBool());
    }

    // a check interrupts nothing: not a question, a series or a queue; a wrong request leaves them alone too
    void checkRefusedWhileBusy() {
        Rig rig("lambda750");
        QVERIFY(rig.h({{"cmd", "check_dichromate"}, {"mass_mg", 60.0}})["ok"].toBool());
        QJsonObject r = rig.h({{"cmd", "check_noise"}, {"minutes", 1}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY2(r["error"].toString().contains("waiting for the operator"), qPrintable(r["error"].toString()));
        QVERIFY(!rig.h({{"cmd", "check_noise"}, {"minutes", 0.1}})["ok"].toBool());
        QCOMPARE(rig.wf->prompt().kind, QStringLiteral("check"));
        QCOMPARE(rig.wf->checkJson()["phase"].toString(), QStringLiteral("waiting"));
        rig.h({{"cmd", "cancel"}});
        QVERIFY(rig.h({{"cmd", "queue_set"}, {"names", QJsonArray{"a", "b"}}})["ok"].toBool());
        r = rig.h({{"cmd", "queue_run"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(rig.wf->queueRunning());
        const auto before = rig.wf->prompt().kind;
        r = rig.h({{"cmd", "check_noise"}, {"minutes", 1}});
        QVERIFY(!r["ok"].toBool());
        QCOMPARE(rig.wf->prompt().kind, before);
        QVERIFY(rig.wf->queueRunning());
    }

    // Stop ends the noise check wherever it comes: no verdict, nothing saved
    // a timed read ends on time when readings turn invalid after a valid one; with none at all it gives up
    void timedReadInvalidReadings() {
        Rig rig("lambda750");
        QVERIFY(rig.session.isConnected());
        QVERIFY(rig.h({{"cmd", "sim"}, {"key", "overload_after"}, {"value", 3}})["ok"].toBool());
        QElapsedTimer t;
        t.start();
        QJsonObject r = rig.h({{"cmd", "read_at"}, {"nm", 500}, {"for_s", 30}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(t.elapsed() < 60000);
        QVERIFY2(rig.session.state()["last_ok"].toBool(), qPrintable(rig.session.state()["last_error"].toString()));
        const QJsonArray rows = rig.session.state()["readings"].toArray();
        QVERIFY(rows.size() > 3);
        QVERIFY(rows.last().toObject()["value"].isNull());
        QVERIFY(rows.last().toObject()["t"].toDouble() >= 30);
        QVERIFY(rig.h({{"cmd", "sim"}, {"key", "overload_after"}, {"value", 0}})["ok"].toBool());
        r = rig.h({{"cmd", "read_at"}, {"nm", 500}, {"for_s", 20}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(!rig.session.state()["last_ok"].toBool());
        QVERIFY2(rig.session.state()["last_error"].toString().contains("no valid reading"),
                 qPrintable(rig.session.state()["last_error"].toString()));
    }

    void noiseStop() {
        Rig rig("uv2101pc");
        QJsonObject r = rig.session.handle({{"cmd", "check_noise"}, {"minutes", 2}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        rig.session.handle({{"cmd", "stop"}});   // during the blank
        rig.session.waitIdle(60000);
        QJsonObject c = rig.wf->checkJson();
        QCOMPARE(c["phase"].toString(), QStringLiteral("failed"));
        QCOMPARE(c["error"].toString(), QStringLiteral("stopped"));
        // during the timed readings, near their end
        r = rig.session.handle({{"cmd", "check_noise"}, {"minutes", 2}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QElapsedTimer t;
        t.start();
        static const QRegularExpression progress(QStringLiteral("(\\d+) of 120 s"));
        while (t.elapsed() < 30000) {
            const auto m = progress.match(rig.session.state()["job_step"].toString());
            if (m.hasMatch() && m.captured(1).toInt() >= 100) break;
            QTest::qWait(2);
        }
        QVERIFY(rig.session.isActive());
        rig.session.handle({{"cmd", "stop"}});
        rig.session.waitIdle(60000);
        c = rig.wf->checkJson();
        QCOMPARE(c["phase"].toString(), QStringLiteral("failed"));
        QCOMPARE(c["error"].toString(), QStringLiteral("stopped"));
        QCOMPARE(rig.h({{"cmd", "check_history"}})["history"].toArray().size(), 0);
    }

    // a result belongs to its instrument: not shown after another connection
    void resultFollowsConnection() {
        Rig rig("uv2101pc");
        QJsonObject r = rig.h({{"cmd", "check_noise"}, {"minutes", 1}});
        QVERIFY(r["ok"].toBool());
        QVERIFY(!rig.wf->checkJson()["result"].toObject().isEmpty());
        QVERIFY(rig.h({{"cmd", "disconnect"}})["ok"].toBool());
        r = rig.h({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(rig.wf->checkJson()["result"].toObject().isEmpty());
        QCOMPARE(rig.wf->checkJson()["phase"].toString(), QString());
    }

    // file names of their own, also when an older JSON file is there; a failed write is reported
    void checkFiles() {
        Rig rig("uv2101pc");
        const QDateTime fixed(QDate(2026, 12, 31), QTime(10, 0, 0));
        rig.wf->setClock([fixed] { return fixed; });
        const QString dir = historyDir(rig.root());
        QVERIFY(QDir().mkpath(dir));
        const QString taken = QDir(dir).filePath("2026-12-31_100000_uv2101pc_noise.json");
        QFile old(taken);
        QVERIFY(old.open(QIODevice::WriteOnly));
        old.write("older");
        old.close();
        QVERIFY(rig.h({{"cmd", "check_noise"}, {"minutes", 1}})["ok"].toBool());
        QJsonObject c = rig.wf->checkJson();
        QCOMPARE(c["error"].toString(), QString());
        QVERIFY2(c["result"].toObject()["file"].toString().endsWith("_noise_2.csv"), qPrintable(c["result"].toObject()["file"].toString()));
        QVERIFY(QFile::exists(QDir(dir).filePath("2026-12-31_100000_uv2101pc_noise_2.json")));
        QVERIFY(old.open(QIODevice::ReadOnly));
        QCOMPARE(old.readAll(), QByteArray("older"));
        old.close();
        // the history can't be written: said so
        QVERIFY(QFile::remove(QDir(dir).filePath("history.jsonl")));
        QVERIFY(QDir().mkpath(QDir(dir).filePath("history.jsonl")));
        QVERIFY(rig.h({{"cmd", "check_noise"}, {"minutes", 1}})["ok"].toBool());
        c = rig.wf->checkJson();
        QVERIFY2(c["error"].toString().contains("history.jsonl"), qPrintable(c["error"].toString()));
        QCOMPARE(c["result"].toObject()["saved"].toBool(true), false);
    }

    // GBC 920 with a cell changer: the noise check reads the blank cell throughout
    void gbcNoiseInBlankCell() {
        Rig rig("gbc920");
        QVERIFY(rig.session.state()["identity"].toObject()["cell_changer"].toBool());
        QVERIFY(rig.session.handle({{"cmd", "set"}, {"blank_cell", 1}, {"sample_cell", 2}})["ok"].toBool());
        const QString holder = rig.session.state()["instrument_settings"].toObject()["cell_holder"].toString();
        const QByteArray toSample = gbc920::changerMove(gbc920::cellPosition(holder.isEmpty() ? "standard" : holder, 2));
        QJsonObject r = rig.h({{"cmd", "check_noise"}, {"minutes", 1}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY2(rig.wf->checkJson()["phase"].toString() == "done", qPrintable(rig.wf->checkJson()["error"].toString()));
        for (const auto& e : rig.session.log()->tail(100000))
            QVERIFY2(!(e.kind == "out" && e.bytes.contains(toSample)), "moved to the sample cell");
    }

    // GBC 920: Stop while the source mirror goes in: it goes back all the same
    void gbcStopWhileMirrorMoves() {
        Rig rig("gbc920");
        rig.session.handle({{"cmd", "sim"}, {"key", "time_scale"}, {"value", 1.0}});
        const QByteArray in = gbc920::frame(0x04, QByteArray(1, 1)), out = gbc920::frame(0x04, QByteArray(1, 0));
        QVERIFY(rig.session.handle({{"cmd", "line_scan"}, {"from", 490}, {"to", 482}, {"step", 0.1}})["ok"].toBool());
        QElapsedTimer t;
        t.start();
        bool sent = false;
        while (!sent && t.elapsed() < 30000) {
            for (const auto& e : rig.session.log()->tail(200)) sent = sent || (e.kind == "out" && e.bytes.contains(in));
            if (!sent) QTest::qWait(2);
        }
        QVERIFY(sent);
        rig.session.handle({{"cmd", "stop"}});
        QVERIFY(rig.session.waitIdle(120000));
        int lastIn = -1, lastOut = -1, i = 0;
        for (const auto& e : rig.session.log()->tail(100000)) {
            if (e.kind == "out" && e.bytes.contains(in)) lastIn = i;
            if (e.kind == "out" && e.bytes.contains(out)) lastOut = i;
            ++i;
        }
        QVERIFY2(lastOut > lastIn, "the mirror was left in");
    }
};

QTEST_MAIN(TestCheck)
#include "test_check.moc"
