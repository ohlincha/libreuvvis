#pragma once
// The instrument check: noise and drift, wavelength accuracy (deuterium lines) and photometric accuracy (potassium
// dichromate, Ph. Eur. 2.2.25). The calculations, the limits, the verdicts and the history file; the Workflow runs
// the measurements (workflowcheck.cpp) with the Session's own jobs.
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include <cmath>

namespace uvvis::check {

enum class Verdict { Pass, Borderline, Fail, None };
QString verdictName(Verdict v);             // "pass", "borderline", "fail", ""
Verdict worst(Verdict a, Verdict b);
// value <= pass: pass; <= fail: borderline; above: fail (NaN: none). Inclusive, with a tolerance of 1e-9 (relative).
Verdict grade(double value, double pass, double fail);

// ---- 1. noise and drift
struct NoiseLimits {
    double rmsPass, rmsFail;     // A
    double ppPass, ppFail;       // A
    double driftPass, driftFail; // A per hour (magnitude)
    QString source;              // "generic" or "specification"
};
NoiseLimits noiseLimits(const QString& kind);   // the instrument's specification if known, else generic
struct NoiseResult {
    bool ok = false;
    int n = 0, nNoise = 0;
    double seconds = NAN;         // covered by the readings
    double rms = NAN, pp = NAN;   // A, from the first minute, about its straight line
    double driftPerH = NAN;       // A per hour, slope of a straight line through all readings
    double maxReliableA = NAN;    // above it a reading is noisier than 0.01 A (noise grows as 10^A)
    double blankEveryMin = NAN;   // the drift reaches 0.002 A in this time
    Verdict noise = Verdict::None, drift = Verdict::None, overall = Verdict::None;
    QString meaning, advice;
};
// t in s, a in A. noiseSeconds: the part used for the noise (from the start).
NoiseResult evaluateNoise(const QVector<double>& t, const QVector<double>& a, const NoiseLimits& lim,
                          double noiseSeconds = 60);

// ---- 2. wavelength accuracy with the deuterium lines
struct Line { double nm; const char* name; };
const QVector<Line>& deuteriumLines();      // D-beta 486.00, D-alpha 656.10 nm
double phEurTolerance(double nm);           // ±1 nm for 200-400 nm, ±3 nm for 400-800 nm
// The centre of the strongest peak: a parabola through the points at or above 70 % of the way from the median to
// the top (at least 3, at most 9, around the top). NaN if the top is at an edge or there is no peak.
double peakCentre(const QVector<double>& x, const QVector<double>& y);
struct LineResult {
    double expected = NAN, found = NAN, error = NAN, tolerance = NAN, previous = NAN, shift = NAN;
    Verdict verdict = Verdict::None;
};
struct WavelengthResult {
    QVector<LineResult> lines;
    Verdict overall = Verdict::None;
    QString meaning, advice;
};
// found: the centre found for each line of deuteriumLines() (NaN: none). previous: the last check's (NaN: none).
WavelengthResult evaluateWavelength(const QVector<double>& found, const QVector<double>& previous);

// ---- 3. photometric accuracy with potassium dichromate
struct DichromateLine { double nm, specific, lo, hi; };   // A(1 %, 1 cm) and its permitted range
const QVector<DichromateLine>& dichromateLines();         // 235, 257, 313, 350 nm
double dichromateGramsPer100mL(double massMg, double volumeMl);
double expectedAbsorbance(double specific, double massMg, double volumeMl, double pathCm);
// "" or why the solution does not fit Ph. Eur. (57.0-63.0 mg in 1000 mL: 0.0057 to 0.0063 g per 100 mL)
QString dichromateInputError(double massMg, double volumeMl, double pathCm);
struct DichromatePoint {
    double nm = NAN, measured = NAN, expected = NAN, specific = NAN, lo = NAN, hi = NAN, nominal = NAN, deviationPct = NAN;
    Verdict verdict = Verdict::None;
};
struct DichromateResult {
    QVector<DichromatePoint> points;
    Verdict overall = Verdict::None;
    QString meaning, advice;
};
// measured: A at each of dichromateLines() (blank: the acid)
DichromateResult evaluateDichromate(const QVector<double>& measured, double massMg, double volumeMl, double pathCm);

QJsonObject toJson(const NoiseResult& r, const NoiseLimits& lim);
QJsonObject toJson(const WavelengthResult& r);
QJsonObject toJson(const DichromateResult& r);

// ---- history: <data root>/instrument-checks/history.jsonl, one JSON object per check
QString historyDir(const QString& dataRoot);
bool appendHistory(const QString& dataRoot, const QJsonObject& entry, QString* error);
// Newest first; instrument "" = all; n <= 0 = all
QJsonArray readHistory(const QString& dataRoot, const QString& instrument = {}, int n = 0);
// The last result of this check on this instrument (exactly the same serial, "" only with "", same simulated/real), or {}
QJsonObject lastResult(const QString& dataRoot, const QString& check, const QString& instrument, const QString& serial,
                       bool simulated);

// Why the wavelength check is not available on this instrument ("" if it is)
QString lineCheckNote(const QString& kind, bool available);

}  // namespace uvvis::check
