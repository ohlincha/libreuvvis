#pragma once
// A session: one instrument connection (or simulator), its traffic log, the scan parameters and the spectra.
// The GUI, the local API server (for agents) and the command line all drive the same Session through handle(),
// which takes and returns JSON. Instrument I/O runs on a worker thread; handle() never blocks on the instrument
// (long actions run as jobs; poll "state" or use "wait").
#include "core/driver.h"
#include "core/spectrum.h"
#include "core/trafficlog.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QMutex>
#include <QObject>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>

class QThread;
class QTimer;

namespace uvvis {

// What a blank was taken with. The session gives every blank an id, which the saved files name. nms empty: a scan;
// else read at these wavelengths only.
struct Blank {
    bool valid = false;
    QString id;
    QString instrument;      // driver kind
    QString connection;      // instrument, port and simulated/real (VWR: also the serial number and key entry)
    ScanParams params;
    QVector<double> nms;
    double lowNm = NAN, highNm = NAN;   // a scan: where its points really end (NaN: as params)
    QString holder, readingS;           // GBC 920: cell holder, reading time
    QString module;                     // Lambda: the detector module fitted
    QDateTime time;
};
// The one rule: does this blank fit a measurement with the settings of `now` (its nms empty: a scan)? "" or why not.
QString blankMisfit(const Blank& b, const Blank& now);
inline bool isEnergy(const ScanParams& p) { return p.ordinate == "E1" || p.ordinate == "E2"; }   // single beam: no blank

// Something that adds commands to a Session (the measuring workflow: autosave, blanks, series, queue). Its commands
// are tried before the Session's own; its state appears under "workflow" in "state".
class SessionExtension {
public:
    virtual ~SessionExtension() = default;
    virtual bool handle(const QJsonObject& request, QJsonObject* response) = 0;   // false: not one of its commands
    virtual QJsonObject state() const = 0;
    virtual QJsonObject help() const = 0;
    virtual bool active() const = 0;   // a procedure (several jobs in a row) is running
};

class Session : public QObject {
    Q_OBJECT
public:
    explicit Session(QObject* parent = nullptr);
    ~Session() override;

    // The one entry point: {"cmd": "...", ...} -> {"ok": true|false, ...}. See commandHelp().
    QJsonObject handle(const QJsonObject& request);
    static QJsonObject commandHelp();

    // Who approves the first bytes to a real instrument. GUI: a dialog for the operator. Without one, "connect"
    // needs "yes": true (whoever passes it confirms that the operator agreed).
    using ConfirmFn = std::function<bool(const QString& title, const QString& text)>;
    void setConfirm(ConfirmFn f) { m_confirm = std::move(f); }
    QStringList approvedPorts() const { return QStringList(m_approvedPorts.begin(), m_approvedPorts.end()); }
    void setApprovedPorts(const QStringList& l) { m_approvedPorts = QSet<QString>(l.begin(), l.end()); }
    // Folder for traffic logs: each connection writes <dir>/<date>-<instrument>/events.jsonl (LibreTap format).
    void setLogDir(const QString& dir) { m_logDir = dir; }
    void setPollInterval(int ms);   // idle status polling while connected (default 1500 ms, 0 = off)
    // Simulator speed for "sim" connections (1 = recorded timing). Tests use small values.
    void setSimTimeScale(double s) { m_simScale = s; }
    double simTimeScale() const { return m_activeSimScale; }   // the connected simulator's (connect or sim time_scale)
    // No idle status polling while readings follow one another (a time series): a poll would delay them.
    void setPollPaused(bool on) { m_pollPaused = on; }

