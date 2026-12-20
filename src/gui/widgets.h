#pragma once
// Small widgets for the main window: the app mark, a wrapping layout for the header, the A(t) plot of a time
// series, and a clickable frame.
#include <QFrame>
#include <QLayout>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QIcon;
class QColor;
// drawn icons for the user chip and the user search box
QIcon personIcon(const QColor& c);
QIcon searchIcon(const QColor& c);

class LogoMark : public QWidget {
public:
    explicit LogoMark(QWidget* parent = nullptr) : QWidget(parent) { setFixedSize(30, 30); }

protected:
    void paintEvent(QPaintEvent*) override;
};

// A dot (instrument state)
class Dot : public QWidget {
public:
    explicit Dot(QWidget* parent = nullptr) : QWidget(parent) { setFixedSize(10, 10); }
    void setColor(const QColor& c);

protected:
    void paintEvent(QPaintEvent*) override;

private:
    QColor m_c = Qt::gray;
};

// A frame that reports clicks
class ClickFrame : public QFrame {
    Q_OBJECT
public:
    using QFrame::QFrame;
signals:
    void clicked();

protected:
    void mouseReleaseEvent(QMouseEvent* e) override;
};

// Lays its items out left to right and wraps (Qt's flow layout example, trimmed). Items with a stretch
// marker (an empty QWidget named "push") push the rest to the right on that line.
class FlowLayout : public QLayout {
public:
    explicit FlowLayout(QWidget* parent = nullptr, int hSpacing = 28, int vSpacing = 12);
    ~FlowLayout() override;
    void addItem(QLayoutItem* item) override;
    int count() const override { return m_items.size(); }
    QLayoutItem* itemAt(int i) const override { return m_items.value(i); }
    QLayoutItem* takeAt(int i) override { return i >= 0 && i < m_items.size() ? m_items.takeAt(i) : nullptr; }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override { return doLayout(QRect(0, 0, w, 0), true); }
    QSize sizeHint() const override { return minimumSize(); }
    QSize minimumSize() const override;
    void setGeometry(const QRect& r) override;

private:
    int doLayout(const QRect& r, bool testOnly) const;
    QList<QLayoutItem*> m_items;
    int m_h, m_v;
};

// A(t): one line per wavelength, time in s, min or h by the length of the series; or A per sample (setSamples).
// The calibration: absorbance against concentration, the standards (hollow = left out of the fit), the fitted
// line, and the unknowns placed on the line with their concentrations.
class CalibrationPlot : public QWidget {
public:
    explicit CalibrationPlot(QWidget* parent = nullptr);
    struct Point { QString name; double c, a; bool use; };
    void setData(const QVector<Point>& standards, const QVector<Point>& unknowns, double slope, double intercept,
                 bool fitOk, const QString& unit, double nm);
    QSize sizeHint() const override { return {900, 400}; }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    QVector<Point> m_std, m_unk;
    double m_slope = NAN, m_intercept = 0, m_nm = NAN;
    bool m_fit = false;
    QString m_unit;
};

class SeriesPlot : public QWidget {
public:
    explicit SeriesPlot(QWidget* parent = nullptr);
    void setData(const QVector<double>& t, const QVector<QVector<double>>& values, const QStringList& labels,
                 double plannedS, const QVector<QColor>& colours = {});
    // A per sample (Single wavelength): points with ±SD bars, the sample number along the axis
    void setSamples(const QStringList& names, const QVector<double>& a, const QVector<double>& sd,
                    const QString& xLabel = "Sample", const QString& yLabel = "A");
    QSize sizeHint() const override { return {900, 280}; }
    void setDots(bool on) { m_dots = on; update(); }   // points only (each a measured value), no lines

protected:
    void paintEvent(QPaintEvent*) override;

private:
    QVector<double> m_t;
    QVector<QVector<double>> m_v;   // [point][series]
    QStringList m_labels;
    QVector<QColor> m_colours;
    double m_planned = 0;
    bool m_samples = false, m_dots = true;   // a trace at a wavelength: its measured points
    QStringList m_names;
    QVector<double> m_a, m_sd;
    QString m_xLabel = "Sample", m_yLabel = "A";
    void paintSamples(QPainter& p);
};
