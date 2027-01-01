// The simulated GBC UV/VIS 920: status bytes, timing and data frames as in the recordings and as seen in the instrument test
// (protocols/gbc-920.md).
#include "core/gbc920.h"

#include <algorithm>
#include <cmath>

namespace uvvis {

using namespace gbc920;

static double band(double nm, double centre, double sigma) {
    const double d = (nm - centre) / sigma;
    return std::exp(-0.5 * d * d);
}

double Gbc920Simulator::absorbanceAt(double nm) const {
    if (dichromate()) return dichromateA(nm);
    return sampleAmount() * (0.80 * band(nm, 520, 22) + 0.35 * band(nm, 640, 30) + 0.02)
           + reactantAmount() * 0.6 * band(nm, 420, 18);
}

// between the points of a table; x rising
static double table(const QVector<QPair<double, double>>& t, double x) {
    if (x <= t.first().first) return t.first().second;
    for (int i = 1; i < t.size(); ++i)
        if (x <= t[i].first)
            return t[i - 1].second + (t[i].second - t[i - 1].second) * (x - t[i - 1].first) / (t[i].first - t[i - 1].first);
    return t.last().second;
}

// Measured with empty beams, 2026-12-23: the sample beam is the weaker one, more so with the tungsten lamp.
double Gbc920Simulator::offsetAt(double nm) const { return offsetAt(nm, nm <= kLampChangeNm); }
double Gbc920Simulator::offsetAt(double nm, bool deuterium) const {
    static const QVector<QPair<double, double>> d2 = {{190, 0.003}, {200, 0.007}, {250, 0.013}, {300, 0.018}, {350, 0.022}},
                                                w = {{350, 0.050}, {520, 0.050}, {800, 0.0465}, {900, 0.045}};
    return table(deuterium ? d2 : w, nm);
}

// The detector voltage the instrument sets, and the counts it then gets in the reference beam (slit 0.2 nm). Measured at
// 190, 200, 250, 300, 410, 500, 520, 800 and 900 nm; between them: a guess.
static double voltageAt(double nm, bool d2) {
    static const QVector<QPair<double, double>> u = {{190, 3840}, {200, 2868}, {250, 2281}, {300, 2993}, {350, 3500}, {400, 3840}},
                                                w = {{350, 2900}, {410, 2350}, {500, 2204}, {520, 2230}, {650, 2700}, {780, 3840}};
    return table(d2 ? u : w, nm);
}
static double countsAt(double nm, bool d2) {
    static const QVector<QPair<double, double>> u = {{190, 15200}, {200, 26800}, {250, 27700}, {300, 27300}, {400, 15000}, {480, 6000}, {650, 500}},
                                                w = {{350, 25000}, {410, 26400}, {500, 26500}, {520, 27900}, {780, 26000}, {800, 22100}};
    if (!d2 && nm > 800) return 22100 * std::pow(97 / 22100.0, (nm - 800) / 100);   // 97 counts at 900 nm
    return table(d2 ? u : w, nm);
}

bool Gbc920Simulator::setOption(const QString& key, const QJsonValue& value, QString* error) {
    advance();   // what was sent so far keeps the old setting
    const bool on = value.toBool();
    if (key == "cold") m_cold = on;
    else if (key == "door_open") m_door = on;
    else if (key == "off") m_off = on;
    else if (key == "drop_frame") m_dropNext = on;
    else if (key == "ignore_stop") m_ignoreStop = on;
    else if (key == "lamp_fails") m_lampFails = on;
    else if (key == "single_a5") m_parser.setDoubled(!(m_singleA5 = on));
    else if (key == "no_data") m_noData = on;
    else if (key == "mirror_stuck") m_mirrorStuck = on;
    else if (key == "max_speed") m_maxSpeed = value.toInt();
    else if (key == "cell_spacing") m_spacing = value.toDouble(210);
    else if (key == "blocked_cell") m_blockedCell = value.toInt();
    else if (key == "changer") {
        const QString s = value.toString();
        if (!QStringList{"ok", "jammed", "stuck", "absent"}.contains(s)) {
            if (error) *error = "changer: ok, jammed, stuck or absent";
            return false;
        }
        m_changerState = s;
    } else if (key == "garbage") {
        if (on) sendAt(QByteArray("\x81\x19\x07", 3), now());
    } else if (!Simulator::setOption(key, value, error)) {
        if (error && error->endsWith(")")) error->insert(error->size() - 1, ", cold, door_open, off, drop_frame, garbage, ignore_stop, lamp_fails, changer, single_a5, max_speed, no_data, mirror_stuck, cell_spacing, blocked_cell");
        return false;
    }
    return true;
}

QJsonValue Gbc920Simulator::option(const QString& key) const {
    if (key == "cold") return m_cold;
    if (key == "door_open") return m_door;
    if (key == "off") return m_off;
    if (key == "drop_frame") return m_dropNext;
    if (key == "ignore_stop") return m_ignoreStop;
    if (key == "lamp_fails") return m_lampFails;
    if (key == "changer") return m_changerState;
    if (key == "single_a5") return m_singleA5;
    if (key == "no_data") return m_noData;
    if (key == "mirror_stuck") return m_mirrorStuck;
    if (key == "max_speed") return m_maxSpeed;
    if (key == "cell_spacing") return m_spacing;
    if (key == "blocked_cell") return m_blockedCell;
    return Simulator::option(key);
}

// Seconds into one of the two runs of the initialisation, on the time of the second; the first is 17 s longer.
double Gbc920Simulator::runAt(double t) const { return t - m_actionStart - (m_firstRun ? 17 : 0); }

int Gbc920Simulator::posAt(double t) const {
    if (m_action == Init) {   // 625 nm (the lamp), down to zero, 20 nm (the slit), 256 nm (the deuterium lamp), back
        const double u = runAt(t);
        return position(u < 26 ? 625 : u < 35 ? std::max(0.0, 625 - 75 * (u - 26)) : u < 41 ? 30 - 4 * (u - 35)
                        : u < 59.6 ? 20 : u < 75 ? 256 : 377);
    }
    if (m_action == Scanning) {
        if (t < m_dataStart) return m_pos;
        const int j = int((t - m_dataStart) * kFramesPerSecond);   // runs ahead in steps of 256
        const int at = position(m_scanFrom - j * m_scanPerFrame);
        return std::max(m_low - 46, at - at % 256);
    }
    if (t >= m_slewEnd || m_slewEnd <= m_slewStart) return m_pos;
    return m_from + int((m_pos - m_from) * (t - m_slewStart) / (m_slewEnd - m_slewStart));
}

int Gbc920Simulator::changerAt(double t) const {
    if (t >= m_motorEnd || m_motorEnd <= m_motorStart || m_changerState != "ok") return m_changer;
    return m_changerFrom + int((m_changer - m_changerFrom) * (t - m_motorStart) / (m_motorEnd - m_motorStart));
}

QByteArray Gbc920Simulator::statusFrame(double t) const {
    QByteArray f(26, 0);
    f[0] = 25;
    f[1] = 'S';
    const bool preparing = m_action == Scanning && t < m_dataStart;
    int queued = int(m_queue.size()) + (preparing ? 1 : 0);
    const double run = m_action == Init ? runAt(t) : 0;
    const bool lampStep = run > 59.6 && run < 75;   // the deuterium lamp in the beam
    if (m_action == Init) queued = m_firstRun ? 2 : 1;
    int grating = t < m_slewEnd ? 1 : 0;
    if (m_action == Init) grating = 5;
    else if (m_action == Scanning) {
        const double left = m_dataStart - t, over = t - (m_dataStart + m_frames / kFramesPerSecond);
        grating = preparing ? (left > 1.3 ? 1 : left > 0.75 ? 6 : 2) : over < 0 || m_stopped ? 4 : 3;
    } else if (m_cold && m_door) {   // waits for the compartment to be closed
        grating = 5;
        queued = 1;
    }
    f[2] = char(queued);
    f[3] = char(grating);
    f[4] = m_action == Init ? (run > 41.4 && run < 56) || (run > 59.6 && run < 71.8) : t < m_slitEnd;
    f[5] = char(m_cold && m_door ? 2 : t < m_filterEnd ? 1 : 0);
    const bool lampPending = m_d2Pending && (m_lampFails || t < m_lampOn);
    f[6] = (m_action == Init && std::fmod(t - m_actionStart, 1.8) > 0.9) || lampPending || t < m_mirrorEnd;
    f[7] = char(t < m_motorEnd ? (m_homing ? 2 : 1) : 0);
    f[9] = m_action == Init ? (m_firstRun || run > 25.6) && run < 59.6 : m_cold;
    f[10] = m_door;
    f[11] = (m_action == Scanning || m_action == Reading) && t >= m_dataStart && m_sent < m_frames;
    f[12] = m_action == Init || m_d2 || (m_d2Pending && !lampPending);
    const int gain = m_door ? 256 : m_cold ? 512 : int(voltageAt(wavelength(posAt(t)), m_mirror));
    f[14] = char(gain & 0xFF);
    f[15] = char(gain >> 8);
    const int pos = posAt(t);
    f[16] = char(pos & 0xFF);
    f[17] = char(pos >> 8);
    f[18] = char(m_action == Init ? (run > 41.4 && run < 59.6 ? 2 : 20) : m_slit);
    f[19] = char(m_action == Init ? (run < 25.6 ? 5 : run < 34.7 ? 1 : run < 59.6 ? 0 : 2) : m_filter);
    const int changer = changerAt(t);
    f[21] = char(changer & 0xFF);
    f[22] = char(changer >> 8);
    f[20] = m_action == Init ? lampStep || (run > 25 && run < 25.6) : m_mirror && t >= m_mirrorEnd;
    f[25] = m_cold || m_action == Init ? 0 : m_double;
    return f;
}

QByteArray Gbc920Simulator::dataFrame(double nm) {
    std::normal_distribution<double> noise(0, 1);
    double s = 0, r = 0;
    if (!m_door) {
        r = countsAt(nm, false);   // tungsten lamp
        if (nm < 350) r *= std::exp((nm - 350) / 15);
        if (m_mirror) {   // deuterium lamp, with its two lines in the visible
            const bool lit = m_d2 || (m_d2Pending && !m_lampFails);
            r = !lit ? 0 : countsAt(nm, true) + 28000 * band(nm, 485.74, 0.15) + 35000 * band(nm, 655.68, 0.13);   // as read there
        }
        s = r * std::pow(10.0, -(offsetAt(nm, m_mirror) + absorbanceAt(nm) + drift()));
        // the holder: windows 90 steps wide at half height, their middles 15 steps beyond the cells' places, walls between
        const int cell = int(std::lround((m_changer - 15) / m_spacing));
        s *= cell + 1 == m_blockedCell ? 0 : std::clamp((60 - std::abs(m_changer - 15 - cell * m_spacing)) / 30, 0.0, 1.0);
        r += noise(m_rng) * std::sqrt(r) * 0.08;
        s += noise(m_rng) * std::sqrt(s) * 0.08;
    }
    const auto count = [&](double v) { return std::max(0, std::min(65535, int(std::lround(kDark + v + noise(m_rng))))); };
    QByteArray f("\x05" "C");
    return f + u16(count(s)) + u16(count(r));
}

void Gbc920Simulator::start(const QByteArray& body, double t) {
    const auto word = [&body](int i) { return quint8(body[i]) | (quint8(body[i + 1]) << 8); };
    const int cmd = quint8(body[0]), n = body.size();
    if (m_noData && (cmd == 0x07 || cmd == 0x08)) return;
    if (cmd == 0x05 && n == 3) {
        m_from = posAt(t);
        m_pos = word(1);
        m_slewStart = t;
        m_slewEnd = t + 0.7 + std::abs(m_pos - m_from) / 10800.0;
    } else if (cmd == 0x03 && n == 2) {
        const int f = std::min(7, int(quint8(body[1])));
        m_filterEnd = t + 0.45 * std::abs(f - m_filter);
        m_filter = f;
    } else if (cmd == 0x06 && n == 2) {
        if (body[1] != m_slit) m_slitEnd = t + 12;
        m_slit = body[1];
    } else if (cmd == 0x0C) {
        m_action = Init;
        m_d2 = true;
        m_actionStart = t;
        m_firstRun = !m_queue.empty() && quint8(m_queue.front().body[0]) == 0x0C;
        m_actionEnd = t + (m_firstRun ? 94 : 77);
    } else if (cmd == 0x09 && n == 2) {
        if (!body[1]) m_d2 = m_d2Pending = false;
        else if (!m_d2) {
            m_d2Pending = true;
            m_lampOn = t + 0.5;
        }
    } else if (cmd == 0x04 && n == 2) {
        if (m_mirrorStuck) return;
        if (m_mirror != (body[1] != 0)) m_mirrorEnd = t + 0.4;
        m_mirror = body[1] != 0;
    } else if (cmd == 0x0A && n == 2) {
        m_double = body[1] != 0;
    } else if ((cmd == 0x13 && n == 6) || (cmd == 0x12 && n == 5)) {
        const int to = cmd == 0x13 ? 0 : m_changer + (body[1] ? 1 : -1) * word(2);
        if (m_changerState == "jammed" && to != m_changer) m_motorEnd = 1e12;
        else if (m_changerState == "ok") {   // 400 steps per second, half of that on the way home
            m_homing = cmd == 0x13;
            m_changerFrom = m_changer;
            m_motorStart = t;
            m_motorEnd = t + std::abs(std::max(0, to) - m_changer) / (m_homing ? 200.0 : 400.0);
            m_changer = std::max(0, to);
        }
    } else if (cmd == 0x14) {
        m_motorEnd = std::min(m_motorEnd, t);
    } else if (cmd == 0x08 && n == 3) {
        m_action = Reading;
        m_actionStart = t;
        m_dataStart = t + 0.03;
        m_frames = word(1);
        m_scanFrom = wavelength(m_pos);
        m_scanPerFrame = 0;
        m_actionEnd = m_dataStart + m_frames / kFramesPerSecond;
    } else if (cmd == 0x07 && n == 9) {
        m_action = Scanning;
        m_actionStart = t;
        m_low = word(1);
        m_frames = word(7);
        const bool slow = word(5) == 16;
        m_stopped = false;
        m_dataStart = t + (word(5) < 40 ? slow ? 3.4 : 4.2 : word(5) < 90 ? 2.5 : 1.8);
        m_scanFrom = wavelength(word(3)) - 0.02;   // from there on, not from where the grating was
        m_scanPerFrame = slow ? intervals()[2].nm / 16 : nmPerFrame(word(5));
        m_drop = m_maxSpeed && word(5) > m_maxSpeed ? m_frames / 2 : -1;
        m_actionEnd = m_dataStart + m_frames / kFramesPerSecond + 1.5;
    }
    if (m_action == Reading || m_action == Scanning) {
        m_sent = 0;
        if (m_dropNext || m_action == Reading) m_drop = m_dropNext ? m_frames / 2 : -1;
        m_dropNext = false;
    }
}

bool Gbc920Simulator::step(double t) {
    if (m_action == Reading || m_action == Scanning) {
        while (m_sent < m_frames) {   // a little ahead, so that the bytes arrive at their time
            const double due = m_dataStart + (m_sent + 1) / kFramesPerSecond;
            if (due > t + 0.1) return false;
            if (m_sent != m_drop) sendAt(dataFrame(m_scanFrom - m_sent * m_scanPerFrame), due);
            ++m_sent;
        }
    }
    if (m_action != None) {
        if (t < m_actionEnd) return false;
        if (m_action == Scanning) {
            m_pos = m_from = m_low - 46;   // it runs on a little
            m_slewEnd = 0;
        }
        if (m_action == Init) {
            m_cold = false;
            m_filter = 2;
            m_slit = 20;
            m_pos = m_from = 18950;
        }
        m_action = None;
        if (!m_queue.empty()) m_queue.front().at = std::max(m_queue.front().at, m_actionEnd);
        return true;
    }
    if (m_queue.empty()) return false;
    const Queued q = m_queue.front();
    const int cmd = quint8(q.body[0]);
    double at = q.at + 0.05;
    if (cmd == 0x07 || cmd == 0x08 || cmd == 0x0C) at = std::max(at, std::max(m_slewEnd, std::max(m_slitEnd, m_filterEnd)));
    if (at > t) return false;
    m_queue.pop_front();
    start(q.body, at);
    return true;
}

// 02: the running transfer ends (what is already on its way still arrives), and nothing waits any more.
void Gbc920Simulator::stopTransfer(double t) {
    if (m_ignoreStop) return;
    m_queue.clear();
    if (m_action != Reading && m_action != Scanning) return;
    if (m_action == Scanning) {
        const int at = t < m_dataStart ? m_pos : position(m_scanFrom - (t - m_dataStart) * kFramesPerSecond * m_scanPerFrame);
        m_low = std::max(m_low, at);
    }
    if (t < m_dataStart) m_dataStart = t;
    m_frames = m_sent;
    m_stopped = true;
    m_actionEnd = t + (m_action == Scanning ? 5 : 0);
}

int Gbc920Simulator::port() const { return m_changerState == "absent" ? 0xC2 : 0xEA | (m_changer != 0); }

void Gbc920Simulator::advance() {
    const double t = now();
    while (step(t)) {}
}

void Gbc920Simulator::onBytes(const QByteArray& bytes) {
    if (m_off) return;
    advance();
    const double t = now();
    for (const QByteArray& f : m_parser.feed(bytes)) {
        if (f[1] != char(0x20)) continue;   // nothing else is fitted
        const QByteArray body = f.mid(3);
        switch (quint8(body[0])) {
        case 0x01: sendAt(statusFrame(t), t + 0.02); break;
        case 0x11: sendAt(QByteArray("\x03P\x41", 3) + char(port()), t + 0.02); break;
        case 0x0D: sendAt(QByteArray("\x03I\x03\x01", 4), t + 0.1); break;
        case 0x0E: sendAt(QByteArray("\x05N\x23\x16\x77\x3A", 6), t + 0.1); break;
        case 0x02: stopTransfer(t); break;
        default: m_queue.push_back({t, body});
        }
    }
}

}  // namespace uvvis
