// LibreUVVisCLI: everything LibreUVVis does, as JSON on stdout, for people and AI agents.
//   LibreUVVisCLI help
//   LibreUVVisCLI <command> [--key value ...]                 run in this process (a short-lived session)
//   LibreUVVisCLI --remote [--server NAME] <command> [...]    drive the running program (GUI or serve)
//   LibreUVVisCLI serve [--name NAME] [--log-dir DIR]         a headless session for agents
// See AGENTS.md.
#include "core/api.h"
#include "core/gbctest.h"
#include "core/lambda.h"
#include "core/shimadzu.h"
#include "core/trafficlog.h"
#include "core/vwr.h"
#include "core/driver.h"
#include "core/recording.h"
#include "core/session.h"
#include "core/spectrum.h"
#include "core/workflow.h"

#include <csignal>
#include <QtGlobal>
#ifndef Q_OS_WIN
#include <fcntl.h>
#include <unistd.h>
#endif
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QDateTime>
#include <QJsonDocument>
#include <QSerialPort>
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

static const char* kUsage = R"(LibreUVVisCLI )" LIBREUVVIS_VERSION R"( - UV/Vis spectrophotometers (PerkinElmer Lambda 750/900, Shimadzu UV-2101PC, GBC UV/VIS 920, VWR UV-3100PC). C. André Ohlin, Umeå University
Output: one JSON object per line.

  help                         this text, and the session commands (JSON)
  ports                        serial ports (and the simulators)
  instruments                  instrument types, serial settings, what each can do
  spc FILE [--format csv|json] read a Shimadzu .SPC file
  convert IN OUT [--unit U] [--decimal-comma|--comma-separated]
                               .SPC/.UVD/.csv -> .csv or .jdx (JCAMP-DX)
  open --path FILE [--unit absorbance|transmittance|raw] [--decimal-comma|--comma-separated]
                               read a file: every data column of a CSV is a spectrum (SD, error, n left out);
                               --unit for columns without one (else the preselection, with a note); a first
                               line such as "400,5,0,25" without a header needs one of the two comma options
                               (with --remote: shown in the window, all columns); %T/%R converted to the
                               first column's A (or A to its %T/%R), other units listed, not shown
                               (convert writes the first column only)
  check-recording PATH --instrument K [--swap] [--compare FILE.SPC] [--save-scans DIR]
                               check recorded traffic (LibreTap/Tick session or a LibreUVVis log) with the
                               parsers and the allowlist; lists the scans in it
  serve [--name N] [--log-dir D] [--time-scale X] [--settings FILE] [--data-root DIR]
                               a headless session on a local socket (as the GUI has)
  emulate --instrument K --port COM3|/dev/ttyUSB0|pty [--cold] [--sample] [--log FILE] [--answer "Q=Q1,..."]
                               play the instrument for its vendor program (null-modem cable, or a pty for Wine);
                               prints every command it sends, known=false for ones LibreUVVis does not know yet
  simulate --instrument K [--time-scale X]
                               (Linux/macOS) a simulated instrument behind a pseudo-terminal; prints its path;
                               simulation controls on standard input, one {"key": K, "value": V} per line

  gbc-test --port /dev/ttyUSB0|sim:gbc920 [--log DIR] [--time-scale X] [COMMAND ...]
                               GBC UV/VIS 920: try what the driver has not yet been seen to do, one step at a time,
                               with somebody beside the instrument (beams empty, compartment closed). Without a
                               COMMAND it reads commands from standard input: list, status, next, step N, init, rest,
                               summary, quit; "go" after a step that moves something. The first step only asks.

Measuring (autosaved to ~/LibreUVVis/<date>/<operator>/<name>_NNN.csv, with a day log):
  measure --name caffeine      blank --name water        read --nm 260,280
  series start --every 30s --for 2h --wavelengths 273,350 [--start 15:30]   series stop|status
  queue set --text "a,b,c"     queue run     queue next    queue status
  log today     operator set --name NAME     preset set --name vis|uvvis     export day

