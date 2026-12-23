#include "core/gbctest.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

namespace uvvis {

using namespace gbc920;

std::atomic_bool GbcTest::s_interrupted{false};

static QString hex(const QByteArray& b) { return QString::fromLatin1(b.toHex(' ')).toUpper(); }
static double round2(double v) { return std::round(v * 100) / 100; }
static const QByteArray kHome = QByteArray("\x00\x41\x01\x00\x02", 5);

// ======================================================================= the steps

const QVector<GbcTest::Step>& GbcTest::steps() {
    static const QVector<Step> v = {
        {0, "Status, model and accessory", {"01", "0D", "11 41"},
         "at rest; model 920, version 2.00; accessory EA = cell changer",
         "another model or accessory is fitted", "", 3, false, {}},
        {1, "Stop a reading", {"08, 800 data (10 s)", "02 after 2 s"},
         "the data end early and the instrument is at rest within two status replies",
         "the data run on to 800: 02 does not stop, and a scan can only be left to end", "", 10, false, {0}},
        {2, "Stop a scan", {"05 to 520 nm", "07, 520 to 500 nm at 48 nm/min", "02 after 5 s, once data come", "05 to 500 nm"},
         "the grating stops, then goes to 500 nm",
         "if the grating is heard to go on past the end of the scan: switch the instrument off", "grating", 20, true, {0, 1}},
        {3, "Go to 501.06 nm (a byte A5 in the command)", {"05 A5 A5 62"}, "the instrument reports 501.06 nm",
         "another wavelength (844 nm is likely), or no answer to the next question", "grating", 6, true, {0}},
        {4, "Filters 3 and 2", {"03 03", "03 02", "03 04", "a reading of 1 s at each"},
         "the wheel turns each time and the filter number follows", "the wheel does not arrive", "filter wheel", 20, true, {0}},
        {5, "Deuterium lamp on", {"09 01"}, "the instrument reports the lamp on, at most 60 s later",
         "the lamp is switched off again and not tried once more", "nothing moves; the lamp lights", 60, true, {0}},
        {6, "Source mirror to the deuterium lamp, 300 nm", {"04 01", "05 to 300 nm", "03 03", "08, 80 data"},
         "the mirror arrives; clearly more than 1000 counts", "1000 counts: no light from this lamp",
         "source mirror, grating, filter wheel", 25, true, {0, 5}},
        {7, "Wavelength check with the lines of the deuterium lamp", {"scans over 486.0 and 656.1 nm at 48 nm/min"},
         "one peak in each scan, within 1 nm of its place", "no peak, or one in another place", "grating, filter wheel", 45, true,
         {0, 6}},
        {8, "Down to 190 nm", {"03 02", "05 to 250, 200 and 190 nm", "a reading of 1 s at each"},
         "light at 250 nm; the detector voltage rises towards 190 nm",
         "a voltage of 3840 and noise at 190 or 200 nm only means too little light", "grating, filter wheel", 25, true, {0, 6}},
        {9, "Back to the tungsten lamp, 900 nm, 500 nm", {"04 00", "09 00", "05 to 900 nm with filter 6", "05 to 500 nm with filter 4"},
         "mirror back, lamp off, counts at 500 nm as before", "the mirror or the lamp does not go back",
         "source mirror, grating, filter wheel", 30, true, {0}},
        {10, "Scan speeds", {"07, 520 to 500 nm at 10, 100, 200, 500, 1000"},
         "all data at each speed, 80 per second, and the grating at rest near 500 nm",
         "data are missing: that speed is too high, and no faster one is tried", "grating", 200, true, {0}},
        {11, "One long part", {"07, 530 to 410 nm at 48 nm/min, 12000 data"}, "all 12000 data come",
         "data are missing: parts stay at 10272 data", "grating", 170, true, {0}},
        {12, "Cell changer to its first position", {"11 41", "13 00 41 01 00 02"},
         "the changer stops at its first position (or is there already)",
         "if the motor runs on or hits its end: it is halted with 14; if that does not help, switch the instrument off",
         "cell changer. First look: is a 6-cell changer there, free to move, and empty? If not, leave out steps 12 and 13", 10,
         true, {0}},
        {13, "Cell 2 and back", {"12 01, steps, 01", "11 41", "12 00, steps, 01", "11 41"},
         "the changer moves by one cell, away from home and back", "wrong way or noise: as in step 12", "cell changer", 15, true,
         {0, 12}},
        {14, "Leave the instrument as it was", {"13 (only after step 12)", "04 00", "09 00", "05 to 500 nm", "03 04", "01 twice"},
         "everything at rest, lamp off, mirror back", "switch the instrument off and on again",
         "whatever is not yet in its place", 20, true, {0}},
        // Not among the numbered fourteen of "next": asked for by number.
        {15, "Every cell: light through cells 1 to 6", {"13 home, 11 41", "05 to 500 nm", "08 (80 data) at each cell",
             "12 01, steps, 01 five times, from cell to cell", "12 00, all steps, 01", "11 41"},
         "light at every cell, none at a blocked one; back at the first position after the same number of steps",
         "light missing at many cells: another holder (holder=standard), step 16 shows the spacing", "cell changer, grating", 40,
         true, {0, 12}},
        {16, "Light across the holder, in small moves", {"13 home, 11 41", "05 to 500 nm",
             "12 01, 30 steps, 01 and 08 (80 data), up to cell 6 of the chosen holder", "13 home, 11 41"},
         "light and shade by turns: windows and walls, or a blocked cell; their distance is the spacing of the cells",
         "always light: the holder has no walls in the beam, put a blocked cuvette in", "cell changer, grating", 150, true, {0, 12}},
    };
    return v;
}

const GbcTest::Step* GbcTest::find(int n) {
    for (const Step& s : steps())
        if (s.n == n) return &s;
    return nullptr;
}

QStringList GbcTest::stepTitles() {
    QStringList l;
    for (const Step& s : steps()) l << QLatin1String(s.title);
    return l;
}

// Which steps confirm what (gbc920::capabilityTable has the capabilities).
static const QVector<QPair<const char*, QList<int>>>& proofs() {
    static const QVector<QPair<const char*, QList<int>>> v = {
        {"a5", {3}},         {"stop", {1, 2}},      {"filters", {4}},     {"lamp", {5, 9}}, {"mirror", {6, 9}},
        {"range", {6, 8, 9}}, {"long_parts", {11}}, {"cells", {12, 13}},
    };
    return v;
}

GbcTest::GbcTest(Transport* io, const QString& port, const QString& stateFile, Emit emitLine)
    : m_io(io), m_port(port), m_file(stateFile), m_emit(std::move(emitLine)) {
    m_clock.start();
    load();
}

// ======================================================================= kept results

void GbcTest::load() {
    QFile f(m_file);
    if (m_file.isEmpty() || !f.open(QIODevice::ReadOnly)) return;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    if (o["port"].toString() != m_port) return;
    const QJsonObject r = o["results"].toObject(), w = o["reasons"].toObject();
    for (auto it = r.begin(); it != r.end(); ++it) m_results[it.key().toInt()] = it.value().toString();
    for (auto it = w.begin(); it != w.end(); ++it) m_reasons[it.key().toInt()] = it.value().toString();
    m_blocked = o["blocked"].toBool();
    m_blockedWhy = o["blocked_why"].toString();
    m_topSpeed = o["top_speed"].toInt();
    m_counts500 = o["counts_500"].toDouble(NAN);
    m_changerAsked = o["changer_used"].toBool();
    m_changerMoving = o["changer_moving"].toBool();
    m_wentBack = o["lamp_went_back"].toBool();
}

void GbcTest::save() const {
    if (m_file.isEmpty()) return;
    QJsonObject r, w;
    for (auto it = m_results.begin(); it != m_results.end(); ++it) r[QString::number(it.key())] = it.value();
    for (auto it = m_reasons.begin(); it != m_reasons.end(); ++it) w[QString::number(it.key())] = it.value();
    QJsonObject o{{"port", m_port}, {"results", r}, {"reasons", w}, {"blocked", m_blocked}, {"blocked_why", m_blockedWhy},
                  {"top_speed", m_topSpeed}, {"changer_used", m_changerAsked}, {"changer_moving", m_changerMoving},
                  {"lamp_went_back", m_wentBack}, {"settings_line", settingsLine()}};
    if (std::isfinite(m_counts500)) o["counts_500"] = m_counts500;
    QSaveFile f(m_file);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(o).toJson());
        if (f.commit()) return;
    }
    m_io->note("the results could not be written to " + m_file);
    if (m_emit) m_emit({{"event", "warning"}, {"text", "the results could not be written to " + m_file}});
}

