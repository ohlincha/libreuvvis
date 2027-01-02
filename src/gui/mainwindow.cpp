#include "gui/mainwindow.h"
#include "gui/checkdialog.h"
#include "gui/windowcommands.h"
#include "core/gbc920.h"
#include "core/vwr.h"
#include "core/openfile.h"

#include "gui/dialogs.h"
#include "gui/instrumentmenu.h"
#include "gui/loginpage.h"
#include "gui/usagewindow.h"
#include "gui/plotwidget.h"
#include "gui/plotstylebar.h"
#include "gui/colourwheel.h"
#include "gui/theme.h"
#include "gui/widgets.h"

#include "core/applog.h"
#include "core/methods.h"
#include "core/zipwriter.h"

#include <QApplication>
#include <QResizeEvent>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QInputDialog>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <functional>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QScopedValueRollback>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QJsonDocument>
#include <memory>
#include <QPointer>
#include <QTextBrowser>
#include <QSpinBox>
#include <QTimeEdit>
#include <QButtonGroup>
#include <QFormLayout>
#include <QActionGroup>
#include <QCheckBox>
#include <QScrollArea>
#include <QScreen>
#include <QSysInfo>
#include <QSplitter>
#include <thread>
#include <chrono>
#include <QTabBar>
#include <QShortcut>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTextStream>
#include <QTimer>
#include <QUrl>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <cmath>

using namespace uvvis;

// ---------------------------------------------------------------- small helpers

// A mouse wheel over a list or number field in a scrolling panel scrolls the panel; it changes the field only once
// the field has been clicked (otherwise scrolling past the speed list changed the speed and called for a new blank).
// Calls a function on a widget's resize and layout changes.
class ResizeHook : public QObject {
public:
    ResizeHook(QObject* parent, std::function<void()> f) : QObject(parent), m_f(std::move(f)) {}
    bool eventFilter(QObject*, QEvent* e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest)
            QMetaObject::invokeMethod(this, m_f, Qt::QueuedConnection);
        return false;
    }
private:
    std::function<void()> m_f;
};

class WheelGuard : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject* o, QEvent* e) override {
        if (e->type() != QEvent::Wheel) return false;
        auto* w = qobject_cast<QWidget*>(o);
        if (!w || w->hasFocus()) return false;
        for (QWidget* p = w->parentWidget(); p; p = p->parentWidget())
            if (auto* a = qobject_cast<QScrollArea*>(p)) {
                QCoreApplication::sendEvent(a->viewport(), e);
                return true;
            }
        return true;
    }
};

static QIcon measureIcon() {
    QPixmap pm(44, 44);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::current().onAccent, 4.8));
    p.drawEllipse(QRectF(4, 4, 36, 36));
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::current().onAccent);
    p.drawEllipse(QRectF(14, 14, 16, 16));
    return QIcon(pm);
}

static QLabel* label(const QString& text, const char* role = nullptr) {
    auto* l = new QLabel(text);
    if (role) l->setProperty("role", role);
    return l;
}

static QPushButton* chip(const QString& text) {
    auto* b = new QPushButton(text);
    b->setProperty("chip", true);
    b->setCheckable(true);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

static QPushButton* ghost(const QString& text) {
    auto* b = new QPushButton(text);
    b->setProperty("ghost", true);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

static QFrame* card() {
    auto* f = new QFrame;
    f->setProperty("card", true);
    return f;
}

static void repolish(QWidget* w) {
    w->style()->unpolish(w);
    w->style()->polish(w);
}

static QString esc(const QString& s) { return s.toHtmlEscaped(); }

// a cell editor of the table has the focus
static bool queueEditing(QWidget* table) {
    QWidget* f = QApplication::focusWidget();
    return f && f != table && table->isAncestorOf(f);
}

static QString instrumentModel(const QString& kind) {
    return kind == "lambda750" ? QStringLiteral("PerkinElmer Lambda 750")
           : kind == "uv2101pc" ? QStringLiteral("Shimadzu UV-2101PC")
           : kind == "gbc920" ? QStringLiteral("GBC UV/VIS 920") : kind == "uv3100pc" ? QStringLiteral("VWR UV-3100PC") : kind;
}

// the instrument switch in the header: short, unless a name was set in Settings
static QString chipName(const QString& nick, const QString& kind) {
    if (nick != instrumentModel(kind)) return nick;
    return kind == "lambda750" ? QStringLiteral("Lambda 750") : kind == "uv2101pc" ? QStringLiteral("UV-2101PC")
           : kind == "uv3100pc" ? QStringLiteral("UV-3100PC") : nick;
}

static QString ago(const QDateTime& t, const QDateTime& now) {
    const qint64 s = t.secsTo(now);
    if (s < 60) return QStringLiteral("just now");
    if (s < 3600) return QStringLiteral("%1 min ago").arg(s / 60);
    return QStringLiteral("%1 h %2 min ago").arg(s / 3600).arg((s % 3600) / 60, 2, 10, QChar('0'));
}

// The queue's status column: a rounded badge
class BadgeDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
        const Theme& t = Theme::current();
        const QString s = idx.data().toString();
        QColor bg = t.border2, fg("#C3CAD2");
        if (s == "done") { bg = QColor(t.green.red(), t.green.green(), t.green.blue(), 34); fg = QColor("#7FDDB0"); }
        else if (s.startsWith("insert") || s == "measuring") { bg = QColor(t.accent.red(), t.accent.green(), t.accent.blue(), 34); fg = t.accentHover; }
        else if (s.startsWith("failed")) { bg = QColor(229, 72, 77, 40); fg = QColor("#FF9A9E"); }
        else if (s == "skipped") { bg = t.border; fg = t.faint; }
        if (t.name == "light" && s == "waiting") fg = t.muted;
        p->save();
        p->setPen(QPen(t.border, 1));
        p->drawLine(opt.rect.bottomLeft(), opt.rect.bottomRight());
        p->setRenderHint(QPainter::Antialiasing);
        QFont f = Theme::ui(13);
        p->setFont(f);
        QString text = s;
        const int maxw = opt.rect.width() - 8;
        text = p->fontMetrics().elidedText(text, Qt::ElideRight, maxw - 20);
        const int w = p->fontMetrics().horizontalAdvance(text) + 20;
        QRectF r(opt.rect.right() - w - 4, opt.rect.center().y() - 13, w, 26);
        p->setPen(Qt::NoPen);
        p->setBrush(bg);
        p->drawRoundedRect(r, 13, 13);
        p->setPen(fg);
        p->drawText(r, Qt::AlignCenter, text);
        p->restore();
    }
};

// ---------------------------------------------------------------- construction

MainWindow::MainWindow(const QString& serverName, const QString& settingsFile, const QString& dataRoot, QWidget* parent)
    : QMainWindow(parent),
      m_wf(std::make_unique<Workflow>(&m_session, settingsFile, dataRoot)),
      m_api(&m_session) {
    setWindowTitle("LibreUVVis");
    QIcon icon(":/icon.png");
    icon.addFile(":/icon-small.png", QSize(64, 64));
    setWindowIcon(icon);
    m_session.setLogDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/logs");
    m_session.setSimTimeScale(0.1);   // the simulator runs 10x faster than the instrument (a scan in seconds)
    // No question before connecting (the operator asked): pressing Connect is the operator's OK, so the window's
    // own connect requests carry yes=true. Remote clients still need yes=true themselves (LibreUVVisCLI).
    m_session.setApprovedPorts(m_wf->settings().value("gui/approved_ports").toStringList());
    connect(&m_session, &Session::jobFinished, this, [this](const QString& job, bool ok, const QString& error) {
        if (job == "connect" && ok) m_wf->settings().setValue("gui/approved_ports", m_session.approvedPorts());
        if (job == "connect" && ok && m_askVwrNumber) QTimer::singleShot(0, this, [this] { askVwrNumber(); });
        // (kept when the connect stopped at a start-up question: the No connects again, and that link still asks)
        if (job == "connect" && (ok || !error.startsWith(QLatin1String(vwr::kQuestion)))) m_askVwrNumber = false;
    });
    QString e;
    m_serverInfo = m_api.listen(serverName, &e) ? "Agent API: " + serverName : "Agent API off: " + e;
    m_kind = m_wf->settings().value("gui/last_instrument", "lambda750").toString();

    auto* root = new QWidget;
    root->setObjectName("root");
    auto* v = new QVBoxLayout(root);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    const auto part = [](QWidget* w, const char* name) { w->setProperty("commandPage", name); return w; };   // for WindowCommands
    v->addWidget(part(buildHeader(), "top"));
    auto* body = new QHBoxLayout;
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    m_modeBox = buildModes();   // shown in the mode panel on the left (buildModePanel)
    body->addWidget(part(buildModePanel(), "left"));
    body->addWidget(part(buildMain(), "main"), 1);
    body->addWidget(part(buildPanel(), "panel"));
    v->addLayout(body, 1);
    // what the program is doing, in words (as LibreRaman): the instrument can be slow to start a scan
    m_activity = new QPlainTextEdit;
    m_activity->setObjectName("activity");
    m_activity->setReadOnly(true);
    m_activity->setMaximumBlockCount(500);
    m_activity->setFixedHeight(3 * m_activity->fontMetrics().lineSpacing() + 14);
    m_activity->setToolTip("What LibreUVVis is doing.");
    // while a scan runs: where it is, live (wavelength, absorbance, points, time left)
    m_tick = new QLabel;
    m_tick->setObjectName("tick");
    m_tick->setProperty("role", "mono");
    m_tick->setContentsMargins(8, 4, 8, 4);
    m_tick->setVisible(false);
    v->addWidget(m_tick);
    v->addWidget(m_activity);
    m_main = root;
    m_login = new LoginPage;
    part(m_login, "signin");
    m_stack = new QStackedWidget;
    m_stack->addWidget(m_login);
    m_stack->addWidget(m_main);
    setCentralWidget(m_stack);
    m_recorder = new UsageRecorder(&m_session, m_wf.get(), this);
    m_recorder->setTrafficDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/logs");
    connect(m_login, &LoginPage::signIn, this, &MainWindow::signIn);
    buildMenus();
    // auto sign-out (as in LibreIR): any input in the program is activity, and so is a running measurement
    m_lastInput = QDateTime::currentDateTime();
    qApp->installEventFilter(this);
    m_idleTimer = new QTimer(this);
    connect(m_idleTimer, &QTimer::timeout, this, &MainWindow::idleTick);
    m_idleTimer->start(1000);
    m_warn = new QDialog(this);
    m_warn->setWindowTitle("Sign out");
    m_warn->setModal(true);
    {
        auto* wv = new QVBoxLayout(m_warn);
        wv->setContentsMargins(24, 20, 24, 20);
        wv->setSpacing(14);
        m_warnText = label("", "title");
        wv->addWidget(m_warnText);
        auto* stay = new QPushButton("Stay signed in");
        stay->setProperty("primary", true);
        stay->setCursor(Qt::PointingHandCursor);
        connect(stay, &QPushButton::clicked, m_warn, &QDialog::accept);
        wv->addWidget(stay);
        connect(m_warn, &QDialog::finished, this, [this] { m_lastInput = QDateTime::currentDateTime(); });
    }

    connect(&m_session, &Session::stateChanged, this, &MainWindow::refresh);
    connect(&m_session, &Session::spectrumChanged, this, &MainWindow::onSpectrum);
    connect(&m_session, &Session::opened, this, [this] {   // the open command from outside: shown as File > Open shows it
        QString path;
        QStringList notes;
        const QList<Spectrum> v = m_session.openedSpectra(&path, &notes);
        showOpened(v, path, notes);
    }, Qt::QueuedConnection);
    connect(&m_session, &Session::jobFinished, this, [this](const QString& job, bool ok, const QString& err) {
        if (!ok && job == "connect" && err.startsWith(kNotInitialised)) {
            QTimer::singleShot(0, this, [this] { offerInitialise(); });
            return;
        }
        if (!ok && err.startsWith(QLatin1String(vwr::kQuestion))) {   // VWR: a question of the instrument
            askInstrument(err, job == "connect");
            return;
        }
        if (ok && job == "connect" && m_session.needsInit()) QTimer::singleShot(0, this, [this] { offerInitialise(); });
        if (!ok && job == "connect" && m_initShown) return;   // the init dialog says what failed
        if (!ok && job == "connect")
            QMessageBox::warning(this, "Connection failed", err);
        else if (!ok)
            message(job + " failed: " + err, true);
    });
    connect(m_wf.get(), &Workflow::changed, this, &MainWindow::refresh);
    connect(m_wf.get(), &Workflow::changed, this, [this] {
        if (m_mode == 3) refreshCalib();
        if (m_mode == kModeSingleWl) refreshSamples();
    });
    connect(m_wf.get(), &Workflow::logged, this, &MainWindow::onLogged);
    connect(m_wf.get(), &Workflow::seriesPoint, this, [this] { refreshSeries(); });
    auto* t = new QTimer(this);   // traffic log, "N min ago", countdowns
    connect(t, &QTimer::timeout, this, &MainWindow::onLog);
    connect(t, &QTimer::timeout, this, &MainWindow::onActivity);
    t->start(300);
    auto* slow = new QTimer(this);
    connect(slow, &QTimer::timeout, this, [this] {
        refresh();
        if (m_todayKey != m_wf->currentFolder()) refreshToday();
    });
    slow->start(1000);

    for (int key : {int(Qt::Key_Return), int(Qt::Key_Enter)}) {
        auto* sc = new QShortcut(QKeySequence(key), this);
        connect(sc, &QShortcut::activated, this, &MainWindow::onEnter);
    }
    statusBar()->addWidget(m_saving);
    auto* wheelGuard = new WheelGuard(this);
    QList<QWidget*> fields = m_modeExpanded->findChildren<QWidget*>();
    for (QScrollArea* a : findChildren<QScrollArea*>())
        if (a->widget()) fields += a->widget()->findChildren<QWidget*>();
    for (QWidget* f : fields)
            if (qobject_cast<QComboBox*>(f) || qobject_cast<QAbstractSpinBox*>(f) || qobject_cast<QTimeEdit*>(f)) {
                f->setFocusPolicy(Qt::StrongFocus);
                f->installEventFilter(wheelGuard);
            }
    resize(1440, 860);
    setModePanelHidden(m_wf->settings().value("gui/mode_panel_hidden", false).toBool());
    setMode(0);
    m_sample->setFocus();
    refreshToday();
    refresh();
    applySignInSetting();
    refreshMethods();
    selectInstrument(m_kind);
    nameControls();
    m_commands = new WindowCommands(this);
    m_api.setWindow([this](const QJsonObject& q, const std::function<void(const QJsonObject&)>& reply) {
        if (!WindowCommands::isGeneral(q["cmd"].toString().toLower())) return false;
        m_commands->run(q, reply);
        return true;
    });
}

MainWindow::~MainWindow() {
    qApp->removeEventFilter(this);
    m_recorder->signOut("program closed");
    delete m_recorder;   // before the session and the workflow it follows
    m_recorder = nullptr;
    m_session.setExtension(nullptr);
}

QWidget* MainWindow::buildHeader() {
    // One line: who and what is connected, the lamps, the blank, the operator, the instrument switch.
    auto* h = new QFrame;
    h->setObjectName("header");
    auto* row = new QHBoxLayout(h);
    row->setContentsMargins(16, 6, 16, 6);
    row->setSpacing(14);

    auto* brand = new QWidget;
    auto* bl = new QHBoxLayout(brand);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(10);
    bl->addWidget(new LogoMark);
    bl->addWidget(label("LibreUVVis", "brand"));
    row->addWidget(brand);

    // connect bar: the instrument, Connect/Disconnect, the state
    QList<QPair<QString, QString>> kinds;
    for (const QString& k : driverKinds()) kinds << qMakePair(k, QString());   // named by fillInstSelect
    m_instSelect = new InstrumentMenu(kinds);
    fillInstSelect();
    m_instSelect->chosen = [this](const QString& to, const QString&) { return onInstrumentChosen(to); };
    m_instSelect->remember = [this](const QString& key) { m_wf->settings().setValue(QStringLiteral("gui/instrument_menu"), key); };
    m_instSelect->restore(m_wf->settings().value(QStringLiteral("gui/instrument_menu")).toString());
    if (!m_instSelect->none()) m_kind = m_instSelect->key();
    row->addWidget(m_instSelect);
    m_connectBtn = new QPushButton("Connect");
    m_connectBtn->setObjectName("connectButton");
    m_connectBtn->setCursor(Qt::PointingHandCursor);
    m_connectBtn->setMinimumWidth(110);
    connect(m_connectBtn, &QPushButton::clicked, this, &MainWindow::onConnectButton);
    row->addWidget(m_connectBtn);
    auto* pill = new QFrame;
    pill->setObjectName("pill");
    auto* pl = new QHBoxLayout(pill);
    pl->setContentsMargins(12, 4, 14, 4);
    pl->setSpacing(8);
    m_dot = new Dot;
    m_pillName = new QLabel;
    m_pillName->setObjectName("pillName");
    m_pillModel = new QLabel;
    m_pillModel->setObjectName("pillModel");
    pl->addWidget(m_dot);
    pl->addWidget(m_pillName);
    pl->addWidget(m_pillModel);
    row->addWidget(pill);
    m_simBanner = new QLabel;
    m_simBanner->setObjectName("simBanner");
    m_simBanner->setVisible(false);
    row->addWidget(m_simBanner);

    auto* lampBox = new ClickFrame;
    m_lampBox = lampBox;
    lampBox->setObjectName("lampBox");
    lampBox->setCursor(Qt::PointingHandCursor);
    auto* lbl = new QHBoxLayout(lampBox);
    lbl->setContentsMargins(6, 2, 6, 2);
    m_lamps = label("", "info");
    lbl->addWidget(m_lamps);
    connect(lampBox, &ClickFrame::clicked, this, &MainWindow::lampMenu);
    m_blankLabel = label("", "info");
    m_blankLabel->setWordWrap(true);   // shown under New blank, in the right panel
    lampBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    lampBox->setMinimumWidth(60);
    row->addWidget(lampBox);
    // shown in the status bar, at the bottom
    m_saving = label("", "info");
    m_saving->setTextInteractionFlags(Qt::TextSelectableByMouse);
    row->addStretch(1);

    m_operator = new QComboBox;
    m_operator->setMinimumWidth(130);
    m_operator->setToolTip("Who is measuring. Files go to a folder per person and day.");
    connect(m_operator, &QComboBox::activated, this, [this](int i) {
        run({{"cmd", "operator_set"}, {"name", m_operator->itemText(i)}});
        refreshMethods();
    });
    row->addWidget(m_operator);
    m_userChip = new QPushButton;
    m_userChip->setObjectName("userChip");
    m_userChip->setCursor(Qt::PointingHandCursor);
    m_userChip->setToolTip("Who is measuring; files are saved in this user's folder.");
    m_userMenu = new QMenu(m_userChip);
    connect(m_userChip, &QPushButton::clicked, this, [this] {
        m_userMenu->exec(m_userChip->mapToGlobal(QPoint(m_userChip->width() - m_userMenu->sizeHint().width(), m_userChip->height() + 4)));
    });
    row->addWidget(m_userChip);
    return h;
}

static QLabel* section(const QString& text) {
    auto* l = new QLabel(text.toUpper());
    l->setProperty("role", "section");
    return l;
}

// The settings panel on the right: sample and Measure, blank and zero, the scan settings. Always visible; it scrolls
// only if the window is very low. The mode, its own settings and the colour are in the mode panel on the left.
QWidget* MainWindow::buildPanel() {
    auto* area = new QScrollArea;
    area->setObjectName("sideScrollRight");
    area->setWidgetResizable(true);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    area->setFrameShape(QFrame::NoFrame);
    auto* w = new QWidget;
    w->setObjectName("sidePanel");
    auto* v = new QVBoxLayout(w);
    v->setContentsMargins(16, 14, 16, 14);
    v->setSpacing(10);
    // pinned at the top, outside the scrolling settings: the sample and Measure
    auto* top = new QWidget;
    top->setObjectName("sidePanel");
    auto* tv = new QVBoxLayout(top);
    tv->setContentsMargins(16, 14, 16, 8);
    tv->addWidget(buildRun());
    // the blank: after the spectral settings (built below, added at the end)
    auto* blankBox = new QWidget;
    auto* bv = new QVBoxLayout(blankBox);
    bv->setContentsMargins(0, 0, 0, 0);
    bv->setSpacing(6);
    auto* bz = new QHBoxLayout;   // the heading and New blank on one line: the panel fits a 1280 x 800 Mac screen
    bz->setSpacing(8);
    bz->addWidget(section("Blank"), 1);
    m_newBlank = ghost("New blank");
    m_newBlank->setToolTip("Measure a new blank (solvent only).");
    connect(m_newBlank, &QPushButton::clicked, this, [this] { run(blankRequest()); });
    m_autoZero = ghost("Auto zero");
    connect(m_autoZero, &QPushButton::clicked, this, [this] { run({{"cmd", "autozero"}}); });
    bz->addWidget(m_newBlank);
    bz->addWidget(m_autoZero);
    bv->addLayout(bz);
    bv->addWidget(m_blankLabel);

    // the spectral settings: what Measure does (a wavelength and read time, or a scan), right under Measure
    m_scanBox = new QWidget;
    auto* sv = new QVBoxLayout(m_scanBox);
    sv->setContentsMargins(0, 0, 0, 0);
    sv->setSpacing(8);
    auto* scanHead = section("Scan settings");
    m_scanHead = scanHead;
    {   // what Measure, a series, the queue and calibration measure: a spectrum or a reading at one wavelength
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        m_whatSpec = chip("Spectrum");
        m_whatOneWl = chip("Single wavelength");
        m_whatSpec->setProperty("small", true);
        m_whatOneWl->setProperty("small", true);
        auto* g = new QButtonGroup(m_scanBox);
        g->addButton(m_whatSpec);
        g->addButton(m_whatOneWl);
        connect(m_whatSpec, &QPushButton::clicked, this, [this] { setReadWl(false); });
        connect(m_whatOneWl, &QPushButton::clicked, this, [this] { setReadWl(true); });
        row->addWidget(m_whatSpec, 1);
        row->addWidget(m_whatOneWl, 1);
        sv->addLayout(row);
    }
    sv->addWidget(scanHead);
    sv->addWidget(m_wlForm);   // wavelength (and read time): readings at one wavelength
    if (auto* wf = qobject_cast<QFormLayout*>(m_wlForm->layout())) wf->insertRow(0, label("Wavelength", "muted"), m_calNmRow);
    m_paramNote = scanHead;   // the instrument's notes go in its tooltip
    auto spin = [](double lo, double hi, double val, int dec, const QString& suffix) {
        auto* s = new QDoubleSpinBox;
        s->setRange(lo, hi);
        s->setDecimals(dec);
        s->setValue(val);
        s->setSuffix(suffix);
        s->setKeyboardTracking(false);
        s->setButtonSymbols(QAbstractSpinBox::NoButtons);
        return s;
    };
    m_start = spin(175, 3300, 800, 1, "");   // the unit is in the label: "800.0 nm" did not fit
    m_end = spin(175, 3300, 400, 1, "");
    m_step = spin(0.01, 5, 1, 2, " nm");
    m_slit = spin(0.05, 5, 2, 2, " nm");
    m_resp = spin(0.04, 10, 0.2, 2, " s");
    m_start->setToolTip("The scan runs from the first wavelength down to the second.");
    m_end->setToolTip("The scan runs from the first wavelength down to the second.");
    m_step->setToolTip("Distance between two data points. Smaller steps take longer.");
    m_slit->setToolTip("Slit width: narrower gives sharper peaks and more noise.");
    m_resp->setToolTip("Averaging time per data point: longer gives less noise and a slower scan.");
    m_stepBox = new QComboBox;
    m_stepBox->setToolTip(m_step->toolTip());
    m_slitBox = new QComboBox;
    m_slitBox->setToolTip(m_slit->toolTip());
    m_speed = new QComboBox;
    m_speed->setToolTip("How fast the instrument scans. Slower: less noise.");
    for (QComboBox* b : {m_stepBox, m_slitBox, m_speed})
        connect(b, QOverload<int>::of(&QComboBox::activated), this, &MainWindow::applyCustomParams);
    for (QDoubleSpinBox* sp : {m_start, m_end, m_step, m_slit, m_resp})
        connect(sp, &QDoubleSpinBox::editingFinished, this, &MainWindow::applyCustomParams);
    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(6);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto* range = new QHBoxLayout;
    range->setSpacing(6);
    range->addWidget(m_start, 1);
    range->addWidget(label("→", "muted"));
    range->addWidget(m_end, 1);
    form->addRow(label("From / to (nm)", "muted"), range);
    m_rangeRow = range;
    auto* presets = new QHBoxLayout;
    presets->setSpacing(6);
    for (const Preset& p : rangePresets()) {
        if (!p.enabled || p.id == "sphere") continue;   // %R: the Ordinate list (no room for a fifth chip)
        auto* b = chip(p.id == "vis" ? "Vis" : p.id == "uvvis" ? "UV–Vis" : p.id == "nir" ? "NIR"
                       : p.id == "uvvisnir" ? "UV–NIR" : p.label);
        b->setProperty("maxNm", std::max(p.startNm, p.endNm));
        b->setProperty("minNm", std::min(p.startNm, p.endNm));
        b->setProperty("small", true);
        b->setToolTip(p.label + ": " + p.tooltip);
        b->setProperty("preset", p.id);
        connect(b, &QPushButton::clicked, this, [this, id = p.id] {
            run({{"cmd", "preset_set"}, {"name", id}});
            refresh();
        });
        m_presetChips << b;
        presets->addWidget(b);
    }
    presets->addStretch(1);
    form->addRow(new QLabel, presets);
    m_presetRow = presets;
    // each setting has a list (the values the instrument takes) or a number field; refresh() shows the right one
    auto pair = [](QWidget* a, QWidget* b) {
        auto* w = new QWidget;
        auto* l = new QHBoxLayout(w);
        l->setContentsMargins(0, 0, 0, 0);
        l->addWidget(a, 1);
        l->addWidget(b, 1);
        return w;
    };
    {   // step and slit on one line (one of each pair shows); a reading at one wavelength shows the slit only
        auto* w = new QWidget;
        auto* l = new QHBoxLayout(w);
        l->setContentsMargins(0, 0, 0, 0);
        l->setSpacing(6);
        m_stepPair = pair(m_stepBox, m_step);
        m_slitTag = label("Slit", "muted");
        l->addWidget(m_stepPair, 8);   // ("0.104 nm" in full)
        l->addWidget(m_slitTag);
        l->addWidget(pair(m_slitBox, m_slit), 7);
        m_stepSlitLabel = label("Step", "muted");
        form->addRow(m_stepSlitLabel, w);
        m_stepSlitRow = w;
    }
    form->addRow(label("Speed", "muted"), m_speed);
    m_avgBox = new QComboBox;
    m_avgBox->addItem("Fast (0.04 s per point)", 0.04);
    m_avgBox->addItem("Normal (0.2 s per point)", 0.2);
    m_avgBox->addItem("Slow (1 s per point)", 1.0);
    m_avgBox->addItem("Custom…", -1.0);
    m_avgBox->setToolTip("How fast the instrument scans (averaging time per data point). Slower: less noise.");
    connect(m_avgBox, QOverload<int>::of(&QComboBox::activated), this, [this] {
        const double v = m_avgBox->currentData().toDouble();
        m_resp->setVisible(v < 0);
        if (v > 0) {
            const QSignalBlocker bl(m_resp);
            m_resp->setValue(v);
        }
        applyCustomParams();
    });
    auto* avgW = new QWidget;
    auto* avgL = new QVBoxLayout(avgW);
    avgL->setContentsMargins(0, 0, 0, 0);
    avgL->setSpacing(4);
    avgL->addWidget(m_avgBox);
    avgL->addWidget(m_resp);
    m_resp->setVisible(false);
    form->addRow(label("Speed", "muted"), avgW);   // the same row name on every instrument
    m_ordinate = new QComboBox;
    m_ordinate->addItem("A (absorbance)", "A");
    m_ordinate->addItem("%T (transmittance)", "%T");
    m_ordinate->addItem("%R (reflectance)", "%R");
    m_ordinate->addItem("E1 (sample beam energy)", "E1");
    m_ordinate->addItem("E2 (reference beam energy)", "E2");
    m_ordinate->setToolTip("A, %T and %R are measured against the blank. E1 and E2 measure one beam alone, without a blank.");
    connect(m_ordinate, QOverload<int>::of(&QComboBox::activated), this, [this] {
        const QString o = m_ordinate->currentData().toString();
        if (o == "A" || o == "%T" || o == "%R") {   // the result shown as chosen
            const bool t = o != "A";
            m_unitT->setText(o == "%R" ? "%R" : "%T");
            m_plot->setPercentLabel(o == "%R" ? "%R" : "%T");
            m_unitA->setChecked(!t);
            m_unitT->setChecked(t);
            m_plot->setPercentT(t);
            m_wf->settings().setValue("gui/percent_t", t);
        }
        applyCustomParams();
    });
    form->addRow(label("Ordinate", "muted"), m_ordinate);
    m_estimate = label("", "muted");
    m_estimate->setWordWrap(true);
    m_estimate->setToolTip("Estimated scan time for these settings.");
    form->addRow(new QLabel, m_estimate);
    {   // the cell changer, only where one is fitted: which cell is measured as the sample, and which as the blank
        m_cellRow = new QWidget;
        auto* l = new QHBoxLayout(m_cellRow);
        l->setContentsMargins(0, 0, 0, 0);
        l->setSpacing(6);
        m_sampleCell = new QComboBox;
        m_blankCell = new QComboBox;
        m_sampleCell->setObjectName("sampleCell");
        m_blankCell->setObjectName("blankCell");
        m_sampleCell->setToolTip("The cell of the changer measured as the sample.");
        m_blankCell->setToolTip("The cell of the changer measured as the blank.");
        l->addWidget(m_sampleCell, 1);
        l->addWidget(label("Blank cell", "muted"));
        l->addWidget(m_blankCell, 1);
        form->addRow(label("Sample cell", "muted"), m_cellRow);
        connect(m_sampleCell, QOverload<int>::of(&QComboBox::activated), this,
                [this] { run({{"cmd", "set"}, {"sample_cell", m_sampleCell->currentData().toInt()}}); });
        connect(m_blankCell, QOverload<int>::of(&QComboBox::activated), this,
                [this] { run({{"cmd", "set"}, {"blank_cell", m_blankCell->currentData().toInt()}}); });
    }
    m_form = form;
    sv->addLayout(form);
    v->addWidget(m_scanBox);
    v->addWidget(blankBox);
    for (QWidget* f : m_scanBox->findChildren<QWidget*>())
        if (qobject_cast<QAbstractSpinBox*>(f) || qobject_cast<QComboBox*>(f) || qobject_cast<QLineEdit*>(f))
            f->setMinimumWidth(40);



    v->addStretch(1);
    // fields shrink to the panel instead of widening it past its edge
    for (QWidget* f : w->findChildren<QWidget*>())
        if (qobject_cast<QAbstractSpinBox*>(f) || qobject_cast<QComboBox*>(f) || qobject_cast<QLineEdit*>(f))
            f->setMinimumWidth(40);
    area->setWidget(w);
    auto* column = new QWidget;
    column->setObjectName("sidePanel");
    column->setFixedWidth(370);   // Measure always in view, then the spectral settings and the blank (scrolling if needed)
    auto* cl = new QVBoxLayout(column);
    cl->setContentsMargins(0, 0, 0, 0);
    cl->setSpacing(0);
    cl->addWidget(top);
    cl->addWidget(area, 1);
    return column;
}

// The right column, top: what to measure and the buttons that do it.
QWidget* MainWindow::buildRun() {
    auto* box = new QWidget;
    auto* v = new QVBoxLayout(box);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(10);
    // sample name + Measure
    v->addWidget(section("Sample"));
    m_sampleBox = new QFrame;
    m_sampleBox->setObjectName("sampleBox");
    auto* sb = new QHBoxLayout(m_sampleBox);
    sb->setContentsMargins(12, 0, 12, 0);
    m_sample = new QLineEdit(m_wf->sampleName());
    m_sample->setObjectName("sampleName");
    m_sample->setPlaceholderText("sample");
    m_sample->setToolTip("Saved as this name plus a number (sample_001, sample_002, …).");
    m_sampleNo = new QLabel;
    m_sampleNo->setObjectName("sampleNumber");
    sb->addWidget(m_sample, 1);
    sb->addWidget(m_sampleNo);
    connect(m_sample, &QLineEdit::textEdited, this, [this](const QString& t) { m_wf->setSampleName(t); });
    v->addWidget(m_sampleBox);
    m_measure = new QPushButton("Measure");
    m_measure->setObjectName("measure");
    m_measure->setCursor(Qt::PointingHandCursor);
    m_measure->setProperty("iconMeasure", QVariant::fromValue(measureIcon()));
    m_measure->setIcon(m_measure->property("iconMeasure").value<QIcon>());
    m_measure->setIconSize(QSize(20, 20));
    connect(m_measure, &QPushButton::clicked, this, &MainWindow::onBigButton);
    m_stop = new QPushButton("Stop");
    m_stop->setObjectName("stop");
    m_stop->setCursor(Qt::PointingHandCursor);
    m_stop->setToolTip("Stop the scan, reading or series that is running now.");
    connect(m_stop, &QPushButton::clicked, this, [this] {
        const QJsonObject st = m_session.state();
        const QString job = st["job"].toString();
        if (m_wf->series().running || m_wf->series().waitingToStart) run({{"cmd", "series_stop"}});
        run({{"cmd", "stop"}});
        if (m_session.kind() == "gbc920" && (job == "scan" || job == "baseline") && !gbc920::labConfirmed().has("stop")) {   // a part cannot be interrupted
            const ScanParams p = m_session.params();
            const gbc920::Speed* sp = gbc920::findSpeed(p.speed);
            const gbc920::Interval* iv = sp ? gbc920::findInterval(sp->code, p.stepNm) : nullptr;
            int frames = 0;
            if (iv) for (const gbc920::Part& q : gbc920::planScan(p.startNm, p.endNm, *iv)) frames = std::max(frames, q.frames);
            const double s = frames / gbc920::kFramesPerSecond * (m_session.isSimulated() ? m_session.simTimeScale() : 1);
            message(QStringLiteral("Stopping. The instrument first finishes the running part: at most %1 s.").arg(int(std::ceil(s)) + 2));
        }
    });
    auto* clear = new QPushButton("Clear");
    m_clearBtn = clear;
    clear->setObjectName("clear");
    clear->setCursor(Qt::PointingHandCursor);
    clear->setToolTip("Empty the plot. Saved measurements are not touched.");
    connect(clear, &QPushButton::clicked, this, [this] {
        m_singles.clear();
        m_spectraBtn->setText("Spectra");
        m_spectraBtn->setEnabled(false);
        clearShown();
    });
    auto* mrow = new QHBoxLayout;
    mrow->setSpacing(8);
    mrow->addWidget(m_measure, 1);
    clear->setFixedWidth(78);
    m_stop->setFixedWidth(78);
    mrow->addWidget(clear);
    mrow->addWidget(m_stop);
    v->addLayout(mrow);


    return box;
}

