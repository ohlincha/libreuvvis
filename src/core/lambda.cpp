#include "core/lambda.h"

#include "core/trafficlog.h"

#include <QDeadlineTimer>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <cmath>

namespace uvvis {
namespace lambda {

bool parseError(const QByteArray& line, ErrorLine* e) {
    static const QRegularExpression re(R"re(^ERROR:\s*(-?\d+)\s*,\s*"?([^"]*)"?\s*$)re");
    const auto m = re.match(QString::fromLatin1(line.trimmed()));
    if (!m.hasMatch()) return false;
    e->code = m.captured(1).toInt();
    e->text = m.captured(2);
    return true;
}

bool parseStatus(const QByteArray& line, QString* phase, QString* activity) {
    const QByteArray l = line.trimmed();
    if (l.isEmpty() || l.startsWith("ERROR") || l.startsWith("OK:")) return false;
    const int c = l.indexOf(',');
    if (c < 0) return false;
    *phase = QString::fromLatin1(l.left(c));
    *activity = QString::fromLatin1(l.mid(c + 1));
    return true;
}

bool parseData(const QByteArray& line, QVector<double>* out, bool* endOfData) {
    *endOfData = false;
    ErrorLine e;
    if (parseError(line, &e)) {
        if (e.code == 110) {
            *endOfData = true;
            return true;
        }
        return false;
    }
    const QList<QByteArray> parts = line.trimmed().split(',');
    QVector<double> vals;
    for (const QByteArray& p : parts) {
        bool ok = false;
        const double v = p.trimmed().toDouble(&ok);
        if (!ok) return false;
        vals.append(v);
    }
    *out += vals;
    return !vals.isEmpty();
}

QByteArray fmt6(double v) { return QByteArray::number(v, 'f', 6); }

int pointCount(double start, double end, double step) {
    if (!(step > 0)) return -1;
    const double k = (start - end) / step;
    const double r = std::round(k);
    if (std::abs(k - r) > 1e-6 || r < 1) return -1;
    return int(r) + 1;
}

static constexpr double kMinNm = 175, kMaxNm = 3300;

bool checkLine(const QByteArray& line, QString* why) {
    // Sent by the vendor software exactly like this (recordings of 2026-11-29/30). Nothing that switches a lamp
    // (REG:UVLA, REG:VISLA; REG:LAMP only as the changeover table below), nothing from SERV:IICB (raw I2C) and no clock setting.
    static const QSet<QByteArray> exact = {
        "SYST:STOP", "SYST:STAT?", "SYST:ID?", "SYST:VERS?", "SERV:INST:SERN?", "DIAG:ACC:NAM?",
        "DIAG:MONO:POS?", "DIAG:SLIT:POS?", "DIAG:CBM:POS?", "DIAG:SAMP:POS?", "DIAG:IDLE:DATA?",
        "DIAG:0TCAL?", "DIAG:SLITCAL?", "DIAG:UVVISCAL?", "DIAG:NIRCAL?",
        "REG:SCAN:MODE MONO", "REG:SCAN:EN", "REG:SCAN:RUN", "REG:SCAN:DATA?", "REG:MONO:EN",
        "REG:0TCAL:MOD MEASURE", "REG:0TCAL:EN", "REG:0TCAL:SAVE",
        "REG:SLIT:MOD auto", "REG:SLIT:DEP:NUM 2", "REG:SLIT:DEP:WAV[1]  3350.000000",
        "REG:SLIT:DEP:POS[1]  servo", "REG:SLIT:DEP:WAV[2]  860.800000", "REG:SLIT:EN",
        "REG:AVER:MOD auto", "REG:AVER:DEP:NUM 2", "REG:AVER:DEP:WAV[1]  3350.000000",
        "REG:AVER:DEP:WAV[2]  860.800000", "REG:AVER:EN",
        // the vendor's start-up setup (cold start, 2026-11-30), sent the same at connect
        "REG:DET:MOD auto", "REG:DET:EN", "REG:BEAM:MOD DB", "REG:BEAM:EN", "REG:MPLIER:GAIN 30", "REG:MPLIER:EN",
        "REG:CBM:MOD fix", "REG:CBM:POS 100", "REG:CBM:EN", "REG:SAMP:POS front", "REG:SAMP:EN",
        "REG:RBATT:MOD fix", "REG:RBATT:POS 100", "REG:RBATT:EN", "REG:SBATT:MOD fix", "REG:SBATT:POS 100",
        "REG:SBATT:EN", "REG:PBS:MOD fix", "REG:PBS:GAIN 1", "REG:PBS:EN",
        // detector changeover table, as the vendor program sends it (2026-12-03)
        "REG:DET:DEP:NUM 2", "REG:DET:DEP:WAV[1]  3350.000000", "REG:DET:DEP:POS[1]  PBS",
        "REG:DET:DEP:WAV[2]  860.800000", "REG:DET:DEP:POS[2]  PMT",
        // lamp (source) and grating changeover tables, as the vendor program sends them at method load (2026-12-03);
        // they set where each lamp lights the sample, not whether a lamp is on (no UVLA/VISLA command is ever sent)
        "REG:LAMP:MOD auto", "REG:LAMP:DEP:NUM 3", "REG:LAMP:DEP:WAV[1]  3350.000000", "REG:LAMP:DEP:POS[1]  vis",
        "REG:LAMP:DEP:POS[2]  uv", "REG:LAMP:DEP:WAV[3]  150.000000", "REG:LAMP:DEP:POS[3]  vis", "REG:LAMP:EN",
        "REG:GRAT:MOD auto", "REG:GRAT:DEP:NUM 2", "REG:GRAT:DEP:WAV[1]  3350.000000", "REG:GRAT:DEP:POS[1]  NIR",
        "REG:GRAT:DEP:WAV[2]  860.800000", "REG:GRAT:DEP:POS[2]  UVVIS", "REG:GRAT:EN"};
    if (exact.contains(line)) return true;
    struct Form { QRegularExpression re; double lo, hi; const char* what; };
    static const Form forms[] = {
        {QRegularExpression(R"(^REG:SCAN:(?:STA|END) (\d+\.\d{6})$)"), kMinNm, kMaxNm, "wavelength 175 to 3300 nm"},
        {QRegularExpression(R"(^REG:MONO:POS (\d+\.\d{6})$)"), kMinNm, kMaxNm, "wavelength 175 to 3300 nm"},
        {QRegularExpression(R"(^REG:SCAN:INT (\d+\.\d{6})$)"), 0.01, 5, "data interval 0.01 to 5 nm"},
        // lamp change wavelength (vendor default 319.2; adjustable in the vendor program, range inferred)
        {QRegularExpression(R"(^REG:LAMP:DEP:WAV\[2\]  (\d+\.\d{6})$)"), 250, 400, "lamp change 250 to 400 nm"},
        {QRegularExpression(R"(^REG:SLIT:DEP:POS\[2\]  (\d+\.\d{6})$)"), 0.05, 5, "UV/Vis slit 0.05 to 5 nm"},
        {QRegularExpression(R"(^REG:AVER:DEP:TIME\[[12]\]  (\d+\.\d{6})$)"), 0.04, 5, "response time 0.04 to 5 s"},
    };
    const QString s = QString::fromLatin1(line);
    for (const Form& f : forms) {
        const auto m = f.re.match(s);
        if (!m.hasMatch()) continue;
        const double v = m.captured(1).toDouble();
        if (v >= f.lo - 1e-9 && v <= f.hi + 1e-9) return true;
        if (why) *why = QStringLiteral("value out of range (%1)").arg(f.what);
        return false;
    }
    if (why) *why = QStringLiteral("not on the list of allowed commands");
    return false;
}

}  // namespace lambda

using namespace lambda;

// ======================================================================= driver

SerialSettings LambdaDriver::serialSettings() const {
    SerialSettings s;
    s.baud = 9600;
    s.dataBits = 8;
    s.parity = 'N';
    s.stopBits = 1;
    s.rts = s.dtr = true;
    s.xonxoff = true;   // as the vendor program's SetCommState; never exercised (all ASCII)
    return s;
}

Capabilities LambdaDriver::capabilities() const {
    Capabilities c;
    c.minNm = kMinNm;
    c.maxNm = kMaxNm;
    c.step = true;
    c.slit = true;
    c.integration = true;
    c.autoZero = false;          // done automatically before every scan (no separate button)
    c.autoZeroKind = "dark";
    c.baseline = true;
    c.baselineKind = "pc";
    c.gotoWavelength = true;
    c.stopScan = true;
    c.scanOrdinate = kRaw;
    // as the vendor software sent them (protocol section 6); at connect the slit is read from the instrument
    c.defaultStep = 1.0;
    c.defaultSlit = 2.0;
    c.defaultIntegration = 0.2;
    c.settings = QJsonArray{
        QJsonObject{{"key", "lamp_change_nm"}, {"label", "Lamp change wavelength (nm)"}, {"type", "number"},
                    {"min", 250.0}, {"max", 400.0}, {"decimals", 1}, {"default", 319.2}, {"advanced", true},
                    {"note", "Below this wavelength the deuterium (UV) lamp lights the sample, above it the "
                             "tungsten (visible) lamp."}}};
    c.notes = {
        "A scan measures the instrument's energy signal; measure the blank first, then samples are shown as "
        "A = log10(E_blank/E_sample).",
        "Slit: the UV/Vis (PMT) slit below 860.8 nm; the NIR slit stays on servo control.",
        "Averaging time: the same value on both sides of 860.8 nm.",
        "Scan speed follows from the data interval and the averaging time.",
        "At connect the standard measuring setup is sent: double beam, detector and grating change at 860.8 nm, "
        "lamp change at the set wavelength (319.2 nm unless changed). Lamps are never switched on or off.",
        "The instrument does not report detector saturation: values fall to about 0 or below, and the result is "
        "flagged.",
    };
    return c;
}

QStringList LambdaDriver::connectPlan() const {
    return {"SYST:STAT? (status)", "SYST:ID?, SYST:VERS?, SERV:INST:SERN?, DIAG:ACC:NAM? (identity, read only)",
            "start-up setup: REG:DET/BEAM DB/MPLIER:GAIN 30/CBM 100/RBATT 100/SBATT 100/"
            "DET:DEP (PBS from 3350, PMT from 860.8)/PBS:GAIN 1/SAMP front, each with :EN",
            "changeover tables: LAMP:DEP (lamp change, default 319.2 nm; no lamp on/off), GRAT:DEP (860.8 nm)",
            "then idle polling: SYST:STAT?, DIAG:MONO:POS?, DIAG:SLIT:POS?, DIAG:IDLE:DATA?"};
}

QStringList LambdaDriver::slitLines(double slit) const {
    return {"REG:SLIT:MOD auto", "REG:SLIT:DEP:NUM 2", "REG:SLIT:DEP:WAV[1]  3350.000000",
            "REG:SLIT:DEP:POS[1]  servo", "REG:SLIT:DEP:WAV[2]  860.800000",
            "REG:SLIT:DEP:POS[2]  " + QString::fromLatin1(fmt6(slit)), "REG:SLIT:EN"};
}

QStringList LambdaDriver::changeoverLines() const {
    return {"REG:LAMP:MOD auto", "REG:LAMP:DEP:NUM 3", "REG:LAMP:DEP:WAV[1]  3350.000000", "REG:LAMP:DEP:POS[1]  vis",
            "REG:LAMP:DEP:WAV[2]  " + QString::fromLatin1(fmt6(m_lampChange)), "REG:LAMP:DEP:POS[2]  uv",
            "REG:LAMP:DEP:WAV[3]  150.000000", "REG:LAMP:DEP:POS[3]  vis", "REG:LAMP:EN",
            "REG:GRAT:MOD auto", "REG:GRAT:DEP:NUM 2", "REG:GRAT:DEP:WAV[1]  3350.000000", "REG:GRAT:DEP:POS[1]  NIR",
            "REG:GRAT:DEP:WAV[2]  860.800000", "REG:GRAT:DEP:POS[2]  UVVIS", "REG:GRAT:EN"};
}

bool LambdaDriver::applySettings(const QJsonObject& values, QJsonObject* now, QString* error) {
    const double old = m_lampChange;
    if (values.contains("lamp_change_nm")) m_lampChange = values["lamp_change_nm"].toDouble(m_lampChange);
    const QStringList lines = changeoverLines();
    for (const QString& l : lines) {   // checked first, so nothing is sent if the value is out of range
        QString why;
        if (!checkLine(l.toLatin1(), &why)) {
            m_lampChange = old;
            if (error) *error = QStringLiteral("instrument setting refused (%1): %2").arg(l, why);
            return false;
        }
    }
    for (const QString& l : lines)
        if (!set(l.toLatin1(), l.endsWith(":EN") ? 30000 : 5000, error)) return false;
    if (now) *now = QJsonObject{{"lamp_change_nm", m_lampChange}, {"sent", true}};
    return true;
}

QStringList LambdaDriver::averLines(double t) const {
    const QString v = QString::fromLatin1(fmt6(t));
    return {"REG:AVER:MOD auto", "REG:AVER:DEP:NUM 2", "REG:AVER:DEP:WAV[1]  3350.000000",
            "REG:AVER:DEP:TIME[1]  " + v, "REG:AVER:DEP:WAV[2]  860.800000", "REG:AVER:DEP:TIME[2]  " + v,
            "REG:AVER:EN"};
}

QStringList LambdaDriver::scanPlan(const ScanParams& p) const {
    QStringList l{"SYST:STAT? (must be Ready)"};
    if (std::isfinite(p.slitNm)) l += slitLines(p.slitNm);
    if (std::isfinite(p.integrationS)) l += averLines(p.integrationS);
    l += {"REG:SCAN:MODE MONO", "REG:SCAN:STA " + QString::fromLatin1(fmt6(p.startNm)),
          "REG:SCAN:INT " + QString::fromLatin1(fmt6(p.stepNm)), "REG:SCAN:END " + QString::fromLatin1(fmt6(p.endNm)),
          "REG:SCAN:EN (drives to the start)", "REG:SCAN:RUN",
          QStringLiteral("REG:SCAN:DATA? polled until %1 values").arg(pointCount(p.startNm, p.endNm, p.stepNm)),
          "REG:MONO:POS " + QString::fromLatin1(fmt6(p.startNm)) + ", REG:MONO:EN (park at the start)"};
    return l;
}

bool LambdaDriver::checkCommand(const QByteArray& c, QString* why) const { return checkLine(c, why); }

bool LambdaDriver::readLine(QByteArray* line, int timeoutMs) {
    QDeadlineTimer dl(timeoutMs);
    for (;;) {
        const int nl = m_rx.indexOf('\n');
        if (nl >= 0) {
            *line = m_rx.left(nl);
            m_rx.remove(0, nl + 1);
            if (line->endsWith('\r')) line->chop(1);
            return true;
        }
        if (dl.hasExpired() || stopWanted()) return false;
        m_rx += m_io->receive(std::max(1, int(std::min<qint64>(dl.remainingTime(), 200))));
    }
}

void LambdaDriver::pump() {
    if (!m_io) return;
    m_rx += m_io->receive(5);
    QByteArray l;
    while (readLine(&l, 0)) m_io->note("unasked line from the instrument: " + TrafficLog::render(l));
}

bool LambdaDriver::ask(const QByteArray& cmd, QByteArray* answer, int timeoutMs, QString* error) {
    auto fail = [&](const QString& m) {
        if (error) *error = m;
        if (m_io->log()) m_io->log()->error(m);
        return false;
    };
    QString why;
    if (!checkLine(cmd, &why)) return fail(QStringLiteral("refused to send %1: %2").arg(QString::fromLatin1(cmd), why));
    if (!m_io->send(cmd + '\n'))
        return fail("could not write to the port within 2 s (flow control holding it?): unplug the adapter, plug it "
                    "back in, and connect again");
    // A late reply to an earlier command (OK: SYST arrived seconds after a SYST:STOP on Banshee, 2026-12-02)
    // is not this command's answer: OK: for another subsystem, any OK: to a query, or a Manual stop outside a scan.
    const bool query = cmd.endsWith('?');
    const QByteArray subsystem = cmd.left(cmd.indexOf(':'));
    QDeadlineTimer dl(timeoutMs);
    for (;;) {
        if (!readLine(answer, int(std::max<qint64>(0, dl.remainingTime())))) {
            if (stopWanted()) return fail(QStringLiteral("stopped while waiting for the answer to %1").arg(QString::fromLatin1(cmd)));
            const QString m = QStringLiteral("no answer to %1 within %2 s").arg(QString::fromLatin1(cmd)).arg(timeoutMs / 1000.0);
            if (m_io->log()) m_io->log()->event({{"kind", "timeout"}, {"text", m}});
            return fail(m);
        }
        // ERROR 111 "Manual stop" is the real answer to a blocking :EN that a stop interrupted (seen: 0TCAL:EN)
        const bool blocking = cmd.endsWith(":EN");
        const bool stale = (answer->startsWith("OK: ") && (query || answer->mid(4).trimmed() != subsystem)) ||
                           (answer->startsWith("ERROR: 110") && cmd != "REG:SCAN:DATA?") ||
                           (answer->startsWith("ERROR: 111") && cmd != "REG:SCAN:DATA?" && !blocking);
        if (!stale) return true;
        m_io->note("stale line skipped (a late reply to an earlier command): " + TrafficLog::render(*answer));
    }
}

bool LambdaDriver::set(const QByteArray& cmd, int timeoutMs, QString* error) {
    QByteArray a;
    if (!ask(cmd, &a, timeoutMs, error)) return false;
    if (a.startsWith("OK:")) return true;
    ErrorLine el;
    if (parseError(a, &el) && el.code != 110 && el.code != 111 && el.code != 140 && el.code != -241) {
        if (m_io->log())
            m_io->log()->error(QStringLiteral("unexpected error %1, %2, to %3").arg(el.code).arg(el.text, QString::fromLatin1(cmd)));
        if (error)
            *error = QStringLiteral("the Lambda 750 reported an error. Switch the instrument off and on, then connect again.");
        return false;
    }
    if (error) *error = QStringLiteral("%1 answered %2").arg(QString::fromLatin1(cmd), QString::fromLatin1(a));
    if (m_io->log()) m_io->log()->error(*error);
    return false;
}

bool LambdaDriver::connectInstrument(QJsonObject* id, QString* error) {
    // whatever the instrument still had to say from before (an aborted job, a late OK) is not for us
    {
        QByteArray stale;
        QDeadlineTimer settle(300);
        while (!settle.hasExpired()) stale += m_io->receive(int(std::max<qint64>(1, settle.remainingTime())));
        stale = m_rx + stale;
        m_rx.clear();
        if (!stale.isEmpty())
            m_io->note(QStringLiteral("discarded %1 stale bytes: %2").arg(stale.size()).arg(TrafficLog::render(stale.left(200))));
    }
    QByteArray a;
    if (!ask("SYST:STAT?", &a, 3000, error)) return false;
    QString phase, activity;
    if (!parseStatus(a, &phase, &activity)) {
        m_io->note("unexpected status answer: " + TrafficLog::render(a));
        if (error) *error = "no valid answer from the instrument. Check the cable and the instrument chosen.";
        return false;
    }
    (*id)["phase"] = phase;
    if (!ask("SYST:ID?", &a, 3000, error)) return false;
    (*id)["id"] = QString::fromLatin1(a);
    if (!a.contains("Lambda")) {
        if (error) *error = "not a Lambda: SYST:ID? answered " + TrafficLog::render(a);
        return false;
    }
    if (!ask("SYST:VERS?", &a, 3000, error)) return false;
    (*id)["version"] = QString::fromLatin1(a);
    if (!ask("SERV:INST:SERN?", &a, 3000, error)) return false;
    (*id)["serial"] = QString::fromLatin1(a);
    (*id)["model"] = a.startsWith("750") ? "Lambda 750" : "Lambda (firmware: Lambda 900)";
    if (!ask("DIAG:ACC:NAM?", &a, 3000, error)) return false;
    (*id)["accessories"] = QString::fromLatin1(a);
    // The measuring setup the vendor program sends at start-up: double beam, PMT gain 30, beam mask and both
    // attenuators fixed at 100 %, front sample position, PbS gain 1. Without it the instrument keeps whatever it
    // had (after power-on, or UV WinLab's last settings); a gain range change mid-scan is the likely cause of a
    // 0.01 A step seen on Banshee, 2026-12-02 (untested). No lamp commands, no MONO:IN (meaning unknown).
    // Order as the vendor program sends it (2026-12-03): ... SBATT, detector changeover table, PbS, then sample position.
    static const QList<QByteArray> setup = {
        "REG:DET:MOD auto", "REG:DET:EN", "REG:BEAM:MOD DB", "REG:BEAM:EN", "REG:MPLIER:GAIN 30", "REG:MPLIER:EN",
        "REG:CBM:MOD fix", "REG:CBM:POS 100", "REG:CBM:EN",
        "REG:RBATT:MOD fix", "REG:RBATT:POS 100", "REG:RBATT:EN", "REG:SBATT:MOD fix", "REG:SBATT:POS 100",
        "REG:SBATT:EN",
        "REG:DET:MOD auto", "REG:DET:DEP:NUM 2", "REG:DET:DEP:WAV[1]  3350.000000", "REG:DET:DEP:POS[1]  PBS",
        "REG:DET:DEP:WAV[2]  860.800000", "REG:DET:DEP:POS[2]  PMT", "REG:DET:EN",
        "REG:PBS:MOD fix", "REG:PBS:GAIN 1", "REG:PBS:EN", "REG:SAMP:POS front", "REG:SAMP:EN"};
    for (const QByteArray& c : setup)
        if (!set(c, c.endsWith(":EN") ? 30000 : 5000, error)) return false;
    for (const QString& l : changeoverLines())
        if (!set(l.toLatin1(), l.endsWith(":EN") ? 30000 : 5000, error)) return false;
    (*id)["setup"] = "start-up: double beam, PMT gain 30, attenuators 100 %, beam mask 100 %, front";
    return true;
}

bool LambdaDriver::status(InstrumentStatus* st, QString* error) {
    pump();
    QByteArray a;
    if (!ask("SYST:STAT?", &a, 3000, error)) return false;
    if (!parseStatus(a, &st->phase, &st->activity)) {
        if (error) *error = "unexpected status answer: " + TrafficLog::render(a);
        return false;
    }
    st->ready = st->phase == "Ready";
    if (!ask("DIAG:MONO:POS?", &a, 3000, error)) return false;
    st->wavelengthNm = a.toDouble();
    if (!ask("DIAG:SLIT:POS?", &a, 3000, error)) return false;
    st->slitNm = a.toDouble();
    if (!ask("DIAG:IDLE:DATA?", &a, 3000, error)) return false;
    bool ok = false;
    const double v = a.toDouble(&ok);
    if (ok && std::abs(v) < 100000) {   // "100001.000000" seen on Banshee 2026-12-03: no reading (overload or not ready)
        st->reading = v;
        st->readingOrdinate = kRaw;
    }
    return true;
}

double LambdaDriver::estimateScanSeconds(const ScanParams& p) const {
    // Recorded (protocol section 6): about one point per 0.2-0.25 s at a response time of 0.2 s, so the averaging
    // time plus ~0.03 s per point, and a few seconds to start. Other averaging times: the same model, not yet seen.
    const double step = std::isfinite(p.stepNm) ? p.stepNm : 1.0;
    const double avg = std::isfinite(p.integrationS) ? p.integrationS : 0.2;
    if (step <= 0) return NAN;
    const double points = std::floor(std::abs(p.startNm - p.endNm) / step + 1e-9) + 1;
    return 3.0 + points * (avg + 0.03);
}

bool LambdaDriver::validate(const ScanParams& p, QString* error) const {
    auto fail = [error](const QString& m) { if (error) *error = m; return false; };
    if (!std::isfinite(p.startNm) || !std::isfinite(p.endNm)) return fail("start and end are needed");
    if (p.startNm > kMaxNm || p.endNm < kMinNm) return fail("the Lambda 750 range here is 175 to 3300 nm");
    if (p.startNm <= p.endNm) return fail("scans run downward: start must be above end");
    if (!std::isfinite(p.stepNm)) return fail("the data interval (step) is needed");
    if (p.stepNm < 0.01 || p.stepNm > 5) return fail("data interval 0.01 to 5 nm");
    if (pointCount(p.startNm, p.endNm, p.stepNm) < 0) return fail("(start − end) must be a whole number of steps");
    if (std::isfinite(p.slitNm) && (p.slitNm < 0.05 || p.slitNm > 5)) return fail("slit 0.05 to 5 nm");
    if (std::isfinite(p.integrationS) && (p.integrationS < 0.04 || p.integrationS > 5))
        return fail("response time 0.04 to 5 s");
    return true;
}

// As the vendor after every scan: REG:SCAN:DATA? until ERROR 110 "End of data". Without it the instrument keeps the
// scan as running and every later REG:SCAN:RUN answers ERROR 140 (Banshee, 2026-12-02). In that stuck state DATA?
// may not be answered at all, so silence ends the drain too.
bool LambdaDriver::drainScan() {
    StopPause pause(this);
    for (int i = 0; i < 40; ++i) {
        QString why;
        if (!checkLine("REG:SCAN:DATA?", &why) || !m_io->send("REG:SCAN:DATA?\n")) return false;
        QByteArray l;
        bool answered = false;
        while (readLine(&l, 10000)) {   // ERROR 110 came about 3 s after the last DATA? on Banshee
            answered = true;
            if (l.startsWith("ERROR: 110")) return true;
            if (l.startsWith("OK: ") || l.startsWith("ERROR: 111")) {   // late lines: keep reading
                m_io->note("while draining: " + TrafficLog::render(l));
                continue;
            }
            break;   // left-over data: ask again
        }
        if (!answered) {
            m_io->note("REG:SCAN:DATA? not answered while draining (the instrument may hold a stuck scan)");
            return false;
        }
    }
    m_io->note("no ERROR 110 after 40 REG:SCAN:DATA?");
    return false;
}

bool LambdaDriver::sendStop(QString* error) {
    // As the vendor's Stop button: SYST:STOP -> OK: SYST, ERROR: 111 "Manual stop" (unasked), SYST:STOP ->
    // OK: SYST, ERROR: 110 "End of data". Nothing else is sent until the sequence is through (Banshee, 14:23:
    // a second 111 arriving later was taken as the next command's answer).
    StopPause pause(this);   // a Stop pressed again must not cut this short
    if (!set("SYST:STOP", 12000, error)) return false;
    QByteArray l;
    QDeadlineTimer first(1500);
    while (readLine(&l, int(std::max<qint64>(1, first.remainingTime())))) {
        m_io->note("after stop: " + TrafficLog::render(l));
        if (l.startsWith("ERROR: 111")) break;
    }
    if (!set("SYST:STOP", 12000, error)) return false;
    bool ended = false;
    QDeadlineTimer dl(5000);
    while (!ended && readLine(&l, int(std::max<qint64>(1, dl.remainingTime())))) {
        m_io->note("after stop: " + TrafficLog::render(l));
        ended = l.startsWith("ERROR: 110");
    }
    if (!ended) ended = drainScan();   // no ERROR 110 by itself: ask for it, as after a scan
    while (readLine(&l, 1500)) m_io->note("after stop (late): " + TrafficLog::render(l));   // quiet before anything else
    if (!ended && error) *error = "the instrument did not confirm the stop";
    return ended;
}

bool LambdaDriver::scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
                        QString* error) {
    if (!validate(p, error)) return false;
    // From the first command on, a Stop ends waits; the instrument then gets the vendor's Stop (SYST:STOP ...)
    // if a scan was set up or a Stop was pressed (an :EN move stopped this way answers ERROR 111).
    struct Disarm {
        LambdaDriver* d;
        const std::atomic_bool* stop;
        bool armed = false;
        ~Disarm() {
            const bool stopped = stop && *stop;
            if (armed || stopped) {
                d->m_io->note(armed ? "scan abandoned after it was set up: stopped"
                                    : "stop requested");
                QString e;
                d->sendStop(&e);
            }
            d->m_stopFlag = nullptr;
        }
    } disarm{this, &stop};
    m_stopFlag = &stop;
    pump();
    QByteArray a;
    if (!ask("SYST:STAT?", &a, 3000, error)) return false;
    QString phase, activity;
    if (!parseStatus(a, &phase, &activity) || phase != "Ready") {
        if (error) *error = "the instrument is not ready: " + TrafficLog::render(a);
        return false;
    }
    constexpr int kEn = 90000;   // :EN blocks until the hardware has arrived (17 s seen for 1000 nm)
    // The vendor program runs the 0 %T calibration before every scan, blank and sample alike (2026-12-03); so does this.
    if (!set("REG:0TCAL:MOD MEASURE", 5000, error) || !set("REG:0TCAL:EN", kEn, error) ||
        !set("REG:0TCAL:SAVE", 30000, error))
        return false;
    if (std::isfinite(p.slitNm))
        for (const QString& l : slitLines(p.slitNm))
            if (!set(l.toLatin1(), l.endsWith(":EN") ? kEn : 5000, error)) return false;
    if (std::isfinite(p.integrationS))
        for (const QString& l : averLines(p.integrationS))
            if (!set(l.toLatin1(), l.endsWith(":EN") ? kEn : 5000, error)) return false;
    const int n = pointCount(p.startNm, p.endNm, p.stepNm);
    if (!set("REG:SCAN:MODE MONO", 5000, error) || !set("REG:SCAN:STA " + fmt6(p.startNm), 5000, error) ||
        !set("REG:SCAN:INT " + fmt6(p.stepNm), 5000, error) || !set("REG:SCAN:END " + fmt6(p.endNm), 5000, error) ||
        !set("REG:SCAN:EN", kEn, error))
        return false;
    // From here the instrument has a scan armed. Leaving without SYST:STOP makes the next RUN answer ERROR 140
    // "Scan already running" (Banshee, 2026-12-02), so every way out sends it, as the vendor's Stop button.
    disarm.armed = true;
    if (stop) {
        if (error) *error = "stopped before the scan started";
        return false;
    }
    if (!ask("REG:SCAN:RUN", &a, 10000, error)) return false;
    ErrorLine runErr;
    if (!a.startsWith("OK:") && parseError(a, &runErr) && runErr.code == 140) {
        // a scan left armed earlier: clear it once (SYST:STOP), set up again, and try once more
        m_io->note("a scan was still set up on the instrument: cleared and started again");
        disarm.armed = false;
        QString e2;
        drainScan();
        sendStop(&e2);
        disarm.armed = true;
        if (!set("REG:SCAN:EN", kEn, error)) return false;
        if (!ask("REG:SCAN:RUN", &a, 10000, error)) return false;
    }
    if (!a.startsWith("OK:")) {
        ErrorLine e;
        if (parseError(a, &e) && e.code == 140) {
            if (error)
                *error = QString(kScanArmed) + "the instrument still has a scan armed. Use Instrument → Reset; if that "
                         "does not help, switch the instrument off and on.";
        } else if (error) {
            *error = "REG:SCAN:RUN answered " + QString::fromLatin1(a);
        }
        if (m_io->log() && error) m_io->log()->error(*error);
        return false;
    }

    Spectrum s;
    s.instrument = kind();
    s.ordinate = kRaw;
    s.time = QDateTime::currentDateTime();
    QVector<double> vals;
    QDeadlineTimer quiet(60000);
    bool stopped = false;
    while (vals.size() < n) {
        if (stop) {
            m_io->note("stop requested");
            QString e2;
            disarm.armed = false;
            disarm.stop = nullptr;   // the stop is sent here; the guard must not send it again
            sendStop(&e2);
            stopped = true;
            break;
        }
        if (!ask("REG:SCAN:DATA?", &a, 10000, error)) return false;
        bool end = false;
        const int before = vals.size();
        if (!parseData(a, &vals, &end)) {
            ErrorLine e;
            if (parseError(a, &e) && e.code == 111) {   // stopped on the instrument: nothing armed
                disarm.armed = false;
                disarm.stop = nullptr;
                stopped = true;
                break;
            }
            if (error) *error = "unexpected scan data: " + TrafficLog::render(a);
            return false;
        }
        if (vals.size() > before) {
            quiet.setRemainingTime(60000);
            if (progress) {
                Spectrum part = s;
                for (int i = 0; i < vals.size() && i < n; ++i) part.x.append(p.startNm - i * p.stepNm);
                part.y = vals.mid(0, part.x.size());
                progress(vals.size(), n, part);
            }
        } else {
            if (quiet.hasExpired()) {
                if (error) *error = QStringLiteral("no scan data for 60 s (%1 of %2 points)").arg(vals.size()).arg(n);
                return false;
            }
            QThread::msleep(60);
        }
    }
    if (!stopped) {   // all points arrived: read on to ERROR 110, as the vendor does, before anything else
        if (!drainScan()) m_io->note("the scan did not end cleanly; if the next scan reports busy, use Instrument → Reset");
        disarm.armed = false;
    }
    if (vals.size() > n) {
        m_io->note(QStringLiteral("%1 values for %2 points; extra ignored").arg(vals.size()).arg(n));
        vals.resize(n);
    }
    for (int i = 0; i < vals.size(); ++i) s.x.append(p.startNm - i * p.stepNm);
    s.y = vals;
    int low = 0;
    for (double v : vals) low += v <= 0;
    s.meta["start_nm"] = p.startNm;
    s.meta["end_nm"] = p.endNm;
    s.meta["step_nm"] = p.stepNm;
    if (std::isfinite(p.slitNm)) s.meta["slit_nm"] = p.slitNm;
    s.meta["zeroed"] = true;   // 0 %T calibration at the start of the scan
    if (std::isfinite(p.integrationS)) s.meta["response_s"] = p.integrationS;
    if (low) s.meta["warning"] = QStringLiteral("%1 points at or below zero: no light or a saturated detector").arg(low);
    if (stopped) s.meta["stopped"] = true;
    *out = s;
    QString e2;   // park at the start, as the vendor software did after every finished scan (not after a Stop:
                  // there a second ERROR 111 could arrive and be taken as MONO:EN's answer; Banshee 14:23)
    if (!stopped && (!set("REG:MONO:POS " + fmt6(p.startNm), 5000, &e2) || !set("REG:MONO:EN", kEn, &e2)))
        m_io->note("parking at the start wavelength failed: " + e2);
    if (stopped) {
        if (error) *error = QStringLiteral("stopped after %1 of %2 points").arg(vals.size()).arg(n);
        return false;
    }
    return true;
}

bool LambdaDriver::autoZero(QString* error) {
    pump();
    return set("REG:0TCAL:MOD MEASURE", 5000, error) && set("REG:0TCAL:EN", 90000, error) &&
           set("REG:0TCAL:SAVE", 30000, error);
}

bool LambdaDriver::gotoWavelength(double nm, QString* error) {
    if (nm < kMinNm || nm > kMaxNm) {
        if (error) *error = "the Lambda 750 range here is 175 to 3300 nm";
        return false;
    }
    pump();
    return set("REG:MONO:POS " + fmt6(nm), 5000, error) && set("REG:MONO:EN", 90000, error);
}

// ======================================================================= simulator

double LambdaSimulator::energyAt(double nm, bool withSample) const {
    // lamp and detector response: a broad hump, dying below about 260 nm (synthetic)
    double e = 0.22 * std::exp(-std::pow((nm - 700) / 500, 2)) * (1 - std::exp(-(nm - 240) / 25));
    if (nm < 240) e = 0;
    if (withSample)
        e *= std::pow(10.0, -(sampleAmount() * 0.6 * std::exp(-0.5 * std::pow((nm - 520) / 30, 2)) +
                              0.25 * std::exp(-0.5 * std::pow((nm - 970) / 35, 2)) + 0.02));
    return e;
}

void LambdaSimulator::answer(const QByteArray& line, double delay) { send(line + '\n', delay); }

void LambdaSimulator::onBytes(const QByteArray& bytes) {
    m_buf += bytes;
    int nl;
    while ((nl = m_buf.indexOf('\n')) >= 0) {
        const QByteArray l = m_buf.left(nl);
        m_buf.remove(0, nl + 1);
        handle(l);
    }
}

bool LambdaSimulator::setOption(const QString& key, const QJsonValue& value, QString* error) {
    if (key == "armed") {
        m_armed = m_stale = value.toBool();
        return true;
    }
    if (key == "say") {   // a line now, unasked (a late reply to an earlier command)
        answer(value.toString().toLatin1(), 0.01);
        return true;
    }
    if (key == "stuck") {   // nothing clears it, and DATA? is not answered (as Banshee at 13:05)
        m_armed = m_stale = m_stuck = m_silent = value.toBool();
        return true;
    }
    return Simulator::setOption(key, value, error);
}

void LambdaSimulator::handle(const QByteArray& l) {
    std::normal_distribution<double> noise(0, 0.00015);
    auto num2 = [](double v) { return QByteArray::number(v, 'f', 2); };
    auto valueAfter = [](const QByteArray& line) { return line.mid(line.lastIndexOf(' ') + 1).toDouble(); };
    if (l == "SYST:STAT?") return answer("Ready,Ready", 0.12);
    if (l == "SYST:ID?") return answer("Lambda 900 UV/VIS/NIR", 0.12);
    if (l == "SYST:VERS?") return answer("1.61.00 Lambda 900", 0.12);
    if (l == "SERV:INST:SERN?") return answer("750L0000000", 0.1);   // synthetic
    if (l == "DIAG:ACC:NAM?") return answer("RBeamAtt,SBeamAtt,60mm sphere", 0.12);
    if (l == "DIAG:MONO:POS?") return answer(num2(m_mono), 0.15);
    if (l == "DIAG:SLIT:POS?") return answer(m_mono > 860.8 ? QByteArray("20.00") : num2(m_slit + 0.01 * (m_slit >= 2)), 0.15);
    if (l == "DIAG:CBM:POS?") return answer("100", 0.1);
    if (l == "DIAG:SAMP:POS?") return answer("FRONT", 0.1);
    if (l == "DIAG:IDLE:DATA?") return answer(fmt6(energyAt(m_mono, m_sample) + noise(m_rng)), 0.13);
    if (l.startsWith("DIAG:") && l.endsWith("CAL?")) return answer("Date: 2026/01/01 00:00:00;Calibration: pass", 0.25);
    // start-up queries of the vendor software, answered as Banshee did on 2026-11-30 (seen); lamp hours synthetic
    if (l == "SERV:UVLA:LIFET?") return answer("2704.1", 1.8);
    if (l == "SERV:VISLA:LIFET?") return answer("4111.1", 1.2);
    if (l == "SERV:IICB:BASEADDR?") return answer("3", 0.1);
    if (l.startsWith("SERV:IICB:DATA")) return answer("ERROR: -241, \"Hardware missing\"", 0.1);   // the accessory probe
    if (l == "REG:UVLA:STAT? STA" || l == "REG:VISLA:STAT? STA") return answer("on", 0.1);
    if (l == "REG:FILT:MOD? STA") return answer("auto", 0.1);
    if (l == "REG:FILT:POS? STA") return answer("2", 0.1);
    if (l == "REG:FILT:DEP:NUM? STA") return answer("10", 0.1);
    if (l == "REG:FILT:DEP:WAV? STA")
        return answer("3350.00,2680.80,1670.40,1190.40,810.40,690.40,562.40,379.20,319.20,150.00", 0.1);
    if (l == "REG:FILT:DEP:POS? STA") return answer("10,9,8,7,6,5,4,3,2,1", 0.1);
    // EMULATION ONLY (inferred): accessory name queries (cell changer, sipper, Peltier, detector modules) answer
    // as the IICB probe did for an empty address: nothing fitted besides what DIAG:ACC:NAM? lists.
    if (l.startsWith("REG:") && (l.endsWith(":NAM?") || l.endsWith(":NAM? STA")) && !l.startsWith("REG:DET:"))
        return answer("ERROR: -241, \"Hardware missing\"", 0.1);
    // EMULATION ONLY (inferred): the detector-module name. UV WinLab 6.0.4 asks it twice at connect (seen in
    // emulation); Banshee's DIAG:ACC:NAM? lists "60mm sphere", so the module is assumed to answer that.
    if (l == "REG:DET:NAM? STA") return answer("60mm sphere", 0.1);
    // EMULATION ONLY (inferred, never seen on an instrument): any other "REG:X:Y? STA" read-back answers the value
    // last staged with "REG:X:Y <value>", so the vendor program can be driven through its menus. Unknown -> -113.
    if (l.startsWith("REG:") && l.endsWith("? STA")) {
        const QByteArray key = l.left(l.size() - 5);
        if (m_staged.contains(key)) return answer(m_staged.value(key), 0.1);
        return answer("ERROR: -113, \"Undefined header\"", 0.1);   // simulator only
    }
    if (l == "SYST:STOP") {
        // the vendor's Stop: OK: SYST, ERROR 111 (unasked); again: OK: SYST, ERROR 110 (seen)
        answer("OK: SYST", 0.12);
        // idle (nothing running, armed or undrained): only OK: SYST (seen: the vendor's two STOPs at start-up)
        if (m_stops == 0 && !m_running && !m_armed && !m_undrained && !m_stuck) return;
        if (!m_stuck) m_armed = m_stale = false;
        if (m_stops == 0) {
            m_running = false;
            answer("ERROR: 111, \"Manual stop\"", 0.1);
            m_stops = 1;
        } else {
            if (!m_silent) {
                answer("ERROR: 110, \"End of data\"", 0.1);
                m_undrained = false;
            }
            m_stops = 0;
        }
        return;
    }
    if (l != "SYST:STOP") m_stops = 0;
    if (l == "REG:SCAN:DATA?") {
        if (m_running) {
            const int avail = std::min(m_n, int(std::floor((now() - m_runT0) / m_dt)) + (now() >= m_runT0 ? 1 : 0));
            if (avail > m_delivered) {
                QByteArray out;
                const int upto = std::min(avail, m_delivered + 18);
                for (int i = m_delivered; i < upto; ++i) {
                    if (!out.isEmpty()) out += ',';
                    out += fmt6(energyAt(m_sta - i * m_int, m_sample) + noise(m_rng));
                }
                m_delivered = upto;
                m_mono = m_sta - (upto - 1) * m_int;
                if (m_delivered >= m_n) {
                    m_running = false;
                    m_undrained = true;   // until a DATA? gets ERROR 110 (Banshee: else RUN -> ERROR 140)
                }
                return answer(out, 0.12);
            }
        }
        if (m_silent) return;   // the stuck state seen on Banshee: DATA? not answered at all
        m_undrained = false;
        return answer("ERROR: 110, \"End of data\"", 0.12);
    }
    if (l == "REG:SCAN:RUN") {
        m_n = lambda::pointCount(m_sta, m_end, m_int);
        if (m_n < 1) return answer("ERROR: -222, \"Data out of range\"", 0.1);   // simulator only
        if (m_stale || m_undrained) return answer("ERROR: 140, \"Scan already running\"", 0.1);
        m_armed = false;
        m_running = true;
        m_delivered = 0;
        m_dt = 0.01 + m_aver;
        m_runT0 = now() + 0.32 + 4.7;
        return answer("OK: REG", 0.32);
    }
    // :EN commands block until the hardware is there
    if (l == "REG:SCAN:EN") {
        if (m_armed) m_stale = true;   // seen on Banshee: an earlier EN never run nor stopped
        m_armed = true;
        const double t = 1.0 + std::abs(m_mono - m_sta) * 0.03;
        m_mono = m_sta;
        return answer("OK: REG", t);
    }
    if (l == "REG:MONO:EN") {
        const double t = 0.5 + std::abs(m_mono - m_stagedMono) * 0.03;
        m_mono = m_stagedMono;
        return answer("OK: REG", t);
    }
    if (l == "REG:SLIT:EN") { m_slit = m_stagedSlit; return answer("OK: REG", 3.4); }
    if (l == "REG:AVER:EN") { m_aver = m_stagedAver; return answer("OK: REG", 2.9); }
    if (l == "REG:0TCAL:EN") return answer("OK: REG", 4.9);
    if (l == "REG:0TCAL:SAVE") return answer("OK: REG", 2.3);
    if (l.endsWith(":EN")) return answer("OK: REG", 3.0);
    if (l.startsWith("REG:") && l.contains(' ') && !l.contains('?')) {   // remembered for the read-back above
        const int sp = int(l.indexOf(' '));
        m_staged.insert(l.left(sp), l.mid(sp).trimmed());
    }
    if (l.startsWith("REG:SCAN:STA ")) m_sta = valueAfter(l);
    else if (l.startsWith("REG:SCAN:END ")) m_end = valueAfter(l);
    else if (l.startsWith("REG:SCAN:INT ")) m_int = valueAfter(l);
    else if (l.startsWith("REG:MONO:POS ")) m_stagedMono = valueAfter(l);
    else if (l.startsWith("REG:SLIT:DEP:POS[2] ")) m_stagedSlit = valueAfter(l);
    else if (l.startsWith("REG:AVER:DEP:TIME[2] ")) m_stagedAver = valueAfter(l);
    if (l.startsWith("REG:") && l.contains(' ')) return answer("OK: REG", 0.15);
    if (l.startsWith("REG:") && l.endsWith(":EN")) return answer("OK: REG", 0.3);
    if (l.startsWith("SYST:") && l.contains(' ')) return answer("OK: SYST", 0.12);
    if (l.startsWith("SERV:") && l.contains(' ')) return answer("OK: SERV", 0.1);   // seen for SERV:IICB:TERM/BASEADDR/SUBADDR
    answer("ERROR: -113, \"Undefined header\"", 0.1);   // simulator only; the real answer is not known
}

}  // namespace uvvis
