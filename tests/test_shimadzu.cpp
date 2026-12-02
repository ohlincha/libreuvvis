// UV-2101PC: framing, checksum, parsers, allowlist, and the driver against the simulator.
#include "core/recording.h"
#include "core/shimadzu.h"
#include "core/trafficlog.h"

#include <QtTest>

using namespace uvvis;
using namespace uvvis::shimadzu;

class TestShimadzu : public QObject {
    Q_OBJECT
private slots:
    void checksumExamples() {
        // worked examples from the recording (protocols/shimadzu-uv-2101pc.md)
        QCOMPARE(checksum("Y"), 'Y');
        QCOMPARE(checksum("V2"), 'H');
        QCOMPARE(checksum("W1f40"), 'R');
        QCOMPARE(checksum("?"), char(0x7F));
        QCOMPARE(checksum("L1F400FA04"), 'B');
        QCOMPARE(checksum("Y1"), 'J');
        QCOMPARE(frame("J1"), QByteArray("J1{\0", 4));
    }

    void parser() {
        Parser p;
        // ACK, ENQ, a frame split over two feeds with parity bits set, EOT
        QByteArray part1("\x06\x05W1", 4);
        QByteArray part2("F40r\0\x04", 6);
        part2[1] = char(part2[1] | 0x80);   // parity bit on a byte: stripped
        auto t = p.feed(part1);
        QCOMPARE(t.size(), 2);
        QCOMPARE(t[0].type, Token::Ack);
        QCOMPARE(t[1].type, Token::Enq);
        t = p.feed(part2);
        QCOMPARE(t.size(), 2);
        QCOMPARE(t[0].type, Token::Frame);
        QCOMPARE(t[0].payload, QByteArray("W1F40"));
        QCOMPARE(t[1].type, Token::Eot);
        // a frame without ENQ (the self-test frames), and a bad checksum
        t = p.feed(QByteArray("IB0{\0R0000DDX\0", 14));
        QCOMPARE(t.size(), 2);
        QCOMPARE(t[0].type, Token::Frame);
        QCOMPARE(t[0].payload, QByteArray("IB0"));
        QCOMPARE(t[1].type, Token::BadFrame);
        // ESC
        t = p.feed(QByteArray("\x1b\x05", 2));
        QCOMPARE(t.size(), 2);
        QCOMPARE(t[0].type, Token::Esc);
    }

    void values() {
        qint32 v = 0;
        QVERIFY(parseSigned24("0000DD", &v));
        QCOMPARE(v, 221);
        QVERIFY(parseSigned24("FFFF23", &v));
        QCOMPARE(v, -221);
        QVERIFY(parseSigned24("800000", &v));
        QCOMPARE(v, -8388608);
        QVERIFY(!parseSigned24("0000D", &v));
        QVERIFY(!parseSigned24("0000DG", &v));
        QCOMPARE(toAbsorbance(65536), 1.0);
        QCOMPARE(signed24Hex(-221), QByteArray("FFFF23"));
        double nm = 0;
        QVERIFY(parseWavelengthHex("1F40", &nm));
        QCOMPARE(nm, 800.0);
        QVERIFY(parseWavelengthHex("0fa0", &nm));
        QCOMPARE(nm, 400.0);
        QCOMPARE(wavelengthHex(800, false), QByteArray("1f40"));
        QCOMPARE(wavelengthHex(400, true), QByteArray("0FA0"));
        QCOMPARE(wavelengthHex(633.6, true), QByteArray("18C0"));
        QCOMPARE(selfTestStep("IC0"), QStringLiteral("self-test 2/12 ROM check: passed"));
        QVERIFY(selfTestStep("R00").isEmpty());
    }

    void allowlist() {
        for (const char* ok : {"Y", "Z", "?", "R", "W", "V", "J1", "J2", "J3", "J4", "V1", "V2", "S0", "S4", "S5",
                               "S7", "H0e10", "H0b04", "H0f5a", "K206c", "K1d4c", "K22f6", "(0", "(1", "#00", "#01", "&0", "&1", "X", "U", "C", "B", "I", "AHello Out There!",
                               "W1f40", "W0fa0", "W1388" /* seen upper case too */, "L1F400FA04", "L1F401B582",
                               "L1F401EDC1", "L1F400FA06", "M1F400FA0", "L23280FA04"})
            QVERIFY2(checkPayload(ok, nullptr), ok);
        // Energy mode (V3, P0, G0, %0), S8/S9 (unknown), the bench lock (#80) are never sent; lamps only on command
        for (const char* no : {"", "S8", "S9", "H0fa0", "H0b03", "K1d4b", "K22f7", "H0E10", "#80", "&2", "(2", "W0000", "W2329", "l1f400fa04", "L0FA01F404" /* upward */,
                               "L1F400FA07", "L1F400FA00", "M1F400FA04", "P0", "G0", "%0", "V3", "Q", "J0", "J5",
                               "X1", "AHello", "C1", "Y2", "Z2"})
            QVERIFY2(!checkPayload(no, nullptr), no);
    }

