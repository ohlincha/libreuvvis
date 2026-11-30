#include "gui/plotwidget.h"

#include "core/datastore.h"
#include "gui/theme.h"

#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <cmath>

using namespace uvvis;

PlotWidget::PlotWidget(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setMinimumSize(360, 240);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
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
    m_main = main;
    m_prev = prev;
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
    take(m_main, true);
    // the previous spectrum is shown only if it has the same ordinate
    if (m_prev.ordinate != m_main.ordinate) m_prev = {};
    take(m_prev, m_main.isEmpty());
    if (std::isfinite(x0) && x1 > x0) {
        // keep the whole scan range on the axis while a scan fills in
        const double a = m_main.meta.value("start_nm").toDouble(x1), b = m_main.meta.value("end_nm").toDouble(x0);
        m_x0 = std::min({x0, a, b});
        m_x1 = std::max({x1, a, b});
    }
    if (std::isfinite(y0)) {
        if (y1 - y0 < 1e-6) { y0 -= 0.05; y1 += 0.05; }
        const double pad = (y1 - y0) * 0.08;
        m_y0 = m_main.ordinate == kAbs && y0 >= 0 && y0 < (y1 - y0) * 0.2 ? std::min(0.0, y0) : y0 - pad;
        m_y1 = y1 + pad;
    }
    update();
}

QRectF PlotWidget::plotRect() const { return QRectF(52, 30, width() - 64, height() - 30 - 46); }

void PlotWidget::paintEvent(QPaintEvent*) {
    const Theme& th = Theme::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = plotRect();
    auto X = [&](double x) { return r.left() + (x - m_x0) / (m_x1 - m_x0) * r.width(); };
    auto Y = [&](double y) { return r.bottom() - (y - m_y0) / (m_y1 - m_y0) * r.height(); };
    const QFont mono = Theme::mono(12);
    p.setFont(mono);

    // horizontal grid and y labels
    const double ys = niceStep(m_y1 - m_y0, 5);
    for (double y = std::ceil(m_y0 / ys) * ys; y <= m_y1 + 1e-12; y += ys) {
        p.setPen(QPen(th.border, 1));
        p.drawLine(QPointF(r.left(), Y(y)), QPointF(r.right(), Y(y)));
        p.setPen(th.muted);
        p.drawText(QRectF(0, Y(y) - 9, r.left() - 10, 18), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(std::abs(y) < ys * 1e-6 ? 0.0 : y, 'g', 3));
    }
    // y axis label
    p.save();
    p.setPen(th.faint);
    p.setFont(Theme::ui(12));
    const QString yl = m_main.ordinate == kAbs ? "A" : m_main.ordinate == kPercentT ? "%T" : m_main.isEmpty() ? "A" : "raw";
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
    curve(m_prev, th.faint, 1.5);
    curve(m_main, th.accent, 2.5);
    p.restore();

    // λmax
    double lm, am;
    if (m_lambdaMax && !m_main.isEmpty() && m_main.ordinate == kAbs && lambdaMax(m_main, &lm, &am)) {
        QPen dash(th.accent, 1, Qt::CustomDashLine);
        dash.setDashPattern({4, 4});
        p.setPen(dash);
        p.drawLine(QPointF(X(lm), r.top()), QPointF(X(lm), r.bottom()));
        const QString t = QStringLiteral("λmax %1 nm").arg(lm, 0, 'f', 1);
        p.setFont(Theme::mono(12, QFont::DemiBold));
        const int w = p.fontMetrics().horizontalAdvance(t) + 16;
        QRectF tag(X(lm) + 6, r.top() - 26, w, 22);
        if (tag.right() > width() - 4) tag.moveRight(X(lm) - 6);
        p.setPen(Qt::NoPen);
        p.setBrush(th.panel2);
        p.drawRoundedRect(tag, 6, 6);
        p.setPen(th.accent);
        p.drawText(tag, Qt::AlignCenter, t);
        p.setFont(mono);
    }

    if (m_main.isEmpty()) {
        p.setPen(th.faint);
        p.setFont(Theme::ui(15));
        p.drawText(r, Qt::AlignCenter, m_placeholder);
        return;
    }
    // value under the mouse
    if (r.contains(m_mouse)) {
        const double x = m_x0 + (m_mouse.x() - r.left()) / r.width() * (m_x1 - m_x0);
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
    update();
}

void PlotWidget::leaveEvent(QEvent*) {
    m_mouse = {-1, -1};
    update();
}
