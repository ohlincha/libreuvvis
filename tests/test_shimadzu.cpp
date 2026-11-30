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
        for (const char* ok : {"Y", "Z", "?", "R", "W", "V", "J1", "V2", "S5", "H0e10", "K206c", "(0", "#01", "&0",
                               "X", "U", "W1f40", "W0fa0", "L1F400FA04", "M1F400FA0", "L23280FA04"})
            QVERIFY2(checkPayload(ok, nullptr), ok);
        for (const char* no : {"", "S4", "S6", "H0e11", "W1F40" /* the PC wrote W lower case */, "W0000", "W2329",
                               "l1f400fa04", "L0FA01F404" /* upward */, "L1F400FA05", "M1F400FA04", "P1", "Q",
                               "J0", "X1", "Y1"})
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
        QCOMPARE(id["Y"].toString(), QStringLiteral("Y1"));
        QCOMPARE(id["Z"].toString(), QStringLiteral("Z1"));
        InstrumentStatus st;
        QVERIFY2(d.status(&st, &e), qPrintable(e));
        QVERIFY(st.ready);
        QCOMPARE(st.wavelengthNm, 800.0);

        QVERIFY(sim->setOption("sample", true, &e));
        ScanParams p;
        p.startNm = 800;
        p.endNm = 400;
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
        QVERIFY(!d.command("S4", nullptr, 1000, &e));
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
