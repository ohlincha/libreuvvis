// The instrument settings dialog: "Default settings" puts every setting back to its default.
#include "core/lambda.h"
#include "core/session.h"
#include "core/vwr.h"
#include "core/workflow.h"
#include "gui/dialogs.h"
#include "gui/plotstylebar.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QPushButton>
#include <QTemporaryDir>
#include <QtTest>

using namespace uvvis;

class TestDialogs : public QObject {
    Q_OBJECT
private slots:
    void defaultSettingsButton() {
        const QJsonArray schema = lambda::settingsSchema();
        const QJsonObject other{{"sample_beam", "rear"}, {"sample_attenuator", "1"}, {"reference_attenuator", "10"},
                                {"beam_mask_pct", 50}, {"nir_slit", "fixed"}, {"nir_slit_nm", 5.0},
                                {"nir_response_s", 0.48}, {"pmt_gain", 50}, {"nir_gain", 3}, {"grating_change_nm", 850.0},
                                {"detector_change_nm", 840.0}, {"lamp_change_nm", 340.0}, {"filters", "table"}};
        InstrumentSettingsDialog d(schema, other);
        QJsonObject v = d.values();
        for (auto it = other.begin(); it != other.end(); ++it)
            QVERIFY2(v[it.key()].toVariant() == it.value().toVariant() ||
                         v[it.key()].toString() == it.value().toVariant().toString(), qPrintable(it.key()));
        auto* b = d.findChild<QPushButton*>("defaultSettings");
        QVERIFY(b);
        QCOMPARE(b->text(), QStringLiteral("Default settings"));
        b->click();
        v = d.values();
        for (const QJsonValue& sv : schema) {
            const QJsonObject s = sv.toObject();
            const QString k = s["key"].toString();
            if (s["type"].toString() == "choice") QCOMPARE(v[k].toString(), s["default"].toString());
            else QCOMPARE(v[k].toDouble(), s["default"].toDouble());
        }
    }
    // The plot style and the Stacked settings are kept in the settings and come back with them.
    void plotStyleSaved() {
        QTemporaryDir dir;
        const QString file = dir.filePath("settings.ini");
        {
            WorkflowSettings ws(file);
            PlotStyleBar bar(&ws);
            QCOMPARE(bar.style(), 0);   // Overlay
            QVERIFY(bar.autoOffset());
            QVERIFY(std::isnan(bar.offset()));
            bar.setStyle(1);
            bar.setOffset(0.35);
            bar.setAngle(30);
            QCOMPARE(ws.value("gui/plot_style").toString(), QStringLiteral("stacked"));
        }
        {
            WorkflowSettings ws(file);
            PlotStyleBar bar(&ws);
            QCOMPARE(bar.style(), 1);
            QVERIFY(!bar.autoOffset());
            QCOMPARE(bar.offset(), 0.35);
            QCOMPARE(bar.angle(), 30);
            bar.setAutoOffset(true);
            bar.setStyle(2);
        }
        WorkflowSettings ws(file);
        PlotStyleBar bar(&ws);
        QCOMPARE(bar.style(), 2);   // Heat map
        QVERIFY(bar.autoOffset());
        QCOMPARE(bar.angle(), 30);
    }