QWidget* MainWindow::buildMain() {
    // The centre: operator prompts and messages above the spectrum (or the series / queue), which gets the rest.
    auto* w = new QWidget;
    auto* v = new QVBoxLayout(w);
    v->setContentsMargins(16, 12, 16, 12);
    v->setSpacing(10);

    m_doorBanner = new QLabel("Close the sample compartment.");
    m_doorBanner->setObjectName("doorBanner");
    m_doorBanner->setVisible(false);
    v->addWidget(m_doorBanner);
    m_prompt = new QFrame;
    m_prompt->setObjectName("prompt");
    // the instruction on its own line, the answers below it (fits a narrow window)
    auto* pv = new QVBoxLayout(m_prompt);
    pv->setContentsMargins(20, 12, 14, 12);
    pv->setSpacing(10);
    m_promptText = new QLabel;
    m_promptText->setObjectName("promptText");
    m_promptText->setWordWrap(true);
    pv->addWidget(m_promptText);
    auto* prl = new QHBoxLayout;
    prl->setSpacing(12);
    pv->addLayout(prl);
    m_promptBlank = new QLineEdit;
    m_promptBlank->setPlaceholderText("blank");
    m_promptBlank->setToolTip("What the blank is (e.g. water, buffer)");
    m_promptBlank->setMaximumWidth(170);
    m_promptBlank->setMinimumWidth(70);
    m_promptBlankLabel = label("Blank", "muted");
    prl->addWidget(m_promptBlankLabel);
    prl->addWidget(m_promptBlank);
    prl->addStretch(1);
    m_promptGo = new QPushButton("Continue  (Enter)");
    m_promptGo->setProperty("primary", true);
    m_promptGo->setCursor(Qt::PointingHandCursor);
    connect(m_promptGo, &QPushButton::clicked, this, &MainWindow::onEnter);
    auto* cancel = ghost("Cancel");
    connect(cancel, &QPushButton::clicked, this, [this] { run({{"cmd", "cancel"}}); });
    m_promptSkip = new QPushButton("Scan without a blank");   // a link on its own line: the answer row fits a narrow window
    m_promptSkip->setProperty("link", true);
    m_promptSkip->setCursor(Qt::PointingHandCursor);
    m_promptSkip->setToolTip("The files record that the blank was skipped.");
    connect(m_promptSkip, &QPushButton::clicked, this, [this] { run({{"cmd", "skip_blank"}}); });
    prl->addWidget(m_promptGo);
    prl->addWidget(cancel);
    pv->addWidget(m_promptSkip, 0, Qt::AlignLeft);
    m_prompt->setVisible(false);
    v->addWidget(m_prompt);

    m_message = label("", "warn");
    m_message->setTextFormat(Qt::PlainText);   // it may quote a file
    m_message->setWordWrap(true);
    m_message->setVisible(false);
    v->addWidget(m_message);
    m_progress = new QProgressBar;
    m_progress->setTextVisible(false);
    m_progress->setVisible(false);
    v->addWidget(m_progress);

    // the plot card: title and values, the view tabs, the spectrum plot and (series) the time plot
    auto* c = card();
    auto* cv = new QVBoxLayout(c);
    cv->setContentsMargins(18, 12, 18, 10);
    cv->setSpacing(6);
    auto* head = new QHBoxLayout;
    m_lastName = label("No measurement yet", "title");
    m_lastName->setTextFormat(Qt::PlainText);
    m_readout = new QLabel;
    m_readout->setProperty("role", "mono");
    m_readout->setTextFormat(Qt::RichText);
    m_readout->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);   // a long readout is cut, the window stays
    m_readout->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_lastName->setMinimumWidth(60);
    m_lastName->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    head->addWidget(m_lastName);
    head->addWidget(m_readout, 1);
    m_spectraBtn = ghost("Spectra");   // Spectrum mode: which of the spectra since Clear are on the plot
    m_spectraBtn->setProperty("small", true);
    m_spectraBtn->setToolTip("Show or hide each spectrum. One plot has one unit: showing one in another unit hides the others.");
    m_spectraBtn->setEnabled(false);
    m_spectraMenu = new QMenu(m_spectraBtn);
    m_spectraMenu->setProperty("filledWhenOpened", true);   // (commands: the entries are made before each one)
    connect(m_spectraMenu, &QMenu::aboutToShow, this, &MainWindow::fillSpectraMenu);
    m_spectraBtn->setMenu(m_spectraMenu);
    head->addWidget(m_spectraBtn);
    m_unitA = chip("A");
    m_unitT = chip("%T");
    for (QPushButton* b : {m_unitA, m_unitT}) {
        b->setToolTip("Show absorbance or transmittance (%T = 100·10^−A); files keep A.");
        head->addWidget(b);
    }
    auto setUnit = [this](bool t) {
        m_unitA->setChecked(!t);
        m_unitT->setChecked(t);
        m_plot->setPercentT(t);
        m_wf->settings().setValue("gui/percent_t", t);
    };
    connect(m_unitA, &QPushButton::clicked, this, [setUnit] { setUnit(false); });
    connect(m_unitT, &QPushButton::clicked, this, [setUnit] { setUnit(true); });
    cv->addLayout(head);
    m_tabRow = new QWidget;
    auto* tr = new QHBoxLayout(m_tabRow);
    tr->setContentsMargins(0, 0, 0, 0);
    m_viewTabs = new QTabBar;
    m_viewTabs->setObjectName("viewTabs");
    m_viewTabs->setExpanding(false);
    m_viewTabs->setDrawBase(false);
    m_viewTabs->setTabsClosable(true);
    m_viewTabs->addTab("Spectra");
    m_viewTabs->setTabButton(0, QTabBar::RightSide, nullptr);
    m_viewTabs->setTabButton(0, QTabBar::LeftSide, nullptr);
    connect(m_viewTabs, &QTabBar::currentChanged, this, [this] { updateView(); refreshSeries(true); });
    connect(m_viewTabs, &QTabBar::tabCloseRequested, this, [this](int i) {
        if (i <= 0 || i > m_picks.size()) return;
        m_picks.remove(i - 1);
        m_viewTabs->removeTab(i);
        refreshSeries(true);
        updateView();
    });
    tr->addWidget(m_viewTabs);
    m_pickHint = label("", "muted");   // (a click on the spectra adds a wavelength tab)
    m_pickHint->setVisible(false);
    tr->addWidget(m_pickHint);
    tr->addStretch(1);
    m_calTabs = new QTabBar;
    m_calTabs->setObjectName("viewTabs");
    m_calTabs->setExpanding(false);
    m_calTabs->setDrawBase(false);
    m_calTabs->addTab("Calibration");
    m_calTabs->addTab("Spectra");
    connect(m_calTabs, &QTabBar::currentChanged, this, [this] {
        updateView();
        if (m_calTabs->currentIndex() == 1) { m_lastName->setText(m_current.title.isEmpty() ? QStringLiteral("No measurement shown") : m_current.title); updateReadout(); }
        else refreshCalib();
    });
    tr->insertWidget(1, m_calTabs);
    m_splitBtn = chip("Split view");
    m_splitBtn->setProperty("small", true);
    m_splitBtn->setToolTip("Show the spectra and the time plot together, one above the other");
    connect(m_splitBtn, &QPushButton::toggled, this, [this] { updateView(); refreshSeries(true); });
    tr->addWidget(m_splitBtn);
    cv->addWidget(m_tabRow);
    m_styleBar = new PlotStyleBar(&m_wf->settings());
    connect(m_styleBar, &PlotStyleBar::changed, this, &MainWindow::applyPlotStyle);
    connect(m_styleBar, &PlotStyleBar::addWavelength, this, &MainWindow::addPick);
    connect(m_styleBar, &PlotStyleBar::clearWavelengths, this, &MainWindow::clearPicks);
    connect(m_styleBar, &PlotStyleBar::exportRequested, this, &MainWindow::saveTimeCsv);
    // A vs t chosen with nothing picked yet: λmax of the newest spectrum (only on switching to A vs t, never on a
    // wavelength being typed)
    connect(m_styleBar, &PlotStyleBar::changed, this, [this, prev = -1]() mutable {
        const int style = m_styleBar->style();
        const bool entered = style == PlotStyleBar::kAtWavelength && prev != style;
        prev = style;
        if (!entered || !m_styleBar->seriesMode() || !m_picks.isEmpty()) return;
        double lm = m_styleBar->atNm(), am;
        if (!m_seriesSpec.isEmpty() && lambdaMax(m_seriesSpec.last(), &lm, &am)) {}
        QTimer::singleShot(0, this, [this, lm] {
            if (m_picks.isEmpty()) addPick(lm);
        });
    });
    cv->addWidget(m_styleBar);
    m_split = new QSplitter(Qt::Vertical);
    m_split->setChildrenCollapsible(false);
    m_plot = new PlotWidget;
    {
        const bool t = m_wf->settings().value("gui/percent_t", false).toBool();
        m_unitA->setChecked(!t);
        m_unitT->setChecked(t);
        m_plot->setPercentT(t);
    }
    m_plot->setStack(m_styleBar->offset(), m_styleBar->angle());
    m_plot->setPoints(m_styleBar->points());   // the saved Points choice, from the start
    connect(m_plot, &PlotWidget::wavelengthClicked, this, &MainWindow::addPick);
    connect(m_plot, &PlotWidget::wavelengthMenu, this, [this](double nm, const QPoint& at) {
        if (!m_styleBar->isVisible()) return;
        QMenu menu(this);
        menu.addAction(QStringLiteral("A at %1 nm in each spectrum").arg(nm, 0, 'g', 6), this, [this, nm] {
            if (m_styleBar->seriesMode()) return addPick(nm);   // a series: A vs t plots the picked wavelengths
            m_styleBar->setAtNm(nm);
            m_styleBar->setStyle(PlotStyleBar::kAtWavelength);
        });
        menu.exec(at);
    });
    m_split->addWidget(m_plot);
    m_atPlot = new SeriesPlot;   // At λ: the absorbance at one wavelength in each spectrum shown
    m_atPlot->setVisible(false);
    m_split->addWidget(m_atPlot);
    m_timeBox = new QWidget;
    auto* tv = new QVBoxLayout(m_timeBox);
    tv->setContentsMargins(0, 6, 0, 0);
    tv->setSpacing(4);
    auto* th = new QHBoxLayout;
    m_timeTitle = label("", "title");
    m_timeTitle->setTextFormat(Qt::RichText);
    th->addWidget(m_timeTitle);
    th->addStretch(1);
    m_timeSave = ghost("Export CSV");
    m_timeSave->setToolTip("Save the absorbance against time shown here as a CSV file");
    connect(m_timeSave, &QPushButton::clicked, this, &MainWindow::saveTimeCsv);
    th->addWidget(m_timeSave);
    tv->addLayout(th);
    m_seriesPlot = new SeriesPlot;
    tv->addWidget(m_seriesPlot, 1);
    m_seriesLegend = label("", "foot");
    m_seriesLegend->setTextFormat(Qt::RichText);
    tv->addWidget(m_seriesLegend);
    m_split->addWidget(m_timeBox);
    m_calPlot = new CalibrationPlot;
    m_split->insertWidget(0, m_calPlot);
    m_samplesBox = buildSamplesBox();
    m_split->addWidget(m_samplesBox);
    m_split->setSizes({600, 400});
    // the reading of Single wavelength above its plot; the results of Series and Calibrate under the plot
    cv->insertWidget(cv->indexOf(m_styleBar) + 1, m_swResults);
    cv->addWidget(m_split, 1);
    cv->addWidget(m_calResults);
    v->addWidget(c, 1);
    return w;
}

// The settings of each mode (Spectrum, Series, Queue, Calibrate), one page per mode: in the mode panel on the left.
namespace {
// The mode pages: as tall as the room left in the panel, at least the page's minimum (set by the panel), so the
// panel's layout does not size it from the page's wrapped text.
class ModeStack : public QStackedWidget {
public:
    bool hasHeightForWidth() const override { return false; }
};
}   // namespace

QWidget* MainWindow::buildModes() {
    m_modePages = new ModeStack;
    m_modePages->addWidget(buildSinglePage());
    m_modePages->addWidget(buildSeriesPage());
    m_modePages->addWidget(buildQueuePage());
    m_modePages->addWidget(buildCalibPage());
    m_modePages->addWidget(buildSingleWlPage());   // kModeSingleWl
    return m_modePages;
}

namespace {
// A mode in the collapsed mode panel: a small drawn symbol (the theme's text colour), the mode's name as tooltip.
class ModeIcon : public QPushButton {
public:
    ModeIcon(int kind) : m_kind(kind) {}
protected:
    void paintEvent(QPaintEvent* e) override {
        QPushButton::paintEvent(e);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor c = palette().color(isChecked() ? QPalette::ButtonText : QPalette::WindowText);
        p.setPen(QPen(c, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const QPointF o(width() / 2.0, height() / 2.0);
        const double r = 8;
        QPainterPath path;
        switch (m_kind) {
        case 0:   // a band
            path.moveTo(o.x() - r, o.y() + r * 0.7);
            path.cubicTo(o.x() - r * 0.3, o.y() + r * 0.7, o.x() - r * 0.3, o.y() - r, o.x(), o.y() - r);
            path.cubicTo(o.x() + r * 0.3, o.y() - r, o.x() + r * 0.3, o.y() + r * 0.7, o.x() + r, o.y() + r * 0.7);
            p.drawPath(path);
            break;
        case 1:   // points in time
            p.setBrush(c);
            for (int i = 0; i < 4; ++i)
                p.drawEllipse(QPointF(o.x() - r + i * r * 2 / 3, o.y() + r * 0.6 - i * r * 0.4), 1.4, 1.4);
            break;
        case 2:   // a list
            for (int i = -1; i <= 1; ++i) p.drawLine(QPointF(o.x() - r, o.y() + i * 5), QPointF(o.x() + r, o.y() + i * 5));
            break;
        case 4:   // one wavelength against time: a level trace
            p.drawLine(QPointF(o.x() - r, o.y() + 2), QPointF(o.x() - r * 0.2, o.y() + 2));
            p.drawLine(QPointF(o.x() - r * 0.2, o.y() + 2), QPointF(o.x() + r * 0.3, o.y() - 3));
            p.drawLine(QPointF(o.x() + r * 0.3, o.y() - 3), QPointF(o.x() + r, o.y() - 3));
            break;
        default:   // a straight-line fit through standards
            p.drawLine(QPointF(o.x() - r, o.y() + r), QPointF(o.x() + r, o.y() - r));
            p.setBrush(c);
            for (double t : {-0.6, 0.0, 0.6}) p.drawEllipse(QPointF(o.x() + t * r - 2, o.y() - t * r - 2), 1.6, 1.6);
        }
    }
private:
    int m_kind;
};
}   // namespace

// The mode panel, left of the plot: the four modes as a list, the selected mode's own settings, the colour wheel.
// Collapses to a thin strip with one symbol per mode (View ▸ Hide mode panel, F9).
QWidget* MainWindow::buildModePanel() {
    const QStringList modes{"Measure", "Series", "Queue", "Calibrate", "Single wavelength"};
    // as listed; Single wavelength is Measure with the right panel's Single wavelength switch (no entry of its own)
    const QVector<int> order{0, 1, 2, 3};
    auto* box = new QWidget;
    box->setObjectName("modeBox");
    auto* hl = new QHBoxLayout(box);
    hl->setContentsMargins(0, 0, 0, 0);
    hl->setSpacing(0);

    // expanded: never scrolls; the colour wheel is left out when the window is too low for it
    auto* w = new QWidget;
    w->setObjectName("sidePanel");
    w->setFixedWidth(310);
    auto* v = new QVBoxLayout(w);
    v->setContentsMargins(14, 10, 14, 10);
    v->setSpacing(8);
    // the method: one row with the panel's hide button (the panel must fit at 1536x864 in every mode)
    auto* head = new QHBoxLayout;
    head->setSpacing(6);
    m_methodBox = new QComboBox;
    m_methodBox->setObjectName("methodBox");
    m_methodBox->setToolTip("Method: all settings under one name; the defaults, your methods, then the shared ones.");
    connect(m_methodBox, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
        const QString path = m_methodBox->itemData(i).toString();
        if (path == "defaults") {
            loadMethod({{"cmd", "method_defaults"}});
            message("All settings set to their defaults.");
        }
        else if (!path.isEmpty()) loadMethod({{"cmd", "method_load"}, {"path", path}});
        syncMethodBox();
    });
    head->addWidget(m_methodBox, 1);
    auto* more = ghost("…");
    more->setToolTip("Set to defaults, load a method from a file, or save the current settings as a method");
    auto* moreMenu = new QMenu(more);
    moreMenu->addAction("Set to defaults", this, [this] {
        loadMethod({{"cmd", "method_defaults"}});
        message("All settings set to their defaults.");
    });
    moreMenu->addSeparator();
    moreMenu->addAction("Load…", this, [this] {
        QDir().mkpath(m_wf->methodsDir());
        const QString f = QFileDialog::getOpenFileName(this, "Load a method", m_wf->methodsDir(), "Methods (*.json)");
        if (!f.isEmpty()) loadMethod({{"cmd", "method_load"}, {"path", f}});
        syncMethodBox();
    });
    moreMenu->addAction("Save as…", this, &MainWindow::saveMethodDialog);
    connect(more, &QPushButton::clicked, this, [more, moreMenu] { moreMenu->exec(more->mapToGlobal(QPoint(0, more->height() + 4))); });
    head->addWidget(more);
    auto* hide = new QPushButton("«");
    hide->setProperty("panelToggle", true);
    hide->setCursor(Qt::PointingHandCursor);
    hide->setToolTip("Hide the mode panel (F9)");
    head->addWidget(hide);
    v->addWidget(section("Method"));
    v->addLayout(head);
    v->addSpacing(6);
    // which instrument the simulator is
    m_simBox = new QWidget;
    auto* simL = new QVBoxLayout(m_simBox);
    simL->setContentsMargins(0, 0, 0, 6);
    simL->setSpacing(8);
    simL->addWidget(section("Simulated instrument"));
    m_simKind = new QComboBox;
    m_simKind->setObjectName("simKind");
    for (const QString& k : driverKinds()) m_simKind->addItem(instrumentModel(k), k);
    connect(m_simKind, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
        const QString k = m_simKind->itemData(i).toString();
        if (k != m_kind || !m_session.isConnected()) {
            const QString was = simKind();
            m_wf->settings().setValue("gui/sim_instrument", k);
            if (!onInstrumentChosen(InstrumentMenu::simulatorKey())) m_wf->settings().setValue("gui/sim_instrument", was);
        }
        refresh();
    });
    simL->addWidget(m_simKind);
    m_simBox->setVisible(false);
    v->addWidget(m_simBox);
    m_modeList = new QVBoxLayout;
    m_modeList->setSpacing(2);
    for (int i = 0; i < modes.size(); ++i) {
        auto* b = new QPushButton(modes[i]);
        b->setProperty("modeItem", true);
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        connect(b, &QPushButton::clicked, this, [this, i] { setMode(i == 0 && m_readWl ? kModeSingleWl : i); });
        m_modeButtons << b;
    }
    for (int i : order) m_modeList->addWidget(m_modeButtons[i]);
    v->addLayout(m_modeList);
    v->addSpacing(8);
    m_modeHead = section("");   // the mode's own settings
    v->addWidget(m_modeHead);
    v->addWidget(m_modeBox);
    v->addStretch(1);
    m_wheelBox = new QWidget;
    auto* wv = new QVBoxLayout(m_wheelBox);
    wv->setContentsMargins(0, 6, 0, 0);
    wv->setSpacing(10);
    wv->addWidget(section("Colour"));
    m_wheel = new ColourWheel;
    connect(m_wheel, &ColourWheel::bandClicked, this, [this](double nm) {
        m_plot->setMarkers({nm}, {ColourWheel::colour(ColourWheel::segment(nm))});
    });
    wv->addWidget(m_wheel);
    m_wheelBox->setMinimumHeight(1);   // not part of the panel's minimum: shown only when it fits
    v->addWidget(m_wheelBox);

    m_modePanelLayout = v;
    for (QWidget* f : w->findChildren<QWidget*>())
        if (qobject_cast<QAbstractSpinBox*>(f) || qobject_cast<QComboBox*>(f) || qobject_cast<QLineEdit*>(f))
            f->setMinimumWidth(40);
    auto* leftArea = new QScrollArea;   // scrolls only if the window is too low for the mode's settings
    leftArea->setObjectName("sideScrollLeft");
    leftArea->setWidgetResizable(true);
    leftArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    leftArea->setFrameShape(QFrame::NoFrame);
    leftArea->setFixedWidth(320);
    w->setFixedWidth(310);
    leftArea->setWidget(w);
    m_modeExpanded = leftArea;
    hl->addWidget(leftArea);

    // collapsed: a strip of mode symbols
    auto* strip = new QFrame;
    strip->setObjectName("modeStrip");
    strip->setFixedWidth(34);
    auto* sv = new QVBoxLayout(strip);
    sv->setContentsMargins(2, 10, 2, 10);
    sv->setSpacing(4);
    auto* show = new QPushButton("»");
    show->setProperty("panelToggle", true);
    show->setCursor(Qt::PointingHandCursor);
    show->setToolTip("Show the mode panel (F9)");
    sv->addWidget(show, 0, Qt::AlignHCenter);
    for (int i = 0; i < modes.size(); ++i) {
        auto* b = new ModeIcon(i);
        b->setProperty("modeIcon", true);
        b->setCheckable(true);
        b->setFixedSize(30, 32);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(modes[i]);
        connect(b, &QPushButton::clicked, this, [this, i] { setMode(i == 0 && m_readWl ? kModeSingleWl : i); setModePanelHidden(false); });
        m_stripButtons << b;
    }
    for (int i : order) sv->addWidget(m_stripButtons[i], 0, Qt::AlignHCenter);
    sv->addStretch(1);
    m_modeStrip = strip;
    hl->addWidget(strip);
    connect(hide, &QPushButton::clicked, this, [this] { setModePanelHidden(true); });
    connect(show, &QPushButton::clicked, this, [this] { setModePanelHidden(false); });
    strip->setVisible(false);
    return box;
}

// The colour wheel: for spectra (Spectrum and Queue), when the panel is tall enough for it.
// Lamp hours as the instrument counts them (Lambda 750), with a plain verdict for the UV lamp: deuterium lamps
// usually last about 2000 h; past that a noisy or weak UV signal points to the lamp.
static QString lampHoursText(const QJsonObject& idn) {
    if (!idn.contains("d2_hours") && !idn.contains("wi_hours")) return {};
    QStringList parts;
    if (idn.contains("d2_hours")) parts << QStringLiteral("UV %1 h").arg(qRound(idn["d2_hours"].toDouble()));
    if (idn.contains("wi_hours")) parts << QStringLiteral("visible %1 h").arg(qRound(idn["wi_hours"].toDouble()));
    QString t = QStringLiteral("\nLamp hours: ") + parts.join(QStringLiteral(", ")) + QLatin1Char('.');
    if (idn["d2_hours"].toDouble() > 2000)
        t += QStringLiteral("\nThe UV lamp is past the usual 2000 h: if the UV signal is noisy or weak, it is due for replacement.");
    return t;
}

void MainWindow::updateWheel() {   // the colour of the spectrum shown: Spectrum only
    if (m_wheelBox) m_wheelBox->setVisible(m_mode == 0);
}

void MainWindow::setModePanelHidden(bool hidden) {
    m_modeExpanded->setVisible(!hidden);
    m_modeStrip->setVisible(hidden);
    if (m_hideModePanel) {
        const QSignalBlocker bl(m_hideModePanel);
        m_hideModePanel->setChecked(hidden);
    }
    if (hidden && m_modeExpanded->isAncestorOf(QApplication::focusWidget())) m_stripButtons.value(m_mode)->setFocus();
    m_wf->settings().setValue("gui/mode_panel_hidden", hidden);
}

QWidget* MainWindow::buildSinglePage() {
    auto* page = new QWidget;
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(10);
    // absorbance at one or two wavelengths
    m_ratioPanel = new QFrame(page);   // not shown: single wavelengths have their own mode
    m_ratioPanel->hide();
    auto* rv = new QVBoxLayout(m_ratioPanel);
    rv->setContentsMargins(0, 0, 0, 0);
    rv->setSpacing(6);
    auto* rl = new QHBoxLayout;
    rl->setSpacing(8);
    m_ratioNm = new QLineEdit(m_wf->settings().value("gui/ratio_nm", "").toString());
    m_ratioNm->setPlaceholderText("nm, e.g. 440");
    m_ratioNm->setToolTip("Absorbance of the spectrum shown at these wavelengths; two (e.g. 260, 280) also give their ratio.");
    connect(m_ratioNm, &QLineEdit::editingFinished, this, [this] {
        m_wf->settings().setValue("gui/ratio_nm", m_ratioNm->text());
        updateRatio();
    });
    rl->addWidget(m_ratioNm, 1);
    auto* read = ghost("Read");
    m_readBtn = read;
    read->setToolTip("Measure the absorbance at these wavelengths now (no scan) and save it.");
    connect(read, &QPushButton::clicked, this, [this] {
        m_wf->settings().setValue("gui/ratio_nm", m_ratioNm->text());
        run({{"cmd", "read"}, {"nm", m_ratioNm->text()}});
    });
    rl->addWidget(read);
    rv->addLayout(rl);
    m_ratioResult = new QLabel;
    m_ratioResult->setProperty("role", "mono");
    m_ratioResult->setTextFormat(Qt::RichText);
    m_ratioResult->setWordWrap(true);
    rv->addWidget(m_ratioResult);
    v->addStretch(1);
    return page;
}

QWidget* MainWindow::buildSingleWlPage() {
    auto* page = new QWidget;
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(10);
    auto* f = new QFormLayout;
    f->setContentsMargins(0, 0, 0, 0);
    f->setHorizontalSpacing(10);
    m_swNm = new QDoubleSpinBox;
    m_swNm->setRange(175, 3300);
    m_swNm->setDecimals(1);
    m_swNm->setSuffix(" nm");
    m_swNm->setKeyboardTracking(false);
    m_swNm->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_swNm->setValue(m_wf->settings().value("gui/single_nm", 520.0).toDouble());
    connect(m_swNm, &QDoubleSpinBox::editingFinished, this, [this] {
        m_wf->settings().setValue("gui/single_nm", m_swNm->value());
        updateSeriesSummary();
    });
    f->addRow(label("Wavelength", "muted"), m_swNm);
    m_swSeconds = new QDoubleSpinBox;
    m_swSeconds->setRange(1, 60);
    m_swSeconds->setDecimals(0);
    m_swSeconds->setSuffix(" s");
    m_swSeconds->setValue(m_wf->settings().value("gui/single_s", 3.0).toDouble());
    connect(m_swSeconds, &QDoubleSpinBox::editingFinished, this, [this] { m_wf->settings().setValue("gui/single_s", m_swSeconds->value()); });
    f->addRow(label("Read for", "muted"), m_swSeconds);
    m_wlForm = new QWidget;   // in the spectral settings, right panel (buildPanel); calibrate adds its wavelength
    m_wlForm->setLayout(f);
    v->addStretch(1);
    updateSeriesSummary();   // the series reads at this wavelength
    m_swResults = new QWidget;   // the reading, above the samples (buildMain)
    auto* sr = new QHBoxLayout(m_swResults);
    sr->setContentsMargins(0, 0, 0, 0);
    sr->setSpacing(14);
    m_swValue = new QLabel("–");
    m_swValue->setObjectName("bigValue");
    m_swValue->setFont(Theme::mono(34, QFont::DemiBold));
    m_swValue->setTextInteractionFlags(Qt::TextSelectableByMouse);
    sr->addWidget(m_swValue);
    m_swInfo = label("", "mono");
    m_swInfo->setWordWrap(true);
    sr->addWidget(m_swInfo, 1);
    return page;
}

// Single wavelength: the plot on top, the samples table below (a splitter between them; the table part folds away).
QWidget* MainWindow::buildSamplesBox() {
    auto* box = new QWidget;
    auto* v = new QVBoxLayout(box);
    v->setContentsMargins(0, 6, 0, 0);
    v->setSpacing(6);
    m_samplesTitle = label("", "title");
    v->addWidget(m_samplesTitle);
    m_samplesSplit = new QSplitter(Qt::Vertical);
    m_samplesSplit->setChildrenCollapsible(false);
    m_samplesPlot = new SeriesPlot;
    m_samplesPlot->setSamples({}, {}, {});
    m_samplesSplit->addWidget(m_samplesPlot);
    m_samplesTableBox = new QWidget;
    auto* tv = new QVBoxLayout(m_samplesTableBox);
    tv->setContentsMargins(0, 6, 0, 0);
    tv->setSpacing(6);
    auto* top = new QHBoxLayout;
    m_samplesToggle = ghost("");
    m_samplesToggle->setCheckable(true);
    m_samplesToggle->setToolTip("Show or hide the samples table");
    top->addWidget(m_samplesToggle);
    top->addStretch(1);
    m_samplesRepeat = ghost("Repeat");
    m_samplesRepeat->setToolTip("Measure the selected sample again");
    connect(m_samplesRepeat, &QPushButton::clicked, this, [this] {
        const int row = m_samplesTable->currentRow();
        if (row < 0) return;
        m_wf->settings().setValue("gui/single_s", m_swSeconds->value());
        run({{"cmd", "sample_read"}, {"nm", m_swNm->value()}, {"seconds", m_swSeconds->value()}, {"repeat", row + 1}, {"prompt", true}});
    });
    m_samplesDelete = ghost("Delete");
    m_samplesDelete->setToolTip("Remove the selected sample from the table");
    connect(m_samplesDelete, &QPushButton::clicked, this, [this] {
        const int row = m_samplesTable->currentRow();
        if (row >= 0) run({{"cmd", "samples_delete"}, {"index", row + 1}});
    });
    auto* fresh = ghost("New table");
    fresh->setToolTip("Start a new table and file; the current file is kept");
    connect(fresh, &QPushButton::clicked, this, [this] { run({{"cmd", "samples_new"}}); });
    auto* exp = ghost("Export CSV");
    connect(exp, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getSaveFileName(this, "Export CSV", m_wf->currentFolder() + "/samples.csv", "CSV (*.csv)");
        if (f.isEmpty()) return;
        const QJsonObject r = run({{"cmd", "samples_export"}, {"path", f}});
        if (r["ok"].toBool()) message("Saved " + QFileInfo(f).fileName());
    });
    exp->setText("Export");
    exp->setToolTip("Save the table as a CSV file");
    fresh->setText("New");
    for (QPushButton* b : {m_samplesToggle, m_samplesRepeat, m_samplesDelete, fresh, exp}) b->setProperty("small", true);
    for (QPushButton* b : {m_samplesRepeat, m_samplesDelete, fresh, exp}) top->addWidget(b);
    tv->addLayout(top);
    m_samplesTable = new QTableWidget(0, 6);
    m_samplesTable->setHorizontalHeaderLabels({"#", "Sample", "A", "SD", "n", "Time"});
    m_samplesTable->verticalHeader()->setVisible(false);
    m_samplesTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_samplesTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_samplesTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_samplesTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_samplesTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    connect(m_samplesTable, &QTableWidget::itemSelectionChanged, this, [this] { refresh(); });
    tv->addWidget(m_samplesTable, 1);
    m_samplesSplit->addWidget(m_samplesTableBox);
    m_samplesSplit->setStretchFactor(0, 1);
    m_samplesSplit->setStretchFactor(1, 0);
    connect(m_samplesSplit, &QSplitter::splitterMoved, this, [this] {
        if (m_samplesTable->isVisible()) m_wf->settings().setValue("gui/samples_split", m_samplesSplit->saveState());
    });
    connect(m_samplesToggle, &QPushButton::toggled, this, [this](bool open) {
        m_wf->settings().setValue("gui/samples_open", open);
        setSamplesOpen(open);
    });
    v->addWidget(m_samplesSplit, 1);
    const bool open = m_wf->settings().value("gui/samples_open", true).toBool();
    m_samplesToggle->setChecked(open);
    setSamplesOpen(open);
    return box;
}

// Folded: only the table's header row stays, under a plot that takes the rest of the panel.
void MainWindow::setSamplesOpen(bool open) {
    m_samplesTable->setVisible(open);
    if (open) {
        m_samplesTableBox->setMaximumHeight(QWIDGETSIZE_MAX);
        m_samplesSplit->handle(1)->setEnabled(true);
        if (!m_samplesSplit->restoreState(m_wf->settings().value("gui/samples_split").toByteArray()))
            m_samplesSplit->setSizes({420, 300});
    } else {
        m_samplesTableBox->setMaximumHeight(m_samplesTableBox->layout()->minimumSize().height());
        m_samplesSplit->handle(1)->setEnabled(false);
    }
    updateSamplesToggle();
}

void MainWindow::updateSamplesToggle() {
    m_samplesToggle->setText(QStringLiteral("%1 Samples (%2)").arg(m_samplesToggle->isChecked() ? QStringLiteral("▾") : QStringLiteral("▸"))
                                 .arg(m_wf->samples().size()));
}

