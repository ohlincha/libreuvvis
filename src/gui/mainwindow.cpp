#include "gui/mainwindow.h"

#include "gui/plotwidget.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <cmath>

using namespace uvvis;

MainWindow::MainWindow(const QString& serverName, QWidget* parent) : QMainWindow(parent), m_api(&m_session) {
    setWindowTitle("LibreUVVis " LIBREUVVIS_VERSION);
    setWindowIcon(QIcon(":/icon.png"));
    m_session.setLogDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/logs");
    m_session.setConfirm([this](const QString& title, const QString& text) {
        QMessageBox box(QMessageBox::Warning, title, text, QMessageBox::Yes | QMessageBox::No, this);
        box.setDefaultButton(QMessageBox::No);
        box.button(QMessageBox::Yes)->setText("Send");
        box.button(QMessageBox::No)->setText("Don't send");
        return box.exec() == QMessageBox::Yes;
    });
    QString e;
    m_serverInfo = m_api.listen(serverName, &e) ? "Agent API: " + serverName : "Agent API off: " + e;
    buildUi();
    connect(&m_session, &Session::stateChanged, this, &MainWindow::onState);
    connect(&m_session, &Session::spectrumChanged, this, &MainWindow::onSpectrum);
    connect(&m_session, &Session::jobFinished, this, [this](const QString& job, bool ok, const QString& err) {
        statusBar()->showMessage(ok ? job + ": done" : job + " failed: " + err, 15000);
        if (!ok && job == "connect")
            QMessageBox::warning(this, "Connection failed", err + "\n\nThe traffic log (View → Traffic log) shows every byte.");
    });
    auto* t = new QTimer(this);
    connect(t, &QTimer::timeout, this, &MainWindow::onLog);
    t->start(300);
    refreshPorts();
    onState();
}

