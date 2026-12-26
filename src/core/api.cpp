#include "core/api.h"

#include "core/session.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <utility>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

namespace uvvis {

QString defaultServerName() {
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty()) user = qEnvironmentVariable("USERNAME");
    if (user.isEmpty()) user = "user";
    user.replace(QRegularExpression("[^A-Za-z0-9_.-]"), "_");
    return "libreuvvis-" + user;
}

ApiServer::ApiServer(Session* session, QObject* parent) : QObject(parent), m_session(session) {
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    connect(m_server, &QLocalServer::newConnection, this, &ApiServer::onConnection);
    connect(m_session, &Session::idle, this, &ApiServer::onJobFinished);
    auto* t = new QTimer(this);   // time out waiters
    connect(t, &QTimer::timeout, this, [this] {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int i = m_waiters.size() - 1; i >= 0; --i)
            if (m_waiters[i].deadlineMs < now) {
                QJsonObject o = waitResult();
                o["ok"] = false;
                o["error"] = "still busy (wait timed out)";
                const Waiter w = m_waiters.takeAt(i);   // before reply(): a disconnect there edits m_waiters
                reply(w.socket, o);
                if (i > m_waiters.size()) i = m_waiters.size();
            }
    });
    t->start(500);
}

ApiServer::~ApiServer() = default;

bool ApiServer::listen(const QString& name, QString* error) {
    if (!m_server->listen(name)) {
        // a stale socket from a crashed program, or another program is running
        QLocalSocket probe;
        probe.connectToServer(name);
        if (probe.waitForConnected(300)) {
            if (error) *error = "another LibreUVVis is already serving " + name;
            return false;
        }
        QLocalServer::removeServer(name);
        if (!m_server->listen(name)) {
            if (error) *error = "can't listen on " + name + ": " + m_server->errorString();
            return false;
        }
    }
    return true;
}

QString ApiServer::serverName() const { return m_server->fullServerName(); }

void ApiServer::onConnection() {
    while (QLocalSocket* s = m_server->nextPendingConnection()) {
        connect(s, &QLocalSocket::readyRead, this, [this, s] { onReadyRead(s); });
        connect(s, &QLocalSocket::disconnected, this, [this, s] {
            for (int i = m_waiters.size() - 1; i >= 0; --i)
                if (m_waiters[i].socket == s) m_waiters.removeAt(i);
            s->deleteLater();
        });
    }
}

void ApiServer::reply(QLocalSocket* s, const QJsonObject& o) {
    s->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n");
    s->flush();
}

QJsonObject ApiServer::waitResult() const {
    const QJsonObject st = m_session->state();
    QJsonObject o{{"ok", st["last_ok"].toBool()}, {"job", st["last_job"]}, {"idle", !m_session->isActive()}};
    if (!st["last_ok"].toBool()) o["error"] = st["last_error"];
    if (st["last_job"].toString() == "connect" && st["initialise"].toObject().contains("text"))
        o["note"] = st["initialise"].toObject()["text"];
    return o;
}

void ApiServer::onJobFinished() {
    const QJsonObject o = waitResult();
    const auto waiters = std::exchange(m_waiters, {});   // reply() may edit m_waiters (a disconnect)
    for (const Waiter& w : waiters) reply(w.socket, o);
}

void ApiServer::onReadyRead(QLocalSocket* s) {
    while (s->canReadLine()) {
        const QByteArray line = s->readLine().trimmed();
        if (line.isEmpty()) continue;
        QJsonParseError pe;
        const QJsonDocument d = QJsonDocument::fromJson(line, &pe);
        if (!d.isObject()) {
            reply(s, {{"ok", false}, {"error", "not a JSON object: " + pe.errorString()}});
            continue;
        }
        const QJsonObject req = d.object();
        const QString cmd = req["cmd"].toString().toLower();
        const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + qint64(req["timeout"].toDouble(600) * 1000);
        if (m_window && m_window(req, [this, there = QPointer<QLocalSocket>(s)](const QJsonObject& o) { if (there) reply(there, o); })) continue;
        if (cmd == "wait") {
            if (!m_session->isActive()) reply(s, waitResult());
            else m_waiters.append({s, deadline});
            continue;
        }
        if (cmd == "quit") {   // as disconnect (lamps too), then the end of serve
            if (!m_quit) {
                reply(s, {{"ok", false}, {"error", "quit is for LibreUVVisCLI serve; close the window instead"}});
                continue;
            }
            const QJsonObject wf = m_session->state()["workflow"].toObject();
            const QJsonObject series = wf["series"].toObject();
            if (m_session->isActive() || series["running"].toBool() || series["waiting_to_start"].toBool()
                || wf["queue"].toObject()["running"].toBool()) {
                reply(s, {{"ok", false}, {"error", "busy; stop it first (stop, series_stop or cancel, then wait)"}});
                continue;
            }
            const QJsonObject d = m_session->isConnected() ? m_session->handle({{"cmd", "disconnect"}}) : QJsonObject{{"ok", true}};
            if (!d["ok"].toBool()) {
                reply(s, d);
                continue;
            }
            reply(s, {{"ok", true}, {"quit", true}});
            s->waitForBytesWritten(1000);
            m_quit();
            return;
        }
        const QJsonObject resp = m_session->handle(req);
        if (req["wait"].toBool() && resp["ok"].toBool() && resp["started"].toBool() && m_session->isActive())
            m_waiters.append({s, deadline});
        else if (req["wait"].toBool() && resp["ok"].toBool() && resp["started"].toBool())
            reply(s, waitResult());
        else
            reply(s, resp);
    }
}

bool ApiClient::request(const QJsonObject& req, QJsonObject* resp, QString* error, int timeoutMs) {
    QLocalSocket s;
    s.connectToServer(m_name);
    if (!s.waitForConnected(2000)) {
        if (error) *error = "no LibreUVVis is serving " + m_name + " (start the program, or LibreUVVisCLI serve)";
        return false;
    }
    s.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + "\n");
    s.flush();
    const bool waits = req["cmd"].toString() == "wait" || req["wait"].toBool();
    const int limit = waits ? int(req["timeout"].toDouble(600) * 1000) + 10000 : timeoutMs;
    QElapsedTimer t;
    t.start();
    while (!s.canReadLine()) {
        if (t.elapsed() > limit || s.state() != QLocalSocket::ConnectedState) {
            if (s.canReadLine()) break;
            if (error) *error = "no answer from " + m_name;
            return false;
        }
        s.waitForReadyRead(200);
    }
    const QJsonDocument d = QJsonDocument::fromJson(s.readLine());
    if (!d.isObject()) {
        if (error) *error = "bad answer from " + m_name;
        return false;
    }
    *resp = d.object();
    return true;
}

}  // namespace uvvis
