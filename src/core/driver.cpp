#include "core/driver.h"

#include "core/gbc920.h"
#include "core/lambda.h"
#include "core/shimadzu.h"
#include "core/vwr.h"

#include <QJsonArray>

namespace uvvis {

static QJsonValue num(double v) { return std::isfinite(v) ? QJsonValue(v) : QJsonValue(); }

QJsonObject ScanParams::toJson() const {
    QJsonObject o;
    o["start"] = startNm;
    o["end"] = endNm;
    o["step"] = num(stepNm);
    o["slit"] = num(slitNm);
    o["integration"] = num(integrationS);
    o["speed"] = speed.isEmpty() ? QJsonValue() : QJsonValue(speed);
    o["ordinate"] = ordinate.isEmpty() ? QJsonValue() : QJsonValue(ordinate);
    if (sampleCell) o["sample_cell"] = sampleCell;
    if (blankCell) o["blank_cell"] = blankCell;
    return o;
}

ScanParams ScanParams::fromJson(const QJsonObject& o, const ScanParams& base) {
    ScanParams p = base;
    auto get = [&o](const char* k, double& v) {
        if (!o.contains(k)) return;
        const QJsonValue j = o[k];
        if (j.isNull() || (j.isString() && (j.toString() == "" || j.toString() == "none" || j.toString() == "null")))
            v = NAN;
        else if (j.isString())
            v = j.toString().toDouble();
        else
            v = j.toDouble();
    };
    get("start", p.startNm);
    get("end", p.endNm);
    get("step", p.stepNm);
    get("slit", p.slitNm);
    get("integration", p.integrationS);
    for (const auto& c : {qMakePair("sample_cell", &p.sampleCell), qMakePair("blank_cell", &p.blankCell)}) {
        if (!o.contains(c.first)) continue;
        double v = 0;
        get(c.first, v);
        *c.second = std::isnan(v) ? 0 : v == std::floor(v) && v >= 0 && v < 100 ? int(v) : -1;   // -1: refused
    }
    if (o.contains("speed")) {
        const QString s = o["speed"].isString() ? o["speed"].toString().trimmed().toLower() : QString();
        p.speed = (s == "none" || s == "null" || s == "default") ? QString() : s;
    }
    if (o.contains("ordinate")) {
        const QString s = o["ordinate"].isString() ? o["ordinate"].toString().trimmed().toUpper() : QString();
        p.ordinate = (s == "A" || s == "NONE" || s == "NULL" || s == "DEFAULT") ? QString() : s;
    }
    return p;
}

QJsonObject InstrumentStatus::toJson() const {
    QJsonObject o;
    o["ready"] = ready;
    o["phase"] = phase;
    o["activity"] = activity;
    o["wavelength_nm"] = num(wavelengthNm);
    o["reading"] = num(reading);
    o["reading_ordinate"] = readingOrdinate;
    o["slit_nm"] = num(slitNm);
    if (!extra.isEmpty()) o["extra"] = extra;
    return o;
}

QJsonObject Capabilities::toJson() const {
    QJsonObject o;
    o["min_nm"] = minNm;
    o["max_nm"] = maxNm;
    o["step"] = step;
    o["slit"] = slit;
    o["integration"] = integration;
    o["auto_zero"] = autoZero;
    o["baseline"] = baseline;
    o["baseline_kind"] = baselineKind;
    o["auto_zero_kind"] = autoZeroKind;
    o["goto"] = gotoWavelength;
    o["stop_scan"] = stopScan;
    o["lines"] = lines;
    o["scan_ordinate"] = scanOrdinate;
    o["notes"] = QJsonArray::fromStringList(notes);
    QJsonArray st, sl;
    for (double v : steps) st.append(v);
    for (double v : slits) sl.append(v);
    if (!steps.isEmpty()) o["steps"] = st;
    if (!slits.isEmpty()) o["slits"] = sl;
    o["speeds"] = QJsonArray::fromStringList(speeds);
    o["ordinates"] = QJsonArray::fromStringList(ordinates);
    if (cells) o["cells"] = cells;
    o["settings"] = settings;
    o["lamps"] = lamps;
    QJsonObject d{{"step", defaultStep}};
    if (std::isfinite(defaultSlit)) d["slit"] = defaultSlit;
    if (std::isfinite(defaultIntegration)) d["integration"] = defaultIntegration;
    if (!defaultSpeed.isEmpty()) d["speed"] = defaultSpeed;
    o["defaults"] = d;
    return o;
}

bool Driver::autoZero(QString* error) {
    if (error) *error = QStringLiteral("%1: auto zero is not available").arg(displayName());
    return false;
}

bool Driver::baseline(const ScanParams&, const ProgressFn&, const std::atomic_bool&, QString* error) {
    if (error) *error = QStringLiteral("%1: baseline is not available").arg(displayName());
    return false;
}

bool Driver::gotoCell(int, QString* error) {
    if (error) *error = QStringLiteral("%1: no cell changer").arg(displayName());
    return false;
}

bool Driver::lineScan(double, double, double, Spectrum*, const ProgressFn&, const std::atomic_bool&, QString* error) {
    if (error) *error = QStringLiteral("%1: the deuterium lines can't be scanned").arg(displayName());
    return false;
}

bool Driver::gotoWavelength(double, QString* error) {
    if (error) *error = QStringLiteral("%1: going to a wavelength is not available").arg(displayName());
    return false;
}

bool Driver::setLamp(const QString&, bool, QJsonObject*, QString* error) {
    if (error) *error = QStringLiteral("%1: lamp switching is not available").arg(displayName());
    return false;
}

bool Driver::applySettings(const QJsonObject&, QJsonObject*, QString* error) {
    if (error) *error = QStringLiteral("%1: no instrument settings available").arg(displayName());
    return false;
}

QStringList driverKinds() { return {QStringLiteral("lambda750"), QStringLiteral("uv2101pc"), QStringLiteral("gbc920"),
                                     QStringLiteral("uv3100pc")}; }

QString normalizeKind(const QString& k0) {
    const QString k = k0.toLower().remove('-').remove('_').remove(' ');
    if (k == "lambda750" || k == "lambda900" || k == "lambda" || k == "pe750" || k == "perkinelmer" || k == "pe")
        return QStringLiteral("lambda750");
    if (k == "uv2101pc" || k == "uv2101" || k == "uv2100" || k == "shimadzu" || k == "uv2101pc")
        return QStringLiteral("uv2101pc");
    if (k == "gbc920" || k == "gbc" || k == "uvvis920" || k == "gbcuvvis920") return QStringLiteral("gbc920");
    if (k == "uv3100pc" || k == "uv3100" || k == "vwr" || k == "vwr3100" || k == "vwruv3100pc") return QStringLiteral("uv3100pc");
    return {};
}

std::unique_ptr<Driver> makeDriver(const QString& kind) {
    const QString k = normalizeKind(kind);
    if (k == "lambda750") return std::make_unique<LambdaDriver>();
    if (k == "uv2101pc") return std::make_unique<ShimadzuDriver>();
    if (k == "gbc920") return std::make_unique<Gbc920Driver>();
    if (k == "uv3100pc") return std::make_unique<VwrDriver>();
    return nullptr;
}

std::unique_ptr<Simulator> makeSimulator(const QString& kind) {
    const QString k = normalizeKind(kind);
    if (k == "lambda750") return std::make_unique<LambdaSimulator>();
    if (k == "uv2101pc") return std::make_unique<ShimadzuSimulator>();
    if (k == "gbc920") return std::make_unique<Gbc920Simulator>();
    if (k == "uv3100pc") return std::make_unique<VwrSimulator>();
    return nullptr;
}

}  // namespace uvvis
