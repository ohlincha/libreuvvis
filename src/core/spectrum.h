#pragma once
// A spectrum: wavelength axis (nm) and one ordinate, plus metadata. Readers and writers for CSV, JCAMP-DX and the
// Shimadzu UV-2101PC .SPC file.
#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace uvvis {

// Ordinates. "A" absorbance, "%T" percent transmittance, "raw" the instrument's linear signal (Lambda 750: a
// transmission-like energy that only becomes A or %T with a background scan).
inline const QString kAbs = QStringLiteral("A");
inline const QString kPercentT = QStringLiteral("%T");
inline const QString kRaw = QStringLiteral("raw");

struct Spectrum {
    QVector<double> x;   // nm, in measured order (scans run downward on both instruments)
    QVector<double> y;
    QString ordinate = kAbs;
    QString instrument;  // driver kind, e.g. "lambda750", "uv2101pc", "" for files
    QString title;
    QDateTime time;
    QJsonObject meta;    // settings and anything else worth keeping (start, end, step, slit, ...)

    bool isEmpty() const { return x.isEmpty(); }
    int size() const { return x.size(); }
    // The same spectrum in another ordinate (A <-> %T). raw can't be converted without a background.
    bool convertedTo(const QString& ordinate, Spectrum* out, QString* error = nullptr) const;
    QJsonObject toJson(bool withPoints = true) const;
    static bool fromJson(const QJsonObject& o, Spectrum* out);
};

// A = log10(background / sample) point by point (Lambda 750: the PC computes absorbance this way). The axes must match.
bool absorbanceFromRatio(const Spectrum& background, const Spectrum& sample, Spectrum* out, QString* error);

// How a spectrum read from an instrument's own file was measured: date, slit, speed ("" for others), and one setting
// per line for a tooltip.
QString fileSettings(const Spectrum& s);
QString fileSettingsDetail(const Spectrum& s);

// ---- files
bool writeCsv(const Spectrum& s, const QString& path, QString* error);
bool writeJcamp(const Spectrum& s, const QString& path, QString* error);
QByteArray toCsv(const Spectrum& s);
QByteArray toJcamp(const Spectrum& s);
bool readCsv(const QString& path, Spectrum* out, QString* error);

// Shimadzu UV-2101PC .SPC (the DOS program's own file). See protocols/shimadzu-uv-2101pc.md, section ".SPC files".
bool parseShimadzuSpc(const QByteArray& bytes, Spectrum* out, QString* error);
bool readShimadzuSpc(const QString& path, Spectrum* out, QString* error);

// GBC .UVD: core/gbc.h

// Any supported file by extension/content (.spc, .uvd, .jdx, .csv).
bool readSpectrumFile(const QString& path, Spectrum* out, QString* error);
// Save by extension: .jdx/.dx/.jcamp -> JCAMP-DX, anything else CSV.
bool saveSpectrumFile(const Spectrum& s, const QString& path, QString* error);

}  // namespace uvvis
