#pragma once
// The main window. Every action goes through Session::handle() with the same JSON an agent would send, so the
// operator and an agent (over the local API) drive one session and see the same state.
#include "core/api.h"
#include "core/session.h"

#include <QMainWindow>

class QComboBox;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QRadioButton;
class PlotWidget;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(const QString& serverName, QWidget* parent = nullptr);
    uvvis::Session* session() { return &m_session; }
    // For screenshots and demos: connect to a simulator and scan.
    void runDemo(const QString& kind);

private:
    void buildUi();
    void refreshPorts();
    void onConnect();
    void onState();
    void onSpectrum();
    void onLog();
    void applyParams();
    void job(const QString& cmd, QJsonObject extra = {});
    void openFile();
    void saveFile(const QString& format);
    void showResult(const QJsonObject& r);
    QJsonObject paramsJson() const;

    uvvis::Session m_session;
    uvvis::ApiServer m_api;
    QString m_serverInfo;
    qint64 m_logSeq = 0;

    QComboBox* m_instrument = nullptr;
    QComboBox* m_port = nullptr;
    QCheckBox* m_dryRun = nullptr;
    QPushButton* m_connect = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_identity = nullptr;
    QDoubleSpinBox *m_start = nullptr, *m_end = nullptr, *m_step = nullptr, *m_slit = nullptr, *m_integration = nullptr,
                   *m_goto = nullptr;
    QPushButton *m_scan = nullptr, *m_baseline = nullptr, *m_autozero = nullptr, *m_stop = nullptr, *m_gotoBtn = nullptr;
    QCheckBox* m_sample = nullptr;
    QRadioButton *m_ordA = nullptr, *m_ordT = nullptr, *m_ordRaw = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel* m_jobLabel = nullptr;
    QLabel* m_notes = nullptr;
    PlotWidget* m_plot = nullptr;
    QPlainTextEdit* m_log = nullptr;
    bool m_logHideIdle = false;
};
