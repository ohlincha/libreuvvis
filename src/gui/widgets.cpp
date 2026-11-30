#include "gui/widgets.h"

#include "gui/theme.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWidget>
#include <cmath>

void LogoMark::paintEvent(QPaintEvent*) {
    const Theme& t = Theme::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath path(QPointF(3, 20));
    path.cubicTo(QPointF(8, 20), QPointF(9, 6), QPointF(14, 6));
    path.cubicTo(QPointF(19, 6), QPointF(20, 20), QPointF(25, 20));
    p.setPen(QPen(t.accent, 2.4, Qt::SolidLine, Qt::RoundCap));
    p.drawPath(path);
    p.setPen(QPen(t.faint, 1.5));
    p.drawLine(QPointF(3, 24), QPointF(25, 24));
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
    setMinimumSize(360, 220);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void SeriesPlot::setData(const QVector<double>& t, const QVector<QVector<double>>& v, const QStringList& labels,
                         double plannedS) {
    m_t = t;
    m_v = v;
    m_labels = labels;
    m_planned = plannedS;
    update();
}

static double nice(double range, int target) {
    const double raw = range / std::max(1, target);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0})
        if (raw <= m * mag) return m * mag;
    return 10 * mag;
}

void SeriesPlot::paintEvent(QPaintEvent*) {
    const Theme& th = Theme::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r(52, 12, width() - 64, height() - 12 - 30);
    double tmax = std::max(m_planned, m_t.isEmpty() ? 1.0 : m_t.last());
    if (tmax <= 0) tmax = 1;
    const bool minutes = tmax > 180;
    const double scale = minutes ? 60 : 1;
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
    double last = 0;
    for (double x = 0; x <= tmax / scale + 1e-9; x += xs) last = x;
    for (double x = 0; x <= tmax / scale + 1e-9; x += xs) {
        p.setPen(th.muted);
        QString t = QString::number(x, 'g', 4);
        if (x == last) t += minutes ? " min" : " s";
        QRectF tr(X(x * scale) - 40, r.bottom() + 8, 80, 18);
        Qt::Alignment al = Qt::AlignHCenter | Qt::AlignTop;
        if (tr.right() > width()) { tr.moveRight(width() - 2); al = Qt::AlignRight | Qt::AlignTop; }
        p.drawText(tr, al, t);
    }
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
        p.setPen(QPen(th.series(k), 2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);
        if (!m_t.isEmpty() && !m_v.isEmpty() && k < m_v.last().size() && std::isfinite(m_v.last()[k])) {
            p.setBrush(th.series(k));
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
