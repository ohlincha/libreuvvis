#include "gui/plotstylebar.h"

#include "core/workflow.h"

#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QResizeEvent>
#include <QVBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <cmath>

using namespace uvvis;

namespace {
const char* const kStyleKeys[] = {"overlay", "stacked", "heatmap", "at_wavelength"};
}

PlotStyleBar::PlotStyleBar(WorkflowSettings* settings, QWidget* parent) : QWidget(parent), m_settings(settings) {
    auto* rows = new QVBoxLayout(this);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(6);
    m_row1 = new QHBoxLayout;
    m_row2 = new QHBoxLayout;
    m_row2->setContentsMargins(0, 0, 0, 0);
    rows->addLayout(m_row1);
    rows->addLayout(m_row2);
    auto* h = m_row1;
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(6);
    const QStringList names{"Overlay", "Stacked", "Heat map", "At λ"};
    const QStringList tips{"All spectra on one axis", "Each spectrum a step higher; with an angle, also shifted sideways",
                           "Spectra against wavelength, absorbance as colour; the first spectrum at the bottom",
                           "The absorbance at one wavelength in each spectrum shown (right-click the plot to pick it)"};
    for (int i = 0; i < 4; ++i) {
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
    m_pointsBtn = new QPushButton("Points");
    m_pointsBtn->setProperty("chip", true);
    m_pointsBtn->setProperty("small", true);
    m_pointsBtn->setCheckable(true);
    m_pointsBtn->setCursor(Qt::PointingHandCursor);
    m_pointsBtn->setToolTip("Each measured value as a point (on), or the values joined by lines (off)");
    connect(m_pointsBtn, &QPushButton::clicked, this, [this] { save(); });
    h->addSpacing(8);
    h->addWidget(m_pointsBtn);
    m_stackBox = new QWidget;
    auto* sh = new QHBoxLayout(m_stackBox);
    sh->setContentsMargins(10, 0, 0, 0);
    sh->setSpacing(6);
    auto* ol = new QLabel("Offset");
    ol->setProperty("role", "muted");
    sh->addWidget(ol);
    // the slider for a quick look (square-law: most of its travel is in the small offsets one uses), the box for an
    // exact value (figures drawn the same way each time)
    m_offset = new QSlider(Qt::Horizontal);
    m_offset->setRange(0, 300);
    m_offset->setFixedWidth(100);
    m_offset->setToolTip("Vertical step between stacked spectra");
    m_offsetBox = new QDoubleSpinBox;
    m_offsetBox->setRange(0, kMaxOffset);
    m_offsetBox->setDecimals(3);
    m_offsetBox->setSingleStep(0.01);
    m_offsetBox->setSuffix(" A");
    m_offsetBox->setKeyboardTracking(false);
    m_offsetBox->setToolTip("Vertical step between stacked spectra, in absorbance units: type a value");
    m_offsetBox->setValue(0.2);
    connect(m_offset, &QSlider::valueChanged, this, [this](int v) {
        if (m_syncing) return;
        m_syncing = true;
        m_offsetBox->setValue(sliderToOffset(v));
        m_syncing = false;
        offsetEdited();
    });
    connect(m_offsetBox, &QDoubleSpinBox::valueChanged, this, [this](double a) {
        if (m_syncing) return;
        m_syncing = true;
        m_offset->setValue(offsetToSlider(a));
        m_syncing = false;
        offsetEdited();
    });
    sh->addWidget(m_offset);
    sh->addWidget(m_offsetBox);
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
    m_angle->setFixedWidth(100);
    m_angle->setToolTip("Shift each spectrum sideways (waterfall); 0° is a plain stack");
    m_angleBox = new QSpinBox;
    m_angleBox->setRange(-60, 60);
    m_angleBox->setSuffix("°");
    m_angleBox->setKeyboardTracking(false);
    m_angleBox->setToolTip("Waterfall angle in degrees (0: a plain stack): type a value");
    connect(m_angle, &QSlider::valueChanged, this, [this](int v) {
        const QSignalBlocker b(m_angleBox);
        m_angleBox->setValue(v);
        if (!m_loading) save();
    });
    connect(m_angleBox, &QSpinBox::valueChanged, m_angle, &QSlider::setValue);
    sh->addWidget(m_angle);
    sh->addWidget(m_angleBox);
    h->addWidget(m_stackBox);
    m_atBox = new QWidget;
    auto* ah = new QHBoxLayout(m_atBox);
    ah->setContentsMargins(10, 0, 0, 0);
    ah->setSpacing(6);
    auto* wl = new QLabel("Wavelength");
    wl->setProperty("role", "muted");
    ah->addWidget(wl);
    m_atNm = new QDoubleSpinBox;
    m_atNm->setRange(175, 3300);
    m_atNm->setDecimals(1);
    m_atNm->setSuffix(" nm");
    m_atNm->setKeyboardTracking(false);
    m_atNm->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_atNm->setFixedSize(96, 28);
    m_atNm->setStyleSheet("QDoubleSpinBox { min-height: 0; padding: 0 6px; }");
    m_atNm->setToolTip("The wavelength read in each spectrum (right-click the plot to pick one)");
    connect(m_atNm, &QDoubleSpinBox::valueChanged, this, [this] {
        if (m_loading) return;
        m_settings->setValue("gui/at_nm", m_atNm->value());
        emit changed();
    });
    ah->addWidget(m_atNm);
    auto chipButton = [](const QString& text, const QString& tip) {
        auto* b = new QPushButton(text);
        b->setProperty("chip", true);
        b->setProperty("small", true);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(tip);
        return b;
    };
    m_addBtn = chipButton("Add", "Add this wavelength to the plot (or click a spectrum at the wavelength)");
    connect(m_addBtn, &QPushButton::clicked, this, [this] { emit addWavelength(m_atNm->value()); });
    connect(m_atNm, &QAbstractSpinBox::editingFinished, this, [this] {
        if (m_series && m_atNm->hasFocus()) emit addWavelength(m_atNm->value());
    });
    m_picksLabel = new QLabel;
    m_picksLabel->setProperty("role", "mono");
    m_clearBtn = chipButton("Clear", "Remove all wavelengths");
    connect(m_clearBtn, &QPushButton::clicked, this, [this] { emit clearWavelengths(); });
    m_exportBtn = chipButton("Export CSV…", "Save the absorbance against time at these wavelengths (one column each)");
    connect(m_exportBtn, &QPushButton::clicked, this, [this] { emit exportRequested(); });
    for (QWidget* w : {static_cast<QWidget*>(m_addBtn), static_cast<QWidget*>(m_picksLabel),
                       static_cast<QWidget*>(m_clearBtn), static_cast<QWidget*>(m_exportBtn)}) {
        ah->addWidget(w);
        w->setVisible(false);
    }
    h->addWidget(m_atBox);
    h->addStretch(1);
    m_row2->addStretch(1);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);   // never widens the window: the settings wrap instead
    for (QWidget* b : {m_stackBox, m_atBox}) b->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);


    m_loading = true;
    const QString st = settings->value("gui/plot_style", "overlay").toString();
    for (int i = 0; i < 4; ++i)
        if (st == kStyleKeys[i]) m_style = i;
    setOffsetQuietly(settings->value("gui/stack_offset", 0.2).toDouble());
    m_atNm->setValue(settings->value("gui/at_nm", 520).toDouble());
    m_auto->setChecked(settings->value("gui/stack_auto", true).toBool());
    m_pointsBtn->setChecked(settings->value("gui/points", false).toBool());
    m_angle->setValue(settings->value("gui/stack_angle", 0).toInt());
    m_angleBox->setValue(m_angle->value());
    m_loading = false;
    sync();
}

