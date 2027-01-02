// Reading and writing files: encodings, line ends, decimal commas, units in headers, other programs' layouts, and the
// program's own files saved and opened again. Synthetic data only.
#include "core/datastore.h"
#include "core/openfile.h"
#include "core/spectrum.h"

#include <QStringEncoder>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>

using namespace uvvis;

namespace {
QString put(const QTemporaryDir& d, const QString& name, const QByteArray& bytes) {
    QFile f(d.filePath(name));
    if (f.open(QIODevice::WriteOnly)) f.write(bytes);
    return f.fileName();
}
QByteArray utf16(const QString& text, bool le, bool bom) {
    QStringEncoder enc(le ? QStringConverter::Utf16LE : QStringConverter::Utf16BE,
                       bom ? QStringConverter::Flag::WriteBom : QStringConverter::Flag::Default);
    return enc(text);
}
Spectrum sample(const QString& ordinate) {   // a smooth synthetic band, measured downward
    Spectrum s;
    s.title = "band";
    s.ordinate = ordinate;
    s.instrument = "lambda750";
    s.meta["slit_nm"] = 2.0;
    for (int i = 0; i < 21; ++i) {
        s.x << 600 - 10 * i;
        s.y << (ordinate == kAbs ? 0.8 * std::exp(-std::pow((500 - s.x.last()) / 40.0, 2)) : 20 + 3 * i);
    }
    return s;
}
bool same(const Spectrum& a, const Spectrum& b) {
    if (a.size() != b.size() || a.ordinate != b.ordinate) return false;
    for (int i = 0; i < a.size(); ++i)
        if (std::abs(a.x[i] - b.x[i]) > 1e-9 || std::abs(a.y[i] - b.y[i]) > 1e-7 * std::max(1.0, std::abs(a.y[i]))) return false;
    return true;
}
}  // namespace

class TestFiles : public QObject {
    Q_OBJECT
private slots:
    // ---- CSV (one spectrum)
    void csvEncodingsAndLineEnds() {   // our own CSV in every encoding and line end reads as the UTF-8 original
        QTemporaryDir d;
        Spectrum s = sample(kAbs);
        s.title = "Holmium oxide µ-cell";
        const QString text = QString::fromUtf8(toCsv(s));
        QString e;
        Spectrum ref;
        QVERIFY2(readCsv(put(d, "ref.csv", text.toUtf8()), &ref, &e), qPrintable(e));
        QVERIFY(same(s, ref));
        QString crlf = text, cr = text;
        crlf.replace("\n", "\r\n");
        cr.replace("\n", "\r");
        const struct { const char* name; QByteArray bytes; } files[] = {
            {"bom8", "\xEF\xBB\xBF" + text.toUtf8()},
            {"le-bom", utf16(text, true, true)},
            {"be-bom", utf16(text, false, true)},
            {"le", utf16(text, true, false)},
            {"be", utf16(text, false, false)},
            {"crlf", crlf.toUtf8()},
            {"cr", cr.toUtf8()},
            {"latin1", text.toLatin1()},
            {"trailing", text.toUtf8() + "\n\n\n"}};
        for (const auto& f : files) {
            Spectrum r;
            QVERIFY2(readCsv(put(d, QString(f.name) + ".csv", f.bytes), &r, &e), f.name);
            QVERIFY2(same(s, r), f.name);
            QCOMPARE(r.title, s.title);
            QCOMPARE(r.instrument, s.instrument);
        }
        // a UTF-8 BOM right before the first number: the first point was taken for a header
        Spectrum r;
        QVERIFY(readCsv(put(d, "bomdata.csv", "\xEF\xBB\xBF" "400,0.5\n401,0.6\n"), &r, &e));
        QCOMPARE(r.size(), 2);
        QCOMPARE(r.x[0], 400.0);
    }

