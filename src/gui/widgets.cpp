#include "gui/widgets.h"

#include "gui/theme.h"

#include <functional>
#include <QIcon>

#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>
#include <QPixmap>
#include <QPainterPath>
#include <QWidget>
#include <cmath>

void LogoMark::paintEvent(QPaintEvent*) {
    // the program icon (spectra through an isosbestic point), the small-size drawing with heavier lines
    static const QPixmap pm(":/icon-small.png");
    QPainter p(this);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawPixmap(rect(), pm);
}

void Dot::setColor(const QColor& c) {
    m_c = c;
    update();
}

void Dot::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(m_c);
    p.drawEllipse(QRectF(0.5, 0.5, 9, 9));
}

void ClickFrame::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton && rect().contains(e->position().toPoint())) emit clicked();
    QFrame::mouseReleaseEvent(e);
}

// ---------------------------------------------------------------- flow layout

FlowLayout::FlowLayout(QWidget* parent, int h, int v) : QLayout(parent), m_h(h), m_v(v) {}

FlowLayout::~FlowLayout() {
    while (QLayoutItem* i = takeAt(0)) delete i;
}

void FlowLayout::addItem(QLayoutItem* item) { m_items.append(item); }

QSize FlowLayout::minimumSize() const {
    QSize s;
    for (QLayoutItem* i : m_items) s = s.expandedTo(i->minimumSize());
    const QMargins m = contentsMargins();
    return s + QSize(m.left() + m.right(), m.top() + m.bottom());
}

void FlowLayout::setGeometry(const QRect& r) {
    QLayout::setGeometry(r);
    doLayout(r, false);
}

int FlowLayout::doLayout(const QRect& rect, bool testOnly) const {
    const QMargins m = contentsMargins();
    const QRect r = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
    // build lines
    struct Line { QList<QLayoutItem*> items; int height = 0; };
    QList<Line> lines(1);
    int x = 0;
    for (QLayoutItem* it : m_items) {
        if (it->widget() && it->widget()->isHidden()) continue;
        const QSize s = it->sizeHint();
        const bool push = it->widget() && it->widget()->objectName() == "push";
        const int w = push ? 0 : s.width();
        if (x > 0 && x + w > r.width()) {
            lines.append(Line());
            x = 0;
        }
        lines.last().items.append(it);
        lines.last().height = std::max(lines.last().height, push ? 0 : s.height());
        x += w + (push ? 0 : m_h);
    }
    int y = r.y();
    for (const Line& l : lines) {
        // a push item: the items after it go to the right end of the line
        int pushAt = -1, tailWidth = 0;
        for (int i = 0; i < l.items.size(); ++i) {
            QWidget* w = l.items[i]->widget();
            if (w && w->objectName() == "push") pushAt = i;
            else if (pushAt >= 0) tailWidth += l.items[i]->sizeHint().width() + (tailWidth ? m_h / 3 : 0);
        }
        int xx = r.x();
        for (int i = 0; i < l.items.size(); ++i) {
            QLayoutItem* it = l.items[i];
            if (i == pushAt) {
                xx = std::max(xx, r.right() - tailWidth + 1);
                continue;
            }
            const QSize s = it->sizeHint();
            if (!testOnly) it->setGeometry(QRect(QPoint(xx, y + (l.height - s.height()) / 2), s));
            xx += s.width() + (pushAt >= 0 && i > pushAt ? m_h / 3 : m_h);
        }
        y += l.height + m_v;
    }
    return y - m_v - r.y() + m.top() + m.bottom();
}

// ---------------------------------------------------------------- A(t)