QStringList GbcTest::confirmedKeys() const {
    QStringList l;
    for (const auto& p : proofs()) {
        bool all = true;
        for (int n : p.second) all = all && passed(n) && (n != 9 || m_wentBack);
        if (all) l << QLatin1String(p.first);
    }
    if (m_topSpeed >= 1000) l << "speeds";
    else if (m_topSpeed) l << QStringLiteral("speeds:%1").arg(m_topSpeed);
    return l;
}

QString GbcTest::settingsLine() const {
    const QStringList l = confirmedKeys();
    return l.isEmpty() ? QString() : "confirmed=" + l.join(", ");
}

QJsonObject GbcTest::summary() const {
    QJsonObject r;
    for (const Step& s : steps()) {
        QString t = m_results.value(s.n, "not done");
        if (m_reasons.contains(s.n)) t += ": " + m_reasons[s.n];
        r[QStringLiteral("%1 %2").arg(s.n, 2, 10, QLatin1Char('0')).arg(QLatin1String(s.title))] = t;
    }
    const QStringList keys = confirmedKeys();
    QJsonObject caps;
    for (const Capability& c : capabilityTable())
        if (!c.confirmed) {
            const QLatin1String k(c.key);
            const bool yes = keys.contains(k) || (k == QLatin1String("speeds") && m_topSpeed);
            caps[k] = QString(QLatin1String(c.what)) + (yes ? ": confirmed" : ": not confirmed");
        }
    const QString line = settingsLine();
    return {{"steps", r}, {"capabilities", caps}, {"confirmed", QJsonArray::fromStringList(keys)},
            {"settings_line", line.isEmpty() ? QString() : "[gbc920] " + line}};
}

// ======================================================================= the link

double GbcTest::scale() const {
    auto* s = dynamic_cast<SimTransport*>(m_io);
    return s ? std::min(1.0, s->simulator()->timeScale()) : 1.0;
}
int GbcTest::scaled(double s) const {
    const double k = scale();
    return k < 1 ? std::max(1000, int(s * 1000 * k)) : int(s * 1000);
}
int GbcTest::pollMs() const { return std::max(3, int(550 * scale())); }

void GbcTest::receive(int ms) {
    for (const QByteArray& f : m_parser.feed(m_io->receive(ms))) {
        Data d;
        if (parseStatus(f, &m_st)) ++m_answers;
        else if (parseData(f, &d)) {
            m_data.append(d);
            m_dataMs.append(m_clock.elapsed());
        } else if (f[1] == 'P') {
            m_portValue = quint8(f[3]);
            ++m_ports;
        } else if (f[1] == 'I') {
            m_model = f.mid(2);
            ++m_models;
        }
    }
}

void GbcTest::nap(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) receive(int(std::max<qint64>(1, std::min<qint64>(50, ms - t.elapsed()))));
}

bool GbcTest::send(Place place, const QVector<QByteArray>& g, const QString& what, const QString& expect, const QString& moves) {
    QByteArray b;
    for (const QByteArray& f : g) b += wire(f);
    if (place != Place::Status)
        say({{"event", "send"}, {"bytes", hex(b)}, {"what", what}, {"expect", expect}, {"moves", moves.isEmpty() ? "nothing" : moves}});
    QString why;
    if (!checkGroup(place, g, &why, m_may)) {
        m_io->note("refused, not sent: " + hex(b) + " (" + why + ")");
        return fail("command refused: " + why);
    }
    if (s_interrupted && !m_resting) return fail("interrupted");   // (every wait asks for the status, so it ends here)
    if (!what.isEmpty()) m_io->note(what);
    m_lost = !m_io->send(b);
    return !m_lost || fail("the connection was lost");
}

bool GbcTest::question(int tries) {
    m_noAnswer = false;
    for (int i = 0; i < tries; ++i) {
        for (int k = 0; k < 100; ++k) {   // what is still waiting belongs to earlier questions
            const qint64 n = m_answers;
            const int d = m_data.size();
            receive(0);
            if (m_answers == n && m_data.size() == d) break;
        }
        const qint64 n = m_answers, junk = m_parser.skipped();
        if (!send(Place::Status, {frame(0x01)}, {}, {})) return false;
        QElapsedTimer t;
        t.start();
        const int limit = scaled(2.5);   // up to 2.1 s has been seen
        while (m_answers == n && t.elapsed() < limit) receive(std::max(2, std::min(50, pollMs())));
        if (m_parser.skipped() != junk) return fail("bytes came that belong to no known reply");
        if (m_answers != n) return true;
    }
    m_noAnswer = true;
    return fail("no answer to the status question");
}

