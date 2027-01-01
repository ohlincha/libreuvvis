#include "gui/checkdialog.h"

#include "core/instrumentcheck.h"
#include "core/session.h"
#include "core/workflow.h"

#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

using namespace uvvis;

namespace {
QString when(const QString& iso) {
    return QDateTime::fromString(iso, Qt::ISODate).toString("yyyy-MM-dd HH:mm");
}
QString verdictText(const QString& v) {
    return v == "pass" ? QStringLiteral("Pass") : v == "borderline" ? QStringLiteral("Borderline")
                                                : v == "fail" ? QStringLiteral("Fail") : QString();
}
QString signedNm(double v) { return (v >= 0 ? "+" : "−") + QString::number(std::abs(v), 'f', 2); }
}  // namespace

CheckDialog::CheckDialog(Session* session, Workflow* wf, Run run, QWidget* parent)
    : QDialog(parent), m_session(session), m_wf(wf), m_run(std::move(run)) {
    setWindowTitle("Instrument check");
    setMinimumWidth(1100);
    auto* v = new QVBoxLayout(this);
    auto* top = new QHBoxLayout;
    m_title = new QLabel;
    m_title->setObjectName("checkTitle");
    QFont f = m_title->font();
    f.setBold(true);
    m_title->setFont(f);
    top->addWidget(m_title, 1);
    m_stop = new QPushButton("Stop");
    m_stop->setProperty("command", "check.stop");
    top->addWidget(m_stop);   // the run control at the top right, as in the window
    v->addLayout(top);
    m_status = new QLabel;
    m_status->setObjectName("checkStatus");
    m_status->setWordWrap(true);
    v->addWidget(m_status);

    auto* checks = new QHBoxLayout;   // the three side by side: the dialog fits a 1536 x 864 screen with all results
    v->addLayout(checks);
    // 1. noise and drift
    auto* nf = new QWidget;
    auto* nl = new QFormLayout(nf);
    nl->setContentsMargins(0, 0, 0, 0);
    m_nm = new QSpinBox;
    m_nm->setRange(190, 900);
    m_nm->setValue(500);
    m_nm->setSuffix(" nm");
    m_nm->setProperty("command", "check.noise-nm");
    m_minutes = new QSpinBox;
    m_minutes->setRange(1, 60);
    m_minutes->setValue(10);
    m_minutes->setSuffix(" min");
    m_minutes->setProperty("command", "check.noise-minutes");
    nl->addRow("Wavelength", m_nm);
    nl->addRow("Time (noise: first minute)", m_minutes);
    m_noise = part("noise", "Noise and drift", "Blank in the beam.", nf, checks);

    // 2. wavelength
    m_lines = part("wavelength", "Wavelength: deuterium lines 486.00 and 656.10 nm", "Both beams empty.", nullptr, checks);

    // 3. absorbance
    auto* df = new QWidget;
    auto* dl = new QFormLayout(df);
    dl->setContentsMargins(0, 0, 0, 0);
    m_mass = new QDoubleSpinBox;
    m_mass->setDecimals(1);
    m_mass->setRange(57.0, 63.0);
    m_mass->setValue(60.0);
    m_mass->setSuffix(" mg");
    m_mass->setProperty("command", "check.dichromate-mass");
    m_volume = new QDoubleSpinBox;
    m_volume->setDecimals(0);
    m_volume->setRange(100, 1000);
    m_volume->setSingleStep(100);
    m_volume->setValue(1000);
    m_volume->setSuffix(" mL");
    m_volume->setProperty("command", "check.dichromate-volume");
    m_path = new QDoubleSpinBox;
    m_path->setDecimals(2);
    m_path->setRange(0.1, 10);
    m_path->setValue(1.0);
    m_path->setSuffix(" cm");
    m_path->setProperty("command", "check.dichromate-path");
    dl->addRow("K₂Cr₂O₇, dried", m_mass);
    dl->addRow("Made up to", m_volume);
    dl->addRow("Path length", m_path);
    // the mass is limited to what Ph. Eur. allows for the volume (57.0 to 63.0 mg per 1000 mL)
    connect(m_volume, &QDoubleSpinBox::valueChanged, this, [this](double ml) {
        m_mass->setRange(std::ceil(0.057 * ml * 10) / 10, std::floor(0.063 * ml * 10) / 10);
    });
    m_dichromate = part("dichromate", "Absorbance: potassium dichromate",
                        "Blank: 0.005 M sulfuric acid. Then the dichromate solution.", df, checks);
    m_continue = new QPushButton("Solution in the beam: continue");
    m_continue->setProperty("command", "check.dichromate-continue");
    checks->itemAt(checks->count() - 1)->widget()->layout()->addWidget(m_continue);

    auto* hb = new QGroupBox("Last checks");
    auto* hl = new QVBoxLayout(hb);
    m_history = new QListWidget;
    m_history->setObjectName("checkHistory");
    m_history->setProperty("command", "check.history");
    m_history->setMaximumHeight(110);
    m_history->setWordWrap(true);
    m_history->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    hl->addWidget(m_history);
    v->addWidget(hb);

    connect(m_noise.start, &QPushButton::clicked, this, [this] {
        m_run({{"cmd", "check_noise"}, {"nm", m_nm->value()}, {"minutes", m_minutes->value()}});
    });
    connect(m_lines.start, &QPushButton::clicked, this, [this] { m_run({{"cmd", "check_wavelength"}}); });
    connect(m_dichromate.start, &QPushButton::clicked, this, [this] {
        m_run({{"cmd", "check_dichromate"}, {"mass_mg", m_mass->value()}, {"volume_ml", m_volume->value()},
               {"path_cm", m_path->value()}});
    });
    connect(m_continue, &QPushButton::clicked, this, [this] { m_run({{"cmd", "continue"}}); });
    connect(m_stop, &QPushButton::clicked, this, [this] {
        if (m_wf->check().phase == "waiting") m_run({{"cmd", "cancel"}});
        else m_run({{"cmd", "stop"}});
    });
    connect(m_wf, &Workflow::changed, this, &CheckDialog::refresh);
    connect(m_session, &Session::stateChanged, this, &CheckDialog::refresh);
    refresh();
}

