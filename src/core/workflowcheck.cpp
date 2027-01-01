// The instrument check of the Workflow: noise and drift, wavelength accuracy (deuterium lines), photometric accuracy
// (potassium dichromate). Only the Session's own jobs (set, read_at, line_scan, sim) are strung together; the
// calculations and the history are in instrumentcheck.cpp.
#include "core/instrumentcheck.h"
#include "core/workflow.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <cmath>

namespace uvvis {

namespace {
QJsonObject okj(QJsonObject o = {}) {
    o["ok"] = true;
    return o;
}
QJsonObject errj(const QString& m) { return {{"ok", false}, {"error", m}}; }
QJsonArray nmArray() {
    QJsonArray a;
    for (const auto& d : check::dichromateLines()) a.append(d.nm);
    return a;
}
}  // namespace

QJsonObject Workflow::checkAvailability() const {
    // (no m_session->state() here: state() asks the workflow for this)
    const QString kind = m_session->kind();
    QJsonObject a;
    if (!m_session->isConnected()) {
        const QString why = QStringLiteral("Connect first.");
        return {{"noise", why}, {"wavelength", why}, {"dichromate", why}};
    }
    const Capabilities caps = m_session->capabilities();   // the connected instrument's (e.g. a VIS-only model)
    const bool reads = caps.gotoWavelength;
    a["noise"] = reads ? QString() : QStringLiteral("Not available on this instrument: no readings at one wavelength.");
    a["wavelength"] = check::lineCheckNote(kind, caps.lines);
    a["dichromate"] = !reads ? QStringLiteral("Not available on this instrument: no readings at one wavelength.")
                    : caps.minNm > 235 ? QStringLiteral("Not available: the instrument does not reach 235 nm.")
                                                         : QString();
    return a;
}

QJsonObject Workflow::checkJson() const {
    const QString kind = m_session->kind();
    const QString serial = m_session->identity()["serial"].toString();
    const bool sim = m_session->isSimulated();
    // the current result only under its own instrument (same kind, serial, simulated or not)
    const QJsonObject& res = m_check.result;
    const bool mine = !res.isEmpty() && m_session->isConnected() && res["instrument"].toString() == kind
                      && res["serial"].toString() == serial && res["simulated"].toBool() == sim;
    QJsonObject o{{"available", checkAvailability()}, {"name", m_check.name}, {"phase", m_check.phase},
                  {"params", m_check.params}, {"result", mine ? res : QJsonObject()}};
    if (!m_check.error.isEmpty()) o["error"] = m_check.error;
    if (!m_check.lamp.isEmpty()) o["lamp"] = m_check.lamp;
    const check::NoiseLimits lim = check::noiseLimits(kind);
    o["noise_limits"] = QJsonObject{{"source", lim.source}, {"rms_pass", lim.rmsPass}, {"rms_fail", lim.rmsFail},
                                    {"pp_pass", lim.ppPass}, {"pp_fail", lim.ppFail}, {"drift_pass", lim.driftPass},
                                    {"drift_fail", lim.driftFail}};
    QJsonObject last;
    if (!kind.isEmpty())
        for (const QString& c : {QStringLiteral("noise"), QStringLiteral("wavelength"), QStringLiteral("dichromate")}) {
            const QJsonObject e = check::lastResult(m_store.root(), c, kind, serial, sim);
            if (!e.isEmpty()) last[c] = e;
        }
    o["last"] = last;
    return o;
}

// A new connection: a check of the old one is not continued (the dichromate check's solution would be read on another
// instrument, against another blank) and its result is not shown as this one's.
void Workflow::checkConnectionChanged() {
    if (m_check.name.isEmpty() || m_check.phase == "measuring") return;
    if (m_check.connection == connectionKey() && m_check.simulated == m_session->isSimulated()) return;
    if (m_check.phase == "waiting") {
        if (m_prompt.kind == "check") clearPrompt();
        m_session->log()->note("instrument check " + m_check.name + " dropped: a different connection");
    }
    m_check = {};
    emit changed();
}

QString Workflow::checkBusy() const {
    const QString busy = checkReady();
    if (!busy.isEmpty()) return busy;
    if (m_series.running || m_series.waitingToStart) return QStringLiteral("a time series is running (series_stop first)");
    if (m_queueRunning) return QStringLiteral("a queue is running (cancel all=true first)");
    if (hasPrompt()) return QStringLiteral("waiting for the operator: %1 (continue or cancel first)").arg(m_prompt.text);
    return {};
}

// Stop ends the whole check: no step starts after it, no step's result counts (the session's Stop ends only a job, and
// a reading for a time ends early but well)
QList<Workflow::Step> Workflow::checkGuard(QList<Step> steps) {
    for (Step& st : steps) {
        auto start = std::move(st.start);
        auto done = std::move(st.done);
        st.start = [this, start] { return m_check.stopped ? errj("stopped") : start ? start() : okj(); };
        st.done = [this, done](QString* e) {
            if (m_check.stopped) {
                *e = "stopped";
                return false;
            }
            return done ? done(e) : true;
        };
    }
    return steps;
}

// Simulator only: the blank or the solution in the beam, and a faster clock for long checks
// Single beam energy gives no absorbance: a check reads in A. Set before its procedure starts (settings are not changed
// while one runs), and again before the dichromate solution (a change made while the check waited counts too).
QString Workflow::checkToAbsorbance() {
    if (!isEnergy(m_session->params())) return {};
    const QJsonObject r = m_session->handle({{"cmd", "set"}, {"ordinate", "A"}});
    return r["ok"].toBool() ? QString() : r["error"].toString();
}

QList<Workflow::Step> Workflow::checkSimSteps(bool sampleIn, double dichromateMgL, bool fast) const {
    if (!isSimulated()) return {};
    Session* s = m_session;
    QList<Step> out{Step{[s, sampleIn, dichromateMgL] {
                             s->handle({{"cmd", "sim"}, {"key", "dichromate"}, {"value", dichromateMgL}});
                             s->handle({{"cmd", "sim"}, {"key", "sample"}, {"value", sampleIn}});
                             return okj();
                         }, nullptr}};
    if (fast && s->simTimeScale() > 0.01)
        out << Step{[s] { s->handle({{"cmd", "sim"}, {"key", "time_scale"}, {"value", 0.01}}); return okj(); }, nullptr};
    return out;
}

bool Workflow::startCheck(const QString& name, const QJsonObject& params, QList<Step> steps, QString* error) {
    Check c;
    c.name = name;
    c.phase = "measuring";
    c.params = params;
    c.prevScale = isSimulated() ? m_session->simTimeScale() : NAN;
    c.connection = connectionKey();
    c.simulated = isSimulated();
    const Check before = m_check;
    m_check = c;
    if (runProcedure("instrument check", checkGuard(std::move(steps)), [this](bool r, const QString& e) { finishCheck(r, e); }, error))
        return true;
    m_check = before;
    return false;
}

QJsonObject Workflow::cmdCheck(const QString& cmd, const QJsonObject& r) {
    if (cmd == "check") return okj({{"check", checkJson()}});
    if (cmd == "check_history") {
        const QString kind = r["all"].toBool() ? QString() : m_session->kind();
        return okj({{"history", check::readHistory(m_store.root(), kind, r["n"].toInt(10))}});
    }
    const QString name = cmd.mid(6);
    if (name != "noise" && name != "wavelength" && name != "dichromate") return errj("unknown check: " + cmd);
    // nothing is touched before the check can start: no series, queue or question is interrupted
    const QString busy = checkBusy();
    if (!busy.isEmpty()) return errj(busy);
    const QString why = checkAvailability()[name].toString();
    if (!why.isEmpty()) return errj(why);
    Session* s = m_session;
    QString e;
    if (name == "noise") {
        const double nm = r["nm"].toDouble(500), minutes = r["minutes"].toDouble(10);
        const QJsonObject caps = s->state()["capabilities"].toObject();
        if (!(nm >= caps["min_nm"].toDouble() && nm <= caps["max_nm"].toDouble()))
            return errj(QStringLiteral("nm: %1 to %2").arg(caps["min_nm"].toDouble()).arg(caps["max_nm"].toDouble()));
        if (!(minutes >= 1 && minutes <= 60)) return errj("minutes: 1 to 60");
        QList<Step> steps = checkSimSteps(false, 0, true);
        if (const QString bad = checkToAbsorbance(); !bad.isEmpty()) return errj(bad);
        steps << Step{[s, nm] { return s->handle({{"cmd", "read_at"}, {"nm", nm}, {"blank", true}, {"zero", true}}); }, nullptr};
        // the timed readings against that blank, in the blank's cell (a cell changer does not move to the sample)
        steps << Step{[s, nm, minutes] {
                          return s->handle({{"cmd", "read_at"}, {"nm", nm}, {"for_s", minutes * 60}, {"in_blank_cell", true},
                                            {"blank_id", s->readBlank().id}});
                      },
                      [this, s](QString*) {
                          m_check.data = s->readings();
                          return true;
                      }};
        if (!startCheck(name, {{"nm", nm}, {"minutes", minutes}}, steps, &e)) return errj(e);
        return okj({{"started", true}, {"check", name}});
    }
    if (name == "wavelength") {
        QList<Step> steps = checkSimSteps(false, 0, false);
        for (const auto& l : check::deuteriumLines()) {
            const double from = std::round(l.nm) + 4, to = std::round(l.nm) - 4;
            steps << Step{[s, from, to] { return s->handle({{"cmd", "line_scan"}, {"from", from}, {"to", to}, {"step", 0.1}}); },
                          [this, s, l](QString*) {
                              const Spectrum sp = s->spectrum();
                              QJsonArray x, y;
                              for (int i = 0; i < sp.size(); ++i) { x.append(sp.x[i]); y.append(sp.y[i]); }
                              m_check.data.append(QJsonObject{{"line_nm", l.nm}, {"nm", x}, {"signal", y}});
                              return true;
                          }};
        }
        if (!startCheck(name, {}, steps, &e)) return errj(e);
        return okj({{"started", true}, {"check", name}});
    }
    // dichromate: the acid first, then the solution
    const double mass = r["mass_mg"].toDouble(NAN), volume = r["volume_ml"].toDouble(1000), path = r["path_cm"].toDouble(1);
    const QString bad = check::dichromateInputError(mass, volume, path);
    if (!bad.isEmpty()) return errj(bad);
    QList<Step> steps = checkSimSteps(false, 0, false);
    if (const QString bad2 = checkToAbsorbance(); !bad2.isEmpty()) return errj(bad2);
    steps << Step{[s] { return s->handle({{"cmd", "read_at"}, {"nm", nmArray()}, {"blank", true}}); },
                  [this, s](QString* err) {   // the acid's blank: the solution is read against exactly this one
                      m_check.blankId = s->readBlank().id;
                      if (!m_check.blankId.isEmpty()) return true;
                      *err = "no blank was kept";
                      return false;
                  }};
    Check c;
    c.name = name;
    c.phase = "measuring";
    c.params = {{"mass_mg", mass}, {"volume_ml", volume}, {"path_cm", path}};
    c.prevScale = isSimulated() ? m_session->simTimeScale() : NAN;
    c.connection = connectionKey();
    c.simulated = isSimulated();
    const Check before = m_check;
    m_check = c;
    const bool started = runProcedure("instrument check", checkGuard(steps), [this](bool r2, const QString& e2) {
        if (!r2 || m_check.stopped) return finishCheck(false, r2 ? QStringLiteral("stopped") : e2);
        m_check.phase = "waiting";
        setPrompt("check", QStringLiteral("Put the dichromate solution in the beam."), QStringLiteral("dichromate"),
                  [this] { return dichromateSample(); });
    }, &e);
    if (!started) {
        m_check = before;
        return errj(e);
    }
    return okj({{"started", true}, {"check", name}});
}

QJsonObject Workflow::dichromateSample() {
    if (m_check.name != "dichromate" || m_check.phase != "waiting") return errj("no dichromate check is waiting");
    if (m_check.connection != connectionKey() || m_check.simulated != isSimulated() || !m_session->isConnected()) {
        m_check.phase = "failed";
        m_check.error = "a different connection: start the check again";
        emit changed();
        return errj(m_check.error);
    }
    Session* s = m_session;
    const double mgL = m_check.params["mass_mg"].toDouble() / m_check.params["volume_ml"].toDouble() * 1000;
    // the simulator knows no path length: the same absorbance from a proportionally stronger solution
    QList<Step> steps = checkSimSteps(true, mgL * m_check.params["path_cm"].toDouble(1), false);
    const QString id = m_check.blankId;
    if (const QString bad = checkToAbsorbance(); !bad.isEmpty()) return errj(bad);
    steps << Step{[s, id] { return s->handle({{"cmd", "read_at"}, {"nm", nmArray()}, {"blank_id", id}}); },
                  [this, s](QString*) { m_check.data = s->readings(); return true; }};
    m_check.phase = "measuring";
    m_check.stopped = false;
    QString e;
    if (!runProcedure("instrument check", checkGuard(steps), [this](bool r, const QString& e2) { finishCheck(r, e2); }, &e)) {
        m_check.phase = "waiting";
        return errj(e);
    }
    return okj({{"started", true}, {"check", "dichromate"}});
}

void Workflow::finishCheck(bool okRun, const QString& error) {
    if (std::isfinite(m_check.prevScale) && isSimulated()) {
        m_session->handle({{"cmd", "sim"}, {"key", "time_scale"}, {"value", m_check.prevScale}});
        m_session->handle({{"cmd", "sim"}, {"key", "dichromate"}, {"value", 0}});
    }
    const QJsonObject st = m_session->state();
    // the Lambda's lamp change, moved to 700 nm for the line scans: said that it was put back (or not), also after a
    // failure, Stop or a dropped connection
    if (m_check.name == "wavelength" && st["last_job"].toString() == "line_scan")
        m_check.lamp = st["line_scan_note"].toString();
    if (!okRun || m_check.stopped) {   // never a verdict after Stop
        m_check.phase = "failed";
        m_check.error = okRun ? QStringLiteral("stopped") : error;
        emit changed();
        return;
    }
    const QString kind = st["instrument"].toString();
    const QString serial = st["identity"].toObject()["serial"].toString();
    const bool sim = st["simulated"].toBool();
    QJsonObject result;
    QString summary;
    QByteArray csv;
    if (sim) csv += "# SIMULATED: not a measurement, the simulator answered (no instrument)\n";
    csv += "# LibreUVVis instrument check: " + m_check.name.toUtf8() + ", " + kind.toUtf8() +
           (serial.isEmpty() ? QByteArray() : ", serial " + serial.toUtf8()) + ", " + now().toString(Qt::ISODate).toUtf8() + "\n";
    if (m_check.name == "noise") {
        QVector<double> t, a;
        csv += "t_s,absorbance\n";
        for (const QJsonValue& v : m_check.data) {
            const QJsonObject o = v.toObject();
            if (!o["A"].isDouble()) continue;
            t << o["t"].toDouble();
            a << o["A"].toDouble();
            csv += QByteArray::number(t.last(), 'f', 3) + "," + QByteArray::number(a.last(), 'f', 6) + "\n";
        }
        const check::NoiseLimits lim = check::noiseLimits(kind);
        const check::NoiseResult nr = check::evaluateNoise(t, a, lim);
        result = check::toJson(nr, lim);
        result["nm"] = m_check.params["nm"];
        summary = QStringLiteral("noise %1 A RMS, %2 A peak-to-peak; drift %3")
                      .arg(nr.rms, 0, 'f', 5).arg(nr.pp, 0, 'f', 5)
                      .arg(std::isfinite(nr.driftPerH) ? QString::number(nr.driftPerH, 'f', 5) + " A/h" : QStringLiteral("not measured"));
    } else if (m_check.name == "wavelength") {
        QVector<double> found, previous;
        // a shift only against the same instrument: without a serial number (GBC 920) two instruments look alike
        const QJsonObject last = check::lastResult(m_store.root(), "wavelength", kind, serial, sim);
        const bool identified = !serial.isEmpty() && last["serial"].toString() == serial;
        const QJsonArray prevLines = identified ? last["result"].toObject()["lines"].toArray() : QJsonArray();
        csv += "line_nm,wavelength_nm,signal\n";
        for (int i = 0; i < m_check.data.size(); ++i) {
            const QJsonObject d = m_check.data[i].toObject();
            QVector<double> x, y;
            const QJsonArray xs = d["nm"].toArray(), ys = d["signal"].toArray();
            for (int k = 0; k < xs.size() && k < ys.size(); ++k) {
                x << xs[k].toDouble();
                y << ys[k].toDouble();
                csv += QByteArray::number(d["line_nm"].toDouble(), 'f', 2) + "," + QByteArray::number(x.last(), 'f', 2) + "," +
                       QByteArray::number(y.last(), 'g', 8) + "\n";
            }
            found << check::peakCentre(x, y);
            previous << (i < prevLines.size() && prevLines[i].toObject()["found_nm"].isDouble()
                             ? prevLines[i].toObject()["found_nm"].toDouble() : NAN);
        }
        const check::WavelengthResult wr = check::evaluateWavelength(found, previous);
        result = check::toJson(wr);
        if (!m_check.lamp.isEmpty()) result["lamp"] = m_check.lamp;
        if (!identified && !last.isEmpty()) {
            result["shift_note"] = QStringLiteral("not compared: instrument not identified");
            result["meaning"] = wr.meaning + QStringLiteral(" Shift since the last check not compared: instrument not identified.");
        }
        QStringList parts;
        for (const auto& l : wr.lines)
            parts << QStringLiteral("%1 nm at %2").arg(l.expected, 0, 'f', 2)
                         .arg(std::isfinite(l.found) ? QString::number(l.found, 'f', 2) + " nm" : QStringLiteral("not found"));
        summary = parts.join("; ");
    } else {
        QVector<double> a;
        csv += "wavelength_nm,absorbance\n";
        for (const auto& d : check::dichromateLines()) {
            double v = NAN;
            for (const QJsonValue& x : m_check.data)
                if (std::abs(x.toObject()["nm"].toDouble() - d.nm) < 1e-6 && x.toObject()["A"].isDouble()) v = x.toObject()["A"].toDouble();
            a << v;
            csv += QByteArray::number(d.nm) + "," + (std::isfinite(v) ? QByteArray::number(v, 'f', 5) : QByteArray()) + "\n";
        }
        const double mass = m_check.params["mass_mg"].toDouble(), vol = m_check.params["volume_ml"].toDouble(),
                     path = m_check.params["path_cm"].toDouble();
        const check::DichromateResult dr = check::evaluateDichromate(a, mass, vol, path);
        result = check::toJson(dr);
        result["mass_mg"] = mass;
        result["volume_ml"] = vol;
        result["path_cm"] = path;
        QStringList parts;
        for (const auto& p : dr.points)
            parts << QStringLiteral("%1 nm %2 %").arg(p.nm).arg(std::isfinite(p.deviationPct) ? QString::number(p.deviationPct, 'f', 1) : QStringLiteral("?"));
        summary = parts.join(", ");
    }
    // the files: a name of their own for both (reserved by creating them; another session's or an older file is
    // never overwritten), every byte written, failures reported
    const QString stamp = now().toString("yyyy-MM-dd_HHmmss");
    const QString dir = check::historyDir(m_store.root());
    QString e;
    if (!QDir().mkpath(dir)) e = "can't create " + dir;
    QString base;
    QFile f, j;
    for (int k = 1; e.isEmpty() && k < 1000; ++k) {
        base = QDir(dir).filePath(k == 1 ? QStringLiteral("%1_%2_%3").arg(stamp, kind, m_check.name)
                                          : QStringLiteral("%1_%2_%3_%4").arg(stamp, kind, m_check.name).arg(k));
        if (QFile::exists(base + ".csv") || QFile::exists(base + ".json")) continue;
        f.setFileName(base + ".csv");
        if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) continue;
        j.setFileName(base + ".json");
        if (j.open(QIODevice::WriteOnly | QIODevice::NewOnly)) break;
        f.close();
        f.remove();
    }
    if (e.isEmpty() && (!f.isOpen() || !j.isOpen())) e = "can't create a file in " + dir;
    QJsonObject entry{{"time", now().toString(Qt::ISODate)}, {"check", m_check.name}, {"instrument", kind},
                      {"instrument_name", st["instrument_name"]}, {"serial", serial}, {"simulated", sim},
                      {"operator", m_settings.currentOperator()}, {"verdict", result["verdict"]},
                      {"summary", summary}, {"meaning", result["meaning"]}, {"advice", result["advice"]},
                      {"params", m_check.params}, {"result", result}, {"file", e.isEmpty() ? base + ".csv" : QString()},
                      {"software", "LibreUVVis " LIBREUVVIS_VERSION}};
    if (sim) entry["SIMULATED"] = "not a measurement: the simulator answered (no instrument)";
    const auto writeAll = [&e](QFile& file, const QByteArray& bytes) {
        if (!e.isEmpty()) return;
        if (file.write(bytes) != bytes.size() || !file.flush()) e = "can't write " + file.fileName() + ": " + file.errorString();
        file.close();
        if (e.isEmpty() && file.error() != QFileDevice::NoError) e = "can't write " + file.fileName() + ": " + file.errorString();
    };
    writeAll(f, csv);
    QJsonObject full = entry;
    full["data"] = m_check.data;
    writeAll(j, QJsonDocument(full).toJson());
    if (e.isEmpty()) check::appendHistory(m_store.root(), entry, &e);
    if (!e.isEmpty()) {
        entry["saved"] = false;
        entry["file"] = QString();
        m_session->log()->note("instrument check " + m_check.name + " not saved: " + e);
    }
    m_check.result = entry;
    m_check.phase = "done";
    m_check.error = e;
    m_session->log()->note("instrument check " + m_check.name + ": " + result["verdict"].toString() + ": " + summary);
    emit changed();
}

}  // namespace uvvis
