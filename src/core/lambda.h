#pragma once
// PerkinElmer Lambda 750 (firmware: Lambda 900) over RS-232: 9600 8N1, RTS and DTR on, XON/XOFF configured, LF line
// ends, ASCII. Protocol: protocols/perkinelmer-lambda-750.md.
//   query  NODE:SUB?            -> bare value
//   set    NODE:SUB <value>     -> "OK: REG" ; apply with NODE:SUB:EN (blocks until the hardware is there: up to ~17 s)
//   scan   REG:SCAN:MODE MONO, STA, INT, END, EN, RUN, then REG:SCAN:DATA? polled: one or more comma-separated
//          values, or ERROR: 110, "End of data" (nothing ready yet, or finished). Axis: STA - i*INT.
// The values are a linear, transmission-like energy; the PC computes A = log10(E_background / E_sample).
#include "core/driver.h"

#include <QByteArray>
#include <QHash>
#include <QVector>
#include <random>

namespace uvvis {

namespace lambda {

struct ErrorLine { int code = 0; QString text; };
bool parseError(const QByteArray& line, ErrorLine* e);                   // "ERROR: 110, \"End of data\""
bool parseStatus(const QByteArray& line, QString* phase, QString* activity);   // "Ready,Ready"
// A REG:SCAN:DATA? answer: values appended to out; endOfData set for ERROR: 110. False for anything else.
bool parseData(const QByteArray& line, QVector<double>* out, bool* endOfData);
QByteArray fmt6(double v);   // 800.000000
int pointCount(double start, double end, double step);   // (STA - END)/INT + 1, or -1 if not a whole number
bool checkLine(const QByteArray& line, QString* why);   // the allowlist
QJsonArray settingsSchema();   // the instrument settings (advanced), with the vendor program's defaults
// The order in which the subsystems go out at Start, after REG:SCAN:EN (as the vendor program, 2026-12-04)
const QStringList& subsystems();
// The wavelength check only: the deuterium lamp lights the sample from this wavelength down (lamp change moved up from
// 300-350 nm, so its lines at 486 and 656 nm can be scanned). Put back right after each line scan.
inline constexpr double kLinesLampChangeNm = 700;
// One subsystem's lines for these scan parameters and instrument settings (missing keys: the defaults)
QStringList subsystemLines(const QString& subsystem, const ScanParams& p, const QJsonObject& settings);

}  // namespace lambda

class LambdaDriver : public Driver {
public:
    QString kind() const override { return QStringLiteral("lambda750"); }
    QString displayName() const override { return QStringLiteral("PerkinElmer Lambda 750/900"); }
    SerialSettings serialSettings() const override;
    Capabilities capabilities() const override;
    QStringList connectPlan() const override;
    bool applySettings(const QJsonObject& values, QJsonObject* now, QString* error) override;
    QStringList scanPlan(const ScanParams& p) const override;
    bool checkCommand(const QByteArray& command, QString* why) const override;
    bool setLamp(const QString& key, bool on, QJsonObject* state, QString* error) override;
    // The deuterium lines: the lamp change moved to 700 nm, an E1 (sample beam) scan with a 0.5 nm slit, then every
    // setting the scan changed (the lamp table first) put back to what the instrument had before, also after Stop or
    // a failure. If that fails, disconnect() tries again, and the next connect sends the normal table anyway.
    bool lineScan(double fromNm, double toNm, double stepNm, Spectrum* out, const ProgressFn& progress,
                  const std::atomic_bool& stop, QString* error) override;
    QString lineScanNote() const override { return m_lineNote; }
    void disconnect() override;

    bool connectInstrument(QJsonObject* identity, QString* error) override;
    bool status(InstrumentStatus* st, QString* error) override;
    bool validate(const ScanParams& p, QString* error) const override;
    double estimateScanSeconds(const ScanParams& p) const override;
    bool scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
              QString* error) override;
    bool autoZero(QString* error) override;
    bool gotoWavelength(double nm, QString* error) override;
    // A reading at one wavelength (read_at): settings a wavelength check could not put back go back first; if they
    // still can't, no reading (so none is taken with the lamp change at 700 nm)
    bool prepareReading(const ScanParams& p, QString* error) override;
    bool readValue(InstrumentStatus* st, QString* error) override;
    void pump() override;

