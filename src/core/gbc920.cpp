#include "core/gbc920.h"

#include <QElapsedTimer>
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
    case 'P': return f[2] == char(0x41) && f[3] == char(0xEA);
    case 'I': return f[2] == char(0x03) && f[3] == char(0x01);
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
    while (i < n) {
        if (m_buf[i] != char(0xA5) || (i + 2 < n && (m_buf[i + 2] < 1 || m_buf[i + 2] > 16))) {
            ++i;
            ++m_skipped;
            continue;
        }
        if (i + 2 >= n || i + 3 + m_buf[i + 2] > n) break;
        const int size = 3 + m_buf[i + 2];
        out.append(m_buf.mid(i, size));
        i += size;
    }
    m_buf.remove(0, i);
    return out;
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
    st->initFlag = f[12] != 0;
    st->gain = le16(f, 14);
    st->pos = le16(f, 16);
    st->slit = quint8(f[18]);
    st->filter = quint8(f[19]);
    return true;
}

bool parseData(const QByteArray& f, Data* d) {
    if (f.size() != 6 || f[0] != char(5) || f[1] != 'C') return false;
    d->sample = le16(f, 2);
    d->reference = le16(f, 4);
    return true;
}

// ---- what a scan is made of

// Seen: 4 at 400-550 nm, 5 at 550-700 nm, 6 at 765 and 800 nm. Between 700 and 765 nm nothing was recorded: 5 is
// used there (inferred).
int filterAt(double nm) { return nm >= 765 ? 6 : nm >= 550 ? 5 : 4; }
int filterBelow(double nm) { return nm > 765 ? 6 : nm > 550 ? 5 : 4; }

const QVector<Speed>& speeds() {
    static const QVector<Speed> v = {{0x30, 48.0, "48 nm/min"}, {0x10, 15.6, "15.6 nm/min"}};
    return v;
}

const Speed* findSpeed(const QString& name) {
    if (name.isEmpty()) return &speeds()[0];
    for (const Speed& s : speeds())
        if (name == QLatin1String(s.name)) return &s;
    return nullptr;
}

const QVector<Interval>& intervals() {   // exact values as in the saved files
    static const QVector<Interval> v = {{0x30, 6, 0.06, 0.05999999865889549},
                                        {0x30, 8, 0.08, 0.07999999821186066},
                                        {0x10, 16, 0.052, 0.05200609937310219}};
    return v;
}

const Interval* findInterval(int code, double step) {
    for (const Interval& i : intervals())
        if (i.speed == code && (!std::isfinite(step) || std::abs(step - i.nominal) < 5e-4)) return &i;
    return nullptr;
}

int scanPoints(double startNm, double endNm, const Interval& iv) {
    return int(std::ceil((startNm - endNm) / iv.nm)) + 1;
}

QVector<Part> planScan(double startNm, double endNm, const Interval& iv) {
    // The roundings reproduce all recorded scans, the 700-400 nm one (10 parts) included.
    const int total = scanPoints(startNm, endNm, iv);
    const double units = 50 * iv.nm;   // per point
    const auto exact = [&](int point) { return 50 * startNm + 200 - point * units; };
    QVector<Part> parts;
    for (int first = 0; first < total;) {
        Part p;
        const double nm = startNm - first * iv.nm;
        p.first = first;
        p.filter = filterBelow(nm);
        int last = std::min(total - 1, first + kMaxFrames / iv.frames - 1);
        const double change = p.filter == 6 ? 765 : p.filter == 5 ? 550 : 0;
        if (change > 0) last = std::min(last, int(std::ceil((startNm - change) / iv.nm)));
        const int rest = total - 1 - last;   // no part of only a few points (half a nm or less) at the end
        if (rest > 0 && rest < 8) last = last + rest - first < kMaxFrames / iv.frames ? total - 1 : last - 8;
        p.points = last - first + 1;
        p.frames = p.points * iv.frames;
        p.pos = parts.isEmpty() ? position(startNm) : int(std::floor(exact(first) + 0.53));
        p.high = parts.isEmpty() ? p.pos + int(units) : parts.last().low;
        p.low = int(std::floor(exact(last) - 1 + 0.63));
        if (last == total - 1) p.low = std::max(p.low, position(endNm) - 1);
        parts.append(p);
        first = last + 1;
    }
    return parts;
}

