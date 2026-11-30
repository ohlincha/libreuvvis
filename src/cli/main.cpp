// LibreUVVisCLI: everything LibreUVVis does, as JSON on stdout, for people and AI agents.
//   LibreUVVisCLI help
//   LibreUVVisCLI <command> [--key value ...]                 run in this process (a short-lived session)
//   LibreUVVisCLI --remote [--server NAME] <command> [...]    drive the running program (GUI or serve)
//   LibreUVVisCLI serve [--name NAME] [--log-dir DIR]         a headless session for agents
// See AGENTS.md.
#include "core/api.h"
#include "core/driver.h"
#include "core/recording.h"
#include "core/session.h"
#include "core/spectrum.h"
#include "core/workflow.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>
#include <cstdio>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>
#endif

using namespace uvvis;

static bool g_pretty = false;

static void print(const QJsonObject& o) {
    const QByteArray b = QJsonDocument(o).toJson(g_pretty ? QJsonDocument::Indented : QJsonDocument::Compact);
    fwrite(b.constData(), 1, b.size(), stdout);
    if (!g_pretty) fputc('\n', stdout);
    fflush(stdout);
}

static int fail(const QString& m, int code = 1) {
    print({{"ok", false}, {"error", m}});
    return code;
}

static const char* kUsage = R"(LibreUVVisCLI )" LIBREUVVIS_VERSION R"( - UV/Vis spectrophotometers (PerkinElmer Lambda 750/900, Shimadzu UV-2101PC)
UNTESTED ON REAL HARDWARE. Output: one JSON object per line.

  help                         this text, and the session commands (JSON)
  ports                        serial ports (and the simulators)
  instruments                  instrument types, serial settings, what each can do
  spc FILE [--format csv|json] read a Shimadzu .SPC file
  convert IN OUT               .SPC/.csv -> .csv or .jdx (JCAMP-DX)
  check-recording PATH --instrument K [--swap] [--compare FILE.SPC] [--save-scans DIR]
                               check recorded traffic (LibreTap/Tick session or a LibreUVVis log) with the
                               parsers and the allowlist; lists the scans in it
  serve [--name N] [--log-dir D] [--time-scale X] [--settings FILE] [--data-root DIR]
                               a headless session on a local socket (as the GUI has)
  simulate --instrument K [--time-scale X]
                               (Linux/macOS) a simulated instrument behind a pseudo-terminal; prints its path

Measuring (autosaved to ~/LibreUVVis/<date>/<operator>/<name>_NNN.csv, with a day log):
  measure --name caffeine      blank --name water        read --nm 260,280
  series start --every 30s --for 2h --wavelengths 273,350 [--start 15:30]   series stop|status
  queue set --text "a,b,c"     queue run     queue next    queue status
  log today     operator set --name NAME     preset set --name vis|uvvis|dna     export day

Session commands (state, connect, set, scan, baseline, autozero, goto, stop, wait, spectrum, save, open, log,
plan, sim, ...; "help" lists them) run
  in this process:  LibreUVVisCLI scan --instrument uv2101pc --port sim --start 800 --end 400 --out a.csv
                    (--instrument/--port connect first; jobs are waited for; --out saves the spectrum;
                     a real port needs --yes: only once the operator has agreed; --dry-run shows what would be sent)
  in the program:   LibreUVVisCLI --remote scan --start 800 --end 400      (jobs wait unless --no-wait)
  several at once:  LibreUVVisCLI batch FILE|-     (a JSON array of {"cmd": ...} objects)
Options: --pretty (indented JSON), --server NAME (default )" "libreuvvis-<user>" R"()
)";

static QJsonValue parseValue(const QString& s) {
    if (s == "true") return true;
    if (s == "false") return false;
    if (s == "null") return QJsonValue();
    bool ok = false;
    const double d = s.toDouble(&ok);
    if (ok) return d;
    if (s.startsWith('{') || s.startsWith('[')) {
        const QJsonDocument doc = QJsonDocument::fromJson(s.toUtf8());
        if (doc.isObject()) return doc.object();
        if (doc.isArray()) return doc.array();
    }
    return s;
}

// --key value pairs (a --key followed by another --key, or at the end, is true)
static QJsonObject parseArgs(const QStringList& a, int from, QStringList* positional) {
    QJsonObject o;
    for (int i = from; i < a.size(); ++i) {
        if (a[i].startsWith("--")) {
            QString key = a[i].mid(2);
            key.replace('-', '_');
            if (key.startsWith("no_")) {
                o[key.mid(3)] = false;
                continue;
            }
            if (i + 1 < a.size() && !a[i + 1].startsWith("--")) o[key] = parseValue(a[++i]);
            else o[key] = true;
        } else if (positional) {
            positional->append(a[i]);
        }
    }
    return o;
}

