#pragma once
// The connection dialog (instrument, port, dry run) and the settings dialog (operators, nicknames, data folder,
// blank age, auto zero).
#include <QDialog>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;

namespace uvvis {
class Session;
class Workflow;
}

class ConnectDialog : public QDialog {
    Q_OBJECT
public:
    ConnectDialog(uvvis::Session* session, uvvis::Workflow* wf, const QString& kind, QWidget* parent = nullptr);
    QString instrument() const;
    QString port() const;
    bool dryRun() const;

private:
    void refresh();
    uvvis::Session* m_session;
    QComboBox* m_instrument;
    QComboBox* m_port;
    QCheckBox* m_dry;
};

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(uvvis::Workflow* wf, QWidget* parent = nullptr);
    void accept() override;

private:
    uvvis::Workflow* m_wf;
    QPlainTextEdit* m_ops;
    QLineEdit *m_nickLambda, *m_nickShimadzu, *m_root;
    QSpinBox* m_age;
    QCheckBox* m_zero;
};
