#include "core/spectrum.h"
#include "core/gbc.h"
#include "core/openfile.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QTextStream>
#include <QtEndian>
#include <cmath>
#include <cstring>

namespace uvvis {

static void setErr(QString* e, const QString& m) { if (e) *e = m; }

bool Spectrum::convertedTo(const QString& ord, Spectrum* out, QString* error) const {
    *out = *this;
    if (ord == ordinate) return true;
    out->ordinate = ord;
    if (ordinate == kAbs && ord == kPercentT) {
        for (double& v : out->y) v = 100.0 * std::pow(10.0, -v);
        return true;
    }
    if (ordinate == kPercentT && ord == kAbs) {
        for (double& v : out->y) v = v > 0 ? -std::log10(v / 100.0) : NAN;
        return true;
    }
    setErr(error, QStringLiteral("can't convert %1 to %2 (a raw Lambda scan needs a background scan first)")
                      .arg(ordinate, ord));
    *out = *this;
    return false;
}

QJsonObject Spectrum::toJson(bool withPoints) const {
    QJsonObject o;
    o["ordinate"] = ordinate;
    o["instrument"] = instrument;
    o["title"] = title;
    if (time.isValid()) o["time"] = time.toString(Qt::ISODate);
    o["points"] = size();
    if (!x.isEmpty()) {
        o["first_nm"] = x.first();
        o["last_nm"] = x.last();
    }
    o["meta"] = meta;
    if (withPoints) {
        QJsonArray xs, ys;
        for (double v : x) xs.append(v);
        for (double v : y) ys.append(std::isfinite(v) ? QJsonValue(v) : QJsonValue());
        o["x"] = xs;
        o["y"] = ys;
    }
    return o;
}

bool Spectrum::fromJson(const QJsonObject& o, Spectrum* out) {
    Spectrum s;
    s.ordinate = o["ordinate"].toString(kAbs);
    s.instrument = o["instrument"].toString();
    s.title = o["title"].toString();
    s.time = QDateTime::fromString(o["time"].toString(), Qt::ISODate);
    s.meta = o["meta"].toObject();
    const QJsonArray xs = o["x"].toArray(), ys = o["y"].toArray();
    if (xs.size() != ys.size()) return false;
    for (int i = 0; i < xs.size(); ++i) {
        s.x.append(xs[i].toDouble());
        s.y.append(ys[i].isNull() ? NAN : ys[i].toDouble());
    }
    *out = s;
    return true;
}

bool absorbanceFromRatio(const Spectrum& bg, const Spectrum& sample, Spectrum* out, QString* error) {
    // the sample may be the first part of the background's points (a scan stopped part way)
    if (sample.size() > bg.size() || sample.isEmpty()) {
        setErr(error, QStringLiteral("background has %1 points, sample %2").arg(bg.size()).arg(sample.size()));
        return false;
    }
    for (int i = 0; i < sample.size(); ++i)
        if (std::abs(bg.x[i] - sample.x[i]) > 1e-6) {
            setErr(error, QStringLiteral("background and sample wavelengths differ at point %1").arg(i));
            return false;
        }
    *out = sample;
    out->ordinate = kAbs;
    for (int i = 0; i < sample.size(); ++i) {
        const double b = bg.y[i], s = sample.y[i];
        out->y[i] = (b > 0 && s > 0) ? std::log10(b / s) : NAN;   // NaN where the signal is gone (saturation)
    }
    out->meta["computed"] = QStringLiteral("A = log10(background/sample)");
    return true;
}

// ---- how a file's spectrum was measured
static QString metaText(const QJsonValue& v) {   // a number, or text (also a number read back from a CSV)
    bool number = v.isDouble();
    const double d = number ? v.toDouble() : v.toString().toDouble(&number);
    return number ? QString::number(d, 'g', 6) : v.toString();
}

QString fileSettings(const Spectrum& s) {
    if (!s.meta.contains("source")) return {};
    QStringList l;
    if (s.time.isValid()) l << s.time.toString("yyyy-MM-dd");
    if (s.meta.contains("slit_nm")) l << "slit " + metaText(s.meta["slit_nm"]) + " nm";
    if (s.meta.contains("speed_nm_min")) l << metaText(s.meta["speed_nm_min"]) + " nm/min";
    else if (s.meta.contains("speed")) l << metaText(s.meta["speed"]);
    if (s.meta.contains("measured")) l << metaText(s.meta["measured"]);
    return l.join(QStringLiteral(" · "));
}

QString fileSettingsDetail(const Spectrum& s) {
    if (!s.meta.contains("source")) return {};
    QStringList l;
    if (!s.title.isEmpty()) l << "Sample: " + s.title;
    if (s.time.isValid()) l << "Measured: " + s.time.toString("yyyy-MM-dd HH:mm:ss");
    const struct { const char* key; const char* name; const char* unit; } rows[] = {
        {"start_nm", "Start", " nm"}, {"end_nm", "End", " nm"}, {"step_nm", "Data interval", " nm"},
        {"slit_nm", "Slit", " nm"}, {"speed_nm_min", "Speed", " nm/min"}, {"speed", "Speed", ""},
        {"lamp_change_nm", "Lamp change", " nm"}, {"measured", "Kind", ""}, {"unit", "Unit", ""}, {"processing", "Processed", ""}};
    for (const auto& r : rows)
        if (s.meta.contains(QLatin1String(r.key)))
            l << QLatin1String(r.name) + ": " + metaText(s.meta[QLatin1String(r.key)]) + QLatin1String(r.unit);
    return l.join('\n');
}

// ---- CSV
static QString oneLine(QString s) { return s.replace(QLatin1Char('\r'), QLatin1Char(' ')).replace(QLatin1Char('\n'), QLatin1Char(' ')); }

static QString yName(const QString& ord) {
    if (ord == kAbs) return QStringLiteral("absorbance");
    if (ord == kPercentT) return QStringLiteral("transmittance_percent");
    if (ord == QLatin1String("%R")) return QStringLiteral("reflectance_percent");
    if (ord == QLatin1String("energy")) return QStringLiteral("energy");
    return QStringLiteral("raw_signal");
}

QByteArray toCsv(const Spectrum& s) {
    QByteArray b;
    b += "# LibreUVVis " LIBREUVVIS_VERSION "\n";
    if (!s.instrument.isEmpty()) b += "# instrument: " + s.instrument.toUtf8() + "\n";
    if (!s.title.isEmpty()) b += "# title: " + oneLine(s.title).toUtf8() + "\n";
    if (s.time.isValid()) b += "# time: " + s.time.toString(Qt::ISODate).toUtf8() + "\n";
    for (auto it = s.meta.begin(); it != s.meta.end(); ++it) {
        QString v = it.value().isString() ? it.value().toString() : QString::number(it.value().toDouble(), 'g', 10);
        if (it.value().isBool()) v = it.value().toBool() ? "true" : "false";
        if (it.value().isObject() || it.value().isArray()) continue;
        b += "# " + it.key().toUtf8() + ": " + oneLine(v).toUtf8() + "\n";
    }
    b += "wavelength_nm," + yName(s.ordinate).toUtf8() + "\n";
    for (int i = 0; i < s.size(); ++i)
        b += QByteArray::number(s.x[i], 'f', 4) + "," +
             (std::isfinite(s.y[i]) ? QByteArray::number(s.y[i], 'g', 8) : QByteArray("nan")) + "\n";
    return b;
}

static bool writeFile(const QString& path, const QByteArray& data, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setErr(error, QStringLiteral("can't write %1: %2").arg(path, f.errorString()));
        return false;
    }
    if (f.write(data) != data.size()) {
        setErr(error, QStringLiteral("can't write %1: %2").arg(path, f.errorString()));
        return false;
    }
    return true;
}

