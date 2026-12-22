#include "gui/plotwidget.h"

#include "core/datastore.h"
#include "gui/theme.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QTimer>
#include <QImage>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QNativeGestureEvent>
#include <algorithm>
#include <QPainter>
#include <QPainterPath>
#include <cmath>

using namespace uvvis;

PlotWidget::PlotWidget(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);   // + / - / 0 keys
    m_clickTimer = new QTimer(this);   // a single click picks a wavelength unless it turns into a double-click
    m_clickTimer->setSingleShot(true);
    connect(m_clickTimer, &QTimer::timeout, this, [this] { emit wavelengthClicked(m_pendingPick); });
    setMinimumSize(300, 180);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

QColor PlotWidget::timeColour(double f) {
    f = std::clamp(f, 0.0, 1.0);
    const bool light = Theme::current().name == "light";
    return QColor::fromHsvF(std::fmod(1.0 - 130.0 / 360.0 * f, 1.0), light ? 0.85 : 0.72, light ? 0.88 : 1.0);
}

// values that are the result as they are, in a unit of their own: E1/E2 energy, a file's normalised absorbance
static bool ownUnit(const Spectrum& s) { return s.meta.contains("energy") || s.meta.contains("unit"); }

QString PlotWidget::percentLabel() const {   // a file that says what it holds is never called reflectance
    return m_main.meta.contains("quantity") ? QStringLiteral("%T") : m_percentLabel;
}

Spectrum PlotWidget::shown(const Spectrum& s) const {
    // the lamp is never shown as if it were the sample: raw signal only when asked (diagnostics)
    if (s.ordinate == kRaw && !m_showRaw && !ownUnit(s)) return {};
    if (!m_percentT || s.ordinate != kAbs) return s;
    Spectrum t = s;
    t.ordinate = kPercentT;
    for (double& y : t.y) y = std::isfinite(y) ? 100.0 * std::pow(10.0, -y) : y;
    return t;
}

void PlotWidget::setPercentLabel(const QString& l) {
    if (l == m_percentLabel) return;
    m_percentLabel = l;
    update();
}

void PlotWidget::setShowRaw(bool on) {
    m_showRaw = on;
    m_main = shown(m_rawMain);
    m_prev = shown(m_rawPrev);
    m_overlay.clear();
    for (const Spectrum& s : m_rawOverlay) m_overlay << shown(s);
    rescale();
}

bool PlotWidget::hidesRaw() const {
    return !m_showRaw && m_rawMain.ordinate == kRaw && !m_rawMain.isEmpty() && !ownUnit(m_rawMain);
}

void PlotWidget::setPercentT(bool on) {
    if (on == m_percentT) return;
    m_percentT = on;
    m_main = shown(m_rawMain);
    m_prev = shown(m_rawPrev);
    m_overlay.clear();
    for (const Spectrum& s : m_rawOverlay) m_overlay << shown(s);
    m_zoomY = false;
    rescale();
}

void PlotWidget::setOverlay(const QVector<Spectrum>& spectra, const QVector<QColor>& colours) {
    m_rawOverlay = spectra;
    m_overlay.clear();
    for (const Spectrum& s : spectra) m_overlay << shown(s);
    m_overlayColours = colours;
    rescale();
}

void PlotWidget::setMainColour(const QColor& c) {
    m_mainColour = c;
    update();
}

void PlotWidget::setMarkers(const QVector<double>& nm, const QVector<QColor>& colours) {
    m_markers = nm;
    m_markerColours = colours;
    update();
}

void PlotWidget::setPicking(bool on) {
    m_picking = on;
    setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
}

void PlotWidget::mousePressEvent(QMouseEvent* e) {
    m_press = e->button() == Qt::LeftButton && plotRect().contains(e->position()) && !m_main.isEmpty()
                  ? e->position() : QPointF(-1, -1);
    m_dragging = false;
}

