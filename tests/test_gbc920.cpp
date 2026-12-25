// GBC UV/VIS 920: framing, allow-list, scan parts, and the driver against the simulator.
#include "core/gbc920.h"
#include "core/gbctest.h"
#include "core/recording.h"
#include "core/session.h"
#include "core/trafficlog.h"
#include "core/workflow.h"

#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>
#include <chrono>
#include <thread>

using namespace uvvis;
using namespace uvvis::gbc920;

static QByteArray h(const char* hex) { return QByteArray::fromHex(hex); }

struct Rig {
    TrafficLog log;
    Gbc920Simulator* sim;
    std::unique_ptr<SimTransport> io;
    Gbc920Driver d;
    QString e;
    std::atomic_bool stop{false}, cancel{false};
    explicit Rig(double scale = 0.005) {
        auto s = std::make_unique<Gbc920Simulator>();
        sim = s.get();
        sim->setTimeScale(scale);
        io = std::make_unique<SimTransport>(std::move(s), false);
        io->setLog(&log);
        io->open(nullptr);
        d.setTransport(io.get());
        d.setCancel(&cancel);
    }
    void set(const char* k, bool on) { QVERIFY(sim->setOption(k, on, &e)); }
    int asked = 0;   // connections that asked which accessory is fitted
    bool connect() {
        QJsonObject id;
        const bool ok = d.connectInstrument(&id, &e);
        if (ok && id["initialised_before"].toBool() && d.capabilities().cells) ++asked;
        return ok;
    }
    bool scan(const ScanParams& p, Spectrum* s, const ProgressFn& f = {}) { return d.scan(p, s, f, stop, &e); }
    // what was sent, without the status questions and the accessory question of each connection
    QVector<QByteArray> sent() const {
        RequestParser rp;
        QVector<QByteArray> v;
        int skip = asked;
        for (const QByteArray& f : rp.feed(sim->received()))
            if (f == frame(0x11, "\x41") && skip > 0) --skip;
            else if (f != frame(0x01)) v.append(f);
        return v;
    }
};

static ScanParams params(double start, double end, const char* speed = "48 nm/min", double step = 0.06, double slit = 0.2) {
    ScanParams p;
    p.startNm = start;
    p.endNm = end;
    p.stepNm = step;
    p.slitNm = slit;
    p.speed = speed;
    return p;
}

class TestGbc920 : public QObject {
    Q_OBJECT
private slots:
    void framing() {
        QCOMPARE(frame(0x01), h("a5200101"));
        QCOMPARE(frame(0x05, u16(position(800))), h("a5200305089d"));
        QCOMPARE(position(700), 35200);
        QCOMPARE(position(415), 20950);
        QCOMPARE(wavelength(20700), 410.0);
        const QByteArray S = h("1953000000000000000000000000000f089d0206000000000001"), C = h("054310277a30"), P = h("035041ea");
        Parser p;
        // one byte at a time
        QVector<QByteArray> got;
        const QByteArray all = S + C + P + C;
        for (int i = 0; i < all.size(); ++i) got += p.feed(all.mid(i, 1));
        QCOMPARE(got, (QVector<QByteArray>{S, C, P, C}));
        QCOMPARE(p.skipped(), qint64(0));
        // rubbish before, between and inside: whole frames after it are found again
        got = p.feed(h("ff05430019") + S + h("810307") + C);
        QCOMPARE(got, (QVector<QByteArray>{S, C}));
        QCOMPARE(p.skipped(), qint64(8));
        got = p.feed(C.left(4) + S + C);   // two bytes lost: never a silent wrong status
        QVERIFY(p.skipped() > 8);
        QCOMPARE(got.last(), C);
        Status st;
        QVERIFY(parseStatus(S, &st));
        QCOMPARE(st.pos, 40200);
        QCOMPARE(st.slit, 2);
        QCOMPARE(st.filter, 6);
        QCOMPARE(st.gain, 3840);
        QVERIFY(st.idle() && !st.door && !st.needsInit());
        QVERIFY(parseStatus(h("1953010500000000000101000000000100000000000000000000"), &st));
        QVERIFY(st.door && st.needsInit() && !st.idle());
        QVERIFY(parseStatus(h("1953010500020000000101000000000100000000000000000000"), &st));   // just after power-on
        QVERIFY(st.door && !st.idle());
        QVERIFY(!parseStatus(h("1953010500002077000101000000000100000000000000000000"), &st));
        Data d;
        QVERIFY(parseData(C, &d));
        QCOMPARE(d.sample, 10000.0);
        QCOMPARE(d.reference, 12410.0);
        RequestParser rp;
        QCOMPARE(rp.feed(h("00a52001")).size(), 0);
        QCOMPARE(rp.feed(h("01a5200311")), (QVector<QByteArray>{h("a5200101")}));
        // an A5 inside a command goes out twice and is counted once; here in both bytes of a number, and as the last
        const QByteArray at = frame(0x05, u16(position(501.06))), n165 = frame(0x08, u16(165)), both = frame(0x08, u16(0xA5A5)),
                         last = frame(0x05, u16(0xA562));
        QCOMPARE(wire(at), h("a5200305a5a562"));
        QCOMPARE(wire(n165), h("a5200308a5a500"));
        QCOMPARE(wire(both), h("a5200308a5a5a5a5"));
        QCOMPARE(wire(last), h("a520030562a5a5"));
        QCOMPARE(wire(frame(0x01)), h("a5200101"));
        RequestParser q;
        QVector<QByteArray> back;
        const QByteArray sentAll = wire(at) + wire(last) + wire(frame(0x01)) + wire(both) + wire(n165);
        for (int i = 0; i < sentAll.size(); ++i) back += q.feed(sentAll.mid(i, 1));
        QCOMPARE(back, (QVector<QByteArray>{at, last, frame(0x01), both, n165}));
        QCOMPARE(q.skipped(), qint64(0));
        QCOMPARE(q.pending(), 0);
        QCOMPARE(q.feed(h("a5200308") + wire(frame(0x01))), (QVector<QByteArray>{frame(0x01)}));   // cut off, then a whole one
        // the replies are not doubled
        QCOMPARE(p.feed(h("0543a5a5a5a5") + C), (QVector<QByteArray>{h("0543a5a5a5a5"), C}));
        QByteArray lit = S;
        lit[12] = lit[20] = 1;
        QVERIFY(parseStatus(lit, &st));
        QVERIFY(st.d2Lamp && st.d2Mirror && !st.needsInit());
    }

    void recordedScanCommands() {   // as the vendor program sent them
        const auto cmds = [](const ScanParams& p) {
            QByteArray b;
            const Speed* s = findSpeed(p.speed);
            for (const Part& q : planScan(p.startNm, p.endNm, *findInterval(s->code, p.stepNm)))
                b += u16(q.pos) + char(q.filter) + u16(q.low) + u16(q.high) + u16(s->code) + u16(q.frames);
            return b.toHex();
        };
        QCOMPARE(cmds(params(700, 400, "15.6 nm/min", 0.052)),
                 QByteArray("808905" "fc82828910002028" "fb8205" "777cfc8210002028" "757c05" "f275777c10002028"
                            "f07505" "6c6ff27510002028" "6a6f05" "316c6c6f1000e013" "306c04" "ac65316c10002028"
                            "aa6504" "265fac6510002028" "255f04" "a158265f10002028" "9f5804" "1c52a15810002028"
                            "1a5204" "e74e1c521000c013"));
        QCOMPARE(cmds(params(415, 400)), QByteArray("d65104" "e74ed8513000e805"));
        QCOMPARE(cmds(params(410, 405)), QByteArray("dc5004" "e14fde503000fe01"));
        QCOMPARE(cmds(params(410, 405, "48 nm/min", 0.08)), QByteArray("dc5004" "e14fdf5030000002"));
        // 750 to 400 nm at 192 nm/min, 24 readings per point: half an interval (24 units) above and below each point
        const QVector<Part> v = planScan(750, 399.6, {192, 24, 0.96, 0.96});
        QCOMPARE(v.size(), 3);
        QCOMPARE((QList<int>{v[0].pos, v[0].low, v[0].high, v[0].frames, v[1].pos, v[1].low, v[1].high, v[1].frames, v[2].pos, v[2].high, v[2].frames}),
                 (QList<int>{37700, 35133, 37725, 1296, 35108, 27645, 35133, 3744, 27620, 27645, 3744}));
        // every part of any allowed scan passes the allow-list, covers all points once
        for (const Interval& iv : intervals()) {
            const bool recorded = iv.speed == 0x30 || iv.speed == 0x10;
            const Confirmed may = Confirmed::only(recorded ? QStringList{"a5"} : QStringList{"a5", "speeds"});
            QCOMPARE(checkGroup(Place::Scan, {frame(0x07, u16(20199) + u16(21203) + u16(iv.speed) + u16(iv.frames * int(20 / iv.nm)))}, nullptr, Confirmed::only({})), recorded);
            for (double start = 800; start > 402; start -= 7.13)
                for (double end : {400.0, 549.99, 550.0, 700.0, start - 1}) {
                    if (end > start - 1) continue;
                    int points = 0;
                    for (const Part& q : planScan(start, end, iv, kMaxFrames, 400)) {
                        QCOMPARE(q.first, points);
                        points += q.points;
                        QString why;
                        QVERIFY2(checkGroup(Place::Scan, {frame(0x07, u16(q.low) + u16(q.high) + u16(iv.speed) + u16(q.frames))}, &why, may), qPrintable(why));
                        QVERIFY2(checkGroup(Place::MovePart, {frame(0x03, QByteArray(1, char(q.filter))), frame(0x05, u16(q.pos))}, &why, may), qPrintable(why));
                    }
                    QCOMPARE(points, scanPoints(start, end, iv));
                }
        }
    }