QString GbcTest::abnormal() const {
    if (m_st.door) return "the sample compartment is open";
    if (m_st.needsInit()) return "the instrument is not initialised";
    return {};
}

bool GbcTest::ask(int tries) {
    if (!question(tries)) return false;
    const QString a = abnormal();
    return a.isEmpty() || fail(a);
}

bool GbcTest::waitFor(const std::function<bool()>& done, double limitS, const QString& what, bool giveUpEarly) {
    QElapsedTimer t;
    t.start();
    for (int still = 0, good = 0;;) {
        if (!ask()) return false;
        good = done() && m_st.idle() ? good + 1 : 0;
        if (good >= 2) return true;   // one reply may be older than the movement
        still = m_st.idle() ? still + 1 : 0;
        if (giveUpEarly && still > 8) return fail(what + ": the instrument is at rest, but this did not happen");
        if (t.elapsed() > scaled(limitS)) return fail(QStringLiteral("%1: not finished after %2 s").arg(what).arg(limitS));
        nap(pollMs());
    }
}

bool GbcTest::settle(double limitS) {
    return waitFor([] { return true; }, limitS, "coming to rest");
}

bool GbcTest::port() {
    const qint64 n = m_ports, junk = m_parser.skipped();
    if (!send(Place::Port, {frame(0x11, "\x41")}, "ask which accessory is fitted, and whether it is at home", "an answer P 41 xx"))
        return false;
    QElapsedTimer t;
    t.start();
    while (m_ports == n && t.elapsed() < scaled(2.5)) receive(std::max(2, std::min(50, pollMs())));
    if (m_parser.skipped() != junk) return fail("bytes came that belong to no known reply");
    return m_ports != n || fail("no answer to the accessory question");
}

// ======================================================================= single actions

bool GbcTest::goTo(double nm, int n) {
    const int pos = gbc920::position(nm);
    if (m_st.pos == pos && m_st.filter == n) return true;
    QVector<QByteArray> g;
    if (m_st.filter != n) g << frame(0x03, QByteArray(1, char(n)));
    g << frame(0x05, u16(pos));
    const QString at = QStringLiteral("%1 nm").arg(nm);
    return send(Place::MovePart, g, QStringLiteral("go to %1, filter %2").arg(at).arg(n), "the instrument reports " + at,
                g.size() > 1 ? "grating, filter wheel" : "grating")
           && waitFor([&] { return m_st.pos == pos && m_st.filter == n; }, 30, "going to " + at);
}

bool GbcTest::filter(int n) {
    return send(Place::Filter, {frame(0x03, QByteArray(1, char(n)))}, QStringLiteral("filter %1").arg(n),
                "the wheel turns, then the filter number follows", "filter wheel")
           && waitFor([&] { return m_st.filter == n; }, 30, QStringLiteral("filter %1").arg(n));
}

bool GbcTest::lamp(bool on) {
    if (m_st.d2Lamp == on) return true;
    if (on) m_lampAsked = true;
    if (!send(on ? Place::LampOn : Place::LampOff, {frame(0x09, QByteArray(1, on ? 1 : 0))},
              on ? "deuterium lamp on" : "deuterium lamp off", "the instrument reports it")
        || !waitFor([&] { return m_st.d2Lamp == on; }, on ? 60 : 30, on ? "deuterium lamp on" : "deuterium lamp off", !on))
        return false;
    if (!on) m_lampAsked = false;
    return true;
}

bool GbcTest::mirror(bool d2) {
    if (m_st.d2Mirror == d2) return true;
    const QString what = d2 ? "source mirror to the deuterium lamp" : "source mirror to the tungsten lamp";
    return send(Place::Mirror, {frame(0x04, QByteArray(1, d2 ? 1 : 0))}, what, "the instrument reports it", "source mirror")
           && waitFor([&] { return m_st.d2Mirror == d2; }, 30, what);
}

bool GbcTest::transfer(Place place, const QByteArray& command, int n, double stopAfterS, Transfer* r) {
    *r = {};
    r->asked = n;
    m_data.clear();
    m_dataMs.clear();
    if (!send(place, {command}, QStringLiteral("%1, %2 data").arg(place == Place::Read ? "read" : "scan").arg(n),
              stopAfterS > 0 ? "data until the stop" : "all the data", place == Place::Read ? QString() : "grating"))
        return false;
    QElapsedTimer t, stopped, question;
    t.start();
    question.start();
    const double k = scale();
    const int limit = scaled(n / kFramesPerSecond + 20);
    bool halted = false, waiting = false;
    int before = 0, rest = 0;
    qint64 answers = m_answers;
    const qint64 junk = m_parser.skipped();
    while (halted || m_data.size() < n) {
        receive(std::max(1, std::min(50, pollMs() / 4)));
        if (m_parser.skipped() != junk) return fail("bytes came that belong to no known reply");
        if (stopAfterS > 0 && !halted && m_data.size() >= 16 && t.elapsed() >= stopAfterS * 1000 * k) {   // data are coming
            before = m_data.size();
            if (!send(Place::Stop, {frame(0x02)}, "stop", "the data end, and the instrument comes to rest",
                      place == Place::Read ? QString() : "grating, until it stops"))
                return false;
            halted = true;
            stopped.start();
            rest = 0;
            waiting = false;
            answers = m_answers;
            question.restart();
        }
        if (m_answers != answers) {
            answers = m_answers;
            waiting = false;
            const QString a = abnormal();
            if (!a.isEmpty()) return fail(a);
            if (place == Place::Scan) r->lowestNm = std::min(r->lowestNm, wavelength(m_st.pos));
            rest = m_st.idle() ? rest + 1 : 0;
            if (halted ? rest >= 2 : rest >= 4) break;
        }
        if (waiting && question.elapsed() > scaled(2.5)) {
            m_noAnswer = true;
            return fail("no answer to the status question");
        }
        if (!waiting && question.elapsed() >= pollMs()) {
            if (!send(Place::Status, {frame(0x01)}, {}, {})) return false;
            waiting = true;
            question.restart();
        }
        if (t.elapsed() > limit) break;
    }
    if (stopAfterS > 0 && !halted) return fail(QStringLiteral("only %1 data came: there was nothing to stop").arg(m_data.size()));
    if (halted) r->stopS = stopped.elapsed() / 1000.0 / k;
    if (!settle(30)) return false;
    nap(int(1000 * k));   // nothing may follow
    r->came = m_data.size();
    if (halted) r->late = r->came - before;
    if (m_dataMs.size() > 1) r->seconds = (m_dataMs.last() - m_dataMs.first()) / 1000.0 / k;
    return true;
}