static const QSet<QString> kJobs = {"connect", "scan", "baseline", "autozero", "goto", "read_at", "reconnect",
                                    "measure", "blank", "read", "continue", "next", "queue_next"};

// The measuring workflow (autosave, blanks, series, queue) on a session; --settings FILE and --data-root DIR
// choose where its settings and data go (default: the program's settings, ~/LibreUVVis).
static std::unique_ptr<Workflow> attachWorkflow(Session* s, const QJsonObject& args) {
    auto w = std::make_unique<Workflow>(s, args["settings"].toString(), args["data_root"].toString());
    return w;
}

// ---- local session: connect if asked, run the command, wait, save
static int runLocal(const QString& cmd, QJsonObject args) {
    Session s;
    s.setPollInterval(0);
    auto wf = attachWorkflow(&s, args);
    if (args.contains("time_scale")) s.setSimTimeScale(args["time_scale"].toDouble(1));
    if (args.contains("log_dir")) s.setLogDir(args["log_dir"].toString());
    if (args.contains("log_file")) s.handle({{"cmd", "log_file"}, {"path", args["log_file"]}});
    bool allOk = true;
    auto run = [&](QJsonObject req) {
        QJsonObject r = s.handle(req);
        if (r.value("ok").toBool() && r.value("started").toBool()) {
            const QJsonObject w = s.handle({{"cmd", "wait"}, {"timeout", args["timeout"].toDouble(3600)}});
            r["ok"] = w["ok"];
            if (w.contains("error")) r["error"] = w["error"];
            r["finished"] = w["idle"];
        }
        allOk = allOk && r.value("ok").toBool();
        return r;
    };
    QJsonObject out{{"cmd", cmd}};
    const bool wantsConnect = cmd != "connect" && args.contains("instrument") &&
                              (args.contains("port") || args["dry_run"].toBool());
    if (cmd == "connect" || wantsConnect) {
        QJsonObject c = args;
        c["cmd"] = "connect";
        const QJsonObject r = run(c);
        if (cmd != "connect") out["connect"] = r;
        else out = r;
        if (!r["ok"].toBool()) {
            out["ok"] = false;
            out["error"] = r["error"];
            out["log"] = s.handle({{"cmd", "log"}, {"tail", 40}})["entries"];
            print(out);
            return 1;
        }
    }
    if (cmd != "connect") {
        QJsonObject req = args;
        req["cmd"] = cmd;
        const QJsonObject r = run(req);
        for (auto it = r.begin(); it != r.end(); ++it) out[it.key()] = it.value();
    }
    if (allOk && args.contains("out")) {
        QJsonObject sv{{"cmd", "save"}, {"path", args["out"]}};
        if (args.contains("ordinate")) sv["ordinate"] = args["ordinate"];
        if (args.contains("which")) sv["which"] = args["which"];
        out["saved"] = run(sv);
    }
    if (kJobs.contains(cmd) || wantsConnect) out["state"] = s.state();
    if (args["dry_run"].toBool()) {   // what would have gone to the port
        QJsonArray sent;
        for (const auto& e : s.log()->since(0, 100000))
            if (e.kind == "out") sent.append(e.text);
        out["would_send"] = sent;
    }
    if (!allOk) {
        out["ok"] = false;
        out["log"] = s.handle({{"cmd", "log"}, {"tail", 40}})["entries"];
    }
    if (s.isConnected()) s.handle({{"cmd", "disconnect"}});
    print(out);
    return allOk ? 0 : 1;
}

static int runRemote(const QString& server, const QString& cmd, QJsonObject args) {
    ApiClient c(server);
    args["cmd"] = cmd;
    if (kJobs.contains(cmd) && !args.contains("wait")) args["wait"] = true;
    QJsonObject r;
    QString e;
    if (!c.request(args, &r, &e)) return fail(e);
    print(r);
    return r["ok"].toBool() ? 0 : 1;
}