    void driverAgainstSimulator() {
        TrafficLog log;
        auto simu = std::make_unique<ShimadzuSimulator>();
        simu->setTimeScale(0.005);
        ShimadzuSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        ShimadzuDriver d;
        d.setTransport(&io);
        QJsonObject id;
        QString e;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        QCOMPARE(id["wi_lamp"].toString(), QStringLiteral("on"));
        QCOMPARE(id["d2_lamp"].toString(), QStringLiteral("on"));
        QVERIFY(id["initialised_before"].toBool());
        InstrumentStatus st;
        QVERIFY2(d.status(&st, &e), qPrintable(e));
        QVERIFY(st.ready);
        QCOMPARE(st.wavelengthNm, 800.0);

        QVERIFY(sim->setOption("sample", true, &e));
        ScanParams p;
        p.startNm = 800;
        p.endNm = 400;
        p.stepNm = 0.5;
        Spectrum s;
        std::atomic_bool stop{false};
        int progressCalls = 0;
        QVERIFY2(d.scan(p, &s, [&](int, int, const Spectrum&) { ++progressCalls; }, stop, &e), qPrintable(e));
        QCOMPARE(s.size(), 801);
        QCOMPARE(progressCalls, 801);
        QCOMPARE(s.x.first(), 800.0);
        QCOMPARE(s.x.last(), 400.0);
        QCOMPARE(s.x[1], 799.5);
        QCOMPARE(s.ordinate, kAbs);
        const int i520 = 560;   // 800 - 0.5 * 560 = 520
        QVERIFY(std::abs(s.y[i520] - sim->absorbanceAt(520)) < 0.005);

        QVERIFY2(d.autoZero(&e), qPrintable(e));
        QVERIFY2(d.baseline(p, {}, stop, &e), qPrintable(e));
        QVERIFY2(d.gotoWavelength(500, &e), qPrintable(e));
        QVERIFY2(d.status(&st, &e), qPrintable(e));
        QCOMPARE(st.wavelengthNm, 500.0);

        // everything the driver framed is on the allowlist, every frame had ENQ first and every answer was ACKed
        Parser pp;
        int frames = 0, enqs = 0;
        for (const Token& t : pp.feed(sim->received())) {
            if (t.type == Token::Frame) {
                ++frames;
                QVERIFY2(checkPayload(t.payload, nullptr), t.payload.constData());
            }
            if (t.type == Token::Enq) ++enqs;
            QVERIFY(t.type != Token::BadFrame);
        }
        QCOMPARE(frames, enqs);
        QVERIFY(sim->received().contains(QByteArray("L1F400FA04B\0", 12)));
        QVERIFY(sim->received().contains(QByteArray("\x1b\x05", 2)));

        // refused: nothing reaches the instrument
        const QByteArray before = sim->received();
        QVERIFY(!d.command("S8", nullptr, 1000, &e));
        QVERIFY(e.contains("refused"));
        QCOMPARE(sim->received(), before);
        QVERIFY(!d.gotoWavelength(1000, &e));
        QCOMPARE(sim->received(), before);
        ScanParams up = p;
        up.startNm = 400;
        up.endNm = 800;
        QVERIFY(!d.scan(up, &s, {}, stop, &e));
        QCOMPARE(sim->received(), before);
    }

    void waitsForTheSelfTest() {
        TrafficLog log;
        auto simu = std::make_unique<ShimadzuSimulator>();
        simu->setTimeScale(0.0005);   // 270 s of self-test in about 0.14 s
        ShimadzuSimulator* sim = simu.get();
        QString e;
        QVERIFY(sim->setOption("power_on", true, &e));
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        ShimadzuDriver d;
        d.setTransport(&io);
        QJsonObject id;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        QCOMPARE(id["self_test"].toString(), QStringLiteral("IM0"));
        // the handshake came after the last self-test frame was ACKed
        const QByteArray r = sim->received();
        QVERIFY(r.indexOf(QByteArray("YY\0", 3)) > r.lastIndexOf('\x06') - 100);
        int acks = 0;
        for (char c : r.left(r.indexOf(QByteArray("YY\0", 3)))) acks += c == ACK;
        QVERIFY(acks >= 12);
    }

