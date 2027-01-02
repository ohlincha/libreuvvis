#include "core/usage.h"

#include "core/applog.h"
#include "core/session.h"
#include "core/trafficlog.h"
#include "core/workflow.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <functional>

namespace uvvis {

static double nowEpoch() { return QDateTime::currentMSecsSinceEpoch() / 1000.0; }

static QString instrumentName(const QString& kind) {
    return kind == "lambda750" ? QStringLiteral("Lambda 750") : kind == "uv2101pc" ? QStringLiteral("UV-2101PC")
           : kind == "gbc920" ? QStringLiteral("GBC 920") : kind == "uv3100pc" ? QStringLiteral("UV-3100PC") : kind;
}

namespace usage {

QString logsDir(const QString& root) { return root + "/logs"; }
QString sessionsDir(const QString& root) { return root + "/logs/sessions"; }
QString csvFile(const QString& root) { return root + "/logs/usage.csv"; }

static const QStringList kColumns = {"start", "end", "user", "folder", "group", "instrument", "spectra", "problems",
                                     "errors", "ended", "log", "duration_min", "warnings", "level"};

static QString field(QString s) {
    s.replace('\n', ' ').replace('\r', ' ');
    if (s.contains(',') || s.contains('"')) s = '"' + s.replace('"', "\"\"") + '"';
    return s;
}

static QVector<QStringList> parseCsv(const QString& text, QChar sep, bool* closed);

// The separator: ',' as written; ';' or a tab when a spreadsheet saved the file again: the one whose header has start and log
static QChar separatorOf(const QString& text) {
    const QString first = text.left(text.indexOf('\n') < 0 ? text.size() : text.indexOf('\n'));
    for (const QChar sep : {QChar(','), QChar(';'), QChar('\t')}) {
        bool closed = true;
        QStringList head = parseCsv(first, sep, &closed).value(0);
        for (QString& h : head) h = h.trimmed();
        if (head.contains("start") && head.contains("log")) return sep;
    }
    return ',';
}

// Text of the file: UTF-8 (as written); Windows-1252 when a spreadsheet saved it so (not valid UTF-8)
static QString decodeLog(const QByteArray& all) {
    const QByteArray raw = all.startsWith("\xEF\xBB\xBF") ? all.mid(3) : all;   // (a BOM from a spreadsheet)
    const QString s = QString::fromUtf8(raw);
    if (s.toUtf8() == raw) return s;   // valid UTF-8
    static const ushort k80[32] = {0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
                                   0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178};
    QString out;
    out.reserve(raw.size());
    for (const char ch : raw) {
        const uchar b = uchar(ch);
        out += b >= 0x80 && b < 0xA0 ? QChar(k80[b - 0x80]) : QChar(b);
    }
    return out;
}

// A time as written (ISO) or as a spreadsheet writes it back ("2027-01-02 09:00"); invalid otherwise
static QDateTime timeOf(const QString& s) {
    QDateTime t = QDateTime::fromString(s.trimmed(), Qt::ISODate);
    if (!t.isValid()) t = QDateTime::fromString(QString(s.trimmed()).replace(' ', 'T'), Qt::ISODate);
    return t;
}

static QVector<QStringList> parseCsv(const QString& text, QChar sep = ',', bool* closed = nullptr) {
    QVector<QStringList> rows;
    QStringList row;
    QString cur;
    bool quoted = false;
    for (int i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (quoted) {
            if (c == '"' && i + 1 < text.size() && text[i + 1] == '"') cur += '"', ++i;
            else if (c == '"') quoted = false;
            else cur += c;
        } else if (c == '"' && cur.isEmpty()) quoted = true;   // a quote opens a cell only at its start
        else if (c == sep) row << cur, cur.clear();
        else if (c == '\n') {
            row << cur;
            cur.clear();
            rows << row;
            row.clear();
        } else if (c != '\r') cur += c;
    }
    if (!cur.isEmpty() || !row.isEmpty()) rows << (row << cur);
    if (closed) *closed = !quoted;   // false: a quote left open at the end
    return rows;
}

QByteArray toCsv(const QVector<UsageRow>& rows) {
    QString out = kColumns.join(',') + "\n";
    for (const UsageRow& r : rows) {
        const QStringList f = {r.start.toString(Qt::ISODate), r.end.toString(Qt::ISODate), r.user, r.slug, r.group,
                               r.instrument, QString::number(r.spectra), r.problems.join(" | "), QString::number(r.errors),
                               r.ended, r.log, QString::number(r.minutes()), QString::number(r.warnings),
                               QString::number(r.level())};
        QStringList q;
        for (const QString& s : f) q << field(s);
        out += q.join(',') + "\n";
    }
    return out.toUtf8();
}

QVector<UsageRow> read(const QString& root, bool* readableOut) {
    QVector<UsageRow> v;
    bool dummy = true;
    bool* readable = readableOut ? readableOut : &dummy;
    *readable = true;
    QFile f(csvFile(root));
    if (!f.exists()) return v;
    if (!f.open(QIODevice::ReadOnly)) { *readable = false; return v; }   // there, but not readable: never overwritten
    const QByteArray raw = f.readAll();
    if (raw.size() != f.size() || f.error() != QFileDevice::NoError) { *readable = false; return v; }   // read in part
    const QString text = decodeLog(raw);
    bool closed = true;
    const QVector<QStringList> rows = parseCsv(text, separatorOf(text), &closed);
    if (!closed) { *readable = false; return v; }   // a quote left open at the end
    if (rows.isEmpty()) return v;
    QStringList head = rows[0];
    for (QString& h : head) h = h.trimmed();
    if (!head.contains("start") || !head.contains("log")) {   // not the usage log's columns: kept as it is
        *readable = rows.size() == 1 && head.join(QString()).isEmpty();
        return v;
    }
    // only the log's own columns, each once, every row as wide as the header, no quote left open: else kept as it is
    // (a column a spreadsheet added would be lost, a shifted row would get another row's log name)
    QStringList once = head;
    once.removeDuplicates();
    if (once.size() != head.size()) { *readable = false; return v; }
    for (const QString& h : head)
        if (!kColumns.contains(h)) { *readable = false; return v; }
    for (int i = 1; i < rows.size(); ++i)
        if (rows[i].size() != head.size() && !rows[i].join(QString()).trimmed().isEmpty()) { *readable = false; return v; }
    for (int i = 1; i < rows.size(); ++i) {
        auto get = [&](const char* k) {
            const int c = head.indexOf(k);
            return c >= 0 && c < rows[i].size() ? rows[i][c] : QString();
        };
        UsageRow r;
        r.start = timeOf(get("start"));
        r.end = timeOf(get("end"));
        if (!r.end.isValid() && !get("end").trimmed().isEmpty()) *readable = false;   // an end time rewritten: keep the file
        r.user = get("user");
        r.slug = get("folder");
        r.group = get("group");
        r.instrument = get("instrument");
        r.spectra = get("spectra").toInt();
        if (!get("problems").isEmpty()) r.problems = get("problems").split(" | ");
        r.errors = get("errors").toInt();
        r.ended = get("ended");
        r.log = get("log");
        r.warnings = get("warnings").toInt();
        r.worst = get("level").toInt();
        if (r.start.isValid()) v << r;
        else if (!rows[i].join(QString()).trimmed().isEmpty()) *readable = false;   // a date rewritten ("02/01/2027 09:00"): keep the file
    }
    if (!*readable) v.clear();   // not a part of it either
    return v;
}

QString unreadableText(const QString& root) {
    return QDir::toNativeSeparators(csvFile(root)) +
           " could not be read (changed by another program?). It is kept as it is and this session is not added to it: "
           "save it again as CSV with its columns (start, ..., log), or move it away to start a new log.";
}

bool upsert(const QString& root, const UsageRow& row, QString* error) {
    bool readable = true;
    QVector<UsageRow> rows = read(root, &readable);
    if (!readable) {   // never replace a log that can't be read with the one new row
        if (error) *error = unreadableText(root);
        return false;
    }
    bool found = false;
    for (UsageRow& r : rows)
        if (!row.log.isEmpty() && r.log == row.log) {
            r = row;
            found = true;
        }
    if (!found) rows << row;
    QDir().mkpath(logsDir(root));
    QSaveFile f(csvFile(root));
    if (!f.open(QIODevice::WriteOnly) || f.write(toCsv(rows)) < 0 || !f.commit()) {
        if (error) *error = "can't write " + csvFile(root);
        return false;
    }
    return true;
}

static QString compact(const QJsonValue& v) {
    if (v.isString()) return v.toString();
    if (v.isObject()) return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    if (v.isArray()) return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    if (v.isBool()) return v.toBool() ? QStringLiteral("on") : QStringLiteral("off");
    return QString::number(v.toDouble());
}

static QString firstUpper(const QString& s) { return s.left(1).toUpper() + s.mid(1); }

QString describe(const QJsonObject& e) {
    const QString k = e["kind"].toString();
    if (k == "sign_in")
        return "Signed in: " + e["user"].toString() + (e["group"].toString().isEmpty() ? QString() : " (" + e["group"].toString() + ")");
    if (k == "sign_out") return firstUpper(e["how"].toString());
    if (k == "connect") return "Connected to the " + e["instrument"].toString();
    if (k == "disconnect") return "Disconnected";
    if (k == "measurement") {
        QString s = firstUpper(e["type"].toString()) + " " + e["name"].toString() + " saved: " + e["file"].toString();
        if (!e["settings"].toString().isEmpty()) s += " · " + e["settings"].toString();
        if (!e["note"].toString().isEmpty()) s += " · " + e["note"].toString();
        if (e["blank_skipped"].toBool()) s += " · no blank";
        return s;
    }
    if (k == "error") return "Error (" + e["job"].toString() + "): " + e["error"].toString();
    if (k == "aborted") return firstUpper(e["job"].toString()) + " aborted";
    if (k == "problem") return "Problem reported: " + e["note"].toString();
    if (k == "traffic") return (e["dir"].toString() == "out" ? "→ " : "← ") + e["text"].toString();
    if (k == "traffic_note") return "· " + e["text"].toString();
    if (k == "traffic_error") return "· Error: " + e["text"].toString();
    if (k == "timeout") return "· No answer in time: " + e["text"].toString();
    if (k == "job" || k == "procedure")
        return firstUpper(e["job"].toString()) + (e["ok"].toBool() ? " done" : " failed") +
               (e["error"].toString().isEmpty() ? QString() : ": " + e["error"].toString());
    if (k == "command") {
        const QJsonObject r = e["request"].toObject();
        QStringList args;
        for (auto it = r.begin(); it != r.end(); ++it)
            if (it.key() != "cmd") args << it.key() + "=" + compact(it.value());
        return "Command " + r["cmd"].toString() + (args.isEmpty() ? QString() : " " + args.join(' ')) +
               (e["ok"].toBool() ? QString() : ": " + e["error"].toString());
    }
    if (k == "ui") {
        const QString c = e["control"].toString();
        QString s = (c == "menu" ? QStringLiteral("Menu: ") : c == "key" ? QStringLiteral("Key: ") : QStringLiteral("Pressed: ")) +
                    (c == "key" ? e["key"].toString() : e["text"].toString());
        if (e.contains("value")) s += " = " + compact(e["value"]);
        return s;
    }
    if (k == "dialog") return "Dialog " + e["title"].toString() + ": " + e["text"].toString().simplified();
    if (k == "dialog_answer") return "Answer (" + e["title"].toString() + "): " + e["answer"].toString();
    if (k == "message") return "Message: " + e["text"].toString();
    if (k == "setting") return "Setting " + e["key"].toString() + ": " + compact(e["old"]) + " → " + compact(e["new"]);
    if (k == "start") return "Program started";
    if (k == "exit") return "Program closed";
    if (k == "crash") return "Program crashed: " + e["text"].toString();
    if (k == "previous_run") return "The previous run did not end normally";
    if (k == "qt_message") return "Program message (" + e["level"].toString() + "): " + e["text"].toString();
    if (k == "report") return "Problem report: " + e["note"].toString();
    if (k == "report_saved") return "Problem report saved: " + e["path"].toString();
    return k + " " + QString::fromUtf8(QJsonDocument(e).toJson(QJsonDocument::Compact));
}

int level(const QJsonObject& e) {
    const QString k = e["kind"].toString(), text = e["text"].toString();
    static const QRegularExpression slow(QStringLiteral("timeout|timed out|retry|retrying|slow"), QRegularExpression::CaseInsensitiveOption);
    if (k == "error" || k == "traffic_error" || k == "crash") return 2;
    if (k == "problem" || k == "aborted" || k == "timeout" || k == "previous_run" || k == "report") return 1;
    if (k == "job" || k == "procedure") {
        if (e["ok"].toBool()) return 0;
        const QString err = e["error"].toString();
        return err == "stopped" ? 0 : err == "aborted" ? 1 : 2;
    }
    if (k == "command") return e["ok"].toBool() ? 0 : 1;
    if (k == "measurement") return e["blank_skipped"].toBool() ? 1 : 0;
    if (k == "qt_message") return e["level"].toString() == "critical" || e["level"].toString() == "fatal" ? 2 : 0;
    if (k == "dialog") {
        static const QRegularExpression bad(QStringLiteral("failed|error|lost|not saved|could not"), QRegularExpression::CaseInsensitiveOption);
        return bad.match(e["title"].toString()).hasMatch() ? 1 : 0;
    }
    if (k == "traffic_note") {
        if (text.contains("failed") && !text.endsWith(": stopped")) return text.endsWith(": aborted") ? 1 : 2;
        if (text.startsWith("refused")) return 2;
        return slow.match(text).hasMatch() ? 1 : 0;
    }
    return 0;
}

int worstLevel(const QVector<QJsonObject>& events) {
    int w = 0;
    for (const QJsonObject& e : events) w = std::max(w, level(e));
    return w;
}

static void readJsonl(const QString& path, const std::function<void(const QJsonObject&)>& f) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return;
    while (!file.atEnd()) {
        const QJsonObject o = QJsonDocument::fromJson(file.readLine()).object();
        if (!o.isEmpty()) f(o);
    }
}

// the idle status polling (Lambda: SYST:STAT?, DIAG:…?; UV-2101PC: ?, R, W) and its answers are left out
static bool isPoll(const QString& text) {
    static const QRegularExpression poll(QStringLiteral("^(SYST:STAT\\?|DIAG:(MONO|SLIT):POS\\?|DIAG:IDLE:DATA\\?)|^(<ENQ>)?[?RW](<[0-9A-F]{2}>|.)?(<NUL>)?$"));
    return poll.match(text.trimmed()).hasMatch();
}

QVector<QJsonObject> readSession(const QString& root, const UsageRow& row, const QString& trafficDir, bool withTraffic,
                                 const QDateTime& until0) {
    QVector<QJsonObject> v;
    const QDateTime until = until0.isValid() ? until0 : row.end.isValid() ? row.end : QDateTime::currentDateTime();
    const double t0 = row.start.toMSecsSinceEpoch() / 1000.0 - 1, t1 = until.toMSecsSinceEpoch() / 1000.0 + 1;
    auto inside = [&](const QJsonObject& o) { return o["t"].toDouble() >= t0 && o["t"].toDouble() <= t1; };
    if (!row.log.isEmpty()) readJsonl(sessionsDir(root) + "/" + row.log, [&](const QJsonObject& o) { v << o; });
    // the troubleshooting log of those days (its copies of sign-in, sign-out and problem notes are in the session log)
    static const QSet<QString> own{"sign_in", "sign_out", "problem", "context"};
    for (QDate d = row.start.date(); d.isValid() && d <= until.date(); d = d.addDays(1))
        readJsonl(logsDir(root) + "/app-" + d.toString("yyyy-MM-dd") + ".jsonl", [&](const QJsonObject& o) {
            if (inside(o) && !own.contains(o["kind"].toString())) v << o;
        });
    // the connections' own entries (the app log's copies left out)
    if (!trafficDir.isEmpty()) {
        static const QSet<QString> connection{"data", "status", "error", "timeout", "job", "procedure", "command"};
        const QDir td(trafficDir);
        for (const QFileInfo& fi : td.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            const QString ev = fi.filePath() + "/events.jsonl";
            const QDateTime began = QDateTime::fromString(fi.fileName().left(15), "yyyyMMdd-HHmmss");
            if (!QFile::exists(ev) || (began.isValid() && began > until.addSecs(1)) ||
                QFileInfo(ev).lastModified() < row.start.addSecs(-1))
                continue;
            bool skipAnswer = false;
            readJsonl(ev, [&](const QJsonObject& o) {
                const QString k = o["kind"].toString();
                if (!connection.contains(k) || !inside(o)) return;
                if (k == "data") {
                    if (!withTraffic) return;
                    const QString text = TrafficLog::render(QByteArray::fromHex(o["hex"].toString().toLatin1()));
                    const bool out = o["dir"].toString() == "out";
                    if (out) skipAnswer = isPoll(text);
                    if (skipAnswer) {
                        if (!out) skipAnswer = false;
                        return;
                    }
                    v << QJsonObject{{"t", o["t"]}, {"kind", "traffic"}, {"dir", o["dir"]}, {"text", text.left(400)}};
                } else if (k == "status" || k == "error") {
                    if (!withTraffic && k == "status") return;
                    v << QJsonObject{{"t", o["t"]}, {"kind", k == "error" ? "traffic_error" : "traffic_note"}, {"text", o["text"]}};
                } else {
                    v << o;
                }
            });
        }
    }
    std::stable_sort(v.begin(), v.end(), [](const QJsonObject& a, const QJsonObject& b) { return a["t"].toDouble() < b["t"].toDouble(); });
    return v;
}

}  // namespace usage