    // UV-3100PC: no key file set or found: "Choose key file…" in the connect dialog; a file chosen is stored and its
    // instruments listed at once. A key file in the vendor program's folder is found by itself. Made-up entries only.
    void vwrKeyFile() {
        QTemporaryDir dir, root;
        struct Cleanup {   // also when a check fails half-way
            ~Cleanup() {
                qunsetenv("LIBREUVVIS_VWR_SEARCH_ROOT");
                vwr::setKeyFile(QString());
                vwr::setNumbersFile(QString());
            }
        } cleanup;
        qputenv("LIBREUVVIS_VWR_SEARCH_ROOT", root.path().toUtf8());
        vwr::setKeyFile(QString());
        const auto write = [](const QString& path, const QByteArray& body = QByteArray()) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly)) return false;
            f.write(!body.isEmpty() ? body
                                    : QByteArray("[Instrument]\r\nIndex=0\r\n"
                                                 "[Instrument 1]\r\nSN1=ABC0000001\r\nPASS1=MADEUPKEY1\r\nPASS2=MADEUP02\r\nPASS3=MADE03\r\n"
                                                 "[Instrument 2]\r\nSN1=ABC0000002\r\nPASS1=MADEUPKEY2\r\nPASS2=MADEUP02\r\nPASS3=MADE03\r\n"));
            return true;
        };
        {
            Session s;
            Workflow wf(&s, dir.filePath("settings.ini"), dir.filePath("data"));
            ConnectDialog d(&s, &wf, "uv3100pc");
            QVERIFY(d.chooseKeyShown());
            QVERIFY2(d.keyNote().contains("No key file found"), qPrintable(d.keyNote()));
            QCOMPARE(d.vwrEntry(), 0);
            const QString chosen = dir.filePath("own/key.ini");
            QVERIFY(write(chosen));
            d.useKeyFile(chosen);
            QVERIFY(!d.chooseKeyShown());
            QVERIFY(d.keyNote().contains(QDir::toNativeSeparators(chosen)));
            QCOMPARE(wf.settings().value("vwr/key_ini").toString(), chosen);
            QCOMPARE(d.vwrEntry(), 1);
            QCOMPARE(d.vwrSerial(), QStringLiteral("ABC0000001"));   // sent with the entry, checked when linking
            // the port's last instrument; a port without one: the first again
            vwr::setNumbersFile(dir.filePath("vwr-instruments.ini"));
            vwr::rememberEntry("/dev/ttyUSB7", 2);
            QComboBox* port = nullptr;
            for (auto* c : d.findChildren<QComboBox*>())
                if (c->property("command").toString() == "connect.port") port = c;
            QVERIFY(port && port->isEditable());
            port->setEditText("/dev/ttyUSB7");
            QCOMPARE(d.vwrEntry(), 2);
            port->setEditText("/dev/ttyUSB8");
            QCOMPARE(d.vwrEntry(), 1);
            for (const char* p : {"sim:uv3100pc", "sim", "dry-run"}) {   // never the key file: no entry, no serial number
                port->setEditText(p);
                QCOMPARE(d.vwrEntry(), 0);
                QVERIFY(d.vwrSerial().isEmpty());
            }
            port->setEditText("/dev/ttyUSB8");
            // a truncated file (an entry without link texts), or one without entries: the button stays
            const QString cut = dir.filePath("cut/key.ini");
            QVERIFY(write(cut, "[Instrument]\r\nIndex=0\r\n[Instrument 1]\r\nSN1=ABC0000001\r\n"));
            d.useKeyFile(cut);
            QVERIFY(d.chooseKeyShown());
            QVERIFY2(d.keyNote().contains("lists no instruments"), qPrintable(d.keyNote()));
            QCOMPARE(d.vwrEntry(), 0);
            const QString none = dir.filePath("none/key.ini");
            QVERIFY(write(none, "[Instrument]\r\nIndex=0\r\n"));
            d.useKeyFile(none);
            QVERIFY(d.chooseKeyShown());
            d.useKeyFile(dir.filePath("missing.ini"));   // cannot be read: the button again
            QVERIFY(d.chooseKeyShown());
            QVERIFY(d.keyNote().contains("cannot be read"));
        }
        QFile::remove(dir.filePath("settings.ini"));
        vwr::setKeyFile(QString());
        const QString found = root.filePath(QStringLiteral("UV-Vis Analyst/config/") + vwr::kKeyFileName);
        QVERIFY(write(found));
        Session s;
        Workflow wf(&s, dir.filePath("settings.ini"), dir.filePath("data"));
        ConnectDialog d(&s, &wf, "uv3100pc");
        QVERIFY(!d.chooseKeyShown());
        QVERIFY2(d.keyNote().contains(QDir::toNativeSeparators(found)), qPrintable(d.keyNote()));
        QCOMPARE(wf.settings().value("vwr/key_ini").toString(), QDir::toNativeSeparators(found));
    }
};

QTEST_MAIN(TestDialogs)
#include "test_dialogs.moc"
