// The window with the instrument menu: no instrument at the start, an instrument is connected only with Connect, the
// simulator measures, and the choice is locked while it does.
#include "gui/checkdialog.h"
#include "gui/instrumentmenu.h"
#include "gui/mainwindow.h"
#include "gui/onscreen.h"
#include "gui/plotwidget.h"
#include "gui/windowcommands.h"
#include "core/workflow.h"
#include "core/api.h"
#include "core/trafficlog.h"

#include <QAction>
#include <QDialog>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QThread>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <climits>
#include <QSettings>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QLineEdit>
#include <QTimer>
#include <QtTest>

using namespace uvvis;

class TestWindow : public QObject {
    Q_OBJECT
    static constexpr int kBusy = 30000;   // ms: a loaded test host (the full suite, -j4) may be slow; waits end at the state
    QTemporaryDir m_dir;
    int m_n = 0;
    MainWindow* window() {
        const QString ini = m_dir.filePath(QStringLiteral("s%1.ini").arg(++m_n));
        QSettings(ini, QSettings::IniFormat).setValue("users/sign_in", false);
        auto* w = new MainWindow(QStringLiteral("libreuvvis-test-window-%1").arg(QCoreApplication::applicationPid()), ini,
                                 m_dir.filePath("data"));
        w->show();
        return w;
    }
    static InstrumentMenu* menu(MainWindow& w) { return static_cast<InstrumentMenu*>(w.findChild<QComboBox*>("instrumentMenu")); }
    static void chooseSimulator(MainWindow& w) { menu(w)->choose(InstrumentMenu::simulatorKey()); }   // as the user does
    static QPushButton* connectButton(MainWindow& w) { return w.findChild<QPushButton*>("connectButton"); }

private slots:
    void aWindowAboveTheScreenIsMovedOntoIt() {   // the smallest screen, 1536x864, a panel at the top
        const QRect avail(0, 32, 1536, 832);
        const QRect r = onScreen(QRect(40, -120, 1440, 900), {avail}, avail);
        QVERIFY2(avail.contains(r), qPrintable(QStringLiteral("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height())));
        QCOMPARE(r.topLeft(), QPoint(40, 32));
        QCOMPARE(r.size(), QSize(1440, 832));   // shrunk to fit
        QCOMPARE(onScreen(QRect(40, 100, 1200, 700), {avail}, avail), QRect(40, 100, 1200, 700));   // one that fits stays
        // too large even at its minimum: the top (title bar) stays on the screen, the bottom runs over
        QCOMPARE(onScreen(QRect(0, -50, 1440, 900), {avail}, avail, QSize(1000, 900)).top(), 32);
        // a window smaller than its minimum that fits is left as it is (never enlarged)
        QCOMPARE(onScreen(QRect(100, 100, 600, 400), {avail}, avail, QSize(800, 500)), QRect(100, 100, 600, 400));
        // the real window, placed above the screen
        std::unique_ptr<MainWindow> w(window());
        w->show();
        int top = INT_MAX;   // above the topmost screen (a screen stacked above would otherwise take it)
        for (QScreen* sc : QGuiApplication::screens()) top = std::min(top, sc->availableGeometry().top());
        w->move(w->screen()->availableGeometry().left() + 10, top - 300);
        keepOnScreen(w.get());
        const QRect a = w->screen()->availableGeometry();   // the screen it landed on
        QVERIFY(w->frameGeometry().top() >= a.top());
        QVERIFY(w->frameGeometry().left() >= a.left());
    }
    void aWindowOffAllScreensIsCentredOnThePrimary() {
        const QRect primary(0, 0, 1536, 824), second(1536, 0, 1920, 1040);
        QCOMPARE(onScreen(QRect(5000, 3000, 1440, 860), {primary, second}, primary), QRect(47, 0, 1440, 824));
        QCOMPARE(onScreen(QRect(-3000, 200, 800, 600), {primary, second}, primary), QRect(367, 111, 800, 600));
        // mostly on the second screen: kept there
        QCOMPARE(onScreen(QRect(3000, 500, 800, 600), {primary, second}, primary), QRect(2656, 440, 800, 600));
    }
    void entries() {
        std::unique_ptr<MainWindow> w(window());
        QStringList keys;
        for (int i = 0; i < menu(*w)->count(); ++i) keys << menu(*w)->itemData(i).toString();
        QCOMPARE(keys, (QStringList{"lambda750", "uv2101pc", "gbc920", "uv3100pc", "simulator"}));
        QCOMPARE(menu(*w)->itemText(menu(*w)->count() - 1), QString("Simulator"));
        for (QAction* a : w->findChildren<QAction*>()) QVERIFY2(!a->text().contains("Practice"), qPrintable(a->text()));
        QVERIFY(menu(*w)->none());
        QVERIFY(menu(*w)->currentIndex() == -1 && menu(*w)->currentText().isEmpty());
        QCOMPARE(menu(*w)->placeholderText(), QString("No instrument"));
        QVERIFY(!connectButton(*w)->isVisible());
        QVERIFY(!w->session()->isConnected() && !w->session()->isActive());
    }
    void anOldFilesOnlySetting_data() {   // "files" was an entry until 0.8.9, "simulator" until 0.8.10
        QTest::addColumn<QString>("old");
        QTest::newRow("files") << "files";
        QTest::newRow("simulator") << "simulator";
    }
    void anOldFilesOnlySetting() {
        QFETCH(QString, old);
        const QString ini = m_dir.filePath(old + ".ini");
        {
            QSettings s(ini, QSettings::IniFormat);
            s.setValue("users/sign_in", false);
            s.setValue("gui/instrument_menu", old);
        }
        MainWindow w(QStringLiteral("libreuvvis-test-old-%1").arg(QCoreApplication::applicationPid()), ini, m_dir.filePath("data"));
        w.show();
        QVERIFY(menu(w)->none() && menu(w)->following() && !menu(w)->simulator() && !w.session()->isActive());   // and a detected instrument is still selected
        menu(w)->choose("uv2101pc");
        QCOMPARE(QSettings(ini, QSettings::IniFormat).value("gui/instrument_menu").toString(), QString("uv2101pc"));
    }
    void opensAnInstrumentsFile() {   // a GBC .UVD: shown with how it was measured; a damaged one changes nothing
        std::unique_ptr<MainWindow> w(window());
        w->openPath(TEST_DATA "/synthetic.UVD");
        const auto shows = [&w](const QString& t) {
            for (const QLabel* l : w->findChildren<QLabel*>())
                if (l->text().contains(t)) return true;
            return false;
        };
        QVERIFY(shows("slit 2 nm"));
        QVERIFY(shows("100 nm/min"));
        QFile in(TEST_DATA "/synthetic.UVD");
        QVERIFY(in.open(QIODevice::ReadOnly));
        QFile cut(m_dir.filePath("cut.UVD"));
        QVERIFY(cut.open(QIODevice::WriteOnly));
        cut.write(in.read(1000));
        cut.close();
        w->openPath(cut.fileName());
        QVERIFY(shows("cut.UVD is cut short"));
        QVERIFY(shows("slit 2 nm"));
        QByteArray norm = in.seek(0) ? in.readAll() : QByteArray();   // values in a unit of their own: drawn, no blank asked for
        norm.replace(0x10e, 9, "Norm. Abs");
        QFile nf(m_dir.filePath("norm.UVD"));
        QVERIFY(nf.open(QIODevice::WriteOnly));
        nf.write(norm);
        nf.close();
        w->openPath(nf.fileName());
        QVERIFY(shows("501 points"));
        QVERIFY(!w->findChild<PlotWidget*>()->hidesRaw());
    }
    void numbersOfOpenedFiles() {   // each number beside its error, and one sentence where it cannot be trusted
        std::unique_ptr<MainWindow> w(window());
        const auto shows = [&w](const QString& t) {
            for (const QLabel* l : w->findChildren<QLabel*>())
                if (l->text().contains(t)) return true;
            return false;
        };
        const auto file = [this](const char* name, const QByteArray& text) {
            QFile f(m_dir.filePath(name));
            if (f.open(QIODevice::WriteOnly)) f.write(text);
            return f.fileName();
        };
        const QByteArray head = "# LibreUVVis 0.8.11 calibration c (Beer-Lambert: A = slope * c + intercept)\n"
                                "# wavelength_nm: 525, path_cm: 1, unit: mM, through_zero: no, by: reading\nkind,name,conc_mM,A,used_in_fit\n";
        w->openPath(file("c_calibration.csv", head + "standard,s,0.1,0.242,yes\nstandard,s,0.2,0.478,yes\nstandard,s,0.3,0.722,yes\n"
                         "standard,s,0.4,0.958,yes\nunknown,dye_001,,0.55,\nunknown,dye_002,,1.6,\n"));
        QVERIFY(shows(QStringLiteral("ε = 2392 ± 11 L mol")));
        QVERIFY(shows("dye_002: Above the highest standard. Dilute it or measure a higher standard."));
        if (qEnvironmentVariableIsSet("NUMBERS_PICTURE")) w->grab().save(qEnvironmentVariable("NUMBERS_PICTURE"));
        w->openPath(file("d_calibration.csv", head + "standard,s,0.1,0.242,yes\nstandard,s,0.2,0.478,yes\n"));
        QVERIFY(shows(QStringLiteral("No ± yet: measure one more standard")));
        QLineEdit* nm = nullptr;
        for (QLineEdit* l : w->findChildren<QLineEdit*>()) if (l->placeholderText() == "nm, e.g. 440") nm = l;
        QVERIFY(nm);
        nm->setText("450, 500");
        w->openPath(file("t.csv", "nm,%T\n400,100\n450,1\n500,10\n550,100\n"));   // A 2 and 1; %T was shown as A
        QVERIFY(shows("A450 2.000 · A500 1.000 · 450/500 = <b") && shows(">2.00</b>"));
        w->openPath(file("e.csv", "nm,raw_signal\n400,1\n450,0.2\n500,0.1\n550,1\n"));   // energy is not called A
        QVERIFY(shows("450 nm: 0.2000") && !shows("A450"));
    }
    // Another program's CSV with several columns: all of them in this window; a unit or a reading that the file does not
    // give is asked once, the dialog only shows what core decided; from outside, options instead of questions
    void opensEveryColumn() {
        std::unique_ptr<MainWindow> w(window());
        const auto shows = [&w](const QString& t) {
            for (const QLabel* l : w->findChildren<QLabel*>())
                if (l->isVisible() && l->text().contains(t)) return true;
            return false;
        };
        const auto file = [this](const char* name, const QByteArray& text) {
            QFile f(m_dir.filePath(name));
            if (f.open(QIODevice::WriteOnly)) f.write(text);
            return f.fileName();
        };
        QStringList asked, answers;
        QTimer clicker;   // answers each question with the next answer, by its button's text
        connect(&clicker, &QTimer::timeout, this, [&] {
            auto* m = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!m || answers.isEmpty()) return;
            asked << m->windowTitle() + ": " + m->text();
            const QString a = answers.takeFirst();
            for (QAbstractButton* b : m->buttons())
                if (b->text().startsWith(a)) return b->click();
            m->reject();
        });
        clicker.start(20);
        const QString three = file("cols.csv", "nm,Sample 1,Sample 2,SD\n400,0.5,0.25,0.01\n410,0.6,0.3,0.01\n");
        answers = {"%T"};
        w->openPath(three);
        QCOMPARE(asked.size(), 1);
        // the title is not shown on macOS: the question itself is checked
        QVERIFY2(asked[0].contains("No unit is given in cols.csv (Sample 1, Sample 2)"), qPrintable(asked[0]));
        QVERIFY(shows("Opened 2 spectra from cols.csv."));
        QVERIFY(shows("Left out, not spectra: SD."));
        QVERIFY(shows("read as %T, as chosen"));
        asked.clear();
        answers = {"Decimal commas", "Absorbance"};   // the reading first, then the unit
        w->openPath(file("amb.csv", "400,5,0,25\n401,0,0,5\n"));
        QCOMPARE(asked.size(), 2);
        QVERIFY2(asked[0].contains("amb.csv starts with \"400,5,0,25\", which reads two ways"), qPrintable(asked[0]));
        QVERIFY(shows("Read with decimal commas"));
        asked.clear();
        answers = {"Cancel"};
        w->openPath(file("amb2.csv", "400,5,0,25\n401,0,0,5\n"));
        QVERIFY(shows("Nothing opened"));
        asked.clear();
        w->openPath(file("own.csv", "wavelength_nm,absorbance\n400,0.5\n410,0.6\n"));   // a unit given: nothing asked
        QVERIFY(asked.isEmpty());
        clicker.stop();
        // from outside: the session's open with options; no question; the window shows every column
        QVERIFY(outside([&]() -> QString {
            QJsonObject r = ask("open", {}, {{"path", m_dir.filePath("amb.csv")}});
            if (r["ok"].toBool() || !r["error"].toString().contains("reads two ways")) return "amb " + text(r);
            if (r = ask("open", {}, {{"path", three}, {"unit", "raw"}}); !r["ok"].toBool()) return text(r);
            if (ask("window").contains("question")) return "asked";
            return {};
        }));
        QTRY_VERIFY_WITH_TIMEOUT(shows("Opened 2 spectra from cols.csv."), kBusy);
        QVERIFY(shows("read as raw signal, as chosen"));
        // the window's own File > Open from outside: the file, then the window's question, answered from outside
        QVERIFY(outside([&]() -> QString {
            QJsonObject r = ask("file.open");
            if (!r.contains("question")) return "no file dialog " + text(r);
            r = ask("answer", {three});
            if (r["question"].toObject()["title"] != "Which unit?") return "no unit question " + text(r);
            if (r = ask("answer", {"Absorbance"}); r.contains("question")) return text(r);
            return {};
        }));
        QTRY_VERIFY_WITH_TIMEOUT(shows("read as absorbance, as chosen"), kBusy);
    }
    // Review 01-02: the first column is the current spectrum (File > Open and the open command alike); a column in another
    // unit is not opened and the message says so; "wavelength_nm,..." of another program is read as the rest
    void openedColumnsReview() {
        std::unique_ptr<MainWindow> w(window());
        const auto shows = [&w](const QString& t) {
            for (const QLabel* l : w->findChildren<QLabel*>())
                if (l->isVisible() && l->text().contains(t)) return true;
            return false;
        };
        const auto onPlot = [&w](const QString& title, bool main) {   // main: the main trace (the current spectrum)
            for (const PlotWidget* p : w->findChildren<PlotWidget*>()) {
                const QVector<Spectrum> v = p->shownSpectra();
                for (int i = 0; i < v.size(); ++i)
                    if (v[i].title == title && (!main || i == v.size() - 1)) return true;
            }
            return false;
        };
        const auto file = [this](const char* name, const QByteArray& text) {
            QFile f(m_dir.filePath(name));
            if (f.open(QIODevice::WriteOnly)) f.write(text);
            return f.fileName();
        };
        QStringList asked, answers;
        QTimer clicker;
        connect(&clicker, &QTimer::timeout, this, [&] {
            auto* m = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!m || answers.isEmpty()) return;
            asked << m->windowTitle() + ": " + m->text();
            const QString a = answers.takeFirst();
            for (QAbstractButton* b : m->buttons())
                if (b->text().startsWith(a)) return b->click();
            m->reject();
        });
        clicker.start(20);
        answers = {"Raw signal"};
        w->openPath(file("mixed.csv", "nm,Abs,%T,Counts\n400,0.5,31.6,1200\n410,0.6,25.1,1100\n"));
        QCOMPARE(asked.size(), 1);
        QVERIFY(shows("Opened 3 spectra from mixed.csv, 2 shown."));
        QVERIFY(shows("Converted to absorbance (A = 2 − log10 %T): %T."));
        QVERIFY(shows("Listed, not shown (one plot has one unit, absorbance): Counts (raw signal)."));
        QVERIFY(onPlot("Abs", true) && !onPlot("Counts", false) && onPlot("%T", false));
        asked.clear();
        answers = {"Raw signal"};
        w->openPath(file("wl.csv", "wavelength_nm,Intensity,SD,n\n400,1200,12,3\n410,1100,10,3\n"));
        QCOMPARE(asked.size(), 1);   // the unit question, as for any other program's file
        QVERIFY(shows("Left out, not spectra: SD, n."));
        QVERIFY(shows("2 points · raw"));   // the current spectrum (raw signal is not drawn unless asked for)
        clicker.stop();
        w->openPath(file("first.csv", "nm,First (A),Second (A)\n400,0.1,0.9\n410,0.2,0.8\n"));
        QVERIFY(onPlot("First (A)", true) && onPlot("Second (A)", false));
        const QString two = file("two.csv", "nm,One (A),Two (A)\n400,0.1,0.9\n410,0.2,0.8\n");
        QVERIFY(outside([&]() -> QString {
            QJsonObject r = ask("open", {}, {{"path", two}});
            if (!r["ok"].toBool()) return text(r);
            r = ask("spectrum");
            if (r["spectrum"].toObject()["title"] != "One (A)") return "current " + text(r);
            return {};
        }));
        QTRY_VERIFY(onPlot("One (A)", true));
        // agy 01-02: from outside the same count and note as File > Open; one path: the one before stays the previous
        const QString mixed2 = file("mixed2.csv", "nm,P (A),Q (%T),R (A)\n400,0.5,31.6,0.4\n410,0.6,25.1,0.5\n");
        QVERIFY(outside([&]() -> QString {
            const QJsonObject r = ask("open", {}, {{"path", mixed2}});
            return r["message"] == "Opened 3 spectra from mixed2.csv." ? QString() : text(r);
        }));
        QTRY_VERIFY(shows("Opened 3 spectra from mixed2.csv."));
        QVERIFY(shows("Converted to absorbance (A = 2 − log10 %T): Q (%T)."));
        const QString single = file("single.csv", "nm,Single (A)\n400,0.3\n410,0.4\n");
        QVERIFY(outside([&]() -> QString {
            const QJsonObject r = ask("open", {}, {{"path", single}});
            return r["ok"].toBool() ? QString() : text(r);
        }));
        QTRY_VERIFY(onPlot("single", true));
        int times = 0;
        for (const PlotWidget* p : w->findChildren<PlotWidget*>())
            for (const Spectrum& s : p->shownSpectra()) times += s.title == "single";
        QCOMPARE(times, 1);
        QVERIFY(onPlot("P (A)", false));   // the previous: the current before it, not a copy of the new one
    }
    // Mixed units: the remote reply and the window agree; raw signal listed unticked under Spectra, shown on
    // its own when ticked (from outside: main.spectrum-N on|off)
    void mixedUnitsListed() {
        std::unique_ptr<MainWindow> w(window());
        const auto shows = [&w](const QString& t) {
            for (const QLabel* l : w->findChildren<QLabel*>())
                if (l->isVisible() && l->text().contains(t)) return true;
            return false;
        };
        QFile f(m_dir.filePath("three.csv"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("nm,Abs (A),Trans (%T),Counts\n400,0.5,10,1200\n410,0.6,0,1100\n420,0.7,50,1000\n");
        f.close();
        QJsonObject reply;
        QVERIFY(outside([&]() -> QString {
            reply = ask("open", {}, {{"path", f.fileName()}, {"unit", "raw"}});
            return reply["ok"].toBool() ? QString() : text(reply);
        }));
        QTRY_VERIFY(shows(reply["message"].toString()));
        QCOMPARE(reply["message"].toString(), QStringLiteral("Opened 3 spectra from three.csv, 2 shown."));
        for (const QJsonValue& n : reply["notes"].toArray()) QVERIFY2(shows(n.toString()), qPrintable(n.toString()));
        QCOMPARE(reply["left_out_points"].toInt(), 1);
        QPushButton* b = nullptr;
        for (QPushButton* p : w->findChildren<QPushButton*>()) if (p->property("command") == "main.spectra") b = p;
        QVERIFY(b && b->isVisible() && b->isEnabled());
        QCOMPARE(b->text(), QStringLiteral("Spectra: 2 of 3 shown"));
        QVERIFY(outside([&]() -> QString {   // the window's list: the two shown ticked, Counts listed unticked
            QJsonObject r;
            if (r = ask("main.spectrum-1"); r["value"] != "on" || !r["text"].toString().startsWith("Abs (A)")) return text(r);
            if (r = ask("main.spectrum-2"); r["value"] != "on" || !r["text"].toString().contains("(%T) → absorbance")) return text(r);
            if (r = ask("main.spectrum-3"); r["value"] != "off" || r["text"] != reply["listed"].toArray()[0].toString()) return text(r);
            if (r = ask("main.spectrum-3", {"on"}); !r["ok"].toBool()) return text(r);   // shown on its own
            if (r = ask("main.spectrum-1"); r["value"] != "off") return "A still ticked " + text(r);
            if (r = ask("main.spectrum-3"); r["value"] != "on") return text(r);
            return {};
        }));
        QTRY_COMPARE(b->text(), QStringLiteral("Spectra: 1 of 3 shown"));
        QVERIFY(shows("Counts"));   // the current spectrum's title
        QVERIFY(outside([&]() -> QString {
            QJsonObject r;
            if (r = ask("main.spectrum-1", {"on"}); !r["ok"].toBool()) return text(r);
            if (r = ask("main.spectrum-3"); r["value"] != "off") return text(r);
            return {};
        }));
        QTRY_COMPARE(b->text(), QStringLiteral("Spectra: 1 of 3 shown"));
    }
    // agy 01-02 on the mixed-unit change (window: faults 1, 5 and 6)
    void spectraReviewAgy() {
        std::unique_ptr<MainWindow> w(window());
        const auto shows = [&w](const QString& t) {
            for (const QLabel* l : w->findChildren<QLabel*>())
                if (l->isVisible() && l->text().contains(t)) return true;
            return false;
        };
        const auto spec = [](const QString& title, const QString& ord, const QVector<double>& y, const QString& unit = {}) {
            Spectrum s;
            s.title = title, s.ordinate = ord, s.y = y;
            for (int i = 0; i < y.size(); ++i) s.x << 400 + 10 * i;
            if (!unit.isEmpty()) s.meta["unit"] = unit;
            return s;
        };
        const auto entries = [&w] {
            w->fillSpectraMenu();
            QStringList l;
            for (QAction* a : w->m_spectraMenu->actions()) l << a->text() + (a->isChecked() ? " on" : " off");
            return l;
        };
        // 5: the file's own unit in the Spectra list and the note
        w->showOpened({spec("C", kRaw, {1, 2}, "counts"), spec("V", kRaw, {3, 4}, "mV")}, "u.csv", {});
        QCOMPARE(entries(), QStringList({"C (counts) on", "V (mV) off"}));
        QVERIFY(shows("Listed, not shown (one plot has one unit, counts): V (mV)."));
        QCOMPARE(w->m_spectraBtn->text(), QStringLiteral("Spectra: 1 of 2 shown"));
        // 1: the last shown one unticked: nothing shown, as after Clear; Save says there is nothing to save
        w->fillSpectraMenu();
        w->m_spectraMenu->actions().at(0)->setChecked(false);
        QCOMPARE(w->m_spectraBtn->text(), QStringLiteral("Spectra: 0 of 2 shown"));
        QVERIFY(w->m_current.isEmpty() && w->m_previous.isEmpty());
        QCOMPARE(w->m_lastName->text(), QStringLiteral("No measurement shown"));
        QVERIFY(w->m_readout->text().isEmpty() && w->m_ratioResult->text().isEmpty());
        QVERIFY(w->m_plot->shownSpectra().isEmpty());
        QAction* save = nullptr;
        for (QAction* m : w->menuBar()->actions())
            if (m->menu()) for (QAction* a : m->menu()->actions()) if (a->text().startsWith("Save the shown spectrum")) save = a;
        QVERIFY(save);
        save->trigger();
        QVERIFY(shows("No spectrum to save yet."));
        QCOMPARE(entries(), QStringList({"C (counts) off", "V (mV) off"}));   // the list stays
        // 6: a scan in progress in another unit: the ticked spectra are not drawn, so not counted as shown
        w->showOpened({spec("P", kAbs, {0.1, 0.2}), spec("Q", kAbs, {0.3, 0.4})}, "p.csv", {});
        QCOMPARE(w->m_spectraBtn->text(), QStringLiteral("Spectra: 2 of 4 shown"));
        const Spectrum live = spec("scan", kPercentT, {50, 60});
        w->showSingles(&live);
        QCOMPARE(w->m_spectraBtn->text(), QStringLiteral("Spectra: 0 of 4 shown"));
        QCOMPARE(w->m_plot->shownSpectra().size(), 1);   // the scan only
        const Spectrum liveA = spec("scan", kAbs, {0.5, 0.6});
        w->showSingles(&liveA);
        QCOMPARE(w->m_spectraBtn->text(), QStringLiteral("Spectra: 2 of 4 shown"));
        QCOMPARE(w->m_plot->shownSpectra().size(), 3);
        w->clearShown();
        w->m_singles.clear();
        // a heading that ends in its unit: the unit once; a converted one as "→ absorbance"
        {
            Spectrum t = spec("Sample 2 (%T)", kAbs, {0.5, 0.3});
            t.meta["converted_from"] = "%T";
            w->showOpened({spec("Sample 1 (A)", kAbs, {0.1, 0.2}), t}, "h.csv", {});
            const QStringList e = entries();
            QVERIFY2(e.contains("Sample 1 (A) on") && e.contains("Sample 2 (%T) → absorbance on"), qPrintable(e.join(" | ")));
        }
    }
    // A picture of the window with the Spectra list open (LIBREUVVIS_SPECTRA_SHOT=file.png), 1536x864, synthetic spectra
    void spectraMenuPicture() {
        const QString png = qEnvironmentVariable("LIBREUVVIS_SPECTRA_SHOT");
        if (png.isEmpty()) QSKIP("LIBREUVVIS_SPECTRA_SHOT not set");
        std::unique_ptr<MainWindow> w(window());
        w->resize(1536, 864);
        const auto band = [](const QString& title, const QString& ord, double centre, double height, double base) {
            Spectrum s;
            s.title = title, s.ordinate = ord;
            for (double nm = 300; nm <= 800; nm += 2) {
                const double a = base + height * std::exp(-std::pow((nm - centre) / 40, 2));
                s.x << nm, s.y << (ord == kPercentT ? 100 * std::pow(10, -a) : ord == kRaw ? 40000 * std::pow(10, -a) : a);
            }
            return s;
        };
        w->showOpened({band("Sample 1 (A)", kAbs, 450, 0.8, 0.05), band("Sample 2 (%T)", kPercentT, 520, 0.6, 0.04),
                       band("Sample 3 (A)", kAbs, 600, 0.5, 0.03), band("Intensity", kRaw, 500, 0.3, 0.1)},
                      "three-samples.csv", {});
        QApplication::processEvents();
        w->fillSpectraMenu();
        w->m_spectraMenu->popup(w->m_spectraBtn->mapToGlobal(QPoint(0, w->m_spectraBtn->height())));
        QTRY_VERIFY(w->m_spectraMenu->isVisible());
        QApplication::processEvents();
        QPixmap all = w->grab();
        QPainter p(&all);
        p.drawPixmap(w->mapFromGlobal(w->m_spectraMenu->pos()), w->m_spectraMenu->grab());
        p.end();
        QVERIFY(all.save(png));
        qInfo().noquote() << "window" << w->size() << "minimum" << w->minimumSizeHint() << "button:" << w->m_spectraBtn->text() << "menu at" << w->mapFromGlobal(w->m_spectraMenu->pos()) << w->m_spectraMenu->size();
        w->m_spectraMenu->close();
    }
    // The commands come from a second thread, as from the command line; the window's thread runs its event loop meanwhile
    // (a dialog that is opened stays open, and the next command answers it). A watchdog names what is open.
    static QJsonObject ask(const QString& cmd, const QStringList& args = {}, const QJsonObject& more = {}) {
        QJsonObject q = more, r;
        q["cmd"] = cmd, q["args"] = QJsonArray::fromStringList(args), q["cwd"] = QDir::tempPath();
        QString e;
        if (!ApiClient(QStringLiteral("libreuvvis-test-window-%1").arg(QCoreApplication::applicationPid())).request(q, &r, &e, kBusy)) r["error"] = e;
        return r;
    }
    static bool outside(const std::function<QString()>& script) {   // empty: all as expected; else what was not
        QEventLoop loop;
        QString wrong;
        std::unique_ptr<QThread> t(QThread::create([&] { wrong = script(); }));
        connect(t.get(), &QThread::finished, &loop, &QEventLoop::quit);
        QTimer dog;
        connect(&dog, &QTimer::timeout, &loop, [] {
            QWidget* m = QApplication::activeModalWidget();
            qWarning() << "open too long:" << (m ? m->windowTitle() : QString());
            if (m) m->close();
        });
        dog.start(2 * kBusy);
        QTimer after;                                       // a script that ended early leaves its dialog open: its loop is inside ours
        connect(&after, &QTimer::timeout, &loop, [&t] {
            if (t->isFinished()) for (QWidget* d : QApplication::topLevelWidgets()) if (qobject_cast<QDialog*>(d) && d->isVisible()) d->close();
        });
        after.start(200);
        t->start();
        loop.exec();
        t->wait();
        if (!wrong.isEmpty()) qWarning().noquote() << wrong;
        return wrong.isEmpty();
    }
    static QString text(const QJsonObject& o) { return o["error"].toString() + ' ' + QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)).left(1500); }
    void everyControlHasACommand() {
        std::unique_ptr<MainWindow> w(window());
        const QStringList left = w->commands()->uncovered();
        if (qEnvironmentVariableIsSet("LIBREUVVIS_LIST")) qInfo().noquote() << w->commands()->names().join('\n');
        QVERIFY2(left.isEmpty(), qPrintable(left.join('\n')));
    }
    void drivenFromOutside() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        const QString png = m_dir.filePath("p.png");
        QVERIFY(outside([&]() -> QString {
            QJsonObject r;
            if (r = ask("window"); !r["ok"].toBool() || r["mode"] != "Measure") return text(r);
            if (r = ask("left.no-such-thing"); r["ok"].toBool()) return text(r);
            if (r = ask("simulator", {"maybe"}); r["ok"].toBool()) return "maybe " + text(r);
            if (r = ask("simulator", {"on"}); !r["ok"].toBool()) return text(r);
            if (r = ask("wait"); !r["ok"].toBool()) return text(r);
            if (r = ask("window"); !r["simulator"].toBool() || !r["connected"].toBool() || r["instrument"] != "Simulator") return text(r);
            if (r = ask("left.mode-series", {"on"}); !r["ok"].toBool()) return text(r);
            if (r = ask("window"); r["mode"] != "Series") return text(r);
            if (r = ask("left.mode-measure", {"on"}); !r["ok"].toBool()) return text(r);
            if (r = ask("panel.sample-name", {"holmium oxide"}); !r["ok"].toBool()) return text(r);
            if (r = ask("picture", {png}); !r["ok"].toBool()) return text(r);
            if (r = ask("picture", {png}); r["ok"].toBool()) return "replaced " + text(r);
            ask("sim", {}, {{"key", "time_scale"}, {"value", 1}});
            if (r = ask("panel.new-blank"); !r["ok"].toBool()) return text(r);
            if (r = ask("main.continue"); !r["ok"].toBool()) return text(r);   // the blank is in
            if (const QJsonObject s = ask("window"); !s["busy"].toBool()) return "no blank " + text(r) + text(s);
            if (r = ask("simulator", {"off"}); r["ok"].toBool()) return "ended while it measures " + text(r);
            if (!r["error"].toString().contains("simulated")) return "no reason " + text(r);
            if (r = ask("top.instrument", {"UV-2101PC"}); r["ok"].toBool() || !r["error"].toString().contains("simulated")) return "menu " + text(r);
            if (r = ask("stop"); !r["ok"].toBool()) return text(r);
            ask("wait");
            return {};
        }));
        QVERIFY(QFile::exists(png));
        QTRY_VERIFY(menu(*w)->isEnabled());
        QVERIFY(outside([] { const QJsonObject r = ask("simulator", {"off"}); return r["ok"].toBool() && !r["simulator"].toBool() ? QString() : text(r); }));
        QVERIFY(!w->session()->isConnected() && !menu(*w)->simulator());
    }
    // A real port (one that does not exist here): nothing is opened from outside without the operator's consent, by no way
    void aRealInstrumentNeedsConsent() {
        std::unique_ptr<MainWindow> w(window());
        const QString port = "no-such-port-0";
        int approved = -1;
        const auto approvals = [&] { QMetaObject::invokeMethod(w.get(), [&] { approved = w->session()->approvedPorts().size(); }, Qt::BlockingQueuedConnection); return approved; };
        QVERIFY(outside([&]() -> QString {
            QJsonObject r;
            const QJsonObject c{{"instrument", "uv2101pc"}, {"port", port}};
            if (r = ask("connect", {}, c); r["ok"].toBool() || approvals()) return "connect " + text(r);
            if (r = ask("reconnect"); r["ok"].toBool() || approvals()) return "reconnect " + text(r);
            if (r = ask("instrument.reconnect"); r["ok"].toBool() || approvals()) return "menu " + text(r);
            if (r = ask("top.instrument", {"UV-2101PC"}); !r["ok"].toBool()) return text(r);
            // Connect by its button, in one go or step by step
            if (r = ask("top.connect"); !r.contains("question")) return text(r);
            if (r = ask("connect.port", {port}); !r["ok"].toBool()) return text(r);
            if (r = ask("connect.connect"); r["ok"].toBool() || approvals()) return "button " + text(r);
            if (!r["error"].toString().contains("yes")) return "no reason " + text(r);
            // --yes for the button does not last until the next command
            if (r = ask("top.connect", {"--yes"}); !r.contains("question")) return text(r);
            if (r = ask("connect.port", {port}); !r["ok"].toBool()) return text(r);
            if (r = ask("connect.connect"); r["ok"].toBool() || approvals()) return "old yes " + text(r);
            // the dialog opened by a hand at the window, its button pressed from outside
            QMetaObject::invokeMethod(w.get(), [&] { QTest::mouseClick(connectButton(*w), Qt::LeftButton); }, Qt::QueuedConnection);
            for (int i = 0; i < 40 && !ask("window").contains("question"); ++i) QThread::msleep(50);
            if (r = ask("connect.port", {port}); !r["ok"].toBool()) return "by hand " + text(r);
            r = ask("connect.connect");
            QThread::msleep(200);
            if (approvals()) return "dialog opened by hand " + text(r);
            // opened from outside, finished by a hand: what it holds came from outside
            if (r = ask("top.connect"); !r.contains("question")) return text(r);
            if (r = ask("connect.port", {port}); !r["ok"].toBool()) return text(r);
            QMetaObject::invokeMethod(w.get(), [&] {
                for (QPushButton* b : QApplication::activeModalWidget()->findChildren<QPushButton*>())
                    if (b->property("command") == "connect.connect") return QTest::mouseClick(b, Qt::LeftButton);
            }, Qt::QueuedConnection);
            for (int i = 0; i < 40 && (r = ask("window")).contains("question"); ++i) QThread::msleep(50);
            if (r.contains("question") || approvals()) return "finished by hand " + text(r);
            if (!r["message"].toString().contains("filled in from outside")) return "no reason by hand " + text(r);
            // an answer that came with a command, a hand at the window in between; a yes with a command that only looks
            r = ask("top.connect", {"--answer", "Connect"});
            if (approvals()) return "answer " + text(r);
            if (ask("window").contains("question")) ask("answer", {"close"});
            ask("window", {"--yes"});
            if (r = ask("top.connect"); !r.contains("question")) return text(r);
            if (r = ask("connect.port", {port}); !r["ok"].toBool()) return text(r);
            ask("window", {"--yes"});
            if (r = ask("answer", {"Connect"}); r["ok"].toBool() || approvals()) return "yes with window " + text(r);
            // --yes with a field is over when the field is set: a hand on Connect afterwards does not open what was named from outside
            if (r = ask("top.connect"); !r.contains("question")) return text(r);
            if (r = ask("connect.port", {port, "--yes"}); !r["ok"].toBool()) return text(r);
            QMetaObject::invokeMethod(w.get(), [&] {
                for (QPushButton* b : QApplication::activeModalWidget()->findChildren<QPushButton*>())
                    if (b->property("command") == "connect.connect") return QTest::mouseClick(b, Qt::LeftButton);
            }, Qt::QueuedConnection);
            for (int i = 0; i < 40 && (r = ask("window")).contains("question"); ++i) QThread::msleep(50);
            if (r.contains("question") || approvals()) return "yes with the port field " + text(r);
            // and a refused port is not offered to the next one at the window
            if (r = ask("top.connect"); !r.contains("question")) return text(r);
            if (r = ask("connect.port"); r["value"].toString().contains(port)) return "offered again " + text(r);
            ask("answer", {"close"});
            // the lamps and the initialisation ask for no port of their own
            for (const char* c : {"top.lamps", "instrument.reconnect"}) {
                r = ask(c);
                if (approvals()) return c + text(r);
                if (ask("window").contains("question")) ask("answer", {"close"});
            }
            if (r = ask("initialise"); r["ok"].toBool() || approvals()) return "initialise " + text(r);
            // with the operator's consent it gets as far as the port, which is not there
            if (r = ask("top.connect"); !r.contains("question")) return text(r);
            if (r = ask("connect.port", {port}); !r["ok"].toBool()) return text(r);
            r = ask("connect.connect", {"--yes"});
            if (approvals() != 1) return "with consent " + text(r);
            ask("wait");
            for (int i = 0; i < 20; ++i) {   // "Connection failed"
                r = ask("window");
                if (!r.contains("question")) { QThread::msleep(50); continue; }
                ask("answer", {"OK"});
                break;
            }
            return {};
        }));
        QVERIFY(!w->session()->isConnected());
    }
    // The sign-in page and the question before the automatic sign-out
    void signInFromOutside() {
        const QString ini = m_dir.filePath("signin.ini");
        {
            QSettings s(ini, QSettings::IniFormat);
            s.setValue("users/sign_in", true);
        }
        qputenv("LIBREUVVIS_AUTO_SIGNOUT_S", "72");
        const auto tidy = qScopeGuard([] { qunsetenv("LIBREUVVIS_AUTO_SIGNOUT_S"); });
        MainWindow w(QStringLiteral("libreuvvis-test-window-%1").arg(QCoreApplication::applicationPid()), ini, m_dir.filePath("signin"));
        w.show();
        QVERIFY(outside([&]() -> QString {
            QJsonObject r;
            if (r = ask("window"); r["mode"] != "Sign in") return text(r);
            if (r = ask("simulator", {"on"}); r["ok"].toBool()) return "simulator before the sign-in " + text(r);
            if (r = ask("top.connect"); r.contains("question") || r["ok"].toBool()) return "connect before the sign-in " + text(r);
            if (r = ask("signin.new-user"); !r.contains("question")) return text(r);
            if (r = ask("new-user.name", {"Test User"}); !r["ok"].toBool()) return text(r);
            QStringList left;
            QMetaObject::invokeMethod(&w, [&] { left = w.commands()->uncovered(); }, Qt::BlockingQueuedConnection);
            if (!left.isEmpty()) return left.join('\n');
            if (r = ask("answer", {"Create"}); !r["ok"].toBool() || r["signed_in"] != "Test User") return text(r);
            // the usage log and the session log in it, both with clear names
            if (r = ask("file.usage-log"); !r.contains("question")) return text(r);
            QMetaObject::invokeMethod(&w, [&] { left = w.commands()->uncovered(); }, Qt::BlockingQueuedConnection);
            if (!left.isEmpty()) return left.join('\n');
            if (r = ask("answer", {"close"}); r.contains("question")) return text(r);
            for (int i = 0; i < 400 && !(r = ask("window")).contains("question"); ++i) QThread::msleep(50);
            if (!r.contains("question")) return "no question before the sign-out " + text(r);
            QMetaObject::invokeMethod(&w, [&] { left = w.commands()->uncovered(); }, Qt::BlockingQueuedConnection);
            if (!left.isEmpty()) return left.join('\n');
            for (const QString& a : {QString("close"), QString("Stay signed in"), QString("OK")})
                if (r = ask("answer", {a}); r["ok"].toBool()) return "answered " + text(r);
            for (const QJsonValue& c : ask("window")["question"].toObject()["choices"].toArray())
                if (c != "close") if (r = ask(c.toString()); r["ok"].toBool()) return "pressed " + text(r);
            if (r = ask("simulator", {"on"}); r["ok"].toBool()) return "simulator " + text(r);
            if (r = ask("window"); !r.contains("question")) return "gone " + text(r);
            return {};
        }));
    }
    // The question whether to initialise, and the window that shows it: opened, answered and finished from outside
    void initialisesFromOutside_data() {
        QTest::addColumn<QString>("kind");
        QTest::newRow("uv2101pc") << "uv2101pc";
        QTest::newRow("gbc920") << "gbc920";
    }
    void initialisesFromOutside() {
        QFETCH(QString, kind);
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        QVERIFY(outside([&]() -> QString {
            QJsonObject r;
            QStringList left;
            const auto names = [&] { QMetaObject::invokeMethod(w.get(), [&] { left = w->commands()->uncovered(); }, Qt::BlockingQueuedConnection); return left.isEmpty(); };
            if (r = ask("top.instrument", {kind == "gbc920" ? "GBC UV/VIS 920" : "UV-2101PC"}); !r["ok"].toBool()) return text(r);
            if (r = ask("top.connect"); !r.contains("question")) return text(r);
            if (!names()) return left.join('\n');
            if (r = ask("connect.port", {"no-such-port-1"}); !r["ok"].toBool()) return text(r);
            if (r = ask("answer", {"close"}); r.contains("question")) return text(r);
            if (r = ask("connect", {}, {{"instrument", kind}, {"port", "sim"}, {"sim_cold", true}}); !r["ok"].toBool()) return text(r);
            for (int i = 0; i < 100 && !(r = ask("window")).contains("question"); ++i) QThread::msleep(50);
            if (!r["question"].toObject()["title"].toString().contains("not initialised")) return "no question " + text(r);
            if (!names()) return left.join('\n');
            if (r = ask("answer", {"Initialise"}); r["error"].toString().contains("real instrument")) return text(r);
            bool seen = false;
            for (int i = 0; i < 200; ++i) {
                r = ask("window");
                if (r.contains("question")) { seen = true; if (!names()) return left.join('\n'); }
                if (seen && r["connected"].toBool() && !r["busy"].toBool()) break;
                QThread::msleep(50);
            }
            if (!seen || !r["connected"].toBool()) return "not initialised " + text(r);
            for (int i = 0; i < 3 && ask("window").contains("question"); ++i) ask("answer", {"close"});
            if (r = ask("window"); r.contains("question")) return "stays open " + text(r);
            return {};
        }));
        QVERIFY(w->session()->isConnected() && w->session()->isSimulated());
    }
    // Every entry and button that opens something ("…"), in each mode, and what the program shows by itself
    void everyDialogHasClearCommands() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        QStringList titles, wrong;
        QVERIFY(outside([&]() -> QString {
            QJsonObject r;
            if (r = ask("simulator", {"on"}); !r["ok"].toBool()) return text(r);
            ask("wait");
            QSet<QString> done;
            for (const char* mode : {"measure", "series", "queue", "calibrate"}) {
                if (r = ask(QString("left.mode-") + mode, {"on"}); !r["ok"].toBool()) return text(r);
                QStringList open{"top.lamps", "help.about-libreuvvis", "help.instructions", "help.methods-and-references"};
                for (const QJsonValue& v : ask("commands")["commands"].toArray()) {
                    const QJsonObject c = v.toObject();
                    if (c["kind"] == "press" && (c["text"].toString() + c["label"].toString()).contains(QString::fromUtf8("…"))) open << c["command"].toString();
                }
                for (const QString& c : open) {
                    if (done.contains(c)) continue;
                    r = ask(c);
                    QStringList left;
                    if (!r.contains("question")) {
                        if (r["ok"].toBool()) done << c;
                        else if (c.startsWith("help.")) wrong << c + ": " + r["error"].toString();
                        QMetaObject::invokeMethod(w.get(), [&] {   // (Help stays beside the window)
                            left = w->commands()->uncovered();
                            for (QDialog* d : w->findChildren<QDialog*>()) if (d->isVisible()) titles << d->windowTitle(), d->close();
                        }, Qt::BlockingQueuedConnection);
                        for (const QString& l : left) if (!wrong.contains(l)) wrong << l;
                        continue;
                    }
                    done << c;
                    const QString title = r["question"].toObject()["title"].toString();
                    titles << title;
                    if (title.isEmpty()) wrong << c + ": no title";
                    QMetaObject::invokeMethod(w.get(), [&] {
                        left = w->commands()->uncovered();
                        if (qEnvironmentVariableIsSet("LIBREUVVIS_LIST")) {
                            QStringList l;
                            for (const QString& n : w->commands()->names()) if (r["question"].toObject()["choices"].toArray().contains(n)) l << n;
                            qInfo().noquote() << c << "->" << title << l.join(' ');
                        }
                    }, Qt::BlockingQueuedConnection);
                    for (const QString& l : left) if (!wrong.contains(l)) wrong << l;
                    for (int i = 0; i < 4 && ask("window").contains("question"); ++i) ask("answer", {"close"});
                    if (ask("window").contains("question")) return "stays open: " + title;
                }
            }
            return {};
        }));
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join('\n')));
        for (const char* must : {"Advanced settings", "Settings", "Report a problem", "Save the method", "Instructions"})
            QVERIFY2(titles.contains(must), qPrintable(QString(must) + " not opened; opened: " + titles.join(", ")));
    }
    void anInstrumentNeedsConnect() {
        std::unique_ptr<MainWindow> w(window());
        for (const char* k : {"lambda750", "uv2101pc"}) {
            menu(*w)->choose(k);
            QTest::qWait(50);
            QVERIFY(connectButton(*w)->isVisible());
            QCOMPARE(connectButton(*w)->text(), QString("Connect"));
            QVERIFY(!w->session()->isConnected() && !w->session()->isActive());
        }
    }
    // Instrument > Check instrument...: one entry; its dialog's controls are commands; a check runs from outside
    void checkInstrument() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        QAction* entry = nullptr;
        for (QAction* a : w->findChildren<QAction*>())
            if (a->text().remove('&') == "Check instrument…") {
                QVERIFY2(!entry, "two entries");
                entry = a;
            }
        QVERIFY(entry);
        chooseSimulator(*w);
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        entry->trigger();
        QPushButton* start = nullptr;
        for (QPushButton* b : w->findChildren<QPushButton*>())
            if (b->property("command").toString() == "check.noise-start") start = b;
        QVERIFY(start && start->isVisible() && start->isEnabled());
        const QStringList left = w->commands()->uncovered();
        QVERIFY2(left.isEmpty(), qPrintable(left.join('\n')));
        QVERIFY(outside([]() -> QString {
            QJsonObject r;
            if (r = ask("check.noise-minutes", {"1"}); !r["ok"].toBool()) return text(r);
            if (r = ask("check.noise-start"); !r["ok"].toBool()) return text(r);
            ask("wait");
            return {};
        }));
        QTRY_VERIFY_WITH_TIMEOUT(w->workflow()->check().phase == "done", 60000);
        QCOMPARE(w->workflow()->check().params["minutes"].toDouble(), 1.0);
        QVERIFY(!w->workflow()->check().result["verdict"].toString().isEmpty());
        if (const QString png = qEnvironmentVariable("LIBREUVVIS_CHECK_PNG"); !png.isEmpty()) {   // to look at
            QApplication::processEvents();
            start->window()->grab().save(png);
        }
    }
    // the check dialog: missing numbers are named, never 0; a result that could not be saved says so
    void checkDialogMissingAndUnsaved() {
        const QString noise = CheckDialog::values(QJsonObject{
            {"check", "noise"},
            {"result", QJsonObject{{"noise_rms_A", QJsonValue()}, {"noise_pp_A", QJsonValue()}, {"nm", 500},
                                   {"limits", QJsonObject{{"rms_fail", 0.001}, {"pp_fail", 0.005}}}}}});
        QVERIFY2(noise.contains("RMS not measured") && noise.contains("peak-to-peak not measured"), qPrintable(noise));
        QVERIFY2(!noise.contains("0.00000"), qPrintable(noise));
        const QString dich = CheckDialog::values(QJsonObject{
            {"check", "dichromate"},
            {"result", QJsonObject{{"points", QJsonArray{
                QJsonObject{{"nm", 235}, {"A", QJsonValue()}, {"A_expected", 0.747}, {"specific", QJsonValue()},
                            {"specific_min", 122.9}, {"specific_max", 126.2}, {"verdict", "fail"}},
                QJsonObject{{"nm", 257}, {"A", 0.867}, {"A_expected", 0.867}, {"specific", 144.5},
                            {"specific_min", 142.8}, {"specific_max", 146.2}, {"verdict", "pass"}}}}}}});
        QVERIFY2(dich.contains("235 nm: no reading"), qPrintable(dich));
        QVERIFY2(!dich.contains("A 0.000"), qPrintable(dich));
        QVERIFY2(dich.contains("257 nm: A 0.867"), qPrintable(dich));

        QTemporaryDir dir;
        QFile blocker(dir.filePath("data"));   // a file where the data folder should be: nothing can be saved
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        Session session;
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        Workflow wf(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        wf.setTickInterval(0);
        session.handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});
        session.waitIdle(30000);
        QVERIFY(session.isConnected());
        QJsonObject r = session.handle({{"cmd", "check_noise"}, {"minutes", 1}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        session.waitIdle(120000);
        QTRY_VERIFY_WITH_TIMEOUT(wf.check().phase == "done", 30000);
        QVERIFY(!wf.checkJson()["error"].toString().isEmpty());
        CheckDialog dlg(&session, &wf, [&session](const QJsonObject& q) { return session.handle(q); });
        dlg.refresh();
        bool shown = false;
        for (QLabel* l : dlg.findChildren<QLabel*>())
            if (l->text().startsWith("Result not saved: ")) shown = true;
        QVERIFY(shown);
    }
    // Lambda 750: the dialog says that the deuterium lamp lights the sample up to 700 nm, and that it was put back
    void checkDialogLambdaLamp() {
        QTemporaryDir dir;
        Session session;
        session.setSimTimeScale(0.005);
        session.setPollInterval(0);
        Workflow wf(&session, dir.filePath("settings.ini"), dir.filePath("data"));
        wf.setTickInterval(0);
        session.handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}});
        session.waitIdle(30000);
        QVERIFY(session.isConnected());
        CheckDialog dlg(&session, &wf, [&session](const QJsonObject& q) { return session.handle(q); });
        dlg.refresh();
        const auto shows = [&dlg](const QString& part) {
            for (QLabel* l : dlg.findChildren<QLabel*>())
                if (l->text().contains(part)) return true;
            return false;
        };
        QVERIFY(shows("lights the sample up to 700 nm during the check"));
        QJsonObject r = session.handle({{"cmd", "check_wavelength"}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        session.waitIdle(120000);
        QTRY_VERIFY_WITH_TIMEOUT(wf.check().phase == "done", 30000);
        dlg.refresh();
        QVERIFY(shows("the lamp change is back at 319.2 nm"));
    }
    void theSimulatorMeasures() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        chooseSimulator(*w);
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        QTRY_VERIFY(menu(*w)->isEnabled());   // (Simulator stays chosen: leaving it is choosing another entry)
        QVERIFY(menu(*w)->simulator() && w->session()->isSimulated());
        QCOMPARE(menu(*w)->currentText(), QString("Simulator"));
        QVERIFY(w->findChild<QComboBox*>("simKind")->isVisible());   // which instrument it plays
        QCOMPARE(w->findChild<QComboBox*>("simKind")->currentData().toString(), w->session()->kind());
        QVERIFY(!connectButton(*w)->isVisible());
        w->session()->handle({{"cmd", "blank"}, {"name", "water"}});
        QVERIFY(w->session()->isActive());
        menu(*w)->choose("uv2101pc");   // refused while it measures, with the reason; the menu still shows the simulator
        QVERIFY(menu(*w)->simulator() && w->session()->isConnected());
        QCOMPARE(menu(*w)->currentText(), QString("Simulator"));
        QVERIFY(w->changeRefusal().contains("simulated"));
        QVERIFY2(w->statusBar()->currentMessage().contains("simulated"), qPrintable(w->statusBar()->currentMessage()));
        QTRY_VERIFY(!menu(*w)->isEnabled());
        w->session()->waitIdle(60000);
        w->session()->handle({{"cmd", "measure"}});
        w->session()->waitIdle(60000);
        QVERIFY(w->session()->handle({{"cmd", "spectrum"}})["ok"].toBool());
        QTRY_VERIFY(menu(*w)->isEnabled());
        w->leaveSimulator();
        QVERIFY(!w->session()->isConnected() && !menu(*w)->simulator() && menu(*w)->isEnabled());
        menu(*w)->choose("uv2101pc");
        QCOMPARE(menu(*w)->key(), QString("uv2101pc"));
    }
    void closingTheStartWindowStopsNothingElse_data() {
        QTest::addColumn<QString>("kind");
        QTest::newRow("gbc920") << "gbc920";
        QTest::newRow("uv2101pc") << "uv2101pc";
    }
    void closingTheStartWindowStopsNothingElse() {   // seen on the instrument: Close stopped the blank that was running
        QFETCH(QString, kind);
        std::unique_ptr<MainWindow> w(window());
        Session* s = w->session();
        s->setSimTimeScale(0.01);
        QVERIFY(s->handle({{"cmd", "connect"}, {"instrument", kind}, {"port", "sim"}, {"sim_cold", true}, {"initialise", true}})["ok"].toBool());
        const auto dlg = [&w] { return w->findChild<QDialog*>("initWindow"); };
        QTRY_VERIFY_WITH_TIMEOUT(dlg() && dlg()->isVisible(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(s->isConnected() && !s->isActive(), 60000);
        QVERIFY(dlg()->isVisible());
        s->setSimTimeScale(0.05);
        QVERIFY(s->handle({{"cmd", "blank"}, {"name", "water"}})["ok"].toBool());
        QVERIFY(s->isActive());
        dlg()->findChild<QPushButton*>("initClose")->click();
        QTRY_VERIFY(!dlg()->isVisible());
        QVERIFY(s->isActive());
        s->waitIdle(100000);
        QVERIFY2(s->state()["last_ok"].toBool(), qPrintable(s->state()["last_error"].toString()));
        QCOMPARE(s->state()["last_job"].toString(), QString("blank"));
        QVERIFY(!dlg()->isVisible());   // and it does not come back
    }
    void aLambdaThatStartsShowsItsSteps() {
        std::unique_ptr<MainWindow> w(window());
        Session* s = w->session();
        s->setSimTimeScale(0.25);
        QVERIFY(s->handle({{"cmd", "connect"}, {"instrument", "lambda750"}, {"port", "sim"}, {"sim_cold", true}})["ok"].toBool());
        const auto dlg = [&w] { return w->findChild<QDialog*>("initWindow"); };
        const auto shows = [&](const QString& t) {
            for (const QLabel* l : dlg()->findChildren<QLabel*>())
                if (l->text().contains(t)) return true;
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(dlg() && dlg()->isVisible() && shows("… Slit calibration"), 20000);
        QVERIFY(shows("Step 2 of 3") && !shows("</span> Slit calibration"));
        QVERIFY(dlg()->findChild<QPushButton*>("initClose")->isVisible());   // Cancel
        QTRY_VERIFY_WITH_TIMEOUT(s->isConnected() && !s->isActive(), 60000);
        QVERIFY(shows("</span> Slit calibration") && shows("is ready."));
        dlg()->findChild<QPushButton*>("initClose")->click();
        QVERIFY(!dlg()->isVisible() && s->isConnected());
    }
    void disconnectDuringAMeasurement() {
        std::unique_ptr<MainWindow> w(window());
        chooseSimulator(*w);
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        w->session()->handle({{"cmd", "blank"}, {"name", "water"}});
        QVERIFY(w->session()->isActive());
        QTimer::singleShot(200, qApp, [] {
            if (auto* q = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) q->button(QMessageBox::Yes)->click();
        });
        connectButton(*w)->click();   // (hidden for the simulator: the same path as for an instrument)
        QTRY_VERIFY_WITH_TIMEOUT(!w->session()->isConnected(), 30000);
        QTRY_VERIFY(menu(*w)->none() && menu(*w)->isEnabled());
    }
    void disconnectDuringAQueue() {   // it goes no further and does not connect again
        std::unique_ptr<MainWindow> w(window());
        chooseSimulator(*w);
        QVERIFY(menu(*w)->simulator());   // at once, not only when connected
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        QVERIFY(menu(*w)->simulator());
        w->session()->handle({{"cmd", "blank"}, {"name", "water"}});
        w->session()->waitIdle(60000);
        w->session()->setSimTimeScale(0.2);
        QVERIFY(w->session()->handle({{"cmd", "queue_set"}, {"names", QJsonArray{"a", "b", "c"}}})["ok"].toBool());
        QVERIFY(w->session()->handle({{"cmd", "queue_run"}})["ok"].toBool());
        QTRY_VERIFY(w->workflow()->hasPrompt());
        w->session()->handle({{"cmd", "continue"}});
        QTRY_VERIFY(w->session()->isActive());
        QTimer::singleShot(200, qApp, [] {
            if (auto* q = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) q->button(QMessageBox::Yes)->click();
        });
        connectButton(*w)->click();
        QTRY_VERIFY_WITH_TIMEOUT(!w->session()->isConnected(), 30000);
        QTest::qWait(1500);
        QVERIFY(!w->session()->isConnected() && !w->session()->isActive());
        QVERIFY(!w->workflow()->queueRunning());
        QVERIFY(menu(*w)->none() && menu(*w)->isEnabled());
    }
    // Disconnect (or the local API) ends the simulator as the menu does: nothing of it stays under the instrument's name
    void aSimulatorThatHasGoneIsLeft() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        menu(*w)->choose("uv2101pc");
        chooseSimulator(*w);
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        w->session()->handle({{"cmd", "blank"}, {"name", "sim-only-blank"}});
        w->session()->waitIdle(60000);
        QTRY_VERIFY(w->workflow()->blank().valid && menu(*w)->isEnabled());
        QVERIFY(w->session()->handle({{"cmd", "disconnect"}})["ok"].toBool());
        QTRY_VERIFY(!menu(*w)->simulator());
        QCOMPARE(menu(*w)->key(), QString("uv2101pc"));
        const QJsonObject st = w->session()->state();
        QVERIFY(!st["simulated"].toBool() && st["port"].toString().isEmpty() && st["identity"].toObject().isEmpty());
        QVERIFY(!w->workflow()->blank().valid);
        QVERIFY(!w->session()->handle({{"cmd", "reconnect"}})["ok"].toBool());   // not back to the simulator
        QVERIFY(!w->windowTitle().contains("SIMULATOR"));
        QVERIFY(connectButton(*w)->isVisible());
    }
    // A disconnect between the points of a simulated series leaves the simulator chosen (the series connects again);
    // refusals and Quit still call it simulated. Once the series has stopped, the simulator is left.
    void aSimulatedSeriesKeepsTheSimulatorBetweenPoints() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        chooseSimulator(*w);
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        w->session()->handle({{"cmd", "blank"}, {"nm", 520}});
        w->session()->waitIdle(60000);
        const QJsonObject r = w->session()->handle({{"cmd", "series_start"}, {"every", "10 min"}, {"count", 5}, {"wavelengths", "520"},
                                                    {"prompt", false}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QTRY_VERIFY_WITH_TIMEOUT(w->workflow()->series().points >= 1 && !w->session()->isActive(), 30000);
        const QJsonObject d = w->session()->handle({{"cmd", "disconnect"}});
        QVERIFY2(d["ok"].toBool(), qPrintable(d["error"].toString()));
        QTRY_VERIFY(!w->session()->isConnected());   // (the series may connect again soon after: the checks hold either way)
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();
        QVERIFY(menu(*w)->simulator() && w->workflow()->series().running);
        QCOMPARE(w->changeRefusal(), QString("A simulated time series is running. Stop it first."));
        QVERIFY(w->quitQuestion().contains("simulated"));
        w->session()->handle({{"cmd", "series_stop"}});
        // left also when the series had connected again for its next point (macOS: often), once that connect is done
        QTRY_VERIFY_WITH_TIMEOUT(!menu(*w)->simulator(), 30000);
        QVERIFY(menu(*w)->none() && !w->session()->state()["simulated"].toBool());
        QTRY_VERIFY(!w->session()->isConnected() && !w->session()->isActive());
    }
    // The same for a queue: a disconnect at its prompt keeps the simulator chosen; once the queue is cancelled, it is left
    void aSimulatedQueueKeepsTheSimulatorBetweenSamples() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        chooseSimulator(*w);
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        w->session()->handle({{"cmd", "blank"}, {"name", "water"}});
        w->session()->waitIdle(60000);
        QVERIFY(w->session()->handle({{"cmd", "queue_set"}, {"names", QJsonArray{"a", "b"}}})["ok"].toBool());
        QVERIFY(w->session()->handle({{"cmd", "queue_run"}})["ok"].toBool());
        QTRY_VERIFY(w->workflow()->hasPrompt() && !w->session()->isActive());
        QVERIFY(w->session()->handle({{"cmd", "disconnect"}})["ok"].toBool());
        QTRY_VERIFY(!w->session()->isConnected());
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();
        QVERIFY(menu(*w)->simulator() && w->workflow()->queueRunning());
        QCOMPARE(w->changeRefusal(), QString("A simulated queue is running. Stop it first."));
        w->session()->handle({{"cmd", "cancel"}, {"all", true}});
        QTRY_VERIFY_WITH_TIMEOUT(!menu(*w)->simulator(), 30000);
        QVERIFY(menu(*w)->none() && !w->session()->state()["simulated"].toBool());
    }
    void connectedFromElsewhere() {   // the local API: the menu follows
        std::unique_ptr<MainWindow> w(window());
        w->session()->handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});
        QTRY_VERIFY_WITH_TIMEOUT(menu(*w)->simulator(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->session()->isActive(), 30000);
        w->session()->handle({{"cmd", "disconnect"}});
        QTRY_VERIFY(menu(*w)->none());
    }
    // Back to the instrument by the menu: nothing of the simulator stays (connection, blank, marks, saved choice), and the
    // next start is on the instrument, never on the simulator
    void backToTheInstrumentLeavesNothingOfTheSimulator() {
        const QString ini = m_dir.filePath("back.ini");
        QSettings(ini, QSettings::IniFormat).setValue("users/sign_in", false);
        const QString api = QStringLiteral("libreuvvis-test-back-%1").arg(QCoreApplication::applicationPid());
        {
            MainWindow w(api, ini, m_dir.filePath("data"));
            w.show();
            w.session()->setSimTimeScale(0.02);
            menu(w)->choose("uv2101pc");
            chooseSimulator(w);
            QVERIFY(menu(w)->simulator());
            QTRY_VERIFY_WITH_TIMEOUT(w.session()->isConnected() && !w.session()->isActive(), 30000);
            QVERIFY(w.session()->isSimulated());
            QTRY_VERIFY(w.windowTitle().contains("SIMULATOR"));
            w.session()->handle({{"cmd", "blank"}, {"name", "sim-only-blank"}});
            w.session()->waitIdle(60000);
            QTRY_VERIFY(w.workflow()->blank().valid && !w.session()->isActive());
            QVERIFY(!w.session()->background().isEmpty() || !w.session()->scanBlank().id.isEmpty());
            QTRY_VERIFY(menu(w)->isEnabled());
            menu(w)->choose("uv2101pc");   // back, by the menu itself
            QVERIFY(!w.session()->isConnected() && !w.session()->isSimulated() && !menu(w)->simulator());
            {   // the session itself: not only "not connected" (isSimulated() is false then anyway)
                const QJsonObject st = w.session()->state();
                QVERIFY(!st["simulated"].toBool() && !st["dry_run"].toBool());
                QVERIFY2(st["port"].toString().isEmpty(), qPrintable(st["port"].toString()));
                QVERIFY(st["identity"].toObject().isEmpty());
                QCOMPARE(st["instrument"].toString(), QString("uv2101pc"));
                QVERIFY(w.session()->background().isEmpty() && w.session()->scanBlank().id.isEmpty());
                QVERIFY(!w.session()->handle({{"cmd", "reconnect"}})["ok"].toBool());   // nothing to go back to
                QVERIFY(!w.session()->isConnected() && !w.session()->isActive());
                QVERIFY(w.workflow()->settings().lastBlankName() != "sim-only-blank");
            }
            QCOMPARE(menu(w)->key(), QString("uv2101pc"));
            QCOMPARE(menu(w)->currentData().toString(), QString("uv2101pc"));
            QVERIFY(!w.workflow()->blank().valid);   // the simulated blank is gone, not only at the next connect
            QVERIFY(connectButton(w)->isVisible());
            QCOMPARE(w.windowTitle(), QString("LibreUVVis"));
            QVERIFY(!w.findChild<QComboBox*>("simKind")->isVisible());
        }
        {
            QSettings s(ini, QSettings::IniFormat);
            QCOMPARE(s.value("gui/instrument_menu").toString(), QString("uv2101pc"));
            QCOMPARE(s.value("gui/last_instrument").toString(), QString("uv2101pc"));
            QVERIFY(s.value("blank/name").toString() != "sim-only-blank");   // a simulated blank's name is not offered later
        }
        MainWindow w(api, ini, m_dir.filePath("data"));   // the next start: on the instrument chosen, nothing connected
        w.show();
        QCOMPARE(menu(w)->key(), QString("uv2101pc"));
        QVERIFY(!menu(w)->simulator() && !w.session()->isConnected() && !w.session()->isActive());
    }
    // Quit with Simulator chosen: the next start is on the instrument chosen before it, or on none; never the simulator
    void quitWithTheSimulatorStartsWithout() {
        const QString api = QStringLiteral("libreuvvis-test-quit-sim-%1").arg(QCoreApplication::applicationPid());
        for (const QString before : {QString("uv2101pc"), QString()}) {
            const QString ini = m_dir.filePath(QStringLiteral("quitsim-%1.ini").arg(before.isEmpty() ? "none" : before));
            QSettings(ini, QSettings::IniFormat).setValue("users/sign_in", false);
            {
                MainWindow w(api, ini, m_dir.filePath("data"));
                w.show();
                w.session()->setSimTimeScale(0.02);
                if (!before.isEmpty()) menu(w)->choose(before);
                chooseSimulator(w);
                QTRY_VERIFY_WITH_TIMEOUT(w.session()->isConnected() && !w.session()->isActive(), 30000);
                QVERIFY(w.quitQuestion().isEmpty());
                QVERIFY(w.close());
            }
            MainWindow w(api, ini, m_dir.filePath("data"));
            w.show();
            QVERIFY(!menu(w)->simulator() && !w.session()->isConnected() && !w.session()->isActive());
            if (before.isEmpty()) QVERIFY(menu(w)->none());
            else QCOMPARE(menu(w)->key(), before);
        }
    }
    // Quit during a series, answered Yes: the series ends as with Stop (its record has the end and why)
    void quitEndsASeriesAsStopDoes() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        chooseSimulator(*w);
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        w->session()->handle({{"cmd", "blank"}, {"nm", 520}});
        w->session()->waitIdle(60000);
        QVERIFY(w->workflow()->blank().valid);
        const QJsonObject r = w->session()->handle({{"cmd", "series_start"}, {"every", "1 s"}, {"count", 1000}, {"wavelengths", "520"},
                                                    {"prompt", false}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QTRY_VERIFY_WITH_TIMEOUT(w->workflow()->series().points >= 1, 30000);
        const QString file = w->workflow()->series().file;
        QTimer box;
        connect(&box, &QTimer::timeout, qApp, [] {
            if (auto* m = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) m->button(QMessageBox::Yes)->click();
        });
        box.start(20);
        QVERIFY(w->close());
        box.stop();
        QVERIFY(!w->workflow()->series().running && !w->workflow()->series().waitingToStart);
        QFile side(file.left(file.size() - QStringLiteral("_series.csv").size()) + ".json");
        QVERIFY(side.open(QIODevice::ReadOnly));
        const QJsonObject o = QJsonDocument::fromJson(side.readAll()).object();
        QCOMPARE(o["end_reason"].toString(), QString("stopped"));
        QVERIFY(o.contains("ended") && o["points"].toInt() >= 1);
        w->session()->waitIdle(30000);
    }
    // Quit asks while the simulator measures and says that it is simulated; No keeps the window and the measurement
    void quitAsksWhileTheSimulatorMeasures() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        chooseSimulator(*w);
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        QVERIFY(w->quitQuestion().isEmpty());
        w->session()->setSimTimeScale(1);   // (long enough to stay active through the question)
        QVERIFY(w->session()->handle({{"cmd", "blank"}, {"name", "water"}})["ok"].toBool());
        QVERIFY(w->session()->isActive());
        const QString q = w->quitQuestion();
        QCOMPARE(q, QString("Quit? The simulated measurement in progress stops."));
        QString asked;
        QTimer box;
        connect(&box, &QTimer::timeout, qApp, [&asked] {
            auto* m = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!m || !asked.isEmpty()) return;
            asked = m->text();
            m->button(QMessageBox::No)->click();
        });
        box.start(20);
        QVERIFY(!w->close());
        box.stop();
        QCOMPARE(asked, q);
        QVERIFY(w->isVisible() && w->session()->isActive());
        w->session()->handle({{"cmd", "stop"}});
        w->session()->waitIdle(60000);
        QTRY_VERIFY(w->quitQuestion().isEmpty());
    }