// ---- the allow-list

bool checkGroup(Place place, const QVector<QByteArray>& g, QString* why) {
    const auto no = [why](const QString& t) {
        if (why) *why = t;
        return false;
    };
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
    const int minPos = position(400), maxPos = position(800);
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
        if (pos < minPos || pos > maxPos) return no("wavelength outside 400 to 800 nm");
        if (r.size() == 2) {
            const QByteArray f = body(r.first(), 0x03, 1);
            const double nm = wavelength(pos);
            if (f.isEmpty() || (f[0] != filterAt(nm) && f[0] != filterBelow(nm)))
                return no("not the filter for this wavelength");
        }
        return true;
    }
    case Place::Slit:
        return (g.size() == 1 && slitOk(g[0])) || no("slit outside 0.1 to 2.0 nm");
    case Place::Read: {
        const QByteArray d = g.size() == 1 ? body(g[0], 0x08, 2) : QByteArray();
        const int n = d.isEmpty() ? 0 : le16(d, 0);
        return n == 16 || n == 80 || n == 160 || no("not a recorded reading time");
    }
    case Place::Scan: {
        const QByteArray d = g.size() == 1 ? body(g[0], 0x07, 8) : QByteArray();
        if (d.isEmpty()) return no("not a scan command");
        const int low = le16(d, 0), high = le16(d, 2), speed = le16(d, 4), n = le16(d, 6);
        if (low < minPos - 1 || high > maxPos + 3 || low >= high) return no("scan range outside 400 to 800 nm");
        if (n < 1 || n > kMaxFrames) return no("too many data for one scan part");
        for (const Interval& iv : intervals())
            if (iv.speed == speed && n % iv.frames == 0 && std::abs(n / iv.frames * 50 * iv.nm - (high - low)) <= 8)
                return true;
        return no("speed, range and number of data do not belong together");
    }
    }
    return no("not on the list of allowed commands");
}

}  // namespace gbc920

using namespace gbc920;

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
    c.minNm = 400;
    c.maxNm = 800;
    c.step = c.slit = true;
    for (const Interval& i : intervals()) c.steps.append(i.nominal);
    std::sort(c.steps.begin(), c.steps.end());
    for (int i = 1; i <= 20; ++i) c.slits.append(i / 10.0);
    for (const Speed& s : speeds()) c.speeds.append(QLatin1String(s.name));
    c.ordinates = QStringList{kAbs, kPercentT};
    c.defaultStep = 0.06;
    c.defaultSlit = 0.2;
    c.defaultSpeed = QLatin1String(speeds()[0].name);
    c.autoZero = c.baseline = c.gotoWavelength = c.stopScan = true;
    c.autoZeroKind = "800nm";
    c.baselineKind = "absorbance";
    c.scanOrdinate = kAbs;
    c.notes = QStringList{
        "Data interval 0.06 or 0.08 nm at 48 nm/min, 0.052 nm at 15.6 nm/min.",
        "Without a baseline the absorbance at 800 nm is set to zero, if it was read (initialisation or auto zero).",
        "Stop ends a scan after the running part (at most 2 min).",
        "The filter between 700 and 765 nm is inferred.",
    };
    c.settings = QJsonArray{
        QJsonObject{{"key", "reading_s"}, {"label", "Reading time at one wavelength (s)"}, {"type", "choice"},
                    {"choices", QJsonArray{"0.2", "1", "2"}}, {"default", "2"}, {"advanced", false},
                    {"note", "Longer readings are less noisy."}}};
    return c;
}

QStringList Gbc920Driver::connectPlan() const {
    return {"the status question (A5 20 01 01); nothing else if the instrument is initialised",
            "only when it is not initialised and the operator chooses Initialise: the recorded start-up commands and "
            "initialisation (about 3 min; the instrument checks its lamps itself), then 800 nm, slit 0.2 nm and a "
            "1 s reading as zero"};
}

static QString hex(const QByteArray& b) { return QString::fromLatin1(b.toHex(' ')).toUpper(); }

