#pragma once
// GBC UV/VIS 920 over RS-232 (9600 8N2, RTS and DTR on). Protocol: protocols/gbc-920.md, section 2.
//
//   to the instrument:    A5 20 len cmd data...   (len = cmd + data)
//   from the instrument:  len type data...        (len = type + data): S status, C one data frame, P, I, N
// No checksum in either direction: a reply is checked by its length, type and constant bytes, and a measurement by
// the number of its data frames.
//
// The saved files (.UVD) are read by core/gbc.h.
#include "core/driver.h"

#include <QByteArray>
#include <QVector>
#include <deque>
#include <random>

namespace uvvis {

namespace gbc920 {

constexpr int kMaxFrames = 10272;        // longest scan part seen
constexpr double kZeroNm = 800;          // where A0 is read
constexpr int kZeroFrames = 80;
constexpr double kFramesPerSecond = 80;
constexpr int kInitSeconds = 180;         // the initialisation, about
constexpr double kDark = 1000;           // counts without light, both beams

QByteArray frame(quint8 cmd, const QByteArray& data = QByteArray());   // one command to the spectrophotometer
QByteArray u16(int v);
inline int position(double nm) { return int(std::floor(50 * nm + 200.5)); }
inline double wavelength(int pos) { return (pos - 200) / 50.0; }

// Splits what the instrument sends into frames (with their length byte). After a byte that cannot belong to a frame
// it searches for the next frame; a data frame has no constant bytes and is then only taken if another frame, or
// nothing, follows. The bytes left out are counted.
class Parser {
public:
    QVector<QByteArray> feed(const QByteArray& bytes);
    void reset() { m_buf.clear(); m_synced = true; }
    qint64 skipped() const { return m_skipped; }

private:
    QByteArray m_buf;
    bool m_synced = true;
    qint64 m_skipped = 0;
};

// The other direction (simulator, recordings): frames from A5 on, any address.
class RequestParser {
public:
    QVector<QByteArray> feed(const QByteArray& bytes);
    qint64 skipped() const { return m_skipped; }

private:
    QByteArray m_buf;
    qint64 m_skipped = 0;
};

struct Status {
    int queued = 0;              // commands waiting or running
    int grating = 0;             // 0 still, 1 slewing, 2 scan start, 3 scan end, 4 scanning, 5 not ready
    bool slitMoving = false, filterMoving = false, source = false;
    bool uninitialised = false;  // byte 9
    bool door = false;           // compartment open
    bool sending = false;        // scan data
    bool initFlag = false;       // byte 12: 1 from the start of an initialisation until the first command after it
    int gain = 0, pos = 0, slit = 0, filter = 0;
    bool idle() const { return !queued && !grating && !slitMoving && !filterMoving && !source && !sending; }
    bool needsInit() const { return uninitialised || grating == 5; }
};
bool parseStatus(const QByteArray& frame, Status* st);   // false: not a status reply, or impossible values

struct Data { double sample, reference; };
bool parseData(const QByteArray& frame, Data* d);

int filterAt(double nm);         // for a wavelength gone to
int filterBelow(double nm);      // for a scan part that starts at nm and runs down

struct Speed {
    int code;                    // on the wire
    double nmPerMin;             // true value
    const char* name;            // in ScanParams::speed
};
const QVector<Speed>& speeds();
const Speed* findSpeed(const QString& name);   // "" = the default; nullptr if not one of them
struct Interval {
    int speed, frames;           // speed code, data frames per point
    double nominal, nm;          // as offered, and exactly
};
const QVector<Interval>& intervals();
const Interval* findInterval(int speedCode, double stepNm);   // NaN: the first one of that speed

// A scan runs in parts: at most 10,272 frames, and a new one where the filter changes.
struct Part {
    int filter, pos;             // filter and position to go to first
    int low, high, frames;
    int first, points;           // index of the first point, points in this part
};
QVector<Part> planScan(double startNm, double endNm, const Interval& iv);
int scanPoints(double startNm, double endNm, const Interval& iv);

// The allow-list. Commands go out in groups, exactly as recorded; each group is only valid at its own place.
enum class Place {
    Status,       // 01
    DoorClosed,   // 11 41, once before the start-up group
    StartUp,      // 14 17 13, 14 17 13, 11 41
    Initialise,   // 0C 0C 11 41
    AfterInit,    // 05 800 nm, 06 slit, 09 00, 03 06
    Zero,         // 06 slit, 03 06, 05 800 nm
    Prepare,      // 0A 01, before each goto, reading or scan
    Move,         // 02, (03 filter,) 05 position
    MovePart,     // (03 filter,) 05 position: between scan parts, and back to the start
    Slit,         // 06 slit
    Read,         // 08 frames
    Scan,         // 07 low high speed frames
};
bool checkGroup(Place place, const QVector<QByteArray>& frames, QString* why);

}  // namespace gbc920

class Gbc920Driver : public Driver {
public:
    QString kind() const override { return QStringLiteral("gbc920"); }
    QString displayName() const override { return QStringLiteral("GBC UV/VIS 920"); }
    SerialSettings serialSettings() const override;
    Capabilities capabilities() const override;
    QStringList connectPlan() const override;
    QStringList scanPlan(const ScanParams& p) const override;
    bool checkCommand(const QByteArray& command, QString* why) const override;