    void allowlist() {   // with the recorded functions only
        Gbc920Driver d;
        d.setConfirmed(Confirmed::only({}));
        for (const char* ok : {"a5200101", "a520020a01", "a520020900", "a5200114", "a52002a5" /* cut */ })
            QCOMPARE(d.checkCommand(h(ok), nullptr), QByteArray(ok) != "a52002a5");
        for (const char* ok : {"a5200102a52003058089", "a5200102a520020305a52003058089", "a520020602", "a520020614",
                               "a52003085000", "a5200308a000", "a52003081000", "a5200907e14fde503000fe01",
                               "a520010ca520010ca520021141"})
            QVERIFY2(d.checkCommand(h(ok), nullptr), ok);
        for (const char* no : {"", "a5200102", "a520010c", "a520010d", "a520010e", "a5300105", "a5200305a5a562" /* 501.06 nm */,
                               "a520020600", "a520020615", "a520020304", "a5200305204e" /* 396 nm */, "a5200305099d",
                               "a520020304a52003058089" /* wrong filter */, "a5200308ffff", "a5200907e14fde502000fe01",
                               "a5200907e04ede503000fe01", "a5200907e14fde503000ff01", "a5200101a5200101", "a5200a01",
                               "a520020a00", "a52006130041010002"})
            QVERIFY2(!d.checkCommand(h(no), nullptr), no);
        QString why;
        QVERIFY(!checkGroup(Place::Prepare, {frame(0x01)}, &why));
        QVERIFY(!checkGroup(Place::Status, {frame(0x0A, "\x01")}, &why));
        ScanParams p = params(700, 400);
        QVERIFY2(d.validate(p, &why), qPrintable(why));
        for (ScanParams q : {params(700, 399), params(801, 700), params(500, 600), params(700, 400, "fast"),
                             params(700, 400, "15.6 nm/min", 0.06), params(700, 400, "48 nm/min", 0.052),
                             params(700, 400, "48 nm/min", 0.06, 0.25), params(700, 400, "48 nm/min", 0.06, 2.1)})
            QVERIFY(!d.validate(q, &why));
        QVERIFY(std::abs(d.estimateScanSeconds(params(700, 400, "15.6 nm/min", 0.052)) - 1245) < 20);   // recorded
    }

    void connectAsksOnly() {
        Rig r;
        QJsonObject id;
        QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
        QVERIFY(id["initialised_before"].toBool());
        QCOMPARE(r.sent(), (QVector<QByteArray>{frame(0x11, "\x41")}));
        InstrumentStatus st;
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY(st.ready);
        QCOMPARE(st.wavelengthNm, 800.0);
        QCOMPARE(st.slitNm, 0.2);
        QVERIFY(!std::isfinite(st.reading));
        r.set("door_open", true);
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY(!st.ready && st.extra["door_open"].toBool());
        QCOMPARE(st.phase, QStringLiteral("Close the sample compartment"));
        QVERIFY(!r.d.gotoWavelength(500, &r.e));
        QCOMPARE(r.e, QStringLiteral("Close the sample compartment"));
        QCOMPARE(r.sent(), (QVector<QByteArray>{frame(0x11, "\x41")}));
    }

    void initialise() {
        Rig r;
        r.set("cold", true);
        r.set("door_open", true);
        QVERIFY2(r.connect(), qPrintable(r.e));   // connected, nothing sent but the status question, nothing done
        QVERIFY(!r.d.gotoWavelength(500, &r.e) && r.e.contains("not initialised"));
        QVERIFY(!r.d.gotoCell(2, &r.e) && r.e.contains("not initialised"));
        r.d.disconnect();
        QVERIFY(r.sent().isEmpty());
        // asked for: waits for the compartment, then runs
        r.d.setAllowInitialise(true);
        int steps = 0;
        bool asked = false;
        r.d.setInitProgress([&](int, int, const QString&) { ++steps; });
        r.d.setConnectStep([&](const QString& t) {
            if (t != "Close the sample compartment" || asked) return;
            asked = true;
            r.sim->setOption("door_open", false, nullptr);
        });
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY(asked && steps >= 5);
        // the recorded start-up, byte for byte
        QByteArray b;
        for (const QByteArray& f : r.sent()) b += f;
        QCOMPARE(b.toHex(), QByteArray("a520021141"
                                       "a5200114a5200117a52006130041010002a5200114a5200117a52006130041010002a520021141"
                                       "a520010ca520010ca520021141"
                                       "a5200305089da520020602a520020900a520020306" "a52003085000"));
        QVERIFY(std::abs(r.d.a0() - r.sim->offsetAt(800)) < 0.001);
    }

    void gotoAndRead() {
        Rig r;
        r.d.setConfirmed(Confirmed::only({}));
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY2(r.d.autoZero(&r.e), qPrintable(r.e));
        QVERIFY2(r.d.gotoWavelength(700, &r.e), qPrintable(r.e));
        InstrumentStatus st;
        QVERIFY2(r.d.status(&st, &r.e), qPrintable(r.e));   // the first status after a goto brings a reading
        QCOMPARE(st.wavelengthNm, 700.0);
        QVERIFY(std::abs(st.reading - (r.sim->offsetAt(700) - r.sim->offsetAt(800))) < 0.001);
        QByteArray b;
        for (const QByteArray& f : r.sent()) b += f;
        // zero as after a restart, goto 700 nm and a 2 s reading, as recorded
        QCOMPARE(b.toHex(), QByteArray("a520020602a520020306a5200305089d" "a52003085000"
                                       "a520020a01" "a5200102a520020305a52003058089" "a520020a01" "a5200308a000"));
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY(!std::isfinite(st.reading));
        // auto zero goes to 800 nm and comes back
        QVERIFY2(r.d.autoZero(&r.e), qPrintable(r.e));
        QVERIFY(r.d.status(&st, &r.e));
        QCOMPARE(st.wavelengthNm, 700.0);
        QVERIFY(r.d.applySettings({{"reading_s", "0.2"}}, nullptr, &r.e));
        QVERIFY2(r.d.readValue(&st, &r.e), qPrintable(r.e));
        QCOMPARE(r.sent().last(), h("a52003081000"));
        QVERIFY(!r.d.gotoWavelength(399, &r.e));
        r.set("door_open", true);
        QVERIFY(!r.d.readValue(&st, &r.e));
        QCOMPARE(r.e, QStringLiteral("Close the sample compartment"));
    }

    void scans() {
        Rig r(0.002);
        QVERIFY2(r.connect(), qPrintable(r.e));
        Spectrum s;
        QVERIFY2(r.scan(params(410, 405), &s), qPrintable(r.e));
        QByteArray b;
        for (const QByteArray& f : r.sent()) b += f;
        QCOMPARE(b.toHex(), QByteArray("a520020a01" "a5200102a520020304a5200305dc50" "a5200907e14fde503000fe01" "a5200305dc50"));
        QCOMPARE(s.size(), 85);
        QCOMPARE(s.x.first(), 410.0);
        QVERIFY(std::abs(s.x.last() - 404.96) < 1e-5);
        QCOMPARE(s.meta["zero"].toString(), QStringLiteral("none"));
        // across a filter change, with a baseline and a sample, both ordinates
        ScanParams p = params(560, 500, "48 nm/min", 0.08, 0.5);
        QVERIFY2(r.d.baseline(p, {}, r.stop, &r.e), qPrintable(r.e));
        QCOMPARE(r.d.baselineData().size(), 752);
        r.set("sample", true);
        QVERIFY2(r.scan(p, &s), qPrintable(r.e));
        QCOMPARE(s.meta["zero"].toString(), QStringLiteral("baseline"));
        QCOMPARE(s.meta["slit_nm"].toDouble(), 0.5);
        for (int i = 0; i < s.size(); i += 25) QVERIFY(std::abs(s.y[i] - r.sim->absorbanceAt(s.x[i])) < 0.005);
        p.ordinate = kPercentT;
        QVERIFY2(r.scan(p, &s), qPrintable(r.e));
        QCOMPARE(s.ordinate, kPercentT);
        QVERIFY(std::abs(s.y[500] - 100 * std::pow(10, -r.sim->absorbanceAt(s.x[500]))) < 0.5);
        // a baseline that does not cover the range is not used, and says so
        QVERIFY2(r.scan(params(570, 540), &s), qPrintable(r.e));
        QVERIFY(s.meta["note"].toString().contains("another range or slit"));
    }

    void middleOfTheInterval() {   // 1 nm per point on the side of a band: no shift by half a point
        Rig r(0.002);
        QVERIFY2(r.connect(), qPrintable(r.e));
        const ScanParams p = params(560, 480, "199.5 nm/min", 0.997);
        QString why;
        QVERIFY2(r.d.validate(p, &why), qPrintable(why));
        QVERIFY2(r.d.baseline(p, {}, r.stop, &r.e), qPrintable(r.e));
        r.set("sample", true);
        Spectrum s;
        QVERIFY2(r.scan(p, &s), qPrintable(r.e));
        double up = 0, down = 0;   // mean errors on the two sides of the band at 520 nm
        int n = 0, m = 0;
        for (int i = 0; i < s.size(); ++i) {
            const double d = s.y[i] - r.sim->absorbanceAt(s.x[i]);
            if (std::abs(s.x[i] - 498) < 8) down += d, ++n;
            if (std::abs(s.x[i] - 542) < 8) up += d, ++m;
        }
        QVERIFY2(std::abs(down / n) < 0.003 && std::abs(up / m) < 0.003, qPrintable(QString("%1 %2").arg(down / n).arg(up / m)));
    }

