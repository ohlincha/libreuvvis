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
    void setPercentT(bool on);
    void setPercentLabel(const QString& l);   // "%T" or "%R"
    void setShowRaw(bool on);    // diagnostics: plot raw signal (otherwise only a message)
    bool hidesRaw() const;       // the main spectrum is raw and not shown   // show absorbance as %T (100·10^-A); other ordinates as they are
    void setShowLambdaMax(bool on);
    // A series of spectra: drawn oldest first in the given colours (red → blue), the main spectrum on top.
    void setOverlay(const QVector<uvvis::Spectrum>& spectra, const QVector<QColor>& colours);
    void setMainColour(const QColor& c);       // invalid: the theme's accent
    // Picked wavelengths, drawn as vertical lines in their colours.
    void setMarkers(const QVector<double>& nm, const QVector<QColor>& colours);
    void setPicking(bool on);                  // a single click emits wavelengthClicked
    static QColor timeColour(double f);        // 0 = first (red) … 1 = last (blue), through magenta

    QSize sizeHint() const override { return {900, 400}; }
    static QColor wavelengthColor(double nm);   // the colour of light at nm (black outside 380–750)

signals:
    void wavelengthClicked(double nm);

public:

protected:
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    bool event(QEvent*) override;

private:
    QRectF plotRect() const;
    double toPx(double x) const;
    double fromPx(double px) const;
    void rescale();
    double fromPy(double py) const;
    void zoomX(double centre, double factor);   // factor < 1 zooms in
    void setX(double a, double b);
    void showAll();
    QVector<uvvis::Spectrum> m_overlay;
    QVector<QColor> m_overlayColours, m_markerColours;
    QVector<double> m_markers;
    QColor m_mainColour;
    bool m_picking = false;
    class QTimer* m_clickTimer = nullptr;
    double m_pendingPick = 0;
    uvvis::Spectrum m_main, m_prev;
    uvvis::Spectrum m_rawMain, m_rawPrev;   // as given; m_main/m_prev/m_overlay are what is drawn
    QVector<uvvis::Spectrum> m_rawOverlay;
    bool m_percentT = false, m_showRaw = false;
    QString m_percentLabel = QStringLiteral("%T");
    uvvis::Spectrum shown(const uvvis::Spectrum& s) const;
    double m_x0 = 200, m_x1 = 800, m_y0 = 0, m_y1 = 1;      // shown
    double m_fx0 = 200, m_fx1 = 800, m_fy0 = 0, m_fy1 = 1;  // everything
    bool m_zoomX = false, m_zoomY = false;
    QPointF m_mouse{-1, -1};
    QPointF m_press{-1, -1};   // left button down here; a drag draws a zoom box
    bool m_dragging = false;
    QString m_placeholder = "No spectrum yet. Connect, then press Measure.";
    bool m_lambdaMax = true;
};
