// GBC UV/VIS 920: framing, allow-list, scan parts, and the driver against the simulator.
#include "core/gbc920.h"
#include "core/session.h"
#include "core/trafficlog.h"

#include <QtTest>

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
    bool connect() { QJsonObject id; return d.connectInstrument(&id, &e); }
    bool scan(const ScanParams& p, Spectrum* s, const ProgressFn& f = {}) { return d.scan(p, s, f, stop, &e); }
    // what was sent, without the status questions
    QVector<QByteArray> sent() const {
        RequestParser rp;
        QVector<QByteArray> v;
        for (const QByteArray& f : rp.feed(sim->received()))
            if (f != frame(0x01)) v.append(f);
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
        // every part of any allowed scan passes the allow-list, covers all points once
        for (const Interval& iv : intervals())
            for (double start = 800; start > 402; start -= 7.13)
                for (double end : {400.0, 549.99, 550.0, 700.0, start - 1}) {
                    if (end > start - 1) continue;
                    int points = 0;
                    for (const Part& q : planScan(start, end, iv)) {
                        QCOMPARE(q.first, points);
                        points += q.points;
                        QString why;
                        QVERIFY2(checkGroup(Place::Scan, {frame(0x07, u16(q.low) + u16(q.high) + u16(iv.speed) + u16(q.frames))}, &why), qPrintable(why));
                        QVERIFY2(checkGroup(Place::MovePart, {frame(0x03, QByteArray(1, char(q.filter))), frame(0x05, u16(q.pos))}, &why), qPrintable(why));
                    }
                    QCOMPARE(points, scanPoints(start, end, iv));
                }
    }

    void allowlist() {
        Gbc920Driver d;
        for (const char* ok : {"a5200101", "a520020a01", "a52002a5" /* cut */ })
            QCOMPARE(d.checkCommand(h(ok), nullptr), QByteArray(ok) != "a52002a5");
        for (const char* ok : {"a5200102a52003058089", "a5200102a520020305a52003058089", "a520020602", "a520020614",
                               "a52003085000", "a5200308a000", "a52003081000", "a5200907e14fde503000fe01",
                               "a520010ca520010ca520021141"})
            QVERIFY2(d.checkCommand(h(ok), nullptr), ok);
        for (const char* no : {"", "a5200102", "a520010c", "a5200114", "a520010d", "a520010e", "a5300105", "a520020900",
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
        QVERIFY(r.sent().isEmpty());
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
        QVERIFY(r.sent().isEmpty());
    }

    void initialise() {
        Rig r;
        r.set("cold", true);
        r.set("door_open", true);
        QVERIFY(!r.connect());
        QVERIFY(r.e.startsWith(kNotInitialised));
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
        QVERIFY(s.meta["note"].toString().contains("does not cover"));
    }

    void stopKeepsTheRunningPart() {
        Rig r(0.002);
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
        QVERIFY(run(cold).contains("not initialised"));
        QCOMPARE(run({{"cmd", "initialise"}, {"sim_cold", true}}), QString());
        QCOMPARE(run({{"cmd", "baseline"}, {"start", 530}, {"end", 510}}), QString());
        QCOMPARE(s.background().size(), 335);
        QCOMPARE(run({{"cmd", "reconnect"}, {"sim_cold", false}}), QString());
        s.handle({{"cmd", "sim"}, {"key", "sample"}, {"value", true}});
        QCOMPARE(run({{"cmd", "scan"}}), QString());
        QCOMPARE(s.spectrum().meta["zero"].toString(), QStringLiteral("baseline"));
        QVERIFY(std::abs(s.spectrum().y[167] - 0.82) < 0.01);
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 520}}), QString());
        QVERIFY(std::abs(s.state()["readings"].toArray().last().toObject()["A"].toDouble() - 0.82) < 0.01);
    }
};

QTEST_GUILESS_MAIN(TestGbc920)
#include "test_gbc920.moc"