Listening only (sends nothing; every frame and gap logged):
  connect --instrument vwr --port /dev/ttyUSB0 --listen 30 --yes [--log-file FILE]     (--listen 1: until Ctrl+C)

Session commands (state, connect, set, scan, baseline, autozero, goto, stop, wait, spectrum, save, open, log,
plan, sim, ...; "help" lists them) run
  in this process:  LibreUVVisCLI scan --instrument uv2101pc --port sim --start 800 --end 400 --out a.csv
                    (--instrument/--port connect first; jobs are waited for; --out saves the spectrum;
                     a real port needs --yes: only once the operator has agreed; --dry-run shows what would be sent)
  the window:       LibreUVVisCLI --remote commands [TEXT]      every button, field and menu entry has a command
                    LibreUVVisCLI --remote panel.measure        (also: window, answer CHOICE, picture FILE.png, simulator on)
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
            static const QSet<QString> kText = {"serial", "vwr_serial"};   // serial numbers stay text (leading zeros)
            if (i + 1 < a.size() && !a[i + 1].startsWith("--")) o[key] = kText.contains(key) ? QJsonValue(a[++i]) : parseValue(a[++i]);
            else o[key] = true;
        } else if (positional) {
            positional->append(a[i]);
        }
    }
    return o;
}

static const QSet<QString> kJobs = {"connect", "scan", "baseline", "autozero", "goto", "read_at", "reconnect", "instrument", "lamp",
                                    "answer_no", "measure", "blank", "read", "continue", "next", "queue_next", "skip_blank",
                                    "calib_standard", "calib_unknown", "line_scan", "check_noise", "check_wavelength", "check_dichromate"};

// How long to wait for a job when no timeout was given: a noise check lasts as long as asked (minutes, 10 by default)
// plus the blank, the moves and the end; everything else: dflt (s). An explicit timeout is kept.
static QJsonObject withTimeout(QJsonObject req, double dflt) {
    if (req.contains("timeout")) return req;
    if (req["cmd"].toString() == "check_noise") req["timeout"] = req["minutes"].toDouble(10) * 60 + 900;
    else if (dflt > 0) req["timeout"] = dflt;
    return req;
}

// The measuring workflow (autosave, blanks, series, queue) on a session; --settings FILE and --data-root DIR
// choose where its settings and data go (default: the program's settings, ~/LibreUVVis).
static std::unique_ptr<Workflow> attachWorkflow(Session* s, const QJsonObject& args) {
    auto w = std::make_unique<Workflow>(s, args["settings"].toString(), args["data_root"].toString());
    return w;
}

// Listening only: Ctrl+C (or a terminate) stops the capture, which then ends as a stop does (the log is printed).
static volatile std::sig_atomic_t s_listenStop = 0;
static void listenSignal(int sig) {
    s_listenStop = 1;
    std::signal(sig, listenSignal);   // (Windows resets it)
}