bool writeCsv(const Spectrum& s, const QString& path, QString* error) { return writeFile(path, toCsv(s), error); }

// ---- other programs' columns
namespace {
bool headingNamesUnit(const QString& name) {   // "A", "Abs", "Absorbance", "%T", "T", "Transmittance", "raw_signal", ...
    const QString h = name.toLower().trimmed();
    if (h.isEmpty()) return false;
    if (ordinateOfHeader(h) != kAbs) return true;
    // also "Abs (A.U.)", "A [a.u.]", "OD (-)": A, Abs or OD with a unit after it; "A.U.", "AU": absorbance units
    static const QRegularExpression a(QStringLiteral("absorb|extinct|optical density|^(a|abs\\.?|od|o\\.d\\.)$|[(\\[/]\\s*(a|abs|od)\\s*[)\\]]?\\s*$|"
                                                     "^(a|abs\\.?|od|o\\.d\\.)\\s*[(\\[]|^[(\\[]?\\s*a\\.?\\s*u\\.?\\s*[)\\]]?$"));
    // "Sample 1 (AU)", "Sample 2 [A.U.]": absorbance units after a name; after Intensity, Counts or Signal arbitrary units (raw)
    static const QRegularExpression au(QStringLiteral("[(\\[]\\s*a\\.?\\s*u\\.?\\s*[)\\]]\\s*$")), rawWord(QStringLiteral("intensit|count|signal|\\bcps\\b"));
    return h.contains(a) || (h.contains(au) && !h.contains(rawWord));
}
bool barePercent(const QString& cell) {   // a units row's "%", "%T", "% T", "percent": percent transmittance
    static const QRegularExpression r(QStringLiteral("^[(\\[]?\\s*(%|percent)\\s*t?\\s*[)\\]]?$"));
    return cell.toLower().trimmed().contains(r);
}
bool notASpectrum(const QString& name) {   // a deviation, an error, a count of repeats
    const QString h = name.toLower().trimmed();
    if (h.contains(QChar(0xB1)) || h.contains(QLatin1String("+/-"))) return true;
    static const QRegularExpression w(QStringLiteral("(^|[^a-z])(sd|s\\.d\\.|std|stdev|stddev|sem|rsd|sigma|deviation|error|errors|err|uncertainty)([^a-z]|$)"));
    return h.contains(w) || h == QLatin1String("n");
}
QString preselectOf(const QString& name) {
    static const QRegularExpression r(QStringLiteral("intensit|count|signal|\\bcps\\b"));
    return name.toLower().contains(r) ? kRaw : kAbs;
}
// A line's cells at sep, CSV rules: a "quoted cell" may hold the separator, "" in it is one quote; quotes removed
QStringList cellsAt(const QString& line, QChar sep) {
    QStringList c;
    QString cur;
    bool q = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar ch = line[i];
        if (ch == '"') {
            if (q && i + 1 < line.size() && line[i + 1] == '"') cur += '"', ++i;
            else q = !q;
        } else if (ch == sep && !q) {
            c << cur, cur.clear();
        } else {
            cur += ch;
        }
    }
    c << cur;
    return c;
}
bool outsideQuotesHas(const QString& line, QChar ch) {
    bool q = false;
    for (QChar c : line) {
        if (c == '"') q = !q;
        else if (c == ch && !q) return true;
    }
    return false;
}
// "400,5,0,25": pairs of whole numbers, the second of each pair without a sign; decimal commas or four columns
bool twoWays(const QStringList& parts, QString* asDecimal, QString* asColumns) {
    if (parts.size() < 4 || parts.size() % 2) return false;
    static const QRegularExpression whole(QStringLiteral("^[+-]?\\d+$")), digits(QStringLiteral("^\\d+$"));
    QStringList d, c;
    for (int k = 0; k < parts.size(); ++k) {
        const QString v = parts[k].trimmed();
        if (!v.contains(k % 2 ? digits : whole)) return false;
        c << v;
        if (k % 2) d << parts[k - 1].trimmed() + "." + v;
    }
    *asDecimal = d.join(QStringLiteral(" | "));
    *asColumns = c.join(QStringLiteral(" | "));
    return true;
}
}  // namespace

