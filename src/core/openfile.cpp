#include "core/openfile.h"

#include "core/datastore.h"
#include "core/gbc.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace uvvis {

namespace {
void setErr(QString* e, const QString& t) {
    if (e) *e = t;
}
QByteArray firstLine(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readLine(4096).trimmed();
}
}  // namespace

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
    const QByteArray l = firstLine(path);
    if (l.startsWith("# LibreUVVis")) {
        if (l.contains(" time series ")) return "series";
        if (l.contains(" single wavelength samples")) return "samples";
        if (l.contains(" calibration ")) return "calibration";
    }
    if (l.startsWith("wavelength_nm,") &&
        (parseCsvLine(QString::fromUtf8(l)).size() > 2 || QFileInfo(path).completeBaseName().contains("_all_spectra")))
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
    enum { None, XyPoints, XyData } mode = None;
    double firstX = NAN, lastX = NAN;
    int npoints = 0;
    QVector<QVector<double>> rows;   // XYDATA: x then ys
    for (QByteArray raw : f.readAll().split('\n')) {
        const QString line = QString::fromUtf8(raw.trimmed());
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
                wavenumbers = val.toUpper().startsWith("1/CM");
                micrometres = val.toUpper().startsWith("MICROM");
            }
            else if (key == "YUNITS") {
                const QString u = val.toUpper().remove(' ');   // "% TRANSMITTANCE", "%T"
                s.ordinate = u.startsWith("TRANSM") || u.startsWith("PERCENTTRANSM") || u.startsWith("%T") ? kPercentT : u.startsWith("ABS") ? kAbs : kRaw;
                fractionT = u.startsWith("TRANSM") && !u.contains('%') && !u.contains("PERCENT");   // JCAMP-DX transmittance is a fraction (checked below)
            }
            else if (key == "XYPOINTS") mode = XyPoints;
            else if (key == "XYDATA") {
                if (!val.contains("X++(Y..Y)")) return setErr(error, "this JCAMP-DX data form is not supported: " + val), false;
                mode = XyData;
            } else if (key.startsWith("$") && !key.isEmpty()) s.meta[key.mid(1).toLower()] = val;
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
            if (data.contains(QRegularExpression("[@A-Za-z%]")))   // SQZ/DIF/DUP compression
                return setErr(error, "compressed JCAMP-DX data is not supported"), false;
            const QStringList p = data.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
            QVector<double> r;
            for (const QString& v : p) r << v.toDouble();
            if (r.size() >= 2) rows << r;
        }
    }
    if (!rows.isEmpty()) {   // X++(Y..Y): x of the first y on each line; the step from FIRSTX/LASTX/NPOINTS
        const double dx = npoints > 1 && std::isfinite(firstX) && std::isfinite(lastX) ? (lastX - firstX) / (npoints - 1) : NAN;
        if (!std::isfinite(dx)) return setErr(error, "JCAMP-DX without FIRSTX, LASTX and NPOINTS"), false;
        for (const auto& r : rows)
            for (int k = 1; k < r.size(); ++k) {
                s.x << (r[0] * xf + (k - 1) * dx);
                s.y << r[k] * yf;
            }
    }
    if (s.isEmpty()) return setErr(error, "no data in " + QFileInfo(path).fileName()), false;
    // Some programs write percent under this name. A fraction never comes near 10, and exceeds 1.5 only at a noisy point.
    double top = 0;
    int above = 0;
    for (double v : s.y)
        if (std::isfinite(v)) top = std::max(top, v), above += v > 1.5;
    if (fractionT && !oldOwn && top < 10 && above <= 0.01 * s.y.size()) {   // as the standard has it; LibreUVVis before 0.8.0 wrote percent
        for (double& v : s.y) v *= 100;
        if (!ownFile) s.meta["unit_note"] = QStringLiteral("read as a fraction, 1 = 100 %T: the file does not say percent");
    }
    if (micrometres)
        for (double& x : s.x) x *= 1000;
    if (wavenumbers)
        for (double& x : s.x) x = x > 0 ? 1e7 / x : NAN;
    if (s.x.size() > 1 && s.x.first() > s.x.last()) {   // ascending wavelength
        std::reverse(s.x.begin(), s.x.end());
        std::reverse(s.y.begin(), s.y.end());
    }
    *out = s;
    return true;
}

bool readWideCsv(const QString& path, QList<Spectrum>* out, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return setErr(error, "can't open " + path), false;
    const QStringList lines = QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
    if (lines.isEmpty()) return setErr(error, "empty file"), false;
    const QStringList head = parseCsvLine(lines[0].trimmed());
    QList<Spectrum> v;
    for (int k = 1; k < head.size(); ++k) {
        Spectrum s;
        s.title = head[k];
        s.ordinate = kAbs;
        v << s;
    }
    for (int i = 1; i < lines.size(); ++i) {
        const QStringList c = parseCsvLine(lines[i].trimmed());
        bool ok = false;
        const double x = c.value(0).toDouble(&ok);
        if (!ok) continue;
        for (int k = 0; k < v.size(); ++k) {
            bool oy = false;
            const double y = c.value(k + 1).toDouble(&oy);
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
    for (const QString& l0 : QString::fromUtf8(f.readAll()).split('\n')) {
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
