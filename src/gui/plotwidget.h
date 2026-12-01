#pragma once
// The spectrum plot (QPainter): the current spectrum in amber, the previous one faint grey, a dashed λmax marker
// with a readout, horizontal grid lines, and the visible spectrum (380–750 nm) as a colour band under the
// wavelength axis. The value under the mouse is shown at the top right.
// Zoom: Ctrl + wheel zooms the wavelength axis around the mouse; the wheel alone stretches the y axis with y = 0
// kept in place; a double-click (or a new measurement) shows everything again.
#include "core/spectrum.h"

#include <QWidget>

class PlotWidget : public QWidget {
    Q_OBJECT
public:
    explicit PlotWidget(QWidget* parent = nullptr);
    void setSpectra(const uvvis::Spectrum& main, const uvvis::Spectrum& previous = {});
    void setPlaceholder(const QString& text);
    void setShowLambdaMax(bool on);
    QSize sizeHint() const override { return {900, 400}; }
    static QColor wavelengthColor(double nm);   // the colour of light at nm (black outside 380–750)

protected:
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;

private:
    QRectF plotRect() const;
    uvvis::Spectrum m_main, m_prev;
    double m_x0 = 200, m_x1 = 800, m_y0 = 0, m_y1 = 1;      // shown
    double m_fx0 = 200, m_fx1 = 800, m_fy0 = 0, m_fy1 = 1;  // everything
    bool m_zoomX = false, m_zoomY = false;
    QPointF m_mouse{-1, -1};
    QString m_placeholder = "No spectrum yet. Connect, then press Measure.";
    bool m_lambdaMax = true;
};
