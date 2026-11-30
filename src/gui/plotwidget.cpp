#include "gui/plotwidget.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <cmath>

using namespace uvvis;

PlotWidget::PlotWidget(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setMinimumSize(400, 260);
    setAutoFillBackground(true);
}

static double niceStep(double range, int target) {
    const double raw = range / std::max(1, target);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0})
        if (raw <= m * mag) return m * mag;
    return 10 * mag;
}

void PlotWidget::setSpectra(const Spectrum& main, const Spectrum& second) {
    m_main = main;
    m_second = second;
    double x0 = INFINITY, x1 = -INFINITY, y0 = INFINITY, y1 = -INFINITY;
    for (const Spectrum* s : {&m_main, &m_second})
        for (int i = 0; i < s->size(); ++i) {
            if (!std::isfinite(s->y[i])) continue;
            x0 = std::min(x0, s->x[i]);
            x1 = std::max(x1, s->x[i]);
            y0 = std::min(y0, s->y[i]);
            y1 = std::max(y1, s->y[i]);
        }
    if (std::isfinite(x0) && x1 > x0) {
        // keep the full scan range on the axis while a scan fills in
        const double a = m_main.meta.value("start_nm").toDouble(x1), b = m_main.meta.value("end_nm").toDouble(x0);
        m_x0 = std::min({x0, a, b});
        m_x1 = std::max({x1, a, b});
    }
    if (std::isfinite(y0)) {
        if (y1 - y0 < 1e-6) { y0 -= 0.05; y1 += 0.05; }
        const double pad = (y1 - y0) * 0.06;
        m_y0 = y0 - pad;
        m_y1 = y1 + pad;
    }
    update();
}

QRectF PlotWidget::plotRect() const { return QRectF(70, 16, width() - 90, height() - 60); }

void PlotWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette pal = palette();
    p.fillRect(rect(), pal.base());
    const QRectF r = plotRect();
    auto X = [&](double x) { return r.left() + (x - m_x0) / (m_x1 - m_x0) * r.width(); };
    auto Y = [&](double y) { return r.bottom() - (y - m_y0) / (m_y1 - m_y0) * r.height(); };
    // grid and ticks
    QPen grid(pal.color(QPalette::Mid));
    grid.setStyle(Qt::DotLine);
    p.setFont(font());
    const double xs = niceStep(m_x1 - m_x0, 8), ys = niceStep(m_y1 - m_y0, 6);
    for (double x = std::ceil(m_x0 / xs) * xs; x <= m_x1 + 1e-9; x += xs) {
        p.setPen(grid);
        p.drawLine(QPointF(X(x), r.top()), QPointF(X(x), r.bottom()));
        p.setPen(pal.color(QPalette::Text));
        p.drawText(QRectF(X(x) - 40, r.bottom() + 4, 80, 18), Qt::AlignCenter, QString::number(x, 'g', 6));
    }
    for (double y = std::ceil(m_y0 / ys) * ys; y <= m_y1 + 1e-12; y += ys) {
        p.setPen(grid);
        p.drawLine(QPointF(r.left(), Y(y)), QPointF(r.right(), Y(y)));
        p.setPen(pal.color(QPalette::Text));
        p.drawText(QRectF(0, Y(y) - 9, r.left() - 6, 18), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(std::abs(y) < ys * 1e-6 ? 0.0 : y, 'g', 4));
    }
    p.setPen(pal.color(QPalette::Text));
    p.drawRect(r);
    p.drawText(QRectF(r.left(), height() - 22, r.width(), 20), Qt::AlignCenter, "Wavelength (nm)");
    p.save();
    p.translate(14, r.center().y());
    p.rotate(-90);
    const QString yl = m_main.ordinate == kAbs ? "Absorbance" : m_main.ordinate == kPercentT ? "Transmittance (%)" : "Signal (raw)";
    p.drawText(QRectF(-100, -10, 200, 20), Qt::AlignCenter, yl);
    p.restore();
    // curves
    p.setClipRect(r);
    auto curve = [&](const Spectrum& s, const QColor& c, double w) {
        QPainterPath path;
        bool pen = false;
        for (int i = 0; i < s.size(); ++i) {
            if (!std::isfinite(s.y[i])) { pen = false; continue; }
            const QPointF q(X(s.x[i]), Y(s.y[i]));
            if (pen) path.lineTo(q); else path.moveTo(q);
            pen = true;
        }
        p.setPen(QPen(c, w));
        p.drawPath(path);
    };
    curve(m_second, QColor(150, 150, 150), 1.0);
    curve(m_main, QColor(20, 90, 200), 1.6);
    p.setClipping(false);
    if (m_main.isEmpty()) {
        p.setPen(pal.color(QPalette::PlaceholderText));
        p.drawText(r, Qt::AlignCenter, "No spectrum yet: connect and scan, or open a file (.SPC, .csv)");
    }
    // value under the mouse
    if (r.contains(m_mouse) && !m_main.isEmpty()) {
        const double x = m_x0 + (m_mouse.x() - r.left()) / r.width() * (m_x1 - m_x0);
        int best = -1;
        double bd = INFINITY;
        for (int i = 0; i < m_main.size(); ++i)
            if (std::abs(m_main.x[i] - x) < bd) { bd = std::abs(m_main.x[i] - x); best = i; }
        if (best >= 0 && std::isfinite(m_main.y[best])) {
            const QPointF q(X(m_main.x[best]), Y(m_main.y[best]));
            p.setPen(QPen(QColor(200, 60, 40), 1));
            p.drawEllipse(q, 4, 4);
            const QString t = QStringLiteral("%1 nm   %2 %3").arg(m_main.x[best], 0, 'f', 2)
                                  .arg(m_main.y[best], 0, 'g', 5).arg(m_main.ordinate);
            p.setPen(pal.color(QPalette::Text));
            p.drawText(QRectF(r.left() + 8, r.top() + 4, r.width() - 16, 18), Qt::AlignRight, t);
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