bool GbcTest::read(Light* l) {
    Transfer t;
    if (!transfer(Place::Read, frame(0x08, u16(80)), 80, -1, &t)) return false;
    if (t.came != 80) return fail(QStringLiteral("%1 of 80 data came").arg(t.came));
    for (const Data& d : m_data) {
        l->sample += d.sample / 80;
        l->reference += d.reference / 80;
    }
    return true;
}

bool GbcTest::scan(double from, double to, const Interval& iv, int maxFrames, double stopAfterS, Transfer* t) {
    const QVector<Part> parts = planScan(from, to, iv, maxFrames);
    if (parts.size() != 1) return fail("this scan needs more than one part");
    const Part& p = parts[0];
    return goTo(from, p.filter)
           && transfer(Place::Scan, frame(0x07, u16(p.low) + u16(p.high) + u16(iv.speed) + u16(p.frames)), p.frames, stopAfterS, t);
}

bool GbcTest::changer(const QByteArray& command, const QString& what, bool homeAfter) {
    m_changerAsked = m_changerMoving = true;
    save();   // known also if this program is ended now
    if (!send(command[3] == 0x13 ? Place::ChangerHome : Place::ChangerMove, {command}, what, "the changer moves and stops",
              "cell changer"))
        return false;
    if (!waitFor([] { return true; }, 30, "cell changer")) return false;
    m_changerMoving = false;
    if (!port()) return false;
    if (changerHome(m_portValue) == homeAfter) return true;
    return fail(homeAfter ? "the changer is not at its first position" : "the changer has not left its first position");
}

// A move without the question where the changer is: near home its switch may still be closed.
bool GbcTest::moveCells(int steps, const QString& what) {
    m_changerAsked = m_changerMoving = true;
    save();
    if (!send(Place::ChangerMove, {changerMove(steps)}, what, "the changer moves and stops", "cell changer")
        || !waitFor([] { return true; }, 30, "cell changer"))
        return false;
    m_changerMoving = false;
    return true;
}

bool GbcTest::everyCell(const QString& holder) {
    QVector<QJsonObject> rows;
    double most = 0;
    int at = 0;
    for (int cell = 1; cell <= kCells; ++cell) {
        const int to = cellPosition(holder, cell);
        if (to != at && !moveCells(to - at, QStringLiteral("to cell %1 (%2 steps)").arg(cell).arg(to - at))) return false;
        at = to;
        Light l;
        if (!port()) return false;
        const bool home = changerHome(m_portValue);
        if (!read(&l) || !ask()) return false;
        const double ratio = l.reference > 0 ? l.sample / l.reference : 0;
        most = std::max(most, ratio);
        rows << QJsonObject{{"cell", cell}, {"steps_from_home", to}, {"sample", std::round(l.sample)},
                            {"reference", std::round(l.reference)}, {"ratio", std::round(1000 * ratio) / 1000},
                            {"voltage", m_st.gain}, {"volts", std::round(m_st.gain / 4.55)}, {"home", home}};
        say(QJsonObject{{"event", "cell"}, {"row", rows.last()}});
    }
    if (!moveCells(-at, QStringLiteral("back by all %1 steps").arg(at)) || !port()) return false;
    const bool back = changerHome(m_portValue);   // no steps lost
    QJsonArray table, blocked, dimmer;
    QVector<double> ratios;
    for (const QJsonObject& r : rows) ratios << r["ratio"].toDouble();
    std::sort(ratios.begin(), ratios.end());
    const double usual = ratios[ratios.size() / 2];
    QString text = QStringLiteral("cell  steps  sample  reference  ratio  voltage  home\n");
    for (QJsonObject& r : rows) {
        const bool dark = r["ratio"].toDouble() < 0.5 * most;
        r["blocked"] = dark;
        const bool dim = !dark && r["ratio"].toDouble() < 0.8 * usual;   // something in it absorbs
        if (dark) blocked.append(r["cell"]);
        if (dim) dimmer.append(r["cell"]);
        table.append(r);
        text += QStringLiteral("%1 %2 %3 %4 %5 %6  %7%8\n").arg(r["cell"].toInt(), 4).arg(r["steps_from_home"].toInt(), 6)
                    .arg(r["sample"].toInt(), 7).arg(r["reference"].toInt(), 10).arg(r["ratio"].toDouble(), 6, 'f', 3)
                    .arg(r["voltage"].toInt(), 8).arg(r["home"].toBool() ? "yes" : "no", dark ? "   little light" : dim ? "   absorbs" : "");
    }
    m_found = {{"holder", holder}, {"nm", 500}, {"cells", table}, {"little_light_at", blocked}, {"less_light_at", dimmer}, {"home_after_the_same_steps", back}};
    say({{"event", "table"}, {"text", text}});
    if (!back) m_found["note"] = "steps were lost on the way: the changer was not home after the same number of steps back";
    return back || changer(frame(0x13, kHome), "cell changer to its first position", true);
}

bool GbcTest::acrossHolder(const QString& holder) {
    constexpr int kMove = 30;
    const int end = cellPosition(holder, kCells);   // never beyond the last cell of the chosen holder
    QVector<double> x, v;
    QJsonArray points;
    QString text = QStringLiteral("steps  sample  reference  ratio\n");
    for (int at = 0;;) {
        Light l;
        if (!read(&l)) return false;
        x << at;
        v << (l.reference > 0 ? l.sample / l.reference : 0);
        points.append(QJsonArray{at, std::round(l.sample), std::round(l.reference), std::round(1000 * v.last()) / 1000});
        text += QStringLiteral("%1 %2 %3 %4\n").arg(at, 5).arg(int(l.sample), 7).arg(int(l.reference), 10).arg(v.last(), 6, 'f', 3);
        if (at >= end) break;
        const int by = std::min(kMove, end - at);
        if (!moveCells(by, QStringLiteral("%1 steps further, to %2").arg(by).arg(at + by))) return false;
        at += by;
    }
    if (!changer(frame(0x13, kHome), "cell changer to its first position", true)) return false;
    // stretches of light and shade that begin and end inside the range: their middles
    const double half = *std::max_element(v.begin(), v.end()) / 2;
    QVector<double> light, shade;
    const auto cross = [&](int i) { return x[i - 1] + (x[i] - x[i - 1]) * (half - v[i - 1]) / (v[i] - v[i - 1]); };
    double from = NAN;
    for (int i = 1; i < v.size(); ++i) {
        if ((v[i] > half) == (v[i - 1] > half)) continue;
        const double c = cross(i);
        if (std::isfinite(from)) (v[i] > half ? shade : light) << (from + c) / 2;
        from = c;
    }
    const auto list = [](const QVector<double>& l) {
        QJsonArray a;
        for (double d : l) a.append(std::round(d));
        return a;
    };
    m_found = {{"holder", holder}, {"nm", 500}, {"points", points}, {"light_middles", list(light)}, {"shade_middles", list(shade)}};
    // the spacing: a straight line through the middles of light, numbered by the cells between them (home need not be the
    // middle of cell 1: on the instrument the middles lie 15 steps further)
    if (light.size() >= 2) {
        double best = 0, first = 0, least = 1e9;
        for (double d = 180; d <= 290; d += 0.5) {
            double o = 0, sum = 0;
            for (double m : light) o += (m - d * std::round((m - light[0]) / d)) / light.size();
            for (double m : light) sum += std::pow(m - o - d * std::round((m - light[0]) / d), 2);
            if (sum < least) least = sum, best = d, first = o - d * std::round(o / d);
        }
        m_found["spacing"] = best;
        m_found["spacing_misfit"] = std::round(std::sqrt(least / light.size()));
        m_found["middle_of_cell_1"] = std::round(first);
    } else {
        m_found["note"] = "too few windows for a spacing: no walls in the beam, or the light is blocked";
    }
    say({{"event", "table"}, {"text", text}});
    return true;
}

