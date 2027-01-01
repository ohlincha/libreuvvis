// The instrument check: the calculations (peak centre, dichromate expectations, noise and drift, verdicts) and a
// simulated run of each check through the session's commands (as the local API and the command line send them).
#include "core/instrumentcheck.h"
#include "core/session.h"
#include "core/workflow.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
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
    explicit Rig(const QString& kind) {
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        wf = std::make_unique<Workflow>(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        wf->setTickInterval(0);
        const QJsonObject r = session.handle({{"cmd", "connect"}, {"instrument", kind}, {"port", "sim"}});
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
        QJsonObject r = rig.h({{"cmd", "check_noise"}, {"nm", 500}, {"minutes", 3}});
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
            QCOMPARE(lines[0].toObject()["previous_nm"].isDouble(), run == 1);   // the second run names the first
        }
        Rig lambda("lambda750");
        const QJsonObject r = lambda.h({{"cmd", "check_wavelength"}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY2(r["error"].toString().contains("350 nm"), qPrintable(r["error"].toString()));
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
        rig.h({{"cmd", "check_dichromate"}, {"mass_mg", 60.0}});
        rig.h({{"cmd", "cancel"}});
        QCOMPARE(rig.wf->checkJson()["phase"].toString(), QStringLiteral("failed"));
    }
};

QTEST_MAIN(TestCheck)
#include "test_check.moc"
