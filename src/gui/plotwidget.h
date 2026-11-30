#pragma once
// The spectrum plot (QPainter): the current spectrum in amber, the previous one faint grey, a dashed λmax marker
// with a readout, horizontal grid lines, and the visible spectrum (380–750 nm) as a colour band under the
// wavelength axis. The value under the mouse is shown at the top right.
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

private:
    QRectF plotRect() const;
    uvvis::Spectrum m_main, m_prev;
    double m_x0 = 200, m_x1 = 800, m_y0 = 0, m_y1 = 1;
    QPointF m_mouse{-1, -1};
    QString m_placeholder = "No spectrum yet. Connect, then press Measure.";
    bool m_lambdaMax = true;
};