    void stopKeepsTheRunningPart() {   // without the stop command
        Rig r(0.002);
        r.d.setConfirmed(Confirmed::only({}));
        QVERIFY2(r.connect(), qPrintable(r.e));
        Spectrum s;
        QVERIFY(!r.scan(params(560, 540), &s, [&](int, int, const Spectrum&) { r.stop = true; }));
        QVERIFY2(r.e.startsWith("stopped after 168 of 335"), qPrintable(r.e));   // down to 550 nm
        QVERIFY(s.meta["stopped"].toBool());
        QCOMPARE(s.size(), 168);
        int scans = 0;
        for (const QByteArray& f : r.sent()) scans += f[3] == 0x07;
        QCOMPARE(scans, 1);
        r.stop = false;
        QVERIFY2(r.scan(params(410, 405), &s), qPrintable(r.e));
    }

    void doorDuringScan() {
        Rig r;
        QVERIFY2(r.connect(), qPrintable(r.e));
        Spectrum s;
        const auto open = [&](int, int, const Spectrum&) { r.sim->setOption("door_open", true, nullptr); };
        QVERIFY(!r.scan(params(560, 540), &s, open));
        QVERIFY2(r.e.startsWith("Close the sample compartment"), qPrintable(r.e));
        QVERIFY(s.isEmpty());
        QCOMPARE(r.sent().last()[3], char(0x07));   // nothing more was asked for
        r.set("door_open", false);
        QVERIFY2(r.scan(params(410, 405), &s), qPrintable(r.e));
        QCOMPARE(s.size(), 85);
    }

    void missingAndDisturbedData() {
        Rig r;
        QVERIFY2(r.connect(), qPrintable(r.e));
        Spectrum s;
        r.set("drop_frame", true);
        QVERIFY(!r.scan(params(410, 405), &s));
        QVERIFY2(r.e.startsWith("509 of 510 data arrived"), qPrintable(r.e));
        QVERIFY(s.isEmpty());
        InstrumentStatus st;
        r.set("drop_frame", true);
        QVERIFY(!r.d.readValue(&st, &r.e));
        QVERIFY(r.e.startsWith("159 of 160"));
        bool once = false;
        QVERIFY(!r.scan(params(410, 405), &s, [&](int, int, const Spectrum&) {
            if (!once) r.sim->setOption("garbage", true, nullptr);
            once = true;
        }));
        QVERIFY2(r.e.startsWith("The transfer was disturbed"), qPrintable(r.e));
        QVERIFY(s.isEmpty());
        r.set("garbage", true);   // when idle it does not matter
        QVERIFY2(r.scan(params(410, 405), &s), qPrintable(r.e));
    }

    void offAndLostCable() {
        Rig r;
        r.set("off", true);
        QVERIFY(!r.connect());
        QVERIFY(r.e.contains("does not answer"));
        r.set("off", false);
        QVERIFY2(r.connect(), qPrintable(r.e));
        Spectrum s;
        const auto off = [&](int, int, const Spectrum&) { r.sim->setOption("off", true, nullptr); };
        QVERIFY(!r.scan(params(600, 560), &s, off));   // the answers stop
        QVERIFY(s.isEmpty() && !r.e.isEmpty());
        Rig q;
        QVERIFY2(q.connect(), qPrintable(q.e));
        QVERIFY(!q.scan(params(600, 560), &s, [&](int, int, const Spectrum&) { q.io->setUnplugged(true); }));
        QVERIFY2(q.e.contains("connection was lost"), qPrintable(q.e));
        QVERIFY(s.isEmpty());
    }

    // ---- the gates

    void newDefault() {   // everything the instrument was seen to do is on, without a settings key
        const Confirmed c;
        for (const Capability& x : capabilityTable()) QVERIFY2(x.confirmed && c.has(x.key), x.key);
        QVERIFY(!c.has("test"));
        QCOMPARE(c.maxSpeed(), 1000);
        QCOMPARE(c.maxFrames(), kLongFrames);
        Gbc920Driver d;
        for (const char* yes : {"a5200102", "a520020900", "a520020901", "a520020400", "a520020401", "a5200305a5a562",
                                "a52006130041010002", "a520051201d20001"})
            QVERIFY2(d.checkCommand(h(yes), nullptr), yes);
        for (const char* no : {"a520030f0001", "a520020b00", "a520010e", "a520010d", "a520020a00", "a5300105", "a5200110",
                               "a520020302", "a520051201d20002", "a520051201050501", "a520020402",
                               "a520030552" /* cut */, "a5200305b824" /* 184 nm */, "a52003059ab0" /* 900.2 nm */})
            QVERIFY2(!d.checkCommand(h(no), nullptr), no);
        const Capabilities k = d.capabilities();
        QCOMPARE(k.minNm, 190.0);
        QCOMPARE(k.maxNm, 900.0);
        QCOMPARE(k.speeds.size(), 7);
        QString e;
        ScanParams p = params(900, 190, "500.9 nm/min", 0.104);
        QVERIFY2(d.validate(p, &e), qPrintable(e));
        p.endNm = 189;
        QVERIFY(!d.validate(p, &e));
    }

    void capabilities() {
        // refused in normal use, one by one, until confirmed
        const auto refused = [](const char* bytes, const QStringList& keys) {
            Gbc920Driver d;
            d.setConfirmed(Confirmed::only({}));
            const bool before = d.checkCommand(h(bytes), nullptr);
            d.setConfirmed(Confirmed::only(keys));
            return !before && d.checkCommand(h(bytes), nullptr);
        };
        QVERIFY(refused("a5200102", {"stop"}));
        QVERIFY(refused("a520020901", {"lamp"}));
        QVERIFY(refused("a5200305a5a562", {"a5"}));
        QVERIFY(refused("a520020401", {"mirror"}));
        QVERIFY(refused("a52006130041010002", {"cells"}));
        QVERIFY(refused("a520051201d20001", {"cells"}));
        // never, whatever is confirmed
        QStringList all;
        for (const Capability& c : capabilityTable()) all << c.key;
        Gbc920Driver d;
        d.setConfirmed(Confirmed::only(all));
        for (const char* no : {"a520030f0001", "a520020b00", "a520020b01", "a520010e", "a520010d", "a520020a00", "a5300105",
                               "a5200110", "a520020302" /* alone */, "a5200115", "a5200117", "a5200118", "a520051201d20002",
                               "a520051201050501", "a520020402"})
            QVERIFY2(!d.checkCommand(h(no), nullptr), no);
        // the window's choices
        Gbc920Driver only;
        only.setConfirmed(Confirmed::only({}));
        QCOMPARE(only.capabilities().defaultSpeed, QStringLiteral("48 nm/min"));
        QCOMPARE(Gbc920Driver().capabilities().defaultSpeed, QStringLiteral("199.5 nm/min"));   // an ordinary spectrum
        QCOMPARE(Gbc920Driver().capabilities().defaultStep, 0.997);
        QCOMPARE(Gbc920Driver().capabilities().defaultSlit, 2.0);
        for (const char* speed : {"", "199.5 nm/min"}) {   // a step left open: the default, not the first one of that speed
            ScanParams p;
            p.speed = speed;
            Gbc920Driver().fitParams(&p);
            QCOMPARE(p.stepNm, 0.997);
        }
        QCOMPARE(only.capabilities().minNm, 400.0);
        QCOMPARE(only.capabilities().maxNm, 800.0);
        QCOMPARE(only.capabilities().speeds, (QStringList{"48 nm/min", "15.6 nm/min"}));
        QCOMPARE(only.capabilities().steps, (QVector<double>{0.052, 0.06, 0.08}));
        QCOMPARE(d.capabilities().minNm, 190.0);
        QCOMPARE(d.capabilities().maxNm, 900.0);
        QCOMPARE(Confirmed::only({"range"}).minNm(), 400.0);   // the lamp is needed as well
        QCOMPARE(Confirmed::only({" stop ", "nonsense", "speeds:200", "lamp:3"}).maxSpeed(), 200);
        QVERIFY(!Confirmed::only({"lamp:3"}).has("lamp"));
        QCOMPARE(Confirmed::only({"speeds:9999"}).maxSpeed(), 1000);
        QVERIFY(!Confirmed::only({"speeds:x"}).has("speeds"));
        QVERIFY(!Confirmed::only({"speeds:1"}).maxSpeed());
        for (const Speed& x : speeds()) QVERIFY(x.code >= 2);
        // speeds by formula
        QCOMPARE(trueSpeed(48), 48.0);
        QVERIFY(std::abs(trueSpeed(16) - 15.6) < 0.01);
        QVERIFY(std::abs(trueSpeed(1000) - 1001.739) < 0.001);
        QVERIFY(std::abs(nmPerFrame(16) * 16 - 0.0520061) < 1e-6);
        QCOMPARE(trueSpeed(1), 0.0);
        // filters, lamp change
        const QList<int> f{filterFor(190), filterFor(275), filterFor(275.1), filterFor(350), filterFor(375.1), filterFor(550.1), filterFor(701)};
        QCOMPARE(f, (QList<int>{2, 2, 3, 3, 4, 5, 6}));
        // the settings key
        QTemporaryDir dir;
        {
            QSettings ini(dir.path() + "/s.ini", QSettings::IniFormat);
            ini.setValue("operators/names", "x");
        }
        QFile file(dir.path() + "/s.ini");
        QVERIFY(file.open(QIODevice::Append));
        file.write("\n[gbc920]\nconfirmed=stop, speeds:500\n");
        file.close();
        {
            WorkflowSettings w(dir.path() + "/s.ini");
            QVERIFY(labConfirmed().has("stop"));
            QCOMPARE(labConfirmed().maxSpeed(), 1000);   // a lower one from an earlier test takes nothing away
            QVERIFY(Gbc920Driver().capabilities().speeds.contains("500.9 nm/min"));
        }
        setLabConfirmed({});
        QVERIFY(labConfirmed().has("stop"));
    }

