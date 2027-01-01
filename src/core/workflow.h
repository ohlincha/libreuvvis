#pragma once
// The measuring workflow for drive-by users, on top of a Session: Measure with autosave and a day log, blank
// handling (asked for when missing, stale or for other settings), range presets, operators, single-wavelength
// readings, time series and a sample queue. The GUI, the local API and the command line all use it through
// Session::handle() (it is the Session's extension), so an agent can run a series or a queue too.
//
// Safety is the Session's and the drivers': this only strings together the Session's own jobs (scan, baseline,
// autozero, read_at, reconnect); nothing new is sent to an instrument.
#include "core/datastore.h"
#include "core/driver.h"
#include "core/session.h"

#include <QDateTime>
#include <QJsonObject>
#include <QObject>
#include <QSettings>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>

class QTimer;

namespace uvvis {

// ---- range presets
struct Preset {
    QString id, label;
    double startNm = 800, endNm = 400, stepNm = 1;
    bool enabled = true;
    QString tooltip;
    QString ordinate;   // set with the range when not empty (%R for the sphere)
    QJsonObject toJson() const;
};
QVector<Preset> rangePresets();   // vis, uvvis, nir, uvvisnir, then sphere (%R, Lambda 750 with the sphere)
QString presetFor(const ScanParams& p);   // the preset id these parameters match, or "custom"

// ---- blanks
struct BlankInfo : Blank {   // (session.h: what it was taken with, and whether it fits)
    QString name;            // what the blank was, e.g. "water"
    QString file;            // the saved record (name_NNN), if any
    bool autoZeroed = false;
    QJsonObject toJson(const QDateTime& now) const;
};
// "" or: the blank is older than maxAgeMin minutes (0 = no age limit).
QString blankAgeReason(const Blank& b, const QDateTime& now, int maxAgeMin);

// ---- time series scheduling
struct SeriesSchedule {
    QDateTime start;
    double everyS = 30;
    int total = 1;
    QDateTime due(int i) const;
    QDateTime end() const { return due(total - 1); }
    // The slot to measure now, given `next` (the first slot not yet measured or skipped): -1 if none is due yet or
    // the series is over. If several are due (the program was busy, the connection dropped), the latest due slot is
    // returned and the ones before it are counted in *missed.
    int slotNow(int next, const QDateTime& now, int* missed = nullptr) const;
};
// "30 s", "2 h", "5 min", "1:30" (m:s), "90" (s) -> seconds
bool parseDuration(const QString& text, double* seconds);
// "273, 350 nm" -> {273, 350}
bool parseWavelengths(const QString& text, QVector<double>* out);

// ---- calibration (Beer-Lambert): A = slope * c + intercept, slope = epsilon * path length
// syx: residual standard deviation s(y/x); sSlope, sIntercept: their standard errors (NaN if n too small);
// meanY, sxx (sum of (x - mean x)^2, or of x^2 through zero) for concentrationSd().
struct LineFit {
    bool ok = false, throughZero = false;
    double slope = NAN, intercept = 0, r2 = NAN;
    int n = 0;
    double syx = NAN, sSlope = NAN, sIntercept = NAN, meanY = NAN, sxx = NAN;
};
LineFit fitLine(const QVector<double>& c, const QVector<double>& a, bool throughZero);
// The standard error of a concentration read from the line for the mean y0 of m replicate readings:
// s = syx / b * sqrt(1/m + 1/n + (y0 - mean y)^2 / (b^2 sxx)); through zero: sqrt(1/m + y0^2 / (b^2 sum x^2)).
double concentrationSd(const LineFit& f, double y0, int m);
// The same with the unknown's own scatter: ownSd is the standard deviation of the m replicates (NaN: not known).
// In the 1/m term s(y/x) is replaced by ownSd (dof: Welch-Satterthwaite) or by the pooled scatter of standards and
// replicates (dof: of both), whichever gives the wider 95 % range.
struct ConcError {
    double se = NAN, dof = NAN;
    double ci95() const;   // half-width of the 95 % confidence interval, t * se
};
ConcError concentrationError(const LineFit& f, double y0, int m, double ownSd);
// For one sample whose A is the mean of n readings with this SD: s(y/x) or SD/sqrt(n), the larger, in the 1/m term.
ConcError concentrationErrorOfMean(const LineFit& f, double y0, double sd, int n);
double studentT95(double dof);                              // two-sided 95 %; NaN below 1
// Above this A too little light is left for a sure value: 1 % of it reaches the detector (Help > Methods).
constexpr double kMaxSureA = 2.0;
// "" or one sentence: why a concentration read from the line at this A is uncertain, and what to do.
// lo, hi: the lowest and the highest standard in use.
QString concentrationNote(const LineFit& f, double a, double lo, double hi);
// epsilon in L mol-1 cm-1 for a molar unit (M, mM, uM/µM); for mg/L the absorptivity in L mg-1 cm-1. NaN if unknown.
double absorptivity(double slope, double pathCm, const QString& unit);
// "now", "", "15:30" (today, or tomorrow if past), ISO date-time -> a time
bool parseStartTime(const QString& text, const QDateTime& now, QDateTime* out);

// ---- settings (a local QSettings file; operators.txt next to it adds names)
class WorkflowSettings {
public:
    explicit WorkflowSettings(const QString& file = {});   // "" = the program's settings.ini
    ~WorkflowSettings();
    WorkflowSettings(const WorkflowSettings&) = delete;
    WorkflowSettings& operator=(const WorkflowSettings&) = delete;
    static QString defaultFile();
    QString file() const;
    QStringList operators() const;                // never empty: seeded with "Guest"
    void setOperators(const QStringList& names);
    QString currentOperator() const;
    void setCurrentOperator(const QString& name);
    QString nickname(const QString& kind) const;  // "Banshee" (lambda750), "Frankie" (uv2101pc) unless changed
    void setNickname(const QString& kind, const QString& name);
    QString dataRoot() const;
    void setDataRoot(const QString& root);
    int blankMaxAgeMin() const;                   // default 60
    void setBlankMaxAgeMin(int m);
    bool autoZeroEach() const;                    // auto zero before each measurement where it is safe (default on)
    void setAutoZeroEach(bool on);
    bool signInEnabled() const;                   // sign-in page and usage log (default on)
    void setSignInEnabled(bool on);
    int autoSignOutMin() const;                   // idle minutes before an automatic sign-out (default 15; 0 = off)
    void setAutoSignOutMin(int m);
    QString lastBlankName() const;                // default "water"
    void setLastBlankName(const QString& n);
    QVariant value(const QString& key, const QVariant& def = {}) const;
    void setValue(const QString& key, const QVariant& v);
    void remove(const QString& key);
    QStringList keys(const QString& group) const;   // "gui" -> {"gui/single_nm", ...}
    QJsonObject toJson() const;

private:
    void put(const QString& key, const QVariant& v);   // setValue, logged ("setting": key, old, new)
    std::unique_ptr<QSettings> m_s;
    QStringList m_extraOperators;   // from operators.txt
};

class Workflow : public QObject, public SessionExtension {
    Q_OBJECT
public:
    // settingsFile "" = the program's own; dataRoot "" = the settings' (default ~/LibreUVVis)
    explicit Workflow(Session* session, const QString& settingsFile = {}, const QString& dataRoot = {},
                      QObject* parent = nullptr);
    ~Workflow() override;

