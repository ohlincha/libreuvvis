#include "gui/colourwheel.h"
#include "gui/theme.h"
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <cmath>

using namespace uvvis;

namespace {
struct Seg { const char* name; QRgb rgb; double lo, hi; };
// clockwise from the top; opposite segments are complementary (red-green, orange-blue, yellow-violet)
const Seg kSegs[6] = {{"red", 0xd7263d, 620, 750.001}, {"orange", 0xf46036, 590, 620}, {"yellow", 0xf5d000, 570, 590},
                      {"green", 0x2e9e44, 495, 570},  {"blue", 0x1b5fd1, 450, 495},   {"violet", 0x7b2cbf, 380, 450}};
}

ColourWheel::ColourWheel(QWidget* parent) : QWidget(parent) {
    setToolTip("The colour the sample absorbs most (its strongest band between 380 and 750 nm) sits opposite the "
               "colour it looks. A rough guide: the real colour depends on the whole spectrum.");
    setCursor(Qt::PointingHandCursor);
}

int ColourWheel::segment(double nm) {
    for (int i = 0; i < 6; ++i)
        if (nm >= kSegs[i].lo && nm < kSegs[i].hi) return i;
    return -1;
}
QString ColourWheel::name(int seg) { return seg < 0 ? QString() : QString::fromLatin1(kSegs[seg].name); }
QColor ColourWheel::colour(int seg) { return seg < 0 ? QColor() : QColor(kSegs[seg].rgb); }

bool ColourWheel::visibleBand(const Spectrum& s, double* nm, double* a) {
    if (s.ordinate != kAbs) return false;
    int best = -1, first = -1, last = -1;
    for (int i = 0; i < s.size(); ++i) {
        if (s.x[i] < 380 || s.x[i] > 750 || !std::isfinite(s.y[i])) continue;
        if (first < 0 || s.x[i] < s.x[first]) first = i;
        if (last < 0 || s.x[i] > s.x[last]) last = i;
        if (best < 0 || s.y[i] > s.y[best]) best = i;
    }
    // a maximum at the edge of the window is the shoulder of a UV or NIR band, not a visible band
    if (best < 0 || best == first || best == last || s.y[best] < 0.02) return false;
    if (nm) *nm = s.x[best];
    if (a) *a = s.y[best];
    return true;
}

void ColourWheel::setSpectrum(const Spectrum& s) {
    double nm = qQNaN(), a = qQNaN();
    if (!visibleBand(s, &nm, &a)) nm = a = qQNaN();
    if ((std::isnan(nm) && std::isnan(m_nm)) || nm == m_nm) return;
    m_nm = nm;
    m_a = a;
    update();
}

void ColourWheel::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton && std::isfinite(m_nm)) emit bandClicked(m_nm);
}

void ColourWheel::paintEvent(QPaintEvent*) {
    const Theme& th = Theme::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const int abs = std::isfinite(m_nm) ? segment(m_nm) : -1, seen = abs < 0 ? -1 : (abs + 3) % 6;
    const double R = std::min(height() - 8.0, 130.0) / 2, cx = R + 4, cy = height() / 2.0, hole = 0.44;
    const QRectF outer(cx - R, cy - R, 2 * R, 2 * R), inner(cx - R * hole, cy - R * hole, 2 * R * hole, 2 * R * hole);
    for (int i = 0; i < 6; ++i) {
        QColor c(kSegs[i].rgb);
        if (abs >= 0 && i != abs && i != seen) c = QColor::fromRgbF(c.redF() * 0.3 + th.panel.redF() * 0.7,
                                                                    c.greenF() * 0.3 + th.panel.greenF() * 0.7,
                                                                    c.blueF() * 0.3 + th.panel.blueF() * 0.7);
        if (abs < 0) c.setAlphaF(0.35);
        // Qt angles: counter-clockwise from 3 o'clock; segment i is centred at 90° - 60°·i
        const double mid = 90 - 60 * i, a0 = mid - 29, span = 58;
        QPainterPath path;
        path.arcMoveTo(outer, a0);
        path.arcTo(outer, a0, span);
        path.arcTo(inner, a0 + span, -span);
        path.closeSubpath();
        p.fillPath(path, c);
    }
    p.setPen(th.text);
    QFont f = font();
    f.setBold(true);
    p.setFont(f);
    p.drawText(inner, Qt::AlignCenter, std::isfinite(m_nm) ? QStringLiteral("λmax\n%1 nm").arg(m_nm, 0, 'f', 0) : "—");
    // the words beside it
    const double tx = cx + R + 16;
    QFont small = font();
    auto row = [&](double y, const QString& caption, int seg) {
        p.setFont(small);
        p.setPen(th.muted);
        p.drawText(QPointF(tx, y), caption);
        if (seg < 0) return;
        p.setPen(Qt::NoPen);
        p.setBrush(colour(seg));
        p.drawRoundedRect(QRectF(tx, y + 6, 16, 16), 4, 4);
        p.setPen(th.text);
        p.setFont(f);
        p.drawText(QPointF(tx + 24, y + 19), name(seg));
    };
    if (abs >= 0) {
        row(cy - 30, "Absorbs", abs);
        row(cy + 14, "Looks", seen);
    } else {
        p.setPen(th.muted);
        p.setFont(small);
        p.drawText(QRectF(tx, cy - 40, width() - tx - 4, 80), Qt::AlignVCenter | Qt::TextWordWrap,
                   "No band between 380 and 750 nm in the shown spectrum.");
    }
}