// ======================================================================= the steps, done

static QJsonObject light(double sample, double reference) {
    return {{"sample", std::round(sample * 10) / 10}, {"reference", std::round(reference * 10) / 10}};
}

bool GbcTest::line(double from, double to, double expected, const char* key) {
    const Interval iv = *findInterval(0x30, 0.06);
    Transfer t;
    if (!scan(from, to, iv, kMaxFrames, -1, &t)) return false;
    if (t.came != t.asked) return fail(QStringLiteral("%1 of %2 data came").arg(t.came).arg(t.asked));
    QVector<double> v;
    for (const Data& d : m_data) v.append(d.reference);
    QVector<double> sorted = v;
    std::sort(sorted.begin(), sorted.end());
    const double base = sorted[sorted.size() / 2];
    const int top = int(std::max_element(v.begin(), v.end()) - v.begin());
    const double half = (v[top] - base) / 2;
    if (half < 25) return fail(QStringLiteral("no line near %1 nm").arg(expected));
    int a = top, b = top;
    while (a > 0 && v[a - 1] > base + half) --a;
    while (b + 1 < v.size() && v[b + 1] > base + half) ++b;
    const double nm = from - (a + b) / 2.0 * nmPerFrame(iv.speed);
    m_found[key] = QJsonObject{{"expected_nm", expected}, {"found_nm", round2(nm)}, {"counts", v[top]}, {"background", base}};
    return std::abs(nm - expected) <= 1 || fail(QStringLiteral("a line at %1 nm instead of %2 nm").arg(nm, 0, 'f', 2).arg(expected));
}

bool GbcTest::speedSteps() {
    m_topSpeed = 0;
    int good = 0;
    QJsonObject l;
    for (int code : {10, 100, 200, 500, 1000}) {   // the slowest first: a confirmed speed covers all below it
        const Interval* iv = findInterval(code, NAN);
        Transfer t;
        bool ok = scan(520, 500, *iv, kMaxFrames, -1, &t);
        const double want = t.asked / kFramesPerSecond, end = wavelength(m_st.pos);
        l[QString::number(code)] = QJsonObject{{"asked", t.asked}, {"came", t.came}, {"seconds", round2(t.seconds)},
                                               {"expected_s", round2(want)}, {"stopped_at_nm", end}};
        m_found["speeds"] = l;
        if (ok && t.came != t.asked) ok = fail(QStringLiteral("speed %1: %2 of %3 data came").arg(code).arg(t.came).arg(t.asked));
        if (ok && std::abs(t.seconds - want) > 1.5 + 0.05 * want + (scale() < 1 ? 0.1 / scale() : 0))
            ok = fail(QStringLiteral("speed %1: the data took %2 s instead of %3 s").arg(code).arg(t.seconds, 0, 'f', 1).arg(want, 0, 'f', 1));
        if (ok && std::abs(end - 500) > 5) ok = fail(QStringLiteral("speed %1: the grating stopped at %2 nm").arg(code).arg(end));
        if (!ok) {
            m_topSpeed = good;   // the slower ones worked
            return false;
        }
        good = code;
    }
    m_topSpeed = good;
    return true;
}

