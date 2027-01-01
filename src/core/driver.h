#pragma once
// The instrument driver interface: one driver per instrument, blocking calls on the session's worker thread.
//
// Safety: a driver sends only command forms the vendor software was seen to send (protocols/<instrument>.md), with
// parameters only inside the seen forms. Every outgoing command passes the driver's allowlist (checkCommand) right
// before it is written; anything else is refused and logged. Lamps are switched only on the operator's command.
#include "core/spectrum.h"
#include "core/transport.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>

namespace uvvis {

struct ScanParams {
    double startNm = 800;
    double endNm = 400;
    double stepNm = NAN;          // NaN: the instrument's own (UV-2101PC: not settable)
    double slitNm = NAN;          // NaN: leave as it is
    double integrationS = NAN;    // NaN: leave as it is
    QString speed;                // "": the instrument's default; UV-2101PC: fast, medium, slow, very slow
    int sampleCell = 0, blankCell = 0;   // cell changer: where the sample and the blank are (0: none)
    QString ordinate;             // "": A. Lambda 750: A, %T, %R (double beam), E1, E2 (single beam energy)
    QJsonObject toJson() const;
    static ScanParams fromJson(const QJsonObject& o, const ScanParams& base);
};

struct InstrumentStatus {
    bool ready = false;
    QString phase;                // e.g. "Ready", "Slit calibration"; UV-2101PC: "?0"
    QString activity;
    double wavelengthNm = NAN;
    double reading = NAN;         // live reading at the current wavelength
    QString readingOrdinate;      // A or raw
    double slitNm = NAN;
    QJsonObject extra;
    QJsonObject toJson() const;
};

struct Capabilities {
    double minNm = 190, maxNm = 900;
    bool step = false, slit = false, integration = false;   // settable
    bool autoZero = false, baseline = false, gotoWavelength = false, stopScan = false;
    QString baselineKind;         // "instrument" (stored in the instrument), "pc" (a background scan kept here),
                                  // "absorbance" (kept here as absorbance; the driver subtracts it)
    // "dark": a 0 %T calibration, fine with the sample in the beam (Lambda: the vendor software did it before each
    // scan); "blank": zeroes the absorbance of whatever is in the beam, so only with the blank in (UV-2101PC X).
    // "800nm": A0 read at 800 nm (GBC 920); not done by itself.
    QString autoZeroKind;
    QString scanOrdinate = kAbs;  // what a scan returns
    int cells = 0;                // of a cell changer that is moved to the sample or the blank before each measurement
    QVector<double> steps, slits; // the values the instrument takes (empty: any within its range)
    QStringList speeds;           // scan speeds (empty: not settable)
    QStringList ordinates;        // ordinate modes offered (empty: absorbance only)
    // What LibreUVVis sets when nothing else is chosen: every settable parameter is always sent explicitly, so the
    // program always knows the instrument's setting (the vendor programs did the same).
    double defaultStep = 1, defaultSlit = NAN, defaultIntegration = NAN;
    QString defaultSpeed;
    bool keepSlit = true;   // the slit the instrument has is the first proposal (else defaultSlit: the GBC always starts at 0.2 nm)
    QStringList notes;            // what is unknown or missing
    // Instrument settings (not per scan), for the "instrument" command and the GUI's Instrument settings dialog:
    // [{"key", "label", "type": "choice"|"number", "choices": [...], "min", "max", "default", "advanced", "note"}]
    QJsonArray settings;
    // Lamps the program can switch: [{"key", "label"}] (empty: none known)
    QJsonArray lamps;
    // The deuterium lamp's lines at 486 and 656 nm can be scanned single-beam (lineScan): the wavelength check
    bool lines = false;
    QJsonObject toJson() const;
};

inline constexpr const char* kNotInitialised = "not initialised: ";
inline constexpr const char* kScanArmed = "scan armed: ";   // error prefix: Stop (clearScan) clears it
using ProgressFn = std::function<void(int done, int total, const Spectrum& partial)>;

class Driver {
public:
    virtual ~Driver() = default;
    virtual QString kind() const = 0;          // "lambda750", "uv2101pc", "gbc920"
    virtual QString displayName() const = 0;
    virtual SerialSettings serialSettings() const = 0;
    virtual Capabilities capabilities() const = 0;
    // What connect() sends, for the operator's confirmation.
    virtual QStringList connectPlan() const = 0;
    // What a scan with these parameters sends (for dry-run listings and the confirmation dialog).
    virtual QStringList scanPlan(const ScanParams& p) const = 0;

    // Allowlist: is this exact command form one the vendor software was seen to send?
    // (Lambda: a line without LF. UV-2101PC: a frame payload.)
    virtual bool checkCommand(const QByteArray& command, QString* why) const = 0;

    void setTransport(Transport* t) { m_io = t; }
    Transport* transport() const { return m_io; }