QString unitFromWord(const QString& word) {
    const QString w = word.toLower().trimmed().replace('_', ' ').replace('-', ' ');
    if (w == "a" || w == "abs" || w == "absorbance") return kAbs;
    if (w == "%t" || w == "t" || w == "transmittance" || w == "percent t" || w == "t%") return kPercentT;
    if (w == "raw" || w == "raw signal" || w == "signal") return kRaw;
    return {};
}

QString unitName(const QString& unit) {
    return unit == kAbs ? QStringLiteral("absorbance") : unit == kRaw ? QStringLiteral("raw signal") : unit;
}

bool readCsv(const QString& path, Spectrum* out, QString* error) {
    QList<Spectrum> v;
    if (!readCsvSpectra(path, {}, &v, nullptr, error)) return false;
    *out = v.first();
    return true;
}

bool readCsvSpectra(const QString& path, const CsvChoices& choices, QList<Spectrum>* outList, CsvInfo* infoOut, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        setErr(error, QStringLiteral("can't open %1: %2").arg(path, f.errorString()));
        return false;
    }
    CsvInfo info;
    const QString fileName = QFileInfo(path).fileName();
    Spectrum s;   // the file's own title, time, meta: shared by its spectra
    s.title = QFileInfo(path).completeBaseName();
    bool data = false, wavenumbers = false, micrometres = false;
    int headCells = 0;   // the number of column names before the data
    bool tabFile = false, headSeen = false;   // the names are apart by tabs; a header line read
    bool pairs = false;   // decimal commas with commas between the columns, as chosen ("400,5,0,25" = 400.5 | 0.25)
    QVector<QString> names, ords;   // per column (0 = x): the first header line's name, the unit its header lines give
    QVector<bool> percentSaid, unitSaid;
    QVector<QStringList> heads;     // per column: every header line's text (names row, units row)
    QVector<QVector<double>> ys;    // per column: the values (column 0 unused)
    QString raggedNote;             // no header, a later line with more columns: kept, said once
    QList<int> unheaded;            // a header, numbers beyond its last name: left out, said
    static const QRegularExpression wn(QStringLiteral("cm-1|cm\\^-1|cm⁻¹|1/cm|wavenumber")),
        um(QStringLiteral("µm|μm|\\(um\\)|\\[um\\]|\\bum\\b|micron|micromet")), ev(QStringLiteral("\\bev\\b|electronvolt"));
    const auto unquoted = [](const QString& v) { return v.trimmed(); };   // (cellsAt took the quotes away, once)
    const auto resizeColumns = [&](qsizetype n) {
        names.resize(n), ords.resize(n, kAbs), percentSaid.resize(n, false), unitSaid.resize(n, false), heads.resize(n);
    };
    int lineNo = 0;
    for (QString line : decodeText(f.readAll()).split('\n')) {
        ++lineNo;
        const bool tabs = outsideQuotesHas(line.trimmed(), '\t') || (tabFile && outsideQuotesHas(line, '\t'));   // (an empty last cell leaves only a tab)
        QString cellsLine = line;   // with tabs: only spaces and CR trimmed, so empty cells keep their place
        while (!cellsLine.isEmpty() && (cellsLine.back() == ' ' || cellsLine.back() == '\r')) cellsLine.chop(1);
        while (!cellsLine.isEmpty() && cellsLine.front() == ' ') cellsLine.remove(0, 1);
        line = line.trimmed();
        if (line.isEmpty()) continue;
        if (line.startsWith('#')) {
            const int c = line.indexOf(':');
            if (c > 0) {
                const QString key = line.mid(1, c - 1).trimmed();
                const QString val = line.mid(c + 1).trimmed();
                if (key == "instrument") s.instrument = val;
                else if (key == "title") s.title = val;
                else if (key == "time") s.time = QDateTime::fromString(val, Qt::ISODate);
                else s.meta[key] = val;
            }
            continue;
        }
        const QChar sep = outsideQuotesHas(line, ';') ? ';' : (tabs ? '\t' : ',');
        QStringList parts = cellsAt(sep == '\t' ? cellsLine : line, sep);   // "Sample, diluted (A)" is one cell
        if (parts.size() < 2) continue;
        // semicolons or tabs: decimal commas; with commas between the columns a comma in a cell was quoted: decimal too
        const auto number = [sep](QString v, bool* ok) {
            v = v.trimmed();
            if (sep != ',' || !v.contains('.')) v.replace(',', '.');
            return v.toDouble(ok);
        };
        bool okx = false;
        QString xs = unquoted(parts[0]);
        double xv = number(xs, &okx);
        if (!okx) {   // a header line; text after the data (a footer) changes nothing
            if (data) continue;
            const QString h = xs.toLower();
            wavenumbers = wavenumbers || h.contains(wn);
            micrometres = micrometres || h.contains(um);
            tabFile = tabFile || sep == '\t';
            if (h.contains(ev)) return setErr(error, QStringLiteral("%1: the first column is an energy (eV), not a wavelength").arg(fileName)), false;
            if (names.size() < parts.size()) resizeColumns(parts.size());
            for (int k = 1; k < parts.size(); ++k) {
                const QString cell = unquoted(parts[k]);
                QString yName = cell;
                if (sep != ',') yName.replace(',', '.');
                bool pct = false;   // a second header line (units) adds to the first, it does not undo it
                const bool bare = barePercent(yName);   // "%" under "Sample 1": percent transmittance, never absorbance
                const QString o = bare && !unitSaid[k] ? kPercentT : ordinateOfHeader(yName, &pct);
                if (!headSeen || o != kAbs) ords[k] = o;
                percentSaid[k] = headSeen ? (percentSaid[k] || pct || bare) : (pct || bare);
                unitSaid[k] = unitSaid[k] || bare || headingNamesUnit(yName);
                if (!headSeen || names[k].isEmpty()) names[k] = cell;
                if (!cell.trimmed().isEmpty()) heads[k] << cell.trimmed();
            }
            headSeen = true;
            headCells = std::max(headCells, int(parts.size()));   // the widest header line ("nm,A" under three names)
            continue;
        }
        // two column names, more numbers: decimal commas with commas between the columns ("400,5,0,25")
        if (sep == ',' && headCells == 2 && parts.size() == 4)   // (a third column of numbers, as a deviation, is ignored as before)
            for (int k = 2; k < parts.size(); ++k)
                if (!parts[k].trimmed().isEmpty())
                    return setErr(error, QStringLiteral("%1: decimal commas with commas between the columns: the columns can't be told apart (save it with semicolons or tabs)")
                                             .arg(fileName)), false;
        if (!data && !headSeen && sep == ',') {   // no header: "400,5,0,25" reads two ways
            QString asDecimal, asColumns;
            if (twoWays(parts, &asDecimal, &asColumns)) {
                if (choices.commas.isEmpty()) {
                    info.commasAsked = true;
                    info.firstLine = line;
                    info.asDecimal = asDecimal;
                    info.asColumns = asColumns;
                    if (infoOut) *infoOut = info;
                    return setErr(error, QStringLiteral("%1: the first line \"%2\" reads two ways: decimal commas (%3) or commas between the "
                                                        "columns (%4); say which").arg(fileName, line, asDecimal, asColumns)), false;
                }
                pairs = choices.commas == QLatin1String("decimal");
                info.notes << (pairs ? QStringLiteral("Read with decimal commas (%1 is %2).").arg(line, asDecimal)
                                     : QStringLiteral("Read with commas between the columns (%1 is %2).").arg(line, asColumns));
            }
        }
        if (pairs) {
            if (parts.size() % 2)
                return setErr(error, QStringLiteral("%1, line %2: an odd number of commas, it can't be read with decimal commas").arg(fileName).arg(lineNo)), false;
            QStringList joined;
            for (int k = 0; k + 1 < parts.size(); k += 2) joined << parts[k].trimmed() + "." + parts[k + 1].trimmed();
            parts = joined;
            xv = parts[0].toDouble(&okx);
            if (!okx) continue;
        }
        if (!data && headCells < 2) resizeColumns(parts.size());   // no header: as many columns as the first line of numbers has
        if (!data) ys.resize(std::max<qsizetype>(names.size(), 2));
        int last = int(parts.size()) - 1;   // the last cell with something in it
        while (last > 0 && parts[last].trimmed().isEmpty()) --last;
        if (last >= ys.size()) {
            if (headCells < 2) {   // no header: a line longer than the ones before: its columns kept, empty before it
                if (raggedNote.isEmpty())
                    raggedNote = QStringLiteral("Line %1 has %2 columns, the lines before it %3: the columns after those are empty there.")
                                     .arg(lineNo).arg(last + 1).arg(ys.size());
                ys.resize(last + 1, QVector<double>(s.x.size(), NAN));
                resizeColumns(ys.size());
            } else {
                for (int k = int(ys.size()); k <= last; ++k)
                    if (!parts[k].trimmed().isEmpty() && !unheaded.contains(k)) unheaded << k;
            }
        }
        data = true;
        s.x.append(xv);
        for (int k = 1; k < ys.size(); ++k) {
            bool oky = false;
            const double yv = number(unquoted(parts.value(k)), &oky);
            ys[k].append(oky ? yv : NAN);
        }
    }
    if (s.isEmpty()) {
        setErr(error, QStringLiteral("no data in %1").arg(path));
        return false;
    }
    if (wavenumbers)
        for (double& x : s.x) x = x > 0 ? 1e7 / x : NAN;
    if (micrometres)
        for (double& x : s.x) x *= 1000;
    resizeColumns(ys.size());
    // which columns are spectra: not a deviation or count; an unnamed column without numbers is a trailing separator
    QList<int> keep;
    QStringList empty;
    for (int k = 1; k < ys.size(); ++k) {
        const QString name = names[k].trimmed();
        bool any = false, deviation = false;
        for (double v : ys[k]) any = any || std::isfinite(v);
        for (const QString& h : heads[k]) deviation = deviation || notASpectrum(h);   // names row or units row: "Sample" over "SD"
        if (deviation) info.leftOut << heads[k].join(' ');
        else if (!any && (name.isEmpty() || ys.size() > 2)) { if (!name.isEmpty()) empty << name; }
        else keep << k;
    }
    if (keep.isEmpty()) {
        setErr(error, QStringLiteral("no spectrum in %1 (only %2)").arg(fileName, (info.leftOut + empty).join(QStringLiteral(", "))));
        return false;
    }
    QList<Spectrum> list;
    QString unitUsed;
    for (int n = 0; n < keep.size(); ++n) {
        const int k = keep[n];
        Spectrum c = s;
        c.y = ys[k];
        if (keep.size() > 1) c.title = names[k].trimmed().isEmpty() ? QStringLiteral("%1 %2").arg(s.title).arg(k) : names[k].trimmed();
        if (unitSaid[k]) {
            c.ordinate = ords[k];
        } else {
            const QString pre = preselectOf(names[k]);
            if (info.noUnit.isEmpty()) info.preselect = pre;
            info.noUnit << c.title;
            c.ordinate = choices.unit.isEmpty() ? pre : choices.unit;
            unitUsed = unitUsed.isEmpty() || unitUsed == c.ordinate ? c.ordinate : QStringLiteral("mixed");
            c.meta["unit_note"] = QStringLiteral("the file gives no unit: read as %1").arg(unitName(c.ordinate));
        }
        const bool chosen = !unitSaid[k] && !choices.unit.isEmpty();   // %T chosen: percent, as the values are
        if ((c.ordinate == kPercentT || c.ordinate == QLatin1String("%R")) && !percentSaid[k] && !chosen && looksLikeFraction(c.y)) {
            for (double& v : c.y) v *= 100;
            const QString frac = QStringLiteral("read as a fraction, 1 = 100 %: the file does not say percent");
            c.meta["unit_note"] = c.meta.contains("unit_note") ? c.meta["unit_note"].toString() + "; " + frac : frac;
        }
        list << c;
    }
    if (!info.leftOut.isEmpty())
        info.notes << QStringLiteral("Left out, not spectra: %1.").arg(info.leftOut.join(QStringLiteral(", ")));
    if (!empty.isEmpty()) info.notes << QStringLiteral("Left out, no numbers: %1.").arg(empty.join(QStringLiteral(", ")));
    if (!unheaded.isEmpty()) {
        QStringList cols;
        for (int k : unheaded) cols << QString::number(k + 1);
        info.notes << QStringLiteral("Left out, numbers without a heading: column %1.").arg(cols.join(QStringLiteral(", ")));
    }
    if (!raggedNote.isEmpty()) info.notes << raggedNote;
    if (!info.noUnit.isEmpty()) {
        const QString which = info.noUnit.size() == 1 && keep.size() == 1 ? QStringLiteral("The file gives no unit")
                                                                           : QStringLiteral("No unit for %1").arg(info.noUnit.join(QStringLiteral(", ")));
        info.notes << (choices.unit.isEmpty() ? QStringLiteral("%1: read as %2, the preselection.").arg(which, unitUsed == "mixed" ? QStringLiteral("absorbance or raw signal by their headings") : unitName(unitUsed))
                                              : QStringLiteral("%1: read as %2, as chosen.").arg(which, unitName(choices.unit)));
    }
    if (infoOut) *infoOut = info;
    *outList = list;
    return true;
}

