#include "core/datastore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTextStream>
#include <algorithm>
#include <cmath>
#include <map>

namespace uvvis {

QString sanitizeSampleName(const QString& name) {
    QString s = name.trimmed();
    s.replace(QRegularExpression(QStringLiteral("[\\\\/:]")), QStringLiteral("-"));
    s.replace(QRegularExpression(QStringLiteral("[*?\"<>|\\x00-\\x1f]")), QString());
    s.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral("_"));
    while (s.startsWith('.') || s.startsWith('-')) s.remove(0, 1);
    while (s.endsWith('.')) s.chop(1);
    if (s.size() > 80) s = s.left(80);
    // Windows reserved device names
    static const QRegularExpression reserved(QStringLiteral("^(con|prn|aux|nul|com[0-9]|lpt[0-9])$"),
                                             QRegularExpression::CaseInsensitiveOption);
    if (reserved.match(s).hasMatch()) s += '_';
    return s.isEmpty() ? QStringLiteral("sample") : s;
}

QString operatorFolderName(const QString& operatorName) {
    const QString d = operatorName.normalized(QString::NormalizationForm_KD);
    QString out;
    bool dash = false;
    for (const QChar c : d) {
        if (c.unicode() < 128 && c.isLetterOrNumber()) {
            if (dash && !out.isEmpty()) out += '-';
            out += c.toLower();
            dash = false;
        } else if (c.isSpace() || c == '-' || c == '_' || c == '.' || c == '\'') {
            dash = true;
        }   // combining marks and other symbols are dropped
    }
    return out.isEmpty() ? QStringLiteral("guest") : out;
}

bool largestValue(const Spectrum& s, double* nm, double* value) {
    int best = -1;
    for (int i = 0; i < s.size(); ++i)
        if (std::isfinite(s.y[i]) && (best < 0 || s.y[i] > s.y[best])) best = i;
    if (nm) *nm = best < 0 ? NAN : s.x[best];
    if (value) *value = best < 0 ? NAN : s.y[best];
    return best >= 0;
}

bool lambdaMax(const Spectrum& s, double* nm, double* value) {
    if (nm) *nm = NAN;
    if (value) *value = NAN;
    QVector<double> x, y;
    for (int i = 0; i < s.size(); ++i)
        if (std::isfinite(s.y[i])) x << s.x[i], y << s.y[i];
    const int n = y.size();
    if (n < 7) return false;
    // Point-to-point scatter from the second differences (robust: median), as a standard deviation.
    QVector<double> d2;
    for (int i = 1; i + 1 < n; ++i) d2 << std::abs(y[i - 1] - 2 * y[i] + y[i + 1]);
    std::nth_element(d2.begin(), d2.begin() + d2.size() / 2, d2.end());
    const double sigma = 1.4826 * d2[d2.size() / 2] / std::sqrt(6.0);
    // Prominence of each point: its height above the higher of the lowest values on either side.
    QVector<double> left(n), right(n);
    left[0] = y[0];
    for (int i = 1; i < n; ++i) left[i] = std::min(left[i - 1], y[i]);
    right[n - 1] = y[n - 1];
    for (int i = n - 2; i >= 0; --i) right[i] = std::min(right[i + 1], y[i]);
    const int edge = std::max(2, n / 100);   // a maximum at the window edge is not a band
    int best = -1;
    double prom = 0;
    for (int i = edge; i < n - edge; ++i) {
        const double p = y[i] - std::max(left[i - 1], right[i + 1]);
        if (p > prom) prom = p, best = i;
    }
    if (best < 0 || prom < std::max(kBandNoiseRatio * sigma, kBandMinHeight)) return false;
    if (nm) *nm = x[best];
    if (value) *value = y[best];
    return true;
}

