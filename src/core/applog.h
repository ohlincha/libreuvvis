#pragma once
// Troubleshooting log, always on. One JSON object per line (JSONL), each with "t" (seconds since 1970, UTC).
//  - the app log: <dir>/app-yyyy-MM-dd.jsonl (start, exit, context, UI actions, dialogs, setting changes, Qt warnings,
//    commands that failed before a session folder existed)
//  - the session log (events.jsonl of the connection, see TrafficLog): while a session is open, everything written
//    here is copied there too, so one session file tells the whole story.
// Nothing is ever deleted. Thread-safe.
#include <QFile>
#include <QJsonObject>
#include <QMutex>
#include <QString>
#include <functional>

namespace uvvis {

class TrafficLog;

class AppLog {
public:
    static AppLog& instance();

    // Opens today's app log in dir (created if needed) and writes a "start" entry and the context.
    // Returns true if the previous run did not end normally (its "running" marker was still there).
    bool open(const QString& dir);
    void close(const QString& reason = QStringLiteral("normal exit"));   // "exit" entry, removes the marker
    QString dir() const;
    QString file() const;

    // Static facts (version, commit, OS, Qt) plus whatever the provider adds (screens, operator, settings…).
    void setContextProvider(std::function<QJsonObject()> f);
    QJsonObject context() const;

    // The session log that receives a copy of every entry (nullptr: none). Session sets and clears it.
    void setSessionLog(TrafficLog* log);
    void clearSessionLog(TrafficLog* log);
    void setSimulated(bool on);   // entries are marked "simulated": true while a simulator answers

    void write(const QString& kind, QJsonObject fields = {});

    // qWarning/qCritical/qFatal into the log; SIGSEGV/SIGABRT/… and std::terminate leave a "crash" entry.
    void installHandlers();

private:
    AppLog() = default;
    mutable QRecursiveMutex m_mutex;   // a Qt warning raised while writing comes back here
    QFile m_file;
    QString m_dir;
    TrafficLog* m_session = nullptr;
    bool m_simulated = false;
    std::function<QJsonObject()> m_provider;
};

QString buildCommit();   // the git commit this program was built from ("unknown" outside a checkout)

}  // namespace uvvis