    void stopAtOnce() {
        for (bool ignored : {false, true}) {
            Rig r(0.01);
            r.d.setConfirmed(Confirmed::only({"stop"}));
            r.set("ignore_stop", ignored);
            QVERIFY2(r.connect(), qPrintable(r.e));
            Spectrum s;
            const bool whole = r.scan(params(540, 520), &s, [&](int, int, const Spectrum&) { r.stop = true; });
            QCOMPARE(whole, ignored);
            QVERIFY2(r.sent().contains(frame(0x02)), "02");
            if (ignored) {   // read to its end, as without this command
                QCOMPARE(s.size(), 335);
            } else {
                QVERIFY2(r.e.startsWith("stopped after"), qPrintable(r.e));
                QVERIFY(s.size() > 0 && s.size() < 300);
                QVERIFY(r.sent().last()[3] != char(0x05));   // no way back after Stop
            }
            r.stop = false;
            QVERIFY2(r.scan(params(410, 405), &s), qPrintable(r.e));
            QCOMPARE(s.size(), 85);
        }
    }

    void blankAtTheLampChange() {
        Blank b, n;
        b.valid = n.valid = true;
        b.instrument = n.instrument = "gbc920";
        b.params = params(400, 300);   // 0.06 nm
        n.params = b.params;
        n.nms = {349.95};
        QVERIFY(blankMisfit(b, n).contains("other lamp"));
        n.nms = {349.5};
        QCOMPARE(blankMisfit(b, n), QString());
        b.params = n.params = params(400, 349.5);
        QVERIFY(blankMisfit(b, n).contains("other lamp"));
    }

    void nothingMovesWithTheCompartmentOpen() {
        {   // disconnecting: the lamp goes off, its mirror stays
            Rig r;
            QVERIFY2(r.connect(), qPrintable(r.e));
            QVERIFY2(r.d.gotoWavelength(300, &r.e), qPrintable(r.e));
            r.set("door_open", true);
            const int n = r.sent().size();
            r.d.disconnect();
            const auto after = r.sent().mid(n);
            QVERIFY(after.contains(frame(0x09, QByteArray(1, 0))));
            QVERIFY(!after.contains(frame(0x04, QByteArray(1, 0))));
        }
        {   // opened during the initialisation: it waits before it goes to 800 nm
            Rig r;
            r.set("cold", true);
            QVERIFY2(r.connect(), qPrintable(r.e));
            r.d.setAllowInitialise(true);
            r.d.setInitProgress([&](int s, int, const QString&) { if (s > 60) r.sim->setOption("door_open", true, nullptr); });
            std::thread t([&] { std::this_thread::sleep_for(std::chrono::seconds(5)); r.cancel = true; });
            QVERIFY(!r.connect());
            t.join();
            const auto all = r.sent();
            for (const QByteArray& f : all) QVERIFY(f[3] != char(0x05));
            QVERIFY(all.last() == frame(0x09, QByteArray(1, 0)));   // the lamp goes off
        }
    }

    void ultraviolet() {
        Rig r;
        const Confirmed uv({"range", "filters", "lamp", "mirror", "speeds"});
        r.d.setConfirmed(uv);
        QVERIFY2(r.connect(), qPrintable(r.e));
        Spectrum s;
        QVERIFY2(r.scan(params(400, 200, "500.9 nm/min", 0.104), &s), qPrintable(r.e));
        QVERIFY(std::abs(s.x.last() - 200) < 0.11);
        QByteArray order;
        for (const QByteArray& f : r.sent())
            if (f[3] == 0x03 || f[3] == 0x04 || f[3] == 0x09 || f[3] == 0x07) order += f.mid(3, f[3] == 0x07 ? 1 : 2).toHex() + " ";
        // the lamp first (it stays on for the whole scan), the mirror at 350 nm, filters at 375, 350 and 275 nm; and back
        QCOMPARE(order, QByteArray("0901 0304 07 0303 07 0401 07 0302 07 0400 0304 "));
        InstrumentStatus st;
        QVERIFY2(r.d.gotoWavelength(500, &r.e), qPrintable(r.e));   // not needed any more
        QCOMPARE(r.d.status(&st, &r.e), true);
        QVERIFY(!st.extra["d2_lamp"].toBool() && !st.extra["d2_mirror"].toBool());
        QVERIFY2(r.d.gotoWavelength(250, &r.e), qPrintable(r.e));
        QVERIFY2(r.d.autoZero(&r.e), qPrintable(r.e));
        QVERIFY(r.d.status(&st, &r.e));
        QCOMPARE(st.wavelengthNm, 250.0);
        QVERIFY(st.extra["d2_mirror"].toBool());
        // a mirror left there is noticed when it cannot be moved back
        r.d.setConfirmed(Confirmed::only({}));
        QVERIFY(!r.scan(params(410, 405), &s));
        QVERIFY2(r.e.contains("source mirror"), qPrintable(r.e));

        Rig q;
        q.d.setConfirmed(uv);
        QVERIFY2(q.connect(), qPrintable(q.e));
        q.set("lamp_fails", true);
        QVERIFY(!q.d.gotoWavelength(300, &q.e));
        QCOMPARE(q.e, QStringLiteral("The deuterium lamp did not light."));
        QCOMPARE(q.sent().last(), h("a520020900"));   // switched off again
        QVERIFY2(q.d.gotoWavelength(500, &q.e), qPrintable(q.e));
    }

    void cellChanger() {
        Rig r;
        r.d.setConfirmed(Confirmed::only({}));
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY(!r.d.gotoCell(2, &r.e));
        QVERIFY(r.sent().isEmpty());
        r.d.setConfirmed(Confirmed::only({"cells"}));
        QVERIFY2(r.d.gotoCell(3, &r.e), qPrintable(r.e));
        QCOMPARE(r.d.cell(), 3);
        QVERIFY2(r.d.gotoCell(2, &r.e), qPrintable(r.e));
        QByteArray b;
        for (const QByteArray& f : r.sent()) b += f;
        QCOMPARE(b.toHex(), QByteArray("a520021141" "a52006130041010002" "a520021141" "a520051201a40101" "a520021141"
                                       "a520051200d20001" "a520021141"));
        QJsonObject now;
        QVERIFY(r.d.applySettings({{"cell_holder", "standard"}}, &now, &r.e));
        QCOMPARE(r.d.cell(), 0);   // home again first
        QCOMPARE(cellPosition("standard", 6), 1280);
        QVERIFY(!r.d.gotoCell(7, &r.e));
        // moved by something else: a reading is refused, and the next cell is counted from home again
        QVERIFY2(r.d.gotoCell(2, &r.e), qPrintable(r.e));
        InstrumentStatus st;
        QVERIFY2(r.d.readValue(&st, &r.e), qPrintable(r.e));
        r.sim->inject(changerMove(30).mid(3));
        QTest::qWait(100);
        QVERIFY(!r.d.readValue(&st, &r.e));
        QCOMPARE(r.e, QStringLiteral("The cell changer is not at cell 2 any more. Repeat the measurement."));
        r.sim->inject(changerMove(30).mid(3));
        QTest::qWait(100);
        QVERIFY2(r.d.gotoCell(2, &r.e), qPrintable(r.e));
        QCOMPARE(r.sent().mid(r.sent().size() - 5), (QVector<QByteArray>{frame(0x11, "\x41"), h("a52006130041010002"),
                 frame(0x11, "\x41"), changerMove(cellPosition("standard", 2)), frame(0x11, "\x41")}));
        // Stop before it moves: it stays
        r.d.applySettings({{"cell_holder", "thermostatted"}}, nullptr, &r.e);
        r.cancel = true;
        QVERIFY(!r.d.gotoCell(6, &r.e));
        QCOMPARE(r.e, QStringLiteral("stopped"));
        r.cancel = false;
        QCOMPARE(r.d.cell(), 0);
        QVERIFY(!r.sent().last().contains(QByteArray("\x13", 1)) && r.sent().last() == frame(0x11, "\x41"));
        r.d.applySettings({{"cell_holder", "standard"}}, nullptr, &r.e);
        QVERIFY(r.sim->setOption("changer", "jammed", nullptr));
        QVERIFY(!r.d.gotoCell(6, &r.e));
        QCOMPARE(r.sent().last(), h("a5200114"));   // halted
        QCOMPARE(r.d.cell(), 0);
        QVERIFY(r.sim->setOption("changer", "stuck", nullptr));
        QVERIFY(!r.d.gotoCell(6, &r.e));
        QVERIFY(r.sim->setOption("changer", "absent", nullptr));
        QVERIFY(!r.d.gotoCell(1, &r.e));
        QCOMPARE(r.e, QStringLiteral("No cell changer is fitted."));
    }