double valueAt(const Spectrum& s, double nm) {
    for (int i = 0; i < s.size(); ++i)   // a measured point, whatever its neighbours are
        if (std::abs(s.x[i] - nm) < 1e-9) return s.y[i];
    for (int i = 0; i + 1 < s.size(); ++i) {
        const double a = s.x[i], b = s.x[i + 1];
        if ((nm - a) * (nm - b) <= 0) {
            if (a == b) return s.y[i];
            const double t = (nm - a) / (b - a);
            return s.y[i] + t * (s.y[i + 1] - s.y[i]);
        }
    }
    return NAN;
}

// ---------------------------------------------------------------- DataStore

DataStore::DataStore(const QString& root) : m_root(root.isEmpty() ? defaultRoot() : root) {}

QString DataStore::defaultRoot() { return QDir::homePath() + QStringLiteral("/LibreUVVis"); }

QString DataStore::dayDir(const QDate& day) const { return m_root + '/' + day.toString(QStringLiteral("yyyy-MM-dd")); }

static bool isDayName(const QString& s) {
    static const QRegularExpression re(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$"));
    return re.match(s).hasMatch();
}

QString DataStore::folderName(const QString& operatorName) const {
    QString f = m_folders.value(operatorName);
    if (f.isEmpty()) f = operatorFolderName(operatorName);
    if (f == "logs" || f == "methods" || f.startsWith("methods-") || isDayName(f)) f += "_";   // program folders, old day folders
    return f;
}

QString DataStore::userFolder(const QString& operatorName) const { return m_root + '/' + folderName(operatorName); }

QString DataStore::folder(const QDate& day, const QString& operatorName) const {
    return userFolder(operatorName) + '/' + day.toString(QStringLiteral("yyyy-MM-dd"));
}

QString DataStore::legacyFolder(const QDate& day, const QString& operatorName) const {
    return dayDir(day) + '/' + operatorFolderName(operatorName);
}

QString DataStore::numbered(const QString& name, int n) {
    return name + '_' + QStringLiteral("%1").arg(n, 3, 10, QChar('0'));
}

int DataStore::nextNumber(const QString& dir, const QString& name) {
    const QRegularExpression re(QStringLiteral("^%1_(\\d{3,})(?:[._].*)?$").arg(QRegularExpression::escape(name)),
                                QRegularExpression::CaseInsensitiveOption);
    int hi = 0;
    const QStringList files = QDir(dir).entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& f : files) {
        const auto m = re.match(f);
        if (m.hasMatch()) hi = std::max(hi, m.captured(1).toInt());
    }
    return hi + 1;
}

static bool anyExists(const QString& base, const QStringList& exts) {
    for (const QString& e : exts)
        if (QFileInfo::exists(base + e)) return true;
    return false;
}

bool DataStore::reserve(const QString& dir, const QString& name0, const QString& suffix, Saved* out, QString* error) {
    if (!QDir().mkpath(dir)) {
        if (error) *error = "can't create the folder " + dir;
        return false;
    }
    const QString name = sanitizeSampleName(name0);
    int n = nextNumber(dir, name);
    QString base;
    for (;; ++n) {
        base = dir + '/' + numbered(name, n);
        if (!anyExists(base, {".csv", ".jdx", ".json", suffix})) break;
    }
    QFile f(base + suffix);
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        if (error) *error = "can't create " + f.fileName() + ": " + f.errorString();
        return false;
    }
    f.close();
    out->base = base;
    out->name = numbered(name, n);
    out->number = n;
    out->files = QStringList{base + suffix};
    return true;
}

