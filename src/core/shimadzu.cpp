#include "core/shimadzu.h"

#include "core/trafficlog.h"

#include <QDeadlineTimer>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace uvvis {
namespace shimadzu {

char checksum(const QByteArray& payload) {
    int sum = 0;
    for (char c : payload) sum += uchar(c);
    return char((sum & 0x3F) | 0x40);
}

QByteArray frame(const QByteArray& payload) { return payload + checksum(payload) + NUL; }

QVector<Token> Parser::feed(const QByteArray& bytes) {
    QVector<Token> out;
    for (char c0 : bytes) {
        const char c = char(uchar(c0) & 0x7F);   // 7O1: bit 7 is parity
        switch (c) {
        case ENQ: case ACK: case EOT: case ESC: {
            if (!m_buf.isEmpty()) {   // a control byte inside a frame: the frame is broken
                out.append(Token{Token::BadFrame, m_buf});
                m_buf.clear();
            }
            out.append(Token{c == ENQ ? Token::Enq : c == ACK ? Token::Ack : c == EOT ? Token::Eot : Token::Esc, {}});
            break;
        }
        case NUL: {
            if (m_buf.isEmpty()) break;   // stray NUL
            const QByteArray payload = m_buf.left(m_buf.size() - 1);
            const char ck = m_buf.back();
            m_buf.clear();
            out.append(Token{ck == checksum(payload) && !payload.isEmpty() ? Token::Frame : Token::BadFrame, payload});
            break;
        }
        default:
            m_buf.append(c);
        }
    }
    return out;
}

QByteArray wavelengthHex(double nm, bool upper) {
    const int tenths = int(std::lround(nm * 10));
    QByteArray h = QByteArray::number(tenths, 16).rightJustified(4, '0');
    return upper ? h.toUpper() : h.toLower();
}

bool parseWavelengthHex(const QByteArray& hex4, double* nm) {
    if (hex4.size() != 4) return false;
    bool ok = false;
    const int v = hex4.toInt(&ok, 16);
    if (!ok) return false;
    *nm = v / 10.0;
    return true;
}

bool parseSigned24(const QByteArray& hex6, qint32* value) {
    if (hex6.size() != 6) return false;
    bool ok = false;
    qint32 v = qint32(hex6.toUInt(&ok, 16));
    if (!ok) return false;
    if (v & 0x800000) v -= 0x1000000;
    *value = v;
    return true;
}

QByteArray signed24Hex(qint32 v) {
    return QByteArray::number(quint32(v) & 0xFFFFFF, 16).rightJustified(6, '0').toUpper();
}

static constexpr int kMinTenths = 1900, kMaxTenths = 9000;   // 190.0 to 900.0 nm (the UV-2101PC's range)

bool checkPayload(const QByteArray& p, QString* why) {
    // Sent by the vendor program exactly like this (session of 2026-11-30); meanings partly unknown.
    static const QSet<QByteArray> exact = {"Y", "Z", "?", "R", "W", "V", "J1", "V2", "S5", "H0e10", "K206c",
                                           "(0", "#01", "&0", "X", "U"};
    if (exact.contains(p)) return true;
    static const QRegularExpression w("^W([0-9a-f]{4})$"), l("^L([0-9A-F]{4})([0-9A-F]{4})4$"),
        m("^M([0-9A-F]{4})([0-9A-F]{4})$");
    const QString s = QString::fromLatin1(p);
    auto inRange = [](const QString& hex) {
        const int v = hex.toInt(nullptr, 16);
        return v >= kMinTenths && v <= kMaxTenths;
    };
    if (auto mw = w.match(s); mw.hasMatch()) {
        if (inRange(mw.captured(1))) return true;
        if (why) *why = QStringLiteral("wavelength outside 190.0 to 900.0 nm");
        return false;
    }
    for (const auto* re : {&l, &m}) {
        if (auto mm = re->match(s); mm.hasMatch()) {
            const int a = mm.captured(1).toInt(nullptr, 16), b = mm.captured(2).toInt(nullptr, 16);
            if (inRange(mm.captured(1)) && inRange(mm.captured(2)) && a > b) return true;
            if (why) *why = QStringLiteral("range must run downward within 190.0 to 900.0 nm (as seen)");
            return false;
        }
    }
    if (why) *why = QStringLiteral("not on the allowlist (forms the vendor program was seen to send)");
    return false;
}

}  // namespace shimadzu

