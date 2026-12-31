#pragma once
// Everything the window can do, as commands: LibreUVVisCLI --remote COMMAND [arguments].
// Every control and menu entry has its command in the property "command": the part of the window and its caption
// ("panel.measure", "file.save-as"), given once and kept when the caption changes (Connect/Disconnect). A few general commands
// (window, answer, picture, ...) come on top; the session's own commands (state, measure, ...) stay as they are.
//
// A real instrument is only connected with the consent of the operator, as with the session's own connect: --yes after
// asking, a port approved before, or a hand at the window (consent()). The question before the automatic sign-out is
// answered at the window only, except with the simulator. GUI thread only.
#include <QJsonObject>
#include <QObject>
#include <QWidget>
#include <QPointer>
#include <QStringList>
#include <functional>

class QAction;
class QTimer;
class QWidget;


class MainWindow;

class WindowCommands : public QObject {
    Q_OBJECT
public:
    using Reply = std::function<void(const QJsonObject&)>;
    explicit WindowCommands(MainWindow* w);

    void bind();                                        // names the controls that have no command yet
    void run(const QJsonObject& request, const Reply& reply);   // {"command", "args": [...], "cwd"}; replies once, perhaps later
    QStringList names();                                // general commands and those of all controls there are now
    QStringList uncovered();                            // controls without a usable command
    static bool isGeneral(const QString& command);      // window, answer, ... or a name with a dot
    bool isOwn(const QEvent* e) const { return e == m_own; }   // a key pressed for a command: nobody is at the window
    bool consent() const { return m_yes || m_byHand; }   // to a connection to a real instrument
    bool consent(const QWidget* dialog) const { return m_yes || (m_byHand && !dialog->property("usedFromOutside").toBool()); }
    bool byHand() const { return m_byHand; }
    bool eventFilter(QObject* o, QEvent* e) override;
    bool running() const { return m_running; }          // a command is at work (or its question is open)

private:
    QList<QObject*> controls();
    QObject* find(const QString& name);
    QJsonObject describe(QObject* o) const;
    QJsonObject state();
    QString refusal(QObject* o) const;                  // why the control cannot be used now
    void show(QWidget* w);                              // its page and tab to the front
    QJsonObject use(QObject* o, QStringList args, std::function<void()>* later);
    QJsonObject answer(const QString& a);               // to the open question; {} : answered
    QJsonObject question() const;
    static void usedFromOutside(QWidget* w);            // its dialog keeps a mark until it closes
    void begin(std::function<void()> f);
    void watch();
    void finish(QJsonObject o);
    QString path(const QString& p) const;

    MainWindow* m_w;
    QString m_cwd, m_name;
    QStringList m_answers;
    bool m_yes = false, m_byHand = true,   // the last to do something: a hand at the window, not a command
          m_replace = false, m_running = false, m_messageBad = false;
    int m_depth = 0;                                    // commands whose dialogs are not closed yet
    QStringList m_messages;
    QPointer<QObject> m_answered;                       // a dialog that is closing
    Reply m_reply;
    QTimer* m_timer;
    bool onlyAtTheWindow(const QWidget* w) const;       // the question before the automatic sign-out, except with the simulator
    const QEvent* m_own = nullptr;
    QPointer<QWidget> m_in;                             // the dialog that was open when the command came
};