void PlotWidget::mouseReleaseEvent(QMouseEvent* e) {
    const QRectF r = plotRect();
    if (m_dragging) {   // zoom into the box: x from its sides; y from its top, keeping y = 0 in place
        m_dragging = false;
        const QPointF a = m_press, b = e->position();
        m_press = {-1, -1};
        const double x0 = fromPx(std::clamp(a.x(), r.left(), r.right())), x1 = fromPx(std::clamp(b.x(), r.left(), r.right()));
        setX(std::min(x0, x1), std::max(x0, x1));
        const double top = fromPy(std::clamp(std::min(a.y(), b.y()), r.top(), r.bottom()));
        if (std::abs(b.y() - a.y()) >= 20 && top > 0 && m_y1 > 0) {   // a flat drag zooms x only
            m_y0 *= top / m_y1;
            m_y1 = top;
            m_zoomY = true;
        }
        update();
        return;
    }
    m_press = {-1, -1};
    if (!m_picking || e->button() != Qt::LeftButton || !r.contains(e->position()) || m_main.isEmpty()) return;
    const double nm = fromPx(e->position().x());
    m_pendingPick = std::round(nm * 2) / 2;   // to 0.5 nm
    m_clickTimer->start(QApplication::doubleClickInterval());
}

void PlotWidget::setPlaceholder(const QString& t) {
    m_placeholder = t;
    update();
}

void PlotWidget::setShowLambdaMax(bool on) {
    m_lambdaMax = on;
    update();
}

static double niceStep(double range, int target) {
    const double raw = range / std::max(1, target);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0})
        if (raw <= m * mag) return m * mag;
    return 10 * mag;
}

QColor PlotWidget::wavelengthColor(double nm) {
    double r = 0, g = 0, b = 0;
    if (nm >= 380 && nm < 440) { r = -(nm - 440) / 60; b = 1; }
    else if (nm >= 440 && nm < 490) { g = (nm - 440) / 50; b = 1; }
    else if (nm >= 490 && nm < 510) { g = 1; b = -(nm - 510) / 20; }
    else if (nm >= 510 && nm < 580) { r = (nm - 510) / 70; g = 1; }
    else if (nm >= 580 && nm < 645) { r = 1; g = -(nm - 645) / 65; }
    else if (nm >= 645 && nm <= 750) { r = 1; }
    else return QColor(0, 0, 0, 0);
    double f = 1;   // dimmer at the ends of the eye's range
    if (nm < 420) f = 0.35 + 0.65 * (nm - 380) / 40;
    else if (nm > 700) f = 0.35 + 0.65 * (750 - nm) / 50;
    auto c = [f](double v) { return int(std::round(255 * std::pow(v * f, 0.8))); };
    return QColor(c(r), c(g), c(b));
}

void PlotWidget::setSpectra(const Spectrum& main, const Spectrum& prev) {
    if (main.title != m_main.title && m_overlay.isEmpty()) m_zoomX = m_zoomY = false;   // a new measurement: show all
    m_rawMain = main;
    m_rawPrev = prev;
    m_main = shown(main);
    m_prev = shown(prev);
    rescale();
}