void MainWindow::refreshSamples(bool force) {
    if (!m_samplesTable) return;
    const auto& rows = m_wf->samples();
    const bool conc = [&] { for (const auto& q : rows) if (std::isfinite(q.conc)) return true; return false; }();
    QString key = QString::number(rows.size()) + (conc ? "c" : "") + m_wf->samplesFile();
    for (const auto& q : rows) key += q.file + QString::number(q.conc);
    m_samplesTitle->setText(QStringLiteral("A at %1 nm").arg(m_swNm->value(), 0, 'g', 6));
    updateSamplesToggle();
    if (m_mode == kModeSingleWl) {
        m_lastName->setText(m_wf->samplesFile().isEmpty() ? QStringLiteral("Samples") : QFileInfo(m_wf->samplesFile()).completeBaseName());
        setReadout(QStringLiteral("%1 samples").arg(rows.size()));
    }
    if (!force && key == m_samplesKey) return;
    m_samplesKey = key;
    const int sel = m_samplesTable->currentRow();
    QStringList head{"#", "Sample", "A", "SD", "n", "Time"};
    if (conc) head << "c (" + m_wf->concUnit() + ")" << "± SE";
    m_samplesTable->setColumnCount(head.size());
    m_samplesTable->setHorizontalHeaderLabels(head);
    const bool grew = m_samplesTable->rowCount() < rows.size();
    m_samplesTable->setRowCount(rows.size());
    if (grew) QTimer::singleShot(0, m_samplesTable, [t = m_samplesTable] { t->scrollToBottom(); });
    QStringList names;
    QVector<double> a, sd;
    auto fx = [](double v, int d) { return std::isfinite(v) ? QString::number(v, 'f', d) : QStringLiteral("–"); };
    for (int i = 0; i < rows.size(); ++i) {
        const auto& q = rows[i];
        QStringList c{QString::number(i + 1), q.name, fx(q.a, 4), fx(q.sd, 4), QString::number(q.n), q.time.toString("HH:mm:ss")};
        if (conc) c << (std::isfinite(q.conc) ? QString::number(q.conc, 'g', 4) : QStringLiteral("–"))
                    << (std::isfinite(q.concSe) ? QString::number(q.concSe, 'g', 2) : QStringLiteral("–"));
        for (int k = 0; k < c.size(); ++k) {
            auto* it = new QTableWidgetItem(c[k]);
            if (k != 1) it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            if (k == 2 || k == 3 || k >= 6) it->setFont(Theme::mono(13));
            it->setToolTip(k < 6 || !std::isfinite(q.concCi95) ? q.file
                           : QStringLiteral("SE: standard error. 95 % confidence: ± %1").arg(q.concCi95, 0, 'g', 2) +
                                 (q.concNote.isEmpty() ? QString() : '\n' + q.concNote));
            m_samplesTable->setItem(i, k, it);
        }
        names << q.name;
        a << q.a;
        sd << q.sd;
    }
    if (rows.size() > 0) {
        m_samplesTable->selectRow(sel >= 0 && sel < rows.size() ? sel : int(rows.size()) - 1);
        m_samplesTable->scrollToItem(m_samplesTable->item(m_samplesTable->currentRow(), 0));
    }
    m_samplesPlot->setSamples(names, a, sd);
    const bool has = !rows.isEmpty();
    m_swValue->setText(has && std::isfinite(rows.last().a) ? QStringLiteral("A %1").arg(rows.last().a, 0, 'f', 4) : QStringLiteral("–"));
    m_swInfo->setText(has ? QStringLiteral("%1 · SD %2 · n %3").arg(rows.last().name, fx(rows.last().sd, 4)).arg(rows.last().n) +
                                (rows.last().concNote.isEmpty() ? QString() : "<br>" + rows.last().concNote)
                          : QString());
}

QJsonObject MainWindow::blankRequest() const {
    QJsonObject r{{"cmd", "blank"}, {"prompt", true}};
    if (m_mode == kModeSingleWl) r["nm"] = m_swNm->value();
    else if (m_mode == 1 && m_whatWl->isChecked() && !m_wf->series().running) r["nm"] = m_wavelengths->text();
    else if (m_mode == 3 && !m_wf->calibration().scan && std::isfinite(m_wf->calibration().nm)) r["nm"] = m_wf->calibration().nm;
    return r;
}

QWidget* MainWindow::buildSeriesPage() {
    auto* page = new QWidget;
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(10);
    m_seriesForm = new QWidget;
    auto* f = new QFormLayout(m_seriesForm);
    f->setContentsMargins(0, 0, 0, 0);
    f->setHorizontalSpacing(10);
    f->setVerticalSpacing(8);
    auto unitBox = [](const QStringList& units, const QString& cur) {
        auto* b = new QComboBox;
        b->addItems(units);
        b->setCurrentText(cur);
        return b;
    };
    auto pair = [](QWidget* a, QWidget* b) {
        auto* w = new QWidget;
        auto* l = new QHBoxLayout(w);
        l->setContentsMargins(0, 0, 0, 0);
        l->setSpacing(6);
        a->setMinimumWidth(84);
        a->setMaximumWidth(96);
        l->addWidget(a);
        l->addWidget(b, 1);
        return w;
    };
    // Interval: at least the time one point takes (set in updateSeriesSummary); Stop after 0 = until Stop. Values set in restoreSeriesForm().
    m_everyN = new QDoubleSpinBox;
    m_everyN->setRange(0, 3600);
    m_everyN->setDecimals(1);
    m_everyUnit = unitBox({"s", "min", "h"}, "s");
    f->addRow(label("Interval", "muted"), pair(m_everyN, m_everyUnit));
    m_forN = new QSpinBox;
    m_forN->setRange(0, 99999);
    m_forN->setSpecialValueText("never");
    m_forN->setToolTip("0 (never): until Stop is pressed");
    m_forUnit = unitBox({"points", "s", "min", "h"}, "h");
    f->addRow(label("Stop after", "muted"), pair(m_forN, m_forUnit));
    m_whatScan = new QRadioButton("Full spectrum");
    m_whatScan->setToolTip("A full scan each time, over the range in Scan settings.");
    m_whatWl = new QRadioButton("Single wavelength");
    m_wavelengths = new QLineEdit;
    m_wavelengths->setPlaceholderText("nm");
    m_wavelengths->setToolTip("Wavelength in nm; several, separated by commas, are read in turn (e.g. 520, 450).");
    m_wavelengths->setMinimumWidth(72);
    m_wavelengths->setMinimumHeight(m_wavelengths->sizeHint().height());
    m_wavelengths->setMaximumWidth(110);
    auto* gw = new QButtonGroup(m_seriesForm);
    gw->addButton(m_whatScan);
    gw->addButton(m_whatWl);
    auto* what = new QWidget;
    auto* wl = new QVBoxLayout(what);
    wl->setContentsMargins(0, 0, 0, 0);
    wl->setSpacing(4);
    wl->addWidget(m_whatScan);
    auto* wlRow = new QHBoxLayout;
    wlRow->setSpacing(6);
    wlRow->addWidget(m_whatWl);
    wlRow->addStretch(1);
    m_wavelengths->setVisible(false);   // the wavelength is in the spectral settings (right panel)
    wl->addLayout(wlRow);
    f->addRow(label("Measure", "muted"), what);
    f->setRowVisible(what, false);   // chosen with the right panel's Spectrum / Single wavelength switch
    m_whenAt = new QCheckBox("Start at");
    m_whenAt->setToolTip("Unticked: the series starts when Start series is pressed.");
    m_atTime = new QTimeEdit(QTime::currentTime().addSecs(3600));
    m_atTime->setDisplayFormat("HH:mm");
    auto* when = new QWidget;
    auto* whl = new QHBoxLayout(when);
    whl->setContentsMargins(0, 0, 0, 0);
    whl->addWidget(m_whenAt);
    whl->addWidget(m_atTime, 1);
    f->addRow(label("Delayed start", "muted"), when);
    for (int i = 0; i < f->rowCount(); ++i)   // rows keep their height; the side panel scrolls instead of squashing them
        if (QLayoutItem* it = f->itemAt(i, QFormLayout::FieldRole); it && it->widget())
            it->widget()->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    v->addWidget(m_seriesForm);   // on the panel, not in a dialog
    m_seriesSummary = label("", "muted");
    m_seriesSummary->setWordWrap(true);
    v->addWidget(m_seriesSummary);
    m_seriesWarn = label("", "warn");
    m_seriesWarn->setWordWrap(true);
    m_seriesWarn->setVisible(false);
    v->addWidget(m_seriesWarn);
    connect(m_everyN, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this] { updateSeriesSummary(); });
    // a running series takes a new interval or end at once (the next point keeps its time)
    auto change = [this] {
        const Workflow::Series& sr = m_wf->series();
        if (!sr.running && !sr.waitingToStart) return;
        static const char* eu[] = {"s", "min", "h"};
        QJsonObject r{{"cmd", "series_change"}};
        r["every"] = m_everyN->value() == 0 ? QStringLiteral("fast")
                                            : QStringLiteral("%1 %2").arg(m_everyN->value()).arg(eu[m_everyUnit->currentIndex()]);
        if (m_forN->value() == 0) r["until_stop"] = true;
        else if (m_forUnit->currentIndex() == 0) r["count"] = m_forN->value();
        else r["for"] = QStringLiteral("%1 %2").arg(m_forN->value()).arg(m_forUnit->currentText());
        run(r);
    };
    connect(m_everyN, &QDoubleSpinBox::editingFinished, this, change);
    connect(m_forN, &QSpinBox::editingFinished, this, change);
    connect(m_everyUnit, QOverload<int>::of(&QComboBox::activated), this, change);
    connect(m_forUnit, QOverload<int>::of(&QComboBox::activated), this, change);
    for (QSpinBox* b : {m_forN})
        connect(b, qOverload<int>(&QSpinBox::valueChanged), this, [this] { updateSeriesSummary(); });
    for (QComboBox* b : {m_everyUnit, m_forUnit})
        connect(b, &QComboBox::currentIndexChanged, this, [this] { updateSeriesSummary(); });
    for (QRadioButton* b : {m_whatScan, m_whatWl})
        connect(b, &QRadioButton::toggled, this, [this] { updateSeriesSummary(); updateView(); if (isVisible()) refresh(); });
    connect(m_whenAt, &QCheckBox::toggled, this, [this] { updateSeriesSummary(); });
    connect(m_wavelengths, &QLineEdit::textEdited, this, [this] { m_whatWl->setChecked(true); });
    connect(m_wavelengths, &QLineEdit::textChanged, this, [this] { updateSeriesSummary(); });
    connect(m_atTime, &QTimeEdit::timeChanged, this, [this] { m_whenAt->setChecked(true); updateSeriesSummary(); });
    v->addSpacing(6);
    // the progress: in the series settings (left), as rows
    m_seriesResults = new QWidget;
    auto* pv = new QVBoxLayout(m_seriesResults);
    pv->setContentsMargins(0, 6, 0, 0);
    pv->setSpacing(4);
    auto* ph = new QHBoxLayout;
    ph->setSpacing(10);
    ph->addWidget(section("Progress"));
    m_seriesStatus = label("Not started", "title");
    m_seriesStatus->setWordWrap(true);
    ph->addWidget(m_seriesStatus);
    ph->addStretch(1);
    pv->addLayout(ph);
    m_seriesProg = new QFormLayout;
    m_seriesProg->setContentsMargins(0, 0, 0, 0);
    m_seriesProg->setHorizontalSpacing(10);
    m_seriesProg->setVerticalSpacing(4);
    for (QLabel** l : {&m_spPoints, &m_spNext, &m_spEnds, &m_spFile}) {
        *l = label("", "");
        (*l)->setTextInteractionFlags(Qt::TextSelectableByMouse);
    }
    m_spFile->setWordWrap(true);
    m_seriesProg->addRow(label("Points", "muted"), m_spPoints);
    m_seriesProg->addRow(label("Next point", "muted"), m_spNext);
    m_seriesProg->addRow(label("Ends", "muted"), m_spEnds);
    m_seriesProg->addRow(label("File", "muted"), m_spFile);
    pv->addLayout(m_seriesProg);
    m_seriesTiming = label("", "warn");   // a problem (retrying), if any
    m_seriesTiming->setWordWrap(true);
    pv->addWidget(m_seriesTiming);
    v->addWidget(m_seriesResults);
    v->addStretch(1);
    restoreSeriesForm();
    return page;
}

void MainWindow::restoreSeriesForm() {
    WorkflowSettings& s = m_wf->settings();
    // older settings: "as fast as possible", "until Stop", "measurements", "seconds"/"minutes"/"hours"
    const QString eu = s.value("gui/series_every_unit", "s").toString(), fu = s.value("gui/series_for_unit", "h").toString();
    auto unit = [](const QString& u) {
        return u.startsWith("sec") ? QStringLiteral("s") : u.startsWith("min") ? QStringLiteral("min")
             : u.startsWith("hour") ? QStringLiteral("h") : u == "measurements" ? QStringLiteral("points") : u;
    };
    m_everyN->setValue(eu == "as fast as possible" ? 0 : s.value("gui/series_every_n", 30).toDouble());
    m_everyUnit->setCurrentText(eu == "as fast as possible" ? QStringLiteral("s") : unit(eu));
    m_forN->setValue(fu == "until Stop" ? 0 : s.value("gui/series_for_n", 2).toInt());
    m_forUnit->setCurrentText(fu == "until Stop" ? QStringLiteral("h") : unit(fu));
    m_wavelengths->setText(s.value("gui/series_wavelengths", "520").toString());
    (s.value("gui/series_scan", false).toBool() ? m_whatScan : m_whatWl)->setChecked(true);
    updateSeriesSummary();
}

QWidget* MainWindow::buildCalibPage() {
    auto* page = new QWidget;
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(6);
    auto* f = new QFormLayout;
    f->setContentsMargins(0, 0, 0, 0);
    f->setHorizontalSpacing(10);
    f->setVerticalSpacing(6);
    m_calNm = new QDoubleSpinBox;
    m_calNm->setRange(175, 3300);
    m_calNm->setDecimals(1);
    m_calNm->setSuffix(" nm");
    m_calNm->setSpecialValueText("–");
    m_calNm->setKeyboardTracking(false);
    m_calNm->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_calPath = new QDoubleSpinBox;
    m_calPath->setRange(0.01, 10);
    m_calPath->setDecimals(2);
    m_calPath->setSuffix(" cm");
    m_calPath->setValue(1.0);
    m_calPath->setKeyboardTracking(false);
    m_calPath->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_calUnit = new QComboBox;
    for (const char* u : {"mM", "µM", "M", "mg/L"}) m_calUnit->addItem(QString::fromUtf8(u), QString::fromUtf8(u) == QStringLiteral("µM") ? "uM" : QString::fromUtf8(u));
    m_calBy = new QComboBox;
    m_calBy->addItem("Reading (fast)", "reading");
    m_calBy->addItem("Whole spectrum", "scan");
    m_calZero = new QCheckBox("Line through zero");
    m_calLmax = ghost("λmax");
    connect(m_calLmax, &QPushButton::clicked, this, [this] {
        double lm, am;
        if (m_current.isEmpty() || m_current.ordinate != kAbs)
            return message("No spectrum shown.", true);
        if (!lambdaMax(m_current, &lm, &am))
            return message("No absorption band in the spectrum shown.", true);
        const double nm = std::round(lm * 2) / 2;
        const QJsonObject r = run({{"cmd", "calib_set"}, {"nm", nm}});
        refreshCalib();   // the field shows what the calibration has
        if (r["ok"].toBool()) message(QStringLiteral("Wavelength set to λmax of %1: %2 nm").arg(m_current.title).arg(nm));
    });
    auto* nmRow = new QWidget;
    auto* nmL = new QHBoxLayout(nmRow);
    nmL->setContentsMargins(0, 0, 0, 0);
    nmL->setSpacing(6);
    nmL->addWidget(m_calNm, 1);
    nmL->addWidget(m_calLmax);
    m_calNmRow = nmRow;   // in the spectral settings (right panel, buildPanel)
    {   // path length and unit on one line: the panel fits a low window
        auto* row = new QWidget;
        auto* rl = new QHBoxLayout(row);
        rl->setContentsMargins(0, 0, 0, 0);
        rl->setSpacing(6);
        rl->addWidget(m_calPath, 1);
        rl->addWidget(m_calUnit, 1);
        m_calUnit->setToolTip("The concentration unit");
        f->addRow(label("Path, unit", "muted"), row);
    }
    f->addRow(label("Measure by", "muted"), m_calBy);
    f->setRowVisible(m_calBy, false);   // the right panel's Spectrum / Single wavelength switch
    f->addRow(new QLabel, m_calZero);
    // the standards' concentrations, typed once: Measure standard takes them in turn
    m_calPlan = new QLineEdit(m_wf->settings().value("gui/cal_plan", "").toString());
    m_calPlan->setPlaceholderText("e.g. 0.1, 0.2, 0.5, 1");
    m_calPlan->setToolTip("The standards' concentrations. Measure standard takes the next one not yet measured.");
    connect(m_calPlan, &QLineEdit::editingFinished, this, [this] {
        m_wf->settings().setValue("gui/cal_plan", m_calPlan->text());
        m_calConc->clear();
        refreshCalib();
    });
    f->addRow(label("Concentrations", "muted"), m_calPlan);
    v->addLayout(f);
    auto set = [this] {
        QJsonObject r{{"cmd", "calib_set"}, {"path_cm", m_calPath->value()}, {"unit", m_calUnit->currentData().toString()},
                      {"through_zero", m_calZero->isChecked()}, {"by", m_calBy->currentData().toString()}};
        if (m_calNm->value() > m_calNm->minimum()) r["nm"] = m_calNm->value();
        run(r);
    };
    connect(m_calNm, &QDoubleSpinBox::editingFinished, this, set);
    connect(m_calPath, &QDoubleSpinBox::editingFinished, this, set);
    connect(m_calUnit, QOverload<int>::of(&QComboBox::activated), this, set);
    connect(m_calBy, QOverload<int>::of(&QComboBox::activated), this, set);
    connect(m_calBy, QOverload<int>::of(&QComboBox::activated), this, [this] { refresh(); });
    connect(m_calZero, &QCheckBox::toggled, this, set);

    // the standards: measured here, one at a time (the next planned concentration is filled in)
    v->addSpacing(6);
    auto table = [](const QStringList& head) {
        auto* t = new QTableWidget(0, head.size());
        t->setHorizontalHeaderLabels(head);
        t->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        t->verticalHeader()->setVisible(false);
        t->verticalHeader()->setDefaultSectionSize(26);
        t->setShowGrid(false);
        t->setSelectionBehavior(QAbstractItemView::SelectRows);
        t->setEditTriggers(QAbstractItemView::NoEditTriggers);
        t->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        return t;
    };
    auto* stdHead = new QHBoxLayout;
    stdHead->addWidget(section("Standards"));
    stdHead->addStretch(1);
    auto* rem = ghost("Remove");
    m_calRemove = rem;
    rem->setProperty("small", true);
    rem->setToolTip("Remove the selected standard");
    stdHead->addWidget(rem);
    auto* fresh = ghost("New");   // on the heading line: the panel fits a low window
    fresh->setProperty("small", true);
    stdHead->addWidget(fresh);
    v->addLayout(stdHead);
    auto* add = new QHBoxLayout;
    add->setSpacing(6);
    m_calConc = new QLineEdit;
    m_calConc->setPlaceholderText("conc.");
    auto* measStd = ghost("Measure standard");
    connect(measStd, &QPushButton::clicked, this, [this] {
        const QString c = m_calConc->text().trimmed();
        if (c.isEmpty()) return message("Type the standard's concentration first.", true);
        run({{"cmd", "calib_standard"}, {"conc", c}, {"prompt", true}});
    });
    connect(m_calConc, &QLineEdit::returnPressed, measStd, &QPushButton::click);
    m_calConcUnit = label("mM", "muted");
    add->addWidget(m_calConc, 1);
    add->addWidget(m_calConcUnit);
    add->addWidget(measStd);
    v->addLayout(add);
    // one Measure (right): it measures the next concentration of the list, then unknowns; the row stays as its holder
    for (QWidget* w : {static_cast<QWidget*>(m_calConc), static_cast<QWidget*>(m_calConcUnit), static_cast<QWidget*>(measStd)})
        w->setVisible(false);
    m_calStd = table({"Conc.", "A", "Use"});
    connect(m_calStd, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* it) {
        if (m_calSync || it->column() != 2) return;
        run({{"cmd", "calib_use"}, {"index", it->row()}, {"use", it->checkState() == Qt::Checked}});
    });
    m_calStd->setMinimumHeight(44);
    v->addWidget(m_calStd);
    connect(rem, &QPushButton::clicked, this, [this] {
        const int r = m_calStd->currentRow();
        if (r >= 0) run({{"cmd", "calib_remove"}, {"kind", "standard"}, {"index", r}});
    });
    m_calNew = fresh;
    fresh->setToolTip("New calibration: start again with no standards. This calibration stays saved.");
    connect(fresh, &QPushButton::clicked, this, [this] {
        const Workflow::Calibration& cal = m_wf->calibration();
        const QString old = cal.number;
        const int ns = int(cal.standards.size()), nu = int(cal.unknowns.size());
        if (QMessageBox::question(this, "New calibration",
                                  QStringLiteral("Start a new calibration? The current one (%1 standard%2, %3 unknown%4) is "
                                                 "cleared from the screen; its file %5 stays in the data folder.")
                                      .arg(ns).arg(ns == 1 ? "" : "s").arg(nu).arg(nu == 1 ? "" : "s")
                                      .arg(cal.file.isEmpty() ? QStringLiteral("(none yet)") : QFileInfo(cal.file).fileName()),
                                  QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        if (run({{"cmd", "calib_new"}})["ok"].toBool() && !old.isEmpty())
            message(QStringLiteral("New calibration started; %1 stays saved.").arg(old));
    });
    connect(m_calStd, &QTableWidget::itemSelectionChanged, this, [this] { m_calRemove->setEnabled(m_calStd->currentRow() >= 0 && !m_calStd->selectedItems().isEmpty()); });
    v->addStretch(1);

    // under the plot (buildMain): the line, then the unknowns (Measure reads one)
    m_calResults = new QWidget;
    auto* rv = new QVBoxLayout(m_calResults);
    rv->setContentsMargins(0, 6, 0, 0);
    rv->setSpacing(6);
    m_calNext = label("", "title");   // what Measure takes next, in plain view
    m_calNext->setTextFormat(Qt::RichText);
    rv->addWidget(m_calNext);
    m_calFit = new QLabel;
    m_calFit->setTextFormat(Qt::RichText);
    m_calFit->setWordWrap(true);
    m_calFit->setProperty("role", "mono");
    rv->addWidget(m_calFit);
    m_calUnk = table({"Unknown", "A", "Conc. ± s"});
    m_calUnk->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_calUnk->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_calUnk->setMinimumHeight(40);
    rv->addWidget(m_calUnk);
    return page;
}

void MainWindow::refreshCalib() {
    if (!m_calStd) return;
    QJsonObject c = m_session.state()["workflow"].toObject()["calibration"].toObject();
    const bool calBusy = m_session.isActive() || m_wf->hasPrompt();
    for (QWidget* w : std::initializer_list<QWidget*>{m_calNm, m_calPath, m_calUnit, m_calZero, m_calLmax, m_calStd, m_calPlan})
        if (w) w->setEnabled(!calBusy);
    if (m_mode == 3 && !c["nm"].isDouble() && !calBusy) {   // a wavelength to start from: λmax of the spectrum shown, else the single wavelength
        double nm = m_swNm->value(), lm, am;
        if (!m_current.isEmpty() && m_current.ordinate == kAbs && lambdaMax(m_current, &lm, &am)) nm = std::round(lm * 2) / 2;
        m_session.handle({{"cmd", "calib_set"}, {"nm", nm}});
        c = m_session.state()["workflow"].toObject()["calibration"].toObject();
    }
    const QString unitRaw = c["unit"].toString("mM"), unit = unitRaw == "uM" ? QStringLiteral("µM") : unitRaw;
    {
        const QSignalBlocker b1(m_calNm), b2(m_calPath), b3(m_calUnit), b4(m_calZero), b5(m_calBy);
        if (!m_calNm->hasFocus()) m_calNm->setValue(c["nm"].isDouble() ? c["nm"].toDouble() : m_calNm->minimum());
        if (!m_calPath->hasFocus()) m_calPath->setValue(c["path_cm"].toDouble(1));
        m_calUnit->setCurrentIndex(std::max(0, m_calUnit->findData(unitRaw)));
        m_calZero->setChecked(c["through_zero"].toBool());
        m_calBy->setCurrentIndex(std::max(0, m_calBy->findData(c["by"].toString("reading"))));
    }
    const bool hasStd = !c["standards"].toArray().isEmpty();
    m_calNew->setEnabled(!calBusy && (hasStd || !c["unknowns"].toArray().isEmpty()));   // nothing to start again from otherwise
    m_calRemove->setEnabled(!calBusy && hasStd && !m_calStd->selectedItems().isEmpty());
    m_calConcUnit->setText(unit);
    {   // the next planned standard not yet measured goes in the concentration field
        QVector<double> plan;
        for (const QString& t : m_calPlan->text().split(QRegularExpression(QStringLiteral("[;,\\s]+")), Qt::SkipEmptyParts)) {
            bool num = false;
            const double x = t.toDouble(&num);
            if (num && x >= 0) plan << x;
        }
        auto measured = [&](double x) {
            for (const QJsonValue& o : c["standards"].toArray())
                if (std::abs(o.toObject()["conc"].toDouble(NAN) - x) <= 1e-9 * std::max(1.0, std::abs(x))) return true;
            return false;
        };
        {   // always the first planned concentration not yet measured (a new calibration starts again from the first)
            QString next;
            for (double x : plan)
                if (!measured(x)) { next = QString::number(x, 'g', 6); break; }
            m_calConc->setText(next);
        }
    }
    if (m_mode == 3 && m_calTabs->currentIndex() == 0 && !m_splitBtn->isChecked()) {   // the title names what is shown
        m_lastName->setText(c["name"].toString().isEmpty() ? QStringLiteral("New calibration") : c["name"].toString());
        const int ns = int(c["standards"].toArray().size()), nu = int(c["unknowns"].toArray().size());
        setReadout(c["nm"].isDouble() ? QStringLiteral("A at %1 nm · %2 standard%3 · %4 unknown%5")
                                                    .arg(c["nm"].toDouble(), 0, 'g', 6).arg(ns).arg(ns == 1 ? "" : "s")
                                                    .arg(nu).arg(nu == 1 ? "" : "s")
                                              : QString());
    }
    {   // spectra: the wavelength can change at any time (every point is read again); readings: fixed once measured
        const bool fixed = hasStd && !m_wf->calibration().scan;
        m_calNm->setReadOnly(fixed);
        m_calNm->setProperty("fixed", fixed);
        repolish(m_calNm);
        m_calLmax->setVisible(!fixed);
    }
    m_calSync = true;
    auto num = [](double x, int prec) { return std::isfinite(x) ? QString::number(x, 'g', prec) : QStringLiteral("–"); };
    QVector<CalibrationPlot::Point> sp, up;
    const QJsonArray st = c["standards"].toArray();
    m_calStd->setRowCount(st.size());
    for (int i = 0; i < st.size(); ++i) {
        const QJsonObject o = st[i].toObject();
        m_calStd->setItem(i, 0, new QTableWidgetItem(num(o["conc"].toDouble(NAN), 5) + " " + unit));
        m_calStd->setItem(i, 1, new QTableWidgetItem(num(o["A"].toDouble(NAN), 4)));
        auto* use = new QTableWidgetItem;
        use->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        use->setCheckState(o["use"].toBool(true) ? Qt::Checked : Qt::Unchecked);
        m_calStd->setItem(i, 2, use);
        for (int k = 0; k < 2; ++k) m_calStd->item(i, k)->setToolTip(o["name"].toString());
        sp << CalibrationPlot::Point{o["name"].toString(), o["conc"].toDouble(NAN), o["A"].toDouble(NAN), o["use"].toBool(true)};
    }
    QString unsure;   // the last unknown whose concentration is uncertain, and what to do
    const QJsonArray un = c["unknowns"].toArray();
    m_calUnk->setRowCount(un.size());
    for (int i = 0; i < un.size(); ++i) {
        const QJsonObject o = un[i].toObject();
        m_calUnk->setItem(i, 0, new QTableWidgetItem(o["name"].toString()));
        m_calUnk->setItem(i, 1, new QTableWidgetItem(num(o["A"].toDouble(NAN), 4)));
        const double sd = o["conc_sd"].toDouble(NAN);
        auto* ci = new QTableWidgetItem(num(o["conc"].toDouble(NAN), 4) + (std::isfinite(sd) ? " ± " + num(sd, 2) : QString()));
        QStringList tip{unit};
        const auto range = [&num](const QJsonValue& v) { return num(v.toDouble(NAN), 2); };
        if (std::isfinite(sd)) tip << QStringLiteral("± %1: standard error. 95 % confidence: ± %2").arg(num(sd, 2), range(o["conc_ci95"]));
        if (o["replicates"].toInt(1) > 1)
            tip << QStringLiteral("Mean of %1: %2 ± %3 %4").arg(o["replicates"].toInt())
                       .arg(num(o["mean_conc"].toDouble(NAN), 4), range(o["mean_conc_sd"]), unit) +
                       (std::isfinite(sd) ? QStringLiteral(" (95 %: ± %1)").arg(range(o["mean_conc_ci95"])) : QString());
        if (o.contains("note")) {
            tip << o["note"].toString();
            unsure = QStringLiteral("%1: %2").arg(o["name"].toString(), o["note"].toString());
        }
        ci->setToolTip(tip.join('\n'));
        m_calUnk->setItem(i, 2, ci);
        up << CalibrationPlot::Point{o["name"].toString(), o["conc"].toDouble(NAN), o["A"].toDouble(NAN), true};
    }
    m_calSync = false;
    for (QTableWidget* t : {m_calStd, m_calUnk})   // as tall as their rows (up to six; three in a low window), so the page stays short
        t->setFixedHeight(t->horizontalHeader()->sizeHint().height() + 26 * std::clamp(t->rowCount(), 1, height() < 790 ? 2 : 6) + 4);
    const QJsonObject fit = c["fit"].toObject();
    const Theme& th = Theme::current();
    if (fit["ok"].toBool()) {
        const double k = fit["slope"].toDouble(), b = fit["intercept"].toDouble(), r2 = fit["r2"].toDouble(NAN),
                     eps = fit["absorptivity"].toDouble(NAN), sEps = fit["absorptivity_sd"].toDouble(NAN);
        const double syx = fit["s_yx"].toDouble(NAN);
        // line 1: the line and ε; line 2 (small): the standard errors; line 3: a warning
        QString t = QStringLiteral("A = %1·c%2  ·  R² %3  ·  n %4")
                        .arg(k, 0, 'g', 4)
                        .arg(fit["through_zero"].toBool() || b == 0 ? QString()
                                                                    : QStringLiteral(" %1 %2").arg(b < 0 ? "−" : "+").arg(std::abs(b), 0, 'g', 3))
                        .arg(std::isfinite(r2) ? QString::number(r2, 'f', 4) : QStringLiteral("–"))
                        .arg(fit["n"].toInt());
        if (std::isfinite(eps))
            t += QStringLiteral("<br><b style='color:%1'>%2 = %3%7 %4</b> at %5 nm, path %6 cm")
                     .arg(th.accent.name(), unitRaw == "mg/L" ? QStringLiteral("a") : QStringLiteral("ε"))
                     .arg(eps, 0, 'g', 4)
                     .arg(unitRaw == "mg/L" ? QStringLiteral("L mg⁻¹ cm⁻¹") : QStringLiteral("L mol⁻¹ cm⁻¹"))
                     .arg(m_wf->calibration().nm, 0, 'g', 6).arg(m_wf->calibration().pathCm, 0, 'g', 4)
                     .arg(std::isfinite(sEps) ? QStringLiteral(" ± %1").arg(sEps, 0, 'g', 2) : QString());
        m_calFit->setToolTip(std::isfinite(syx)
                                 ? QStringLiteral("s(y/x) %1 · s(slope) %2%3").arg(syx, 0, 'g', 2).arg(fit["s_slope"].toDouble(NAN), 0, 'g', 2)
                                       .arg(fit["through_zero"].toBool() ? QString()
                                                                         : QStringLiteral(" · s(intercept) %1").arg(fit["s_intercept"].toDouble(NAN), 0, 'g', 2)) +
                                       QStringLiteral("\n± %1: standard error. 95 % confidence: ± %2").arg(sEps, 0, 'g', 2)
                                           .arg(fit["absorptivity_ci95"].toDouble(NAN), 0, 'g', 2)
                                 : QString());
        if (std::isfinite(r2) && r2 < 0.99)
            t += QStringLiteral("<br><span style='color:%1'>R² below 0.99: check the standards</span>").arg(th.accentHover.name());
        else if (!unsure.isEmpty())
            t += QStringLiteral("<br><span style='color:%1'>%2</span>").arg(th.accentHover.name(), esc(unsure));
        else if (!std::isfinite(syx))
            t += QStringLiteral("<br><span style='color:%1'>No ± yet: measure one more standard</span>").arg(th.accentHover.name());
        m_calFit->setText(t);
    } else {
        m_calFit->setText(hasStd ? QStringLiteral("Measure one more standard for a line.") : QString());
    }
    {   // what Measure takes next
        const QString next = m_calConc->text().trimmed();
        m_calNext->setText(!next.isEmpty() ? QStringLiteral("Next: standard <b style='color:%1'>%2 %3</b>").arg(th.accent.name(), esc(next), unit)
                           : fit["ok"].toBool() ? QStringLiteral("Next: unknowns")
                                                : QStringLiteral("Type the standards' concentrations (left)"));
    }
    m_calPlot->setData(sp, up, fit["slope"].toDouble(NAN), fit["intercept"].toDouble(0), fit["ok"].toBool(), unit,
                       c["nm"].toDouble(NAN));
}

QWidget* MainWindow::buildQueuePage() {
    auto* page = new QWidget;
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(10);
    m_queue = new QTableWidget(0, 3);
    m_queue->setHorizontalHeaderLabels({"#", "Sample", "Status"});
    m_queue->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
    m_queue->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_queue->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Fixed);
    m_queue->setColumnWidth(0, 28);
    m_queue->setColumnWidth(2, 96);
    m_queue->horizontalHeader()->setVisible(false);
    m_queue->verticalHeader()->setVisible(false);
    m_queue->verticalHeader()->setDefaultSectionSize(40);
    m_queue->setShowGrid(false);
    m_queue->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_queue->setItemDelegateForColumn(2, new BadgeDelegate(m_queue));
    m_queue->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed |
                             QAbstractItemView::AnyKeyPressed);
    connect(m_queue, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* it) {
        if (m_queueSync || it->column() != 1) return;
        QJsonArray names;
        for (int r = 0; r < m_queue->rowCount(); ++r) names.append(m_queue->item(r, 1) ? m_queue->item(r, 1)->text() : "");
        run({{"cmd", "queue_set"}, {"names", names}});
    });
    m_queue->setMinimumHeight(84);
    m_queue->setMaximumHeight(170);   // about four names; more scroll in the list
    v->addWidget(m_queue);
    m_queueHint = label("Add or paste sample names.", "muted");
    m_queueHint->setWordWrap(true);
    v->addWidget(m_queueHint);
    auto* row = new QGridLayout;
    row->setSpacing(6);
    auto* paste = ghost("Paste list");
    paste->setToolTip("Sample names from the clipboard: one per line (or separated by tabs, commas, semicolons)");
    connect(paste, &QPushButton::clicked, this, &MainWindow::pasteQueue);
    auto* add = ghost("Add");
    connect(add, &QPushButton::clicked, this, [this] {
        QJsonArray names;
        for (const auto& q : m_wf->queue()) names.append(q.name);
        names.append(QStringLiteral("sample_%1").arg(QChar(char('A' + int(names.size() % 26)))));
        run({{"cmd", "queue_set"}, {"names", names}});
        refreshQueue();
        m_queue->editItem(m_queue->item(m_queue->rowCount() - 1, 1));
    });
    auto* remove = ghost("Remove");
    m_queueRemove = remove;
    connect(remove, &QPushButton::clicked, this, [this] {
        const int r = m_queue->currentRow();
        if (r < 0) return;
        QJsonArray names;
        for (int i = 0; i < m_wf->queue().size(); ++i)
            if (i != r) names.append(m_wf->queue()[i].name);
        run({{"cmd", "queue_set"}, {"names", names}});
    });
    auto* clearQ = ghost("Clear list");
    m_queueClear = clearQ;
    connect(clearQ, &QPushButton::clicked, this, [this] { run({{"cmd", "queue_set"}, {"names", QJsonArray()}, {"fresh", true}}); });
    row->addWidget(paste, 0, 0);
    row->addWidget(add, 0, 1);
    row->addWidget(remove, 1, 0);
    row->addWidget(clearQ, 1, 1);
    v->addLayout(row);
    return page;
}

