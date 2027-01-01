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

#include <QElapsedTimer>
#include <QByteArray>
#include <QMap>
#include <QSet>
#include <QVector>
#include <deque>
#include <random>

namespace uvvis {

namespace gbc920 {

constexpr int kMaxFrames = 10272;        // longest scan part seen
constexpr int kLongFrames = 12000;       // longest one to be tried
constexpr double kLampChangeNm = 350;    // at and below: deuterium lamp
constexpr double kZeroNm = 800;          // where A0 is read
constexpr int kZeroFrames = 80;
constexpr double kFramesPerSecond = 80;
constexpr int kInitSeconds = 191;         // from the first command of the start-up to the zero at 800 nm, as on the instrument
constexpr double kDark = 1000;           // counts without light, both beams
constexpr double kWeakLight = 1000;      // reference counts per frame above the dark: below, a point is uncertain

// ---- what the instrument has been seen to do. A function that is not confirmed is refused in normal use.
struct Capability {
    const char* key;
    const char* what;
    bool confirmed;    // seen on the instrument
    bool recorded;     // seen in the recordings of the vendor program as well; the others were tried with gbc-test
};
const QVector<Capability>& capabilityTable();   // the one place where this is kept

// What may be used: the confirmed capabilities, and those a laboratory has confirmed itself with the instrument test
// (LibreUVVisCLI gbc-test; settings key gbc920/confirmed, a list of keys; "speeds:200" allows up to 200).
class Confirmed {
public:
    explicit Confirmed(const QStringList& keys = {});   // unknown keys are left out
    static Confirmed only(const QStringList& keys);   // the recorded functions and these: for the tests of the gates
    static Confirmed everything();      // for the instrument test only
    bool has(const char* key) const { return m_keys.contains(QLatin1String(key)); }
    int maxSpeed() const { return m_maxSpeed; }          // of the speeds by formula; 0: none
    bool uv() const { return has("range") && has("filters") && has("lamp") && has("mirror"); }
    double minNm() const { return uv() ? 190 : 400; }
    double maxNm() const { return has("range") ? 900 : 800; }
    int maxFrames() const { return has("long_parts") ? kLongFrames : kMaxFrames; }

private:
    void add(const QStringList& keys);
    QSet<QString> m_keys;
    int m_maxSpeed = 0;
};
// For drivers made from now on (set from the settings file).
Confirmed labConfirmed();
void setLabConfirmed(const QStringList& keys);

// One command to the spectrophotometer. On the wire (wire()) an A5 after the address is sent twice and counted once;
// everything else here works with frames as frame() makes them. Replies are not doubled.
QByteArray frame(quint8 cmd, const QByteArray& data = QByteArray());
QByteArray wire(const QByteArray& frame);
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

// The other direction (simulator, recordings): frames from A5 on, any address, a doubled A5 made single again.
class RequestParser {
public:
    QVector<QByteArray> feed(const QByteArray& bytes);
    qint64 skipped() const { return m_skipped; }
    int pending() const { return int(m_buf.size()); }        // bytes of a frame not yet complete
    void setDoubled(bool on) { m_doubled = on; }             // false: an A5 inside a frame stands for itself

private:
    bool m_doubled = true;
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
    bool motor1 = false, motor2 = false;   // accessory motors running (the cell changer is motor 1)
    bool d2Lamp = false;         // byte 12: deuterium lamp on (the initialisation lights it, 09 00 puts it out)
    bool d2Mirror = false;       // byte 20: source mirror at the deuterium lamp
    bool doubleBeam = false;     // byte 25: beam mode, as set by 0A
    int gain = 0, pos = 0, slit = 0, filter = 0;
    int changer = 0;             // bytes 21 and 22: the cell changer's motor steps from home, counted by the instrument
    bool idle() const { return !queued && !grating && !slitMoving && !filterMoving && !source && !sending
                                       && !motor1 && !motor2; }
    bool needsInit() const { return uninitialised || grating == 5; }
    bool initialising() const { return needsInit() && d2Lamp; }
};
// The steps of the start-up as the status replies show them, each once and only when it was reported. The instrument
// homes twice (0C 0C): the wavelength drive and the filter wheel run to zero, the slit to 0.2 nm and back, and the
// deuterium lamp's mirror goes in and out.
class InitSteps {
public:
    enum Step { Changer, LampOn, Zero1, Slit1, Lamp1, Run1, Zero2, Slit2, Lamp2, Run2, LampOff, At800, ZeroRead, kSteps };
    QStringList feed(const Status& st);      // the steps this reply reports for the first time
    QString tick(Step s);                    // "" = it was there already
    // Seconds into the start-up: the time of the last step and what has passed since, never beyond the next step.
    int seconds(double sinceLastStep) const;

private:
    bool m_seen[kSteps] = {};
    int m_last = -1;
};
bool parseStatus(const QByteArray& frame, Status* st);   // false: not a status reply, or impossible values

struct Data { double sample, reference; };
bool parseData(const QByteArray& frame, Data* d);

// The filter for a wavelength, also for a scan part that starts there and runs down (a limit belongs to the range below).
int filterFor(double nm);

struct Speed {
    int code;                    // on the wire
    double nmPerMin;             // true value
    QString name;                // in ScanParams::speed
    bool recorded;               // else by the formula
};
double trueSpeed(int code);      // nm/min, by the formula (code 2 or more)
inline double nmPerFrame(int code) { return trueSpeed(code) / 60 / kFramesPerSecond; }
const QVector<Speed>& speeds();  // all, the recorded ones first
bool allowed(const Speed& s, const Confirmed& may);
const Speed* findSpeed(const QString& name);   // "" = the default; nullptr if not one of them
struct Interval {
    int speed, frames;           // speed code, data frames per point
    double nominal, nm;          // as offered, and exactly
};
const QVector<Interval>& intervals();   // of all speeds, the recorded ones first
const Interval* findInterval(int speedCode, double stepNm);   // NaN: the first one of that speed

// A scan runs in parts: at most 10,272 frames, and a new one where the filter or the lamp changes.
struct Part {
    int filter, pos;             // filter and position to go to first
    int low, high, frames;
    int first, points;           // index of the first point, points in this part
};
// The data of a point are taken half an interval above to half an interval below its wavelength, as by the vendor program.
QVector<Part> planScan(double startNm, double endNm, const Interval& iv, int maxFrames = kMaxFrames, double minNm = 190);
int scanPoints(double startNm, double endNm, const Interval& iv);

// The allow-list. Commands go out in groups, exactly as recorded; each group is only valid at its own place.
enum class Place {
    Status,       // 01
    DoorClosed,   // 11 41, once before the start-up group
    StartUp,      // 14 17 13, 14 17 13, 11 41
    Initialise,   // 0C 0C 11 41
    AfterInit,    // 05 800 nm, 06 slit, 09 00, 03 06
    Zero,         // 06 slit, 03 06, 05 800 nm
    Prepare,      // 0A 01 (beam mode: double), before each goto, reading or scan
    Move,         // 02, (03 filter,) 05 position
    MovePart,     // (03 filter,) 05 position: between scan parts, and back to the start
    Slit,         // 06 slit
    Read,         // 08 frames
    Scan,         // 07 low high speed frames
    Port,         // 11 41: which accessory, and its home sensors
    LampOff,      // 09 00
    HaltChanger,  // 14
    Model,        // 0D (instrument test only)
    // only with the capability confirmed, or in the instrument test:
    Stop,         // 02 by itself: ends a running scan or reading
    LampOn,       // 09 01
    Mirror,       // 04 0/1
    ChangerHome,  // 13 00 41 01 00 02 by itself
    ChangerMove,  // 12 direction steps 01
    Filter,       // 03 n by itself, 2 to 6 (instrument test only)
};
constexpr int kPlaces = int(Place::Filter) + 1;
// Never sent, whatever is confirmed: 0F, 0B, 0E, 0A 00, 10, 15 to 18, and the other addresses.
bool checkGroup(Place place, const QVector<QByteArray>& frames, QString* why, const Confirmed& may = Confirmed());

// ---- the cell changer (accessory port 41)
constexpr int kCells = 6;
struct CellHolder { const char* key; const char* label; double step; };   // motor steps from cell to cell
const QVector<CellHolder>& cellHolders();
int cellPosition(const QString& holder, int cell);   // steps from home; cell 1 is home; -1: no such holder or cell
QByteArray changerMove(int steps);                   // relative; > 0 away from home
inline bool isChanger(int port) { return (port & 0x3C) == 0x28; }
inline bool changerHome(int port) { return !(port & 1); }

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
    void disconnect() override;   // the deuterium lamp off and its mirror back, if they were in use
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
    bool lineScan(double fromNm, double toNm, double stepNm, Spectrum* out, const ProgressFn& progress,
                  const std::atomic_bool& stop, QString* error) override;
    bool applySettings(const QJsonObject& values, QJsonObject* now, QString* error) override;
    bool lampMayBeOn() const override { return m_st.d2Lamp; }
    double a0() const { return m_a0; }        // NaN: not read on this connection