static QString unitOf(const Spectrum& s) { return s.ordinate + '\n' + s.meta["unit"].toString(); }   // a file's own unit counts too
static bool isPercent(const QString& o) { return o == kPercentT || o == QLatin1String("%R"); }

QString unitLabel(const Spectrum& s) {
    const QString u = s.meta["unit"].toString();
    return u.isEmpty() ? unitName(s.ordinate) : u;
}

namespace {
struct Conversion {
    int nonPositive = 0;   // %T/%R at or below 0: no absorbance
    int notFinite = 0;     // +Inf %T; -Inf A or an A so negative that %T overflows
};
}  // namespace

// s in the first one's unit: %T or %R <-> A (A = 2 - log10 %T; %T = 100·10^-A), as the window shows a measured %T or
// %R. Points with no value in the new unit are left out and counted (*c); NaN stays NaN (a gap), +Inf A is 0 %T.
// Anything else: false.
static bool inUnitOf(const Spectrum& s, const Spectrum& first, Spectrum* out, Conversion* c) {
    *c = {};
    if (!s.meta["unit"].toString().isEmpty() || !first.meta["unit"].toString().isEmpty()) return false;
    const bool toA = first.ordinate == kAbs && isPercent(s.ordinate), toPercent = isPercent(first.ordinate) && s.ordinate == kAbs;
    if (!toA && !toPercent) return false;
    *out = s;
    out->x.clear();
    out->y.clear();
    const int n = int(std::min(s.x.size(), s.y.size()));
    for (int i = 0; i < n; ++i) {
        const double v = s.y[i];
        double y = v;   // NaN: a gap stays a gap
        if (std::isnan(v)) {
        } else if (toA) {
            if (v <= 0) { ++c->nonPositive; continue; }   // -Inf too
            if (std::isinf(v)) { ++c->notFinite; continue; }
            y = 2.0 - std::log10(v);
        } else if (std::isinf(v) && v > 0) {
            y = 0;   // infinite absorbance: nothing through
        } else {
            y = 100.0 * std::pow(10.0, -v);
            if (!std::isfinite(y)) { ++c->notFinite; continue; }   // -Inf, or so negative that %T overflows
        }
        out->x << s.x[i];
        out->y << y;
    }
    out->ordinate = first.ordinate;
    out->meta["converted_from"] = s.ordinate;
    return true;
}

