// Spectra and files: .SPC (synthetic fixture), CSV, JCAMP-DX, A <-> %T, A from a background.
#include "core/datastore.h"
#include "core/spectrum.h"
#include "core/openfile.h"

#include <random>

#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <cstring>

using namespace uvvis;

class TestSpectrum : public QObject {
    Q_OBJECT
private slots:
    void ownFilesOpenAgain() {   // File > Open: JCAMP-DX, the all-spectra sheet and a sidecar give back what was saved
        QTemporaryDir d;
        Spectrum s;
        s.title = "dye_001";
        s.ordinate = kAbs;
        s.instrument = "uv2101pc";
        for (int i = 0; i < 11; ++i) { s.x << 400 + 10 * i; s.y << 0.1 * i; }
        s.y[3] = NAN;
        QString e;
        const QString jdx = d.filePath("dye_001.jdx");
        QVERIFY(saveSpectrumFile(s, jdx, &e));
        Spectrum b;
        QVERIFY2(readSpectrumFile(jdx, &b, &e), qPrintable(e));
        QCOMPARE(b.size(), 11);
        QCOMPARE(b.title, QStringLiteral("dye_001"));
        QCOMPARE(b.ordinate, kAbs);
        QCOMPARE(b.x[10], 500.0);
        QVERIFY(qFuzzyCompare(b.y[7], 0.7));
        QVERIFY(std::isnan(b.y[3]));
        {   // %T round trip (written as a fraction), and another program's file: comments, several pairs a line, 1/cm
            Spectrum t = s;
            t.ordinate = kPercentT;
            for (double& v : t.y) v = 50;
            QVERIFY(saveSpectrumFile(t, d.filePath("t.jdx"), &e));
            Spectrum tb;
            QVERIFY2(readSpectrumFile(d.filePath("t.jdx"), &tb, &e), qPrintable(e));
            QCOMPARE(tb.ordinate, kPercentT);
            QVERIFY(qFuzzyCompare(tb.y[0], 50.0));
            QFile o(d.filePath("other.jdx"));
            QVERIFY(o.open(QIODevice::WriteOnly));
            o.write("##TITLE=x\r\n##JCAMP-DX=4.24\r\n##XUNITS=1/CM\r\n##YUNITS=TRANSMITTANCE\r\n##XYPOINTS=(XY..XY)\r\n"
                    "25000, 0.5; 20000, 0.25 $$ two pairs\r\n$$ a comment line\r\n12500, 1\r\n##END=\r\n");
            o.close();
            Spectrum ob;
            QVERIFY2(readSpectrumFile(o.fileName(), &ob, &e), qPrintable(e));
            QCOMPARE(ob.size(), 3);
            QVERIFY(qFuzzyCompare(ob.x[0], 400.0));   // ascending nm
            QVERIFY(qFuzzyCompare(ob.x[2], 800.0));
            QVERIFY(qFuzzyCompare(ob.y[1], 25.0));    // %
        }
        // the all-spectra sheet
        Spectrum t = s;
        t.x.removeFirst();
        t.y.removeFirst();
        QFile w(d.filePath("2026-12-13_all_spectra.csv"));
        QVERIFY(w.open(QIODevice::WriteOnly));
        w.write(DataStore::wideCsv({s, t}, {"a", "b, two"}));
        w.close();
        QCOMPARE(openKind(w.fileName(), nullptr, &e), QStringLiteral("spectra"));
        QList<Spectrum> v;
        QVERIFY2(readWideCsv(w.fileName(), &v, &e), qPrintable(e));
        QCOMPARE(v.size(), 2);
        QCOMPARE(v[1].title, QStringLiteral("b, two"));
        QCOMPARE(v[0].size(), 10);   // the missing point left out
        QCOMPARE(v[1].x.first(), 410.0);
        // a sidecar opens its data file
        const QString csv = d.filePath("dye_002.csv");
        QVERIFY(saveSpectrumFile(s, csv, &e));
        QFile j(d.filePath("dye_002.json"));
        QVERIFY(j.open(QIODevice::WriteOnly));
        j.write(R"({"software": "LibreUVVis 0.7.9", "kind": "spectrum"})");
        j.close();
        QString path;
        QCOMPARE(openKind(j.fileName(), &path, &e), QStringLiteral("spectrum"));
        QCOMPARE(path, csv);
        QFile other(d.filePath("x.json"));
        QVERIFY(other.open(QIODevice::WriteOnly));
        other.write("{}");
        other.close();
        QVERIFY(openKind(other.fileName(), nullptr, &e).isEmpty());
    }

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

