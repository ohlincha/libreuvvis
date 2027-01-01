#include "core/gbc920.h"

#include <QElapsedTimer>
#include <QMutex>
#include <algorithm>
#include <cmath>

namespace uvvis {

namespace gbc920 {

QByteArray u16(int v) {
    QByteArray b;
    b.append(char(v & 0xFF));
    b.append(char((v >> 8) & 0xFF));
    return b;
}

static int le16(const QByteArray& b, int i) { return quint8(b[i]) | (quint8(b[i + 1]) << 8); }

QByteArray frame(quint8 cmd, const QByteArray& data) {
    QByteArray f;
    f.append(char(0xA5));
    f.append(char(0x20));
    f.append(char(data.size() + 1));
    f.append(char(cmd));
    return f + data;
}

QByteArray wire(const QByteArray& f) {
    QByteArray w = f.left(2);
    for (int i = 2; i < f.size(); ++i) {
        w.append(f[i]);
        if (f[i] == char(0xA5)) w.append(f[i]);
    }
    return w;
}

// ---- capabilities

const QVector<Capability>& capabilityTable() {
    static const QVector<Capability> t = {
        {"status", "status question", true, true},
        {"goto", "go to a wavelength, 400 to 800 nm", true, true},
        {"slit", "slit", true, true},
        {"read", "reading at one wavelength", true, true},
        {"scan", "scan at 15.6 and 48 nm/min", true, true},
        {"initialise", "initialisation", true, true},
        {"beam_mode", "double beam", true, true},
        {"lamp_off", "deuterium lamp off", true, true},
        {"accessory", "accessory port read; accessory motor halted", true, true},
        // tried on the instrument with gbc-test, 2026-12-23: all steps passed
        {"a5", "a byte A5 inside a command sent twice (501.06 nm and every 5.12 nm from there)", true, false},
        {"stop", "stop of a running scan or reading", true, false},
        {"filters", "filters below 375 nm", true, false},
        {"lamp", "deuterium lamp on", true, false},
        {"mirror", "source mirror", true, false},
        {"range", "190 to 900 nm", true, false},
        {"speeds", "scan speeds by formula", true, false},
        {"long_parts", "scan parts of up to 12,000 data", true, false},
        {"cells", "cell changer", true, false},
    };
    return t;
}

constexpr int kTopSpeed = 1000;   // the fastest one in the instrument test

Confirmed::Confirmed(const QStringList& keys) {
    for (const Capability& c : capabilityTable())
        if (c.confirmed) m_keys.insert(QLatin1String(c.key));
    if (has("speeds")) m_maxSpeed = kTopSpeed;
    add(keys);
}

Confirmed Confirmed::only(const QStringList& keys) {
    Confirmed c;
    c.m_keys.clear();
    c.m_maxSpeed = 0;
    for (const Capability& x : capabilityTable())
        if (x.recorded) c.m_keys.insert(QLatin1String(x.key));
    c.add(keys);
    return c;
}

void Confirmed::add(const QStringList& keys) {
    for (const QString& entry : keys) {
        const QStringList kv = entry.trimmed().split(':');
        const QString key = kv[0].trimmed();
        for (const Capability& c : capabilityTable()) {
            if (key != QLatin1String(c.key) || kv.size() > 2) continue;
            if (key == "speeds") {
                bool ok = true;
                const int top = kv.size() == 2 ? kv[1].trimmed().toInt(&ok) : kTopSpeed;
                if (!ok || top < 2) continue;
                m_maxSpeed = std::max(m_maxSpeed, std::min(top, kTopSpeed));
            } else if (kv.size() == 2) continue;
            m_keys.insert(key);
        }
    }
}

Confirmed Confirmed::everything() {
    QStringList l;
    for (const Capability& c : capabilityTable()) l << QLatin1String(c.key);
    Confirmed c(l);
    c.m_keys.insert("test");
    return c;
}

static QMutex s_labMutex;
static Confirmed& labSet() {
    static Confirmed c;
    return c;
}
Confirmed labConfirmed() {
    QMutexLocker lock(&s_labMutex);
    return labSet();
}
void setLabConfirmed(const QStringList& keys) {
    const Confirmed c(keys);
    QMutexLocker lock(&s_labMutex);
    labSet() = c;
}

// ---- framing

// Length of the frame that starts with these two bytes (with the length byte), 0 if none does.
static int frameLength(quint8 len, char type) {
    switch (type) {
    case 'S': return len == 25 ? 26 : 0;
    case 'C': return len == 5 ? 6 : 0;
    case 'N': return len == 5 ? 6 : 0;
    case 'P': case 'I': return len == 3 ? 4 : 0;
    default: return 0;
    }
}

static bool plausible(const QByteArray& f) {   // the constant bytes, as far as the frame has any
    switch (f[1]) {
    case 'P': return f[2] == char(0x41);
    case 'I': return f[2] >= 1 && f[2] <= 3 && f[3] >= 1 && f[3] <= 9;
    case 'S': { Status s; return parseStatus(f, &s); }
    default: return true;
    }
}

QVector<QByteArray> Parser::feed(const QByteArray& bytes) {
    QVector<QByteArray> out;
    m_buf += bytes;
    int i = 0;
    const int n = m_buf.size();
    auto skip = [&] {
        ++i;
        ++m_skipped;
        m_synced = false;
    };
    while (i < n) {
        const quint8 len = quint8(m_buf[i]);
        if (i + 1 >= n) {
            if (len == 25 || len == 5 || len == 3) break;   // may be the start of a frame
            skip();
            continue;
        }
        const int size = frameLength(len, m_buf[i + 1]);
        if (!size) {
            skip();
            continue;
        }
        if (i + size > n) break;
        const QByteArray f = m_buf.mid(i, size);
        bool good = plausible(f);
        if (good && !m_synced && (f[1] == 'C' || f[1] == 'N')) {   // after rubbish: only if another frame, or nothing, follows
            const int j = i + size;
            if (j + 1 < n) good = frameLength(quint8(m_buf[j]), m_buf[j + 1]) > 0;
            else if (j < n) good = m_buf[j] == 25 || m_buf[j] == 5 || m_buf[j] == 3;
        }
        if (!good) {
            skip();
            continue;
        }
        out.append(f);
        m_synced = true;
        i += size;
    }
    m_buf.remove(0, i);
    return out;
}

QVector<QByteArray> RequestParser::feed(const QByteArray& bytes) {
    QVector<QByteArray> out;
    m_buf += bytes;
    int i = 0;
    const int n = m_buf.size();
    const char a5 = char(0xA5);
    while (i < n) {
        if (m_buf[i] != a5 || (i + 2 < n && (m_buf[i + 2] < 1 || m_buf[i + 2] > 16))) {
            ++i;
            ++m_skipped;
            continue;
        }
        if (i + 2 >= n) break;
        const int size = 3 + m_buf[i + 2];
        QByteArray f = m_buf.mid(i, 3);
        int j = i + 3;
        bool broken = false;
        while (f.size() < size && j < n) {
            if (m_doubled && m_buf[j] == a5) {
                if (j + 1 >= n) break;
                if (m_buf[j + 1] != a5) {   // a new frame starts here: the one before was cut off
                    broken = true;
                    break;
                }
                ++j;
            }
            f.append(m_buf[j++]);
        }
        if (broken) {
            m_skipped += j - i;
            i = j;
            continue;
        }
        if (f.size() < size) break;
        out.append(f);
        i = j;
    }
    m_buf.remove(0, i);
    return out;
}

namespace {
// step, its text, and the second at which the instrument reported it
constexpr struct { const char* text; int at; } kStart[InitSteps::kSteps] = {
    {"Cell changer at the first position", 2},
    {"Deuterium lamp on", 3},
    {"First run: wavelength drive and filter wheel at zero", 54},
    {"First run: slit at 0.2 nm", 75},
    {"First run: deuterium lamp in the beam", 79},
    {"First run finished", 98},
    {"Second run: wavelength drive and filter wheel at zero", 132},
    {"Second run: slit at 0.2 nm", 154},
    {"Second run: deuterium lamp in the beam", 157},
    {"Second run finished", 174},
    {"Deuterium lamp off", 176},
    {"Wavelength 800 nm, slit 0.2 nm", 189},
    {"Zero at 800 nm read", kInitSeconds}};
}  // namespace

QString InitSteps::tick(Step s) {
    if (m_seen[s]) return {};
    m_seen[s] = true;
    m_last = std::max(m_last, int(s));
    return QString::fromLatin1(kStart[s].text);
}

QStringList InitSteps::feed(const Status& st) {
    QStringList l;
    const auto add = [&](Step s) {
        const QString t = tick(s);
        if (!t.isEmpty()) l << t;
    };
    if (m_seen[Run2]) {
        if (!st.d2Lamp) add(LampOff);
        return l;
    }
    if (!st.initialising()) return l;
    add(LampOn);
    if (st.queued == 1) add(Run1);   // one of the two commands is left
    const bool second = m_seen[Run1];
    if (st.filter == 0 && !st.filterMoving && wavelength(st.pos) < 35) add(second ? Zero2 : Zero1);
    if (st.slit == 2 && !st.slitMoving) add(second ? Slit2 : Slit1);
    if (st.d2Mirror && st.filter == 2) add(second ? Lamp2 : Lamp1);
    return l;
}

int InitSteps::seconds(double since) const {
    if (m_last < 0) return 0;
    if (m_last == kSteps - 1) return kInitSeconds;
    return std::min(kStart[m_last].at + int(since), std::max(kStart[m_last].at, kStart[m_last + 1].at - 1));
}

bool parseStatus(const QByteArray& f, Status* st) {
    if (f.size() != 26 || f[0] != char(25) || f[1] != 'S') return false;
    // Bytes 2 to 13 are small numbers (up to 6 seen). Not checked more closely: a state that was never recorded must
    // still be understood as "not ready", not as no answer.
    for (int i = 2; i <= 13; ++i)
        if (quint8(f[i]) > 15) return false;
    st->queued = quint8(f[2]);
    st->grating = quint8(f[3]);
    st->slitMoving = f[4] != 0;
    st->filterMoving = f[5] != 0;
    st->source = f[6] != 0;
    st->uninitialised = f[9] != 0;
    st->door = f[10] != 0;
    st->sending = f[11] != 0;
    st->motor1 = f[7] != 0;
    st->motor2 = f[8] != 0;
    st->d2Lamp = f[12] != 0;
    st->d2Mirror = f[20] != 0;
    st->doubleBeam = f[25] != 0;
    st->gain = le16(f, 14);
    st->pos = le16(f, 16);
    st->slit = quint8(f[18]);
    st->filter = quint8(f[19]);
    st->changer = le16(f, 21);
    return true;
}

bool parseData(const QByteArray& f, Data* d) {
    if (f.size() != 6 || f[0] != char(5) || f[1] != 'C') return false;
    d->sample = le16(f, 2);
    d->reference = le16(f, 4);
    return true;
}

// ---- what a scan is made of

// Seen in the recordings: 4 at 400 to 550 nm, 5 at 550 to 700 nm, 6 at 765 and 800 nm; tried on the instrument: 2 at 190 to
// 250 nm, 3 at 300 nm, 6 at 900 nm. The limits at 275, 375 and 700 nm are inferred.
int filterFor(double nm) { return nm > 700 ? 6 : nm > 550 ? 5 : nm > 375 ? 4 : nm > 275 ? 3 : 2; }

double trueSpeed(int code) {
    const int v = 5 * code / 6;
    return v < 1 ? 0 : 1.2 * 76800 / (76800 / v);
}

const QVector<Speed>& speeds() {
    static const QVector<Speed> v = [] {
        QVector<Speed> l = {{0x30, 48.0, "48 nm/min", true}, {0x10, 15.6, "15.6 nm/min", true}};
        for (int code : {10, 100, 200, 500, 1000}) {   // those of the instrument test; none that it does not try
            const double nm = trueSpeed(code);
            l.append({code, nm, QString::number(nm, 'f', 1) + " nm/min", false});
        }
        return l;
    }();
    return v;
}

bool allowed(const Speed& s, const Confirmed& may) { return s.recorded || s.code <= may.maxSpeed(); }

const Speed* findSpeed(const QString& name) {
    if (name.isEmpty()) return &speeds()[0];
    for (const Speed& s : speeds())
        if (name == s.name) return &s;
    return nullptr;
}

const QVector<Interval>& intervals() {
    static const QVector<Interval> v = [] {
        QVector<Interval> l = {{0x30, 6, 0.06, 0.05999999865889549},   // exact values as in the saved files
                               {0x30, 8, 0.08, 0.07999999821186066},
                               {0x10, 16, 0.052, 0.05200609937310219}};
        for (const Speed& s : speeds()) {   // the others: whole frames nearest to a round interval
            if (s.recorded) continue;
            const double one = nmPerFrame(s.code);
            int last = 0;
            for (double want : {0.05, 0.1, 0.2, 0.5, 1.0}) {
                const int k = std::max(1, int(std::lround(want / one)));
                if (k == last || std::abs(k * one / want - 1) > 0.2) continue;
                last = k;
                l.append({s.code, k, std::round(k * one * 1000) / 1000, k * one});
            }
        }
        return l;
    }();
    return v;
}

const Interval* findInterval(int code, double step) {
    for (const Interval& i : intervals())
        if (i.speed == code && (!std::isfinite(step) || std::abs(step - i.nominal) < 5e-4)) return &i;
    return nullptr;
}

int scanPoints(double startNm, double endNm, const Interval& iv) {
    // as recorded, the last point is at or just below the end; with the longer intervals of other speeds, at or above it
    const double n = (startNm - endNm) / iv.nm;
    return int(iv.speed == 0x10 || iv.speed == 0x30 ? std::ceil(n) : std::floor(n + 1e-6)) + 1;
}

QVector<Part> planScan(double startNm, double endNm, const Interval& iv, int maxFrames, double minNm) {
    // The roundings reproduce all recorded scans, the 700-400 nm one (10 parts) included.
    const int total = scanPoints(startNm, endNm, iv);
    const double units = 50 * iv.nm;   // per point
    const auto exact = [&](int point) { return 50 * startNm + 200 - point * units; };
    // where the data of a point begin: half an interval above it, rounded as in all recorded commands
    const auto edge = [&](double x) { return int(std::floor(x + units / 2 + units / iv.frames / 2 + 0.85)); };
    QVector<Part> parts;
    for (int first = 0; first < total;) {
        Part p;
        const double nm = startNm - first * iv.nm;
        p.first = first;
        p.filter = filterFor(nm);
        int last = std::min(total - 1, first + maxFrames / iv.frames - 1);
        const double change = p.filter == 6 ? 700 : p.filter == 5 ? 550 : p.filter == 4 ? 375
                              : p.filter == 2 ? 0 : nm > kLampChangeNm ? kLampChangeNm : 275;
        const int limit = change > 0 ? int(std::ceil((startNm - change) / iv.nm)) : total;
        last = std::min(last, limit);
        const int rest = total - 1 - last;   // no part of only a few points (half a nm or less) at the end
        if (rest > 0 && rest < 8 && rest * iv.nm < 0.6 && last < limit)   // (beyond a change they need their own filter and lamp)
            last = last + rest - first < maxFrames / iv.frames ? total - 1 : last - std::min(8, (last - first) / 2);
        p.points = last - first + 1;
        // A last part of a few points (under 0.6 nm) beyond a change is sent as one of 8: no shorter one was ever recorded. The rest is not used
        const int sent = last == total - 1 && !parts.isEmpty() && p.points < 8 && p.points * iv.nm < 0.6 ? 8 : p.points;
        p.frames = sent * iv.frames;
        p.pos = parts.isEmpty() ? position(startNm) : int(std::floor(exact(first) + 0.53));
        p.high = parts.isEmpty() ? edge(p.pos) : parts.last().low;
        p.low = edge(exact(first + sent));
        if (last == total - 1)   // as recorded; the grating is never sent below the range (it runs on by itself)
            p.low = std::max({p.low, p.points < 8 ? 0 : position(endNm) - int(std::ceil(units / 2 - 1e-3)) + 1, position(minNm) - 1});
        parts.append(p);
        first = last + 1;
    }
    return parts;
}

// ---- the allow-list

bool checkGroup(Place place, const QVector<QByteArray>& g, QString* why, const Confirmed& may) {
    const auto no = [why](const QString& t) {
        if (why) *why = t;
        return false;
    };
    const auto needs = [&](const char* key) { return may.has(key) || no("not yet tried on the instrument"); };
    static const QByteArray home = frame(0x13, QByteArray("\x00\x41\x01\x00\x02", 5));
    static const QVector<QByteArray> startUp = {
        frame(0x14), frame(0x17), frame(0x13, QByteArray("\x00\x41\x01\x00\x02", 5)),
        frame(0x14), frame(0x17), frame(0x13, QByteArray("\x00\x41\x01\x00\x02", 5)), frame(0x11, "\x41")};
    static const QVector<QByteArray> init = {frame(0x0C), frame(0x0C), frame(0x11, "\x41")};
    const QByteArray filter6 = frame(0x03, QByteArray(1, 6)), toZero = frame(0x05, u16(position(kZeroNm)));
    const auto body = [](const QByteArray& f, int cmd, int dataSize) {   // the data of a well-formed frame
        const bool r = f.size() == 4 + dataSize && f[0] == char(0xA5) && f[1] == char(0x20)
                       && f[2] == char(dataSize + 1) && f[3] == char(cmd);
        return r ? f.mid(4) : QByteArray();
    };
    const auto slitOk = [&body](const QByteArray& f) {   // 0.1 to 2.0 nm
        const QByteArray d = body(f, 0x06, 1);
        return !d.isEmpty() && d[0] >= 1 && d[0] <= 20;
    };
    if (!may.has("a5"))
        for (const QByteArray& f : g)
            if (f.mid(2).contains(char(0xA5))) return no("not yet tried on the instrument: a byte A5 in the command");
    const int minPos = position(may.minNm()), maxPos = position(may.maxNm());
    const QString range = QStringLiteral(" outside %1 to %2 nm").arg(may.minNm()).arg(may.maxNm());
    switch (place) {
    case Place::Status:
        return g == QVector<QByteArray>{frame(0x01)} || no("only the status question");
    case Place::DoorClosed:
        return g == QVector<QByteArray>{frame(0x11, "\x41")} || no("not the recorded question");
    case Place::StartUp:
        return g == startUp || no("not the recorded start-up group");
    case Place::Initialise:
        return g == init || no("not the recorded initialisation group");
    case Place::AfterInit:
        return (g.size() == 4 && g[0] == toZero && slitOk(g[1]) && g[2] == frame(0x09, QByteArray(1, 0))
                && g[3] == filter6) || no("not the recorded group after an initialisation");
    case Place::Zero:
        return (g.size() == 3 && slitOk(g[0]) && g[1] == filter6 && g[2] == toZero) || no("not the recorded zero group");
    case Place::Prepare:
        return g == QVector<QByteArray>{frame(0x0A, "\x01")} || no("not the recorded command before a measurement");
    case Place::Move:
    case Place::MovePart: {
        QVector<QByteArray> r = g;
        if (place == Place::Move) {
            if (r.isEmpty() || r.first() != frame(0x02)) return no("not the recorded order for a movement");
            r.removeFirst();
        }
        const QByteArray d = r.isEmpty() ? QByteArray() : body(r.last(), 0x05, 2);
        if (d.isEmpty() || r.size() > 2) return no("not the recorded order for a movement");
        const int pos = le16(d, 0);
        if (pos < minPos || pos > maxPos) return no("wavelength" + range);
        if (r.size() == 2) {
            const QByteArray f = body(r.first(), 0x03, 1);
            const double nm = wavelength(pos);
            if (f.isEmpty() || (f[0] != filterFor(nm) && f[0] != filterFor(nm + 0.02)))
                return no("not the filter for this wavelength");
        }
        return true;
    }
    case Place::Slit:
        return (g.size() == 1 && slitOk(g[0])) || no("slit outside 0.1 to 2.0 nm");
    case Place::Read: {
        const QByteArray d = g.size() == 1 ? body(g[0], 0x08, 2) : QByteArray();
        const int n = d.isEmpty() ? 0 : le16(d, 0);
        return n == 16 || n == 80 || n == 160 || (n == 800 && may.has("test")) || no("not a recorded reading time");
    }
    case Place::Scan: {
        const QByteArray d = g.size() == 1 ? body(g[0], 0x07, 8) : QByteArray();
        if (d.isEmpty()) return no("not a scan command");
        const int low = le16(d, 0), high = le16(d, 2), speed = le16(d, 4), n = le16(d, 6);
        const int above = speed == 0x10 || speed == 0x30 ? 3 : 55;   // it starts one data interval above
        if (low < minPos - 1 || high > maxPos + above || low >= high) return no("scan range" + range);
        if (n < 1 || n > may.maxFrames()) return no("too many data for one scan part");
        bool known = false;
        for (const Speed& s : speeds()) known = known || (s.code == speed && allowed(s, may));
        if (!known) return no("not a speed that may be used");
        for (const Interval& iv : intervals())
            if (iv.speed == speed && n % iv.frames == 0 && std::abs(n / iv.frames * 50 * iv.nm - (high - low)) <= 8 + 50 * iv.nm)
                return true;
        return no("speed, range and number of data do not belong together");
    }
    case Place::Port:
        return g == QVector<QByteArray>{frame(0x11, "\x41")} || no("only the accessory question");
    case Place::LampOff:
        return needs("lamp_off") && (g == QVector<QByteArray>{frame(0x09, QByteArray(1, 0))} || no("only the deuterium lamp off"));
    case Place::HaltChanger:
        return needs("accessory") && (g == QVector<QByteArray>{frame(0x14)} || no("only the halt of the changer motor"));
    case Place::Model:
        return needs("test") && (g == QVector<QByteArray>{frame(0x0D)} || no("only the model question"));
    case Place::Stop:
        return needs("stop") && (g == QVector<QByteArray>{frame(0x02)} || no("only the stop"));
    case Place::LampOn:
        return needs("lamp") && (g == QVector<QByteArray>{frame(0x09, "\x01")} || no("only the deuterium lamp on"));
    case Place::Mirror: {
        const QByteArray d = g.size() == 1 ? body(g[0], 0x04, 1) : QByteArray();
        return needs("mirror") && ((!d.isEmpty() && quint8(d[0]) <= 1) || no("mirror position 0 or 1"));
    }
    case Place::Filter: {
        const QByteArray d = g.size() == 1 ? body(g[0], 0x03, 1) : QByteArray();
        return needs("test") && ((!d.isEmpty() && d[0] >= 2 && d[0] <= 6) || no("filter 2 to 6"));
    }
    case Place::ChangerHome:
        return needs("cells") && (g == QVector<QByteArray>{home} || no("only the changer's way home"));
    case Place::ChangerMove: {
        const QByteArray d = g.size() == 1 ? body(g[0], 0x12, 4) : QByteArray();
        const int steps = d.isEmpty() ? 0 : le16(d, 1);
        return needs("cells") && ((!d.isEmpty() && quint8(d[0]) <= 1 && d[3] == 1 && steps >= 1
                                   && steps <= cellPosition("standard", kCells)) || no("not a way between two cells"));
    }
    }
    return no("not on the list of allowed commands");
}

// ---- the cell changer

const QVector<CellHolder>& cellHolders() {
    static const QVector<CellHolder> v = {{"thermostatted", "6 cells, thermostatted", 210},
                                          {"standard", "6 cells, standard", 255.9}};
    return v;
}

int cellPosition(const QString& holder, int cell) {
    if (cell >= 1 && cell <= kCells)
        for (const CellHolder& h : cellHolders())
            if (holder == QLatin1String(h.key)) return int(std::lround(h.step * (cell - 1)));
    return -1;
}

QByteArray changerMove(int steps) {
    return frame(0x12, QByteArray(1, steps > 0 ? 1 : 0) + u16(std::abs(steps)) + QByteArray(1, 1));
}

}  // namespace gbc920

using namespace gbc920;

static QString rangeText(const Confirmed& may) {
    return QStringLiteral("the range is %1 to %2 nm").arg(may.minNm()).arg(may.maxNm());
}
static const QString kDoor = QStringLiteral("Close the sample compartment");

// ======================================================================= driver: what it is

SerialSettings Gbc920Driver::serialSettings() const {
    SerialSettings s;
    s.baud = 9600;
    s.dataBits = 8;
    s.parity = 'N';
    s.stopBits = 2;
    s.rts = s.dtr = true;
    return s;
}

Capabilities Gbc920Driver::capabilities() const {
    Capabilities c;
    c.minNm = m_may.minNm();
    c.maxNm = m_may.maxNm();
    c.step = c.slit = true;
    QVector<Speed> fast = speeds();
    std::sort(fast.begin(), fast.end(), [](const Speed& a, const Speed& b) { return a.nmPerMin > b.nmPerMin; });
    for (const Speed& s : fast) {
        if (!allowed(s, m_may)) continue;
        c.speeds.append(s.name);
        for (const Interval& i : intervals())
            if (i.speed == s.code && !c.steps.contains(i.nominal)) c.steps.append(i.nominal);
    }
    std::sort(c.steps.begin(), c.steps.end());
    for (int i = 1; i <= 20; ++i) c.slits.append(i / 10.0);
    c.ordinates = QStringList{kAbs, kPercentT};
    c.lines = m_may.uv();   // the deuterium lamp's mirror can be put in at any wavelength (instrument test, step 9)
    c.defaultStep = 0.06;
    c.defaultSlit = 0.2;
    c.defaultSpeed = speeds()[0].name;
    // an ordinary spectrum: about 200 nm/min, a point every nm, slit 2 nm (800 to 400 nm in 2 min; the slowest takes 9)
    for (const Interval& i : intervals())
        for (const Speed& s : speeds())
            if (s.code == i.speed && std::abs(s.nmPerMin - 200) < 5 && std::abs(i.nominal - 1) < 0.02 && allowed(s, m_may)) {
                c.defaultStep = i.nominal;
                c.defaultSlit = 2;
                c.keepSlit = false;
                c.defaultSpeed = s.name;
            }
    c.autoZero = c.baseline = c.gotoWavelength = c.stopScan = true;
    c.autoZeroKind = "800nm";
    c.baselineKind = "absorbance";
    c.scanOrdinate = kAbs;
    c.notes = QStringList{
        "Each scan speed has its own data intervals.",
        "Without a baseline the absorbance at 800 nm is set to zero, if it was read (initialisation or auto zero).",
        m_may.has("stop") ? "Stop ends a scan at once; the instrument is ready again after about 5 s." : "Stop ends a scan after the running part (at most 2 min).",
        "Above about 850 nm there is little light: use a wide slit.",
    };
    c.settings = QJsonArray{
        QJsonObject{{"key", "reading_s"}, {"label", "Reading time at one wavelength (s)"}, {"type", "choice"},
                    {"choices", QJsonArray{"0.2", "1", "2"}}, {"default", "2"}, {"advanced", false},
                    {"note", "Longer readings are less noisy."}}};
    if (m_may.has("cells")) {
        c.cells = kCells;
        QJsonArray holders;
        for (const CellHolder& h : cellHolders()) holders.append(QLatin1String(h.key));
        c.settings.append(QJsonObject{{"key", "cell_holder"}, {"label", "Cell holder (6 cells)"}, {"type", "choice"},
                                      {"choices", holders}, {"default", holders[0]}, {"advanced", true}});
    }
    return c;
}

QStringList Gbc920Driver::connectPlan() const {
    return {"the status question (A5 20 01 01) and which accessory is fitted (A5 20 02 11 41); nothing else if the instrument is "
            "initialised, except the deuterium lamp off (A5 20 02 09 00) if it was left on",
            "only when it is not initialised and the operator chooses Initialise: the recorded start-up commands and "
            "initialisation (about 3 min; the instrument checks its lamps itself), then 800 nm, slit 0.2 nm and a "
            "1 s reading as zero"};
}

static QString hex(const QByteArray& b) { return QString::fromLatin1(wire(b).toHex(' ')).toUpper(); }

QStringList Gbc920Driver::scanPlan(const ScanParams& p) const {
    QString e;
    if (!validate(p, &e)) return {e};
    const Speed* sp = findSpeed(p.speed);
    const QVector<Part> parts = planScan(p.startNm, p.endNm, *findInterval(sp->code, p.stepNm), m_may.maxFrames(), m_may.minNm());
    QStringList l;
    if (std::isfinite(p.slitNm))
        l << hex(frame(0x06, QByteArray(1, char(std::lround(p.slitNm * 10))))) + QStringLiteral("  slit, if it changes");
    l << hex(frame(0x0A, "\x01")) + QStringLiteral("  prepare");
    const bool lamp = p.endNm <= kLampChangeNm;
    bool mirror = false;
    if (lamp) l << hex(frame(0x09, "\x01")) + QStringLiteral("  deuterium lamp on (off again for a measurement above 350 nm only, or at the end of the connection)");
    const auto turn = [&](bool d2) {
        if (d2 != mirror) l << hex(frame(0x04, QByteArray(1, d2 ? 1 : 0))) + QStringLiteral("  source mirror to the %1 lamp").arg(d2 ? "deuterium" : "tungsten");
        mirror = d2;
    };
    for (const Part& q : parts) {
        turn(wavelength(q.pos) <= kLampChangeNm);
        l << hex(frame(0x03, QByteArray(1, char(q.filter)))) + " " + hex(frame(0x05, u16(q.pos)))
                 + QStringLiteral("  filter %1, go to %2 nm").arg(q.filter).arg(wavelength(q.pos), 0, 'f', 2);
        l << hex(frame(0x07, u16(q.low) + u16(q.high) + u16(sp->code) + u16(q.frames)))
                 + QStringLiteral("  scan %1 points").arg(q.points);
    }
    turn(wavelength(parts[0].pos) <= kLampChangeNm);
    l << hex(frame(0x05, u16(position(p.startNm)))) + QStringLiteral("  back to %1 nm").arg(p.startNm);
    return l;
}

bool Gbc920Driver::checkCommand(const QByteArray& command, QString* why) const {
    RequestParser rp;
    const QVector<QByteArray> g = rp.feed(command);
    if (g.isEmpty() || rp.skipped() || rp.pending()) {
        if (why) *why = "not a complete command";
        return false;
    }
    for (int i = 0; i < kPlaces; ++i)
        if (checkGroup(Place(i), g, nullptr, m_may)) return true;
    if (why) *why = "not on the list of allowed commands";
    return false;
}

bool Gbc920Driver::validate(const ScanParams& p, QString* error) const {
    const auto no = [error](const QString& t) {
        if (error) *error = t;
        return false;
    };
    for (int cell : {p.sampleCell, p.blankCell})
        if (cell < 0 || cell > kCells) return no(QStringLiteral("cell 1 to %1").arg(kCells));
    if (!(p.startNm > p.endNm)) return no("the scan runs from the higher to the lower wavelength");
    if (!(p.startNm <= m_may.maxNm() && p.endNm >= m_may.minNm())) return no(rangeText(m_may));
    if (p.startNm - p.endNm < 1) return no("the shortest scan is 1 nm");
    const Speed* s = findSpeed(p.speed);
    if (!s || !allowed(*s, m_may)) return no("scan speed " + capabilities().speeds.join(" or "));
    if (!findInterval(s->code, p.stepNm)) {
        QStringList l;
        for (const Interval& i : intervals())
            if (i.speed == s->code) l << QString::number(i.nominal);
        return no(QStringLiteral("at %1 the data interval is %2 nm").arg(s->name, l.join(" or ")));
    }
    if (!m_may.has("a5"))   // known before anything moves, not in the middle of the scan
        for (const Part& q : planScan(p.startNm, p.endNm, *findInterval(s->code, p.stepNm), m_may.maxFrames(), m_may.minNm()))
            if ((u16(q.pos) + u16(q.low) + u16(q.high) + u16(q.frames)).contains(char(0xA5)))
                return no("this range needs a command not yet tried on the instrument; start 0.1 nm higher or lower");
    if (std::isfinite(p.slitNm)) {
        const double t = p.slitNm * 10;
        if (t < 0.999 || t > 20.001 || std::abs(t - std::round(t)) > 1e-6) return no("slit 0.1 to 2.0 nm in steps of 0.1 nm");
    }
    if (!p.ordinate.isEmpty() && p.ordinate != kAbs && p.ordinate != kPercentT) return no("ordinate A or %T");
    return true;
}

QStringList Gbc920Driver::fitParams(ScanParams* p, const QString& chosen) const {
    const ScanParams was = *p;
    const auto num = [](double v) { return QString::number(v, 'g', 6); };
    double hi = std::min(m_may.maxNm(), std::max(p->startNm, p->endNm)), lo = std::max(m_may.minNm(), std::min(p->startNm, p->endNm));
    if (!(hi - lo >= 1)) {   // nothing of the range is left
        hi = 800;
        lo = 400;
    }
    p->startNm = hi;
    p->endNm = lo;
    // the speed and the data interval belong together
    const Interval* iv = nullptr;
    if (chosen == "step")
        for (const Interval& i : intervals())
            for (const Speed& x : speeds())
                if (!iv && x.code == i.speed && allowed(x, m_may) && std::abs(i.nominal - p->stepNm) < 1e-6) iv = &i;
    const Capabilities own = capabilities();
    const Speed* s = findSpeed(p->speed.isEmpty() ? own.defaultSpeed : p->speed);
    if (!s || !allowed(*s, m_may)) s = findSpeed(own.defaultSpeed);
    if (iv) {
        for (const Speed& x : speeds())
            if (x.code == iv->speed) s = &x;
    } else {
        if (std::isfinite(p->stepNm)) iv = findInterval(s->code, p->stepNm);
        if (!iv && s->name == own.defaultSpeed) iv = findInterval(s->code, own.defaultStep);
        if (!iv) iv = findInterval(s->code, NAN);
    }
    p->speed = s->name;
    p->stepNm = iv->nominal;
    if (!std::isfinite(p->slitNm)) p->slitNm = own.defaultSlit;
    p->slitNm = std::round(std::min(2.0, std::max(0.1, p->slitNm)) * 10) / 10;
    for (int* cell : {&p->sampleCell, &p->blankCell})
        if (*cell < 1 || *cell > kCells) *cell = m_may.has("cells") ? 1 : 0;
    if (p->ordinate != kAbs && p->ordinate != kPercentT) p->ordinate.clear();
    p->integrationS = NAN;

    QStringList l;
    if (p->startNm != was.startNm || p->endNm != was.endNm)
        l << QStringLiteral("range %1 to %2 nm (was %3 to %4)").arg(num(p->startNm), num(p->endNm), num(was.startNm), num(was.endNm));
    if (std::isfinite(was.stepNm) && std::abs(p->stepNm - was.stepNm) > 1e-6)
        l << QStringLiteral("step %1 nm (was %2)").arg(num(p->stepNm), num(was.stepNm));
    if (!was.speed.isEmpty() && p->speed != was.speed) l << QStringLiteral("speed %1 (was %2)").arg(p->speed, was.speed);
    if (std::isfinite(was.slitNm) && std::abs(p->slitNm - was.slitNm) > 1e-6)
        l << QStringLiteral("slit %1 nm (was %2)").arg(num(p->slitNm), num(was.slitNm));
    if (p->ordinate.isEmpty() && !was.ordinate.isEmpty()) l << QStringLiteral("ordinate A (was %1)").arg(was.ordinate);
    return l;
}

bool Gbc920Driver::prepareReading(const ScanParams& p, QString* error) {
    if (!std::isfinite(p.slitNm)) return true;
    const int tenths = int(std::lround(p.slitNm * 10));
    if (tenths < 1 || tenths > 20) {
        if (error) *error = "slit 0.1 to 2.0 nm in steps of 0.1 nm";
        return false;
    }
    if (m_st.slit == tenths) return true;
    const bool due = m_readDue;
    if (!ready(error) || !setSlit(tenths, error)) return false;
    m_readDue = due;
    return true;
}

double Gbc920Driver::estimateScanSeconds(const ScanParams& p) const {
    if (!validate(p, nullptr)) return NAN;
    const QVector<Part> parts = planScan(p.startNm, p.endNm, *findInterval(findSpeed(p.speed)->code, p.stepNm), m_may.maxFrames(), m_may.minNm());
    double s = 0;
    for (const Part& q : parts) s += q.frames / kFramesPerSecond + 8;   // 7 to 9 s between parts
    return s;
}

bool Gbc920Driver::applySettings(const QJsonObject& values, QJsonObject* now, QString* error) {
    if (values.contains("reading_s")) {
        const QString v = values["reading_s"].toString();
        if (v != "0.2" && v != "1" && v != "2") {
            if (error) *error = "reading time 0.2, 1 or 2 s";
            return false;
        }
        m_readFrames = int(std::lround(v.toDouble() * kFramesPerSecond));
    }
    if (values.contains("cell_holder") && m_may.has("cells")) {
        const QString h = values["cell_holder"].toString();
        if (cellPosition(h, 1) < 0) {
            if (error) *error = "no such cell holder";
            return false;
        }
        if (h != m_holder) m_cell = 0;   // home again before the next cell
        m_holder = h;
    }
    if (now) {
        *now = QJsonObject{{"reading_s", QString::number(m_readFrames / kFramesPerSecond)}};
        if (m_may.has("cells")) (*now)["cell_holder"] = m_holder;
    }
    return true;
}

// ======================================================================= driver: link

static double simScale(Transport* io) {
    auto* s = dynamic_cast<SimTransport*>(io);
    return s ? std::min(1.0, s->simulator()->timeScale()) : 1.0;
}

int Gbc920Driver::scaled(int ms) const {
    const double k = simScale(m_io);
    return k < 1 ? std::max(1500, int(ms * k)) : ms;
}

int Gbc920Driver::pollMs() const { return std::max(3, int(550 * simScale(m_io))); }   // the recorded rhythm

bool Gbc920Driver::sendGroup(Place place, const QVector<QByteArray>& g, QString* error) {
    QString why;
    bool ok = checkGroup(place, g, &why, m_may);
    if (ok && (place == Place::DoorClosed || place == Place::StartUp || place == Place::Initialise)
        && !(m_allowInit && m_st.needsInit())) {
        ok = false;
        why = "only for an initialisation the operator asked for";
    }
    QByteArray b;
    for (const QByteArray& f : g) b += wire(f);
    if (!ok) {
        m_io->note("refused, not sent: " + QString::fromLatin1(b.toHex(' ')).toUpper() + " (" + why + ")");
        if (error) *error = "command refused: " + why;
        return false;
    }
    if (!m_io->send(b)) {
        if (error) *error = "The connection was lost. Check the cable and connect again.";
        return false;
    }
    return true;
}

void Gbc920Driver::receive(int ms) {
    const qint64 before = m_parser.skipped();
    for (const QByteArray& f : m_parser.feed(m_io->receive(ms))) {
        Data d;
        if (parseStatus(f, &m_st)) {
            ++m_answers;
            m_doorSeen = m_doorSeen || m_st.door;
        } else if (parseData(f, &d)) m_data.append(d);
        else if (f[1] == 'P') {
            m_port = quint8(f[3]);
            ++m_ports;
        }
    }
    if (m_parser.skipped() != before)
        m_io->note(QStringLiteral("%1 received bytes belong to no reply").arg(m_parser.skipped() - before));
}

bool Gbc920Driver::ask(QString* error) {
    for (int i = 0; i < 100; ++i) {   // late replies to an earlier question
        const qint64 n = m_answers;
        const int d = m_data.size();
        receive(0);
        if (m_answers == n && m_data.size() == d) break;
    }
    const qint64 n = m_answers;
    if (!sendGroup(Place::Status, {frame(0x01)}, error)) return false;
    QElapsedTimer t;
    t.start();
    const int limit = scaled(5000);   // seen: 0.04 to 2.1 s
    while (m_answers == n && t.elapsed() < limit) receive(std::max(2, std::min(50, pollMs())));
    if (m_answers != n) return true;
    if (error) *error = "The instrument does not answer. Check that it is switched on and the cable is connected.";
    return false;
}

bool Gbc920Driver::waitUntil(const std::function<bool()>& done, int timeoutMs, const QString& what, QString* error,
                             const std::function<void()>& each) {
    QElapsedTimer t;
    t.start();
    const int limit = scaled(timeoutMs);
    for (;;) {
        if (!ask(error)) return false;
        if (m_starting) initSeen();
        if (done()) return true;
        if (each) each();
        if (cancelled()) {
            if (error) *error = "stopped";
            return false;
        }
        if (t.elapsed() > limit) {
            if (error) *error = QStringLiteral("The instrument did not finish in time (%1).").arg(what);
            return false;
        }
        QElapsedTimer nap;
        nap.start();
        while (nap.elapsed() < pollMs()) receive(int(std::max<qint64>(1, pollMs() - nap.elapsed())));
    }
}

bool Gbc920Driver::waitSettled(int pos, int slit, int filter, int timeoutMs, QString* error) {
    int still = 0, good = 0;   // idle, but not where it should be; idle and there (one reply may be an older one)
    const auto there = [&] {
        return (pos < 0 || m_st.pos == pos) && (slit < 0 || m_st.slit == slit) && (filter < 0 || m_st.filter == filter);
    };
    const auto done = [&] {
        if (!m_st.idle()) {
            still = good = 0;
            return false;
        }
        good = there() ? good + 1 : 0;
        return good >= 2 || (!good && ++still > 5);
    };
    // a movement that was started is waited for, also after Stop
    const std::atomic_bool* cancel = m_cancel;
    m_cancel = nullptr;
    const bool r = waitUntil(done, timeoutMs, "movement", error);
    m_cancel = cancel;
    if (!r) return false;
    if (there()) return true;
    if (error)
        *error = QStringLiteral("The instrument stopped at %1 nm, slit %2 nm, filter %3 instead of the setting asked for.")
                     .arg(wavelength(m_st.pos), 0, 'f', 2).arg(m_st.slit / 10.0, 0, 'f', 1).arg(m_st.filter);
    return false;
}

// ======================================================================= driver: connect and initialise

void Gbc920Driver::fill(InstrumentStatus* st) const {
    st->wavelengthNm = wavelength(m_st.pos);
    st->slitNm = m_st.slit / 10.0;
    st->ready = m_st.idle() && !m_st.needsInit() && !m_st.door;
    st->reading = NAN;
    st->readingOrdinate = kAbs;
    st->activity.clear();
    if (m_st.door) st->phase = kDoor;
    else if (m_st.needsInit()) st->phase = m_st.d2Lamp ? "Initialising" : "Not initialised";
    else if (m_st.sending || m_st.grating >= 2) st->phase = "Scanning";
    else if (m_st.grating) st->phase = "Going to a wavelength";
    else if (m_st.slitMoving) st->phase = "Setting the slit";
    else if (m_st.filterMoving) st->phase = "Changing the filter";
    else if (!m_st.idle()) st->phase = "Busy";
    else st->phase = "Ready";
    st->extra = QJsonObject{{"door_open", m_st.door}, {"initialised", !m_st.needsInit()}, {"filter", m_st.filter},
                            {"gain", m_st.gain}, {"grating", m_st.grating},
                            {"d2_lamp", m_st.d2Lamp}, {"d2_mirror", m_st.d2Mirror}};
    if (m_cell) st->extra["cell"] = m_cell;
    if (std::isfinite(m_a0)) st->extra["a0"] = m_a0;
}

bool Gbc920Driver::connectInstrument(QJsonObject* id, QString* error) {
    // The status question until an answer comes, as recorded (an instrument that is off stays silent).
    m_parser.reset();
    QElapsedTimer t;
    t.start();
    const int limit = scaled(15000);
    while (m_answers == 0) {
        connectStep(QStringLiteral("Waiting for the instrument to answer · %1 s").arg(t.elapsed() / 1000));
        if (!sendGroup(Place::Status, {frame(0x01)}, error)) return false;
        QElapsedTimer nap;
        nap.start();
        while (m_answers == 0 && nap.elapsed() < pollMs()) receive(int(std::max<qint64>(1, pollMs() - nap.elapsed())));
        if (cancelled()) {
            if (error) *error = "stopped";
            return false;
        }
        if (m_answers == 0 && t.elapsed() > limit) {
            if (error)
                *error = m_parser.skipped() ? "The answers cannot be read. Check the port and the cable."
                                            : "The instrument does not answer. Check that it is switched on and the cable "
                                              "is connected.";
            return false;
        }
    }
    if (!ask(error)) return false;
    const bool before = !m_st.needsInit();
    if (before && m_st.d2Lamp) {   // left on: an interrupted initialisation, or a program that was ended
        QString e;
        if (!waitSettled(-1, -1, -1, 150000, &e) || !lampOff(&e)) m_io->note("the deuterium lamp is still on: " + e);
    }
    if (!before) {
        if (!m_allowInit) {   // connected all the same: it answers, but ready() refuses every measurement and movement
            if (id)
                *id = QJsonObject{{"model", "GBC UV/VIS 920"}, {"cell_changer", false}, {"initialised_before", false},
                                  {"initialised", false}, {"door_open", m_st.door}};
            return true;
        }
        if (!initialise(error)) return false;
    }
    QString e;
    if (before && m_may.has("cells") && !askPort(&e)) m_io->note(e);   // (the initialisation has asked already)
    if (id) {
        *id = QJsonObject{{"model", "GBC UV/VIS 920"}, {"cell_changer", m_may.has("cells") && (!m_ports || isChanger(m_port))}, {"initialised_before", before},
                          {"initialised", true}, {"door_open", m_st.door},
                          {"slit_nm", m_st.slit / 10.0}, {"filter", m_st.filter}};
        if (std::isfinite(m_a0)) (*id)["a0"] = m_a0;
    }
    return true;
}

void Gbc920Driver::initSeen() {
    const auto show = [this](const QString& step) {
        const int s = m_steps.seconds(m_stepTimer.elapsed() / 1000.0 / simScale(m_io));
        if (step.isEmpty() && s == m_initShown) return;
        m_initShown = s;
        if (m_initProgress) m_initProgress(s, kInitSeconds, step);
    };
    for (const QString& t : m_steps.feed(m_st)) {
        m_stepTimer.start();
        show(t);
    }
    show(QString());
}

bool Gbc920Driver::initialise(QString* error) {
    m_steps = {};
    m_initShown = -1;
    m_stepTimer.start();
    m_starting = true;
    struct Over { bool& on; ~Over() { on = false; } } over{m_starting};
    const auto tick = [this](InitSteps::Step s) {
        const QString t = m_steps.tick(s);
        if (t.isEmpty()) return;
        m_stepTimer.start();
        if (m_initProgress) m_initProgress(m_steps.seconds(0), kInitSeconds, t);
    };
    if (m_initProgress) m_initProgress(0, kInitSeconds, QString());
    if (!m_st.d2Lamp) {
        // The recorded instrument waited here for as long as the compartment was open.
        connectStep(m_st.door ? kDoor : QStringLiteral("Starting the initialisation"));
        if (!waitUntil([this] { return !m_st.door && !m_st.queued && m_st.grating != 5; }, 600000,
                       "waiting for the sample compartment to be closed", error,
                       [this] { connectStep(m_st.door ? kDoor : QStringLiteral("Starting the initialisation")); }))
            return false;
        // The start-up commands drive the accessory: only the one they were recorded with, and only when it answers.
        qint64 ports = m_ports;
        int rest = 0;
        const auto quiet = [&] {   // two replies in a row, and the answer about the accessory
            rest = !m_st.queued && !m_st.motor1 && !m_st.motor2 ? rest + 1 : 0;
            return rest >= 2 && m_ports != ports;
        };
        if (!sendGroup(Place::DoorClosed, {frame(0x11, "\x41")}, error)) return false;
        if (!waitUntil(quiet, 10000, "accessory question", error)) return false;
        if (!isChanger(m_port)) {
            if (error) *error = "No cell changer is reported. The start-up is only known with it; nothing was moved.";
            return false;
        }
        if (m_st.door) {   // opened again meanwhile: nothing moves
            if (error) *error = kDoor;
            return false;
        }
        ports = m_ports;
        rest = 0;
        const QByteArray f13 = frame(0x13, QByteArray("\x00\x41\x01\x00\x02", 5));
        if (!sendGroup(Place::StartUp, {frame(0x14), frame(0x17), f13, frame(0x14), frame(0x17), f13, frame(0x11, "\x41")}, error))
            return false;
        if (!waitUntil(quiet, 30000, "cell changer", error)) {
            sendGroup(Place::HaltChanger, {frame(0x14)}, nullptr);
            return false;
        }
        if (!changerHome(m_port) && !askPort(error)) return false;   // the first answer may be from before it arrived
        if (!changerHome(m_port)) {
            if (error) *error = "The cell changer did not reach its first position. The initialisation was not started.";
            return false;
        }
        tick(InitSteps::Changer);
        if (m_st.door) {
            if (error) *error = kDoor;
            return false;
        }
        if (!sendGroup(Place::Initialise, {frame(0x0C), frame(0x0C), frame(0x11, "\x41")}, error)) return false;
        if (!waitUntil([this] { return m_st.d2Lamp; }, 10000, "the initialisation did not start", error)) return false;
    }
    // Finished: nothing queued, the grating ready, byte 9 back to 0. (The deuterium lamp, byte 12, is still on.)
    const auto progress = [&] { connectStep(m_st.door ? kDoor : QStringLiteral("Initialising · about 3 min")); };
    const std::atomic_bool* cancel = m_cancel;   // it cannot be interrupted; Stop only ends the waiting
    int done = 0;   // byte 9 also goes to 0 for a while on the way: two replies in a row, and everything still
    if (!waitUntil([&] { return (done = m_st.idle() && !m_st.needsInit() ? done + 1 : 0) >= 2; }, 300000, "initialisation", error, progress)) {
        if (cancel && *cancel && error) *error = "stopped; the instrument goes on with its initialisation (about 3 min). Its deuterium "
                                                "lamp is then on until the next connection";
        return false;
    }
    bool go = true;
    if (m_st.door) {   // nothing moves while the compartment is open
        connectStep(kDoor);
        go = waitUntil([this] { return !m_st.door && m_st.idle(); }, 600000, kDoor, error);
    }
    if (!go || m_st.door || cancelled()) {   // it stays where it is; only the lamp of the initialisation goes off
        if (error && error->isEmpty()) *error = "stopped";
        m_cancel = nullptr;
        QString e;
        if (!lampOff(&e)) m_io->note("the deuterium lamp is still on: " + e);
        m_cancel = cancel;
        return false;
    }
    tick(InitSteps::Run2);
    connectStep("Going to 800 nm");
    const int slit = 2;
    if (!sendGroup(Place::AfterInit, {frame(0x05, u16(position(kZeroNm))), frame(0x06, QByteArray(1, char(slit))),
                                      frame(0x09, QByteArray(1, 0)), frame(0x03, QByteArray(1, 6))}, error))
        return false;
    if (!waitSettled(position(kZeroNm), slit, 6, 90000, error)) return false;
    tick(InitSteps::At800);
    connectStep("Reading the zero at 800 nm");
    QString e;
    if (readZero(&e)) tick(InitSteps::ZeroRead);
    else m_io->note("no zero at 800 nm: " + e);   // initialised all the same; auto zero repeats it
    return true;
}

// ======================================================================= driver: movements

bool Gbc920Driver::ready(QString* error) {
    if (!ask(error)) return false;
    if (m_st.needsInit()) {
        if (error) *error = "The instrument is not initialised. Initialise it first (about 3 minutes, all cells out).";
        return false;
    }
    if (!m_st.idle() && !waitSettled(-1, -1, -1, 150000, error)) return false;   // the rest of an earlier transfer
    if (m_st.door) {
        if (error) *error = kDoor;
        return false;
    }
    if (m_st.d2Mirror && !m_may.has("mirror")) {   // nothing sent here moves it back
        if (error)
            *error = "The source mirror is at the deuterium lamp. Switch the instrument off and on again, then initialise it.";
        return false;
    }
    if (m_cell && m_st.changer != m_cellSteps) {   // moved by hand, by another program, or switched off meanwhile
        const int was = m_cell;
        m_cell = 0;
        if (error) *error = QStringLiteral("The cell changer is not at cell %1 any more. Repeat the measurement.").arg(was);
        return false;
    }
    return true;
}

bool Gbc920Driver::setSource(double nm, double lowestNm, QString* error) {
    if (!m_may.uv()) return !(m_st.d2Mirror || m_st.d2Lamp) || restoreSource(error);   // (ready() has refused if it cannot go back)
    const bool mirror = nm <= kLampChangeNm, lamp = lowestNm <= kLampChangeNm;
    if (lamp && !m_st.d2Lamp) {
        if (cancelled() || m_st.door) {
            if (error) *error = cancelled() ? "stopped" : kDoor;
            return false;
        }
        connectStep("lighting the deuterium lamp");
        QString e;
        if (!sendGroup(Place::LampOn, {frame(0x09, "\x01")}, error)) return false;
        if (!waitUntil([this] { return m_st.d2Lamp && m_st.idle(); }, 60000, "deuterium lamp", &e)) {
            const bool stopped = cancelled();
            const std::atomic_bool* cancel = m_cancel;   // off only when it has finished lighting, and then waited for
            m_cancel = nullptr;
            QString later;
            if (stopped) waitUntil([this] { return m_st.d2Lamp && m_st.idle(); }, 60000, "deuterium lamp", &later);
            const bool lit = m_st.d2Lamp;
            if (sendGroup(Place::LampOff, {frame(0x09, QByteArray(1, 0))}, nullptr))
                waitUntil([this] { return !m_st.d2Lamp && m_st.idle(); }, 10000, "deuterium lamp off", &later);
            m_cancel = cancel;
            if (error) *error = stopped ? QStringLiteral("stopped") : lit ? e : QStringLiteral("The deuterium lamp did not light.");
            return false;
        }
    }
    if (mirror != m_st.d2Mirror) {
        if (m_st.door) {
            if (error) *error = kDoor;
            return false;
        }
        if (cancelled()) {   // Stop while the lamp was being lit
            if (error) *error = "stopped";
            return false;
        }
        if (!sendGroup(Place::Mirror, {frame(0x04, QByteArray(1, mirror ? 1 : 0))}, error)
            || !waitUntil([&] { return m_st.d2Mirror == mirror && m_st.idle(); }, 30000, "source mirror", error))
            return false;
    }
    if (!lamp && !mirror && m_st.d2Lamp)
        return sendGroup(Place::LampOff, {frame(0x09, QByteArray(1, 0))}, error)
               && waitUntil([this] { return !m_st.d2Lamp && m_st.idle(); }, 30000, "deuterium lamp off", error);
    return true;
}

bool Gbc920Driver::lampOff(QString* error) {
    int rest = 0;
    return !m_st.d2Lamp
           || (sendGroup(Place::LampOff, {frame(0x09, QByteArray(1, 0))}, error)
               && waitUntil([&] { return (rest = !m_st.d2Lamp && m_st.idle() ? rest + 1 : 0) >= 2; }, 30000,
                            "deuterium lamp off", error));
}

bool Gbc920Driver::restoreSource(QString* error) {
    int rest = 0;
    const bool open = m_st.door && m_st.d2Mirror;   // the mirror does not move then; the lamp goes off all the same
    if (open && error) *error = kDoor;
    const bool back = !open && (!m_st.d2Mirror || !m_may.has("mirror")
                      || (sendGroup(Place::Mirror, {frame(0x04, QByteArray(1, 0))}, error)
                          && waitUntil([&] { return (rest = !m_st.d2Mirror && m_st.idle() ? rest + 1 : 0) >= 2; }, 30000,
                                       "source mirror", error)));
    const bool off = lampOff(back ? error : nullptr);   // also if the mirror did not go back
    return back && off;
}

void Gbc920Driver::disconnect() {
    if (!m_io || m_io->lost() || !m_answers || !(m_st.d2Lamp || m_st.d2Mirror)) return;
    m_cancel = nullptr;   // the program may be closing: this is still done
    QString e;
    if (ask(&e) && !m_st.needsInit() && (m_st.idle() || waitSettled(-1, -1, -1, 30000, &e)) && restoreSource(&e)
        && !m_st.d2Mirror)
        return;
    m_io->note("left with the deuterium lamp " + QString(m_st.d2Lamp ? "on" : "off") + ", its mirror "
               + (m_st.d2Mirror ? "in use" : "back") + (e.isEmpty() ? QString() : ": " + e));
}

bool Gbc920Driver::askPort(QString* error) {
    const qint64 n = m_ports;
    if (!sendGroup(Place::Port, {frame(0x11, "\x41")}, error)) return false;
    QElapsedTimer t;
    t.start();
    while (m_ports == n && t.elapsed() < scaled(5000)) receive(std::max(2, std::min(50, pollMs())));
    if (m_ports != n) return true;
    if (error) *error = "The cell changer does not answer.";
    return false;
}

bool Gbc920Driver::waitChanger(QString* error) {
    const std::atomic_bool* cancel = m_cancel;   // a movement that was started is waited for
    m_cancel = nullptr;
    int rest = 0;
    const bool ok = waitUntil([&] { return (rest = m_st.idle() ? rest + 1 : 0) >= 2; }, 30000, "cell changer", error);
    m_cancel = cancel;
    if (!ok) sendGroup(Place::HaltChanger, {frame(0x14)}, nullptr);
    return ok;
}

bool Gbc920Driver::homeCells(QString* error) {
    m_cell = 0;
    if (!m_may.has("cells")) {
        if (error) *error = "the cell changer has not been tried on the instrument";
        return false;
    }
    if (!ready(error) || !askPort(error)) return false;
    if (!isChanger(m_port)) {
        if (error) *error = "No cell changer is fitted.";
        return false;
    }
    if (!ready(error)) return false;   // again: the door as it is now
    if (cancelled()) {
        if (error) *error = "stopped";
        return false;
    }
    if (!sendGroup(Place::ChangerHome, {frame(0x13, QByteArray("\x00\x41\x01\x00\x02", 5))}, error) || !waitChanger(error)
        || !askPort(error))
        return false;
    if (!changerHome(m_port) || m_st.changer != 0) {
        if (error) *error = "The cell changer did not reach its first position.";
        return false;
    }
    m_cell = 1;
    m_cellSteps = 0;
    return true;
}

bool Gbc920Driver::gotoCell(int cell, QString* error) {
    const int target = cellPosition(m_holder, cell);
    if (target < 0) {
        if (error) *error = QStringLiteral("cell 1 to %1").arg(kCells);
        return false;
    }
    if (!ask(error)) return false;
    if (m_cell && m_st.changer != m_cellSteps) m_cell = 0;   // not where it was left: from home again
    if (!m_cell && !homeCells(error)) return false;
    if (cell == m_cell) return true;
    if (!ready(error)) return false;
    if (cancelled()) {   // Stop on the way home: no second movement
        if (error) *error = "stopped";
        return false;
    }
    m_cell = 0;
    if (!sendGroup(Place::ChangerMove, {changerMove(target - m_cellSteps)}, error) || !waitChanger(error) || !askPort(error))
        return false;
    if (changerHome(m_port) != (target == 0) || m_st.changer != target) {
        if (error) *error = "The cell changer did not move as expected.";
        return false;
    }
    m_cellSteps = target;
    m_cell = cell;
    return true;
}

bool Gbc920Driver::setSlit(int tenths, QString* error) {
    if (m_st.slit == tenths) return true;
    connectStep(QStringLiteral("setting the slit to %1 nm").arg(tenths / 10.0));
    return sendGroup(Place::Slit, {frame(0x06, QByteArray(1, char(tenths)))}, error)
           && waitSettled(-1, tenths, -1, 60000, error);   // seen: 10 to 15 s
}

bool Gbc920Driver::moveTo(int pos, int filter, bool betweenParts, QString* error) {
    if (m_st.pos == pos && m_st.filter == filter) return true;
    if (m_st.door) {   // opened while the lamp or the mirror was waited for
        if (error) *error = kDoor;
        return false;
    }
    if (cancelled()) {   // after Stop no new movement; one that runs is waited for
        if (error) *error = "stopped";
        return false;
    }
    QVector<QByteArray> g;
    if (!betweenParts) g << frame(0x02);
    if (m_st.filter != filter) g << frame(0x03, QByteArray(1, char(filter)));
    g << frame(0x05, u16(pos));
    return sendGroup(betweenParts ? Place::MovePart : Place::Move, g, error)
           && waitSettled(pos, -1, filter, 60000, error);   // seen: up to 4 s
}

bool Gbc920Driver::gotoWavelength(double nm, QString* error) {
    m_readDue = false;
    if (!(nm >= m_may.minNm() && nm <= m_may.maxNm())) {
        if (error) *error = rangeText(m_may);
        return false;
    }
    if (!m_may.has("a5") && u16(position(nm)).contains(char(0xA5))) {
        if (error) *error = QStringLiteral("%1 nm needs a command not yet tried on the instrument; use 0.1 nm more or less").arg(nm);
        return false;
    }
    if (!ready(error) || !sendGroup(Place::Prepare, {frame(0x0A, "\x01")}, error) || !waitSettled(-1, -1, -1, 10000, error)
        || !setSource(nm, nm, error) || !moveTo(position(nm), filterFor(nm), false, error))
        return false;
    m_readDue = true;
    return true;
}

static double meanReference(const QVector<Data>& d, int from, int n);

// The wavelength check: the deuterium lamp lit and its mirror in (as the instrument test's step 9 did, 2026-12-23),
// then point by point: move, read the reference beam (a short reading), as gotoWavelength and readValue do. The
// tungsten lamp's mirror goes back and the deuterium lamp off at the end, also after a failure or Stop.
bool Gbc920Driver::lineScan(double fromNm, double toNm, double stepNm, Spectrum* out, const ProgressFn& progress,
                            const std::atomic_bool& stop, QString* error) {
    if (!m_may.uv()) {
        if (error) *error = QStringLiteral("the deuterium lamp can't be switched on this instrument");
        return false;
    }
    if (!(fromNm > toNm) || !(stepNm >= 0.02) || toNm < m_may.minNm() || fromNm > m_may.maxNm()) {
        if (error) *error = QStringLiteral("line scan: from > to, step 0.02 nm or more, within the range");
        return false;
    }
    const int slit = m_st.slit;
    if (!ready(error) || !sendGroup(Place::Prepare, {frame(0x0A, "\x01")}, error) || !waitSettled(-1, -1, -1, 10000, error)
        || !setSlit(2, error))   // 0.2 nm: the lines are about 0.3 nm wide
        return false;
    // setSource decides by wavelength: one at the lamp change lights the lamp and puts its mirror in
    bool ok = setSource(kLampChangeNm, kLampChangeNm, error);
    Spectrum s;
    s.ordinate = kRaw;
    s.instrument = kind();
    s.meta["slit_nm"] = 0.2;
    s.meta["source"] = "deuterium";
    const int total = int(std::floor((fromNm - toNm) / stepNm + 1e-6)) + 1;
    for (int i = 0; ok && i < total; ++i) {
        if (stop || cancelled()) {
            if (error) *error = QStringLiteral("stopped");
            ok = false;
            break;
        }
        const double nm = fromNm - i * stepNm;
        int pos = position(nm);
        if (!m_may.has("a5") && u16(pos).contains(char(0xA5))) ++pos;
        ok = moveTo(pos, filterFor(nm), false, error) && collect(Place::Read, frame(0x08, u16(16)), 16, "reading", error);
        if (!ok) break;
        s.x << wavelength(pos);
        s.y << meanReference(m_data, 0, m_data.size());
        if (progress) progress(i + 1, total, s);
    }
    // Afterwards, also after Stop and failures, and not interruptible: a movement under way (the mirror going in when
    // Stop came, still reported out) is waited for and the status read afresh, then the mirror goes back and the lamp
    // off, and both are checked.
    const std::atomic_bool* cancel = m_cancel;
    m_cancel = nullptr;
    QString back;
    bool restored = waitSettled(-1, -1, -1, 30000, &back);
    for (int attempt = 0; restored && attempt < 2 && (m_st.d2Mirror || m_st.d2Lamp); ++attempt)
        restored = restoreSource(&back) && waitSettled(-1, -1, -1, 30000, &back);
    if (restored && (m_st.d2Mirror || m_st.d2Lamp)) {
        restored = false;
        back = m_st.d2Mirror ? QStringLiteral("the mirror is still in") : QStringLiteral("the lamp is still on");
    }
    QString slitError;
    if (restored && slit > 0 && slit != m_st.slit && !setSlit(slit, &slitError) && ok) {
        if (error) *error = slitError;
        ok = false;
    }
    m_cancel = cancel;
    if (!restored) {
        const QString cleanup = QStringLiteral("the deuterium lamp's mirror and lamp were not put back (%1): check the "
                                               "instrument before measuring").arg(back.isEmpty() ? QStringLiteral("no answer") : back);
        m_io->note("line scan: " + cleanup);
        if (error) *error = ok || error->isEmpty() ? cleanup : *error + "; " + cleanup;
        return false;
    }
    if (!ok) return false;
    s.time = QDateTime::currentDateTime();
    *out = s;
    return true;
}

// ======================================================================= driver: readings

bool Gbc920Driver::collect(Place place, const QByteArray& command, int n, const QString& what, QString* error,
                           const std::function<void()>& onData, const std::atomic_bool* stop) {
    if (m_st.door) {
        if (error) *error = kDoor;
        return false;
    }
    m_data.clear();
    m_doorSeen = false;
    const qint64 skipped = m_parser.skipped();
    if (!sendGroup(place, {command}, error)) return false;
    bool door = false, unanswered = false, lost = false, ended = false;
    QString e;
    int idle = 0;
    qint64 answers = m_answers;
    QElapsedTimer data, question;
    data.start();
    question.start();
    bool waiting = false;
    const int firstLimit = scaled(20000), gapLimit = scaled(6000);   // seen: 4.3 s before the first, gaps up to 2.1 s
    while (m_data.size() < n) {
        const int have = m_data.size();
        if (stop && *stop && !ended && m_may.has("stop")) {
            if (!sendGroup(Place::Stop, {frame(0x02)}, &e)) {
                lost = true;
                break;
            }
            ended = true;
            idle = 0;
        }
        receive(std::max(1, std::min(50, pollMs() / 4)));
        if (m_data.size() != have) {
            data.restart();
            if (!ended) idle = 0;
            if (onData && !door) onData();
        }
        if (m_answers != answers) {
            answers = m_answers;
            waiting = false;
            if (m_doorSeen && !door) {
                door = true;   // the instrument goes on; it is read to the end of this part
                connectStep(kDoor + QStringLiteral(" · reading out the rest"));
            }
            idle = m_st.idle() ? idle + 1 : 0;
            if (idle >= (ended ? 2 : 3)) break;   // it says it is done, and no more data came: some are missing
        }
        if (data.elapsed() > (m_data.isEmpty() ? firstLimit : gapLimit)) break;
        if (waiting && question.elapsed() > gapLimit) {
            unanswered = true;
            break;
        }
        if (!waiting && question.elapsed() >= pollMs()) {
            if (!sendGroup(Place::Status, {frame(0x01)}, &e)) {
                lost = true;
                break;
            }
            waiting = true;
            question.restart();
        }
    }
    if (lost) {
        if (error) *error = e;
        return false;
    }
    // The end of the transfer; this also asks for the compartment once more, and shows surplus data.
    if (unanswered || !waitSettled(-1, -1, -1, 20000, &e)) {
        if (error) *error = unanswered ? "The instrument stopped answering; the data were discarded." : e;
        return false;
    }
    if (m_doorSeen) {
        if (error) *error = kDoor + QStringLiteral(": it was open during the %1. The data were discarded.").arg(what);
        return false;
    }
    if (m_parser.skipped() != skipped) {
        if (error) *error = QStringLiteral("The transfer was disturbed. The data were discarded; repeat the %1.").arg(what);
        return false;
    }
    if (m_data.size() != n && !(ended && m_data.size() < n)) {
        if (error)
            *error = QStringLiteral("%1 of %2 data arrived. They were discarded; repeat the %3.")
                         .arg(m_data.size()).arg(n).arg(what);
        return false;
    }
    if (onData) onData();
    return true;
}

// sum(sample - dark) / sum(reference - dark); false without light in the reference beam
static bool ratio(const QVector<Data>& d, int from, int n, double* t) {
    double s = 0, r = 0;
    for (int i = from; i < from + n; ++i) {
        s += d[i].sample - kDark;
        r += d[i].reference - kDark;
    }
    if (r < 10.0 * n) return false;   // the noise in the dark is about 1 count
    *t = s / r;
    return true;
}

static QString noLightAt(double nm) {   // the lamp and the detector give little there: 100 counts at 900 nm, slit 0.2 nm
    return QStringLiteral("Not enough light at %1 nm with this slit. Use a wider slit or a lower wavelength. The data were discarded.")
        .arg(nm, 0, 'f', 0);
}
static double meanReference(const QVector<Data>& d, int from, int n) {
    double r = 0;
    for (int i = from; i < from + n; ++i) r += d[i].reference - kDark;
    return n ? r / n : 0;
}

static const QString kNoLight = QStringLiteral(
    "No light in the reference beam. Check the sample compartment, the reference cell and the lamp. The data were discarded.");

bool Gbc920Driver::measure(int frames, double* t, QString* error) {
    if (!collect(Place::Read, frame(0x08, u16(frames)), frames, "reading", error)) return false;
    if (ratio(m_data, 0, frames, t)) return true;
    if (error) *error = wavelength(m_st.pos) > kZeroNm ? noLightAt(wavelength(m_st.pos)) : kNoLight;
    return false;
}

bool Gbc920Driver::readZero(QString* error) {
    if (m_st.door) {
        if (error) *error = kDoor;
        return false;
    }
    double t;
    if (!measure(kZeroFrames, &t, error)) return false;
    if (!(t > 0)) {
        if (error) *error = "No light in the sample beam at 800 nm. Take the sample out and repeat the zero.";
        return false;
    }
    m_a0 = -std::log10(t);
    m_io->note(QStringLiteral("zero at 800 nm: %1 A").arg(m_a0, 0, 'f', 6));
    return true;
}

bool Gbc920Driver::autoZero(QString* error) {
    const bool due = m_readDue;
    if (!ready(error)) return false;
    const int pos = m_st.pos, filter = m_st.filter, slit = m_st.slit;
    if (slit < 1 || slit > 20) {
        if (error) *error = "the slit is outside 0.1 to 2.0 nm";
        return false;
    }
    if (!setSource(kZeroNm, m_st.d2Lamp ? 0 : kZeroNm, error)) return false;   // (the lamp stays as it is)
    if (!sendGroup(Place::Zero, {frame(0x06, QByteArray(1, char(slit))), frame(0x03, QByteArray(1, 6)),
                                 frame(0x05, u16(position(kZeroNm)))}, error)
        || !waitSettled(position(kZeroNm), slit, 6, 60000, error) || !readZero(error))
        return false;
    // back, so that a reading at a chosen wavelength goes on there
    if (pos >= position(m_may.minNm()) && pos <= position(m_may.maxNm()) && pos != m_st.pos) {
        const double nm = wavelength(pos);
        const bool fits = filter == filterFor(nm) || (nm == 550 && filter == 5);
        if (!setSource(nm, nm, error) || !moveTo(pos, fits ? filter : filterFor(nm), true, error)) return false;
    }
    m_readDue = due;
    return true;
}

double Gbc920Driver::baselineAt(double nm) const {
    const QVector<double>&x = m_baseline.x, &y = m_baseline.y;   // downward
    if (x.size() < 2 || nm > x.first() + 0.011 || nm < x.last() - 0.011) return NAN;
    int lo = 0, hi = x.size() - 1;
    while (hi - lo > 1) {
        const int m = (lo + hi) / 2;
        (x[m] >= nm ? lo : hi) = m;
    }
    const double t = std::min(1.0, std::max(0.0, (nm - x[lo]) / (x[hi] - x[lo])));
    return y[lo] + t * (y[hi] - y[lo]);
}

bool Gbc920Driver::baselineHasSlit(double nm) const {
    const QJsonValue v = m_baseline.meta["slit_nm"];
    return !v.isDouble() || std::abs(v.toDouble() - nm) < 0.05;
}

bool Gbc920Driver::readValue(InstrumentStatus* st, QString* error) {
    m_readDue = false;
    if (!ready(error)) return false;
    // After a new connection the lamp of the UV is off: as a goto would light it.
    const double at = wavelength(m_st.pos);
    if (m_may.uv() && m_st.pos >= position(m_may.minNm()) && m_st.pos <= position(m_may.maxNm())) {
        const bool deuterium = at <= kLampChangeNm;
        if ((deuterium != m_st.d2Mirror || (deuterium && !m_st.d2Lamp)) && !setSource(at, m_st.d2Lamp ? 0 : at, error)) return false;
    }
    if (!sendGroup(Place::Prepare, {frame(0x0A, "\x01")}, error) || !waitSettled(-1, -1, -1, 10000, error)) return false;
    double t;
    if (!measure(m_readFrames, &t, error)) return false;
    fill(st);
    const double nm = wavelength(m_st.pos), base = baselineHasSlit(m_st.slit / 10.0) ? baselineAt(nm) : NAN;
    const double zero = std::isfinite(base) ? base : std::isfinite(m_a0) ? m_a0 : 0;
    st->extra["zero"] = std::isfinite(base) ? "baseline" : std::isfinite(m_a0) ? "800 nm" : "none";
    st->readingOrdinate = kAbs;
    if (meanReference(m_data, 0, m_data.size()) < kWeakLight) {
        st->extra["weak_light"] = true;
        st->activity = "little light: the reading is uncertain; use a wider slit";
    }
    if (t > 0) st->reading = -std::log10(t) - zero;
    else st->activity = "no light through the sample";
    return true;
}

bool Gbc920Driver::status(InstrumentStatus* st, QString* error) {
    if (m_readDue) return readValue(st, error);
    if (!ask(error)) return false;
    fill(st);
    return true;
}

// ======================================================================= driver: scans

bool Gbc920Driver::rawScan(const ScanParams& p, bool isBaseline, Spectrum* out, const ProgressFn& progress,
                           const std::atomic_bool& stop, QString* error) {
    m_readDue = false;
    if (!validate(p, error)) return false;
    const Speed* speed = findSpeed(p.speed);
    const Interval iv = *findInterval(speed->code, p.stepNm);
    const QVector<Part> parts = planScan(p.startNm, p.endNm, iv, m_may.maxFrames(), m_may.minNm());
    const int total = scanPoints(p.startNm, p.endNm, iv);
    if (!ready(error)) return false;
    if (std::isfinite(p.slitNm) && !setSlit(int(std::lround(p.slitNm * 10)), error)) return false;
    const auto stoppedEarly = [&] {
        if (error) *error = "stopped before the scan started";
        return false;
    };
    if (stop) return stoppedEarly();
    if (!sendGroup(Place::Prepare, {frame(0x0A, "\x01")}, error) || !waitSettled(-1, -1, -1, 10000, error)) return false;

    // one zero for the whole spectrum: the baseline if it covers the range, else A0
    const bool withBase = !isBaseline && baselineHasSlit(m_st.slit / 10.0) && std::isfinite(baselineAt(p.startNm))
                          && std::isfinite(baselineAt(p.startNm - (total - 1) * iv.nm));
    const double a0 = std::isfinite(m_a0) ? m_a0 : 0;
    const bool percent = !isBaseline && p.ordinate == kPercentT;
    Spectrum s;
    s.instrument = kind();
    s.ordinate = percent ? kPercentT : kAbs;
    s.time = QDateTime::currentDateTime();
    s.x.reserve(total);
    s.y.reserve(total);
    bool dark = false;
    double darkNm = 0, weakLow = NAN, weakHigh = NAN;   // the range with little light in the reference beam
    const auto add = [&](int point, int from) {
        double t = NAN;
        const double nm = p.startNm - point * iv.nm;
        if (!ratio(m_data, from, iv.frames, &t)) {
            if (!dark) darkNm = nm;
            dark = true;
        }
        if (meanReference(m_data, from, iv.frames) < kWeakLight) {
            if (!std::isfinite(weakHigh)) weakHigh = nm;
            weakLow = nm;
        }
        const double zero = isBaseline ? 0 : withBase ? baselineAt(nm) : a0;
        s.x.append(nm);
        s.y.append(percent ? 100 * t * std::pow(10.0, zero) : t > 0 ? -std::log10(t) - zero : NAN);
    };
    QElapsedTimer shown;
    shown.start();
    for (int i = 0; i < parts.size(); ++i) {
        const Part& q = parts[i];
        if (stop) break;
        connectStep(QStringLiteral("going to %1 nm").arg(wavelength(q.pos), 0, 'f', 1));
        if (!setSource(wavelength(q.pos), p.endNm, error) || !moveTo(q.pos, q.filter, i > 0, error)) {
            if (stop && !s.isEmpty()) break;   // stopped between two parts: what was measured is kept
            return false;
        }
        if (m_st.door) {
            if (error) *error = kDoor + (i ? ": it was open during the scan. The data were discarded." : "");
            return false;
        }
        if (stop) break;
        connectStep(parts.size() > 1 ? QStringLiteral("scanning, part %1 of %2").arg(i + 1).arg(parts.size())
                                     : QStringLiteral("scanning"));
        bool said = false;
        const auto onData = [&] {
            while (s.size() < q.first + q.points && (s.size() - q.first + 1) * iv.frames <= m_data.size())
                add(s.size(), (s.size() - q.first) * iv.frames);
            if (stop && !said) {
                said = true;
                const double left = (q.frames - m_data.size()) / kFramesPerSecond * simScale(m_io);
                connectStep(m_may.has("stop") ? QStringLiteral("stopping") : QStringLiteral("stopping: the instrument finishes the running part, at most %1 s")
                                .arg(int(std::ceil(left)) + 2));
            }
            if (progress && !s.isEmpty() && (shown.elapsed() > 200 || s.size() == q.first + q.points)) {
                shown.restart();
                progress(s.size(), total, s);
            }
        };
        const QByteArray cmd = frame(0x07, u16(q.low) + u16(q.high) + u16(speed->code) + u16(q.frames));
        if (!collect(Place::Scan, cmd, q.frames, "scan", error, onData, &stop)) return false;
        if (dark) {
            if (error) *error = darkNm > kZeroNm ? noLightAt(darkNm) : kNoLight;
            return false;
        }
    }
    if (s.isEmpty()) return stoppedEarly();
    const bool stopped = s.size() < total;
    s.meta["start_nm"] = p.startNm;
    s.meta["end_nm"] = p.endNm;
    s.meta["step_nm"] = iv.nominal;
    s.meta["speed"] = speed->name;
    s.meta["speed_nm_min"] = speed->nmPerMin;
    s.meta["slit_nm"] = m_st.slit / 10.0;
    s.meta["readings_per_point"] = iv.frames;
    if (!isBaseline) {
        s.meta["zero"] = withBase ? "baseline" : std::isfinite(m_a0) ? "800 nm" : "none";
        if (!withBase && std::isfinite(m_a0)) s.meta["a0"] = m_a0;
        if (withBase) s.meta["baseline_time"] = m_baseline.time.toString(Qt::ISODate);
        else if (!m_baseline.isEmpty()) s.meta["note"] = "the baseline has another range or slit and was not used";
        else if (!std::isfinite(m_a0)) s.meta["note"] = "neither a baseline nor a zero was taken: the absorbance has an offset";
    }
    if (m_cell) s.meta["cell"] = m_cell;
    if (std::isfinite(weakHigh))
        s.meta["warning"] = QStringLiteral("little light between %1 and %2 nm: the absorbance is uncertain there; use a wider slit")
                                .arg(weakLow, 0, 'f', 0).arg(weakHigh, 0, 'f', 0);
    if (stopped) s.meta["stopped"] = true;
    *out = s;
    if (!stopped) connectStep(QStringLiteral("returning to %1 nm").arg(p.startNm, 0, 'g', 6));
    QString e2;
    if (stopped) {}   // it stays where it is
    else if (!setSource(wavelength(parts[0].pos), p.endNm, &e2) || !moveTo(parts[0].pos, parts[0].filter, true, &e2)) m_io->note("going back to the start failed: " + e2);
    if (stopped) {
        if (error) *error = QStringLiteral("stopped after %1 of %2 points").arg(s.size()).arg(total);
        return false;
    }
    return true;
}

bool Gbc920Driver::scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
                        QString* error) {
    return rawScan(p, false, out, progress, stop, error);
}

bool Gbc920Driver::baseline(const ScanParams& p, const ProgressFn& progress, const std::atomic_bool& stop, QString* error) {
    Spectrum s;
    if (!rawScan(p, true, &s, progress, stop, error)) return false;
    for (double v : s.y)
        if (!std::isfinite(v)) {
            if (error) *error = "No light in the sample beam in part of the range; the baseline was not kept.";
            return false;
        }
    m_baseline = s;
    return true;
}

}  // namespace uvvis
