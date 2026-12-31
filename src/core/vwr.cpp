#include "core/vwr.h"

#include "core/vwrlink.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QJsonArray>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QThread>
#include <QtEndian>
#include <algorithm>
#include <cstring>

namespace uvvis {

namespace vwr {

// ======================================================================= framing and table

bool isInvolution(const Table& t) {
    for (int x = 0; x < 256; ++x)
        if (t[t[x]] != x) return false;
    return true;
}

bool isKnownTable(const Table& t) {
    static const QByteArray want =
        QByteArray::fromHex("6b58d848a5650e30d11a57f251158448e6b2c642f0d3a19e1d83884b9fcdec45");
    return QCryptographicHash::hash(QByteArrayView(reinterpret_cast<const char*>(t.data()), 256),
                                    QCryptographicHash::Sha256) == want;
}

Table simulatorTable() {
    Table t{};
    for (int x = 0; x < 256; ++x) t[x] = quint8(x ^ 0xA5);
    return t;
}

// The instrument's table: every byte on the wire, both ways, goes through it; it is its own inverse.
const Table& instrumentTable() {
    static const Table t{
    0x62, 0xF0, 0xDF, 0x8F, 0xEC, 0x38, 0x56, 0xA3, 0x37, 0x5E, 0x27, 0xF9, 0x6A, 0xB2, 0xC8, 0x9C,
    0x24, 0x25, 0xEB, 0x9A, 0x92, 0x1B, 0xD6, 0x19, 0x70, 0x17, 0x57, 0x15, 0xD4, 0x3B, 0x43, 0x31,
    0xD9, 0x69, 0x2A, 0xD0, 0x10, 0x11, 0xA6, 0x0A, 0xA4, 0x34, 0x22, 0xCE, 0x46, 0x41, 0xBD, 0x3D,
    0x6C, 0x1F, 0x91, 0xD8, 0x29, 0x93, 0x42, 0x08, 0x05, 0x63, 0xF6, 0x1D, 0x58, 0x2F, 0x95, 0x50,
    0x5C, 0x2D, 0x36, 0x1E, 0x53, 0xE9, 0x2C, 0x51, 0xCB, 0x5A, 0xA7, 0x67, 0xC7, 0x61, 0x7A, 0x88,
    0x3F, 0x47, 0xB0, 0x44, 0x60, 0xDA, 0x06, 0x1A, 0x3C, 0xF2, 0x49, 0xE3, 0x40, 0xB4, 0x09, 0x7C,
    0x54, 0x4D, 0x00, 0x39, 0xB6, 0x96, 0xC1, 0x4B, 0xF8, 0x21, 0x0C, 0xC9, 0x30, 0x89, 0xB9, 0x8E,
    0x18, 0xA9, 0x7D, 0x9D, 0xF7, 0x8B, 0xA0, 0x87, 0xCC, 0x83, 0x4E, 0xE1, 0x5F, 0x72, 0x81, 0x99,
    0x85, 0x7E, 0xFB, 0x79, 0xC0, 0x80, 0xBB, 0x77, 0x4F, 0x6D, 0xE8, 0x75, 0xCF, 0x9F, 0x6F, 0x03,
    0xFA, 0x32, 0x14, 0x35, 0xE5, 0x3E, 0x65, 0xC2, 0xAF, 0x7F, 0x13, 0xA1, 0x0F, 0x73, 0xEF, 0x8D,
    0x76, 0x9B, 0xD1, 0x07, 0x28, 0xD2, 0x26, 0x4A, 0xBA, 0x71, 0xFF, 0xDC, 0xC4, 0xE2, 0xB7, 0x98,
    0x52, 0xFE, 0x0D, 0xC5, 0x5D, 0xBE, 0x64, 0xAE, 0xE7, 0x6E, 0xA8, 0x86, 0xE4, 0x2E, 0xB5, 0xDE,
    0x84, 0x66, 0x97, 0xFC, 0xAC, 0xB3, 0xD3, 0x4C, 0x0E, 0x6B, 0xE0, 0x48, 0x78, 0xF1, 0x2B, 0x8C,
    0x23, 0xA2, 0xA5, 0xC6, 0x1C, 0xF5, 0x16, 0xED, 0x33, 0x20, 0x55, 0xF3, 0xAB, 0xEE, 0xBF, 0x02,
    0xCA, 0x7B, 0xAD, 0x5B, 0xBC, 0x94, 0xFD, 0xB8, 0x8A, 0x45, 0xF4, 0x12, 0x04, 0xD7, 0xDD, 0x9E,
    0x01, 0xCD, 0x59, 0xDB, 0xEA, 0xD5, 0x3A, 0x74, 0x68, 0x0B, 0x90, 0x82, 0xC3, 0xE6, 0xB1, 0xAA};
    return t;
}

QByteArray frame(quint8 addr, quint8 cmd, const QByteArray& data) {
    QByteArray f;
    f.append(char(0xFE));
    f.append(char(addr));
    f.append(char(cmd));
    f.append(char(quint8(data.size())));
    f.append(data);
    quint8 sum = 0;
    for (char c : f) sum = quint8(sum + quint8(c));
    f.append(char(sum));
    return f;
}

QByteArray code(const QByteArray& bytes, const Table& t) {
    QByteArray o(bytes.size(), '\0');
    for (int i = 0; i < bytes.size(); ++i) o[i] = char(t[quint8(bytes[i])]);
    return o;
}

QByteArray u32(quint32 v) {
    QByteArray b(4, '\0');
    qToBigEndian(v, b.data());
    return b;
}

QByteArray u16(quint16 v) {
    QByteArray b(2, '\0');
    qToBigEndian(v, b.data());
    return b;
}

QVector<Frame> Parser::feed(const QByteArray& wire) {
    m_buf += code(wire, m_t);
    QVector<Frame> out;
    for (;;) {
        const int i = m_buf.indexOf(char(0xFE));
        if (i < 0) {
            m_skipped += m_buf.size();
            m_buf.clear();
            break;
        }
        if (i > 0) {
            m_skipped += i;
            m_buf.remove(0, i);
        }
        if (m_buf.size() < 4) break;
        const int len = quint8(m_buf[3]);
        const auto skip = [this] {
            ++m_skipped;
            m_buf.remove(0, 1);
        };
        if (quint8(m_buf[1]) != m_addr || len > kMaxData || !m_known.contains(quint8(m_buf[2]))) {
            skip();
            continue;
        }
        if (m_buf.size() < 5 + len) break;
        quint8 sum = 0;
        for (int k = 0; k < 4 + len; ++k) sum = quint8(sum + quint8(m_buf[k]));
        if (sum != quint8(m_buf[4 + len])) {
            skip();
            continue;
        }
        out.append({quint8(m_buf[1]), quint8(m_buf[2]), m_buf.mid(4, len)});
        m_buf.remove(0, 5 + len);
    }
    return out;
}

QString logText(const Frame& f) {
    // the PC's link data are hidden; the instrument's one-byte answer (01 linked, 00 refused, FF again) is shown
    if (f.cmd == 0x09 && !f.data.isEmpty() && !(f.addr == kFromInstrument && f.data.size() == 1)) return QStringLiteral("09 (link), %1 data bytes, data hidden").arg(f.data.size());
    return QString::fromLatin1(frame(f.addr, f.cmd, f.data).toHex(' ')).toUpper();
}

const QSet<quint8>& instrumentCodes() {
    static const QSet<quint8> s{0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x09, 0x0A, 0x10, 0x11, 0x12, 0x13,
                                0x14, 0x15, 0x17, 0x18, 0x19, 0x1B, 0x1F, 0x20, 0x21, 0x22, 0x2A, 0x2C, 0x2F, 0x30,
                                0x33, 0x38, 0x3F, 0x80, 0x81, 0x82, 0x83, 0xFD, 0xFF};
    return s;
}

const QSet<quint8>& pcCodes() {
    static const QSet<quint8> s{0x01, 0x02, 0x03, 0x04, 0x05, 0x07, 0x09, 0x0A, 0x10, 0x11, 0x13, 0x15, 0x16, 0x17,
                                0x19, 0x1B, 0x21, 0x29, 0x2B, 0x2D, 0x30, 0x33, 0x36, 0x37, 0x80, 0x81, 0x83, 0xF1,
                                0xF2, 0xFD, 0xFE, 0xFF};
    return s;
}

// ======================================================================= readings

static double factor(double v) { return v >= 1 && v <= 55000 ? v : 1; }

double Reading::transmittance(bool scanPoint) const {
    const double S = factor(s), R = factor(r);
    return two && !scanPoint ? S * factor(g2) / (R * factor(g1)) : S / R;
}

double Reading::absorbance(bool scanPoint) const {
    const double T = transmittance(scanPoint);
    return T > 0 ? 2 - std::log10(100 * T) : 5;
}

static float be32f(const QByteArray& d, int at) {
    const quint32 v = qFromBigEndian<quint32>(d.constData() + at);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

bool parseReading(const QByteArray& d, Reading* r) {
    Reading x;
    const int n = int(d.size());
    if (n == 8 || n == 10) {
        x.s = be32f(d, 0);
        x.r = qFromBigEndian<quint16>(d.constData() + 4);
    } else if (n == 12 || n == 14) {
        x.s = be32f(d, 0);
        x.r = be32f(d, 4);
        x.g1 = qFromBigEndian<quint16>(d.constData() + 8);
        x.g2 = qFromBigEndian<quint16>(d.constData() + 10);
        x.two = true;
    } else {
        return false;
    }
    if (n == 10 || n == 14) x.nm = qFromBigEndian<quint16>(d.constData() + n - 2) / 10.0;
    if (!std::isfinite(x.s)) return false;
    *r = x;
    return true;
}

const QVector<Speed>& speeds() {
    static const QVector<Speed> s{{5, "fast"}, {10, "medium"}, {30, "slow"}, {50, "very slow"}};
    return s;
}

const QVector<double>& steps() {
    static const QVector<double> s{0.1, 0.2, 0.5, 1, 2, 5};
    return s;
}

QString startupText(int n) {
    static const char* t[] = {"starting",  "started",          "lamp energy", "wavelength",      "filters",
                              "cells",     "converter",        "Recalibrate system?", "warming up", "slits",
                              "lamp",      "printer",          "system",      "baseline",        "File system error. Initialise the file system?",
                              "background"};
    return n >= 0 && n < 16 ? QString::fromLatin1(t[n]) : QStringLiteral("step %1").arg(n);
}

bool isStartupQuestion(int n) { return n == 7 || n == 14; }

// ======================================================================= allowlist

static bool hasStep(quint16 tenths) {
    for (double s : steps())
        if (int(std::lround(s * 10)) == tenths) return true;
    return false;
}

bool checkCommand(const QByteArray& body, QString* why) {
    const auto no = [why](const QString& w) {
        if (why) *why = w;
        return false;
    };
    if (body.isEmpty()) return no(QStringLiteral("empty"));
    const quint8 cmd = quint8(body[0]);
    const QByteArray d = body.mid(1);
    switch (cmd) {
    case 0x09:
        return d.isEmpty() || d.size() == vwr::kLinkBytes ? true : no(QStringLiteral("link: 0 or 31 data bytes"));
    case 0x01: case 0x04: case 0x05: case 0x07: case 0x0A: case 0x10: case 0x16: case 0x33:
        return d.isEmpty() ? true : no(QStringLiteral("%1 takes no data").arg(cmd, 2, 16, QChar('0')));
    case 0x11:
        return d.size() == 2 && quint8(d[0]) <= 1 && quint8(d[1]) <= 1 ? true : no(QStringLiteral("lamp: 00|01, 00|01"));
    case 0x17: {
        if (d.size() != 4) return no(QStringLiteral("go to: 4 data bytes"));
        const quint32 v = qFromBigEndian<quint32>(d.constData());
        return v >= 1900 && v <= 11000 ? true : no(QStringLiteral("go to: 190 to 1100 nm"));
    }
    case 0x30: {
        if (d.size() != 13) return no(QStringLiteral("scan settings: 13 data bytes"));
        const quint32 a = qFromBigEndian<quint32>(d.constData()), b = qFromBigEndian<quint32>(d.constData() + 4);
        const quint16 s1 = qFromBigEndian<quint16>(d.constData() + 8), s2 = qFromBigEndian<quint16>(d.constData() + 10);
        const quint8 filter = quint8(d[12]);
        if (!(b >= 1900 && a <= 11000 && a > b)) return no(QStringLiteral("scan settings: 190 to 1100 nm, high end first"));
        if (s1 != s2 || !hasStep(s1) || (a - b) % s1) return no(QStringLiteral("scan settings: step"));
        for (const Speed& s : speeds())
            if (s.filter == filter) return true;
        return no(QStringLiteral("scan settings: filter"));
    }
    case 0xF2:   // "No" to a start-up question; only on the operator's explicit choice (VwrDriver::setAnswerNo)
        return d.isEmpty() ? true : no(QStringLiteral("F2 takes no data"));
    case 0xF1: return no(QStringLiteral("F1 (Yes to recalibrating or formatting) is never sent"));
    case 0x02: return no(QStringLiteral("02 (reset) is never sent"));
    case 0x13: case 0x29: case 0x2B: case 0x2D: return no(QStringLiteral("calibrations are never sent"));
    case 0x1B: return no(QStringLiteral("the slit is never set"));
    case 0x15: return no(QStringLiteral("the cell changer is never moved"));
    case 0x80: case 0x81: case 0x82: case 0x83: return no(QStringLiteral("stored files are never touched"));
    default: return no(QStringLiteral("%1 is not in the list of commands").arg(cmd, 2, 16, QChar('0')).toUpper());
    }
}

static QMutex s_filesMutex;
static QString s_ini, s_numbers;
static QMutex s_localMutex;   // the local file of instrument numbers and ports
void setKeyFile(const QString& keyIni) {
    QMutexLocker l(&s_filesMutex);
    s_ini = keyIni;
}
QString keyIni() {
    QMutexLocker l(&s_filesMutex);
    return s_ini;
}
static std::function<void(const QString&)> s_store;
static const void* s_storeOwner = nullptr;
void setKeyFileStore(const void* owner, std::function<void(const QString&)> store) {
    QMutexLocker l(&s_filesMutex);
    s_storeOwner = owner;
    s_store = std::move(store);
}
void clearKeyFileStore(const void* owner) {
    QMutexLocker l(&s_filesMutex);
    if (s_storeOwner != owner) return;
    s_storeOwner = nullptr;
    s_store = nullptr;
}

QStringList keyFileCandidates() {
    const QString tail = QStringLiteral("/UV-Vis Analyst/config/") + kKeyFileName;
    QStringList roots;   // <root>/UV-Vis Analyst/config, then <root>/*/UV-Vis Analyst/config
    QString drive;       // then <drive>/UV-Vis Analyst/config
    const QString test = qEnvironmentVariable("LIBREUVVIS_VWR_SEARCH_ROOT");
    if (!test.isEmpty()) {
        roots << test;
    } else {
#ifdef Q_OS_WIN
        for (const char* v : {"ProgramFiles(x86)", "ProgramFiles"}) {
            const QString r = QDir::fromNativeSeparators(qEnvironmentVariable(v));
            if (!r.isEmpty() && !roots.contains(r, Qt::CaseInsensitive)) roots << r;
        }
        drive = QStringLiteral("C:");
#endif
    }
    QStringList out;
    for (const QString& r : roots) out << r + tail;
    for (const QString& r : roots)
        for (const QString& d : QDir(r).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
            if (d.compare(QStringLiteral("UV-Vis Analyst"), Qt::CaseInsensitive) != 0) out << r + "/" + d + tail;
    if (!drive.isEmpty()) out << drive + tail;
    return out;
}

QString findKeyFile() {
    for (const QString& c : keyFileCandidates())
        if (QFileInfo(c).isFile()) return QDir::toNativeSeparators(c);
    return {};
}

void chooseKeyFile(const QString& keyIni) {
    std::function<void(const QString&)> store;
    {
        QMutexLocker l(&s_filesMutex);
        s_ini = keyIni;
        store = s_store;
    }
    if (store && !keyIni.isEmpty()) store(keyIni);
}

QString usableKeyIni() {
    std::function<void(const QString&)> store;
    {
        QMutexLocker l(&s_filesMutex);
        if (!s_ini.isEmpty()) return s_ini;
        store = s_store;
    }
    const QString found = findKeyFile();
    if (found.isEmpty()) return {};
    setKeyFile(found);
    if (store) store(found);
    return found;
}

void setNumbersFile(const QString& path) {
    QMutexLocker l(&s_filesMutex);
    s_numbers = path;
}
QString numbersFile() {
    QMutexLocker l(&s_filesMutex);
    return s_numbers;
}

QMap<QString, QMap<QString, QString>> readIni(const QByteArray& bytes) {
    QMap<QString, QMap<QString, QString>> out;
    QString section;
    const QByteArray body = bytes.startsWith("\xEF\xBB\xBF") ? bytes.mid(3) : bytes;   // a UTF-8 mark (Windows editors)
    for (const QByteArray& line : body.split('\n')) {
        const QString l = QString::fromLatin1(line).trimmed();
        if (l.isEmpty() || l.startsWith(';') || l.startsWith('#')) continue;
        if (l.startsWith('[') && l.endsWith(']')) {
            section = l.mid(1, l.size() - 2).trimmed().toLower();
            continue;
        }
        const int eq = l.indexOf('=');
        if (eq > 0) out[section][l.left(eq).trimmed().toLower()] = l.mid(eq + 1).trimmed();
    }
    return out;
}

static QString plainSerial(const QString& s) {
    QString o;
    for (QChar c : s)
        if (c.isLetterOrNumber()) o += c.toUpper();
    return o;
}

bool readKeyFile(const QString& iniPath, QByteArray* bytes, QString* error) {
    if (iniPath.isEmpty()) {
        if (error) *error = QStringLiteral("No key file chosen, and none found in the vendor program's folder. Choose the vendor program's key file (macroeasy.uva.key.uvs.ini) in Settings.");
        return false;
    }
    QFile f(iniPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("The key file %1 cannot be read.").arg(iniPath);
        return false;
    }
    *bytes = f.readAll();
    return true;
}

void keyEntriesOf(const QMap<QString, QMap<QString, QString>>& ini, QVector<KeyEntry>* entries, int* index) {
    QVector<KeyEntry> out;
    for (int n = 1; n <= 99; ++n) {
        const QString sec = QStringLiteral("instrument %1").arg(n);
        if (!ini.contains(sec)) continue;
        const auto& m = ini[sec];
        if (m.value("pass1").isEmpty() || m.value("pass2").isEmpty() || m.value("pass3").isEmpty())
            continue;   // no link texts: that entry cannot link
        out.append({n, plainSerial(m.value("sn1"))});   // SN2 and SN3 hold other codes
    }
    bool ok = false;
    const int i = ini.value("instrument").value("index").toInt(&ok);
    if (index) *index = ok && i >= 0 ? i + 1 : 0;
    *entries = out;
}

bool keyEntries(const QString& iniPath, QVector<KeyEntry>* entries, int* index, QString* error) {
    QByteArray bytes;
    if (!readKeyFile(iniPath, &bytes, error)) return false;
    keyEntriesOf(readIni(bytes), entries, index);
    return true;
}

QString plainSerialOf(const QString& s) { return plainSerial(s); }

bool looksLikeSerial(const QString& reported) {
    static const QRegularExpression re(QStringLiteral("^[A-Z]+[0-9]{3,}$"));
    return re.match(plainSerial(reported)).hasMatch();
}

QString serialMatch(const QString& selected, const QString& reported) {
    const QString a = plainSerial(selected), b = plainSerial(reported);
    if (a.isEmpty() || b.isEmpty() || !looksLikeSerial(reported)) return QStringLiteral("unknown");
    return a == b ? QStringLiteral("match") : QStringLiteral("mismatch");
}

QString serialMismatchText(const QString& selected, const QString& reported) {
    return QStringLiteral("Serial mismatch: selected %1, instrument reported %2. Check the rear label and the selected "
                          "instrument before measuring.").arg(selected, reported);
}

// The local file: [numbers] number=serial, [ports] port=entry (the key entry last linked on that port).
struct LocalFile {
    QMap<int, QString> numbers;
    QMap<QString, int> ports;
};
static LocalFile readLocal() {
    LocalFile out;
    QFile f(numbersFile());
    if (numbersFile().isEmpty() || !f.open(QIODevice::ReadOnly)) return out;
    const auto ini = readIni(f.readAll());
    const auto nums = ini.value("numbers"), ports = ini.value("ports");
    for (auto it = nums.cbegin(); it != nums.cend(); ++it) {
        bool ok = false;
        const int n = it.key().toInt(&ok);
        const QString sn = plainSerial(it.value());
        if (ok && n > 0 && !sn.isEmpty()) out.numbers[n] = sn;
    }
    for (auto it = ports.cbegin(); it != ports.cend(); ++it) {
        bool ok = false;
        const int e = it.value().toInt(&ok);
        if (ok && e > 0) out.ports[it.key()] = e;
    }
    return out;
}
static bool writeLocal(const LocalFile& l, QString* error) {
    const QString path = numbersFile();
    const auto fail = [&](const QString& e) {
        if (error) *error = e;
        return false;
    };
    if (path.isEmpty()) return fail(QStringLiteral("No file for the instrument numbers on this computer."));
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return fail(QStringLiteral("%1 cannot be written.").arg(path));
    QByteArray b = "; VWR UV-3100PC on this computer\n"
                   "; [numbers]: the number written on the front of each instrument = its serial number (at the back)\n"
                   "; [ports]: the key-file entry last linked on each port\n[numbers]\n";
    for (auto it = l.numbers.cbegin(); it != l.numbers.cend(); ++it)
        b += QByteArray::number(it.key()) + '=' + it.value().toLatin1() + '\n';
    b += "[ports]\n";
    for (auto it = l.ports.cbegin(); it != l.ports.cend(); ++it)
        b += it.key().toUtf8() + '=' + QByteArray::number(it.value()) + '\n';
    f.write(b);
    if (!f.commit()) return fail(QStringLiteral("%1 cannot be written.").arg(path));
    return true;
}

QMap<int, QString> instrumentNumbers() {
    QMutexLocker lk(&s_localMutex);
    return readLocal().numbers;
}

int numberOf(const QString& serial) {
    const QString sn = plainSerial(serial);
    if (sn.isEmpty()) return 0;
    const auto m = instrumentNumbers();
    for (auto it = m.cbegin(); it != m.cend(); ++it)
        if (it.value() == sn) return it.key();
    return 0;
}

bool setInstrumentNumber(int number, const QString& serial, QString* error) {
    const QString sn = plainSerial(serial);
    if (sn.isEmpty() || number < 0 || number > 999) {
        if (error) *error = QStringLiteral("Give a serial number and an instrument number from 1 to 999.");
        return false;
    }
    QMutexLocker lk(&s_localMutex);
    LocalFile l = readLocal();
    for (auto it = l.numbers.begin(); it != l.numbers.end();)   // one number per serial, one serial per number
        it = it.value() == sn || it.key() == number ? l.numbers.erase(it) : std::next(it);
    if (number > 0) l.numbers[number] = sn;
    return writeLocal(l, error);
}

int rememberedEntry(const QString& port) {
    QMutexLocker lk(&s_localMutex);
    return readLocal().ports.value(port.trimmed().toLower());
}

void rememberEntry(const QString& port, int entry) {
    if (port.trimmed().isEmpty() || entry <= 0) return;
    QMutexLocker lk(&s_localMutex);
    LocalFile l = readLocal();
    if (l.ports.value(port.trimmed().toLower()) == entry) return;
    l.ports[port.trimmed().toLower()] = entry;
    writeLocal(l, nullptr);
}

int entryForNumber(int number, const QString& iniPath, QString* error) {
    const QString sn = instrumentNumbers().value(number);
    if (sn.isEmpty()) {
        if (error) *error = QStringLiteral("Instrument %1 is not known on this computer yet. Choose it by its serial number (on the label at the back) once.").arg(number);
        return 0;
    }
    QVector<KeyEntry> entries;
    if (!keyEntries(iniPath, &entries, nullptr, error)) return 0;
    for (const KeyEntry& k : entries)
        if (k.serial == sn) return k.entry;
    if (error) *error = QStringLiteral("The key file %1 has no entry for instrument %2 (%3).").arg(iniPath).arg(number).arg(sn);
    return 0;
}

int connectEntry(int entry, int number, bool sim, const QString& port, const QString& iniPath, QString* serial,
                 QString* error) {
    if (serial) serial->clear();
    if (entry > 0) return entry;
    if (number > 0) {
        const int e = entryForNumber(number, iniPath, error);
        if (!e) return -1;
        if (serial) *serial = instrumentNumbers().value(number);
        return e;
    }
    return sim ? 0 : rememberedEntry(port);
}

QVector<InstrumentChoice> instrumentChoices(const QVector<KeyEntry>& entries) {
    const auto nums = instrumentNumbers();
    QVector<InstrumentChoice> numbered, rest;
    for (const KeyEntry& k : entries) {
        int n = 0;
        for (auto it = nums.cbegin(); it != nums.cend(); ++it)
            if (!k.serial.isEmpty() && it.value() == k.serial) n = it.key();
        const QString sn = k.serial.isEmpty() ? QStringLiteral("entry %1").arg(k.entry) : k.serial;
        InstrumentChoice c{k.entry, n, k.serial, n ? QStringLiteral("Instrument %1  —  %2").arg(n).arg(sn) : sn};
        (n ? numbered : rest).append(c);
    }
    std::sort(numbered.begin(), numbered.end(), [](const auto& a, const auto& b) { return a.number < b.number; });
    return numbered + rest;
}

}  // namespace vwr

using namespace vwr;

// ======================================================================= driver: description

SerialSettings VwrDriver::serialSettings() const {
    SerialSettings s;
    s.baud = 38400;
    return s;
}

Capabilities VwrDriver::capabilities() const {
    Capabilities c;
    c.minNm = 190;
    c.maxNm = 1100;
    c.step = true;
    c.steps = vwr::steps();
    c.defaultStep = 1;
    for (const Speed& s : vwr::speeds()) c.speeds << QString::fromLatin1(s.name);
    c.defaultSpeed = QStringLiteral("fast");
    c.autoZero = true;
    // not part of New blank: the baseline scan is the blank (16 only on its own, from the remote command autozero)
    c.autoZeroKind = QStringLiteral("live");
    c.baseline = true;
    c.baselineKind = QStringLiteral("absorbance");
    c.gotoWavelength = true;
    c.stopScan = true;
    c.keepSlit = false;
    c.lamps = QJsonArray{QJsonObject{{"key", "d2"}, {"label", "Deuterium lamp"}},
                         QJsonObject{{"key", "w"}, {"label", "Tungsten lamp"}}};
    c.notes << QStringLiteral("Checked on two instruments: link, baseline, scans and single wavelengths.")
            << QStringLiteral("Needs the key file of the vendor program (found in its folder, or chosen when connecting).");
    return c;
}

QStringList VwrDriver::connectPlan() const {
    return {QStringLiteral("09 link, with the link data from your key file"),
            QStringLiteral("0A, 05, 07, 10: identity, channels, version and status questions"),
            QStringLiteral("30: the scan settings, as the vendor program sends them after the link"),
            QStringLiteral("01 unlink when disconnecting")};
}

static quint8 filterOf(const QString& speed) {
    for (const Speed& s : vwr::speeds())
        if (speed.isEmpty() ? s.filter == 5 : speed == QLatin1String(s.name)) return s.filter;
    return 0;
}

struct ScanRange { int hi, lo, step, points; };   // nm x 10
static ScanRange rangeOf(const ScanParams& p) {
    ScanRange r;
    r.hi = int(std::lround(std::max(p.startNm, p.endNm) * 10));
    r.step = int(std::lround((std::isfinite(p.stepNm) ? p.stepNm : 1) * 10));
    const int lo = int(std::lround(std::min(p.startNm, p.endNm) * 10));
    const int n = r.step > 0 ? (r.hi - lo + r.step - 1) / r.step : 0;   // the low end moves down to a whole step
    r.lo = r.hi - n * r.step;
    r.points = n + 1;
    return r;
}

QStringList VwrDriver::scanPlan(const ScanParams& p) const {
    const ScanRange r = rangeOf(p);
    return {QStringLiteral("30 scan settings: %1 to %2 nm, step %3 nm, filter %4")
                .arg(r.hi / 10.0).arg(r.lo / 10.0).arg(r.step / 10.0).arg(filterOf(p.speed)),
            QStringLiteral("33 start; points come from the high end down (%1 points); 04 if stopped").arg(r.points)};
}

bool VwrDriver::validate(const ScanParams& p, QString* error) const {
    const auto fail = [error](const QString& e) {
        if (error) *error = e;
        return false;
    };
    if (!std::isfinite(p.startNm) || !std::isfinite(p.endNm)) return fail(QStringLiteral("start and end are needed"));
    const double lo = std::min(p.startNm, p.endNm), hi = std::max(p.startNm, p.endNm);
    if (lo < 190 || hi > 1100) return fail(QStringLiteral("the range is 190 to 1100 nm"));
    if (hi - lo < 0.1) return fail(QStringLiteral("start and end must differ"));
    const double step = std::isfinite(p.stepNm) ? p.stepNm : 1;
    bool known = false;
    for (double s : vwr::steps()) known = known || std::abs(s - step) < 1e-6;
    if (!known) return fail(QStringLiteral("step: 0.1, 0.2, 0.5, 1, 2 or 5 nm"));
    if (!filterOf(p.speed)) return fail(QStringLiteral("speed: fast, medium, slow or very slow"));
    if (rangeOf(p).lo < 1900) return fail(QStringLiteral("the range must be a whole number of steps above 190 nm"));
    if (p.sampleCell > 0 || p.blankCell > 0) return fail(QStringLiteral("no cell changer"));
    if (!p.ordinate.isEmpty()) return fail(QStringLiteral("only absorbance"));
    return true;
}

QStringList VwrDriver::fitParams(ScanParams* p, const QString&) const {
    QStringList changed;
    if (std::isfinite(p->stepNm)) {
        double best = 1;
        for (double s : vwr::steps()) if (std::abs(s - p->stepNm) < std::abs(best - p->stepNm)) best = s;
        if (std::abs(best - p->stepNm) > 1e-6) {
            changed << QStringLiteral("step %1 nm (was %2 nm)").arg(best).arg(p->stepNm);
            p->stepNm = best;
        }
    }
    if (!p->speed.isEmpty() && !filterOf(p->speed)) {
        changed << QStringLiteral("speed fast (was %1)").arg(p->speed);
        p->speed = QStringLiteral("fast");
    }
    if (!std::isnan(p->slitNm)) p->slitNm = NAN;
    if (!std::isnan(p->integrationS)) p->integrationS = NAN;
    if (!p->ordinate.isEmpty()) {
        changed << QStringLiteral("absorbance (was %1)").arg(p->ordinate);
        p->ordinate.clear();
    }
    p->sampleCell = p->blankCell = 0;
    return changed;
}

double VwrDriver::estimateScanSeconds(const ScanParams&) const { return NAN; }   // no recording yet

// ======================================================================= driver: link

static double simScale(Transport* io) {
    auto* s = dynamic_cast<SimTransport*>(io);
    return s ? std::min(1.0, s->simulator()->timeScale()) : 1.0;
}

int VwrDriver::scaled(int ms) const {
    const double k = simScale(m_io);
    return k < 1 ? std::max(400, int(ms * k)) : ms;
}

bool VwrDriver::sendCmd(quint8 cmd, const QByteArray& data, QString* error) {
    QByteArray body(1, char(cmd));
    body += data;
    QString why;
    const QByteArray wire = code(frame(kFromPc, cmd, data), m_table);
    bool ok = vwr::checkCommand(body, &why);
    if (ok && cmd == 0xF2 && !(m_question && m_answerNo == m_question)) {   // one No, to the question it was given for
        ok = false;
        why = QStringLiteral("F2 only once, to the question the operator answered No");
    }
    // the link data are made from the user's key file: never in the log, in any form (nor the sum over them)
    const bool hidden = cmd == 0x09 && !data.isEmpty();
    if (!ok) {
        m_io->note(hidden ? QStringLiteral("refused, not sent: command 09, %1 data bytes, data hidden (%2)").arg(data.size()).arg(why)
                          : "refused, not sent: " + QString::fromLatin1(frame(kFromPc, cmd, data).toHex(' ')).toUpper() + " (" + why + ")");
        if (error) *error = "command refused: " + why;
        return false;
    }
    if (cmd == 0xF2) m_answerNo = 0;   // used up, sent or not
    if (!(hidden ? m_io->sendHidden(wire, QStringLiteral("command 09 (link), %1 data bytes").arg(data.size())) : m_io->send(wire))) {
        if (error) *error = QStringLiteral("The connection was lost. Check the cable and connect again.");
        return false;
    }
    return true;
}

void VwrDriver::setScanSettings(const ScanParams& p) {
    if (!validate(p, nullptr)) return;
    const ScanRange r = rangeOf(p);
    m_set[0] = quint32(r.hi);
    m_set[1] = quint32(r.lo);
    m_set[2] = quint32(r.step);
    m_setFilter = filterOf(p.speed);
}

// As the vendor program after 09 01: the four questions 100 ms apart, then 30. Only connectInstrument() calls it.
bool VwrDriver::linkFollowUp(QString* error) {
    for (quint8 c : {quint8(0x0A), quint8(0x05), quint8(0x07), quint8(0x10)}) {
        if (!sendCmd(c, {}, error)) return false;
        listen(std::max(1, int(100 * simScale(m_io))));
        if (!m_linked) return linkLost(error);
    }
    return sendCmd(0x30, u32(m_set[0]) + u32(m_set[1]) + u16(quint16(m_set[2])) + u16(quint16(m_set[2])) +
                             QByteArray(1, char(m_setFilter)), error);
}

bool VwrDriver::linkLost(QString* error) {
    if (error) *error = QStringLiteral("The instrument ended the link. Connect again.");
    return false;
}

void VwrDriver::receive(int ms) {
    if (!m_io) return;
    const qint64 before = m_parser.skipped();
    for (const Frame& f : m_parser.feed(m_io->receive(ms))) handle(f);
    if (m_parser.skipped() != before)
        m_io->note(QStringLiteral("%1 received bytes belong to no frame").arg(m_parser.skipped() - before));
}

static QString text(const QByteArray& d) {
    const int z = d.indexOf('\0');
    return QString::fromLatin1(z < 0 ? d : d.left(z)).trimmed();
}

void VwrDriver::handle(const Frame& f) {
    const QByteArray& d = f.data;
    ++m_framesIn;
    switch (f.cmd) {
    case 0x00:   // the instrument asks for the link: the vendor program answers 09 without data (once)
        sendCmd(0x09, {}, nullptr);
        break;
    case 0x01:
    case 0x02:
        if (m_linked && !m_connecting && !m_disconnecting) m_linkEnded = true;   // the instrument left PC mode
        m_linked = false;
        break;
    case 0x05:
        if (d.size() >= 4) {
            m_version = qFromBigEndian<quint32>(d.constData());
            m_versionSeen = true;
            m_channels = std::clamp(quint8(d[2]) & 0x0F, 1, 2);
        }
        break;
    case 0x06:
        if (!d.isEmpty()) {
            m_progress = quint8(d[0]);
            m_question = isStartupQuestion(m_progress) ? m_progress : 0;   // a later step: the question is behind it
            ++m_steps;
            m_lastStep.start();
            connectStep(QStringLiteral("starting up: %1").arg(startupText(m_progress)));
        }
        break;
    case 0x07: m_text07 = text(d); break;
    case 0x0A: {
        const QString t = text(d);
        if (!m_connecting && t != m_text0A) m_io->note(QStringLiteral("0A after connecting: the instrument reports %1").arg(t.isEmpty() ? QStringLiteral("nothing") : t));
        m_text0A = t;
        break;
    }
    case 0x09: {   // the link's answer, handled here wherever it comes
        if (d.isEmpty()) break;
        const int v = quint8(d[0]);
        if (v == 0xFF) {   // send the link again, without data
            ++m_linkAgain;
            sendCmd(0x09, {}, nullptr);
        } else if (v == 0x00) {
            m_linkReply = 0;
            if (m_linked && !m_connecting && !m_disconnecting) m_linkEnded = true;
            m_linked = false;
            m_io->note(QStringLiteral("09 00: link refused"));
        } else if (v == 0x01) {
            m_linkReply = 1;
            m_linked = true;
            m_linkEnded = false;
            if (!m_connecting) m_io->note(QStringLiteral("09 01 outside connecting: linked (nothing sent)"));
        } else {
            m_linkReply = v;
            m_io->note(QStringLiteral("09 %1: unknown link answer").arg(v, 2, 16, QChar('0')).toUpper());
        }
        break;
    }
    case 0x10: {
        if (d.isEmpty()) break;
        const int item = quint8(d[0]);
        if (item == 0x0A) {   // events by number, as in the vendor program; the value does not matter
            m_warnRange = true;
            m_io->note(QStringLiteral("status 0A: wavelength out of range"));
        } else if (item == 0x0B) {
            m_warnD2 = true;
            m_items[5] = 0;   // the deuterium lamp energy is no longer good
            m_io->note(QStringLiteral("status 0B: deuterium lamp energy low"));
        } else if (d.size() >= 2) {
            m_items[item] = quint8(d[1]);
        }
        break;
    }
    case 0x11:
        if (d.size() >= 2 && quint8(d[0]) <= 1 && quint8(d[1]) <= 1) {
            (quint8(d[0]) == 0 ? m_d2 : m_w) = quint8(d[1]);
            ++m_lampSeq[quint8(d[0])];
        } else {
            m_io->note(QStringLiteral("11 with an unknown lamp or state: ignored"));
        }
        break;
    case 0x17:
    case 0x18:
        if (d.size() >= 4) {
            const int v = qFromBigEndian<quint16>(d.constData() + 2);
            m_searching = v >= 20000;
            m_lastNm = m_searching ? NAN : v / 10.0;
            if (!m_searching) ++m_posSeq;
        }
        break;
    case 0x22: {
        Reading r;
        if (parseReading(d, &r)) {
            if (std::isfinite(r.nm)) {
                m_lastNm = r.nm;
                m_searching = false;
                ++m_posSeq;
            } else {
                r.nm = m_lastNm;
            }
            m_live = r;
            ++m_liveCount;
            m_liveAge.start();
        }
        break;
    }
    case 0x33: m_scanStarted = true; break;
    case 0x3F: {   // points while started and not ended; one after the last ends the scan, as in the vendor program
        Reading r;
        if (m_scanning && m_scanStarted && !m_scanEnded && parseReading(d, &r)) {
            if (m_points.size() >= m_expected) {
                m_scanEnded = true;
            } else {
                m_points.append(r);
                if (std::isfinite(r.nm)) m_lastNm = r.nm;   // the grating moves with the scan
            }
        }
        break;
    }
    case 0x38:
        if (m_scanning && m_scanStarted) m_scanEnded = true;
        break;
    case 0xFF:
        if (!d.isEmpty()) m_acks.insert(quint8(d[0]));
        break;
    default: break;
    }
}

void VwrDriver::listen(int ms) {   // receive for this long (receive() returns at the first bytes)
    QElapsedTimer t;
    t.start();
    do receive(std::max(1, int(ms - t.elapsed())));
    while (t.elapsed() < ms && !m_io->lost());
}

bool VwrDriver::waitFor(const std::function<bool()>& done, int ms, QString* error, const QString& what) {
    QElapsedTimer t;
    t.start();
    for (;;) {
        if (done()) return true;
        if (cancelled()) {
            if (error) *error = QStringLiteral("stopped");
            return false;
        }
        if (t.elapsed() > ms) {
            if (error) *error = what;
            return false;
        }
        if (m_io->lost()) {
            if (error) *error = QStringLiteral("The connection was lost. Check the cable and connect again.");
            return false;
        }
        if (m_linkEnded) return linkLost(error);
        receive(20);
    }
}

bool VwrDriver::connectInstrument(QJsonObject* identity, QString* error) {
    m_connecting = true;
    const bool ok = connectLink(identity, error);
    m_connecting = false;
    return ok;
}

bool VwrDriver::connectLink(QJsonObject* identity, QString* error) {
    // The simulator links with texts of its own; the key file only when a test asks for it (chosen or required), so
    // that no simulator run puts the user's link data into a traffic log.
    const bool sim = m_io->isSimulated() && !m_requireVendor;
    const bool useFiles = !m_io->isSimulated() || m_requireVendor || m_ownFiles;
    const QString ini = !useFiles ? QString() : m_ownFiles ? m_ini : vwr::keyIni();
    m_table = sim ? simulatorTable() : instrumentTable();
    resetState();
    QStringList texts;
    int entryUsed = m_entry;   // the entry used and its serial number (for the identity and the instrument number)
    QString serial;
    if (!useFiles) {
        texts = {QStringLiteral("SIMULATOR1"), QStringLiteral("SIMKEY02"), QStringLiteral("SIMK03")};
    } else {
        QByteArray bytes;   // read once: the link texts and the serial come from the same file
        if (!readKeyFile(ini, &bytes, error)) return false;
        const auto map = readIni(bytes);
        if (!keyTextsOf(map, ini, m_entry, &texts, error)) return false;
        QVector<KeyEntry> entries;
        int index = 0;
        keyEntriesOf(map, &entries, &index);
        if (entryUsed <= 0) entryUsed = index > 0 ? index : 1;
        for (const KeyEntry& k : entries)
            if (k.entry == entryUsed) serial = k.serial;
        m_selectedSerial = serial;
        if (!m_expectSerial.isEmpty() && plainSerialOf(m_expectSerial) != serial) {   // the file changed since the choice
            if (error) *error = QStringLiteral("The key file %1 has changed since the instrument was chosen (entry %2 is "
                                               "now %3, not %4). Choose the instrument again.")
                                    .arg(ini).arg(entryUsed).arg(serial.isEmpty() ? QStringLiteral("without a serial number") : serial)
                                    .arg(plainSerialOf(m_expectSerial));
            return false;
        }
    }
    m_parser.setTable(m_table);
    m_linked = false;
    m_linkReply = -1;
    m_linkAgain = 0;
    m_progress = -1;
    m_question = 0;
    m_steps = 0;
    m_lastStep.invalidate();
    m_warnRange = m_warnD2 = false;
    m_versionSeen = false;
    m_items.clear();
    connectStep(QStringLiteral("linking"));
    const qint64 framesBefore = m_framesIn;
    listen(scaled(300));   // anything still on its way (a link asked for and given here counts)
    const QString noAnswer = QStringLiteral("No answer from the instrument. Check that it is switched on and in PC mode "
                                            "(System Utility, Connect to PC), and that the right port is chosen.");
    if (m_linkReply < 0) {   // (a refusal already received there is the answer: the link data are not sent after it)
        if (!sendCmd(0x09, linkData(texts.value(0), texts.value(1), texts.value(2)), error)) return false;
    }
    // the answer: 01 linked, 00 refused, FF answered at once by handle() (wait again), or a start-up question.
    // A refusal comes at once, so a silent instrument is given up after one quiet 3 s window. But the answer can come
    // late, at the end of the start-up (12-30, after 3 s): while the instrument is starting (it has sent anything
    // since connecting began, or its start-up steps are not finished) the wait goes on to 60 s in all, quiet or not.
    // Stop (cancel) ends it at once.
    QElapsedTimer linkTime;
    linkTime.start();
    for (int window = 0;; ++window) {
        const int again = m_linkAgain;
        QString e;
        const bool got = waitFor([this, again] { return m_linkReply >= 0 || m_question || m_linkAgain != again; },
                                 scaled(3000), &e, noAnswer);
        const bool starting = m_framesIn > framesBefore || (m_progress >= 0 && m_progress < 15);
        if (!got && e == noAnswer && starting && linkTime.elapsed() < scaled(60000)) {
            --window;
            continue;
        }
        if (!got) {
            if (error) *error = e;
            return false;
        }
        if (m_question && m_linkReply < 0) {   // a question before the link's answer
            if (!answerQuestion(error)) return false;
            continue;
        }
        if (m_linkReply == 1) break;
        if (m_linkReply == 0) {
            // 09 00 is the only refusal and says nothing about its cause; no retry (one try per connect)
            const int n = numberOf(serial);
            const QString which = !useFiles || serial.isEmpty() ? QString()
                                  : n ? QStringLiteral(" Selected: instrument %1, %2.").arg(n).arg(serial)
                                      : QStringLiteral(" Selected: %1.").arg(serial);
            if (error) *error = QStringLiteral("The instrument refused the PC link (09 00). Check the selected instrument and "
                                               "allow start-up to finish. For a fresh test, switch both units off, disconnect "
                                               "the A-102 cable, then restart the spectrophotometer.") + which;
            return false;
        }
        if (m_linkReply > 1) {
            if (error) *error = QStringLiteral("The instrument gave an unknown answer to the link (%1).").arg(m_linkReply);
            return false;
        }
        if (window >= 5) {   // FF again and again
            if (error) *error = QStringLiteral("The instrument did not complete the link.");
            return false;
        }
    }
    connectStep(QStringLiteral("asking the instrument"));
    if (!linkFollowUp(error)) return false;
    QString e;   // stopped or lost: an error; no version within the time: not
    if (!waitFor([this] { return m_versionSeen || !m_linked; }, scaled(2000), &e, {}) && !e.isEmpty()) {
        if (error) *error = e;
        return false;
    }
    if (!m_linked) return linkLost(error);
    // the start-up: as in the vendor program, connecting does not wait for it to finish; steps are information. A
    // question already on its way is taken here; one that comes later stops ready() and status() (questionError).
    for (;;) {
        listen(scaled(500));
        if (cancelled()) {
            if (error) *error = QStringLiteral("stopped");
            return false;
        }
        if (m_io->lost()) {
            if (error) *error = QStringLiteral("The connection was lost. Check the cable and connect again.");
            return false;
        }
        if (!m_linked) return linkLost(error);
        if (!m_question) break;
        if (!answerQuestion(error)) return false;
    }
    QJsonObject id = liveIdentity();
    id["model"] = displayName();
    id["text_07"] = m_text07;
    id["channels"] = m_channels;
    if (id["serial_match"].toString() == "mismatch") m_io->note(serialMismatchText(serial, m_text0A));
    id["initialised"] = true;
    id["simulated"] = sim;
    if (useFiles) {
        id["key_entry"] = entryUsed;
        if (!serial.isEmpty()) id["serial"] = serial;
        if (const int n = numberOf(serial)) id["instrument_number"] = n;
    } else if (m_entry > 0) {
        id["key_entry"] = m_entry;   // the entry chosen (the simulator does not read the key file)
    }
    *identity = id;
    return true;
}

QJsonObject VwrDriver::liveIdentity() const {
    QJsonObject id{{"text_0a", m_text0A}, {"reported_serial", looksLikeSerial(m_text0A) ? m_text0A : QString()},
                   {"serial_match", serialMatch(m_selectedSerial, m_text0A)}};
    if (!m_selectedSerial.isEmpty()) id["selected_serial"] = m_selectedSerial;
    if (m_versionSeen)
        id["prom"] = QStringLiteral("%1.%2").arg(m_version >> 12, 0, 16).arg(m_version & 0xFFF, 3, 16, QChar('0')).toUpper();
    return id;
}

QString VwrDriver::questionError(int q) {
    return QString::fromLatin1(kQuestion) +
           QStringLiteral("%1: The instrument asks: \"%2\" LibreUVVis answers only No, and only when you choose it.")
               .arg(q)
               .arg(startupText(q));
}

bool VwrDriver::answerNo(int question, QString* error) {
    receive(0);
    if (!m_linked) {
        if (error) *error = QStringLiteral("The instrument is not linked. Connect again.");
        return false;
    }
    if (!isQuestionCode(question) || m_question != question) {
        if (error) *error = QStringLiteral("The instrument is not asking that question now.");
        return false;
    }
    setAnswerNo(question);
    return answerQuestion(error);
}

bool VwrDriver::answerQuestion(QString* error) {
    const int q = m_question;
    if (!q || m_answerNo != q) {
        if (error) *error = questionError(q);
        return false;
    }
    m_io->note(QStringLiteral("answering No to \"%1\" (the operator chose it)").arg(startupText(q)));
    const qint64 steps = m_steps;
    if (!sendCmd(0xF2, {}, error)) return false;
    // the instrument must go on: a step after the answer (another question, or the same again, needs a new choice)
    QString e;
    if (!waitFor([this, steps] { return m_steps > steps || !m_linked; }, scaled(5000), &e,
                 QStringLiteral("The instrument did not go on after the answer No."))) {
        if (error) *error = e;
        return false;
    }
    return m_linked || linkLost(error);
}

void VwrDriver::resetState() {
    m_linked = m_linkEnded = false;
    m_question = 0;
    m_progress = -1;
    m_lastStep.invalidate();
    m_items.clear();
    m_warnRange = m_warnD2 = false;
    m_versionSeen = false;
    m_channels = 1;
    m_text07.clear();
    m_text0A.clear();
    m_selectedSerial.clear();
    m_d2 = m_w = -1;
    m_d2On.invalidate();
    m_lastNm = NAN;
    m_searching = false;
    m_acks.clear();
    m_live = {};
    m_liveCount = 0;
    m_liveAge.invalidate();
    m_zero = m_zeroNm = NAN;
    m_zeroNewer = false;
    m_scanning = m_scanStarted = m_scanEnded = false;
    m_points.clear();
    m_baseline = {};
}

void VwrDriver::disconnect() {
    if (!m_io || !m_io->isOpen()) {   // nothing can be sent; the state is cleared all the same
        resetState();
        return;
    }
    if (m_scanning) sendCmd(0x04, {}, nullptr);
    m_scanning = false;
    if (m_linked) {
        m_disconnecting = true;
        sendCmd(0x01, {}, nullptr);
        listen(scaled(200));
        m_disconnecting = false;
    }
    resetState();
}

// ======================================================================= driver: status, readings

bool VwrDriver::ready(QString* error) {
    const auto fail = [error](const QString& e) {
        if (error) *error = e;
        return false;
    };
    receive(0);
    if (!m_linked) return fail(QStringLiteral("The instrument is not linked. Connect again."));
    if (m_question) return fail(questionError(m_question));
    if (const double w = d2WaitS(); w > 0)
        return fail(QStringLiteral("The deuterium lamp is warming up: wait %1 s.").arg(int(std::ceil(w))));
    if (m_scanning) return fail(QStringLiteral("a scan is running"));
    return true;
}

bool VwrDriver::freshReading(Reading* r, QString* error, const std::atomic_bool* stop) {
    const qint64 n = m_liveCount;
    if (!waitFor([this, n, stop] { return m_liveCount > n || (stop && *stop); }, scaled(3000), error,
                 QStringLiteral("The instrument sends no readings.")))
        return false;
    if (m_liveCount > n) *r = m_live;
    return true;
}

QJsonObject VwrDriver::lampState() const {
    const auto s = [](int v) { return v < 0 ? QStringLiteral("unknown") : v ? QStringLiteral("on") : QStringLiteral("off"); };
    return {{"d2", s(m_d2)}, {"w", s(m_w)}};
}

bool VwrDriver::stepShown() const {   // the last start-up step is less than 5 s old
    return m_progress >= 0 && m_lastStep.isValid() && m_lastStep.elapsed() < scaled(5000);
}

double VwrDriver::d2WaitS() const {
    if (!m_d2On.isValid()) return 0;
    const double k = simScale(m_io), left = 30000 * k - m_d2On.elapsed();
    return left > 0 ? left / 1000.0 / k : 0;
}

void VwrDriver::fill(InstrumentStatus* st) const {
    const double warm = d2WaitS();
    st->ready = m_linked && !m_question && !m_scanning && warm <= 0;
    st->phase = !m_linked ? QStringLiteral("Not linked")
                : m_question ? QStringLiteral("The instrument asks: %1").arg(startupText(m_question))
                : warm > 0 ? QStringLiteral("Deuterium lamp warming up: %1 s").arg(int(std::ceil(warm)))
                : stepShown() ? QStringLiteral("Instrument: %1").arg(startupText(m_progress))
                              : QStringLiteral("Ready");
    st->activity = m_scanning ? QStringLiteral("scanning") : m_searching ? QStringLiteral("moving") : QString();
    st->wavelengthNm = m_lastNm;
    // a reading older than 3 s is not shown as the present one (the instrument went quiet, the port still open)
    const bool fresh = m_liveCount && (m_scanning || m_liveAge.elapsed() < scaled(3000));
    st->reading = fresh ? m_live.absorbance() - zeroAt(m_lastNm) : NAN;
    st->readingOrdinate = kAbs;
    QJsonObject x;
    x["lamps"] = lampState();
    x["channels"] = m_channels;
    if (m_progress >= 0) x["startup_step"] = startupText(m_progress);   // information only
    if (m_liveCount && !fresh) x["readings"] = QStringLiteral("none for %1 s").arg(m_liveAge.elapsed() / 1000.0 / simScale(m_io), 0, 'f', 0);
    if (std::isfinite(m_zero)) {
        x["zero"] = m_zero;
        x["zero_nm"] = m_zeroNm;
    }
    static const char* names[] = {"cells", "present_cell", "colour_filter", "wavelength_drive", "converters",
                                  "d2_energy", "w_energy", "calibration_656nm", "auto_sipper", "memory_backup"};
    QJsonObject items;
    for (auto it = m_items.begin(); it != m_items.end(); ++it)
        if (it.key() >= 0 && it.key() < 10) items[names[it.key()]] = it.value();
    if (!items.isEmpty()) x["items"] = items;
    QStringList warnings;
    if (m_warnRange) warnings << QStringLiteral("Wavelength out of range: restart the instrument.");
    if (m_warnD2) warnings << QStringLiteral("Deuterium lamp energy too low.");
    if (serialMatch(m_selectedSerial, m_text0A) == "mismatch") warnings << serialMismatchText(m_selectedSerial, m_text0A);
    if (!warnings.isEmpty()) {
        x["warning"] = warnings.join(' ');
        x["warnings"] = QJsonArray::fromStringList(warnings);
    }
    st->extra = x;
}

bool VwrDriver::status(InstrumentStatus* st, QString* error) {
    receive(scaled(50));
    if (m_io->lost()) {
        if (error) *error = QStringLiteral("The connection was lost. Check the cable and connect again.");
        return false;
    }
    fill(st);
    if (m_linkEnded) return linkLost(error);   // the instrument left PC mode: the session drops the connection
    if (m_question) {   // reaches the window's No/Cancel question, as at connect
        if (error) *error = questionError(m_question);
        return false;
    }
    return true;
}

bool VwrDriver::readValue(InstrumentStatus* st, QString* error) {
    Reading r;
    if (!ready(error) || !freshReading(&r, error)) return false;
    st->reading = r.absorbance() - zeroAt(m_lastNm);
    st->readingOrdinate = kAbs;
    st->wavelengthNm = m_lastNm;
    return true;
}

bool VwrDriver::gotoWavelength(double nm, QString* error) {
    if (!(nm >= 190 && nm <= 1100)) {
        if (error) *error = QStringLiteral("the range is 190 to 1100 nm");
        return false;
    }
    if (!ready(error)) return false;
    const quint32 target = quint32(std::lround(nm * 10));
    const double want = target / 10.0;
    m_acks.remove(0x17);
    const qint64 seq = m_posSeq;
    if (!sendCmd(0x17, u32(target), error)) return false;
    connectStep(QStringLiteral("going to %1 nm").arg(nm, 0, 'f', 1));
    // done: FF 17 and the last known position at the target (17/18, or a reading with its wavelength); as in the
    // vendor program, a position known before the command counts if no new one came (already there)
    const auto there = [this, want] { return std::isfinite(m_lastNm) && std::abs(m_lastNm - want) <= 0.1 + 1e-9; };
    // the vendor program waits for "arrived" without a limit; here: 60 s
    if (!waitFor([this] { return m_acks.contains(0x17); }, scaled(60000), error,
                 QStringLiteral("The instrument did not report reaching %1 nm.").arg(nm, 0, 'f', 1)))
        return false;
    QString e;
    if (!waitFor(there, scaled(2000), &e, {})) {
        if (!e.isEmpty()) {   // stopped, or the connection lost
            if (error) *error = e;
            return false;
        }
        if (error)
            *error = std::isfinite(m_lastNm) && m_posSeq > seq
                         ? QStringLiteral("The instrument stopped at %1 nm instead of %2 nm.").arg(m_lastNm).arg(want)
                         : QStringLiteral("The instrument reported arriving but not at %1 nm.").arg(want);
        return false;
    }
    Reading r;
    return freshReading(&r, error);   // the next reading is at the new wavelength
}

bool VwrDriver::autoZero(QString* error) {
    if (!ready(error)) return false;
    const qint64 n = m_liveCount;   // armed for the next 22 before 16 goes out, as in the vendor program
    if (!sendCmd(0x16, {}, error)) return false;   // the old zero stays
    if (!waitFor([this, n] { return m_liveCount > n; }, scaled(3000), error, QStringLiteral("The instrument sends no readings.")))
        return false;
    m_zero = m_live.absorbance();
    m_zeroNm = m_lastNm;
    m_zeroNewer = true;   // the newest blank: it replaces the baseline scan where it was taken (zeroAt)
    return true;
}

bool VwrDriver::setLamp(const QString& key, bool on, QJsonObject* state, QString* error) {
    if (key != "d2" && key != "w") {
        if (error) *error = QStringLiteral("lamp: d2 or w");
        return false;
    }
    receive(0);
    if (!m_linked) {
        if (error) *error = QStringLiteral("The instrument is not linked. Connect again.");
        return false;
    }
    if (m_question) {
        if (error) *error = questionError(m_question);
        return false;
    }
    if (m_scanning) {
        if (error) *error = QStringLiteral("a scan is running");
        return false;
    }
    const bool d2 = key == "d2";
    const int lamp = d2 ? 0 : 1;
    int& now = d2 ? m_d2 : m_w;
    const qint64 seen = m_lampSeq[lamp];
    if (!sendCmd(0x11, QByteArray(1, char(lamp)) + char(on ? 1 : 0), error)) return false;   // the state known stays
    now = -1;
    if (d2) {   // measuring waits 30 s from the switch-on command (vendor program); without an answer the lamp may be on
        if (on) m_d2On.start();
        else m_d2On.invalidate();
    }
    if (!waitFor([this, lamp, seen] { return m_lampSeq[lamp] > seen; }, scaled(3000), error,
                 QStringLiteral("The instrument did not report the lamp's state.")))
        return false;
    if (d2 && now == 0) m_d2On.invalidate();   // reported off: nothing to wait for
    if (now != (on ? 1 : 0)) {
        if (error) *error = QStringLiteral("The instrument reports the %1 lamp %2.")
                                .arg(d2 ? QStringLiteral("deuterium") : QStringLiteral("tungsten"),
                                     now ? QStringLiteral("on") : QStringLiteral("off"));
        return false;
    }
    if (state) *state = lampState();
    return true;
}

// ======================================================================= driver: scans

// What a live reading at nm is corrected by: the baseline scan there (the session keeps it only when it is the blank
// it names), else the auto zero, else nothing.
double VwrDriver::zeroAt(double nm) const {
    if (m_zeroMode == Zero::None) return 0;
    if (m_zeroMode == Zero::Baseline) {   // the grating up to one step (0.1 nm) past an end of the baseline: that end
        if (!std::isfinite(nm) || m_baseline.x.size() < 2) return NAN;
        const double lo = std::min(m_baseline.x.first(), m_baseline.x.last()), hi = std::max(m_baseline.x.first(), m_baseline.x.last());
        return nm >= lo - 0.1 - 1e-9 && nm <= hi + 0.1 + 1e-9 ? baselineAt(std::clamp(nm, lo, hi)) : NAN;
    }
    // an auto zero taken after the baseline scan is the newer blank at its wavelength (within 0.1 nm)
    if (m_zeroNewer && std::isfinite(m_zero) && std::isfinite(nm) && std::abs(nm - m_zeroNm) <= 0.1 + 1e-9) return m_zero;
    const double b = std::isfinite(nm) ? baselineAt(nm) : NAN;
    return std::isfinite(b) ? b : std::isfinite(m_zero) ? m_zero : 0;
}

void VwrDriver::clearZero() {
    m_zero = m_zeroNm = NAN;
    m_zeroNewer = false;
}

double VwrDriver::baselineAt(double nm) const {
    const QVector<double>&x = m_baseline.x, &y = m_baseline.y;   // downward (a scan), or upward (a loaded one)
    if (x.size() < 2 || x.size() != y.size()) return NAN;
    const bool down = x.first() > x.last();
    if (nm > std::max(x.first(), x.last()) + 0.011 || nm < std::min(x.first(), x.last()) - 0.011) return NAN;
    int lo = 0, hi = int(x.size()) - 1;
    while (hi - lo > 1) {
        const int m = (lo + hi) / 2;
        ((down ? x[m] >= nm : x[m] <= nm) ? lo : hi) = m;
    }
    const double t = std::min(1.0, std::max(0.0, (nm - x[lo]) / (x[hi] - x[lo])));
    return y[lo] + t * (y[hi] - y[lo]);
}

bool VwrDriver::rawScan(const ScanParams& p, bool isBaseline, Spectrum* out, const ProgressFn& progress,
                        const std::atomic_bool& stop, QString* error) {
    if (!validate(p, error) || !ready(error)) return false;
    const ScanRange r = rangeOf(p);
    const quint8 filter = filterOf(p.speed);
    // the instrument starts a scan only from the high end: from below it ignored 33 (12-30, at 350 and 500 nm for a
    // 700 nm start, the display not moving). So it goes there first, as a go to.
    if (!(std::isfinite(m_lastNm) && std::abs(m_lastNm - r.hi / 10.0) <= 0.1 + 1e-9) && !gotoWavelength(r.hi / 10.0, error))
        return false;
    if (!sendCmd(0x30, u32(quint32(r.hi)) + u32(quint32(r.lo)) + u16(quint16(r.step)) + u16(quint16(r.step)) +
                           QByteArray(1, char(filter)), error))
        return false;
    listen(std::max(1, int(500 * simScale(m_io))));   // 0.5 s, as in the test script that started scans
    m_points.clear();
    m_scanStarted = m_scanEnded = false;
    m_expected = r.points;
    m_scanning = true;
    const auto end = [this] { m_scanning = false; };
    if (!sendCmd(0x33, {}, error)) return end(), false;
    m_lastNm = NAN;   // the grating moves: known again from the points, or the last one at the end
    connectStep(QStringLiteral("scanning"));
    // the instrument first drives to the high end (8 s from 400 to 700 nm on the instrument, longer from further away)
    if (!waitFor([this, &stop] { return m_scanStarted || stop; }, scaled(60000), error,
                 QStringLiteral("The instrument did not start the scan."))) {
        sendCmd(0x04, {}, nullptr);
        return end(), false;
    }
    const bool withBase = !isBaseline && std::isfinite(baselineAt(r.hi / 10.0)) && std::isfinite(baselineAt(r.lo / 10.0));
    // a point reported a little outside the baseline's ends (both ends are inside it) takes the end's value
    const double bLo = withBase ? std::min(m_baseline.x.first(), m_baseline.x.last()) : 0,
                 bHi = withBase ? std::max(m_baseline.x.first(), m_baseline.x.last()) : 0;
    Spectrum s;
    s.instrument = kind();
    s.ordinate = kAbs;
    s.time = QDateTime::currentDateTime();
    QElapsedTimer quiet, shown;
    quiet.start();
    shown.start();
    int taken = 0;
    bool stopped = false, lostAtEnd = false, endedAtEnd = false;
    while (true) {
        receive(20);
        while (taken < m_points.size() && s.size() < r.points) {
            const Reading& q = m_points[taken++];
            const double nm = std::isfinite(q.nm) ? q.nm : (r.hi - s.size() * r.step) / 10.0;
            s.x.append(nm);
            s.y.append(q.absorbance(true) - (withBase ? baselineAt(std::clamp(nm, bLo, bHi)) : 0));
            quiet.restart();
        }
        if (progress && (shown.elapsed() > 200 || s.size() == r.points)) {
            shown.restart();
            progress(s.size(), r.points, s);
        }
        if (m_scanEnded) break;
        if (s.size() >= r.points) {   // all points: the end (38) still comes, and is taken before anything else
            QString e;   // a missing end frame is noted; a lost connection is reported (the points are kept)
            if (!waitFor([this] { return m_scanEnded; }, scaled(2000), &e, {})) {
                if (m_io->lost()) lostAtEnd = true;
                else if (m_linkEnded) endedAtEnd = true;
                else m_io->note(QStringLiteral("no scan end (38) after the last point"));
            }
            break;
        }
        if (stop || cancelled()) {
            sendCmd(0x04, {}, nullptr);
            listen(std::max(1, int(100 * simScale(m_io))));
            stopped = true;
            break;
        }
        if (quiet.elapsed() > scaled(15000)) {
            sendCmd(0x04, {}, nullptr);
            end();
            if (error) *error = QStringLiteral("The scan stopped: no point for 15 s.");
            return false;
        }
        if (m_io->lost()) {
            end();
            if (error) *error = QStringLiteral("The connection was lost. Check the cable and connect again.");
            return false;
        }
        if (m_linkEnded) {   // the instrument left PC mode (the port still open)
            end();
            return linkLost(error);
        }
    }
    // the end frame and the end of the link (or of the port) in one batch: the link is lost all the same
    if (!lostAtEnd && !endedAtEnd) {
        if (m_io->lost()) lostAtEnd = true;
        else if (m_linkEnded) endedAtEnd = true;
    }
    end();
    // where the grating is now: at the last point of a whole scan; unknown after a stop (until it reports)
    if (!stopped && !s.isEmpty() && s.size() >= r.points) m_lastNm = s.x.last();
    else m_lastNm = NAN;
    if (s.isEmpty()) {
        if (error) *error = stopped ? QStringLiteral("stopped before the first point") : QStringLiteral("The scan gave no points.");
        return false;
    }
    stopped = stopped || s.size() < r.points;
    s.meta["start_nm"] = r.hi / 10.0;
    s.meta["end_nm"] = r.lo / 10.0;
    s.meta["step_nm"] = r.step / 10.0;
    s.meta["speed"] = p.speed.isEmpty() ? QStringLiteral("fast") : p.speed;
    s.meta["filter"] = filter;
    if (!isBaseline) {
        s.meta["zero"] = withBase ? QStringLiteral("baseline") : QStringLiteral("none");
        if (withBase) s.meta["baseline_time"] = m_baseline.time.toString(Qt::ISODate);
        else if (!m_baseline.isEmpty()) s.meta["note"] = QStringLiteral("the baseline has another range and was not used");
        else s.meta["note"] = QStringLiteral("no baseline was taken: the absorbance includes the empty beam's");
    }
    if (stopped) s.meta["stopped"] = true;
    *out = s;
    if (lostAtEnd) {
        if (error) *error = QStringLiteral("The connection was lost. Check the cable and connect again.");
        return false;
    }
    if (endedAtEnd) return linkLost(error);   // the points are kept
    if (stopped) {
        if (error) *error = QStringLiteral("stopped after %1 of %2 points").arg(s.size()).arg(r.points);
        return false;
    }
    return true;
}

bool VwrDriver::scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
                     QString* error) {
    return rawScan(p, false, out, progress, stop, error);
}

bool VwrDriver::baseline(const ScanParams& p, const ProgressFn& progress, const std::atomic_bool& stop, QString* error) {
    Spectrum s;
    if (!rawScan(p, true, &s, progress, stop, error)) return false;
    m_baseline = s;
    m_zeroNewer = false;   // the newest blank: the baseline scan
    return true;
}

bool VwrDriver::kinetics(double stepS, int points, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
                         QString* error) {
    if (!(stepS >= 0.1 && stepS <= 60) || points < 1) {
        if (error) *error = QStringLiteral("step 0.1 to 60 s, at least one point");
        return false;
    }
    if (!ready(error)) return false;
    Reading r;
    if (!freshReading(&r, error)) return false;
    Spectrum s;
    s.instrument = kind();
    s.ordinate = kAbs;
    s.time = QDateTime::currentDateTime();
    s.meta["x"] = QStringLiteral("time_s");
    s.meta["wavelength_nm"] = m_lastNm;
    s.meta["step_s"] = stepS;
    const double tickMs = stepS * 1000 * simScale(m_io);
    qint64 lastCount = -1;   // m_liveCount at the last point
    QElapsedTimer t;
    t.start();
    for (int i = 0; i < points; ++i) {
        while (t.elapsed() < i * tickMs) {
            if (stop || cancelled()) break;
            receive(std::max(1, std::min(20, int(i * tickMs - t.elapsed()))));
        }
        if (stop || cancelled()) break;
        receive(0);
        if (m_io->lost() || !m_linked) {   // the last reading would only repeat
            *out = s;
            if (error)
                *error = m_io->lost() ? QStringLiteral("The connection was lost. Check the cable and connect again.")
                                      : QStringLiteral("The instrument ended the link. Connect again.");
            return false;
        }
        if (m_liveCount == lastCount) {   // none since the last point: wait for the next (never the same one twice)
            Reading fresh;
            QString e;
            if (!freshReading(&fresh, &e, &stop)) {
                if (e == QStringLiteral("stopped")) break;
                *out = s;
                if (error) *error = e;
                return false;
            }
            if (stop) break;
        }
        lastCount = m_liveCount;
        s.x.append(i * stepS);
        s.y.append(m_live.absorbance() - zeroAt(m_lastNm));   // as a single reading: the baseline or the auto zero
        if (progress) progress(s.size(), points, s);
    }
    *out = s;
    if (s.size() < points) {
        if (error) *error = QStringLiteral("stopped after %1 of %2 points").arg(s.size()).arg(points);
        return false;
    }
    return true;
}

}  // namespace uvvis
