#include "core/applog.h"

#include "core/trafficlog.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMutexLocker>
#include <QSysInfo>
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <exception>
#ifdef Q_OS_WIN
#include <io.h>
#define LOG_WRITE _write
#else
#include <unistd.h>
#define LOG_WRITE ::write
#endif

#ifndef LIBREUVVIS_COMMIT
#define LIBREUVVIS_COMMIT "unknown"
#endif

namespace uvvis {

QString buildCommit() { return QStringLiteral(LIBREUVVIS_COMMIT); }

// for the crash handlers: file descriptors of the open logs (written with plain write(), best effort)
static std::atomic_int g_appFd{-1}, g_sessionFd{-1};
static QtMessageHandler g_previous = nullptr;
static thread_local bool t_inHandler = false;

AppLog& AppLog::instance() {
    static AppLog log;
    return log;
}

static QString markerPath(const QString& dir) { return dir + "/running"; }

bool AppLog::open(const QString& dir) {
    bool crashed = false;
    {
        QMutexLocker l(&m_mutex);
        if (m_file.isOpen()) m_file.close();
        m_dir = dir;
        QDir().mkpath(dir);
        m_file.setFileName(dir + "/app-" + QDate::currentDate().toString("yyyy-MM-dd") + ".jsonl");
        if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append)) return false;
        g_appFd = m_file.handle();
        QFile marker(markerPath(dir));
        crashed = marker.exists();
        if (marker.open(QIODevice::WriteOnly | QIODevice::Truncate))
            marker.write(QByteArray::number(QCoreApplication::applicationPid()) + " " +
                         QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8() + "\n");
    }
    write("start", {{"args", QJsonValue::fromVariant(QCoreApplication::arguments())}});
    write("context", context());
    if (crashed) write("previous_run", {{"text", "the previous run did not end normally (crash, kill or power loss)"}});
    return crashed;
}

void AppLog::close(const QString& reason) {
    write("exit", {{"text", reason}});
    QMutexLocker l(&m_mutex);
    g_appFd = -1;
    if (!m_dir.isEmpty()) QFile::remove(markerPath(m_dir));
    m_file.close();
}

QString AppLog::dir() const {
    QMutexLocker l(&m_mutex);
    return m_dir;
}

QString AppLog::file() const {
    QMutexLocker l(&m_mutex);
    return m_file.isOpen() ? m_file.fileName() : QString();
}

void AppLog::setContextProvider(std::function<QJsonObject()> f) {
    QMutexLocker l(&m_mutex);
    m_provider = std::move(f);
}

QJsonObject AppLog::context() const {
    QJsonObject o{{"app", QCoreApplication::applicationName()},
                  {"version", LIBREUVVIS_VERSION},
                  {"commit", buildCommit()},
                  {"os", QSysInfo::prettyProductName()},
                  {"os_kernel", QSysInfo::kernelType() + " " + QSysInfo::kernelVersion()},
                  {"cpu", QSysInfo::currentCpuArchitecture()},
                  {"host", QSysInfo::machineHostName()},
                  {"qt_runtime", qVersion()},
                  {"qt_build", QT_VERSION_STR},
                  {"pid", QCoreApplication::applicationPid()}};
    std::function<QJsonObject()> f;
    {
        QMutexLocker l(&m_mutex);
        f = m_provider;
    }
    if (f) {
        const QJsonObject extra = f();
        for (auto it = extra.begin(); it != extra.end(); ++it) o[it.key()] = it.value();
    }
    return o;
}

void AppLog::setSessionLog(TrafficLog* log) {
    QMutexLocker l(&m_mutex);
    m_session = log;
}

void AppLog::clearSessionLog(TrafficLog* log) {
    QMutexLocker l(&m_mutex);
    if (m_session == log) {
        m_session = nullptr;
        g_sessionFd = -1;
    }
}

void AppLog::setSimulated(bool on) {
    QMutexLocker l(&m_mutex);
    m_simulated = on;
}

void AppLog::write(const QString& kind, QJsonObject o) {
    o["t"] = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    o["kind"] = kind;
    QMutexLocker l(&m_mutex);
    if (m_simulated) o["simulated"] = true;
    if (m_file.isOpen()) {
        m_file.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n");
        m_file.flush();
    }
    if (m_session) {
        m_session->event(o);
        g_sessionFd = m_session->fileHandle();
    }
}

// ---- handlers

static void messageHandler(QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
    if (!t_inHandler) {
        t_inHandler = true;
        static const char* names[] = {"debug", "warning", "critical", "fatal", "info"};
        QJsonObject o{{"level", names[std::min<int>(type, 4)]}, {"text", msg}};
        if (ctx.file) o["where"] = QStringLiteral("%1:%2").arg(QString::fromUtf8(ctx.file)).arg(ctx.line);
        if (type != QtDebugMsg) AppLog::instance().write("qt_message", o);
        t_inHandler = false;
    }
    if (g_previous) g_previous(type, ctx, msg);
}

static void writeCrash(const char* what) {
    char line[200];
    const double t = double(QDateTime::currentMSecsSinceEpoch()) / 1000.0;   // best effort, not async-signal-safe
    const int n = std::snprintf(line, sizeof line, "{\"t\":%.3f,\"kind\":\"crash\",\"text\":\"%s\"}\n", t, what);
    for (int fd : {g_appFd.load(), g_sessionFd.load()})
        if (fd >= 0 && n > 0) (void)!LOG_WRITE(fd, line, unsigned(n));
}

static void signalHandler(int sig) {
    const char* what = sig == SIGSEGV ? "signal SIGSEGV (invalid memory access)"
                       : sig == SIGABRT ? "signal SIGABRT (abort)"
                       : sig == SIGFPE ? "signal SIGFPE (arithmetic error)"
                       : sig == SIGILL ? "signal SIGILL (illegal instruction)"
                       : sig == SIGTERM ? "signal SIGTERM (terminated)"
                                        : "signal";
    writeCrash(what);
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

void AppLog::installHandlers() {
    g_previous = qInstallMessageHandler(messageHandler);
    for (int s : {SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGTERM}) std::signal(s, signalHandler);
    std::set_terminate([] {
        writeCrash("std::terminate (an exception was not caught)");
        std::signal(SIGABRT, SIG_DFL);
        std::abort();
    });
}

}  // namespace uvvis
