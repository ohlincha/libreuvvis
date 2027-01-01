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
        case ENQ: case ACK: case EOT: case NAK: case ESC: {
            if (!m_buf.isEmpty()) {   // a control byte inside a frame: the frame is broken
                out.append(Token{Token::BadFrame, m_buf});
                m_buf.clear();
            }
            out.append(Token{c == ENQ ? Token::Enq : c == ACK ? Token::Ack : c == EOT ? Token::Eot
                             : c == NAK ? Token::Nak : Token::Esc, {}});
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

const QVector<double>& intervals() {
    static const QVector<double> v{0.05, 0.1, 0.2, 0.5, 1.0, 2.0};
    return v;
}
const QVector<double>& slits() {
    static const QVector<double> v{0.1, 0.2, 0.3, 0.5, 0.8, 1.0, 2.0, 5.0};
    return v;
}
const QStringList& speeds() {
    static const QStringList v{"fast", "medium", "slow", "very slow"};
    return v;
}
int intervalCode(double nm) {
    for (int i = 0; i < intervals().size(); ++i)
        if (std::abs(intervals()[i] - nm) < 1e-6) return i + 1;
    return 0;
}
int slitCode(double nm) {
    for (int i = 0; i < slits().size(); ++i)
        if (std::abs(slits()[i] - nm) < 1e-6) return i;
    return -1;
}
int speedCode(const QString& name) {
    if (name.isEmpty()) return 1;
    const int i = speeds().indexOf(name.trimmed().toLower());
    return i < 0 ? 0 : i + 1;
}

QVector<QByteArray> settingsCommands(const QJsonObject& s) {
    auto tenths = [](double nm) { return QByteArray::number(int(std::lround(nm * 10)), 16).rightJustified(4, '0'); };
    QVector<QByteArray> c{"H" + tenths(s["source_change_nm"].toDouble()), "K" + tenths(s["detector_change_nm"].toDouble()),
                          s["sr_exchange"].toString() == "inverse" ? "(1" : "(0"};
    const QString d = s["detector"].toString();
    if (d == "auto") c << "#00";                       // UVPC sends no & then
    else c << "#01" << (d == "aux" ? "&1" : "&0");
    return c;
}

bool checkPayload(const QByteArray& p, QString* why) {
    // Sent by the vendor program exactly like this (sessions of 2026-11-30 and 2026-12-01).
    // Not here on purpose: Y0/Y1/Z0/Z1 (lamps off/on), V3 and P0 G0 %0 (Energy mode, which switches D2 off),
    // S8/S9 (meaning unknown). Y and Z (lamp state queries) are sent only after the photometer is initialised:
    // Y to an uninitialised instrument hangs it until a power cycle (seen twice, 2026-12-01).
    static const QSet<QByteArray> exact = {
        "C", "AHello Out There!", "B", "I",                       // Photometer On
        "Y", "Z", "?", "R", "W", "V", "X", "U",                   // queries, auto zero, end of baseline
        "J1", "J2", "J3", "J4",                                   // scan speed
        "S0", "S1", "S2", "S3", "S4", "S5", "S6", "S7",           // slit 0.1 .. 5.0 nm
        "V1", "V2",                                               // ordinate %T (and %R), Abs
        "(0", "(1", "#00", "#01", "&0", "&1",                     // S/R exchange, detector lock (never #80)
        "Y0", "Y1", "Z0", "Z1"};                                  // lamps, only on the operator's command
    if (exact.contains(p)) return true;
    // light-source and detector change wavelengths, in the ranges UVPC's Instrument dialog allows
    static const QRegularExpression hk("^([HK])([0-9a-f]{4})$");
    if (auto mh = hk.match(QString::fromLatin1(p)); mh.hasMatch()) {
        const int v = mh.captured(2).toInt(nullptr, 16);
        const bool okRange = mh.captured(1) == "H" ? (v >= 2820 && v <= 3930) : (v >= 7500 && v <= 8950);
        if (okRange) return true;
        if (why) *why = mh.captured(1) == "H" ? QStringLiteral("light-source change outside 282.0 to 393.0 nm")
                                              : QStringLiteral("detector change outside 750.0 to 895.0 nm");
        return false;
    }
    static const QRegularExpression w("^W([0-9a-fA-F]{4})$"), l("^L([0-9A-F]{4})([0-9A-F]{4})[1-6]$"),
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
            if (why) *why = QStringLiteral("range must run downward within 190.0 to 900.0 nm");
            return false;
        }
    }
    if (why) *why = QStringLiteral("not on the list of allowed commands");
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
    c.step = c.slit = true;
    c.integration = false;
    c.steps = intervals();
    c.slits = slits();
    c.speeds = speeds();
    // as UVPC set them on connect (S5 = 1.0 nm, J1 = fast) and its Auto interval for 800-400 nm (0.5 nm)
    c.defaultStep = 0.5;
    c.defaultSlit = 1.0;
    c.defaultSpeed = "fast";
    c.autoZero = true;
    c.autoZeroKind = "blank";
    c.baseline = true;
    c.baselineKind = "instrument";
    c.gotoWavelength = true;
    c.stopScan = true;
    c.scanOrdinate = kAbs;
    c.notes = {
        "Scans return absorbance; %T is calculated from it.",
        "Data interval 0.05, 0.1, 0.2, 0.5, 1.0 or 2.0 nm; slit 0.1, 0.2, 0.3, 0.5, 0.8, 1.0, 2.0 or 5.0 nm; "
        "speed fast, medium, slow or very slow.",
        "If the photometer is not initialised when connecting, LibreUVVis asks before initialising it (self-test, "
        "about 4.5 min).",
        "Lamps are switched only when the operator asks; Energy mode is not offered.",
    };
    c.lamps = QJsonArray{QJsonObject{{"key", "wi_lamp"}, {"label", "Visible lamp (tungsten)"}},
                         QJsonObject{{"key", "d2_lamp"}, {"label", "UV lamp (deuterium)"}}};
    c.settings = QJsonArray{
        QJsonObject{{"key", "detector"}, {"label", "Detector"}, {"type", "choice"},
                    {"choices", QJsonArray{"pm", "aux", "auto"}},
                    {"choice_labels", QJsonArray{"Photomultiplier (normal)", "Auxiliary detector",
                                                 "Automatic (switch at the detector change wavelength)"}},
                    {"default", "pm"}, {"advanced", true},
                    {"note", "Photomultiplier is the default detector; Automatic switches to the auxiliary detector "
                             "above the detector change wavelength."}},
        QJsonObject{{"key", "detector_change_nm"}, {"label", "Detector change wavelength (nm)"}, {"type", "number"},
                    {"min", 750.0}, {"max", 895.0}, {"decimals", 1}, {"default", 830.0}, {"advanced", true},
                    {"note", "Where the detector switches when Detector is Automatic."}},
        QJsonObject{{"key", "source_change_nm"}, {"label", "Lamp change wavelength (nm)"}, {"type", "number"},
                    {"min", 282.0}, {"max", 393.0}, {"decimals", 1}, {"default", 360.0}, {"advanced", true},
                    {"note", "Below this wavelength the deuterium (UV) lamp lights the sample, above it the "
                             "tungsten (visible) lamp."}},
        QJsonObject{{"key", "sr_exchange"}, {"label", "Sample and reference beams"}, {"type", "choice"},
                    {"choices", QJsonArray{"normal", "inverse"}},
                    {"choice_labels", QJsonArray{"Normal", "Swapped"}},
                    {"default", "normal"}, {"advanced", true},
                    {"note", "Swapped measures the rear cell holder as the sample."}},
    };
    return c;
}