using namespace shimadzu;

// ======================================================================= driver

SerialSettings ShimadzuDriver::serialSettings() const {
    SerialSettings s;
    s.baud = 9600;
    s.dataBits = 7;
    s.parity = 'O';
    s.stopBits = 1;
    s.rts = s.dtr = true;
    return s;
}

Capabilities ShimadzuDriver::capabilities() const {
    Capabilities c;
    c.minNm = 190;
    c.maxNm = 900;
    c.step = c.slit = c.integration = false;
    c.autoZero = true;
    c.autoZeroKind = "blank";
    c.baseline = true;
    c.baselineKind = "instrument";
    c.gotoWavelength = true;
    c.stopScan = false;
    c.scanOrdinate = kAbs;
    c.notes = {
        "Scans run downward (start > end); the instrument answers in absorbance (value/65536).",
        "Data interval: not settable (no known command); 0.5 nm was seen. The axis is spread evenly from start to end.",
        "Slit: fixed at 1.0 nm. S5 (sent at connect, as seen) is probably slit 1.0 nm; other slits would need "
        "S<n> forms that were never seen, so they are not sent.",
        "Scan speed: no known command (the trailing 4 of the L command may be speed or sampling interval; only 4 "
        "was seen, so it is always 4).",
        "Light source change 360.0 nm (H0e10) and detector change 830.0 nm (K206c) are replayed as seen.",
        "Stop during a scan: no known command; a scan runs to its end (about 31 s for 400 nm).",
        "Auto zero (X) and baseline (M, then U) identified from the screen at the time; untested on real hardware.",
        "Lamps and the photometer on/off: never sent (commands not identified).",
    };
    return c;
}

QStringList ShimadzuDriver::connectPlan() const {
    return {"(waits for the self-test frames I<step>0 to finish, if the photometer was just switched on)",
            "Y, Z (handshake: answers Y1, Z1)",
            "V2, J1, S5 (as the vendor program after start-up; S5 probably slit 1.0 nm)",
            "W, V, J1 (read wavelength and mode)",
            "H0e10, K206c, (0, #01, &0 (the vendor program's setup block, values as seen: light source change 360.0 nm, "
            "detector change 830.0 nm, three unknown)",
            "then idle polling: ?, R, W"};
}

QStringList ShimadzuDriver::scanPlan(const ScanParams& p) const {
    return {"ESC, J1", "L" + QString::fromLatin1(wavelengthHex(p.startNm, true) + wavelengthHex(p.endNm, true)) +
                           "4 (scan " + QString::number(p.startNm, 'f', 1) + " → " + QString::number(p.endNm, 'f', 1) +
                           " nm; the instrument streams L<value> frames)",
            "W" + QString::fromLatin1(wavelengthHex(p.startNm, false)) + " (back to the start, as the vendor program)"};
}

bool ShimadzuDriver::checkCommand(const QByteArray& c, QString* why) const { return checkPayload(c, why); }

bool ShimadzuDriver::nextToken(Token* t, int timeoutMs) {
    QDeadlineTimer dl(timeoutMs);
    while (m_tokens.empty()) {
        const int left = int(dl.remainingTime());
        if (left <= 0 && dl.hasExpired()) return false;
        const QByteArray b = m_io->receive(std::max(1, std::min(left, 100)));
        for (const Token& tok : m_parser.feed(b)) m_tokens.push_back(tok);
        if (m_tokens.empty() && dl.hasExpired()) return false;
    }
    *t = m_tokens.front();
    m_tokens.pop_front();
    return true;
}