// ---- local session: connect if asked, run the command, wait, save
static int runLocal(const QString& cmd, QJsonObject args) {
    Session s;
    s.setPollInterval(0);
    auto wf = attachWorkflow(&s, args);
    if (args.contains("time_scale")) s.setSimTimeScale(args["time_scale"].toDouble(1));
    if (args.contains("log_dir")) s.setLogDir(args["log_dir"].toString());
    if (args.contains("log_file")) {
        const QJsonObject lf = s.handle({{"cmd", "log_file"}, {"path", args["log_file"]}});
        if (!lf["ok"].toBool()) {
            print({{"cmd", cmd}, {"ok", false}, {"error", lf["error"]}});
            return 1;
        }
    }
    bool allOk = true;
    auto run = [&](QJsonObject req) {
        QJsonObject r = s.handle(req);
        if (r.value("ok").toBool() && r.value("started").toBool() && r.value("job").toString() == "listen") {
            // until it ends by itself (listen=SECONDS) or Ctrl+C, however long
            s_listenStop = 0;
            const auto oldInt = std::signal(SIGINT, listenSignal);
            const auto oldTerm = std::signal(SIGTERM, listenSignal);
            while (s.isBusy()) {
                s.waitIdle(200);
                if (s_listenStop) {
                    s_listenStop = 0;
                    s.handle({{"cmd", "stop"}});
                }
            }
            std::signal(SIGINT, oldInt);
            std::signal(SIGTERM, oldTerm);
        }
        if (r.value("ok").toBool() && r.value("started").toBool()) {
            const QJsonObject w = s.handle({{"cmd", "wait"}, {"timeout", withTimeout(req, args["timeout"].toDouble(3600))["timeout"].toDouble(3600)}});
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
    if (cmd == "connect" && args.contains("listen")) out["log"] = s.handle({{"cmd", "log"}, {"tail", 20000}})["entries"];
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
    if ((cmd == "open" || cmd == "save") && args.contains("path"))   // the program's folder is not ours
        args["path"] = QFileInfo(args["path"].toString()).absoluteFilePath();
    if (kJobs.contains(cmd) && !args.contains("wait")) args["wait"] = true;
    if (args["wait"].toBool()) args = withTimeout(args, 0);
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
            if (req["wait"].toBool()) req = withTimeout(req, 0);
            QString e;
            if (!ApiClient(server).request(req, &r, &e)) r = {{"ok", false}, {"error", e}};
        } else {
            r = s->handle(req);
            if (r.value("ok").toBool() && r.value("started").toBool()) {
                const QJsonObject w = s->handle({{"cmd", "wait"}, {"timeout", withTimeout(req, 3600)["timeout"].toDouble(3600)}});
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
    if (kind == "uv3100pc") {   // behind a port, LibreUVVis codes as for the instrument: so does the simulator
        QString te;
        if (!sim->setOption("instrument_table", true, &te)) return fail(te);
    }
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
    // simulation controls while it runs: one {"key": ..., "value": ...} per line on standard input (as the sim command)
    QSocketNotifier in(0, QSocketNotifier::Read);
    QByteArray pending;
    QObject::connect(&in, &QSocketNotifier::activated, [sp, &pending, &in] {
        char buf[4096];
        const ssize_t r = ::read(0, buf, sizeof buf);
        if (r <= 0) {
            in.setEnabled(false);
            return;
        }
        pending += QByteArray(buf, int(r));
        int nl;
        while ((nl = pending.indexOf('\n')) >= 0) {
            const QJsonObject o = QJsonDocument::fromJson(pending.left(nl)).object();
            pending.remove(0, nl + 1);
            if (o.isEmpty()) continue;
            QString e;
            const bool ok = sp->setOption(o["key"].toString(), o["value"], &e);
            print(ok ? QJsonObject{{"ok", true}, {"sim", o["key"]}} : QJsonObject{{"ok", false}, {"error", e}});
        }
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

// emulate: this computer plays the instrument, so the vendor program can be driven through every menu without the
// instrument. Every command the PC sends is printed (one JSON line each) and flagged when it is not yet known
// (not in the driver's allowlist). Unknown commands get the instrument's plain answer (UV-2101PC: ACK, then EOT).
// --port COM3|/dev/ttyUSB0: a real port (null-modem cable to the PC running the vendor program);
// --port pty (Linux/macOS): a pseudo-terminal, e.g. for the vendor program under Wine.
namespace {
struct Emulator {
    QString kind;
    std::unique_ptr<Simulator> sim;
    std::unique_ptr<Driver> drv;
    shimadzu::Parser parser;
    QByteArray line;                      // Lambda: partial line
    TrafficLog log;
    QSet<QByteArray> unknown;
    int dataFrames = 0;                   // frames streamed since the last command (printed as a count)
    QByteArray lastCmd;
    QElapsedTimer clock;
    // VWR UV-3100PC: the PC's bytes are split into frames before anything is logged or printed, so that the link
    // frame (09 with data from the key file) appears only as its command and length
    std::unique_ptr<vwr::Parser> vwrParser;

    void command(const QByteArray& c) {
        flushData();
        QString why;
        const bool known = drv->checkCommand(c, &why);
        QJsonObject o{{"t", clock.elapsed() / 1000.0}, {"pc", QString::fromLatin1(c)}, {"known", known}};
        if (!known) {
            o["why"] = why;
            if (!unknown.contains(c)) o["new"] = true;
            unknown.insert(c);
        }
        print(o);
        lastCmd = c;
    }
    void flushData() {
        if (dataFrames > 1) print({{"t", clock.elapsed() / 1000.0}, {"instrument_frames", dataFrames},
                                   {"after", QString::fromLatin1(lastCmd)}});
        dataFrames = 0;
    }
    void fromPc(const QByteArray& b) {
        if (vwrParser) {   // frames only, as text; bytes that belong to no frame only counted
            sim->feed(b);
            const qint64 skipped = vwrParser->skipped();
            for (const vwr::Frame& f : vwrParser->feed(b)) {
                flushData();
                const QString text = vwr::logText(f);
                log.note("from the PC: " + text);
                QString why;
                const bool known = drv->checkCommand(QByteArray(1, char(f.cmd)) + f.data, &why);
                QJsonObject o{{"t", clock.elapsed() / 1000.0}, {"pc", text}, {"known", known}};
                if (!known) o["why"] = why;
                print(o);
                lastCmd = QString::number(f.cmd, 16).rightJustified(2, '0').toUpper().toLatin1();   // the command
            }
            if (vwrParser->skipped() != skipped)
                log.note(QStringLiteral("from the PC: %1 bytes that belong to no frame").arg(vwrParser->skipped() - skipped));
            return;
        }
        log.data("in", b);   // "in" = from the vendor PC, as seen by the instrument
        sim->feed(b);
        if (kind == "uv2101pc") {
            for (const shimadzu::Token& t : parser.feed(b)) {
                if (t.type == shimadzu::Token::Frame) command(t.payload);
                else if (t.type == shimadzu::Token::BadFrame) print({{"pc_bad_frame", QString::fromLatin1(t.payload)}});
                else if (t.type == shimadzu::Token::Esc) { /* ESC EOT / ESC ENQ / ESC J..: shown by the next token */ }
            }
            if (b.contains("\x1b\x04")) print({{"t", clock.elapsed() / 1000.0}, {"pc", "ESC EOT (link check)"}, {"known", true}});
            // ESC ENQ also starts commands sent with ESC (J1..J4); it is a Stop only while a scan streams
            if (b.contains("\x1b\x05") && dataFrames > 0 && (lastCmd.startsWith('L') || lastCmd.startsWith('M')))
                print({{"t", clock.elapsed() / 1000.0}, {"pc", "ESC ENQ (stop)"}, {"after_frames", dataFrames}, {"known", true}});
        } else {
            line += b;
            int nl;
            while ((nl = line.indexOf('\n')) >= 0) {
                QByteArray l = line.left(nl).trimmed();
                line.remove(0, nl + 1);
                if (!l.isEmpty()) command(l);
            }
        }
    }
    void toPc(const QByteArray& b) {
        log.data("out", b);
        dataFrames += int(b.count(kind == "uv2101pc" ? '\0' : '\n'));
    }
};
}  // namespace

static int emulate(const QJsonObject& a) {
    Emulator em;
    em.kind = normalizeKind(a["instrument"].toString());
    em.sim = makeSimulator(em.kind);
    em.drv = makeDriver(em.kind);
    if (!em.sim || !em.drv) return fail("--instrument lambda750|uv2101pc", 2);
    if (em.kind == "uv3100pc") {   // the vendor program codes its frames with the instrument's table: so does the simulator
        em.vwrParser = std::make_unique<vwr::Parser>(vwr::instrumentTable(), vwr::kFromPc, vwr::pcCodes());
        QString te;
        if (!em.sim->setOption("instrument_table", true, &te)) return fail(te);
    }
    const QString port = a["port"].toString();
    if (port.isEmpty()) return fail("--port COM3|/dev/ttyUSB0|pty", 2);
    for (const QString& k : {QStringLiteral("cold"), QStringLiteral("sample"), QStringLiteral("self_test_s"), QStringLiteral("answer")})
        if (a.contains(k)) {
            QString e;
            if (!em.sim->setOption(k, a[k], &e)) return fail(e);
        }
    em.sim->setTimeScale(a["time_scale"].toDouble(1));
    QString logPath = a["log"].toString();
    if (logPath.isEmpty())
        logPath = QDir::current().filePath("emulate-" + em.kind + "-" +
                                           QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".jsonl");
    QString e;
    if (!em.log.setFile(logPath, &e)) return fail(e);
    em.clock.start();
    Emulator* ep = &em;
    QTimer t;
    const SerialSettings ss = em.drv->serialSettings();
    std::unique_ptr<QSerialPort> sp;
    std::function<void(const QByteArray&)> write;
#ifdef Q_OS_UNIX
    std::unique_ptr<QSocketNotifier> notifier;
    int master = -1;
    if (port == "pty") {
        master = posix_openpt(O_RDWR | O_NOCTTY);
        if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) return fail("no pseudo-terminal");
        const int keep = ::open(ptsname(master), O_RDWR | O_NOCTTY);
        termios tio;
        if (keep >= 0 && tcgetattr(keep, &tio) == 0) {
            cfmakeraw(&tio);
            tcsetattr(keep, TCSANOW, &tio);
        }
        fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);
        e = QString::fromLocal8Bit(ptsname(master));
        notifier = std::make_unique<QSocketNotifier>(master, QSocketNotifier::Read);
        QObject::connect(notifier.get(), &QSocketNotifier::activated, [ep, master] {
            char buf[4096];
            const ssize_t r = ::read(master, buf, sizeof buf);
            if (r > 0) ep->fromPc(QByteArray(buf, int(r)));
        });
        write = [master](const QByteArray& b) { ssize_t w = ::write(master, b.constData(), size_t(b.size())); Q_UNUSED(w); };
    }
#endif
    if (!write) {
        sp = std::make_unique<QSerialPort>();
        sp->setPortName(port);
        sp->setBaudRate(ss.baud);
        sp->setDataBits(ss.dataBits == 7 ? QSerialPort::Data7 : QSerialPort::Data8);
        sp->setParity(ss.parity == 'O' ? QSerialPort::OddParity : ss.parity == 'E' ? QSerialPort::EvenParity : QSerialPort::NoParity);
        sp->setStopBits(ss.stopBits == 2 ? QSerialPort::TwoStop : QSerialPort::OneStop);
        sp->setFlowControl(QSerialPort::NoFlowControl);
        if (!sp->open(QIODevice::ReadWrite)) return fail("can't open " + port + ": " + sp->errorString());
        sp->setRequestToSend(true);
        sp->setDataTerminalReady(true);
        QSerialPort* p = sp.get();
        QObject::connect(p, &QSerialPort::readyRead, [ep, p] { ep->fromPc(p->readAll()); });
        write = [p](const QByteArray& b) { p->write(b); };
        e = port;
    }
    QObject::connect(&t, &QTimer::timeout, [ep, &write] {
        const QByteArray b = ep->sim->takeDue();
        if (!b.isEmpty()) {
            write(b);
            ep->toPc(b);
        }
    });
    t.start(2);
    em.log.note("emulating " + em.kind + " on " + e + " (" + ss.describe() + ")");
    print({{"ok", true}, {"emulating", em.kind}, {"port", e}, {"serial", ss.describe()}, {"log", logPath},
           {"note", "start the vendor program on this port (null-modem cable for a real port); every command it "
                    "sends is printed; known=false marks commands LibreUVVis does not know yet. Ctrl+C ends."}});
    return QCoreApplication::exec();
}

// ---- gbc-test: the instrument test of the GBC UV/VIS 920
// Ctrl-C or a closed terminal: a running step ends with the instrument put to rest, and so does the wait
// for the next command (on Windows the program just ends there).
static volatile std::sig_atomic_t s_gbcStep = 0;
static void gbcSignal(int sig) {
    if (s_gbcStep) {
        GbcTest::interrupt();
        std::signal(sig, gbcSignal);   // (Windows resets it)
        return;
    }
#ifndef Q_OS_WIN
    const int none = ::open("/dev/null", O_RDONLY);   // waiting for a command: the input ends, and the program with it
    if (none >= 0 && ::dup2(none, 0) == 0) {
        GbcTest::interrupt();
        return;
    }
#endif
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

static int gbcTest(const QStringList& words, const QJsonObject& args) {
    const QString port = args["port"].toString();
    for (auto it = args.begin(); it != args.end(); ++it)   // before the port is opened: --dry-run would otherwise be ignored
        if (!QStringList{"port", "log", "time_scale", "go", "holder", "blocked_cell", "cell_spacing"}.contains(it.key()))
            return fail("gbc-test has no option --" + QString(it.key()).replace('_', '-')
                        + (it.key() == "dry_run" ? " (a step without --go only tells what it would do)" : ""), 2);
    if (port.isEmpty() || port == "true") return fail("gbc-test --port /dev/ttyUSB0 (or sim:gbc920)", 2);
    QString dir = args["log"].toString();
    if (dir.isEmpty() || dir == "true") dir = QDir::homePath() + "/LibreUVVis/gbc-test";
    if (!QDir().mkpath(dir)) return fail("can't make the folder " + dir);
    TrafficLog log;
    QString e;
    const QString file = dir + "/" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz") + ".jsonl";
    if (!log.setFile(file, &e)) return fail("no log, no test: " + e);
    std::unique_ptr<Transport> io;
    const bool sim = port == "sim" || port == "sim:gbc920";
    if (sim) {
        auto s = std::make_unique<Gbc920Simulator>();
        s->setTimeScale(args["time_scale"].toDouble(1));
        for (const char* k : {"blocked_cell", "cell_spacing"})   // the simulator's holder
            if (args.contains(k)) s->setOption(k, args[k].toVariant().toDouble(), nullptr);
        io = std::make_unique<SimTransport>(std::move(s), false);
    } else {
        if (args.contains("blocked_cell") || args.contains("cell_spacing")) return fail("blocked-cell and cell-spacing are for the simulator", 2);
        io = std::make_unique<SerialTransport>(port, Gbc920Driver().serialSettings());
    }
    io->setLog(&log);
    if (!io->open(&e)) return fail(e);
    GbcTest test(io.get(), port, dir + "/results.json", print);
    print({{"event", "open"}, {"port", io->describe()}, {"log", file}, {"results", dir + "/results.json"},
           {"note", "nothing has been sent yet"}});
    GbcTest::clearInterrupt();
    s_gbcStep = 0;
    for (int s : {SIGINT, SIGTERM
#ifndef Q_OS_WIN
                  , SIGHUP
#endif
                  })
        std::signal(s, gbcSignal);
#ifndef Q_OS_WIN
    std::signal(SIGPIPE, SIG_IGN);   // nobody reads any more: the step still ends properly
#endif
    const auto handle = [&](const QJsonObject& req) {
        s_gbcStep = 1;
        const QJsonObject r = test.handle(req);
        s_gbcStep = 0;
        return r;
    };
    bool ok = true;
    if (!words.isEmpty()) {   // one command, then the end
        QJsonObject req = GbcTest::parseLine(words.join(' '));
        for (const char* k : {"go", "holder"})
            if (args.contains(k)) req[k] = args[k];
        const QJsonObject r = handle(req);
        print(r);
        ok = r["ok"].toBool();
    } else {
        QTextStream in(stdin);
        for (QString line; in.readLineInto(&line);) {
            if (line.trimmed().isEmpty()) continue;
            const QJsonObject req = GbcTest::parseLine(line);
            if (req["cmd"].toString() == "quit") break;
            print(handle(req));
            if (GbcTest::interrupted()) break;
        }
        const bool cut = GbcTest::interrupted();
        GbcTest::clearInterrupt();
        if (cut) print(handle({{"cmd", "rest"}}));   // the lamp off; the mirror moves only with somebody's go
        const QJsonObject st = handle({{"cmd", "status"}});   // how it is left
        const QJsonObject is = st["status"].toObject();
        QJsonObject o = test.summary();
        o["ok"] = ok = !cut && st["normal"].toBool() && !is["d2_lamp"].toBool() && !is["d2_mirror"].toBool();
        o["cmd"] = "quit";
        o["left_as"] = st;
        o["settings_file"] = WorkflowSettings::defaultFile();
        o["log"] = file;
        print(o);
    }
    io->close();
    return ok ? 0 : 1;
}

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
    if (remote) {   // the window's own commands: the words as they are
        static const QStringList window{"commands", "window", "answer", "picture", "simulator"};
        const QString name = a[0].toLower();
        if (window.contains(name) || name.contains('.')) {
            QJsonObject r;
            QString e;
            const QJsonObject req{{"cmd", name}, {"args", QJsonArray::fromStringList(a.mid(1))}, {"cwd", QDir::currentPath()}, {"wait", true}};
            if (!ApiClient(server).request(req, &r, &e, 600000)) return fail(e + " (is LibreUVVis running?)", 2);
            print(r);
            return r["ok"].toBool() ? 0 : 1;
        }
    }
    if (a[0] == "--version" || a[0] == "version") {
        print({{"ok", true}, {"version", LIBREUVVIS_VERSION}, {"author", "C. André Ohlin, Umeå University"}});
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
        CsvChoices c;   // nobody to ask: options, else the preselection (with a note) or a refusal
        if (args.contains("unit") && (c.unit = unitFromWord(args["unit"].toString())).isEmpty())
            return fail("--unit absorbance|transmittance|raw", 2);
        if (args["decimal_comma"].toBool()) c.commas = "decimal";
        if (args["comma_separated"].toBool()) c.commas = "columns";
        if (args["decimal_comma"].toBool() && args["comma_separated"].toBool()) return fail("--decimal-comma or --comma-separated, not both", 2);
        QList<Spectrum> v;
        CsvInfo info;
        QString e;
        if (!readSpectraFile(pos[0], c, &v, &info, &e))
            return fail(info.commasAsked ? e + " (--decimal-comma or --comma-separated)" : e);
        QStringList notes = info.notes;
        if (!info.noUnit.isEmpty() && c.unit.isEmpty()) notes << "--unit absorbance|transmittance|raw chooses the unit.";
        if (v.size() > 1) notes << QStringLiteral("Only the first of %1 spectra written (%2); open shows them all.").arg(v.size()).arg(v.first().title);
        if (!saveSpectrumFile(v.first(), pos[1], &e)) return fail(e);
        QJsonObject o{{"ok", true}, {"path", pos[1]}, {"points", v.first().size()}};
        if (!notes.isEmpty()) o["notes"] = QJsonArray::fromStringList(notes);
        print(o);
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
        api.setQuit([] { QTimer::singleShot(0, qApp, [] { QCoreApplication::quit(); }); });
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
    if (cmd == "gbc-test") return gbcTest(pos, args);
    if (cmd == "emulate") return emulate(args);
    if (cmd == "batch") {
        if (pos.isEmpty()) return fail("batch FILE|-", 2);
        return runBatch(pos[0], server, remote, args);
    }
    if (remote) return runRemote(server, cmd, args);
    return runLocal(cmd, args);
}