bool ShimadzuDriver::setLamp(const QString& key, bool on, QJsonObject* state, QString* error) {
    // Y0/Y1 (tungsten) and Z0/Z1 (deuterium), as UVPC's System Utilities sends them (protocol section 13); only on an
    // initialised photometer (Y/Z before Photometer On hangs the instrument), which connectInstrument ensures.
    const char letter = key == "wi_lamp" ? 'Y' : key == "d2_lamp" ? 'Z' : 0;
    if (!letter) {
        if (error) *error = "unknown lamp " + key;
        return false;
    }
    QVector<QByteArray> replies;
    if (!command(QByteArray(1, letter) + (on ? '1' : '0'), &replies, 10000, error)) return false;
    QByteArray a;
    if (!query("Y", &a, error)) return false;
    (*state)["wi_lamp"] = a == "Y1" ? "on" : a == "Y0" ? "off" : QString::fromLatin1(a);
    if (!query("Z", &a, error)) return false;
    (*state)["d2_lamp"] = a == "Z1" ? "on" : a == "Z0" ? "off" : QString::fromLatin1(a);
    if ((*state)[key].toString() != (on ? "on" : "off")) {
        if (error) *error = QStringLiteral("the instrument reports the lamp %1 after the command").arg((*state)[key].toString());
        return false;
    }
    return true;
}