    TrafficLog* log() { return &m_log; }
    // Listen only on an open transport (set listen-only): logs each chunk with its monotonic time and the gap before
    // it, VWR frames as text, until stop or seconds (0: until stop). false if the port went or the adapter sent garbage
    // (the rest would not be logged). (The "listen" job.)
    static bool listenLoop(Transport* io, const QString& kind, bool sim, double seconds, const std::atomic_bool& stop,
                           QString* error);
    QJsonObject state() const;
    bool isBusy() const { return m_busy; }    // a job is running
    bool isActive() const;                     // a job, or an extension's procedure, is running
    void setExtension(SessionExtension* e) { m_ext = e; }
    SessionExtension* extension() const { return m_ext; }
    // An extension's procedure ended: becomes the "last job" result that "wait" reports; emits idle() if idle.
    void reportResult(const QString& job, bool ok, const QString& error);
    // The extension's procedure state changed (emits idle() when nothing is running any more).
    void checkIdle();
    QJsonArray readings() const;   // the result of the last read_at job
    Blank scanBlank() const { QMutexLocker l(&m_mutex); return m_scanBlank; }   // the last baseline (background) scan
    Blank readBlank() const { QMutexLocker l(&m_mutex); return m_readBlank; }   // the last blank read at wavelengths
    // Is b still the blank kept here, and does it fit the settings now (nms empty: a scan, else readings at nms)?
    QString blankReason(const Blank& b, const QVector<double>& nms) const;
    QString usedBlank() const { QMutexLocker l(&m_mutex); return m_usedBlank; }   // the id the last scan or reading used ("": none)
    bool needsInit() const { QMutexLocker l(&m_mutex); return m_needsInit; }   // (also while not connected)
    bool isConnected() const;
    bool waitIdle(int timeoutMs);   // runs an event loop until no job is running
    Spectrum spectrum() const;      // as measured or opened
    Spectrum background() const;    // Lambda: the last background scan
    Spectrum displaySpectrum(const QString& ordinate, QString* error = nullptr) const;
    ScanParams params() const;
    QString kind() const;
    bool isSimulated() const;       // a simulator or a dry run answers
    QJsonObject identity() const { QMutexLocker l(&m_mutex); return m_identity; }
    QList<Spectrum> openedSpectra(QString* path = nullptr, QStringList* notes = nullptr) const {   // the last open command's
        QMutexLocker l(&m_mutex);
        if (path) *path = m_openedPath;
        if (notes) *notes = m_openedNotes;
        return m_opened;
    }   // what the instrument said about itself
    // the connected driver's capabilities as it found them at connect (e.g. a VIS-only model); not connected: the kind's
    Capabilities capabilities() const;
    // Leaving the simulator (not connected, idle): what the last, simulated, connection left is forgotten: its port,
    // identity, background and blanks, readings and spectrum, and the reconnect target. true if there was any.
    bool leaveSimulator();

signals:
    void stateChanged();        // connection, status, job, progress
    void spectrumChanged();     // new data (also partial during a scan)
    void jobFinished(const QString& job, bool ok, const QString& error);
    void idle();                // nothing runs any more (no job, no extension procedure)
    void opened();              // the open command read a file: openedSpectra()

private:
    QJsonObject handleCommand(const QJsonObject& request);
    QJsonObject cmdConnect(const QJsonObject& r);
    QJsonObject cmdDisconnect();
    QJsonObject startListen(const QString& kind, const QString& port, bool sim, double scale, double seconds);
    QJsonObject cmdSelect(const QJsonObject& r);
    QStringList adopt(const QString& kind);   // the settings on a change of instrument; returns what changed
    QJsonObject cmdSet(const QJsonObject& r);
    QJsonObject cmdJob(const QString& job, const QJsonObject& r);
    QJsonObject cmdSpectrum(const QJsonObject& r);
    QJsonObject cmdSave(const QJsonObject& r);
    QJsonObject cmdOpen(const QJsonObject& r);
    QJsonObject cmdLog(const QJsonObject& r);
    QJsonObject cmdPorts();
    QJsonObject cmdInstruments();
    QJsonObject cmdPlan(const QJsonObject& r);
    QJsonObject cmdSim(const QJsonObject& r);
    QJsonObject cmdBackground(const QJsonObject& r);
    QJsonObject cmdInitialise(const QJsonObject& r);
    QJsonObject cmdReconnect(const QJsonObject& r);
    QJsonObject cmdInstrumentSettings(const QJsonObject& r);