    // Photometer off: ESC EOT -> NAK, then the vendor's Photometer On (C, C, A..., B, I, self-test); Y only after it
    void coldConnect() {
        TrafficLog log;
        auto simu = std::make_unique<ShimadzuSimulator>();
        simu->setTimeScale(0.01);
        ShimadzuSimulator* sim = simu.get();
        QString e;
        QVERIFY(sim->setOption("cold", true, &e));
        QVERIFY(sim->setOption("self_test_s", 1.0, &e));
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        ShimadzuDriver d0;   // not asked to initialise: stops after ESC EOT/NAK and C, sends no A, B or I
        d0.setTransport(&io);
        QJsonObject id;
        QVERIFY(!d0.connectInstrument(&id, &e));
        QVERIFY(e.startsWith(kNotInitialised));
        QVERIFY(!sim->received().contains("AHello"));
        QVERIFY(!sim->received().contains(QByteArray("II\0", 3)));
        ShimadzuDriver d;    // the operator pressed Initialise
        d.setTransport(&io);
        d.setAllowInitialise(true);
        QStringList steps;
        d.setInitProgress([&steps](int, int, const QString& s) { if (!s.isEmpty()) steps << s; });
        id = {};
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        QCOMPARE(steps.size(), 12);
        QVERIFY(steps.last().contains("12/12") && steps.last().contains("passed"));
        QVERIFY(!id["initialised_before"].toBool());
        QCOMPARE(id["self_test"].toString(), QStringLiteral("IM0"));
        QCOMPARE(id["firmware"].toString(), QStringLiteral("Rev.A(7D 4F)"));
        QCOMPARE(id["wi_lamp"].toString(), QStringLiteral("on"));
        const QByteArray r = sim->received();
        QVERIFY(r.startsWith(QByteArray("\x1b\x04", 2)));
        const int iI = r.indexOf(QByteArray("II\0", 3)), iY = r.indexOf(QByteArray("YY\0", 3));
        QVERIFY(r.indexOf(QByteArray("AHello Out There!", 17)) > 0);
        QVERIFY(iI > 0 && iY > iI);   // Y (which hangs an uninitialised instrument) only after I and the self-test
        InstrumentStatus st;
        QVERIFY2(d.status(&st, &e), qPrintable(e));
        QVERIFY(st.ready);
    }

    // a warm instrument: ESC EOT -> ACK, C -> C1, Y, Z; no Photometer On
    void scanTimeEstimate() {
        // the durations measured in the tap recording of 2026-12-01, within 10 %
        struct Case { const char* speed; double step, start, end, seconds; };
        const Case cases[] = {{"fast", 0.5, 800, 400, 31.5}, {"medium", 0.1, 800, 700, 139.2},
                              {"slow", 0.05, 800, 790, 55.7}, {"very slow", 0.05, 800, 790, 110.7},
                              {"fast", 0.1, 800, 400, 127.7}};
        ShimadzuDriver d;
        for (const Case& c : cases) {
            ScanParams p;
            p.speed = c.speed;
            p.stepNm = c.step;
            p.startNm = c.start;
            p.endNm = c.end;
            const double e = d.estimateScanSeconds(p);
            QVERIFY2(std::abs(e - c.seconds) / c.seconds < 0.1, qPrintable(QStringLiteral("%1: %2 s").arg(c.speed).arg(e)));
        }
    }

    void instrumentSettings() {
        // the block UVPC sends for its Instrument dialog (protocol section 13), never #80 (bench lock)
        QCOMPARE(settingsCommands({{"source_change_nm", 360.0}, {"detector_change_nm", 830.0},
                                   {"sr_exchange", "normal"}, {"detector", "pm"}}),
                 (QVector<QByteArray>{"H0e10", "K206c", "(0", "#01", "&0"}));
        QCOMPARE(settingsCommands({{"source_change_nm", 340.0}, {"detector_change_nm", 800.0},
                                   {"sr_exchange", "inverse"}, {"detector", "auto"}}),
                 (QVector<QByteArray>{"H0d48", "K1f40", "(1", "#00"}));
        QString why;
        QVERIFY(!checkPayload("#80", &why));
        QVERIFY(!checkPayload("H0fa0", &why));   // 400.0 nm: outside 282-393
        QVERIFY(checkPayload("&1", &why));

        TrafficLog log;
        auto simu = std::make_unique<ShimadzuSimulator>();
        simu->setTimeScale(0.005);
        ShimadzuSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        ShimadzuDriver d;
        d.setTransport(&io);
        QJsonObject id, now;
        QString e;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        QVERIFY2(d.applySettings({{"detector", "aux"}}, &now, &e), qPrintable(e));
        QCOMPARE(now["detector"].toString(), QString("aux"));
        QCOMPARE(now["source_change_nm"].toDouble(), 360.0);
        const QByteArray r = sim->received();
        for (const char* c : {"H0e10", "K206c", "(0", "#01", "&1"}) QVERIFY2(r.contains(frame(c)), c);
        const int sent = r.size();
        QVERIFY(!d.applySettings({{"source_change_nm", 500.0}}, &now, &e));   // refused before anything is sent
        QCOMPARE(sim->received().size(), sent);
    }