bool DataStore::saveMeasurement(const QString& dir, const QString& name0, const Spectrum& s0, QJsonObject sidecar,
                                Saved* out, QString* error, bool writeData) {
    if (!QDir().mkpath(dir)) {
        if (error) *error = "can't create the folder " + dir;
        return false;
    }
    const QString name = sanitizeSampleName(name0);
    int n = nextNumber(dir, name);
    QString base;
    // claim the number with the sidecar (created exclusively: two programs can't both get it)
    for (int tries = 0;; ++n, ++tries) {
        base = dir + '/' + numbered(name, n);
        if (anyExists(base, {".csv", ".jdx", ".json"})) continue;
        QFile probe(base + ".json");
        if (probe.open(QIODevice::WriteOnly | QIODevice::NewOnly)) break;
        if (tries > 1000) {
            if (error) *error = "can't create " + probe.fileName() + ": " + probe.errorString();
            return false;
        }
    }
    Spectrum s = s0;
    s.title = numbered(name, n);
    QStringList files;
    if (writeData && !s.isEmpty()) {
        QString e;
        if (!writeCsv(s, base + ".csv", &e) || !writeJcamp(s, base + ".jdx", &e)) {
            if (error) *error = e;
            return false;
        }
        files << base + ".csv" << base + ".jdx";
    }
    files << base + ".json";
    QJsonArray fa;
    for (const QString& f : files) fa.append(QFileInfo(f).fileName());
    sidecar["name"] = s.title;
    sidecar["files"] = fa;
    QFile j(base + ".json");
    if (!j.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = "can't write " + j.fileName() + ": " + j.errorString();
        return false;
    }
    j.write(QJsonDocument(sidecar).toJson());
    j.close();
    if (out) {
        out->base = base;
        out->name = s.title;
        out->number = n;
        out->files = files;
    }
    return true;
}

// ---------------------------------------------------------------- CSV and the log

QString csvField(const QString& s0) {
    QString s = s0;
    s.replace('\r', ' ').replace('\n', ' ');   // one row per line: readers split lines first
    if (s.contains(',') || s.contains('"')) {
        QString q = s;
        q.replace('"', QStringLiteral("\"\""));
        return '"' + q + '"';
    }
    return s;
}

QStringList parseCsvLine(const QString& line) {
    QStringList out;
    QString cur;
    bool quoted = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar c = line[i];
        if (quoted) {
            if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') { cur += '"'; ++i; }
            else if (c == '"') quoted = false;
            else cur += c;
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            out << cur;
            cur.clear();
        } else {
            cur += c;
        }
    }
    out << cur;
    return out;
}

QStringList DataStore::logColumns() {
    return {"time", "name", "kind", "file", "operator", "instrument", "nickname", "start_nm", "end_nm", "step_nm",
            "lambda_max_nm", "a_max", "blank", "blank_time", "values", "note"};
}

static QString cell(const QJsonValue& v) {
    if (v.isDouble()) return QString::number(v.toDouble(), 'g', 8);
    if (v.isBool()) return v.toBool() ? "true" : "false";
    return v.toString();
}

bool DataStore::appendLog(const QString& dir, const QJsonObject& row, QString* error) {
    if (!QDir().mkpath(dir)) {
        if (error) *error = "can't create the folder " + dir;
        return false;
    }
    QFile f(dir + "/log.csv");
    const bool fresh = !f.exists() || f.size() == 0;
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) {
        if (error) *error = "can't write " + f.fileName() + ": " + f.errorString();
        return false;
    }
    QStringList cols = logColumns(), cells;
    if (fresh) f.write(cols.join(',').toUtf8() + "\n");
    for (const QString& c : cols) cells << csvField(cell(row.value(c)));
    f.write(cells.join(',').toUtf8() + "\n");
    return true;
}

QList<QJsonObject> DataStore::readLog(const QString& dir) {
    QList<QJsonObject> rows;
    QFile f(dir + "/log.csv");
    if (!f.open(QIODevice::ReadOnly)) return rows;
    QTextStream ts(&f);
    ts.setEncoding(QStringConverter::Utf8);
    QStringList header;
    while (!ts.atEnd()) {
        const QString line = ts.readLine();
        if (line.trimmed().isEmpty()) continue;
        const QStringList c = parseCsvLine(line);
        if (header.isEmpty()) {
            header = c;
            continue;
        }
        QJsonObject o;
        for (int i = 0; i < header.size() && i < c.size(); ++i) {
            bool num = false;
            const double d = c[i].toDouble(&num);
            const bool numeric = num && header[i] != "name" && header[i] != "file" && header[i] != "note" &&
                                 header[i] != "blank" && header[i] != "values";
            o[header[i]] = numeric ? QJsonValue(d) : QJsonValue(c[i]);
        }
        o["folder"] = dir;
        rows << o;
    }
    return rows;
}