private:
    // ------------------------------------------------------------------ GBC UV/VIS 920
    static QPushButton* button(QWidget& w, const QString& text) {
        for (QPushButton* b : w.findChildren<QPushButton*>())
            if (b->text().trimmed() == text && !b->property("modeItem").toBool()) return b;
        return nullptr;
    }
    static bool shows(QWidget& w, const QString& t) {
        for (const QLabel* l : w.findChildren<QLabel*>())
            if (l->isVisible() && l->text().contains(t)) return true;
        return false;
    }
    static QComboBox* boxWith(QWidget& w, const QString& data) {   // the visible list that has this value
        for (QComboBox* b : w.findChildren<QComboBox*>())
            if (b->isVisible() && b->objectName() != "simKind" && b->objectName() != "instrumentMenu")
                for (int i = 0; i < b->count(); ++i)
                    if (b->itemData(i).toString() == data) return b;
        return nullptr;
    }
    static void pick(QComboBox* b, const QString& data) {
        for (int i = 0; i < b->count(); ++i)
            if (b->itemData(i).toString() == data) {
                b->setCurrentIndex(i);
                emit b->activated(i);
                return;
            }
        QFAIL(qPrintable(data));
    }
    static QDialog* dialog() {
        for (QWidget* t : QApplication::topLevelWidgets())
            if (t->isVisible() && t->inherits("QDialog")) return static_cast<QDialog*>(t);
        return nullptr;
    }
    bool simulate(MainWindow& w, const QString& kind) {   // as the user does: the simulator, then which one
        if (!menu(w)->simulator()) chooseSimulator(w);
        if (!QTest::qWaitFor([&] { return w.session()->isConnected() && !w.session()->isActive() && menu(w)->isEnabled(); }, 30000)) return false;
        auto* k = w.findChild<QComboBox*>("simKind");
        if (!k->isVisible()) return false;
        if (w.session()->kind() != kind) pick(k, kind);
        return QTest::qWaitFor([&] { return w.session()->isConnected() && w.session()->kind() == kind && !w.session()->isActive(); }, 30000);
    }