void MainWindow::buildMenus() {
    auto* file = menuBar()->addMenu("&File");
    file->addAction("&Open…", QKeySequence::Open, this, [this] {
        const QStringList fs = QFileDialog::getOpenFileNames(
            this, "Open", m_wf->currentFolder(),
            "Spectra, series, tables and calibrations (*.csv *.CSV *.jdx *.JDX *.dx *.DX *.spc *.SPC *.uvd *.UVD *.json *.JSON);;"
            "Shimadzu spectra (*.spc *.SPC);;GBC spectra (*.uvd *.UVD);;JCAMP-DX (*.jdx *.JDX *.dx *.DX);;All files (*)");
        openFiles(fs);
    });
    file->addAction("Save the shown spectrum &as…", QKeySequence::SaveAs, this, [this] {
        if (m_current.isEmpty()) return message("No spectrum to save yet.", true);
        QString f = QFileDialog::getSaveFileName(this, "Save the spectrum", m_wf->currentFolder(),
                                                 "CSV (*.csv);;JCAMP-DX (*.jdx *.dx)");
        if (f.isEmpty()) return;
        if (QFileInfo(f).suffix().isEmpty()) f += ".csv";
        QString e;
        if (!saveSpectrumFile(m_current, f, &e)) message(e, true);
        else message("Saved " + f);
    });
    file->addAction("Load a &method…", this, [this] {
        QDir().mkpath(m_wf->methodsDir());
        const QString f = QFileDialog::getOpenFileName(this, "Load a method", m_wf->methodsDir(), "Methods (*.json)");
        if (!f.isEmpty()) loadMethod({{"cmd", "method_load"}, {"path", f}});
        syncMethodBox();
    });
    file->addAction("Save the settings as a me&thod…", this, &MainWindow::saveMethodDialog);
    auto* recent = file->addMenu("&Recent measurements");
    connect(recent, &QMenu::aboutToShow, this, [this, recent] { fillRecentMenu(recent); });
    recent->setProperty("filledWhenOpened", true);
    file->addSeparator();
    file->addAction("&Export today as one sheet", this, [this] {
        const QJsonObject r = run({{"cmd", "export_day"}});
        if (r["ok"].toBool()) message("Saved " + r["path"].toString());
    });
    file->addAction("Open the data &folder", this, [this] {
        QDir().mkpath(m_wf->currentFolder());
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_wf->currentFolder()));
    });
    m_usageAction = file->addAction("&Usage log…", this, &MainWindow::openUsageLog);
    file->addSeparator();
    file->addAction("&Quit", QKeySequence::Quit, this, &QWidget::close);

    // Measure: the same actions as the buttons in the panel on the right
    auto* meas = menuBar()->addMenu("&Measure");
    m_userMenus << meas;
    meas->addAction("&Measure", this, &MainWindow::onBigButton);
    // no Escape shortcut: Escape closing a dialog must never stop a measurement (Banshee, 2026-12-02)
    meas->addAction("&Stop", m_stop, &QPushButton::click);
    meas->addSeparator();
    meas->addAction("New &blank", this, [this] { run(blankRequest()); });
    m_autoZeroAct = meas->addAction("&Auto zero", this, [this] { run({{"cmd", "autozero"}}); });
    meas->addSeparator();
    const QStringList modeNames{"&Measure", "S&eries", "&Queue", "&Calibrate", "Single &wavelength"};
    auto* modes = new QActionGroup(this);
    for (int i = 0; i < modeNames.size(); ++i) {
        QAction* a = new QAction(modeNames[i], this);
        connect(a, &QAction::triggered, this, [this, i] { setMode(i == 0 && m_readWl ? kModeSingleWl : i); });
        a->setCheckable(true);
        a->setChecked(i == 0);
        modes->addAction(a);
        m_modeActions << a;
    }
    for (int i : {0, 1, 2, 3}) meas->addAction(m_modeActions[i]);

    // Instrument: the connection, the lamps (also a click on the lamp status), rarely changed settings, the log
    auto* inst = menuBar()->addMenu("&Instrument");
    m_userMenus << inst;
    m_reconnect = inst->addAction("&Reconnect", this, [this] { run({{"cmd", "reconnect"}}); });
    inst->addSeparator();
    auto* lamps = inst->addMenu("&Lamps");
    m_lampsAct = lamps->menuAction();
    connect(lamps, &QMenu::aboutToShow, this, [this, lamps] { fillLampMenu(lamps); });
    lamps->setProperty("filledWhenOpened", true);
    inst->addAction("Ad&vanced settings…", this, &MainWindow::instrumentSettings);
    inst->addAction("&Check instrument…", this, &MainWindow::checkInstrument)
        ->setToolTip("Noise and drift, wavelength, absorbance (Ph. Eur. 2.2.25)");
    inst->addAction("&Reset (clear a stuck scan)", this, [this] { run({{"cmd", "reset"}}); })
        ->setToolTip("Clear a scan left on the instrument.");
    inst->addSeparator();
    m_logDock = new QDockWidget("Traffic log: every byte both ways (also LibreUVVisCLI --remote log)", this);
    m_logDock->setObjectName("log");
    m_log = new QPlainTextEdit;
    m_log->setObjectName("trafficLog");
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(5000);
    m_log->setMinimumHeight(140);
    m_logDock->setWidget(m_log);
    {   // own title bar: the theme hides Qt's dock buttons, so a plain, visible Hide
        auto* bar = new QFrame;
        bar->setObjectName("logTitle");
        auto* bl = new QHBoxLayout(bar);
        bl->setContentsMargins(10, 4, 6, 4);
        bl->addWidget(label("Traffic log: every byte both ways (also LibreUVVisCLI --remote log)", "muted"), 1);
        auto* close = ghost("Hide  ✕");
        close->setToolTip("Hide the traffic log");
        connect(close, &QPushButton::clicked, m_logDock, &QDockWidget::hide);
        bl->addWidget(close);
        m_logDock->setTitleBarWidget(bar);
    }
    addDockWidget(Qt::BottomDockWidgetArea, m_logDock);
    m_logDock->setVisible(m_wf->settings().value("gui/traffic_log", false).toBool());
    QAction* tl = m_logDock->toggleViewAction();   // checkable: ticked while shown
    tl->setText("&Traffic log");
    connect(m_logDock, &QDockWidget::visibilityChanged, this, [this](bool) {
        if (!isVisible()) return;   // the window closing hides docks too
        m_wf->settings().setValue("gui/traffic_log", !m_logDock->isHidden());
    });
    inst->addAction(tl);
    auto* raw = inst->addAction("Show raw signal (diagnostics)");
    m_rawAct = raw;
    raw->setCheckable(true);
    raw->setToolTip("The light reaching the detector, not the sample's spectrum");
    connect(raw, &QAction::toggled, this, [this](bool on) { m_plot->setShowRaw(on); });
    // the simulated Lambda's detector module (read at the next connect to the simulator)
    auto* sphere = inst->addAction("Simulator: integrating sphere fitted");
    m_simSphere = sphere;
    sphere->setCheckable(true);
    sphere->setChecked(simModule() == "sphere");
    sphere->setToolTip("The simulated Lambda 750 has the integrating sphere instead of the standard detector module "
                       "(from the next connect)");
    connect(sphere, &QAction::toggled, this, [this](bool on) {
        m_wf->settings().setValue("gui/sim_module", on ? "sphere" : "2d");
    });
    // the simulated GBC 920: its compartment, and a start from switched off
    m_simDoor = inst->addAction("Simulator: sample compartment open");
    m_simDoor->setCheckable(true);
    connect(m_simDoor, &QAction::triggered, this, [this](bool on) { run({{"cmd", "sim"}, {"key", "door_open"}, {"value", on}}); });
    m_simColdAct = inst->addAction("Simulator: switch the instrument off and on",
                                   this, [this] { run({{"cmd", "reconnect"}, {"sim_cold", true}}); });
    auto* hide = inst->addAction("Hide idle polling in the log");
    hide->setCheckable(true);
    hide->setChecked(m_logHideIdle);
    connect(hide, &QAction::toggled, this, [this](bool on) { m_logHideIdle = on; });

    auto* view = menuBar()->addMenu("&View");
    m_userMenus << view;
    m_hideModePanel = view->addAction("&Hide mode panel");
    m_hideModePanel->setCheckable(true);
    m_hideModePanel->setShortcut(Qt::Key_F9);
    connect(m_hideModePanel, &QAction::toggled, this, [this](bool on) { setModePanelHidden(on); });

    auto* settings = menuBar()->addMenu("&Settings");
    auto* look = settings->addMenu("&Appearance");
    auto* looks = new QActionGroup(this);
    const QString cur = m_wf->settings().value("gui/theme", "dark").toString();
    for (const auto& [id, text] : {std::pair<QString, QString>{"light", "&Light"}, {"dark", "&Dark"},
                                   {"system", "Same as the &desktop"}}) {
        QAction* a = look->addAction(text, this, [this, id = id] { setTheme(id, true); });
        a->setCheckable(true);
        a->setChecked(id == cur);
        looks->addAction(a);
    }
    settings->addAction("&Users, data folder and blanks…", this, [this] {
        SettingsDialog d(m_wf.get(), this);
        if (d.exec() == QDialog::Accepted) {
            applySignInSetting();
            refreshMethods();
            fillInstSelect();
            refreshToday();
            refresh();
        }
    });
    auto* help = menuBar()->addMenu("&Help");
    help->addAction("&Instructions", QKeySequence::HelpContents, this, [this] { showHelp("instructions", "Instructions"); });
    help->addAction("&Methods and references", this, [this] { showHelp("methods", "Methods and references"); });
    help->addSeparator();
    help->addAction("Report a problem…", this, &MainWindow::reportProblem);
    help->addSeparator();
    help->addAction("About LibreUVVis", this, [this] {
        QMessageBox::about(this, "About LibreUVVis",
                           "<b>LibreUVVis " LIBREUVVIS_VERSION "</b><br>Open software for the PerkinElmer Lambda 750/900, "
                           "the Shimadzu UV-2101PC, the GBC UV/VIS 920 and the VWR UV-3100PC.<br><br>"
                           "Author: <b>C. André Ohlin</b>, Umeå University<br>"
                           "<a href='https://github.com/ohlincha/libreuvvis'>github.com/ohlincha/libreuvvis</a><br><br>"
                           "MIT licence. Fonts: Inter and JetBrains Mono (SIL OFL).<br><br>"
                           "Tested with: UV-2101PC (connection, initialisation, scan), Lambda 750 (connection, "
                           "auto zero, scans), UV/VIS 920 (connection, initialisation, readings, scans, cell changer) and "
                           "UV-3100PC (connection, baseline, scans).<br><br>"
                           "Scripts and agents can control this session: <tt>LibreUVVisCLI --remote state</tt> "
                           "(see AGENTS.md).<br><br>" + m_serverInfo +
                           "<br><br>Not affiliated with PerkinElmer, Shimadzu, GBC or VWR.");
    });

}

// ---------------------------------------------------------------- actions

QJsonObject MainWindow::run(QJsonObject request, bool showError) {
    // Pressing Connect is the operator's consent; pressed from outside it needs --yes (or a port approved before)
    if (request.contains("yes") && m_commands && !m_commands->consent()) request["yes"] = false;
    QJsonObject r = m_session.handle(request);
    if (m_commands && r["error"].toString().startsWith("a real instrument: pass yes=true"))   // said as the window's commands are given
        r["error"] = m_commands->byHand() ? "Not connected, nothing sent: this dialog was filled in from outside. Press Connect at the window and choose the port there."
                                          : "Not connected, nothing sent: this is a real instrument. Once the operator has agreed, give the same command with --yes.";
    if (!r["ok"].toBool() && showError) message(r["error"].toString(), true);
    else if (r["ok"].toBool()) message({});
    refresh();
    return r;
}

void MainWindow::message(const QString& text, bool error) {
    if (error && !text.isEmpty()) ++m_errorCount;
    m_message->setText(text);
    m_message->setProperty("role", error ? "warn" : "muted");
    repolish(m_message);
    m_message->setVisible(!text.isEmpty());
    if (!text.isEmpty()) statusBar()->showMessage(text, 15000);
}

void MainWindow::setMode(int mode) {
    if ((isSeriesMode() || m_mode == 3) && (mode == 0 || mode == 2)) {   // the series' or calibration's title goes with its view
        setReadout({});
        m_lastName->setText(m_current.isEmpty() ? QStringLiteral("No measurement shown")
                            : m_lastName->property("shown").toString().isEmpty() ? m_current.title
                                                                                 : m_lastName->property("shown").toString());
        if (!m_current.isEmpty()) updateReadout();
    }
    m_mode = mode;
    if (mode == 0 || mode == kModeSingleWl) m_readWl = mode == kModeSingleWl;
    applyReadWl();   // the Spectrum / Single wavelength switch holds in every mode
    m_modePages->setCurrentIndex(mode);
    for (int i = 0; i < m_modePages->count(); ++i)   // the stack as tall as the shown page: the colour follows it
        m_modePages->widget(i)->setSizePolicy(QSizePolicy::Preferred, i == mode ? QSizePolicy::Preferred
                                                                                 : QSizePolicy::Ignored);
    {
        static const char* heads[] = {"", "Series", "Queue", "Calibration", "Single wavelength"};
        m_modeHead->setText(QString::fromLatin1(heads[std::clamp(mode, 0, 4)]).toUpper());
        m_modeHead->setVisible(mode == 1 || mode == 2 || mode == 3);
        m_modeBox->setVisible(mode == 1 || mode == 2 || mode == 3);
        m_swResults->setVisible(mode == kModeSingleWl);
        m_calResults->setVisible(mode == 3);
        updateWheel();
    }
    const int shown = mode == kModeSingleWl ? 0 : mode;   // Single wavelength is listed as Measure
    for (int i = 0; i < m_modeButtons.size(); ++i) m_modeButtons[i]->setChecked(i == shown);
    for (int i = 0; i < m_stripButtons.size(); ++i) m_stripButtons[i]->setChecked(i == shown);
    for (int i = 0; i < m_modeActions.size(); ++i) m_modeActions[i]->setChecked(i == shown);
    if (mode != 1) {   // back to single spectra
        m_plot->setOverlay({}, {});
        m_plot->setMainColour({});
        m_plot->setMarkers({}, {});
        m_plot->setSpectra(m_current, m_previous);
        if (mode == 0) showSingles();
        m_wheel->setSpectrum(m_current);
    }
    updateView();
    refreshSeries(true);
    refreshCalib();
    refresh();
}

// The right panel's Spectrum / Single wavelength switch, the same in every mode.
void MainWindow::setReadWl(bool wl) {
    if (m_mode == 3) {   // Calibrate: one way of measuring per calibration
        const Workflow::Calibration& c = m_wf->calibration();
        auto busy = [this] {
            return m_session.isActive() || m_wf->hasPrompt() || m_wf->queueRunning() || m_wf->series().running ||
                   m_wf->series().waitingToStart;
        };
        auto print = [this] {   // what the question was about: every point as it is now
            const QJsonObject c = m_session.state()["workflow"].toObject()["calibration"].toObject();
            return QJsonDocument(QJsonObject{{"s", c["standards"]}, {"u", c["unknowns"]}, {"n", c["name"]}, {"by", c["by"]}})
                .toJson(QJsonDocument::Compact);
        };
        if (wl == !c.scan || busy()) {   // already so, or not now
            refresh();
            return;
        }
        if (!(c.standards.isEmpty() && c.unknowns.isEmpty())) {
            const QByteArray asked = print();
            const QString was = c.scan ? "whole spectra" : "readings", now = wl ? "readings" : "whole spectra";
            const auto a = QMessageBox::question(
                this, "New calibration",
                QStringLiteral("This calibration was measured by %1. Start a new calibration measured by %2?\n\n"
                               "The current one stays saved.").arg(was, now));
            if (a != QMessageBox::Yes || busy() || m_mode != 3 || print() != asked) {   // the same calibration, still idle?
                refresh();
                return;
            }
            if (!run({{"cmd", "calib_new"}})["ok"].toBool()) return;
        }
    }
    m_readWl = wl;
    m_wf->settings().setValue("gui/read_wl", wl);
    if (m_mode == 0 || m_mode == kModeSingleWl) setMode(wl ? kModeSingleWl : 0);
    else applyReadWl();
    refresh();
}

void MainWindow::applyReadWl() {
    if (!m_whatWl || !m_calBy) return;
    const bool wl = m_readWl;
    const Workflow::Series& sr = m_wf->series();
    if (m_mode == 1 && !sr.running && !sr.waitingToStart) {
        if ((wl ? m_whatWl : m_whatScan)->isChecked()) return;
        (wl ? m_whatWl : m_whatScan)->setChecked(true);
    } else if (m_mode == 3) {
        // an empty calibration takes the switch's way of measuring; one with points keeps its own (the switch shows it)
        const Workflow::Calibration& c = m_wf->calibration();
        const bool busy = m_session.isActive() || m_wf->hasPrompt();
        if (c.standards.isEmpty() && c.unknowns.isEmpty() && !busy && c.scan == wl)
            m_session.handle({{"cmd", "calib_set"}, {"by", wl ? "reading" : "scan"}});
        m_readWl = !m_wf->calibration().scan;
    }
}

// Measure reads at one wavelength (no scan): the range, step and scan time do not apply.
bool MainWindow::readsOneWavelength() const {
    if (m_mode == kModeSingleWl) return true;
    if (m_mode == 3) return !m_wf->calibration().scan;   // the calibration says how it is measured
    if (m_mode == 1) return !seriesIsScan();
    return false;
}

// What the next series measures (the Spectrum / Single wavelength switch); fixed only while one runs.
bool MainWindow::seriesIsScan() const {
    const Workflow::Series& s = m_wf->series();
    if (m_mode == kModeSingleWl) return false;
    if (s.running || s.waitingToStart) return s.fullScan;
    return m_whatScan && m_whatScan->isChecked();
}

// What the series on screen measured (a running, finished or opened one).
bool MainWindow::shownSeriesIsScan() const {
    const Workflow::Series& s = m_wf->series();
    if (m_mode == kModeSingleWl) return false;
    if (s.running || s.waitingToStart) return s.fullScan;
    if (m_loadedSeries) return m_loadedScan;
    if (s.ended.isValid()) return s.fullScan;
    return m_whatScan && m_whatScan->isChecked();
}

void MainWindow::updateView() {
    if (!m_viewTabs) return;
    const bool series = isSeriesMode(), scan = series && shownSeriesIsScan(), calib = m_mode == 3;
    const bool samples = m_mode == kModeSingleWl;
    m_samplesBox->setVisible(samples);
    m_unitA->setVisible(false);   // A or %T is chosen once, with Ordinate (right panel)
    m_unitT->setVisible(false);
    m_spectraBtn->setVisible(m_mode == 0);
    if (m_styleBar) {   // the plot style: Spectrum and Series spectra; the other views draw one spectrum over another
        const bool calSpectra = calib && (m_splitBtn->isChecked() || m_calTabs->currentIndex() == 1);
        const bool styled = m_mode == 0 || scan || calSpectra;
        m_styleBar->setVisible(styled);
        // a series of spectra: A vs t is the time plot below; the spectra above (Split view) are then overlaid
        const int st = m_styleBar->style() == PlotStyleBar::kAtWavelength && scan ? PlotWidget::Overlay : m_styleBar->style();
        m_plot->setStyle(styled ? st : PlotWidget::Overlay);
        m_timeSave->setVisible(!scan);   // (the plot bar has Export there)
    }
    if (samples) {
        m_tabRow->setVisible(false);
        m_plot->setVisible(false);
        m_timeBox->setVisible(false);
        m_calPlot->setVisible(false);
        refreshSamples(true);
        return;
    }
    m_tabRow->setVisible(scan || calib);
    m_viewTabs->setVisible(false);   // (wavelengths: the style bar's A vs t)
    if (m_styleBar) m_styleBar->setSeriesMode(scan);
    m_calTabs->setVisible(calib);
    m_splitBtn->setVisible((scan && !m_picks.isEmpty()) || calib);
    m_pickHint->setVisible(false);
    m_plot->setPicking(scan);
    m_calPlot->setVisible(calib && (m_splitBtn->isChecked() || m_calTabs->currentIndex() == 0));
    if (calib) {
        const bool spectra = m_splitBtn->isChecked() || m_calTabs->currentIndex() == 1;
        if (spectra) showCalSpectra();
        const bool at = spectra && m_atPlot && m_styleBar && m_styleBar->style() == PlotStyleBar::kAtWavelength;
        m_plot->setVisible(spectra && !at);
        if (m_atPlot) m_atPlot->setVisible(at);
        if (at) refreshAtPlot();
        m_timeBox->setVisible(false);
        return;
    }
    bool showPlot = true, showTime = false;
    if (series && !scan) { showPlot = false; showTime = true; }
    else if (scan) {
        if (m_splitBtn->isChecked() && !m_picks.isEmpty()) showTime = true;
        else { showTime = m_styleBar && m_styleBar->style() == PlotStyleBar::kAtWavelength; showPlot = !showTime; }
    }
    const bool at = !scan && showPlot && m_atPlot && m_styleBar && m_styleBar->isVisibleTo(this) &&
                    m_styleBar->style() == PlotStyleBar::kAtWavelength;
    m_plot->setVisible(showPlot && !at);
    if (m_atPlot) m_atPlot->setVisible(at);
    m_timeBox->setVisible(showTime);
    if (at) refreshAtPlot();
}

// Calibrate, Spectra tab: every standard's and unknown's spectrum (measured by spectrum), in measurement order.
void MainWindow::showCalSpectra() {
    const Workflow::Calibration& cal = m_wf->calibration();
    QVector<Spectrum> list;
    for (const auto* v : {&cal.standards, &cal.unknowns})
        for (const Workflow::CalPoint& p : *v)
            if (!p.spectrum.isEmpty()) {
                Spectrum sp = p.spectrum;
                if (sp.title.isEmpty()) sp.title = p.name;
                list << sp;
            }
    if (list.isEmpty()) return;   // readings only: the last spectrum shown stays
    std::sort(list.begin(), list.end(), [](const Spectrum& a, const Spectrum& b) { return a.time < b.time; });
    const Theme& th = Theme::current();
    Spectrum main = list.takeLast();
    QVector<QColor> cols;
    for (int i = 0; i < list.size(); ++i) cols << th.series(i);
    m_plot->setOverlay(list, cols);
    m_plot->setMainColour(th.series(int(list.size())));
    m_plot->setSpectra(main, {});
    m_styleBar->showAutoValue(m_plot->autoStackOffset());
}

// At λ: A at the chosen wavelength in each spectrum on the plot, in measurement order (λmax of the latest at first).
void MainWindow::refreshAtPlot() {
    if (!m_atPlot || !m_styleBar || !m_atPlot->isVisibleTo(this)) return;
    const QVector<Spectrum> shown = m_plot->shownSpectra();
    if (!m_styleBar->atNmSet() && !shown.isEmpty()) {
        double lm, am;
        if (lambdaMax(shown.last(), &lm, &am)) m_styleBar->setAtNm(std::round(lm * 2) / 2);
    }
    const double nm = m_styleBar->atNm();
    QStringList names;
    QVector<double> a;
    for (const Spectrum& sp : shown) {
        names << sp.title;
        a << valueAt(sp, nm);
    }
    const QString unit = shown.isEmpty() ? QStringLiteral("A") : shown.last().ordinate == kAbs ? QStringLiteral("A") : shown.last().ordinate;
    m_atPlot->setSamples(names, a, {}, "Spectrum", QStringLiteral("%1 at %2 nm").arg(unit).arg(nm, 0, 'g', 6));
}

// A series: a wavelength for "A vs t" (a click on the spectra, or Add); the view switches to it
void MainWindow::addPick(double nm) {
    nm = std::round(nm * 2) / 2;
    bool have = false;
    for (double p : m_picks) have = have || std::abs(p - nm) < 0.25;
    if (!have) m_picks << nm;
    m_styleBar->setPicks(m_picks);
    if (m_styleBar->style() != PlotStyleBar::kAtWavelength) m_styleBar->setStyle(PlotStyleBar::kAtWavelength);
    refreshSeries(true);
    updateView();
}

void MainWindow::clearPicks() {
    m_picks.clear();
    {   // nothing to plot against time: no split view either
        QSignalBlocker b(m_splitBtn);
        m_splitBtn->setChecked(false);
    }
    m_styleBar->setPicks(m_picks);
    m_plot->setMarkers({}, {});
    refreshSeries(true);
    updateView();
}

// not the accent (amber), which marks λmax
QColor MainWindow::pickColour(int i) const { return Theme::current().series(i + 1); }

// The series spectra (full scans), read from their files once.
void MainWindow::loadSeriesSpectra() {
    const auto& data = m_loadedSeries ? m_loadedPoints : m_wf->series().data;
    for (int i = m_seriesSpec.size(); i < data.size(); ++i) {
        Spectrum sp;
        QString e;
        if (data[i].file.isEmpty() || !readSpectrumFile(data[i].file, &sp, &e)) sp = {};
        m_seriesSpec << sp;
    }
}

void MainWindow::saveTimeCsv() {
    if (m_timeT.isEmpty()) return message("Nothing to save yet.", true);
    QString f = QFileDialog::getSaveFileName(this, "Save absorbance against time", m_wf->currentFolder() + "/" +
                                             (m_timeName.isEmpty() ? QStringLiteral("time") : m_timeName) + "_time.csv",
                                             "CSV (*.csv)");
    if (f.isEmpty()) return;
    if (QFileInfo(f).suffix().isEmpty()) f += ".csv";
    QFile out(f);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return message("Can't write " + f, true);
    QStringList head{"time_s"};
    for (const QString& l : m_timeLabels) head << "A_" + QString(l).remove(' ');
    out.write((head.join(',') + "\n").toUtf8());
    for (int i = 0; i < m_timeT.size(); ++i) {
        QStringList c{QString::number(m_timeT[i], 'f', 3)};
        for (double v : m_timeV[i]) c << (std::isfinite(v) ? QString::number(v, 'g', 7) : QString());
        out.write((c.join(',') + "\n").toUtf8());
    }
    message("Saved " + f);
}
void MainWindow::setTheme(const QString& name, bool save) {
    if (save) m_wf->settings().setValue("gui/theme", name);
    Theme::apply(qobject_cast<QApplication*>(QCoreApplication::instance()), name);
    m_measure->setProperty("iconMeasure", QVariant());   // drawn in the theme's colours below
    m_measure->setIcon(measureIcon());
    m_measure->setProperty("iconMeasure", QVariant::fromValue(m_measure->icon()));
    for (QWidget* w : findChildren<QWidget*>()) w->update();
    m_todayKey.clear();
    refreshToday();
    refresh();
    onSpectrum();
}

void MainWindow::lampMenu() {
    QMenu m(this);
    fillLampMenu(&m);
    m.exec(QCursor::pos());
}

void MainWindow::fillLampMenu(QMenu* menu) {
    QMenu& m = *menu;
    m.clear();
    const QJsonObject st = m_session.state();
    if (!st["connected"].toBool()) {
        m.addAction("Connect first")->setEnabled(false);
        return;
    }
    const QJsonArray lamps = st["capabilities"].toObject()["lamps"].toArray();
    if (lamps.isEmpty()) {
        m.addAction("Lamp switching is not available for this instrument")->setEnabled(false);
        return;
    }
    const QJsonObject idn = st["identity"].toObject();
    for (const QJsonValue& v : lamps) {
        const QString key = v.toObject()["key"].toString(), name = v.toObject()["label"].toString();
        const QString now = idn[key].toString();   // "on", "off", or empty: not known (Lambda 750 until switched)
        auto add = [&](bool on) {
            const QString text = now.isEmpty() ? QStringLiteral("%1: switch %2").arg(name, on ? "on" : "off")
                                               : QStringLiteral("%1 is %2: switch %3").arg(name, now, on ? "on" : "off");
            QAction* a = m.addAction(text, this, [this, key, name, on] {
                if (!on && QMessageBox::question(this, "Switch a lamp off",
                        "Switch the " + name.left(1).toLower() + name.mid(1) +
                            " off? Switched on again, it needs several minutes to stabilise.") != QMessageBox::Yes)
                    return;
                run({{"cmd", "lamp"}, {"name", key}, {"on", on}});
            });
            a->setProperty("command", QStringLiteral("instrument.lamps.%1-%2").arg(key, on ? "on" : "off"));   // whatever its state
        };
        if (now != "on") add(true);
        if (now != "off") add(false);
    }
}

void MainWindow::checkInstrument() {
    if (!m_checkDialog) {
        m_checkDialog = new CheckDialog(&m_session, m_wf.get(), [this](const QJsonObject& r) { return run(r); }, this);
        m_checkDialog->setAttribute(Qt::WA_DeleteOnClose);
    }
    m_checkDialog->refresh();
    m_checkDialog->show();
    m_checkDialog->raise();
    m_checkDialog->activateWindow();
}

void MainWindow::instrumentSettings() {
    const QJsonObject st = m_session.state();
    const QJsonArray schema = st["capabilities"].toObject()["settings"].toArray();
    if (!st["connected"].toBool()) return message("Connect first.", true);
    if (schema.isEmpty()) return message("No instrument settings are known for this instrument.", true);
    InstrumentSettingsDialog d(schema, st["instrument_settings"].toObject(), this);
    if (d.exec() != QDialog::Accepted) return;
    QJsonObject r = d.values();
    r["cmd"] = "instrument";
    run(r);
}

void MainWindow::connectDialog() {
    if (m_session.isConnected()) return;
    ConnectDialog d(&m_session, m_wf.get(), m_kind, this);
    if (d.exec() != QDialog::Accepted) return;
    const bool yes = !m_commands || m_commands->consent(&d);
    QJsonObject r{{"cmd", "connect"}, {"instrument", d.instrument()}, {"port", d.port()}, {"dry_run", d.dryRun()}, {"yes", yes}};
    if (d.vwrEntry() > 0) r["vwr_entry"] = d.vwrEntry();
    if (d.vwrEntry() > 0 && !d.vwrSerial().isEmpty()) r["vwr_serial"] = d.vwrSerial();
    m_askVwrNumber = d.instrument() == "uv3100pc" && !d.property("usedFromOutside").toBool();
    if (m_simCold && d.port().startsWith("sim")) r["sim_cold"] = true;
    if (d.port().startsWith("sim") && d.instrument() == "lambda750") r["sim_module"] = simModule();
    const QJsonObject answer = run(r);
    if (!answer["ok"].toBool()) m_askVwrNumber = false;   // no connect job: nothing to ask after it
    if (yes || answer["ok"].toBool()) {                  // a port only named from outside is not offered to the next one at the window
        m_kind = d.instrument();
        m_wf->settings().setValue("gui/last_instrument", m_kind);
        m_wf->settings().setValue("gui/last_port", d.port());
    }
    showChanged(answer);
}

