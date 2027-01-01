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
    const auto drv = makeDriver(kind);
    if (!drv) return {{"noise", "Connect first."}, {"wavelength", "Connect first."}, {"dichromate", "Connect first."}};
    const Capabilities caps = drv->capabilities();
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
    QJsonObject o{{"available", checkAvailability()}, {"name", m_check.name}, {"phase", m_check.phase},
                  {"params", m_check.params}, {"result", m_check.result}};
    if (!m_check.error.isEmpty()) o["error"] = m_check.error;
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

// Simulator only: the blank or the solution in the beam, and a faster clock for long checks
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
    const Check before = m_check;
    m_check = c;
    if (runProcedure("instrument check", std::move(steps), [this](bool r, const QString& e) { finishCheck(r, e); }, error))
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
    const QString busy = checkReady();
    if (!busy.isEmpty()) return errj(busy);
    const QString why = checkAvailability()[name].toString();
    if (!why.isEmpty()) return errj(why);
    clearPrompt();
    Session* s = m_session;
    QString e;
    if (name == "noise") {
        const double nm = r["nm"].toDouble(500), minutes = r["minutes"].toDouble(10);
        const QJsonObject caps = s->state()["capabilities"].toObject();
        if (!(nm >= caps["min_nm"].toDouble() && nm <= caps["max_nm"].toDouble()))
            return errj(QStringLiteral("nm: %1 to %2").arg(caps["min_nm"].toDouble()).arg(caps["max_nm"].toDouble()));
        if (!(minutes >= 1 && minutes <= 60)) return errj("minutes: 1 to 60");
        QList<Step> steps = checkSimSteps(false, 0, true);
        if (isEnergy(s->params()))   // single beam energy gives no absorbance
            steps << Step{[s] { return s->handle({{"cmd", "set"}, {"ordinate", "A"}}); }, nullptr};
        steps << Step{[s, nm] { return s->handle({{"cmd", "read_at"}, {"nm", nm}, {"blank", true}, {"zero", true}}); }, nullptr};
        steps << Step{[s, nm, minutes] { return s->handle({{"cmd", "read_at"}, {"nm", nm}, {"for_s", minutes * 60}}); },
                      [this, s, minutes](QString* err) {
                          m_check.data = s->readings();
                          const double last = m_check.data.isEmpty() ? 0 : m_check.data.last().toObject()["t"].toDouble();
                          if (last < 0.9 * minutes * 60) {
                              *err = "stopped";
                              return false;
                          }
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
    steps << Step{[s] { return s->handle({{"cmd", "read_at"}, {"nm", nmArray()}, {"blank", true}}); }, nullptr};
    Check c;
    c.name = name;
    c.phase = "measuring";
    c.params = {{"mass_mg", mass}, {"volume_ml", volume}, {"path_cm", path}};
    c.prevScale = isSimulated() ? m_session->simTimeScale() : NAN;
    const Check before = m_check;
    m_check = c;
    const bool started = runProcedure("instrument check", steps, [this](bool r2, const QString& e2) {
        if (!r2) return finishCheck(false, e2);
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
    Session* s = m_session;
    const double mgL = m_check.params["mass_mg"].toDouble() / m_check.params["volume_ml"].toDouble() * 1000;
    QList<Step> steps = checkSimSteps(true, mgL, false);
    steps << Step{[s] { return s->handle({{"cmd", "read_at"}, {"nm", nmArray()}}); },
                  [this, s](QString*) { m_check.data = s->readings(); return true; }};
    m_check.phase = "measuring";
    QString e;
    if (!runProcedure("instrument check", steps, [this](bool r, const QString& e2) { finishCheck(r, e2); }, &e)) {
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
    if (!okRun) {
        m_check.phase = "failed";
        m_check.error = error;
        emit changed();
        return;
    }
    const QJsonObject st = m_session->state();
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
        const QJsonObject last = check::lastResult(m_store.root(), "wavelength", kind, serial, sim);
        const QJsonArray prevLines = last["result"].toObject()["lines"].toArray();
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
    const QString stamp = now().toString("yyyy-MM-dd_HHmmss");
    QString base = QDir(check::historyDir(m_store.root())).filePath(stamp + "_" + kind + "_" + m_check.name);
    for (int k = 2; QFile::exists(base + ".csv"); ++k)
        base = QDir(check::historyDir(m_store.root())).filePath(QStringLiteral("%1_%2_%3_%4").arg(stamp, kind, m_check.name).arg(k));
    QJsonObject entry{{"time", now().toString(Qt::ISODate)}, {"check", m_check.name}, {"instrument", kind},
                      {"instrument_name", st["instrument_name"]}, {"serial", serial}, {"simulated", sim},
                      {"operator", m_settings.currentOperator()}, {"verdict", result["verdict"]},
                      {"summary", summary}, {"meaning", result["meaning"]}, {"advice", result["advice"]},
                      {"params", m_check.params}, {"result", result}, {"file", base + ".csv"},
                      {"software", "LibreUVVis " LIBREUVVIS_VERSION}};
    if (sim) entry["SIMULATED"] = "not a measurement: the simulator answered (no instrument)";
    QString e;
    QDir().mkpath(check::historyDir(m_store.root()));
    QFile f(base + ".csv");
    if (!f.open(QIODevice::WriteOnly) || f.write(csv) != csv.size()) e = "can't write " + f.fileName();
    f.close();
    QFile j(base + ".json");
    QJsonObject full = entry;
    full["data"] = m_check.data;
    if (e.isEmpty() && (!j.open(QIODevice::WriteOnly) || j.write(QJsonDocument(full).toJson()) < 0)) e = "can't write " + j.fileName();
    if (e.isEmpty()) check::appendHistory(m_store.root(), entry, &e);
    m_check.result = entry;
    m_check.phase = "done";
    m_check.error = e;
    m_session->log()->note("instrument check " + m_check.name + ": " + result["verdict"].toString() + ": " + summary);
    emit changed();
}

}  // namespace uvvis