    // SessionExtension
    bool handle(const QJsonObject& request, QJsonObject* response) override;
    QJsonObject state() const override;
    QJsonObject help() const override;
    bool active() const override { return m_procActive; }

    // The clock (tests use a fake one). Series and blank ages use it, and the date folders too.
    void setClock(std::function<QDateTime()> clock) { m_clock = std::move(clock); }
    QDateTime now() const { return m_clock ? m_clock() : QDateTime::currentDateTime(); }
    void setTickInterval(int ms);   // series and retry timer (default 250 ms; 0 = off, call tick())
    void tick();
    void setRetryDelay(double s) { m_retryDelayS = s; }

    WorkflowSettings& settings() { return m_settings; }
    DataStore& store() { return m_store; }
    QString currentFolder() const;
    // Methods: every setting as JSON (methods.h). Defaults: the instrument's defaults, every mode's set-up as new.
    QString methodsDir() const;         // <root>/<user folder>/methods (sign-in off: <root>/methods-<operator>)
    QString sharedMethodsDir() const;   // <root>/methods
    QJsonObject methodSettings() const;
    // Applies a method's settings over the defaults (an empty object: the defaults). Instrument settings that differ
    // from those sent are sent now if connected and idle, else as soon as it is (before the next measurement).
    bool applyMethodSettings(const QJsonObject& settings, QString* error);
    // After an automatic sign-out the same user takes up where they left: every setting and the method's name, so
    // that their blank still counts (it is kept; only its own age limit applies).
    QJsonObject resumeState() const { return {{"settings", methodSettings()}, {"method", m_method}}; }
    bool resume(const QJsonObject& state, QString* error);
    QJsonObject pendingInstrumentSettings() const { return m_pendingInst; }
    // A signed-in user: the operator name in the files, and the user's own folder (<root>/<folder>/<date>)
    void setUser(const QString& name, const QString& folder) {
        if (folder != m_userFolder) {   // another user: the open table and calibration file are not theirs
            m_samples.clear();
            m_samplesFile.clear();
            m_cal = Calibration{};
            m_realWork.samples.clear();   // (the queue's names stay)
            m_realWork.samplesFile.clear();
            m_realWork.cal = Calibration{};
            m_userFolder = folder;
        }
        m_store.setFolderName(name, folder);
        m_settings.setCurrentOperator(name);
        emit changed();
    }
    QString sampleName() const { return m_sampleName; }
    void setSampleName(const QString& n);
    int nextNumber() const;
    BlankInfo blank() const { return m_blank; }
    // Leaving the simulator: its blank is dropped now, not only at the next connect (true: one was dropped).
    bool dropSimulatedBlank();
    // Leaving the simulator (not connected; the instrument menu): its blank, calibration, samples table and queue
    // statuses go, the instrument's come back, and the session forgets the simulated connection. Nothing if no
    // simulator was used last.
    void leaveSimulator();
    QString blankReason() const;   // "" if the blank is still good
    QString readBlankReason(const QVector<double>& nms) const;   // the same, for readings at these wavelengths
    // Why the blank does not fit a scan (nms empty) or readings, whatever its age ("": it fits, or was skipped).
    QString blankMisfits(const QVector<double>& nms) const;
    bool blankUsed() const;        // the last scan or reading was corrected with blank()
    QList<QJsonObject> today(bool allOperators = false) const;

