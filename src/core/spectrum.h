#pragma once
// A spectrum: wavelength axis (nm) and one ordinate, plus metadata. Readers and writers for CSV, JCAMP-DX and the
// Shimadzu UV-2101PC .SPC file.
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QStringList>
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
bool readCsv(const QString& path, Spectrum* out, QString* error);   // the first spectrum of readCsvSpectra, no choices

// What a CSV can't tell by itself, answered by the person (the window asks) or by options (CLI, remote).
struct CsvChoices {
    QString unit;     // data columns whose heading names no unit: "A", "%T" or "raw"; "" = each one's preselection, with a note
    QString commas;   // a first line without a header such as "400,5,0,25": "decimal" (400.5 | 0.25) or "columns"
                      // (400 | 5 | 0 | 25); "" = refused with the reason
};
struct CsvInfo {
    QStringList leftOut;            // headings of columns that are not spectra (SD, error, n, ...)
    QStringList noUnit;             // the spectra whose heading names no unit
    QString preselect;              // the unit offered for them: "raw" (Intensity, Counts, Signal), else "A"
    bool commasAsked = false;       // refused: such a first line needs CsvChoices::commas
    QString firstLine, asDecimal, asColumns;   // that line, and its two readings ("400.5 | 0.25", "400 | 5 | 0 | 25")
    QStringList notes;              // one sentence each: for the window's message, the CLI and remote
};
// A CSV (ours or another program's): x, then every data column as its own spectrum, named from its heading (the file
// name with one data column, as before). Columns that are not spectra are left out (info->leftOut, a note).
bool readCsvSpectra(const QString& path, const CsvChoices& choices, QList<Spectrum>* out, CsvInfo* info, QString* error);
// "absorbance"/"A"/"abs" -> "A", "transmittance"/"%T"/"T" -> "%T", "raw"/"raw signal"/"signal" -> "raw"; "" otherwise
QString unitFromWord(const QString& word);
QString unitName(const QString& unit);   // "absorbance", "%T", "raw signal"
QString unitLabel(const Spectrum& s);      // a file's own unit (meta "unit"), else unitName(ordinate)

// What is shown of the spectra read from a file (the window, the open command, the CLI: one function). The first is the
// current spectrum. Those in its unit are shown; %T or %R columns are converted to absorbance when the first is A
// (A = 2 - log10 %T; points at %T <= 0 or not finite left out and counted; NaN stays), absorbance to the first's %T or
// %R (+Inf A is 0 %T); the rest (raw signal, energy, a file's own unit, %T beside %R, a column with no point left after
// the conversion; everything when the first is raw) is listed, not shown. Untitled columns: "spectrum N".
struct OpenedView {
    QList<Spectrum> shown;      // file order, converted ones included (meta "converted_from")
    QList<Spectrum> listed;     // listed unticked: each can be shown on its own
    QStringList listedNames;    // "title (unit)", the file's own unit if it gives one
    QStringList converted;      // titles
    int leftOutPoints = 0;      // points left out of a conversion: %T/%R at or below 0, or no finite value
    QString message;            // "Opened 3 spectra from f.csv, 2 shown."
    QStringList notes;          // the reader's notes, then conversion, left-out points and listed notes
};
OpenedView openedView(const QList<Spectrum>& all, const QString& path, const QStringList& notes = {});

// The window's questions when files are opened (decided here, the window only shows them). No answers: nothing to ask.
struct OpenQuestion {
    QString title, text;
    QStringList answers, labels;   // CsvChoices values and the buttons' text
    int preselected = 0;
};
// One question for every spectrum without a unit in the files opened together (file name -> what reading it said).
OpenQuestion unitQuestion(const QList<QPair<QString, CsvInfo>>& files);
// A first line that reads two ways: both readings, the file's name in the text.
OpenQuestion commasQuestion(const QString& fileName, const CsvInfo& info);

// Shimadzu UV-2101PC .SPC (the DOS program's own file). See protocols/shimadzu-uv-2101pc.md, section ".SPC files".
bool parseShimadzuSpc(const QByteArray& bytes, Spectrum* out, QString* error);
bool readShimadzuSpc(const QString& path, Spectrum* out, QString* error);

// GBC .UVD: core/gbc.h

// Any supported file by extension/content (.spc, .uvd, .jdx, .csv).
bool readSpectrumFile(const QString& path, Spectrum* out, QString* error);
// All spectra of a file: a CSV's columns (readCsvSpectra), else the one spectrum. *info may be null.
bool readSpectraFile(const QString& path, const CsvChoices& choices, QList<Spectrum>* out, CsvInfo* info, QString* error);
bool isCsvSpectrumFile(const QString& path);   // read by readCsvSpectra (not .SPC, JCAMP-DX, .UVD)
// Save by extension: .jdx/.dx/.jcamp -> JCAMP-DX, anything else CSV.
bool saveSpectrumFile(const Spectrum& s, const QString& path, QString* error);

}  // namespace uvvis