QStringList Gbc920Driver::scanPlan(const ScanParams& p) const {
    QString e;
    if (!validate(p, &e)) return {e};
    const Speed* sp = findSpeed(p.speed);
    const QVector<Part> parts = planScan(p.startNm, p.endNm, *findInterval(sp->code, p.stepNm));
    QStringList l;
    if (std::isfinite(p.slitNm))
        l << hex(frame(0x06, QByteArray(1, char(std::lround(p.slitNm * 10))))) + QStringLiteral("  slit, if it changes");
    l << hex(frame(0x0A, "\x01")) + QStringLiteral("  prepare");
    for (const Part& q : parts) {
        l << hex(frame(0x03, QByteArray(1, char(q.filter)))) + " " + hex(frame(0x05, u16(q.pos)))
                 + QStringLiteral("  filter %1, go to %2 nm").arg(q.filter).arg(wavelength(q.pos), 0, 'f', 2);
        l << hex(frame(0x07, u16(q.low) + u16(q.high) + u16(sp->code) + u16(q.frames)))
                 + QStringLiteral("  scan %1 points").arg(q.points);
    }
    l << hex(frame(0x05, u16(position(p.startNm)))) + QStringLiteral("  back to %1 nm").arg(p.startNm);
    return l;
}

bool Gbc920Driver::checkCommand(const QByteArray& command, QString* why) const {
    RequestParser rp;
    const QVector<QByteArray> g = rp.feed(command);
    int size = 0;
    for (const QByteArray& f : g) size += f.size();
    if (g.isEmpty() || size != command.size()) {
        if (why) *why = "not a complete command";
        return false;
    }
    for (int i = 0; i <= int(Place::Scan); ++i)
        if (checkGroup(Place(i), g, nullptr)) return true;
    if (why) *why = "not on the list of allowed commands";
    return false;
}

