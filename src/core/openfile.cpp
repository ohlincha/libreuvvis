#include "core/openfile.h"

#include "core/datastore.h"
#include "core/gbc.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringDecoder>
#include <algorithm>
#include <cmath>

namespace uvvis {

namespace {
void setErr(QString* e, const QString& t) {
    if (e) *e = t;
}
QString firstLine(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return decodeText(f.read(4096)).section('\n', 0, 0).trimmed();
}
// a table's separator, from its header: semicolons or tabs (a spreadsheet's export), else commas
QChar separatorOf(const QString& header) {   // the one the header has most of ("blank;water" as a name in a comma sheet stays a name)
    const QString h = QString(header).remove(QRegularExpression(QStringLiteral("\"[^\"]*\"")));   // not inside "quoted names"
    const auto semi = h.count(';'), tab = h.count('\t'), comma = h.count(',');
    if (tab > 0 && tab >= semi && tab >= comma) return QChar('\t');
    if (semi > 0 && semi >= comma) return QChar(';');
    return QChar(',');
}
QStringList cellsOf(const QString& line, QChar sep) {
    if (sep == ',') return parseCsvLine(line);
    QStringList c;   // split at sep outside "quotes"
    QString cur;
    bool q = false;
    for (QChar ch : line) {
        if (ch == '"') q = !q;
        if (ch == sep && !q) c << cur, cur.clear();
        else cur += ch;
    }
    c << cur;
    for (QString& v : c) {
        v = v.trimmed();
        if (v.size() >= 2 && v.startsWith('"') && v.endsWith('"')) v = v.mid(1, v.size() - 2).replace("\"\"", "\"");
    }
    return c;
}
double numberOf(QString t, QChar sep, bool* ok) {   // decimal commas beside semicolons or tabs
    t = t.trimmed();
    if (sep != ',') t.replace(',', '.');
    return t.toDouble(ok);
}
}  // namespace

QString decodeText(const QByteArray& b) {
    QString t;
    if (b.startsWith("\xEF\xBB\xBF")) t = QString::fromUtf8(b.mid(3));
    else if (b.startsWith("\xFF\xFE")) t = QStringDecoder(QStringConverter::Utf16LE)(b.mid(2));
    else if (b.startsWith("\xFE\xFF")) t = QStringDecoder(QStringConverter::Utf16BE)(b.mid(2));
    else {
        int zeroEven = 0, zeroOdd = 0;   // UTF-16 without a BOM: ASCII text has a zero byte in every pair
        const int n = int(std::min<qsizetype>(b.size(), 1024)) & ~1;
        for (int i = 0; i < n; i += 2) zeroEven += b[i] == 0, zeroOdd += b[i + 1] == 0;
        if (n >= 4 && zeroOdd > n / 4 && zeroEven == 0) t = QStringDecoder(QStringConverter::Utf16LE)(b);
        else if (n >= 4 && zeroEven > n / 4 && zeroOdd == 0) t = QStringDecoder(QStringConverter::Utf16BE)(b);
        else {
            QStringDecoder utf8(QStringConverter::Utf8);
            t = utf8(b);
            if (utf8.hasError()) t = QString::fromLatin1(b);
        }
    }
    if (t.contains('\r')) t.replace(QLatin1String("\r\n"), QLatin1String("\n")).replace('\r', '\n');
    return t;
}

QString ordinateOfHeader(const QString& name, bool* percentSaid) {
    const QString h = name.toLower();
    static const QRegularExpression tPct(QStringLiteral("(^|[^a-z])t\\s*[(\\[]?\\s*%")), rPct(QStringLiteral("(^|[^a-z])r\\s*[(\\[]?\\s*%"));
    if (percentSaid) *percentSaid = h.contains('%') || h.contains(QLatin1String("percent"));
    const bool absSaid = h.contains(QLatin1String("absorb"));   // "Absorbance (T %)": absorbance, as before
    static const QRegularExpression tBare(QStringLiteral("^t$|[(\\[]\\s*t\\s*[)\\]]"));   // "T", "(T)": transmittance
    if (h.contains(QLatin1String("transm")) || h.contains(QLatin1String("%t")) || (!absSaid && (h.contains(tPct) || h.trimmed().contains(tBare)))) return kPercentT;
    if (h.contains(QLatin1String("reflect")) || h.contains(QLatin1String("%r")) || (!absSaid && h.contains(rPct))) return QStringLiteral("%R");
    if (h.contains(QLatin1String("raw"))) return kRaw;
    if (h.contains(QLatin1String("energy"))) return QStringLiteral("energy");
    return kAbs;
}

bool looksLikeFraction(const QVector<double>& y) {
    double top = 0;
    int above = 0;
    for (double v : y)
        if (std::isfinite(v)) top = std::max(top, v), above += v > 1.5;
    return top < 10 && above <= 0.01 * y.size();
}

QString openKind(const QString& path0, QString* resolved, QString* error) {
    QString path = path0;
    const QFileInfo fi(path0);
    const QString ext = fi.suffix().toLower();
    if (ext == "json") {   // a sidecar: the data file next to it
        QFile f(path0);
        if (!f.open(QIODevice::ReadOnly)) return setErr(error, "can't read " + fi.fileName()), QString();
        const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        if (!o["software"].toString().startsWith("LibreUVVis")) return setErr(error, fi.fileName() + " is not a LibreUVVis file"), QString();
        const QString base = fi.path() + "/" + fi.completeBaseName();
        const QString kind = o["kind"].toString();
        QStringList tries = kind == "series" ? QStringList{base + "_series.csv"} : QStringList{base + ".csv", base + ".jdx"};
        path.clear();
        for (const QString& t : tries)
            if (QFileInfo::exists(t)) {
                path = t;
                break;
            }
        if (path.isEmpty() && kind == "blank")   // the UV-2101PC's blank is the instrument's baseline: no spectrum saved
            return setErr(error, fi.fileName() + " records a blank kept in the instrument; it has no spectrum to show"), QString();
        if (path.isEmpty()) return setErr(error, "the data file of " + fi.fileName() + " is missing"), QString();
    }
    if (resolved) *resolved = path;
    const QString e2 = QFileInfo(path).suffix().toLower();
    if (e2 == "spc" || e2 == "jdx" || e2 == "dx" || e2 == "jcamp" || e2 == "uvd") return "spectrum";
    const QString l = firstLine(path);
    if (l.startsWith("# LibreUVVis")) {
        if (l.contains(" all spectra")) return "spectra";   // DataStore::wideCsv's own marker
        if (l.contains(" time series ")) return "series";
        if (l.contains(" single wavelength samples")) return "samples";
        if (l.contains(" calibration ")) return "calibration";
    }
    // written before the marker: known by the name the program gave it (any other "wavelength_nm,..." is a table of
    // columns, read as every other program's)
    if (l.startsWith("wavelength_nm") && l.size() > 13 && QStringLiteral(",;\t").contains(l.at(13)) &&
        QFileInfo(path).completeBaseName().contains("_all_spectra"))
        return "spectra";
    if (l.startsWith("time_s,")) return "series";   // absorbance against time, saved from the plot
    return "spectrum";   // a spectrum CSV (ours or another program's two columns)
}

bool readJcamp(const QString& path, Spectrum* out, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return setErr(error, "can't open " + path), false;
    Spectrum s;
    s.title = QFileInfo(path).completeBaseName();
    double xf = 1, yf = 1;
    bool wavenumbers = false, micrometres = false, fractionT = false, oldOwn = false, ownFile = false;
    QString ownOrdinate;   // ##$ORDINATE of our own files: an ordinate JCAMP-DX has no name for (energy)
    enum { None, XyPoints, XyData } mode = None;
    double firstX = NAN, lastX = NAN;
    int npoints = 0;
    QVector<QVector<double>> rows;   // XYDATA: x then ys
    for (const QString& raw : decodeText(f.readAll()).split('\n')) {
        const QString line = raw.trimmed();
        if (line.startsWith("##")) {
            const int eq = line.indexOf('=');
            const QString key = line.mid(2, eq - 2).trimmed().toUpper();
            const QString val = line.mid(eq + 1).trimmed();
            mode = None;
            if (key == "TITLE" && !val.isEmpty()) s.title = val;
            else if (key == "ORIGIN") ownFile = val.startsWith("LibreUVVis"), oldOwn = val.startsWith("LibreUVVis 0.") && !val.startsWith("LibreUVVis 0.8") &&
                                               !val.startsWith("LibreUVVis 0.9");   // %T as percent before 0.8.0
            else if (key == "SPECTROMETER/DATA SYSTEM") s.instrument = val;
            else if (key == "LONG DATE") s.time = QDateTime::fromString(val, "yyyy/MM/dd HH:mm:ss");
            else if (key == "XFACTOR") xf = val.toDouble();
            else if (key == "YFACTOR") yf = val.toDouble();
            else if (key == "FIRSTX") firstX = val.toDouble();
            else if (key == "LASTX") lastX = val.toDouble();
            else if (key == "NPOINTS") npoints = val.toInt();
            else if (key == "XUNITS") {
                const QString u = val.toUpper().remove(' ');
                wavenumbers = u.startsWith("1/CM") || u.startsWith("CM-1") || u.startsWith("CM^-1") || u.startsWith("WAVENUMBER");
                micrometres = u.startsWith("MICROM") || u == "UM" || u.startsWith("MICRON") || u == QString(QChar(0x039C)) + QLatin1Char('M');   // (toUpper makes µ a capital Mu)
                if (u == "EV" || u.startsWith("ELECTRONVOLT")) return setErr(error, "the x axis is an energy (eV), not a wavelength"), false;
            }
            else if (key == "YUNITS") {
                const QString u = val.toUpper().remove(' ');   // "% TRANSMITTANCE", "%T"
                const bool reflect = u.startsWith("REFLECT") || u.startsWith("PERCENTREFLECT") || u.startsWith("%R");
                s.ordinate = u.startsWith("TRANSM") || u.startsWith("PERCENTTRANSM") || u.startsWith("%T") ? kPercentT
                             : reflect                                                             ? QStringLiteral("%R")
                             : u.startsWith("ABS")                                                 ? kAbs
                                                                                                   : kRaw;
                // JCAMP-DX transmittance and reflectance are fractions (checked below)
                fractionT = (u.startsWith("TRANSM") || u.startsWith("REFLECT")) && !u.contains('%') && !u.contains("PERCENT");
            }
            else if (key == "XYPOINTS") mode = XyPoints;
            else if (key == "XYDATA") {
                if (!val.contains("X++(Y..Y)")) return setErr(error, "this JCAMP-DX data form is not supported: " + val), false;
                mode = XyData;
            } else if (key == "$ORDINATE") ownOrdinate = val;
            else if (key.startsWith("$") && !key.isEmpty()) s.meta[key.mid(1).toLower()] = val;
            continue;
        }
        const int cm = line.indexOf("$$");   // a comment, also at the end of a data line
        const QString data = (cm >= 0 ? line.left(cm) : line).trimmed();
        if (data.isEmpty()) continue;
        if (mode == XyPoints) {
            const QStringList p = data.split(QRegularExpression("[,;\\s]+"), Qt::SkipEmptyParts);
            for (int k = 0; k + 1 < p.size(); k += 2) {   // one or more x, y pairs per line ("?" for a missing y)
                bool okx = false, oky = false;
                const double x = p[k].toDouble(&okx);
                const double y = p[k + 1].toDouble(&oky);
                if (!okx) break;
                s.x << x * xf;
                s.y << (oky ? y * yf : NAN);
            }
        } else if (mode == XyData) {
            // AFFN: numbers apart by spaces, commas or their signs ("400-0.1-0.2"), "?" for a missing value, exponents
            // with a sign ("1.5E-03": SQZ has no signs, so this can't be a compressed value)
            static const QRegularExpression affn(QStringLiteral("[+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][+-]\\d+)?|\\?"));
            if (QString(data).remove(affn).contains(QRegularExpression("[@A-Za-z%]")))   // SQZ/DIF/DUP compression
                return setErr(error, "compressed JCAMP-DX data is not supported"), false;
            QVector<double> r;
            for (auto it = affn.globalMatch(data); it.hasNext();) {
                const QString v = it.next().captured();
                r << (v == "?" ? NAN : v.toDouble());
            }
            if (r.size() >= 2) rows << r;
        }
    }
    if (!rows.isEmpty()) {   // X++(Y..Y): x of the first y on each line; the step from FIRSTX/LASTX/NPOINTS
        const double dx = npoints > 1 && std::isfinite(firstX) && std::isfinite(lastX) ? (lastX - firstX) / (npoints - 1) : NAN;
        if (!std::isfinite(dx)) return setErr(error, "JCAMP-DX without FIRSTX, LASTX and NPOINTS"), false;
        for (const auto& r : rows)
            for (int k = 1; k < r.size(); ++k) {
                const double x = r[0] * xf + (k - 1) * dx;
                if (!s.x.isEmpty() && (x - s.x.last()) * (dx > 0 ? 1 : -1) < 0.5 * std::abs(dx)) continue;   // a check value repeating the last point
                s.x << x;
                s.y << r[k] * yf;
            }
    }
    if (s.isEmpty()) return setErr(error, "no data in " + QFileInfo(path).fileName()), false;
    // Some programs write percent under this name. A fraction never comes near 10, and exceeds 1.5 only at a noisy point.
    double top = 0;
    int above = 0;
    for (double v : s.y)
        if (std::isfinite(v)) top = std::max(top, v), above += v > 1.5;
    // as the standard has it; LibreUVVis before 0.8.0 wrote percent, since then always the fraction
    if (fractionT && !oldOwn && (ownFile || (top < 10 && above <= 0.01 * s.y.size()))) {
        for (double& v : s.y) v *= 100;
        if (!ownFile) s.meta["unit_note"] = QStringLiteral("read as a fraction, 1 = 100 %T: the file does not say percent");
    }
    if (micrometres)
        for (double& x : s.x) x *= 1000;
    if (wavenumbers)
        for (double& x : s.x) x = x > 0 ? 1e7 / x : NAN;
    if (ownFile && !ownOrdinate.isEmpty() && s.ordinate == kRaw) s.ordinate = ownOrdinate;
    if (!ownFile && s.x.size() > 1 && s.x.first() > s.x.last()) {   // ascending wavelength (our own: as measured, as saved)
        std::reverse(s.x.begin(), s.x.end());
        std::reverse(s.y.begin(), s.y.end());
    }
    *out = s;
    return true;
}

bool readWideCsv(const QString& path, QList<Spectrum>* out, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return setErr(error, "can't open " + path), false;
    QStringList lines = decodeText(f.readAll()).split('\n');
    lines.removeIf([](const QString& l) { return l.trimmed().isEmpty() || l.startsWith('#'); });   // (the marker line)
    if (lines.isEmpty()) return setErr(error, "empty file"), false;
    const QChar sep = separatorOf(lines[0]);
    const QStringList head = cellsOf(lines[0].trimmed(), sep);
    QList<Spectrum> v;
    static const QRegularExpression unitMark(QStringLiteral(" \\((A|%T|%R|raw|energy)\\)$"));   // DataStore::wideCsv
    for (int k = 1; k < head.size(); ++k) {
        Spectrum s;
        s.title = head[k];
        s.ordinate = kAbs;
        const QRegularExpressionMatch m = unitMark.match(s.title);
        if (m.hasMatch()) s.ordinate = m.captured(1), s.title.chop(m.capturedLength());
        v << s;
    }
    for (int i = 1; i < lines.size(); ++i) {
        const QStringList c = cellsOf(lines[i].trimmed(), sep);
        bool ok = false;
        const double x = numberOf(c.value(0), sep, &ok);
        if (!ok) continue;
        for (int k = 0; k < v.size(); ++k) {
            bool oy = false;
            const double y = numberOf(c.value(k + 1), sep, &oy);
            if (!oy) continue;   // this spectrum has no point here
            v[k].x << x;
            v[k].y << y;
        }
    }
    QList<Spectrum> keep;
    for (const Spectrum& s : v)
        if (!s.isEmpty()) keep << s;
    if (keep.isEmpty()) return setErr(error, "no spectra in " + QFileInfo(path).fileName()), false;
    *out = keep;
    return true;
}

QString OwnCsv::value(const QString& key) const {
    for (const QString& h : header)
        for (const QString& part : h.split(QRegularExpression(",\\s*(?=[a-z_0-9]+:)"))) {
            const int c = part.indexOf(':');
            if (c > 0 && part.left(c).trimmed() == key) return part.mid(c + 1).trimmed();
        }
    return {};
}

bool readOwnCsv(const QString& path, OwnCsv* out, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return setErr(error, "can't open " + path), false;
    OwnCsv o;
    for (const QString& l0 : decodeText(f.readAll()).split('\n')) {
        const QString l = l0.trimmed();
        if (l.isEmpty()) continue;
        if (l.startsWith('#') && o.columns.isEmpty()) o.header << l.mid(1).trimmed();   // after the names: data ("#1_001")
        else if (o.columns.isEmpty()) o.columns = parseCsvLine(l);
        else o.rows << parseCsvLine(l);
    }
    if (o.columns.isEmpty()) return setErr(error, "no table in " + QFileInfo(path).fileName()), false;
    *out = o;
    return true;
}

}  // namespace uvvis