// VWR UV-3100PC: after the first link of an instrument whose number is not known here, ask once for the number written
// on its front (kept in this computer's vwr-instruments.ini). Cancel: asked again at the next link.
void MainWindow::askVwrNumber() {
    const QJsonObject st = m_session.state(), id = st["identity"].toObject();
    const QString serial = id["serial"].toString();
    if (st["simulated"].toBool() || id["simulated"].toBool() || serial.isEmpty()) return;
    // the selected serial is confirmed only when the instrument reported the same; on a mismatch nothing is asked
    const QString match = id["serial_match"].toString();
    if (match == "mismatch") return message(st["identity_warning"].toString(), true);
    if (id.contains("instrument_number")) return;
    bool ok = false;
    const QString linked = match == "match" ? QStringLiteral("Linked to %1.").arg(serial)
                                            : QStringLiteral("Linked with the entry for %1 (the instrument did not report its serial).").arg(serial);
    const int n = QInputDialog::getInt(this, "Instrument number",
                                       linked + " Which number is written on the front of this instrument?",
                                       1, 1, 999, 1, &ok);
    if (!ok) return;
    {   // the dialog was open a while: still connected to that instrument, and no other serial reported meanwhile
        const QJsonObject st2 = m_session.state(), id2 = st2["identity"].toObject();
        if (!st2["connected"].toBool() || id2["serial"].toString() != serial || id2["key_entry"] != id["key_entry"]) return;
        if (id2["serial_match"].toString() == "mismatch") return message(st2["identity_warning"].toString(), true);
    }
    const QJsonObject r = run({{"cmd", "vwr_number"}, {"number", n}, {"serial", serial}});
    if (r["ok"].toBool()) message(QStringLiteral("%1 is instrument %2 on this computer.").arg(serial).arg(n));
}

QString MainWindow::simKind() const {
    const QString k = m_wf->settings().value("gui/sim_instrument", "lambda750").toString();
    return driverKinds().contains(k) ? k : QStringLiteral("lambda750");
}

void MainWindow::selectInstrument(const QString& kind) {
    if (m_session.isConnected() || m_session.isActive() || (kind != "gbc920" && m_session.kind() != "gbc920")) return;
    showChanged(m_session.handle({{"cmd", "select"}, {"instrument", kind}}));
}

void MainWindow::showChanged(const QJsonObject& r) {
    QStringList l;
    for (const QJsonValue& v : r["changed"].toArray()) l << v.toString();
    if (!l.isEmpty()) message("Settings changed for this instrument: " + l.join(", ") + ".");
}

QString MainWindow::simModule() {
    return m_wf->settings().value("gui/sim_module", "2d").toString();
}

void MainWindow::offerInitialise() {
    const QString name = m_wf->settings().nickname(m_kind);
    QDialog d(this);
    d.setWindowTitle(name + " is not initialised");
    d.setMinimumWidth(520);
    auto* v = new QVBoxLayout(&d);
    v->setSpacing(12);
    auto* head = new QLabel("Initialise the " + name + "?");
    head->setWordWrap(true);
    head->setStyleSheet("font-size: 16px; font-weight: 600;");
    auto* text = new QLabel(m_kind == "gbc920"
                                ? "Take out all cuvettes. Close the sample compartment. Keep it closed, and the instrument on and "
                                  "connected (about 3 min). The cell changer moves to its first position."
                                : "Close the sample compartment. Keep it closed, and the instrument on and connected (about "
                                  "4.5 min).");
    text->setWordWrap(true);
    v->addWidget(head);
    v->addWidget(text);
    auto* bb = new QDialogButtonBox;
    auto* go = bb->addButton("Initialise", QDialogButtonBox::AcceptRole);
    go->setProperty("primary", true);
    go->setDefault(true);
    bb->addButton("Not now", QDialogButtonBox::RejectRole);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    v->addWidget(bb);
    if (!m_demoInit && d.exec() != QDialog::Accepted) return;
    QJsonObject r{{"cmd", "initialise"}};
    if (m_simCold) r["sim_cold"] = true;
    run(r);
}

void MainWindow::refreshInit(const QJsonObject& st) {
    const QJsonObject in = st["initialise"].toObject();
    const bool running = in["running"].toBool();
    if (!running && !m_initShown) return;
    if (!running && st["busy"].toBool() && st["job"].toString() != "connect") {   // the next job has started
        m_initDlg->accept();
        return;
    }
    if (!m_initDlg) {
        m_initDlg = new QDialog(this);
        m_initDlg->setObjectName("initWindow");
        m_initDlg->setModal(true);   // nothing else while the self-test runs
        m_initDlg->setMinimumWidth(520);
        auto* v = new QVBoxLayout(m_initDlg);
        v->setSpacing(10);
        m_initHead = new QLabel;
        m_initHead->setWordWrap(true);
        m_initHead->setStyleSheet("font-size: 16px; font-weight: 600;");
        m_initBar = new QProgressBar;
        m_initBar->setRange(0, 12);
        m_initBar->setTextVisible(false);
        m_initLeft = label("", "muted");
        m_initSteps = new QLabel;
        m_initSteps->setTextFormat(Qt::RichText);
        m_initSteps->setWordWrap(true);
        m_initSteps->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        m_initSteps->setMinimumHeight(m_initSteps->fontMetrics().lineSpacing() * 14);   // all steps, no jumping
        m_initClose = new QPushButton("Close");
        m_initClose->setObjectName("initClose");
        m_initClose->setProperty("primary", true);
        connect(m_initClose, &QPushButton::clicked, this, [this] {
            const QJsonObject now = m_session.state();   // Cancel stops the start itself, never another job
            if (now["initialise"].toObject()["running"].toBool() || now["job"].toString() == "connect")
                m_session.handle({{"cmd", "stop"}});
            else m_initDlg->accept();
        });
        v->addWidget(m_initHead);
        v->addWidget(m_initBar);
        v->addWidget(m_initLeft);
        v->addWidget(m_initSteps, 1);
        v->addWidget(m_initClose, 0, Qt::AlignRight);
        connect(m_initDlg, &QDialog::finished, this, [this] { m_initShown = false; });
    }
    const QString name = m_wf->settings().nickname(st["instrument"].toString().isEmpty() ? m_kind : st["instrument"].toString());
    const auto open = [this] {
        if (!m_initDlg->isVisible()) {
            m_initDlg->adjustSize();
            m_initDlg->show();
        }
        m_initShown = true;
    };
    const QString kind = st["instrument"].toString().isEmpty() ? m_kind : st["instrument"].toString();
    const bool gbc = kind == "gbc920", lambda = kind == "lambda750";
    const QString step = st["connect_step"].toString();   // what it does now
    const QJsonArray steps = in["steps"].toArray();   // what it has reported
    const int count = steps.size();
    const auto timeLeft = [](int s) {
        return s >= 60 ? QStringLiteral("about %1 min %2 s left").arg(s / 60).arg(s % 60, 2, 10, QChar('0'))
               : s > 5 ? QStringLiteral("about %1 s left").arg(s) : QStringLiteral("a few seconds left");
    };
    QStringList lines;
    bool failed = false;
    for (const QJsonValue& s : steps) {
        const QString t = s.toString();
        const bool ok = gbc || lambda || t.endsWith("passed");
        failed |= !ok;
        lines << QStringLiteral("<span style='color:%1'>%2</span> %3")
                     .arg(ok ? Theme::current().green.name() : "#e53935", ok ? "✓" : "✗", t.toHtmlEscaped());
    }
    m_initDlg->setWindowTitle((lambda ? "Starting " : "Initialising ") + name);
    m_initBar->setVisible(running || !gbc);
    m_initClose->setText("Close");
    m_initClose->setVisible(!running);
    if (gbc) {
        const int left = int(in["left_s"].toDouble()), total = st["progress"].toObject()["total"].toInt();
        const bool lid = step.startsWith("Close the sample"), waiting = lid && left == total;
        if (running) {
            m_initBar->setRange(0, std::max(1, total));
            m_initBar->setValue(total - left);
            m_initHead->setText(lid ? "Lid open. Close the sample compartment. Keep the beam empty."
                                    : "Initialising " + name + ". Keep the lid closed and the beam empty. Don't switch off or disconnect.");
            m_initLeft->setText(waiting ? QStringLiteral("Starts when the lid is closed.")
                                : left == total ? QStringLiteral("Takes about 3 min.")
                                : "Takes about 3 min · " + timeLeft(left));
            if (!lid) lines << QStringLiteral("<span style='color:%1'>…</span>").arg(Theme::current().faint.name());
            m_initClose->setText("Cancel");
            m_initClose->setVisible(waiting);
        } else {
            const bool ok = st["connected"].toBool(), zero = st["identity"].toObject().contains("a0");
            m_initHead->setText(ok ? name + " is ready." : "Not initialised: " + st["last_error"].toString());
            m_initLeft->setText(!ok ? QStringLiteral("Connect to try again.")
                                : zero ? QString() : QStringLiteral("No zero at 800 nm. Measure a blank first."));
        }
    } else if (lambda) {
        static const QStringList phases{"Power-on", "Slit calibration", "0 %T calibration"};
        const int at = st["progress"].toObject()["done"].toInt();   // phases behind it
        m_initBar->setRange(0, phases.size());
        if (running) {
            m_initBar->setValue(at);
            m_initHead->setText(name + " is starting. Don't switch off, disconnect or open the sample compartment.");
            m_initLeft->setText(at < phases.size() ? QStringLiteral("Step %1 of 3 · takes about 1 min").arg(at + 1) : step);
            if (at < phases.size())
                lines << QStringLiteral("<span style='color:%1'>… %2</span>").arg(Theme::current().faint.name(), phases[at]);
            m_initClose->setText("Cancel");
            m_initClose->setVisible(at < phases.size());
        } else {
            const bool ok = st["connected"].toBool();
            if (ok) m_initBar->setValue(phases.size());
            m_initHead->setText(ok ? name + " is ready." : "Not connected: " + st["last_error"].toString());
            m_initLeft->setText(ok ? QString() : QStringLiteral("Connect to try again."));
        }
    } else {
        m_initBar->setRange(0, 12);
        m_initBar->setValue(count);
        if (running) {
            lines << QStringLiteral("<span style='color:%1'>… step %2/12</span>").arg(Theme::current().faint.name()).arg(count + 1);
            m_initHead->setText("Initialising " + name + ". Don't switch off, disconnect or open the sample compartment.");
            m_initLeft->setText(QStringLiteral("Step %1 of 12 · %2").arg(std::min(count + 1, 12)).arg(timeLeft(int(in["left_s"].toDouble()))));
        } else {
            const bool ok = st["connected"].toBool() && count == 12 && !failed;
            m_initHead->setText(ok ? "All 12 steps passed. " + name + " is ready."
                                   : "Initialisation failed: " + st["last_error"].toString());
            m_initLeft->setText(ok ? QString() : QStringLiteral("Switch the instrument off and on, then initialise again."));
        }
    }
    m_initSteps->setText(lines.join("<br>"));
    open();
}

void MainWindow::fillInstSelect() {
    for (const QString& k : driverKinds()) m_instSelect->setItemText(m_instSelect->findData(k), chipName(m_wf->settings().nickname(k), k));
}

// Names for the commands (WindowCommands) where the caption says too little; the others are named after their caption.
void MainWindow::nameControls() {
    const auto name = [](QObject* o, const char* n) { if (o) o->setProperty("command", n); };
    name(m_plot, "main.plot"), name(m_samplesTable, "main.samples"), name(m_samplesToggle, "main.show-samples");
    name(m_samplesRepeat, "main.samples-repeat"), name(m_samplesDelete, "main.samples-delete");
    name(m_viewTabs, "main.view"), name(m_calTabs, "main.calibration-view"), name(m_splitBtn, "main.split-view");
    name(m_timeSave, "main.export-absorbance-against-time"), name(m_ratioNm, "left.absorbance-at");
    name(m_spectraBtn, "main.spectra"), name(m_unitA, "main.y-axis-absorbance"), name(m_unitT, "main.y-axis-transmittance"), name(m_clearBtn, "panel.clear");
    name(m_promptBlank, "main.blank-name"), name(m_promptGo, "main.continue"), name(m_promptSkip, "main.scan-without-a-blank");
    name(m_calNm, "left.calibration-wavelength"), name(m_calPath, "left.calibration-path-length"), name(m_calUnit, "left.concentration-unit");
    name(m_calBy, "left.calibration-measure-by"), name(m_calConc, "left.standard-concentration"), name(m_calPlan, "left.planned-concentrations");
    name(m_calZero, "left.line-through-zero"), name(m_calStd, "left.standards"), name(m_calUnk, "left.unknowns");
    name(m_calRemove, "left.remove-standard"), name(m_calNew, "left.new-calibration"), name(m_calLmax, "left.calibration-at-maximum");
    name(m_everyN, "left.series-every"), name(m_everyUnit, "left.series-every-unit"), name(m_forN, "left.series-for");
    name(m_forUnit, "left.series-for-unit"), name(m_whenAt, "left.series-delayed-start"), name(m_atTime, "left.series-start-at");
    name(m_wavelengths, "left.series-wavelengths");
    name(m_queue, "left.queue-list"), name(m_queueRemove, "left.queue-remove"), name(m_queueClear, "left.queue-clear");
    name(m_start, "panel.start"), name(m_end, "panel.end"), name(m_step, "panel.step"), name(m_stepBox, "panel.step-choice");
    name(m_slit, "panel.slit"), name(m_slitBox, "panel.slit-choice"), name(m_resp, "panel.averaging-time"), name(m_avgBox, "panel.averaging-time-choice");
    name(m_speed, "panel.scan-speed"), name(m_swNm, "panel.single-wavelength-at"), name(m_swSeconds, "panel.single-wavelength-for");
    name(m_sample, "panel.sample-name"), name(m_connectBtn, "top.connect"), name(m_simKind, "left.simulated-instrument");
    name(findChild<QPushButton*>("userChip"), "top.user-menu"), name(m_operator, "top.user"), name(m_simDoor, "instrument.simulated-compartment-open"), name(m_simColdAct, "instrument.simulated-off-and-on");
    name(m_sampleCell, "panel.sample-cell"), name(m_blankCell, "panel.blank-cell"), name(m_activity, "window.activity");
    name(m_simSphere, "instrument.simulated-integrating-sphere");
    static const char* modes[]{"measure", "series", "queue", "calibrate"};
    for (int i = 0; i < 4; ++i) {
        name(m_modeButtons.value(i), qPrintable(QStringLiteral("left.mode-") + modes[i]));
        name(m_modeActions[i], qPrintable(QStringLiteral("measure.mode-") + modes[i]));
    }
}

// Why the instrument menu (or the simulated instrument) cannot change now ("": it can). The simulator is named as such.
QString MainWindow::changeRefusal() const {
    const bool sim = m_instSelect->simulator() || m_session.state()["simulated"].toBool();   // (also between a series' points)
    if (m_disconnectWhenIdle) return QStringLiteral("Disconnecting. Choose again when it has stopped.");
    if (m_wf->series().running || m_wf->series().waitingToStart)
        return sim ? QStringLiteral("A simulated time series is running. Stop it first.") : QStringLiteral("A time series is running. Stop it first.");
    if (m_wf->queueRunning())
        return sim ? QStringLiteral("A simulated queue is running. Stop it first.") : QStringLiteral("A queue is running. Stop it first.");
    if (m_session.isActive()) {
        if (!m_session.isConnected())   // connecting, or initialising before the connection
            return sim ? QStringLiteral("The simulator is starting. Wait until it is ready.") : QStringLiteral("Connecting. Press Cancel first.");
        return sim ? QStringLiteral("A simulated measurement is running. Stop it first.") : QStringLiteral("A measurement is running. Stop it first.");
    }
    return {};
}

// What quitting now would stop, as a question ("": nothing runs). The simulator's activities are named as simulated.
QString MainWindow::quitQuestion() const {
    const bool sim = m_instSelect->simulator() || m_session.state()["simulated"].toBool();   // (also between a series' points)
    if (m_wf->series().running || m_wf->series().waitingToStart)
        return sim ? QStringLiteral("Quit? The simulated time series stops; the points so far are saved.")
                   : QStringLiteral("Quit? The time series stops; the points so far are saved.");
    if (m_wf->queueRunning())
        return sim ? QStringLiteral("Quit? The simulated queue stops.") : QStringLiteral("Quit? The queue stops.");
    if (m_session.isActive()) {
        if (!m_session.isConnected())
            return sim ? QStringLiteral("Quit? The simulator is starting.") : QStringLiteral("Quit? The instrument is being connected.");
        return sim ? QStringLiteral("Quit? The simulated measurement in progress stops.")
                   : QStringLiteral("Quit? The measurement in progress stops.");
    }
    return {};
}

// Back from the simulator to the instrument chosen before it (none: no instrument), not connected. Refused (and said) while
// something runs. The command line's "simulator off".
void MainWindow::leaveSimulator() {
    if (m_instSelect->simulator()) {
        const QString to = m_instSelect->before();
        if (onInstrumentChosen(to)) m_instSelect->select(to);
    }
    refresh();
}

// The instrument menu: an instrument just ends the connection there is (Connect connects), the simulator (it plays the
// instrument chosen in the left panel) starts at once. Refused while anything runs, with the reason.
bool MainWindow::onInstrumentChosen(const QString& to) {
    if (const QString why = changeRefusal(); !why.isEmpty()) {
        message(why, true);
        return false;
    }
    if (m_wf->hasPrompt()) run({{"cmd", "cancel"}});   // a question about the old instrument's blank or sample
    const QScopedValueRollback<bool> switching(m_switching, true);   // (the disconnect refreshes the window too)
    if (m_session.isConnected()) run({{"cmd", "disconnect"}});
    m_wf->dropSimulatedBlank();   // (a simulated blank is never shown nor used for another connection)
    // out of the simulator: its connection, blank, calibration, samples and queue go; the session takes the instrument
    // chosen (or the last one) in place of the simulated one
    const bool left = to != InstrumentMenu::simulatorKey() && m_session.state()["simulated"].toBool();
    if (to != InstrumentMenu::simulatorKey()) m_wf->leaveSimulator();
    if (to == InstrumentMenu::simulatorKey()) {
        m_kind = simKind();
        QJsonObject r{{"cmd", "connect"}, {"instrument", m_kind}, {"port", "sim:" + m_kind}, {"yes", true}};
        if (m_kind == "lambda750") r["sim_module"] = simModule();
        if (m_simCold) r["sim_cold"] = true;
        showChanged(run(r));
    } else if (to != InstrumentMenu::noneKey()) {
        m_kind = to;
        m_wf->settings().setValue("gui/last_instrument", m_kind);
        if (left && m_session.kind() != m_kind) showChanged(m_session.handle({{"cmd", "select"}, {"instrument", m_kind}}));
        else selectInstrument(m_kind);
    } else {   // no instrument (back from the simulator): the instrument chosen last, not the simulated one
        m_kind = m_wf->settings().value("gui/last_instrument", "lambda750").toString();
        if (left && m_session.kind() != m_kind) m_session.handle({{"cmd", "select"}, {"instrument", m_kind}});
    }
    refresh();
    return true;
}

// Connect to the chosen instrument (through the port dialog) or Disconnect.
void MainWindow::onConnectButton() {
    if (m_session.isConnected()) {   // one click; asked only while a measurement runs
        if (m_disconnectWhenIdle) return;
        if ((m_wf->series().running || m_wf->series().waitingToStart || m_wf->queueRunning() || m_session.isActive()) &&
            QMessageBox::question(this, "Disconnect", m_wf->series().running
                                      ? "Disconnect? The time series stops; the points so far are saved."
                                      : "Disconnect? The measurement in progress stops.") != QMessageBox::Yes)
            return;
        if (m_wf->series().running || m_wf->series().waitingToStart) run({{"cmd", "series_stop"}});
        if (m_wf->queueRunning() || m_wf->hasPrompt()) run({{"cmd", "cancel"}, {"all", true}});
        if (m_session.isActive()) {   // disconnected once the measurement has stopped (refresh)
            m_disconnectWhenIdle = true;
            run({{"cmd", "stop"}});
        } else {
            run({{"cmd", "disconnect"}});
        }
        return;
    }
    if (m_session.isActive()) {   // connecting: Cancel
        if (m_session.state()["job"].toString() == "connect") run({{"cmd", "stop"}});
        return;
    }
    if (m_instSelect->none() || m_instSelect->simulator()) return;
    m_kind = m_instSelect->key();
    if (m_session.state()["initialise"].toObject()["needed"].toBool() && (m_kind == "uv2101pc" || m_kind == "gbc920")) {
        QMenu m(this);
        m.addAction(m_kind == "gbc920" ? "Initialise the instrument (about 3 min)…" : "Initialise the photometer (about 4.5 min)…", this, &MainWindow::offerInitialise);
        m.addAction("Connect…", this, &MainWindow::connectDialog);
        m.exec(m_connectBtn->mapToGlobal(QPoint(0, m_connectBtn->height())));
        return;
    }
    connectDialog();
}

void MainWindow::onBigButton() {
    const Workflow::Series& s = m_wf->series();
    if (m_session.isConnected() && !m_session.isActive() && m_session.needsInit()) return offerInitialise();
    if (m_doorOpen) return;
    if (m_wf->hasPrompt()) return onEnter();
    if (m_mode == 0) {
        m_wf->setSampleName(m_sample->text());
        run({{"cmd", "measure"}, {"prompt", true}});
    } else if (m_mode == 3) {
        m_wf->setSampleName(m_sample->text());
        const QString next = m_calConc->text().trimmed();
        if (!next.isEmpty()) run({{"cmd", "calib_standard"}, {"conc", next}, {"prompt", true}, {"sim_conc", true}});
        else run({{"cmd", "calib_unknown"}, {"prompt", true}, {"sim_conc", true}});
    } else if (m_mode == kModeSingleWl) {
        m_wf->settings().setValue("gui/single_nm", m_swNm->value());
        m_wf->settings().setValue("gui/single_s", m_swSeconds->value());
        m_wf->setSampleName(m_sample->text());
        run({{"cmd", "sample_read"}, {"nm", m_swNm->value()}, {"seconds", m_swSeconds->value()}, {"prompt", true}});
    } else if (m_mode == 1) {
        if (s.running || s.waitingToStart) {
            run({{"cmd", "series_stop"}});
            return;
        }
        WorkflowSettings& st = m_wf->settings();
        st.setValue("gui/series_every_n", m_everyN->value());
        st.setValue("gui/series_every_unit", m_everyUnit->currentText());
        st.setValue("gui/series_for_n", m_forN->value());
        st.setValue("gui/series_for_unit", m_forUnit->currentText());
        st.setValue("gui/series_scan", m_whatScan->isChecked());
        st.setValue("gui/series_wavelengths", m_wavelengths->text());
        m_wf->setSampleName(m_sample->text());
        static const char* eu[] = {"s", "min", "h"};
        const bool fast = m_everyN->value() == 0;
        const QString every = fast ? QStringLiteral("fast")
                                   : QStringLiteral("%1 %2").arg(m_everyN->value()).arg(eu[m_everyUnit->currentIndex()]);
        const QString start = m_whenAt->isChecked() ? m_atTime->time().toString("HH:mm") : QStringLiteral("now");
        QJsonObject r{{"cmd", "series_start"}, {"every", every}, {"start", start}, {"prompt", true}};
        if (m_forN->value() == 0) r["until_stop"] = true;
        else if (m_forUnit->currentIndex() == 0) r["count"] = m_forN->value();
        else r["for"] = QStringLiteral("%1 %2").arg(m_forN->value()).arg(m_forUnit->currentText());
        r["scan"] = m_whatScan->isChecked();
        if (!m_whatScan->isChecked()) r["wavelengths"] = QString::number(m_swNm->value(), 'g', 6);
        m_seriesShownPoints = -1;
        run(r);
        refreshSeries();
    } else {
        if (m_wf->queueRunning()) return onEnter();
        run(m_readWl ? QJsonObject{{"cmd", "queue_run"}, {"nm", m_swNm->value()}} : QJsonObject{{"cmd", "queue_run"}});
    }
}

void MainWindow::onEnter() {
    if (m_stack->currentWidget() == m_login) {        // signed out: Enter belongs to the sign-in page
        m_login->start();
        return;
    }
    if (auto* spin = qobject_cast<QAbstractSpinBox*>(QApplication::focusWidget())) {   // a typed value: commit it,
        spin->interpretText();                                                           // don't measure yet
        return;
    }
    if (queueEditing(m_queue)) {
        m_queue->setFocus();   // commits the edit
        return;
    }
    if (m_doorOpen) return;   // (the message is on the screen; the question stays)
    if (m_wf->hasPrompt()) {
        QJsonObject r{{"cmd", "continue"}};
        if (m_wf->prompt().kind == "blank" && !m_promptBlank->text().trimmed().isEmpty()) r["blank"] = m_promptBlank->text().trimmed();
        run(r);
        return;
    }
    if (m_sample->hasFocus() && m_mode == 0) onBigButton();
    else if (m_mode == kModeSingleWl && m_measure->isEnabled()) onBigButton();   // Enter measures the next sample
}

void MainWindow::applyCustomParams() {
    QJsonObject r{{"cmd", "preset_set"}, {"name", "custom"}, {"start", m_start->value()}, {"end", m_end->value()}};
    r["step"] = m_stepBox->count() > 0 ? m_stepBox->currentData().toDouble() : m_step->value();
    if (m_slit->isEnabled() || m_slitBox->isEnabled())
        r["slit"] = m_slitBox->isVisible() ? m_slitBox->currentData().toDouble() : m_slit->value();
    if (m_avgBox->isVisibleTo(this)) r["integration"] = m_avgBox->currentData().toDouble() > 0 ? m_avgBox->currentData().toDouble() : m_resp->value();
    if (m_speed->count() > 0) r["speed"] = m_speed->currentData().toString();
    if (m_capsKind == "gbc920") {   // speed and step belong together: the one just chosen decides
        if (sender() == m_speed) r.remove("step");
        else if (sender() == m_stepBox) r.remove("speed");
    }
    if (m_ordinate->isVisibleTo(this)) r["ordinate"] = m_ordinate->currentData().toString();
    run(r);
}

void MainWindow::pasteQueue() {
    const QString t = QApplication::clipboard()->text();
    if (t.trimmed().isEmpty()) return message("The clipboard has no text: copy a column of sample names first.", true);
    QJsonArray names;
    for (const auto& q : m_wf->queue()) names.append(q.name);
    for (const QString& n : t.split(QRegularExpression(QStringLiteral("[\\r\\n\\t;,]+"))))
        if (!n.trimmed().isEmpty()) names.append(n.trimmed());
    run({{"cmd", "queue_set"}, {"names", names}});
    refreshQueue();
}

// A low window (a 1280 x 800 Mac screen): the activity shows two lines instead of three, so the right panel fits.
void MainWindow::resizeEvent(QResizeEvent* e) {
    QMainWindow::resizeEvent(e);
    m_activity->setFixedHeight((height() < 790 ? 2 : 3) * m_activity->fontMetrics().lineSpacing() + 14);
    if (m_scanHead) m_scanHead->setVisible(height() >= 700);   // the instrument is named at the top; room for the settings
}

void MainWindow::quitWithoutAsking() {
    m_quitNoQuestion = true;
    QApplication::quit();   // (Qt 6 closes the windows first: closeEvent)
}

void MainWindow::closeEvent(QCloseEvent* e) {
    if (const QString q = m_quitNoQuestion ? QString() : quitQuestion();
        !q.isEmpty() && QMessageBox::question(this, "Quit", q) != QMessageBox::Yes) {
        e->ignore();
        return;
    }
    // a series ends as with Stop: its record gets the points, the missed ones, the end and why
    if (m_wf->series().running || m_wf->series().waitingToStart) run({{"cmd", "series_stop"}});
    if (m_signedIn) {
        m_recorder->signOut("program closed");
        m_signedIn = false;
    }
    e->accept();
}

// ---------------------------------------------------------------- state -> widgets

// VWR UV-3100PC: the instrument asks a start-up question (err: vwr::kQuestion, its number, ": ", the text). No and
// Cancel; No answers it once: during connect by connecting again with answer_no, later with answer_no in place.
void MainWindow::askInstrument(const QString& err, bool reconnect) {
    if (m_askOpen) return;
    m_askShown = err;
    const QString q = err.mid(int(qstrlen(vwr::kQuestion)));
    const int code = q.section(':', 0, 0).toInt();   // the question this No is for (7 or 14)
    const int a = q.indexOf('"'), b = q.indexOf('"', a + 1);
    m_askOpen = true;
    QTimer::singleShot(0, this, [this, code, reconnect, q = a >= 0 && b > a ? q.mid(a + 1, b - a - 1) : q] {
        QMessageBox box(QMessageBox::Question, "The instrument asks", q, QMessageBox::NoButton, this);
        box.setProperty("title", QStringLiteral("The instrument asks"));   // (macOS: no window title)
        box.setInformativeText("LibreUVVis can answer only No.");
        auto* no = box.addButton("No", QMessageBox::AcceptRole);
        box.addButton(QMessageBox::Cancel);
        box.exec();
        m_askOpen = false;
        if (box.clickedButton() != no || (code != 7 && code != 14)) {
            if (reconnect) m_askVwrNumber = false;   // the connect ends here
            return;
        }
        if (!reconnect) {
            run({{"cmd", "answer_no"}, {"question", code}});
            return;
        }
        // the window's own OK, as at connect (the approval of the port was asked then); a failure at once ends the connect
        if (!run({{"cmd", "reconnect"}, {"answer_no", code}, {"yes", true}})["ok"].toBool()) m_askVwrNumber = false;
    });
}