QString shimadzu::selfTestStep(const QByteArray& f) {
    // I<step><result>: steps B..M in the order the vendor program's screen lists them; result 0 = passed (seen)
    static const char* names[] = {"LSI initialization", "ROM check", "RAM check", "filter motor", "slit motor",
                                  "light source motor", "scan motor", "WI lamp energy", "WI maximum position",
                                  "D2 lamp energy", "D2 maximum position", "wavelength origin search"};
    if (f.size() != 3 || f[0] != 'I' || f[1] < 'B' || f[1] > 'M') return {};
    return QStringLiteral("self-test %1/12 %2: %3").arg(f[1] - 'A').arg(names[f[1] - 'B'],
                                                         f[2] == '0' ? QStringLiteral("passed") : "result " + QString(QChar(f[2])));
}

void ShimadzuDriver::ackUnsolicited(const Token& t) {
    if (t.type == Token::Frame) {
        const QString st = selfTestStep(t.payload);
        if (!st.isEmpty()) m_selfTest = QString::fromLatin1(t.payload);
        m_io->note(st.isEmpty() ? "instrument sent " + QString::fromLatin1(t.payload) + " on its own" : "instrument: " + st);
        m_io->send(QByteArray(1, ACK));
    } else if (t.type == Token::Enq || t.type == Token::Eot) {
        m_io->send(QByteArray(1, ACK));
    } else if (t.type == Token::BadFrame) {
        m_io->note("bad frame from the instrument (checksum): " + TrafficLog::render(t.payload));
    }
}

void ShimadzuDriver::pump() {
    if (!m_io) return;
    for (const Token& tok : m_parser.feed(m_io->receive(5))) m_tokens.push_back(tok);
    while (!m_tokens.empty()) {
        Token t = m_tokens.front();
        m_tokens.pop_front();
        ackUnsolicited(t);
    }
}

bool ShimadzuDriver::command(const QByteArray& payload, QVector<QByteArray>* replies, int quietMs, QString* error,
                             bool esc, const std::function<void(const QByteArray&)>& onFrame) {
    auto fail = [&](const QString& m) {
        if (error) *error = m;
        if (m_io->log()) m_io->log()->error(m);
        return false;
    };
    QString why;
    if (!checkCommand(payload, &why))
        return fail(QStringLiteral("refused to send %1: %2").arg(QString::fromLatin1(payload), why));
    while (!m_tokens.empty()) {   // anything left over from before
        ackUnsolicited(m_tokens.front());
        m_tokens.pop_front();
    }
    m_io->send(esc ? QByteArray("\x1b\x05", 2) : QByteArray(1, ENQ));
    Token t;
    for (;;) {
        if (!nextToken(&t, 2000)) return fail("no ACK from the instrument (is it on and connected? 9600 7O1)");
        if (t.type == Token::Ack) break;
        ackUnsolicited(t);
    }
    m_io->send(frame(payload));
    for (;;) {
        if (!nextToken(&t, 3000)) return fail("the instrument did not acknowledge " + QString::fromLatin1(payload));
        if (t.type == Token::Ack) break;
        ackUnsolicited(t);
    }
    for (;;) {
        if (!nextToken(&t, quietMs))
            return fail(QStringLiteral("no answer to %1 within %2 s").arg(QString::fromLatin1(payload)).arg(quietMs / 1000.0));
        switch (t.type) {
        case Token::Enq: m_io->send(QByteArray(1, ACK)); break;
        case Token::Frame:
            m_io->send(QByteArray(1, ACK));
            if (replies) replies->append(t.payload);
            if (onFrame) onFrame(t.payload);
            break;
        case Token::Eot: m_io->send(QByteArray(1, ACK)); return true;
        case Token::BadFrame: return fail("bad checksum in the answer to " + QString::fromLatin1(payload));
        default: break;
        }
    }
}

bool ShimadzuDriver::query(const QByteArray& payload, QByteArray* answer, QString* error) {
    QVector<QByteArray> r;
    if (!command(payload, &r, 5000, error)) return false;
    if (r.isEmpty()) {
        if (error) *error = "no answer frame to " + QString::fromLatin1(payload);
        return false;
    }
    *answer = r.last();
    return true;
}