void MainWindow::buildUi() {
    auto* central = new QWidget;
    auto* top = new QVBoxLayout(central);

    auto* banner = new QLabel("<b>Untested on real hardware.</b> LibreUVVis sends only command forms the vendor software "
                              "was seen to send, never a lamp command, and asks before the first byte goes to an instrument.");
    banner->setWordWrap(true);
    banner->setStyleSheet("QLabel { background: #fff4d6; color: #5a4300; padding: 6px; border-radius: 4px; }");
    top->addWidget(banner);

    // connection row
    auto* conn = new QHBoxLayout;
    m_instrument = new QComboBox;
    m_instrument->addItem("PerkinElmer Lambda 750/900", "lambda750");
    m_instrument->addItem("Shimadzu UV-2101PC", "uv2101pc");
    m_instrument->setToolTip("No automatic detection: each instrument's identify command was never seen sent to the "
                             "other, so trying one on the wrong instrument would send something unseen.");
    m_port = new QComboBox;
    m_port->setEditable(true);
    m_port->setMinimumWidth(220);
    auto* refresh = new QToolButton;
    refresh->setText("⟳");
    refresh->setToolTip("Look for serial ports again");
    connect(refresh, &QToolButton::clicked, this, &MainWindow::refreshPorts);
    m_dryRun = new QCheckBox("Dry run");
    m_dryRun->setToolTip("Send nothing: the simulator answers, and the traffic log shows what would have been sent");
    m_connect = new QPushButton("Connect");
    connect(m_connect, &QPushButton::clicked, this, &MainWindow::onConnect);
    conn->addWidget(new QLabel("Instrument"));
    conn->addWidget(m_instrument);
    conn->addWidget(new QLabel("Port"));
    conn->addWidget(m_port, 1);
    conn->addWidget(refresh);
    conn->addWidget(m_dryRun);
    conn->addWidget(m_connect);
    top->addLayout(conn);

    auto* body = new QHBoxLayout;
    auto* side = new QVBoxLayout;

    auto* stBox = new QGroupBox("Instrument");
    auto* stl = new QVBoxLayout(stBox);
    m_statusLabel = new QLabel("Not connected");
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_identity = new QLabel;
    m_identity->setWordWrap(true);
    m_identity->setStyleSheet("color: gray");
    stBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    stl->addWidget(m_statusLabel);
    stl->addWidget(m_identity);
    side->addWidget(stBox);

    auto* pBox = new QGroupBox("Scan parameters");
    auto* form = new QFormLayout(pBox);
    auto spin = [](double lo, double hi, double v, int dec, const QString& suffix) {
        auto* s = new QDoubleSpinBox;
        s->setRange(lo, hi);
        s->setDecimals(dec);
        s->setValue(v);
        s->setSuffix(suffix);
        s->setKeyboardTracking(false);
        return s;
    };
    m_start = spin(175, 3300, 800, 1, " nm");
    m_end = spin(175, 3300, 400, 1, " nm");
    m_step = spin(0.01, 5, 1, 2, " nm");
    m_slit = spin(0, 5, 0, 2, " nm");
    m_slit->setSpecialValueText("keep");
    m_integration = spin(0, 5, 0, 2, " s");
    m_integration->setSpecialValueText("keep");
    form->addRow("Start", m_start);
    form->addRow("End", m_end);
    form->addRow("Data interval", m_step);
    form->addRow("Slit (UV/Vis)", m_slit);
    form->addRow("Response time", m_integration);
    for (auto* s : {m_start, m_end, m_step, m_slit, m_integration})
        connect(s, &QDoubleSpinBox::editingFinished, this, &MainWindow::applyParams);
    side->addWidget(pBox);

    auto* aBox = new QGroupBox("Measure");
    auto* al = new QVBoxLayout(aBox);
    m_autozero = new QPushButton("Auto zero");
    m_baseline = new QPushButton("Baseline");
    m_scan = new QPushButton("Scan");
    m_scan->setDefault(true);
    m_stop = new QPushButton("Stop");
    connect(m_autozero, &QPushButton::clicked, this, [this] { job("autozero"); });
    connect(m_baseline, &QPushButton::clicked, this, [this] { job("baseline", paramsJson()); });
    connect(m_scan, &QPushButton::clicked, this, [this] { job("scan", paramsJson()); });
    connect(m_stop, &QPushButton::clicked, this, [this] { showResult(m_session.handle({{"cmd", "stop"}})); });
    auto* row = new QHBoxLayout;
    row->addWidget(m_autozero);
    row->addWidget(m_baseline);
    al->addLayout(row);
    row = new QHBoxLayout;
    row->addWidget(m_scan);
    row->addWidget(m_stop);
    al->addLayout(row);
    row = new QHBoxLayout;
    m_goto = spin(175, 3300, 500, 1, " nm");
    m_gotoBtn = new QPushButton("Go to");
    connect(m_gotoBtn, &QPushButton::clicked, this, [this] { job("goto", {{"nm", m_goto->value()}}); });
    row->addWidget(m_goto);
    row->addWidget(m_gotoBtn);
    al->addLayout(row);
    m_sample = new QCheckBox("Simulator: sample in the beam");
    m_sample->setVisible(false);
    connect(m_sample, &QCheckBox::toggled, this,
            [this](bool on) { showResult(m_session.handle({{"cmd", "sim"}, {"key", "sample"}, {"value", on}})); });
    al->addWidget(m_sample);
    m_progress = new QProgressBar;
    m_progress->setTextVisible(true);
    m_jobLabel = new QLabel;
    al->addWidget(m_jobLabel);
    al->addWidget(m_progress);
    side->addWidget(aBox);

    auto* oBox = new QGroupBox("Show");
    auto* ol = new QHBoxLayout(oBox);
    m_ordA = new QRadioButton("A");
    m_ordT = new QRadioButton("%T");
    m_ordRaw = new QRadioButton("as measured");
    m_ordA->setChecked(true);
    for (auto* b : {m_ordA, m_ordT, m_ordRaw}) {
        ol->addWidget(b);
        connect(b, &QRadioButton::toggled, this, &MainWindow::onSpectrum);
    }
    side->addWidget(oBox);

    m_notes = new QLabel;
    m_notes->setWordWrap(true);
    m_notes->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_notes->setStyleSheet("color: gray");
    auto* notesArea = new QScrollArea;
    notesArea->setWidget(m_notes);
    notesArea->setWidgetResizable(true);
    notesArea->setFrameShape(QFrame::NoFrame);
    notesArea->setMinimumHeight(60);
    side->addWidget(notesArea, 1);

    auto* sideW = new QWidget;
    sideW->setLayout(side);
    sideW->setMaximumWidth(330);
    body->addWidget(sideW);
    m_plot = new PlotWidget;
    body->addWidget(m_plot, 1);
    top->addLayout(body, 1);
    setCentralWidget(central);

    // traffic log
    auto* dock = new QDockWidget("Traffic log (every byte both ways; also readable with LibreUVVisCLI --remote log)", this);
    dock->setObjectName("log");
    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(5000);
    m_log->setFont(QFont("monospace", 9));
    m_log->setMinimumHeight(140);
    dock->setWidget(m_log);
    addDockWidget(Qt::BottomDockWidgetArea, dock);

    // menus
    auto* file = menuBar()->addMenu("&File");
    file->addAction("&Open… (.SPC, .csv)", QKeySequence::Open, this, &MainWindow::openFile);
    file->addAction("Save as &CSV…", QKeySequence::Save, this, [this] { saveFile("csv"); });
    file->addAction("Save as &JCAMP-DX…", this, [this] { saveFile("jdx"); });
    file->addSeparator();
    file->addAction("&Quit", QKeySequence::Quit, qApp, &QApplication::quit);
    auto* view = menuBar()->addMenu("&View");
    view->addAction(dock->toggleViewAction());
    auto* hide = view->addAction("Hide idle polling in the log");
    hide->setCheckable(true);
    connect(hide, &QAction::toggled, this, [this](bool on) { m_logHideIdle = on; });
    auto* help = menuBar()->addMenu("&Help");
    help->addAction("About LibreUVVis", this, [this] {
        QMessageBox::about(this, "About LibreUVVis",
                           "<b>LibreUVVis " LIBREUVVIS_VERSION "</b><br>Open software for the PerkinElmer Lambda 750/900 "
                           "and the Shimadzu UV-2101PC. MIT licence.<br><br><b>Untested on real hardware.</b><br><br>"
                           "AI agents can drive this window's session: <tt>LibreUVVisCLI --remote state</tt> "
                           "(see AGENTS.md).<br><br>" + m_serverInfo +
                           "<br><br>Not affiliated with PerkinElmer or Shimadzu.");
    });
    statusBar()->addPermanentWidget(new QLabel(m_serverInfo));
    resize(1200, 800);
}