    void warmConnectSendsNoInit() {
        TrafficLog log;
        auto simu = std::make_unique<ShimadzuSimulator>();
        simu->setTimeScale(0.005);
        ShimadzuSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        ShimadzuDriver d;
        d.setTransport(&io);
        QJsonObject id;
        QString e;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        const QByteArray r = sim->received();
        QVERIFY(!r.contains("Hello"));
        QVERIFY(!r.contains(QByteArray("II\0", 3)));
        QVERIFY(r.indexOf(QByteArray("CC\0", 3)) < r.indexOf(QByteArray("YY\0", 3)));
    }

    void settingsAndStop() {
        TrafficLog log;
        auto simu = std::make_unique<ShimadzuSimulator>();
        simu->setTimeScale(0.005);
        ShimadzuSimulator* sim = simu.get();
        SimTransport io(std::move(simu), false);
        io.setLog(&log);
        QVERIFY(io.open(nullptr));
        ShimadzuDriver d;
        d.setTransport(&io);
        QJsonObject id;
        QString e;
        QVERIFY2(d.connectInstrument(&id, &e), qPrintable(e));
        std::atomic_bool stop{false};
        // exact point counts seen for 10 nm at each interval: 201, 101, 51, 21, 11, 6
        const QVector<int> counts{201, 101, 51, 21, 11, 6};
        for (int i = 0; i < intervals().size(); ++i) {
            ScanParams p;
            p.startNm = 800;
            p.endNm = 790;
            p.stepNm = intervals()[i];
            Spectrum s;
            QVERIFY2(d.scan(p, &s, {}, stop, &e), qPrintable(e));
            QCOMPARE(s.size(), counts[i]);
            QCOMPARE(s.x.last(), 790.0);
        }
        ScanParams p;
        p.startNm = 800;
        p.endNm = 700;
        p.stepNm = 0.1;
        p.slitNm = 2.0;
        p.speed = "slow";
        Spectrum s;
        QVERIFY2(d.scan(p, &s, {}, stop, &e), qPrintable(e));
        const QByteArray r = sim->received();
        QVERIFY(r.contains(frame("S6")));
        QVERIFY(r.contains(frame("J3")));
        QVERIFY(r.contains(frame("L1F401B582")));
        QVERIFY(r.contains(frame("V2")));
        // invalid settings are refused before anything is sent
        const QByteArray before = sim->received();
        ScanParams bad = p;
        bad.stepNm = 0.3;
        QVERIFY(!d.scan(bad, &s, {}, stop, &e));
        bad = p;
        bad.slitNm = 1.5;
        QVERIFY(!d.scan(bad, &s, {}, stop, &e));
        bad = p;
        bad.speed = "warp";
        QVERIFY(!d.scan(bad, &s, {}, stop, &e));
        QCOMPARE(sim->received(), before);
        // Stop: ESC ENQ instead of ACK to a data frame, then back to the start (W1f40)
        p.stepNm = 0.5;
        p.endNm = 400;
        int got = 0;
        QVERIFY(!d.scan(p, &s, [&](int done, int, const Spectrum&) { got = done; if (done == 50) stop = true; }, stop, &e));
        QVERIFY2(e.contains("stopped"), qPrintable(e));
        QCOMPARE(s.size(), 50);
        QVERIFY(s.meta["stopped"].toBool());
        const QByteArray after = sim->received().mid(before.size());
        const int iStop = after.indexOf(QByteArray("\x1b\x05", 2), after.indexOf("L1F400FA04"));
        QVERIFY(iStop > 0);
        QVERIFY(after.indexOf(frame("W1f40"), iStop) > iStop);
        // the instrument is usable afterwards
        stop = false;
        InstrumentStatus st;
        QVERIFY2(d.status(&st, &e), qPrintable(e));
        QCOMPARE(st.wavelengthNm, 800.0);
    }

    void syntheticRecording() {
        QVector<RecordedChunk> chunks;
        QString e;
        QVERIFY2(readRecording(TEST_DATA "/sim-uv2101pc", &chunks, &e), qPrintable(e));
        QVector<Spectrum> scans;
        const QJsonObject o = analyzeRecording("uv2101pc", chunks, &scans);
        QCOMPARE(o["pc"].toObject()["bad_checksum"].toInt(), 0);
        QCOMPARE(o["instrument"].toObject()["bad_checksum"].toInt(), 0);
        QCOMPARE(scans.size(), 1);
        QCOMPARE(scans[0].size(), 21);
        QCOMPARE(scans[0].x.last(), 790.0);
        for (const QJsonValue& c : o["pc_commands"].toArray())
            QVERIFY2(c.toObject()["libreuvvis_may_send"].toBool(), qPrintable(c.toObject()["payload"].toString()));
    }
};

QTEST_GUILESS_MAIN(TestShimadzu)
#include "test_shimadzu.moc"
