#include "gui/dialogs.h"

#include "core/driver.h"
#include "core/session.h"
#include "core/workflow.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDialogButtonBox>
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
    : QDialog(parent), m_session(session) {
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
    m_dry = new QCheckBox("Dry run: send nothing, a simulator answers");
    f->addRow("Instrument", m_instrument);
    f->addRow("Port", prow);
    f->addRow("", m_dry);
    v->addLayout(f);
    v->addWidget(muted("Close any other program that uses the port."));
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setText("Connect");
    bb->button(QDialogButtonBox::Ok)->setProperty("primary", true);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    v->addWidget(bb);
    refresh();
    const QString last = wf->settings().value("gui/last_port").toString();
    const int i = m_port->findData(last);
    if (i >= 0) m_port->setCurrentIndex(i);
    else if (!last.isEmpty()) m_port->setEditText(last);
    m_dry->setChecked(false);   // never remembered: a dry run left on looked like the real instrument (Frankie, 2026-12-02)
    connect(m_port, &QComboBox::currentIndexChanged, this, [this] {
        const QString p = m_port->currentData().toString();
        if (p.startsWith("sim:")) {
            const int k = m_instrument->findData(p.mid(4));
            if (k >= 0) m_instrument->setCurrentIndex(k);
        }
    });
}

void ConnectDialog::refresh() {
    const QString cur = m_port->currentData().toString();
    m_port->clear();
    for (const QJsonValue& v : m_session->handle({{"cmd", "ports"}})["ports"].toArray()) {
        const QJsonObject p = v.toObject();
        const QString name = p["name"].toString(), d = p["description"].toString();
        if (name.startsWith("sim:")) {   // "Simulator: Lambda 750", not the internal port name
            auto drv = makeDriver(name.mid(4));
            m_port->addItem(QStringLiteral("Simulator: %1 (no instrument)").arg(drv ? drv->displayName() : name.mid(4)), name);
            continue;
        }
        m_port->addItem(d.isEmpty() ? name : name + "  —  " + d, name);
    }
    const int i = m_port->findData(cur);
    if (i >= 0) m_port->setCurrentIndex(i);
}

QString ConnectDialog::instrument() const { return m_instrument->currentData().toString(); }
bool ConnectDialog::dryRun() const { return m_dry->isChecked(); }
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
    v->addWidget(muted(sent.isEmpty()
                           ? "The values shown are the usual ones. OK sets all four on the instrument."
                           : "As last set. OK sets all four on the instrument."));
    auto* f = new QFormLayout;
    f->setSpacing(12);
    for (const QJsonValue& sv : schema) {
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
    v->addLayout(f);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setProperty("primary", true);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    v->addWidget(bb);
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
    m_age = new QSpinBox;
    m_age->setRange(0, 24 * 60);
    m_age->setSuffix(" min");
    m_age->setSpecialValueText("no limit");
    m_age->setValue(s.blankMaxAgeMin());
    f->addRow("New blank after", m_age);
    m_zero = new QCheckBox("Auto zero for each measurement where it is safe");
    m_zero->setChecked(s.autoZeroEach());
    m_zero->setToolTip("Lambda 750: before each scan. UV-2101PC: after each blank.");
    f->addRow("", m_zero);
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
                  {"nickname_uv2101pc", m_nickShimadzu->text().trimmed()}, {"data_root", m_root->text().trimmed()},
                  {"blank_max_age_min", m_age->value()}, {"autozero_each", m_zero->isChecked()}},
                 &out);
    QDialog::accept();
}