static int runBatch(const QString& file, const QString& server, bool remote, const QJsonObject& opts) {
    QFile f;
    if (file == "-") {
        if (!f.open(stdin, QIODevice::ReadOnly)) return fail("can't read stdin");
    } else {
        f.setFileName(file);
        if (!f.open(QIODevice::ReadOnly)) return fail("can't open " + file);
    }
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll());
    if (!d.isArray()) return fail("batch: a JSON array of {\"cmd\": ...} objects");
    std::unique_ptr<Session> s;
    std::unique_ptr<Workflow> wf;
    if (!remote) {
        s = std::make_unique<Session>();
        s->setPollInterval(0);
        wf = attachWorkflow(s.get(), opts);
        if (opts.contains("time_scale")) s->setSimTimeScale(opts["time_scale"].toDouble(1));
    }
    int rc = 0;
    for (const QJsonValue& v : d.array()) {
        QJsonObject req = v.toObject();
        QJsonObject r;
        if (remote) {
            if (kJobs.contains(req["cmd"].toString()) && !req.contains("wait")) req["wait"] = true;
            QString e;
            if (!ApiClient(server).request(req, &r, &e)) r = {{"ok", false}, {"error", e}};
        } else {
            r = s->handle(req);
            if (r.value("ok").toBool() && r.value("started").toBool()) {
                const QJsonObject w = s->handle({{"cmd", "wait"}, {"timeout", 3600}});
                r["ok"] = w["ok"];
                if (w.contains("error")) r["error"] = w["error"];
            }
        }
        r["cmd"] = req["cmd"];
        print(r);
        if (!r.value("ok").toBool()) {
            rc = 1;
            if (!req["continue_on_error"].toBool()) break;
        }
    }
    if (s && s->isConnected()) s->handle({{"cmd", "disconnect"}});
    wf.reset();
    return rc;
}

static int checkRecording(const QString& path, const QJsonObject& a) {
    const QString kind = normalizeKind(a["instrument"].toString());
    if (kind.isEmpty()) return fail("--instrument lambda750|uv2101pc", 2);
    QVector<RecordedChunk> chunks;
    QString e;
    if (!readRecording(path, &chunks, &e, a["swap"].toBool())) return fail(e);
    QVector<Spectrum> scans;
    QJsonObject o = analyzeRecording(kind, chunks, &scans);
    o["ok"] = true;
    o["instrument"] = kind;
    if (a.contains("compare")) {   // a vendor file: does a scan match it?
        Spectrum f;
        if (!readSpectrumFile(a["compare"].toString(), &f, &e)) return fail(e);
        QJsonArray cmp;
        for (int i = 0; i < scans.size(); ++i) {
            if (scans[i].size() != f.size()) {
                cmp.append(QJsonObject{{"scan", i}, {"points", scans[i].size()}, {"file_points", f.size()}});
                continue;
            }
            double maxdiff = 0;
            for (int j = 0; j < f.size(); ++j) maxdiff = std::max(maxdiff, std::abs(scans[i].y[j] - f.y[j]));
            cmp.append(QJsonObject{{"scan", i}, {"points", f.size()}, {"max_abs_difference", maxdiff}});
        }
        o["compare"] = cmp;
    }
    if (a.contains("save_scans")) {
        QDir().mkpath(a["save_scans"].toString());
        for (int i = 0; i < scans.size(); ++i)
            writeCsv(scans[i], QDir(a["save_scans"].toString()).filePath(QStringLiteral("scan%1.csv").arg(i + 1)), &e);
    }
    print(o);
    return 0;
}