UsageRecorder::UsageRecorder(Session* session, Workflow* workflow, QObject* parent)
    : QObject(parent), m_session(session), m_wf(workflow) {
    connect(session, &Session::jobFinished, this, [this](const QString& job, bool ok, const QString& err) {
        if (job == "connect" && ok) {
            if (!active()) return;
            noteInstrument();
            onEvent({{"kind", "connect"}, {"instrument", m_row.instrument.split(", ").last()}});
        } else if (job == "disconnect" && ok) {
            onEvent({{"kind", "disconnect"}});
        } else if (!ok && err == "aborted") {
            onEvent({{"kind", "aborted"}, {"job", job}});
        } else if (!ok && err != "stopped") {
            onEvent({{"kind", "error"}, {"job", job}, {"error", err}});
        }
    });
    connect(workflow, &Workflow::logged, this, [this](const QJsonObject& entry) {
        QJsonObject e{{"kind", "measurement"}, {"type", entry["kind"].toString()}, {"name", entry["name"].toString()},
                      {"file", entry["file"].toString()}};
        const QString type = entry["kind"].toString();
        if (type != "reading" && entry.contains("start_nm") && entry.contains("end_nm"))
            e["settings"] = QStringLiteral("%1–%2 nm, step %3 nm").arg(entry["start_nm"].toDouble()).arg(entry["end_nm"].toDouble())
                                .arg(entry["step_nm"].toDouble());
        if (!entry["note"].toString().isEmpty()) e["note"] = entry["note"].toString();
        e["folder"] = entry["folder"].toString();
        if (entry["blank_skipped"].toBool()) e["blank_skipped"] = true;
        onEvent(e);
    });
}