OpenedView openedView(const QList<Spectrum>& all, const QString& path, const QStringList& notes) {
    OpenedView o;
    o.notes = notes;
    if (all.isEmpty()) return o;
    const Spectrum& first = all.first();
    const auto points = [](int n, const QString& name) {
        return QStringLiteral("%1 %2 of %3").arg(n).arg(n == 1 ? QStringLiteral("point") : QStringLiteral("points"), name);
    };
    QStringList from, nonPositiveFrom, nonPositive, notFinite, otherUnit, noPoint;   // recorded per column, by index
    for (int i = 0; i < all.size(); ++i) {
        Spectrum s = all[i];
        if (s.title.isEmpty() && all.size() > 1) s.title = QStringLiteral("spectrum %1").arg(i + 1);   // the same name everywhere
        const QString name = QStringLiteral("%1 (%2)").arg(s.title, unitLabel(s));
        if (i == 0 || unitOf(s) == unitOf(first)) {
            o.shown << s;
            continue;
        }
        Spectrum c;
        Conversion k;
        const bool convertible = first.ordinate != kRaw && inUnitOf(s, first, &c, &k);
        if (convertible) {
            if (k.nonPositive) {
                nonPositive << points(k.nonPositive, s.title);
                if (!nonPositiveFrom.contains(s.ordinate)) nonPositiveFrom << s.ordinate;
            }
            if (k.notFinite) notFinite << points(k.notFinite, s.title);
            o.leftOutPoints += k.nonPositive + k.notFinite;
        }
        if (convertible && !c.isEmpty()) {
            o.shown << c;
            o.converted << s.title;
            if (!from.contains(s.ordinate)) from << s.ordinate;
            continue;
        }
        o.listed << s;
        o.listedNames << name;
        (convertible ? noPoint : otherUnit) << name;   // convertible but empty: every point was left out
    }
    const QString to = unitLabel(first);
    if (!o.converted.isEmpty()) {
        o.notes << (first.ordinate == kAbs
                        ? QStringLiteral("Converted to absorbance (A = 2 − log10 %1): %2.").arg(from.join(QStringLiteral(", ")), o.converted.join(QStringLiteral(", ")))
                        : QStringLiteral("Converted to %1 (%1 = 100·10^−A): %2.").arg(first.ordinate, o.converted.join(QStringLiteral(", "))));
    }
    if (!nonPositive.isEmpty())
        o.notes << QStringLiteral("Left out (%1 ≤ 0 has no absorbance): %2.").arg(nonPositiveFrom.join(QStringLiteral(", ")), nonPositive.join(QStringLiteral(", ")));
    if (!notFinite.isEmpty())
        o.notes << QStringLiteral("Left out (no finite %1): %2.").arg(to, notFinite.join(QStringLiteral(", ")));
    if (!noPoint.isEmpty())
        o.notes << QStringLiteral("Listed, not shown (no point converts to %1): %2.").arg(to, noPoint.join(QStringLiteral(", ")));
    if (!otherUnit.isEmpty())
        o.notes << QStringLiteral("Listed, not shown (one plot has one unit, %1): %2.").arg(to, otherUnit.join(QStringLiteral(", ")));
    const QString file = QFileInfo(path).fileName();
    o.message = o.listed.isEmpty() ? QStringLiteral("Opened %1 spectra from %2.").arg(o.shown.size()).arg(file)
                                   : QStringLiteral("Opened %1 spectra from %2, %3 shown.").arg(all.size()).arg(file).arg(o.shown.size());
    return o;
}

