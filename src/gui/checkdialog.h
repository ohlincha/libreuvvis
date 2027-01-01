#pragma once
// Instrument ▸ Check instrument…: noise and drift, wavelength (deuterium lines), absorbance (potassium dichromate).
// Each check: what goes in the beam, its settings, Start; then the verdict, what it means and what to do. Stop at the
// top right. The workflow runs the checks (check_* commands), so everything here is also a command from outside.
#include <QDialog>
#include <QJsonObject>
#include <functional>

class QDoubleSpinBox;
class QBoxLayout;
class QLabel;
class QListWidget;
class QPushButton;
class QSpinBox;

namespace uvvis {
class Session;
class Workflow;
}

class CheckDialog : public QDialog {
    Q_OBJECT
public:
    using Run = std::function<QJsonObject(const QJsonObject&)>;
    CheckDialog(uvvis::Session* session, uvvis::Workflow* wf, Run run, QWidget* parent = nullptr);
    void refresh();
    static QString values(const QJsonObject& entry);   // the numbers of one result (history entry), as shown

private:
    struct Part {
        QLabel* beam = nullptr;      // what goes in the beam (and, on the Lambda, what the check does to the lamps)
        QLabel* note = nullptr;      // not available here: why
        QPushButton* start = nullptr;
        QLabel* verdict = nullptr;
        QLabel* values = nullptr;
        QLabel* meaning = nullptr;
        QLabel* last = nullptr;
    };
    Part part(const QString& name, const QString& title, const QString& beam, QWidget* fields, QBoxLayout* into);
    void showResult(const Part& p, const QJsonObject& entry);

    uvvis::Session* m_session;
    uvvis::Workflow* m_wf;
    Run m_run;
    QLabel* m_title;
    QLabel* m_status;
    QPushButton* m_stop;
    QSpinBox* m_nm;
    QSpinBox* m_minutes;
    QDoubleSpinBox* m_mass;
    QDoubleSpinBox* m_volume;
    QDoubleSpinBox* m_path;
    QPushButton* m_continue;
    Part m_noise, m_lines, m_dichromate;
    QListWidget* m_history;
};
