#pragma once
// The connection dialog (instrument, port, dry run) and the settings dialog (operators, nicknames, data folder,
// blank age, auto zero).
#include <QDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QPushButton;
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
    int vwrEntry() const;
    QString vwrSerial() const;   // the serial number shown with that entry   // VWR UV-3100PC: the key file's entry chosen (0: none chosen)
    // VWR: use this key file (stored in the settings, vwr/key_ini) and list its instruments at once
    void useKeyFile(const QString& path);
    QString keyNote() const;      // VWR: the line under the form (the key file used, or why there is none)
    bool chooseKeyShown() const;  // VWR: "Choose key file…" offered

private:
    void refresh();
    void pickRemembered();   // VWR: the entry last linked on the port chosen
    void fillNumbers();      // VWR: the instruments of the key file
    uvvis::Session* m_session;
    uvvis::Workflow* m_wf;
    QFormLayout* m_form = nullptr;
    QLabel* m_keyNote = nullptr;
    QPushButton* m_chooseKey = nullptr;
    QComboBox* m_instrument;
    QComboBox* m_port;
    QComboBox* m_number = nullptr;
};

// Instrument settings (advanced): built from state.capabilities.settings; values() holds only what was changed.
class InstrumentSettingsDialog : public QDialog {
    Q_OBJECT
public:
    InstrumentSettingsDialog(const QJsonArray& schema, const QJsonObject& sent, QWidget* parent = nullptr);
    QJsonObject values() const;
    void restoreDefaults();   // every setting in the dialog to its default (the "Default settings" button)

private:
    QJsonArray m_schema;
    QJsonObject m_start;
    QList<QWidget*> m_edits;
};

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(uvvis::Workflow* wf, QWidget* parent = nullptr);
    void accept() override;

private:
    uvvis::Workflow* m_wf;
    QPlainTextEdit* m_ops;
    QLineEdit *m_nickLambda, *m_nickShimadzu, *m_nickGbc, *m_root, *m_vwrKey;
    QSpinBox *m_age, *m_idle;
    QCheckBox *m_zero, *m_signIn;
};