    struct SeriesPoint { double t; QDateTime time; QVector<double> values; QString file; };   // file: the spectrum (full scans)
    struct Series {
        bool running = false, waitingToStart = false;
        SeriesSchedule schedule;
        int next = 0, points = 0, missed = 0, failures = 0;
        QVector<double> wavelengths;
        bool fullScan = false;
        bool continuous = false;   // as fast as possible: each point starts when the last is done
        bool untilStop = false;
        QString name, file, number;
        QString lastError;
        QDateTime retryAt;
        QVector<SeriesPoint> data;
        QDateTime started, ended;
    };
    const Series& series() const { return m_series; }

    struct CalPoint { QString name; double conc = NAN, a = NAN; QString file; bool use = true; QDateTime time; Spectrum spectrum; };
    struct Calibration {
        double nm = NAN, pathCm = 1.0;
        QString unit = "mM";
        bool throughZero = false, scan = false;   // scan: a full spectrum each time, else a reading at nm
        QVector<CalPoint> standards, unknowns;
        QString number, file;                     // calibration_NNN and its CSV (made with the first point)
        LineFit fit;
        bool simulated = false;                   // a point was measured with the simulator: its file is marked
        QString note(double a) const;             // concentrationNote() with the standards in use
    };
    const Calibration& calibration() const { return m_cal; }

    // Single wavelength: one row per sample, the mean of the readings over a set time
    struct SampleRow {
        QString name, file, blank;
        double nm = NAN, a = NAN, sd = NAN, seconds = NAN, conc = NAN, concSe = NAN, concCi95 = NAN;
        QString concNote;   // concentrationNote()
        int n = 0;
        QDateTime time;
        bool simulated = false;   // read with the simulator (the table's file is then marked SIMULATED)
    };
    const QVector<SampleRow>& samples() const { return m_samples; }
    // Opening saved files again (File > Open): shown as when they were measured. The opened file is never changed:
    // new rows, standards or unknowns make a new file in today's folder with everything shown. Not while busy.
    // Series are opened by the GUI (shown only).
    bool openSamples(const QString& path, QString* error);
    bool openCalibration(const QString& path, QString* error);
    QString samplesFile() const { return m_samplesFile; }
    QString concUnit() const { return m_cal.unit; }
    double seriesRate() const;   // points per second over the last points (NaN if fewer than 2)

    struct QueueItem { QString name; QString status = "waiting"; QString file; QString error; };
    const QVector<QueueItem>& queue() const { return m_queue; }
    bool queueRunning() const { return m_queueRunning; }