    // Sends one line (allowlist-checked) and reads the next line. timeoutMs: how long to wait for the answer.
    bool ask(const QByteArray& cmd, QByteArray* answer, int timeoutMs, QString* error);
    // A set or :EN: the answer must be "OK: ...".
    bool set(const QByteArray& cmd, int timeoutMs, QString* error);

private:
    bool readLine(QByteArray* line, int timeoutMs);
    // SYST:STAT? without logging a timeout as an error (connect waits for an instrument that is starting up).
    // 1: a status, 0: no answer within timeoutMs, -1: the port failed (*error says why).
    int pollStatus(int timeoutMs, QString* phase, QString* activity, QString* error);
    // A Stop pressed during a scan ends any wait for an answer, except while the stop sequence itself runs.
    const std::atomic_bool* m_stopFlag = nullptr;
    int m_stopPaused = 0;
    bool stopWanted() const { return m_stopFlag && *m_stopFlag && m_stopPaused == 0; }
    struct StopPause {
        LambdaDriver* d;
        explicit StopPause(LambdaDriver* x) : d(x) { ++d->m_stopPaused; }
        ~StopPause() { --d->m_stopPaused; }
    };
    // Sends the subsystems whose lines differ from what was last sent (a changed table goes out whole).
    bool sendChanged(const ScanParams& p, int enTimeoutMs, QString* error);
    QJsonObject m_cfg;                    // instrument settings (advanced)
    QHash<QString, QStringList> m_sent;   // per subsystem: the lines last sent and acknowledged
    QJsonObject cfgNow() const;           // m_cfg, with the lamp change of the wavelength check while it runs
    bool m_linesLamp = false;             // a line scan is running: the LAMP table has the change at 700 nm
    // what the instrument had before a line scan changed it, for the subsystems still to be put back
    QHash<QString, QStringList> m_restore;
    // failed: the subsystem that could not be put back (the rest after it stay in m_restore too)
    bool restoreAfterLines(QString* why, QString* failed = nullptr);
    // Before a measurement that does not go through scan(): what is still in m_restore goes back, or it is refused
    bool restorePending(QString* error);
    QString notBackText(const QString& failed, const QString& why) const;   // for the operator: what is not back
    QString m_d2AtConnect;   // the UV lamp as the instrument reported it at connect ("on", "off", "": not known)
    bool d2Off() const;      // the last lamp switch here, else what the instrument reported at connect
    QString m_lineNote;
    bool sendStop(QString* error);
    bool drainScan();   // REG:SCAN:DATA? until ERROR 110 (false: silence or no 110)
    bool clearScan(QString* error) override { return sendStop(error); }
    QByteArray m_rx;
};

// Answers like the Lambda 750 did in the recordings; energies are synthetic (a lamp-and-detector curve, and with a
// sample in, a band at 520 nm and the water band at 970 nm).
class LambdaSimulator : public Simulator {
public:
    QString kind() const override { return QStringLiteral("lambda750"); }
    double energyAt(double nm, bool withSample) const;
    // "armed": a scan left armed (as after a stop between EN and RUN); "stuck": SYST:STOP does not clear it either
    // "cold": just switched on: silent for 6 s, then Poweron, Slit calibration and 0T calibration (about 50 s at
    // time scale 1) before Ready, as in the recordings
    // "module": "2d" (standard detector module) or "sphere" (60 mm integrating sphere): what DIAG:ACC:NAM? names
    // "lamp_change": the lamp table's change point in force (set: as the instrument was left, e.g. by an earlier
    // wavelength check); above 400 nm the deuterium lines show. "d2_lamp": "on"|"off", the UV lamp (what
    // REG:UVLA:STAT? STA answers)
    bool setOption(const QString& key, const QJsonValue& value, QString* error) override;
    QJsonValue option(const QString& key) const override;

protected:
    void onBytes(const QByteArray& bytes) override;

private:
    void handle(const QByteArray& line);
    double m_onAt = -1;   // simulated time the instrument was switched on ("cold"); -1: long ago
    void answer(const QByteArray& line, double delay);
    QByteArray m_buf;
    double m_mono = 800, m_slit = 2.0, m_aver = 0.2;
    double m_sta = 800, m_int = 1, m_end = 250, m_stagedMono = 800, m_stagedSlit = 2.0, m_stagedAver = 0.2;
    bool m_running = false;
    int m_stops = 0;   // SYST:STOP in a row
    int m_overloadAfter = -1;   // sim option overload_after: DATA? readings left before "100001" (no reading); -1 never
    bool m_armed = false, m_stale = false, m_stuck = false, m_undrained = false, m_silent = false;   // REG:SCAN:EN without RUN/STOP; armed twice -> ERROR 140 at RUN
    double m_runT0 = 0, m_dt = 0.21;
    int m_n = 0, m_delivered = 0;
    bool m_holdFirst = false;   // the first REG:SCAN:DATA? after RUN waits for the first point (Banshee: ~4.8 s)
    std::mt19937 m_rng{750};
    QString m_module = "2d";   // "2d": the standard detector module (Banshee since 2026-12-07); "sphere": the 60 mm sphere
    QHash<QByteArray, QByteArray> m_staged;   // emulation: "REG:X:Y" -> last staged value
    double m_lampChange = 319.2;   // the lamp table's change point in force (REG:LAMP:EN): the deuterium lamp below it
    // test controls: "error_on" {"line", "nth"}: the nth such line (from now) answers an error; "gone_on": the
    // connection drops (as the adapter pulled out) when this line arrives
    QByteArray m_errorOn, m_goneOn;
    int m_errorNth = 0;
};

}  // namespace uvvis
