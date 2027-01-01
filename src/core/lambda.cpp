#include "core/lambda.h"

#include "core/trafficlog.h"

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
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
    // Sent by the vendor software exactly like this (recordings of 2026-11-29/30). The UV (deuterium) lamp on/off only
    // as recorded (REG:UVLA, approved by the user 2026-12-04; only on the operator's command), never the tungsten lamp
    // (REG:VISLA, not recorded); nothing from SERV:IICB (raw I2C) and no clock setting.
    static const QSet<QByteArray> exact = {
        "SYST:STOP", "SYST:STAT?", "SYST:ID?", "SYST:VERS?", "SERV:INST:SERN?", "DIAG:ACC:NAM?",
        "DIAG:MONO:POS?", "DIAG:SLIT:POS?", "DIAG:CBM:POS?", "DIAG:SAMP:POS?", "DIAG:IDLE:DATA?",
        "REG:UVLA:STAT? STA", "REG:VISLA:STAT? STA",   // lamp state, read only (the vendor program at connect)
        // read only, seen from the vendor program (2026-12-07); allowed by the user 2026-12-07: lamp hours, filter state
        "SERV:UVLA:LIFET?", "SERV:VISLA:LIFET?", "REG:FILT:MOD? STA", "REG:FILT:POS? STA", "REG:FILT:DEP:NUM? STA",
        "REG:FILT:DEP:WAV? STA", "REG:FILT:DEP:POS? STA",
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
        // they set where each lamp lights the sample. With the UV lamp off, the change point is 150 (WAV[2] below)
        "REG:LAMP:MOD auto", "REG:LAMP:DEP:NUM 3", "REG:LAMP:DEP:WAV[1]  3350.000000", "REG:LAMP:DEP:POS[1]  vis",
        "REG:LAMP:DEP:POS[2]  uv", "REG:LAMP:DEP:WAV[3]  150.000000", "REG:LAMP:DEP:POS[3]  vis", "REG:LAMP:EN",
        "REG:LAMP:DEP:WAV[2]  150.000000",
        // the wavelength check only: the same table with the change at 700 nm, so the deuterium lamp
        // lights the sample at its lines 486 and 656 nm; put back right after (lineScan). Value not seen from the vendor.
        "REG:LAMP:DEP:WAV[2]  700.000000",
        // the UV (deuterium) lamp off and on, as the vendor program sends them (2026-12-04)
        "REG:UVLA:STAT off", "REG:UVLA:STAT on", "REG:UVLA:EN",
        "REG:GRAT:MOD auto", "REG:GRAT:DEP:NUM 2", "REG:GRAT:DEP:WAV[1]  3350.000000", "REG:GRAT:DEP:POS[1]  NIR",
        "REG:GRAT:DEP:WAV[2]  860.800000", "REG:GRAT:DEP:POS[2]  UVVIS", "REG:GRAT:EN",
        // the vendor program's settings, one at a time against the emulator (2026-12-04): ordinate E1/E2 (single
        // beam), rear sample beam, and the filters (default, or the table; the first copy of the table has 2620.8)
        "REG:BEAM:MOD SBS", "REG:BEAM:MOD SBR", "REG:SAMP:POS rear",
        "REG:FILT:MOD DEF", "REG:FILT:DEP:NUM DEF", "REG:FILT:DEP:WAV DEF", "REG:FILT:DEP:POS DEF", "REG:FILT:EN",
        "REG:FILT:MOD auto", "REG:FILT:DEP:NUM 10", "REG:FILT:DEP:WAV[1]  3350.000000",
        "REG:FILT:DEP:WAV[2]  2620.800000", "REG:FILT:DEP:WAV[2]  2680.800000", "REG:FILT:DEP:WAV[3]  1670.400000",
        "REG:FILT:DEP:WAV[4]  1190.400000", "REG:FILT:DEP:WAV[5]  810.400000", "REG:FILT:DEP:WAV[6]  690.400000",
        "REG:FILT:DEP:WAV[7]  562.400000", "REG:FILT:DEP:WAV[8]  379.200000", "REG:FILT:DEP:WAV[9]  319.200000",
        "REG:FILT:DEP:WAV[10]  150.000000", "REG:FILT:DEP:POS[1]  10", "REG:FILT:DEP:POS[2]  9",
        "REG:FILT:DEP:POS[3]  8", "REG:FILT:DEP:POS[4]  7", "REG:FILT:DEP:POS[5]  6", "REG:FILT:DEP:POS[6]  5",
        "REG:FILT:DEP:POS[7]  4", "REG:FILT:DEP:POS[8]  3", "REG:FILT:DEP:POS[9]  2", "REG:FILT:DEP:POS[10]  1",
        // attenuators: the vendor program's choices 0, 1, 10, 100 %
        "REG:SBATT:POS 0", "REG:SBATT:POS 1", "REG:SBATT:POS 10", "REG:RBATT:POS 0", "REG:RBATT:POS 1",
        "REG:RBATT:POS 10"};
    if (exact.contains(line)) return true;
    struct Form { QRegularExpression re; double lo, hi; const char* what; };
    static const Form forms[] = {
        {QRegularExpression(R"(^REG:SCAN:(?:STA|END) (\d+\.\d{6})$)"), kMinNm, kMaxNm, "wavelength 175 to 3300 nm"},
        {QRegularExpression(R"(^REG:MONO:POS (\d+\.\d{6})$)"), kMinNm, kMaxNm, "wavelength 175 to 3300 nm"},
        {QRegularExpression(R"(^REG:SCAN:INT (\d+\.\d{6})$)"), 0.01, 5, "data interval 0.01 to 5 nm"},
        // lamp change (default 319.2; the vendor's documentation advises 300 to 350 nm)
        {QRegularExpression(R"(^REG:LAMP:DEP:WAV\[2\]  (\d+\.\d{6})$)"), 300, 350, "lamp change 300 to 350 nm"},
        {QRegularExpression(R"(^REG:SLIT:DEP:POS\[2\]  (\d+\.\d{6})$)"), 0.05, 5, "UV/Vis slit 0.05 to 5 nm"},
        {QRegularExpression(R"(^REG:SLIT:DEP:POS\[1\]  (\d+\.\d{6})$)"), 0.2, 20, "NIR slit 0.2 to 20 nm"},
        {QRegularExpression(R"(^REG:AVER:DEP:TIME\[[12]\]  (\d+\.\d{6})$)"), 0.04, 10, "response time 0.04 to 10 s"},
        // grating (SLIT, GRAT) and detector (AVER, DET) change points (default 860.8; documented range 700 to 900 nm)
        {QRegularExpression(R"(^REG:(?:SLIT|GRAT|AVER|DET):DEP:WAV\[2\]  (\d+\.\d{6})$)"), 700, 900,
         "change point 700 to 900 nm"},
        {QRegularExpression(R"(^REG:MPLIER:GAIN (\d{1,2})$)"), 1, 99, "PMT gain 1 to 99"},
        {QRegularExpression(R"(^REG:PBS:GAIN (\d{1,2})$)"), 0, 10, "PbS gain 0 to 10"},
        {QRegularExpression(R"(^REG:CBM:POS (\d{1,3})$)"), 0, 100, "beam mask 0 to 100 %"},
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

QJsonArray settingsSchema() {
    auto num = [](const char* key, const char* label, double lo, double hi, int dec, double def, const char* note) {
        return QJsonObject{{"key", key}, {"label", label}, {"type", "number"}, {"min", lo}, {"max", hi},
                           {"decimals", dec}, {"default", def}, {"advanced", true}, {"note", note}};
    };
    auto choice = [](const char* key, const char* label, const QStringList& ch, const QStringList& labels,
                     const char* def, const char* note) {
        return QJsonObject{{"key", key}, {"label", label}, {"type", "choice"},
                           {"choices", QJsonArray::fromStringList(ch)}, {"choice_labels", QJsonArray::fromStringList(labels)},
                           {"default", def}, {"advanced", true}, {"note", note}};
    };
    const QStringList pct{"100", "10", "1", "0"}, pctLabels{"100 %", "10 %", "1 %", "0 % (closed)"};
    return {
        choice("sample_beam", "Sample beam", {"front", "rear"}, {"Front holder (A)", "Rear holder (B)"}, "front",
               "The holder whose beam is measured as the sample; the other holder is the reference."),
        choice("sample_attenuator", "Sample beam attenuator", pct, pctLabels, "100",
               "Light let through in the sample beam."),
        choice("reference_attenuator", "Reference beam attenuator", pct, pctLabels, "100",
               "Light let through in the reference beam. Less light here reduces noise for strongly absorbing samples."),
        num("beam_mask_pct", "Beam mask (%)", 0, 100, 0, 100, "Height of both beams: 100 % fully open."),
        choice("nir_slit", "NIR slit", {"servo", "fixed"}, {"Servo", "Fixed"}, "servo",
               "Servo opens and closes the NIR slit to keep the energy constant."),
        num("nir_slit_nm", "NIR slit width, fixed (nm)", 0.2, 20, 2, 2.0, "Used when the NIR slit is Fixed."),
        num("nir_response_s", "NIR response (s)", 0.04, 10, 2, 0.2,
            "Averaging time per data point above the detector change. Below it, the response set for the scan."),
        num("pmt_gain", "UV/Vis detector gain (E1, E2)", 1, 99, 0, 30,
            "Photomultiplier gain for E1 and E2 scans. Other ordinates use the standard gain."),
        num("nir_gain", "NIR detector gain", 0, 10, 0, 1, "Gain of the NIR (PbS) detector."),
        num("grating_change_nm", "Grating change (nm)", 700, 900, 1, 860.8,
            "Where the NIR grating and the NIR slit take over."),
        num("detector_change_nm", "Detector change (nm)", 700, 900, 1, 860.8,
            "Where the NIR detector and the NIR response take over."),
        num("lamp_change_nm", "Lamp change (nm)", 300, 350, 1, 319.2,
            "Below this wavelength the deuterium (UV) lamp lights the sample, above it the tungsten (visible) lamp."),
        choice("filters", "Order-sorting filters", {"default", "table"}, {"Instrument default", "Filter table"},
               "default", "Filter table: the filters change at fixed wavelengths from 3350 down to 150 nm."),
    };
}

const QStringList& subsystems() {
    static const QStringList s{"SLIT", "GRAT", "AVER", "DET", "LAMP", "BEAM", "MPLIER", "PBS",
                               "CBM",  "SBATT", "RBATT", "SAMP", "FILT"};
    return s;
}

QStringList subsystemLines(const QString& sub, const ScanParams& p, const QJsonObject& c0) {
    QJsonObject c;
    for (const QJsonValue& v : settingsSchema()) c[v.toObject()["key"].toString()] = v.toObject()["default"];
    for (auto it = c0.begin(); it != c0.end(); ++it) c[it.key()] = it.value();
    auto f6 = [](double v) { return QString::fromLatin1(fmt6(v)); };
    auto n = [&c](const char* k) { return c[k].isString() ? c[k].toString().toDouble() : c[k].toDouble(); };
    auto i = [&n](const char* k) { return QString::number(int(std::lround(n(k)))); };
    const bool single = p.ordinate == "E1" || p.ordinate == "E2";
    if (sub == "SLIT")
        return {"REG:SLIT:MOD auto", "REG:SLIT:DEP:NUM 2", "REG:SLIT:DEP:WAV[1]  3350.000000",
                "REG:SLIT:DEP:POS[1]  " + (c["nir_slit"].toString() == "fixed" ? f6(n("nir_slit_nm")) : QStringLiteral("servo")),
                "REG:SLIT:DEP:WAV[2]  " + f6(n("grating_change_nm")),
                "REG:SLIT:DEP:POS[2]  " + f6(std::isfinite(p.slitNm) ? p.slitNm : 2.0), "REG:SLIT:EN"};
    if (sub == "GRAT")
        return {"REG:GRAT:MOD auto", "REG:GRAT:DEP:NUM 2", "REG:GRAT:DEP:WAV[1]  3350.000000", "REG:GRAT:DEP:POS[1]  NIR",
                "REG:GRAT:DEP:WAV[2]  " + f6(n("grating_change_nm")), "REG:GRAT:DEP:POS[2]  UVVIS", "REG:GRAT:EN"};
    if (sub == "AVER")
        return {"REG:AVER:MOD auto", "REG:AVER:DEP:NUM 2", "REG:AVER:DEP:WAV[1]  3350.000000",
                "REG:AVER:DEP:TIME[1]  " + f6(n("nir_response_s")), "REG:AVER:DEP:WAV[2]  " + f6(n("detector_change_nm")),
                "REG:AVER:DEP:TIME[2]  " + f6(std::isfinite(p.integrationS) ? p.integrationS : 0.2), "REG:AVER:EN"};
    if (sub == "DET")
        return {"REG:DET:MOD auto", "REG:DET:DEP:NUM 2", "REG:DET:DEP:WAV[1]  3350.000000", "REG:DET:DEP:POS[1]  PBS",
                "REG:DET:DEP:WAV[2]  " + f6(n("detector_change_nm")), "REG:DET:DEP:POS[2]  PMT", "REG:DET:EN"};
    if (sub == "LAMP")   // where each lamp lights the sample; with the UV lamp off (uv_lamp "off"), the change is at 150
        return {"REG:LAMP:MOD auto", "REG:LAMP:DEP:NUM 3", "REG:LAMP:DEP:WAV[1]  3350.000000", "REG:LAMP:DEP:POS[1]  vis",
                "REG:LAMP:DEP:WAV[2]  " + f6(c["uv_lamp"].toString() == "off" ? 150.0
                                             : c["lines_lamp"].toBool() ? kLinesLampChangeNm : n("lamp_change_nm")),
                "REG:LAMP:DEP:POS[2]  uv",
                "REG:LAMP:DEP:WAV[3]  150.000000", "REG:LAMP:DEP:POS[3]  vis", "REG:LAMP:EN"};
    if (sub == "BEAM")
        return {QStringLiteral("REG:BEAM:MOD ") + (p.ordinate == "E1" ? "SBS" : p.ordinate == "E2" ? "SBR" : "DB"),
                "REG:BEAM:EN"};
    if (sub == "MPLIER") return {"REG:MPLIER:GAIN " + (single ? i("pmt_gain") : QStringLiteral("30")), "REG:MPLIER:EN"};
    if (sub == "PBS") return {"REG:PBS:MOD fix", "REG:PBS:GAIN " + i("nir_gain"), "REG:PBS:EN"};
    if (sub == "CBM") return {"REG:CBM:MOD fix", "REG:CBM:POS " + i("beam_mask_pct"), "REG:CBM:EN"};
    if (sub == "SBATT") return {"REG:SBATT:MOD fix", "REG:SBATT:POS " + i("sample_attenuator"), "REG:SBATT:EN"};
    if (sub == "RBATT") return {"REG:RBATT:MOD fix", "REG:RBATT:POS " + i("reference_attenuator"), "REG:RBATT:EN"};
    if (sub == "SAMP") return {"REG:SAMP:POS " + (c["sample_beam"].toString() == "rear" ? QStringLiteral("rear") : QStringLiteral("front")),
                               "REG:SAMP:EN"};
    if (sub == "FILT") {
        if (c["filters"].toString() != "table")
            return {"REG:FILT:MOD DEF", "REG:FILT:DEP:NUM DEF", "REG:FILT:DEP:WAV DEF", "REG:FILT:DEP:POS DEF", "REG:FILT:EN"};
        // the table goes out twice; the first copy has 2620.8 nm for the second filter (as the vendor program sent it)
        static const double wav[] = {3350, 2680.8, 1670.4, 1190.4, 810.4, 690.4, 562.4, 379.2, 319.2, 150};
        QStringList l;
        for (int copy = 0; copy < 2; ++copy) {
            l << "REG:FILT:MOD auto" << "REG:FILT:DEP:NUM 10";
            for (int k = 0; k < 10; ++k) {
                const double w = (copy == 0 && k == 1) ? 2620.8 : wav[k];
                l << QStringLiteral("REG:FILT:DEP:WAV[%1]  %2").arg(k + 1).arg(f6(w))
                  << QStringLiteral("REG:FILT:DEP:POS[%1]  %2").arg(k + 1).arg(10 - k);
            }
            l << "REG:FILT:EN";
        }
        return l;
    }
    return {};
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
    c.ordinates = {"A", "%T", "%R", "E1", "E2"};
    c.settings = settingsSchema();
    c.lamps = QJsonArray{QJsonObject{{"key", "d2_lamp"}, {"label", "UV lamp (deuterium)"}}};   // the tungsten lamp: never
    c.lines = !d2Off();   // the wavelength check: the lamp change moved to 700 nm meanwhile
    c.notes = {
        "A scan measures the instrument's energy signal; measure the blank first, then samples are shown as "
        "A = log10(E_blank/E_sample) (or %T, %R = 100·E_sample/E_blank).",
        "E1 and E2 measure the sample beam or the reference beam alone (single beam): the energy itself, no blank.",
        "Slit and response on the scan settings are the UV/Vis ones; the NIR slit, NIR response, gains, change "
        "points, attenuators, beam mask and sample beam are under Advanced settings.",
        "Settings go to the instrument when a measurement starts; only those that changed are sent.",
        "The UV (deuterium) lamp is switched on or off only on the operator's command; the visible (tungsten) lamp "
        "never.",
        "The instrument does not report detector saturation: values fall to about 0 or below, and the result is "
        "flagged.",
    };
    return c;
}

QStringList LambdaDriver::connectPlan() const {
    return {"SYST:STAT? (status)", "SYST:ID?, SYST:VERS?, SERV:INST:SERN?, DIAG:ACC:NAM? (identity, read only)",
            "start-up setup: REG:DET/BEAM DB/MPLIER:GAIN 30/CBM 100/RBATT 100/SBATT 100/"
            "DET:DEP (PBS from 3350, PMT from 860.8)/PBS:GAIN 1/SAMP front, each with :EN",
            "changeover tables: LAMP:DEP (lamp change, default 319.2 nm), GRAT:DEP (860.8 nm)",
            "then idle polling: SYST:STAT?, DIAG:MONO:POS?, DIAG:SLIT:POS?, DIAG:IDLE:DATA?"};
}

bool LambdaDriver::applySettings(const QJsonObject& values, QJsonObject* now, QString* error) {
    QJsonObject c = m_cfg;
    for (auto it = values.begin(); it != values.end(); ++it) c[it.key()] = it.value();
    // the lamp change stays where the vendor's documentation advises; 700 nm only during the wavelength check
    const QJsonValue lcv = c.value("lamp_change_nm");
    const double lc = lcv.isString() ? lcv.toString().toDouble() : lcv.toDouble(319.2);
    if (values.contains("lines_lamp") || values.contains("uv_lamp") || !(lc >= 300 - 1e-9 && lc <= 350 + 1e-9)) {
        if (error) *error = QStringLiteral("instrument setting refused: lamp change 300 to 350 nm");
        return false;
    }
    for (const QString& sub : subsystems()) {   // checked here, so a value out of range is refused at once
        for (const ScanParams& p : {ScanParams{}, [] { ScanParams q; q.ordinate = "E1"; return q; }()})
            for (const QString& l : subsystemLines(sub, p, c)) {
                QString why;
                if (!checkLine(l.toLatin1(), &why)) {
                    if (error) *error = QStringLiteral("instrument setting refused (%1): %2").arg(l, why);
                    return false;
                }
            }
    }
    m_cfg = c;
    if (now) {   // stored; they go to the instrument when the next measurement starts
        *now = {};
        for (const QJsonValue& v : settingsSchema()) {
            const QString k = v.toObject()["key"].toString();
            (*now)[k] = m_cfg.contains(k) ? m_cfg[k] : v.toObject()["default"];
        }
    }
    return true;
}

QJsonObject LambdaDriver::cfgNow() const {
    QJsonObject c = m_cfg;
    if (m_linesLamp) c["lines_lamp"] = true;
    return c;
}

bool LambdaDriver::sendChanged(const ScanParams& p, int enTimeoutMs, QString* error) {
    const QJsonObject cfg = cfgNow();
    for (const QString& sub : subsystems()) {
        const QStringList lines = subsystemLines(sub, p, cfg);
        if (m_sent.value(sub) == lines) continue;
        m_sent.remove(sub);   // half sent: sent again next time
        for (const QString& l : lines)
            if (!set(l.toLatin1(), l.endsWith(":EN") ? enTimeoutMs : 5000, error)) return false;
        m_sent[sub] = lines;
    }
    return true;
}

QStringList LambdaDriver::scanPlan(const ScanParams& p) const {
    QStringList l{"SYST:STAT? (must be Ready)", "REG:0TCAL:MOD MEASURE, REG:0TCAL:EN, REG:0TCAL:SAVE (0 %T)",
                  "REG:SCAN:MODE MONO", "REG:SCAN:STA " + QString::fromLatin1(fmt6(p.startNm)),
                  "REG:SCAN:INT " + QString::fromLatin1(fmt6(p.stepNm)), "REG:SCAN:END " + QString::fromLatin1(fmt6(p.endNm)),
                  "REG:SCAN:EN (drives to the start)"};
    const QJsonObject cfg = cfgNow();
    for (const QString& sub : subsystems()) {
        const QStringList lines = subsystemLines(sub, p, cfg);
        if (m_sent.value(sub) != lines) l += lines;
    }
    l += {"REG:SCAN:RUN", QStringLiteral("REG:SCAN:DATA? polled until %1 values").arg(pointCount(p.startNm, p.endNm, p.stepNm)),
          "REG:MONO:POS " + QString::fromLatin1(fmt6(p.startNm)) + ", REG:MONO:EN (park at the start)"};
    return l;
}

bool LambdaDriver::checkCommand(const QByteArray& c, QString* why) const { return checkLine(c, why); }

bool LambdaDriver::setLamp(const QString& key, bool on, QJsonObject* state, QString* error) {
    // As the vendor program (2026-12-04): REG:UVLA:STAT off|on, REG:UVLA:EN, then the lamp table: with the UV lamp
    // off its change point is 150 nm (the tungsten lamp everywhere), on again the set lamp change. No read-back is
    // sent (REG:UVLA:STAT? is not on the list), so the state shown is the one last set here.
    if (key != "d2_lamp") {
        if (error) *error = "unknown lamp " + key;
        return false;
    }
    pump();
    m_sent.remove("LAMP");
    if (!set(on ? "REG:UVLA:STAT on" : "REG:UVLA:STAT off", 5000, error) || !set("REG:UVLA:EN", 60000, error))
        return false;
    m_cfg["uv_lamp"] = on ? "on" : "off";
    const QStringList lines = subsystemLines("LAMP", {}, m_cfg);
    // a lamp table a wavelength check could not put back: from now on the one for this lamp state is the one owed
    if (m_restore.contains("LAMP")) m_restore["LAMP"] = lines;
    for (const QString& l : lines)
        if (!set(l.toLatin1(), l.endsWith(":EN") ? 60000 : 5000, error)) return false;
    m_sent["LAMP"] = lines;
    m_restore.remove("LAMP");   // applied: nothing left to put back for the lamp table (other subsystems stay owed)
    (*state)["d2_lamp"] = on ? "on" : "off";
    return true;
}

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

int LambdaDriver::pollStatus(int timeoutMs, QString* phase, QString* activity, QString* error) {
    QString why;
    if (!checkLine("SYST:STAT?", &why)) {
        if (error) *error = "refused to send SYST:STAT?: " + why;
        return -1;
    }
    if (!m_io->send("SYST:STAT?\n")) {
        if (error)
            *error = "could not write to the port within 2 s (flow control holding it?): unplug the adapter, plug it "
                     "back in, and connect again";
        return -1;
    }
    QDeadlineTimer dl(timeoutMs);
    QByteArray l;
    while (readLine(&l, int(std::max<qint64>(0, dl.remainingTime())))) {
        if (parseStatus(l, phase, activity)) return 1;
        m_io->note("not a status, skipped: " + TrafficLog::render(l));   // a late reply, or noise at power-on
    }
    if (!m_io->fault().isEmpty()) {
        if (error) *error = m_io->fault();
        return -1;
    }
    return 0;
}

bool LambdaDriver::connectInstrument(QJsonObject* id, QString* error) {
    m_cfg.remove("uv_lamp");   // not known after a new connection: the normal lamp table goes out
    m_restore.clear();         // (that also puts back a lamp change a wavelength check left at 700 nm)
    m_linesLamp = false;
    m_d2AtConnect.clear();
    m_lineNote.clear();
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
    // An instrument that was just switched on is silent at first, then initialises (Poweron, Slit calibration,
    // 0T calibration: about a minute) before Ready. Wait for it, saying what it is doing, instead of failing.
    QElapsedTimer waited;
    waited.start();
    auto secs = [&] { return int(waited.elapsed() / 1000); };
    constexpr int kAnswerS = 120, kReadyS = 360, kStillS = 120;
    QString phase, activity;
    connectStep(QStringLiteral("Waiting for the instrument to answer"));
    for (;;) {
        const int r = pollStatus(3000, &phase, &activity, error);
        if (r < 0) return false;
        if (r > 0) break;
        if (cancelled()) {
            if (error) *error = QStringLiteral("stopped while waiting for the instrument");
            return false;
        }
        if (secs() >= kAnswerS) {
            if (error)
                *error = QStringLiteral("no answer from the instrument within %1 min. Check that it is switched on, the "
                                        "cable, and the port chosen.").arg(kAnswerS / 60);
            return false;
        }
        connectStep(QStringLiteral("Waiting for the instrument to answer · %1 s (is it switched on?)").arg(secs()));
    }
    m_io->note(QStringLiteral("the instrument answered (%1 s): %2, %3").arg(secs()).arg(phase, activity));
    if (phase != "Ready") {
        // As the vendor program: SYST:STAT? until Ready. A phase and activity that stay the same for 2 min are taken
        // as the instrument's state and the connection goes on (as before 0.6.33).
        QString last = phase + ", " + activity;
        QElapsedTimer still;
        still.start();
        // The start-up window: a phase is ticked off when the instrument reports a later one.
        static const struct { const char* phase; const char* text; } kPhases[] = {
            {"Poweron", "Power-on"}, {"Slit calibration", "Slit calibration"}, {"0T calibration", "0 %T calibration"}};
        int at = -1;
        const auto showPhase = [&] {
            int now = -1;
            for (int i = 0; i < 3; ++i)
                if (phase == kPhases[i].phase) now = i;
            if (phase == "Ready" && at >= 0) now = 3;
            if (now <= at) return;
            const QString ended = at >= 0 ? QString::fromLatin1(kPhases[at].text) : QString();
            at = now;
            if (m_initProgress) m_initProgress(at, 3, ended);
        };
        showPhase();
        while (phase != "Ready") {
            if (cancelled()) {
                if (error) *error = QStringLiteral("stopped while the instrument was starting up (%1)").arg(last);
                return false;
            }
            if (secs() >= kReadyS) {
                if (error)
                    *error = QStringLiteral("the instrument was not ready after %1 min (%2). Switch it off and on, "
                                            "then connect again.").arg(kReadyS / 60).arg(last);
                return false;
            }
            if (still.elapsed() / 1000 >= kStillS) {
                m_io->note(QStringLiteral("no change for %1 s (%2): connecting anyway").arg(kStillS).arg(last));
                break;
            }
            connectStep(QStringLiteral("The instrument is starting up: %1 · %2 s").arg(last).arg(secs()));
            QThread::msleep(500);
            const int r = pollStatus(3000, &phase, &activity, error);
            if (r < 0) return false;
            if (r == 0) continue;   // a busy instrument may skip an answer
            showPhase();
            const QString now = phase + ", " + activity;
            if (now != last) {
                m_io->note(QStringLiteral("starting up: %1").arg(now));
                last = now;
                still.restart();
            }
        }
        m_io->note(QStringLiteral("the instrument is ready (%1 s)").arg(secs()));
    }
    QByteArray a;
    connectStep(QStringLiteral("Reading the instrument's identity"));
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
    // the detector module, the third item: "60mm sphere" or "uv/vis/nir detector" (the standard 2D module)
    (*id)["module"] = a.contains("sphere") ? "sphere" : a.contains("detector") ? "2d" : "";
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
    QList<QByteArray> lines = setup;
    for (const QString& sub : {QStringLiteral("LAMP"), QStringLiteral("GRAT")})   // the changeover tables
        for (const QString& l : subsystemLines(sub, {}, m_cfg)) lines << l.toLatin1();
    m_io->note(QStringLiteral("sending the start-up settings (%1 commands)").arg(lines.size()));
    for (int i = 0; i < lines.size(); ++i) {
        connectStep(QStringLiteral("Sending the start-up settings · %1 of %2").arg(i + 1).arg(lines.size()));
        if (!set(lines[i], lines[i].endsWith(":EN") ? 30000 : 5000, error)) return false;
    }
    connectStep(QStringLiteral("Reading the lamps"));
    // what the instrument now has; the first measurement sends whatever differs (the slit, response and filters too)
    m_sent.clear();
    for (const QString& sub : {"DET", "BEAM", "MPLIER", "CBM", "RBATT", "SBATT", "PBS", "SAMP"})
        m_sent[sub] = subsystemLines(sub, {}, {});
    for (const QString& sub : {QStringLiteral("LAMP"), QStringLiteral("GRAT")}) m_sent[sub] = subsystemLines(sub, {}, m_cfg);
    (*id)["setup"] = "start-up: double beam, PMT gain 30, attenuators 100 %, beam mask 100 %, front";
    // the lamps' state, read as the vendor program does at connect (answers "on"/"off"; anything else: unknown)
    for (const auto& [q, key] : {std::pair<const char*, const char*>{"REG:UVLA:STAT? STA", "d2_lamp"},
                                 std::pair<const char*, const char*>{"REG:VISLA:STAT? STA", "wi_lamp"}}) {
        QByteArray a;
        QString e;
        if (ask(q, &a, 3000, &e)) {
            const QByteArray v = a.trimmed().toLower();
            if (v == "on" || v == "off") {
                (*id)[key] = QString::fromLatin1(v);
                if (QByteArray(key) == "d2_lamp") m_d2AtConnect = QString::fromLatin1(v);   // the wavelength check reads it
            }
        }
    }
    // the lamps' hours (read only; a missing answer leaves them out)
    for (const auto& [q, key] : {std::pair<const char*, const char*>{"SERV:UVLA:LIFET?", "d2_hours"},
                                 std::pair<const char*, const char*>{"SERV:VISLA:LIFET?", "wi_hours"}}) {
        QByteArray a;
        QString e;
        bool ok = false;
        if (ask(q, &a, 3000, &e)) {
            const double h = a.trimmed().toDouble(&ok);
            if (ok && h >= 0) (*id)[key] = h;
        }
    }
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

bool LambdaDriver::readValue(InstrumentStatus* st, QString* error) {   // the last query of the idle polling
    pump();
    QByteArray a;
    if (!ask("DIAG:IDLE:DATA?", &a, 3000, error)) return false;
    bool ok = false;
    const double v = a.toDouble(&ok);
    st->reading = NAN;
    if (ok && std::abs(v) < 100000) {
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
    if (std::isfinite(p.integrationS) && (p.integrationS < 0.04 || p.integrationS > 10))
        return fail("response time 0.04 to 10 s");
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
    connectStep("0 %T calibration");
    if (!set("REG:0TCAL:MOD MEASURE", 5000, error) || !set("REG:0TCAL:EN", kEn, error) ||
        !set("REG:0TCAL:SAVE", 30000, error))
        return false;
    const int n = pointCount(p.startNm, p.endNm, p.stepNm);
    connectStep(QStringLiteral("moving to %1 nm").arg(p.startNm, 0, 'g', 6));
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
    // then the settings that changed since they were last sent, as the vendor program at Start (2026-12-04)
    connectStep("sending the settings");
    if (!sendChanged(p, kEn, error)) return false;
    if (!m_linesLamp) m_restore.clear();   // everything is as the measurement wants it: nothing left to put back
    if (!ask("REG:SCAN:RUN", &a, 10000, error)) return false;
    connectStep("scanning");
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
        if (!ask("REG:SCAN:DATA?", &a, 10000, error)) {
            if (stop) continue;   // Stop while waiting for data: stop at the top, keep the points so far
            return false;
        }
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
    if (!p.ordinate.isEmpty()) s.meta["ordinate_mode"] = p.ordinate;
    for (auto it = m_cfg.begin(); it != m_cfg.end(); ++it) s.meta[it.key()] = it.value();   // instrument settings
    if (low) s.meta["warning"] = QStringLiteral("%1 points at or below zero: no light or a saturated detector").arg(low);
    if (stopped) s.meta["stopped"] = true;
    *out = s;
    QString e2;   // park at the start, as the vendor software did after every finished scan (not after a Stop:
                  // there a second ERROR 111 could arrive and be taken as MONO:EN's answer; Banshee 14:23)
    if (!stopped) connectStep(QStringLiteral("returning to %1 nm").arg(p.startNm, 0, 'g', 6));
    if (!stopped && (!set("REG:MONO:POS " + fmt6(p.startNm), 5000, &e2) || !set("REG:MONO:EN", kEn, &e2)))
        m_io->note("parking at the start wavelength failed: " + e2);
    if (stopped) {
        if (error) *error = QStringLiteral("stopped after %1 of %2 points").arg(vals.size()).arg(n);
        return false;
    }
    return true;
}

bool LambdaDriver::autoZero(QString* error) {
    if (!restorePending(error)) return false;
    pump();
    return set("REG:0TCAL:MOD MEASURE", 5000, error) && set("REG:0TCAL:EN", 90000, error) &&
           set("REG:0TCAL:SAVE", 30000, error);
}

bool LambdaDriver::gotoWavelength(double nm, QString* error) {
    if (nm < kMinNm || nm > kMaxNm) {
        if (error) *error = "the Lambda 750 range here is 175 to 3300 nm";
        return false;
    }
    if (!restorePending(error)) return false;
    pump();
    return set("REG:MONO:POS " + fmt6(nm), 5000, error) && set("REG:MONO:EN", 90000, error);
}

bool LambdaDriver::prepareReading(const ScanParams&, QString* error) { return restorePending(error); }

bool LambdaDriver::d2Off() const {
    if (m_cfg.contains("uv_lamp")) return m_cfg["uv_lamp"].toString() == "off";
    return m_d2AtConnect == "off";
}

// ======================================================================= the wavelength check

// A subsystem in words, for the operator
static QString subsystemName(const QString& sub) {
    static const QHash<QString, QString> n{
        {"SLIT", "slit"}, {"GRAT", "grating change"}, {"AVER", "response"}, {"DET", "detector change"},
        {"LAMP", "lamp change"}, {"BEAM", "beam setting"}, {"MPLIER", "PMT gain"}, {"PBS", "PbS gain"},
        {"CBM", "beam mask"}, {"SBATT", "sample beam attenuator"}, {"RBATT", "reference beam attenuator"},
        {"SAMP", "sample position"}, {"FILT", "filter setting"}};
    return n.value(sub, sub.toLower() + " setting");
}

static QString lampChangeOf(const QStringList& lampLines) {
    for (const QString& l : lampLines)
        if (l.startsWith("REG:LAMP:DEP:WAV[2]")) return QString::number(l.mid(l.lastIndexOf(' ') + 1).toDouble(), 'f', 1);
    return {};
}

bool LambdaDriver::lineScan(double fromNm, double toNm, double stepNm, Spectrum* out, const ProgressFn& progress,
                            const std::atomic_bool& stop, QString* error) {
    m_lineNote.clear();
    if (d2Off()) {
        if (error) *error = QStringLiteral("The UV lamp (deuterium) is off: switch it on, let it warm up for 30 min, and repeat.");
        return false;
    }
    if (!(fromNm > toNm) || toNm < 400 || fromNm >= kLinesLampChangeNm) {
        if (error) *error = QStringLiteral("line scan: from > to, between 400 and %1 nm").arg(kLinesLampChangeNm);
        return false;
    }
    QString why, failed;
    if (!m_restore.isEmpty() && !restoreAfterLines(&why, &failed)) {   // an earlier check's settings first
        m_lineNote = notBackText(failed, why) + QStringLiteral(" Connect again.");
        if (error) *error = m_lineNote;
        return false;
    }
    // What the instrument has now (the lines last sent and acknowledged; the lamp table can't be read back: no query
    // for it is known). A subsystem not known is sent afresh by the next measurement.
    for (const QString& sub : subsystems()) m_restore[sub] = m_sent.value(sub);
    if (m_restore.value("LAMP").isEmpty()) m_restore["LAMP"] = subsystemLines("LAMP", {}, m_cfg);
    const QString before = lampChangeOf(m_restore.value("LAMP"));
    m_io->note(QStringLiteral("wavelength check: lamp change %1 nm -> %2 nm for the line scan").arg(before).arg(kLinesLampChangeNm));
    ScanParams p;
    p.startNm = fromNm;
    p.endNm = toNm;
    p.stepNm = stepNm;
    p.slitNm = 0.5;          // the lines are about 0.3 nm wide; 0.5 nm still lets enough light through (untested)
    p.integrationS = 0.2;
    p.ordinate = "E1";       // the sample beam alone (single beam), both beams empty
    Spectrum s;
    m_linesLamp = true;
    bool ok = scan(p, &s, progress, stop, error);
    m_linesLamp = false;
    const bool touched = m_sent.value("LAMP") != m_restore.value("LAMP");
    // Afterwards, also after Stop and failures: every setting the scan changed goes back, the lamp table first.
    // A Stop no longer cuts waits short here (scan() has let go of the stop flag).
    const bool back = restoreAfterLines(&why, &failed);
    if (why.isEmpty()) why = QStringLiteral("no answer");
    if (back) {
        if (touched)
            m_lineNote = QStringLiteral("The deuterium lamp lit the sample up to %1 nm for the check; the lamp change is "
                                        "back at %2 nm.").arg(kLinesLampChangeNm).arg(before);
        m_io->note("wavelength check: settings put back, lamp change " + before + " nm");
    } else if (m_restore.contains("LAMP")) {
        m_lineNote = QStringLiteral("The lamp change was set to %1 nm for the check and could not be put back to %2 nm "
                                    "(%3). It goes back with the next measurement, or when you connect again.")
                         .arg(kLinesLampChangeNm).arg(before, why);
    } else {   // the lamp table is back; a later subsystem is not
        m_lineNote = QStringLiteral("The lamp change is back at %1 nm, but the %2 the check changed could not be put back "
                                    "(%3). It goes back with the next measurement, or when you connect again.")
                         .arg(before, subsystemName(failed), why);
    }
    if (!back) {
        m_io->note("wavelength check: " + m_lineNote);
        if (m_io->log()) m_io->log()->error(m_lineNote);
        if (ok && error) *error = m_lineNote;
        ok = false;
    }
    if (!ok) return false;
    s.meta["source"] = "deuterium";
    s.meta["lamp_change_during_nm"] = kLinesLampChangeNm;
    s.meta["lamp_change_after_nm"] = before.toDouble();
    s.meta.remove("lines_lamp");
    *out = s;
    return true;
}

// The subsystems a line scan changed, back to the lines the instrument had before it (m_restore), the lamp table
// first. Stops at the first failure; what is left stays in m_restore (and out of m_sent, so a measurement resends it).
bool LambdaDriver::restoreAfterLines(QString* why, QString* failed) {
    QStringList order = subsystems();
    order.removeAll("LAMP");
    order.prepend("LAMP");
    for (const QString& sub : order) {
        if (!m_restore.contains(sub)) continue;
        const QStringList want = m_restore.value(sub);
        if (want.isEmpty()) {   // not known before: the next measurement sends its own
            m_sent.remove(sub);
            m_restore.remove(sub);
            continue;
        }
        if (m_sent.value(sub) != want) {
            m_sent.remove(sub);
            for (const QString& l : want)
                if (!set(l.toLatin1(), l.endsWith(":EN") ? 60000 : 5000, why)) {
                    if (failed) *failed = sub;
                    return false;
                }
            m_sent[sub] = want;
        }
        m_restore.remove(sub);
    }
    return true;
}

QString LambdaDriver::notBackText(const QString& failed, const QString& why) const {
    const QString w = why.isEmpty() ? QStringLiteral("no answer") : why;
    if (m_restore.contains("LAMP"))
        return QStringLiteral("The lamp change of the wavelength check is not put back yet (%1).").arg(w);
    return QStringLiteral("The lamp change is back, but the %1 the wavelength check changed is not put back yet (%2).")
        .arg(subsystemName(failed), w);
}

bool LambdaDriver::restorePending(QString* error) {
    if (m_restore.isEmpty()) return true;
    QString why, failed;
    if (restoreAfterLines(&why, &failed)) {
        m_io->note("the settings of the wavelength check put back before the measurement");
        return true;
    }
    if (error) *error = notBackText(failed, why) + QStringLiteral(" Nothing is measured until it is; connect again.");
    return false;
}

// Also on quit: a lamp change a wavelength check could not put back is tried once more before the port closes.
void LambdaDriver::disconnect() {
    if (m_restore.isEmpty() || !m_io || !m_io->isOpen()) return;
    m_stopFlag = nullptr;
    QString why;
    if (restoreAfterLines(&why)) m_io->note("before disconnecting: the lamp change of the wavelength check put back");
    else m_io->note("before disconnecting: the lamp change of the wavelength check not put back (" + why + ")");
}

// ======================================================================= simulator

double LambdaSimulator::energyAt(double nm, bool withSample) const {
    // lamp and detector response: a broad hump, dying below about 230 nm (synthetic)
    double e = 0.22 * std::exp(-std::pow((nm - 700) / 500, 2)) * (1 - std::exp(-(nm - 200) / 20));
    if (nm < 200) e = 0;
    if (m_staged.value("REG:UVLA:STAT") == "off" && nm < 330) e *= 0.03;   // the tungsten lamp alone (synthetic)
    // the lamp change moved into the visible (the wavelength check): the deuterium lamp lights the sample there, a weak
    // continuum with its Balmer lines (synthetic, slightly off their true 486.00 and 656.10 nm; width from the slit)
    if (m_lampChange > 400 && nm < m_lampChange && m_staged.value("REG:UVLA:STAT") != "off") {
        const double w = std::max(0.15, m_slit / 2.355);
        e = 0.004 * std::exp(-(nm - 250) / 200) + 0.06 * std::exp(-0.5 * std::pow((nm - 486.08) / w, 2)) +
            0.15 * std::exp(-0.5 * std::pow((nm - 656.22) / w, 2));
    }
    e *= std::pow(10.0, -drift());
    if (withSample && dichromate())
        e *= std::pow(10.0, -dichromateA(nm));
    else if (withSample)
        e *= std::pow(10.0, -(sampleAmount() * 0.6 * std::exp(-0.5 * std::pow((nm - 520) / 30, 2)) +
                              reactantAmount() * 0.5 * std::exp(-0.5 * std::pow((nm - 420) / 35, 2)) +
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
    if (key == "cold") {
        m_onAt = value.toBool() ? now() : -1;
        return true;
    }
    if (key == "module") {
        const QString m = value.toString().toLower();
        if (m != "2d" && m != "sphere") {
            if (error) *error = "module=2d|sphere";
            return false;
        }
        m_module = m;
        return true;
    }
    if (key == "error_on") {   // {"line": "REG:SCAN:RUN", "nth": 1}: that line answers an error once
        const QJsonObject o = value.toObject();
        m_errorOn = (value.isString() ? value.toString() : o["line"].toString()).toLatin1();
        m_errorNth = value.isString() ? 1 : o["nth"].toInt(1);
        return true;
    }
    if (key == "lamp_change") {   // the change point in force, as the instrument was left
        m_lampChange = value.toDouble();
        return true;
    }
    if (key == "d2_lamp") {   // the UV lamp's state ("on"|"off")
        const QString v = value.toString();
        if (v != "on" && v != "off") {
            if (error) *error = "d2_lamp=on|off";
            return false;
        }
        m_staged["REG:UVLA:STAT"] = v.toLatin1();
        return true;
    }
    if (key == "gone_on") {   // the connection drops when this line arrives (nothing answers it)
        m_goneOn = value.toString().toLatin1();
        return true;
    }
    if (key == "overload_after") {   // after N idle readings every one answers "100001" (no reading); -1: never
        m_overloadAfter = value.toInt(-1);
        return true;
    }
    if (key == "stuck") {   // nothing clears it, and DATA? is not answered (as Banshee at 13:05)
        m_armed = m_stale = m_stuck = m_silent = value.toBool();
        return true;
    }
    return Simulator::setOption(key, value, error);
}

QJsonValue LambdaSimulator::option(const QString& key) const {
    if (key == "module") return m_module;
    if (key == "overload_after") return m_overloadAfter;
    if (key == "lamp_change") return m_lampChange;
    if (key == "beam") return QString::fromLatin1(m_staged.value("REG:BEAM:MOD", "DB"));
    return Simulator::option(key);
}

void LambdaSimulator::handle(const QByteArray& l) {
    if (m_gone) return;
    if (!m_goneOn.isEmpty() && l == m_goneOn) {
        m_gone = true;
        return;
    }
    if (!m_errorOn.isEmpty() && l == m_errorOn && --m_errorNth <= 0) {
        m_errorOn.clear();
        return answer("ERROR: -222, \"Data out of range\"", 0.1);   // simulator only (a test control)
    }
    std::normal_distribution<double> noise(0, 0.00015);
    auto num2 = [](double v) { return QByteArray::number(v, 'f', 2); };
    auto valueAfter = [](const QByteArray& line) { return line.mid(line.lastIndexOf(' ') + 1).toDouble(); };
    if (l == "SYST:STAT?") {
        const double t = m_onAt < 0 ? 1e9 : now() - m_onAt;
        if (t < 6) return;   // still booting: no answer
        static const struct { double until; const char* s; } kBoot[] = {
            {8, "Poweron,Setup parameters"}, {10, "Poweron,Change grating"}, {12, "Poweron,Change lamp"},
            {14, "Poweron,Goto (650.00)"}, {30, "Slit calibration,Search for slit maximum"},
            {46, "Slit calibration,Run slit calibration"}, {52, "0T calibration,0%T Calibration"}};
        for (const auto& b : kBoot)
            if (t < b.until) return answer(b.s, 0.12);
        return answer("Ready,Ready", 0.12);
    }
    if (l == "SYST:ID?") return answer("Lambda 900 UV/VIS/NIR", 0.12);
    if (l == "SYST:VERS?") return answer("1.61.00 Lambda 900", 0.12);
    if (l == "SERV:INST:SERN?") return answer("750L0000000", 0.1);   // synthetic
    if (l == "DIAG:ACC:NAM?")   // both answers seen on Banshee (sphere until 2026-12-03, 2D module 2026-12-07)
        return answer(m_module == "sphere" ? "RBeamAtt,SBeamAtt,60mm sphere" : "RBeamAtt,SBeamAtt,uv/vis/nir detector", 0.12);
    if (l == "DIAG:MONO:POS?") return answer(num2(m_mono), 0.15);
    if (l == "DIAG:SLIT:POS?") return answer(m_mono > 860.8 ? QByteArray("20.00") : num2(m_slit + 0.01 * (m_slit >= 2)), 0.15);
    if (l == "DIAG:CBM:POS?") return answer("100", 0.1);
    if (l == "DIAG:SAMP:POS?") return answer("FRONT", 0.1);
    if (l == "DIAG:IDLE:DATA?") {
        if (m_overloadAfter == 0) return answer("100001.000000", 0.13);
        if (m_overloadAfter > 0) --m_overloadAfter;
        return answer(fmt6(energyAt(m_mono, m_sample) + noise(m_rng)), 0.13);
    }
    if (l.startsWith("DIAG:") && l.endsWith("CAL?")) return answer("Date: 2026/01/01 00:00:00;Calibration: pass", 0.25);
    // start-up queries of the vendor software, answered as Banshee did on 2026-11-30 (seen); lamp hours synthetic
    if (l == "SERV:UVLA:LIFET?") return answer("2704.1", 1.8);
    if (l == "SERV:VISLA:LIFET?") return answer("4111.1", 1.2);
    if (l == "SERV:IICB:BASEADDR?") return answer("3", 0.1);
    if (l.startsWith("SERV:IICB:DATA")) return answer("ERROR: -241, \"Hardware missing\"", 0.1);   // the accessory probe
    if (l == "REG:UVLA:STAT? STA") return answer(m_staged.value("REG:UVLA:STAT", "on"), 0.1);
    if (l == "REG:VISLA:STAT? STA") return answer("on", 0.1);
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
    // emulation); the module is assumed to answer the name DIAG:ACC:NAM? lists.
    if (l == "REG:DET:NAM? STA") return answer(m_module == "sphere" ? "60mm sphere" : "uv/vis/nir detector", 0.1);
    // EMULATION ONLY (inferred, never seen on an instrument): any other "REG:X:Y? STA" read-back answers the value
    // last staged with "REG:X:Y <value>", so the vendor program can be driven through its menus. Unknown -> -113.
    if (l.startsWith("REG:") && l.endsWith("? STA")) {
        const QByteArray key = l.left(l.size() - 5);
        if (m_staged.contains(key)) return answer(m_staged.value(key), 0.1);
        if (key == "REG:UVLA:STAT" || key == "REG:VISLA:STAT") return answer("on", 0.1);   // both lamps on (seen)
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
        if (m_running && m_holdFirst) {
            // Banshee holds the first DATA? after RUN until the first point exists (~4.8 s, 30 Nov, 4 scans)
            m_holdFirst = false;
            const double wait = std::max(0.0, m_runT0 - now()) + 0.05;
            m_delivered = 1;
            m_mono = m_sta;
            if (m_delivered >= m_n) {
                m_running = false;
                m_undrained = true;
            }
            return answer(fmt6(energyAt(m_sta, m_sample) + noise(m_rng)), wait);
        }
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
        m_holdFirst = true;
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
    if (l == "REG:LAMP:EN") {   // the change point staged in the table takes effect (a mirror moves: 3 s, synthetic)
        if (m_staged.contains("REG:LAMP:DEP:WAV[2]")) m_lampChange = m_staged.value("REG:LAMP:DEP:WAV[2]").toDouble();
        return answer("OK: REG", 3.0);
    }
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
