#include "core/instrumentcheck.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QStringList>
#include <algorithm>

namespace uvvis::check {

QString verdictName(Verdict v) {
    switch (v) {
    case Verdict::Pass: return QStringLiteral("pass");
    case Verdict::Borderline: return QStringLiteral("borderline");
    case Verdict::Fail: return QStringLiteral("fail");
    default: return {};
    }
}

Verdict worst(Verdict a, Verdict b) {
    if (a == Verdict::None) return b;
    if (b == Verdict::None) return a;
    return int(a) > int(b) ? a : b;
}

Verdict grade(double value, double pass, double fail) {
    if (!std::isfinite(value)) return Verdict::None;
    // inclusive limits, with room for rounding (47.0 from 0.2820 / 0.006 is 46.99999999999999)
    const auto within = [value](double limit) { return value <= limit + 1e-9 * std::max(1.0, std::abs(limit)); };
    return within(pass) ? Verdict::Pass : within(fail) ? Verdict::Borderline : Verdict::Fail;
}

static QJsonValue num(double v, int decimals) {
    if (!std::isfinite(v)) return QJsonValue();
    const double f = std::pow(10.0, decimals);
    return std::round(v * f) / f;
}

// ---------------------------------------------------------------- noise and drift

NoiseLimits noiseLimits(const QString& kind) {
    Q_UNUSED(kind);   // no driver knows its instrument's specification yet: the generic limits for all
    return {0.001, 0.002, 0.005, 0.010, 0.002, 0.005, QStringLiteral("generic")};
}

struct Fit { double slope = NAN, intercept = NAN; };
static Fit lineFit(const QVector<double>& x, const QVector<double>& y, int n) {
    if (n < 2) return {};
    double mx = 0, my = 0;
    for (int i = 0; i < n; ++i) { mx += x[i]; my += y[i]; }
    mx /= n;
    my /= n;
    double sxx = 0, sxy = 0;
    for (int i = 0; i < n; ++i) { sxx += (x[i] - mx) * (x[i] - mx); sxy += (x[i] - mx) * (y[i] - my); }
    if (sxx <= 0) return {0, my};
    const double b = sxy / sxx;
    return {b, my - b * mx};
}

NoiseResult evaluateNoise(const QVector<double>& t0, const QVector<double>& a0, const NoiseLimits& lim, double noiseSeconds) {
    NoiseResult r;
    QVector<double> t, a;
    for (int i = 0; i < std::min(t0.size(), a0.size()); ++i)
        if (std::isfinite(t0[i]) && std::isfinite(a0[i])) { t << t0[i]; a << a0[i]; }
    r.n = t.size();
    if (r.n < 5) {
        r.meaning = QStringLiteral("Too few readings.");
        r.advice = QStringLiteral("Repeat the check.");
        r.overall = Verdict::Fail;
        return r;
    }
    r.seconds = t.last() - t.first();
    int k = 0;
    while (k < r.n && t[k] - t.first() <= noiseSeconds + 1e-9) ++k;
    k = std::max(k, std::min(r.n, 5));
    r.nNoise = k;
    const Fit f = lineFit(t, a, k);
    double ss = 0, lo = 1e300, hi = -1e300;
    for (int i = 0; i < k; ++i) {
        const double res = a[i] - (f.intercept + f.slope * t[i]);
        ss += res * res;
        lo = std::min(lo, res);
        hi = std::max(hi, res);
    }
    r.rms = std::sqrt(ss / k);   // the RMS of the detrended readings
    r.pp = hi - lo;
    if (r.seconds >= 120) r.driftPerH = lineFit(t, a, r.n).slope * 3600;
    r.noise = worst(grade(r.rms, lim.rmsPass, lim.rmsFail), grade(r.pp, lim.ppPass, lim.ppFail));
    r.drift = grade(std::abs(r.driftPerH), lim.driftPass, lim.driftFail);
    r.overall = worst(r.noise, r.drift);
    r.ok = true;
    // what it means: the smallest difference seen (3 x RMS), where readings get noisier than 0.01 A, how often to blank
    r.maxReliableA = std::clamp(std::log10(0.01 / std::max(r.rms, 1e-6)), 0.0, 4.0);
    r.meaning = QStringLiteral("Smallest difference detectable: %1 A. Absorbances above %2 are unreliable.")
                    .arg(3 * r.rms, 0, 'f', 4).arg(std::floor(r.maxReliableA * 10) / 10, 0, 'f', 1);
    if (std::isfinite(r.driftPerH)) {
        const double mins = std::abs(r.driftPerH) > 0 ? 60 * 0.002 / std::abs(r.driftPerH) : 1e9;
        r.blankEveryMin = std::min(240.0, std::max(5.0, std::floor(mins / 5) * 5));
        r.meaning += r.blankEveryMin >= 240 ? QStringLiteral(" One blank lasts 4 h.")
                                            : QStringLiteral(" Take a new blank every %1 min.").arg(r.blankEveryMin);
    } else {
        r.meaning += QStringLiteral(" Drift not measured: run at least 2 min.");
    }
    if (r.overall == Verdict::Pass) r.advice = QStringLiteral("Nothing to do.");
    else if (r.drift == Verdict::Fail) r.advice = QStringLiteral("Let the instrument warm up for 1 h and repeat. Still failing: have it serviced.");
    else if (r.noise == Verdict::Fail) r.advice = QStringLiteral("Let the lamp warm up for 30 min and repeat. Still failing: have the lamp checked.");
    else r.advice = QStringLiteral("Let the instrument warm up for 30 min and repeat.");
    return r;
}

QJsonObject toJson(const NoiseResult& r, const NoiseLimits& lim) {
    return {{"verdict", verdictName(r.overall)}, {"noise_verdict", verdictName(r.noise)},
            {"drift_verdict", verdictName(r.drift)}, {"readings", r.n}, {"noise_readings", r.nNoise},
            {"seconds", num(r.seconds, 1)}, {"noise_rms_A", num(r.rms, 6)}, {"noise_pp_A", num(r.pp, 6)},
            {"drift_A_per_h", num(r.driftPerH, 6)}, {"max_reliable_A", num(std::floor(r.maxReliableA * 10) / 10, 1)},
            {"blank_every_min", num(r.blankEveryMin, 0)}, {"meaning", r.meaning}, {"advice", r.advice},
            {"limits", QJsonObject{{"source", lim.source}, {"rms_pass", lim.rmsPass}, {"rms_fail", lim.rmsFail},
                                   {"pp_pass", lim.ppPass}, {"pp_fail", lim.ppFail}, {"drift_pass", lim.driftPass},
                                   {"drift_fail", lim.driftFail}}}};
}

// ---------------------------------------------------------------- wavelength

const QVector<Line>& deuteriumLines() {
    static const QVector<Line> l{{486.00, "D-beta"}, {656.10, "D-alpha"}};
    return l;
}

double phEurTolerance(double nm) { return nm < 400 ? 1.0 : 3.0; }

double peakCentre(const QVector<double>& x, const QVector<double>& y) {
    const int n = std::min(x.size(), y.size());
    if (n < 3) return NAN;
    int top = 0;
    for (int i = 1; i < n; ++i)
        if (y[i] > y[top]) top = i;
    if (top == 0 || top == n - 1) return NAN;
    QVector<double> s(y.begin(), y.begin() + n);
    std::sort(s.begin(), s.end());
    const double base = s[n / 2], cut = base + 0.7 * (y[top] - base);
    if (!(y[top] > base)) return NAN;
    int a = top, b = top;
    while (a > 0 && y[a - 1] >= cut && top - a < 4) --a;
    while (b + 1 < n && y[b + 1] >= cut && b - top < 4) ++b;
    if (b - a < 2) { a = top - 1; b = top + 1; }
    // least-squares parabola y = c0 + c1 u + c2 u^2, u = x - x[top]
    double S[5] = {0, 0, 0, 0, 0}, T[3] = {0, 0, 0};
    for (int i = a; i <= b; ++i) {
        const double u = x[i] - x[top];
        double p = 1;
        for (int k = 0; k < 5; ++k) {
            S[k] += p;
            if (k < 3) T[k] += p * y[i];
            p *= u;
        }
    }
    // solve [[S0 S1 S2][S1 S2 S3][S2 S3 S4]] c = T (Cramer)
    auto det3 = [](double m00, double m01, double m02, double m10, double m11, double m12, double m20, double m21, double m22) {
        return m00 * (m11 * m22 - m12 * m21) - m01 * (m10 * m22 - m12 * m20) + m02 * (m10 * m21 - m11 * m20);
    };
    const double D = det3(S[0], S[1], S[2], S[1], S[2], S[3], S[2], S[3], S[4]);
    if (std::abs(D) < 1e-300) return NAN;
    const double c1 = det3(S[0], T[0], S[2], S[1], T[1], S[3], S[2], T[2], S[4]) / D;
    const double c2 = det3(S[0], S[1], T[0], S[1], S[2], T[1], S[2], S[3], T[2]) / D;
    if (!(c2 < 0)) return NAN;
    const double u = -c1 / (2 * c2);
    if (std::abs(u) > std::abs(x[b] - x[a])) return NAN;
    return x[top] + u;
}

WavelengthResult evaluateWavelength(const QVector<double>& found, const QVector<double>& previous) {
    WavelengthResult r;
    double worstErr = 0, worstShift = 0;
    bool missing = false;
    for (int i = 0; i < deuteriumLines().size(); ++i) {
        LineResult l;
        l.expected = deuteriumLines()[i].nm;
        l.found = i < found.size() ? found[i] : NAN;
        l.tolerance = phEurTolerance(l.expected);
        l.error = l.found - l.expected;
        l.previous = i < previous.size() ? previous[i] : NAN;
        l.shift = l.found - l.previous;
        l.verdict = std::isfinite(l.found) ? grade(std::abs(l.error), l.tolerance / 2, l.tolerance) : Verdict::Fail;
        if (!std::isfinite(l.found)) missing = true;
        else if (std::abs(l.error) > std::abs(worstErr)) worstErr = l.error;
        if (std::isfinite(l.shift) && std::abs(l.shift) > std::abs(worstShift)) worstShift = l.shift;
        r.overall = worst(r.overall, l.verdict);
        r.lines << l;
    }
    if (missing) {
        r.meaning = QStringLiteral("Line not found: wavelengths not checked.");
        r.advice = QStringLiteral("Check that the deuterium lamp lights. Repeat.");
        return r;
    }
    r.meaning = QStringLiteral("Peak positions correct within %1 nm.").arg(std::abs(worstErr) + 0.05, 0, 'f', 1);
    if (std::abs(worstShift) >= 0.3)
        r.meaning += QStringLiteral(" Moved %1 nm since the last check.").arg(worstShift, 0, 'f', 1);
    r.advice = r.overall == Verdict::Pass ? QStringLiteral("Nothing to do.")
             : r.overall == Verdict::Borderline ? QStringLiteral("Repeat. Still out: have the wavelength calibrated.")
                                                : QStringLiteral("Have the wavelength calibrated.");
    return r;
}

QJsonObject toJson(const WavelengthResult& r) {
    QJsonArray lines;
    for (const LineResult& l : r.lines)
        lines.append(QJsonObject{{"expected_nm", l.expected}, {"found_nm", num(l.found, 2)}, {"error_nm", num(l.error, 2)},
                                 {"tolerance_nm", l.tolerance}, {"previous_nm", num(l.previous, 2)},
                                 {"shift_nm", num(l.shift, 2)}, {"verdict", verdictName(l.verdict)}});
    return {{"verdict", verdictName(r.overall)}, {"lines", lines}, {"meaning", r.meaning}, {"advice", r.advice}};
}

// ---------------------------------------------------------------- dichromate

const QVector<DichromateLine>& dichromateLines() {
    static const QVector<DichromateLine> l{{235, 124.5, 122.9, 126.2}, {257, 144.5, 142.8, 146.2},
                                           {313, 48.6, 47.0, 50.3}, {350, 107.3, 105.6, 109.0}};
    return l;
}

double dichromateGramsPer100mL(double massMg, double volumeMl) { return massMg / 1000.0 * 100.0 / volumeMl; }

double expectedAbsorbance(double specific, double massMg, double volumeMl, double pathCm) {
    return specific * dichromateGramsPer100mL(massMg, volumeMl) * pathCm;
}

QString dichromateInputError(double massMg, double volumeMl, double pathCm) {
    if (!(massMg > 0) || !(volumeMl > 0)) return QStringLiteral("Enter the mass (mg) and the volume (mL).");
    const double mgPerL = massMg / volumeMl * 1000;
    if (mgPerL < 57.0 - 1e-9 || mgPerL > 63.0 + 1e-9)
        return QStringLiteral("%1 mg/L: Ph. Eur. needs 57.0 to 63.0 mg per 1000 mL.").arg(mgPerL, 0, 'f', 1);
    if (!(pathCm >= 0.1 && pathCm <= 10)) return QStringLiteral("Path length: 0.1 to 10 cm.");
    return {};
}

DichromateResult evaluateDichromate(const QVector<double>& measured, double massMg, double volumeMl, double pathCm) {
    DichromateResult r;
    const double c = dichromateGramsPer100mL(massMg, volumeMl);
    double aLo = 1e9, aHi = 0, maxDev = 0;
    QStringList missing;
    // the worst point: by verdict, then by how far it is into its own Ph. Eur. range (the ranges differ per
    // wavelength: +-1.2 % at 257 nm, +-3.4 % at 313 nm), not by the raw percentage
    int worstI = -1;
    double worstMargin = -1;
    for (int i = 0; i < dichromateLines().size(); ++i) {
        const DichromateLine& d = dichromateLines()[i];
        DichromatePoint p;
        p.nm = d.nm;
        p.nominal = d.specific;
        p.lo = d.lo;
        p.hi = d.hi;
        p.expected = expectedAbsorbance(d.specific, massMg, volumeMl, pathCm);
        p.measured = i < measured.size() ? measured[i] : NAN;
        aLo = std::min(aLo, p.expected);
        aHi = std::max(aHi, p.expected);
        if (!std::isfinite(p.measured)) {   // no reading: a fail of its own, named as such
            p.verdict = Verdict::Fail;
            r.overall = worst(r.overall, p.verdict);
            missing << QString::number(d.nm);
            r.points << p;
            continue;
        }
        p.specific = p.measured / (c * pathCm);
        p.deviationPct = (p.specific / d.specific - 1) * 100;
        const double half = p.specific >= d.specific ? d.hi - d.specific : d.specific - d.lo;
        const double margin = std::abs(p.specific - d.specific) / half;   // 1 = at the Ph. Eur. limit
        p.verdict = grade(std::abs(p.specific - d.specific), 0.75 * half, half);
        r.overall = worst(r.overall, p.verdict);
        maxDev = std::max(maxDev, std::abs(p.deviationPct));
        if (worstI < 0 || int(p.verdict) > int(r.points[worstI].verdict) ||
            (p.verdict == r.points[worstI].verdict && margin > worstMargin)) {
            worstI = i;
            worstMargin = margin;
        }
        r.points << p;
    }
    if (r.overall == Verdict::Pass) {
        r.meaning = QStringLiteral("Absorbances correct within %1 % (A %2 to %3, 235 to 350 nm).")
                        .arg(maxDev, 0, 'f', 1).arg(aLo, 0, 'f', 2).arg(aHi, 0, 'f', 2);
        r.advice = QStringLiteral("Nothing to do.");
        return r;
    }
    const bool outOfRange = worstI >= 0 && r.points[worstI].verdict != Verdict::Pass;
    QStringList parts, advice;
    if (!missing.isEmpty()) {
        parts << QStringLiteral("No reading at %1 nm.").arg(missing.join(", "));
        advice << QStringLiteral("Check that light reaches the detector at %1 nm (lamp, cuvette, solution).").arg(missing.join(", "));
    }
    if (outOfRange) {
        const DichromatePoint& w = r.points[worstI];
        const bool high = w.specific >= w.nominal;
        const double allowed = (high ? w.hi - w.nominal : w.nominal - w.lo) / w.nominal * 100;
        parts << QStringLiteral("Absorbance %1 % %2 at %3 nm (Ph. Eur. allows %4%5 %).")
                     .arg(std::abs(w.deviationPct), 0, 'f', 1).arg(high ? "high" : "low").arg(w.nm)
                     .arg(high ? "+" : "\u2212").arg(allowed, 0, 'f', 1);
        advice << (r.overall == Verdict::Borderline
                       ? QStringLiteral("Check the weighing and the cuvettes. Repeat.")
                       : QStringLiteral("Make a fresh solution, check the cuvettes, repeat. Still failing: have the instrument serviced."));
    } else {
        advice << QStringLiteral("Repeat.");
    }
    r.meaning = parts.join(' ');
    r.advice = advice.join(' ');
    return r;
}

QJsonObject toJson(const DichromateResult& r) {
    QJsonArray pts;
    for (const DichromatePoint& p : r.points)
        pts.append(QJsonObject{{"nm", p.nm}, {"A", num(p.measured, 4)}, {"A_expected", num(p.expected, 4)},
                               {"specific", num(p.specific, 1)}, {"specific_nominal", p.nominal},
                               {"specific_min", p.lo}, {"specific_max", p.hi}, {"deviation_pct", num(p.deviationPct, 2)},
                               {"verdict", verdictName(p.verdict)}});
    return {{"verdict", verdictName(r.overall)}, {"points", pts}, {"meaning", r.meaning}, {"advice", r.advice}};
}

// ---------------------------------------------------------------- history

QString historyDir(const QString& dataRoot) { return QDir(dataRoot).filePath(QStringLiteral("instrument-checks")); }

bool appendHistory(const QString& dataRoot, const QJsonObject& entry, QString* error) {
    if (!QDir().mkpath(historyDir(dataRoot))) {
        if (error) *error = "can't create " + historyDir(dataRoot);
        return false;
    }
    QFile f(QDir(historyDir(dataRoot)).filePath(QStringLiteral("history.jsonl")));
    if (!f.open(QIODevice::Append)) {
        if (error) *error = "can't write " + f.fileName();
        return false;
    }
    const QByteArray line = QJsonDocument(entry).toJson(QJsonDocument::Compact) + "\n";
    if (f.write(line) != line.size() || !f.flush()) {
        if (error) *error = "can't write " + f.fileName() + ": " + f.errorString();
        return false;
    }
    f.close();
    if (f.error() != QFileDevice::NoError) {
        if (error) *error = "can't write " + f.fileName() + ": " + f.errorString();
        return false;
    }
    return true;
}

QJsonArray readHistory(const QString& dataRoot, const QString& instrument, int n) {
    QFile f(QDir(historyDir(dataRoot)).filePath(QStringLiteral("history.jsonl")));
    QJsonArray out;
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
        const QJsonObject o = QJsonDocument::fromJson(*it).object();
        if (o.isEmpty() || (!instrument.isEmpty() && o["instrument"].toString() != instrument)) continue;
        out.append(o);
        if (n > 0 && out.size() >= n) break;
    }
    return out;
}

QJsonObject lastResult(const QString& dataRoot, const QString& check, const QString& instrument, const QString& serial,
                       bool simulated) {
    for (const QJsonValue& v : readHistory(dataRoot, instrument)) {
        const QJsonObject o = v.toObject();
        if (o["check"].toString() != check || o["simulated"].toBool() != simulated) continue;
        if (o["serial"].toString() != serial) continue;   // exact: an unidentified check is not this instrument's
        return o;
    }
    return {};
}

QString lineCheckNote(const QString& kind, bool available) {
    if (available) return {};
    if (kind == "lambda750") return QStringLiteral("Not available while the UV lamp (deuterium) is off: switch it on and let it warm up for 30 min.");
    return QStringLiteral("Not available on this instrument: it needs single-beam readings with the deuterium lamp at 486 and 656 nm.");
}

}  // namespace uvvis::check
