// The window with the instrument menu: files only at the start, an instrument is connected only with Connect, the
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
        QCOMPARE(keys, (QStringList{"files", "lambda750", "uv2101pc", "gbc920", "simulator"}));
        QVERIFY(menu(*w)->filesOnly());
        QVERIFY(!connectButton(*w)->isVisible());
        QVERIFY(!w->session()->isConnected() && !w->session()->isActive());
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
        menu(*w)->choose(InstrumentMenu::filesKey());   // refused while it measures
        QVERIFY(menu(*w)->simulator());
        QTRY_VERIFY(!menu(*w)->isEnabled());
        w->session()->waitIdle(60000);
        w->session()->handle({{"cmd", "measure"}});
        w->session()->waitIdle(60000);
        QVERIFY(w->session()->handle({{"cmd", "spectrum"}})["ok"].toBool());
        QTRY_VERIFY(menu(*w)->isEnabled());
        menu(*w)->choose(InstrumentMenu::filesKey());
        QVERIFY(!w->session()->isConnected());
        QVERIFY(menu(*w)->filesOnly());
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
        QTRY_VERIFY(menu(*w)->filesOnly() && menu(*w)->isEnabled());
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
        QVERIFY(menu(*w)->filesOnly() && menu(*w)->isEnabled());
    }
    void connectedFromElsewhere() {   // the local API: the menu follows
        std::unique_ptr<MainWindow> w(window());
        w->session()->handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}});
        QTRY_VERIFY_WITH_TIMEOUT(menu(*w)->simulator(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->session()->isActive(), 30000);
        w->session()->handle({{"cmd", "disconnect"}});
        QTRY_VERIFY(menu(*w)->filesOnly());
    }
};

QTEST_MAIN(TestWindow)
#include "test_window.moc"