void MainWindow::refresh() {
    {   // the shortest series interval follows the connection (the simulator runs faster than an instrument)
        const QString conn = QStringLiteral("%1|%2|%3").arg(m_session.isConnected()).arg(m_session.isSimulated()).arg(m_session.simTimeScale());
        if (conn != property("seriesConn").toString()) {
            setProperty("seriesConn", conn);
            updateSeriesSummary();
        }
    }
    {   // a series or queue that starts (also from the local API) shows its own view
        const bool series = m_wf->series().running || m_wf->series().waitingToStart, queue = m_wf->queueRunning();
        const bool started = (series && !property("seriesOn").toBool()) || (queue && !property("queueOn").toBool());
        setProperty("seriesOn", series);
        setProperty("queueOn", queue);
        const int want = !series ? 2 : 1;
        if (started && m_mode != want) return setMode(want);
    }
    const Theme& th = Theme::current();
    const QJsonObject st = m_session.state();
    const QJsonObject wf = st["workflow"].toObject();
    const bool connected = st["connected"].toBool(), busy = m_session.isActive();
    const QString kind = connected ? st["instrument"].toString() : m_kind;
    if (connected) m_kind = kind;   // also when connected from the local API: after a disconnect, the same instrument
    const QDateTime now = m_wf->now();
    {   // VWR: a question the instrument asks after connecting arrives as the status error; asked once each time
        const QString se = connected ? st["status_error"].toString() : QString();
        if (se.startsWith(QLatin1String(vwr::kQuestion))) {
            if (se != m_askShown && !busy) askInstrument(se, false);
        } else {
            m_askShown.clear();
        }
    }
    m_doorOpen = connected && st["status"].toObject()["extra"].toObject()["door_open"].toBool();
    m_doorBanner->setVisible(m_doorOpen);

    // pill

    QString state;
    const QString warm = st["warm_up"].toObject()["state"].toString();
    const bool needsInit = st["initialise"].toObject()["needed"].toBool();
    if (!connected) state = busy ? (st["initialise"].toObject()["running"].toBool() ? "initialising…" : "connecting…")
                                 : needsInit ? "not initialised" : "";
    else if (needsInit && !busy) state = "not initialised";
    else if (busy) {   // what it is doing, in words (not the command's name)
        static const QHash<QString, QString> doing{
            {"measure", "measuring"}, {"blank", "measuring the blank"}, {"read", "reading"},
            {"reconnect", "reconnecting"}, {"scan", "scanning"}, {"baseline", "measuring the blank"},
            {"autozero", "auto zero"}, {"goto", "moving"}, {"read_at", "reading"}, {"connect", "connecting"},
            {"settings", "sending the settings"}, {"instrument", "sending the settings"}, {"lamp", "switching a lamp"},
            {"clear", "resetting"}};
        const QString what = wf["procedure"].toString(st["job"].toString());
        state = what.isEmpty() ? QStringLiteral("busy") : doing.value(what, what) + "…";
    }
    else if (m_wf->series().running) state = "series running";
    else if (m_wf->series().waitingToStart) state = "series waiting";
    else if (m_wf->queueRunning()) state = "queue running";
    else if (m_doorOpen) state = "compartment open";
    else if (warm == "warming up") state = "warming up";
    else if (warm == "not ready") state = "not ready";
    else state = "ready";
    if (connected && kind == "gbc920" && st["status"].toObject()["extra"].toObject()["d2_lamp"].toBool()) state += " · UV lamp on";
    if (connected && st["status"].toObject()["extra"].toObject().contains("cell"))
        state += QStringLiteral(" · cell %1").arg(st["status"].toObject()["extra"].toObject()["cell"].toInt());
    const bool simulated = connected && st["simulated"].toBool();
    // "simulated" is the red banner right next to the pill
    m_simBanner->setVisible(simulated);
    m_simBanner->setText(st["dry_run"].toBool() ? "DRY RUN · SIMULATED" : "SIMULATOR · SIMULATED");
    m_simBanner->setToolTip("Simulated spectra, not measurements. Files are marked SIMULATED.");
    setWindowTitle(simulated ? "LibreUVVis — SIMULATOR (simulated instrument)" : "LibreUVVis");
    m_dot->setColor(connected ? th.green : busy ? th.accent : th.faint);   // the connection state
    refreshInit(st);
    m_pillName->setText(connected ? QStringLiteral("Connected") : QStringLiteral("Not connected"));
    {   // VWR UV-3100PC: who it is, as short fields in the pill's tooltip; a serial mismatch also in the pill
        const QJsonObject idn = st["identity"].toObject();
        const auto field = [&idn](const char* k, const QString& none) {
            const QString v = idn[k].isDouble() ? QString::number(idn[k].toInt()) : idn[k].toString();
            return v.isEmpty() ? none : v;
        };
        const bool vwrId = connected && kind == "uv3100pc";
        if (vwrId && idn["serial_match"].toString() == "mismatch") state += " · serial mismatch";
        m_pillName->parentWidget()->setToolTip(
            !vwrId ? QString()
                   : QStringLiteral("Front number: %1\nSelected serial: %2\nReported serial: %3\nPROM: %4")
                             .arg(field("instrument_number", "not set"), field("selected_serial", "none"),
                                  field("reported_serial", "unknown"), field("prom", "unknown")) +
                         (st["identity_warning"].toString().isEmpty() ? QString() : "\n\n" + st["identity_warning"].toString()));
    }
    m_pillModel->setText(state);
    m_pillModel->setVisible(!state.isEmpty());
    if (m_disconnectWhenIdle && !busy) {
        QTimer::singleShot(0, this, [this] {
            if (!m_disconnectWhenIdle || m_session.isActive()) return;   // (still something: at the next refresh)
            m_disconnectWhenIdle = false;
            if (m_session.isConnected()) run({{"cmd", "disconnect"}});
            else refresh();
        });
    }
    const bool connecting = !connected && busy && st["job"].toString() == "connect";
    const bool running = m_wf->series().running || m_wf->series().waitingToStart || m_wf->queueRunning();
    const bool idle = !busy && !m_disconnectWhenIdle && !running;
    // a simulator that has gone (Disconnect, the local API) is left as by the menu: nothing of it stays. Not while a
    // simulated series or queue goes on between its points (it connects again), nor while the menu is being carried out.
    // Gone while a series or queue held it: left as soon as that has ended, also when the series has meanwhile connected
    // again for its next point (whether it has depends on timing, the leave must not).
    if (!m_instSelect->simulator()) m_simGoneInRun = false;
    else if (running && !connected && !m_switching) m_simGoneInRun = true;
    if ((!connected || m_simGoneInRun) && m_instSelect->simulator() && idle && !m_switching && !m_leaveQueued) {
        m_leaveQueued = true;
        QTimer::singleShot(0, this, [this] {
            m_leaveQueued = false;
            if (!m_instSelect->simulator() || m_session.isActive() || !changeRefusal().isEmpty()) return;   // (at the next refresh)
            if (m_session.isConnected() && !m_simGoneInRun) return;   // (connected again by the menu or from outside)
            m_simGoneInRun = false;
            leaveSimulator();   // (disconnects what the series connected again)
        });
    }
    // the menu shows what is connected (also from the local API)
    const QString shown = connected ? (simulated ? InstrumentMenu::simulatorKey() : kind) : m_instSelect->key();
    if (shown != m_instSelect->key()) m_instSelect->select(shown);
    m_simBox->setVisible(m_instSelect->simulator());
    if (m_simBox->isVisibleTo(this)) m_simKind->setCurrentIndex(std::max(0, m_simKind->findData(kind)));
    const bool gbc = kind == "gbc920";
    m_lampsAct->setVisible(!gbc);
    m_rawAct->setVisible(!gbc);
    m_simSphere->setVisible(!gbc);
    m_simDoor->setVisible(gbc && simulated);
    m_simDoor->setChecked(m_doorOpen);
    m_simColdAct->setVisible(gbc && simulated);
    const bool files = m_instSelect->none(), instrument = !files && !m_instSelect->simulator();
    m_instSelect->setEnabled(idle);
    m_instSelect->setToolTip(m_instSelect->simulator() ? "Simulator: the instrument chosen at the left is simulated" : "The instrument to connect to");
    m_simKind->setEnabled(idle);
    m_simDoor->setEnabled(idle);
    m_simColdAct->setEnabled(idle && !m_wf->hasPrompt());
    m_connectBtn->setVisible(instrument || connecting);   // files and the simulator have nothing to connect
    m_pillName->parentWidget()->setVisible(!files || connecting);
    if (connected || connecting) m_lastConnected = shown;   // (what Reconnect would connect)
    m_reconnect->setEnabled(idle && !m_wf->hasPrompt() && (connected || (instrument && shown == m_lastConnected)));   // (never another one than the menu shows)
    m_connectBtn->setText(connected ? QStringLiteral("Disconnect") : connecting ? QStringLiteral("Cancel") : QStringLiteral("Connect"));
    m_connectBtn->setToolTip(connecting ? QStringLiteral("Stop connecting.") : QString());
    m_connectBtn->setEnabled((connected || !busy || connecting) && !m_disconnectWhenIdle);
    if (m_connectBtn->property("primary").toBool() == connected) {
        m_connectBtn->setProperty("primary", !connected);
        m_connectBtn->style()->unpolish(m_connectBtn);
        m_connectBtn->style()->polish(m_connectBtn);
    }

    // lamps, blank, folder
    const QJsonObject w = st["warm_up"].toObject();
    const QJsonObject idn = st["identity"].toObject();
    const bool d2off = connected && idn["d2_lamp"].toString() == "off";
    QString lamps = !connected ? QStringLiteral("–") : warm == "warming up" ? "warming up" : warm == "not ready" ? "not ready"
                    : warm == "ready" ? QStringLiteral("ready") : QStringLiteral("…");
    if (connected && idn.contains("wi_lamp") && warm != "warming up")   // UV-2101PC: as reported at connect (Y, Z)
        lamps = QStringLiteral("visible %1 · UV %2").arg(idn["wi_lamp"].toString(), idn["d2_lamp"].toString());
    else if (connected && idn.contains("d2_lamp") && warm != "warming up")   // Lambda 750: as last switched here
        lamps = QStringLiteral("%1 · UV %2").arg(lamps, idn["d2_lamp"].toString());
    m_lampBox->setVisible(connected && !gbc);   // (no lamp control, no lamp states)
    m_blankLabel->setVisible(connected);
    m_lamps->setText(QStringLiteral("Lamps: <b style='color:%1'>%2</b>")
                         .arg(warm == "warming up" || d2off ? th.accentHover.name() : th.text.name(), lamps));
    m_lamps->setToolTip((w["detail"].toString().isEmpty() ? QStringLiteral("Visible = tungsten lamp, UV = deuterium lamp.")
                                                          : w["detail"].toString()) +
                        (d2off ? QStringLiteral("\nThe UV lamp is off: little light in the UV.") : QString()) +
                        lampHoursText(idn) + QStringLiteral("\nClick to switch a lamp."));
    // the blank (guideline 11c): when and at what it was measured, and plainly whether it still fits the settings
    const QJsonObject b = wf["blank"].toObject();
    QString bt;
    if (b["valid"].toBool()) {
        bt = QStringLiteral("<b style='color:%1'>%2</b>, %3")
                 .arg(th.text.name(), esc(b["name"].toString()), ago(QDateTime::fromString(b["time"].toString(), Qt::ISODate), now));
        const QJsonArray at = b["at_nm"].toArray();
        const QJsonObject bp = b["params"].toObject();
        QStringList nms, more;   // the range (or wavelengths) on the line, the rest in the tooltip
        for (const QJsonValue& x : at) nms << QString::number(x.toDouble(), 'g', 6);
        const QString range = !nms.isEmpty() ? nms.join(", ")
                                             : QStringLiteral("%1–%2").arg(bp["start"].toDouble(), 0, 'g', 6).arg(bp["end"].toDouble(), 0, 'g', 6);
        if (bp["slit"].isDouble()) more << QStringLiteral("slit %1 nm").arg(bp["slit"].toDouble(), 0, 'g', 4);
        if (nms.isEmpty() && bp["step"].isDouble()) more << QStringLiteral("step %1 nm").arg(bp["step"].toDouble(), 0, 'g', 4);
        if (bp["speed"].isString()) more << bp["speed"].toString();
        bt += ", at " + esc(range) + " nm";
        // readings use the blank at their wavelength(s); scans need the same scan settings
        QString reason = b["reason"].toString();
        if (m_mode == kModeSingleWl || (m_mode == 2 && m_readWl)) reason = m_wf->readBlankReason({m_swNm->value()});
        else if (m_mode == 1 && m_whatWl->isChecked()) reason = m_wf->series().running ? QString() : [&] {
                QVector<double> nms;
                return parseWavelengths(m_wavelengths->text(), &nms) ? m_wf->readBlankReason(nms) : QString();
            }();
        else if (m_mode == 3 && !m_wf->calibration().scan && std::isfinite(m_wf->calibration().nm))
            reason = m_wf->readBlankReason({m_wf->calibration().nm});
        if (!reason.isEmpty())
            bt += QStringLiteral("<br><span style='color:%1'>Does not fit: %2</span>")
                      .arg(th.accentHover.name(), esc(reason));
        const QString detail = "Measured at " + range + " nm" + (more.isEmpty() ? QString() : ", " + more.join(", ")) + ".\n";
        m_blankLabel->setToolTip(detail + (reason.isEmpty() ? "Fits the settings. Reused until the scan settings change or it is older than " +
                                                        QString::number(b["max_age_min"].toInt()) + " min."
                                                  : "A new blank is needed: " + reason + "."));
    } else {
        bt = QStringLiteral("<b style='color:%1'>None yet</b>").arg(th.text.name());
        m_blankLabel->setToolTip("Measure a blank (solvent only) before the samples.");
    }
    m_blankLabel->setText(bt);
    const QString folder = wf["folder"].toString();
    const QString root = wf["data_root"].toString();
    QString rel = folder;
    if (folder.startsWith(root)) rel = QFileInfo(root).fileName() + folder.mid(root.size());
    m_saving->setText(QStringLiteral("Saving to <span style='font-family:\"%1\"; color:%2'>%3/</span>")
                          .arg(Theme::mono(13).family(), th.text.name(), esc(rel)));
    m_saving->setToolTip(folder);

    // operators
    QStringList ops;
    for (const QJsonValue& v : wf["operators"].toArray()) ops << v.toString();
    QStringList have;
    for (int i = 0; i < m_operator->count(); ++i) have << m_operator->itemText(i);
    if (have != ops) {
        const QSignalBlocker bl(m_operator);
        m_operator->clear();
        m_operator->addItems(ops);
    }
    {
        const QSignalBlocker bl(m_operator);
        m_operator->setCurrentText(wf["operator"].toString());
    }

    // sample
    // (typing goes straight to the workflow; this picks up names an agent or the queue set)
    if (m_sample->text().trimmed() != wf["sample_name"].toString() &&
        !(m_sample->text().trimmed().isEmpty() && wf["sample_name"].toString() == "sample"))
        m_sample->setText(wf["sample_name"].toString());
    m_sampleNo->setText(QStringLiteral("_%1").arg(wf["next_number"].toInt(), 3, 10, QChar('0')));
    m_sampleBox->setProperty("focused", m_sample->hasFocus());
    repolish(m_sampleBox);

    // the big button
    const bool prompt = wf.contains("prompt");
    const Workflow::Series& s = m_wf->series();
    QString big = "Measure";
    bool enable = connected && !busy;
    bool stop = false;
    if (m_mode == 1) {
        if (s.running || s.waitingToStart) { big = "Start series"; enable = false; stop = true; }
        else big = "Start series";
    } else if (m_mode == 2) {
        big = m_wf->queueRunning() ? "Next  (Enter)" : "Run queue";
        if (m_wf->queueRunning()) enable = prompt && !busy;
        else if (m_wf->queue().isEmpty()) enable = false;
    } else if (m_mode == 3) {
        const Workflow::Calibration& cal = m_wf->calibration();
        const QString next = m_calConc->text().trimmed();
        if (!next.isEmpty()) {
            big = "Measure standard";
            m_measure->setToolTip(QStringLiteral("Standard %1 %2").arg(next, cal.unit));
        } else {
            big = "Measure unknown";
            m_measure->setToolTip("");
            if (!cal.fit.ok) enable = false;   // no line yet: type the concentrations
        }
        if (!std::isfinite(cal.nm)) {   // set from λmax or the single wavelength on entering; empty only if cleared
            enable = false;
            m_measure->setToolTip("Set the wavelength in the right panel first.");
        } else if (big == "Measure unknown" && !cal.fit.ok) {
            m_measure->setToolTip("Type the standards' concentrations (left) and measure them first.");
        }
    }
    if (prompt && !(isSeriesMode() && stop)) { big = "Continue"; enable = !busy; }
    if (busy && !stop) big = !connected ? QStringLiteral("Connecting…") : (m_mode == 0 || m_mode == 3 || m_mode == kModeSingleWl ? QStringLiteral("Measuring…") : big);
    const bool cold = connected && !busy && m_session.needsInit();
    if (cold) { big = "Initialise…"; enable = true; }
    if ((m_mode == 0 || m_mode == kModeSingleWl) && s.running) { enable = false; m_measure->setToolTip("A time series is running"); }
    else if (!connected) m_measure->setToolTip(m_instSelect->none() ? "No instrument. Choose one at the top left." : "Connect to the instrument first.");
    else if (m_mode != 3) m_measure->setToolTip("");
    if (auto* wf = qobject_cast<QFormLayout*>(m_wlForm->layout())) {   // the wavelength rows of the spectral settings
        wf->setRowVisible(m_calNmRow, m_mode == 3);
        wf->setRowVisible(m_swNm, readsOneWavelength() && m_mode != 3);
        wf->setRowVisible(m_swSeconds, m_mode == kModeSingleWl);
        m_wlForm->setVisible(m_mode == 3 || readsOneWavelength());
    }
    {   // readings at a wavelength (Single wavelength; Calibrate by reading; a series of readings): no range, step or scan time
        const bool sw = readsOneWavelength();
        m_form->setRowVisible(m_rangeRow, !sw);
        m_form->setRowVisible(m_presetRow, !sw);
        m_stepPair->setVisible(!sw);
        m_form->setRowVisible(m_speed, !sw && m_speed->count() > 0);   // (scans only)
        m_slitTag->setVisible(!sw);
        m_stepSlitLabel->setText(sw ? "Slit" : "Step");
        m_form->setRowVisible(m_estimate, false);   // the scan time is in Speed
    }
    {
        const bool wl = m_mode == 2 ? m_readWl : readsOneWavelength();
        m_whatSpec->setChecked(!wl);
        m_whatOneWl->setChecked(wl);
        const bool locked = busy || s.running || s.waitingToStart || m_wf->queueRunning() || m_wf->hasPrompt();
        m_whatSpec->setEnabled(!locked);
        m_whatOneWl->setEnabled(!locked);
    }
    if (m_doorOpen && !cold) {   // enabled again by itself when it is closed
        enable = false;
        m_measure->setToolTip("Close the sample compartment.");
    } else if (m_measure->toolTip() == "Close the sample compartment.") {
        m_measure->setToolTip({});
    }
    {   // a long label gets a smaller font and no symbol, so Clear and Stop keep their size and place
        const bool lng = big.size() > 13;
        if (m_measure->property("long").toBool() != lng) {
            m_measure->setProperty("long", lng);
            repolish(m_measure);
        }
        m_measure->setIconSize(lng ? QSize(0, 0) : QSize(20, 20));
    }
    m_measure->setText(big.size() > 13 ? big : "  " + big);
    m_measure->setEnabled(enable);
    if (m_samplesRepeat) {
        const bool row = m_samplesTable->currentRow() >= 0 && !m_wf->samples().isEmpty();
        m_samplesRepeat->setEnabled(row && connected && !busy && !m_doorOpen);
        m_samplesDelete->setEnabled(row && !busy);
    }
    m_clearBtn->setEnabled(!busy && !s.running && !s.waitingToStart && !m_wf->queueRunning());
    m_stop->setEnabled(connected && (busy || s.running || s.waitingToStart || st["scan_armed"].toBool()));
    m_stop->setToolTip(st["scan_armed"].toBool() ? "Clear the scan left on the instrument."
                                                 : "Stop the scan, reading or series that is running now.");
    {
        const bool readings = false;   // the blank's range must cover the wavelength read
        for (QWidget* w : QList<QWidget*>{m_start, m_end} + QList<QWidget*>(m_presetChips.begin(), m_presetChips.end()))
            w->setEnabled(!readings);
        m_start->setToolTip(readings ? "Not used when reading single wavelengths."
                                     : "The scan runs from the first wavelength down to the second.");
        const bool queue = m_mode == 2;
        m_sample->setEnabled(!queue);
        m_sampleBox->setToolTip(queue ? "In Queue mode the names come from the queue list." : QString());
        m_plot->setPlaceholder(connected ? QStringLiteral("No spectrum yet. Press Measure.")
                                : m_instSelect->none() ? QStringLiteral("No instrument. Choose one at the top left, or open a file.")
                                                            : QStringLiteral("Not connected. Press Connect."));
    }
    stop = false;   // one Stop button (next to Clear); the big button never becomes a second one
    if (m_measure->property("stop").toBool() != stop) {
        m_measure->setProperty("stop", stop);
        m_measure->setIcon(stop ? QIcon() : m_measure->property("iconMeasure").value<QIcon>());
        repolish(m_measure);
    }

    // presets and parameters
    const QString preset = wf["preset"].toString();
    for (QPushButton* c : m_presetChips) c->setChecked(c->property("preset").toString() == preset);
    // the selected instrument's lists and defaults, also before connecting
    QJsonObject caps = connected ? st["capabilities"].toObject() : QJsonObject();   // not the last instrument's
    if (caps.isEmpty())
        if (auto d = makeDriver(kind)) caps = d->capabilities().toJson();
    for (QPushButton* c : m_presetChips)   // NIR ranges only where the instrument reaches them (Lambda 750)
        c->setVisible(!readsOneWavelength() && c->property("maxNm").toDouble() <= caps["max_nm"].toDouble(900) + 1e-6
                      && (!gbc || c->property("minNm").toDouble() >= caps["min_nm"].toDouble() - 1e-6)
                      // %R only with the integrating sphere fitted (the instrument names its detector module)
                      && (c->property("preset").toString() != "sphere"
                          || (kind == "lambda750"
                              && (!connected || st["identity"].toObject()["module"].toString() == "sphere"))));
    const QJsonObject defs = caps["defaults"].toObject();
    QJsonObject par = st["params"].toObject();
    for (const char* k : {"step", "slit", "integration", "speed"})
        if (par[k].isNull() || par[k].isUndefined() || (par[k].isString() && par[k].toString().isEmpty())) {
            if (defs.contains(k)) par[k] = defs[k];
        }
    auto sync = [](QDoubleSpinBox* sp, const QJsonValue& v) {
        if (sp->hasFocus()) return;
        const QSignalBlocker bl(sp);
        sp->setValue(v.isDouble() ? v.toDouble() : sp->minimum());
    };
    sync(m_start, par["start"]);
    sync(m_end, par["end"]);
    if (par["step"].isDouble()) sync(m_step, par["step"]);
    sync(m_slit, par["slit"]);
    sync(m_resp, par["integration"]);
    if (!caps.isEmpty() && m_capsKind != kind) {   // the lists for this instrument
        m_capsKind = kind;
        auto fill = [](QComboBox* b, const QJsonArray& vals, const QString& unit) {
            const QSignalBlocker bl(b);
            b->clear();
            for (const QJsonValue& v : vals) {
                if (v.isDouble()) b->addItem(QString::number(v.toDouble(), 'g', 4) + unit, v.toDouble());
                else b->addItem(v.toString(), v.toString());
            }
        };
        fill(m_stepBox, caps["steps"].toArray(), " nm");
        fill(m_slitBox, caps["slits"].toArray(), " nm");
        fill(m_speed, caps["speeds"].toArray(), "");
        m_stepBox->setProperty("speed", QVariant());
        {
            QJsonArray cells;
            for (int i = 1; i <= caps["cells"].toInt(); ++i) cells.append(i);
            fill(m_sampleCell, cells, "");
            fill(m_blankCell, cells, "");
        }
        {   // the ordinates this instrument has
            static const QList<QPair<QString, QString>> all = [this] {
                QList<QPair<QString, QString>> l;
                for (int i = 0; i < m_ordinate->count(); ++i) l << qMakePair(m_ordinate->itemText(i), m_ordinate->itemData(i).toString());
                return l;
            }();
            const QSignalBlocker bl(m_ordinate);
            m_ordinate->clear();
            for (const auto& o : all)
                if (kind != "gbc920" || caps["ordinates"].toArray().contains(o.second)) m_ordinate->addItem(o.first, o.second);
            m_ordinate->setToolTip(kind != "gbc920" ? "A, %T and %R are measured against the blank. E1 and E2 measure one beam "
                                                      "alone, without a blank."
                                                    : "A and %T are measured against the blank.");
        }
        {   // wavelengths: only what the instrument reaches
            const bool own = kind == "gbc920";
            const double lo = own ? caps["min_nm"].toDouble(400) : 175, hi = own ? caps["max_nm"].toDouble(800) : 3300;
            const double was = m_swNm->value();
            for (QDoubleSpinBox* s : {m_start, m_end, m_swNm}) {
                const QSignalBlocker bl(s);
                s->setRange(lo, hi);
            }
            const QSignalBlocker bl(m_calNm);
            m_calNm->setRange(own ? lo - 0.1 : lo, hi);   // (the lowest value: none chosen, "–")
            if (was != m_swNm->value()) {
                m_wf->settings().setValue("gui/single_nm", m_swNm->value());
                const QString t = QStringLiteral("Wavelength changed for this instrument: %1 nm (was %2 nm).").arg(m_swNm->value()).arg(was);
                m_session.log()->note(t);
                message(t);
            }
        }
        const bool stepList = m_stepBox->count() > 0, slitList = m_slitBox->count() > 0;
        m_stepBox->setVisible(stepList);
        m_step->setVisible(!stepList);
        m_slitBox->setVisible(slitList);
        m_slit->setVisible(!slitList);
        m_form->setRowVisible(m_resp->parentWidget(), caps["integration"].toBool());
        m_form->setRowVisible(m_ordinate, !caps["ordinates"].toArray().isEmpty());
    }
    if (!m_ordinate->hasFocus()) {
        const QSignalBlocker bl(m_ordinate);
        const QString o = par["ordinate"].isString() ? par["ordinate"].toString() : QStringLiteral("A");
        m_ordinate->setCurrentIndex(std::max(0, m_ordinate->findData(o)));
        m_unitT->setText(o == "%R" ? "%R" : "%T");
        m_plot->setPercentLabel(o == "%R" ? "%R" : "%T");
    }
    auto pick = [](QComboBox* b, const QJsonValue& v) {
        if (b->hasFocus() || b->count() == 0) return;
        const QSignalBlocker bl(b);
        int i = -1;
        for (int k = 0; k < b->count(); ++k)
            if (v.isDouble() ? std::abs(b->itemData(k).toDouble() - v.toDouble()) < 1e-6 : b->itemData(k).toString() == v.toString()) i = k;
        if (i >= 0) b->setCurrentIndex(i);
    };
    if (!m_avgBox->hasFocus() && par["integration"].isDouble()) {   // the preset that matches, else Custom
        const QSignalBlocker bl(m_avgBox);
        int i = m_avgBox->count() - 1;
        for (int k = 0; k + 1 < m_avgBox->count(); ++k)
            if (std::abs(m_avgBox->itemData(k).toDouble() - par["integration"].toDouble()) < 1e-6) i = k;
        m_avgBox->setCurrentIndex(i);
        m_resp->setVisible(i == m_avgBox->count() - 1);
    }
    m_scanHead->setText(QStringLiteral("%1 · %2").arg(readsOneWavelength() ? "INSTRUMENT SETTINGS" : "SCAN SETTINGS",
                                                       m_wf->settings().nickname(kind).toUpper()));
    m_scanHead->setToolTip(QStringLiteral("These settings are for %1 (%2).").arg(m_wf->settings().nickname(kind), instrumentModel(kind)).replace(
                                  QStringLiteral(" (%1)").arg(m_wf->settings().nickname(kind)), QString()));
    if (auto d = makeDriver(kind)) {   // the scan time for these settings
        const double secs = d->estimateScanSeconds(ScanParams::fromJson(par, {}));
        const double step = par["step"].toDouble(1);
        const int points = step > 0 ? int(std::floor(std::abs(par["start"].toDouble() - par["end"].toDouble()) / step + 1e-9)) + 1 : 0;
        auto human = [](double s) {
            if (s < 90) return QStringLiteral("%1 s").arg(int(std::round(s)));
            if (s < 3600) return QStringLiteral("%1 min %2 s").arg(int(s) / 60).arg(int(s) % 60);
            return QStringLiteral("%1 h %2 min").arg(int(s) / 3600).arg(int(s) % 3600 / 60);
        };
        m_estimate->setText(std::isfinite(secs) ? QStringLiteral("Scan time about %1 (%2 points)").arg(human(secs)).arg(points)
                                                : QString());
        // each speed and averaging choice with its scan time for the current range and step
        const ScanParams base = ScanParams::fromJson(par, {});
        for (int k = 0; k < m_speed->count(); ++k) {
            ScanParams q = base;
            q.speed = m_speed->itemData(k).toString();
            d->fitParams(&q, "speed");   // (with the step that goes with it)
            const double t = readsOneWavelength() ? NAN : d->estimateScanSeconds(q);   // no scan time for a reading
            const QString name = q.speed.left(1).toUpper() + q.speed.mid(1);   // "Fast", as on every instrument
            m_speed->setItemText(k, name + (std::isfinite(t) ? QString::fromUtf8(" · scan ≈ ") + human(t) : QString()));
        }
        static const char* avgNames[] = {"Fast", "Normal", "Slow"};
        for (int k = 0; k + 1 < m_avgBox->count(); ++k) {
            ScanParams q = base;
            q.integrationS = m_avgBox->itemData(k).toDouble();
            const double t = readsOneWavelength() ? NAN : d->estimateScanSeconds(q);
            m_avgBox->setItemText(k, QString::fromLatin1(avgNames[k]) + (std::isfinite(t) ? QString::fromUtf8(" · scan ≈ ") + human(t) : QString()));
            m_avgBox->setItemData(k, QStringLiteral("%1 s per data point").arg(q.integrationS), Qt::ToolTipRole);
        }
    }
    if (gbc && m_stepBox->property("speed").toString() != par["speed"].toString()) {   // the steps of this speed
        m_stepBox->setProperty("speed", par["speed"].toString());
        const QSignalBlocker bl(m_stepBox);
        m_stepBox->clear();
        if (const gbc920::Speed* sp = gbc920::findSpeed(par["speed"].toString()))
            for (const gbc920::Interval& i : gbc920::intervals())
                if (i.speed == sp->code) m_stepBox->addItem(QString::number(i.nominal, 'g', 4) + " nm", i.nominal);
    }
    m_form->setRowVisible(m_cellRow, caps["cells"].toInt() > 0 && (!connected || st["identity"].toObject()["cell_changer"].toBool()));
    pick(m_sampleCell, par["sample_cell"]);
    pick(m_blankCell, par["blank_cell"]);
    for (QComboBox* c : {m_sampleCell, m_blankCell}) c->setEnabled(!busy && !s.running && !m_wf->queueRunning());
    pick(m_stepBox, par["step"]);
    pick(m_slitBox, par["slit"]);
    pick(m_speed, par["speed"]);
    if (!caps.isEmpty()) {
        m_step->setEnabled(caps["step"].toBool());
        m_stepBox->setEnabled(caps["step"].toBool());
        m_slit->setEnabled(caps["slit"].toBool());
        m_slitBox->setEnabled(caps["slit"].toBool());
        m_resp->setEnabled(caps["integration"].toBool());
    }
    m_newBlank->setEnabled(connected && !busy && !s.running && !m_doorOpen && !m_session.needsInit());
    m_readBtn->setEnabled(connected && !busy && !s.running && !m_doorOpen && !m_session.needsInit());   // nothing to the instrument while a job runs
    {   // A / %T only mean something for absorbance: off for a raw (no blank) result
        const bool raw = m_current.ordinate == kRaw && !m_current.isEmpty();
        const bool t = m_wf->settings().value("gui/percent_t", false).toBool();
        m_unitA->setEnabled(!raw);
        m_unitT->setEnabled(!raw);
        m_unitA->setChecked(!raw && !t);
        m_unitT->setChecked(!raw && t);
    }
    m_autoZero->setVisible(false);   // zeroing is part of New blank (and of every Lambda scan)
    m_autoZeroAct->setVisible(false);
    m_autoZero->setEnabled(connected && !busy && caps["auto_zero"].toBool() && !s.running);
    m_autoZero->setToolTip(caps["auto_zero_kind"].toString() == "blank"
                               ? "Auto zero on what is in the beam: insert the blank first"
                               : "Auto zero (0 %T calibration)");

    // prompt
    m_prompt->setVisible(prompt);
    if (prompt) {
        const QJsonObject p = wf["prompt"].toObject();
        m_promptText->setText(p["text"].toString());
        const bool blank = p["kind"].toString() == "blank";
        m_promptBlank->setVisible(blank);
        m_promptBlankLabel->setVisible(blank);
        if (blank && !m_promptBlank->hasFocus()) m_promptBlank->setText(p["sample"].toString());
        m_promptGo->setEnabled(!busy && !m_doorOpen);
        m_promptSkip->setVisible(blank && p["skippable"].toBool());
        m_promptSkip->setEnabled(!busy && !m_doorOpen);
    }

    // progress
    const QJsonObject pr = st["progress"].toObject();
    const bool showProgress = st["busy"].toBool() && pr["total"].toInt() > 0;
    m_progress->setVisible(showProgress);
    if (showProgress) {
        m_progress->setRange(0, pr["total"].toInt());
        m_progress->setValue(pr["done"].toInt());
    }

    refreshQueue();
    refreshSeries();
}

void MainWindow::refreshQueue() {
    const auto& q = m_wf->queue();
    if (queueEditing(m_queue)) return;
    m_queueSync = true;
    if (m_queue->rowCount() != q.size()) m_queue->setRowCount(q.size());
    m_queue->setVisible(!q.isEmpty());
    m_queueHint->setVisible(q.isEmpty());
    m_queueRemove->setEnabled(!q.isEmpty() && !m_wf->queueRunning());
    m_queueClear->setEnabled(!q.isEmpty() && !m_wf->queueRunning());
    for (int i = 0; i < q.size(); ++i) {
        auto set = [&](int col, const QString& text, bool editable) {
            QTableWidgetItem* it = m_queue->item(i, col);
            if (!it) {
                it = new QTableWidgetItem;
                m_queue->setItem(i, col, it);
            }
            if (it->text() != text) it->setText(text);
            Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
            if (editable) f |= Qt::ItemIsEditable;
            it->setFlags(f);
        };
        set(0, QString::number(i + 1), false);
        set(1, q[i].name, !m_wf->queueRunning());
        set(2, q[i].status, false);
        if (auto* it = m_queue->item(i, 0)) {
            it->setFont(Theme::mono(14));
            it->setForeground(Theme::current().muted);
        }
        if (auto* it = m_queue->item(i, 1)) {
            QFont f = Theme::ui(15, QFont::DemiBold);
            it->setFont(f);
            it->setToolTip(q[i].file.isEmpty() ? QString() : "Saved as " + q[i].file);
        }
    }
    m_queueSync = false;
}