UsageRecorder::~UsageRecorder() {
    if (active()) signOut("program closed");
}

void UsageRecorder::noteInstrument() {
    const QJsonObject st = m_session->state();
    if (!st["connected"].toBool()) return;
    const QString name = instrumentName(st["instrument"].toString()) + (st["simulated"].toBool() ? " (simulator)" : "");
    QStringList v = m_row.instrument.isEmpty() ? QStringList() : m_row.instrument.split(", ");
    v.removeAll(name);
    v << name;
    m_row.instrument = v.join(", ");
}

bool UsageRecorder::signIn(const QString& name, const QString& slug, const QString& group, QString* error) {
    if (active()) signOut("signed out");
    if (!m_wf->settings().signInEnabled()) {   // switched off in Settings: no usage log
        if (error) *error = "sign-in is off";
        return false;
    }
    m_root = m_wf->store().root();
    if (!QDir().mkpath(usage::sessionsDir(m_root))) {
        if (error) *error = "can't create " + usage::sessionsDir(m_root);
        return false;
    }
    m_row = UsageRow();
    m_row.start = m_row.end = QDateTime::currentDateTime();
    m_row.user = name;
    m_row.slug = slug;
    m_row.group = group;
    m_row.log = m_row.start.toString("yyyy-MM-dd_HHmmss") + "-" + slug + ".jsonl";
    write({{"kind", "sign_in"}, {"user", name}, {"folder", slug}, {"group", group}});
    AppLog::instance().write("sign_in", {{"user", name}, {"folder", slug}, {"log", m_row.log}});
    noteInstrument();
    QString e;
    if (!usage::upsert(m_root, m_row, &e)) {
        if (error) *error = e;
        return false;
    }
    return true;
}

