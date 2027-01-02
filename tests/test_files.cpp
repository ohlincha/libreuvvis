// Reading and writing files: encodings, line ends, decimal commas, units in headers, other programs' layouts, and the
// program's own files saved and opened again. Synthetic data only.
#include "core/api.h"
#include "core/datastore.h"
#include "core/openfile.h"
#include "core/session.h"
#include "core/spectrum.h"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QStringEncoder>
#include <QTimer>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>
#include <limits>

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
QJsonObject runCli(const QStringList& args) {   // the last JSON line; this process's event loop runs meanwhile (a server may be in it)
    QProcess p;
    QEventLoop loop;
    QObject::connect(&p, &QProcess::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(60000, &loop, &QEventLoop::quit);
    p.start(CLI_PATH, args);
    loop.exec();
    if (p.state() != QProcess::NotRunning) p.kill(), p.waitForFinished();
    return QJsonDocument::fromJson(p.readAllStandardOutput().trimmed().split('\n').last()).object();
}
QString json(const QJsonObject& o) { return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)); }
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
    // ---- CSV with several data columns: every column a spectrum, in one go; SD, error, n left out
    void severalColumns() {
        QTemporaryDir d;
        QList<Spectrum> v;
        CsvInfo info;
        QString e;
        // three columns, headings without a unit: two spectra named from them, asked about as one (preselection A)
        const QString three = put(d, "three.csv", "Wavelength (nm),Sample 1,Sample 2\n400,0.5,0.25\n410,0.6,0.3\n420,0.7,0.35\n");
        QVERIFY2(readCsvSpectra(three, {}, &v, &info, &e), qPrintable(e));
        QCOMPARE(v.size(), 2);
        QCOMPARE(v[0].title, QStringLiteral("Sample 1"));
        QCOMPARE(v[1].title, QStringLiteral("Sample 2"));
        QCOMPARE(v[1].y, QVector<double>({0.25, 0.3, 0.35}));
        QCOMPARE(v[0].ordinate, kAbs);
        QCOMPARE(info.noUnit, QStringList({"Sample 1", "Sample 2"}));
        QCOMPARE(info.preselect, kAbs);
        QVERIFY2(info.notes.join(' ').contains("read as absorbance, the preselection"), qPrintable(info.notes.join(' ')));
        QVERIFY(v[0].meta["unit_note"].toString().contains("no unit"));
        QVERIFY(readCsvSpectra(three, {kPercentT, {}}, &v, &info, &e));   // the answer: %T for both
        QCOMPARE(v[0].ordinate, kPercentT);
        QCOMPARE(v[1].ordinate, kPercentT);
        QVERIFY(info.notes.join(' ').contains("as chosen"));
        // five columns with SD: units in the headings are read as they are; Counts has none (raw offered); SD left out
        const QString five = put(d, "five.csv", "nm,Abs,SD,%T,Counts\n400,0.5,0.01,31.6,1200\n410,0.6,0.02,25.1,1100\n");
        QVERIFY2(readCsvSpectra(five, {}, &v, &info, &e), qPrintable(e));
        QCOMPARE(v.size(), 3);
        QCOMPARE(v[0].title, QStringLiteral("Abs"));
        QCOMPARE(v[0].ordinate, kAbs);
        QCOMPARE(v[1].ordinate, kPercentT);
        QCOMPARE(v[1].y.first(), 31.6);
        QCOMPARE(v[2].title, QStringLiteral("Counts"));
        QCOMPARE(v[2].ordinate, kRaw);
        QCOMPARE(info.leftOut, QStringList({"SD"}));
        QCOMPARE(info.noUnit, QStringList({"Counts"}));
        QCOMPARE(info.preselect, kRaw);
        QVERIFY(info.notes.join(' ').contains("Left out, not spectra: SD."));
        // x, A, SD, n: one spectrum, named after the file as before, with a note
        QVERIFY(readCsvSpectra(put(d, "mean.csv", "nm,A,SD,n\n400,0.5,0.01,3\n410,0.6,0.02,3\n"), {}, &v, &info, &e));
        QCOMPARE(v.size(), 1);
        QCOMPARE(v[0].title, QStringLiteral("mean"));
        QCOMPARE(info.leftOut, QStringList({"SD", "n"}));
        QVERIFY(info.noUnit.isEmpty());
        for (const char* h : {"std", "Error", "err", "uncertainty", "±", "A stdev"}) {
            QVERIFY(readCsvSpectra(put(d, "h.csv", QByteArray("nm,A,") + h + "\n400,0.5,0.01\n"), {}, &v, &info, &e));
            QVERIFY2(v.size() == 1 && info.leftOut.size() == 1, h);
        }
        // the old readCsv: the first spectrum
        Spectrum one;
        QVERIFY(readCsv(five, &one, &e));
        QCOMPARE(one.title, QStringLiteral("Abs"));
    }
    void unitsInHeadings() {   // a unit in the heading: read as before, no question
        QTemporaryDir d;
        QList<Spectrum> v;
        CsvInfo info;
        QString e;
        const struct { const char* head; QString ord; } rows[] = {
            {"A", kAbs}, {"Abs", kAbs}, {"Absorbance", kAbs}, {"Sample 1 (A)", kAbs}, {"OD", kAbs}, {"%T", kPercentT},
            {"T", kPercentT}, {"T (%)", kPercentT}, {"Transmittance", kPercentT}, {"raw_signal", kRaw}, {"Energy", "energy"}};
        for (const auto& r : rows) {
            QVERIFY(readCsvSpectra(put(d, "u.csv", QByteArray("nm,") + r.head + "\n400,50\n410,60\n"), {}, &v, &info, &e));
            QVERIFY2(info.noUnit.isEmpty() && v[0].ordinate == r.ord, r.head);
        }
        // own files: as they were written, nothing asked, no note
        for (const QString& ord : {kAbs, kPercentT, kRaw}) {
            QVERIFY(writeCsv(sample(ord), d.filePath("own.csv"), &e));
            QVERIFY(readCsvSpectra(d.filePath("own.csv"), {}, &v, &info, &e));
            QVERIFY(v.size() == 1 && same(v[0], sample(ord)) && info.noUnit.isEmpty() && info.notes.isEmpty());
            QCOMPARE(v[0].title, QStringLiteral("band"));
        }
    }
    void preselection() {   // Intensity, Counts, Signal: raw signal offered; anything else: absorbance; one question for all
        QTemporaryDir d;
        QList<Spectrum> v;
        CsvInfo info;
        QString e;
        for (const char* h : {"Intensity", "Counts", "Signal", "Intensity (a.u.)"}) {
            QVERIFY(readCsvSpectra(put(d, "p.csv", QByteArray("nm,") + h + "\n400,50\n"), {}, &v, &info, &e));
            QVERIFY2(info.preselect == kRaw && v[0].ordinate == kRaw, h);
        }
        QVERIFY(readCsvSpectra(put(d, "b.csv", "400,0.5\n410,0.6\n"), {}, &v, &info, &e));   // no header at all: absorbance offered
        QCOMPARE(info.preselect, kAbs);
        QCOMPARE(info.noUnit, QStringList({"b"}));
        QCOMPARE(v[0].title, QStringLiteral("b"));
        QVERIFY(info.notes.join(' ').contains("The file gives no unit: read as absorbance"));
        // one question for the files opened together, the first one's preselection
        CsvInfo a, r, none;
        a.noUnit = {"Sample 1", "Sample 2"}, a.preselect = kAbs;
        r.noUnit = {"Counts"}, r.preselect = kRaw;
        OpenQuestion q = unitQuestion({{"none.csv", none}, {"r.csv", r}, {"a.csv", a}});
        QCOMPARE(q.answers, QStringList({kAbs, kPercentT, kRaw}));
        QCOMPARE(q.labels, QStringList({"Absorbance", "%T", "Raw signal"}));
        QCOMPARE(q.preselected, 2);
        QVERIFY2(q.text.contains("r.csv (Counts)") && q.text.contains("a.csv (Sample 1, Sample 2)") && !q.text.contains("none"), qPrintable(q.text));
        QVERIFY(unitQuestion({{"none.csv", none}}).answers.isEmpty());   // nothing to ask
        QCOMPARE(unitFromWord("absorbance"), kAbs);
        QCOMPARE(unitFromWord("transmittance"), kPercentT);
        QCOMPARE(unitFromWord("raw"), kRaw);
        QVERIFY(unitFromWord("counts").isEmpty());
    }
    void headerlessCommas() {   // "400,5,0,25" without a header: asked (both readings), or said by an option
        QTemporaryDir d;
        QList<Spectrum> v;
        CsvInfo info;
        QString e;
        const QString p = put(d, "amb.csv", "400,5,0,25\n401,0,0,5\n");
        QVERIFY(!readCsvSpectra(p, {}, &v, &info, &e));
        QVERIFY(info.commasAsked);
        QVERIFY2(e.contains("reads two ways"), qPrintable(e));
        QCOMPARE(info.firstLine, QStringLiteral("400,5,0,25"));
        QCOMPARE(info.asDecimal, QStringLiteral("400.5 | 0.25"));
        QCOMPARE(info.asColumns, QStringLiteral("400 | 5 | 0 | 25"));
        const OpenQuestion q = commasQuestion("amb.csv", info);
        QCOMPARE(q.answers, QStringList({"decimal", "columns"}));
        QVERIFY(q.labels[0].contains("400.5 | 0.25") && q.labels[1].contains("400 | 5 | 0 | 25") && q.text.contains("400,5,0,25"));
        QVERIFY(commasQuestion("x.csv", CsvInfo()).answers.isEmpty());
        QVERIFY2(readCsvSpectra(p, {{}, "decimal"}, &v, &info, &e), qPrintable(e));
        QCOMPARE(v.size(), 1);
        QCOMPARE(v[0].x, QVector<double>({400.5, 401.0}));
        QCOMPARE(v[0].y, QVector<double>({0.25, 0.5}));
        QVERIFY(readCsvSpectra(p, {{}, "columns"}, &v, &info, &e));
        QCOMPARE(v.size(), 3);
        QCOMPARE(v[0].x, QVector<double>({400, 401}));
        QCOMPARE(v[2].y, QVector<double>({25, 5}));
        QCOMPARE(v[0].title, QStringLiteral("amb 1"));
        // not two ways: a decimal point, an odd number of numbers, semicolons
        for (const char* t : {"400,0.5,0.25\n", "400,5,0\n", "400;5;0;25\n", "nm,A\n400,0.5\n"}) {
            QVERIFY2(readCsvSpectra(put(d, "n.csv", t), {}, &v, &info, &e), t);
            QVERIFY(!info.commasAsked);
        }
    }
    void severalColumnsFromOutside() {   // CLI and remote: options, no window; the reason when they are needed
        QTemporaryDir d;
        const QString amb = put(d, "amb.csv", "400,5,0,25\n401,0,0,5\n");
        const QString three = put(d, "three.csv", "nm,Sample 1,Sample 2,SD\n400,0.5,0.25,0.01\n410,0.6,0.3,0.01\n");
        QJsonObject r = runCli({"open", "--path", amb});
        QVERIFY2(!r["ok"].toBool() && r["error"].toString().contains("reads two ways") && r["error"].toString().contains("decimal_comma"), qPrintable(json(r)));
        r = runCli({"open", "--path", amb, "--decimal-comma"});
        QVERIFY2(r["ok"].toBool() && r["spectra"].toArray().size() == 1, qPrintable(json(r)));
        QCOMPARE(r["spectrum"].toObject()["first_nm"].toDouble(), 400.5);
        r = runCli({"open", "--path", amb, "--comma-separated"});
        QVERIFY2(r["ok"].toBool() && r["spectra"].toArray().size() == 3, qPrintable(json(r)));
        r = runCli({"open", "--path", three});
        QVERIFY2(r["ok"].toBool() && r["spectra"].toArray().size() == 2, qPrintable(json(r)));
        QCOMPARE(r["left_out"].toArray(), QJsonArray({"SD"}));
        QCOMPARE(r["no_unit"].toArray(), QJsonArray({"Sample 1", "Sample 2"}));
        const QString notes = json(r);
        QVERIFY2(notes.contains("the preselection") && notes.contains("unit=absorbance|transmittance|raw"), qPrintable(notes));
        r = runCli({"open", "--path", three, "--unit", "transmittance"});
        QCOMPARE(r["spectra"].toArray()[1].toObject()["ordinate"].toString(), kPercentT);
        QCOMPARE(r["spectra"].toArray()[1].toObject()["title"].toString(), QStringLiteral("Sample 2"));
        QVERIFY(!runCli({"open", "--path", three, "--unit", "lumens"})["ok"].toBool());
        r = runCli({"convert", amb, d.filePath("out.csv")});   // convert: the same options
        QVERIFY2(!r["ok"].toBool() && r["error"].toString().contains("--decimal-comma"), qPrintable(json(r)));
        r = runCli({"convert", three, d.filePath("out.csv"), "--unit", "raw"});
        QVERIFY2(r["ok"].toBool() && json(r).contains("Only the first of 2"), qPrintable(json(r)));
        // remote: the program's session (the window shows what it opened)
        Session s;
        ApiServer api(&s);
        const QString name = QStringLiteral("libreuvvis-test-files-%1").arg(QCoreApplication::applicationPid());
        QString e;
        QVERIFY2(api.listen(name, &e), qPrintable(e));
        int opened = 0;
        QObject::connect(&s, &Session::opened, [&] { ++opened; });
        r = runCli({"--server", name, "open", "--path", amb});
        QVERIFY2(!r["ok"].toBool() && r["error"].toString().contains("reads two ways"), qPrintable(json(r)));
        r = runCli({"--server", name, "open", "--path", three, "--unit", "raw"});
        QVERIFY2(r["ok"].toBool() && r["spectra"].toArray().size() == 2, qPrintable(json(r)));
        QCOMPARE(opened, 1);
        QString path;
        QStringList n;
        const QList<Spectrum> v = s.openedSpectra(&path, &n);
        QCOMPARE(v.size(), 2);
        QCOMPARE(v[0].ordinate, kRaw);
        QCOMPARE(QFileInfo(path).fileName(), QStringLiteral("three.csv"));
        QVERIFY(n.join(' ').contains("as chosen"));
    }
    void columnsReview() {   // review 01-02 (several columns): the eight faults
        QTemporaryDir d;
        QList<Spectrum> v;
        CsvInfo info;
        QString e;
        // 1: %T chosen (dialog or --unit): percent as the values are; nothing says percent and nobody chose: the guess stays
        const QString frac = put(d, "frac.csv", "nm,Sample\n400,0.25\n410,0.50\n");
        QVERIFY(readCsvSpectra(frac, {kPercentT, {}}, &v, &info, &e));
        QCOMPARE(v[0].ordinate, kPercentT);
        QCOMPARE(v[0].y, QVector<double>({0.25, 0.5}));
        QVERIFY(readCsvSpectra(put(d, "t.csv", "nm,T\n400,0.25\n410,0.50\n"), {}, &v, &info, &e));
        QCOMPARE(v[0].y, QVector<double>({25, 50}));
        // 2 and 3: one rule, the first column is current; another unit than the first's is not opened, and said so
        const QString mixed = put(d, "mixed.csv", "nm,Abs,%T,Counts\n400,0.5,31.6,1200\n410,0.6,25.1,1100\n");
        QVERIFY(readCsvSpectra(mixed, {kRaw, {}}, &v, &info, &e));
        QCOMPARE(v.size(), 3);   // read: all; shown: the first's unit, %T converted; raw listed
        const OpenedView ov = openedView(v, mixed);
        QCOMPARE(ov.shown.size(), 2);
        QCOMPARE(ov.shown[0].title, QStringLiteral("Abs"));
        QCOMPARE(ov.converted, QStringList({"%T"}));
        QCOMPARE(ov.listedNames, QStringList({"Counts (raw signal)"}));
        QVERIFY2(ov.notes.join(' ').contains("Listed, not shown (one plot has one unit, absorbance): Counts (raw signal)."), qPrintable(ov.notes.join(' ')));
        Session s;
        ApiServer api(&s);
        const QString name = QStringLiteral("libreuvvis-test-columns-%1").arg(QCoreApplication::applicationPid());
        QVERIFY2(api.listen(name, &e), qPrintable(e));
        QJsonObject r = runCli({"--server", name, "open", "--path", mixed, "--unit", "raw"});
        QVERIFY2(r["ok"].toBool() && r["spectra"].toArray().size() == 2, qPrintable(json(r)));
        QCOMPARE(r["listed"].toArray(), QJsonArray({"Counts (raw signal)"}));
        QVERIFY(json(r).contains("Listed, not shown"));
        QCOMPARE(s.openedSpectra().size(), 3);   // the window gets all it read and leaves out the others itself (agy 5)
        const QString two = put(d, "two.csv", "nm,First (A),Second (A)\n400,0.1,0.9\n410,0.2,0.8\n");
        r = runCli({"--server", name, "open", "--path", two});
        QVERIFY2(r["ok"].toBool() && r["spectra"].toArray().size() == 2, qPrintable(json(r)));
        r = runCli({"--server", name, "spectrum"});
        QCOMPARE(r["spectrum"].toObject()["title"].toString(), QStringLiteral("First (A)"));
        QCOMPARE(s.openedSpectra().first().title, QStringLiteral("First (A)"));   // the window's current (test_window)
        // 4: "wavelength_nm,..." of another program: the same reader as the rest; the program's own sheet by its marker
        const QString wl = put(d, "wl.csv", "wavelength_nm,Intensity,SD,n\n400,1200,12,3\n410,1100,10,3\n");
        QCOMPARE(openKind(wl, nullptr, &e), QStringLiteral("spectrum"));
        QVERIFY(readCsvSpectra(wl, {}, &v, &info, &e));
        QCOMPARE(v.size(), 1);
        QCOMPARE(v[0].ordinate, kRaw);
        QCOMPARE(info.leftOut, QStringList({"SD", "n"}));
        QCOMPARE(info.noUnit, QStringList({"wl"}));
        const Spectrum a = sample(kAbs);
        QCOMPARE(openKind(put(d, "renamed.csv", DataStore::wideCsv({a, a}, {"a", "b"})), nullptr, &e), QStringLiteral("spectra"));
        QCOMPARE(openKind(put(d, "2026-12-13_all_spectra.csv", "wavelength_nm,a,b\n400,0.1,0.2\n"), nullptr, &e), QStringLiteral("spectra"));   // older: its name
        // 5: quoted cells follow CSV rules (a comma or semicolon inside, a decimal comma)
        QVERIFY(readCsvSpectra(put(d, "q.csv", "nm,\"Sample, diluted (A)\",SD,Control (A)\n400,0.5,0.01,0.8\n410,0.6,0.02,0.9\n"), {}, &v, &info, &e));
        QCOMPARE(v.size(), 2);
        QCOMPARE(v[0].title, QStringLiteral("Sample, diluted (A)"));
        QCOMPARE(v[1].title, QStringLiteral("Control (A)"));
        QCOMPARE(v[1].y, QVector<double>({0.8, 0.9}));
        QCOMPARE(info.leftOut, QStringList({"SD"}));
        QVERIFY(readCsvSpectra(put(d, "qs.csv", "nm,\"a;b (A)\",c (A)\n400,0.1,0.2\n"), {}, &v, &info, &e));
        QVERIFY(v.size() == 2 && v[0].title == "a;b (A)" && v[1].y[0] == 0.2);
        QVERIFY(readCsvSpectra(put(d, "qc.csv", "nm,A\n400,\"0,5\"\n410,\"0,6\"\n"), {}, &v, &info, &e));
        QCOMPARE(v[0].y, QVector<double>({0.5, 0.6}));
        // 6: ragged lines without a header: the later columns kept (empty before), said; with a header: left out, said
        QVERIFY(readCsvSpectra(put(d, "r.csv", "400,0.5\n410,0.6,0.3\n420,0.7,0.4\n"), {}, &v, &info, &e));
        QCOMPARE(v.size(), 2);
        QVERIFY(std::isnan(v[1].y[0]) && v[1].y[1] == 0.3 && v[1].y[2] == 0.4);
        QVERIFY2(info.notes.join(' ').contains("Line 2 has 3 columns, the lines before it 2"), qPrintable(info.notes.join(' ')));
        QVERIFY(readCsvSpectra(put(d, "h.csv", "nm,A\n400,0.5,0.01\n410,0.6,0.02\n"), {}, &v, &info, &e));
        QCOMPARE(v.size(), 1);
        QVERIFY2(info.notes.join(' ').contains("numbers without a heading: column 3"), qPrintable(info.notes.join(' ')));
        // 7: "Abs (A.U.)" and the like are absorbance headings: they keep their unit whatever is chosen for the others
        for (const char* h : {"Abs (A.U.)", "Absorbance (a.u.)", "A.U.", "AU", "A (a.u.)", "Abs [AU]"}) {
            QVERIFY(readCsvSpectra(put(d, "au.csv", QByteArray("nm,") + h + ",Counts\n400,0.5,1200\n410,0.6,1100\n"), {kRaw, {}}, &v, &info, &e));
            QVERIFY2(v.size() == 2 && v[0].ordinate == kAbs && v[1].ordinate == kRaw && info.noUnit == QStringList({"Counts"}), h);
        }
        // 8: two header lines (names, units): the units row decides SD, n and the unit
        QVERIFY(readCsvSpectra(put(d, "two-line.csv", "Wavelength,Sample,Sample,Sample\nnm,A,SD,n\n400,0.5,0.01,3\n410,0.6,0.02,3\n"), {}, &v, &info, &e));
        QCOMPARE(v.size(), 1);
        QCOMPARE(v[0].ordinate, kAbs);
        QCOMPARE(v[0].y, QVector<double>({0.5, 0.6}));
        QVERIFY(info.noUnit.isEmpty());
        QCOMPARE(info.leftOut, QStringList({"Sample SD", "Sample n"}));
    }
    // Mixed units: %T converted to A (points at %T <= 0 left out, counted) or A to the first's %T; raw
    // signal listed, not shown; a raw first: nothing converted. %R as %T beside A; %T beside %R: listed.
    void mixedUnits() {
        QTemporaryDir d;
        QList<Spectrum> v;
        CsvInfo info;
        QString e;
        const QString three = put(d, "three.csv", "nm,Abs (A),Trans (%T),Counts\n400,0.5,10,1200\n410,0.6,0,1100\n420,0.7,-1,1000\n430,0.8,100,900\n");
        QVERIFY2(readCsvSpectra(three, {kRaw, {}}, &v, &info, &e), qPrintable(e));
        OpenedView o = openedView(v, three, info.notes);
        QCOMPARE(o.shown.size(), 2);
        QCOMPARE(o.shown[1].ordinate, kAbs);
        QCOMPARE(o.shown[1].x, QVector<double>({400, 430}));
        QVERIFY(std::abs(o.shown[1].y[0] - 1.0) < 1e-12 && std::abs(o.shown[1].y[1]) < 1e-12);   // A = 2 - log10 %T
        QCOMPARE(o.shown[1].meta["converted_from"].toString(), kPercentT);
        QCOMPARE(o.leftOutPoints, 2);
        QCOMPARE(o.listedNames, QStringList({"Counts (raw signal)"}));
        QCOMPARE(o.message, QStringLiteral("Opened 3 spectra from three.csv, 2 shown."));
        const QString all = o.notes.join(' ');
        QVERIFY2(all.contains("Converted to absorbance (A = 2 − log10 %T): Trans (%T).") &&
                 all.contains("Left out (%T ≤ 0 has no absorbance): 2 points of Trans (%T).") &&
                 all.contains("Listed, not shown (one plot has one unit, absorbance): Counts (raw signal)."), qPrintable(all));
        // the first %T: A converted to %T, nothing left out
        QVERIFY(readCsvSpectra(put(d, "t.csv", "nm,T (%T),Abs (A)\n400,50,1\n410,25,2\n"), {}, &v, &info, &e));
        o = openedView(v, "t.csv");
        QCOMPARE(o.shown.size(), 2);
        QCOMPARE(o.shown[1].ordinate, kPercentT);
        QVERIFY(std::abs(o.shown[1].y[0] - 10) < 1e-9 && std::abs(o.shown[1].y[1] - 1) < 1e-9);
        QVERIFY(o.listed.isEmpty() && o.leftOutPoints == 0);
        QVERIFY2(o.notes.join(' ').contains("Converted to %T (%T = 100·10^−A): Abs (A)."), qPrintable(o.notes.join(' ')));
        // the first raw: nothing converted, the others listed
        QVERIFY(readCsvSpectra(put(d, "r.csv", "nm,Counts,Abs (A),T (%T)\n400,1200,0.5,50\n410,1100,0.6,40\n"), {kRaw, {}}, &v, &info, &e));
        o = openedView(v, "r.csv");
        QVERIFY(o.shown.size() == 1 && o.converted.isEmpty());
        QCOMPARE(o.listedNames, QStringList({"Abs (A) (absorbance)", "T (%T) (%T)"}));
        // %R beside A: as %T; %T beside %R: listed
        QVERIFY(readCsvSpectra(put(d, "rf.csv", "nm,Abs (A),Refl (%R)\n400,0.5,10\n"), {}, &v, &info, &e));
        o = openedView(v, "rf.csv");
        QVERIFY2(o.converted == QStringList({"Refl (%R)"}) && o.notes.join(' ').contains("log10 %R"), qPrintable(o.notes.join(' ')));
        QVERIFY(readCsvSpectra(put(d, "tr.csv", "nm,T (%T),Refl (%R)\n400,50,10\n"), {}, &v, &info, &e));
        o = openedView(v, "tr.csv");
        QVERIFY(o.converted.isEmpty() && o.listedNames == QStringList({"Refl (%R) (%R)"}));
        // CLI open: the same words and counts; convert: the first only, said
        QJsonObject r = runCli({"open", "--path", three, "--unit", "raw"});
        QVERIFY2(r["ok"].toBool() && r["spectra"].toArray().size() == 2 && r["left_out_points"].toInt() == 2, qPrintable(json(r)));
        QCOMPARE(r["listed"].toArray(), QJsonArray({"Counts (raw signal)"}));
        QCOMPARE(r["converted"].toArray(), QJsonArray({"Trans (%T)"}));
        QCOMPARE(r["message"].toString(), QStringLiteral("Opened 3 spectra from three.csv, 2 shown."));
        QVERIFY(json(r).contains("Left out (%T ≤ 0 has no absorbance)"));
        r = runCli({"convert", three, d.filePath("first.csv"), "--unit", "raw"});
        QVERIFY2(r["ok"].toBool() && r["points"].toInt() == 4 && json(r).contains("Only the first of 3 spectra written"), qPrintable(json(r)));
    }
    // agy 01-02 on the mixed-unit change (core: faults 2 to 5)
    void mixedUnitsReviewAgy() {
        const auto spec = [](const QString& title, const QString& ord, const QVector<double>& y, const QString& unit = {}) {
            Spectrum s;
            s.title = title, s.ordinate = ord, s.y = y;
            for (int i = 0; i < y.size(); ++i) s.x << 400 + 10 * i;
            if (!unit.isEmpty()) s.meta["unit"] = unit;
            return s;
        };
        const double inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
        // 2: a %T column with no point above 0: its points counted, listed with the true reason, never "another unit"
        OpenedView o = openedView({spec("A1", kAbs, {0.1, 0.2}), spec("T0", kPercentT, {0, -1})}, "z.csv");
        QVERIFY(o.shown.size() == 1 && o.converted.isEmpty());
        QCOMPARE(o.leftOutPoints, 2);
        QCOMPARE(o.listedNames, QStringList({"T0 (%T)"}));
        QString all = o.notes.join(' ');
        QVERIFY2(all.contains("Left out (%T ≤ 0 has no absorbance): 2 points of T0.") &&
                 all.contains("Listed, not shown (no point converts to absorbance): T0 (%T).") && !all.contains("one unit"), qPrintable(all));
        QCOMPARE(o.message, QStringLiteral("Opened 2 spectra from z.csv, 1 shown."));
        // 3: NaN stays NaN (not counted); +Inf %T left out as not finite, -Inf %T as <= 0
        o = openedView({spec("A1", kAbs, {0.1, 0.2, 0.3, 0.4}), spec("T", kPercentT, {nan, inf, -inf, 10})}, "n.csv");
        QCOMPARE(o.shown.size(), 2);
        QCOMPARE(o.shown[1].x, QVector<double>({400, 430}));
        QVERIFY(std::isnan(o.shown[1].y[0]) && std::abs(o.shown[1].y[1] - 1) < 1e-12);
        QCOMPARE(o.leftOutPoints, 2);
        all = o.notes.join(' ');
        QVERIFY2(all.contains("Left out (%T ≤ 0 has no absorbance): 1 point of T.") &&
                 all.contains("Left out (no finite absorbance): 1 point of T."), qPrintable(all));
        //    A -> %T: +Inf A is 0 %T; -Inf and an A so negative that %T overflows left out; NaN stays
        o = openedView({spec("T1", kPercentT, {50, 50, 50, 50, 50}), spec("A", kAbs, {inf, nan, -inf, -400, 1})}, "a.csv");
        QCOMPARE(o.shown.size(), 2);
        QCOMPARE(o.shown[1].x, QVector<double>({400, 410, 440}));
        QVERIFY(o.shown[1].y[0] == 0 && std::isnan(o.shown[1].y[1]) && std::abs(o.shown[1].y[2] - 10) < 1e-9);
        for (double v : o.shown[1].y) QVERIFY(!std::isinf(v));
        QCOMPARE(o.leftOutPoints, 2);
        all = o.notes.join(' ');
        QVERIFY2(all.contains("Left out (no finite %T): 2 points of A.") && !all.contains("≤ 0"), qPrintable(all));
        //    every point of an A column overflowing: listed with that reason, counted
        o = openedView({spec("T1", kPercentT, {50, 50}), spec("B", kAbs, {-inf, -500})}, "b.csv");
        QVERIFY(o.leftOutPoints == 2 && o.listedNames == QStringList({"B (absorbance)"}));
        QVERIFY2(o.notes.join(' ').contains("Listed, not shown (no point converts to %T): B (absorbance)."), qPrintable(o.notes.join(' ')));
        // 4: duplicate and untitled columns: each note names its own column and unit (recorded by index)
        o = openedView({spec("S", kAbs, {0.1, 0.2}), spec("S", kPercentT, {10, 0}), spec("S", kRaw, {5, 6}), spec("", "%R", {20, 30}),
                        spec("", kRaw, {1, 2})}, "d.csv");
        QCOMPARE(o.converted, QStringList({"S", "spectrum 4"}));
        QCOMPARE(o.listedNames, QStringList({"S (raw signal)", "spectrum 5 (raw signal)"}));
        QCOMPARE(o.shown[1].meta["converted_from"].toString(), kPercentT);
        QCOMPARE(o.shown[2].meta["converted_from"].toString(), QStringLiteral("%R"));
        QCOMPARE(o.leftOutPoints, 1);
        all = o.notes.join(' ');
        QVERIFY2(all.contains("Converted to absorbance (A = 2 − log10 %T, %R): S, spectrum 4.") &&
                 all.contains("Left out (%T ≤ 0 has no absorbance): 1 point of S.") && !all.contains("raw ≤") && !all.contains("%R ≤"), qPrintable(all));
        // 5: a file's own unit in the names and the notes
        o = openedView({spec("C", kRaw, {1, 2}, "counts"), spec("V", kRaw, {3, 4}, "mV")}, "u.csv");
        QCOMPARE(o.listedNames, QStringList({"V (mV)"}));
        QVERIFY2(o.notes.join(' ').contains("Listed, not shown (one plot has one unit, counts): V (mV)."), qPrintable(o.notes.join(' ')));
        QCOMPARE(unitLabel(o.shown[0]), QStringLiteral("counts"));
        QCOMPARE(unitLabel(spec("x", kRaw, {1})), QStringLiteral("raw signal"));
    }
    void columnsReviewAgy() {   // review 01-02 (agy): the seven faults
        QTemporaryDir d;
        QList<Spectrum> v;
        CsvInfo info;
        QString e;
        // 1: open and convert from outside know the program's own all-spectra sheet (names as written, nothing asked or left out)
        const Spectrum a = sample(kAbs);
        const QString own = put(d, "export.csv", DataStore::wideCsv({a, a, a}, {"Sample 1", "Intensity", "Std 1"}));
        QVERIFY2(readSpectraFile(own, {}, &v, &info, &e), qPrintable(e));
        QCOMPARE(v.size(), 3);
        QVERIFY(v[0].ordinate == kAbs && v[1].ordinate == kAbs && v[2].ordinate == kAbs && v[2].title == "Std 1");
        QVERIFY(info.noUnit.isEmpty() && info.leftOut.isEmpty() && info.notes.isEmpty());
        QJsonObject r = runCli({"open", "--path", own});
        QVERIFY2(r["ok"].toBool() && r["spectra"].toArray().size() == 3 && !r.contains("no_unit") && !r.contains("left_out"), qPrintable(json(r)));
        r = runCli({"convert", own, d.filePath("one.csv")});
        QVERIFY2(r["ok"].toBool() && !json(r).contains("--unit"), qPrintable(json(r)));
        QVERIFY(readCsvSpectra(d.filePath("one.csv"), {}, &v, &info, &e) && v[0].ordinate == kAbs && info.noUnit.isEmpty());
        const QString series = put(d, "t.csv", "time_s,A\n0,0.1\n1,0.2\n");
        QVERIFY(!readSpectraFile(series, {}, &v, &info, &e) && e.contains("a time series"));
        // 2 and 5: remote open: one signal (no spectrumChanged), all it read for the window; the reply says it as the window
        Session s;
        ApiServer api(&s);
        const QString name = QStringLiteral("libreuvvis-test-agy-%1").arg(QCoreApplication::applicationPid());
        QVERIFY2(api.listen(name, &e), qPrintable(e));
        int changed = 0, opened = 0;
        QObject::connect(&s, &Session::spectrumChanged, [&] { ++changed; });
        QObject::connect(&s, &Session::opened, [&] { ++opened; });
        const QString mixed = put(d, "mixed.csv", "nm,Sample 1 (A),Sample 2 (%T),Sample 3 (A)\n400,0.5,31.6,0.4\n410,0.6,25.1,0.5\n");
        r = runCli({"--server", name, "open", "--path", mixed});
        QVERIFY2(r["ok"].toBool() && r["spectra"].toArray().size() == 3, qPrintable(json(r)));
        QVERIFY(changed == 0 && opened == 1);
        QCOMPARE(r["message"].toString(), QStringLiteral("Opened 3 spectra from mixed.csv."));
        QCOMPARE(r["read"].toInt(), 3);
        QCOMPARE(s.openedSpectra().size(), 3);
        const OpenedView view = openedView(s.openedSpectra(), mixed, [&] { QString p; QStringList n; s.openedSpectra(&p, &n); return n; }());
        QCOMPARE(view.message, r["message"].toString());   // the window's words
        QCOMPARE(QJsonArray::fromStringList(view.notes), r["notes"].toArray());
        QVERIFY(view.converted == QStringList({"Sample 2 (%T)"}) && view.notes.last().startsWith("Converted to absorbance"));
        // 3: a units row "%" (or "%T", "% T") is percent transmittance, never absorbance without a word
        for (const char* u : {"%", "%T", "% T", "(%)"}) {
            QVERIFY(readCsvSpectra(put(d, "pct.csv", QByteArray("Wavelength,Sample 1\nnm,") + u + "\n400,50\n410,60\n"), {}, &v, &info, &e));
            QVERIFY2(v[0].ordinate == kPercentT && v[0].y == QVector<double>({50, 60}) && info.noUnit.isEmpty(), u);
        }
        QVERIFY(readCsvSpectra(put(d, "rp.csv", "Wavelength,Reflectance\nnm,%\n400,50\n"), {}, &v, &info, &e));
        QVERIFY(v[0].ordinate == "%R" && v[0].y[0] == 50);   // the name's unit stays; "%" says percent
        // 4: the widest header line counts for the decimal-comma check
        QVERIFY2(readCsvSpectra(put(d, "w.csv", "Wavelength,Sample 1,Sample 2\nnm,A\n400,0.5,0.6\n410,0.6,0.7\n"), {}, &v, &info, &e), qPrintable(e));
        QVERIFY(v.size() == 2 && v[1].y[0] == 0.6);
        // 6: a tab inside quotes does not split the line; quotes are taken away once ("""a""" is "a")
        QVERIFY2(readCsvSpectra(put(d, "tq.csv", "wavelength,\"Sample\t1 (A)\",\"Sample 2 (A)\"\n400,0.5,0.6\n"), {}, &v, &info, &e), qPrintable(e));
        QVERIFY(v.size() == 2 && v[0].title == "Sample\t1 (A)" && v[1].y[0] == 0.6);
        QVERIFY(readCsvSpectra(put(d, "qq.csv", "nm,\"\"\"Sample 1\"\" (A)\",B (A)\n400,0.5,0.6\n"), {}, &v, &info, &e));
        QCOMPARE(v[0].title, QStringLiteral("\"Sample 1\" (A)"));
        // 7: "(AU)", "[A.U.]", "(a.u.)" after a name are absorbance units; after Intensity, Counts or Signal: raw, asked
        QVERIFY(readCsvSpectra(put(d, "au2.csv", "wavelength_nm,Sample 1 (AU),Sample 2 [A.U.],Sample 3 (a.u.)\n400,0.5,0.6,0.7\n"), {kRaw, {}}, &v, &info, &e));
        QVERIFY(v.size() == 3 && v[0].ordinate == kAbs && v[1].ordinate == kAbs && v[2].ordinate == kAbs && info.noUnit.isEmpty());
        for (const char* h : {"Intensity (a.u.)", "Counts [AU]", "Signal (A.U.)"}) {
            QVERIFY(readCsvSpectra(put(d, "iau.csv", QByteArray("nm,") + h + "\n400,1200\n"), {}, &v, &info, &e));
            QVERIFY2(v[0].ordinate == kRaw && info.noUnit.size() == 1 && info.preselect == kRaw, h);
        }
    }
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