    void littleLight() {   // 100 counts at 900 nm, as measured
        Rig r;
        QVERIFY2(r.connect(), qPrintable(r.e));
        Spectrum s;
        QVERIFY2(r.scan(params(900, 780, "500.9 nm/min", 0.104), &s), qPrintable(r.e));
        QVERIFY2(QRegularExpression("^little light between 8[5-6]\\d and 900 nm").match(s.meta["warning"].toString()).hasMatch(),
                 qPrintable(s.meta["warning"].toString()));
        QVERIFY2(r.scan(params(800, 500, "500.9 nm/min", 0.104), &s), qPrintable(r.e));
        QVERIFY(!s.meta.contains("warning"));
    }

    void changerTooEarly() {   // the start-up drives the accessory only if it is the recorded one, and waits for it
        for (const char* state : {"absent", "jammed"}) {
            Rig r;
            r.set("cold", true);
            QVERIFY(r.sim->setOption("changer", state, nullptr));
            if (state == QByteArray("jammed")) r.sim->inject(changerMove(210).mid(3));
            r.d.setAllowInitialise(true);
            QVERIFY(!r.connect());
            QVERIFY2(!r.sent().contains(frame(0x0C)), state);
            if (state == QByteArray("absent")) QCOMPARE(r.sent(), (QVector<QByteArray>{frame(0x11, "\x41")}));
        }
    }

    void lampLeftOn() {
        const auto lit = [](Rig& r) {
            InstrumentStatus st;
            return r.d.status(&st, &r.e) && (st.extra["d2_lamp"].toBool() || st.extra["d2_mirror"].toBool());
        };
        // at the end of the connection, also while the program is being closed
        Rig r;
        r.d.setConfirmed(Confirmed::only({"range", "filters", "lamp", "mirror"}));
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY2(r.d.gotoWavelength(300, &r.e), qPrintable(r.e));
        QVERIFY(lit(r));
        r.cancel = true;
        r.d.disconnect();
        QVERIFY(!lit(r));
        // by the next connection, if the program was ended before
        Rig q;
        QVERIFY2(q.connect(), qPrintable(q.e));
        q.sim->inject(QByteArray("\x09\x01", 2));
        QTest::qWait(100);
        QVERIFY2(q.connect(), qPrintable(q.e));
        QCOMPARE(q.sent(), (QVector<QByteArray>{frame(0x09, QByteArray(1, 0))}));
        QVERIFY(!lit(q));
        // the mirror goes back also if the ultraviolet as a whole is not confirmed
        Rig m;
        m.d.setConfirmed(Confirmed::only({"mirror"}));
        QVERIFY2(m.connect(), qPrintable(m.e));
        m.sim->inject(QByteArray("\x04\x01", 2));
        QTest::qWait(100);
        QVERIFY2(m.connect(), qPrintable(m.e));
        QVERIFY2(m.d.gotoWavelength(500, &m.e), qPrintable(m.e));
        QVERIFY(m.sent().contains(frame(0x04, QByteArray(1, 0))) && !lit(m));
    }

    void lampOffWithoutTheMirror() {   // the mirror does not go back: the lamp goes out all the same
        Rig r;
        r.d.setConfirmed(Confirmed::only({"range", "filters", "lamp", "mirror"}));
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY2(r.d.gotoWavelength(300, &r.e), qPrintable(r.e));
        QVERIFY(r.sim->setOption("mirror_stuck", true, nullptr));
        r.d.disconnect();
        QCOMPARE(r.sent().last(), frame(0x09, QByteArray(1, 0)));
        // connecting moves nothing: only the lamp
        const int n = r.sent().size();
        r.sim->inject(QByteArray("\x09\x01", 2));
        QTest::qWait(100);
        QVERIFY2(r.connect(), qPrintable(r.e));
        QCOMPARE(r.sent().mid(n), (QVector<QByteArray>{frame(0x09, QByteArray(1, 0))}));
        // the plan names lamp and mirror
        const QString plan = r.d.scanPlan(params(400, 300)).join("\n");
        QVERIFY(plan.contains("A5 20 02 09 01") && plan.contains("A5 20 02 04 01") && plan.contains("A5 20 02 04 00"));
    }

    void stepsOfTheInitialisation() {   // as the instrument reports them, each once and in this order
        Rig r;
        r.sim->setTimeScale(0.04);
        r.set("cold", true);
        r.d.setAllowInitialise(true);
        QStringList steps;
        int last = -1;
        bool back = false, total = true;
        r.d.setInitProgress([&](int done, int of, const QString& t) {
            if (!t.isEmpty()) steps << t;
            back |= done < last;
            total &= of == kInitSeconds && (done < of || t.startsWith("Zero"));   // at the end only when it is
            last = done;
        });
        QVERIFY2(r.connect(), qPrintable(r.e));
        QCOMPARE(steps, (QStringList{"Cell changer at the first position", "Deuterium lamp on",
                                     "First run: wavelength drive and filter wheel at zero", "First run: slit at 0.2 nm",
                                     "First run: deuterium lamp in the beam", "First run finished",
                                     "Second run: wavelength drive and filter wheel at zero", "Second run: slit at 0.2 nm",
                                     "Second run: deuterium lamp in the beam", "Second run finished", "Deuterium lamp off",
                                     "Wavelength 800 nm, slit 0.2 nm", "Zero at 800 nm read"}));
        QVERIFY(!back && total);
        QCOMPARE(last, kInitSeconds);
    }
    void stepsOnlyWhenReported() {
        InitSteps s;
        Status st;
        st.grating = 5;
        QVERIFY(s.feed(st).isEmpty());   // no lamp yet
        QCOMPARE(s.seconds(500), 0);
        st.d2Lamp = st.uninitialised = true;
        st.queued = 2;
        st.filter = 5;
        st.slit = 20;
        st.pos = position(625);
        QCOMPARE(s.feed(st), QStringList{"Deuterium lamp on"});
        QVERIFY(s.feed(st).isEmpty());
        QCOMPARE(s.seconds(10), 13);
        QCOMPARE(s.seconds(500), 53);    // slower than usual: it waits below the next step, no step by the clock
        st.queued = 1;                   // a program that joins in the second run
        QCOMPARE(s.feed(st), QStringList{"First run finished"});
        QCOMPARE(s.seconds(0), 98);
    }

    void aScanEndsJustBeyondAChange() {   // its last points are measured with the lamp and filter of their own range
        for (const auto& [from, to] : {qMakePair(400.0, 349.7), qMakePair(600.0, 549.7), qMakePair(300.0, 274.7)}) {
            const Interval* iv = findInterval(findSpeed("48 nm/min")->code, 0.06);
            QVERIFY(iv);
            const auto parts = planScan(from, to, *iv);
            int points = 0;
            for (const Part& p : parts) {
                points += p.points;
                QVERIFY(p.frames >= 8 * iv->frames && p.frames >= p.points * iv->frames);   // never a shorter part than recorded
                const double last = from - (p.first + p.points - 1) * iv->nm;
                QVERIFY(from - p.first * iv->nm <= kLampChangeNm || last + iv->nm > kLampChangeNm);
                QVERIFY2(p.filter == filterFor(last + iv->nm), qPrintable(QStringLiteral("%1 to %2: %3").arg(from).arg(to).arg(last)));
            }
            QCOMPARE(points, scanPoints(from, to, *iv));
        }
    }
    void noPartIsShifted() {   // every part begins where the one before ends, at its own first point: every start, fine and coarse steps
        for (const Interval& iv : intervals())
            for (double from = 780; from > 380; from -= 7.3)
                for (double to : {200.0, 274.6, 349.8, 374.7, 549.6}) {
                    if (to > from - 1) continue;
                    const auto parts = planScan(from, to, iv);
                    for (int i = 1; i < parts.size(); ++i) {
                        const Part& p = parts[i];
                        QCOMPARE(p.high, parts[i - 1].low);
                        QVERIFY2(p.high >= p.pos && p.low < p.high && (i == parts.size() - 1 || p.frames == p.points * iv.frames),
                                 qPrintable(QStringLiteral("%1 to %2, step %3, part %4: %5 to %6, first point %7").arg(from).arg(to).arg(iv.nm).arg(i + 1).arg(p.high).arg(p.low).arg(p.pos)));
                    }
                }
    }
    void aReadingAfterReconnectingInTheUv() {   // disconnect puts the lamp out; the reading lights it again
        Rig r;
        r.d.setConfirmed(Confirmed::everything());
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY2(r.d.gotoWavelength(300, &r.e), qPrintable(r.e));
        InstrumentStatus a, b;
        QVERIFY2(r.d.readValue(&a, &r.e), qPrintable(r.e));
        r.d.disconnect();
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY2(r.d.readValue(&b, &r.e), qPrintable(r.e));
        QCOMPARE(b.wavelengthNm, 300.0);
        QCOMPARE(r.sent().count(frame(0x09, "\x01")), 2);
        QCOMPARE(r.sent().count(frame(0x04, "\x01")), 2);
    }
    void aBaselineWithAnotherSlit() {   // not used for a reading or a scan
        Rig r;
        QVERIFY2(r.connect(), qPrintable(r.e));
        ScanParams p = params(600, 560);
        p.slitNm = 2;
        QVERIFY2(r.d.baseline(p, {}, r.stop, &r.e), qPrintable(r.e));
        p.slitNm = 1;
        QVERIFY2(r.d.prepareReading(p, &r.e) && r.d.gotoWavelength(580, &r.e), qPrintable(r.e));
        InstrumentStatus st;
        QVERIFY2(r.d.readValue(&st, &r.e), qPrintable(r.e));
        QVERIFY(st.extra["zero"].toString() != "baseline");
        Spectrum s;
        QVERIFY2(r.d.scan(p, &s, {}, r.stop, &r.e), qPrintable(r.e));
        QVERIFY(s.meta["zero"].toString() != "baseline");
    }
    void aNewZeroDoesNotShiftAScansBlank() {   // the blank is kept without any zero
        Rig r;
        QVERIFY2(r.connect(), qPrintable(r.e));
        const ScanParams p = params(600, 560);
        QVERIFY2(r.d.baseline(p, {}, r.stop, &r.e), qPrintable(r.e));
        const Spectrum blank = r.d.baselineData();
        Spectrum a, b;
        QVERIFY2(r.d.scan(p, &a, {}, r.stop, &r.e), qPrintable(r.e));
        r.set("concentration", 2.0);   // something else is in the beam for the new zero
        r.d.disconnect();
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY2(r.d.autoZero(&r.e), qPrintable(r.e));
        r.set("concentration", 1.0);
        r.d.setBaselineData(blank);
        QVERIFY2(r.d.scan(p, &b, {}, r.stop, &r.e), qPrintable(r.e));
        QCOMPARE(b.meta["zero"].toString(), QString("baseline"));
        QVERIFY(std::abs(a.y[a.y.size() / 2] - b.y[b.y.size() / 2]) < 0.003);
    }
    void stopWhileTheLampLights() {   // the lamp goes off when it has finished lighting, not in between
        Rig r;
        r.d.setConfirmed(Confirmed::everything());
        QVERIFY2(r.connect(), qPrintable(r.e));
        r.sim->setTimeScale(1);
        r.d.setConnectStep([&](const QString& t) { if (t.startsWith("lighting")) r.cancel = true; });
        QElapsedTimer t;
        t.start();
        QVERIFY(!r.d.gotoWavelength(300, &r.e));
        QCOMPARE(r.e, QString("stopped"));
        QVERIFY2(t.elapsed() >= 500, qPrintable(QString::number(t.elapsed())));   // it lights for 0.5 s
        QCOMPARE(r.sent().last(), frame(0x09, QByteArray(1, 0)));
        InstrumentStatus st;
        r.cancel = false;
        QVERIFY2(r.d.status(&st, &r.e), qPrintable(r.e));
        QVERIFY(!r.d.lampMayBeOn());
    }