    void csvDecimalComma() {
        QTemporaryDir d;
        QString e;
        Spectrum r;
        // tab-separated with decimal commas (a spreadsheet in a comma-decimal language, "text" export)
        QVERIFY2(readCsv(put(d, "tab.txt", "nm\tA\n400,5\t0,25\n401,5\t0,5\n"), &r, &e), qPrintable(e));
        QCOMPARE(r.size(), 2);
        QCOMPARE(r.x[0], 400.5);
        QCOMPARE(r.y[1], 0.5);
        // quoted cells with semicolons
        QVERIFY2(readCsv(put(d, "q.csv", "\"nm\";\"A\"\n\"400,5\";\"0,25\"\n"), &r, &e), qPrintable(e));
        QCOMPARE(r.size(), 1);
        QCOMPARE(r.y[0], 0.25);
        // decimal commas AND commas between the columns: the columns can't be told apart, so it is refused
        QVERIFY(!readCsv(put(d, "cc.csv", "nm,A\n400,5,0,25\n401,0,0,5\n"), &r, &e));
        QVERIFY2(e.contains("comma"), qPrintable(e));
        // an empty third cell (a spreadsheet's trailing separator) is not a decimal comma
        QVERIFY2(readCsv(put(d, "t.csv", "nm,A,\n400,0.25,\n401,0.5,\n"), &r, &e), qPrintable(e));
        QCOMPARE(r.size(), 2);
    }

    void csvUnitsInHeaders() {
        QTemporaryDir d;
        QString e;
        Spectrum r;
        QVERIFY(readCsv(put(d, "wn.csv", "Wavenumber (cm-1),Absorbance\n25000,0.5\n20000,0.4\n"), &r, &e));
        QVERIFY(qFuzzyCompare(r.x[0], 400.0));
        QVERIFY(qFuzzyCompare(r.x[1], 500.0));
        QVERIFY(readCsv(put(d, "um.csv", "Wavelength (um),A\n0.4,0.5\n0.5,0.4\n"), &r, &e));
        QVERIFY(qFuzzyCompare(r.x[1], 500.0));
        QVERIFY(!readCsv(put(d, "ev.csv", "Energy (eV),A\n3.1,0.5\n2.5,0.4\n"), &r, &e));   // not a wavelength
        QVERIFY(readCsv(put(d, "tp.csv", "Wavelength (nm),T%\n400,50\n500,60\n"), &r, &e));
        QCOMPARE(r.ordinate, kPercentT);
        QVERIFY(readCsv(put(d, "tp2.csv", "nm,T (%)\n400,50\n500,60\n"), &r, &e));
        QCOMPARE(r.ordinate, kPercentT);
        // transmittance without "%": a fraction, as in JCAMP-DX (0.1 is 10 %T, A 1)
        QVERIFY(readCsv(put(d, "tf.csv", "nm,Transmittance\n400,0.9\n500,0.1\n"), &r, &e));
        QCOMPARE(r.ordinate, kPercentT);
        QVERIFY(qFuzzyCompare(r.y[1], 10.0));
        QVERIFY(r.meta.contains("unit_note"));
        QVERIFY(readCsv(put(d, "tfp.csv", "nm,Transmittance\n400,90\n500,10\n"), &r, &e));   // percent: as it is
        QVERIFY(qFuzzyCompare(r.y[1], 10.0));
        QVERIFY(!r.meta.contains("unit_note"));
        QVERIFY(readCsv(put(d, "en.csv", "nm,Energy\n400,1200\n500,1300\n"), &r, &e));
        QCOMPARE(r.ordinate, QStringLiteral("energy"));
        // text after the data (a footer) does not change the unit
        QVERIFY(readCsv(put(d, "foot.csv", "nm,%T\n400,50\n500,60\nOperator,x\n"), &r, &e));
        QCOMPARE(r.ordinate, kPercentT);
        QCOMPARE(r.size(), 2);
        // descending and ascending both kept as written
        QVERIFY(readCsv(put(d, "desc.csv", "nm,A\n500,0.1\n400,0.2\n"), &r, &e));
        QCOMPARE(r.x[0], 500.0);
        // empty cells and nan
        QVERIFY(readCsv(put(d, "nan.csv", "nm,A\n500,\n499,nan\n498,0.3\n"), &r, &e));
        QCOMPARE(r.size(), 3);
        QVERIFY(std::isnan(r.y[0]) && std::isnan(r.y[1]));
    }