bool GbcTest::run(int n, const QJsonObject& request) {
    Light a, b;
    Transfer t;
    const Interval slow = *findInterval(0x30, 0.06);
    switch (n) {
    case 0: {
        const qint64 before = m_models;
        if (!send(Place::Model, {frame(0x0D)}, "ask for the model and version", "an answer I 03 01")) return false;
        QElapsedTimer w;
        w.start();
        while (m_models == before && w.elapsed() < scaled(2.5)) receive(std::max(2, std::min(50, pollMs())));
        if (m_models == before) return fail("no answer to the model question");
        m_found["model"] = hex(m_model);
        if (!port()) return false;
        m_found["accessory"] = QStringLiteral("%1").arg(m_portValue, 2, 16, QLatin1Char('0')).toUpper();
        m_found["cell_changer"] = isChanger(m_portValue);
        if (!isChanger(m_portValue)) m_found["note"] = "no cell changer: leave out steps 12 and 13";
        if (m_model != QByteArray("\x03\x01", 2)) return fail("not the model and version expected (03 01)");
        return ask();
    }
    case 1:
        if (!transfer(Place::Read, frame(0x08, u16(800)), 800, 2, &t)) return false;
        m_found = {{"asked", 800}, {"came", t.came}, {"after_the_stop", t.late}, {"at_rest_after_s", round2(t.stopS)}};
        return t.came < 720 || fail("the reading ran on: 02 does not stop it");
    case 2: {
        const bool ok = scan(520, 500, slow, kMaxFrames, 5, &t);
        m_found = {{"asked", t.asked}, {"came", t.came}, {"after_the_stop", t.late}, {"at_rest_after_s", round2(t.stopS)},
                   {"stopped_at_nm", wavelength(m_st.pos)}};
        if (!ok) return false;
        if (t.came > t.asked * 0.8) return fail("the scan ran on: 02 does not stop it");
        if (t.lowestNm < 490) return fail("the grating went on past the end of the scan");
        return goTo(500, 4);
    }
    case 3: {
        const int pos = gbc920::position(501.06);
        if (m_st.pos == pos && !goTo(520, 4)) return false;   // it must have a way to go
        if (m_st.filter != 4 && !goTo(500, 4)) return false;
        if (!send(Place::MovePart, {frame(0x05, u16(pos))}, "go to 501.06 nm", "the instrument reports 501.06 nm", "grating"))
            return false;
        nap(int(300 * scale()));
        if (!ask(3)) return false;
        const bool ok = settle(30);
        m_found["nm"] = wavelength(m_st.pos);
        if (!ok) return false;
        return m_st.pos == pos || fail(QStringLiteral("the instrument is at %1 nm").arg(wavelength(m_st.pos), 0, 'f', 2));
    }
    case 4: {
        if (!goTo(500, 4) || !read(&a)) return false;
        m_found["filter_4"] = light(a.sample, a.reference);
        for (int f : {3, 2, 4}) {
            Light x;
            if (!filter(f) || !read(&x)) return false;
            m_found[f == 4 ? QStringLiteral("filter_4_again") : QStringLiteral("filter_%1").arg(f)] = light(x.sample, x.reference);
            b = x;
        }
        if (std::abs(b.reference - a.reference) > 0.1 * std::max(100.0, a.reference - kDark))
            return fail("the counts with filter 4 are not as before");
        if (!m_st.d2Mirror) m_counts500 = b.reference;
        return true;
    }
    case 5:
        return (!m_st.d2Lamp || lamp(false)) && lamp(true);   // from off to on, else it shows nothing
    case 6:
        if ((m_st.d2Mirror && !mirror(false)) || !lamp(true) || !mirror(true) || !goTo(300, 3) || !read(&a)) return false;
        m_found = {{"nm", 300}, {"counts", light(a.sample, a.reference)}, {"voltage", m_st.gain}};
        return a.reference - kDark > 50 || fail("no light from the deuterium lamp at 300 nm");
    case 7:
        return lamp(true) && mirror(true) && line(490, 482, 486.0, "line_486") && line(660, 652, 656.1, "line_656");
    case 8:
        if (!lamp(true) || !mirror(true)) return false;
        for (double nm : {250.0, 200.0, 190.0}) {
            Light x;
            if (!goTo(nm, 2) || !read(&x)) return false;
            QJsonObject o = light(x.sample, x.reference);
            o["voltage"] = m_st.gain;
            if (m_st.gain >= 3840) o["note"] = "highest voltage: little light here";
            m_found[QString::number(nm) + "_nm"] = o;
            if (nm == 250 && x.reference - kDark < 50) return fail("no light at 250 nm");
        }
        return true;
    case 9: {
        const bool wasInUse = m_st.d2Lamp && m_st.d2Mirror;
        if (!mirror(false) || !lamp(false) || !goTo(900, 6) || !read(&a) || !goTo(500, 4) || !read(&b)) return false;
        m_found = {{"900_nm", light(a.sample, a.reference)}, {"500_nm", light(b.sample, b.reference)}};
        if (std::isfinite(m_counts500)) {
            m_found["500_nm_before"] = std::round(m_counts500);
            if (std::abs(b.reference - m_counts500) > 0.1 * std::max(100.0, m_counts500 - kDark))
                return fail("the counts at 500 nm are not as before");
        }
        if (b.reference - kDark <= 50) return fail("no light at 500 nm");
        if (wasInUse) m_wentBack = true;
        else m_found["note"] = "lamp and mirror were not both in use: the way back was not shown; repeat after step 6";
        return true;
    }
    case 10:
        return speedSteps();
    case 11:
        if (!scan(530, 530 - (kLongFrames / slow.frames - 1) * slow.nm, slow, kLongFrames, -1, &t)) return false;
        m_found = {{"asked", t.asked}, {"came", t.came}, {"seconds", round2(t.seconds)}};
        return t.came == t.asked || fail(QStringLiteral("%1 of %2 data came").arg(t.came).arg(t.asked));
    case 12:
        if (!port()) return false;
        if (!isChanger(m_portValue)) return fail("no cell changer is fitted; nothing was moved");
        m_found["at_home_before"] = changerHome(m_portValue);
        return changer(frame(0x13, kHome), "cell changer to its first position", true);
    case 13: {
        const QString holder = request["holder"].toString("thermostatted");
        const int steps = cellPosition(holder, 2);
        if (steps < 0) return fail("holder: thermostatted or standard");
        m_found = {{"holder", holder}, {"steps", steps}};
        if (!port()) return false;
        if (!isChanger(m_portValue)) return fail("no cell changer is fitted; nothing was moved");
        return (changerHome(m_portValue) || changer(frame(0x13, kHome), "cell changer to its first position", true))
               && changer(changerMove(steps), "cell changer to cell 2", false)
               && changer(changerMove(-steps), "cell changer back to cell 1", true);
    }
    case 15:
    case 16: {
        const QString holder = request["holder"].toString("thermostatted");
        if (cellPosition(holder, 2) < 0) return fail("holder: thermostatted or standard");
        if (!port()) return false;
        if (!isChanger(m_portValue)) return fail("no cell changer is fitted; nothing was moved");
        if (!changer(frame(0x13, kHome), "cell changer to its first position", true) || !goTo(500, 4)) return false;
        return n == 15 ? everyCell(holder) : acrossHolder(holder);
    }
    case 14:
        if (m_changerAsked && passed(12) && !changer(frame(0x13, kHome), "cell changer to its first position", true)) return false;
        return mirror(false) && lamp(false) && goTo(500, 4) && settle(30);
    }
    return fail("no such step");
}

