#pragma once
// Opening the program's own files again (File > Open), so data can be looked at and processed later or elsewhere:
// a spectrum (.csv, .jdx/.dx, the Shimadzu .SPC, the GBC .UVD), the day's "all spectra" sheet, a time series (_series.csv),
// a Single wavelength table (samples_NNN.csv), a calibration (_calibration.csv), or a measurement's .json sidecar
// (opens the data file next to it).
#include "core/spectrum.h"

#include <QList>
#include <QString>
#include <QStringList>

namespace uvvis {

// "spectrum", "spectra" (the all-spectra sheet), "series", "samples", "calibration"; "" if not one of ours.
// A .json sidecar is first resolved to its data file (*resolved; the path itself otherwise).
QString openKind(const QString& path, QString* resolved, QString* error);

// JCAMP-DX as written here (##XYPOINTS=(XY..XY)), and plain uncompressed ##XYDATA=(X++(Y..Y)) from elsewhere
bool readJcamp(const QString& path, Spectrum* out, QString* error);

// the all-spectra sheet: wavelength_nm, then one column per spectrum
bool readWideCsv(const QString& path, QList<Spectrum>* out, QString* error);

// "# key: value, key: value" header lines of our CSVs, and the column names and rows after them
struct OwnCsv {
    QStringList header;        // the comment lines without "# "
    QStringList columns;
    QList<QStringList> rows;
    QString value(const QString& key) const;   // "every_s" from "# every_s: 30, points: 10, …"; "" if absent
};
bool readOwnCsv(const QString& path, OwnCsv* out, QString* error);

}  // namespace uvvis