bool PlotStyleBar::autoOffset() const { return m_auto->isChecked(); }
double PlotStyleBar::offset() const { return m_auto->isChecked() ? NAN : m_offsetBox->value(); }

double PlotStyleBar::sliderToOffset(int v) { return kMaxOffset * std::pow(v / 300.0, 2); }
int PlotStyleBar::offsetToSlider(double a) { return int(std::lround(300 * std::sqrt(std::clamp(a, 0.0, kMaxOffset) / kMaxOffset))); }

void PlotStyleBar::setOffsetQuietly(double a) {   // (no save, Auto unchanged)
    const bool was = m_syncing;
    m_syncing = true;
    m_offsetBox->setValue(a);
    m_offset->setValue(offsetToSlider(a));
    m_syncing = was;
}

void PlotStyleBar::offsetEdited() {
    if (m_loading) return;
    m_auto->setChecked(false);
    save();
}
double PlotStyleBar::atNm() const { return m_atNm->value(); }
bool PlotStyleBar::atNmSet() const { return m_settings->value("gui/at_nm").isValid(); }
void PlotStyleBar::setAtNm(double nm) {
    m_loading = true;
    m_atNm->setValue(nm);
    m_loading = false;
    m_settings->setValue("gui/at_nm", m_atNm->value());
}
int PlotStyleBar::angle() const { return m_angle->value(); }
bool PlotStyleBar::points() const { return m_pointsBtn->isChecked(); }