void MainWindow::refreshSeries(bool force) {
    const Workflow::Series& s = m_wf->series();
    const Theme& th = Theme::current();
    const QDateTime now = m_wf->now();
    if (s.running || s.waitingToStart) m_loadedSeries = false;
    QString status, problem, points, next, ends, file;
    auto at = [&now](const QDateTime& t) { return t.toString(t.date() == now.date() ? "HH:mm:ss" : "ddd HH:mm"); };
    if (s.waitingToStart) status = "Waiting: blank and sample first";
    if (s.running || s.waitingToStart) {
        if (s.running) status = "Series running";
        points = s.continuous || s.untilStop ? QString::number(s.points)
                                             : QStringLiteral("%1 of %2").arg(s.points).arg(s.schedule.total);
        if (s.missed) points += QStringLiteral(" · %1 missed").arg(s.missed);
        const double rate = m_wf->seriesRate();
        if (std::isfinite(rate))
            points += rate >= 0.2 ? QStringLiteral(" · %1 points/s").arg(rate, 0, 'f', rate >= 10 ? 0 : 1)
                                  : QStringLiteral(" · %1 points/min").arg(rate * 60, 0, 'f', 1);
        if (s.continuous) next = "as soon as the last is done";
        else if (s.next < s.schedule.total) {
            const QDateTime due = s.schedule.due(s.next);
            const qint64 in = std::max<qint64>(0, now.secsTo(due));
            next = in < 1 ? QStringLiteral("now")
                 : in < 60 ? QStringLiteral("%1 (in %2 s)").arg(at(due)).arg(in)
                 : in < 3600 ? QStringLiteral("%1 (in %2 min %3 s)").arg(at(due)).arg(in / 60).arg(in % 60, 2, 10, QChar('0'))
                             : QStringLiteral("%1 (in %2 h %3 min)").arg(at(due)).arg(in / 3600).arg(in / 60 % 60, 2, 10, QChar('0'));
        }
        ends = s.untilStop || s.continuous ? (s.untilStop ? QStringLiteral("when Stop is pressed")
                                                          : QStringLiteral("after %1 points").arg(s.schedule.total))
                                           : QStringLiteral("about %1").arg(at(s.schedule.end()));
        file = QFileInfo(s.file).fileName();
        if (!s.lastError.isEmpty()) problem = "Retrying: " + s.lastError;
    } else if (m_loadedSeries) {
        status = m_loadedName;
        points = QStringLiteral("%1, opened from the file").arg(m_loadedPoints.size());
    } else if (s.ended.isValid()) {
        status = "Series finished";
        points = QString::number(s.points) + (s.missed ? QStringLiteral(" · %1 missed").arg(s.missed) : QString());
        ends = at(s.ended);
        file = QFileInfo(s.file).fileName();
    } else status = "Not started";
    m_seriesStatus->setText(status);
    m_seriesTiming->setText(problem);
    m_seriesTiming->setVisible(!problem.isEmpty());
    m_spPoints->setText(points);
    m_spNext->setText(next);
    m_spEnds->setText(ends);
    m_spFile->setText(file);
    m_seriesProg->setRowVisible(m_spPoints, !points.isEmpty());
    m_seriesProg->setRowVisible(m_spNext, !next.isEmpty());
    m_seriesProg->setRowVisible(m_spEnds, !ends.isEmpty());
    m_seriesProg->setRowVisible(m_spFile, !file.isEmpty());
    {   // a running series: interval and stop after stay editable; when and what it measures do not
        const bool on = s.running || s.waitingToStart;
        if (on && !m_seriesSummary->isHidden()) updateSeriesSummary();
        if (auto* fl = qobject_cast<QFormLayout*>(m_seriesForm->layout())) fl->setRowVisible(m_whenAt->parentWidget(), !on);
        m_whenAt->setEnabled(!on);
        m_atTime->setEnabled(!on && m_whenAt->isChecked());
        m_whatScan->setEnabled(!on);
        m_whatWl->setEnabled(!on);
        m_wavelengths->setEnabled(!on);
    }

    const QVector<Workflow::SeriesPoint>& data = m_loadedSeries ? m_loadedPoints : s.data;
    if (!force && data.size() == m_seriesShownPoints) return;
    if (data.size() < m_seriesSpec.size()) m_seriesSpec.clear();   // another series
    m_seriesShownPoints = data.size();
    const bool scan = shownSeriesIsScan();
    const int total = m_loadedSeries ? int(data.size()) : std::max(s.schedule.total, int(data.size()));
    auto frac = [total](int i) { return total > 1 ? double(i) / (total - 1) : 1.0; };
    m_timeName = m_loadedSeries ? m_loadedName : s.name;
    m_timeT.clear();
    m_timeV.clear();
    m_timeLabels.clear();
    QVector<double> t;
    QVector<QVector<double>> v;
    QStringList labels;
    QVector<QColor> cols;
    if (scan) {
        loadSeriesSpectra();
        if (m_mode == 1) {   // all spectra, red (first) to blue (last), and the picked wavelengths
            QVector<Spectrum> over;
            QVector<QColor> oc;
            for (int i = 0; i + 1 < m_seriesSpec.size(); ++i)
                if (!m_seriesSpec[i].isEmpty()) { over << m_seriesSpec[i]; oc << PlotWidget::timeColour(frac(i)); }
            m_plot->setOverlay(over, oc);
            m_liveOverlayN = -1;   // (a scan in progress adds the newest finished one again)
            if (!m_seriesSpec.isEmpty()) {
                m_plot->setMainColour(PlotWidget::timeColour(frac(m_seriesSpec.size() - 1)));
                if (m_session.state()["job"].toString() != "scan") m_plot->setSpectra(m_seriesSpec.last(), {});
            }
            QVector<QColor> mc;
            for (int k = 0; k < m_picks.size(); ++k) mc << pickColour(k);
            m_plot->setMarkers(m_picks, mc);
        }
        for (int k = 0; k < m_picks.size(); ++k) m_timeLabels << QString::number(m_picks[k], 'g', 6) + " nm";
        for (int i = 0; i < m_seriesSpec.size() && i < data.size(); ++i) {
            QVector<double> row;
            for (double nm : m_picks) row << valueAt(m_seriesSpec[i], nm);
            m_timeT << data[i].t;
            m_timeV << row;
        }
        // every picked wavelength in the one plot (one line each, in its marker's colour)
        if (!m_picks.isEmpty()) {
            for (int k = 0; k < m_picks.size(); ++k) { labels << m_timeLabels[k]; cols << pickColour(k); }
            for (int i = 0; i < m_timeT.size(); ++i) { t << m_timeT[i]; v << m_timeV[i]; }
        }
        m_timeTitle->setText(m_picks.isEmpty() ? QString() : "A at " + m_timeLabels.join(", "));
        if (m_mode == 1 && m_session.state()["job"].toString() != "scan" && !m_seriesSpec.isEmpty()) {
            m_lastName->setText(m_timeName);
            setReadout(QStringLiteral("%1 %2 · latest %3").arg(m_seriesSpec.size()).arg(m_seriesSpec.size() == 1 ? "spectrum" : "spectra")
                                   .arg(QFileInfo(data.value(m_seriesSpec.size() - 1).file).completeBaseName()));
        }
    } else {
        const QVector<double> wls = m_loadedSeries ? m_loadedWavelengths : s.wavelengths;
        for (double w : wls) { labels << QString::number(w, 'g', 6) + " nm"; m_timeLabels << labels.last(); }
        for (int k = 0; k < labels.size(); ++k) cols << th.series(k);
        for (const auto& p : data) { t << p.t; v << p.values; }
        m_timeT = t;
        m_timeV = v;
        m_timeTitle->setText(labels.isEmpty() ? QString() : "A at " + labels.join(", "));
        if (isSeriesMode() && !t.isEmpty()) {
            m_lastName->setText(m_timeName);
            setReadout(QStringLiteral("%1 points").arg(t.size()));
        }
    }
    const bool open = m_loadedSeries || t.isEmpty() || s.continuous || s.untilStop;
    m_seriesPlot->setData(t, v, labels, open ? (t.isEmpty() ? 0 : t.last())
                                             : s.schedule.everyS * std::max(0, s.schedule.total - 1), cols);
    QStringList leg;
    for (int i = 0; i < labels.size(); ++i)
        leg << QStringLiteral("<b style='color:%1'>●</b> %2").arg(cols.value(i, th.accent).name(), labels[i]);
    if (scan) leg << "spectra: <span style='color:" + PlotWidget::timeColour(0).name() + "'>first</span> → <span style='color:" +
                         PlotWidget::timeColour(1).name() + "'>last</span>";
    m_seriesLegend->setText(leg.join("&nbsp;&nbsp;&nbsp;&nbsp;"));
}
void MainWindow::onSpectrum() {
    // live: the scan as it comes in, with the last measurement faint behind it
    const QJsonObject st = m_session.state();
    if (st["job"].toString() != "scan") return;
    Spectrum s = m_session.spectrum();
    if (s.isEmpty()) return;
    // The Lambda streams raw energy (lamp × grating × detector): with a blank, show A point by point, as the result
    // will be. The raw curve looks like a spectrum but is not the sample's (Banshee, 2026-12-02).
    const QString ord = m_session.params().ordinate;
    if (ord == "E1" || ord == "E2") s.meta["energy"] = ord;   // single beam: the energy is the result
    else if (s.ordinate == kRaw) {
        const Spectrum bg = m_session.background();
        bool ok = bg.size() >= s.size();
        for (int i = 0; ok && i < s.size(); ++i) ok = std::abs(bg.x[i] - s.x[i]) < 1e-6;
        if (ok) {
            for (int i = 0; i < s.size(); ++i)
                s.y[i] = s.y[i] > 0 && bg.y[i] > 0 ? std::log10(bg.y[i] / s.y[i]) : NAN;
            s.ordinate = kAbs;
        }
    }
    const ScanParams sp = m_session.params();   // the whole range on the axis while the scan fills in
    if (!s.meta.contains("start_nm")) s.meta["start_nm"] = sp.startNm;
    if (!s.meta.contains("end_nm")) s.meta["end_nm"] = sp.endNm;
    if (m_mode == 1 && shownSeriesIsScan()) {
        // the scan in progress is drawn as the main trace; the newest finished spectrum (the main trace until now)
        // joins the others, so no spectrum leaves the plot while the next one fills in
        if (!m_loadedSeries && int(m_seriesSpec.size()) != m_liveOverlayN) {
            m_liveOverlayN = int(m_seriesSpec.size());
            const int total = std::max(m_wf->series().schedule.total, m_liveOverlayN + 1);
            auto frac = [total](int i) { return total > 1 ? double(i) / (total - 1) : 1.0; };
            QVector<Spectrum> over;
            QVector<QColor> oc;
            for (int i = 0; i < m_seriesSpec.size(); ++i)
                if (!m_seriesSpec[i].isEmpty()) { over << m_seriesSpec[i]; oc << PlotWidget::timeColour(frac(i)); }
            m_plot->setOverlay(over, oc);
            m_plot->setMainColour(PlotWidget::timeColour(frac(m_liveOverlayN)));
        }
        m_plot->setSpectra(s, {});
    } else if (m_mode == 0) showSingles(&s);
    else m_plot->setSpectra(s, m_current);
    m_wheel->setSpectrum(s);
    m_lastName->setText(s.title.isEmpty() ? QStringLiteral("Measuring…") : s.title + "…");
    setReadout(QStringLiteral("%1 of %2 points").arg(st["progress"].toObject()["done"].toInt()).arg(st["progress"].toObject()["total"].toInt()));
}

void MainWindow::onLogged(const QJsonObject& row) {
    refreshToday();
    const QString kind = row["kind"].toString();
    const QString path = row["folder"].toString() + "/" + row["file"].toString();
    if (kind == "spectrum") showFile(path, kind);
    if (kind == "reading") {
        m_ratioResult->setText(QStringLiteral("<span style='color:%1'>%2</span>  %3").arg(Theme::current().text.name(),
                               esc(row["values"].toString()), esc(row["note"].toString())));
    }
    m_currentRow = row;
}

void MainWindow::showFile(const QString& path, const QString& kind) {
    Spectrum s;
    QString e;
    if (!readSpectrumFile(path, &s, &e)) return message(e, true);
    showSpectrum(s, path, kind);
}

void MainWindow::showSpectrum(Spectrum s, const QString& path, const QString& kind) {
    if (s.title.isEmpty()) s.title = QFileInfo(path).completeBaseName();
    if (!m_current.isEmpty()) m_previous = m_current;
    m_current = s;
    m_singles << s;   // Spectrum mode: every spectrum stays on the plot until Clear
    if (m_singles.size() > kMaxSingles) m_singles.removeFirst();
    m_plot->setSpectra(m_current, m_previous);
    if (m_mode == 0) showSingles();
    m_wheel->setSpectrum(m_current);
    m_lastName->setText(QFileInfo(path).completeBaseName());
    m_lastName->setProperty("shown", m_lastName->text());   // back to this title after the calibration view
    m_readout->setProperty("saved", kind == "spectrum");
    updateReadout();
    updateRatio();
    if (kind != "spectrum") setMode(0);
}

// Spectrum mode: the spectra measured or opened since Clear (those in the latest one's unit), in measurement order;
// a scan in progress is drawn last.
void MainWindow::showSingles(const Spectrum* live) {
    const auto unitOf = [](const Spectrum& s) { return s.ordinate + '\n' + s.meta["unit"].toString(); };   // a file's own unit counts too
    const auto hidden = [](const Spectrum& s) { return s.meta.value("hidden").toBool(); };   // unticked under Spectra
    QString unit;
    if (live) unit = unitOf(*live);
    else
        for (int k = int(m_singles.size()) - 1; k >= 0 && unit.isEmpty(); --k)
            if (!hidden(m_singles[k])) unit = unitOf(m_singles[k]);
    QVector<Spectrum> list;
    int ticked = 0;
    for (Spectrum& q : m_singles) {
        if (!live && !hidden(q) && unitOf(q) != unit) q.meta["hidden"] = true;   // a newer one in another unit: one plot, one unit
        if (hidden(q) || unitOf(q) != unit) continue;   // (a scan in another unit: the ticked ones wait, not drawn)
        ++ticked;
        list << q;
    }
    if (m_spectraBtn) {
        m_spectraBtn->setText(m_singles.size() > 1 ? QStringLiteral("Spectra: %1 of %2 shown").arg(ticked).arg(m_singles.size()) : QStringLiteral("Spectra"));
        m_spectraBtn->setEnabled(!m_singles.isEmpty());
    }
    Spectrum main;
    if (live) main = *live;
    else if (!list.isEmpty()) main = list.takeLast();
    QVector<QColor> cols;
    const Theme& th = Theme::current();
    for (int i = 0; i < list.size(); ++i) cols << th.series(i);
    m_plot->setOverlay(list, cols);
    m_plot->setMainColour(th.series(int(list.size())));
    m_plot->setSpectra(main, {});
    m_styleBar->showAutoValue(m_plot->autoStackOffset());
    refreshAtPlot();
}

void MainWindow::applyPlotStyle() {
    m_plot->setStack(m_styleBar->offset(), m_styleBar->angle());
    m_plot->setPoints(m_styleBar->points());
    updateView();
    m_styleBar->showAutoValue(m_plot->autoStackOffset());
}

// The values beside the title; a spectrum's details in the tooltip do not outlive it.
void MainWindow::setReadout(const QString& text) {
    m_readout->setText(text);
    m_readout->setToolTip({});
}

void MainWindow::updateReadout() {
    const Theme& th = Theme::current();
    double lm, am;
    Q_UNUSED(th);
    Q_UNUSED(lm);
    Q_UNUSED(am);
    const QString how = fileSettings(m_current);   // an instrument's own file: how it was measured
    QString set = how.isEmpty() ? QString() : " · " + esc(how);
    if (m_current.instrument == "gbc920" && m_current.meta["zero"].toString() == "none")
        set += QStringLiteral(" · <span style='color:%1'>no blank and no zero: A has an offset</span>").arg(th.accentHover.name());
    else if (m_current.instrument == "gbc920" && m_current.meta["zero"].toString() == "800 nm")
        set += QStringLiteral(" · no blank: A is zero at 800 nm only");
    if (m_current.instrument == "gbc920" && m_current.meta.contains("warning"))
        set += QStringLiteral(" · <span style='color:%1'>%2</span>").arg(th.accentHover.name(), esc(m_current.meta["warning"].toString()));
    if (m_current.meta.contains("unit_note")) set += " · " + esc(m_current.meta["unit_note"].toString());
    if (m_current.ordinate == kAbs) {   // λmax and its absorbance are on the plot itself
        // mostly negative A: more light through the sample than through the blank (sample in the reference beam?)
        int neg = 0;
        double lo = 0;
        for (double y : m_current.y) {
            neg += y < -0.01;
            lo = std::min(lo, y);
        }
        const bool negative = m_current.size() > 5 && neg > m_current.size() / 2 && lo < -0.02;
        setReadout(QStringLiteral("%1–%2 nm%3%4%5").arg(std::min(m_current.x.value(0), m_current.x.value(m_current.size() - 1)), 0, 'g', 5)
                               .arg(std::max(m_current.x.value(0), m_current.x.value(m_current.size() - 1)), 0, 'g', 5)
                               .arg(m_readout->property("saved").toBool() ? QStringLiteral(" · saved") : QString(), set,
                                    negative ? QStringLiteral(" · <span style='color:%1'>negative A: sample in the reference beam (B)?</span>")
                                                   .arg(th.accentHover.name())
                                             : QString()));
        const QString detail = fileSettingsDetail(m_current);
        m_readout->setToolTip(negative ? "Most of the spectrum is below zero: more light passed the sample than the blank. "
                                         "Usual causes: the sample in the reference position (B) instead of the sample position (A), "
                                         "or the blank and sample cuvettes swapped. Swap them and measure again."
                                             + (detail.isEmpty() ? QString() : "\n" + detail)
                                       : detail);
    } else {
        setReadout(QStringLiteral("%1 points · %2%3").arg(m_current.size()).arg(m_current.ordinate, set));
        m_readout->setToolTip(fileSettingsDetail(m_current));
    }
}

void MainWindow::updateRatio() {
    if (m_current.isEmpty()) return;
    QVector<double> nms;
    if (!parseWavelengths(m_ratioNm->text(), &nms)) return;
    QStringList parts;
    QVector<double> vals;
    Spectrum a = m_current;
    if (a.ordinate == kPercentT) m_current.convertedTo(kAbs, &a);   // a file in %T: A is calculated from it
    const bool isA = a.ordinate == kAbs;                            // energy keeps its own values, without "A"
    for (double nm : nms) {
        const double v = valueAt(a, nm);
        vals << v;
        parts << (isA ? QStringLiteral("A%1 %2") : QStringLiteral("%1 nm: %2")).arg(nm, 0, 'g', 6).arg(std::isfinite(v) ? QString::number(v, 'f', isA ? 3 : 4) : "–");
    }
    bool any = false;
    for (double v : vals) any = any || std::isfinite(v);
    if (!any) {
        m_ratioResult->setText(esc(m_ratioNm->text()) + " nm: outside the shown spectrum");
        return;
    }
    QString t = parts.join(" · ");
    if (vals.size() == 2 && std::isfinite(vals[0]) && std::isfinite(vals[1]) && vals[1] != 0)
        t += QStringLiteral(" · %1/%2 = <b style='color:%3'>%4</b>").arg(nms[0], 0, 'g', 6).arg(nms[1], 0, 'g', 6)
                 .arg(Theme::current().accent.name()).arg(vals[0] / vals[1], 0, 'f', 2);
    m_ratioResult->setText(esc(m_lastName->text()) + ": " + t);
}

void MainWindow::refreshToday() { m_todayKey = m_wf->currentFolder(); }

// File → Recent measurements: today's last ten, newest first.
void MainWindow::fillRecentMenu(QMenu* menu) {
    menu->clear();
    QList<QJsonObject> rows = m_wf->today();
    int n = 0;
    for (int i = int(rows.size()) - 1; i >= 0 && n < 10; --i) {
        const QJsonObject r = rows[i];
        const QString kind = r["kind"].toString();
        if (kind == "series-scan") continue;
        ++n;
        const QString when = QDateTime::fromString(r["time"].toString(), Qt::ISODate).toString("HH:mm");
        QString what = r["name"].toString();
        if (kind == "series") what += " (series)";
        else if (kind == "blank") what += " (blank)";
        else if (kind == "reading") what += " (reading)";
        QAction* a = menu->addAction(when + "   " + what, this, [this, r] { openRow(r); });
        a->setToolTip(r["folder"].toString() + "/" + r["file"].toString());
    }
    if (n == 0) menu->addAction("Nothing measured today yet")->setEnabled(false);
    menu->addSeparator();
    menu->addAction("Open the data folder", this, [this] {
        QDir().mkpath(m_wf->currentFolder());
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_wf->currentFolder()));
    });
}

// Help: one window per page (raised if open)
void MainWindow::showHelp(const QString& page, const QString& title) {
    if (QDialog* open = m_help.value(page)) {
        open->show();
        open->raise();
        open->activateWindow();
        return;
    }
    QFile f(QStringLiteral(":/help/%1.html").arg(page));
    if (!f.open(QIODevice::ReadOnly)) return;
    auto* d = new QDialog(this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setObjectName("help-" + page);
    d->setWindowTitle(title);
    m_help[page] = d;
    auto* l = new QVBoxLayout(d);
    auto* b = new QTextBrowser;
    b->setAccessibleName("Page");
    b->setOpenExternalLinks(true);
    b->setHtml(QString::fromUtf8(f.readAll()));
    l->addWidget(b, 1);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(bb, &QDialogButtonBox::rejected, d, &QDialog::reject);
    l->addWidget(bb);
    d->resize(760, std::min(780, int(height() * 0.95)));
    d->show();
}

// File > Open: any file the program writes (and other programs' spectra), shown as when it was measured. Not while
// something is measured or asked for; before sign-in the file waits for the user.
void MainWindow::openAnyFile(const QString& file, const CsvChoices& choices) {
    if (!m_signedIn && signInOn()) {
        m_pendingOpen = file;
        return;
    }
    if (m_session.isActive() || m_wf->hasPrompt() || m_wf->queueRunning() || m_wf->series().running ||
        m_wf->series().waitingToStart)
        return message("Wait until the measurement is done to open " + QFileInfo(file).fileName(), true);
    QString path, e;
    const QString kind = openKind(file, &path, &e);
    if (kind.isEmpty()) return message(e, true);
    if (kind == "series") return openSeriesFile(path, QFileInfo(path).completeBaseName().remove(QRegularExpression("_(series|time)$")));
    if (kind == "samples") {
        if (!m_wf->openSamples(path, &e)) return message(e, true);
        const auto& rows = m_wf->samples();
        if (!rows.isEmpty() && std::isfinite(rows.last().nm)) m_swNm->setValue(rows.last().nm);
        setMode(kModeSingleWl);
        refreshSamples(true);
        return message("Opened " + QFileInfo(path).fileName() + ": new readings make a new table, the file stays as it is");
    }
    if (kind == "calibration") {
        if (!m_wf->openCalibration(path, &e)) return message(e, true);
        m_readWl = !m_wf->calibration().scan;   // the right panel as the calibration was made: no setting is changed
        refreshCalib();
        setMode(3);
        return message("Opened " + QFileInfo(path).fileName() + ": changes make a new calibration file, the file stays as it is");
    }
    if (kind == "spectra") {
        QList<Spectrum> v;
        if (!readWideCsv(path, &v, &e)) return message(e, true);
        return showOpened(v, path, {});
    }
    QList<Spectrum> v;   // a spectrum, or every data column of another program's CSV
    CsvInfo info;
    if (!readSpectraFile(path, choices, &v, &info, &e)) return message(e, true);
    showOpened(v, path, info.notes);
}

// Several files at once: the questions first (a first line that reads two ways: per file; the unit: one for all), then
// each file opened with its answers. Cancelled: those files are not opened.
void MainWindow::openFiles(const QStringList& files) {
    const bool busy = m_session.isActive() || m_wf->hasPrompt() || m_wf->queueRunning() || m_wf->series().running ||
                      m_wf->series().waitingToStart;
    if ((!m_signedIn && signInOn()) || busy) {   // openAnyFile keeps it for after sign-in, or says to wait
        for (const QString& f : files) openAnyFile(f);
        return;
    }
    QHash<QString, CsvChoices> choices;
    QStringList skipped;
    QList<QPair<QString, CsvInfo>> infos;
    for (const QString& f : files) {
        QString path, e;
        if (openKind(f, &path, nullptr) != "spectrum" || !isCsvSpectrumFile(path)) continue;
        CsvChoices c;
        CsvInfo info;
        QList<Spectrum> v;
        if (!readCsvSpectra(path, c, &v, &info, &e)) {
            if (!info.commasAsked) continue;   // openAnyFile gives the reason
            const OpenQuestion q = commasQuestion(QFileInfo(path).fileName(), info);
            const int a = ask(q);
            if (a < 0) { skipped << f; continue; }
            c.commas = q.answers[a];
            if (!readCsvSpectra(path, c, &v, &info, &e)) { choices[f] = c; continue; }
        }
        choices[f] = c;
        infos << qMakePair(QFileInfo(path).fileName(), info);
    }
    const OpenQuestion uq = unitQuestion(infos);
    if (!uq.answers.isEmpty()) {
        const int a = ask(uq);
        if (a < 0) return message("Nothing opened");
        for (CsvChoices& c : choices) c.unit = uq.answers[a];
    }
    for (const QString& f : files)
        if (!skipped.contains(f)) openAnyFile(f, choices.value(f));
    if (!skipped.isEmpty() && skipped.size() == files.size()) message("Nothing opened");
}

int MainWindow::ask(const OpenQuestion& q) {
    QMessageBox box(QMessageBox::Question, q.title, q.text, QMessageBox::NoButton, this);
    box.setProperty("title", q.title);   // macOS message boxes have no window title: --remote reads this
    QList<QAbstractButton*> bs;
    for (const QString& l : q.labels) bs << box.addButton(l, QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Cancel);
    if (q.preselected >= 0 && q.preselected < bs.size()) box.setDefaultButton(qobject_cast<QPushButton*>(bs[q.preselected]));
    box.exec();
    const int i = int(bs.indexOf(box.clickedButton()));
    return i;
}

// Opened spectra on the plot (Spectrum mode), the first one as the current (as the open command from outside has it);
// %T/%R and A converted to the first one's unit; the others listed unticked under Spectra (one plot, one unit). The
// message and notes as the open command's reply says them (openedView).
void MainWindow::showOpened(const QList<Spectrum>& all, const QString& path, const QStringList& notes) {
    if (all.isEmpty()) return;
    const OpenedView view = openedView(all, path, notes);
    const QList<Spectrum>& v = view.shown;
    if (m_mode != 0) setMode(0);
    if (v.size() == 1 && view.listed.isEmpty()) {
        showSpectrum(v.first(), path, "file");
        m_readout->setProperty("saved", true);
        updateReadout();
        if (!view.notes.isEmpty()) message(view.notes.join(' '));
        return;
    }
    for (int i = int(view.listed.size()) - 1; i >= 0; --i) {   // listed, not shown: below the shown ones in Spectra
        Spectrum h = view.listed[i];
        h.meta["hidden"] = true;
        m_singles << h;
    }
    for (int i = int(v.size()) - 1; i >= 0; --i) m_singles << v[i];   // the first last: the main trace
    m_previous = v.size() > 1 ? v[1] : m_current;
    m_current = v.first();
    while (m_singles.size() > kMaxSingles) m_singles.removeFirst();
    m_plot->setSpectra(m_current, m_previous);
    showSingles();
    m_wheel->setSpectrum(m_current);
    m_lastName->setText(QFileInfo(path).completeBaseName());
    m_lastName->setProperty("shown", m_lastName->text());
    m_readout->setProperty("saved", true);
    updateReadout();
    updateRatio();
    message((QStringList{view.message} + view.notes).join(' '));
}

// Spectra: one spectrum shown or not. Shown: those in another unit are unticked (one plot, one unit); the newest shown
// is the current spectrum.
void MainWindow::showSingle(int i, bool on) {
    if (i < 0 || i >= m_singles.size()) return;
    const auto unitOf = [](const Spectrum& s) { return s.ordinate + '\n' + s.meta["unit"].toString(); };
    if (on) {
        m_singles[i].meta.remove("hidden");
        for (Spectrum& q : m_singles)
            if (unitOf(q) != unitOf(m_singles[i])) q.meta["hidden"] = true;
    } else {
        m_singles[i].meta["hidden"] = true;
    }
    int shown = -1;
    for (int k = int(m_singles.size()) - 1; k >= 0 && shown < 0; --k)
        if (!m_singles[k].meta.value("hidden").toBool()) shown = k;
    if (shown < 0) {   // none ticked: nothing shown, as after Clear (the list stays)
        showSingles();
        return clearShown();
    }
    m_current = m_singles[shown];
    m_previous = {};
    m_wheel->setSpectrum(m_current);
    m_lastName->setText(m_current.title);
    m_lastName->setProperty("shown", m_lastName->text());
    showSingles();
    updateReadout();
    updateRatio();
}

// Nothing on the plot: no current spectrum (Save says so), no readout, colour or ratio. Clear, and Spectra with none ticked.
void MainWindow::clearShown() {
    m_current = {};
    m_previous = {};
    m_currentRow = {};
    m_plot->setOverlay({}, {});
    m_plot->setSpectra({}, {});
    m_wheel->setSpectrum({});
    m_lastName->setText("No measurement shown");
    m_lastName->setProperty("shown", QString());
    setReadout({});
    m_ratioResult->clear();
}

void MainWindow::fillSpectraMenu() {
    m_spectraMenu->clear();
    for (int k = int(m_singles.size()) - 1, n = 1; k >= 0; --k, ++n) {
        const Spectrum& s = m_singles[k];
        // the unit once: a heading that ends in its unit ("Sample 2 (%T)") keeps it, and a conversion is shown as "→ absorbance"
        QString t;
        if (s.title.trimmed().endsWith(')'))
            t = s.meta.contains("converted_from") ? QStringLiteral("%1 → %2").arg(s.title.trimmed(), unitLabel(s)) : s.title.trimmed();
        else {
            t = QStringLiteral("%1 (%2").arg(s.title.isEmpty() ? QStringLiteral("spectrum %1").arg(n) : s.title, unitLabel(s));
            if (s.meta.contains("converted_from")) t += QStringLiteral(", from %1").arg(s.meta["converted_from"].toString());
            t += ')';
        }
        QAction* a = m_spectraMenu->addAction(QString(t).replace('&', QLatin1String("&&")));
        a->setCheckable(true);
        a->setChecked(!s.meta.value("hidden").toBool());
        a->setProperty("command", QStringLiteral("main.spectrum-%1").arg(n));
        connect(a, &QAction::toggled, this, [this, k](bool on) { showSingle(k, on); });
    }
}

void MainWindow::openSeriesFile(const QString& path, const QString& name) {
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) return message("Can't open " + path, true);
    QTextStream ts(&in);
    QStringList header;
    QVector<Workflow::SeriesPoint> pts;
    QVector<double> wls;
    int tCol = 1;   // a series: time, elapsed_s, A…; saved from the time plot: time_s, A…
    while (!ts.atEnd()) {
        const QString l = ts.readLine();
        if (l.startsWith('#') || l.trimmed().isEmpty()) continue;
        const QStringList c = parseCsvLine(l.trimmed());
        if (header.isEmpty()) {
            header = c;
            tCol = header.value(0) == "time_s" ? 0 : 1;
            for (const QString& h : header)
                if (h.startsWith("A_")) wls << QString(h).remove("A_").remove("nm").toDouble();
            continue;
        }
        Workflow::SeriesPoint p;
        bool ok = false;
        p.t = c.value(tCol).toDouble(&ok);
        if (!ok) continue;
        if (tCol == 1) p.time = QDateTime::fromString(c.value(0), Qt::ISODateWithMs);
        for (int i = tCol + 1; i < header.size(); ++i)
            if (header[i].startsWith("A_")) p.values << (c.value(i).isEmpty() ? NAN : c.value(i).toDouble());
        const int fc = int(header.indexOf("file"));
        if (fc >= 0 && !c.value(fc).isEmpty()) {   // beside the series, else in the day's folder it was measured on
            p.file = QFileInfo(path).absolutePath() + "/" + c.value(fc);
            if (p.time.isValid()) {   // a scan is saved in the folder of the day it was measured
                const QString day = QFileInfo(path).absolutePath() + "/../" + p.time.date().toString("yyyy-MM-dd") + "/" + c.value(fc);
                if (QFileInfo::exists(day)) p.file = QFileInfo(day).absoluteFilePath();
            }
        }
        pts << p;
    }
    if (pts.isEmpty()) return message(QFileInfo(path).fileName() + ": no points", true);
    m_loadedPoints = pts;
    m_loadedWavelengths = wls;
    m_loadedScan = header.contains("file");
    m_loadedName = name;
    m_loadedSeries = true;
    m_seriesSpec.clear();
    setMode(1);
}

void MainWindow::openRow(const QJsonObject& r) {
    const QString kind = r["kind"].toString();
    const QString path = r["folder"].toString() + "/" + r["file"].toString();
    if (kind == "series" || path.endsWith(".json")) return openAnyFile(path);   // the same checks as File > Open
    if (path.endsWith(".csv")) openAnyFile(path);   // a table or calibration opens as one, not as a spectrum
}
// The session's notes, reworded for the operator; bytes stay in the traffic log.
void MainWindow::onActivity() {
    {   // the live scan line
        const QJsonObject st = m_session.state();
        const QJsonObject pr = st["progress"].toObject();
        const QString job = st["job"].toString();
        const int done = pr["done"].toInt(), total = pr["total"].toInt();
        const bool scanning = job == "scan" || job == "baseline" || job == "autozero";
        if (scanning && (!m_tickClock.isValid() || job != m_tickJob)) {
            m_tickClock.start();
            m_tickJob = job;
            auto drv = makeDriver(m_session.kind());
            m_tickEstimate = drv && job != "autozero" ? drv->estimateScanSeconds(m_session.params()) : NAN;
            m_tickFirstS = NAN;
            m_tickPhase.clear();
        }
        const QString phase = st["job_step"].toString();
        if (phase != m_tickPhase) {
            m_tickPhase = phase;
            m_tickPhaseClock.start();
        }
        if (!scanning) m_tickClock.invalidate();
        const QString step = st["connect_step"].toString();
        const bool reading = job == "read_at" && !st["job_step"].toString().isEmpty();
        m_tick->setVisible(scanning || !step.isEmpty() || reading);
        if (!scanning && !step.isEmpty()) m_tick->setText(QStringLiteral("Connecting  ·  ") + step);
        if (reading) {
            const QString t = st["job_step"].toString();
            m_tick->setText(t.left(1).toUpper() + t.mid(1));
        }
        auto mmss = [](int s) {
            return s >= 60 ? QStringLiteral("%1 min %2 s").arg(s / 60).arg(s % 60, 2, 10, QChar('0'))
                           : QStringLiteral("%1 s").arg(s);
        };
        if (scanning && job == "autozero") {
            m_tick->setText(QStringLiteral("Auto zero (0 %T calibration)  ·  %1").arg(mmss(int(m_tickClock.elapsed() / 1000))));
        } else if (scanning) {
            const Spectrum s = m_session.spectrum();
            QString where = QStringLiteral("starting");
            if (!s.isEmpty()) {
                const int i = s.size() - 1;
                double y = s.y[i];
                QString unit = s.ordinate;
                const Spectrum bg = m_session.background();
                const QString ord = m_session.params().ordinate;
                if (s.ordinate == kRaw && job == "scan" && ord != "E1" && ord != "E2" && bg.size() > i && std::abs(bg.x[i] - s.x[i]) < 1e-6 && y > 0 && bg.y[i] > 0) {
                    y = std::log10(bg.y[i] / y);   // the Lambda: A from the blank, as the result will be
                    unit = kAbs;
                }
                where = QStringLiteral("%1 nm · %2 %3").arg(s.x[i], 0, 'f', 1)
                            .arg(y, 0, 'f', unit == kRaw ? 4 : 3).arg(unit == kRaw ? QStringLiteral("(energy)") : unit);
            }
            // Before the scan (0 %T calibration, moving to the start) and after it (returning): the phase and how long
            // it has taken. While points arrive: the scan's own estimate, then the measured rate from the first point.
            const double el = m_tickClock.elapsed() / 1000.0;
            if (done > 0 && !std::isfinite(m_tickFirstS)) {
                m_tickFirstS = el;
                m_tickFirstDone = done;
            }
            const bool pointsCome = done > 0 && done < total;
            const bool before = done == 0 && phase != "scanning";
            const QString what = job == "baseline" ? QStringLiteral("Blank") : QStringLiteral("Scanning");
            const int phaseS = int(m_tickPhaseClock.elapsed() / 1000);
            QString text;
            if (phase.startsWith("stopping")) {
                text = QStringLiteral("%1  ·  %2  ·  %3").arg(what, phase, mmss(phaseS));
            } else if (before) {
                text = QStringLiteral("%1  ·  %2  ·  %3").arg(what, phase.isEmpty() ? QStringLiteral("setting up the instrument") : phase, mmss(phaseS));
                if (std::isfinite(m_tickEstimate)) text += QStringLiteral("  ·  then the scan, about %1").arg(mmss(int(m_tickEstimate)));
            } else if (pointsCome || (done == 0 && phase == "scanning")) {
                double left = NAN;
                if (done - m_tickFirstDone > 3) left = (el - m_tickFirstS) / (done - m_tickFirstDone) * (total - done);
                else if (std::isfinite(m_tickEstimate)) left = std::max(0.0, m_tickEstimate - (std::isfinite(m_tickFirstS) ? el - m_tickFirstS : phaseS));
                text = QStringLiteral("%1  %2  ·  %3 of %4 points").arg(what, s.isEmpty() ? QStringLiteral("starting") : where).arg(done).arg(total);
                if (std::isfinite(left)) text += QStringLiteral("  ·  scan ends in about %1").arg(mmss(int(left)));
            } else {   // all points in: the instrument goes back to the start wavelength, then the result is saved
                text = QStringLiteral("%1  ·  %2  ·  %3").arg(what, phase.isEmpty() || phase == "scanning" ? QStringLiteral("finishing") : phase, mmss(phaseS));
            }
            m_tick->setText(text);
        }
    }
    static const QHash<QString, QString> jobs{{"connect", "Connecting to the instrument"},
                                              {"scan", "Scanning"},
                                              {"baseline", "Measuring the blank"},
                                              {"autozero", "Auto zero (0 %T calibration)"},
                                              {"goto", "Moving to the wavelength"},
                                              {"read", "Reading"},
                                              {"read_at", "Reading the absorbance"},
                                              {"settings", "Sending the settings"},
                                              {"instrument", "Sending the advanced settings"},
                                              {"lamp", "Switching a lamp"},
                                              {"clear", "Resetting the instrument's scan"}};
    const auto entries = m_session.log()->since(m_actSeq, 500);
    for (const TrafficEntry& e : entries) {
        m_actSeq = e.seq;
        if (e.kind != "note" && e.kind != "error") continue;
        QString s = e.text;
        static const QRegularExpression job(QStringLiteral("^job (\\w+) (started|done|failed)(: (.*))?$"));
        static const QRegularExpression proc(QStringLiteral("^(\\w+) (done|failed)(: (.*))?$"));
        static const QHash<QString, QString> procs{{"measure", "Measurement"}, {"blank", "Blank"}, {"read", "Reading"},
                                                   {"reconnect", "Reconnecting"}, {"series", "Time series"},
                                                   {"connection", "Connection"}};
        const auto m = job.match(s);
        if (m.hasMatch()) {
            const QString what = jobs.value(m.captured(1), m.captured(1));
            s = m.captured(2) == "started" ? what + "…" : m.captured(2) == "done" ? what + ": done"
                                                                                   : what + " failed: " + m.captured(4);
            if (m.captured(4).startsWith(QLatin1String(kNotInitialised)))   // the question about it is on screen
                s = QStringLiteral("The photometer is not initialised.");
        } else if (const auto p = proc.match(s); p.hasMatch() && procs.contains(p.captured(1))) {   // a whole procedure
            if (p.captured(1) == "connection" && p.captured(2) == "failed" && !p.captured(4).isEmpty()) s = p.captured(4);
            else s = procs[p.captured(1)] + (p.captured(2) == "done"   ? QStringLiteral(": done")
                                        : p.captured(4).isEmpty() ? QStringLiteral(": failed")
                                                                  : ": failed: " + p.captured(4));
        } else if (s.startsWith("waiting for the operator: ")) {
            s = s.mid(26);
        }
        if (s == m_activity->property("last").toString()) continue;   // a repeated error (idle polling) once only
        m_activity->setProperty("last", s);
        const QString time = QDateTime::fromMSecsSinceEpoch(qint64(e.t * 1000)).toString("HH:mm:ss");
        m_activity->appendPlainText(time + "  " + s);
    }
}