    QString connKey() const;     // caller holds m_mutex
    Blank blankFor(const ScanParams& p, const QVector<double>& nms) const;   // a blank or measurement with p, now
    void startJob(const QString& job, std::function<bool(QString*)> work);
    void pollStatus();
    bool toCell(int cell, QString* e);   // (nothing without a cell changer)
    bool dropIfLost();
    QString lostMessage() const;
    std::atomic_bool m_lampLeftOn{false};       // GBC 920: the deuterium lamp was on when the connection was lost
    std::atomic_bool m_linkEndedDrop{false};    // the last drop: the instrument ended the link (not the port gone)
    void finishJob(const QString& job, bool ok, const QString& error);
    void setProgress(int done, int total, const Spectrum& partial);

    // worker side (only touched on the worker thread)
    QThread* m_thread = nullptr;
    QObject* m_worker = nullptr;
    QTimer* m_pollTimer = nullptr;
    std::unique_ptr<Transport> m_io;
    std::unique_ptr<Driver> m_driver;

    // shared, under m_mutex
    mutable QMutex m_mutex;
    bool m_connected = false;
    QString m_kind, m_port, m_transportDesc;
    bool m_simulated = false, m_dryRun = false;
    void markSimulated(Spectrum* s) const;   // caller holds m_mutex
    QJsonObject m_identity;
    Capabilities m_liveCaps;   // copied from m_driver on the worker thread (connect, identity updates)
    bool m_haveLiveCaps = false;
    QJsonObject m_listening;   // while listening only: instrument, port, simulated (state "listening"); m_kind etc. stay
    InstrumentStatus m_status;
    double m_statusTime = 0;
    QString m_statusError;
    QString m_job, m_lastJob, m_lastError;
    QString m_lineNote;   // after a line scan: what it did to the lamps and whether that was put back (driver's words)
    bool m_lastOk = true;
    int m_done = 0, m_total = 0;
    // Photometer On: needed (connect stopped at NAK), running (self-test steps arriving), its steps so far
    bool m_needsInit = false, m_initRunning = false;
    bool m_scanArmed = false;   // the instrument refused RUN (ERROR 140): Stop clears it
    QStringList m_initSteps;
    QString m_connectStep;   // what connect is doing now (empty when not connecting)
    qint64 m_initStartMs = 0, m_initLastStepMs = 0;
    qint64 m_jobStartMs = 0;
    ScanParams m_params;
    QJsonObject m_instSettings;   // instrument settings as last sent by this session (empty: none sent)
    Spectrum m_spectrum, m_background, m_partial;
    QList<Spectrum> m_opened;   // the open command's spectra, for the window
    QString m_openedPath;
    QStringList m_openedNotes;
    QString m_logFile;
    QJsonArray m_readings;
    Blank m_scanBlank, m_readBlank;   // m_scanBlank: of m_background (UV-2101PC: of the baseline in the instrument)
    QVector<QPair<double, double>> m_blankReadings;   // m_readBlank's: nm, reading (read_at blank=true)
    QString m_usedBlank;
    QHash<QString, QJsonObject> m_gbcSettings;   // GBC 920: holder and reading time by connection, for connecting again
    QJsonObject m_lastConnect;      // the last successful connect request (for reconnect)
    QSet<QString> m_approvedPorts;  // "kind|port" the operator approved (the GUI restores them at start)

    std::atomic_bool m_busy{false};
    std::atomic_bool m_stop{false};
    std::atomic_bool m_inPoll{false};
    std::atomic_bool m_pollPaused{false};
    double m_atNm = NAN;   // worker: the wavelength set by the last read_at (NaN: unknown)
    int m_pollMs = 1500;
    double m_simScale = 1.0;
    std::atomic<double> m_activeSimScale{1.0};
    ConfirmFn m_confirm;
    QString m_logDir;
    TrafficLog m_log;
    SessionExtension* m_ext = nullptr;
};

}  // namespace uvvis
