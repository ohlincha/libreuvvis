#pragma once
// Who used the instrument and when, as in LibreIR. One row per sign-in in <data>/logs/usage.csv (written at sign-in
// and updated as the session goes on, so a crash leaves the row with its last activity), and one log per sign-in next
// to it: <data>/logs/sessions/<start>-<user>.jsonl (sign-in/out, connections, every measurement saved with its file,
// failed jobs, problem notes). The troubleshooting log is not copied: a sign-in's full log is read back from the
// app log (<data>/logs/app-<date>.jsonl: buttons, dialogs, settings) and the connections' events.jsonl (instrument
// traffic) for the sign-in's time span, merged by time.
#include <QDateTime>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QVector>
#include <algorithm>

namespace uvvis {

class Session;
class Workflow;

struct UsageRow {
    QDateTime start, end;     // end: the last activity
    QString user, slug, group;
    QString instrument;       // the instruments connected in the session ("Lambda 750 (simulator)", ...)
    int spectra = 0;          // measurements saved (blanks, spectra, readings)
    QStringList problems;     // notes from Report a problem
    int errors = 0;
    int warnings = 0;         // entries marked as warnings (see usage::level)
    int worst = 0;            // the worst entry in the whole session log (with traffic), set at sign-out
    QString ended;            // "signed out", "auto sign-out", "program closed", "" (still on, or the program stopped)
    QString log;              // the session log's file name (in logs/sessions)
    bool flagged() const { return !problems.isEmpty(); }
    // 0 normal, 1 warnings, 2 errors (the traffic light in the usage log)
    int level() const { return std::max(worst, errors ? 2 : (warnings || flagged()) ? 1 : 0); }
    int minutes() const { return start.isValid() && end.isValid() ? int(start.secsTo(end) / 60) : 0; }
};

namespace usage {
QString logsDir(const QString& dataRoot);        // <data>/logs
QString sessionsDir(const QString& dataRoot);    // <data>/logs/sessions
QString csvFile(const QString& dataRoot);        // <data>/logs/usage.csv
QVector<UsageRow> read(const QString& dataRoot, bool* readable = nullptr);   // oldest first; readable false: there but unreadable, never overwritten
QString unreadableText(const QString& dataRoot);   // what to tell the user then
bool upsert(const QString& dataRoot, const UsageRow& row, QString* error = nullptr);   // by log file name
QByteArray toCsv(const QVector<UsageRow>& rows);
// One sign-in's log: its own entries, the app log's and (withTraffic) the instrument traffic from the connection
// folders in trafficDir, from the sign-in until `until` (default: the row's end), merged by time:
// {"t", "kind", "text", ...}. Status polling is left out.
QVector<QJsonObject> readSession(const QString& dataRoot, const UsageRow& row, const QString& trafficDir,
                                 bool withTraffic = true, const QDateTime& until = {});
QString describe(const QJsonObject& event);      // one readable line
// 0 normal, 1 warning (a problem note, an abort, a timeout or retry, a warning dialog), 2 error (failed jobs and
// commands, errors from the driver, refused commands, a crash)
int level(const QJsonObject& event);
int worstLevel(const QVector<QJsonObject>& events);
}  // namespace usage

// Follows a Session and its Workflow while a user is signed in and writes the usage row and the session log.
class UsageRecorder : public QObject {
    Q_OBJECT
public:
    UsageRecorder(Session* session, Workflow* workflow, QObject* parent = nullptr);
    ~UsageRecorder() override;
    void setTrafficDir(const QString& dir) { m_trafficDir = dir; }   // the Session's log folder
    bool signIn(const QString& name, const QString& slug, const QString& group, QString* error = nullptr);
    void signOut(const QString& how);   // "signed out", "auto sign-out", "program closed"
    void problem(const QString& note);
    void activity() { if (active()) m_row.end = QDateTime::currentDateTime(); }   // input in the window
    bool active() const { return !m_row.log.isEmpty(); }
    UsageRow row() const { return m_row; }

private:
    void onEvent(const QJsonObject& e);
    void write(QJsonObject e);
    void noteInstrument();

    Session* m_session;
    Workflow* m_wf;
    UsageRow m_row;
    QString m_root, m_trafficDir;
};

}  // namespace uvvis