QList<QJsonObject> DataStore::dayLog(const QDate& day, const QString& operatorName) const {
    QList<QJsonObject> rows;
    if (!operatorName.isEmpty()) {
        rows = readLog(folder(day, operatorName));
        if (legacyFolder(day, operatorName) != folder(day, operatorName)) rows += readLog(legacyFolder(day, operatorName));
    } else {
        const QString date = day.toString(QStringLiteral("yyyy-MM-dd"));
        const QDir r(m_root);
        for (const QString& sub : r.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
            if (sub != "logs" && !isDayName(sub)) rows += readLog(r.filePath(sub + '/' + date));
        const QDir d(dayDir(day));
        for (const QString& sub : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
            rows += readLog(d.filePath(sub));
    }
    std::stable_sort(rows.begin(), rows.end(), [](const QJsonObject& a, const QJsonObject& b) {
        return a["time"].toString() < b["time"].toString();
    });
    std::reverse(rows.begin(), rows.end());
    return rows;
}

QByteArray DataStore::wideCsv(const QList<Spectrum>& spectra, const QStringList& names) {
    // wavelengths rounded to 0.001 nm as keys
    std::map<qint64, QVector<double>> rows;
    for (int k = 0; k < spectra.size(); ++k)
        for (int i = 0; i < spectra[k].size(); ++i) {
            auto& r = rows[qint64(std::llround(spectra[k].x[i] * 1000))];
            if (r.isEmpty()) r = QVector<double>(spectra.size(), NAN);
            r[k] = spectra[k].y[i];
        }
    QByteArray out = "# LibreUVVis " LIBREUVVIS_VERSION " all spectra\nwavelength_nm";   // the marker: openKind
    static const QRegularExpression marked(QStringLiteral(" \\((A|%T|%R|raw|energy)\\)$"));
    for (int k = 0; k < names.size(); ++k) {   // a unit other than A is marked after the name: "name (%T)"
        const QString ord = k < spectra.size() ? spectra[k].ordinate : kAbs;
        const bool mark = ord != kAbs || names[k].contains(marked);   // a name that ends like a mark keeps its own
        out += ',' + csvField(mark ? names[k] + " (" + ord + ")" : names[k]).toUtf8();
    }
    out += '\n';
    for (const auto& [key, vals] : rows) {
        out += QByteArray::number(key / 1000.0, 'g', 10);
        for (double v : vals) {
            out += ',';
            if (std::isfinite(v)) out += QByteArray::number(v, 'g', 7);
        }
        out += '\n';
    }
    return out;
}

bool DataStore::exportDay(const QDate& day, const QString& operatorName, QString* path, int* columns,
                          QString* error) const {
    const QString dir = folder(day, operatorName);
    QList<Spectrum> spectra;
    QStringList names;
    for (const QString& from : {legacyFolder(day, operatorName), dir})
        for (const QJsonObject& r : readLog(from)) {
            const QString kind = r["kind"].toString();
            if (kind != "spectrum" && kind != "series-scan") continue;
            Spectrum s;
            QString e;
            if (!readCsv(from + '/' + r["file"].toString(), &s, &e)) continue;
            spectra << s;
            names << r["name"].toString();
        }
    if (spectra.isEmpty()) {
        if (error) *error = "no spectra in " + dir + " yet";
        return false;
    }
    QDir().mkpath(dir);
    const QString stem = dir + '/' + day.toString("yyyy-MM-dd") + "_all_spectra";
    QString p = stem + ".csv";
    for (int n = 2; QFileInfo::exists(p); ++n) p = stem + '_' + QString::number(n) + ".csv";
    QFile f(p);
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        if (error) *error = "can't write " + p + ": " + f.errorString();
        return false;
    }
    f.write(wideCsv(spectra, names));
    if (path) *path = p;
    if (columns) *columns = spectra.size();
    return true;
}

}  // namespace uvvis
