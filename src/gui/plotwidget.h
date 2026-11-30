#pragma once
// A simple spectrum plot (QPainter): the current spectrum, optionally a second one in grey (background), axes with
// ticks, and the value under the mouse.
#include "core/spectrum.h"

#include <QWidget>

class PlotWidget : public QWidget {
    Q_OBJECT
public:
    explicit PlotWidget(QWidget* parent = nullptr);
    void setSpectra(const uvvis::Spectrum& main, const uvvis::Spectrum& second = {});
    QSize sizeHint() const override { return {700, 420}; }

protected:
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    QRectF plotRect() const;
    uvvis::Spectrum m_main, m_second;
    double m_x0 = 190, m_x1 = 900, m_y0 = 0, m_y1 = 1;
    QPointF m_mouse{-1, -1};
};