bool ShimadzuDriver::connectInstrument(QJsonObject* id, QString* error) {
    // After Photometer On, the instrument runs a 12-step self-test (about 270 s), reporting I<B..M><result>; the
    // vendor program sent Y only after IM0. If a self-test is running, wait for its end.
    m_selfTest.clear();
    QDeadlineTimer settle(1000);
    while (!settle.hasExpired()) pump();
    if (!m_selfTest.isEmpty() && m_selfTest[1] != QChar('M')) {
        m_io->note("self-test in progress: waiting for it to finish before the handshake");
        QDeadlineTimer dl(400000);
        while (!dl.hasExpired() && m_selfTest[1] != QChar('M')) pump();
        if (m_selfTest[1] != QChar('M')) {
            if (error) *error = "the self-test did not finish (last " + m_selfTest + ")";
            return false;
        }
    }
    if (!m_selfTest.isEmpty()) {
        (*id)["self_test"] = m_selfTest;
        if (m_selfTest[2] != QChar('0')) {
            if (error) *error = "the self-test reported " + selfTestStep(m_selfTest.toLatin1()) + "; not connecting";
            return false;
        }
    }
    QByteArray a;
    if (!query("Y", &a, error)) return false;
    (*id)["Y"] = QString::fromLatin1(a);
    if (a != "Y1") {
        if (error) *error = "unexpected handshake answer " + QString::fromLatin1(a) + " (expected Y1)";
        return false;
    }
    if (!query("Z", &a, error)) return false;
    (*id)["Z"] = QString::fromLatin1(a);
    (*id)["model"] = displayName();
    const QList<QPair<QByteArray, int>> setup = {{"V2", 5000}, {"J1", 5000}, {"S5", 30000}};
    for (const auto& s : setup)
        if (!command(s.first, nullptr, s.second, error)) return false;
    if (!query("W", &a, error)) return false;
    double nm;
    if (a.startsWith('W') && parseWavelengthHex(a.mid(1), &nm)) (*id)["wavelength_nm"] = nm;
    if (!query("V", &a, error)) return false;
    (*id)["V"] = QString::fromLatin1(a);
    for (const QByteArray c : {"J1", "H0e10", "K206c", "(0", "#01", "&0"})
        if (!command(c, nullptr, 10000, error)) return false;
    return true;
}

bool ShimadzuDriver::status(InstrumentStatus* st, QString* error) {
    pump();
    QByteArray a;
    if (!query("?", &a, error)) return false;
    st->phase = QString::fromLatin1(a);
    st->ready = (a == "?0");
    if (!m_selfTest.isEmpty()) st->extra["self_test"] = selfTestStep(m_selfTest.toLatin1());   // ?0 throughout the recording, while idle (inferred: ready)
    st->activity = st->ready ? QStringLiteral("idle") : "status " + QString::fromLatin1(a.mid(1));
    if (!query("R", &a, error)) return false;
    qint32 v;
    if (a.startsWith('R') && parseSigned24(a.mid(1), &v)) {
        st->reading = toAbsorbance(v);
        st->readingOrdinate = kAbs;
        st->extra["R_raw"] = QString::fromLatin1(a);
    }
    if (!query("W", &a, error)) return false;
    double nm;
    if (a.startsWith('W') && parseWavelengthHex(a.mid(1), &nm)) st->wavelengthNm = nm;
    return true;
}

bool ShimadzuDriver::validate(const ScanParams& p, QString* error) const {
    auto fail = [error](const QString& m) { if (error) *error = m; return false; };
    if (!std::isfinite(p.startNm) || !std::isfinite(p.endNm)) return fail("start and end are needed");
    if (p.startNm > 900 || p.endNm < 190) return fail("the UV-2101PC range is 190 to 900 nm");
    if (p.startNm <= p.endNm) return fail("scans run downward: start must be above end (as the vendor program did)");
    if (std::abs(p.startNm * 10 - std::round(p.startNm * 10)) > 1e-6 || std::abs(p.endNm * 10 - std::round(p.endNm * 10)) > 1e-6)
        return fail("wavelengths go in steps of 0.1 nm");
    return true;
}

