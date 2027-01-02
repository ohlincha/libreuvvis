#pragma once
// The main window, built for drive-by use: type a sample name, press Measure. Everything is autosaved and logged
// ("Today"). A blank is asked for when needed. Time series and a sample queue are the other two modes.
//
// Every action goes through Session::handle() with the same JSON an agent would send (the Workflow is the
// Session's extension), so the operator and an agent over the local API drive one session and see the same state.
#include "core/api.h"
#include "core/session.h"
#include "core/users.h"
#include "core/usage.h"
#include "core/workflow.h"

#include <QJsonObject>
#include <QDialog>
#include <QHash>
#include <QPointer>
#include <QDateTime>
#include <QElapsedTimer>
#include <QMainWindow>
#include <memory>

class QButtonGroup;
class QComboBox;
class InstrumentMenu;
class QDockWidget;
class QDoubleSpinBox;
class QFrame;
class QLabel;
class QLineEdit;
class QSpinBox;
class QRadioButton;
class QTimeEdit;
class QComboBox;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QStackedWidget;
class QTableWidget;
class QVBoxLayout;
class Dot;
class PlotWidget;
class SeriesPlot;

class QDialog;
class QMenu;
class LoginPage;
class QTimer;
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    void openPath(const QString& path) { openFiles({path}); }   // File > Open, and a file named on the command line
    MainWindow(const QString& serverName, const QString& settingsFile = {}, const QString& dataRoot = {},
               QWidget* parent = nullptr);
    ~MainWindow() override;
    uvvis::Session* session() { return &m_session; }
    uvvis::Workflow* workflow() { return m_wf.get(); }
    void setMode(int mode);   // 0 single, 1 time series, 2 queue
    void setReadWl(bool wl);
    void applyReadWl();
    // Screenshots and demos: connect to a simulator, measure a blank and a few samples, then show `mode`.
    void runDemo(const QString& kind, const QString& mode);
    void setTheme(const QString& name, bool save);   // "light", "dark" or "system"; applied at once
    QJsonObject logContext();   // for the troubleshooting log: screens, operator, folders, settings file
    void reportProblem();       // Help > Report a problem: one .zip with the logs, the settings and a note
    // Users (Settings: Sign-in and usage log, on by default): the sign-in page, the user chip, auto sign-out
    void signIn(const uvvis::User& user);
    bool signInBySlug(const QString& slug);   // screenshots and tests (LIBREUVVIS_SHOT_USER)
    void signOut(const QString& how);         // "signed out", "auto sign-out", "program closed"
    void openUsageLog();
    class WindowCommands* commands() const { return m_commands; }
    bool eventFilter(QObject* o, QEvent* e) override;

    // The instrument menu's Simulator: why it (or the instrument) cannot be chosen now, "" when it can; back from the
    // simulator to the instrument chosen before (refused and said while something runs); what quitting would stop.
    QString changeRefusal() const;
    void leaveSimulator();
    QString quitQuestion() const;
    // Quit without the question (a screenshot run, LIBREUVVIS_SHOT): what runs stops as after Yes.
    void quitWithoutAsking();

private:
    friend class WindowCommands;
    friend class TestWindow;   // (a scan in progress drawn without an instrument)
    class WindowCommands* m_commands = nullptr;   // the window driven from outside
    void nameControls();
    int m_errorCount = 0;                         // messages that refused something
    bool m_quitNoQuestion = false;                // quitWithoutAsking(): closeEvent does not ask