    bool connectInstrument(QJsonObject* identity, QString* error) override;
    // Asks for the status only, except right after gotoWavelength: then it also takes one reading.
    bool status(InstrumentStatus* st, QString* error) override;
    bool readValue(InstrumentStatus* st, QString* error) override;   // one reading (absorbance)
    bool validate(const ScanParams& p, QString* error) const override;
    QStringList fitParams(ScanParams* p, const QString& chosen = QString()) const override;
    bool prepareReading(const ScanParams& p, QString* error) override;   // the slit
    double estimateScanSeconds(const ScanParams& p) const override;
    // stop: no further part is taken; the running part is read to its end and its points are kept.
    bool scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
              QString* error) override;
    bool autoZero(QString* error) override;   // A0 at 800 nm, with whatever is in the beam; returns to where it was
    bool baseline(const ScanParams& p, const ProgressFn& progress, const std::atomic_bool& stop, QString* error) override;
    Spectrum baselineData() const override { return m_baseline; }
    void setBaselineData(const Spectrum& s) override { m_baseline = s; }
    bool gotoWavelength(double nm, QString* error) override;
    bool applySettings(const QJsonObject& values, QJsonObject* now, QString* error) override;
    double a0() const { return m_a0; }        // NaN: not read on this connection

private:
    int scaled(int ms) const;    // a time-out (shorter with a fast simulator)
    int pollMs() const;
    bool sendGroup(gbc920::Place place, const QVector<QByteArray>& frames, QString* error);
    void receive(int ms);
    bool ask(QString* error);    // status question and answer -> m_st
    bool waitUntil(const std::function<bool()>& done, int timeoutMs, const QString& what, QString* error,
                   const std::function<void()>& each = {});
    bool waitSettled(int pos, int slit, int filter, int timeoutMs, QString* error);   // -1: any
    bool ready(QString* error);  // answers, initialised, idle, compartment closed
    bool initialise(QString* error);
    bool setSlit(int tenths, QString* error);
    bool moveTo(int pos, int filter, bool betweenParts, QString* error);
    // Sends the group and collects n data frames. Compartment open, missing or disturbed data: false.
    bool collect(gbc920::Place place, const QByteArray& command, int n, const QString& what, QString* error,
                 const std::function<void()>& onData = {});
    bool measure(int frames, double* transmittance, QString* error);
    bool readZero(QString* error);
    bool rawScan(const ScanParams& p, bool isBaseline, Spectrum* out, const ProgressFn& progress,
                 const std::atomic_bool& stop, QString* error);
    double baselineAt(double nm) const;       // NaN outside its range
    void fill(InstrumentStatus* st) const;

    gbc920::Parser m_parser;
    gbc920::Status m_st;
    qint64 m_answers = 0;        // status replies so far
    QVector<gbc920::Data> m_data;
    double m_a0 = NAN;
    Spectrum m_baseline;
    bool m_readDue = false;      // a goto was done: the next status takes a reading
    int m_readFrames = 160;      // 2 s
};

// Answers like the 920 in the recordings, byte by byte. Spectra are synthetic (bands at 520 and 640 nm with a sample).
// Options besides the common ones: "cold" (not initialised), "door_open", "off" (does not answer),
// "drop_frame" (the next transfer lacks one data frame), "garbage" (some bytes that belong to no frame, now).
class Gbc920Simulator : public Simulator {
public:
    QString kind() const override { return QStringLiteral("gbc920"); }
    double absorbanceAt(double nm) const;     // the simulated sample, without noise
    double offsetAt(double nm) const;         // the empty beams' own absorbance (what A0 or a baseline removes)
    bool setOption(const QString& key, const QJsonValue& value, QString* error) override;
    QJsonValue option(const QString& key) const override;

protected:
    void onBytes(const QByteArray& bytes) override;
    void advance() override;

private:
    struct Queued { double at; QByteArray body; };   // body: cmd + data
    enum Action { None, Init, Reading, Scanning };
    bool step(double t);
    void start(const QByteArray& body, double t);
    QByteArray statusFrame(double t) const;
    QByteArray dataFrame(double nm);
    int posAt(double t) const;

    gbc920::RequestParser m_parser;
    std::deque<Queued> m_queue;
    Action m_action = None;
    double m_actionStart = 0, m_dataStart = 0, m_actionEnd = 0;
    int m_frames = 0, m_sent = 0;             // of the running transfer
    int m_drop = -1;                          // index of the frame to leave out
    double m_scanFrom = 0, m_scanPerFrame = 0;  // nm
    int m_low = 0;
    double m_slewStart = 0, m_slewEnd = 0, m_slitEnd = 0, m_filterEnd = 0;
    int m_from = 40200, m_pos = 40200, m_slit = 2, m_filter = 6;
    bool m_cold = false, m_initFlag = false, m_door = false, m_off = false, m_dropNext = false;
    std::mt19937 m_rng{920};
};

}  // namespace uvvis