    void setConfirmed(const gbc920::Confirmed& c) { m_may = c; }   // default: labConfirmed()
    // The cell changer (capability "cells"). Its position is counted here from home, so home comes first.
    bool homeCells(QString* error);
    // 1 to 6. Goes home first if the position is not known; the instrument's own count of the steps must then agree.
    bool gotoCell(int cell, QString* error) override;
    int cell() const { return m_cell; }       // 0: not known

private:
    int scaled(int ms) const;    // a time-out (shorter with a fast simulator)
    int pollMs() const;
    bool sendGroup(gbc920::Place place, const QVector<QByteArray>& frames, QString* error);
    void receive(int ms);
    bool ask(QString* error);    // status question and answer -> m_st
    bool waitUntil(const std::function<bool()>& done, int timeoutMs, const QString& what, QString* error,
                   const std::function<void()>& each = {});
    bool waitSettled(int pos, int slit, int filter, int timeoutMs, QString* error);   // -1: any
    bool ready(QString* error);  // answers, initialised, idle, compartment closed, the changer where it was left
    bool initialise(QString* error);
    void initSeen();             // steps and time of the initialisation -> m_initProgress
    bool setSlit(int tenths, QString* error);
    bool moveTo(int pos, int filter, bool betweenParts, QString* error);
    // Sends the group and collects n data frames. Compartment open, missing or disturbed data: false.
    // stop: with the capability "stop" the instrument is told to end the transfer, and what came is kept.
    bool collect(gbc920::Place place, const QByteArray& command, int n, const QString& what, QString* error,
                 const std::function<void()>& onData = {}, const std::atomic_bool* stop = nullptr);
    // Lamp and mirror for a wavelength; the deuterium lamp stays on if the lowest wavelength to come needs it.
    bool setSource(double nm, double lowestNm, QString* error);
    bool restoreSource(QString* error);       // mirror to the tungsten lamp (if confirmed), deuterium lamp off
    bool lampOff(QString* error);
    bool askPort(QString* error);             // accessory port -> m_port
    bool waitChanger(QString* error);
    bool measure(int frames, double* transmittance, QString* error);
    bool readZero(QString* error);
    bool rawScan(const ScanParams& p, bool isBaseline, Spectrum* out, const ProgressFn& progress,
                 const std::atomic_bool& stop, QString* error);
    double baselineAt(double nm) const;       // NaN outside its range
    bool baselineHasSlit(double nm) const;    // taken with this slit (or not known)
    void fill(InstrumentStatus* st) const;

