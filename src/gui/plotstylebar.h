#pragma once
// The plot style switch above the spectrum plot: Overlay, Stacked, Heat map, and the Stacked settings (offset in A
// with Auto, and the waterfall angle). Everything is kept in the settings (gui/plot_style, gui/stack_offset,
// gui/stack_auto, gui/stack_angle).
#include <QWidget>

namespace uvvis { class WorkflowSettings; }
class QPushButton;
class QDoubleSpinBox;
class QSlider;
class QSpinBox;
class QLabel;

class PlotStyleBar : public QWidget {
    Q_OBJECT
public:
    explicit PlotStyleBar(uvvis::WorkflowSettings* settings, QWidget* parent = nullptr);
    int style() const { return m_style; }   // PlotWidget::Style: 0 Overlay, 1 Stacked, 2 Heat map; 3 A at one wavelength
    static constexpr int kAtWavelength = 3;
    double atNm() const;                    // the wavelength of the At λ view
    bool atNmSet() const;                   // chosen before (else the caller offers λmax)
    void setAtNm(double nm);
    bool autoOffset() const;
    double offset() const;                  // NaN when automatic
    int angle() const;
    void setStyle(int style);
    void setOffset(double a);               // a fixed offset (Auto off)
    void setAutoOffset(bool on);
    void setAngle(int degrees);
    void showAutoValue(double a);           // the automatic offset, shown in the box while Auto is on

signals:
    void changed();

protected:
    void resizeEvent(QResizeEvent* e) override;

private:
    void save();
    void sync();
    uvvis::WorkflowSettings* m_settings;
    int m_style = 0;
    QPushButton* m_styles[4] = {};
    QWidget* m_atBox = nullptr;
    QDoubleSpinBox* m_atNm = nullptr;
    QDoubleSpinBox* m_offsetBox = nullptr;
    bool m_syncing = false;
    static constexpr double kMaxOffset = 3.0;   // A
    static double sliderToOffset(int v);
    static int offsetToSlider(double a);
    void setOffsetQuietly(double a);
    void offsetEdited();
    QPushButton* m_auto = nullptr;
    QSlider* m_offset = nullptr;            // 0.01 A per step
    QSlider* m_angle = nullptr;
    QSpinBox* m_angleBox = nullptr;
    QWidget* m_stackBox = nullptr;
    bool m_loading = false;
    class QHBoxLayout *m_row1 = nullptr, *m_row2 = nullptr;
    void place();   // the Stacked / At λ settings beside the chips, or on a second row when the plot is narrow
};
