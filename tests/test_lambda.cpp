// Lambda 750/900: parsers, allowlist, and the driver against the simulator.
#include "core/lambda.h"
#include "core/recording.h"
#include "core/trafficlog.h"

#include <QtTest>
#include <QThread>
#include <thread>

using namespace uvvis;
using namespace uvvis::lambda;

class TestLambda : public QObject {
    Q_OBJECT
private slots:
    void parsers() {
        ErrorLine e;
        QVERIFY(parseError("ERROR: 110, \"End of data\"", &e));
        QCOMPARE(e.code, 110);
        QCOMPARE(e.text, QStringLiteral("End of data"));
        QVERIFY(parseError("ERROR: -241, \"Hardware missing\"", &e));
        QCOMPARE(e.code, -241);
        QVERIFY(!parseError("OK: REG", &e));
        QString ph, act;
        QVERIFY(parseStatus("Slit calibration,Search for slit maximum", &ph, &act));
        QCOMPARE(ph, QStringLiteral("Slit calibration"));
        QCOMPARE(act, QStringLiteral("Search for slit maximum"));
        QVERIFY(parseStatus("Ready,Ready", &ph, &act));
        QVERIFY(!parseStatus("OK: SYST", &ph, &act));
        QVector<double> v;
        bool end = false;
        QVERIFY(parseData("0.211519,0.211590", &v, &end));
        QCOMPARE(v.size(), 2);
        QVERIFY(!end);
        QVERIFY(parseData("-0.000072", &v, &end));
        QCOMPARE(v.last(), -0.000072);
        QVERIFY(parseData("ERROR: 110, \"End of data\"", &v, &end));
        QVERIFY(end);
        QCOMPARE(v.size(), 3);
        QVERIFY(!parseData("ERROR: 111, \"Manual stop\"", &v, &end));
        QVERIFY(!parseData("OK: REG", &v, &end));
        QCOMPARE(pointCount(800, 250, 1), 551);
        QCOMPARE(pointCount(676, 636, 0.1), 401);
        QCOMPARE(pointCount(657.10, 655.79, 0.01), 132);
        QCOMPARE(pointCount(1313.6, 1311.76, 0.04), 47);
        QCOMPARE(pointCount(800, 250, 0.7), -1);
        QCOMPARE(fmt6(800), QByteArray("800.000000"));
    }

    void allowlist() {
        for (const char* ok : {"SYST:STAT?", "SYST:STOP", "REG:SCAN:STA 800.000000", "REG:SCAN:INT 1.000000",
                               "REG:SCAN:END 250.000000", "REG:SCAN:RUN", "REG:SCAN:DATA?", "REG:MONO:POS 500.000000",
                               "REG:SLIT:DEP:POS[2]  1.900000", "REG:AVER:DEP:TIME[1]  0.200000",
                               "REG:0TCAL:MOD MEASURE", "DIAG:IDLE:DATA?", "SERV:INST:SERN?",
                               "REG:MPLIER:GAIN 30", "REG:BEAM:MOD DB", "REG:SBATT:POS 100",   // vendor start-up
                               "REG:LAMP:EN", "REG:LAMP:DEP:WAV[2]  319.200000", "REG:LAMP:DEP:WAV[2]  340.000000",
                               "REG:GRAT:EN", "REG:DET:DEP:POS[2]  PMT"})   // changeover tables
            QVERIFY2(checkLine(ok, nullptr), ok);
        // seen from the vendor, but never sent by LibreUVVis: lamp on/off, raw I2C, clock
        for (const char* no : {"REG:UVLA:EN", "REG:VISLA:EN", "REG:LAMP:MOD manual", "REG:UVLA:STAT? STA",
                               "SERV:UVLA:LIFET?", "SERV:IICB:DATA 36", "SYST:TIME:HOUR 9", "REG:LAMP:DEP:WAV[2]  500.000000",
                               "REG:LAMP:DEP:WAV[2] 319.200000",
                               "REG:MPLIER:GAIN 111", "REG:BEAM:MOD SBR", "REG:MONO:IN",   // other values
                               // out of range or not the seen form
                               "REG:SCAN:STA 4000.000000", "REG:SCAN:STA 800", "REG:SCAN:STA  800.000000",
                               "REG:SLIT:DEP:POS[2] 1.900000", "REG:SLIT:DEP:POS[2]  9.000000",
                               "REG:SLIT:DEP:POS[1]  1.000000", "REG:SCAN:INT 0.001000", "SYST:STAT?\n", ""})
            QVERIFY2(!checkLine(no, nullptr), no);
    }