private slots:
    void gbcSettings() {   // what it has, and nothing else; the others' values are changed with a word about it
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        QVERIFY(simulate(*w, "lambda750"));
        QVERIFY(boxWith(*w, "E1"));
        QVERIFY(shows(*w, "Lamps:"));
        QVERIFY(w->session()->handle({{"cmd", "set"}, {"start", 1000}, {"end", 250}, {"step", 1}, {"slit", 5}, {"ordinate", "E1"}})["ok"].toBool());
        QVERIFY(simulate(*w, "gbc920"));
        QVERIFY(shows(*w, "range 900 to 250 nm (was 1000 to 250)"));
        QVERIFY(shows(*w, "slit 2 nm (was 5)"));
        QVERIFY(shows(*w, "step 0.997 nm (was 1)"));
        QCOMPARE(w->session()->params().startNm, 900.0);
        QCOMPARE(w->session()->params().slitNm, 2.0);
        QCOMPARE(w->session()->params().speed, QStringLiteral("199.5 nm/min"));
        QVERIFY(!boxWith(*w, "E1") && !boxWith(*w, "%R") && boxWith(*w, "%T"));
        QVERIFY(!shows(*w, "Lamps:"));
        QVERIFY(button(*w, "Vis")->isVisible() && button(*w, "UV–Vis")->isVisible());
        // speed and step together, whichever is chosen
        pick(boxWith(*w, "15.6 nm/min"), "15.6 nm/min");
        QCOMPARE(w->session()->params().stepNm, 0.052);
        QTRY_COMPARE(boxWith(*w, "0.052")->currentData().toDouble(), 0.052);
        QVERIFY(!boxWith(*w, "0.08"));   // the steps of this speed only
        QTRY_VERIFY(boxWith(*w, "15.6 nm/min")->currentText().contains(QString::fromUtf8("scan ≈")));
        pick(boxWith(*w, "48 nm/min"), "48 nm/min");
        pick(boxWith(*w, "0.08"), "0.08");
        QCOMPARE(w->session()->params().speed, QString("48 nm/min"));
        QTRY_COMPARE(boxWith(*w, "15.6 nm/min")->currentData().toString(), QString("48 nm/min"));
        QVERIFY(!w->session()->handle({{"cmd", "set"}, {"speed", "15.6 nm/min"}, {"step", 0.08}})["ok"].toBool());
        QVERIFY(!w->session()->handle({{"cmd", "set"}, {"step", 0.07}})["ok"].toBool());
        QVERIFY(!w->session()->handle({{"cmd", "set"}, {"start", 901}})["ok"].toBool());
        QVERIFY(w->session()->handle({{"cmd", "preset_set"}, {"name", "vis"}})["ok"].toBool());
        QCOMPARE(w->session()->params().stepNm, 0.08);
        // the next instrument does not start with this one's
        QVERIFY(simulate(*w, "lambda750"));
        QCOMPARE(w->session()->params().stepNm, 1.0);
        QVERIFY(w->session()->params().speed.isEmpty());
        QVERIFY(boxWith(*w, "E1"));
        // chosen in the menu, not connected yet: its settings already
        w->session()->handle({{"cmd", "set"}, {"start", 1000}, {"end", 180}});
        menu(*w)->choose("gbc920");
        QCOMPARE(menu(*w)->currentText(), QString("GBC UV/VIS 920"));
        QCOMPARE(w->session()->params().endNm, 190.0);
        QVERIFY(shows(*w, "range 900 to 190 nm (was 1000 to 180)"));
    }
    void gbcInitialises() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        QVERIFY(simulate(*w, "gbc920"));
        QVERIFY(!dialog());   // already initialised: nothing asked
        {   // not now: connected, not initialised, and the big button offers it again
            QTimer no;
            connect(&no, &QTimer::timeout, this, [&] { if (QDialog* d = dialog()) if (button(*d, "Not now")) button(*d, "Not now")->click(); });
            no.start(20);
            QVERIFY(w->session()->handle({{"cmd", "reconnect"}, {"sim_cold", true}})["ok"].toBool());
            QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && w->session()->needsInit() && !dialog(), 10000);
            QTRY_VERIFY(button(*w, "Initialise…") && button(*w, "Initialise…")->isEnabled());
            QVERIFY(shows(*w, "not initialised") && !button(*w, "New blank")->isEnabled());
            QVERIFY(!w->session()->handle({{"cmd", "measure"}})["ok"].toBool());
        }
        bool offered = false;
        QTimer t;
        connect(&t, &QTimer::timeout, this, [&] {
            QDialog* d = dialog();
            if (!d || offered || !button(*d, "Initialise")) return;
            offered = shows(*d, "Take out all cuvettes. Close the sample compartment.") && shows(*d, "about 3 min");
            button(*d, "Initialise")->click();
        });
        t.start(20);
        QVERIFY(w->session()->handle({{"cmd", "reconnect"}, {"sim_cold", true}})["ok"].toBool());
        QTRY_VERIFY_WITH_TIMEOUT(offered, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(dialog() && shows(*dialog(), " left"), 10000);
        QVERIFY(shows(*dialog(), "Keep the lid closed and the beam empty"));
        QTRY_VERIFY_WITH_TIMEOUT(dialog() && shows(*dialog(), "is ready"), 30000);
        QVERIFY(shows(*dialog(), "Zero at 800 nm read"));
        button(*dialog(), "Close")->click();
        QVERIFY(w->session()->isConnected());
        QVERIFY(w->session()->handle({{"cmd", "reconnect"}})["ok"].toBool());   // the simulator stays initialised
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 10000);
    }
    void gbcMeasures() {   // spectrum, single wavelength, series; the door; Stop
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        QVERIFY(simulate(*w, "gbc920"));
        auto done = [&] { return QTest::qWaitFor([&] { return !w->session()->isActive(); }, 60000); };
        QVERIFY(w->session()->handle({{"cmd", "set"}, {"start", 700}, {"end", 480}, {"slit", 0.5}})["ok"].toBool());
        w->session()->handle({{"cmd", "sample"}, {"name", "dye"}});
        QVERIFY(w->session()->handle({{"cmd", "blank"}, {"name", "water"}})["ok"].toBool());
        QVERIFY(done());
        QTRY_VERIFY(button(*w, "Measure")->isEnabled());
        button(*w, "Measure")->click();
        QVERIFY(done());
        QVERIFY2(!w->workflow()->hasPrompt(), qPrintable(w->workflow()->prompt().text));
        QVERIFY2(w->session()->state()["last_ok"].toBool(), qPrintable(w->session()->state()["last_error"].toString()));
        const Spectrum s = w->session()->spectrum();
        QCOMPARE(s.instrument, QString("gbc920"));
        QCOMPARE(s.meta["zero"].toString(), QString("baseline"));
        QCOMPARE(s.meta["slit_nm"].toDouble(), 0.5);
        double lm, am;
        QVERIFY(lambdaMax(s, &lm, &am));
        QVERIFY2(std::abs(lm - 520) < 2 && std::abs(am - 0.82) < 0.02, qPrintable(QString("%1 %2").arg(lm).arg(am)));
        // %T: kept as absorbance, shown as %T (as on the Lambda)
        QVERIFY(w->session()->handle({{"cmd", "set"}, {"ordinate", "%T"}})["ok"].toBool());
        w->session()->handle({{"cmd", "measure"}});
        QVERIFY(done());
        QCOMPARE(w->session()->spectrum().ordinate, QString(kAbs));
        w->session()->handle({{"cmd", "set"}, {"ordinate", "A"}});
        // the cell changer: the blank in cell 1, the sample in cell 3
        auto* cell = w->findChild<QComboBox*>("sampleCell");
        QVERIFY(cell->isVisible() && cell->count() == 6 && w->findChild<QComboBox*>("blankCell")->currentText() == "1");
        pick(cell, "3");
        QCOMPARE(w->session()->params().sampleCell, 3);
        w->session()->handle({{"cmd", "measure"}});
        QVERIFY(done());
        QVERIFY2(w->session()->state()["last_ok"].toBool(), qPrintable(w->session()->state()["last_error"].toString()));
        QCOMPARE(w->session()->spectrum().meta["cell"].toInt(), 3);
        QCOMPARE(w->session()->background().meta["cell"].toInt(), 1);
        QVERIFY(!w->session()->handle({{"cmd", "set"}, {"sample_cell", 7}})["ok"].toBool());
        // not while it measures
        w->session()->handle({{"cmd", "measure"}});
        QVERIFY(!w->session()->handle({{"cmd", "set"}, {"sample_cell", 4}})["ok"].toBool());
        QVERIFY(done());
        QVERIFY(!w->workflow()->hasPrompt());
        // its own file again
        const QString dir = w->workflow()->currentFolder();
        QFile f(dir + "/dye_001.csv");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains("# instrument: gbc920"));
        QFile j(dir + "/dye_001.json");
        QVERIFY(j.open(QIODevice::ReadOnly) && j.readAll().contains("GBC UV/VIS 920"));
        w->openPath(f.fileName());
        QTRY_VERIFY(shows(*w, "dye_001"));
        // the door
        w->session()->handle({{"cmd", "sim"}, {"key", "door_open"}, {"value", true}});
        QTRY_VERIFY(shows(*w, "Close the sample compartment."));
        QVERIFY(!button(*w, "Measure")->isEnabled() && !button(*w, "New blank")->isEnabled());
        QVERIFY(shows(*w, "compartment open"));
        w->session()->handle({{"cmd", "sim"}, {"key", "door_open"}, {"value", false}});
        QTRY_VERIFY(button(*w, "Measure")->isEnabled() && button(*w, "New blank")->isEnabled());
        QVERIFY(!shows(*w, "Close the sample compartment."));
        // one wavelength, with the slit chosen
        QVERIFY(w->session()->handle({{"cmd", "set"}, {"slit", 1.0}})["ok"].toBool());
        QVERIFY(w->session()->handle({{"cmd", "blank"}, {"nm", 520}})["ok"].toBool());
        QVERIFY(done());
        QCOMPARE(w->session()->state()["status"].toObject()["slit_nm"].toDouble(), 1.0);
        QVERIFY(w->session()->handle({{"cmd", "sample_read"}, {"nm", 520}, {"seconds", 3}})["ok"].toBool());
        QVERIFY(done());
        QVERIFY(!w->workflow()->samples().isEmpty());
        QVERIFY2(std::abs(w->session()->readings().last().toObject()["A"].toDouble() - 0.82) < 0.02,
                 QJsonDocument(w->session()->readings()).toJson());
        // connected again: the blank at one wavelength is gone, and asked for again
        QVERIFY(w->workflow()->readBlankReason({520}).isEmpty());
        QVERIFY(w->session()->handle({{"cmd", "reconnect"}})["ok"].toBool());
        QVERIFY(done());
        QCOMPARE(w->workflow()->readBlankReason({520}), QString("no blank yet"));
        QVERIFY(w->session()->handle({{"cmd", "blank"}, {"nm", 520}})["ok"].toBool());
        QVERIFY(done());
        // a series of readings
        QVERIFY(w->session()->handle({{"cmd", "series_start"}, {"every", "fast"}, {"count", 4}, {"wavelengths", "520"}})["ok"].toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!w->workflow()->series().running && w->workflow()->series().points == 4, 60000);
        QVERIFY(done());
        // Stop: at once; the points so far are kept
        QVERIFY(w->session()->handle({{"cmd", "set"}, {"start", 700}, {"end", 480}, {"slit", 0.5}})["ok"].toBool());
        QVERIFY(w->session()->handle({{"cmd", "blank"}})["ok"].toBool());
        QVERIFY(done());
        w->session()->handle({{"cmd", "sim"}, {"key", "time_scale"}, {"value", 0.05}});
        QVERIFY(w->session()->handle({{"cmd", "measure"}})["ok"].toBool());
        QTRY_VERIFY(w->session()->state()["progress"].toObject()["done"].toInt() > 10);
        button(*w, "Stop")->click();
        QVERIFY(!shows(*w, "first finishes the running part"));
        QVERIFY(done());
        QVERIFY(w->session()->spectrum().meta["stopped"].toBool());
        QVERIFY(w->session()->spectrum().size() > 10 && w->session()->spectrum().size() < 3000);
    }
};

QTEST_MAIN(TestWindow)
#include "test_window.moc"