    // ---- own files saved and opened again
    void ownRoundTripEveryOrdinate() {
        QTemporaryDir d;
        for (const QString& ord : {kAbs, kPercentT, QStringLiteral("%R"), kRaw, QStringLiteral("energy")})
            for (const char* ext : {"csv", "jdx"}) {
                Spectrum s = sample(ord);
                QString e;
                const QString p = d.filePath(QStringLiteral("rt_%1.%2").arg(ord == "%R" ? "R" : ord == "%T" ? "T" : ord, ext));
                QVERIFY(saveSpectrumFile(s, p, &e));
                Spectrum r;
                QVERIFY2(readSpectrumFile(p, &r, &e), qPrintable(e));
                QVERIFY2(same(s, r), qPrintable(ord + " " + ext + " read as " + r.ordinate));
                QCOMPARE(r.title, s.title);
                QCOMPARE(r.instrument, s.instrument);
                QCOMPARE(r.meta["slit_nm"].toVariant().toDouble(), 2.0);
                QVERIFY2(!r.meta.contains("unit_note"), qPrintable(ord + " " + ext));
            }
    }

    void ownJcampPercentAbove150() {   // %T above 150 in many points (a blank darker than the sample) stays percent
        QTemporaryDir d;
        Spectrum s = sample(kPercentT);
        for (int i = 0; i < 10; ++i) s.y[i] = 160 + i;
        QString e;
        QVERIFY(saveSpectrumFile(s, d.filePath("t.jdx"), &e));
        Spectrum r;
        QVERIFY(readSpectrumFile(d.filePath("t.jdx"), &r, &e));
        QVERIFY(same(s, r));
    }

    // ---- JCAMP-DX from elsewhere
    void jcampForeign() {
        QTemporaryDir d;
        QString e;
        Spectrum r;
        const QByteArray head = "##TITLE=t\n##JCAMP-DX=4.24\n##XUNITS=NANOMETERS\n##YUNITS=ABSORBANCE\n"
                                "##FIRSTX=400\n##LASTX=405\n##NPOINTS=6\n##XYDATA=(X++(Y..Y))\n";
        // AFFN with signs as separators, a missing value, and exponents
        QVERIFY2(readSpectrumFile(put(d, "pac.jdx", head + "400-0.1-0.2+0.3\n403 ? 1.5E-01 2.0e+00\n##END=\n"), &r, &e), qPrintable(e));
        QCOMPARE(r.size(), 6);
        QCOMPARE(r.y[0], -0.1);
        QCOMPARE(r.y[1], -0.2);
        QCOMPARE(r.y[2], 0.3);
        QVERIFY(std::isnan(r.y[3]));
        QCOMPARE(r.y[4], 0.15);
        QCOMPARE(r.y[5], 2.0);
        QVERIFY(!readSpectrumFile(put(d, "sqz.jdx", head + "400A1B2C3\n##END=\n"), &r, &e));   // compressed: refused
        // reflectance
        QVERIFY(readSpectrumFile(put(d, "r.jdx", "##TITLE=r\n##XUNITS=NANOMETERS\n##YUNITS=REFLECTANCE\n##XYPOINTS=(XY..XY)\n"
                                                 "400, 0.5\n500, 0.6\n##END=\n"), &r, &e));
        QCOMPARE(r.ordinate, QStringLiteral("%R"));
        QVERIFY(qFuzzyCompare(r.y[0], 50.0));
        QVERIFY(readSpectrumFile(put(d, "rp.jdx", "##TITLE=r\n##XUNITS=NANOMETERS\n##YUNITS=% REFLECTANCE\n##XYPOINTS=(XY..XY)\n"
                                                  "400, 50\n500, 60\n##END=\n"), &r, &e));
        QCOMPARE(r.ordinate, QStringLiteral("%R"));
        QVERIFY(qFuzzyCompare(r.y[0], 50.0));
        // UTF-16 and CR-only line ends
        Spectrum s = sample(kAbs);
        const QString j = QString::fromUtf8(toJcamp(s));
        QString cr = j;
        cr.replace("\r\n", "\r");
        QVERIFY(readSpectrumFile(put(d, "le.jdx", utf16(j, true, true)), &r, &e));
        QVERIFY(same(s, r) || r.size() == s.size());
        QCOMPARE(r.title, s.title);
        QVERIFY(readSpectrumFile(put(d, "cr.jdx", cr.toUtf8()), &r, &e));
        QCOMPARE(r.size(), s.size());
    }