void PlotWidget::rescale() {
    double x0 = INFINITY, x1 = -INFINITY, y0 = INFINITY, y1 = -INFINITY;
    auto take = [&](const Spectrum& s, bool forX) {
        for (int i = 0; i < s.size(); ++i) {
            if (!std::isfinite(s.y[i])) continue;
            if (forX) {
                x0 = std::min(x0, s.x[i]);
                x1 = std::max(x1, s.x[i]);
            }
            y0 = std::min(y0, s.y[i]);
            y1 = std::max(y1, s.y[i]);
        }
    };
    // the previous spectrum is shown only if it has the same ordinate
    if (m_prev.ordinate != m_main.ordinate) m_prev = {};
    m_drawn.clear();
    m_stackStep = 0;
    const QVector<const Spectrum*> ls = layers();
    if (m_style == Stacked && ls.size() > 1) {
        // Waterfall: spectrum k is shifted up by k·offset and sideways by k·dx; the last one moves sideways by
        // tan(angle)/tan(60°)·¼ of the wavelength range (LibreRaman's data view).
        m_stackStep = std::isfinite(m_stackOffset) ? m_stackOffset : autoStackOffset();
        double a = INFINITY, b = -INFINITY;
        for (const Spectrum* q : ls)
            for (double x : q->x) { a = std::min(a, x); b = std::max(b, x); }
        const double range = std::isfinite(a) && b > a ? b - a : 1.0;
        const double dx = std::tan(m_angle * M_PI / 180.0) / std::tan(60.0 * M_PI / 180.0) * 0.25 * range / (ls.size() - 1);
        for (int k = 0; k < ls.size(); ++k) {
            Spectrum d = *ls[k];
            for (double& y : d.y) y += k * m_stackStep;
            for (double& x : d.x) x += k * dx;
            m_drawn << d;
            take(d, true);
        }
        y0 = std::min(y0, 0.0);
    } else {
        take(m_main, true);
        take(m_prev, m_main.isEmpty());
        for (const Spectrum& o : m_overlay) take(o, m_main.isEmpty());
    }
    if (std::isfinite(x0) && x1 > x0) {
        // keep the whole scan range on the axis while a scan fills in
        const double a = m_main.meta.value("start_nm").toDouble(x1), b = m_main.meta.value("end_nm").toDouble(x0);
        m_fx0 = std::min({x0, a, b});
        m_fx1 = std::max({x1, a, b});
    }
    if (std::isfinite(y0)) {
        if (y1 - y0 < 1e-6) { y0 -= 0.05; y1 += 0.05; }
        if (m_main.ordinate == kAbs && y1 - y0 < 0.1) {   // a flat, low result: don't blow the noise up to full scale
            const double mid = (y0 + y1) / 2;
            y0 = mid - 0.05;
            y1 = mid + 0.05;
        }
        const double pad = (y1 - y0) * 0.08;
        m_fy0 = m_main.ordinate == kAbs && y0 >= 0 && y0 < (y1 - y0) * 0.2 ? std::min(0.0, y0) : y0 - pad;
        m_fy1 = y1 + pad;
    }
    if (m_style == HeatMap && !ls.isEmpty()) { m_fy0 = 0; m_fy1 = ls.size(); }
    if (!m_zoomX) { m_x0 = m_fx0; m_x1 = m_fx1; }
    if (!m_zoomY) { m_y0 = m_fy0; m_y1 = m_fy1; }
    m_heatKey.clear();
    update();
}

QVector<const Spectrum*> PlotWidget::layers() const {
    QVector<const Spectrum*> out;
    for (const Spectrum& o : m_overlay)
        if (!o.isEmpty()) out << &o;
    if (!m_main.isEmpty()) out << &m_main;
    return out;
}

QVector<Spectrum> PlotWidget::shownSpectra() const {
    QVector<Spectrum> out;
    for (const Spectrum* s : layers()) out << *s;
    return out;
}

void PlotWidget::contextMenuEvent(QContextMenuEvent* e) {
    if (!plotRect().contains(e->pos()) || m_main.isEmpty()) return;
    emit wavelengthMenu(std::round(fromPx(e->pos().x()) * 2) / 2, e->globalPos());
}

QVector<QColor> PlotWidget::layerColours() const {
    QVector<QColor> out;
    for (int i = 0; i < m_overlay.size(); ++i)
        if (!m_overlay[i].isEmpty()) out << (i < m_overlayColours.size() ? m_overlayColours[i] : Theme::current().faint);
    if (!m_main.isEmpty()) out << (m_mainColour.isValid() ? m_mainColour : Theme::current().accent);
    return out;
}

void PlotWidget::setStyle(int style) {
    if (style == m_style) return;
    m_style = style;
    m_zoomY = false;
    rescale();
}

void PlotWidget::setStack(double offset, int angleDeg) {
    m_stackOffset = offset;
    m_angle = angleDeg;
    rescale();
}

double PlotWidget::autoStackOffset() const {
    double span = 0;
    for (const Spectrum* q : layers()) {
        double a = INFINITY, b = -INFINITY;
        for (double y : q->y)
            if (std::isfinite(y)) { a = std::min(a, y); b = std::max(b, y); }
        if (b > a) span = std::max(span, b - a);
    }
    return span > 0 ? 0.4 * span : 0.1;
}

// Viridis, five stops.
QColor PlotWidget::heatColour(double f) {
    static const QColor stops[] = {QColor(68, 1, 84), QColor(59, 82, 139), QColor(33, 145, 140), QColor(94, 201, 98),
                                   QColor(253, 231, 37)};
    f = std::clamp(std::isfinite(f) ? f : 0.0, 0.0, 1.0) * 4;
    const int i = std::min(3, int(f));
    const double t = f - i;
    const QColor& a = stops[i];
    const QColor& b = stops[i + 1];
    return QColor(int(a.red() + t * (b.red() - a.red())), int(a.green() + t * (b.green() - a.green())),
                  int(a.blue() + t * (b.blue() - a.blue())));
}