#ifdef Q_OS_UNIX
static int simulatePty(const QJsonObject& a) {
    const QString kind = normalizeKind(a["instrument"].toString());
    auto sim = makeSimulator(kind);
    if (!sim) return fail("--instrument lambda750|uv2101pc", 2);
    sim->setTimeScale(a["time_scale"].toDouble(1));
    const int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) return fail("no pseudo-terminal");
    const QString slave = QString::fromLocal8Bit(ptsname(master));
    const int keep = ::open(ptsname(master), O_RDWR | O_NOCTTY);   // keeps the slave side alive between clients
    termios tio;
    if (keep >= 0 && tcgetattr(keep, &tio) == 0) {
        cfmakeraw(&tio);
        tcsetattr(keep, TCSANOW, &tio);
    }
    fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);
    print({{"ok", true}, {"port", slave}, {"instrument", kind},
           {"note", "simulated " + kind + " on " + slave + "; connect with --port " + slave + " (Ctrl+C ends)"}});
    QSocketNotifier n(master, QSocketNotifier::Read);
    Simulator* sp = sim.get();
    QObject::connect(&n, &QSocketNotifier::activated, [sp, master] {
        char buf[4096];
        const ssize_t r = ::read(master, buf, sizeof buf);
        if (r > 0) sp->feed(QByteArray(buf, int(r)));
    });
    QTimer t;
    QObject::connect(&t, &QTimer::timeout, [sp, master] {
        const QByteArray b = sp->takeDue();
        if (!b.isEmpty()) {
            ssize_t w = ::write(master, b.constData(), size_t(b.size()));
            Q_UNUSED(w);
        }
    });
    t.start(2);
    return QCoreApplication::exec();
}
#endif

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName("LibreUVVis");
    QCoreApplication::setOrganizationName("LibreUVVis");
    QCoreApplication::setApplicationVersion(LIBREUVVIS_VERSION);
    QStringList a = app.arguments();
    a.removeFirst();
    // global options
    bool remote = false;
    QString server = defaultServerName();
    for (int i = 0; i < a.size();) {
        if (a[i] == "--remote") { remote = true; a.removeAt(i); }
        else if (a[i] == "--pretty") { g_pretty = true; a.removeAt(i); }
        else if (a[i] == "--server" && i + 1 < a.size()) { server = a[i + 1]; remote = true; a.remove(i, 2); }
        else ++i;
    }
    if (a.isEmpty() || a[0] == "--help" || a[0] == "-h") {
        fputs(kUsage, stdout);
        return a.isEmpty() ? 2 : 0;
    }
    if (a[0] == "--version" || a[0] == "version") {
        print({{"ok", true}, {"version", LIBREUVVIS_VERSION}});
        return 0;
    }
    QString cmd = a[0];
    // two words: "series start", "queue next", "log today", "operator set", "preset set", "export day"
    static const QSet<QString> two = {"series_start", "series_stop", "series_status", "queue_set", "queue_run",
                                      "queue_next", "queue_status", "queue_skip", "log_today", "operator_set",
                                      "preset_set", "export_day", "sample_set"};
    if (a.size() > 1 && two.contains(cmd + "_" + a[1])) {
        cmd += "_" + a[1];
        a.removeAt(1);
    }
    QStringList pos;
    const QJsonObject args = parseArgs(a, 1, &pos);

    if (cmd == "help") {
        fputs(kUsage, stdout);
        print({{"ok", true}, {"commands", Session::commandHelp()}});
        return 0;
    }
    if (cmd == "spc") {
        if (pos.isEmpty()) return fail("spc FILE", 2);
        Spectrum s;
        QString e;
        if (!readShimadzuSpc(pos[0], &s, &e)) return fail(e);
        if (args["format"].toString() == "csv") {
            const QByteArray b = toCsv(s);
            fwrite(b.constData(), 1, b.size(), stdout);
            return 0;
        }
        print({{"ok", true}, {"spectrum", s.toJson(args["points"].toBool(true))}});
        return 0;
    }
    if (cmd == "convert") {
        if (pos.size() < 2) return fail("convert IN OUT", 2);
        Spectrum s;
        QString e;
        if (!readSpectrumFile(pos[0], &s, &e) || !saveSpectrumFile(s, pos[1], &e)) return fail(e);
        print({{"ok", true}, {"path", pos[1]}, {"points", s.size()}});
        return 0;
    }
    if (cmd == "check-recording") {
        if (pos.isEmpty()) return fail("check-recording PATH --instrument lambda750|uv2101pc", 2);
        return checkRecording(pos[0], args);
    }
    if (cmd == "serve") {
        Session s;
        auto wf = attachWorkflow(&s, args);
        if (args.contains("time_scale")) s.setSimTimeScale(args["time_scale"].toDouble(1));
        QString logDir = args["log_dir"].toString();
        if (logDir.isEmpty())
            logDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/logs";
        s.setLogDir(logDir);
        ApiServer api(&s);
        QString e;
        const QString name = args["name"].toString(defaultServerName());
        if (!api.listen(name, &e)) return fail(e);
        print({{"ok", true}, {"serving", name}, {"log_dir", logDir},
               {"note", "headless session; drive it with LibreUVVisCLI --server " + name + " <command>"}});
        return app.exec();
    }
    if (cmd == "simulate") {
#ifdef Q_OS_UNIX
        return simulatePty(args);
#else
        return fail("simulate needs a pseudo-terminal (Linux/macOS); use --port sim instead");
#endif
    }
    if (cmd == "batch") {
        if (pos.isEmpty()) return fail("batch FILE|-", 2);
        return runBatch(pos[0], server, remote, args);
    }
    if (remote) return runRemote(server, cmd, args);
    return runLocal(cmd, args);
}