SeriesPlot::SeriesPlot(QWidget* parent) : QWidget(parent) {
    setMinimumSize(300, 150);   // fits a 1229 x 660 window (1536 x 864 at 125 %)
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void SeriesPlot::setData(const QVector<double>& t, const QVector<QVector<double>>& v, const QStringList& labels,
                         double plannedS, const QVector<QColor>& colours) {
    m_colours = colours;
    m_t = t;
    m_v = v;
    m_labels = labels;
    m_planned = plannedS;
    m_samples = false;
    update();
}

void SeriesPlot::setSamples(const QStringList& names, const QVector<double>& a, const QVector<double>& sd,
                            const QString& xLabel, const QString& yLabel) {
    m_samples = true;
    m_xLabel = xLabel;
    m_yLabel = yLabel;
    m_names = names;
    m_a = a;
    m_sd = sd;
    update();
}

static double nice(double range, int target) {
    const double raw = range / std::max(1, target);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0})
        if (raw <= m * mag) return m * mag;
    return 10 * mag;
}

void SeriesPlot::paintSamples(QPainter& p) {
    const Theme& th = Theme::current();
    const QRectF r(60, 12, width() - 76, height() - 12 - 46);
    const int n = m_a.size();
    double y0 = INFINITY, y1 = -INFINITY;
    for (int i = 0; i < n; ++i) {
        if (!std::isfinite(m_a[i])) continue;
        const double e = std::isfinite(m_sd.value(i, NAN)) ? m_sd[i] : 0;
        y0 = std::min(y0, m_a[i] - e);
        y1 = std::max(y1, m_a[i] + e);
    }
    if (!std::isfinite(y0)) { y0 = 0; y1 = 1; }
    y0 = std::min(y0, 0.0);
    if (y1 - y0 < 1e-3) y1 = y0 + 0.1;
    y1 += (y1 - y0) * 0.1;
    auto X = [&](int i) { return r.left() + (i + 0.5) / std::max(1, n) * r.width(); };
    auto Y = [&](double y) { return r.bottom() - (y - y0) / (y1 - y0) * r.height(); };
    p.setFont(Theme::mono(12));
    const double ys = nice(y1 - y0, 4);
    for (double y = std::ceil(y0 / ys) * ys; y <= y1 + 1e-12; y += ys) {
        p.setPen(QPen(th.border, 1));
        p.drawLine(QPointF(r.left(), Y(y)), QPointF(r.right(), Y(y)));
        p.setPen(th.muted);
        p.drawText(QRectF(0, Y(y) - 9, r.left() - 10, 18), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(std::abs(y) < ys * 1e-6 ? 0.0 : y, 'g', 3));
    }
    const int every = std::max(1, int(std::ceil(n / std::max(1.0, r.width() / 40))));
    for (int i = 0; i < n; i += every) {
        p.setPen(th.muted);
        p.drawText(QRectF(X(i) - 30, r.bottom() + 6, 60, 18), Qt::AlignHCenter | Qt::AlignTop, QString::number(i + 1));
    }
    p.setPen(th.muted);
    p.drawText(QRectF(r.left(), r.bottom() + 24, r.width(), 18), Qt::AlignHCenter | Qt::AlignTop, m_xLabel);
    p.save();
    p.translate(14, r.center().y());
    p.rotate(-90);
    p.drawText(QRectF(-100, -9, 200, 18), Qt::AlignCenter, m_yLabel);
    p.restore();
    const QColor c = th.series(0);
    for (int i = 0; i < n; ++i) {
        if (!std::isfinite(m_a[i])) continue;
        const double e = std::isfinite(m_sd.value(i, NAN)) ? m_sd[i] : 0;
        p.setPen(QPen(c, 1.5));
        if (e > 0) {
            p.drawLine(QPointF(X(i), Y(m_a[i] - e)), QPointF(X(i), Y(m_a[i] + e)));
            p.drawLine(QPointF(X(i) - 5, Y(m_a[i] - e)), QPointF(X(i) + 5, Y(m_a[i] - e)));
            p.drawLine(QPointF(X(i) - 5, Y(m_a[i] + e)), QPointF(X(i) + 5, Y(m_a[i] + e)));
        }
        p.setBrush(c);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(X(i), Y(m_a[i])), 4.5, 4.5);
        p.setBrush(Qt::NoBrush);
    }
    if (n == 0) {
        p.setPen(th.faint);
        p.setFont(Theme::ui(15));
        p.drawText(r, Qt::AlignCenter, "A per sample");
    }
}

