// The GBC .UVD reader: files built here (no real ones), the kinds that exist, and every sort of damage.
#include "core/gbc.h"
#include "core/openfile.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <cmath>
#include <cstring>
#include <random>

using namespace uvvis;

namespace {

struct Uvd {   // laid out as protocols/gbc-920.md says
    double start = 400, step = 0.5;
    QVector<double> y{0.1, 0.2, 0.3, -0.05, 1.5};
    QByteArray xUnit = "nm", yUnit = "Abs", date = "03/04/11", time = "09:15:07", title = "made-up dye";
    QByteArray text = "Date: 11-03-04 Time: 09:15:07\r\nDBUV INSTRUMENT \r\nMeasuring mode: Absorbance\r\nScanSpeed: 50.0\r\nSlitWidth: 2.0\r\n";
    QByteArray settings = "[DEVICE]\r\nDEV=SG9XX\r\n\r\n[PARAM]\r\nSLIT=2.000000\r\nSPEED=50.000000\r\nD2W=300.000000\r\n";
    QByteArray peaks;
    QByteArray bytes() const {
        QByteArray h(0x200, '\0');
        const auto f64 = [&h](int off, double d) {
            quint64 u;
            std::memcpy(&u, &d, 8);
            qToLittleEndian(u, h.data() + off);
        };
        h[0] = 'W';
        h[1] = 'U';
        h[2] = char(0x96);
        f64(0x06, start);
        f64(0x0e, start + step * (int(y.size()) - 1));
        f64(0x16, step);
        h.replace(0x76, date.size(), date);
        h.replace(0x7f, time.size(), time);
        h.replace(0xfa, xUnit.size(), xUnit);
        h.replace(0x10e, yUnit.size(), yUnit);
        qToLittleEndian(quint32(y.size()), h.data() + 0x136);
        quint32 at = 0x200 + 4 * quint32(y.size());
        int k = 0x142;
        for (const QByteArray& s : {title, text, settings, peaks}) {
            qToLittleEndian(at, h.data() + k);
            qToLittleEndian(quint32(s.size()), h.data() + k + 4);
            at += quint32(s.size());
            k += 8;
        }
        QByteArray d(4 * int(y.size()), '\0');
        for (int i = 0; i < y.size(); ++i) qToLittleEndian(qint32(std::lround(y[i] * 16777216.0)), d.data() + 4 * i);
        return h + d + title + text + settings + peaks;
    }
};

bool put(const QString& path, const QByteArray& b) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(b) == b.size();
}

}  // namespace