OpenQuestion unitQuestion(const QList<QPair<QString, CsvInfo>>& files) {
    OpenQuestion q;
    QStringList what;
    for (const auto& [file, info] : files) {
        if (info.noUnit.isEmpty()) continue;
        if (q.answers.isEmpty()) q.preselected = info.preselect == kRaw ? 2 : 0;
        q.answers = QStringList{kAbs, kPercentT, kRaw};
        what << (info.noUnit.size() == 1 && info.noUnit.first() == QFileInfo(file).completeBaseName() ? file
                                                                                                     : file + " (" + info.noUnit.join(QStringLiteral(", ")) + ")");
    }
    if (q.answers.isEmpty()) return q;
    q.title = QStringLiteral("Which unit?");
    q.labels = QStringList{QStringLiteral("Absorbance"), QStringLiteral("%T"), QStringLiteral("Raw signal")};
    q.text = QStringLiteral("No unit is given in %1. Read the values as:").arg(what.join(QStringLiteral(", ")));
    return q;
}

OpenQuestion commasQuestion(const QString& fileName, const CsvInfo& info) {
    OpenQuestion q;
    if (!info.commasAsked) return q;
    q.title = QStringLiteral("Decimal commas?");
    q.text = QStringLiteral("%1 starts with \"%2\", which reads two ways.").arg(fileName, info.firstLine);
    q.answers = QStringList{QStringLiteral("decimal"), QStringLiteral("columns")};
    q.labels = QStringList{QStringLiteral("Decimal commas: %1").arg(info.asDecimal), QStringLiteral("Columns: %1").arg(info.asColumns)};
    return q;
}

