// Lambda 750/900: parsers, allowlist, and the driver against the simulator.
#include <QElapsedTimer>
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
                               "REG:GRAT:EN", "REG:DET:DEP:POS[2]  PMT",   // changeover tables
                               // the UV lamp off and on (approved 2026-12-04), the lamp table with the UV lamp off
                               "REG:UVLA:STAT off", "REG:UVLA:STAT on", "REG:UVLA:EN", "REG:LAMP:DEP:WAV[2]  150.000000",
                               "REG:LAMP:DEP:WAV[2]  700.000000"})   // the wavelength check (2027-01-01)
            QVERIFY2(checkLine(ok, nullptr), ok);
        // seen from the vendor, but never sent by LibreUVVis: the tungsten lamp, other lamp forms, raw I2C, clock
        for (const char* no : {"REG:VISLA:EN", "REG:VISLA:STAT off", "REG:VISLA:STAT on", "REG:UVLA:STAT  off",
                               "REG:UVLA:STAT OFF", "REG:UVLA:STAT off\n", "REG:LAMP:DEP:WAV[2]  200.000000",
                               "REG:LAMP:DEP:WAV[2]  150.0", "REG:LAMP:MOD manual", "REG:UVLA:STAT? 1",
                               "SERV:UVLA:LIFET? 1", "SERV:IICB:DATA 36", "SYST:TIME:HOUR 9", "REG:LAMP:DEP:WAV[2]  500.000000",
                               "REG:LAMP:DEP:WAV[2] 319.200000",
                               "REG:MPLIER:GAIN 111", "REG:BEAM:MOD SB", "REG:MONO:IN",   // other values
                               // out of range or not the seen form
                               "REG:SCAN:STA 4000.000000", "REG:SCAN:STA 800", "REG:SCAN:STA  800.000000",
                               "REG:SLIT:DEP:POS[2] 1.900000", "REG:SLIT:DEP:POS[2]  9.000000",
                               "REG:SLIT:DEP:POS[1]  25.000000", "REG:SCAN:INT 0.001000", "SYST:STAT?\n", ""})
            QVERIFY2(!checkLine(no, nullptr), no);
    }

    void allowlistSettings() {   // every instrument setting, at its defaults and at other values, sends allowed lines
        const QJsonObject other{{"sample_beam", "rear"}, {"sample_attenuator", "1"}, {"reference_attenuator", "10"},
                                {"beam_mask_pct", 50}, {"nir_slit", "fixed"}, {"nir_slit_nm", 5.0},
                                {"nir_response_s", 0.48}, {"pmt_gain", 50}, {"nir_gain", 3}, {"grating_change_nm", 850.0},
                                {"detector_change_nm", 840.0}, {"lamp_change_nm", 340.0}, {"filters", "table"}};
        for (const QString& ord : {"", "%T", "%R", "E1", "E2"})
            for (const QJsonObject& c : {QJsonObject{}, other}) {
                ScanParams p;
                p.ordinate = ord;
                p.slitNm = 0.5;
                p.integrationS = 1.0;
                for (const QString& sub : subsystems())
                    for (const QString& l : subsystemLines(sub, p, c)) QVERIFY2(checkLine(l.toLatin1(), nullptr), qPrintable(l));
            }
        // the forms seen from the vendor program, one per setting (2026-12-04)
        ScanParams e1;
        e1.ordinate = "E1";
        QCOMPARE(subsystemLines("BEAM", e1, {}), (QStringList{"REG:BEAM:MOD SBS", "REG:BEAM:EN"}));
        e1.ordinate = "E2";
        QCOMPARE(subsystemLines("BEAM", e1, {}), (QStringList{"REG:BEAM:MOD SBR", "REG:BEAM:EN"}));
        QCOMPARE(subsystemLines("MPLIER", e1, other), (QStringList{"REG:MPLIER:GAIN 50", "REG:MPLIER:EN"}));
        QCOMPARE(subsystemLines("MPLIER", {}, other), (QStringList{"REG:MPLIER:GAIN 30", "REG:MPLIER:EN"}));   // A: 30
        QCOMPARE(subsystemLines("PBS", {}, other), (QStringList{"REG:PBS:MOD fix", "REG:PBS:GAIN 3", "REG:PBS:EN"}));
        QCOMPARE(subsystemLines("CBM", {}, other), (QStringList{"REG:CBM:MOD fix", "REG:CBM:POS 50", "REG:CBM:EN"}));
        QCOMPARE(subsystemLines("RBATT", {}, other), (QStringList{"REG:RBATT:MOD fix", "REG:RBATT:POS 10", "REG:RBATT:EN"}));
        QCOMPARE(subsystemLines("SBATT", {}, other), (QStringList{"REG:SBATT:MOD fix", "REG:SBATT:POS 1", "REG:SBATT:EN"}));
        QCOMPARE(subsystemLines("SAMP", {}, other), (QStringList{"REG:SAMP:POS rear", "REG:SAMP:EN"}));
        QCOMPARE(subsystemLines("SLIT", {}, other).at(3), QStringLiteral("REG:SLIT:DEP:POS[1]  5.000000"));
        QCOMPARE(subsystemLines("SLIT", {}, other).at(4), QStringLiteral("REG:SLIT:DEP:WAV[2]  850.000000"));
        QCOMPARE(subsystemLines("GRAT", {}, other).at(4), QStringLiteral("REG:GRAT:DEP:WAV[2]  850.000000"));
        QCOMPARE(subsystemLines("AVER", {}, other).at(3), QStringLiteral("REG:AVER:DEP:TIME[1]  0.480000"));
        QCOMPARE(subsystemLines("AVER", {}, other).at(4), QStringLiteral("REG:AVER:DEP:WAV[2]  840.000000"));
        QCOMPARE(subsystemLines("DET", {}, other).at(4), QStringLiteral("REG:DET:DEP:WAV[2]  840.000000"));
        QCOMPARE(subsystemLines("LAMP", {}, other).at(4), QStringLiteral("REG:LAMP:DEP:WAV[2]  340.000000"));
        const QStringList filt = subsystemLines("FILT", {}, other);
        QCOMPARE(filt.size(), 46);
        QCOMPARE(filt.at(4), QStringLiteral("REG:FILT:DEP:WAV[2]  2620.800000"));
        QCOMPARE(filt.at(27), QStringLiteral("REG:FILT:DEP:WAV[2]  2680.800000"));
        QCOMPARE(subsystemLines("FILT", {}, {}).first(), QStringLiteral("REG:FILT:MOD DEF"));
        // out of the vendor program's ranges and choices
        for (const char* no : {"REG:LAMP:DEP:WAV[2]  360.000000", "REG:GRAT:DEP:WAV[2]  950.000000",
                               "REG:DET:DEP:WAV[2]  650.000000", "REG:MPLIER:GAIN 100", "REG:MPLIER:GAIN 0",
                               "REG:PBS:GAIN 11", "REG:PBS:GAIN 1.5", "REG:CBM:POS 101", "REG:SBATT:POS 50",
                               "REG:RBATT:POS 5", "REG:SAMP:POS back", "REG:AVER:DEP:TIME[1]  11.000000",
                               "REG:SLIT:DEP:POS[1]  0.100000", "REG:VISLA:STAT off", "REG:SBATT:MOD auto"})
            QVERIFY2(!checkLine(no, nullptr), no);
        // and the driver refuses them before anything is sent
        LambdaDriver d;
        QString e;
        QVERIFY(!d.applySettings({{"lamp_change_nm", 360.0}}, nullptr, &e));
        QVERIFY(d.applySettings(other, nullptr, &e));
    }

    void connectWaitsForStartUp() {   // just switched on: silent, then Poweron ... Ready; connect waits and says so
        TrafficLog log;
        auto simu = std::make_unique<LambdaSimulator>();
        simu->setTimeScale(0.2);
        QString e;
        QVERIFY(simu->setOption("cold", true, &e));
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        LambdaDriver d;
        d.setTransport(&io);
        QStringList steps;
        d.setConnectStep([&](const QString& t) { steps << t; });
        QStringList phases;
        d.setInitProgress([&](int done, int of, const QString& t) { phases << QStringLiteral("%1/%2 %3").arg(done).arg(of).arg(t); });
        QJsonObject id;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        QCOMPARE(id["phase"].toString(), QStringLiteral("Ready"));
        QCOMPARE(phases.mid(phases.size() - 2), (QStringList{"2/3 Slit calibration", "3/3 0 %T calibration"}));
        QVERIFY(phases.contains("1/3 Power-on") == phases.contains("0/3 "));   // ticked only if it was reported
        QVERIFY(steps.first().startsWith("Waiting for the instrument to answer"));
        QVERIFY(steps.join('|').contains("The instrument is starting up: Slit calibration"));
        QVERIFY(steps.join('|').contains("Sending the start-up settings · 1 of"));
        QString notes;
        for (const auto& en : log.since(0, 100000)) if (en.kind == "note") notes += en.text + '\n';
        QVERIFY2(notes.contains("the instrument is ready"), qPrintable(notes));
        QVERIFY(!notes.contains("no answer to"));   // waiting is not an error
    }
    void connectCancelled() {   // Stop while waiting for an instrument that never answers
        auto simu = std::make_unique<LambdaSimulator>();
        QString e;
        QVERIFY(simu->setOption("cold", true, &e));   // silent for its first 6 s
        SimTransport io(std::move(simu), false);
        QVERIFY(io.open(nullptr));
        LambdaDriver d;
        d.setTransport(&io);
        std::atomic_bool cancel{false};
        d.setCancel(&cancel);
        d.setConnectStep([&](const QString& t) { if (t.contains("· 3 s")) cancel = true; });
        QJsonObject id;
        QElapsedTimer t;
        t.start();
        QVERIFY(!d.connectInstrument(&id, &e));
        QVERIFY2(e.contains("stopped"), qPrintable(e));
        QVERIFY(t.elapsed() < 15000);
    }
    void uvLampOffAndOn() {   // exactly the lines the vendor program sent (2026-12-04)
        TrafficLog log;
        auto simu = std::make_unique<LambdaSimulator>();
        simu->setTimeScale(0.01);
        LambdaSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        LambdaDriver d;
        d.setTransport(&io);
        QJsonObject id, st;
        QString e;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        QCOMPARE(d.capabilities().lamps.size(), 1);   // the UV lamp only
        QCOMPARE(d.capabilities().lamps[0].toObject()["key"].toString(), QStringLiteral("d2_lamp"));
        QVERIFY(!d.setLamp("wi_lamp", false, &st, &e));
        QVERIFY(d.applySettings({{"lamp_change_nm", 330.0}}, nullptr, &e));
        int mark = int(sim->received().size());
        QVERIFY2(d.setLamp("d2_lamp", false, &st, &e), qPrintable(e));
        QCOMPARE(st["d2_lamp"].toString(), QStringLiteral("off"));
        QCOMPARE(QString::fromLatin1(sim->received().mid(mark)),
                 QStringLiteral("REG:UVLA:STAT off\nREG:UVLA:EN\nREG:LAMP:MOD auto\nREG:LAMP:DEP:NUM 3\n"
                                "REG:LAMP:DEP:WAV[1]  3350.000000\nREG:LAMP:DEP:POS[1]  vis\n"
                                "REG:LAMP:DEP:WAV[2]  150.000000\nREG:LAMP:DEP:POS[2]  uv\n"
                                "REG:LAMP:DEP:WAV[3]  150.000000\nREG:LAMP:DEP:POS[3]  vis\nREG:LAMP:EN\n"));
        // a scan afterwards keeps the lamp table as it is (not the normal one again)
        ScanParams p;
        p.startNm = 400;
        p.endNm = 395;
        p.stepNm = 1;
        p.slitNm = 2;
        p.integrationS = 0.2;
        Spectrum s;
        std::atomic_bool go{false};
        mark = int(sim->received().size());
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));
        QVERIFY(!sim->received().mid(mark).contains("REG:LAMP"));
        mark = int(sim->received().size());
        QVERIFY2(d.setLamp("d2_lamp", true, &st, &e), qPrintable(e));
        QCOMPARE(st["d2_lamp"].toString(), QStringLiteral("on"));
        QCOMPARE(QString::fromLatin1(sim->received().mid(mark)),
                 QStringLiteral("REG:UVLA:STAT on\nREG:UVLA:EN\nREG:LAMP:MOD auto\nREG:LAMP:DEP:NUM 3\n"
                                "REG:LAMP:DEP:WAV[1]  3350.000000\nREG:LAMP:DEP:POS[1]  vis\n"
                                "REG:LAMP:DEP:WAV[2]  330.000000\nREG:LAMP:DEP:POS[2]  uv\n"
                                "REG:LAMP:DEP:WAV[3]  150.000000\nREG:LAMP:DEP:POS[3]  vis\nREG:LAMP:EN\n"));
    }

    // The wavelength check: the lamp change at 700 nm for the line scan, then back to what the instrument had (330 nm
    // here, sent by a scan). A restore that fails is tried again on disconnect (as on quit).
    void lineScanLampChangeRestored() {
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
        QVERIFY(d.capabilities().lines);
        QVERIFY(!d.applySettings({{"lamp_change_nm", 700.0}}, nullptr, &e));   // 700 nm never as a setting
        QVERIFY(d.applySettings({{"lamp_change_nm", 330.0}}, nullptr, &e));
        ScanParams p;
        p.startNm = 400;
        p.endNm = 395;
        p.stepNm = 1;
        p.slitNm = 2;
        p.integrationS = 0.2;
        Spectrum s;
        std::atomic_bool go{false};
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));
        QCOMPARE(sim->option("lamp_change").toDouble(), 330.0);
        int mark = int(sim->received().size());
        QVERIFY2(d.lineScan(660, 652, 0.1, &s, {}, go, &e), qPrintable(e));
        const QByteArray sent = sim->received().mid(mark);
        QVERIFY(sent.contains("REG:LAMP:DEP:WAV[2]  700.000000\n"));
        QVERIFY(sent.contains("REG:BEAM:MOD SBS\n"));
        QVERIFY(sent.lastIndexOf("REG:LAMP:DEP:WAV[2]  330.000000\n") > sent.indexOf("REG:SCAN:RUN"));
        QCOMPARE(sim->option("lamp_change").toDouble(), 330.0);
        QCOMPARE(sim->option("beam").toString(), QStringLiteral("DB"));
        QCOMPARE(s.size(), 81);
        QVERIFY(d.lineScanNote().contains("700 nm"));
        QVERIFY2(d.lineScanNote().contains("back at 330.0 nm"), qPrintable(d.lineScanNote()));
        // the lamp table's EN fails when it goes back: reported, and put back on disconnect
        QVERIFY(sim->setOption("error_on", QJsonObject{{"line", "REG:LAMP:EN"}, {"nth", 2}}, &e));
        QVERIFY(!d.lineScan(490, 482, 0.1, &s, {}, go, &e));
        QVERIFY2(e.contains("could not be put back to 330.0 nm"), qPrintable(e));
        QCOMPARE(sim->option("lamp_change").toDouble(), 700.0);
        d.disconnect();
        QCOMPARE(sim->option("lamp_change").toDouble(), 330.0);
        // the UV lamp off: no line scan
        QJsonObject st;
        QVERIFY2(d.setLamp("d2_lamp", false, &st, &e), qPrintable(e));
        QVERIFY(!d.capabilities().lines);
        QVERIFY(!d.lineScan(490, 482, 0.1, &s, {}, go, &e));
        QVERIFY(e.contains("UV lamp"));
    }

    // A restore that failed: owed until done. Readings and auto zero put it back first or refuse; a lamp switch
    // replaces the owed lamp table; a later subsystem that fails is named, with the lamp table said to be back.
    void lineScanRestoreOwed() {
        TrafficLog log;
        auto simu = std::make_unique<LambdaSimulator>();
        simu->setTimeScale(0.01);
        LambdaSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        LambdaDriver d;
        d.setTransport(&io);
        QJsonObject id, st;
        QString e;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        Spectrum s;
        std::atomic_bool go{false};
        ScanParams p;
        // readings and auto zero: refused while the lamp table can't go back, then put back first
        QVERIFY(sim->setOption("error_on", QJsonObject{{"line", "REG:LAMP:EN"}, {"nth", 2}}, &e));
        QVERIFY(!d.lineScan(490, 482, 0.1, &s, {}, go, &e));
        QCOMPARE(sim->option("lamp_change").toDouble(), 700.0);
        QVERIFY(sim->setOption("error_on", "REG:LAMP:EN", &e));
        QVERIFY(!d.prepareReading(p, &e));
        QVERIFY2(e.contains("lamp change of the wavelength check is not put back"), qPrintable(e));
        QVERIFY(sim->setOption("error_on", "REG:LAMP:EN", &e));
        QVERIFY(!d.autoZero(&e));
        QVERIFY(sim->setOption("error_on", "REG:LAMP:EN", &e));
        QVERIFY(!d.gotoWavelength(500, &e));
        QCOMPARE(sim->option("lamp_change").toDouble(), 700.0);
        QVERIFY2(d.prepareReading(p, &e), qPrintable(e));
        QCOMPARE(sim->option("lamp_change").toDouble(), 319.2);
        QCOMPARE(sim->option("beam").toString(), QStringLiteral("DB"));
        QVERIFY2(d.autoZero(&e), qPrintable(e));
        // the UV lamp switched off meanwhile: its table (150 nm) stays, the old one does not come back on disconnect
        QVERIFY(sim->setOption("error_on", QJsonObject{{"line", "REG:LAMP:EN"}, {"nth", 2}}, &e));
        QVERIFY(!d.lineScan(490, 482, 0.1, &s, {}, go, &e));
        QCOMPARE(sim->option("lamp_change").toDouble(), 700.0);
        QVERIFY2(d.setLamp("d2_lamp", false, &st, &e), qPrintable(e));
        QCOMPARE(sim->option("lamp_change").toDouble(), 150.0);
        QCOMPARE(sim->option("beam").toString(), QStringLiteral("SBS"));   // still owed
        d.disconnect();
        QCOMPARE(sim->option("lamp_change").toDouble(), 150.0);
        QCOMPARE(sim->option("beam").toString(), QStringLiteral("DB"));
        // the lamp table back, the beam not: said so
        QVERIFY2(d.setLamp("d2_lamp", true, &st, &e), qPrintable(e));
        QVERIFY(sim->setOption("error_on", QJsonObject{{"line", "REG:BEAM:EN"}, {"nth", 2}}, &e));
        QVERIFY(!d.lineScan(490, 482, 0.1, &s, {}, go, &e));
        QVERIFY2(e.contains("lamp change is back at 319.2 nm") && e.contains("beam setting") && !e.contains("lamp change was set"),
                 qPrintable(e));
        QCOMPARE(sim->option("lamp_change").toDouble(), 319.2);
        QVERIFY(sim->setOption("error_on", "REG:BEAM:EN", &e));
        QVERIFY(!d.prepareReading(p, &e));
        QVERIFY2(e.contains("lamp change is back") && e.contains("beam setting"), qPrintable(e));
        QVERIFY2(d.prepareReading(p, &e), qPrintable(e));
        QCOMPARE(sim->option("beam").toString(), QStringLiteral("DB"));
    }

    // The UV lamp reported off at connect: no wavelength check, nothing of it sent
    void lineScanD2OffAtConnect() {
        TrafficLog log;
        auto simu = std::make_unique<LambdaSimulator>();
        simu->setTimeScale(0.01);
        LambdaSimulator* sim = simu.get();
        QString e;
        QVERIFY(sim->setOption("d2_lamp", "off", &e));
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        LambdaDriver d;
        d.setTransport(&io);
        QJsonObject id, st;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        QCOMPARE(id["d2_lamp"].toString(), QStringLiteral("off"));
        QVERIFY(!d.capabilities().lines);
        Spectrum s;
        std::atomic_bool go{false};
        const int mark = int(sim->received().size());
        QVERIFY(!d.lineScan(490, 482, 0.1, &s, {}, go, &e));
        QVERIFY(e.contains("UV lamp"));
        QCOMPARE(int(sim->received().size()), mark);
        QVERIFY2(d.setLamp("d2_lamp", true, &st, &e), qPrintable(e));
        QVERIFY(d.capabilities().lines);
    }

    void onlyChangedSubsystemsSent() {   // as the vendor program at Start: only what changed, a changed table whole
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
        p.endNm = 795;
        p.stepNm = 1;
        p.slitNm = 2;
        p.integrationS = 0.2;
        Spectrum s;
        std::atomic_bool go{false};
        // the lines between REG:SCAN:EN and REG:SCAN:RUN of the last scan
        auto between = [&] {
            const QByteArray r = sim->received();
            const int run = r.lastIndexOf("REG:SCAN:RUN");
            const int en = r.lastIndexOf("REG:SCAN:EN\n", run);
            QStringList l = QString::fromLatin1(r.mid(en + 12, run - en - 12)).split('\n', Qt::SkipEmptyParts);
            l.removeAll("SYST:STAT?");
            return l;
        };
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));
        QStringList first = between();   // after connect: slit, response and filters (not sent at connect)
        QVERIFY(first.contains("REG:SLIT:EN") && first.contains("REG:AVER:EN") && first.contains("REG:FILT:MOD DEF"));
        QVERIFY(!first.contains("REG:BEAM:EN") && !first.contains("REG:PBS:EN") && !first.contains("REG:LAMP:EN"));
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));
        QVERIFY2(between().isEmpty(), qPrintable(between().join(" | ")));   // nothing changed: nothing sent
        QVERIFY(d.applySettings({{"nir_gain", 3}}, nullptr, &e));
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));
        QCOMPARE(between(), (QStringList{"REG:PBS:MOD fix", "REG:PBS:GAIN 3", "REG:PBS:EN"}));
        QVERIFY(d.applySettings({{"detector_change_nm", 840.0}}, nullptr, &e));
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));
        const QStringList det = between();   // the response and detector tables, whole
        QCOMPARE(det.size(), 14);
        QCOMPARE(det.first(), QStringLiteral("REG:AVER:MOD auto"));
        QCOMPARE(det.last(), QStringLiteral("REG:DET:EN"));
        p.ordinate = "E1";
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));
        QCOMPARE(between(), (QStringList{"REG:BEAM:MOD SBS", "REG:BEAM:EN"}));   // gain 30, as in A: not resent
        QVERIFY(d.applySettings({{"pmt_gain", 50}}, nullptr, &e));
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));
        QCOMPARE(between(), (QStringList{"REG:MPLIER:GAIN 50", "REG:MPLIER:EN"}));
        QCOMPARE(s.meta["ordinate_mode"].toString(), QStringLiteral("E1"));
        p.ordinate.clear();
        QVERIFY2(d.scan(p, &s, {}, go, &e), qPrintable(e));
        QCOMPARE(between(), (QStringList{"REG:BEAM:MOD DB", "REG:BEAM:EN", "REG:MPLIER:GAIN 30", "REG:MPLIER:EN"}));
        QCOMPARE(s.size(), 6);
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
        QVERIFY(!d.set("REG:VISLA:EN", 1000, &e));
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