class TestGbc : public QObject {
    Q_OBJECT
private slots:
    void absorbance() {
        Spectrum s;
        QString e;
        const Uvd u;
        QVERIFY2(parseGbcUvd(u.bytes(), "a.UVD", &s, &e), qPrintable(e));
        QCOMPARE(s.size(), 5);
        QCOMPARE(s.ordinate, kAbs);
        QCOMPARE(s.x.first(), 400.0);
        QCOMPARE(s.x.last(), 402.0);
        for (int i = 0; i < 5; ++i) QVERIFY(std::abs(s.y[i] - u.y[i]) < 1e-7);
        QCOMPARE(s.title, QString("made-up dye"));
        QCOMPARE(s.time, QDateTime(QDate(2011, 3, 4), QTime(9, 15, 7)));   // month first
        QCOMPARE(s.meta["slit_nm"].toDouble(), 2.0);
        QCOMPARE(s.meta["speed_nm_min"].toDouble(), 50.0);
        QCOMPARE(s.meta["lamp_change_nm"].toDouble(), 300.0);
        QCOMPARE(s.meta["step_nm"].toDouble(), 0.5);
        QVERIFY(!s.meta.contains("processing"));
        QCOMPARE(fileSettings(s), QString::fromUtf8("2011-03-04 · slit 2 nm · 50 nm/min"));
        QVERIFY(fileSettingsDetail(s).contains("Lamp change: 300 nm"));
    }
    void otherKinds() {
        Spectrum s;
        QString e;
        Uvd u;
        u.yUnit = "T";   // a fraction: shown in percent
        u.y = {0.25, 0.5};
        QVERIFY(parseGbcUvd(u.bytes(), "t.UVD", &s, &e));
        QCOMPARE(s.ordinate, kPercentT);
        QVERIFY(std::abs(s.y[1] - 50) < 1e-5);
        u.yUnit = "%T";   // %T / 25: 100 % is 4.0
        u.y = {2.0, 4.0};
        QVERIFY(parseGbcUvd(u.bytes(), "p.UVD", &s, &e));
        QCOMPARE(s.ordinate, kPercentT);
        QVERIFY(std::abs(s.y[0] - 50) < 1e-5 && std::abs(s.y[1] - 100) < 1e-5);
        u.yUnit = "Norm. Abs";
        QVERIFY(parseGbcUvd(u.bytes(), "n.UVD", &s, &e));
        QCOMPARE(s.ordinate, kRaw);
        QCOMPARE(s.meta["unit"].toString(), QString("Norm. Abs"));
        u = Uvd();
        u.settings.clear();   // the settings are then taken from the text
        u.peaks = QByteArray(768, '\0');
        u.date = "08.20.96";
        u.text = "Date: 20/08/96 Time: 09:15:07\r\nDBUV INSTRUMENT \r\nMeasuring mode: BKG\r\nScanSpeed: 1060.0\r\nSlitWidth: 1.0\r\n"
                 "08.20.96 14:53:30 some program\r\nRange cut to 215-500\r\n";
        QVERIFY(parseGbcUvd(u.bytes(), "b.UVD", &s, &e));
        QCOMPARE(s.time.date(), QDate(1996, 8, 20));
        QCOMPARE(s.meta["slit_nm"].toDouble(), 1.0);
        QCOMPARE(s.meta["speed_nm_min"].toDouble(), 1060.0);
        QCOMPARE(s.meta["measured"].toString(), QString("baseline"));
        QCOMPARE(s.meta["processing"].toString(), QString("Range cut to 215-500"));
        u.xUnit = "Celsius";
        QVERIFY(!parseGbcUvd(u.bytes(), "m.UVD", &s, &e));
        QCOMPARE(e, QString("m.UVD is a temperature curve, not a spectrum"));
        u.xUnit = "s";
        QVERIFY(!parseGbcUvd(u.bytes(), "k.UVD", &s, &e));
        QVERIFY2(e.contains("no wavelength axis"), qPrintable(e));
    }
    void opensLikeOtherFiles() {   // by name and by content; the exported files give the same spectrum back
        QTemporaryDir d;
        QString e, p;
        Uvd u;
        u.title = "line one\r\nline two\x01";
        u.step = 0.8533333539962769;
        u.settings = "[PARAM]\r\nSLIT=0.200000\r\nSPEED=1060.000000\r\nD2W=350.500000\r\n";
        u.text = "Date: x\r\nMeasuring mode: BKG\r\nRange cut to 215-500\r\n";
        for (const char* n : {"x.UVD", "x.uvd", "X", "x.2.0nm"}) {
            const QString f = d.filePath(n);
            QVERIFY(put(f, u.bytes()));
            QCOMPARE(openKind(f, &p, &e), QString("spectrum"));
            Spectrum s;
            QVERIFY2(readSpectrumFile(f, &s, &e), qPrintable(e));
            QCOMPARE(s.title, QString("line one line two"));
            for (const char* o : {"o.csv", "o.jdx"}) {
                Spectrum b;
                QVERIFY(saveSpectrumFile(s, d.filePath(o), &e));
                QVERIFY2(readSpectrumFile(d.filePath(o), &b, &e), qPrintable(e));
                QCOMPARE(b.size(), s.size());
                QVERIFY(std::abs(b.y[4] - s.y[4]) < 1e-6);
                QCOMPARE(b.title, s.title);
                QCOMPARE(b.time, s.time);
                QCOMPARE(fileSettings(b), fileSettings(s));
                QCOMPARE(fileSettingsDetail(b), fileSettingsDetail(s));
            }
        }
        u.title.clear();   // then the file's name
        QVERIFY(put(d.filePath("blank.UVD"), u.bytes()));
        QVERIFY(put(d.filePath(".UVD"), u.bytes()));
        Spectrum s;
        QVERIFY(readSpectrumFile(d.filePath("blank.UVD"), &s, &e));
        QCOMPARE(s.title, QString("blank"));
        QVERIFY(readSpectrumFile(d.filePath(".UVD"), &s, &e));
        QCOMPARE(s.title, QString(".UVD"));
    }
    void notSpectra() {
        QTemporaryDir d;
        Spectrum s;
        QString e;
        const auto why = [&](const QByteArray& b) {
            const QString f = d.filePath("f.UVD");
            e.clear();
            return put(f, b) && !readSpectrumFile(f, &s, &e) ? e : QString("read");
        };
        QCOMPARE(why({}), QString("f.UVD is empty"));
        QVERIFY(why("0.034461  \r\n0.034812  \r\n").contains("without wavelengths"));
        QCOMPARE(why("hello"), QString("f.UVD is not a GBC spectrum"));
        QVERIFY(!readSpectrumFile(d.filePath("none.UVD"), &s, &e));
        QVERIFY(!readSpectrumFile(d.path(), &s, &e));
        QVERIFY(QDir().mkdir(d.filePath("dir.UVD")));
        QVERIFY(!readSpectrumFile(d.filePath("dir.UVD"), &s, &e));
    }
    void damaged() {
        Spectrum s;
        QString e;
        const QByteArray good = Uvd().bytes();
        for (int n = 0; n < good.size(); ++n) {
            e.clear();
            QVERIFY(!parseGbcUvd(good.left(n), "c.UVD", &s, &e));
            QVERIFY(!e.isEmpty());
        }
        QVERIFY(!parseGbcUvd(good.left(good.size() - 1), "c.UVD", &s, &e));
        QVERIFY2(e.contains("cut short"), qPrintable(e));
        QVERIFY(!parseGbcUvd(good + "x", "c.UVD", &s, &e));
        for (const quint32 n : {0u, 1u, 4u, 6u, 0x3fffffffu, 0x40000000u, 0x7fffffffu, 0xffffffffu}) {
            QByteArray b = good;   // a point count that is not true: nothing is allocated for it
            qToLittleEndian(n, b.data() + 0x136);
            QVERIFY(!parseGbcUvd(b, "n.UVD", &s, &e));
            qToLittleEndian(quint32(0x200 + 4 * n), b.data() + 0x142);
            QVERIFY(!parseGbcUvd(b, "n.UVD", &s, &e));
        }
        for (const int off : {0x06, 0x0e, 0x16})   // wavelengths: not a number, infinite, zero, negative, huge
            for (const double v : {double(NAN), double(INFINITY), 0.0, -1.0, 1e300}) {
                QByteArray b = good;
                quint64 u;
                std::memcpy(&u, &v, 8);
                qToLittleEndian(u, b.data() + off);
                QVERIFY(!parseGbcUvd(b, "w.UVD", &s, &e));
            }
        for (const double share : {0.49, -0.49, 0.1}) {   // an end that is not where the last point is
            QByteArray b = good;
            const double end = 402 + share * 0.5;
            quint64 u;
            std::memcpy(&u, &end, 8);
            qToLittleEndian(u, b.data() + 0x0e);
            QVERIFY(!parseGbcUvd(b, "w.UVD", &s, &e));
        }
        {   // five points on one spot (a step far below any instrument's): the plot could not draw its axis
            QByteArray b = good;
            const double v[] = {400.0, 400.00000000000006, 1e-14};
            const int at[] = {0x06, 0x0e, 0x16};
            for (int i = 0; i < 3; ++i) {
                quint64 u;
                std::memcpy(&u, &v[i], 8);
                qToLittleEndian(u, b.data() + at[i]);
            }
            QVERIFY(!parseGbcUvd(b, "w.UVD", &s, &e));
        }
        std::mt19937 rng(920);   // anything else: an answer, never a crash
        for (int i = 0; i < 20000; ++i) {
            QByteArray b = good;
            for (int k = int(rng() % 8); k >= 0; --k) b[int(rng() % quint32(i % 2 ? 0x162 : b.size()))] = char(rng());
            e.clear();
            const bool ok = parseGbcUvd(b, "r.UVD", &s, &e);
            QCOMPARE(e.isEmpty(), ok);
            QVERIFY(s.x.size() == s.y.size() && s.size() <= 5);
        }
    }
};

QTEST_GUILESS_MAIN(TestGbc)
#include "test_gbc.moc"