void SeriesPlot::paintEvent(QPaintEvent*) {
    const Theme& th = Theme::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (m_samples) return paintSamples(p);
    const QRectF r(60, 12, width() - 72, height() - 12 - 46);
    double tmax = std::max(m_planned, m_t.isEmpty() ? 1.0 : m_t.last());
    if (tmax <= 0) tmax = 1;
    const bool hours = tmax > 3 * 3600, minutes = !hours && tmax > 180;
    const double scale = hours ? 3600 : minutes ? 60 : 1;
    double y0 = INFINITY, y1 = -INFINITY;
    for (const auto& row : m_v)
        for (double v : row)
            if (std::isfinite(v)) { y0 = std::min(y0, v); y1 = std::max(y1, v); }
    if (!std::isfinite(y0)) { y0 = 0; y1 = 1; }
    if (y1 - y0 < 1e-3) { y0 -= 0.05; y1 += 0.05; }
    const double pad = (y1 - y0) * 0.1;
    y0 -= pad;
    y1 += pad;
    auto X = [&](double t) { return r.left() + t / tmax * r.width(); };
    auto Y = [&](double y) { return r.bottom() - (y - y0) / (y1 - y0) * r.height(); };
    p.setFont(Theme::mono(12));
    const double ys = nice(y1 - y0, 4);
    for (double y = std::ceil(y0 / ys) * ys; y <= y1 + 1e-12; y += ys) {
        p.setPen(QPen(th.border, 1));
        p.drawLine(QPointF(r.left(), Y(y)), QPointF(r.right(), Y(y)));
        p.setPen(th.muted);
        p.drawText(QRectF(0, Y(y) - 9, r.left() - 10, 18), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(std::abs(y) < ys * 1e-6 ? 0.0 : y, 'g', 3));
    }
    const double xs = nice(tmax / scale, 6);
    for (double x = 0; x <= tmax / scale + 1e-9; x += xs) {
        p.setPen(th.muted);
        const QString t = QString::number(x, 'g', 4);
        QRectF tr(X(x * scale) - 40, r.bottom() + 8, 80, 18);
        Qt::Alignment al = Qt::AlignHCenter | Qt::AlignTop;
        if (tr.right() > width()) { tr.moveRight(width() - 2); al = Qt::AlignRight | Qt::AlignTop; }
        p.drawText(tr, al, t);
    }
    p.setPen(th.muted);
    p.drawText(QRectF(r.left(), r.bottom() + 24, r.width(), 18), Qt::AlignHCenter | Qt::AlignTop,
               hours ? QStringLiteral("Time (h)") : minutes ? QStringLiteral("Time (min)") : QStringLiteral("Time (s)"));
    p.save();
    p.translate(14, r.center().y());
    p.rotate(-90);
    p.drawText(QRectF(-40, -9, 80, 18), Qt::AlignCenter, "A");
    p.restore();
    const int ns = m_labels.size();
    for (int k = 0; k < ns; ++k) {
        QPainterPath path;
        bool pen = false;
        for (int i = 0; i < m_t.size() && i < m_v.size(); ++i) {
            const double v = k < m_v[i].size() ? m_v[i][k] : NAN;
            if (!std::isfinite(v)) { pen = false; continue; }
            const QPointF q(X(m_t[i]), Y(v));
            if (pen) path.lineTo(q); else path.moveTo(q);
            pen = true;
        }
        const QColor col = k < m_colours.size() ? m_colours[k] : th.series(k);
        if (m_dots) {   // one point per measured value
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            const double r = m_t.size() > 300 ? 1.8 : m_t.size() > 60 ? 2.8 : 4.0;   // many readings: smaller points
            for (int i = 0; i < m_t.size() && i < m_v.size(); ++i) {
                const double v = k < m_v[i].size() ? m_v[i][k] : NAN;
                if (std::isfinite(v)) p.drawEllipse(QPointF(X(m_t[i]), Y(v)), r, r);
            }
            p.setBrush(Qt::NoBrush);
            continue;
        }
        p.setPen(QPen(col, 2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);
        if (!m_t.isEmpty() && !m_v.isEmpty() && k < m_v.last().size() && std::isfinite(m_v.last()[k])) {
            p.setBrush(k < m_colours.size() ? m_colours[k] : th.series(k));
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(X(m_t.last()), Y(m_v.last()[k])), 3.5, 3.5);
            p.setBrush(Qt::NoBrush);
        }
    }
    if (m_t.isEmpty()) {
        p.setPen(th.faint);
        p.setFont(Theme::ui(15));
        p.drawText(r, Qt::AlignCenter, "A(t) appears here as the points come in");
    }
}