    void changerAwayAtTheStart() {   // it is brought home first, and that counts, not the answer from on the way
        Rig r;
        r.sim->inject(changerMove(210).mid(3));
        QVERIFY2(r.connect(), qPrintable(r.e));
        QTest::qWait(100);
        r.set("cold", true);
        r.d.setAllowInitialise(true);
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY(r.sent().contains(frame(0x0C)));
    }

    void a5BeforeItMoves() {
        Rig r;
        r.d.setConfirmed(Confirmed::only({}));
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY(!r.d.gotoWavelength(501.06, &r.e));
        QVERIFY(!r.scan(params(501.06, 490), nullptr));
        QVERIFY2(r.e.contains("not yet tried"), qPrintable(r.e));
        QVERIFY(r.sent().isEmpty());
        r.d.setConfirmed(Confirmed::only({"a5"}));
        QVERIFY2(r.d.gotoWavelength(501.06, &r.e), qPrintable(r.e));
        QString why;   // the usual ranges are not concerned
        for (const auto& sp : {qMakePair("48 nm/min", 0.06), qMakePair("48 nm/min", 0.08), qMakePair("15.6 nm/min", 0.052)})
            for (const auto& range : {qMakePair(800, 400), qMakePair(700, 400), qMakePair(600, 400), qMakePair(800, 500)})
                QVERIFY2(Gbc920Driver().validate(params(range.first, range.second, sp.first, sp.second), &why), qPrintable(why));
    }

    void doorForAMoment() {   // open and closed again within one read
        Rig r;
        QVERIFY2(r.connect(), qPrintable(r.e));
        Spectrum s;
        bool once = false;
        QVERIFY(!r.scan(params(600, 560), &s, [&](int, int, const Spectrum&) {
            if (once) return;
            once = true;
            QByteArray open(26, 0), shut(26, 0);
            for (QByteArray* f : {&open, &shut}) {
                (*f)[0] = 25;
                (*f)[1] = 'S';
                (*f)[11] = 1;
            }
            open[10] = 1;
            r.sim->reply(open + shut);
        }));
        QVERIFY2(r.e.contains("was open"), qPrintable(r.e));
        QVERIFY(s.isEmpty());
    }

    void recordingAfterAStop() {   // the data of the next scan do not complete the one before
        const QByteArray ask = frame(0x07, h("7062885830000600")), at = frame(0x05, u16(position(500)));
        QByteArray data;
        for (int i = 0; i < 6; ++i) data += h("054310271027");
        QByteArray rest(26, 0);
        rest[0] = 25;
        rest[1] = 'S';
        for (bool stop : {true, false}) {
            QVector<RecordedChunk> c;
            const auto add = [&](bool pc, const QByteArray& b) { RecordedChunk k; k.fromPc = pc; k.bytes = b; c.append(k); };
            add(true, at + ask);
            add(false, data.left(18));
            if (stop) add(true, frame(0x02));
            else add(false, rest + rest);
            add(true, ask);
            add(false, data);
            QVector<Spectrum> v;
            const QJsonObject o = analyzeRecording("gbc920", c, &v);
            QCOMPARE(v.size(), 1);
            QCOMPARE(o["unfinished_transfers"].toInt(), 1);
        }
    }

    // ---- the instrument test

    void stopNeedsData() {   // no data at all is no proof of the stop
        Rig r(0.02);
        GbcTest t(r.io.get(), "x", {}, {});
        QVERIFY(t.handle({{"cmd", "step"}, {"n", 0}})["passed"].toBool());
        QVERIFY(r.sim->setOption("no_data", true, nullptr));
        QVERIFY(!t.handle({{"cmd", "step"}, {"n", 1}})["passed"].toBool());
        QVERIFY(!r.sent().contains(frame(0x02)));
    }

    void wayBackShown() {   // step 9 with nothing to switch back confirms nothing
        Rig r(0.02);
        GbcTest t(r.io.get(), "x", {}, {});
        for (int n : {0, 9, 5, 6}) QVERIFY(t.handle({{"cmd", "step"}, {"n", n}, {"go", true}})["passed"].toBool());
        QVERIFY(!t.confirmedKeys().contains("lamp") && !t.confirmedKeys().contains("mirror"));
        QVERIFY(t.handle({{"cmd", "step"}, {"n", 9}, {"go", true}})["passed"].toBool());
        QVERIFY(t.confirmedKeys().contains("lamp") && t.confirmedKeys().contains("mirror"));
    }

    void interruptedLongPart() {   // 150 s of data are waited for, then the lamp goes off
        Rig r(0.02);
        std::atomic_bool cut{false};
        GbcTest t(r.io.get(), "x", {}, [&](const QJsonObject& o) {
            if (o["what"].toString().startsWith("scan,")) cut = true;
        });
        for (int n : {0, 5}) QVERIFY(t.handle({{"cmd", "step"}, {"n", n}, {"go", true}})["passed"].toBool());
        std::thread later([&] {
            while (!cut) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            GbcTest::interrupt();
        });
        const QJsonObject o = t.handle({{"cmd", "step"}, {"n", 11}, {"go", true}});
        later.join();
        GbcTest::clearInterrupt();
        QCOMPARE(o["error"].toString(), QStringLiteral("interrupted"));
        QVERIFY(o["after"].toObject()["at_rest"].toBool() && !o["after"].toObject()["d2_lamp"].toBool());
    }

    void interruptedInit() {
        Rig r(0.02);
        r.set("cold", true);
        GbcTest t(r.io.get(), "x", {}, [&](const QJsonObject& o) {
            if (o["text"].toString() == "Initialising") GbcTest::interrupt();
        });
        QVERIFY(!t.handle({{"cmd", "init"}, {"go", true}})["ok"].toBool());
        GbcTest::clearInterrupt();
        QVERIFY(t.blocked());
        QTest::qWait(4500);   // it goes on by itself, and the lamp stays on
        QVERIFY(!t.handle({{"cmd", "status"}})["normal"].toBool());
        QVERIFY(t.handle({{"cmd", "rest"}, {"go", true}})["ok"].toBool());
        QVERIFY(t.handle({{"cmd", "status"}})["normal"].toBool());
    }