// The heat map image over the shown wavelengths (600 columns), the colour scale over all values shown.
void PlotWidget::updateHeat() {
    const QVector<const Spectrum*> ls = layers();
    const QString key = QStringLiteral("%1 %2 %3 %4").arg(m_x0).arg(m_x1).arg(ls.size()).arg(ls.isEmpty() ? 0 : ls.last()->size());
    if (key == m_heatKey) return;
    m_heatKey = key;
    m_heat = {};
    if (ls.isEmpty()) return;
    constexpr int cols = 600;
    QVector<double> v(ls.size() * cols, NAN);
    double lo = INFINITY, hi = -INFINITY;
    for (int k = 0; k < ls.size(); ++k) {
        // sorted copy, so each row is one pass
        QVector<QPair<double, double>> pts;
        for (int i = 0; i < ls[k]->size(); ++i)
            if (std::isfinite(ls[k]->y[i])) pts << qMakePair(ls[k]->x[i], ls[k]->y[i]);
        std::sort(pts.begin(), pts.end());
        int j = 0;
        for (int c = 0; c < cols && pts.size() > 1; ++c) {
            const double x = m_x0 + (c + 0.5) / cols * (m_x1 - m_x0);
            if (x < pts.first().first || x > pts.last().first) continue;
            while (j + 2 < pts.size() && pts[j + 1].first < x) ++j;
            const auto& a = pts[j];
            const auto& b = pts[j + 1];
            const double y = b.first > a.first ? a.second + (x - a.first) / (b.first - a.first) * (b.second - a.second) : a.second;
            v[k * cols + c] = y;
            lo = std::min(lo, y);
            hi = std::max(hi, y);
        }
    }
    if (!std::isfinite(lo)) return;
    if (hi - lo < 1e-9) hi = lo + 1e-9;
    m_heatLo = lo;
    m_heatHi = hi;
    m_heat = QImage(cols, ls.size(), QImage::Format_ARGB32);
    m_heat.fill(Qt::transparent);
    for (int k = 0; k < ls.size(); ++k)
        for (int c = 0; c < cols; ++c)
            if (std::isfinite(v[k * cols + c]))
                m_heat.setPixelColor(c, ls.size() - 1 - k, heatColour((v[k * cols + c] - lo) / (hi - lo)));   // first at the bottom
}

QRectF PlotWidget::plotRect() const {
    return QRectF(52, 30, width() - 64 - (m_style == HeatMap ? 70 : 0), height() - 30 - 46);   // heat map: its colour scale on the right
}

double PlotWidget::toPx(double x) const {
    const QRectF r = plotRect();
    return r.left() + (x - m_x0) / (m_x1 - m_x0) * r.width();
}
double PlotWidget::fromPx(double px) const {
    const QRectF r = plotRect();
    return m_x0 + (px - r.left()) / r.width() * (m_x1 - m_x0);
}