void UsageRecorder::signOut(const QString& how) {
    if (!active()) return;
    m_row.ended = how;
    if (how == "signed out") m_row.end = QDateTime::currentDateTime();
    write({{"kind", "sign_out"}, {"how", how}});
    AppLog::instance().write("sign_out", {{"user", m_row.user}, {"how", how}});
    m_row.worst = usage::worstLevel(usage::readSession(m_root, m_row, m_trafficDir, true, QDateTime::currentDateTime()));
    usage::upsert(m_root, m_row);
    m_row = UsageRow();
}

void UsageRecorder::problem(const QString& note) {
    if (!active() || note.trimmed().isEmpty()) return;
    write({{"kind", "problem"}, {"note", note.simplified()}});
    m_row.problems << note.simplified();
    m_row.end = QDateTime::currentDateTime();
    usage::upsert(m_root, m_row);
}

void UsageRecorder::write(QJsonObject e) {
    e["t"] = nowEpoch();
    e["time"] = QDateTime::currentDateTime().toString(Qt::ISODate);
    QFile f(usage::sessionsDir(m_root) + "/" + m_row.log);
    if (f.open(QIODevice::Append)) f.write(QJsonDocument(e).toJson(QJsonDocument::Compact) + "\n");
}

void UsageRecorder::onEvent(const QJsonObject& e) {
    if (!active()) return;
    write(e);
    const QString k = e["kind"].toString();
    if (k == "measurement") ++m_row.spectra;
    else if (k == "error") ++m_row.errors;
    if (usage::level(e) == 1 && k != "problem") ++m_row.warnings;
    m_row.end = QDateTime::currentDateTime();
    usage::upsert(m_root, m_row);
}

}  // namespace uvvis
