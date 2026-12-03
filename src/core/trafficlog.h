#pragma once
// Full traffic log: every byte sent and received, timestamped, plus notes (what the driver was doing, refusals).
// Kept in memory (the last 200000 entries) and, when a file is set, appended as LibreTap session events
// (events.jsonl: {"t","kind":"data","src":"port","dir":"out"|"in","hex"}), so LibreTap can read it too.
// Thread-safe: the driver writes from the worker thread, the GUI and the API read.
#include <QByteArray>
#include <QFile>
#include <QJsonObject>
#include <QMutex>
#include <QString>
#include <QVector>
#include <deque>

namespace uvvis {

struct TrafficEntry {
    qint64 seq = 0;
    double t = 0;           // seconds since 1970 (UTC)
    QString kind;           // "out" (to the instrument), "in" (from it), "note", "error"
    QByteArray bytes;       // for out/in
    QString text;           // for notes; for out/in a readable rendering of the bytes
    bool dryRun = false;    // out: not sent (dry run; the simulator answered)
    QJsonObject toJson() const;
};

class TrafficLog {
public:
    explicit TrafficLog(int capacity = 200000) : m_capacity(capacity) {}
    // Append events to this file (LibreTap session format). An empty path stops writing.
    bool setFile(const QString& path, QString* error = nullptr);
    QString file() const;

    void data(const QString& dir, const QByteArray& bytes, bool dryRun = false);
    void note(const QString& text);
    void error(const QString& text);
    // A troubleshooting entry (UI action, dialog, command, job, context…) written to the file only; "t" is added.
    void event(QJsonObject o);
    // Something the instrument should have answered and did not within its time: an error, flagged "timeout".
    void timeout(const QString& text);
    int fileHandle() const;   // the open file's descriptor (-1: none), for the crash handler

    QVector<TrafficEntry> since(qint64 afterSeq, int max = 1000) const;   // entries with seq > afterSeq
    QVector<TrafficEntry> tail(int n) const;
    qint64 lastSeq() const;
    void clear();

    // Bytes as readable text: printable ASCII as is, others as <ENQ>, <06>, \n.
    static QString render(const QByteArray& bytes);

private:
    void add(TrafficEntry e);
    mutable QMutex m_mutex;
    std::deque<TrafficEntry> m_entries;
    int m_capacity;
    qint64 m_seq = 0;
    QFile m_file;
};

}  // namespace uvvis