    gbc920::Parser m_parser;
    gbc920::Status m_st;
    qint64 m_answers = 0;        // status replies so far
    bool m_doorSeen = false;     // open in any reply since the transfer began
    QVector<gbc920::Data> m_data;
    double m_a0 = NAN;
    Spectrum m_baseline;
    gbc920::InitSteps m_steps;
    bool m_starting = false;     // the initialisation runs: every status reply goes to m_steps
    QElapsedTimer m_stepTimer;
    int m_initShown = -1;
    bool m_readDue = false;      // a goto was done: the next status takes a reading
    int m_readFrames = 160;      // 2 s
    gbc920::Confirmed m_may = gbc920::labConfirmed();
    int m_port = -1;             // last reply about the accessory
    qint64 m_ports = 0;
    QString m_holder = QStringLiteral("thermostatted");
    int m_cell = 0, m_cellSteps = 0;
};

// Answers like the 920 in the recordings and in the instrument test of 2026-12-23 (times, counts, detector voltage), byte
// by byte. Spectra are synthetic (bands at 520 and 640 nm with a sample).
// Options besides the common ones: "cold" (not initialised), "door_open", "off" (does not answer),
// "drop_frame" (the next transfer lacks one data frame), "garbage" (some bytes that belong to no frame, now).
// Misbehaviour (never seen on the instrument): "ignore_stop", "lamp_fails" (the deuterium lamp never
// gets ready), "changer" ("ok", "jammed": the motor never stops, "stuck": it never moves, "absent"), "single_a5" (a
// doubled A5 is not understood), "max_speed" (above it data are missing), "no_data" (readings and scans are ignored), "mirror_stuck",
// "cell_spacing" (motor steps), "blocked_cell" (1 to 6; 0: none).
class Gbc920Simulator : public Simulator {
public:
    QString kind() const override { return QStringLiteral("gbc920"); }
    double absorbanceAt(double nm) const;     // the simulated sample, without noise
    double offsetAt(double nm) const;         // the empty beams' own absorbance (what A0 or a baseline removes)
    double offsetAt(double nm, bool deuterium) const;   // with that lamp
    bool setOption(const QString& key, const QJsonValue& value, QString* error) override;
    QJsonValue option(const QString& key) const override;
    // For tests: a command (cmd + data) carried out as if sent earlier by another program, and bytes sent out of turn.
    void inject(const QByteArray& body) { m_queue.push_back({now(), body}); }
    void reply(const QByteArray& bytes) { sendAt(bytes, now()); }

protected:
    void onBytes(const QByteArray& bytes) override;
    void advance() override;

private:
    struct Queued { double at; QByteArray body; };   // body: cmd + data
    enum Action { None, Init, Reading, Scanning };
    bool step(double t);
    void start(const QByteArray& body, double t);
    void stopTransfer(double t);
    int port() const;
    QByteArray statusFrame(double t) const;
    QByteArray dataFrame(double nm);
    int posAt(double t) const;
    double runAt(double t) const;
    int changerAt(double t) const;