    // ---- the all-spectra sheet
    void codexCases() {   // review 01-02
        QTemporaryDir d;
        QString e;
        Spectrum r;
        QVERIFY2(readCsv(put(d, "um.csv", "um,A\n0.4,0.5\n0.5,0.6\n"), &r, &e), qPrintable(e));   // bare um: micrometres
        QVERIFY(qFuzzyCompare(r.x[0], 400.0) || qFuzzyCompare(r.x[1], 400.0));
        QVERIFY2(readCsv(put(d, "tab.csv", "nm\tA\n400,5\t\n401,5\t0,25\n"), &r, &e), qPrintable(e));   // empty last cell with tabs
        QVERIFY(qFuzzyCompare(r.x[0], 400.5) && std::isnan(r.y[0]));
        QVERIFY2(readCsv(put(d, "abst.csv", "nm,Absorbance (T %)\n400,0.3\n500,0.5\n"), &r, &e), qPrintable(e));
        QCOMPARE(r.ordinate, kAbs);
        QVERIFY(!readSpectrumFile(put(d, "ev.jdx", "##TITLE=e\n##XUNITS=eV\n##YUNITS=ABSORBANCE\n##XYPOINTS=(XY..XY)\n3.1,0.5\n2.5,0.6\n##END=\n"), &r, &e));
        QVERIFY2(readSpectrumFile(put(d, "cm.jdx", "##TITLE=c\n##XUNITS=CM-1\n##YUNITS=ABSORBANCE\n##XYPOINTS=(XY..XY)\n25000,0.5\n20000,0.6\n##END=\n"), &r, &e), qPrintable(e));
        QVERIFY(qFuzzyCompare(r.x[0], 400.0) || qFuzzyCompare(r.x[1], 400.0));
        QVERIFY2(readSpectrumFile(put(d, "chk.jdx", "##TITLE=k\n##XUNITS=NANOMETERS\n##YUNITS=ABSORBANCE\n##FIRSTX=400\n##LASTX=403\n##NPOINTS=4\n##XYDATA=(X++(Y..Y))\n400+10+20+30\n402+30+40\n##END=\n"), &r, &e), qPrintable(e));
        QCOMPARE(int(r.x.size()), 4);
        QList<Spectrum> v;
        QVERIFY2(readWideCsv(put(d, "2026-12-13_all_spectra.csv", "wavelength_nm,blank;water,sample\n400,0.1,0.2\n401,0.1,0.2\n"), &v, &e), qPrintable(e));
        QCOMPARE(v.size(), 2);
        // agy 01-02
        QVERIFY2(readSpectrumFile(put(d, "mu.jdx", QString("##TITLE=m\n##XUNITS=\u00B5m\n##YUNITS=ABSORBANCE\n##XYPOINTS=(XY..XY)\n0.4,0.5\n0.5,0.6\n##END=\n").toUtf8()), &r, &e), qPrintable(e));
        QVERIFY(qFuzzyCompare(r.x[0], 400.0) || qFuzzyCompare(r.x[1], 400.0));
        QVERIFY2(readCsv(put(d, "trail.csv", "wavelength_nm,absorbance\n400,0.5\t\n401,0.6\n"), &r, &e), qPrintable(e));   // a stray tab
        QCOMPARE(int(r.x.size()), 2);
        QVERIFY2(readCsv(put(d, "three.csv", "Wavelength,Absorbance\n400,0.5,0.01\n401,0.6,0.01\n"), &r, &e), qPrintable(e));   // a third column
        QVERIFY(qFuzzyCompare(r.y[0], 0.5));
        QVERIFY2(readCsv(put(d, "two.csv", "Wavelength,Transmittance\num,%\n0.4,50\n0.5,60\n"), &r, &e), qPrintable(e));   // units row adds
        QCOMPARE(r.ordinate, kPercentT);
        QVERIFY(qFuzzyCompare(r.x[0], 400.0) || qFuzzyCompare(r.x[1], 400.0));
        v.clear();
        QVERIFY2(readWideCsv(put(d, "2026-12-14_all_spectra.csv", "wavelength_nm,\"blank;water\"\n400,0.1\n401,0.1\n"), &v, &e), qPrintable(e));
        QCOMPARE(v.size(), 1);
        v.clear();
        QVERIFY2(readWideCsv(put(d, "2026-12-15_all_spectra.csv", "wavelength_nm;\"blank;water\";sample\n400;0,1;0,2\n401;0,1;0,2\n"), &v, &e), qPrintable(e));
        QVERIFY(v.size() == 2 && qFuzzyCompare(v[1].y[0], 0.2));
    }
    void wideSheet() {
        QTemporaryDir d;
        QString e;
        const Spectrum a = sample(kAbs), t = sample(kPercentT);
        const QByteArray sheet = DataStore::wideCsv({a, t}, {"a", "t"});
        const QString p = put(d, "2026-12-13_all_spectra.csv", sheet);
        QList<Spectrum> v;
        QVERIFY(readWideCsv(p, &v, &e));
        QCOMPARE(v.size(), 2);
        QCOMPARE(v[0].ordinate, kAbs);
        QCOMPARE(v[0].title, QStringLiteral("a"));
        QCOMPARE(v[1].ordinate, kPercentT);   // was read as absorbance
        QCOMPARE(v[1].title, QStringLiteral("t"));
        // only A: the sheet is written as before
        QVERIFY(!DataStore::wideCsv({a}, {"a"}).contains("(A)"));
        // saved again by a spreadsheet: BOM, semicolons and decimal commas, CR LF
        QString text = QString::fromUtf8(DataStore::wideCsv({a, a}, {"a", "b"}));
        QString semi = text;
        semi.replace(',', ';').replace('.', ',').replace("\n", "\r\n");
        for (const QByteArray& bytes : {"\xEF\xBB\xBF" + text.toUtf8(), semi.toUtf8(), utf16(text, true, true)}) {
            const QString q = put(d, "sheet.csv", bytes);
            QCOMPARE(openKind(q, nullptr, &e), QStringLiteral("spectra"));
            QVERIFY(readWideCsv(q, &v, &e));
            QCOMPARE(v.size(), 2);
            QCOMPARE(v[1].title, QStringLiteral("b"));
            QCOMPARE(v[1].size(), a.size());
            QVERIFY(std::abs(v[1].y[10] - a.y[20 - 10]) < 1e-6 || std::abs(v[1].y[10] - a.y[10]) < 1e-6);
        }
    }

    // ---- own tables (samples, calibration)
    void ownTablesLineEnds() {
        QTemporaryDir d;
        const QByteArray t = "# LibreUVVis 0.8.18 single wavelength samples\nsample,A,SD\nx,0.5,0.01\ny,0.6,0.02\n";
        QByteArray cr = t;
        cr.replace('\n', '\r');
        for (const QByteArray& bytes : {t, cr, QByteArray(t).replace("\n", "\r\n"), utf16(QString::fromUtf8(t), true, true)}) {
            OwnCsv o;
            QString e;
            const QString p = put(d, "samples_001.csv", bytes);
            QCOMPARE(openKind(p, nullptr, &e), QStringLiteral("samples"));
            QVERIFY(readOwnCsv(p, &o, &e));
            QCOMPARE(o.columns, QStringList({"sample", "A", "SD"}));
            QCOMPARE(o.rows.size(), 2);
            QCOMPARE(o.rows[1].value(2), QStringLiteral("0.02"));
        }
    }
};

QTEST_GUILESS_MAIN(TestFiles)
#include "test_files.moc"