void MainWindow::refreshPorts() {
    const QString cur = m_port->currentText();
    m_port->clear();
    const QJsonObject r = m_session.handle({{"cmd", "ports"}});
    for (const QJsonValue& v : r["ports"].toArray()) {
        const QJsonObject p = v.toObject();
        const QString name = p["name"].toString();
        const QString label = p["description"].toString().isEmpty() ? name : name + " — " + p["description"].toString();
        m_port->addItem(label, name);
    }
    if (!cur.isEmpty()) {
        const int i = m_port->findText(cur);
        if (i >= 0) m_port->setCurrentIndex(i);
    }
}

QJsonObject MainWindow::paramsJson() const {
    QJsonObject o{{"start", m_start->value()}, {"end", m_end->value()}, {"step", m_step->value()}};
    o["slit"] = m_slit->value() > 0 ? QJsonValue(m_slit->value()) : QJsonValue();
    o["integration"] = m_integration->value() > 0 ? QJsonValue(m_integration->value()) : QJsonValue();
    return o;
}

void MainWindow::applyParams() {
    QJsonObject r = paramsJson();
    r["cmd"] = "set";
    const QJsonObject resp = m_session.handle(r);
    if (!resp["ok"].toBool()) statusBar()->showMessage(resp["error"].toString(), 10000);
}

void MainWindow::showResult(const QJsonObject& r) {
    if (!r["ok"].toBool()) {
        statusBar()->showMessage(r["error"].toString(), 15000);
        QMessageBox::information(this, "LibreUVVis", r["error"].toString());
    }
}

void MainWindow::job(const QString& cmd, QJsonObject extra) {
    extra["cmd"] = cmd;
    showResult(m_session.handle(extra));
}