void MainWindow::onLog() {
    if (!m_logDock->isVisible()) {
        m_logSeq = m_session.log()->lastSeq();
        return;
    }
    const auto entries = m_session.log()->since(m_logSeq, 2000);
    if (entries.isEmpty()) return;
    m_logSeq = entries.last().seq;
    QStringList lines;
    for (const auto& e : entries) {
        const QString time = QDateTime::fromMSecsSinceEpoch(qint64(e.t * 1000)).toString("HH:mm:ss.zzz");
        if (m_logHideIdle && (e.kind == "out" || e.kind == "in") && !m_session.isBusy()) continue;
        if (e.kind == "out") lines << time + (e.dryRun ? "  would send " : "  → ") + e.text;
        else if (e.kind == "in") lines << time + "  ← " + e.text;
        else lines << time + "  # " + e.text;
    }
    if (!lines.isEmpty()) m_log->appendPlainText(lines.join('\n'));
}

// ---------------------------------------------------------------- demo (screenshots)

void MainWindow::runDemo(const QString& kind0, const QString& mode) {
    if (signInOn() && !m_signedIn) {   // after the sign-in
        const QString who = qEnvironmentVariable("LIBREUVVIS_SHOT_USER");
        m_demoKind = kind0.isEmpty() ? QStringLiteral("uv2101pc") : kind0;
        m_demoMode = mode;
        if (!who.isEmpty() && !QApplication::activeModalWidget()) signInBySlug(who);   // (not behind New user…)
        return;
    }
    const QString kind = normalizeKind(kind0).isEmpty() ? QStringLiteral("uv2101pc") : normalizeKind(kind0);
    m_session.setSimTimeScale(0.02);
    m_kind = kind;
    if (mode.startsWith("init")) {   // init-offer: the question; init: the self-test running
        m_simCold = true;
        m_demoInit = mode == "init";
        if (kind != "uv2101pc") m_session.setSimTimeScale(kind == "gbc920" ? 0.05 : 0.2);   // slow enough to look at
        m_session.handle({{"cmd", "connect"}, {"instrument", kind}, {"port", "sim"}, {"sim_cold", true}});
        return;
    }
    QJsonObject demo{{"cmd", "connect"}, {"instrument", kind}, {"port", "sim"}};
    if (kind == "lambda750") demo["sim_module"] = simModule();
    m_session.handle(demo);
    m_session.waitIdle(30000);
    if (mode == "ready") return refresh();   // connected, nothing measured yet
    if (mode == "series-heatmap")   // a quicker scan: the dye's two bands (420, 520 nm) at 2 nm steps
        m_session.handle({{"cmd", "preset_set"}, {"name", "custom"}, {"start", 650}, {"end", 350}, {"step", 2}});
    else
        m_session.handle({{"cmd", "preset_set"}, {"name", "vis"}});
    if (kind == "gbc920") m_session.handle({{"cmd", "set"}, {"speed", "500.9 nm/min"}, {"sample_cell", 2}});   // (the usual speed takes minutes)
    m_session.handle({{"cmd", "sample"}, {"name", "dye_A"}});
    m_session.handle({{"cmd", "blank"}, {"name", "water"}});
    m_session.waitIdle(60000);
    const bool styles = mode == "stacked" || mode == "heatmap";   // six spectra of rising concentration
    const bool series = mode.startsWith("series");   // the series measures its own spectra: one sample is enough
    for (int i = 0; i < (styles ? 6 : series ? 1 : 3); ++i) {
        if (styles) m_session.handle({{"cmd", "sim"}, {"key", "concentration"}, {"value", 0.3 + 0.15 * i}});
        m_session.handle({{"cmd", "measure"}});
        m_session.waitIdle(60000);
    }
    if (mode == "stacked") {
        m_styleBar->setStyle(PlotWidget::Stacked);
        m_styleBar->setAutoOffset(true);
        m_styleBar->setAngle(30);
    } else if (mode == "heatmap") {
        m_styleBar->setStyle(PlotWidget::HeatMap);
    }
    if (mode == "door") m_session.handle({{"cmd", "sim"}, {"key", "door_open"}, {"value", true}});
    if (mode == "blank-prompt") {   // the range changes, so the next scan asks for a blank (skippable)
        m_session.handle({{"cmd", "preset_set"}, {"name", "uvvis"}});
        m_session.handle({{"cmd", "measure"}, {"prompt", true}});
    } else if (mode == "series" || mode == "series-heatmap") {   // a simulated reaction (series-heatmap: as a heat map)
        m_session.handle({{"cmd", "sample"}, {"name", "dye_kinetics"}});
        m_everyN->setValue(1);
        m_everyUnit->setCurrentIndex(0);
        if (mode == "series-heatmap") m_everyN->setValue(1.2);   // a little more than one scan: no point missed
        m_forN->setValue(mode == "series-heatmap" ? 14 : 60);
        m_forUnit->setCurrentIndex(0);
        m_whatScan->setChecked(true);
        setMode(1);
        if (mode == "series-heatmap") {   // overlaid while it runs (the isosbestic point), a heat map once it is over
            m_styleBar->setStyle(PlotWidget::Overlay);
            auto* steps = new QObject(this);
            connect(m_wf.get(), &Workflow::changed, steps, [this, steps] {
                const int n = m_wf->series().points;
                if (n >= 14 || (n > 0 && !m_wf->series().running)) {
                    steps->deleteLater();
                    QTimer::singleShot(1000, this, [this] { m_styleBar->setStyle(PlotWidget::HeatMap); });
                }
            });
        }
        onBigButton();
    } else if (mode == "wavelength") {   // Single wavelength: a blank at 520 nm, then seven samples
        m_session.handle({{"cmd", "sample"}, {"name", "dye"}});
        m_swNm->setValue(520);
        setMode(kModeSingleWl);
        m_session.handle({{"cmd", "blank"}, {"nm", 520}, {"name", "water"}});
        m_session.waitIdle(60000);
        for (double c : {0.1, 0.2, 0.3, 0.4, 0.6, 0.8, 1.0}) {
            m_session.handle({{"cmd", "sim"}, {"key", "concentration"}, {"value", c}});
            m_session.handle({{"cmd", "sample_read"}, {"nm", 520}, {"seconds", 2}});
            m_session.waitIdle(60000);
            std::this_thread::sleep_for(std::chrono::milliseconds(1100));   // rows a second apart on the clock
        }
        refreshSamples(true);
    } else if (mode == "kinetics") {   // Series: one wavelength, as fast as possible, until Stop
        m_session.handle({{"cmd", "sim"}, {"key", "kinetics"}, {"value", 60}});
        m_session.handle({{"cmd", "sample"}, {"name", "dye_kinetics"}});
        m_wavelengths->setText("520");
        setMode(1);
        m_whatWl->setChecked(true);
        m_everyN->setValue(0);
        m_forN->setValue(0);
        m_whenAt->setChecked(false);
        onBigButton();
    } else if (mode.startsWith("spectra")) {   // a series of whole spectra; "spectra-split" also splits the view
        m_session.handle({{"cmd", "sim"}, {"key", "kinetics"}, {"value", 900}});
        m_session.handle({{"cmd", "sample"}, {"name", "dye_kinetics"}});
        m_everyN->setValue(2);
        m_everyUnit->setCurrentIndex(0);
        m_forN->setValue(12);
        m_forUnit->setCurrentIndex(0);
        m_whatScan->setChecked(true);
        setMode(1);
        onBigButton();
        QTimer::singleShot(6000, this, [this, mode] {
            addPick(520);
            addPick(450);
            if (mode == "spectra-split") { m_viewTabs->setCurrentIndex(1); m_splitBtn->setChecked(true); }
        });
    } else if (mode == "calibration") {   // ferrocene-like: three standards and an unknown at 520 nm
        setMode(3);
        m_session.handle({{"cmd", "calib_set"}, {"nm", 520}, {"unit", "mM"}, {"path_cm", 1.0}});
        m_session.handle({{"cmd", "sim"}, {"key", "sample"}, {"value", true}});
        for (double c : {0.2, 0.5, 1.0}) {
            m_session.handle({{"cmd", "sim"}, {"key", "concentration"}, {"value", c}});
            m_session.handle({{"cmd", "calib_standard"}, {"conc", c}, {"prompt", false}});
            m_session.waitIdle(60000);
        }
        m_session.handle({{"cmd", "sim"}, {"key", "concentration"}, {"value", 0.7}});
        m_session.handle({{"cmd", "sample"}, {"name", "unknown_A"}});
        m_session.handle({{"cmd", "calib_unknown"}, {"prompt", false}});
        m_session.waitIdle(60000);
        refreshCalib();
    } else if (mode == "queue") {
        m_session.handle({{"cmd", "queue_set"}, {"names", QJsonArray{"sample_A", "sample_B", "sample_C", "sample_D", "sample_E"}}});
        setMode(2);
        m_session.handle({{"cmd", "queue_run"}});
        for (int i = 0; i < 2; ++i) {
            m_session.handle({{"cmd", "continue"}});
            m_session.waitIdle(60000);
        }
    } else {
        setMode(0);
    }
    refresh();
}

void MainWindow::updateSeriesSummary() {
    if (!m_seriesSummary) return;
    // while a series runs the progress rows give the end time
    const bool busy = m_wf->series().running || m_wf->series().waitingToStart;
    static const int mul[] = {1, 60, 3600};
    m_forUnit->setEnabled(m_forN->value() != 0);
    m_atTime->setEnabled(m_whenAt->isChecked());
    if (m_swNm) m_wavelengths->setText(QString::number(m_swNm->value(), 'g', 6));   // the spectral settings' wavelength
    QVector<double> wls;
    parseWavelengths(m_wavelengths->text(), &wls);
    // the shortest interval is the time one point takes: a scan from the driver's estimate, a reading about 1.5 s
    double need = 0;
    if (m_whatScan->isChecked()) {
        if (auto d = makeDriver(m_kind.isEmpty() ? m_session.kind() : m_kind)) need = d->estimateScanSeconds(m_session.params());
    } else if (!wls.isEmpty()) {
        need = wls.size() == 1 ? 1.5 : wls.size() * 10.0;
        if ((m_kind.isEmpty() ? m_session.kind() : m_kind) == "gbc920") need = 5;   // 2 s of light, and its questions
    }
    if (!std::isfinite(need)) need = 0;
    if (m_session.isConnected() && m_session.isSimulated()) need *= m_session.simTimeScale();   // the simulator runs faster
    if (!m_everyN->hasFocus()) {
        const QSignalBlocker block(m_everyN);
        m_everyN->setMinimum(std::ceil(need / mul[m_everyUnit->currentIndex()] * 10) / 10);
    }
    m_seriesWarn->setVisible(false);
    if (busy || m_forN->value() == 0) { m_seriesSummary->setVisible(false); return; }
    const double step = std::max({need > 0 ? std::min(0.5, need) : 0.5, m_everyN->value() * mul[m_everyUnit->currentIndex()], need});
    const qint64 total = m_forUnit->currentIndex() == 0 ? qint64(step * (m_forN->value() - 1))
                                                         : qint64(m_forN->value()) * mul[m_forUnit->currentIndex() - 1];
    QDateTime begin = QDateTime::currentDateTime();
    if (m_whenAt->isChecked()) {
        begin.setTime(m_atTime->time());
        if (begin < QDateTime::currentDateTime()) begin = begin.addDays(1);
    }
    auto human = [](double x) {
        return x < 90 ? QStringLiteral("%1 s").arg(int(std::ceil(x))) : QStringLiteral("%1 min %2 s").arg(int(x) / 60).arg(int(x) % 60);
    };
    m_seriesSummary->setText((need > 0 ? QStringLiteral("Each point about %1  ·  ").arg(human(need)) : QString()) +
                             "Estimated finish: " + begin.addSecs(total).toString("HH:mm"));
    m_seriesSummary->setVisible(true);
}

// ---------------------------------------------------------------- troubleshooting

static QString sessionLogDir() {
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/logs";
}

QJsonObject MainWindow::logContext() {
    QJsonArray screens;
    for (QScreen* s : QGuiApplication::screens())
        screens.append(QJsonObject{{"name", s->name()},
                                   {"size", QStringLiteral("%1x%2").arg(s->size().width()).arg(s->size().height())},
                                   {"available", QStringLiteral("%1x%2").arg(s->availableSize().width()).arg(s->availableSize().height())},
                                   {"scale", s->devicePixelRatio()},
                                   {"dpi", s->logicalDotsPerInch()},
                                   {"primary", s == QGuiApplication::primaryScreen()}});
    QJsonObject o{{"screens", screens},
                  {"platform", QGuiApplication::platformName()},
                  {"operator", m_wf->settings().currentOperator()},
                  {"data_folder", m_wf->store().root()},
                  {"session_logs", sessionLogDir()},
                  {"settings_file", m_wf->settings().file()},
                  {"window", QStringLiteral("%1x%2").arg(width()).arg(height())}};
    QFile f(m_wf->settings().file());
    if (f.open(QIODevice::ReadOnly)) o["settings"] = QString::fromUtf8(f.readAll());
    return o;
}

void MainWindow::reportProblem() {
    QDialog d(this);
    d.setWindowTitle("Report a problem");
    auto* lay = new QVBoxLayout(&d);
    lay->addWidget(new QLabel("What were you doing when it went wrong?"));
    auto* note = new QPlainTextEdit;
    note->setMinimumSize(420, 140);
    lay->addWidget(note);
    QString folder = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    if (folder.isEmpty() || !QDir(folder).exists()) folder = QDir::homePath();
    auto* row = new QHBoxLayout;
    auto* where = new QLabel("Save to: " + QDir::toNativeSeparators(folder));
    auto* change = new QPushButton("Change…");
    row->addWidget(where, 1);
    row->addWidget(change);
    lay->addLayout(row);
    connect(change, &QPushButton::clicked, &d, [&] {
        const QString f = QFileDialog::getExistingDirectory(&d, "Save the report in", folder);
        if (f.isEmpty()) return;
        folder = f;
        where->setText("Save to: " + QDir::toNativeSeparators(folder));
    });
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    lay->addWidget(bb);
    if (d.exec() != QDialog::Accepted) return;

    const QString text = note->toPlainText().trimmed();
    uvvis::AppLog::instance().write("report", {{"note", text}, {"folder", folder}});
    if (m_recorder && m_recorder->active() && !text.isEmpty()) m_recorder->problem(text);   // the usage log too
    QList<QPair<QString, QByteArray>> files;
    QStringList contents;
    auto add = [&](const QString& path, const QString& name, const QString& what) {
        QFile f(path);
        if (path.isEmpty() || !f.open(QIODevice::ReadOnly)) return;
        files.append({name, f.readAll()});
        contents << QStringLiteral("  %1  %2").arg(name, -40).arg(what);
    };
    files.append({"note.txt", text.toUtf8() + "\n"});
    contents << QStringLiteral("  %1  %2").arg("note.txt", -40).arg("what the operator was doing");
    // the newest two sessions (the current one and the one before)
    const QStringList sessions = QDir(sessionLogDir()).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
    int n = 0;
    for (const QString& s : sessions) {
        if (!QFile::exists(sessionLogDir() + "/" + s + "/events.jsonl")) continue;
        add(sessionLogDir() + "/" + s + "/events.jsonl", "sessions/" + s + "/events.jsonl",
            n == 0 ? "the latest session log" : "the session before");
        add(sessionLogDir() + "/" + s + "/session.json", "sessions/" + s + "/session.json", "");
        if (++n == 2) break;
    }
    const QString app = uvvis::AppLog::instance().file();
    add(app, "app/" + QFileInfo(app).fileName(), "today's program log");
    add(m_wf->store().folder(QDate::currentDate(), m_wf->settings().currentOperator()) + "/log.csv", "day/log.csv",
        "today's measurements (" + m_wf->settings().currentOperator() + ")");
    add(m_wf->settings().file(), "settings/" + QFileInfo(m_wf->settings().file()).fileName(), "the settings");
    const QString readme =
        "LibreUVVis problem report\n\n"
        "Made " + QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm") + " by LibreUVVis " LIBREUVVIS_VERSION " (" +
        uvvis::buildCommit() + ") on " + QSysInfo::machineHostName() + ", operator " +
        m_wf->settings().currentOperator() + ".\n\nContents:\n" + contents.join('\n') +
        "\n\nThe logs are JSON lines: one entry per line, \"t\" in seconds since 1970 (UTC).\n"
        "These files contain operator and sample names. Keep this file within the lab.\n";
    files.prepend({"README.txt", readme.toUtf8()});
    const QString zip = folder + "/LibreUVVis-report-" + QDateTime::currentDateTime().toString("yyyy-MM-dd-HHmmss") + ".zip";
    QString err;
    if (!uvvis::writeZip(zip, files, &err)) {
        QMessageBox::warning(this, "Report a problem", "The report could not be saved: " + err);
        return;
    }
    uvvis::AppLog::instance().write("report_saved", {{"path", zip}});
    message("Report saved: " + QDir::toNativeSeparators(zip));
}

// ---------------------------------------------------------------- users (as in LibreIR, without an administrator)

bool MainWindow::signInOn() const { return m_wf->settings().signInEnabled(); }

void MainWindow::applySignInSetting() {
    const QString root = m_wf->store().root();
    if (signInOn()) {
        UserStore s(root);
        QString e;
        s.importOperators(m_wf->settings().operators(), &e);   // once: the old Who measures names become users
        if (!m_signedIn) {
            m_stack->setCurrentWidget(m_login);
            m_login->reload(root, instrumentModel(m_kind));
        }
    } else {
        if (m_signedIn) {
            m_recorder->signOut("signed out");
            m_signedIn = false;
        }
        m_warn->hide();
        m_stack->setCurrentWidget(m_main);
    }
    updateForUser();
    refresh();
}

void MainWindow::signIn(const User& user) {
    if (m_signedIn) signOut("signed out");
    if (m_signedIn) return;
    m_user = user;
    m_signedIn = true;
    m_wf->setUser(user.name, user.slug);
    bool resumed = false;
    if (!m_resumeSlug.isEmpty() && m_resumeSlug == user.slug) {   // back after an automatic sign-out
        QString e;
        resumed = m_wf->resume(m_resumeState, &e);
        if (resumed) {
            reloadModeWidgets();
            refresh();
            syncMethodBox();
        }
    }
    if (!resumed) m_loadedSeries = false;
    m_resumeSlug.clear();
    m_resumeState = {};
    if (!resumed) loadMethod({{"cmd", "method_defaults"}});   // every other session starts from the defaults
    refreshMethods();
    QString e;
    if (!m_recorder->signIn(user.name, user.slug, user.group, &e)) {   // not modal: remote control goes on
        auto* box = new QMessageBox(QMessageBox::Warning, "Usage log", e, QMessageBox::Ok, this);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setWindowModality(Qt::NonModal);
        box->show();
    }
    m_lastInput = QDateTime::currentDateTime();
    m_stack->setCurrentWidget(m_main);
    message(resumed ? QStringLiteral("Signed in again: the settings are as you left them.") : QString());
    updateForUser();
    refresh();
    refreshToday();
    if (!m_demoKind.isEmpty()) {
        const QString k = m_demoKind, m = m_demoMode;
        m_demoKind.clear();
        QTimer::singleShot(50, this, [this, k, m] { runDemo(k, m); });
    }
    if (!m_pendingOpen.isEmpty()) {   // a file named on the command line (or opened before signing in)
        const QString f = m_pendingOpen;
        m_pendingOpen.clear();
        auto* t = new QTimer(this);   // opened as soon as nothing is measured (the demo measures first), up to 2 min
        auto tries = std::make_shared<int>(0);
        connect(t, &QTimer::timeout, this, [this, t, f, tries] {
            const bool busy = m_session.isActive() || m_wf->hasPrompt() || m_wf->queueRunning() ||
                              m_wf->series().running || m_wf->series().waitingToStart;
            if (busy && ++*tries < 240) return;
            t->deleteLater();
            if (m_signedIn) openFiles({f});
        });
        t->start(500);
    }
}

bool MainWindow::signInBySlug(const QString& slug) {
    UserStore s(m_wf->store().root());
    s.load();
    const User* u = s.find(slug);
    if (!u) return false;
    signIn(*u);
    return true;
}

void MainWindow::signOut(const QString& how) {
    if (!m_signedIn) return;
    if (m_session.isActive() || m_wf->series().running || m_wf->queueRunning()) {   // never during a measurement
        if (how == "signed out") message("Wait until the measurement has finished, or press Stop.", true);
        return;
    }
    if (QApplication::activeModalWidget() && QApplication::activeModalWidget() != m_warn) {   // a dialog is closing
        QTimer::singleShot(200, this, [this, how] { signOut(how); });
        return;
    }
    m_warn->hide();
    if (how != "auto sign-out") m_loadedSeries = false;   // an opened series is the user's view, not the next user's
    if (how == "auto sign-out") {   // the same user signing in again takes up where they left (their blank too)
        m_resumeSlug = m_user.slug;
        m_resumeState = m_wf->resumeState();
    } else {
        m_resumeSlug.clear();
    }
    m_recorder->signOut(how);
    m_signedIn = false;
    loadMethod({{"cmd", "method_defaults"}});   // an automatic sign-out keeps a copy for the same user (m_resumeState)
    refreshMethods();
    message({});
    if (signInOn()) {
        m_stack->setCurrentWidget(m_login);
        m_login->reload(m_wf->store().root(), instrumentModel(m_kind));
    }
    updateForUser();
    refresh();
}

void MainWindow::updateForUser() {
    const bool on = signInOn();
    const bool page = on && !m_signedIn;   // the sign-in page is shown
    for (QMenu* m : m_userMenus) m->menuAction()->setVisible(!page);
    statusBar()->setVisible(!page);
    m_operator->setVisible(!on);
    m_userChip->setVisible(on);
    if (m_usageAction) m_usageAction->setVisible(on);
    m_userChip->setText("  " + (m_signedIn ? m_user.name : QStringLiteral("—")) + "  ▾");
    m_userChip->setIcon(personIcon(Theme::current().text));
    m_userMenu->clear();
    m_userMenu->addAction("My folder", this, [this] {
        const QString f = m_wf->store().userFolder(m_wf->settings().currentOperator());
        QDir().mkpath(f);
        QDesktopServices::openUrl(QUrl::fromLocalFile(f));
    });
    m_userMenu->addAction("Report a problem…", this, &MainWindow::reportProblem);
    m_userMenu->addSeparator();
    m_userMenu->addAction("Sign out", this, [this] { signOut("signed out"); });
}

void MainWindow::openUsageLog() {
    UsageWindow w(m_wf->store().root(), QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/logs",
                  m_recorder->active() ? m_recorder->row().log : QString(), this);
    w.exec();
}

bool MainWindow::eventFilter(QObject* o, QEvent* e) {
    switch (e->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::KeyPress:
    case QEvent::Wheel:
    case QEvent::MouseMove:
        if (m_commands && m_commands->isOwn(e)) break;   // nobody is there
        if (m_warn && m_recorder && !m_warn->isVisible()) {   // the warning is answered with its button
            const QDateTime now = QDateTime::currentDateTime();
            if (m_lastInput.msecsTo(now) > 1000) {
                m_lastInput = now;
                m_recorder->activity();
            }
        }
        break;
    default:
        break;
    }
    return QMainWindow::eventFilter(o, e);
}

void MainWindow::idleTick() {
    if (!m_signedIn) return;
    const QDateTime now = QDateTime::currentDateTime();
    int limit = m_wf->settings().autoSignOutMin() * 60;
    if (qEnvironmentVariableIsSet("LIBREUVVIS_AUTO_SIGNOUT_S")) limit = qEnvironmentVariableIntValue("LIBREUVVIS_AUTO_SIGNOUT_S");
    const bool measuring = m_session.isActive() || m_wf->series().running || m_wf->queueRunning();
    if (measuring) {   // a scan, a blank, a series or a queue: activity
        m_lastInput = now;
        m_recorder->activity();
    }
    if (limit <= 0 || measuring) {
        if (m_warn->isVisible()) m_warn->hide();
        return;
    }
    const qint64 idle = m_lastInput.secsTo(now);
    if (idle >= limit) {
        autoSignOut();
    } else if (idle >= limit - 60) {
        m_warnText->setText(QStringLiteral("Signing out in %1 s").arg(limit - idle));
        if (!m_warn->isVisible()) m_warn->show();
    } else if (m_warn->isVisible()) {
        m_warn->hide();
    }
}

void MainWindow::autoSignOut() {
    m_warn->hide();
    if (QWidget* p = QApplication::activePopupWidget()) p->close();
    for (int k = 0; k < 10; ++k) {   // dialogs left open are cancelled
        QWidget* w = QApplication::activeModalWidget();
        if (!w) break;
        if (auto* d = qobject_cast<QDialog*>(w)) d->reject();
        else w->close();
    }
    QTimer::singleShot(0, this, [this] { signOut("auto sign-out"); });
}

// ---------------------------------------------------------------- methods (as in LibreIR)

void MainWindow::refreshMethods() {
    if (!m_methodBox) return;
    const QJsonObject r = m_session.handle({{"cmd", "methods"}});
    const QSignalBlocker b(m_methodBox);
    m_methodBox->clear();
    m_methodBox->addItem("Default settings", QStringLiteral("defaults"));   // the state; Set to defaults is in …
    m_methodBox->setItemData(0, "The instrument's default settings", Qt::ToolTipRole);
    for (const QJsonValue& v : r["mine"].toArray()) {
        const QJsonObject m = v.toObject();
        m_methodBox->addItem(m["name"].toString(), m["path"].toString());
        m_methodBox->setItemData(m_methodBox->count() - 1, m["note"].toString().isEmpty() ? m["name"].toString() : m["note"].toString(), Qt::ToolTipRole);
    }
    const QJsonArray shared = r["shared"].toArray();
    if (!shared.isEmpty()) m_methodBox->insertSeparator(m_methodBox->count());
    for (const QJsonValue& v : shared) {
        const QJsonObject m = v.toObject();
        m_methodBox->addItem(m["name"].toString() + " · shared", m["path"].toString());
        m_methodBox->setItemData(m_methodBox->count() - 1, m["note"].toString().isEmpty() ? m["name"].toString() : m["note"].toString(), Qt::ToolTipRole);
    }
    syncMethodBox();
}

void MainWindow::syncMethodBox() {   // the method loaded (a file loaded from elsewhere is added)
    if (!m_methodBox || m_methodBox->view()->isVisible()) return;
    const QJsonObject m = m_session.handle({{"cmd", "methods"}})["loaded"].toObject();
    int i = -1;
    if (m["defaults"].toBool()) i = 0;
    else if (!m["path"].toString().isEmpty()) {
        i = m_methodBox->findData(m["path"].toString());
        if (i < 0) {
            m_methodBox->addItem(m["name"].toString(), m["path"].toString());
            i = m_methodBox->count() - 1;
        }
    }
    const QSignalBlocker b(m_methodBox);
    m_methodBox->setCurrentIndex(std::max(0, i));
}

void MainWindow::loadMethod(const QJsonObject& request) {
    const QJsonObject r = run(request);
    if (!r["ok"].toBool()) return;
    reloadModeWidgets();
    refresh();
    syncMethodBox();
    if (request["cmd"].toString() == "method_load") message("Method loaded: " + r["method"].toObject()["name"].toString());
}

void MainWindow::reloadModeWidgets() {
    WorkflowSettings& s = m_wf->settings();
    const bool t = s.value("gui/percent_t", false).toBool();
    m_unitA->setChecked(!t);
    m_unitT->setChecked(t);
    m_plot->setPercentT(t);
    m_ratioNm->setText(s.value("gui/ratio_nm", "").toString());
    m_readWl = s.value("gui/read_wl", false).toBool();   // a method (or the defaults) says Spectrum or Single wavelength
    QTimer::singleShot(0, this, [this] {
        if (m_mode == 0 || m_mode == kModeSingleWl) setMode(m_readWl ? kModeSingleWl : 0);
        else if (m_mode == 3) { applyReadWl(); refresh(); }   // an empty calibration takes the method's way
    });
    {
        const QSignalBlocker b(m_swNm);
        m_swNm->setValue(s.value("gui/single_nm", 520.0).toDouble());
    }
    restoreSeriesForm();
}

void MainWindow::saveMethodDialog() {
    QDialog d(this);
    d.setWindowTitle("Save the method");
    auto* v = new QVBoxLayout(&d);
    auto* f = new QFormLayout;
    const QJsonObject cur = m_session.handle({{"cmd", "methods"}})["loaded"].toObject();
    auto* name = new QLineEdit(cur["defaults"].toBool() ? QString() : cur["name"].toString());
    name->setMinimumWidth(320);
    auto* note = new QLineEdit;
    note->setPlaceholderText("What it is for (optional)");
    auto* where = new QComboBox;
    where->addItem("Your methods", m_wf->methodsDir());
    where->addItem("Shared methods", m_wf->sharedMethodsDir());
    if (cur["shared"].toBool()) where->setCurrentIndex(1);
    auto* other = ghost("Choose a file…");
    QString otherPath;
    auto* wr = new QHBoxLayout;
    wr->addWidget(where, 1);
    wr->addWidget(other);
    f->addRow("Name", name);
    f->addRow("Note", note);
    f->addRow("Save in", wr);
    v->addLayout(f);
    connect(other, &QPushButton::clicked, &d, [&] {
        QDir().mkpath(where->currentData().toString());
        const QString x = QFileDialog::getSaveFileName(&d, "Save the method", where->currentData().toString() + "/" +
                                                       methodFileName(name->text()), "Methods (*.json)");
        if (x.isEmpty()) return;
        otherPath = x.endsWith(".json") ? x : x + ".json";
        if (name->text().trimmed().isEmpty()) name->setText(QFileInfo(otherPath).completeBaseName());
        d.accept();
    });
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    v->addWidget(bb);
    if (d.exec() != QDialog::Accepted || name->text().trimmed().isEmpty()) return;
    const bool shared = otherPath.isEmpty() && where->currentIndex() == 1;
    const QString path = !otherPath.isEmpty() ? otherPath : where->currentData().toString() + "/" + methodFileName(name->text());
    if (QFile::exists(path) &&
        QMessageBox::question(this, "Save the method", (shared ? "Replace the shared method " : "Replace the method ") +
                                                           name->text().trimmed() + "? Its saved settings are overwritten.") != QMessageBox::Yes)
        return;
    if (run({{"cmd", "method_save"}, {"name", name->text()}, {"note", note->text()}, {"path", path}, {"shared", shared}, {"replace", true}})["ok"].toBool())
        message("Method saved: " + QDir::toNativeSeparators(path));
    refreshMethods();
}
