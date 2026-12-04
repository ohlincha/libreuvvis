// The instrument settings dialog: "Default settings" puts every setting back to its default.
#include "core/lambda.h"
#include "core/workflow.h"
#include "gui/dialogs.h"
#include "gui/plotstylebar.h"

#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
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
};

QTEST_MAIN(TestDialogs)
#include "test_dialogs.moc"