    gbc920::RequestParser m_parser;
    std::deque<Queued> m_queue;
    Action m_action = None;
    bool m_firstRun = false;     // of the two of the initialisation
    double m_actionStart = 0, m_dataStart = 0, m_actionEnd = 0;
    int m_frames = 0, m_sent = 0;             // of the running transfer
    int m_drop = -1;                          // index of the frame to leave out
    double m_scanFrom = 0, m_scanPerFrame = 0;  // nm
    int m_low = 0;
    double m_lampOn = 0, m_mirrorEnd = 0, m_motorEnd = 0;
    bool m_d2 = false, m_d2Pending = false, m_mirror = false, m_double = true;
    int m_changer = 0;                        // steps from home (at the end of the movement)
    int m_changerFrom = 0;
    double m_motorStart = 0;
    bool m_homing = false, m_stopped = false;
    double m_spacing = 210;                   // of the simulated holder: windows with walls between them
    int m_blockedCell = 0;
    QString m_changerState = QStringLiteral("ok");
    bool m_ignoreStop = false, m_lampFails = false, m_singleA5 = false, m_noData = false, m_mirrorStuck = false;
    int m_maxSpeed = 0;                       // 0: none
    double m_slewStart = 0, m_slewEnd = 0, m_slitEnd = 0, m_filterEnd = 0;
    int m_from = 40200, m_pos = 40200, m_slit = 2, m_filter = 6;
    bool m_cold = false, m_door = false, m_off = false, m_dropNext = false;
    std::mt19937 m_rng{920};
};

}  // namespace uvvis
