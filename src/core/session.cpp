#include "core/session.h"
#include "core/vwr.h"

#include "core/applog.h"

#include <algorithm>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSerialPortInfo>
#include <QThread>
#include <QTimer>
#include <cmath>

namespace uvvis {

static QJsonObject ok(QJsonObject o = {}) {
    o["ok"] = true;
    return o;
}
static QJsonObject err(const QString& m) {
    QJsonObject o;
    o["ok"] = false;
    o["error"] = m;
    return o;
}
static double nowEpoch() { return QDateTime::currentMSecsSinceEpoch() / 1000.0; }

Session::Session(QObject* parent) : QObject(parent) {
    m_params.startNm = 800;
    m_params.endNm = 400;
    m_params.stepNm = 1.0;
    m_thread = new QThread(this);
    m_thread->setObjectName("libreuvvis-io");
    m_worker = new QObject;
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread->start();
    QMetaObject::invokeMethod(m_worker, [this] {
        m_pollTimer = new QTimer(m_worker);
        connect(m_pollTimer, &QTimer::timeout, m_worker, [this] { pollStatus(); });
    }, Qt::BlockingQueuedConnection);
}

Session::~Session() {
    AppLog::instance().clearSessionLog(&m_log);
    m_stop = true;
    QMetaObject::invokeMethod(m_worker, [this] {
        if (m_pollTimer) m_pollTimer->stop();
        if (m_driver) m_driver->disconnect();
        if (m_io) m_io->close();
        m_driver.reset();
        m_io.reset();
    }, Qt::BlockingQueuedConnection);
    m_thread->quit();
    m_thread->wait();
}

void Session::setPollInterval(int ms) {
    m_pollMs = ms;
    QMetaObject::invokeMethod(m_worker, [this, ms] {
        if (!m_pollTimer) return;
        if (ms <= 0) m_pollTimer->stop();
        else if (m_driver) m_pollTimer->start(ms);
    });
}

bool Session::isConnected() const {
    QMutexLocker l(&m_mutex);
    return m_connected;
}

QString Session::kind() const {
    QMutexLocker l(&m_mutex);
    return m_kind;
}

bool Session::isSimulated() const {
    QMutexLocker l(&m_mutex);
    return m_connected && m_simulated;
}

// Simulated data must never pass for a measurement: the mark goes into the CSV (# SIMULATED) and JCAMP (##$SIMULATED).
void Session::markSimulated(Spectrum* s) const {
    if (!m_simulated) return;
    s->meta["SIMULATED"] = m_dryRun ? QStringLiteral("dry run: not a measurement, the simulator answered, nothing was sent")
                                    : QStringLiteral("not a measurement: the simulator answered (no instrument)");
}

Spectrum Session::spectrum() const {
    QMutexLocker l(&m_mutex);
    // during a scan only its own points: never an older spectrum (the blank) labelled "Measuring…"
    return m_job == "scan" ? m_partial : m_spectrum;
}

Spectrum Session::background() const {
    QMutexLocker l(&m_mutex);
    return m_background;
}

ScanParams Session::params() const {
    QMutexLocker l(&m_mutex);
    return m_params;
}

Spectrum Session::displaySpectrum(const QString& ordinate, QString* error) const {
    Spectrum s = spectrum(), out;
    if (ordinate.isEmpty() || s.isEmpty()) return s;
    if (!s.convertedTo(ordinate, &out, error)) return s;
    return out;
}

bool Session::isActive() const { return m_busy || (m_ext && m_ext->active()); }

QJsonArray Session::readings() const {
    QMutexLocker l(&m_mutex);
    return m_readings;
}

void Session::reportResult(const QString& job, bool r, const QString& e) {
    {
        QMutexLocker l(&m_mutex);
        m_lastJob = job;
        m_lastOk = r;
        m_lastError = e;
    }
    m_log.note(QStringLiteral("%1 %2%3").arg(job, r ? "done" : "failed", e.isEmpty() ? "" : ": " + e));
    QJsonObject j{{"kind", "procedure"}, {"job", job}, {"ok", r}};
    if (!e.isEmpty()) j["error"] = e;
    m_log.event(j);
    emit stateChanged();
    checkIdle();
}

void Session::checkIdle() {
    if (!isActive()) emit idle();
}

bool Session::waitIdle(int timeoutMs) {
    if (!isActive()) return true;
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    connect(this, &Session::idle, &loop, &QEventLoop::quit);
    connect(this, &Session::jobFinished, &loop, &QEventLoop::quit);
    if (timeoutMs > 0) timer.start(timeoutMs);
    while (isActive()) {
        // exec() returns -1 at once after QCoreApplication::quit(): stop waiting instead of spinning
        if (loop.exec() < 0) break;
        if (timeoutMs > 0 && !timer.isActive()) break;
    }
    return !isActive();
}

Capabilities Session::capabilities() const {
    QMutexLocker l(&m_mutex);
    if (m_connected && m_haveLiveCaps) return m_liveCaps;
    if (auto d = makeDriver(m_kind)) return d->capabilities();
    return {};
}

QJsonObject Session::state() const {
    const QJsonObject wf = m_ext ? m_ext->state() : QJsonObject();
    QMutexLocker l(&m_mutex);
    QJsonObject o;
    if (m_ext) o["workflow"] = wf;
    o["version"] = LIBREUVVIS_VERSION;
    o["connected"] = m_connected;
    o["instrument"] = m_kind;
    if (auto d = makeDriver(m_kind)) {
        o["instrument_name"] = d->displayName();
        o["capabilities"] = d->capabilities().toJson();
        o["serial_settings"] = d->serialSettings().describe();
    }
    o["port"] = m_port;
    o["transport"] = m_transportDesc;
    o["simulated"] = m_simulated;
    o["dry_run"] = m_dryRun;
    o["identity"] = m_identity;
    if (!m_listening.isEmpty()) o["listening"] = m_listening;   // what is listened to now (the fields above: the last connection)
    if (m_identity.value("serial_match").toString() == "mismatch")   // (VWR) also in the status warnings
        o["identity_warning"] = vwr::serialMismatchText(m_identity["selected_serial"].toString(), m_identity["reported_serial"].toString());
    o["connection_key"] = connKey();   // what a blank belongs to
    QJsonObject st = m_status.toJson();
    if (m_statusTime > 0) st["age_s"] = std::round((nowEpoch() - m_statusTime) * 10) / 10;
    o["status"] = st;
    {   // warming up: only what the drivers report (UV-2101PC self-test frames after power-on; Lambda not "Ready")
        QJsonObject w{{"state", "unknown"}};
        const QString self = m_status.extra.value("self_test").toString();
        if (m_connected && m_statusTime > 0) {
            if (!self.isEmpty() && !self.startsWith("self-test 12/12")) w = {{"state", "warming up"}, {"detail", self}};
            else if (m_status.ready) w = {{"state", "ready"}};
            else w = {{"state", "not ready"}, {"detail", (m_status.phase + " " + m_status.activity).trimmed()}};
        }
        o["warm_up"] = w;
    }
    if (!m_statusError.isEmpty()) o["status_error"] = m_statusError;
    o["busy"] = bool(m_busy);
    o["job"] = m_job;
    o["progress"] = QJsonObject{{"done", m_done}, {"total", m_total}};
    o["scan_armed"] = m_scanArmed;
    if (!m_connectStep.isEmpty()) o[m_job == "connect" ? "connect_step" : "job_step"] = m_connectStep;   // what the job is doing now
    {
        QJsonObject in{{"needed", m_needsInit}, {"running", m_initRunning}, {"steps", QJsonArray::fromStringList(m_initSteps)}};
        if (m_initStartMs) {
            const double el = (QDateTime::currentMSecsSinceEpoch() - m_initStartMs) / 1000.0;
            in["elapsed_s"] = el;
            // seconds after I at which each step reported on Frankie, 2026-12-02 (275.5 s in all)
            static const double kStepT[12] = {15, 26, 47, 59, 66, 91, 105, 110, 128, 142, 244, 274};
            const int d = m_kind != "uv2101pc" ? 0 : std::clamp(m_done, 0, 12);
            // scale by how fast the steps so far came (1 on the instrument; the simulator is faster)
            const double lastAt = m_initLastStepMs ? (m_initLastStepMs - m_initStartMs) / 1000.0 : 0;
            const double scale = d > 0 && lastAt > 0 ? lastAt / kStepT[d - 1] : 1;
            const double since = el - lastAt;
            if (m_initRunning && m_kind == "uv2101pc") in["left_s"] = std::max(0.0, (kStepT[11] - (d > 0 ? kStepT[d - 1] : 0)) * scale - since);
            if (m_initRunning && m_kind == "gbc920") in["left_s"] = std::max(0, m_total - m_done);
        }
        if (m_needsInit && m_connected)
            in["text"] = "not initialised: initialise it (about 3 minutes; take all cells out and close the sample compartment)";
        o["initialise"] = in;
    }
    o["last_job"] = m_lastJob;
    o["last_ok"] = m_lastOk;
    o["last_error"] = m_lastError;
    if (!m_lineNote.isEmpty()) o["line_scan_note"] = m_lineNote;
    o["params"] = m_params.toJson();
    o["instrument_settings"] = m_instSettings;
    o["spectrum"] = m_spectrum.toJson(false);
    o["background"] = m_background.toJson(false);
    o["log_file"] = m_logFile;
    o["readings"] = m_readings;
    o["log_last_seq"] = m_log.lastSeq();
    o["untested_on_hardware"] = false;
    o["hardware_testing"] = "UV-2101PC and Lambda 750 tested 2026-12-02 (first runs)";
    return o;
}

QJsonObject Session::commandHelp() {
    const QList<QPair<QString, QString>> c = {
        {"help", "this list"},
        {"state", "everything at a glance: connection, instrument status, job, progress, parameters, capabilities"},
        {"ports", "serial ports, plus sim:lambda750, sim:uv2101pc, sim:gbc920 and sim:uv3100pc"},
        {"instruments", "the instrument types, their serial settings, capabilities and connect plans"},
        {"select", "instrument=...: the instrument to connect next, so that its settings are shown and checked (not connected)"},
        {"connect", "instrument=lambda750|uv2101pc|gbc920|uv3100pc port=<name>|sim [dry_run=true] [yes=true]  (a job). "
                    "[listen=1|SECONDS] only listens (job listen): the port opened, nothing sent, every frame and gap "
                    "logged, until stop or for SECONDS (more than 1). "
                    "UV-3100PC: [key_ini=<path>] the vendor program's key file (kept in the settings; none set: found in "
                    "UV-Vis Analyst\\config under Program Files or C:\\); [vwr_number=N] the "
                    "instrument number written on its front (see vwr_instruments), or [vwr_entry=N] the key file's entry "
                    "[vwr_serial=S] (refused if that entry has another serial number by now); "
                    "neither: the entry last linked on this port, else the file's own; one try per connect; [answer_no=7|14] answers No once to that start-up question of the instrument (7 recalibrate, "
                    "14 initialise the file system), only when the operator chose it. A UV-2101PC "
                    "that is not initialised stops the connect (initialise.needed in state) [sim_cold=true simulates that]; "
                    "Lambda simulator: [sim_module=2d|sphere] the detector module fitted (state.identity.module); "
                    "[sim_state={key: value}] simulator controls (see sim) set before connecting, e.g. {\"d2_lamp\": \"off\"}"},
        {"reset", "clear a scan left on the instrument (Lambda: SYST:STOP; UV-2101PC: nothing "
                  "to send while idle). A job"},
        {"quit", "LibreUVVisCLI serve only: disconnects (lamps as at disconnect) and ends it; refused while a job runs"},
        {"initialise", "UV-2101PC Photometer On (12-step self-test, about 4.5 min), only when the operator asks: "
                       "connects again and runs it; progress in state.initialise"},
        {"disconnect", "close the port"},
        {"set", "start= end= step= slit= integration= speed= ordinate= sample_cell= blank_cell=  (nm, nm, nm, nm, s, fast|medium|slow|very slow, "
                "A|%T|%R|E1|E2; null = the instrument's default)"},
        {"scan", "measure with the parameters (a job; Lambda: shown as A when a background exists). Refused if the blank kept does not "
                 "fit the settings; no_baseline=true: uncorrected, and the file says so"},
        {"baseline", "UV-2101PC: the instrument's baseline (M); Lambda: a background scan kept here (a job)"},
        {"autozero", "auto zero (UV-2101PC X; Lambda 0%T calibration) (a job)"},
        {"goto", "nm=<wavelength>  (a job)"},
        {"vwr_instruments", "[key_ini=<path>] [port=<name>] VWR UV-3100PC: the instruments in the key file (entry, serial "
                            "number, the number written on the front if known here, label as in the connect list; no key_ini: the "
                            "file set, else the one found as for connect), and the "
                            "entry last linked on that port"},
        {"vwr_number", "number=N serial=<serial number>  VWR UV-3100PC: the number written on that instrument's front (kept in "
                       "a file of this computer; number=0 forgets it). The window asks for it after the first link of an instrument without one"},
        {"answer_no", "question=7|14  (a job) VWR UV-3100PC: answers No once to that question when the instrument asks it after "
                      "connecting (status_error starts with \"instrument question <number>:\"); only when the operator chose it"},
        {"lamp", "name=<key from state.capabilities.lamps> on=true|false  (a job; switching off: only when asked)"},
        {"instrument", "[key=value ...]  instrument settings (state.capabilities.settings lists them); without "
                       "values: the list and what was last sent. With values: a job that sends them"},
        {"line_scan", "from=490 to=482 [step=0.1]: the deuterium lamp's light alone, both beams empty (capabilities.lines; a job)"},
        {"read_at", "nm=<wavelength>|[...] [for_s=] [in_blank_cell=true]: go to each wavelength and read the live value (a job; see readings)"},
        {"reconnect", "connect again as last time (a real port only if the operator approved it in this session)"},
        {"stop", "stop the running job (Lambda: SYST:STOP; UV-2101PC: ESC ENQ); when idle and "
                 "state.scan_armed (Lambda ERROR 140), clear the scan left armed on the instrument"},
        {"wait", "timeout=<s>: wait until the running job is done; returns its result"},
        {"spectrum", "which=current|background ordinate=A|%T|raw points=true|false"},
        {"background", "clear=true to forget the blank (UV-2101PC: its baseline stays in the instrument)"},
        {"save", "path=<file.csv|file.jdx> [which=current|background] [ordinate=A|%T|raw]"},
        {"open", "path=<file.SPC|file.csv> [unit=absorbance|transmittance|raw] [decimal_comma=true|comma_separated=true]: "
                 "show a file (the window too); every data column of a CSV is a spectrum (\"spectra\"), SD/error/n columns "
                 "left out; the first is the current spectrum; columns in another unit than the first: %T/%R converted to A, or A to the first's %T/%R (\"converted\"; points at %T <= 0 or not finite left out, \"left_out_points\"), the rest listed, not shown (\"listed\"; the window lists them unticked); unit: for columns without one (else the preselection, with a note); a first line such as "
                 "\"400,5,0,25\" without a header is refused unless decimal_comma or comma_separated says which"},
        {"log", "traffic log: since=<seq> | tail=<n> [max=<n>]: every byte both ways, timestamped, plus notes"},
        {"log_file", "path=<events.jsonl>: also append the log there (LibreTap session format)"},
        {"plan", "action=connect|scan [instrument=...]: what would be sent"},
        {"sim", "key=sample|time_scale|dichromate|unplugged|adapter_unplugged|module|lamp_change|d2_lamp|error_on|gone_on value=...: simulator controls (simulated connections only; "
                "module=2d|sphere is read at the next connect)"},
        {"poll", "interval_ms=<ms>: idle status polling (0 = off)"},
    };
    QJsonObject o;
    for (const auto& p : c) o[p.first] = p.second;
    return o;
}

static QJsonObject mergedHelp(const SessionExtension* ext) {
    QJsonObject o = Session::commandHelp();
    if (ext) {
        const QJsonObject h = ext->help();
        for (auto it = h.begin(); it != h.end(); ++it) o[it.key()] = it.value();
    }
    return o;
}

// Every command that changes something is logged with its answer (read-only queries are left out: they repeat).
QJsonObject Session::handle(const QJsonObject& r) {
    static const QSet<QString> quiet{"state", "status", "info", "help", "log", "ports", "instruments", "wait",
                                     "spectrum", "readings", "today", "plan"};
    const QString cmd = r["cmd"].toString().toLower();
    if (quiet.contains(cmd)) return handleCommand(r);
    QJsonObject out = handleCommand(r);
    QJsonObject e{{"kind", "command"}, {"request", r}, {"ok", out["ok"].toBool()}};
    if (out.contains("error")) e["error"] = out["error"];
    for (const char* k : {"path", "file", "files", "job", "name"})
        if (out.contains(k)) e[k] = out[k];
    if (!m_log.file().isEmpty()) m_log.event(e);
    else {   // no session folder yet (e.g. a connect refused before it started): the app log
        e.remove("kind");
        AppLog::instance().write("command", e);
    }
    return out;
}

QJsonObject Session::handleCommand(const QJsonObject& r) {
    const QString cmd = r["cmd"].toString().toLower();
    if (m_ext) {
        QJsonObject out;
        if (m_ext->handle(r, &out)) return out;
    }
    if (cmd == "help") return ok({{"commands", mergedHelp(m_ext)}});
    if (cmd == "state" || cmd == "status" || cmd == "info") return ok({{"state", state()}});
    if (cmd == "ports") return cmdPorts();
    if (cmd == "instruments") return cmdInstruments();
    if (cmd == "connect") return cmdConnect(r);
    if (cmd == "select") return cmdSelect(r);
    if (cmd == "disconnect") return cmdDisconnect();
    if (cmd == "set" || cmd == "params") return cmdSet(r);
    if (cmd == "scan" || cmd == "baseline" || cmd == "autozero" || cmd == "goto" || cmd == "read_at" || cmd == "line_scan")
        return cmdJob(cmd, r);
    if (cmd == "reconnect") return cmdReconnect(r);
    if (cmd == "reset") {   // the operator's Reset: clear a scan left on the instrument (Lambda: SYST:STOP)
        if (m_busy) return err("busy with " + m_job + "; stop it first");
        if (!m_driver) return err("not connected");
        m_log.note("reset asked by the operator");
        startJob("clear", [this](QString* e) { return m_driver->clearScan(e); });
        return ok({{"started", true}, {"job", "clear"}});
    }
    if (cmd == "stop" && !m_busy && m_scanArmed && m_driver) {   // nothing running: clear the armed scan
        m_log.note("stop asked while idle: clearing the scan left armed on the instrument");
        startJob("clear", [this](QString* e) { return m_driver->clearScan(e); });
        return ok({{"stopping", false}, {"clearing", true}});
    }
    if (cmd == "stop") {
        m_stop = true;
        m_log.note("stop asked");
        return ok({{"stopping", bool(m_busy)}, {"job", m_job}});
    }
    if (cmd == "wait") {
        const bool idle = waitIdle(int(r["timeout"].toDouble(600) * 1000));
        QMutexLocker l(&m_mutex);
        QJsonObject o{{"ok", idle && m_lastOk}, {"idle", idle}, {"job", m_lastJob}};
        if (!idle) o["error"] = "still busy with " + (m_job.isEmpty() ? QStringLiteral("a procedure") : m_job);
        else if (!m_lastOk) o["error"] = m_lastError;
        return o;
    }
    if (cmd == "spectrum") return cmdSpectrum(r);
    if (cmd == "background") return cmdBackground(r);
    if (cmd == "save") return cmdSave(r);
    if (cmd == "open") return cmdOpen(r);
    if (cmd == "log") return cmdLog(r);
    if (cmd == "log_file") {
        QString e;
        const QString path = r["path"].toString();
        if (!m_log.setFile(path, &e)) return err(e);
        QMutexLocker l(&m_mutex);
        m_logFile = path;
        return ok({{"log_file", path}});
    }
    if (cmd == "plan") return cmdPlan(r);
    if (cmd == "initialise" || cmd == "initialize") return cmdInitialise(r);
    if (cmd == "instrument" || cmd == "instrument_settings") return cmdInstrumentSettings(r);
    if (cmd == "lamp") {
        if (m_busy) return err("busy with " + m_job);
        if (!isConnected()) return err("not connected");
        const QString name = r["name"].toString();
        if (!r["on"].isBool() || name.isEmpty()) return err("lamp name=<lamp> on=true|false");
        const bool on = r["on"].toBool();
        startJob("lamp", [this, name, on](QString* e) {
            QJsonObject state;
            const bool okLamp = m_driver->setLamp(name, on, &state, e);
            QMutexLocker l(&m_mutex);
            for (auto it = state.begin(); it != state.end(); ++it) m_identity[it.key()] = it.value();
            m_liveCaps = m_driver->capabilities();
            return okLamp;
        });
        return ok({{"job", "lamp"}, {"started", true}, {"name", name}, {"on", on}});
    }
    if (cmd == "answer_no") {   // VWR UV-3100PC: the operator's No to a question the instrument asks after connecting
        if (m_busy) return err("busy with " + m_job);
        if (!isConnected()) return err("not connected");
        const int q = r["question"].toInt();
        if (!r["question"].isDouble() || (q != 7 && q != 14)) return err("answer_no question=7|14 (the question the instrument asks)");
        startJob("answer_no", [this, q](QString* e) {
            auto* v = dynamic_cast<VwrDriver*>(m_driver.get());
            if (!v) {
                *e = "only the VWR UV-3100PC asks start-up questions";
                return false;
            }
            return v->answerNo(q, e);
        });
        return ok({{"job", "answer_no"}, {"started", true}, {"question", q}});
    }
    if (cmd == "vwr_instruments") {
        const QString ini = r.contains("key_ini") ? r["key_ini"].toString() : vwr::usableKeyIni();   // set, else found
        QVector<vwr::KeyEntry> entries;
        int index = 0;
        QString e;
        if (!vwr::keyEntries(ini, &entries, &index, &e)) return err(e);
        QJsonArray a;
        for (const vwr::InstrumentChoice& c : vwr::instrumentChoices(entries)) {
            QJsonObject o{{"entry", c.entry}, {"serial", c.serial}, {"label", c.label}};
            if (c.number) o["number"] = c.number;
            a.append(o);
        }
        QJsonObject out{{"instruments", a}, {"key_ini", ini}, {"file_index", index}, {"numbers_file", vwr::numbersFile()}};
        if (r.contains("port")) out["last_entry"] = vwr::rememberedEntry(r["port"].toString());
        return ok(out);
    }
    if (cmd == "vwr_number") {
        const double n = r["number"].toDouble(-1);
        if (!r["number"].isDouble() || n != std::floor(n) || n < 0 || !r["serial"].isString())
            return err("vwr_number number=N serial=<serial number> (N whole, 0 forgets it; the serial as text)");
        QString e;
        if (!vwr::setInstrumentNumber(r["number"].toInt(), r["serial"].toString(), &e)) return err(e);
        m_log.note(QStringLiteral("VWR instrument number %1 = %2").arg(r["number"].toInt()).arg(r["serial"].toString()));
        {   // the instrument connected now: its number as the file has it now (it may have been given to another)
            QMutexLocker l(&m_mutex);
            const QString sel = m_identity.value("serial").toString();
            if (m_kind == "uv3100pc" && !sel.isEmpty()) {
                if (const int now = vwr::numberOf(sel)) m_identity["instrument_number"] = now;
                else m_identity.remove("instrument_number");
            }
        }
        emit stateChanged();
        return ok({{"number", r["number"].toInt()}, {"serial", r["serial"].toString()}});
    }
    if (cmd == "sim") return cmdSim(r);
    if (cmd == "poll") {
        setPollInterval(r["interval_ms"].toInt(1500));
        return ok({{"interval_ms", m_pollMs}});
    }
    return err(QStringLiteral("unknown command '%1' (try help)").arg(cmd));
}

QJsonObject Session::cmdPorts() {
    QJsonArray a;
    for (const QSerialPortInfo& p : QSerialPortInfo::availablePorts()) {
        QJsonObject o{{"name", p.portName()}, {"location", p.systemLocation()}, {"description", p.description()},
                      {"manufacturer", p.manufacturer()}};
        if (p.hasVendorIdentifier())
            o["usb"] = QStringLiteral("%1:%2").arg(p.vendorIdentifier(), 4, 16, QChar('0')).arg(p.productIdentifier(), 4, 16, QChar('0'));
        a.append(o);
    }
    for (const QString& k : driverKinds())
        a.append(QJsonObject{{"name", "sim:" + k}, {"description", "simulator (nothing is sent anywhere)"}});
    return ok({{"ports", a}});
}

QJsonObject Session::cmdInstruments() {
    QJsonArray a;
    for (const QString& k : driverKinds()) {
        auto d = makeDriver(k);
        a.append(QJsonObject{{"instrument", k}, {"name", d->displayName()},
                             {"serial_settings", d->serialSettings().describe()},
                             {"capabilities", d->capabilities().toJson()},
                             {"connect_plan", QJsonArray::fromStringList(d->connectPlan())}});
    }
    return ok({{"instruments", a}});
}

QJsonObject Session::cmdPlan(const QJsonObject& r) {
    QString k = normalizeKind(r["instrument"].toString());
    if (k.isEmpty()) k = kind();
    auto d = makeDriver(k);
    if (!d) return err("which instrument? instrument=" + driverKinds().join("|"));
    const QString action = r["action"].toString("scan");
    if (action == "connect")
        return ok({{"instrument", k}, {"serial_settings", d->serialSettings().describe()},
                   {"plan", QJsonArray::fromStringList(d->connectPlan())}});
    const ScanParams p = ScanParams::fromJson(r, params());
    QString e;
    if (!d->validate(p, &e)) return err(e);
    return ok({{"instrument", k}, {"plan", QJsonArray::fromStringList(d->scanPlan(p))}});
}

static bool same(double a, double b) { return (std::isnan(a) && std::isnan(b)) || std::abs(a - b) < 1e-6; }

static bool sameNm(double a, double b) { return std::abs(a - b) < 0.01; }

QString blankMisfit(const Blank& b, const Blank& now) {
    const ScanParams &was = b.params, &p = now.params;
    if (!b.valid) return QStringLiteral("no blank yet");
    if (b.instrument != now.instrument) return QStringLiteral("the blank was on another instrument");
    if (b.connection != now.connection) return QStringLiteral("the blank was on another connection");
    if (now.nms.isEmpty()) {
        if (!b.nms.isEmpty()) return QStringLiteral("the blank was read at one wavelength only");
        if (!same(was.startNm, p.startNm) || !same(was.endNm, p.endNm)) return QStringLiteral("the range changed");
        if (!same(was.stepNm, p.stepNm) || !same(was.slitNm, p.slitNm) || !same(was.integrationS, p.integrationS) ||
            was.speed != p.speed)
            return QStringLiteral("the settings changed");
    } else {
        for (double nm : now.nms) {
            if (b.nms.isEmpty()) {   // a scan that covers the wavelengths
                const double lo = std::isfinite(b.lowNm) ? b.lowNm - 0.01 : std::min(was.startNm, was.endNm);
                const double hi = std::isfinite(b.highNm) ? b.highNm + 0.01 : std::max(was.startNm, was.endNm);
                if (nm < lo || nm > hi) return QStringLiteral("the blank does not cover %1 nm").arg(nm, 0, 'g', 6);
                // a scan across the lamp change measures its first point below it still with the tungsten lamp (one that
                // ends within 0.6 nm of it: all of them), a reading there uses the deuterium lamp (up to 0.03 A apart)
                const double below = std::min(was.startNm, was.endNm) > 349.3 ? 1 : 2 * (std::isfinite(was.stepNm) ? was.stepNm : 1);
                if (b.instrument == "gbc920" && nm <= 350 && nm > 350 - below && std::max(was.startNm, was.endNm) > 350)
                    return QStringLiteral("the blank was taken with the other lamp at %1 nm: read a blank there").arg(nm, 0, 'g', 6);
            } else if (std::none_of(b.nms.begin(), b.nms.end(), [nm](double x) { return sameNm(x, nm); })) {
                return QStringLiteral("the wavelength changed");
            }
        }
        const auto d = makeDriver(b.instrument);
        if (d && d->capabilities().slit && !same(was.slitNm, p.slitNm)) return QStringLiteral("the slit changed");
    }
    if (isEnergy(was) && !isEnergy(p)) return QStringLiteral("the settings changed");
    if (was.blankCell != p.blankCell) return QStringLiteral("the blank is in another cell");
    if (b.module != now.module) return QStringLiteral("the detector module changed");
    if (b.holder != now.holder) return QStringLiteral("the cell holder changed");
    return {};
}

// The connection a blank belongs to; for the VWR UV-3100PC also the instrument itself (serial number and key entry,
// and the serial it reported when that is another): another instrument on the same port never uses its blank.
QString Session::connKey() const {
    QString k = m_kind + "|" + m_port + "|" + (m_simulated ? "sim" : "real");
    if (m_kind == "uv3100pc") {
        k += "|" + m_identity["serial"].toString() + "|" + QString::number(m_identity["key_entry"].toInt());
        // another instrument than the one chosen: its blanks are its own (never those of the instrument chosen)
        if (m_identity["serial_match"].toString() == "mismatch")
            k += "|reported " + vwr::plainSerialOf(m_identity["reported_serial"].toString());
    }
    return k;
}

Blank Session::blankFor(const ScanParams& p, const QVector<double>& nms) const {
    static std::atomic_int n{0};
    Blank b;
    b.params = p;
    b.nms = nms;
    b.time = QDateTime::currentDateTime();
    b.id = b.time.toString("yyyyMMdd-HHmmss-") + QString::number(++n);
    QMutexLocker l(&m_mutex);
    b.instrument = m_kind;
    b.connection = connKey();
    b.module = m_identity["module"].toString();
    if (m_kind == "gbc920") {   // as sent, else the default
        QJsonObject v = m_instSettings;
        for (const QJsonValue& s : makeDriver(m_kind)->capabilities().settings)
            if (const QString k = s.toObject()["key"].toString(); !v.contains(k)) v[k] = s.toObject()["default"];
        b.holder = v["cell_holder"].toString();
        b.readingS = v["reading_s"].toString();
    }
    return b;
}

QString Session::blankReason(const Blank& b, const QVector<double>& nms) const {
    const ScanParams p = params();
    if (isEnergy(p)) return {};
    const Blank kept = b.nms.isEmpty() ? scanBlank() : readBlank();
    if (!b.valid || !kept.valid) return QStringLiteral("no blank yet");
    if (b.instrument == kind() && b.id != kept.id) return QStringLiteral("another blank was taken since");
    return blankMisfit(b, blankFor(p, nms));
}

// Every settable parameter gets a definite value (the instrument's, if it reports one, else the default), so the
// program never leaves a setting "as it is" without knowing what that is.
// replaceInvalid: also values the instrument does not take (on connect, after a switch of instrument); a "set"
// with such a value is refused instead.
static void fillDefaults(ScanParams* p, const Capabilities& c, double slitNow = NAN, bool replaceInvalid = false) {
    auto contains = [](const QVector<double>& v, double x) {
        for (double y : v) if (std::abs(x - y) < 1e-6) return true;
        return false;
    };
    if (c.step && (!std::isfinite(p->stepNm) || (replaceInvalid && !c.steps.isEmpty() && !contains(c.steps, p->stepNm))))
        p->stepNm = c.defaultStep;
    if (c.slit && (!std::isfinite(p->slitNm) || (replaceInvalid && !c.slits.isEmpty() && !contains(c.slits, p->slitNm))))
        p->slitNm = std::isfinite(slitNow) && slitNow >= 0.05 && slitNow <= 5 ? std::round(slitNow * 100) / 100 : c.defaultSlit;
    if (c.integration && !std::isfinite(p->integrationS)) p->integrationS = c.defaultIntegration;
    if (!c.speeds.isEmpty() && (p->speed.isEmpty() || (replaceInvalid && !c.speeds.contains(p->speed))))
        p->speed = c.defaultSpeed;
    if (!c.cells) p->sampleCell = p->blankCell = 0;
}

// Before a measurement: this cell of the changer into the beam.
bool Session::toCell(int cell, QString* e) {
    {
        QMutexLocker l(&m_mutex);
        if (!m_driver->capabilities().cells || !m_identity["cell_changer"].toBool()) return true;
        m_connectStep = QStringLiteral("going to cell %1").arg(std::max(1, cell));
    }
    return m_driver->gotoCell(std::max(1, cell), e);
}

// GBC 920: its settings are its own (range, step with speed). The other instruments' are brought to what it takes, and
// what it was set to is not kept for the next one, which starts from its defaults.
QStringList Session::adopt(const QString& kind) {
    QStringList changed;
    {
        QMutexLocker l(&m_mutex);
        if (m_kind == "gbc920" && kind != m_kind) {
            m_params.stepNm = m_params.slitNm = NAN;
            m_params.speed.clear();
            changed << "step, slit and speed: the defaults";
        }
        changed << makeDriver(kind)->fitParams(&m_params);
    }
    if (!changed.isEmpty()) m_log.note("Settings changed for the " + makeDriver(kind)->displayName() + ": " + changed.join(", "));
    return changed;
}

// The instrument to be connected next (not connected yet): its settings are shown and checked from now on.
QJsonObject Session::cmdSelect(const QJsonObject& r) {
    const QString kind = normalizeKind(r["instrument"].toString());
    if (!makeDriver(kind)) return err("instrument=" + driverKinds().join("|"));
    if (m_busy) return err("busy with " + m_job);
    if (isConnected()) return err("connected; disconnect first");
    const QStringList changed = adopt(kind);
    {
        QMutexLocker l(&m_mutex);
        if (m_kind != kind) {
            m_needsInit = false;
            m_identity = {};
            m_instSettings = {};
        }
        m_kind = kind;
    }
    emit stateChanged();
    return ok({{"instrument", kind}, {"changed", QJsonArray::fromStringList(changed)}});
}

QJsonObject Session::cmdConnect(const QJsonObject& r) {
    if (m_busy) return err("busy with " + m_job);
    if (isConnected()) {
        bool gone = false;
        QMetaObject::invokeMethod(m_worker, [this, &gone] { gone = dropIfLost(); }, Qt::BlockingQueuedConnection);
        if (!gone) return err("already connected; disconnect first");
    }
    const QString kind = normalizeKind(r["instrument"].toString());
    auto probe = makeDriver(kind);
    if (!probe) return err("instrument=lambda750 (PerkinElmer Lambda 750/900), uv2101pc (Shimadzu UV-2101PC), gbc920 (GBC UV/VIS 920) "
                           "or uv3100pc (VWR UV-3100PC)");
    QString port = r["port"].toString();
    for (const char* k : {"dry_run", "yes", "initialise", "sim_cold"})   // 1 or "true" would read as false
        if (r.contains(k) && !r[k].isBool()) return err(QString(k) + "=true|false");
    if (r.contains("answer_no") && !(r["answer_no"].isDouble() && (r["answer_no"].toInt() == 7 || r["answer_no"].toInt() == 14)))
        return err("answer_no=7|14 (the question the instrument asked)");
    // listen only: the port opened, nothing written; true or 1 until stopped, a number above 1 for that many seconds
    if (r.contains("listen") && !r["listen"].isBool() &&
        !(r["listen"].isDouble() && (r["listen"].toDouble() == 0 || r["listen"].toDouble() >= 1)))
        return err("listen=1|true (until stop) or listen=SECONDS");
    const bool listenOnly = r["listen"].toBool(false) || r["listen"].toDouble(0) > 0;
    const double listenS = r["listen"].isDouble() && r["listen"].toDouble() > 1 ? r["listen"].toDouble() : 0;
    const bool dryRun = r["dry_run"].toBool(false);
    const bool sim = dryRun || port == "sim" || port.startsWith("sim:");
    if (!sim && port.isEmpty()) return err("port=<serial port> (see ports), or port=sim");
    if (sim && port.startsWith("sim:") && normalizeKind(port.mid(4)) != kind)
        return err("the simulator " + port + " is for another instrument");
    // VWR UV-3100PC, checked before anything is kept or asked: the key file (key_ini), the key file's entry of the
    // instrument on this port (one entry, one try), and the serial number it must still have when linking (the file
    // read when connecting is the one the choice was made from). The simulator links with its own texts: no key file,
    // no serial; an entry given only tells simulated instruments apart.
    int vwrEntry = 0;
    QString vwrSerial, vwrIni;
    if (kind == "uv3100pc" && !listenOnly) {
        const auto whole = [&r](const char* k) {
            return r[k].isDouble() && r[k].toDouble() == std::floor(r[k].toDouble()) && r[k].toDouble() >= 1;
        };
        if (r.contains("key_ini") && (!r["key_ini"].isString() || r["key_ini"].toString().isEmpty()))
            return err("key_ini=<the vendor's key file>");
        if (r.contains("vwr_entry") && !whole("vwr_entry")) return err("vwr_entry=N (the key file's entry, from 1)");
        if (r.contains("vwr_number") && !whole("vwr_number")) return err("vwr_number=N (the number written on the instrument)");
        if (r.contains("vwr_serial") && !r["vwr_serial"].isString()) return err("vwr_serial=<serial number> (text)");
        if (sim) {
            vwrEntry = r["vwr_entry"].toInt();
        } else {
            // the file given, else the one set, else the vendor program's own if found (here, not on the worker thread)
            vwrIni = r.contains("key_ini") ? r["key_ini"].toString() : vwr::usableKeyIni();
            QString ve;
            vwrEntry = vwr::connectEntry(r["vwr_entry"].toInt(), r["vwr_number"].toInt(), false, port, vwrIni, &vwrSerial, &ve);
            if (vwrEntry < 0) return err(ve);
            if (r.contains("vwr_serial")) {
                const QString given = r["vwr_serial"].toString();
                if (r.contains("vwr_number") && !r.contains("vwr_entry") && !vwrSerial.isEmpty() && vwr::plainSerialOf(given) != vwr::plainSerialOf(vwrSerial))
                    return err(QStringLiteral("vwr_serial is not the serial number of instrument %1").arg(r["vwr_number"].toInt()));
                vwrSerial = given;
            }
        }
    }
    // asked once per instrument and port; the GUI keeps the approvals across restarts (approvedPorts)
    // Listening opens the port too (for reading only, nothing sent): asked as a connect is, but its approval is not one
    // for connecting.
    const bool preApproved = m_approvedPorts.contains(kind + "|" + port);
    if (!sim && !preApproved) {
        // a plain question first; the bytes after the "\n---\n" go under Details in the GUI
        const QString text =
            listenOnly
                ? QStringLiteral("The port is opened for reading only; nothing is sent.\n---\n"
                                 "Port %1 (%2 %3%4%5, no flow control, RTS and DTR left as they are).")
                      .arg(port).arg(probe->serialSettings().baud).arg(probe->serialSettings().dataBits)
                      .arg(QChar(probe->serialSettings().parity)).arg(probe->serialSettings().stopBits)
                : QStringLiteral("Close any other program that uses this port and shut the sample compartment.\n---\n"
                                 "Port %1 (%2). It will send:\n\n• %3%4")
                      .arg(port, probe->serialSettings().describe(), probe->connectPlan().join("\n• "),
                           kind == "gbc920" ? QString() : QStringLiteral("\n\nNone of these commands switches a lamp."));
        const QString title = listenOnly ? QStringLiteral("Listen on the %1's port?").arg(probe->displayName())
                                         : QStringLiteral("Connect to the %1?").arg(probe->displayName());
        bool approved = false;
        if (m_confirm) approved = m_confirm(title, text);
        else approved = r["yes"].toBool(false);
        if (!approved) {
            m_log.note((listenOnly ? "listening on " : "connection to ") + port + " not approved; the port was not opened");
            return err(m_confirm ? "the operator did not approve the connection"
                                 : "a real instrument: pass yes=true once the operator has agreed (nothing was sent). "
                                   "Try dry_run=true to see what would be sent.");
        }
    }
    if (!sim && !listenOnly) m_approvedPorts.insert(kind + "|" + port);
    // VWR UV-3100PC on a real port: the key file chosen here is kept in the settings, as one chosen in the window
    if (kind == "uv3100pc" && !sim && !listenOnly && r.contains("key_ini")) vwr::chooseKeyFile(vwrIni);
    if (!listenOnly) {   // (a reconnect never only listens)
        m_lastConnect = r;
        m_lastConnect.remove("yes");
        m_lastConnect.remove("initialise");   // a reconnect never initialises by itself
        m_lastConnect.remove("answer_no");    // nor answers a question of the instrument
    }
    const int answerNo = r["answer_no"].toInt(0);
    const bool initialise = r["initialise"].toBool(false);
    if (sim) port = dryRun ? QStringLiteral("dry-run") : "sim:" + kind;
    if (!m_logDir.isEmpty()) {
        const QString dir = m_logDir + "/" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + "-" + kind +
                            (dryRun ? "-dryrun" : sim ? "-sim" : "");
        QString e;
        if (m_log.setFile(dir + "/events.jsonl", &e)) {
            QFile f(dir + "/session.json");
            if (f.open(QIODevice::WriteOnly)) {
                QJsonObject s{{"format", "libretap-session"}, {"version", 1},
                              {"recorder", "LibreUVVis " LIBREUVVIS_VERSION}, {"host", ""},
                              {"started", QDateTime::currentDateTime().toOffsetFromUtc(
                                  QDateTime::currentDateTime().offsetFromUtc()).toString(Qt::ISODateWithMs)},
                              {"clock", "Recorder's own wall clock; event t = seconds since 1970-01-01 UTC by that clock"},
                              {"sources", QJsonArray{QJsonObject{{"id", "port"}, {"kind", "api-serial"},
                                                                 {"label", port + " (LibreUVVis " + kind + ")"},
                                                                 {"process", "LibreUVVis"}}}},
                              {"note", sim ? "simulated" : ""}};
                f.write(QJsonDocument(s).toJson());
            }
            {
                QMutexLocker l(&m_mutex);
                m_logFile = dir + "/events.jsonl";
            }
            // the context first: program, computer, settings, and the port (with its USB adapter)
            QJsonObject c = AppLog::instance().context();
            c["kind"] = "context";
            c["instrument"] = kind;
            c["port"] = port;
            c["simulated"] = sim;
            c["dry_run"] = dryRun;
            for (const QSerialPortInfo& pi : QSerialPortInfo::availablePorts()) {
                if (pi.portName() != port && pi.systemLocation() != port) continue;
                QJsonObject u{{"description", pi.description()}, {"manufacturer", pi.manufacturer()},
                              {"serial", pi.serialNumber()}, {"location", pi.systemLocation()}};
                if (pi.hasVendorIdentifier() && pi.hasProductIdentifier())
                    u["vid_pid"] = QStringLiteral("%1:%2").arg(pi.vendorIdentifier(), 4, 16, QChar('0'))
                                       .arg(pi.productIdentifier(), 4, 16, QChar('0'));
                c["port_info"] = u;
            }
            m_log.event(c);
            AppLog::instance().setSessionLog(&m_log);
        }
    }
    if (listenOnly) return startListen(kind, port, sim, r.contains("time_scale") ? r["time_scale"].toDouble(1) : m_simScale, listenS);
    const QStringList changed = adopt(kind);
    {
        QMutexLocker l(&m_mutex);
        m_kind = kind;
        m_port = port;
        m_simulated = sim;
        m_dryRun = dryRun;
        if (!sim && m_spectrum.meta.contains("SIMULATED")) m_spectrum = {};   // (never shown as the instrument's)
        AppLog::instance().setSimulated(sim);
        m_identity = {};
        m_instSettings = m_gbcSettings.value(connKey());   // the same connection again: the holder is still that one
        m_status = {};
        m_statusTime = 0;
        m_statusError.clear();
    }
    const double scale = r.contains("time_scale") ? r["time_scale"].toDouble(1) : m_simScale;
    m_activeSimScale = scale;
    const ScanParams p = params();
    {
        QMutexLocker l(&m_mutex);
        m_initRunning = false;
        m_initSteps.clear();
        m_initStartMs = 0;
        m_initLastStepMs = 0;
    }
    const bool simCold = sim && r["sim_cold"].toBool(false);
    const QString simModule = sim ? r["sim_module"].toString() : QString();   // lambda750: 2d (default) or sphere
    const QJsonObject simState = sim ? r["sim_state"].toObject() : QJsonObject();   // simulator controls, set first
    const ScanParams params = m_params;
    startJob("connect", [this, kind, port, sim, dryRun, scale, initialise, simCold, simModule, simState, answerNo, params, vwrEntry,
                         vwrSerial, vwrIni](QString* e) {
        auto driver = makeDriver(kind);
        if (auto* v = dynamic_cast<VwrDriver*>(driver.get())) {
            v->setAnswerNo(answerNo);
            v->setScanSettings(params);
            v->setKeyEntry(vwrEntry);
            v->setExpectedSerial(vwrSerial);
            if (!sim) v->setKeyFile(vwrIni);   // the file the choice was made from (the simulator links with its own texts)
        }
        driver->setAllowInitialise(initialise);
        driver->setInitProgress([this](int step, int total, const QString& text) {
            {
                QMutexLocker l(&m_mutex);
                if (m_job != "connect") return;   // only while connecting (not stray frames later)
                if (!m_initRunning) m_initStartMs = QDateTime::currentMSecsSinceEpoch();
                m_initRunning = true;
                if (!text.isEmpty()) {
                    m_initSteps << text;
                    m_initLastStepMs = QDateTime::currentMSecsSinceEpoch();
                }
            }
            setProgress(step, total, {});
        });
        driver->setConnectStep([this](const QString& text) {
            QMutexLocker l(&m_mutex);
            if (!m_job.isEmpty()) m_connectStep = text;   // what the job is doing now (connect, scan, blank)
        });
        driver->setCancel(&m_stop);
        std::unique_ptr<Transport> io;
        Simulator* simulator = nullptr;
        if (sim) {
            auto s = makeSimulator(kind);
            // connecting runs fast (the setup's waits are not worth watching); measurements keep the chosen scale
            // (but a Lambda that starts up shows its phases: they are asked for at most every 0.5 s)
            s->setTimeScale(simCold && kind == "lambda750" ? scale : std::min(scale, 0.02));
            simulator = s.get();
            if (simCold) s->setOption("cold", true, e);   // simulate a photometer that is not initialised
            if (!simModule.isEmpty() && !s->setOption("module", simModule, e)) return false;
            for (auto it = simState.begin(); it != simState.end(); ++it)
                if (!s->setOption(it.key(), it.value(), e)) return false;
            io = std::make_unique<SimTransport>(std::move(s), dryRun);
        } else {
            io = std::make_unique<SerialTransport>(port, driver->serialSettings());
        }
        io->setLog(&m_log);
        if (!io->open(e)) return false;
        driver->setTransport(io.get());
        QJsonObject id;
        m_log.note("connecting: " + driver->displayName() + " on " + io->describe());
        const bool connected = driver->connectInstrument(&id, e);
        {
            QMutexLocker l(&m_mutex);
            m_connectStep.clear();
        }
        if (simulator) simulator->setTimeScale(scale);
        if (!connected) {
            if (!io->fault().isEmpty()) *e = io->fault();
            io->close();
            return false;
        }
        QJsonObject kept;   // GBC 920: the holder and reading time chosen on this connection (nothing is sent)
        {
            QMutexLocker l(&m_mutex);
            kept = m_gbcSettings.value(connKey());
        }
        if (!kept.isEmpty() && !driver->applySettings(kept, &kept, e)) {
            io->close();
            return false;
        }
        m_io = std::move(io);
        m_driver = std::move(driver);
        {
            QMutexLocker l(&m_mutex);
            m_connected = true;
            m_lineNote.clear();   // a new connection sends the normal lamp table: an old wavelength-check note no longer holds
            m_identity = id;
            m_liveCaps = m_driver->capabilities();
            m_haveLiveCaps = true;
            m_transportDesc = m_io->describe();
            // a background from another connection (the simulator, another port) is never used on this one
            const bool cold = !id["initialised_before"].toBool(true);
            const bool hadBlank = m_scanBlank.valid || m_readBlank.valid || !m_background.isEmpty() || !m_blankReadings.isEmpty();
            if (m_scanBlank.valid && (m_scanBlank.connection != connKey() || cold)) {
                m_background = {};
                m_scanBlank = {};
                m_log.note("the background was dropped: a different connection");
            }
            // readings: the GBC 920's were taken with a zero that the new connection does not know
            if (m_readBlank.valid && (m_readBlank.connection != connKey() || cold || m_kind == "gbc920")) m_readBlank = {};
            // VWR: the instrument reported another serial than the one chosen: no blank kept is used, a new one is needed
            if (id["serial_match"].toString() == "mismatch" && hadBlank) {
                m_background = {};
                m_scanBlank = m_readBlank = {};
                m_blankReadings.clear();
                m_log.note("serial mismatch: the blanks kept were dropped; take a new blank");
            }
        }
        if (!sim && kind == "uv3100pc" && id["key_entry"].toInt() > 0) vwr::rememberEntry(port, id["key_entry"].toInt());
        m_log.note("connected");
        m_log.event({{"kind", "identity"}, {"identity", id}, {"transport", m_io->describe()}});
        {
            const Capabilities caps = m_driver->capabilities();
            InstrumentStatus now;
            QString se;
            const double slitNow = caps.slit && caps.keepSlit && m_driver->status(&now, &se) ? now.slitNm : NAN;
            QMutexLocker l(&m_mutex);
            fillDefaults(&m_params, caps, slitNow, true);
            m_driver->fitParams(&m_params);   // (the pairs that fillDefaults does not know)
        }
        if (m_pollMs > 0) m_pollTimer->start(m_pollMs);
        QMetaObject::invokeMethod(m_worker, [this] { pollStatus(); }, Qt::QueuedConnection);
        return true;
    });
    Q_UNUSED(p);
    return ok({{"job", "connect"}, {"started", true}, {"port", port}, {"instrument", kind},
               {"changed", QJsonArray::fromStringList(changed)}});
}

// The instrument's own reports end with the connection (the choice made, serial and key entry, stays).
static void clearReported(QJsonObject* id) {
    for (const char* k : {"text_0a", "text_07", "prom", "reported_serial"}) id->remove(k);
    if (id->contains("serial_match")) (*id)["serial_match"] = "unknown";
}

// Listen only (a job, "listen"): the port opened, nothing written (not even the answers a driver gives by itself),
// queued input kept; every chunk received logged with its time since the port was opened (monotonic) and the gap
// before it, VWR frames as text, and the port's opening, closing and errors. Until stop, or for seconds.
QJsonObject Session::startListen(const QString& kind, const QString& port, bool sim, double scale, double seconds) {
    {
        QMutexLocker l(&m_mutex);
        m_listening = {{"instrument", kind}, {"port", port}, {"simulated", sim}, {"dry_run", false},
                       {"listen_s", seconds > 0 ? QJsonValue(seconds) : QJsonValue("until stopped")}};
    }
    startJob("listen", [this, kind, port, sim, scale, seconds](QString* e) {
        auto driver = makeDriver(kind);   // (only its serial settings)
        std::unique_ptr<Transport> io;
        if (sim) {
            auto s = makeSimulator(kind);
            s->setTimeScale(scale);
            io = std::make_unique<SimTransport>(std::move(s), false);
        } else {
            io = std::make_unique<SerialTransport>(port, driver->serialSettings());
        }
        io->setListenOnly(true);
        io->setLog(&m_log);
        const auto done = [&io](bool r) {
            io->close();
            io->note("listen: port closed");
            return r;
        };
        if (!io->open(e)) {
            m_log.error("listen: " + *e);
            return false;
        }
        const bool r = listenLoop(io.get(), kind, sim, seconds, m_stop, e);
        return done(r);
    });
    return ok({{"job", "listen"}, {"started", true}, {"port", port}, {"instrument", kind},
               {"listen_s", seconds > 0 ? QJsonValue(seconds) : QJsonValue("until stopped")}});
}

bool Session::listenLoop(Transport* io, const QString& kind, bool sim, double seconds, const std::atomic_bool& stop,
                         QString* e) {
    io->note(QStringLiteral("listen only on %1: nothing is sent, %2")
                   .arg(io->describe(), seconds > 0 ? QStringLiteral("for %1 s").arg(seconds) : QStringLiteral("until stopped")));
    std::unique_ptr<vwr::Parser> frames;
    if (kind == "uv3100pc")
        frames = std::make_unique<vwr::Parser>(sim ? vwr::simulatorTable() : vwr::instrumentTable(), vwr::kFromInstrument,
                                               vwr::instrumentCodes());
    QElapsedTimer clock;   // monotonic
    clock.start();
    double last = 0;
    qint64 bytes = 0;
    const auto secs = [](double s) { return QString::number(s, 'f', 3); };
    while (!stop && (seconds <= 0 || clock.elapsed() < seconds * 1000)) {
        const QByteArray b = io->receive(50);
        if (io->lost()) {
            *e = QStringLiteral("The port has gone (adapter unplugged).");
            if (io->log()) io->log()->error("listen: " + *e);
            return false;
        }
        if (!io->fault().isEmpty()) {   // the rest would be dropped unlogged: the capture is incomplete
            *e = io->fault() + QStringLiteral(" The capture ended there (%1 bytes logged).").arg(bytes + b.size());
            if (io->log()) io->log()->error("listen: " + *e);
            if (!b.isEmpty()) io->note(QStringLiteral("listen +%1 s: %2 bytes").arg(secs(clock.nsecsElapsed() / 1e9)).arg(b.size()));
            return false;
        }
        if (b.isEmpty()) continue;
        const double t = clock.nsecsElapsed() / 1e9;
        io->note(QStringLiteral("listen +%1 s, gap %2 s: %3 bytes").arg(secs(t), secs(t - last)).arg(b.size()));
        last = t;
        bytes += b.size();
        if (frames) {
            const qint64 skipped = frames->skipped();
            for (const vwr::Frame& f : frames->feed(b)) io->note(QStringLiteral("listen +%1 s: frame %2").arg(secs(t), vwr::logText(f)));
            if (frames->skipped() != skipped)
                io->note(QStringLiteral("listen +%1 s: %2 bytes belong to no frame").arg(secs(t)).arg(frames->skipped() - skipped));
        }
    }
    io->note(QStringLiteral("listen ended after %1 s%2: %3 bytes received, nothing sent")
                   .arg(secs(clock.nsecsElapsed() / 1e9), stop ? QStringLiteral(" (stopped)") : QString()).arg(bytes));
    return true;
}

QJsonObject Session::cmdDisconnect() {
    if (m_busy) return err("busy with " + m_job + "; stop it first");
    QMetaObject::invokeMethod(m_worker, [this] {
        m_pollTimer->stop();
        if (m_driver) m_driver->disconnect();
        if (m_io) m_io->close();
        m_driver.reset();
        m_io.reset();
    }, Qt::BlockingQueuedConnection);
    {
        QMutexLocker l(&m_mutex);
        m_connected = false;
        m_haveLiveCaps = false;
        m_status = {};
        m_transportDesc.clear();
        clearReported(&m_identity);
    }
    m_log.note("disconnected");
    emit stateChanged();
    return ok({{"connected", false}});
}

bool Session::leaveSimulator() {
    if (m_busy) return false;
    bool spectrumGone = false;
    {
        QMutexLocker l(&m_mutex);
        if (m_connected || !m_simulated) return false;
        m_simulated = m_dryRun = false;
        m_port.clear();
        m_transportDesc.clear();
        m_identity = {};
        m_status = {};
        m_statusTime = 0;
        m_statusError.clear();
        m_needsInit = m_initRunning = m_scanArmed = false;
        m_initSteps.clear();
        m_initStartMs = m_initLastStepMs = 0;
        m_instSettings = {};
        m_background = {};
        m_scanBlank = m_readBlank = {};
        m_blankReadings.clear();
        m_usedBlank.clear();
        m_readings = {};
        spectrumGone = m_spectrum.meta.contains("SIMULATED");
        if (spectrumGone) m_spectrum = {};
        m_partial = {};
        m_lastConnect = {};   // a reconnect never brings the simulator back
    }
    m_log.note("the simulator was left: nothing of its connection is kept");
    emit stateChanged();
    if (spectrumGone) emit spectrumChanged();
    return true;
}

QJsonObject Session::cmdSet(const QJsonObject& r) {
    ScanParams p = ScanParams::fromJson(r, params());
    const QString k = kind();
    if (auto d = makeDriver(k)) {
        QString e;
        const Capabilities c = d->capabilities();
        fillDefaults(&p, c);   // null = the instrument's default, never "leave as it is"
        // fit=true: a method, perhaps from another instrument. Only the speed or only the step: the other one follows.
        QStringList changed;
        if (r["fit"].toBool()) changed = d->fitParams(&p);
        else if (r.contains("speed") != r.contains("step")) {
            QString what = r.contains("speed") ? "speed" : "step";
            ScanParams q = p;
            d->fitParams(&q, what);
            if (what == "speed" ? q.speed == p.speed : same(q.stepNm, p.stepNm)) {   // (a value it does not take is refused below)
                p.speed = q.speed;
                p.stepNm = q.stepNm;
            }
        }
        if (!d->validate(p, &e)) return err(e);
        const ScanParams was = params();   // a result is saved with the cell it was measured in
        if (isActive() && was.sampleCell && (p.sampleCell != was.sampleCell || p.blankCell != was.blankCell))
            return err("the cells cannot be changed during a measurement");
        {   // one set of settings for the whole job, its result and its files
            ScanParams q = was;
            fillDefaults(&q, c);
            QMutexLocker l(&m_mutex);
            static const QStringList other{"connect", "instrument", "lamp", "clear"};
            const bool measuring = m_job.isEmpty() ? m_ext && m_ext->active() : !other.contains(m_job);
            if (measuring && p.toJson() != q.toJson()) return err("the settings cannot be changed during a measurement");
        }
        if (!p.ordinate.isEmpty() && !c.ordinates.contains(p.ordinate))
            return err(c.ordinates.isEmpty() ? QStringLiteral("ordinate: absorbance only on this instrument")
                                             : "ordinate: one of " + c.ordinates.join(", "));
        QJsonArray ignored;
        if (!c.step && std::isfinite(p.stepNm) && r.contains("step")) ignored.append("step");
        if (!c.slit && std::isfinite(p.slitNm)) ignored.append("slit");
        if (!c.integration && std::isfinite(p.integrationS)) ignored.append("integration");
        if (c.speeds.isEmpty() && !p.speed.isEmpty()) ignored.append("speed");
        {
            QMutexLocker l(&m_mutex);
            m_params = p;
        }
        emit stateChanged();
        QJsonObject o{{"params", p.toJson()}};
        if (!changed.isEmpty()) {
            m_log.note("Settings changed for the " + d->displayName() + ": " + changed.join(", "));
            o["changed"] = QJsonArray::fromStringList(changed);
        }
        if (!ignored.isEmpty()) o["not_settable_on_this_instrument"] = ignored;
        return ok(o);
    }
    {
        QMutexLocker l(&m_mutex);
        m_params = p;
    }
    emit stateChanged();
    return ok({{"params", p.toJson()}});
}

QJsonObject Session::cmdInstrumentSettings(const QJsonObject& r) {
    auto probe = makeDriver(kind());
    const QJsonArray schema = probe ? probe->capabilities().settings : QJsonArray();
    QJsonObject values;
    for (auto it = r.begin(); it != r.end(); ++it) {
        static const QSet<QString> notSettings = {"cmd", "id", "instrument", "port", "time_scale", "yes", "dry_run",
                                                  "sim", "sim_module", "sim_cold", "sim_state", "wait", "timeout", "pretty"};
        if (notSettings.contains(it.key())) continue;
        QJsonObject def;
        for (const QJsonValue& v : schema)
            if (v.toObject()["key"].toString() == it.key()) def = v.toObject();
        if (def.isEmpty()) return err("unknown instrument setting: " + it.key());
        if (def["type"].toString() == "choice") {
            const QString c = it.value().toString().trimmed().toLower();
            if (!def["choices"].toArray().contains(c))
                return err(it.key() + ": one of " + QJsonDocument(def["choices"].toArray()).toJson(QJsonDocument::Compact));
            values[it.key()] = c;
        } else {
            const double x = it.value().isString() ? it.value().toString().toDouble() : it.value().toDouble(NAN);
            if (!std::isfinite(x) || x < def["min"].toDouble() || x > def["max"].toDouble())
                return err(QStringLiteral("%1: %2 to %3").arg(it.key()).arg(def["min"].toDouble()).arg(def["max"].toDouble()));
            const double f = std::pow(10.0, def["decimals"].toInt(1));
            values[it.key()] = std::round(x * f) / f;
        }
    }
    if (values.isEmpty()) {
        QMutexLocker l(&m_mutex);
        return ok({{"settings", schema}, {"sent", m_instSettings}});
    }
    if (m_busy) return err("busy with " + m_job);
    if (!isConnected()) return err("not connected");
    startJob("instrument", [this, values](QString* e) {
        QJsonObject now;
        if (!m_driver->applySettings(values, &now, e)) return false;
        QMutexLocker l(&m_mutex);
        m_instSettings = now;
        if (m_kind == "gbc920") m_gbcSettings[connKey()] = now;
        return true;
    });
    return ok({{"job", "instrument"}, {"started", true}, {"values", values}});
}

QJsonObject Session::cmdJob(const QString& job, const QJsonObject& r) {
    if (m_busy) return err("busy with " + m_job);
    if (!isConnected()) return err("not connected");
    const QString k = kind();
    auto probe = makeDriver(k);
    const Capabilities caps = probe->capabilities();
    if (job == "goto") {
        const double nm = r["nm"].toDouble(NAN);
        if (!std::isfinite(nm)) return err("nm=<wavelength>");
        startJob(job, [this, nm](QString* e) { return m_driver->gotoWavelength(nm, e); });
        return ok({{"job", job}, {"started", true}});
    }
    if (job == "line_scan") {   // the deuterium lamp's light alone, for the wavelength check
        if (!caps.lines) return err("the deuterium lines can't be scanned on this instrument");
        const double from = r["from"].toDouble(NAN), to = r["to"].toDouble(NAN), step = r["step"].toDouble(0.1);
        if (!(from > to) || to < caps.minNm || from > caps.maxNm || !(step >= 0.02 && step <= 1))
            return err("from > to (nm, within the range), step 0.02 to 1 nm");
        auto progress = [this](int done, int total, const Spectrum& part) { setProgress(done, total, part); };
        {
            QMutexLocker l(&m_mutex);
            m_lineNote.clear();
        }
        startJob(job, [this, from, to, step, progress](QString* e) {
            Spectrum s;
            const bool done = m_driver->lineScan(from, to, step, &s, progress, m_stop, e);
            {
                QMutexLocker l(&m_mutex);
                m_lineNote = m_driver->lineScanNote();
            }
            if (!done) return false;
            s.title = QStringLiteral("deuterium lamp %1 to %2 nm").arg(from).arg(to);
            QMutexLocker l(&m_mutex);
            markSimulated(&s);
            m_spectrum = s;
            return true;
        });
        return ok({{"job", job}, {"started", true}});
    }
    if (job == "read_at") {
        QVector<double> nms;
        if (r["nm"].isArray())
            for (const QJsonValue& v : r["nm"].toArray()) nms << v.toDouble(NAN);
        else
            nms << r["nm"].toDouble(NAN);
        if (nms.isEmpty()) return err("nm=<wavelength> or nm=[...]");
        for (double nm : nms)
            if (!std::isfinite(nm) || nm < caps.minNm || nm > caps.maxNm)
                return err(QStringLiteral("wavelengths between %1 and %2 nm").arg(caps.minNm).arg(caps.maxNm));
        if (!caps.gotoWavelength) return err("not available for this instrument");
        // blank=true: the blank's reading at each wavelength, kept for A (Lambda: A = log10(E_blank / E); UV-2101PC:
        // auto zero first when zero=true and one wavelength, then A minus the blank's A). for_s: repeated readings at
        // one wavelength for that long. A wavelength already set is not set again.
        const bool asBlank = r["blank"].toBool(false), zero = r["zero"].toBool(false) && caps.autoZero && nms.size() == 1;
        const double forS = nms.size() == 1 ? std::max(0.0, r["for_s"].toDouble(0)) : 0.0;
        const bool bare = r["no_baseline"].toBool();   // said to be uncorrected
        const ScanParams p = params();   // for the whole job
        Blank taken = blankFor(p, nms);
        // which blank corrects it: the one read at these wavelengths, else the scan
        const Blank onRead = readBlank(), onScan = scanBlank();
        const QString want = r["blank_id"].toString();   // exactly this one (the workflow's, which its files name)
        const auto usable = [&](const Blank& b) { return blankMisfit(b, taken).isEmpty() && (want.isEmpty() || b.id == want); };
        const bool fromRead = !asBlank && !bare && usable(onRead);
        const bool fromScan = !asBlank && !bare && !fromRead && usable(onScan);
        if (!asBlank && !bare && !fromRead && !fromScan && !want.isEmpty() && !isEnergy(p))
            return err("The blank asked for is not kept any more. Take a new one.");
        if (!asBlank && !bare && !fromRead && !fromScan && !isEnergy(p) && (onRead.valid || onScan.valid))
            return err("The blank does not fit: " + blankMisfit(onRead.valid ? onRead : onScan, taken) +
                       ". Take a new one, or read uncorrected with no_baseline=true.");
        const QString used = fromRead ? onRead.id : fromScan ? onScan.id : QString();
        // in_blank_cell: readings of the blank that are not kept as a blank (the noise check), in the blank's cell
        const int cell = asBlank || r["in_blank_cell"].toBool() ? p.blankCell : p.sampleCell;
        const bool named = !want.isEmpty();
        startJob(job, [this, nms, asBlank, zero, forS, fromRead, fromScan, used, taken, p, cell, bare, named](QString* e) {
            if (!fromScan) m_driver->setBaselineData({});
            // VWR UV-3100PC: the correction is the one recorded with the result: the baseline named, or none for a
            // reading said to be uncorrected (not a newer auto zero); the usual one again after the job
            struct ZeroFor {
                VwrDriver* d;
                ~ZeroFor() { if (d) d->setReadingZero(VwrDriver::Zero::Newest); }
            } zeroFor{dynamic_cast<VwrDriver*>(m_driver.get())};
            if (zeroFor.d)
                zeroFor.d->setReadingZero(bare ? VwrDriver::Zero::None
                                          : fromScan && named ? VwrDriver::Zero::Baseline : VwrDriver::Zero::Newest);
            if (!toCell(cell, e)) return false;
            QJsonArray out;
            QVector<QPair<double, double>> blanks;
            for (double nm : nms) {
                if (m_stop) {
                    *e = "stopped";
                    return false;
                }
                InstrumentStatus st;
                {
                    QMutexLocker l(&m_mutex);
                    st = m_status;
                }
                const bool there = std::isfinite(m_atNm) && std::abs(m_atNm - nm) < 1e-6;
                auto step = [this](const QString& t) {   // shown under the plot while it reads
                    QMutexLocker l(&m_mutex);
                    m_connectStep = t;
                };
                if (!m_driver->prepareReading(p, e)) return false;
                if (!there) {
                    m_atNm = NAN;   // unknown until it has arrived
                    step(QStringLiteral("moving to %1 nm").arg(nm, 0, 'g', 6));
                    if (!m_driver->gotoWavelength(nm, e)) return false;
                    m_atNm = nm;
                }
                if (zero) step(QStringLiteral("auto zero at %1 nm").arg(nm, 0, 'g', 6));
                if (zero && !m_driver->autoZero(e)) return false;
                step(QStringLiteral("reading at %1 nm").arg(nm, 0, 'g', 6));
                int count = 0;
                double sum = 0;
                const double scale = m_simulated ? m_activeSimScale.load() : 1.0;
                QElapsedTimer clock;
                clock.start();
                bool first = true;
                // for_s counts from the first valid reading, and the last reading is at or after for_s: a 2 min
                // reading covers 2 min (t: s since the first reading)
                qint64 firstMs = -1;
                // readings that turn invalid later still count as time passing (lastT, not the last valid t); with no
                // valid reading at all a timed read gives up after for_s + 60 s
                constexpr double kNoValidGraceS = 60;
                double firstValidT = NAN, lastT = 0;
                const auto more = [&] {
                    if (std::isfinite(firstValidT)) return lastT - firstValidT < forS;
                    return forS > 0 && lastT < forS + kNoValidGraceS;
                };
                while (first || more()) {
                    if (!first && m_stop) break;
                    const bool full = first && !there;
                    if (!(full ? m_driver->status(&st, e) : m_driver->readValue(&st, e))) return false;
                    if (full) st.wavelengthNm = nm;
                    const qint64 ms = clock.elapsed();
                    if (firstMs < 0) firstMs = ms;
                    lastT = (ms - firstMs) / 1000.0 / scale;
                    if (std::isfinite(st.reading)) {
                        if (!std::isfinite(firstValidT)) firstValidT = lastT;
                    }
                    QJsonObject o{{"nm", nm}, {"ordinate", st.readingOrdinate},
                                  {"value", std::isfinite(st.reading) ? QJsonValue(st.reading) : QJsonValue()},
                                  {"time", QDateTime::currentDateTime().toString(Qt::ISODateWithMs)},
                                  {"t", lastT}};
                    if (st.extra["weak_light"].toBool()) o["note"] = st.activity;
                    if (asBlank) {
                        if (std::isfinite(st.reading)) blanks.append({nm, st.reading});
                        o["blank"] = true;
                    } else {
                        double b = NAN;
                        if (fromRead) {
                            QMutexLocker l(&m_mutex);
                            for (const auto& q : m_blankReadings)
                                if (sameNm(q.first, nm)) b = q.second;
                        }
                        if (!used.isEmpty()) o["blank_id"] = used;
                        else if (m_kind != "uv2101pc") o["uncorrected"] = true;   // (that one applies its own baseline)
                        if (st.readingOrdinate == kAbs && std::isfinite(st.reading))
                            o["A"] = fromRead ? st.reading - b : st.reading;
                        if (st.readingOrdinate == kRaw && std::isfinite(st.reading)) {
                            if (fromScan) {   // Lambda: A from the background (blank) scan at this wavelength
                                const Spectrum bg = background();
                                for (int i = 0; i + 1 < bg.size(); ++i)
                                    if ((nm - bg.x[i]) * (nm - bg.x[i + 1]) <= 0) {
                                        const double t = bg.x[i] == bg.x[i + 1] ? 0 : (nm - bg.x[i]) / (bg.x[i + 1] - bg.x[i]);
                                        b = bg.y[i] + t * (bg.y[i + 1] - bg.y[i]);
                                        break;
                                    }
                            }
                            if (std::isfinite(b) && b > 0 && st.reading > 0) o["A"] = std::log10(b / st.reading);
                            else o["note"] = "raw: no blank at this wavelength";
                        }
                    }
                    out.append(o);
                    if (o["A"].isDouble()) {
                        ++count;
                        sum += o["A"].toDouble();
                    }
                    {
                        QMutexLocker l(&m_mutex);
                        m_status = st;
                        m_statusTime = nowEpoch();
                        QString t = QStringLiteral("reading at %1 nm").arg(nm, 0, 'g', 6);
                        if (count) t += QStringLiteral("  ·  A %1 (mean of %2)").arg(sum / count, 0, 'f', 4).arg(count);
                        if (forS > 0) t += QStringLiteral("  ·  %1 of %2 s").arg(std::min(forS, lastT), 0, 'f', 0).arg(forS, 0, 'g', 3);
                        m_connectStep = t;
                    }
                    first = false;
                }
                if (forS > 0 && !std::isfinite(firstValidT) && !m_stop) {
                    *e = QStringLiteral("no valid reading at %1 nm in %2 s (light too weak or blocked?)")
                             .arg(nm, 0, 'g', 6).arg(lastT, 0, 'f', 0);
                    return false;
                }
            }
            QMutexLocker l(&m_mutex);
            if (asBlank) {
                if (blanks.size() != nms.size()) {
                    *e = "no reading on the blank";
                    return false;
                }
                m_blankReadings = blanks;
                m_readBlank = taken;
                m_readBlank.time = QDateTime::currentDateTime();
                m_readBlank.valid = true;
            }
            m_usedBlank = used;
            m_readings = out;
            return true;
        });
        return ok({{"job", job}, {"started", true}});
    }
    if (job == "autozero") {
        if (!caps.autoZero) return err("auto zero is not available for this instrument");
        startJob(job, [this, cell = params().blankCell](QString* e) { return toCell(cell, e) && m_driver->autoZero(e); });
        return ok({{"job", job}, {"started", true}});
    }
    ScanParams p = ScanParams::fromJson(r, params());
    QString e;
    if (!probe->validate(p, &e)) return err(e);
    const Blank taken = blankFor(p, {}), kept = scanBlank();
    const QString misfit = isEnergy(p) || !kept.valid ? QString() : blankMisfit(kept, taken);
    if (job == "scan" && !misfit.isEmpty() && !r["no_baseline"].toBool())
        return err("The blank does not fit: " + misfit +
                   ". Take a new one (baseline), or scan uncorrected with no_baseline=true.");
    {
        QMutexLocker l(&m_mutex);
        m_params = p;
    }
    const auto keep = [this, taken](const Spectrum& s) {   // caller holds m_mutex
        m_scanBlank = taken;
        m_scanBlank.time = QDateTime::currentDateTime();
        m_scanBlank.valid = true;
        if (s.isEmpty()) return;
        m_scanBlank.lowNm = std::min(s.x.first(), s.x.last());
        m_scanBlank.highNm = std::max(s.x.first(), s.x.last());
        m_background = s;
        m_background.meta["blank_id"] = taken.id;
    };
    auto progress = [this](int done, int total, const Spectrum& part) { setProgress(done, total, part); };
    if (job == "baseline" && caps.baselineKind == "instrument") {
        startJob(job, [this, p, progress, keep](QString* e) {
            {
                QMutexLocker l(&m_mutex);
                m_scanBlank = {};   // the one in the instrument is replaced from here on
            }
            if (!m_driver->baseline(p, progress, m_stop, e)) return false;
            QMutexLocker l(&m_mutex);
            keep({});
            return true;
        });
    } else if (job == "baseline" && caps.baselineKind == "absorbance") {   // the driver's scan, kept here
        startJob(job, [this, p, progress, keep](QString* e) {
            if (!toCell(p.blankCell, e) || !m_driver->baseline(p, progress, m_stop, e)) return false;
            Spectrum s = m_driver->baselineData();
            s.title = "baseline";
            QMutexLocker l(&m_mutex);
            markSimulated(&s);
            keep(s);
            m_spectrum = s;
            return true;
        });
    } else if (job == "baseline") {   // Lambda: a background scan, kept here
        startJob(job, [this, p, progress, keep](QString* e) {
            Spectrum s;
            if (!m_driver->scan(p, &s, progress, m_stop, e)) return false;
            s.title = "background";
            QMutexLocker l(&m_mutex);
            markSimulated(&s);
            keep(s);
            m_spectrum = s;
            return true;
        });
    } else {
        const QString title = r["title"].toString();
        const bool bare = r["no_baseline"].toBool();   // said to be uncorrected
        const QString used = bare || isEnergy(p) || !kept.valid ? QString() : kept.id;
        // the UV-2101PC corrects with the baseline in it, whatever is asked for: said in the file
        const bool inInstrument = caps.baselineKind == "instrument", still = bare && kept.valid && inInstrument;
        startJob(job, [this, p, progress, title, bare, used, inInstrument, still, misfit](QString* e) {
            Spectrum s;
            if (bare) m_driver->setBaselineData({});
            if (!toCell(p.sampleCell, e)) return false;
            ScanParams q = p;   // a result measured against a kept baseline is A; %T is how it is shown (as on the Lambda)
            if (m_driver->capabilities().baselineKind == "absorbance" && q.ordinate == kPercentT) q.ordinate = kAbs;
            if (!m_driver->scan(q, &s, progress, m_stop, e)) {
                // Stop keeps the points so far (as the vendor programs did); a stopped background is not kept
                if (!s.meta.value("stopped").toBool() || s.size() < 2) return false;
                m_log.note(*e + "; the points so far are kept");
                e->clear();
            }
            s.title = title.isEmpty() ? QStringLiteral("scan ") + s.time.toString("yyyy-MM-dd HH:mm:ss") : title;
            QMutexLocker l(&m_mutex);
            m_usedBlank = used;
            if (!used.isEmpty()) s.meta["blank_id"] = used;
            else if (inInstrument) s.meta["baseline"] = "the one in the instrument";
            else if (!isEnergy(p)) s.meta["uncorrected"] = true;
            if (still) s.meta["note"] = "no new blank: the instrument still applied its last baseline" +
                                        (misfit.isEmpty() ? QString() : " (" + misfit + ")");
            if (isEnergy(p)) {   // single beam: the energy itself, no blank
                s.meta["energy"] = p.ordinate;
            } else if (s.ordinate == kRaw && used.isEmpty()) {
                if (bare) s.meta["note"] = "raw: no blank was used";
            } else if (s.ordinate == kRaw && !m_background.isEmpty()) {
                Spectrum a;
                QString e2;
                if (absorbanceFromRatio(m_background, s, &a, &e2)) {
                    a.meta["background_time"] = m_background.time.toString(Qt::ISODate);
                    s = a;
                } else {
                    s.meta["note"] = "raw: background does not match (" + e2 + "); take a new baseline";
                    s.meta.remove("blank_id");
                    s.meta["uncorrected"] = true;
                    m_usedBlank.clear();
                }
            }
            markSimulated(&s);
            m_spectrum = s;
            return true;
        });
    }
    return ok({{"job", job}, {"started", true}, {"params", p.toJson()}});
}

void Session::startJob(const QString& job, std::function<bool(QString*)> work) {
    m_busy = true;
    m_stop = false;
    {
        QMutexLocker l(&m_mutex);
        m_job = job;
        m_connectStep.clear();
        m_done = m_total = 0;
        m_partial = {};
    }
    m_log.note("job " + job + " started");
    m_jobStartMs = QDateTime::currentMSecsSinceEpoch();
    emit stateChanged();
    QMetaObject::invokeMethod(m_worker, [this, job, work] {
        QString e;
        bool r = false;
        if (job != "read_at") m_atNm = NAN;   // anything else may move the monochromator
        if (job == "baseline" || (job == "autozero" && m_kind != "lambda750")) {   // (the Lambda's is only a 0 %T)
            QMutexLocker l(&m_mutex);
            m_readBlank = {};
        }
        if (job != "connect" && job != "listen" && !m_driver) e = "not connected";
        else {
            if (m_driver) m_driver->setBaselineData(background());
            r = work(&e);
        }
        if (!r && m_kind == "gbc920") m_atNm = NAN;   // it may have stopped anywhere
        if (!r && m_io && !m_io->fault().isEmpty()) e = m_io->fault();
        if (!r && job != "connect" && dropIfLost()) e = lostMessage();
        QMetaObject::invokeMethod(this, [this, job, r, e] { finishJob(job, r, e); }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void Session::finishJob(const QString& job, bool r, const QString& e) {
    {
        QMutexLocker l(&m_mutex);
        m_lastJob = job;
        m_lastOk = r;
        m_lastError = e;
        m_job.clear();
        m_connectStep.clear();
        m_partial = {};
        if (job == "connect" && !r) {
            m_connected = false;
            m_haveLiveCaps = false;
        }
        if (job == "listen") m_listening = {};
        if (job == "clear" && r) m_scanArmed = false;
        else if (!r && e.startsWith(kScanArmed)) m_scanArmed = true;
        else if (r && (job == "scan" || job == "baseline")) m_scanArmed = false;
        if (job == "connect") {
            m_needsInit = r ? !m_identity["initialised"].toBool(true) : e.startsWith(kNotInitialised);
            if (r && !m_needsInit && m_kind == "gbc920") m_lastConnect.remove("sim_cold");   // initialised now: a reconnect finds it so
            m_initRunning = false;
        }
    }
    m_log.note(QStringLiteral("job %1 %2%3").arg(job, r ? "done" : "failed", e.isEmpty() ? "" : ": " + e));
    m_busy = false;
    {
        QJsonObject j{{"kind", "job"}, {"job", job}, {"ok", r},
                      {"duration_s", (QDateTime::currentMSecsSinceEpoch() - m_jobStartMs) / 1000.0}};
        if (!e.isEmpty()) j["error"] = e;
        m_log.event(j);
    }
    emit jobFinished(job, r, e);
    emit stateChanged();
    emit spectrumChanged();
    checkIdle();
}

QJsonObject Session::cmdInitialise(const QJsonObject& r) {
    QJsonObject c;
    {
        QMutexLocker l(&m_mutex);
        c = m_lastConnect;
    }
    if (c.isEmpty()) return err("connect first");
    {
        QMutexLocker l(&m_mutex);
        if (m_connected && !m_needsInit) return err("already connected and initialised");
    }
    c["initialise"] = true;
    if (r.contains("sim_cold")) c["sim_cold"] = r["sim_cold"];
    return cmdReconnect(c);
}

QJsonObject Session::cmdReconnect(const QJsonObject& r) {
    if (m_busy) return err("busy with " + m_job);
    QJsonObject c;
    {
        QMutexLocker l(&m_mutex);
        c = m_lastConnect;
    }
    if (c.isEmpty()) return err("nothing to reconnect to (connect first)");
    if (isConnected()) cmdDisconnect();
    c["cmd"] = "connect";
    c["reconnect"] = true;
    if (r.contains("yes")) c["yes"] = r["yes"];
    if (r["initialise"].toBool()) c["initialise"] = true;
    if (r.contains("answer_no")) c["answer_no"] = r["answer_no"];
    if (r.contains("sim_cold")) c["sim_cold"] = r["sim_cold"];
    m_log.note(r["initialise"].toBool() ? "initialising (the operator asked)" : "reconnecting");
    return cmdConnect(c);
}

void Session::setProgress(int done, int total, const Spectrum& part) {
    {
        QMutexLocker l(&m_mutex);
        m_done = done;
        m_total = total;
        if (!part.isEmpty()) m_partial = part;
    }
    emit stateChanged();
    if (!part.isEmpty()) emit spectrumChanged();
}

void Session::pollStatus() {   // worker thread
    if (!m_driver || m_busy || m_inPoll || m_pollPaused) return;
    m_inPoll = true;
    InstrumentStatus st;
    QString e;
    const bool r = m_driver->status(&st, &e);
    const QJsonObject live = m_driver->liveIdentity();
    QJsonObject changedId;
    bool dropped = false;
    {
        QMutexLocker l(&m_mutex);
        if (r) {
            m_status = st;
            m_statusTime = nowEpoch();
            m_statusError.clear();
        } else {
            m_statusError = e;
        }
        bool changed = false;   // a late reply (VWR: 0A after connecting) updates the identity
        // VWR: another serial reported now than the one chosen: no blank kept is used any more (a new one is needed)
        if (m_connected && live.value("serial_match").toString() == "mismatch" &&
            m_identity.value("serial_match").toString() != "mismatch") {
            m_background = {};
            m_scanBlank = m_readBlank = {};
            m_blankReadings.clear();
            m_driver->setBaselineData({});
            if (auto* v = dynamic_cast<VwrDriver*>(m_driver.get())) v->clearZero();
            dropped = true;
        }
        for (auto it = live.begin(); it != live.end(); ++it)
            if (m_identity.value(it.key()) != it.value()) {
                m_identity[it.key()] = it.value();
                changed = true;
            }
        if (changed && m_connected) {
            changedId = m_identity;
            if (m_driver) m_liveCaps = m_driver->capabilities();
        }
    }
    m_inPoll = false;
    if (!changedId.isEmpty()) {
        m_log.note("the instrument's identity changed: reported serial " +
                   (changedId["reported_serial"].toString().isEmpty() ? QStringLiteral("unknown") : changedId["reported_serial"].toString()) +
                   " (" + changedId["serial_match"].toString() + ")");
        if (changedId["serial_match"].toString() == "mismatch")
            m_log.note(vwr::serialMismatchText(changedId["selected_serial"].toString(), changedId["reported_serial"].toString()));
        if (dropped) m_log.note("serial mismatch: the blanks kept were dropped; take a new blank");
        m_log.event({{"kind", "identity"}, {"identity", changedId}, {"update", true}});
    }
    if (!r && dropIfLost()) {
        QMetaObject::invokeMethod(this, [this] { reportResult("connection", false, lostMessage()); },
                                  Qt::QueuedConnection);
        return;
    }
    emit stateChanged();
}

QString Session::lostMessage() const {
    return (m_linkEndedDrop ? QStringLiteral("The instrument ended the link (it may have left PC mode). Connect again.")
                            : QStringLiteral("The serial adapter was unplugged. Plug it in and connect again."))
           + (m_lampLeftOn ? QStringLiteral(" The deuterium lamp may still be on; it is switched off when you connect.") : QString());
}

// worker thread: if the port itself has gone (adapter unplugged), close everything so Connect works again
bool Session::dropIfLost() {
    if (!m_io) return false;
    m_linkEndedDrop = !m_io->lost() && m_driver && m_driver->linkEnded();   // (VWR: it left PC mode)
    if (!m_io->lost() && !m_linkEndedDrop) return false;
    m_pollTimer->stop();
    m_io->note(m_linkEndedDrop ? "the instrument ended the link: disconnected" : "the port has gone (adapter unplugged): disconnected");
    m_io->close();
    m_lampLeftOn = m_driver && m_driver->lampMayBeOn();
    m_driver.reset();
    m_io.reset();
    {
        QMutexLocker l(&m_mutex);
        m_connected = false;
        m_haveLiveCaps = false;
        m_status = {};
        m_transportDesc.clear();
        clearReported(&m_identity);
    }
    m_log.note(m_linkEndedDrop ? "disconnected: the instrument ended the link" : "disconnected: the adapter was unplugged");
    return true;
}

QJsonObject Session::cmdSpectrum(const QJsonObject& r) {
    const QString which = r["which"].toString("current");
    Spectrum s = which == "background" ? background() : spectrum();
    if (s.isEmpty()) return err("no " + which + " spectrum yet");
    const QString ord = r["ordinate"].toString();
    if (!ord.isEmpty()) {
        Spectrum c;
        QString e;
        if (!s.convertedTo(ord == "T" ? kPercentT : ord, &c, &e)) return err(e);
        s = c;
    }
    return ok({{"spectrum", s.toJson(r["points"].toBool(true))}});
}

QJsonObject Session::cmdBackground(const QJsonObject& r) {
    if (r["clear"].toBool()) {
        if (m_busy) return err("busy with " + m_job);
        QMutexLocker l(&m_mutex);
        m_background = {};
        m_readBlank = {};
        if (m_kind != "uv2101pc") m_scanBlank = {};   // (that one stays in the instrument)
    }
    return ok({{"background", background().toJson(false)}});
}

QJsonObject Session::cmdSave(const QJsonObject& r) {
    const QString path = r["path"].toString();
    if (path.isEmpty()) return err("path=<file.csv or file.jdx>");
    const QString which = r["which"].toString("current");
    Spectrum s = which == "background" ? background() : spectrum();
    if (s.isEmpty()) return err("no " + which + " spectrum to save");
    const QString ord = r["ordinate"].toString();
    if (!ord.isEmpty()) {
        Spectrum c;
        QString e;
        if (!s.convertedTo(ord == "T" ? kPercentT : ord, &c, &e)) return err(e);
        s = c;
    }
    QString e;
    if (!saveSpectrumFile(s, path, &e)) return err(e);
    m_log.note("saved " + path);
    return ok({{"path", QFileInfo(path).absoluteFilePath()}, {"points", s.size()}, {"ordinate", s.ordinate}});
}

QJsonObject Session::cmdOpen(const QJsonObject& r) {
    const QString path = r["path"].toString();
    if (isActive()) return err("a measurement is running: open it when it is done");
    CsvChoices c;   // nobody to ask here: options, else the preselection (with a note) or a refusal
    if (r.contains("unit")) {
        c.unit = unitFromWord(r["unit"].toString());
        if (c.unit.isEmpty()) return err("unit=absorbance|transmittance|raw");
    }
    if (r["decimal_comma"].toBool() && r["comma_separated"].toBool()) return err("decimal_comma or comma_separated, not both");
    if (r["decimal_comma"].toBool()) c.commas = "decimal";
    if (r["comma_separated"].toBool()) c.commas = "columns";
    QList<Spectrum> v;
    CsvInfo info;
    QString e;
    if (!readSpectraFile(path, c, &v, &info, &e)) {
        if (info.commasAsked) e += " (decimal_comma=true or comma_separated=true)";
        return err(e);
    }
    {   // the window gets all it read and says it as File > Open does (one unit shown: the first's); one signal, one path
        QMutexLocker l(&m_mutex);
        m_spectrum = v.first();
        m_opened = v;
        m_openedPath = QFileInfo(path).absoluteFilePath();
        m_openedNotes = info.notes;
    }
    emit opened();
    const OpenedView view = openedView(v, path, info.notes);   // the window's words, counts and ticks
    QStringList notes = view.notes;
    if (!info.noUnit.isEmpty() && c.unit.isEmpty()) notes << "unit=absorbance|transmittance|raw chooses the unit.";
    const bool pts = r["points"].toBool(false);
    QJsonArray shown;
    for (const Spectrum& s : view.shown) shown.append(s.toJson(pts));
    QJsonObject o{{"spectrum", view.shown.first().toJson(pts)}, {"spectra", shown}, {"message", view.message}, {"read", int(v.size())}};
    if (!notes.isEmpty()) o["notes"] = QJsonArray::fromStringList(notes);
    if (!info.leftOut.isEmpty()) o["left_out"] = QJsonArray::fromStringList(info.leftOut);
    if (!info.noUnit.isEmpty()) o["no_unit"] = QJsonArray::fromStringList(info.noUnit);
    if (!view.converted.isEmpty()) o["converted"] = QJsonArray::fromStringList(view.converted);
    if (view.leftOutPoints) o["left_out_points"] = view.leftOutPoints;
    if (!view.listed.isEmpty()) o["listed"] = QJsonArray::fromStringList(view.listedNames);
    return ok(o);
}

QJsonObject Session::cmdLog(const QJsonObject& r) {
    const int max = r["max"].toInt(500);
    QVector<TrafficEntry> v = r.contains("tail") ? m_log.tail(r["tail"].toInt(50))
                                                 : m_log.since(qint64(r["since"].toDouble(0)), max);
    QJsonArray a;
    for (const auto& e : v) a.append(e.toJson());
    return ok({{"entries", a}, {"last_seq", m_log.lastSeq()}, {"log_file", m_log.file()}});
}

QJsonObject Session::cmdSim(const QJsonObject& r) {
    const QString key = r["key"].toString();
    const QJsonValue value = r["value"];
    if (!isConnected()) return err("not connected");
    if (m_busy) return err("busy with " + m_job);
    bool done = false;
    QString e;
    QJsonValue now;
    QMetaObject::invokeMethod(m_worker, [&] {
        auto* st = dynamic_cast<SimTransport*>(m_io.get());
        if (!st) {
            e = "not a simulated connection";
            return;
        }
        if (key == "unplugged") {
            if (value.isBool()) st->setUnplugged(value.toBool());
            done = true;
            now = st->unplugged();
            return;
        }
        if (key == "adapter_unplugged") {   // the adapter itself: the session disconnects by itself
            if (value.isBool()) st->setAdapterGone(value.toBool());
            done = true;
            now = st->lost();
            return;
        }
        if (!value.isUndefined() && !value.isNull()) done = st->simulator()->setOption(key, value, &e);
        else done = true;
        now = st->simulator()->option(key);
    }, Qt::BlockingQueuedConnection);
    if (!done) return err(e);
    if (key == "time_scale" && now.isDouble()) m_activeSimScale = now.toDouble();
    return ok({{"key", key}, {"value", now}});
}

}  // namespace uvvis
