#pragma once
// Autosave: every measurement goes to <root>/<user folder>/<yyyy-mm-dd>/<name>_<NNN>.csv, plus a JCAMP-DX file
// and a JSON sidecar, never overwriting; the counter continues from the files already there. Each user and day
// folder has a log.csv, appended automatically ("Today" in the program). Folders of the old layout
// (<root>/<yyyy-mm-dd>/<operator folder>, before 0.6.26) are still read; nothing is moved.
#include "core/spectrum.h"

#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace uvvis {

// A sample name safe for a file name on every system ("caffeine 2/3" -> "caffeine_2-3"); "" -> "sample".
QString sanitizeSampleName(const QString& name);
// An operator's folder name: lower case ASCII, words joined by '-' ("Jöns Svensson" -> "jons-svensson"); "" -> "guest".
QString operatorFolderName(const QString& operatorName);

// The wavelength of the largest finite ordinate value, and that value (NaN, NaN if empty).
bool largestValue(const Spectrum& s, double* nm, double* value);
// λmax: the most prominent band (height above the higher of the lowest points on either side), only if it stands
// at least kBandNoiseRatio times the point-to-point scatter and kBandMinHeight above that baseline, and not at the
// window edge. False (NaN, NaN) for flat, noisy or monotonic spectra.
constexpr double kBandNoiseRatio = 10, kBandMinHeight = 0.002;
bool lambdaMax(const Spectrum& s, double* nm, double* value);
// Linear interpolation of the spectrum at nm; NaN outside its range.
double valueAt(const Spectrum& s, double nm);

class DataStore {
public:
    explicit DataStore(const QString& root = {});
    static QString defaultRoot();   // ~/LibreUVVis
    void setRoot(const QString& root) { m_root = root; }
    QString root() const { return m_root; }

    QString dayDir(const QDate& day) const;                                   // <root>/<yyyy-mm-dd> (old layout)
    QString folder(const QDate& day, const QString& operatorName) const;      // <root>/<user folder>/<yyyy-mm-dd>
    QString legacyFolder(const QDate& day, const QString& operatorName) const;   // <root>/<yyyy-mm-dd>/<operator>
    QString userFolder(const QString& operatorName) const;                    // <root>/<user folder>
    // The folder name of a signed-in user (fixed when the user was created); others: operatorFolderName()
    void setFolderName(const QString& operatorName, const QString& folder) { m_folders[operatorName] = folder; }
    QString folderName(const QString& operatorName) const;
    // The next free number for <name> in that folder: one more than the highest <name>_NNN* there (1 if none).
    static int nextNumber(const QString& dir, const QString& name);
    static QString numbered(const QString& name, int n);                      // caffeine_004

    struct Saved {
        QString base;     // the folder + name_NNN (without extension)
        QString name;     // name_NNN
        int number = 0;
        QStringList files;
    };
    // Writes <name>_NNN.csv, .jdx and .json (the sidecar gets "files" and "name" added) in `dir` (created if needed).
    // writeData false: only the sidecar (e.g. a baseline kept in the instrument). Never overwrites.
    bool saveMeasurement(const QString& dir, const QString& name, const Spectrum& s, QJsonObject sidecar,
                         Saved* out, QString* error, bool writeData = true);
    // Reserves the next number with a file of its own (e.g. <name>_NNN_series.csv): returns the path.
    bool reserve(const QString& dir, const QString& name, const QString& suffix, Saved* out, QString* error);

    // ---- the day log: <folder>/log.csv
    static QStringList logColumns();
    static bool appendLog(const QString& dir, const QJsonObject& row, QString* error);
    static QList<QJsonObject> readLog(const QString& dir);
    // Today's entries for one operator (or all operators: operatorName empty), newest first.
    QList<QJsonObject> dayLog(const QDate& day, const QString& operatorName = {}) const;

    // ---- one sheet: a wavelength column plus one column per spectrum of the day (blanks and readings left out).
    // Written to <folder>/<yyyy-mm-dd>_all_spectra[_N].csv (never overwrites); returns the path.
    bool exportDay(const QDate& day, const QString& operatorName, QString* path, int* columns, QString* error) const;
    static QByteArray wideCsv(const QList<Spectrum>& spectra, const QStringList& names);

private:
    QString m_root;
    QHash<QString, QString> m_folders;
};

// CSV helpers (RFC 4180 quoting)
QString csvField(const QString& s);
QStringList parseCsvLine(const QString& line);

}  // namespace uvvis
