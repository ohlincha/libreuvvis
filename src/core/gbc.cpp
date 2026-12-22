#include "core/gbc.h"

#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QStringList>
#include <QtEndian>
#include <cmath>
#include <cstring>

namespace uvvis {

namespace {

constexpr int kHeader = 0x200;                    // the points start here
constexpr qint64 kMaxFile = 16 * 1024 * 1024;     // the largest file seen is 28 kB
constexpr int kMaxText = 4096;                    // of a text section (seen: up to 1024 bytes)
constexpr double kScale = 16777216.0;             // 2^24: the values are fixed point

void setErr(QString* e, const QString& t) {
    if (e) *e = t;
}

// Latin-1 text on one line, without control characters (it goes into comment lines of the exported files)
QString oneLine(QString s) {
    for (QChar& c : s)
        if (c.unicode() < 0x20 || (c.unicode() >= 0x7f && c.unicode() < 0xa0)) c = QLatin1Char(' ');
    return s.simplified();
}
QString oneLine(const QByteArray& b) { return oneLine(QString::fromLatin1(b)); }

// 12/22/26 or 12.22.26 (always month first here; the text section uses the PC's own order)
QDateTime timeOf(const QByteArray& date, const QByteArray& time) {
    const QRegularExpressionMatch d = QRegularExpression(QStringLiteral("^(\\d{1,2})[/.-](\\d{1,2})[/.-](\\d{2})$")).match(oneLine(date));
    const QTime t = QTime::fromString(oneLine(time), QStringLiteral("HH:mm:ss"));
    if (!d.hasMatch() || !t.isValid()) return {};
    const int yy = d.captured(3).toInt();
    const QDate day(yy < 80 ? 2000 + yy : 1900 + yy, d.captured(1).toInt(), d.captured(2).toInt());
    return day.isValid() ? QDateTime(day, t) : QDateTime();
}

}  // namespace

bool looksLikeGbcUvd(const QByteArray& head) { return head.startsWith(QByteArray("WU\x96\x00", 4)); }

bool parseGbcUvd(const QByteArray& b, const QString& name, Spectrum* out, QString* error) {
    const auto fail = [&](const QString& what) { return setErr(error, name + QLatin1Char(' ') + what), false; };
    if (b.isEmpty()) return fail(QStringLiteral("is empty"));
    if (b.size() > kMaxFile) return fail(QStringLiteral("is too large for a GBC spectrum"));   // offsets fit an int below
    if (!looksLikeGbcUvd(b)) {
        // exported numbers saved under this name: one value a line, no wavelengths
        const QList<QByteArray> l = b.left(kMaxText).trimmed().split('\n');
        bool a = false, c = false;
        l.value(0).trimmed().toDouble(&a);
        l.value(1).trimmed().toDouble(&c);
        if (a && c) return fail(QStringLiteral("holds a list of numbers without wavelengths, not a spectrum. Open the spectrum it was exported from"));
        return fail(QStringLiteral("is not a GBC spectrum"));
    }
    if (b.size() < kHeader) return fail(QStringLiteral("is cut short: only %1 bytes").arg(b.size()));

    const auto* p = reinterpret_cast<const uchar*>(b.constData());
    const auto u32 = [p](int off) { return qint64(qFromLittleEndian<quint32>(p + off)); };
    const auto f64 = [p](int off) {
        const quint64 u = qFromLittleEndian<quint64>(p + off);
        double d;
        std::memcpy(&d, &u, 8);
        return d;
    };
    const auto cstr = [&b](int off, int max) {
        const QByteArray s = b.mid(off, max);
        const int z = int(s.indexOf('\0'));
        return z >= 0 ? s.left(z) : s;
    };

    // the sections after the points: sample text, date and settings as text, all settings, peak table.
    // Everything is checked against the file's size before anything is allocated.
    const qint64 n = u32(0x136);
    qint64 off[4], len[4], at = kHeader + 4 * n;
    for (int i = 0; i < 4; ++i) {
        off[i] = u32(0x142 + 8 * i);
        len[i] = u32(0x146 + 8 * i);
        if (off[i] != at) return fail(QStringLiteral("is damaged: its table of contents does not fit its contents"));
        at += len[i];
    }
    if (at > b.size()) return fail(QStringLiteral("is cut short: %1 of %2 bytes").arg(b.size()).arg(at));
    if (at < b.size()) return fail(QStringLiteral("is damaged: %1 bytes too many").arg(b.size() - at));

    const QString xUnit = oneLine(cstr(0xfa, 0x14));
    if (xUnit != QLatin1String("nm"))
        return fail(xUnit.startsWith(QLatin1String("Cels")) ? QStringLiteral("is a temperature curve, not a spectrum")
                                                            : QStringLiteral("has no wavelength axis (its unit: \"%1\")").arg(xUnit));
    const double first = f64(0x06), last = f64(0x0e), step = f64(0x16);
    if (n < 2 || !std::isfinite(first) || !std::isfinite(last) || !std::isfinite(step) || first < 50 || last > 10000 ||
        first >= last || step < 0.001 || std::abs(first + step * double(n - 1) - last) > 0.02 * step)
        return fail(QStringLiteral("is damaged: its wavelengths do not fit its number of points"));

    QMap<QString, QString> set;   // KEY=value
    const QList<QByteArray> setLines = b.mid(int(off[2]), int(std::min<qint64>(len[2], kMaxText))).split('\n');
    for (const QByteArray& l : setLines) {
        const int eq = int(l.indexOf('='));
        if (eq > 0) set.insert(oneLine(l.left(eq)), oneLine(l.mid(eq + 1)));
    }
    QMap<QString, QString> txt;   // Name: value
    QStringList changes;          // what the program did to the data afterwards
    const QList<QByteArray> txtLines = b.mid(int(off[1]), int(std::min<qint64>(len[1], kMaxText))).split('\n');
    for (const QByteArray& l0 : txtLines) {
        const QString l = oneLine(l0);
        const int c = int(l.indexOf(QLatin1String(": ")));
        if (l.isEmpty() || l.startsWith(QLatin1String("Date:")) || l.startsWith(QLatin1String("DBUV"))) continue;
        if (c > 0) txt.insert(l.left(c), l.mid(c + 2));
        else if (!QRegularExpression(QStringLiteral("^\\d\\d.\\d\\d.\\d\\d \\d\\d:\\d\\d:\\d\\d ")).match(l).hasMatch()) changes << l;
    }

    Spectrum s;
    s.instrument = QStringLiteral("gbc9xx");
    s.title = oneLine(b.mid(int(off[0]), int(std::min<qint64>(len[0], 200))));
    s.time = timeOf(cstr(0x76, 9), cstr(0x7f, 9));
    const QString yUnit = oneLine(cstr(0x10e, 0x14));
    double scale = 1 / kScale;
    if (yUnit == QLatin1String("Abs")) {
        s.ordinate = kAbs;
        s.meta["quantity"] = QStringLiteral("absorbance");
    }
    else if (yUnit == QLatin1String("T")) {   // a fraction
        s.ordinate = kPercentT;
        s.meta["quantity"] = QStringLiteral("transmittance");
        scale *= 100;
    } else if (yUnit == QLatin1String("%T")) {   // held as %T / 25 (100 % is 4.0), checked against the recorded signal
        s.ordinate = kPercentT;
        s.meta["quantity"] = QStringLiteral("transmittance");
        scale *= 25;
    } else {
        s.ordinate = kRaw;
        s.meta["unit"] = yUnit.isEmpty() ? QStringLiteral("unknown unit") : yUnit;
    }
    s.x.reserve(int(n));
    s.y.reserve(int(n));
    for (int i = 0; i < int(n); ++i) {
        s.x.append(first + step * i);
        s.y.append(qFromLittleEndian<qint32>(p + kHeader + 4 * i) * scale);
    }
    s.meta["start_nm"] = first;
    s.meta["end_nm"] = last;
    s.meta["step_nm"] = step;
    const auto number = [&](const char* key, const QString& value) {
        bool ok = false;
        const double v = value.toDouble(&ok);
        if (ok && std::isfinite(v) && v > 0) s.meta[QLatin1String(key)] = v;
    };
    number("slit_nm", set.contains("SLIT") ? set["SLIT"] : txt.value("SlitWidth"));
    number("speed_nm_min", set.contains("SPEED") ? set["SPEED"] : txt.value("ScanSpeed"));
    number("lamp_change_nm", set.value("D2W"));
    if (txt.value("Measuring mode") == QLatin1String("BKG")) s.meta["measured"] = QStringLiteral("baseline");
    if (!changes.isEmpty()) s.meta["processing"] = changes.join(QStringLiteral("; "));
    s.meta["source"] = QStringLiteral("GBC .UVD");
    *out = s;
    return true;
}

bool readGbcUvd(const QString& path, Spectrum* out, QString* error) {
    const QString name = QFileInfo(path).fileName();
    QFile f(path);
    if (!QFileInfo(path).isFile() || !f.open(QIODevice::ReadOnly)) return setErr(error, "can't open " + name), false;
    if (f.size() > kMaxFile) return setErr(error, name + " is too large for a GBC spectrum"), false;
    if (!parseGbcUvd(f.read(kMaxFile), name, out, error)) return false;
    if (out->title.isEmpty()) out->title = oneLine(QFileInfo(path).completeBaseName());
    if (out->title.isEmpty()) out->title = oneLine(name);   // ".UVD", saved without a name
    return true;
}

}  // namespace uvvis