    void interruptedStep() {
        Rig r(0.02);
        QTemporaryDir dir;
        const QString file = dir.path() + "/r.json";
        bool cut = false;
        GbcTest t(r.io.get(), "x", file, [&](const QJsonObject& o) {
            if (cut && o["what"].toString().startsWith("go to 300")) GbcTest::interrupt();
        });
        const auto go = [&](int n) { return t.handle({{"cmd", "step"}, {"n", n}, {"go", true}}); };
        QVERIFY(go(0)["passed"].toBool() && go(5)["passed"].toBool());
        cut = true;
        const QJsonObject o = go(6);
        GbcTest::clearInterrupt();
        QVERIFY(!o["passed"].toBool());
        QCOMPARE(o["error"].toString(), QStringLiteral("interrupted"));
        const QJsonObject after = o["after"].toObject();   // mirror and lamp are back, although step 6 has not passed
        QVERIFY(after["at_rest"].toBool() && !after["d2_lamp"].toBool() && !after["d2_mirror"].toBool());
        // a program ended in the middle of a step: the next one knows it, and keeps to it while the lamp is on
        QVERIFY(t.handle({{"cmd", "status"}})["normal"].toBool());
        bool checked = false;
        GbcTest dies(r.io.get(), "x", file, [&](const QJsonObject& e) {
            if (e["event"] != "send" || checked) return;
            checked = true;
            QVERIFY(GbcTest(r.io.get(), "x", file, {}).blocked());
        });
        QVERIFY(dies.handle({{"cmd", "step"}, {"n", 5}, {"go", true}})["passed"].toBool() && checked);
        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QJsonObject kept = QJsonDocument::fromJson(f.readAll()).object();
        kept["blocked"] = true;
        f.resize(0);
        f.seek(0);
        f.write(QJsonDocument(kept).toJson());
        f.close();
        GbcTest next(r.io.get(), "x", file, {});
        QVERIFY(!next.handle({{"cmd", "status"}})["normal"].toBool());
        QVERIFY(next.blocked());
        QVERIFY(next.handle({{"cmd", "rest"}, {"go", true}})["ok"].toBool());
        QVERIFY(next.handle({{"cmd", "status"}})["normal"].toBool());
        QVERIFY(!next.blocked());
    }

    void testLines() {
        QCOMPARE(GbcTest::parseLine("step 4 go"), (QJsonObject{{"cmd", "step"}, {"n", 4}, {"go", true}}));
        QCOMPARE(GbcTest::parseLine("{\"cmd\":\"next\"}"), (QJsonObject{{"cmd", "next"}}));
        QCOMPARE(GbcTest::parseLine("step 13 go holder=standard")["holder"].toString(), QStringLiteral("standard"));
        Rig r(0.02);
        GbcTest t(r.io.get(), "x", {}, {});
        QVERIFY(!t.handle(GbcTest::parseLine("jump 4"))["ok"].toBool());
        QVERIFY(!t.handle(GbcTest::parseLine("step 4 now"))["ok"].toBool());
        QVERIFY(t.handle({{"cmd", "list"}})["ok"].toBool());
        QVERIFY(!t.handle({{"cmd", "step"}, {"n", 2}, {"go", true}})["ok"].toBool());   // step 0 first
        QVERIFY(r.sim->received().isEmpty());
        QVERIFY(t.handle({{"cmd", "next"}})["passed"].toBool());
        QVector<QByteArray> first;
        for (const QByteArray& f : r.sent()) first << f;
        QCOMPARE(first, (QVector<QByteArray>{frame(0x0D), frame(0x11, "\x41")}));   // nothing but questions
        QVERIFY(r.sim->received().startsWith(frame(0x01)));
        const int n = r.sim->received().size();
        QVERIFY(t.handle({{"cmd", "step"}, {"n", 4}})["error"].toString().contains("go"));
        QCOMPARE(r.sim->received().size(), n);
    }

    void cells() {   // every cell, and the light across the holder in small moves
        Rig r(0.02);
        QVector<QJsonObject> lines;
        GbcTest t(r.io.get(), "x", {}, [&](const QJsonObject& o) { lines << o; });
        const auto step = [&](int n, const QJsonObject& more = {}) {
            QJsonObject q{{"cmd", "step"}, {"n", n}, {"go", true}};
            for (auto it = more.begin(); it != more.end(); ++it) q[it.key()] = it.value();
            return t.handle(q);
        };
        QVERIFY(step(0)["passed"].toBool());
        QVERIFY(!step(15)["ok"].toBool());                    // step 12 first
        QVERIFY(step(12)["passed"].toBool());
        QVERIFY(!t.handle({{"cmd", "step"}, {"n", 15}})["ok"].toBool());   // not without go
        r.sim->setOption("blocked_cell", 4, nullptr);
        QJsonObject f = step(15);
        QVERIFY2(f["passed"].toBool(), QJsonDocument(f).toJson().constData());
        f = f["found"].toObject();
        QCOMPARE(f["little_light_at"].toArray(), (QJsonArray{4}));
        QCOMPARE(f["cells"].toArray().size(), 6);
        QCOMPARE(f["cells"].toArray()[5].toObject()["steps_from_home"].toInt(), 1050);
        QVERIFY(f["home_after_the_same_steps"].toBool());
        QVERIFY(lines.last()["event"] == "table" || std::any_of(lines.begin(), lines.end(), [](const QJsonObject& o) { return o["event"] == "table"; }));
        r.sim->setOption("blocked_cell", 0, nullptr);
        f = step(16)["found"].toObject();
        QVERIFY2(std::abs(f["spacing"].toDouble() - 210) < 2, QJsonDocument(f).toJson().constData());
        r.sim->setOption("cell_spacing", 255.9, nullptr);      // the other holder: seen in both
        f = step(16)["found"].toObject();
        QVERIFY2(std::abs(f["spacing"].toDouble() - 255.9) < 5, QJsonDocument(f).toJson().constData());
        QCOMPARE(f["points"].toArray().last().toArray()[0].toInt(), 1050);   // not beyond the chosen holder's last cell
        QVERIFY(step(15)["found"].toObject()["little_light_at"].toArray().size() >= 2);
        QCOMPARE(step(15, {{"holder", "standard"}})["found"].toObject()["little_light_at"].toArray().size(), 0);
        QVERIFY(!step(15, {{"holder", "other"}})["ok"].toBool());
        QVERIFY(t.handle({{"cmd", "status"}})["normal"].toBool());
    }

    void rehearsal() {   // all steps, in order
        Rig r(0.02);
        QTemporaryDir dir;
        int announced = 0;
        QVector<QJsonObject> lines;
        const auto emitLine = [&](const QJsonObject& o) {
            lines << o;
            announced += o["event"] == "send";
        };
        GbcTest t(r.io.get(), "x", dir.path() + "/r.json", emitLine);
        for (int n = 0; n <= 14; ++n) {
            const QJsonObject o = t.handle({{"cmd", "next"}, {"go", true}});
            QVERIFY2(o["ok"].toBool() && o["passed"].toBool(), QJsonDocument(o).toJson().constData());
            QCOMPARE(o["n"].toInt(), n);
        }
        QVERIFY(t.handle({{"cmd", "next"}})["done"].toBool());
        QCOMPARE(t.settingsLine(), QStringLiteral("confirmed=a5, stop, filters, lamp, mirror, range, long_parts, cells, speeds"));
        const QJsonObject st = t.handle({{"cmd", "status"}});
        QVERIFY(st["normal"].toBool());
        QCOMPARE(st["status"].toObject()["nm"].toDouble(), 500.0);
        QVERIFY(!st["status"].toObject()["d2_lamp"].toBool() && !st["status"].toObject()["d2_mirror"].toBool());
        // never sent
        for (const QByteArray& f : r.sent()) QVERIFY(!QByteArray("\x0f\x0b\x0e\x10\x15\x16\x17\x18").contains(f[3]) && f[1] == 0x20);
        QVERIFY(announced > 30);
        // the results are kept, for the same port only
        GbcTest again(r.io.get(), "x", dir.path() + "/r.json", {}), other(r.io.get(), "y", dir.path() + "/r.json", {});
        QCOMPARE(again.settingsLine(), t.settingsLine());
        QVERIFY(other.settingsLine().isEmpty());
        QCOMPARE(Confirmed(t.confirmedKeys()).minNm(), 190.0);
    }

    void unexpected_data() {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QVariant>("value");
        QTest::addColumn<int>("step");        // that must fail
        QTest::addColumn<QByteArray>("last"); // the last command after it
        QTest::newRow("no stop, reading") << "ignore_stop" << QVariant(true) << 1 << QByteArray("a5200102");
        QTest::newRow("no lamp") << "lamp_fails" << QVariant(true) << 5 << QByteArray("a520020900");
        QTest::newRow("a5") << "single_a5" << QVariant(true) << 3 << QByteArray();
        QTest::newRow("jammed") << "changer" << QVariant("jammed") << 13 << QByteArray("a5200114");
        QTest::newRow("stuck") << "changer" << QVariant("stuck") << 13 << QByteArray();
        QTest::newRow("absent") << "changer" << QVariant("absent") << 12 << QByteArray("a520021141");
        QTest::newRow("too fast") << "max_speed" << QVariant(200) << 10 << QByteArray();
        QTest::newRow("door") << "door_open" << QVariant(true) << 4 << QByteArray();
        QTest::newRow("off") << "off" << QVariant(true) << 4 << QByteArray();
    }
    void unexpected() {
        QFETCH(QString, key);
        QFETCH(QVariant, value);
        QFETCH(int, step);
        QFETCH(QByteArray, last);
        Rig r(0.02);
        GbcTest t(r.io.get(), "x", {}, {});
        const auto go = [&](int n) { return t.handle({{"cmd", "step"}, {"n", n}, {"go", true}}); };
        QVERIFY(go(0)["passed"].toBool());
        if (step == 13) QVERIFY(go(12)["passed"].toBool());
        QVERIFY(r.sim->setOption(key, QJsonValue::fromVariant(value), nullptr));
        const QJsonObject o = go(step);
        QVERIFY(!o["ok"].toBool() && !o["error"].toString().isEmpty());
        if (!last.isEmpty()) QCOMPARE(r.sent().last().toHex(), last);
        QCOMPARE(t.summary()["steps"].toObject().size(), 17);
        // no further step, and nothing sent, until the status is normal
        QVERIFY(t.blocked());
        const int n = r.sim->received().size();
        QVERIFY(go(1)["error"].toString().contains("status"));
        QCOMPARE(r.sim->received().size(), n);
        if (key == "door_open" || key == "off") {
            QVERIFY(!t.handle({{"cmd", "status"}})["normal"].toBool());
            QVERIFY(t.blocked());
            QVERIFY(r.sim->setOption(key, false, nullptr));
        }
        QVERIFY(t.handle({{"cmd", "status"}})["normal"].toBool());
        QVERIFY(!t.blocked());
        QCOMPARE(t.settingsLine(), key == "max_speed" ? QStringLiteral("confirmed=speeds:200") : QString());
        if (key != "ignore_stop") QVERIFY(go(1)["passed"].toBool());
        else QVERIFY(go(2)["error"].toString().contains("step 1"));
        QVERIFY(go(14)["passed"].toBool());
    }