    virtual bool connectInstrument(QJsonObject* identity, QString* error) = 0;
    // UV-2101PC Photometer On (a 12-step self-test): connect runs it only when the operator asked (Initialise);
    // otherwise connect fails with an error that starts with kNotInitialised (GBC 920: it connects, and the identity says
    // "initialised": false).
    void setAllowInitialise(bool on) { m_allowInit = on; }
    using InitFn = std::function<void(int step, int total, const QString& text)>;
    void setInitProgress(InitFn f) { m_initProgress = std::move(f); }
    // What connect is doing now, in words for the operator ("Waiting for the instrument to answer · 12 s").
    using StepFn = std::function<void(const QString& text)>;
    void setConnectStep(StepFn f) { m_connectStep = std::move(f); }
    // Set by Stop: a connect that waits (for an instrument starting up) gives up.
    void setCancel(const std::atomic_bool* c) { m_cancel = c; }
    virtual bool status(InstrumentStatus* st, QString* error) = 0;
    virtual bool validate(const ScanParams& p, QString* error) const = 0;
    // Settings that came from another instrument or a method for one: brought to what this one takes. Returns what
    // changed, for the operator ("slit 2 nm (was 5 nm)"). chosen: "speed" or "step" was just set, and the other one
    // follows it. Default: nothing is changed.
    virtual QStringList fitParams(ScanParams* p, const QString& chosen = QString()) const { Q_UNUSED(p); Q_UNUSED(chosen); return {}; }
    // Before a reading at one wavelength: the settings that a reading uses (the slit), where goto does not set them.
    virtual bool prepareReading(const ScanParams& p, QString* error) { Q_UNUSED(p); Q_UNUSED(error); return true; }
    // About how long a scan with these parameters takes (s), from the recordings; NaN if not known.
    virtual double estimateScanSeconds(const ScanParams& p) const { Q_UNUSED(p); return NAN; }
    virtual bool scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
                      QString* error) = 0;
    virtual bool autoZero(QString* error);
    virtual bool baseline(const ScanParams& p, const ProgressFn& progress, const std::atomic_bool& stop, QString* error);
    // baselineKind "absorbance": the driver subtracts a baseline that the session keeps (the scan taken by baseline(),
    // as absorbance; empty: none). The session hands it over before each scan and reading.
    // The instrument ended the link itself after connecting (the port still open): the session disconnects.
    virtual bool linkEnded() const { return false; }
    // What the instrument reported about itself that can come late or change after connecting (VWR: the serial in
    // its 0A reply), merged into the session's identity at each status poll. Empty: nothing.
    virtual QJsonObject liveIdentity() const { return {}; }
    virtual Spectrum baselineData() const { return {}; }
    virtual void setBaselineData(const Spectrum& s) { Q_UNUSED(s); }
    virtual bool gotoWavelength(double nm, QString* error);
    // The live value only (reading, readingOrdinate), for repeated readings at a wavelength already set; the other
    // fields of *st are left as they are. Default: the full status.
    virtual bool readValue(InstrumentStatus* st, QString* error) { return status(st, error); }
    // A scan left armed on the instrument (set up, never run or stopped): clear it as the vendor's Stop does.
    virtual bool clearScan(QString* error) { Q_UNUSED(error); return true; }
    // Sends instrument settings (keys from capabilities().settings; missing keys keep their last value).
    // *now: all settings as they are after this call.
    virtual bool applySettings(const QJsonObject& values, QJsonObject* now, QString* error);
    // Switches a lamp (key from capabilities().lamps) and reads all lamp states back into *state ({key: "on"|"off"}).
    virtual bool setLamp(const QString& key, bool on, QJsonObject* state, QString* error);
    virtual void disconnect() {}
    virtual bool gotoCell(int cell, QString* error);     // Capabilities::cells
    // Capabilities::lines: the light of the deuterium lamp alone (both beams empty), from fromNm down to toNm in steps of
    // stepNm with the narrowest slit that gives a clear line; out: the signal (raw). Lamp and source as before afterwards.
    virtual bool lineScan(double fromNm, double toNm, double stepNm, Spectrum* out, const ProgressFn& progress,
                          const std::atomic_bool& stop, QString* error);
    // After lineScan (also a failed one): what it did to the lamps and whether that was put back, for the operator;
    // "" if nothing to say
    virtual QString lineScanNote() const { return {}; }
    virtual bool lampMayBeOn() const { return false; }   // a lamp that disconnect() would have switched off
    // Handle anything the instrument sent on its own while idle (UV-2101PC frames need an ACK).
    virtual void pump() {}

protected:
    Transport* m_io = nullptr;
    bool m_allowInit = false;
    InitFn m_initProgress;
    StepFn m_connectStep;
    const std::atomic_bool* m_cancel = nullptr;
    void connectStep(const QString& text) { if (m_connectStep) m_connectStep(text); }
    bool cancelled() const { return m_cancel && *m_cancel; }
};

QStringList driverKinds();                                     // {"lambda750", "uv2101pc", "gbc920"}
std::unique_ptr<Driver> makeDriver(const QString& kind);       // nullptr if unknown; accepts a few aliases
std::unique_ptr<Simulator> makeSimulator(const QString& kind);
QString normalizeKind(const QString& kind);                     // "lambda", "pe750", "lambda900" -> "lambda750", ...

}  // namespace uvvis