CheckDialog::Part CheckDialog::part(const QString& name, const QString& title, const QString& beam, QWidget* fields,
                                    QBoxLayout* into) {
    Part p;
    auto* box = new QGroupBox(title);
    auto* bl = new QVBoxLayout(box);
    auto* row = new QHBoxLayout;
    auto* left = new QVBoxLayout;
    auto* b = new QLabel(beam);
    b->setWordWrap(true);
    left->addWidget(b);
    p.beam = b;
    if (fields) left->addWidget(fields);
    p.note = new QLabel;
    p.note->setWordWrap(true);
    p.note->setObjectName("muted");
    left->addWidget(p.note);
    row->addLayout(left, 1);
    p.start = new QPushButton("Start");
    p.start->setProperty("command", "check." + name + "-start");
    row->addWidget(p.start, 0, Qt::AlignTop);
    bl->addLayout(row);
    p.verdict = new QLabel;
    QFont f = p.verdict->font();
    f.setBold(true);
    p.verdict->setFont(f);
    p.values = new QLabel;
    p.meaning = new QLabel;
    p.last = new QLabel;
    p.last->setObjectName("muted");
    for (QLabel* l : {p.values, p.meaning, p.last}) l->setWordWrap(true);
    for (QLabel* l : {p.verdict, p.values, p.meaning, p.last}) {
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        bl->addWidget(l);
    }
    bl->addStretch(1);
    into->addWidget(box, 1);
    return p;
}

// a number, or what stands in for a missing one (null in the result: never shown as 0)
static QString numOr(const QJsonValue& v, int decimals, const QString& missing) {
    return v.isDouble() ? QString::number(v.toDouble(), 'f', decimals) : missing;
}

QString CheckDialog::values(const QJsonObject& entry) {
    const QJsonObject r = entry["result"].toObject();
    const QString c = entry["check"].toString();
    if (c == "noise") {
        const QJsonObject lim = r["limits"].toObject();
        const QString rms = r["noise_rms_A"].isDouble() ? numOr(r["noise_rms_A"], 5, {}) + " A RMS" : QStringLiteral("RMS not measured");
        const QString pp = r["noise_pp_A"].isDouble() ? numOr(r["noise_pp_A"], 5, {}) + " A peak-to-peak"
                                                      : QStringLiteral("peak-to-peak not measured");
        QString s = QStringLiteral("Noise %1 (limit %2), %3 (limit %4) at %5 nm")
                        .arg(rms).arg(lim["rms_fail"].toDouble()).arg(pp).arg(lim["pp_fail"].toDouble()).arg(r["nm"].toDouble());
        if (r["drift_A_per_h"].isDouble())
            s += QStringLiteral(" · Drift %1 A/h (limit %2)").arg(r["drift_A_per_h"].toDouble(), 0, 'f', 5).arg(lim["drift_fail"].toDouble());
        return s + (lim["source"].toString() == "generic" ? QStringLiteral(" · generic limits") : QStringLiteral(" · instrument specification"));
    }
    if (c == "wavelength") {
        QStringList parts;
        for (const QJsonValue& v : r["lines"].toArray()) {
            const QJsonObject l = v.toObject();
            QString s = QStringLiteral("%1 nm: ").arg(l["expected_nm"].toDouble(), 0, 'f', 2);
            s += l["found_nm"].isDouble() ? QStringLiteral("%1 nm (%2 nm; Ph. Eur. ±%3 nm)").arg(l["found_nm"].toDouble(), 0, 'f', 2)
                                                .arg(signedNm(l["error_nm"].toDouble())).arg(l["tolerance_nm"].toDouble())
                                          : QStringLiteral("not found");
            if (l["shift_nm"].isDouble()) s += QStringLiteral(", %1 nm since the last check").arg(signedNm(l["shift_nm"].toDouble()));
            parts << s;
        }
        return parts.join("\n");
    }
    QStringList parts;
    for (const QJsonValue& v : r["points"].toArray()) {
        const QJsonObject p = v.toObject();
        if (!p["A"].isDouble()) {
            parts << QStringLiteral("%1 nm: no reading (expected A %2) · %3")
                         .arg(p["nm"].toDouble()).arg(numOr(p["A_expected"], 3, QStringLiteral("?")))
                         .arg(verdictText(p["verdict"].toString()));
            continue;
        }
        parts << QStringLiteral("%1 nm: A %2 (expected %3) · A(1 %, 1 cm) %4 (Ph. Eur. %5 to %6) · %7")
                     .arg(p["nm"].toDouble()).arg(numOr(p["A"], 3, {})).arg(numOr(p["A_expected"], 3, QStringLiteral("?")))
                     .arg(numOr(p["specific"], 1, QStringLiteral("no reading"))).arg(p["specific_min"].toDouble())
                     .arg(p["specific_max"].toDouble()).arg(verdictText(p["verdict"].toString()));
    }
    return parts.join("\n");
}

