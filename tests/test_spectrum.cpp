// Spectra and files: .SPC (synthetic fixture), CSV, JCAMP-DX, A <-> %T, A from a background.
#include "core/datastore.h"
#include "core/spectrum.h"

#include <random>

#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <cstring>

using namespace uvvis;

class TestSpectrum : public QObject {
    Q_OBJECT
private slots:
    void lambdaMaxOnlyOnABand() {
        std::mt19937 rng(7);
        std::normal_distribution<double> noise(0.0, 0.002);
        Spectrum flat, band, slope;
        for (int i = 0; i <= 400; ++i) {
            const double nm = 800 - i, n = noise(rng);
            flat.x << nm, flat.y << 0.05 + n;
            band.x << nm, band.y << 0.05 + n + 0.3 * std::exp(-std::pow((nm - 520) / 15, 2));
            slope.x << nm, slope.y << 0.05 + 0.002 * i + n;
        }
        double lm = 0, am = 0;
        QVERIFY(!lambdaMax(flat, &lm, &am));
        QVERIFY(std::isnan(lm) && std::isnan(am));
        QVERIFY(!lambdaMax(slope, &lm, &am));   // rises to the window edge: no band
        QVERIFY(lambdaMax(band, &lm, &am));
        QVERIFY(std::abs(lm - 520) < 3);
        QVERIFY(std::abs(am - 0.35) < 0.02);
    }
    void spcFixture() {
        Spectrum s;
        QString e;
        QVERIFY2(readShimadzuSpc(TEST_DATA "/synthetic.SPC", &s, &e), qPrintable(e));
        QCOMPARE(s.size(), 21);
        QCOMPARE(s.x.first(), 800.0);
        QCOMPARE(s.x.last(), 790.0);
        QCOMPARE(s.x[1], 799.5);
        QVERIFY(std::abs(s.y[0] - 0.1) < 1e-6);
        QVERIFY(std::abs(s.y[20] - 0.3) < 1e-6);
        QCOMPARE(s.ordinate, kAbs);
        QCOMPARE(s.title, QStringLiteral("synthetic"));
        QCOMPARE(s.time, QDateTime(QDate(2026, 1, 2), QTime(9, 15, 7)));
        QCOMPARE(s.meta["scale_top"].toDouble(), 2.5);
    }

    void spcRejects() {
        QFile f(TEST_DATA "/synthetic.SPC");
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray good = f.readAll();
        Spectrum s;
        QString e;
        QVERIFY(parseShimadzuSpc(good, &s, &e));
        QVERIFY(!parseShimadzuSpc(good.left(100), &s, &e));
        QVERIFY(!parseShimadzuSpc(good + "xxxx", &s, &e));   // size must be 0x78 + 4n
        QByteArray b = good;
        b[0] = 7;
        QVERIFY(!parseShimadzuSpc(b, &s, &e));
        b = good;
        qToLittleEndian<quint16>(5000, reinterpret_cast<uchar*>(b.data()) + 0x76);
        QVERIFY(!parseShimadzuSpc(b, &s, &e));
    }

    // the vendor's %T and Energy files (layout seen 2026-12-01): ordinate word at 2; Energy has 8 more header bytes
    void spcOrdinates() {
        QFile f(TEST_DATA "/synthetic.SPC");
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray abs = f.readAll();
        Spectrum s;
        QString e;
        QByteArray t = abs;
        qToLittleEndian<quint16>(1, reinterpret_cast<uchar*>(t.data()) + 2);
        QVERIFY2(parseShimadzuSpc(t, &s, &e), qPrintable(e));
        QCOMPARE(s.ordinate, kPercentT);
        QCOMPARE(s.size(), 21);
        QByteArray en = abs;
        qToLittleEndian<quint16>(3, reinterpret_cast<uchar*>(en.data()) + 2);
        en.insert(0x64, QByteArray(8, '\0'));
        // (0x76 now holds part of the date string: 12082 = "2/" in the real file, not a count)
        QVERIFY2(parseShimadzuSpc(en, &s, &e), qPrintable(e));
        QCOMPARE(s.ordinate, QStringLiteral("energy"));
        QCOMPARE(s.size(), 21);
        QVERIFY(std::abs(s.y[20] - 0.3) < 1e-6);
        QCOMPARE(s.time, QDateTime(QDate(2026, 1, 2), QTime(9, 15, 7)));
        QCOMPARE(s.meta["speed"].toString(), QStringLiteral("fast"));
        QByteArray bad = abs;
        qToLittleEndian<quint16>(9, reinterpret_cast<uchar*>(bad.data()) + 2);
        QVERIFY(!parseShimadzuSpc(bad, &s, &e));
    }

