#pragma once
// The usage log (as in LibreIR's, for everyone): one row per sign-in with its duration and a traffic light (green
// normal, orange warnings, red errors), a filter by user or group with the total time, and Export CSV. A row opens
// that session's log: markers, a filter, the instrument traffic, and First error.
#include "core/usage.h"

#include <QDialog>

class QHBoxLayout;
class QLabel;
class QLineEdit;
class QTableWidget;

class UsageWindow : public QDialog {
    Q_OBJECT
public:
    // trafficDir: the connections' log folder; currentLog: the signed-in session (shown as "signed in")
    UsageWindow(const QString& dataRoot, const QString& trafficDir, const QString& currentLog, QWidget* parent = nullptr);

private:
    QWidget* buildUsage();
    void reload();
    void filterUsage();
    void openSession(const uvvis::UsageRow& r);
    void exportCsv();

    QString m_root, m_trafficDir, m_currentLog;
    QVector<uvvis::UsageRow> m_rows;   // newest first
    bool m_usageReadable = true;   // logs/usage.csv could be read
    QTableWidget* m_usage = nullptr;
    QLabel* m_usageTotal = nullptr;
    QLineEdit* m_usageFilter = nullptr;
    QHBoxLayout* m_bar = nullptr;
};
