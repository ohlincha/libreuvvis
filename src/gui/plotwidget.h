#pragma once
// The spectrum plot (QPainter): the current spectrum in amber, the previous one faint grey, a dashed λmax marker
// with a readout, horizontal grid lines, and the visible spectrum (380–750 nm) as a colour band under the
// wavelength axis. The value under the mouse is shown at the top right.
// Zoom: Ctrl + wheel zooms the wavelength axis around the mouse; the wheel alone stretches the y axis with y = 0
// kept in place; a double-click (or a new measurement) shows everything again.
#include "core/spectrum.h"

#include <QImage>
#include <QWidget>
#include <cmath>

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
    // Plot styles (as LibreRaman's data view): every spectrum on one axis; stacked, each a step higher and, with an
    // angle, shifted sideways (a waterfall; 0° = a plain stack); a heat map, spectra (in measurement order, the
    // first at the bottom) against wavelength with a colour scale. The spectra are the overlay, then the main one.
    enum Style { Overlay = 0, Stacked = 1, HeatMap = 2 };
    void setStyle(int style);
    int style() const { return m_style; }
    void setStack(double offset, int angleDeg);   // offset in the plot's unit; NaN = automatic
    void setPoints(bool on) { m_points = on; update(); }   // each measured value a point (no line between)
    double autoStackOffset() const;               // 40 % of the largest spectrum's range
    QVector<uvvis::Spectrum> shownSpectra() const;   // the overlay, then the main spectrum (non-empty ones)

    // the part shown (also from outside: WindowCommands)
    QRectF view() const { return {QPointF(m_x0, m_y0), QPointF(m_x1, m_y1)}; }
    void showX(double a, double b) { m_zoomX = true; setX(a, b); }
    void showY(double a, double b) { m_zoomY = true; m_y0 = a, m_y1 = b; update(); }
    void showAll();

    QSize sizeHint() const override { return {900, 400}; }
    static QColor wavelengthColor(double nm);   // the colour of light at nm (black outside 380–750)

signals:
    void wavelengthClicked(double nm);
    void wavelengthMenu(double nm, const QPoint& global);   // right click on the plot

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
    void contextMenuEvent(QContextMenuEvent*) override;
    bool event(QEvent*) override;

private:
    QRectF plotRect() const;
    QVector<const uvvis::Spectrum*> layers() const;   // the overlay, then the main spectrum (non-empty ones)
    QVector<QColor> layerColours() const;
    int m_style = Overlay, m_angle = 0;
    double m_stackOffset = NAN;
    QVector<uvvis::Spectrum> m_drawn;   // Stacked: the spectra as drawn (shifted)
    double m_stackStep = 0;
    QImage m_heat;                      // HeatMap: rows = spectra, columns over [m_heatX0, m_heatX1]
    double m_heatX0 = 0, m_heatX1 = 0, m_heatLo = 0, m_heatHi = 1;
    QString m_heatKey;
    void updateHeat();
    static QColor heatColour(double f);
    double toPx(double x) const;
    double fromPx(double px) const;
    void rescale();
    double fromPy(double py) const;
    void zoomX(double centre, double factor);   // factor < 1 zooms in
    void setX(double a, double b);
    QVector<uvvis::Spectrum> m_overlay;
    QVector<QColor> m_overlayColours, m_markerColours;
    QVector<double> m_markers;
    QColor m_mainColour;
    bool m_picking = false;
    bool m_points = false;
    class QTimer* m_clickTimer = nullptr;
    double m_pendingPick = 0;
    uvvis::Spectrum m_main, m_prev;
    uvvis::Spectrum m_rawMain, m_rawPrev;   // as given; m_main/m_prev/m_overlay are what is drawn
    QVector<uvvis::Spectrum> m_rawOverlay;
    QString percentLabel() const;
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