protected:
    void closeEvent(QCloseEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    QWidget* buildHeader();
    QWidget* buildPanel();
    QWidget* buildRun();
    QWidget* buildMain();
    QWidget* buildModes();
    QWidget* buildModePanel();
    void setModePanelHidden(bool hidden);
    QWidget *m_modeExpanded = nullptr, *m_modeStrip = nullptr;
    QVBoxLayout* m_modeList = nullptr;
    QList<QPushButton*> m_stripButtons;
    QList<class QAction*> m_modeActions;
    class QAction* m_hideModePanel = nullptr;
    QWidget* m_modeBox = nullptr;
    QWidget* buildSinglePage();
    QWidget* buildSeriesPage();
    QWidget* buildQueuePage();
    QWidget* buildCalibPage();
    void refreshCalib();
    void buildMenus();

    QJsonObject run(QJsonObject request, bool showError = true);
    void checkInstrument();   // Instrument ▸ Check instrument…
    void message(const QString& text, bool error = false);
    void refresh();          // header and controls from the session and workflow state
    void refreshToday();
    void refreshQueue();
    void refreshSeries(bool force = false);
    void updateView();                 // which plots show (mode, series kind, tabs, split view)
    bool seriesIsScan() const;
    bool shownSeriesIsScan() const;
    void openAnyFile(const QString& path, const uvvis::CsvChoices& choices = {});
    void openFiles(const QStringList& files);   // the questions (decimal commas, unit) first, one unit for all
    int ask(const uvvis::OpenQuestion& q);       // the button chosen, -1: cancelled
    void showOpened(const QList<uvvis::Spectrum>& v, const QString& path, const QStringList& notes);
    void showSingle(int i, bool on);   // Spectra: spectrum i of m_singles on the plot or not
    void fillSpectraMenu();
    void clearShown();   // nothing on the plot (Clear; Spectra with none ticked)
    QPushButton* m_spectraBtn = nullptr;
    QMenu* m_spectraMenu = nullptr;
    void showHelp(const QString& page, const QString& title);
    QHash<QString, QPointer<QDialog>> m_help;
    QString m_pendingOpen;   // a file to open once someone has signed in
    void openSeriesFile(const QString& path, const QString& name);
    void refreshAtPlot();
    void showCalSpectra();
    bool readsOneWavelength() const;   // Measure reads at one wavelength: no scan range         // the series shown takes whole spectra
    void addPick(double nm);
    void clearPicks();           // a wavelength clicked on the series spectra
    QColor pickColour(int i) const;
    void loadSeriesSpectra();
    void saveTimeCsv();
    void fillRecentMenu(class QMenu* menu);
    void openRow(const QJsonObject& row);
    void onSpectrum();
    void onLogged(const QJsonObject& row);
    void onLog();
    void onBigButton();
    void onEnter();
    void connectDialog();
    void askVwrNumber();
    void offerInitialise();                    // UV-2101PC not initialised: the operator decides
    void askInstrument(const QString& err, bool reconnect);   // VWR: a start-up question, No or Cancel
    bool m_askOpen = false;
    QString m_askShown;                        // the question last shown (status error), until it is gone
    void refreshInit(const QJsonObject& st);   // the Photometer On progress dialog
    QString simModule();                       // the simulated Lambda's detector module: "2d" or "sphere"
    bool m_askVwrNumber = false;               // VWR: ask the front number after this connect (window's dialog)
    bool m_simCold = false;                    // simulator: a photometer that is not initialised
    class QDialog* m_initDlg = nullptr;
    QLabel *m_initHead = nullptr, *m_initSteps = nullptr, *m_initLeft = nullptr;
    class QProgressBar* m_initBar = nullptr;
    QPushButton* m_initClose = nullptr;
    bool m_initShown = false;
    bool m_demoInit = false;   // demo "init": answer the offer with Initialise
    void showFile(const QString& path, const QString& kind);
    void showSpectrum(uvvis::Spectrum s, const QString& path, const QString& kind);
    void setReadout(const QString& text);
    void updateReadout();
    void updateRatio();
    void applyCustomParams();
    void pasteQueue();
    void instrumentSettings();
    void lampMenu();
    void fillLampMenu(class QMenu* menu);

    uvvis::Session m_session;
    std::unique_ptr<uvvis::Workflow> m_wf;
    QPointer<class CheckDialog> m_checkDialog;
    uvvis::ApiServer m_api;
    QString m_serverInfo;
    qint64 m_logSeq = 0;
    int m_mode = 0;
    QString m_kind = "lambda750";   // the selected instrument (before connecting)

    // header
    Dot* m_dot = nullptr;
    QWidget* m_lampBox = nullptr;
    QLabel *m_pillName = nullptr, *m_pillModel = nullptr, *m_lamps = nullptr, *m_blankLabel = nullptr,
           *m_saving = nullptr;
    QComboBox* m_operator = nullptr;
    InstrumentMenu* m_instSelect = nullptr;   // an instrument, or the simulator
    QAction* m_reconnect = nullptr;
    QString m_lastConnected;             // the menu entry last connected
    bool m_switching = false;            // the menu's choice is being carried out
    bool m_leaveQueued = false;          // leaving a simulator that has gone, at the next turn of the event loop
    bool m_simGoneInRun = false;         // the simulator was disconnected while a series or queue held it
    bool m_disconnectWhenIdle = false;   // Disconnect during a measurement
    QPushButton* m_connectBtn = nullptr;
    void fillInstSelect();
    void onConnectButton();
    bool onInstrumentChosen(const QString& to);

    // main column
    QFrame* m_sampleBox = nullptr;
    QLineEdit* m_sample = nullptr;
    QLabel* m_sampleNo = nullptr;
    QPushButton* m_measure = nullptr;
    QPushButton* m_stop = nullptr;
    QList<QPushButton*> m_presetChips;
    QPushButton *m_newBlank = nullptr, *m_autoZero = nullptr;
    QAction* m_autoZeroAct = nullptr;
    QDoubleSpinBox *m_start = nullptr, *m_end = nullptr, *m_step = nullptr, *m_slit = nullptr, *m_resp = nullptr;
    QComboBox *m_speed = nullptr, *m_stepBox = nullptr, *m_slitBox = nullptr, *m_avgBox = nullptr;
    QComboBox* m_ordinate = nullptr;   // A, %T, %R, E1, E2 (instruments that offer them)
    QLabel* m_estimate = nullptr;
    QLabel* m_scanHead = nullptr;
    class QFormLayout* m_form = nullptr;
    QString m_capsKind;   // the instrument the step/slit/speed lists were filled for
    QLabel* m_paramNote = nullptr;
    QList<QPushButton*> m_modeButtons;
    QFrame* m_prompt = nullptr;
    QLabel* m_promptText = nullptr;
    QLineEdit* m_promptBlank = nullptr;
    QPushButton* m_promptGo = nullptr;
    QPushButton* m_promptSkip = nullptr;
    QLabel* m_promptBlankLabel = nullptr;
    QWidget* m_scanBox = nullptr;                 // scan settings, shown in the left panel
    QPlainTextEdit* m_activity = nullptr;
    QLabel* m_tick = nullptr;
    QPushButton* m_readBtn = nullptr;          // live scan line: nm, A, points, time left
    QElapsedTimer m_tickClock;
    QString m_tickJob, m_tickPhase;
    QElapsedTimer m_tickPhaseClock;    // how long the current phase (0 %T calibration, moving, scanning) has run
    double m_tickFirstS = NAN;         // when the first point arrived (s into the job), and how many had
    int m_tickFirstDone = 0;
    double m_tickEstimate = 0;         // bottom strip: what the program is doing, in words
    qint64 m_actSeq = 0;
    void onActivity();
    QPushButton *m_unitA = nullptr, *m_unitT = nullptr;   // the y axis: A or %T (display only)   // "Scan without a blank"
    bool m_doorOpen = false;               // the instrument reports its sample compartment open: nothing can be measured
    QLabel* m_doorBanner = nullptr;
    QWidget* m_simBox = nullptr;           // left panel: which instrument the simulator is
    QComboBox *m_sampleCell = nullptr, *m_blankCell = nullptr;   // the cell changer
    QWidget* m_cellRow = nullptr;
    QComboBox* m_simKind = nullptr;
    QAction *m_lampsAct = nullptr, *m_rawAct = nullptr, *m_simSphere = nullptr, *m_simDoor = nullptr, *m_simColdAct = nullptr;
    QString simKind() const;               // the simulated instrument chosen last
    void selectInstrument(const QString& kind);   // GBC 920: its settings shown (and the others' again) before connecting
    void showChanged(const QJsonObject& response);
    QLabel* m_simBanner = nullptr;         // header: SIMULATOR / DRY RUN, never mistaken for the instrument
    QLabel* m_message = nullptr;
    QProgressBar* m_progress = nullptr;
    QStackedWidget* m_modePages = nullptr;
    // calibration
    class QDoubleSpinBox *m_calNm = nullptr, *m_calPath = nullptr;
    QComboBox *m_calUnit = nullptr, *m_calBy = nullptr;
    class QCheckBox* m_calZero = nullptr;
    QTableWidget *m_calStd = nullptr, *m_calUnk = nullptr;
    QLineEdit* m_calConc = nullptr;
    QLabel *m_calFit = nullptr, *m_calConcUnit = nullptr;
    QPushButton* m_calLmax = nullptr;
    class CalibrationPlot* m_calPlot = nullptr;
    class QTabBar* m_calTabs = nullptr;
    bool m_calSync = false;
    QWidget *m_tabRow = nullptr, *m_timeBox = nullptr;
    class QTabBar* m_viewTabs = nullptr;
    class QSplitter* m_split = nullptr;
    QLabel *m_pickHint = nullptr, *m_timeTitle = nullptr;
    QPushButton* m_splitBtn = nullptr;
    QVector<double> m_picks;                     // wavelengths followed over time (series of spectra)
    QVector<uvvis::Spectrum> m_seriesSpec;       // the series' spectra, in order
    QVector<double> m_timeT;                     // what the time plot shows (for Save as CSV)
    QVector<QVector<double>> m_timeV;
    QStringList m_timeLabels;
    QString m_timeName;
    QPushButton* m_timeSave = nullptr;
    int m_liveOverlayN = -1;   // series spectra in the overlay while a scan is drawn live (-1: not set up)
    bool m_loadedSeries = false, m_loadedScan = false;   // a finished series opened from Recent
    QVector<uvvis::Workflow::SeriesPoint> m_loadedPoints;
    QVector<double> m_loadedWavelengths;
    QString m_loadedName;

    // single
    QLabel *m_lastName = nullptr, *m_readout = nullptr;
    PlotWidget* m_plot = nullptr;
    class ColourWheel* m_wheel = nullptr;
    QFrame* m_ratioPanel = nullptr;
    QLineEdit* m_ratioNm = nullptr;
    QLabel* m_ratioResult = nullptr;
    uvvis::Spectrum m_current, m_previous;
    QJsonObject m_currentRow;

    // series
    QDoubleSpinBox* m_everyN = nullptr;
    QSpinBox* m_forN = nullptr;
    QLabel* m_seriesWarn = nullptr;   // the interval is shorter than a point takes
    void restoreSeriesForm();
    QComboBox *m_everyUnit = nullptr, *m_forUnit = nullptr;
    QRadioButton *m_whatScan = nullptr, *m_whatWl = nullptr;
    QWidget *m_stepPair = nullptr, *m_stepSlitRow = nullptr;
    QPushButton *m_calRemove = nullptr, *m_calNew = nullptr;
    QLabel* m_calNext = nullptr;
    QLabel *m_slitTag = nullptr, *m_stepSlitLabel = nullptr;
    QCheckBox* m_whenAt = nullptr;   // a delayed start; unticked: Start series starts it
    QLineEdit* m_wavelengths = nullptr;
    QTimeEdit* m_atTime = nullptr;
    QLabel* m_seriesSummary = nullptr;
    QWidget* m_seriesForm = nullptr;
    // Single wavelength (mode 4): samples, each read for a set time; a table of mean A, SD, n
    static constexpr int kModeSingleWl = 4;
    bool isSeriesMode() const { return m_mode == 1; }
    QWidget* buildSingleWlPage();
    QWidget* buildSamplesBox();
    void refreshSamples(bool force = false);
    void setSamplesOpen(bool open);
    void showSingles(const uvvis::Spectrum* live = nullptr);
    void applyPlotStyle();
    class PlotStyleBar* m_styleBar = nullptr;
    QVector<uvvis::Spectrum> m_singles;   // Spectrum mode: shown until Clear
    static constexpr int kMaxSingles = 100;
    void updateSamplesToggle();
    QJsonObject blankRequest() const;   // New blank: read at the wavelength(s) in Single wavelength and Series readings
    QDoubleSpinBox *m_swNm = nullptr, *m_swSeconds = nullptr;
    QWidget* m_samplesBox = nullptr;
    SeriesPlot* m_samplesPlot = nullptr;
    SeriesPlot* m_atPlot = nullptr;
    QLabel* m_samplesTitle = nullptr;
    QSplitter* m_samplesSplit = nullptr;
    QWidget* m_samplesTableBox = nullptr;
    QPushButton* m_samplesToggle = nullptr;
    QTableWidget* m_samplesTable = nullptr;
    QPushButton *m_samplesRepeat = nullptr, *m_samplesDelete = nullptr;
    QString m_samplesKey;
    QLayout *m_rangeRow = nullptr, *m_presetRow = nullptr;
    QLabel *m_swValue = nullptr, *m_swInfo = nullptr;
    QLineEdit* m_calPlan = nullptr;   // the standards' concentrations, planned
    QWidget* m_wheelBox = nullptr;
    void updateSeriesSummary();
    void updateWheel();
    QWidget *m_wlForm = nullptr, *m_calNmRow = nullptr;   // the wavelength rows of the spectral settings (right)
    QWidget *m_calResults = nullptr, *m_seriesResults = nullptr, *m_swResults = nullptr;   // under the plot
    class QFormLayout* m_seriesProg = nullptr;
    QLabel *m_spPoints = nullptr, *m_spNext = nullptr, *m_spEnds = nullptr, *m_spFile = nullptr;
    QLabel* m_modeHead = nullptr;               // the mode's name over its settings (right panel)
    class QVBoxLayout* m_modePanelLayout = nullptr;
    QLabel *m_seriesStatus = nullptr, *m_seriesTiming = nullptr, *m_seriesLegend = nullptr;
    SeriesPlot* m_seriesPlot = nullptr;
    int m_seriesShownPoints = -1;

    // queue
    QTableWidget* m_queue = nullptr;
    QLabel* m_queueHint = nullptr;
    QPushButton *m_queueRemove = nullptr, *m_queueClear = nullptr, *m_clearBtn = nullptr;
    QPushButton *m_whatSpec = nullptr, *m_whatOneWl = nullptr;   // right panel: Spectrum / Single wavelength
    bool m_readWl = false;
    bool m_queueSync = false;

    // today
    QString m_todayKey;

    QPlainTextEdit* m_log = nullptr;
    QDockWidget* m_logDock = nullptr;
    bool m_logHideIdle = true;

    // methods (as in LibreIR): Defaults, the user's, then the shared ones; Load… and Save as…
    QComboBox* m_methodBox = nullptr;
    void refreshMethods();
    void syncMethodBox();
    void saveMethodDialog();
    void loadMethod(const QJsonObject& request);   // method_load / method_defaults, then the widgets follow
    void reloadModeWidgets();                      // the modes' set-up after a method was loaded

    // users
    void applySignInSetting();   // after start and Settings: the sign-in page, or the operator box as before
    void updateForUser();
    void idleTick();
    void autoSignOut();
    bool signInOn() const;
    QStackedWidget* m_stack = nullptr;
    QWidget* m_main = nullptr;
    LoginPage* m_login = nullptr;
    uvvis::UsageRecorder* m_recorder = nullptr;
    uvvis::User m_user;
    bool m_signedIn = false;
    QString m_resumeSlug;       // the user signed out automatically, and their settings (Workflow::resumeState)
    QJsonObject m_resumeState;
    QPushButton* m_userChip = nullptr;
    QMenu* m_userMenu = nullptr;
    QList<QMenu*> m_userMenus;      // hidden on the sign-in page
    QAction* m_usageAction = nullptr;
    QTimer* m_idleTimer = nullptr;
    QDateTime m_lastInput;
    QDialog* m_warn = nullptr;
    QLabel* m_warnText = nullptr;
    QString m_demoKind, m_demoMode;   // a demo waiting for a sign-in
};
