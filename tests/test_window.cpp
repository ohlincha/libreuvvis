// The window with the instrument menu: no instrument at the start, an instrument is connected only with Connect, the
// simulator measures, and the choice is locked while it does.
#include "gui/instrumentmenu.h"
#include "gui/mainwindow.h"
#include "gui/plotwidget.h"

#include <QJsonArray>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

using namespace uvvis;

class TestWindow : public QObject {
    Q_OBJECT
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
    static QPushButton* connectButton(MainWindow& w) { return w.findChild<QPushButton*>("connectButton"); }

private slots:
    void entries() {
        std::unique_ptr<MainWindow> w(window());
        QStringList keys;
        for (int i = 0; i < menu(*w)->count(); ++i) keys << menu(*w)->itemData(i).toString();
        QCOMPARE(keys, (QStringList{"lambda750", "uv2101pc", "gbc920", "simulator"}));
        QVERIFY(menu(*w)->none());
        QVERIFY(menu(*w)->currentIndex() == -1 && menu(*w)->currentText().isEmpty());
        QCOMPARE(menu(*w)->placeholderText(), QString("No instrument"));
        QVERIFY(!connectButton(*w)->isVisible());
        QVERIFY(!w->session()->isConnected() && !w->session()->isActive());
    }
    void anOldFilesOnlySetting() {   // "files" was an entry until 0.8.9
        const QString ini = m_dir.filePath("old.ini");
        {
            QSettings s(ini, QSettings::IniFormat);
            s.setValue("users/sign_in", false);
            s.setValue("gui/instrument_menu", "files");
        }
        MainWindow w(QStringLiteral("libreuvvis-test-old-%1").arg(QCoreApplication::applicationPid()), ini, m_dir.filePath("data"));
        w.show();
        QVERIFY(menu(w)->none() && menu(w)->following());   // and a detected instrument is still selected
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
    void theSimulatorMeasures() {
        std::unique_ptr<MainWindow> w(window());
        w->session()->setSimTimeScale(0.02);
        menu(*w)->choose(InstrumentMenu::simulatorKey());
        QTRY_VERIFY_WITH_TIMEOUT(w->session()->isConnected() && !w->session()->isActive(), 30000);
        QTRY_VERIFY(menu(*w)->isEnabled());
        QVERIFY(menu(*w)->simulator());
        QVERIFY(!connectButton(*w)->isVisible());
        w->session()->handle({{"cmd", "blank"}, {"name", "water"}});
        QVERIFY(w->session()->isActive());
        menu(*w)->choose("uv2101pc");   // refused while it measures
        QVERIFY(menu(*w)->simulator());
        QTRY_VERIFY(!menu(*w)->isEnabled());
        w->session()->waitIdle(60000);
        w->session()->handle({{"cmd", "measure"}});
        w->session()->waitIdle(60000);
        QVERIFY(w->session()->handle({{"cmd", "spectrum"}})["ok"].toBool());
        QTRY_VERIFY(menu(*w)->isEnabled());
        menu(*w)->choose("uv2101pc");
        QVERIFY(!w->session()->isConnected());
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
        menu(*w)->choose(InstrumentMenu::simulatorKey());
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
        menu(*w)->choose(InstrumentMenu::simulatorKey());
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
    void connectedFromElsewhere() {   // the local API: the menu follows
        std::unique_ptr<MainWindow> w(window());
        w->session()->handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});
        QTRY_VERIFY_WITH_TIMEOUT(menu(*w)->simulator(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->session()->isActive(), 30000);
        w->session()->handle({{"cmd", "disconnect"}});
        QTRY_VERIFY(menu(*w)->none());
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
        if (!menu(w)->simulator()) menu(w)->choose(InstrumentMenu::simulatorKey());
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
        QTRY_VERIFY(boxWith(*w, "15.6 nm/min")->currentText().contains("about"));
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