bool ShimadzuDriver::scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
                          QString* error) {
    if (!validate(p, error)) return false;
    pump();
    if (!command("J1", nullptr, 5000, error, true)) return false;
    const QByteArray cmd = "L" + wavelengthHex(p.startNm, true) + wavelengthHex(p.endNm, true) + "4";
    const int expected = int(std::lround((p.startNm - p.endNm) / 0.5)) + 1;   // 0.5 nm seen; for progress only
    Spectrum s;
    s.instrument = kind();
    s.ordinate = kAbs;
    s.time = QDateTime::currentDateTime();
    QVector<double> values;
    bool warnedStop = false;
    auto onFrame = [&](const QByteArray& f) {
        qint32 v;
        if (!f.startsWith('L') || !parseSigned24(f.mid(1), &v)) {
            m_io->note("unexpected frame during the scan: " + QString::fromLatin1(f));
            return;
        }
        values.append(toAbsorbance(v));
        if (stop && !warnedStop) {
            warnedStop = true;
            m_io->note("stop asked, but the UV-2101PC has no known stop command: the scan runs to its end");
        }
        if (progress) {
            Spectrum part = s;
            part.y = values;
            for (int i = 0; i < values.size(); ++i) part.x.append(p.startNm - 0.5 * i);
            progress(values.size(), std::max(expected, int(values.size())), part);
        }
    };
    if (!command(cmd, nullptr, 60000, error, false, onFrame)) return false;
    if (values.size() < 2) {
        if (error) *error = QStringLiteral("the scan returned %1 points").arg(values.size());
        return false;
    }
    const int n = values.size();
    for (int i = 0; i < n; ++i) s.x.append(p.startNm + (p.endNm - p.startNm) * i / (n - 1));
    s.y = values;
    s.meta["start_nm"] = p.startNm;
    s.meta["end_nm"] = p.endNm;
    s.meta["step_nm"] = (p.startNm - p.endNm) / (n - 1);
    if (std::isfinite(p.slitNm)) s.meta["note_slit"] = "slit not settable from here (no known command); ignored";
    *out = s;
    QString e2;   // back to the start wavelength, as the vendor program did
    if (!command("W" + wavelengthHex(p.startNm, false), nullptr, 60000, &e2))
        m_io->note("going back to the start wavelength failed: " + e2);
    return true;
}

bool ShimadzuDriver::autoZero(QString* error) {
    pump();
    return command("X", nullptr, 30000, error, true);
}

bool ShimadzuDriver::baseline(const ScanParams& p, const ProgressFn& progress, const std::atomic_bool&, QString* error) {
    if (!validate(p, error)) return false;
    pump();
    if (!command("J1", nullptr, 5000, error, true)) return false;
    const QByteArray cmd = "M" + wavelengthHex(p.startNm, true) + wavelengthHex(p.endNm, true);
    const int total = int(std::lround((p.startNm - p.endNm) * 10));
    auto onFrame = [&](const QByteArray& f) {
        double nm;
        if (f.startsWith('M') && parseWavelengthHex(f.mid(1), &nm) && progress) {
            const int done = std::clamp(int(std::lround((p.startNm - nm) * 10)), 0, total);
            Spectrum none;
            none.meta["position_nm"] = nm;
            progress(done, total, none);
        }
    };
    if (!command(cmd, nullptr, 60000, error, false, onFrame)) return false;
    QByteArray a;
    if (!query("U", &a, error)) return false;   // the vendor program asked U after the baseline (answer U4000)
    m_io->note("baseline done (U answered " + QString::fromLatin1(a) + ")");
    return true;
}

bool ShimadzuDriver::gotoWavelength(double nm, QString* error) {
    if (nm < 190 || nm > 900) {
        if (error) *error = "the UV-2101PC range is 190 to 900 nm";
        return false;
    }
    pump();
    return command("W" + wavelengthHex(nm, false), nullptr, 60000, error);
}

// ======================================================================= simulator

ShimadzuSimulator::ShimadzuSimulator() = default;

double ShimadzuSimulator::absorbanceAt(double nm) const {
    double a = m_baseline ? 0.0 : 0.003 + 0.000025 * (800 - nm) / 10;   // a small slope before the baseline
    if (m_sample) a += sampleAmount() * 0.85 * std::exp(-0.5 * std::pow((nm - 520) / 35, 2)) + 0.12 * std::exp(-(nm - 190) / 60);
    return a;
}