double ShimadzuDriver::estimateScanSeconds(const ScanParams& p) const {
    // From the tap recording of 2026-12-01 (16 scans). The slower speeds take a fixed time per data point (as
    // Shimadzu's speeds do): medium 0.138 s, slow 0.264 s, very slow 0.528 s, each seen at one step size only.
    // Fast was seen at five step sizes: about 13 nm/s, but at most one point per ~32 ms (the 9600 baud link).
    // About 1 s to start.
    static const double perPoint[] = {0.0, 0.138, 0.264, 0.528};
    const int code = speedCode(p.speed);
    const double step = std::isfinite(p.stepNm) ? p.stepNm : 0.5;
    const double range = std::abs(p.startNm - p.endNm);
    if (code < 1 || step <= 0) return NAN;
    const double points = std::floor(range / step + 1e-9) + 1;
    if (code == 1) return 1.0 + std::max(range / 13.0, points * 0.032);
    return 1.0 + points * perPoint[code - 1];
}

bool ShimadzuDriver::applySettings(const QJsonObject& values, QJsonObject* now, QString* error) {
    QJsonObject s = m_settings;
    for (auto it = values.begin(); it != values.end(); ++it) s[it.key()] = it.value();
    const QVector<QByteArray> cmds = settingsCommands(s);
    for (const QByteArray& c : cmds) {   // validated here so nothing is sent if any value is out of range
        QString why;
        if (!checkPayload(c, &why)) {
            if (error) *error = QStringLiteral("instrument setting refused (%1): %2").arg(QString::fromLatin1(c), why);
            return false;
        }
    }
    for (const QByteArray& c : cmds) {
        QVector<QByteArray> replies;
        if (!command(c, &replies, 5000, error)) return false;
    }
    m_settings = s;
    m_settingsSent = true;
    if (now) {
        *now = m_settings;
        (*now)["sent"] = true;
    }
    return true;
}

QStringList ShimadzuDriver::connectPlan() const {
    return {"(waits for a running self-test to finish, if the photometer was just switched on)",
            "ESC EOT (the instrument answers ACK if initialised, NAK if not), C (answer C1)",
            "if not initialised: stops and asks the operator; only on Initialise, Photometer On: "
            "C, A\"Hello Out There!\" (echoed), B, I, then the 12-step self-test I B0 .. I M0 (about 4.5 min)",
            "Y, Z (read the WI and D2 lamp state; nothing is switched)",
            "then idle polling: ?, R, W"};
}