void CheckDialog::showResult(const Part& p, const QJsonObject& entry) {
    const bool has = !entry.isEmpty();
    p.verdict->setVisible(has);
    p.values->setVisible(has);
    p.meaning->setVisible(has);
    if (has) {
        p.verdict->setText(verdictText(entry["verdict"].toString()) + (entry["simulated"].toBool() ? "  ·  SIMULATED" : ""));
        p.values->setText(values(entry));
        QString m = entry["meaning"].toString() + " " + entry["advice"].toString();
        // the Lambda: the deuterium lamp lit the sample up to 700 nm, and the lamp change was put back
        const QString lamp = entry["result"].toObject()["lamp"].toString();
        if (!lamp.isEmpty()) m += "\n" + lamp;
        p.meaning->setText(m);
    }
}

void CheckDialog::refresh() {
    const QJsonObject c = m_wf->checkJson();
    const QJsonObject st = m_session->state();
    const bool sim = m_session->isSimulated();
    m_title->setText(st["connected"].toBool() ? st["instrument_name"].toString() + (sim ? "  ·  SIMULATOR" : "")
                                              : QStringLiteral("No instrument connected"));
    const QString phase = c["phase"].toString(), name = c["name"].toString();
    const bool running = phase == "measuring", waiting = phase == "waiting";
    const bool busy = running || waiting || m_session->isActive();
    QString status;
    if (running) {
        status = "Measuring";
        const QString step = st["job_step"].toString();
        if (!step.isEmpty()) status += ": " + step;
    } else if (waiting) {
        status = "Blank read. Put the dichromate solution in the beam, then continue.";
    } else if (phase == "failed") {
        status = "Check not finished: " + c["error"].toString();
        if (!c["lamp"].toString().isEmpty()) status += "\n" + c["lamp"].toString();
    } else if (phase == "done" && !c["error"].toString().isEmpty()) {   // measured, but the files were not written
        status = "Result not saved: " + c["error"].toString();
    }
    m_status->setText(status);
    m_status->setVisible(!status.isEmpty());
    m_stop->setEnabled(running || waiting);
    const QJsonObject avail = c["available"].toObject(), last = c["last"].toObject();
    const QList<std::pair<QString, Part*>> parts{{"noise", &m_noise}, {"wavelength", &m_lines}, {"dichromate", &m_dichromate}};
    for (const auto& [key, p] : parts) {
        const QString why = avail[key].toString();
        p->note->setText(why);
        p->note->setVisible(!why.isEmpty());
        p->start->setEnabled(why.isEmpty() && !busy);
        const QJsonObject l = last[key].toObject();
        showResult(*p, c["result"].toObject()["check"].toString() == key ? c["result"].toObject() : l);
        p->last->setText(l.isEmpty() ? QStringLiteral("No earlier check.")
                                     : QStringLiteral("Last check: %1, %2").arg(when(l["time"].toString()), verdictText(l["verdict"].toString()).toLower()));
    }
    m_lines.beam->setText(st["instrument"].toString() == "lambda750"
                              ? QStringLiteral("Both beams empty, UV lamp on and warm. The deuterium lamp lights the sample up "
                                               "to 700 nm during the check; the lamp change is put back afterwards.")
                              : QStringLiteral("Both beams empty."));
    m_continue->setVisible(waiting && name == "dichromate");
    for (QWidget* w : std::initializer_list<QWidget*>{m_nm, m_minutes, m_mass, m_volume, m_path}) w->setEnabled(!busy);
    m_history->clear();
    const QString kind = st["instrument"].toString();
    for (const QJsonValue& v : check::readHistory(m_wf->store().root(), kind, 10)) {
        const QJsonObject e = v.toObject();
        m_history->addItem(QStringLiteral("%1  %2  %3: %4%5").arg(when(e["time"].toString()), e["check"].toString(),
                                                                  verdictText(e["verdict"].toString()), e["summary"].toString(),
                                                                  e["simulated"].toBool() ? "  · SIMULATED" : ""));
    }
    if (m_history->count() == 0) m_history->addItem("No checks yet.");
    if (height() < sizeHint().height()) resize(width(), sizeHint().height());   // grows with the results shown
}
