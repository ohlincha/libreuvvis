#include "core/trafficlog.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>

namespace uvvis {

static double nowEpoch() { return QDateTime::currentMSecsSinceEpoch() / 1000.0; }

QJsonObject TrafficEntry::toJson() const {
    QJsonObject o;
    o["seq"] = seq;
    o["t"] = t;
    o["time"] = QDateTime::fromMSecsSinceEpoch(qint64(t * 1000)).toString("HH:mm:ss.zzz");
    o["kind"] = kind;
    if (kind == "out" || kind == "in") {
        o["hex"] = QString::fromLatin1(bytes.toHex());
        o["text"] = TrafficLog::render(bytes);
        if (dryRun) o["dry_run"] = true;
    } else {
        o["text"] = text;
    }
    return o;
}

QString TrafficLog::render(const QByteArray& bytes) {
    static const char* names[] = {"NUL", "SOH", "STX", "ETX", "EOT", "ENQ", "ACK", "BEL", "BS", "HT", "LF", "VT",
                                  "FF", "CR", "SO", "SI", "DLE", "XON", "DC2", "XOFF", "DC4", "NAK", "SYN", "ETB",
                                  "CAN", "EM", "SUB", "ESC", "FS", "GS", "RS", "US"};
    QString s;
    for (int i = 0; i < bytes.size(); ++i) {
        const char c = bytes[i];
        const uchar u = uchar(c);
        int n = 1;   // a run of one control byte is folded: <NUL> ×187266
        while (i + n < bytes.size() && bytes[i + n] == c) ++n;
        if (n >= 4 && (u < 32 || u >= 127)) {
            s += (u < 32 ? QStringLiteral("<%1>").arg(names[u]) : QStringLiteral("<%1>").arg(u, 2, 16, QChar('0'))) +
                 QStringLiteral(" ×%1").arg(n);
            i += n - 1;
            continue;
        }
        if (u == '\n') s += "\\n";
        else if (u == '\r') s += "\\r";
        else if (u < 32) s += QStringLiteral("<%1>").arg(names[u]);
        else if (u == '<' || u == '\\') s += QChar(u), s += QChar(u);   // doubled, so <ENQ> can't be faked
        else if (u < 127) s += QChar(u);
        else s += QStringLiteral("<%1>").arg(u, 2, 16, QChar('0'));
    }
    return s;
}

bool TrafficLog::setFile(const QString& path, QString* error) {
    QMutexLocker lock(&m_mutex);
    if (m_file.isOpen()) m_file.close();
    if (path.isEmpty()) return true;
    QDir().mkpath(QFileInfo(path).absolutePath());
    m_file.setFileName(path);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        if (error) *error = QStringLiteral("can't write the traffic log %1: %2").arg(path, m_file.errorString());
        return false;
    }
    return true;
}

QString TrafficLog::file() const {
    QMutexLocker lock(&m_mutex);
    return m_file.isOpen() ? m_file.fileName() : QString();
}

void TrafficLog::add(TrafficEntry e) {
    QMutexLocker lock(&m_mutex);
    e.seq = ++m_seq;
    if (m_file.isOpen()) {
        QJsonObject o;
        o["t"] = e.t;
        if (e.kind == "out" || e.kind == "in") {
            o["kind"] = "data";
            o["src"] = "port";
            o["dir"] = e.kind;
            o["hex"] = QString::fromLatin1(e.bytes.toHex());
            if (e.dryRun) o["dry_run"] = true;
        } else {
            o["kind"] = e.kind == "error" ? "error" : "status";
            o["text"] = e.text;
        }
        m_file.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n");
        m_file.flush();
    }
    m_entries.push_back(std::move(e));
    while (int(m_entries.size()) > m_capacity) m_entries.pop_front();
}

void TrafficLog::data(const QString& dir, const QByteArray& bytes, bool dryRun) {
    if (bytes.isEmpty()) return;
    TrafficEntry e;
    e.t = nowEpoch();
    e.kind = dir;
    e.bytes = bytes;
    e.text = render(bytes);
    e.dryRun = dryRun;
    add(std::move(e));
}

void TrafficLog::note(const QString& text) {
    TrafficEntry e;
    e.t = nowEpoch();
    e.kind = "note";
    e.text = text;
    add(std::move(e));
}

void TrafficLog::error(const QString& text) {
    TrafficEntry e;
    e.t = nowEpoch();
    e.kind = "error";
    e.text = text;
    add(std::move(e));
}

void TrafficLog::event(QJsonObject o) {
    if (!o.contains("t")) o["t"] = nowEpoch();
    QMutexLocker lock(&m_mutex);
    if (!m_file.isOpen()) return;
    m_file.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n");
    m_file.flush();
}

void TrafficLog::timeout(const QString& text) {
    event({{"kind", "timeout"}, {"text", text}});
    error(text);
}

int TrafficLog::fileHandle() const {
    QMutexLocker lock(&m_mutex);
    return m_file.isOpen() ? m_file.handle() : -1;
}

QVector<TrafficEntry> TrafficLog::since(qint64 after, int max) const {
    QMutexLocker lock(&m_mutex);
    QVector<TrafficEntry> out;
    for (const auto& e : m_entries) {
        if (e.seq <= after) continue;
        out.append(e);
        if (out.size() >= max) break;
    }
    return out;
}

QVector<TrafficEntry> TrafficLog::tail(int n) const {
    QMutexLocker lock(&m_mutex);
    QVector<TrafficEntry> out;
    const int start = std::max(0, int(m_entries.size()) - n);
    for (int i = start; i < int(m_entries.size()); ++i) out.append(m_entries[i]);
    return out;
}

qint64 TrafficLog::lastSeq() const {
    QMutexLocker lock(&m_mutex);
    return m_seq;
}

void TrafficLog::clear() {
    QMutexLocker lock(&m_mutex);
    m_entries.clear();
}

}  // namespace uvvis
