#pragma once
// The local API: a Session served over a local socket (QLocalServer: a Unix socket, or a named pipe on Windows), so
// an agent can drive and watch the same session the operator sees in the GUI (or a headless `LibreUVVisCLI serve`).
// Protocol: one JSON object per line each way. Request {"cmd": ..., ...}; response {"ok": ..., ...}.
// A job command with "wait": true, and the "wait" command, are answered when the job has finished.
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <functional>

class QLocalServer;
class QLocalSocket;

namespace uvvis {

class Session;

QString defaultServerName();   // "libreuvvis-<user>"

class ApiServer : public QObject {
    Q_OBJECT
public:
    ApiServer(Session* session, QObject* parent = nullptr);
    ~ApiServer() override;
    bool listen(const QString& name, QString* error);
    QString serverName() const;
    // The command quit (serve only; in the window it is refused): disconnects, answers, then calls this.
    void setQuit(std::function<void()> f) { m_quit = std::move(f); }

    // commands of the program's window: false when it is none of them; else it answers once, perhaps later
    using Window = std::function<bool(const QJsonObject&, const std::function<void(const QJsonObject&)>&)>;
    void setWindow(Window f) { m_window = std::move(f); }

private:
    void onConnection();
    void onReadyRead(QLocalSocket* s);
    void reply(QLocalSocket* s, const QJsonObject& o);
    void onJobFinished();
    QJsonObject waitResult() const;

    std::function<void()> m_quit;
    Window m_window;
    Session* m_session;
    QLocalServer* m_server;
    struct Waiter { QLocalSocket* socket; qint64 deadlineMs; };
    QList<Waiter> m_waiters;
};

// Blocking client (for the command line and tests).
class ApiClient {
public:
    explicit ApiClient(const QString& name = defaultServerName()) : m_name(name) {}
    // Sends one request and waits for the answer (timeoutMs; requests that wait get their own timeout + 10 s).
    bool request(const QJsonObject& req, QJsonObject* resp, QString* error, int timeoutMs = 15000);

private:
    QString m_name;
};

}  // namespace uvvis
