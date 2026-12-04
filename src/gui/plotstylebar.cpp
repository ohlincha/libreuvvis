#include "gui/plotstylebar.h"

#include "core/workflow.h"

#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <cmath>

using namespace uvvis;

namespace {
const char* const kStyleKeys[] = {"overlay", "stacked", "heatmap"};
}

PlotStyleBar::PlotStyleBar(WorkflowSettings* settings, QWidget* parent) : QWidget(parent), m_settings(settings) {
    auto* h = new QHBoxLayout(this);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(6);
    const QStringList names{"Overlay", "Stacked", "Heat map"};
    const QStringList tips{"All spectra on one axis", "Each spectrum a step higher; with an angle, also shifted sideways",
                           "Spectra against wavelength, absorbance as colour; the first spectrum at the bottom"};
    for (int i = 0; i < 3; ++i) {
        auto* b = new QPushButton(names[i]);
        b->setProperty("chip", true);
        b->setProperty("small", true);
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(tips[i]);
        connect(b, &QPushButton::clicked, this, [this, i] { setStyle(i); });
        h->addWidget(b);
        m_styles[i] = b;
    }
    m_stackBox = new QWidget;
    auto* sh = new QHBoxLayout(m_stackBox);
    sh->setContentsMargins(10, 0, 0, 0);
    sh->setSpacing(6);
    auto* ol = new QLabel("Offset");
    ol->setProperty("role", "muted");
    sh->addWidget(ol);
    m_offset = new QDoubleSpinBox;
    m_offset->setRange(0, 10);
    m_offset->setDecimals(2);
    m_offset->setSingleStep(0.05);
    m_offset->setSuffix(" A");
    m_offset->setKeyboardTracking(false);
    m_offset->setToolTip("Vertical step between stacked spectra");
    m_offset->setFixedSize(84, 28);
    m_offset->setStyleSheet("QDoubleSpinBox { min-height: 0; padding: 0 6px; }");
    connect(m_offset, &QDoubleSpinBox::valueChanged, this, [this] {
        if (m_loading) return;
        m_auto->setChecked(false);
        save();
    });
    sh->addWidget(m_offset);
    m_auto = new QPushButton("Auto");
    m_auto->setProperty("chip", true);
    m_auto->setProperty("small", true);
    m_auto->setCheckable(true);
    m_auto->setCursor(Qt::PointingHandCursor);
    m_auto->setToolTip("Offset from the spectra shown: 40 % of the largest range");
    connect(m_auto, &QPushButton::clicked, this, [this] { save(); });
    sh->addWidget(m_auto);
    auto* al = new QLabel("Angle");
    al->setProperty("role", "muted");
    sh->addSpacing(8);
    sh->addWidget(al);
    m_angle = new QSlider(Qt::Horizontal);
    m_angle->setRange(-60, 60);
    m_angle->setFixedWidth(130);
    m_angle->setToolTip("Shift each spectrum sideways (waterfall); 0° is a plain stack");
    connect(m_angle, &QSlider::valueChanged, this, [this] {
        m_angleText->setText(QStringLiteral("%1°").arg(m_angle->value()));
        if (!m_loading) save();
    });
    sh->addWidget(m_angle);
    m_angleText = new QLabel("0°");
    m_angleText->setProperty("role", "mono");
    m_angleText->setMinimumWidth(36);
    sh->addWidget(m_angleText);
    h->addWidget(m_stackBox);
    h->addStretch(1);
    setFixedHeight(32);   // the same height with or without the Stacked settings

    m_loading = true;
    const QString st = settings->value("gui/plot_style", "overlay").toString();
    for (int i = 0; i < 3; ++i)
        if (st == kStyleKeys[i]) m_style = i;
    m_offset->setValue(settings->value("gui/stack_offset", 0.2).toDouble());
    m_auto->setChecked(settings->value("gui/stack_auto", true).toBool());
    m_angle->setValue(settings->value("gui/stack_angle", 0).toInt());
    m_angleText->setText(QStringLiteral("%1°").arg(m_angle->value()));
    m_loading = false;
    sync();
}

bool PlotStyleBar::autoOffset() const { return m_auto->isChecked(); }
double PlotStyleBar::offset() const { return m_auto->isChecked() ? NAN : m_offset->value(); }
int PlotStyleBar::angle() const { return m_angle->value(); }

void PlotStyleBar::setStyle(int style) {
    m_style = std::clamp(style, 0, 2);
    save();
}

void PlotStyleBar::setOffset(double a) {
    m_loading = true;
    m_offset->setValue(a);
    m_loading = false;
    m_auto->setChecked(false);
    save();
}

void PlotStyleBar::setAutoOffset(bool on) {
    m_auto->setChecked(on);
    save();
}

void PlotStyleBar::setAngle(int degrees) { m_angle->setValue(degrees); }

void PlotStyleBar::showAutoValue(double a) {
    if (!m_auto->isChecked() || !std::isfinite(a)) return;
    m_loading = true;
    m_offset->setValue(a);
    m_loading = false;
}

void PlotStyleBar::save() {
    m_settings->setValue("gui/plot_style", kStyleKeys[m_style]);
    m_settings->setValue("gui/stack_auto", m_auto->isChecked());
    if (!m_auto->isChecked()) m_settings->setValue("gui/stack_offset", m_offset->value());
    m_settings->setValue("gui/stack_angle", m_angle->value());
    sync();
    emit changed();
}

void PlotStyleBar::sync() {
    for (int i = 0; i < 3; ++i) m_styles[i]->setChecked(i == m_style);
    m_stackBox->setVisible(m_style == 1);
}