bool Gbc920Driver::validate(const ScanParams& p, QString* error) const {
    const auto no = [error](const QString& t) {
        if (error) *error = t;
        return false;
    };
    if (!(p.startNm > p.endNm)) return no("the scan runs from the higher to the lower wavelength");
    if (!(p.startNm <= 800 && p.endNm >= 400)) return no("the range is 400 to 800 nm");
    if (p.startNm - p.endNm < 1) return no("the shortest scan is 1 nm");
    const Speed* s = findSpeed(p.speed);
    if (!s) return no("scan speed 48 nm/min or 15.6 nm/min");
    if (!findInterval(s->code, p.stepNm))
        return no(s->code == 0x10 ? "at 15.6 nm/min the data interval is 0.052 nm"
                                  : "at 48 nm/min the data interval is 0.06 or 0.08 nm");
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
    double hi = std::min(800.0, std::max(p->startNm, p->endNm)), lo = std::max(400.0, std::min(p->startNm, p->endNm));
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
            if (!iv && std::abs(i.nominal - p->stepNm) < 1e-6) iv = &i;
    const Speed* s = findSpeed(p->speed);
    if (!s) s = &speeds()[0];
    if (iv) {
        for (const Speed& x : speeds())
            if (x.code == iv->speed) s = &x;
    } else {
        iv = findInterval(s->code, p->stepNm);
        if (!iv) iv = findInterval(s->code, NAN);
    }
    p->speed = QLatin1String(s->name);
    p->stepNm = iv->nominal;
    if (!std::isfinite(p->slitNm)) p->slitNm = 0.2;
    p->slitNm = std::round(std::min(2.0, std::max(0.1, p->slitNm)) * 10) / 10;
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
    const QVector<Part> parts = planScan(p.startNm, p.endNm, *findInterval(findSpeed(p.speed)->code, p.stepNm));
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
    if (now) *now = QJsonObject{{"reading_s", QString::number(m_readFrames / kFramesPerSecond)}};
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
    bool ok = checkGroup(place, g, &why);
    if (ok && (place == Place::DoorClosed || place == Place::StartUp || place == Place::Initialise)
        && !(m_allowInit && m_st.needsInit())) {
        ok = false;
        why = "only for an initialisation the operator asked for";
    }
    QByteArray b;
    for (const QByteArray& f : g) b += f;
    if (!ok) {
        m_io->note("refused, not sent: " + hex(b) + " (" + why + ")");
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
        if (parseStatus(f, &m_st)) ++m_answers;
        else if (parseData(f, &d)) m_data.append(d);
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
    int still = 0;   // idle, but not where it should be
    const auto there = [&] {
        return (pos < 0 || m_st.pos == pos) && (slit < 0 || m_st.slit == slit) && (filter < 0 || m_st.filter == filter);
    };
    const auto done = [&] {
        if (!m_st.idle()) {
            still = 0;
            return false;
        }
        return there() || ++still > 5;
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
    else if (m_st.needsInit()) st->phase = m_st.initFlag ? "Initialising" : "Not initialised";
    else if (m_st.sending || m_st.grating >= 2) st->phase = "Scanning";
    else if (m_st.grating) st->phase = "Going to a wavelength";
    else if (m_st.slitMoving) st->phase = "Setting the slit";
    else if (m_st.filterMoving) st->phase = "Changing the filter";
    else if (!m_st.idle()) st->phase = "Busy";
    else st->phase = "Ready";
    st->extra = QJsonObject{{"door_open", m_st.door}, {"initialised", !m_st.needsInit()}, {"filter", m_st.filter},
                            {"gain", m_st.gain}, {"grating", m_st.grating}};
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
    if (!before) {
        if (!m_allowInit) {
            if (error)
                *error = QLatin1String(kNotInitialised)
                         + (m_st.initFlag ? "the spectrophotometer is initialising (about 3 min)"
                                          : "the spectrophotometer has not been initialised since it was switched on "
                                            "(about 3 min; sample compartment closed, no sample in it)");
            return false;
        }
        if (!initialise(error)) return false;
    }
    if (id) {
        *id = QJsonObject{{"model", "GBC UV/VIS 920"}, {"initialised_before", before}, {"door_open", m_st.door},
                          {"slit_nm", m_st.slit / 10.0}, {"filter", m_st.filter}};
        if (std::isfinite(m_a0)) (*id)["a0"] = m_a0;
    }
    return true;
}

bool Gbc920Driver::initialise(QString* error) {
    const double scale = simScale(m_io);
    if (m_initProgress) m_initProgress(0, kInitSeconds, QString());
    if (!m_st.initFlag) {
        // The recorded instrument waited here for as long as the compartment was open.
        connectStep(m_st.door ? kDoor : QStringLiteral("Starting the initialisation"));
        if (!waitUntil([this] { return !m_st.door && !m_st.queued && m_st.grating != 5; }, 600000,
                       "waiting for the sample compartment to be closed", error,
                       [this] { connectStep(m_st.door ? kDoor : QStringLiteral("Starting the initialisation")); }))
            return false;
        if (!sendGroup(Place::DoorClosed, {frame(0x11, "\x41")}, error)) return false;
        const auto quiet = [this] { return m_st.queued == 0; };
        if (!waitUntil(quiet, 10000, "start-up", error)) return false;
        const QByteArray f13 = frame(0x13, QByteArray("\x00\x41\x01\x00\x02", 5));
        if (!sendGroup(Place::StartUp, {frame(0x14), frame(0x17), f13, frame(0x14), frame(0x17), f13, frame(0x11, "\x41")}, error))
            return false;
        if (!waitUntil(quiet, 10000, "start-up", error)) return false;
        if (m_st.door) {
            if (error) *error = kDoor;
            return false;
        }
        if (!sendGroup(Place::Initialise, {frame(0x0C), frame(0x0C), frame(0x11, "\x41")}, error)) return false;
        if (!waitUntil([this] { return m_st.initFlag; }, 10000, "the initialisation did not start", error)) return false;
    }
    // Finished: nothing queued, the grating ready, byte 9 back to 0. (Byte 12 goes back only with the next command.)
    QElapsedTimer t;
    t.start();
    int shown = 0;
    const auto progress = [&] {
        const int s = int(t.elapsed() / 1000.0 / scale);
        connectStep(m_st.door ? kDoor : QStringLiteral("Initialising · %1 s of about 180 s").arg(s));
        if (s == shown) return;
        shown = s;
        if (m_initProgress) m_initProgress(std::min(s, kInitSeconds), kInitSeconds, QString());
    };
    const std::atomic_bool* cancel = m_cancel;   // it cannot be interrupted; Stop only ends the waiting
    if (!waitUntil([this] { return !m_st.queued && !m_st.needsInit(); }, 300000, "initialisation", error, progress)) {
        if (cancel && *cancel && error) *error = "stopped; the instrument goes on with its initialisation (about 3 min)";
        return false;
    }
    connectStep("Going to 800 nm");
    const int slit = 2;
    if (!sendGroup(Place::AfterInit, {frame(0x05, u16(position(kZeroNm))), frame(0x06, QByteArray(1, char(slit))),
                                      frame(0x09, QByteArray(1, 0)), frame(0x03, QByteArray(1, 6))}, error))
        return false;
    if (!waitSettled(position(kZeroNm), slit, 6, 90000, error)) return false;
    connectStep("Reading the zero at 800 nm");
    QString e;
    if (!readZero(&e)) m_io->note("no zero at 800 nm: " + e);   // initialised all the same; auto zero repeats it
    return true;
}

// ======================================================================= driver: movements

bool Gbc920Driver::ready(QString* error) {
    if (!ask(error)) return false;
    if (m_st.needsInit()) {
        if (error) *error = "The instrument is not initialised. Connect again and initialise it.";
        return false;
    }
    if (!m_st.idle() && !waitSettled(-1, -1, -1, 150000, error)) return false;   // the rest of an earlier transfer
    if (!m_st.door) return true;
    if (error) *error = kDoor;
    return false;
}

bool Gbc920Driver::setSlit(int tenths, QString* error) {
    if (m_st.slit == tenths) return true;
    connectStep(QStringLiteral("setting the slit to %1 nm").arg(tenths / 10.0));
    return sendGroup(Place::Slit, {frame(0x06, QByteArray(1, char(tenths)))}, error)
           && waitSettled(-1, tenths, -1, 60000, error);   // seen: 10 to 15 s
}

bool Gbc920Driver::moveTo(int pos, int filter, bool betweenParts, QString* error) {
    if (m_st.pos == pos && m_st.filter == filter) return true;
    QVector<QByteArray> g;
    if (!betweenParts) g << frame(0x02);
    if (m_st.filter != filter) g << frame(0x03, QByteArray(1, char(filter)));
    g << frame(0x05, u16(pos));
    return sendGroup(betweenParts ? Place::MovePart : Place::Move, g, error)
           && waitSettled(pos, -1, filter, 60000, error);   // seen: up to 4 s
}

bool Gbc920Driver::gotoWavelength(double nm, QString* error) {
    m_readDue = false;
    if (!(nm >= 400 && nm <= 800)) {
        if (error) *error = "the range is 400 to 800 nm";
        return false;
    }
    if (!ready(error) || !sendGroup(Place::Prepare, {frame(0x0A, "\x01")}, error) || !waitSettled(-1, -1, -1, 10000, error)
        || !moveTo(position(nm), filterAt(nm), false, error))
        return false;
    m_readDue = true;
    return true;
}

// ======================================================================= driver: readings

bool Gbc920Driver::collect(Place place, const QByteArray& command, int n, const QString& what, QString* error,
                           const std::function<void()>& onData) {
    m_data.clear();
    const qint64 skipped = m_parser.skipped();
    if (!sendGroup(place, {command}, error)) return false;
    bool door = false, unanswered = false, lost = false;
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
        receive(std::max(1, std::min(50, pollMs() / 4)));
        if (m_data.size() != have) {
            data.restart();
            idle = 0;
            if (onData && !door) onData();
        }
        if (m_answers != answers) {
            answers = m_answers;
            waiting = false;
            if (m_st.door && !door) {
                door = true;   // the instrument goes on; it is read to the end of this part
                connectStep(kDoor + QStringLiteral(" · reading out the rest"));
            }
            idle = m_st.idle() ? idle + 1 : 0;
            if (idle >= 3) break;   // it says it is done, and no more data came: some are missing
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
    if (m_st.door || door) {
        if (error) *error = kDoor + QStringLiteral(": it was open during the %1. The data were discarded.").arg(what);
        return false;
    }
    if (m_parser.skipped() != skipped) {
        if (error) *error = QStringLiteral("The transfer was disturbed. The data were discarded; repeat the %1.").arg(what);
        return false;
    }
    if (m_data.size() != n) {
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

static const QString kNoLight = QStringLiteral(
    "No light in the reference beam. Check the sample compartment, the reference cell and the lamp. The data were discarded.");

bool Gbc920Driver::measure(int frames, double* t, QString* error) {
    if (!collect(Place::Read, frame(0x08, u16(frames)), frames, "reading", error)) return false;
    if (ratio(m_data, 0, frames, t)) return true;
    if (error) *error = kNoLight;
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
    if (!sendGroup(Place::Zero, {frame(0x06, QByteArray(1, char(slit))), frame(0x03, QByteArray(1, 6)),
                                 frame(0x05, u16(position(kZeroNm)))}, error)
        || !waitSettled(position(kZeroNm), slit, 6, 60000, error) || !readZero(error))
        return false;
    // back, so that a reading at a chosen wavelength goes on there
    if (pos >= position(400) && pos <= position(800) && pos != m_st.pos) {
        const double nm = wavelength(pos);
        const bool fits = filter == filterAt(nm) || filter == filterBelow(nm);
        if (!moveTo(pos, fits ? filter : filterAt(nm), true, error)) return false;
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

bool Gbc920Driver::readValue(InstrumentStatus* st, QString* error) {
    m_readDue = false;
    if (!ready(error) || !sendGroup(Place::Prepare, {frame(0x0A, "\x01")}, error) || !waitSettled(-1, -1, -1, 10000, error))
        return false;
    double t;
    if (!measure(m_readFrames, &t, error)) return false;
    fill(st);
    const double nm = wavelength(m_st.pos), base = baselineAt(nm);
    const double zero = std::isfinite(base) ? base : std::isfinite(m_a0) ? m_a0 : 0;
    st->extra["zero"] = std::isfinite(base) ? "baseline" : std::isfinite(m_a0) ? "800 nm" : "none";
    st->readingOrdinate = kAbs;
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
    const QVector<Part> parts = planScan(p.startNm, p.endNm, iv);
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
    const bool withBase = !isBaseline && std::isfinite(baselineAt(p.startNm))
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
    const auto add = [&](int point, int from) {
        double t = NAN;
        if (!ratio(m_data, from, iv.frames, &t)) dark = true;
        const double nm = p.startNm - point * iv.nm;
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
        if (!moveTo(q.pos, q.filter, i > 0, error)) return false;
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
                connectStep(QStringLiteral("stopping: the instrument finishes the running part, at most %1 s")
                                .arg(int(std::ceil(left)) + 2));
            }
            if (progress && !s.isEmpty() && (shown.elapsed() > 200 || s.size() == q.first + q.points)) {
                shown.restart();
                progress(s.size(), total, s);
            }
        };
        const QByteArray cmd = frame(0x07, u16(q.low) + u16(q.high) + u16(speed->code) + u16(q.frames));
        if (!collect(Place::Scan, cmd, q.frames, "scan", error, onData)) return false;
        if (dark) {
            if (error) *error = kNoLight;
            return false;
        }
    }
    if (s.isEmpty()) return stoppedEarly();
    const bool stopped = s.size() < total;
    s.meta["start_nm"] = p.startNm;
    s.meta["end_nm"] = p.endNm;
    s.meta["step_nm"] = iv.nominal;
    s.meta["speed"] = QLatin1String(speed->name);
    s.meta["speed_nm_min"] = speed->nmPerMin;
    s.meta["slit_nm"] = m_st.slit / 10.0;
    s.meta["readings_per_point"] = iv.frames;
    if (!isBaseline) {
        s.meta["zero"] = withBase ? "baseline" : std::isfinite(m_a0) ? "800 nm" : "none";
        if (!withBase && std::isfinite(m_a0)) s.meta["a0"] = m_a0;
        if (withBase) s.meta["baseline_time"] = m_baseline.time.toString(Qt::ISODate);
        else if (!m_baseline.isEmpty()) s.meta["note"] = "the baseline does not cover this range and was not used";
        else if (!std::isfinite(m_a0)) s.meta["note"] = "neither a baseline nor a zero was taken: the absorbance has an offset";
    }
    if (stopped) s.meta["stopped"] = true;
    *out = s;
    connectStep(QStringLiteral("returning to %1 nm").arg(p.startNm, 0, 'g', 6));
    QString e2;
    if (!moveTo(parts[0].pos, parts[0].filter, true, &e2)) m_io->note("going back to the start failed: " + e2);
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
