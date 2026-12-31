#include "gui/dialogs.h"

#include "core/driver.h"
#include "core/session.h"
#include "core/workflow.h"

#include <QCheckBox>
#include "core/vwr.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>
#include <algorithm>

using namespace uvvis;

static QLabel* muted(const QString& t) {
    auto* l = new QLabel(t);
    l->setProperty("role", "muted");
    l->setWordWrap(true);
    return l;
}

ConnectDialog::ConnectDialog(Session* session, Workflow* wf, const QString& kind, QWidget* parent)
    : QDialog(parent), m_session(session), m_wf(wf) {
    setWindowTitle("Connect");
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(24, 22, 24, 20);
    v->setSpacing(14);
    auto* f = new QFormLayout;
    f->setSpacing(12);
    m_instrument = new QComboBox;
    for (const QString& k : driverKinds()) {
        const QString nick = wf->settings().nickname(k), model = makeDriver(k)->displayName();
        m_instrument->addItem(nick == model || model.startsWith(nick) ? nick : nick + "  —  " + model, k);
    }
    m_instrument->setCurrentIndex(std::max(0, m_instrument->findData(kind)));
    m_instrument->setToolTip("The instrument on this port.");
    m_port = new QComboBox;
    m_port->setEditable(true);
    m_port->setMinimumWidth(320);
    auto* again = new QPushButton("Look again");
    connect(again, &QPushButton::clicked, this, &ConnectDialog::refresh);
    auto* prow = new QHBoxLayout;
    prow->addWidget(m_port, 1);
    prow->addWidget(again);
    f->addRow("Instrument", m_instrument);
    f->addRow("Port", prow);
    m_instrument->setEnabled(false);   // chosen in the window's connect bar
    QHBoxLayout* keyRow = nullptr;
    if (kind == "uv3100pc") {   // which instrument: by the number on its front (key file entries)
        m_number = new QComboBox;
        m_number->setToolTip("The number written on the front of the instrument. Not numbered yet: choose its serial "
                             "number (on the label at the back); the number is asked once after it links.");
        m_number->setProperty("command", "connect.number");
        f->addRow("Number", m_number);
        m_form = f;
        m_keyNote = muted(QString());
        m_keyNote->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_chooseKey = new QPushButton("Choose key file…");
        m_chooseKey->setToolTip("macroeasy.uva.key.uvs.ini, in the config folder of the vendor program (UV-Vis Analyst)");
        connect(m_chooseKey, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getOpenFileName(this, "UV-3100PC key file",
                                                           QFileInfo(uvvis::vwr::keyIni()).absolutePath(), "INI (*.ini)");
            if (!p.isEmpty()) useKeyFile(p);
        });
        keyRow = new QHBoxLayout;
        keyRow->addWidget(m_keyNote, 1);
        keyRow->addWidget(m_chooseKey, 0, Qt::AlignTop);
        fillNumbers();
    }
    v->addLayout(f);
    if (keyRow) v->addLayout(keyRow);
    v->addWidget(muted("Close any other program that uses the port."));
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setText("Connect");
    bb->button(QDialogButtonBox::Ok)->setProperty("primary", true);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    v->addWidget(bb);
    refresh();
    m_port->setProperty("command", "connect.port");
    m_instrument->setProperty("command", "connect.instrument");
    bb->button(QDialogButtonBox::Ok)->setProperty("command", "connect.connect");
    const QString last = wf->settings().value("gui/last_port").toString();
    const int i = m_port->findData(last);
    if (i >= 0) m_port->setCurrentIndex(i);
    else if (!last.isEmpty()) m_port->setEditText(last);
    if (m_number) {
        pickRemembered();
        connect(m_port, &QComboBox::currentTextChanged, this, &ConnectDialog::pickRemembered);
    }
}

