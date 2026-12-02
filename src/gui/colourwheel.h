#pragma once
// The chemist's colour wheel: the colour a sample absorbs sits opposite the colour it looks. Follows the strongest
// band of the shown absorbance spectrum in 380-750 nm. A rough guide only: a real colour depends on the whole
// spectrum, not one band.
#include "core/spectrum.h"
#include <QWidget>

class ColourWheel : public QWidget {
    Q_OBJECT
public:
    explicit ColourWheel(QWidget* parent = nullptr);
    void setSpectrum(const uvvis::Spectrum& s);
    double bandNm() const { return m_nm; }   // NaN if none
    // the band in 380-750 nm: a maximum inside the window above 0.02 A; false if none
    static bool visibleBand(const uvvis::Spectrum& s, double* nm, double* a);
    static int segment(double nm);           // 0 red, 1 orange, 2 yellow, 3 green, 4 blue, 5 violet; -1 outside
    static QString name(int seg);
    static QColor colour(int seg);
    QSize sizeHint() const override { return {330, 150}; }
    QSize minimumSizeHint() const override { return {240, 130}; }

signals:
    void bandClicked(double nm);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;

private:
    double m_nm = qQNaN(), m_a = qQNaN();
};