    // The instrument check (workflowcheck.cpp): noise and drift, wavelength (deuterium lines), dichromate
    struct Check {
        QString name;          // noise, wavelength, dichromate ("": none yet)
        QString phase;         // measuring, waiting (dichromate: the solution goes in), done, failed
        QString error;
        QJsonObject params;
        QJsonObject result;    // the history entry of the last finished check
        QJsonArray data;       // readings, or the line scans' points
        double prevScale = NAN;   // the simulator's time scale before the check
        QString connection;    // the connection it was started on (connectionKey), and whether simulated
        bool simulated = false;
        QString blankId;       // dichromate: the acid's blank, read before the solution
        bool stopped = false;  // Stop came while it ran (any step, also between the jobs)
        QString lamp;          // wavelength: what the line scans did to the lamps and that it was put back (Lambda)
    };
    const Check& check() const { return m_check; }
    QJsonObject checkJson() const;          // state.workflow.check: what is available here, the running check, last results

    struct Prompt { QString kind, text, sample; };
    Prompt prompt() const { return m_prompt; }
    bool hasPrompt() const { return !m_prompt.kind.isEmpty(); }

signals:
    void changed();                          // anything in state()
    void logged(const QJsonObject& entry);   // a new day-log entry (a measurement was saved)
    void seriesPoint();

private:
    // commands
    QJsonObject cmdMeasure(const QJsonObject& r);
    QJsonObject cmdBlank(const QJsonObject& r);
    QJsonObject cmdRead(const QJsonObject& r);
    QJsonObject cmdContinue(const QJsonObject& r = {});
    QJsonObject cmdCancel(bool all = false);
    QJsonObject cmdSkipBlank();
    QString connectionKey() const;
    QJsonObject cmdSeriesStart(const QJsonObject& r);
    QJsonObject cmdSampleRead(const QJsonObject& r);
    QJsonObject cmdSamples(const QString& cmd, const QJsonObject& r);
    QJsonObject samplesJson() const;
    bool writeSamplesCsv(const QString& path, QString* error) const;
    void concentrationFor(SampleRow* row) const;
    QJsonObject cmdSeriesStop();
    QJsonObject cmdSeriesChange(const QJsonObject& r);
    QJsonObject cmdQueueSet(const QJsonObject& r);
    QJsonObject cmdQueueRun(const QJsonObject& r);
    QJsonObject cmdPreset(const QJsonObject& r);
    QJsonObject cmdMethod(const QString& cmd, const QJsonObject& r);
    void sendPendingInstrumentSettings();
    QJsonObject cmdOperator(const QJsonObject& r);
    QJsonObject cmdSettings(const QJsonObject& r);
    QJsonObject cmdLogToday(const QJsonObject& r);
    QJsonObject cmdExportDay(const QJsonObject& r);
    QJsonObject seriesJson() const;
    QJsonObject queueJson() const;

    // procedures: a list of steps, each a Session command; a step that starts a job continues when it ends
    struct Step {
        std::function<QJsonObject()> start;
        std::function<bool(QString*)> done;   // after the job (or the immediate answer); false = failed
    };
    using EndFn = std::function<void(bool ok, const QString& error)>;
    bool runProcedure(const QString& name, QList<Step> steps, EndFn end, QString* error);
    void nextStep();
    void endProcedure(bool ok, const QString& error);
    void onJobFinished(const QString& job, bool ok, const QString& error);

    QString checkReady() const;   // "" or why nothing can be measured now
    bool isSimulated() const;
    QList<Step> simSample(bool in) const;
    bool startMeasure(const QString& name, const QString& logKind, EndFn end, QString* error,
                      QJsonObject extraSidecar = {});
    bool startBlank(const QString& blankName, EndFn end, QString* error);
    // A blank read at the wavelengths only (a few seconds; no scan): Lambda keeps the energy for A, the UV-2101PC zeroes
    bool startSampleRead(double nm, double seconds, const QString& name, int replace, EndFn end, QString* error);
    bool startReadBlank(const QVector<double>& nms, const QString& blankName, EndFn end, QString* error);
    bool startRead(const QVector<double>& nms, const QString& name, bool save, EndFn end, QString* error);
    QJsonObject sidecarBase(const QString& kind) const;
    QJsonObject logRow(const QString& kind, const QString& name, const QString& file) const;
    bool writeLog(QJsonObject row, QString* error);
    using ContinueFn = std::function<QJsonObject()>;
    void setPrompt(const QString& kind, const QString& text, const QString& sample, ContinueFn onContinue);
    // Runs `then` now if the blank is good; otherwise asks for the blank (prompt) and then for the sample.
    QJsonObject withBlank(const QString& reason, const QString& sample, bool prompt, const QString& blankName,
                          ContinueFn then, const QString& thenText, bool skippable = false,
                          const QVector<double>& readNms = {});
    void clearPrompt();

