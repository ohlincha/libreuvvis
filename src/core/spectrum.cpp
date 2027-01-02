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

bool readCsv(const QString& path, Spectrum* out, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        setErr(error, QStringLiteral("can't open %1: %2").arg(path, f.errorString()));
        return false;
    }
    Spectrum s;
    s.title = QFileInfo(path).completeBaseName();
    bool data = false, percentSaid = true, wavenumbers = false, micrometres = false;
    int headCells = 0;   // the number of column names before the data
    bool tabFile = false, headSeen = false;   // the names are apart by tabs; a header line read
    static const QRegularExpression wn(QStringLiteral("cm-1|cm\\^-1|cm⁻¹|1/cm|wavenumber")),
        um(QStringLiteral("µm|μm|\\(um\\)|\\[um\\]|\\bum\\b|micron|micromet")), ev(QStringLiteral("\\bev\\b|electronvolt"));
    auto unquoted = [](QString v) {
        v = v.trimmed();
        if (v.size() >= 2 && v.startsWith('"') && v.endsWith('"')) v = v.mid(1, v.size() - 2);
        return v;
    };
    for (QString line : decodeText(f.readAll()).split('\n')) {
        const bool tabs = line.trimmed().contains('\t') || (tabFile && line.contains('\t'));   // (an empty last cell leaves only a tab)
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
        const QChar sep = line.contains(';') ? ';' : (tabs ? '\t' : ',');
        const QStringList parts = (sep == '\t' ? cellsLine : line).split(sep);
        if (parts.size() < 2) continue;
        bool okx = false, oky = false;
        QString xs = unquoted(parts[0]), ys = unquoted(parts[1]);
        if (sep != ',') { xs.replace(',', '.'); ys.replace(',', '.'); }   // semicolons or tabs: decimal commas
        const double xv = xs.toDouble(&okx);
        double yv = ys.toDouble(&oky);
        if (!okx) {   // a header line; text after the data (a footer) changes nothing
            if (data) continue;
            bool pct = false;   // a second header line (units) adds to the first, it does not undo it
            const QString o = ordinateOfHeader(ys, &pct);
            if (!headSeen || o != kAbs) s.ordinate = o;
            percentSaid = headSeen ? (percentSaid || pct) : pct;
            const QString h = xs.toLower();
            wavenumbers = wavenumbers || h.contains(wn);
            micrometres = micrometres || h.contains(um);
            tabFile = tabFile || sep == '\t';
            headSeen = true;
            if (h.contains(ev)) return setErr(error, QStringLiteral("%1: the first column is an energy (eV), not a wavelength").arg(QFileInfo(path).fileName())), false;
            headCells = int(parts.size());
            continue;
        }
        // two column names, more numbers: decimal commas with commas between the columns ("400,5,0,25")
        if (sep == ',' && headCells == 2 && parts.size() == 4)   // (a third column of numbers, as a deviation, is ignored as before)
            for (int k = 2; k < parts.size(); ++k)
                if (!parts[k].trimmed().isEmpty())
                    return setErr(error, QStringLiteral("%1: decimal commas with commas between the columns: the columns can't be told apart (save it with semicolons or tabs)")
                                             .arg(QFileInfo(path).fileName())), false;
        data = true;
        if (!oky) yv = NAN;
        s.x.append(xv);
        s.y.append(yv);
    }
    if (s.isEmpty()) {
        setErr(error, QStringLiteral("no data in %1").arg(path));
        return false;
    }
    if (wavenumbers)
        for (double& x : s.x) x = x > 0 ? 1e7 / x : NAN;
    if (micrometres)
        for (double& x : s.x) x *= 1000;
    if ((s.ordinate == kPercentT || s.ordinate == QLatin1String("%R")) && !percentSaid && looksLikeFraction(s.y)) {
        for (double& v : s.y) v *= 100;
        s.meta["unit_note"] = QStringLiteral("read as a fraction, 1 = 100 %: the file does not say percent");
    }
    *out = s;
    return true;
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