void PlotWidget::paintEvent(QPaintEvent*) {
    const Theme& th = Theme::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = plotRect();
    auto X = [&](double x) { return toPx(x); };
    auto Y = [&](double y) { return r.bottom() - (y - m_y0) / (m_y1 - m_y0) * r.height(); };
    const QFont mono = Theme::mono(12);
    p.setFont(mono);

    // horizontal grid and y labels
    const bool heat = m_style == HeatMap && !m_main.isEmpty();
    if (heat) {   // spectrum numbers at the rows' centres
        const int n = int(std::round(m_fy1)), every = std::max(1, int(std::ceil(n / 8.0)));
        p.setPen(th.muted);
        for (int k = 0; k < n; k += every) {
            const double y = k + 0.5;
            if (y < m_y0 || y > m_y1) continue;
            p.drawText(QRectF(0, Y(y) - 9, r.left() - 10, 18), Qt::AlignRight | Qt::AlignVCenter, QString::number(k + 1));
        }
    } else {
        const double ys = niceStep(m_y1 - m_y0, 5);
        for (double y = std::ceil(m_y0 / ys) * ys; y <= m_y1 + 1e-12; y += ys) {
            p.setPen(QPen(th.border, 1));
            p.drawLine(QPointF(r.left(), Y(y)), QPointF(r.right(), Y(y)));
            p.setPen(th.muted);
            p.drawText(QRectF(0, Y(y) - 9, r.left() - 10, 18), Qt::AlignRight | Qt::AlignVCenter,
                       QString::number(std::abs(y) < ys * 1e-6 ? 0.0 : y, 'g', 3));
        }
    }
    // y axis label
    p.save();
    p.setPen(th.faint);
    p.setFont(Theme::ui(12));
    const QString yl = heat ? "#" : m_main.ordinate == kAbs ? "A" : m_main.ordinate == kPercentT ? percentLabel() : m_main.isEmpty() ? "A"
                       : m_main.meta.contains("energy") ? m_main.meta["energy"].toString() + " (energy)"
                       : m_main.meta.contains("unit") ? m_main.meta["unit"].toString().left(12) : "raw signal";
    p.drawText(QRectF(0, 4, r.left() - 10, 20), Qt::AlignRight | Qt::AlignVCenter, yl);
    p.restore();

    // the visible spectrum under the axis
    const QRectF band(r.left(), r.bottom() + 8, r.width(), 10);
    {
        QImage img(int(std::ceil(band.width())), 1, QImage::Format_ARGB32);
        for (int i = 0; i < img.width(); ++i) {
            const double nm = m_x0 + (i + 0.5) / img.width() * (m_x1 - m_x0);
            QColor c = wavelengthColor(nm);
            if (c.alpha() == 0) c = th.border2;
            img.setPixelColor(i, 0, c);
        }
        QPainterPath clip;
        clip.addRoundedRect(band, 5, 5);
        p.save();
        p.setClipPath(clip);
        p.drawImage(band, img);
        p.restore();
    }
    // x labels
    const double xs = niceStep(m_x1 - m_x0, 7);
    p.setPen(th.muted);
    double last = NAN;
    for (double x = std::ceil(m_x0 / xs) * xs; x <= m_x1 + 1e-9; x += xs) last = x;
    for (double x = std::ceil(m_x0 / xs) * xs; x <= m_x1 + 1e-9; x += xs) {
        QString t = QString::number(x, 'g', 6);
        Qt::Alignment al = Qt::AlignHCenter | Qt::AlignTop;
        QRectF tr(X(x) - 40, band.bottom() + 6, 80, 18);
        if (x == last) {
            t += " nm";
            if (X(x) + 40 > width()) { tr = QRectF(width() - 90, band.bottom() + 6, 88, 18); al = Qt::AlignRight | Qt::AlignTop; }
        }
        p.drawText(tr, al, t);
    }

    // curves
    p.save();
    p.setClipRect(r.adjusted(-2, -2, 2, 2));
    auto curve = [&](const Spectrum& s, const QColor& c, double w) {
        if (m_points) {   // the measured values themselves
            const double rad = std::clamp(r.width() / std::max(1, s.size()) * 0.35, 1.1, 2.6) * std::max(1.0, w / 2);
            p.setPen(Qt::NoPen);
            p.setBrush(c);
            for (int i = 0; i < s.size(); ++i)
                if (std::isfinite(s.y[i])) p.drawEllipse(QPointF(X(s.x[i]), Y(s.y[i])), rad, rad);
            p.setBrush(Qt::NoBrush);
            return;
        }
        QPainterPath path;
        bool pen = false;
        for (int i = 0; i < s.size(); ++i) {
            if (!std::isfinite(s.y[i])) { pen = false; continue; }
            const QPointF q(X(s.x[i]), Y(s.y[i]));
            if (pen) path.lineTo(q); else path.moveTo(q);
            pen = true;
        }
        p.setPen(QPen(c, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);
    };
    if (heat) {
        updateHeat();
        if (!m_heat.isNull()) {
            const int n = m_heat.height();
            p.drawImage(QRectF(r.left(), Y(n), r.width(), Y(0) - Y(n)), m_heat);
        }
    } else if (!m_drawn.isEmpty()) {   // Stacked: back to front, each hiding what is behind it
        const QVector<QColor> cols = layerColours();
        const bool hide = m_stackStep != 0 || m_angle != 0;
        double base = INFINITY;
        for (const Spectrum* q : layers())
            for (double y : q->y) if (std::isfinite(y)) base = std::min(base, y);
        if (!std::isfinite(base)) base = 0;
        for (int k = m_drawn.size() - 1; k >= 0; --k) {
            const Spectrum& d = m_drawn[k];
            if (hide) {
                QPainterPath fill;
                bool open = false;
                double first = 0, lastX = 0;
                for (int i = 0; i < d.size(); ++i) {
                    if (!std::isfinite(d.y[i])) continue;
                    const QPointF q(X(d.x[i]), Y(d.y[i]));
                    if (open) fill.lineTo(q); else { fill.moveTo(q); first = q.x(); open = true; }
                    lastX = q.x();
                }
                if (open) {
                    const double yb = Y(base + k * m_stackStep);
                    fill.lineTo(lastX, yb);
                    fill.lineTo(first, yb);
                    fill.closeSubpath();
                    p.fillPath(fill, th.panel);
                }
            }
            curve(d, k < cols.size() ? cols[k] : th.faint, m_drawn.size() > 6 ? 1.2 : 1.6);
        }
    } else {
        curve(m_prev, th.faint, 1.5);
        for (int i = 0; i < m_overlay.size(); ++i)
            curve(m_overlay[i], i < m_overlayColours.size() ? m_overlayColours[i] : th.faint, 1.4);
        curve(m_main, m_mainColour.isValid() ? m_mainColour : th.accent, m_overlay.isEmpty() ? 2.5 : 2.2);
    }
    p.restore();
    if (heat && !m_heat.isNull()) {   // the colour scale
        const QRectF bar(r.right() + 14, r.top(), 12, r.height());
        QLinearGradient g(bar.bottomLeft(), bar.topLeft());
        for (int i = 0; i <= 8; ++i) g.setColorAt(i / 8.0, heatColour(i / 8.0));
        p.fillRect(bar, g);
        p.setPen(th.muted);
        const int dec = m_heatHi - m_heatLo < 0.1 ? 4 : 3;
        p.drawText(QRectF(bar.right() + 4, bar.top() - 2, 60, 18), Qt::AlignLeft | Qt::AlignTop, QString::number(m_heatHi, 'f', dec));
        p.drawText(QRectF(bar.right() + 4, bar.bottom() - 16, 60, 18), Qt::AlignLeft | Qt::AlignBottom, QString::number(m_heatLo, 'f', dec));
        p.setPen(th.faint);
        p.drawText(QRectF(bar.left() - 4, bar.top() - 26, 60, 20), Qt::AlignLeft | Qt::AlignVCenter,
                   m_main.ordinate == kPercentT ? percentLabel()
                   : m_main.meta.contains("unit") ? m_main.meta["unit"].toString().left(12) : QStringLiteral("A"));
    }
    for (int i = 0; i < m_markers.size(); ++i) {   // picked wavelengths
        if (m_markers[i] < m_x0 || m_markers[i] > m_x1) continue;
        const QColor c = i < m_markerColours.size() ? m_markerColours[i] : th.blue;
        p.setPen(QPen(c, 1.6));
        p.drawLine(QPointF(X(m_markers[i]), r.top()), QPointF(X(m_markers[i]), r.bottom()));
        p.setFont(Theme::mono(11, QFont::DemiBold));
        p.drawText(QPointF(X(m_markers[i]) + 4, r.bottom() - 6), QString::number(m_markers[i], 'g', 6));
        p.setFont(mono);
    }

    // λmax
    double lm, am;
    if (m_style == Overlay && m_lambdaMax && !m_main.isEmpty() && m_main.ordinate == kAbs && lambdaMax(m_main, &lm, &am)) {
        QPen dash(th.accent, 1, Qt::CustomDashLine);
        dash.setDashPattern({4, 4});
        p.setPen(dash);
        p.drawLine(QPointF(X(lm), r.top()), QPointF(X(lm), r.bottom()));
        // "λ" with a subscript "max", then the values
        const QFont big = Theme::mono(12, QFont::DemiBold), sub = Theme::mono(9, QFont::DemiBold);
        const QString rest = QStringLiteral(" %1 nm · A %2").arg(lm, 0, 'f', 1).arg(am, 0, 'f', 3);
        const int wl = QFontMetrics(big).horizontalAdvance("λ"), ws = QFontMetrics(sub).horizontalAdvance("max"),
                  wr = QFontMetrics(big).horizontalAdvance(rest);
        QRectF tag(X(lm) + 6, r.top() - 26, wl + ws + wr + 16, 22);
        if (tag.right() > width() - 4) tag.moveRight(X(lm) - 6);
        if (!plotRect().contains(m_mouse)) {   // the hover readout uses this strip
            p.setPen(Qt::NoPen);
            p.setBrush(th.panel2);
            p.drawRoundedRect(tag, 6, 6);
            p.setPen(th.accent);
            const double base = tag.center().y() + QFontMetrics(big).ascent() / 2.0 - 1;
            double x = tag.left() + 8;
            p.setFont(big);
            p.drawText(QPointF(x, base), "λ");
            x += wl;
            p.setFont(sub);
            p.drawText(QPointF(x, base + 3), "max");
            x += ws;
            p.setFont(big);
            p.drawText(QPointF(x, base), rest);
        }
        p.setFont(mono);
    }

    if (m_dragging) {
        QColor fill = th.accent;
        fill.setAlpha(40);
        p.setPen(QPen(th.accent, 1, Qt::DashLine));
        p.setBrush(fill);
        p.drawRect(QRectF(m_press, m_mouse).normalized().intersected(r));
        p.setBrush(Qt::NoBrush);
    }
    if (m_zoomX || m_zoomY) {
        p.setPen(th.faint);
        p.setFont(Theme::ui(11));
        p.drawText(QRectF(r.left() + 6, r.top() + 2, r.width(), 18), Qt::AlignLeft | Qt::AlignTop,
                   "Zoomed · double-click or 0 to show all");
        p.setFont(mono);
    }
    if (m_main.isEmpty()) {
        p.setPen(th.faint);
        p.setFont(Theme::ui(15));
        p.drawText(r, Qt::AlignCenter | Qt::TextWordWrap,
                   hidesRaw() ? QStringLiteral("No blank. Measure a blank first.")
                              : m_placeholder);
        return;
    }
    // value under the mouse (heat map: the spectrum's number and its value)
    if (heat && r.contains(m_mouse)) {
        const QVector<const Spectrum*> ls = layers();
        const int k = int(std::floor(fromPy(m_mouse.y())));
        const double x = fromPx(m_mouse.x());
        if (k >= 0 && k < ls.size()) {
            const double v = valueAt(*ls[k], x);
            p.setFont(Theme::mono(12));
            p.setPen(th.text);
            p.drawText(QRectF(r.left(), r.top() - 26, r.width(), 22), Qt::AlignRight | Qt::AlignVCenter,
                       QStringLiteral("#%1   %2 nm   %3").arg(k + 1).arg(x, 0, 'f', 1)
                           .arg(std::isfinite(v) ? QString::number(v, 'f', 3) + " " + m_main.ordinate : QStringLiteral("–")));
        }
        return;
    }
    if (m_style == Overlay && r.contains(m_mouse)) {
        const double x = fromPx(m_mouse.x());
        int best = -1;
        double bd = INFINITY;
        for (int i = 0; i < m_main.size(); ++i)
            if (std::abs(m_main.x[i] - x) < bd) { bd = std::abs(m_main.x[i] - x); best = i; }
        if (best >= 0 && std::isfinite(m_main.y[best])) {
            const QPointF q(X(m_main.x[best]), Y(m_main.y[best]));
            p.setPen(QPen(th.border2, 1));
            p.drawLine(QPointF(q.x(), r.top()), QPointF(q.x(), r.bottom()));
            p.setPen(QPen(th.accentHover, 2));
            p.setBrush(th.bg);
            p.drawEllipse(q, 4.5, 4.5);
            const QString t = QStringLiteral("%1 nm   %2 %3").arg(m_main.x[best], 0, 'f', 1)
                                  .arg(m_main.y[best], 0, 'f', m_main.ordinate == kRaw ? 5 : 3).arg(m_main.ordinate);
            p.setFont(Theme::mono(12));
            p.setPen(th.text);
            p.drawText(QRectF(r.left(), r.top() - 26, r.width(), 22), Qt::AlignRight | Qt::AlignVCenter, t);
        }
    }
}

void PlotWidget::mouseMoveEvent(QMouseEvent* e) {
    m_mouse = e->position();
    if (m_press.x() >= 0 && (e->buttons() & Qt::LeftButton) && (m_mouse - m_press).manhattanLength() > 8) {
        m_dragging = true;
        m_clickTimer->stop();
    }
    update();
}

double PlotWidget::fromPy(double py) const {
    const QRectF r = plotRect();
    return m_y0 + (r.bottom() - py) / r.height() * (m_y1 - m_y0);
}

void PlotWidget::setX(double a, double b) {
    if (b - a < 1.0) {   // not narrower than this
        const double c = (a + b) / 2;
        a = c - 1.0 / 2;
        b = c + 1.0 / 2;
    }
    if (b - a >= m_fx1 - m_fx0) { a = m_fx0; b = m_fx1; m_zoomX = false; }
    else {
        if (a < m_fx0) { b += m_fx0 - a; a = m_fx0; }
        if (b > m_fx1) { a -= b - m_fx1; b = m_fx1; }
        m_zoomX = true;
    }
    m_x0 = a;
    m_x1 = b;
}

void PlotWidget::zoomX(double xm, double f) {
    if ((m_x1 - m_x0) * f < 1.0) return;
    setX(xm - (xm - m_x0) * f, xm + (m_x1 - xm) * f);
    update();
}

void PlotWidget::showAll() {
    m_zoomX = m_zoomY = false;
    m_x0 = m_fx0; m_x1 = m_fx1; m_y0 = m_fy0; m_y1 = m_fy1;
    update();
}

void PlotWidget::keyPressEvent(QKeyEvent* e) {
    if (m_main.isEmpty()) return QWidget::keyPressEvent(e);
    const QRectF r = plotRect();
    const double xm = r.contains(m_mouse) ? fromPx(m_mouse.x()) : (m_x0 + m_x1) / 2;
    switch (e->key()) {
    case Qt::Key_Plus: case Qt::Key_Equal: zoomX(xm, 0.8); break;
    case Qt::Key_Minus: zoomX(xm, 1.25); break;
    case Qt::Key_0: showAll(); break;
    default: return QWidget::keyPressEvent(e);
    }
    e->accept();
}

bool PlotWidget::event(QEvent* e) {   // touchpad pinch zooms the x axis around the fingers
    if (e->type() == QEvent::NativeGesture) {
        auto* g = static_cast<QNativeGestureEvent*>(e);
        if (g->gestureType() == Qt::ZoomNativeGesture && !m_main.isEmpty()) {
            const QRectF r = plotRect();
            zoomX(fromPx(std::clamp(g->position().x(), r.left(), r.right())), 1.0 / (1.0 + g->value()));
            return true;
        }
    }
    return QWidget::event(e);
}

void PlotWidget::wheelEvent(QWheelEvent* e) {
    const double steps = e->angleDelta().y() / 120.0;
    if (steps == 0 || m_main.isEmpty()) return;
    const double f = std::pow(0.8, steps);   // wheel forward: zoom in
    const QRectF r = plotRect();
    if (e->modifiers() & Qt::ControlModifier) {   // wavelength axis, around the mouse
        const double xm = fromPx(std::clamp(e->position().x(), r.left(), r.right()));
        if ((m_x1 - m_x0) * f < 1.0) return;
        setX(xm - (xm - m_x0) * f, xm + (m_x1 - xm) * f);
    } else {   // y axis: stretched about y = 0, which stays where it is
        if ((m_y1 - m_y0) * f < 1e-4) return;
        m_y0 *= f;
        m_y1 *= f;
        m_zoomY = true;
    }
    e->accept();
    update();
}

void PlotWidget::mouseDoubleClickEvent(QMouseEvent*) {
    m_clickTimer->stop();
    m_dragging = false;
    m_press = {-1, -1};
    showAll();
}

void PlotWidget::leaveEvent(QEvent*) {
    m_mouse = {-1, -1};
    update();
}