    // instrument check
    QJsonObject cmdCheck(const QString& cmd, const QJsonObject& r);
    QJsonObject checkAvailability() const;
    QList<Step> checkSimSteps(bool sampleIn, double dichromateMgL, bool fast) const;
    QString checkToAbsorbance();   // single beam energy: to A first ("" or why not)
    QList<Step> checkGuard(QList<Step> steps);   // each step refused, and each result failed, after Stop
    QString checkBusy() const;                   // checkReady, and no series, queue or open question
    void checkConnectionChanged();               // a check of the last connection is dropped
    bool startCheck(const QString& name, const QJsonObject& params, QList<Step> steps, QString* error);
    void finishCheck(bool ok, const QString& error);
    QJsonObject dichromateSample();
    Check m_check;

    // calibration
    QJsonObject cmdCalib(const QString& cmd, const QJsonObject& r);
    QJsonObject calibJson() const;
    QJsonObject measureCalPoint(const QString& name, bool standard, double conc, bool prompt, const QString& blankName,
                                bool simConc = false);
    void calPointDone(bool good, const QString& error, const QString& name, bool standard, double conc);
    void refitAndSaveCal();

    // series
    void beginSeries();
    void seriesPointDone(int slot, bool ok, const QString& error, const QVector<double>& values);
    void finishSeries(const QString& why);
    bool appendSeriesRow(const SeriesPoint& p);
    void tryReconnect(std::function<void(bool)> after);
    void endSeriesStart();
    bool m_seriesBlankPending = false;   // series_start asked for a blank that is not done yet

    // queue
    void promptQueueItem();

    Session* m_session;
    WorkflowSettings m_settings;
    DataStore m_store;
    QJsonObject m_pendingInst;   // instrument settings of a loaded method, not sent yet
    QString m_pendingInstKind;                       // the instrument m_pendingInst is for
    QJsonObject m_method;        // the method loaded: name, path, shared, settings
    std::function<QDateTime()> m_clock;
    QTimer* m_timer = nullptr;
    // the simulator's reaction during a series (wall-clock time constant; 0: none) and its start
    double m_reactionTauWall = 0;
    QDateTime m_reactionStart;
    bool m_reactionEnd = false;   // switch it off once the session is free
    void sendReaction();
    void endReactionIfFree();
    double m_retryDelayS = 10;

    QString m_sampleName = "sample";
    BlankInfo m_blank;
    QString m_lastKind;

    // procedure
    bool m_procActive = false;
    QString m_procName, m_expectJob;
    QList<Step> m_steps;
    Step m_current;
    EndFn m_procEnd;
    QString m_lastResultError;
    QJsonObject m_lastMeasurement;   // the log row of the last measurement

    Prompt m_prompt;
    ContinueFn m_onContinue;
    ContinueFn m_onSkip;
    bool m_idleAfterBlank = true;      // after a blank asked for by measure/read: back to idle ("Blank done")               // blank prompt before a scan: "Scan without a blank"
    QString m_blankSkipped;            // why a blank was asked for, when the operator scanned without one
    QVector<double> m_lastValues;    // A at the wavelengths of the last reading
    Spectrum m_lastSpectrum;         // the last measured spectrum
    bool m_needReconnect = false;
    QString m_blankOverride;          // the blank's name, as typed when answering the prompt

    Series m_series;
    QVector<SampleRow> m_samples;
    QString m_samplesFile;
    QString m_userFolder;                             // setUser(): whose table and calibration these are
    Calibration m_cal;
    QVector<QueueItem> m_queue;
    bool m_queueRunning = false;
    QVector<double> m_queueNms;   // queue_run nm=: readings at these wavelengths instead of scans
    int m_queueIndex = -1;

    // The simulator's work and the instrument's are kept apart: entering the simulator puts the instrument's
    // calibration, samples table and queue aside (the queue's names go on, with fresh statuses); leaving it brings them
    // back and the simulator's are dropped. Decided at each connect (and by leaveSimulator).
    struct WorkState { QVector<SampleRow> samples; QString samplesFile; Calibration cal; QVector<QueueItem> queue; };
    WorkState m_realWork;     // the instrument's, while the simulator works
    bool m_workSim = false;   // the work shown was made with the simulator
    void crossSimulation(bool sim);
    // The blank's name offered next: the simulator's own is never kept in the settings (it would come back on the instrument)
    QString m_simBlankName;
    QString defaultBlankName() const;
    void rememberBlankName(const QString& name);
};

}  // namespace uvvis