// VWR: the instruments of the key file (set, else found in the vendor program's folder); the file used, muted; the
// button to choose one when there is none or it cannot be read.
void ConnectDialog::fillNumbers() {
    if (!m_number) return;
    const QString ini = uvvis::vwr::usableKeyIni();
    QVector<uvvis::vwr::KeyEntry> entries;
    int index = 0;
    QString e;
    m_number->clear();
    const bool ok = uvvis::vwr::keyEntries(ini, &entries, &index, &e) && !entries.isEmpty();
    if (ok) {
        for (const auto& c : uvvis::vwr::instrumentChoices(entries)) {
            m_number->addItem(c.label, c.entry);
            m_number->setItemData(m_number->count() - 1, c.serial, Qt::UserRole + 1);   // checked when linking
        }
        m_number->setCurrentIndex(0);   // the lowest number; the port's last instrument below (the file's Index is another PC's)
        m_keyNote->setText("Key file: " + QDir::toNativeSeparators(ini));
    } else if (ini.isEmpty()) {
        m_keyNote->setText("No key file found. Choose macroeasy.uva.key.uvs.ini of the vendor program.");
    } else {
        m_keyNote->setText(e.isEmpty() ? QStringLiteral("The key file %1 lists no instruments.").arg(QDir::toNativeSeparators(ini)) : e);
    }
    m_form->setRowVisible(m_number, ok);
    m_chooseKey->setVisible(!ok);
}

void ConnectDialog::useKeyFile(const QString& path) {
    m_wf->settings().setValue("vwr/key_ini", path);
    uvvis::vwr::setKeyFile(path);
    fillNumbers();
    pickRemembered();
    adjustSize();
}

QString ConnectDialog::keyNote() const { return m_keyNote ? m_keyNote->text() : QString(); }
bool ConnectDialog::chooseKeyShown() const { return m_chooseKey && !m_chooseKey->isHidden(); }

void ConnectDialog::pickRemembered() {
    if (!m_number) return;
    const int e = uvvis::vwr::rememberedEntry(port());
    const int i = e > 0 ? m_number->findData(e) : -1;
    if (m_number->count()) m_number->setCurrentIndex(i >= 0 ? i : 0);   // a port without one: the first, as at the start
}

// none for the simulator or a dry run: they never link with the key file
static bool simPort(const QString& port) { return port == "sim" || port.startsWith("sim:") || port == "dry-run"; }
int ConnectDialog::vwrEntry() const {
    return m_number && !dryRun() && !simPort(port()) ? m_number->currentData().toInt() : 0;
}
QString ConnectDialog::vwrSerial() const {
    return m_number && !dryRun() && !simPort(port()) ? m_number->currentData(Qt::UserRole + 1).toString() : QString();
}

void ConnectDialog::refresh() {
    const QString cur = m_port->currentData().toString();
    m_port->clear();
    for (const QJsonValue& v : m_session->handle({{"cmd", "ports"}})["ports"].toArray()) {
        const QJsonObject p = v.toObject();
        const QString name = p["name"].toString(), d = p["description"].toString();
        if (name.startsWith("sim:")) continue;   // the simulator is chosen in the connect bar
        m_port->addItem(d.isEmpty() ? name : name + "  —  " + d, name);
    }
    const int i = m_port->findData(cur);
    if (i >= 0) m_port->setCurrentIndex(i);
}

QString ConnectDialog::instrument() const { return m_instrument->currentData().toString(); }
bool ConnectDialog::dryRun() const { return false; }
QString ConnectDialog::port() const {
    const int i = m_port->currentIndex();
    if (i >= 0 && m_port->currentText() == m_port->itemText(i)) return m_port->itemData(i).toString();
    return m_port->currentText().trimmed();
}

// ---------------------------------------------------------------- settings