    void csvRoundTrip() {
        QTemporaryDir d;
        Spectrum s;
        s.x = {800, 799.5, 799};
        s.y = {0.5, NAN, -0.01};
        s.instrument = "uv2101pc";
        s.title = "t";
        s.meta["start_nm"] = 800.0;
        QString e;
        QVERIFY(writeCsv(s, d.filePath("a.csv"), &e));
        Spectrum r;
        QVERIFY2(readCsv(d.filePath("a.csv"), &r, &e), qPrintable(e));
        QCOMPARE(r.size(), 3);
        QCOMPARE(r.x[1], 799.5);
        QVERIFY(std::isnan(r.y[1]));
        QCOMPARE(r.y[2], -0.01);
        QCOMPARE(r.instrument, QStringLiteral("uv2101pc"));
        QCOMPARE(r.ordinate, kAbs);
        // the Lambda vendor CSV style: semicolons, comma decimals
        QFile f(d.filePath("v.csv"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("nm; %T\n500,0; 45,5\n499,0; 46,25\n");
        f.close();
        QVERIFY(readCsv(d.filePath("v.csv"), &r, &e));
        QCOMPARE(r.ordinate, kPercentT);
        QCOMPARE(r.y[1], 46.25);
        QCOMPARE(r.x[0], 500.0);
    }

    void jcamp() {
        Spectrum s;
        s.x = {800, 799};
        s.y = {0.25, 0.5};
        s.ordinate = kAbs;
        const QString j = QString::fromUtf8(toJcamp(s));
        for (const char* k : {"##TITLE=", "##JCAMP-DX=4.24", "##DATA TYPE=UV/VIS SPECTRUM", "##XUNITS=NANOMETERS",
                              "##YUNITS=ABSORBANCE", "##NPOINTS=2", "##FIRSTX=800.0000", "##LASTX=799.0000",
                              "##XYPOINTS=(XY..XY)", "800.0000, 0.25", "##END="})
            QVERIFY2(j.contains(k), k);
        Spectrum t;
        QVERIFY(s.convertedTo(kPercentT, &t));
        QVERIFY(QString::fromUtf8(toJcamp(t)).contains("##YUNITS=TRANSMITTANCE"));
        s.meta["zeroed"] = true;                       // booleans as true/false, not 0
        s.meta["nothing"] = QJsonValue();
        const QString b = QString::fromUtf8(toJcamp(s));
        QVERIFY(b.contains("##$ZEROED=true"));
        QVERIFY(!b.contains("##$NOTHING"));
    }

    void ordinates() {
        Spectrum s;
        s.x = {500, 400};
        s.y = {0, 1};
        Spectrum t, a;
        QVERIFY(s.convertedTo(kPercentT, &t));
        QCOMPARE(t.y[0], 100.0);
        QCOMPARE(t.y[1], 10.0);
        QVERIFY(t.convertedTo(kAbs, &a));
        QVERIFY(std::abs(a.y[1] - 1.0) < 1e-12);
        s.ordinate = kRaw;
        QString e;
        QVERIFY(!s.convertedTo(kAbs, &a, &e));
        QVERIFY(e.contains("background"));
    }

    void absorbanceFromBackground() {
        Spectrum bg, smp, a;
        bg.x = smp.x = {1000, 999, 998};
        bg.y = {0.2, 0.2, 0.0};
        smp.y = {0.1, 0.02, 0.0};
        bg.ordinate = smp.ordinate = kRaw;
        QString e;
        QVERIFY(absorbanceFromRatio(bg, smp, &a, &e));
        QCOMPARE(a.ordinate, kAbs);
        QVERIFY(std::abs(a.y[0] - std::log10(2.0)) < 1e-12);
        QVERIFY(std::abs(a.y[1] - 1.0) < 1e-12);
        QVERIFY(std::isnan(a.y[2]));   // no light: no number
        smp.x[1] = 998.5;
        QVERIFY(!absorbanceFromRatio(bg, smp, &a, &e));
        smp.x.removeLast();
        smp.y.removeLast();
        QVERIFY(!absorbanceFromRatio(bg, smp, &a, &e));
        smp.x = {1000, 999};   // a scan stopped part way: the first points of the background
        smp.y = {0.1, 0.02};
        QVERIFY2(absorbanceFromRatio(bg, smp, &a, &e), qPrintable(e));
        QCOMPARE(a.size(), 2);
        QVERIFY(std::abs(a.y[1] - 1.0) < 1e-12);
    }
};

QTEST_GUILESS_MAIN(TestSpectrum)
#include "test_spectrum.moc"