    void stopAfterSetupSendsSystStop() {   // Banshee, 2026-12-02: a stop between REG:SCAN:EN and RUN
        TrafficLog log;
        auto simu = std::make_unique<LambdaSimulator>();
        simu->setTimeScale(0.01);
        LambdaSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        LambdaDriver d;
        d.setTransport(&io);
        QJsonObject id;
        QString e;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        ScanParams p;
        p.startNm = 800;
        p.endNm = 790;
        p.stepNm = 1;
        Spectrum s;
        std::atomic_bool stop{true};
        QVERIFY(!d.scan(p, &s, {}, stop, &e));
        const QByteArray r = sim->received();
        QVERIFY(r.indexOf("SYST:STOP") > r.indexOf("REG:SCAN:EN"));   // disarmed, as the vendor's Stop
        QVERIFY(!r.contains("REG:SCAN:RUN"));
        std::atomic_bool go{false};
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));   // the next scan runs
        // a late OK: SYST (Banshee, 2026-12-02) is skipped, not taken as the answer
        QVERIFY(sim->setOption("say", "OK: SYST", &e));
        QThread::msleep(30);
        InstrumentStatus st;
        QVERIFY2(d.status(&st, &e), qPrintable(e));
        QVERIFY(st.ready);
        QVERIFY(sim->setOption("say", "OK: SYST", &e));
        QThread::msleep(30);
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));   // discarded at connect
    }

    void stopMidScanThenScanAgain() {   // Banshee 14:23: a Stop hung on REG:MONO:EN (a late 111 taken as its answer)
        TrafficLog log;
        auto simu = std::make_unique<LambdaSimulator>();
        simu->setTimeScale(0.01);
        LambdaSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        LambdaDriver d;
        d.setTransport(&io);
        QJsonObject id;
        QString e;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        ScanParams p;
        p.startNm = 800;
        p.endNm = 400;
        p.stepNm = 1;
        Spectrum s;
        std::atomic_bool stop{false};
        auto progress = [&stop](int done, int, const Spectrum&) { if (done >= 30) stop = true; };
        QVERIFY(!d.scan(p, &s, progress, stop, &e));
        QVERIFY2(e.contains("stopped"), qPrintable(e));
        const QByteArray r = sim->received();
        const int st = r.lastIndexOf("SYST:STOP");
        QVERIFY(st > 0);
        QVERIFY(r.indexOf("REG:MONO:EN", st) < 0);   // no park after a Stop
        std::atomic_bool go{false};
        p.endNm = 790;
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));   // and the instrument is free again
        QCOMPARE(s.size(), 11);
    }

    void driverAgainstSimulator() {
        TrafficLog log;
        auto simu = std::make_unique<LambdaSimulator>();
        simu->setTimeScale(0.01);
        LambdaSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        LambdaDriver d;
        d.setTransport(&io);
        QJsonObject id;
        QString e;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        QCOMPARE(id["id"].toString(), QStringLiteral("Lambda 900 UV/VIS/NIR"));
        QCOMPARE(id["model"].toString(), QStringLiteral("Lambda 750"));
        InstrumentStatus st;
        QVERIFY2(d.status(&st, &e), qPrintable(e));
        QVERIFY(st.ready);
        QCOMPARE(st.readingOrdinate, kRaw);

        ScanParams p;
        p.startNm = 1000;
        p.endNm = 700;
        p.stepNm = 1;
        p.slitNm = 1.9;
        p.integrationS = 0.2;
        Spectrum bg, smp;
        std::atomic_bool stop{false};
        QVERIFY2(d.scan(p, &bg, {}, stop, &e), qPrintable(e));
        QCOMPARE(bg.size(), 301);
        QCOMPARE(bg.x.last(), 700.0);
        QCOMPARE(bg.ordinate, kRaw);
        QVERIFY(sim->setOption("sample", true, &e));
        QVERIFY2(d.scan(p, &smp, {}, stop, &e), qPrintable(e));
        Spectrum a;
        QVERIFY2(absorbanceFromRatio(bg, smp, &a, &e), qPrintable(e));
        const int i970 = 30;
        QCOMPARE(a.x[i970], 970.0);
        QVERIFY2(std::abs(a.y[i970] - 0.27) < 0.01, qPrintable(QString::number(a.y[i970])));

        // the exact lines (seen forms, two spaces in the tables)
        const QByteArray sent = sim->received();
        QVERIFY(sent.contains("REG:SLIT:DEP:POS[2]  1.900000\n"));
        QVERIFY(sent.contains("REG:AVER:DEP:TIME[2]  0.200000\n"));
        QVERIFY(sent.contains("REG:SCAN:STA 1000.000000\nREG:SCAN:INT 1.000000\nREG:SCAN:END 700.000000\nREG:SCAN:EN\n"));
        QVERIFY(sent.contains("REG:MONO:POS 1000.000000\nREG:MONO:EN\n"));   // parked at the start
        for (const QByteArray& l : sent.split('\n'))
            if (!l.isEmpty()) QVERIFY2(checkLine(l, nullptr), l.constData());

        QVERIFY2(d.autoZero(&e), qPrintable(e));
        QVERIFY2(d.gotoWavelength(500, &e), qPrintable(e));
        QVERIFY2(d.status(&st, &e), qPrintable(e));
        QCOMPARE(st.wavelengthNm, 500.0);

        // refused: nothing reaches the instrument
        const QByteArray before = sim->received();
        QVERIFY(!d.set("REG:UVLA:EN", 1000, &e));
        QVERIFY(e.contains("refused"));
        ScanParams bad = p;
        bad.stepNm = 0.7;
        QVERIFY(!d.scan(bad, &smp, {}, stop, &e));
        bad = p;
        bad.slitNm = 8;
        QVERIFY(!d.scan(bad, &smp, {}, stop, &e));
        QCOMPARE(sim->received(), before);
    }

    void stopDuringScan() {
        TrafficLog log;
        auto simu = std::make_unique<LambdaSimulator>();
        simu->setTimeScale(0.02);
        LambdaSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        LambdaDriver d;
        d.setTransport(&io);
        QJsonObject id;
        QString e;
        QVERIFY(d.connectInstrument(&id, &e));
        ScanParams p;
        p.startNm = 800;
        p.endNm = 250;
        p.stepNm = 1;
        Spectrum s;
        std::atomic_bool stop{false};
        auto progress = [&](int done, int, const Spectrum&) { if (done >= 50) stop = true; };
        QVERIFY(!d.scan(p, &s, progress, stop, &e));
        QVERIFY2(e.contains("stopped"), qPrintable(e));
        QVERIFY(s.size() >= 50 && s.size() < 551);
        QVERIFY(s.meta["stopped"].toBool());
        QCOMPARE(sim->received().count("SYST:STOP\n"), 2);   // as the vendor's Stop button
    }

    void syntheticRecordings() {
        for (const char* dir : {TEST_DATA "/sim-lambda750", TEST_DATA "/sim-lambda750-tap"}) {
            QVector<RecordedChunk> chunks;
            QString e;
            QVERIFY2(readRecording(dir, &chunks, &e), qPrintable(e));
            QVector<Spectrum> scans;
            const QJsonObject o = analyzeRecording("lambda750", chunks, &scans);
            QCOMPARE(scans.size(), 1);
            QCOMPARE(scans[0].size(), 11);
            QCOMPARE(scans[0].meta["ended"].toString(), QStringLiteral("complete"));
            for (const QJsonValue& c : o["pc_commands"].toArray())
                QVERIFY2(c.toObject()["libreuvvis_may_send"].toBool(), qPrintable(c.toObject()["form"].toString()));
        }
    }
};

QTEST_GUILESS_MAIN(TestLambda)
#include "test_lambda.moc"