bool ShimadzuSimulator::setOption(const QString& key, const QJsonValue& value, QString* error) {
    if (key == "power_on") {
        if (value.toBool())   // unsolicited frames without ENQ, about 22 s apart (seen: 270 s for all twelve)
            for (char step = 'B'; step <= 'M'; ++step) send(frame(QByteArray("I") + step + '0'), 22.5);
        return true;
    }
    return Simulator::setOption(key, value, error);
}

void ShimadzuSimulator::sendNext() {
    if (m_script.empty()) {
        m_waitAck = false;
        return;
    }
    Item it = m_script.front();
    m_script.pop_front();
    send(it.bytes, it.delay);
    m_waitAck = true;
}

void ShimadzuSimulator::reply(const QVector<QByteArray>& frames, double firstDelay, double between) {
    m_script.push_back({QByteArray(1, ENQ), firstDelay});
    for (const QByteArray& f : frames) m_script.push_back({frame(f), between});
    m_script.push_back({QByteArray(1, EOT), 0.007});
    sendNext();
}

void ShimadzuSimulator::onBytes(const QByteArray& bytes) {
    for (const Token& t : m_parser.feed(bytes)) {
        switch (t.type) {
        case Token::Enq: send(QByteArray(1, ACK), 0.007); break;
        case Token::Ack:
            if (m_waitAck) sendNext();
            break;
        case Token::Frame:
            send(QByteArray(1, ACK), 0.01);
            handle(t.payload);
            break;
        default: break;   // ESC, bad frames: ignored (what the instrument does is unknown)
        }
    }
}

void ShimadzuSimulator::handle(const QByteArray& p) {
    std::normal_distribution<double> noise(0, 0.0004);
    auto done = [this](double delay) {
        m_script.push_back({QByteArray(1, EOT), delay});
        sendNext();
    };
    auto value = [&](double nm) { return signed24Hex(qint32(std::lround((absorbanceAt(nm) + noise(m_rng)) * 65536))); };
    if (p == "Y") return reply({"Y1"}, 0.01);
    if (p == "Z") return reply({"Z1"}, 0.01);
    if (p == "?") return reply({"?0"}, 0.04);
    if (p == "V") return reply({"V2"}, 0.03);
    if (p == "U") return reply({"U4000"}, 0.015);
    if (p == "R") return reply({"R" + value(m_wl / 10.0)}, 0.06);
    if (p == "W") return reply({"W" + QByteArray::number(m_wl, 16).rightJustified(4, '0').toUpper()}, 0.07);
    if (p == "S5") return done(3.5);
    if (p == "X") return done(2.4);
    if (p.startsWith('W') && p.size() == 5) {
        const int to = p.mid(1).toInt(nullptr, 16);
        const double t = 0.5 + std::abs(to - m_wl) / 10.0 * 0.025;
        m_wl = to;
        return done(t);
    }
    if (p.startsWith('L') && p.size() == 10) {
        const int a = p.mid(1, 4).toInt(nullptr, 16), b = p.mid(5, 4).toInt(nullptr, 16);
        QVector<QByteArray> frames;
        for (int w = a; w >= b; w -= 5) frames.append("L" + value(w / 10.0));
        m_wl = b;
        return reply(frames, 0.55, 0.0381);
    }
    if (p.startsWith('M') && p.size() == 9) {
        const int a = p.mid(1, 4).toInt(nullptr, 16), b = p.mid(5, 4).toInt(nullptr, 16);
        m_script.push_back({QByteArray(1, ENQ), 1.6});
        for (int w = a + 16; w >= b - 16; w -= 16)
            m_script.push_back({frame("M" + QByteArray::number(w, 16).rightJustified(4, '0').toUpper()), 0.234});
        m_script.push_back({QByteArray(1, EOT), 11.5});
        m_baseline = true;
        m_wl = a;
        return sendNext();
    }
    done(0.01);   // J1, V2, H0e10, K206c, (0, #01, &0 and anything else: just EOT
}

}  // namespace uvvis
