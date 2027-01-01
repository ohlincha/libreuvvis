// The VWR UV-3100PC simulator: answers as the vendor program expects the instrument to (protocols/vwr-uv-3100pc.md).
// Rates and timing are guesses (no instrument seen yet); spectra are synthetic.
#include "core/vwr.h"

#include "core/vwrlink.h"

#include <QJsonArray>
#include <QtEndian>
#include <cstring>

namespace uvvis {

using namespace vwr;

static constexpr double kLiveRate = 10;      // live readings per second
static constexpr double kSlew = 2000;        // nm x 10 per second
static constexpr double kPointRate = 50;     // scan points per second
static constexpr double kReference = 50000;  // reference counts (one channel: a u16)

static double band(double nm, double centre, double width) { return std::exp(-std::pow((nm - centre) / width, 2)); }

double VwrSimulator::emptyAt(double nm) const { return 0.03 + 0.02 * (nm - 600) / 500 + 0.04 * band(nm, 200, 15); }

double VwrSimulator::absorbanceAt(double nm) const {
    if (dichromate()) return emptyAt(nm) + dichromateA(nm);
    return emptyAt(nm) + sampleAmount() * (0.05 + 0.8 * band(nm, 450, 30)) + reactantAmount() * 0.6 * band(nm, 420, 18);
}

static QByteArray f32(float f) {
    quint32 bits;
    std::memcpy(&bits, &f, 4);
    return u32(bits);
}

QByteArray VwrSimulator::reading(double nm10, bool scanPoint) {
    std::normal_distribution<double> noise(0, 0.0008);
    const double a = absorbanceAt(nm10 / 10.0) + drift() + noise(m_rng);
    const double T = std::pow(10.0, -a);
    if (m_channels == 2) {   // S float, R float, g1, g2: live T = S g2 / (R g1), scan T = S / R
        const double g1 = 2, g2 = 4, R = 40000;
        const double S = scanPoint ? R * T : R * T * g1 / g2;
        return f32(float(S)) + f32(float(R)) + u16(quint16(g1)) + u16(quint16(g2)) + u16(quint16(nm10));
    }
    const QByteArray b = f32(float(kReference * T)) + u16(quint16(kReference)) + QByteArray(2, '\0');
    return scanPoint || m_liveNm ? b + u16(quint16(nm10)) : b;
}

void VwrSimulator::reply(quint8 cmd, const QByteArray& data, double delay) {
    if (m_off) return;
    sendAt(code(frame(kFromInstrument, cmd, data), m_table), now() + delay);
}

void VwrSimulator::onBytes(const QByteArray& bytes) {
    advance();
    for (const Frame& f : m_parser.feed(bytes)) {
        m_commands.append(f);
        if (m_commands.size() > 5000) m_commands.remove(0, 1000);   // the recent ones (tests); a long run stays small
        handle(f);
    }
}

void VwrSimulator::handle(const Frame& f) {
    const QByteArray& d = f.data;
    if (f.cmd == 0x09) {
        bool ok = d.isEmpty() || d.size() == kLinkBytes;
        if (ok && !d.isEmpty() && m_keyTexts.size() == 3)
            ok = d == linkData(m_keyTexts[0], m_keyTexts[1], m_keyTexts[2]);
        if (m_refuse) ok = false;
        if (ok && m_linkReply >= 0 && !d.isEmpty()) {   // a set answer to the link data (FF: then 09 without data links)
            reply(0x09, QByteArray(1, char(m_linkReply)));
            return;
        }
        const bool late = ok && !d.isEmpty() && m_lateLink > 0;   // still starting: a step now, the answer much later
        if (late) reply(0x06, QByteArray(1, '\0'));
        reply(0x09, QByteArray(1, char(ok ? 1 : 0)), late ? m_lateLink : 0.002);
        if (ok && !m_linked) {
            m_linked = true;
            m_nextTick = now() + 0.1 + (late ? m_lateLink : 0);
            if (m_cold || !m_questions.isEmpty()) {   // the start-up steps, 0.2 s apart
                double t = 0.05;
                for (int n : {0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 15}) {
                    if (!m_questions.isEmpty() && n > m_questions.first()) {
                        reply(0x06, QByteArray(1, char(m_questions.first())), t);
                        m_waiting = true;
                        break;
                    }
                    reply(0x06, QByteArray(1, char(n)), t);
                    t += m_stepS;
                }
                m_cold = false;
            }
        } else if (ok && m_waiting && !m_questions.isEmpty()) {   // linked again while waiting at a question: asked again
            reply(0x06, QByteArray(1, char(m_questions.first())), 0.05);
        }
        return;
    }
    if (f.cmd == 0x01) {
        m_linked = m_scanning = false;
        m_target = -1;
        reply(0x01);
        return;
    }
    if (f.cmd == 0xF2 && m_waiting) {   // "No": the start-up goes on, to the next question if there is one
        if (!m_questions.isEmpty()) m_questions.removeFirst();
        if (m_muteAfterNo) m_off = true;
        reply(0x06, QByteArray(1, char(13)), 0.1);
        if (!m_questions.isEmpty()) {
            reply(0x06, QByteArray(1, char(m_questions.first())), 0.1);
            return;
        }
        m_waiting = false;
        reply(0x06, QByteArray(1, char(15)), 0.2);
        return;
    }
    if (!m_linked) return;   // no answer before the link (first contact with the instrument)
    switch (f.cmd) {
    // byte 2's low nibble is the number of channels (byte 1's differs, so that a mix-up shows)
    case 0x05: reply(0x05, QByteArray::fromHex(m_channels == 2 ? "00010223" : "00020123")); break;
    case 0x07: reply(0x07, QByteArrayLiteral("SIM 1.0\0")); break;
    case 0x0A:
        if (!m_text0A.isEmpty()) reply(0x0A, m_text0A.toLatin1() + '\0');
        break;
    case 0x10: {
        if (!m_dropLink.isEmpty()) {   // the instrument ends the link right after the questions
            m_linked = false;
            if (m_dropLink == "09") reply(0x09, QByteArray(1, '\0'));
            else reply(m_dropLink == "01" ? 0x01 : 0x02);
            break;
        }
        double t = 0.002;
        for (auto iv : {std::pair{0, 1}, {1, 0}, {2, 1}, {3, 1}, {4, 1}, {5, 1}, {6, 1}, {7, 1}, {8, 0}, {9, 1}}) {
            reply(0x10, QByteArray(1, char(iv.first)) + char(iv.second), t);
            t += 0.002;
        }
        if (m_warnings)   // both warnings, with the value 0 (the item number is what counts)
            for (int item : {0x0A, 0x0B}) {
                reply(0x10, QByteArray(1, char(item)) + char(0), t);
                t += 0.002;
            }
        break;
    }
    case 0x04:
        m_scanning = false;
        m_target = -1;
        reply(0x04);
        break;
    case 0x11:
        if (d.size() == 2) {
            (d[0] == 0 ? m_d2 : m_w) = quint8(d[1]);
            if (m_lampReply == "none") break;
            if (m_lampReply == "wrong") reply(0x11, d.left(1) + char(d[1] ? 0 : 1));
            else reply(0x11, d);
        }
        break;
    case 0x16: break;   // the vendor program reads no answer
    case 0x17:
        if (d.size() == 4) {
            const quint32 t = qFromBigEndian<quint32>(d.constData());
            if (t < 1900 || t > 11000) break;
            if (m_gotoMode == "ff_only") {   // there at once; only FF 17, the readings carry the wavelength
                m_nm = int(t);
                reply(0xFF, QByteArray(1, char(0x17)), 0.05);
            } else if (m_gotoMode == "wrong_stop") {   // stops 5 nm off and says it arrived
                m_nm = int(t) + 50;
                reply(0x17, QByteArray(2, '\0') + u16(quint16(m_nm)), 0.05);
                reply(0xFF, QByteArray(1, char(0x17)), 0.05);
            } else {
                m_target = int(t);
            }
        }
        break;
    case 0x30:
        if (d.size() == 13) {
            m_set[0] = qFromBigEndian<quint32>(d.constData());
            m_set[1] = qFromBigEndian<quint32>(d.constData() + 4);
            m_set[2] = qFromBigEndian<quint16>(d.constData() + 8);
            m_filter = quint8(d[12]);
            reply(0x30);
        }
        break;
    case 0x33:
        if (m_set[2] && m_set[0] > m_set[1]) {
            m_scanning = true;
            m_target = -1;
            m_scanNm = int(m_set[0]);
            m_scanEnd = int(m_set[1]);
            m_scanStep = int(m_set[2]);
            m_nextPoint = now() + 0.3;
            m_nm = m_scanNm;
            reply(0x33);
        }
        break;
    default: break;   // the others are never sent by LibreUVVis
    }
}

void VwrSimulator::advance() {
    if (m_askLink && !m_off) {   // the instrument asks for the link (00) as soon as the port is open
        m_askLink = false;
        sendAt(code(frame(kFromInstrument, 0x00), m_table), now());
    }
    if (!m_linked || m_off) return;
    const double t = now();
    if (m_scanning) {
        const double rate = kPointRate * 5.0 / std::max<int>(5, m_filter);
        while (m_scanning && m_nextPoint <= t) {
            if (m_scanNm < m_scanEnd) {
                if (m_scanEndMode == "point")   // one point after the last instead of 38
                    sendAt(code(frame(kFromInstrument, 0x3F, reading(m_scanNm, true)), m_table), m_nextPoint);
                else if (m_scanEndMode != "unlink_only")
                    sendAt(code(frame(kFromInstrument, 0x38), m_table), m_nextPoint);
                if (m_scanEndMode == "unlink" || m_scanEndMode == "unlink_only") {   // the link ends with (or instead of) the end frame
                    sendAt(code(frame(kFromInstrument, 0x02), m_table), m_nextPoint);
                    m_linked = false;
                }
                if (m_scanEndMode == "extra")   // points after the end, which must not count
                    for (int k = 1; k <= 2; ++k)
                        sendAt(code(frame(kFromInstrument, 0x3F, reading(m_scanEnd, true)), m_table), m_nextPoint + 0.001 * k);
                m_scanning = false;
                break;
            }
            QByteArray pt = reading(m_scanNm, true);
            if (!m_pointNm) pt.chop(2);   // without the wavelength field
            sendAt(code(frame(kFromInstrument, 0x3F, pt), m_table), m_nextPoint);
            m_nm = m_scanNm;
            m_scanNm -= m_scanStep;
            m_nextPoint += 1.0 / rate;
        }
        m_nextTick = std::max(m_nextTick, t);
        return;
    }
    if (m_nextTick < t - 2) m_nextTick = t - 2;   // nobody listened for a while: no flood of old readings
    while (m_nextTick <= t) {
        const double at = m_nextTick;
        m_nextTick += 1 / kLiveRate;
        if (m_target >= 0) {   // moving: positions, then "arrived"
            const int dt = int(kSlew / kLiveRate);
            m_nm += std::clamp(m_target - m_nm, -dt, dt);
            sendAt(code(frame(kFromInstrument, 0x17, QByteArray(2, '\0') + u16(quint16(m_nm))), m_table), at);
            if (m_nm == m_target) {
                m_target = -1;
                if (!m_noFf) sendAt(code(frame(kFromInstrument, 0xFF, QByteArray(1, char(0x17))), m_table), at);
            }
            continue;
        }
        sendAt(code(frame(kFromInstrument, 0x22, reading(m_nm)), m_table), at);
    }
}

bool VwrSimulator::setOption(const QString& key, const QJsonValue& v, QString* error) {
    if (key == "cold") m_cold = v.toBool();
    else if (key == "question") {   // 7, 14, or a list of them in turn (one F2 each)
        m_questions.clear();
        for (const QJsonValue& x : v.isArray() ? v.toArray() : QJsonArray{v})
            if (x.toInt() == 7 || x.toInt() == 14) m_questions << x.toInt();
        if (m_questions.isEmpty()) m_waiting = false;   // cleared: nothing is asked any more
    } else if (key == "step_s") m_stepS = std::clamp(v.toDouble(0.2), 0.01, 60.0);
    else if (key == "ask") {   // a question now, after connecting (7 or 14); waits for F2
        const int q = v.toInt();
        if (q != 7 && q != 14) {
            if (error) *error = QStringLiteral("ask: 7 or 14");
            return false;
        }
        m_questions = {q};
        m_waiting = true;
        reply(0x06, QByteArray(1, char(q)));
    } else if (key == "live_nm") m_liveNm = v.toBool();
    else if (key == "drop_link") m_dropLink = v.toString();
    else if (key == "unlink") {   // the instrument ends the link now (02)
        m_linked = false;
        reply(0x02);
    } else if (key == "relink") reply(0x09, QByteArray(1, char(1)));   // an unsolicited 09 01, now
    else if (key == "text_0a") m_text0A = v.toString();   // the answer to 0A ("": none)
    else if (key == "late_link") m_lateLink = std::max(0.0, v.toDouble());
    else if (key == "send_0a") reply(0x0A, v.toString().toLatin1() + '\0');   // an unsolicited 0A, now
    else if (key == "link_reply") m_linkReply = v.toInt(-1);
    else if (key == "ask_link") m_askLink = v.toBool();
    else if (key == "mute_after_no") m_muteAfterNo = v.toBool();
    else if (key == "warnings") m_warnings = v.toBool();
    else if (key == "scan_end") m_scanEndMode = v.toString();
    else if (key == "channels") m_channels = v.toInt() == 2 ? 2 : 1;
    else if (key == "point_nm") m_pointNm = v.toBool();
    else if (key == "goto") m_gotoMode = v.toString();
    else if (key == "lamp_reply") m_lampReply = v.toString();
    else if (key == "refuse_link") m_refuse = v.toBool();
    else if (key == "instrument_table") {   // frames coded as the instrument codes them (playing it for the vendor program)
        m_table = v.toBool() ? instrumentTable() : simulatorTable();
        m_parser.setTable(m_table);
    }
    else if (key == "off") m_off = v.toBool();
    else if (key == "no_ff") m_noFf = v.toBool();
    else if (key == "key_texts") {
        m_keyTexts.clear();
        for (const QJsonValue& x : v.toArray()) m_keyTexts << x.toString();
    } else return Simulator::setOption(key, v, error);
    return true;
}

QJsonValue VwrSimulator::option(const QString& key) const {
    if (key == "cold") return m_cold;
    if (key == "question") return m_questions.isEmpty() ? 0 : m_questions.first();
    if (key == "refuse_link") return m_refuse;
    if (key == "off") return m_off;
    if (key == "no_ff") return m_noFf;
    if (key == "wavelength") return m_nm / 10.0;
    if (key == "d2") return m_d2;
    if (key == "w") return m_w;
    return Simulator::option(key);
}

}  // namespace uvvis