    void foreignUnits() {   // the same spectrum (T 0.10 at 500 nm) as other programs may write it
        QTemporaryDir d;
        auto open = [&d](const char* name, const QByteArray& text) {
            QFile f(d.filePath(name));
            if (f.open(QIODevice::WriteOnly)) f.write(text);
            f.close();
            Spectrum s;
            readSpectrumFile(f.fileName(), &s, nullptr);
            return s;
        };
        auto jdx = [](const QByteArray& xu, const QByteArray& yu, const QByteArray& xy) {
            return "##TITLE=t\n##JCAMP-DX=4.24\n##XUNITS=" + xu + "\n##YUNITS=" + yu + "\n##XYPOINTS=(XY..XY)\n" + xy + "\n##END=\n";
        };
        const struct { const char* xu; const char* yu; const char* xy; } files[] = {
            {"NANOMETERS", "TRANSMITTANCE", "400, 0.9\n500, 0.1"}, {"NANOMETERS", "TRANSMITTANCE", "400, 90\n500, 10"},
            {"NANOMETERS", "PERCENT TRANSMITTANCE", "400, 90\n500, 10"}, {"NANOMETERS", "%T", "400, 90\n500, 10"},
            {"NANOMETERS", "% TRANSMITTANCE", "400, 90\n500, 10"}, {"NANOMETERS", "% T", "400, 0.9\n500, 10"},
            {"NANOMETERS", "TRANSMITTANCE (%)", "400, 0.9\n500, 10"}, {"NANOMETERS", "Transmittance", "400, 1.4\n500, 0.1"},
            {"MICROMETERS", "TRANSMITTANCE", "0.4, 0.9\n0.5, 0.1"}};
        for (const auto& k : files) {
            const Spectrum s = open("a.jdx", jdx(k.xu, k.yu, k.xy));
            Spectrum a;
            QVERIFY2(s.convertedTo(kAbs, &a), k.yu);
            QVERIFY2(std::abs(valueAt(a, 500) - 1.0) < 1e-9, k.yu);
        }
        // a dark sample in percent under the name of the fraction: 8 %T is A 1.097, not below 0
        Spectrum dark;
        QVERIFY(open("d.jdx", jdx("NANOMETERS", "TRANSMITTANCE", "400, 1\n500, 8")).convertedTo(kAbs, &dark));
        QVERIFY(std::abs(valueAt(dark, 500) - 1.0969) < 1e-4);
        // one noisy point above 1.5 among many does not make a fraction a percentage
        QByteArray many;
        for (int i = 0; i < 300; ++i) many += QByteArray::number(300 + i) + (i == 0 ? ", 3\n" : ", 0.5\n");
        QVERIFY(std::abs(valueAt(open("n.jdx", jdx("NANOMETERS", "TRANSMITTANCE", many)), 500) - 50) < 1e-9);
        // nowhere above 1.5 %: fraction or percent cannot be told, so the standard's fraction is taken and the file says so
        QVERIFY(open("u.jdx", jdx("NANOMETERS", "TRANSMITTANCE", "400, 0.9\n500, 0.1")).meta["unit_note"].toString().contains("fraction"));
        QVERIFY(!open("p.jdx", jdx("NANOMETERS", "TRANSMITTANCE", "400, 1\n500, 8")).meta.contains("unit_note"));
        QCOMPARE(open("r.csv", "nm,Reflectance %\n400,50\n500,60\n").ordinate, QStringLiteral("%R"));   // was taken as A
    }
    void measuredPointBesideGap() {   // a measured point is read although its neighbour has no value (no light)
        Spectrum s;
        s.x = {500, 501, 502, 503};
        s.y = {0.4, NAN, 0.6, 0.8};
        QCOMPARE(valueAt(s, 502), 0.6);
        QCOMPARE(valueAt(s, 500), 0.4);
        QCOMPARE(valueAt(s, 502.5), 0.7);
        QVERIFY(std::isnan(valueAt(s, 501)));
        QVERIFY(std::isnan(valueAt(s, 501.5)));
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