// ---- JCAMP-DX 4.24 (XYPOINTS, one pair per line: simple and read by every JCAMP reader)
QByteArray toJcamp(const Spectrum& s) {
    QByteArray b;
    auto line = [&b](const QString& l) { b += oneLine(l).toUtf8() + "\r\n"; };
    line("##TITLE=" + (s.title.isEmpty() ? QStringLiteral("UV/Vis spectrum") : s.title));
    line("##JCAMP-DX=4.24");
    line("##DATA TYPE=UV/VIS SPECTRUM");
    line("##ORIGIN=LibreUVVis " LIBREUVVIS_VERSION);
    line("##OWNER=");
    if (s.time.isValid()) {
        line("##LONG DATE=" + s.time.toString("yyyy/MM/dd HH:mm:ss"));
    }
    if (!s.instrument.isEmpty()) line("##SPECTROMETER/DATA SYSTEM=" + s.instrument);
    for (auto it = s.meta.begin(); it != s.meta.end(); ++it) {
        if (it.value().isObject() || it.value().isArray()) continue;
        if (it.value().isNull() || it.value().isUndefined()) continue;
        QString v = it.value().isString() ? it.value().toString() : QString::number(it.value().toDouble(), 'g', 10);
        if (it.value().isBool()) v = it.value().toBool() ? "true" : "false";
        line("##$" + it.key().toUpper() + "=" + v);
    }
    line("##XUNITS=NANOMETERS");
    const bool percent = s.ordinate == kPercentT || s.ordinate == QLatin1String("%R");
    if (s.ordinate != kAbs && s.ordinate != kRaw && !percent) line("##$ORDINATE=" + s.ordinate);   // energy: no JCAMP-DX name
    line(QStringLiteral("##YUNITS=") + (s.ordinate == kAbs ? "ABSORBANCE" : s.ordinate == kPercentT ? "TRANSMITTANCE"
                                        : percent ? "REFLECTANCE" : "ARBITRARY UNITS"));
    line("##XFACTOR=1");
    line(percent ? "##YFACTOR=0.01" : "##YFACTOR=1");   // %T, %R stored as percent: x 0.01 = the fraction JCAMP-DX means
    if (!s.isEmpty()) {
        line("##FIRSTX=" + QString::number(s.x.first(), 'f', 4));
        line("##LASTX=" + QString::number(s.x.last(), 'f', 4));
        double ymin = INFINITY, ymax = -INFINITY;
        for (double v : s.y) if (std::isfinite(v)) { ymin = std::min(ymin, v); ymax = std::max(ymax, v); }
        if (std::isfinite(ymin)) {
            const double f = percent ? 0.01 : 1;   // in the units YUNITS names
            line("##MINY=" + QString::number(ymin * f, 'g', 8));
            line("##MAXY=" + QString::number(ymax * f, 'g', 8));
        }
    }
    line("##NPOINTS=" + QString::number(s.size()));
    line("##XYPOINTS=(XY..XY)");
    for (int i = 0; i < s.size(); ++i)
        line(QString::number(s.x[i], 'f', 4) + ", " +
             (std::isfinite(s.y[i]) ? QString::number(s.y[i], 'g', 8) : QStringLiteral("?")));
    line("##END=");
    return b;
}

bool writeJcamp(const Spectrum& s, const QString& path, QString* error) { return writeFile(path, toJcamp(s), error); }