void MainWindow::onConnect() {
    if (m_session.isConnected()) {
        showResult(m_session.handle({{"cmd", "disconnect"}}));
        return;
    }
    QString port = m_port->currentData().toString();
    if (port.isEmpty() || m_port->currentText() != m_port->itemText(m_port->currentIndex())) port = m_port->currentText();
    if (port.startsWith("sim:")) {
        const int i = m_instrument->findData(port.mid(4));
        if (i >= 0) m_instrument->setCurrentIndex(i);
    }
    QJsonObject r{{"cmd", "connect"}, {"instrument", m_instrument->currentData().toString()}, {"port", port},
                  {"dry_run", m_dryRun->isChecked()}};
    showResult(m_session.handle(r));
}

void MainWindow::runDemo(const QString& kind) {
    m_session.setSimTimeScale(0.02);
    const int i = m_instrument->findData(normalizeKind(kind));
    if (i >= 0) m_instrument->setCurrentIndex(i);
    m_session.handle({{"cmd", "connect"}, {"instrument", normalizeKind(kind)}, {"port", "sim"}});
    m_session.waitIdle(30000);
    QJsonObject p = paramsJson();
    p["cmd"] = "baseline";
    if (normalizeKind(kind) == "lambda750") {
        p["start"] = 1000;
        p["end"] = 400;
    }
    m_session.handle(p);
    m_session.waitIdle(60000);
    m_session.handle({{"cmd", "sim"}, {"key", "sample"}, {"value", true}});
    p["cmd"] = "scan";
    m_session.handle(p);
}

static QString fmt(const QJsonValue& v, int dec, const QString& unit) {
    return v.isDouble() ? QString::number(v.toDouble(), 'f', dec) + unit : QStringLiteral("–");
}

void MainWindow::onState() {
    const QJsonObject st = m_session.state();
    const bool connected = st["connected"].toBool(), busy = st["busy"].toBool();
    const QString job = st["job"].toString();
    m_connect->setText(connected ? "Disconnect" : busy && job == "connect" ? "Connecting…" : "Connect");
    m_connect->setEnabled(!busy);
    m_instrument->setEnabled(!connected && !busy);
    m_port->setEnabled(!connected && !busy);
    m_dryRun->setEnabled(!connected && !busy);
    const QJsonObject caps = st["capabilities"].toObject();
    const bool ready = connected && !busy;
    m_scan->setEnabled(ready);
    m_baseline->setEnabled(ready && caps["baseline"].toBool());
    m_autozero->setEnabled(ready && caps["auto_zero"].toBool());
    m_gotoBtn->setEnabled(ready && caps["goto"].toBool());
    m_stop->setEnabled(busy && job != "connect");
    m_stop->setToolTip(caps["stop_scan"].toBool() || caps.isEmpty() ? "" : "No known stop command: a scan runs to its end");
    m_sample->setVisible(connected && st["simulated"].toBool());
    if (!caps.isEmpty()) {
        m_step->setEnabled(caps["step"].toBool());
        m_slit->setEnabled(caps["slit"].toBool());
        m_integration->setEnabled(caps["integration"].toBool());
        for (auto* w : {m_step, m_slit, m_integration})
            w->setToolTip(w->isEnabled() ? "" : "Not settable on this instrument (no known command)");
        m_baseline->setToolTip(caps["baseline_kind"].toString() == "pc"
                                   ? "Scan the blank: kept here as the background; sample scans are then shown as A"
                                   : "The instrument's own baseline correction (stored in the instrument)");
        QStringList notes;
        for (const QJsonValue& n : caps["notes"].toArray()) notes << "• " + n.toString();
        m_notes->setText(notes.join("\n"));
    }
    if (!connected) {
        m_statusLabel->setText(busy ? "Connecting…" : "Not connected");
        m_identity->clear();
    } else {
        const QJsonObject s = st["status"].toObject();
        QString t = QStringLiteral("<b>%1</b> on %2<br>").arg(st["instrument_name"].toString(), st["transport"].toString());
        if (st["dry_run"].toBool()) t += "<b>DRY RUN</b>: nothing is sent<br>";
        t += QStringLiteral("Status: %1 %2<br>Wavelength: %3<br>Reading: %4 %5")
                 .arg(s["phase"].toString(), s["activity"].toString(), fmt(s["wavelength_nm"], 2, " nm"),
                      fmt(s["reading"], 5, ""), s["reading_ordinate"].toString());
        if (s["slit_nm"].isDouble()) t += "<br>Slit: " + fmt(s["slit_nm"], 2, " nm");
        if (st.contains("status_error")) t += "<br><span style='color:#b00'>" + st["status_error"].toString() + "</span>";
        m_statusLabel->setText(t);
        QStringList id, full;
        const QJsonObject ido = st["identity"].toObject();
        for (auto it = ido.begin(); it != ido.end(); ++it) full << it.key() + ": " + it.value().toVariant().toString();
        for (const char* k : {"model", "version"})
            if (ido.contains(k)) id << ido[k].toString();
        m_identity->setText(id.join(", "));
        m_identity->setToolTip(full.join("\n"));
    }
    // parameters an agent set show up here too (unless the operator is editing them)
    const QJsonObject par = st["params"].toObject();
    auto sync = [](QDoubleSpinBox* w, const QJsonValue& v) {
        if (w->hasFocus()) return;
        const QSignalBlocker b(w);
        w->setValue(v.isDouble() ? v.toDouble() : w->minimum());
    };
    sync(m_start, par["start"]);
    sync(m_end, par["end"]);
    if (par["step"].isDouble()) sync(m_step, par["step"]);
    sync(m_slit, par["slit"]);
    sync(m_integration, par["integration"]);
    const QJsonObject pr = st["progress"].toObject();
    m_jobLabel->setText(busy ? "Running: " + job : st["last_job"].toString().isEmpty() ? "" :
                        "Last: " + st["last_job"].toString() + (st["last_ok"].toBool() ? " — done" : " — " + st["last_error"].toString()));
    m_progress->setRange(0, std::max(1, pr["total"].toInt()));
    m_progress->setValue(busy ? pr["done"].toInt() : 0);
    m_progress->setVisible(busy && pr["total"].toInt() > 0);
}