void PlotStyleBar::setStyle(int style) {
    m_style = std::clamp(style, 0, 3);
    save();
}

void PlotStyleBar::setOffset(double a) {
    m_loading = true;
    setOffsetQuietly(a);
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
    setOffsetQuietly(a);
    m_loading = false;
}

void PlotStyleBar::setSeriesMode(bool on) {
    if (on == m_series) return;
    m_series = on;
    m_styles[kAtWavelength]->setText(on ? "A vs t" : "At λ");
    m_styles[kAtWavelength]->setToolTip(on ? "Absorbance against time at the chosen wavelengths: one point per spectrum"
                                           : "The absorbance at one wavelength in each spectrum shown (right-click the "
                                             "plot to pick it)");
    for (QWidget* w : {static_cast<QWidget*>(m_addBtn), static_cast<QWidget*>(m_picksLabel),
                       static_cast<QWidget*>(m_clearBtn), static_cast<QWidget*>(m_exportBtn)})
        w->setVisible(on);
    place();
}

void PlotStyleBar::setPicks(const QVector<double>& nm) {
    QStringList t;
    for (double v : nm) t << QString::number(v, 'g', 6);
    m_picksLabel->setText(t.isEmpty() ? QString() : t.join(", ") + " nm");
    m_clearBtn->setEnabled(!nm.isEmpty());
    m_exportBtn->setEnabled(!nm.isEmpty());
    place();
}

void PlotStyleBar::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    place();
}

void PlotStyleBar::place() {
    int chips = 0;
    for (QPushButton* b : m_styles) chips += b->sizeHint().width() + 6;
    chips += m_pointsBtn->sizeHint().width() + 14;
    QWidget* box = m_style == 1 ? m_stackBox : m_style == kAtWavelength ? m_atBox : nullptr;
    const bool below = box && chips + box->sizeHint().width() > width();
    for (QWidget* b : {m_stackBox, m_atBox}) {
        const int want = below ? 1 : 0;   // 0: row 1 before its stretch, 1: row 2
        if ((m_row2->indexOf(b) >= 0) != bool(want)) {
            (want ? m_row1 : m_row2)->removeWidget(b);
            if (want) m_row2->insertWidget(0, b);
            else m_row1->insertWidget(m_row1->count() - 1, b);
            b->setContentsMargins(0, 0, 0, 0);
        }
    }
    setFixedHeight(below ? 66 : 32);
}

void PlotStyleBar::save() {
    m_settings->setValue("gui/plot_style", kStyleKeys[m_style]);
    m_settings->setValue("gui/stack_auto", m_auto->isChecked());
    if (!m_auto->isChecked()) m_settings->setValue("gui/stack_offset", m_offsetBox->value());
    m_settings->setValue("gui/stack_angle", m_angle->value());
    m_settings->setValue("gui/points", m_pointsBtn->isChecked());
    sync();
    emit changed();
}

void PlotStyleBar::sync() {
    for (int i = 0; i < 4; ++i) m_styles[i]->setChecked(i == m_style);
    m_stackBox->setVisible(m_style == 1);
    m_atBox->setVisible(m_style == kAtWavelength);
    place();
}