InstrumentSettingsDialog::InstrumentSettingsDialog(const QJsonArray& schema, const QJsonObject& sent, QWidget* parent)
    : QDialog(parent), m_schema(schema) {
    setWindowTitle("Advanced settings");
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(24, 22, 24, 20);   // as the other dialogs
    v->setSpacing(12);
    v->addWidget(muted(sent.isEmpty() ? "Default settings." : "As last set."));
    // two columns when there are many, so the dialog fits a small screen
    auto* cols = new QHBoxLayout;
    cols->setSpacing(28);
    QFormLayout* f = nullptr;
    const int perCol = schema.size() > 8 ? (schema.size() + 1) / 2 : int(schema.size());
    int row = 0;
    for (const QJsonValue& sv : schema) {
        if (row++ % std::max(1, perCol) == 0) {
            f = new QFormLayout;
            f->setSpacing(12);
            cols->addLayout(f, 1);
        }
        const QJsonObject d = sv.toObject();
        const QJsonValue cur = sent.contains(d["key"].toString()) ? sent[d["key"].toString()] : d["default"];
        QWidget* w;
        if (d["type"].toString() == "choice") {
            auto* c = new QComboBox;
            const QJsonArray chs = d["choices"].toArray(), labels = d["choice_labels"].toArray();
            for (int i = 0; i < chs.size(); ++i)
                c->addItem(i < labels.size() ? labels[i].toString() : chs[i].toString(), chs[i].toString());
            c->setCurrentIndex(std::max(0, c->findData(cur.toString())));
            w = c;
        } else {
            auto* s = new QDoubleSpinBox;
            s->setDecimals(d["decimals"].toInt(1));
            s->setRange(d["min"].toDouble(), d["max"].toDouble());
            s->setSingleStep(1.0);
            s->setValue(cur.toDouble());
            w = s;
        }
        w->setToolTip(d["note"].toString());
        m_start[d["key"].toString()] = cur;
        m_edits << w;
        f->addRow(d["label"].toString(), w);
    }
    v->addLayout(cols);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setProperty("primary", true);
    auto* defaults = bb->addButton("Default settings", QDialogButtonBox::ResetRole);
    defaults->setObjectName("defaultSettings");
    connect(defaults, &QPushButton::clicked, this, &InstrumentSettingsDialog::restoreDefaults);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    v->addWidget(bb);
}

void InstrumentSettingsDialog::restoreDefaults() {
    for (int i = 0; i < m_edits.size(); ++i) {
        const QJsonValue def = m_schema[i].toObject()["default"];
        if (auto* c = qobject_cast<QComboBox*>(m_edits[i])) c->setCurrentIndex(std::max(0, c->findData(def.toString())));
        else if (auto* s = qobject_cast<QDoubleSpinBox*>(m_edits[i])) s->setValue(def.toDouble());
    }
}

QJsonObject InstrumentSettingsDialog::values() const {
    QJsonObject o;
    for (int i = 0; i < m_edits.size(); ++i) {
        const QString key = m_schema[i].toObject()["key"].toString();
        if (auto* c = qobject_cast<QComboBox*>(m_edits[i])) o[key] = c->currentData().toString();
        else if (auto* s = qobject_cast<QDoubleSpinBox*>(m_edits[i])) o[key] = s->value();
    }
    return o;
}

