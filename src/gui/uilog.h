#pragma once
// One hook for the troubleshooting log (AppLog): installed on the application, it logs every button press, menu
// entry or shortcut, list choice, number entered, tab clicked, status-bar message, and every dialog shown (title and
// the text the operator saw) with the answer chosen. Setting changes are logged by WorkflowSettings.
#include <QObject>

class QWidget;

class UiLog : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject* o, QEvent* e) override;
    static QString dialogText(QWidget* dialog);   // the text a dialog shows, as plain text
};