// After something unexpected. The grating is left where it is. The mirror goes back only where movements were agreed to
// (moves), and only with the instrument at rest: if it is at the deuterium lamp, the command for it has worked.
void GbcTest::bringToRest(bool moves) {
    const QString why = m_why;
    m_resting = true;
    const auto attention = [&](const QString& t) { say({{"event", "attention"}, {"text", t}}); };
    say({{"event", "to_rest"}, {"why", why}});
    m_io->note("step ended: " + why);
    if (m_changerMoving) {   // also if no status has shown the motor yet
        if (send(Place::HaltChanger, {frame(0x14)}, "halt the cell changer", "it stops")) m_changerMoving = false;
    }
    // two status replies in a row at rest, and done(); a question that failed counts for nothing
    const auto restWhen = [&](const std::function<bool()>& done, double limitS) {
        QElapsedTimer t;
        t.start();
        bool sent = false;   // data came in this time: they may take 150 s
        for (int rest = 0;;) {
            m_why.clear();
            const bool answered = question(3);
            if (!answered && (m_noAnswer || m_lost)) return false;
            if (answered && m_lampAsked && !m_st.d2Lamp && m_st.source) {   // it does not light: this keeps the instrument busy
                m_lampAsked = false;
                send(Place::LampOff, {frame(0x09, QByteArray(1, 0))}, "deuterium lamp off", "the instrument reports it");
            }
            const bool finished = done();
            rest = answered && m_st.idle() && finished ? rest + 1 : 0;
            if (rest >= 2) return true;
            sent = sent || m_st.sending || m_st.grating == 4;
            if (t.elapsed() > scaled(sent ? 200 : limitS)) return false;
            nap(pollMs());
        }
    };
    // a transfer that runs on is ended if the stop is known to work, else waited for (at most 150 s and a little)
    bool stopped = false;
    const bool safe = restWhen([&] {
        if (m_st.sending && passed(1) && passed(2) && !stopped) {
            stopped = true;
            send(Place::Stop, {frame(0x02)}, "stop", "the data end");
        }
        return true;
    }, 60);
    if (!safe) {
        attention(m_lost ? "The connection was lost, so the state of the instrument is not known: look and listen. Put the cable "
                           "right and ask for \"status\". If something still moves, or no status comes, switch the instrument off, "
                           "wait 10 s, switch it on, and initialise it (init)."
                         : "The instrument does not come to rest. Switch it off, wait 10 s, switch it on, and initialise it "
                           "(init) before anything else.");
    } else if (!m_st.needsInit()) {
        if (m_st.d2Mirror && moves
            && send(Place::Mirror, {frame(0x04, QByteArray(1, 0))}, "source mirror to the tungsten lamp",
                    "the instrument reports it", "source mirror"))
            restWhen([this] { return !m_st.d2Mirror; }, 30);
        if ((m_st.d2Lamp || m_lampAsked) && m_st.idle()
            && send(Place::LampOff, {frame(0x09, QByteArray(1, 0))}, "deuterium lamp off", "the instrument reports it"))
            m_lampAsked = !restWhen([this] { return !m_st.d2Lamp; }, 30);
        if (m_st.d2Lamp || m_st.d2Mirror || !m_st.idle())
            attention(QStringLiteral("Not back yet:%1%2%3. Ask for \"rest\" with go; if that does not help, switch the instrument "
                                     "off, wait 10 s, switch it on and initialise it (init).")
                          .arg(m_st.d2Lamp ? " deuterium lamp on" : "", m_st.d2Mirror ? " source mirror at the deuterium lamp" : "",
                               m_st.idle() ? "" : " something still moves"));
    }
    m_resting = false;
    m_why = why;
}

// ======================================================================= requests

QJsonObject GbcTest::statusJson() const {
    return {{"nm", wavelength(m_st.pos)}, {"slit_nm", m_st.slit / 10.0}, {"filter", m_st.filter}, {"at_rest", m_st.idle()},
            {"door_open", m_st.door}, {"initialised", !m_st.needsInit()}, {"d2_lamp", m_st.d2Lamp}, {"d2_mirror", m_st.d2Mirror},
            {"double_beam", m_st.doubleBeam}, {"changer_moving", m_st.motor1}, {"voltage", m_st.gain}};
}

QJsonObject GbcTest::plan(const Step& s) const {
    return {{"event", "plan"}, {"n", s.n}, {"title", QLatin1String(s.title)}, {"sends", QJsonArray::fromStringList(s.sends)},
            {"expect", QLatin1String(s.expect)}, {"otherwise", QLatin1String(s.otherwise)},
            {"moves", *s.moves ? QLatin1String(s.moves) : QLatin1String("nothing")}, {"about_s", s.seconds}, {"needs_go", s.go},
            {"before", "both beams empty, compartment closed"}};
}

int GbcTest::nextStep() const {
    for (const Step& s : steps()) {
        if (m_results.contains(s.n) || s.n > 14) continue;
        bool can = true;
        for (int k : s.needs) can = can && passed(k);
        if (can) return s.n;
    }
    return -1;
}

QJsonObject GbcTest::doStatus() {
    m_why.clear();
    if (!question(3)) {
        m_blocked = true;
        m_blockedWhy = m_why;
        save();
        return {{"ok", false}, {"error", m_why}, {"normal", false},
                {"advice", "Check the cable and that the instrument is on; if it is, switch it off and on."}};
    }
    const QString a = abnormal();
    const bool inUse = m_st.d2Lamp || m_st.d2Mirror;
    const bool left = m_blocked && inUse && a.isEmpty() && m_st.idle();   // after an ended step this is not as it should be
    const bool normal = a.isEmpty() && m_st.idle() && !left;
    if (normal && m_blocked) {
        m_blocked = false;
        m_blockedWhy.clear();
        m_io->note("status normal again");
    }
    save();
    QJsonObject o{{"ok", true}, {"normal", normal}, {"status", statusJson()}};
    if (left) o["why"] = "the deuterium lamp or its mirror is still in use after an ended step: \"rest\" with go puts them back";
    else if (!a.isEmpty()) o["why"] = a;
    else if (!normal) o["why"] = "busy";
    if (inUse && !left) o["note"] = "the deuterium lamp or its mirror is in use: step 14 or \"rest\" with go puts them back";
    return o;
}