// ---- Shimadzu .SPC
// Little-endian. Abs, %T, %R files: 0x78-byte header then float32 values:
//   0x00 uint16 1, 0x02 uint16 ordinate (2 Abs, 1 %T, 4 %R, 3 Energy), 0x04 uint16 speed 1-4, 0x06 uint16 5 (slit?),
//   0x0a float32 start nm, 0x0e float32 end nm, 0x12 float32 display scale top, 0x16 float32 scale bottom,
//   0x26.. comment (NUL-terminated), 0x64 "HH:MM\0SS\0MM/DD/YY\0", 0x76 uint16 point count, 0x78 data.
// Energy files: 8 zero bytes inserted at 0x64, so the time is at 0x6c, the count at 0x7e and the data at 0x80.
// Values: Abs in A; %T, %R in percent; Energy in the vendor's units (wire value / 65536 x 100). Seen 2026-12-01.
bool parseShimadzuSpc(const QByteArray& b, Spectrum* out, QString* error) {
    if (b.size() < 0x78) {
        setErr(error, QStringLiteral(".SPC too short (%1 bytes)").arg(b.size()));
        return false;
    }
    const auto* p = reinterpret_cast<const uchar*>(b.constData());
    auto f32 = [p](int off) {
        const quint32 u = qFromLittleEndian<quint32>(p + off);
        float f;
        std::memcpy(&f, &u, 4);
        return double(f);
    };
    const int ordCode = qFromLittleEndian<quint16>(p + 2);
    if (qFromLittleEndian<quint16>(p) != 1 || ordCode < 1 || ordCode > 4) {
        setErr(error, QStringLiteral("not a UV-2101PC .SPC file (unexpected header words)"));
        return false;
    }
    const int shift = ordCode == 3 ? 8 : 0;   // Energy: 8 more header bytes
    if (b.size() < 0x78 + shift) {
        setErr(error, QStringLiteral(".SPC too short (%1 bytes)").arg(b.size()));
        return false;
    }
    const int n = qFromLittleEndian<quint16>(p + 0x76 + shift);
    if (n < 2 || b.size() != 0x78 + shift + 4 * n) {
        setErr(error, QStringLiteral("not a UV-2101PC .SPC file: %1 points in the header, %2 bytes").arg(n).arg(b.size()));
        return false;
    }
    const double start = f32(0x0a), end = f32(0x0e);
    if (!(start > 0 && start < 2000 && end > 0 && end < 2000 && start != end)) {
        setErr(error, QStringLiteral("not a UV-2101PC .SPC file (wavelengths %1, %2)").arg(start).arg(end));
        return false;
    }
    auto cstr = [&b](int off, int max) {
        QByteArray s = b.mid(off, max);
        const int z = s.indexOf('\0');
        if (z >= 0) s.truncate(z);
        return QString::fromLatin1(s);
    };
    Spectrum s;
    s.instrument = QStringLiteral("uv2101pc");
    static const char* ords[] = {"", "%T", "A", "energy", "%R"};
    s.ordinate = ordCode == 2 ? kAbs : ordCode == 1 ? kPercentT : QString::fromLatin1(ords[ordCode]);
    s.title = cstr(0x27, 0x64 - 0x27).trimmed();
    const int tm = 0x64 + shift;
    const QString hm = cstr(tm, 6), ss = cstr(tm + hm.size() + 1, 3);
    const QString date = cstr(tm + hm.size() + 1 + ss.size() + 1, 9);
    QDateTime t = QDateTime::fromString(date + " " + hm + ":" + ss, "MM/dd/yy HH:mm:ss");
    if (t.isValid() && t.date().year() < 1980) t = t.addYears(100);   // two-digit years: 07 -> 2007
    s.time = t;
    s.meta["start_nm"] = start;
    s.meta["end_nm"] = end;
    s.meta["scale_top"] = f32(0x12);
    s.meta["scale_bottom"] = f32(0x16);
    static const char* spd[] = {"", "fast", "medium", "slow", "very slow"};
    const int sp = qFromLittleEndian<quint16>(p + 4);
    if (sp >= 1 && sp <= 4) s.meta["speed"] = QString::fromLatin1(spd[sp]);
    if (ordCode == 4) s.meta["note"] = QStringLiteral("%R (reflectance), in percent");
    if (ordCode == 3) s.meta["note"] = QStringLiteral("Energy, in the instrument's units");
    s.meta["source"] = QStringLiteral("Shimadzu .SPC");
    const int data = 0x78 + shift;
    for (int i = 0; i < n; ++i) {
        s.x.append(start + (end - start) * i / (n - 1));
        s.y.append(f32(data + 4 * i));
    }
    s.meta["step_nm"] = std::abs(end - start) / (n - 1);
    *out = s;
    return true;
}

bool readShimadzuSpc(const QString& path, Spectrum* out, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        setErr(error, QStringLiteral("can't open %1: %2").arg(path, f.errorString()));
        return false;
    }
    if (!parseShimadzuSpc(f.readAll(), out, error)) return false;
    if (out->title.isEmpty()) out->title = QFileInfo(path).completeBaseName();
    return true;
}

static bool isGbcFile(const QString& path) {   // by its first bytes: such files exist without the extension
    QFile f(path);
    return f.open(QIODevice::ReadOnly) && looksLikeGbcUvd(f.read(4));
}

bool isCsvSpectrumFile(const QString& path) {
    const QString ext = QFileInfo(path).suffix().toLower();
    return ext != "spc" && ext != "jdx" && ext != "dx" && ext != "jcamp" && ext != "uvd" && !isGbcFile(path);
}

// By the same kinds as File > Open: a sidecar's data file; the program's own all-spectra sheet as it wrote it (its names,
// its units, nothing asked, nothing left out); a series, single-wavelength table or calibration is refused with its kind
bool readSpectraFile(const QString& path0, const CsvChoices& choices, QList<Spectrum>* out, CsvInfo* info, QString* error) {
    QString path = path0;
    if (isCsvSpectrumFile(path0)) {
        const QString kind = openKind(path0, &path, error);
        if (kind.isEmpty()) return false;
        if (kind == "spectra") {
            if (info) *info = {};
            return readWideCsv(path, out, error);
        }
        if (kind == "series" || kind == "samples" || kind == "calibration") {
            const QString what = kind == "series" ? QStringLiteral("a time series") : kind == "samples" ? QStringLiteral("a table of single-wavelength readings") : QStringLiteral("a calibration");
            return setErr(error, QStringLiteral("%1 is %2, not spectra: open it in the window").arg(QFileInfo(path).fileName(), what)), false;
        }
    }
    if (isCsvSpectrumFile(path)) {
        CsvInfo dummy;
        return readCsvSpectra(path, choices, out, info ? info : &dummy, error);
    }
    if (info) *info = {};
    Spectrum s;
    if (!readSpectrumFile(path, &s, error)) return false;
    *out = {s};
    return true;
}

bool readSpectrumFile(const QString& path, Spectrum* out, QString* error) {
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext == "spc") return readShimadzuSpc(path, out, error);
    if (ext == "jdx" || ext == "dx" || ext == "jcamp") return readJcamp(path, out, error);   // our own JCAMP-DX too
    if (ext == "uvd" || isGbcFile(path)) return readGbcUvd(path, out, error);
    return readCsv(path, out, error);
}

bool saveSpectrumFile(const Spectrum& s, const QString& path, QString* error) {
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext == "jdx" || ext == "dx" || ext == "jcamp") return writeJcamp(s, path, error);
    return writeCsv(s, path, error);
}

}  // namespace uvvis