QStringList ShimadzuDriver::scanPlan(const ScanParams& p) const {
    const int ic = intervalCode(std::isfinite(p.stepNm) ? p.stepNm : 0.5);
    const int sp = speedCode(p.speed);
    QStringList plan{"V2 (absorbance)"};
    if (std::isfinite(p.slitNm)) plan << QStringLiteral("S%1 (slit %2 nm)").arg(slitCode(p.slitNm)).arg(p.slitNm);
    plan << QStringLiteral("ESC, J%1 (speed %2)").arg(sp).arg(speeds().value(sp - 1))
         << "L" + QString::fromLatin1(wavelengthHex(p.startNm, true) + wavelengthHex(p.endNm, true)) +
                QString::number(ic) + " (scan " + QString::number(p.startNm, 'f', 1) + " → " +
                QString::number(p.endNm, 'f', 1) + " nm, every " + QString::number(intervals().value(ic - 1)) +
                " nm; the instrument streams L<value> frames; Stop = ESC ENQ instead of ACK)"
         << "W" + QString::fromLatin1(wavelengthHex(p.startNm, false)) + " (back to the start)";
    return plan;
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
    if (t.type == Token::Frame && t.payload.startsWith("I@")) {   // "I@Rev.A(7D 4F)" during Photometer On
        m_firmware = QString::fromLatin1(t.payload.mid(2));
        m_io->note("instrument firmware " + m_firmware);
        m_io->send(QByteArray(1, ACK));
        return;
    }
    if (t.type == Token::Frame) {
        const QString st = selfTestStep(t.payload);
        if (!st.isEmpty()) {
            m_selfTest = QString::fromLatin1(t.payload);
            if (m_initProgress) m_initProgress(t.payload[1] - 'A', 12, st);   // every step, even several per pump
        }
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
                             bool esc, const std::function<void(const QByteArray&)>& onFrame,
                             const std::atomic_bool* stop, bool* stopped) {
    auto fail = [&](const QString& m) {
        if (error) *error = m;
        if (m_io->log()) m_io->log()->error(m);
        return false;
    };
    auto late = [&](const QString& m) {   // no answer within the time allowed: flagged in the log
        if (m_io->log()) m_io->log()->event({{"kind", "timeout"}, {"text", m}});
        return fail(m);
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
        if (!nextToken(&t, 2000)) return late("the instrument does not answer (is it on and connected?)");
        if (t.type == Token::Ack) break;
        ackUnsolicited(t);
    }
    m_io->send(frame(payload));
    for (;;) {
        if (!nextToken(&t, 3000)) return late("the instrument did not acknowledge " + QString::fromLatin1(payload));
        if (t.type == Token::Ack) break;
        ackUnsolicited(t);
    }
    for (;;) {
        if (!nextToken(&t, quietMs))
            return late(QStringLiteral("no answer to %1 within %2 s").arg(QString::fromLatin1(payload)).arg(quietMs / 1000.0));
        switch (t.type) {
        case Token::Enq: m_io->send(QByteArray(1, ACK)); break;
        case Token::Frame:
            if (replies) replies->append(t.payload);
            if (onFrame) onFrame(t.payload);
            if (stop && *stop) {   // the vendor program's Stop: ESC ENQ instead of the ACK; the instrument ACKs
                m_io->note("stop requested");
                m_io->send(QByteArray("\x1b\x05", 2));
                for (;;) {
                    if (!nextToken(&t, 3000)) return late("the instrument did not confirm the stop");
                    if (t.type == Token::Ack) break;
                    if (t.type == Token::Frame) m_io->note("frame after the stop: " + QString::fromLatin1(t.payload));
                }
                if (stopped) *stopped = true;
                return true;
            }
            m_io->send(QByteArray(1, ACK));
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

bool ShimadzuDriver::waitSelfTest(QString* error) {
    // 12 steps, I B0 .. I M0, about 270 s in all (seen); a step that does not pass ends it
    QDeadlineTimer dl(400000);
    if (m_initProgress && m_selfTest.isEmpty()) m_initProgress(0, 12, {});
    while (!dl.hasExpired() && (m_selfTest.isEmpty() || m_selfTest[1] != QChar('M'))) {
        pump();
        if (!m_selfTest.isEmpty() && m_selfTest[2] != QChar('0')) break;
    }
    if (m_selfTest.isEmpty() || m_selfTest[1] != QChar('M') || m_selfTest[2] != QChar('0')) {
        if (error)
            *error = m_selfTest.isEmpty() ? QStringLiteral("no self-test frames from the instrument")
                     : m_selfTest[2] != QChar('0') ? "the self-test reported " + selfTestStep(m_selfTest.toLatin1())
                                                   : "the self-test did not finish (last " + m_selfTest + ")";
        return false;
    }
    return true;
}

bool ShimadzuDriver::connectInstrument(QJsonObject* id, QString* error) {
    // Seen 2026-12-01 (tap, both directions):
    //  cold (photometer off): ESC EOT -> NAK; C -> C1 (twice); A"Hello Out There!" -> echo; B -> B1; I -> I A0,
    //    I@Rev.A(7D 4F), then I B0 .. I M0 without ENQ over ~4.5 min; then Y, Z
    //  warm (initialised):    ESC EOT -> ACK; C -> C1; Y -> Y1; Z -> Z0/Z1
    // Y to an uninitialised instrument hangs it until a power cycle, so Y and Z come only after this.
    auto fail = [error](const QString& m) { if (error) *error = m; return false; };
    m_selfTest.clear();
    QDeadlineTimer settle(1000);
    while (!settle.hasExpired()) pump();
    if (!m_selfTest.isEmpty() && m_selfTest[1] != QChar('M')) {
        m_io->note("self-test in progress: waiting for it to finish");
        if (!waitSelfTest(error)) return false;
    }
    m_io->send(QByteArray("\x1b\x04", 2));
    Token t;
    bool initialised = false, answered = false;
    QDeadlineTimer probe(3000);
    while (!answered && nextToken(&t, int(std::max<qint64>(1, probe.remainingTime())))) {
        if (t.type == Token::Ack) answered = initialised = true;
        else if (t.type == Token::Nak) answered = true;
        else ackUnsolicited(t);
    }
    if (!answered) {
        if (m_io->log()) m_io->log()->event({{"kind", "timeout"}, {"text", "no answer to the connection check"}});
        return fail("the instrument does not answer (is it on and connected? It does not answer for the first "
                    "seconds after power-on)");
    }
    (*id)["model"] = displayName();
    (*id)["initialised_before"] = initialised;
    QByteArray a;
    if (!query("C", &a, error)) return false;
    if (a != "C1") return fail("unexpected answer to C: " + QString::fromLatin1(a) + " (expected C1)");
    if (!initialised && !m_allowInit) {   // the operator starts Photometer On (Initialise), never connect by itself
        m_io->note("photometer not initialised: waiting for the operator to initialise it");
        return fail(QString(kNotInitialised) +
                    "the photometer has not been initialised since it was switched on. Initialise it (a 12-step "
                    "self-test, about 4.5 min).");
    }
    if (!initialised) {
        m_io->note("photometer not initialised: initialising, as the operator asked");
        if (!query("C", &a, error)) return false;   // the vendor program sent C twice here
        if (!query("AHello Out There!", &a, error)) return false;
        if (a != "AHello Out There!") return fail("the instrument did not echo the A frame: " + QString::fromLatin1(a));
        if (!query("B", &a, error)) return false;
        if (a != "B1") return fail("unexpected answer to B: " + QString::fromLatin1(a) + " (expected B1)");
        // I: the answers come without ENQ (I A0, I@<firmware>, then the self-test steps), each ACKed
        // I: its answers come without ENQ (I A0, I@<firmware>, then the self-test steps); pump() ACKs each
        QString why;
        if (!checkCommand("I", &why)) return fail("refused to send I: " + why);
        m_io->send(QByteArray(1, ENQ));
        for (;;) {
            if (!nextToken(&t, 2000)) return fail("no ACK to ENQ before I");
            if (t.type == Token::Ack) break;
            ackUnsolicited(t);
        }
        m_io->send(frame("I"));
        for (;;) {
            if (!nextToken(&t, 3000)) return fail("the instrument did not acknowledge I");
            if (t.type == Token::Ack) break;
            ackUnsolicited(t);
        }
        m_io->note("self-test started (12 steps, about 4.5 min)");
        if (!waitSelfTest(error)) return false;
    }
    if (!m_firmware.isEmpty()) (*id)["firmware"] = m_firmware;
    if (!m_selfTest.isEmpty()) (*id)["self_test"] = m_selfTest;
    if (!query("Y", &a, error)) return false;
    (*id)["wi_lamp"] = a == "Y1" ? "on" : a == "Y0" ? "off" : QString::fromLatin1(a);
    if (!query("Z", &a, error)) return false;
    (*id)["d2_lamp"] = a == "Z1" ? "on" : a == "Z0" ? "off" : QString::fromLatin1(a);
    if (a == "Z0") m_io->note("the UV (deuterium) lamp is off: below about 360 nm there is little light (Instrument → "
                              "Lamps switches it on)");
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

bool ShimadzuDriver::readValue(InstrumentStatus* st, QString* error) {   // R alone, as in the idle polling
    pump();
    QByteArray a;
    if (!query("R", &a, error)) return false;
    qint32 v;
    st->reading = NAN;
    if (a.startsWith('R') && parseSigned24(a.mid(1), &v)) {
        st->reading = toAbsorbance(v);
        st->readingOrdinate = kAbs;
    }
    return true;
}

bool ShimadzuDriver::validate(const ScanParams& p, QString* error) const {
    auto fail = [error](const QString& m) { if (error) *error = m; return false; };
    if (!std::isfinite(p.startNm) || !std::isfinite(p.endNm)) return fail("start and end are needed");
    if (p.startNm > 900 || p.endNm < 190) return fail("the UV-2101PC range is 190 to 900 nm");
    if (p.startNm <= p.endNm) return fail("scans run downward: start must be above end");
    if (std::abs(p.startNm * 10 - std::round(p.startNm * 10)) > 1e-6 || std::abs(p.endNm * 10 - std::round(p.endNm * 10)) > 1e-6)
        return fail("wavelengths go in steps of 0.1 nm");
    if (std::isfinite(p.stepNm) && !intervalCode(p.stepNm))
        return fail("data interval: 0.05, 0.1, 0.2, 0.5, 1.0 or 2.0 nm on the UV-2101PC");
    if (std::isfinite(p.slitNm) && slitCode(p.slitNm) < 0)
        return fail("slit: 0.1, 0.2, 0.3, 0.5, 0.8, 1.0, 2.0 or 5.0 nm on the UV-2101PC");
    if (!speedCode(p.speed)) return fail("scan speed: fast, medium, slow or very slow");
    return true;
}

bool ShimadzuDriver::scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
                          QString* error) {
    if (!validate(p, error)) return false;
    const double step = std::isfinite(p.stepNm) ? p.stepNm : 0.5;   // the vendor's "auto" for 400 nm gave 0.5
    const int sp = speedCode(p.speed);
    pump();
    connectStep("sending the settings");
    if (!command("V2", nullptr, 5000, error)) return false;          // absorbance (V1 would be %T)
    if (std::isfinite(p.slitNm) && !command("S" + QByteArray::number(slitCode(p.slitNm)), nullptr, 30000, error))
        return false;
    if (stop) {
        if (error) *error = "stopped before the scan started";
        return false;
    }
    if (!command("J" + QByteArray::number(sp), nullptr, 5000, error, true)) return false;
    const QByteArray cmd = "L" + wavelengthHex(p.startNm, true) + wavelengthHex(p.endNm, true) +
                           QByteArray::number(intervalCode(step));
    const int expected = int(std::lround((p.startNm - p.endNm) / step)) + 1;   // exact counts seen for all six
    connectStep("scanning");
    Spectrum s;
    s.instrument = kind();
    s.ordinate = kAbs;
    s.time = QDateTime::currentDateTime();
    QVector<double> values;
    auto onFrame = [&](const QByteArray& f) {
        qint32 v;
        if (!f.startsWith('L') || !parseSigned24(f.mid(1), &v)) {
            m_io->note("unexpected frame during the scan: " + QString::fromLatin1(f));
            return;
        }
        values.append(toAbsorbance(v));
        if (progress) {
            Spectrum part = s;
            part.y = values;
            for (int i = 0; i < values.size(); ++i) part.x.append(p.startNm - step * i);
            progress(values.size(), std::max(expected, int(values.size())), part);
        }
    };
    // very slow is several times slower than fast; 60 s of silence is far beyond any gap seen
    bool stopped = false;
    if (!command(cmd, nullptr, 60000, error, false, onFrame, &stop, &stopped)) return false;
    if (values.size() < 2) {
        if (error) *error = QStringLiteral("the scan returned %1 points").arg(values.size());
        return false;
    }
    if (!stopped && values.size() != expected)
        m_io->note(QStringLiteral("the scan returned %1 points, %2 expected").arg(values.size()).arg(expected));
    for (int i = 0; i < values.size(); ++i) s.x.append(p.startNm - step * i);
    s.y = values;
    s.meta["start_nm"] = p.startNm;
    s.meta["end_nm"] = p.endNm;
    s.meta["step_nm"] = step;
    s.meta["speed"] = speeds().value(sp - 1);
    if (std::isfinite(p.slitNm)) s.meta["slit_nm"] = p.slitNm;
    if (stopped) s.meta["stopped"] = true;
    *out = s;
    QString e2;   // back to the start wavelength, as the vendor program did (also after its Stop)
    connectStep(QStringLiteral("returning to %1 nm").arg(p.startNm, 0, 'g', 6));
    if (!command("W" + wavelengthHex(p.startNm, false), nullptr, 60000, &e2))
        m_io->note("going back to the start wavelength failed: " + e2);
    if (stopped) {
        if (error) *error = QStringLiteral("stopped after %1 of %2 points").arg(values.size()).arg(expected);
        return false;
    }
    return true;
}

bool ShimadzuDriver::autoZero(QString* error) {
    pump();
    return command("X", nullptr, 30000, error, true);
}

bool ShimadzuDriver::baseline(const ScanParams& p, const ProgressFn& progress, const std::atomic_bool&, QString* error) {
    if (!validate(p, error)) return false;
    pump();
    if (!command("J" + QByteArray::number(speedCode(p.speed)), nullptr, 5000, error, true)) return false;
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
    m_io->note("baseline done");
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
    if (m_sample && dichromate()) return a + dichromateA(nm);
    if (m_sample) a += sampleAmount() * 0.85 * std::exp(-0.5 * std::pow((nm - 520) / 35, 2)) +
                       reactantAmount() * 0.7 * std::exp(-0.5 * std::pow((nm - 420) / 40, 2)) + 0.12 * std::exp(-(nm - 190) / 60);
    return a;
}

bool ShimadzuSimulator::setOption(const QString& key, const QJsonValue& value, QString* error) {
    if (key == "power_on") {
        if (value.toBool())   // unsolicited frames without ENQ, about 22 s apart (seen: 270 s for all twelve)
            for (char step = 'B'; step <= 'M'; ++step) send(frame(QByteArray("I") + step + '0'), m_stepS);
        return true;
    }
    if (key == "cold") {
        m_initialised = !value.toBool();
        return true;
    }
    if (key == "answer") {   // emulation experiments: "Q=Q1,S=S5" answers those commands with those frames
        for (const QString& kv : value.toString().split(',', Qt::SkipEmptyParts)) {
            const int eq = kv.indexOf('=');
            if (eq > 0) m_answers[kv.left(eq).toLatin1()] = kv.mid(eq + 1).toLatin1();
        }
        return true;
    }
    if (key == "self_test_s") {
        m_stepS = value.toDouble(22.5);
        return true;
    }
    return Simulator::setOption(key, value, error);
}

void ShimadzuSimulator::sendNext() {
    if (m_script.empty()) {
        m_waitAck = false;
        m_streaming = false;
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
    if (!m_waitAck) sendNext();
}

void ShimadzuSimulator::onBytes(const QByteArray& bytes) {
    for (const Token& t : m_parser.feed(bytes)) {
        if (m_hung) continue;   // as the real instrument after Y before initialisation: silent until power-off
        const bool afterEsc = m_esc;
        m_esc = t.type == Token::Esc;
        switch (t.type) {
        case Token::Eot:
            if (afterEsc) send(QByteArray(1, m_initialised ? ACK : NAK), 0.01);   // ESC EOT probe (seen)
            break;
        case Token::Enq:
            if (afterEsc) {   // ESC ENQ drops whatever the instrument still had to send: the Stop during a scan
                // (seen), and before a new action while an answer is in flight (UVPC does this, seen in emulation)
                m_script.clear();
                m_waitAck = m_streaming = false;
            }
            send(QByteArray(1, ACK), 0.007);
            break;
        case Token::Ack:
            if (m_waitAck) sendNext();
            break;
        case Token::Frame:
            send(QByteArray(1, ACK), 0.01);
            handle(t.payload);
            break;
        default: break;   // ESC, bad frames
        }
    }
}

void ShimadzuSimulator::handle(const QByteArray& p) {
    std::normal_distribution<double> noise(0, 0.0004);
    auto done = [this](double delay) {
        m_script.push_back({QByteArray(1, EOT), delay});
        if (!m_waitAck) sendNext();
    };
    auto value = [&](double nm) { return signed24Hex(qint32(std::lround((absorbanceAt(nm) + drift() + noise(m_rng)) * 65536))); };
    if (!m_initialised) {   // seen before Photometer On: C, A (echo), B, I; Y hangs the instrument
        if (p == "C") return reply({"C1"}, 0.01);
        if (p.startsWith('A')) return reply({p}, 0.02);
        if (p == "B") return reply({"B1"}, 0.01);
        if (p == "I") {   // answers without ENQ, ACKed by the PC
            send(frame("IA0"), 0.8);
            send(frame("I@Rev.A(7D 4F)"), 2.2);
            for (char step = 'B'; step <= 'M'; ++step) send(frame(QByteArray("I") + step + '0'), m_stepS);
            m_initialised = true;
            return;
        }
        if (p == "Y" || p == "Z") {
            m_hung = true;
            return;
        }
        return;
    }
    if (m_answers.contains(p)) return reply({m_answers.value(p)}, 0.02);
    if (p == "C") return reply({"C1"}, 0.01);
    if (p == "Y") return reply({m_wiOn ? "Y1" : "Y0"}, 0.01);
    if (p == "Z") return reply({m_d2On ? "Z1" : "Z0"}, 0.01);
    if (p == "Y0" || p == "Y1") { m_wiOn = p == "Y1"; return done(0.3); }
    if (p == "Z0" || p == "Z1") { m_d2On = p == "Z1"; return done(p == "Z1" ? 2.0 : 0.3); }
    if (p == "?") return reply({"?0"}, 0.04);
    if (p == "V") return reply({"V2"}, 0.03);
    if (p == "U") return reply({"U4000"}, 0.015);
    if (p == "R") return reply({"R" + value(m_wl / 10.0)}, 0.06);
    if (p == "W") return reply({"W" + QByteArray::number(m_wl, 16).rightJustified(4, '0').toUpper()}, 0.07);
    if (p.size() == 2 && p[0] == 'S') return done(p == "S5" ? 3.5 : 0.4);
    if (p == "X") return done(2.4);
    if (p.startsWith('W') && p.size() == 5) {
        const int to = p.mid(1).toInt(nullptr, 16);
        const double t = 0.5 + std::abs(to - m_wl) / 10.0 * 0.025;
        m_wl = to;
        return done(t);
    }
    if (p.startsWith('L') && p.size() == 10) {
        static const int tenthsPer[] = {0, 0, 1, 2, 5, 10, 20};   // 0.05 nm: two points per 0.1 nm
        const int a = p.mid(1, 4).toInt(nullptr, 16), b = p.mid(5, 4).toInt(nullptr, 16), code = p[9] - '0';
        QVector<QByteArray> frames;
        if (code == 1)
            for (int w2 = a * 2; w2 >= b * 2; --w2) frames.append("L" + value(w2 / 20.0));
        else
            for (int w = a; w >= b; w -= tenthsPer[code]) frames.append("L" + value(w / 10.0));
        m_wl = b;
        m_streaming = true;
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
        if (!m_waitAck) sendNext();
        return;
    }
    done(0.01);   // J1..J4, V1, V2, H0e10, K206c, (0, #01, &0: ACK and EOT
}

}  // namespace uvvis