QJsonObject GbcTest::doStep(int n, const QJsonObject& request) {
    const Step* s = find(n);
    if (!s) return {{"ok", false}, {"error", "no such step"}};
    say(plan(*s));
    QJsonObject o{{"n", n}, {"title", QLatin1String(s->title)}};
    const auto no = [&](const QString& why) {
        o["ok"] = false;
        o["error"] = why;
        o["done"] = false;
        return o;
    };
    if (m_blocked) return no("no step until \"status\" finds the instrument normal (" + m_blockedWhy + ")");
    for (int k : s->needs)
        if (!passed(k)) return no(QStringLiteral("step %1 has to pass first").arg(k));
    if ((n == 13 || n > 14) && request.contains("holder") && cellPosition(request["holder"].toString(), 2) < 0)
        return no("holder: thermostatted or standard");
    if (s->go && !request["go"].toBool())
        return no(QStringLiteral("this step needs \"go\": true from the person beside the instrument (%1)").arg(QLatin1String(s->moves)));
    m_why.clear();
    m_found = {};
    m_noAnswer = false;
    m_io->note(QStringLiteral("step %1: %2").arg(n).arg(QLatin1String(s->title)));
    m_results.remove(n);
    m_reasons.remove(n);
    if (n == 10) m_topSpeed = 0;
    if (n == 9) m_wentBack = false;
    // written before anything is sent: if this program is ended now, the next one starts with "status"
    m_results[n] = "interrupted";
    m_blocked = true;
    m_blockedWhy = QStringLiteral("step %1 was interrupted").arg(n);
    save();
    // before the first command of the step: is everything as it should be?
    bool ok = ask() && (m_st.idle() || fail("the instrument is busy"));
    if (ok) o["before"] = statusJson();
    if (ok && n > 0 && !m_st.doubleBeam)
        ok = send(Place::Prepare, {frame(0x0A, "\x01")}, "double beam", "the instrument reports it")
             && waitFor([&] { return m_st.doubleBeam; }, 10, "double beam");
    ok = ok && run(n, request) && ask() && (m_st.idle() || fail("the instrument is still busy"));
    m_results[n] = ok ? "passed" : "failed";
    if (!ok) {
        m_reasons[n] = m_why;
        m_blocked = true;
        m_blockedWhy = QStringLiteral("step %1: ").arg(n) + m_why;
        bringToRest(s->go);
    } else {
        m_blocked = false;
        m_blockedWhy.clear();
        m_io->note(QStringLiteral("step %1 passed").arg(n));
        if (n == 14) m_changerAsked = false;
    }
    save();
    o["ok"] = ok;
    o["passed"] = ok;
    o["done"] = true;
    o["found"] = m_found;
    o["after"] = statusJson();
    if (!ok) {
        o["error"] = m_why;
        o["then"] = "ask for \"status\"";
    }
    const int next = nextStep();
    o["next"] = next < 0 ? QJsonValue() : QJsonValue(next);
    return o;
}

QJsonObject GbcTest::doInit(bool go) {
    if (!go)
        return {{"ok", false}, {"error", "the initialisation needs \"go\": true (about 3 min; grating, slits, filter wheel, source "
                                         "mirror and cell changer move; beams empty, compartment closed)"}};
    m_blocked = true;   // until "status" finds it normal, also if this program is ended now
    m_blockedWhy = "the initialisation did not finish";
    save();
    Gbc920Driver d;
    d.setConfirmed(Confirmed());
    d.setTransport(m_io);
    d.setAllowInitialise(true);
    d.setCancel(&s_interrupted);
    QString shown;
    d.setConnectStep([&](const QString& t) {
        const QString text = t.section(QStringLiteral(" · "), 0, 0);
        if (text != shown) say({{"event", "init"}, {"text", text}});
        shown = text;
    });
    QJsonObject id;
    QString e;
    if (!d.connectInstrument(&id, &e)) return {{"ok", false}, {"error", e}};
    m_parser.reset();
    QJsonObject o = doStatus();
    o["was_initialised"] = id["initialised_before"];
    return o;
}

QJsonObject GbcTest::doRest(bool go) {
    m_why = "asked for";
    m_noAnswer = false;
    bringToRest(go);
    m_why.clear();
    bool ok = question(3) && (m_st.idle() || fail("the instrument does not come to rest"));
    if (ok && go && abnormal().isEmpty() && m_st.idle()) ok = goTo(500, 4);
    if (ok && (m_st.d2Lamp || m_st.d2Mirror))
        ok = fail(go ? "the deuterium lamp or its mirror did not go back" : "the source mirror moves back only with \"go\": true");
    save();
    if (!ok) return {{"ok", false}, {"error", m_why}, {"status", statusJson()}};
    QJsonObject o{{"ok", true}, {"status", statusJson()}};
    if (!go) o["note"] = "the grating stays where it is; with \"go\": true it goes to 500 nm";
    return o;
}

QJsonObject GbcTest::parseLine(const QString& line) {
    const QString l = line.trimmed();
    if (l.startsWith('{')) return QJsonDocument::fromJson(l.toUtf8()).object();
    QStringList w = l.split(' ', Qt::SkipEmptyParts);
    QJsonObject o;
    if (w.isEmpty()) return o;
    o["cmd"] = w.takeFirst();
    for (const QString& x : w) {
        bool number = false;
        const int n = x.toInt(&number);
        if (number) o["n"] = n;
        else if (x == "go") o["go"] = true;
        else if (x.contains('=')) {
            const QString v = x.section('=', 1);
            const double d = v.toDouble(&number);
            o[x.section('=', 0, 0)] = v == "true" ? QJsonValue(true) : v == "false" ? QJsonValue(false) : number ? QJsonValue(d) : QJsonValue(v);
        }
        else o["unknown"] = x;
    }
    return o;
}

QJsonObject GbcTest::handle(const QJsonObject& request) {
    const QString cmd = request["cmd"].toString();
    const bool go = request["go"].toBool();
    QJsonObject r;
    if (request.contains("unknown")) r = {{"ok", false}, {"error", "not understood: " + request["unknown"].toString()}};
    else if (cmd == "list") {
        QJsonArray a;
        for (const Step& s : steps()) {
            QJsonObject o = plan(s);
            o.remove("event");
            o["result"] = m_results.value(s.n, "not done");
            a.append(o);
        }
        const int next = nextStep();
        r = {{"ok", true}, {"steps", a}, {"next", next < 0 ? QJsonValue() : QJsonValue(next)}};
    } else if (cmd == "status") r = doStatus();
    else if (cmd == "next") {
        const int n = nextStep();
        r = n < 0 ? QJsonObject{{"ok", true}, {"done", true}, {"summary", summary()}} : doStep(n, request);
    } else if (cmd == "step") {
        r = request["n"].isDouble() ? doStep(request["n"].toInt(-1), request) : QJsonObject{{"ok", false}, {"error", "step N"}};
    } else if (cmd == "init") r = doInit(go);
    else if (cmd == "rest") r = doRest(go);
    else if (cmd == "summary") {
        r = summary();
        r["ok"] = true;
    } else if (cmd == "sim") {
        auto* s = dynamic_cast<SimTransport*>(m_io);
        QString e = "only with the simulator";
        const bool ok = s && s->simulator()->setOption(request["key"].toString(), request["value"], &e);
        r = {{"ok", ok}};
        if (!ok) r["error"] = e;
    } else {
        r = {{"ok", cmd == "help"},
             {"commands", "list, status, next [go], step N [go] (13: holder=standard), init go, rest [go], summary, quit; also as "
                          "JSON: {\"cmd\": \"step\", \"n\": 4, \"go\": true}"}};
        if (cmd != "help") r["error"] = "unknown command: " + cmd;
    }
    r["cmd"] = cmd;
    return r;
}

}  // namespace uvvis