SettingsDialog::SettingsDialog(Workflow* wf, QWidget* parent) : QDialog(parent), m_wf(wf) {
    setWindowTitle("Settings");
    WorkflowSettings& s = wf->settings();
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(24, 22, 24, 20);
    v->setSpacing(12);
    auto* f = new QFormLayout;
    f->setSpacing(12);
    m_ops = new QPlainTextEdit(s.value("operators/names").toStringList().join('\n'));
    m_ops->setMinimumHeight(120);
    const QString txt = QFileInfo(s.file()).absolutePath() + "/operators.txt";
    f->addRow("Who measures\n(one per line)", m_ops);
    m_nickLambda = new QLineEdit(s.nickname("lambda750"));
    m_nickShimadzu = new QLineEdit(s.nickname("uv2101pc"));
    f->addRow("Lambda 750 shown as", m_nickLambda);
    f->addRow("UV-2101PC shown as", m_nickShimadzu);
    m_nickGbc = new QLineEdit(s.nickname("gbc920"));
    f->addRow("UV/VIS 920 shown as", m_nickGbc);
    m_root = new QLineEdit(wf->store().root());
    auto* browse = new QPushButton("Choose…");
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, "Data folder", m_root->text());
        if (!d.isEmpty()) m_root->setText(d);
    });
    auto* rr = new QHBoxLayout;
    rr->addWidget(m_root, 1);
    rr->addWidget(browse);
    f->addRow("Data folder", rr);
    // VWR UV-3100PC: the key file of the vendor program's installation, read when connecting
    const auto fileRow = [this, f](const QString& label, const QString& now, const QString& filter, const QString& tip) {
        auto* e = new QLineEdit(now);
        e->setToolTip(tip);
        auto* b = new QPushButton("Choose…");
        connect(b, &QPushButton::clicked, this, [this, e, label, filter] {
            const QString p = QFileDialog::getOpenFileName(this, label, e->text(), filter);
            if (!p.isEmpty()) e->setText(p);
        });
        auto* row = new QHBoxLayout;
        row->addWidget(e, 1);
        row->addWidget(b);
        f->addRow(label, row);
        return e;
    };
    m_vwrKey = fileRow("UV-3100PC key file", s.value("vwr/key_ini").toString(), "INI (*.ini)",
                       "macroeasy.uva.key.uvs.ini of the vendor program");
    m_age = new QSpinBox;
    m_age->setRange(0, 24 * 60);
    m_age->setSuffix(" min");
    m_age->setSpecialValueText("no limit");
    m_age->setValue(s.blankMaxAgeMin());
    f->addRow("New blank after", m_age);
    m_signIn = new QCheckBox("Sign-in and usage log");
    m_signIn->setChecked(s.signInEnabled());
    f->addRow("Users", m_signIn);
    m_idle = new QSpinBox;
    m_idle->setRange(0, 240);
    m_idle->setSuffix(" min");
    m_idle->setSpecialValueText("off");
    m_idle->setValue(s.autoSignOutMin());
    m_idle->setToolTip("Idle time before an automatic sign-out; never during a measurement");
    f->addRow("Sign out after", m_idle);
    m_idle->setEnabled(m_signIn->isChecked());
    connect(m_signIn, &QCheckBox::toggled, m_idle, &QWidget::setEnabled);
    m_zero = new QCheckBox;   // not shown: zeroing is part of every blank (and every Lambda scan)
    m_zero->setChecked(true);
    v->addLayout(f);
    // below the form: as a form row under the list, this note was drawn over the list
    auto* opsNote = muted("Names in operators.txt, next to the settings file, are added to Who measures.");
    opsNote->setToolTip(txt);
    v->addWidget(opsNote);
    v->addWidget(muted("Settings file: " + s.file()));
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setProperty("primary", true);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    v->addWidget(bb);
    // tall enough for the wrapped notes at this width (resize(620, 0) left the rows squeezed over each other)
    resize(620, std::max(minimumSizeHint().height(), v->hasHeightForWidth() ? v->totalHeightForWidth(620) : 0));
}

void SettingsDialog::accept() {
    QJsonArray ops;
    for (const QString& l : m_ops->toPlainText().split('\n'))
        if (!l.trimmed().isEmpty()) ops.append(l.trimmed());
    QJsonObject out;
    m_wf->handle({{"cmd", "settings"}, {"operators", ops}, {"nickname_lambda750", m_nickLambda->text().trimmed()},
                  {"nickname_uv2101pc", m_nickShimadzu->text().trimmed()},
                  {"nickname_gbc920", m_nickGbc->text().trimmed()},
                  {"vwr_key_ini", m_vwrKey->text().trimmed()}, {"data_root", m_root->text().trimmed()},
                  {"blank_max_age_min", m_age->value()}, {"autozero_each", m_zero->isChecked()},
                  {"sign_in", m_signIn->isChecked()}, {"auto_signout_min", m_idle->value()}},
                 &out);
    QDialog::accept();
}