    void initialiseFirst() {
        Rig r(0.02);
        r.set("cold", true);
        GbcTest t(r.io.get(), "x", {}, {});
        QVERIFY(!t.handle({{"cmd", "step"}, {"n", 0}})["ok"].toBool());
        QVERIFY(r.sent().isEmpty());
        QVERIFY(!t.handle({{"cmd", "init"}})["ok"].toBool());
        QVERIFY(r.sent().isEmpty());
        QVERIFY(t.handle({{"cmd", "init"}, {"go", true}})["normal"].toBool());
        QVERIFY(t.handle({{"cmd", "step"}, {"n", 0}})["passed"].toBool());
    }

    void commandLine() {
        QTemporaryDir dir;
        const auto call = [&](QStringList a, const QByteArray& input = {}) {
            QProcess p;
            p.start(CLI_PATH, QStringList{"gbc-test", "--port", "sim:gbc920", "--time-scale", "0.02", "--log", dir.path()} + a);
            p.write(input);
            p.closeWriteChannel();
            p.waitForFinished(60000);
            QVector<QJsonObject> l;
            for (const QByteArray& x : p.readAllStandardOutput().split('\n'))
                if (!x.isEmpty()) l << QJsonDocument::fromJson(x).object();
            return l;
        };
        QVERIFY(call({"step", "0", "--dry-run"}).isEmpty() || !QDir(dir.path()).exists("results.json"));
        QVERIFY(QDir(dir.path()).isEmpty());   // refused before anything was opened
        QVERIFY(call({"step", "0"}).last()["passed"].toBool());
        QVERIFY(!call({"step", "4"}).last()["ok"].toBool());
        QVERIFY(call({"step", "4", "--go"}).last()["passed"].toBool());   // step 0 is remembered
        const auto l = call({}, "status\n{\"cmd\":\"step\",\"n\":1}\nstep 2 go\nquit\n");
        QCOMPARE(l.last()["cmd"].toString(), QStringLiteral("quit"));
        QCOMPARE(l.last()["settings_line"].toString(), QStringLiteral("[gbc920] confirmed=stop, filters"));
        // every byte is in the log, with its time
        const QStringList logs = QDir(dir.path()).entryList({"*.jsonl"});
        QCOMPARE(logs.size(), 4);
        QFile f(dir.filePath(logs.last()));
        QVERIFY(f.open(QIODevice::ReadOnly));
        int out = 0, in = 0;
        while (!f.atEnd()) {
            const QJsonObject o = QJsonDocument::fromJson(f.readLine()).object();
            if (o["kind"] != "data") continue;
            QVERIFY(o["t"].toDouble() > 0 && !o["hex"].toString().isEmpty());
            (o["dir"] == "out" ? out : in) += int(o["hex"].toString().size() / 2);   // bytes: Windows gives them in larger pieces
        }
        QVERIFY2(out > 40 && in > 600, qPrintable(QStringLiteral("%1 bytes out, %2 in").arg(out).arg(in)));
    }

    void inTheSession() {   // baseline kept by the session, also over a new connection
        Session s;
        const auto run = [&s](QJsonObject o) {
            const QJsonObject r = s.handle(o);
            if (!r["ok"].toBool()) return r["error"].toString();
            for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
            return s.state()["last_ok"].toBool() ? QString() : s.state()["last_error"].toString() + " ";
        };
        const QJsonObject con{{"cmd", "connect"}, {"instrument", "gbc920"}, {"port", "sim"}, {"time_scale", 0.005}};
        QJsonObject cold = con;
        cold["sim_cold"] = true;
        // switched on, not initialised: connected, says so, measures and moves nothing
        QCOMPARE(run(cold), QString());
        QVERIFY(s.isConnected() && s.needsInit());
        QVERIFY(s.state()["initialise"].toObject()["text"].toString().startsWith("not initialised"));
        QVERIFY(run({{"cmd", "scan"}}).contains("not initialised"));
        QVERIFY(run({{"cmd", "goto"}, {"nm", 500}}).contains("not initialised"));
        QCOMPARE(run({{"cmd", "initialise"}}), QString());
        QVERIFY(s.isConnected() && !s.needsInit());
        QVERIFY(!s.handle({{"cmd", "initialise"}})["ok"].toBool());
        QCOMPARE(s.params().stepNm, 0.997);   // an ordinary spectrum by default
        QVERIFY(s.handle({{"cmd", "set"}, {"speed", "48 nm/min"}, {"step", 0.06}})["ok"].toBool());
        QCOMPARE(run({{"cmd", "baseline"}, {"start", 530}, {"end", 510}}), QString());
        QCOMPARE(s.background().size(), 335);
        QCOMPARE(run({{"cmd", "reconnect"}, {"sim_cold", false}}), QString());
        s.handle({{"cmd", "sim"}, {"key", "sample"}, {"value", true}});
        QCOMPARE(run({{"cmd", "scan"}}), QString());
        QCOMPARE(s.spectrum().meta["zero"].toString(), QStringLiteral("baseline"));
        QVERIFY(std::abs(s.spectrum().y[167] - 0.82) < 0.01);
        // the blank skipped: the older baseline is not used either, and is still there for the next one
        QCOMPARE(run({{"cmd", "scan"}, {"no_baseline", true}}), QString());
        QVERIFY(s.spectrum().meta["zero"].toString() != "baseline");
        QCOMPARE(s.background().size(), 335);
        QCOMPARE(run({{"cmd", "scan"}}), QString());
        QCOMPARE(s.spectrum().meta["zero"].toString(), QStringLiteral("baseline"));
        // a reading that failed on the way: the wavelength is set again, not taken as still valid
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 520}}), QString());
        s.handle({{"cmd", "sim"}, {"key", "drop_frame"}, {"value", true}});
        QVERIFY(!run({{"cmd", "read_at"}, {"nm", 515}}).isEmpty());
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 520}}), QString());
        QCOMPARE(s.state()["status"].toObject()["wavelength_nm"].toDouble(), 520.0);
        QVERIFY(std::abs(s.state()["readings"].toArray().last().toObject()["A"].toDouble() - 0.82) < 0.01);
        // a baseline that does not belong to the scan is not used, and not without saying so
        for (const QJsonObject& change : {QJsonObject{{"blank_cell", 2}}, QJsonObject{{"slit", 0.4}}, QJsonObject{{"end", 515}},
                                          QJsonObject{{"speed", "199.5 nm/min"}}}) {
            const QJsonObject was = s.params().toJson();
            QJsonObject c = change;
            c["cmd"] = "set";
            QVERIFY(s.handle(c)["ok"].toBool());
            const QString e = run({{"cmd", "scan"}});
            QVERIFY2(e.contains("The blank does not fit"), qPrintable(e));
            c = was;
            c["cmd"] = "set";
            QVERIFY(s.handle(c)["ok"].toBool());
        }
        s.handle({{"cmd", "set"}, {"slit", 0.4}});
        QCOMPARE(run({{"cmd", "scan"}, {"no_baseline", true}}), QString());
        QVERIFY(s.spectrum().meta["uncorrected"].toBool() && s.spectrum().meta["zero"].toString() != "baseline");
        // the holder and the reading time stay over a new connection: cell 6 is where it was
        QCOMPARE(run({{"cmd", "instrument"}, {"cell_holder", "standard"}, {"reading_s", "0.2"}}), QString());
        QCOMPARE(run({{"cmd", "reconnect"}}), QString());
        QCOMPARE(s.state()["instrument_settings"].toObject()["cell_holder"].toString(), QStringLiteral("standard"));
        QCOMPARE(s.state()["instrument_settings"].toObject()["reading_s"].toString(), QStringLiteral("0.2"));
        s.handle({{"cmd", "set"}, {"sample_cell", 6}});
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 520}, {"no_baseline", true}}), QString());
        bool there = false;
        for (const auto& e : s.log()->tail(5000))
            there = there || e.bytes.contains(gbc920::changerMove(gbc920::cellPosition("standard", 6)));
        QVERIFY(there);
    }
};

QTEST_GUILESS_MAIN(TestGbc920)
#include "test_gbc920.moc"