// ---------------------------------------------------------------- calibration plot

CalibrationPlot::CalibrationPlot(QWidget* parent) : QWidget(parent) {
    setMinimumSize(300, 130);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void CalibrationPlot::setData(const QVector<Point>& standards, const QVector<Point>& unknowns, double slope,
                              double intercept, bool fitOk, const QString& unit, double nm) {
    m_std = standards;
    m_unk = unknowns;
    m_slope = slope;
    m_intercept = intercept;
    m_fit = fitOk;
    m_unit = unit;
    m_nm = nm;
    update();
}

static double niceCal(double range, int target) {
    const double raw = range / std::max(1, target);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0})
        if (raw <= m * mag) return m * mag;
    return 10 * mag;
}

void CalibrationPlot::paintEvent(QPaintEvent*) {
    const Theme& th = Theme::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    // a residuals strip under the fit (same concentration axis) once the line has a standard to spare
    int used = 0;
    for (const Point& q : m_std) used += q.use;
    const bool resid = m_fit && used >= 3 && height() > 330;
    const double rh = resid ? std::min(120.0, height() * 0.26) : 0;
    const QRectF r(58, 24, width() - 78, height() - 24 - 48 - (resid ? rh + 28 : 0));
    double cmax = 0, amax = 0;
    for (const Point& q : m_std) { cmax = std::max(cmax, q.c); amax = std::max(amax, q.a); }
    for (const Point& q : m_unk) {
        amax = std::max(amax, q.a);
        if (std::isfinite(q.c)) cmax = std::max(cmax, q.c);
    }
    if (m_std.isEmpty() && m_unk.isEmpty()) {
        p.setPen(th.faint);
        p.setFont(Theme::ui(15));
        p.drawText(rect(), Qt::AlignCenter,
                   std::isfinite(m_nm) ? QStringLiteral("Type the concentrations, then Measure standard.")
                                       : QStringLiteral("Set the wavelength."));
        return;
    }
    cmax = cmax > 0 ? cmax * 1.1 : 1;
    amax = amax > 0 ? amax * 1.1 : 1;
    auto X = [&](double c) { return r.left() + c / cmax * r.width(); };
    auto Y = [&](double a) { return r.bottom() - a / amax * r.height(); };
    p.setFont(Theme::mono(12));
    const double ys = niceCal(amax, 5), xs = niceCal(cmax, 6);
    for (double a = 0; a <= amax + 1e-12; a += ys) {
        p.setPen(QPen(th.border, 1));
        p.drawLine(QPointF(r.left(), Y(a)), QPointF(r.right(), Y(a)));
        p.setPen(th.muted);
        p.drawText(QRectF(0, Y(a) - 9, r.left() - 8, 18), Qt::AlignRight | Qt::AlignVCenter, QString::number(a, 'g', 3));
    }
    for (double c = 0; c <= cmax + 1e-12; c += xs)
        p.drawText(QRectF(X(c) - 40, r.bottom() + 6, 80, 18), Qt::AlignHCenter | Qt::AlignTop, QString::number(c, 'g', 4));
    p.setPen(th.faint);
    p.setFont(Theme::ui(12));
    p.drawText(QRectF(r.left(), height() - 24, r.width(), 18), Qt::AlignHCenter | Qt::AlignTop,
               QStringLiteral("concentration (%1)").arg(m_unit));
    if (resid) {   // residual A - fit against concentration
        const QRectF rr(r.left(), r.bottom() + 28, r.width(), rh);
        double emax = 0;
        for (const Point& q : m_std) emax = std::max(emax, std::abs(q.a - (m_slope * q.c + m_intercept)));
        emax = emax > 0 ? emax * 1.2 : 1e-3;
        auto RY = [&](double e) { return rr.center().y() - e / emax * rr.height() / 2; };
        p.setPen(QPen(th.border, 1));
        p.drawRect(rr);
        p.setPen(QPen(th.accent, 1.5));
        p.drawLine(QPointF(rr.left(), RY(0)), QPointF(rr.right(), RY(0)));
        p.setFont(Theme::mono(11));
        p.setPen(th.muted);
        for (double e : {-emax / 1.2, emax / 1.2})
            p.drawText(QRectF(0, RY(e) - 9, r.left() - 8, 18), Qt::AlignRight | Qt::AlignVCenter, QString::number(e, 'g', 2));
        p.setFont(Theme::ui(12));
        p.setPen(th.faint);
        p.drawText(QRectF(rr.left() + 6, rr.top() + 2, 200, 16), Qt::AlignLeft | Qt::AlignTop, QStringLiteral("residual (A)"));
        for (const Point& q : m_std) {
            p.setPen(QPen(th.text, 1.6));
            p.setBrush(q.use ? th.text : Qt::transparent);
            p.drawEllipse(QPointF(X(q.c), RY(q.a - (m_slope * q.c + m_intercept))), 4, 4);
        }
        p.setBrush(Qt::NoBrush);
    }
    p.drawText(QRectF(0, 2, r.left() + 200, 18), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("A at %1 nm").arg(m_nm, 0, 'g', 6));
    p.setFont(Theme::mono(12));
    if (m_fit) {   // the line over the shown range
        QPen pen(th.accent, 2);
        p.setPen(pen);
        p.save();
        p.setClipRect(r);
        p.drawLine(QPointF(X(0), Y(m_intercept)), QPointF(X(cmax), Y(m_slope * cmax + m_intercept)));
        p.restore();
    }
    for (const Point& q : m_std) {
        p.setPen(QPen(th.text, 1.8));
        p.setBrush(q.use ? th.text : Qt::transparent);
        p.drawEllipse(QPointF(X(q.c), Y(q.a)), 5, 5);
    }
    for (int i = 0; i < m_unk.size(); ++i) {
        const Point& q = m_unk[i];
        if (!std::isfinite(q.c)) continue;
        const QColor c = th.series(1);
        p.setPen(QPen(c, 1, Qt::DashLine));
        p.drawLine(QPointF(r.left(), Y(q.a)), QPointF(X(q.c), Y(q.a)));
        p.drawLine(QPointF(X(q.c), Y(q.a)), QPointF(X(q.c), r.bottom()));
        p.setPen(QPen(c, 2));
        p.setBrush(th.bg);
        QPolygonF dia{QPointF(X(q.c), Y(q.a) - 6), QPointF(X(q.c) + 6, Y(q.a)), QPointF(X(q.c), Y(q.a) + 6), QPointF(X(q.c) - 6, Y(q.a))};
        p.drawPolygon(dia);
        p.setPen(c);
        p.drawText(QPointF(X(q.c) + 9, Y(q.a) - 8), QStringLiteral("%1: %2 %3").arg(q.name).arg(q.c, 0, 'g', 4).arg(m_unit));
    }
}

static QIcon drawn(const QColor& c, const std::function<void(QPainter&)>& draw) {
    QPixmap pm(64, 64);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(c, 5.5, Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    draw(p);
    p.end();
    return QIcon(pm);
}

QIcon personIcon(const QColor& c) {
    return drawn(c, [c](QPainter& p) {
        p.setPen(Qt::NoPen);
        p.setBrush(c);
        p.drawEllipse(QRectF(21, 8, 22, 22));
        QPainterPath body;
        body.moveTo(10, 58);
        body.cubicTo(10, 38, 54, 38, 54, 58);
        body.closeSubpath();
        p.drawPath(body);
    });
}

QIcon searchIcon(const QColor& c) {
    return drawn(c, [](QPainter& p) {
        p.drawEllipse(QRectF(10, 10, 32, 32));
        p.drawLine(QPointF(38, 38), QPointF(54, 54));
    });
}