void MainWindow::onSpectrum() {
    Spectrum s = m_session.spectrum();
    Spectrum bg = m_session.background();
    QString ord = m_ordA->isChecked() ? kAbs : m_ordT->isChecked() ? kPercentT : QString();
    Spectrum shown = s;
    if (!ord.isEmpty() && !s.isEmpty() && !s.convertedTo(ord, &shown)) shown = s;   // raw: stays raw
    // the background only makes sense next to a raw spectrum
    m_plot->setSpectra(shown, shown.ordinate == kRaw && s.title != "background" ? bg : Spectrum());
    if (!s.isEmpty()) setWindowTitle("LibreUVVis " LIBREUVVIS_VERSION " — " + s.title);
}

void MainWindow::onLog() {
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

void MainWindow::openFile() {
    const QString f = QFileDialog::getOpenFileName(this, "Open a spectrum", {}, "Spectra (*.spc *.SPC *.csv *.txt);;All files (*)");
    if (f.isEmpty()) return;
    showResult(m_session.handle({{"cmd", "open"}, {"path", f}}));
}

void MainWindow::saveFile(const QString& format) {
    if (m_session.spectrum().isEmpty()) {
        QMessageBox::information(this, "Save", "No spectrum to save yet.");
        return;
    }
    const QString filter = format == "csv" ? "CSV (*.csv)" : "JCAMP-DX (*.jdx *.dx)";
    QString f = QFileDialog::getSaveFileName(this, "Save the spectrum", {}, filter);
    if (f.isEmpty()) return;
    if (QFileInfo(f).suffix().isEmpty()) f += format == "csv" ? ".csv" : ".jdx";
    QJsonObject r{{"cmd", "save"}, {"path", f}};
    if (m_ordT->isChecked() && m_session.spectrum().ordinate != kRaw) r["ordinate"] = kPercentT;
    if (m_ordA->isChecked() && m_session.spectrum().ordinate != kRaw) r["ordinate"] = kAbs;
    const QJsonObject resp = m_session.handle(r);
    showResult(resp);
    if (resp["ok"].toBool()) statusBar()->showMessage("Saved " + f, 8000);
}
