#include "core/workflow.h"
#include "core/openfile.h"
#include "core/gbc920.h"
#include "core/vwr.h"

#include "core/methods.h"

#include "core/applog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>
#include <cmath>

namespace uvvis {

static QJsonObject ok(QJsonObject o = {}) {
    o["ok"] = true;
    return o;
}
static QJsonObject err(const QString& m) { return {{"ok", false}, {"error", m}}; }
static QJsonValue num(double v) { return std::isfinite(v) ? QJsonValue(v) : QJsonValue(); }
static QString nmText(double v) { return QString::number(v, 'g', 6); }
static bool same(double a, double b) { return (std::isnan(a) && std::isnan(b)) || std::abs(a - b) < 1e-6; }

// ======================================================================= presets

QJsonObject Preset::toJson() const {
    return {{"id", id}, {"label", label}, {"start", startNm}, {"end", endNm}, {"step", stepNm}, {"enabled", enabled},
            {"tooltip", tooltip}, {"ordinate", ordinate}};
}

QVector<Preset> rangePresets() {
    QVector<Preset> v;
    v.append({"vis", QStringLiteral("Vis 400–800"), 800, 400, 1, true, "Visible: 800 → 400 nm"});
    v.append({"uvvis", QStringLiteral("UV–Vis 200–800"), 800, 200, 1, true, "UV and visible: 800 → 200 nm"});
    // Lambda 750 only (175-3300 nm): above 860.8 nm the instrument itself switches to the PbS detector and the
    // NIR grating (its DEP tables, seen); NIR scans were seen from the vendor program
    v.append({"nir", QStringLiteral("NIR 800–2500"), 2500, 800, 2, true, "Near infrared: 2500 → 800 nm (Lambda 750)"});
    v.append({"uvvisnir", QStringLiteral("UV–Vis–NIR 200–2500"), 2500, 200, 2, true,
              "UV, visible and near infrared: 2500 → 200 nm (Lambda 750)"});
    // the 60 mm integrating sphere was fitted for every Lambda 750 recording until 2026-12-03; %R is the vendor
    // program's ordinate (double beam, as A and %T; seen)
    v.append({"sphere", QStringLiteral("%R (sphere)"), 800, 400, 1, true,
              "Reflectance with the integrating sphere: 800 → 400 nm, %R (Lambda 750)", "%R"});
    return v;
}

QString presetFor(const ScanParams& p) {
    for (const Preset& pr : rangePresets())
        if (pr.enabled && same(pr.startNm, p.startNm) && same(pr.endNm, p.endNm)
            && (pr.ordinate.isEmpty() ? p.ordinate != "%R" : p.ordinate == pr.ordinate))
            return pr.id;
    return QStringLiteral("custom");
}

// ======================================================================= blanks

QJsonObject BlankInfo::toJson(const QDateTime& now) const {
    if (!valid) return {{"valid", false}};
    return {{"valid", true}, {"name", name}, {"time", time.toString(Qt::ISODate)},
            {"age_min", std::round(time.secsTo(now) / 6.0) / 10}, {"instrument", instrument},
            {"params", params.toJson()}, {"file", file}, {"auto_zeroed", autoZeroed}, {"id", id},
            {"cell_holder", holder.isEmpty() ? QJsonValue() : QJsonValue(holder)},
            {"reading_s", readingS.isEmpty() ? QJsonValue() : QJsonValue(readingS)},
            {"at_nm", [this] { QJsonArray a; for (double x : nms) a.append(x); return a; }()}};
}

QString blankAgeReason(const Blank& b, const QDateTime& now, int maxAgeMin) {
    if (maxAgeMin > 0 && b.time.secsTo(now) > qint64(maxAgeMin) * 60)
        return QStringLiteral("the blank is older than %1 min").arg(maxAgeMin);
    return {};
}

// ======================================================================= series schedule

QDateTime SeriesSchedule::due(int i) const { return start.addMSecs(qint64(std::llround(i * everyS * 1000))); }

int SeriesSchedule::slotNow(int next, const QDateTime& now, int* missed) const {
    if (next >= total || now < due(next)) return -1;
    int k = next;
    while (k + 1 < total && due(k + 1) <= now) ++k;
    if (missed) *missed = k - next;
    return k;
}

bool parseDuration(const QString& text, double* seconds) {
    const QString t = text.trimmed().toLower();
    static const QRegularExpression clock(QStringLiteral("^(\\d+):(\\d{1,2})(?::(\\d{1,2}))?$"));
    auto m = clock.match(t);
    if (m.hasMatch()) {
        const double a = m.captured(1).toDouble(), b = m.captured(2).toDouble();
        *seconds = m.captured(3).isEmpty() ? a * 60 + b : a * 3600 + b * 60 + m.captured(3).toDouble();
        return *seconds > 0;
    }
    static const QRegularExpression re(
        QStringLiteral("^(\\d+(?:[.,]\\d+)?)\\s*(ms|s|sec|secs|seconds?|m|min|mins|minutes?|h|hr|hrs|hours?|d|days?)?$"));
    m = re.match(t);
    if (!m.hasMatch()) return false;
    double v = QString(m.captured(1)).replace(',', '.').toDouble();
    const QString u = m.captured(2);
    if (u == "ms") v /= 1000;
    else if (u.startsWith('m')) v *= 60;
    else if (u.startsWith('h')) v *= 3600;
    else if (u.startsWith('d')) v *= 86400;
    *seconds = v;
    return v > 0;
}

bool parseWavelengths(const QString& text, QVector<double>* out) {
    out->clear();
    static const QRegularExpression re(QStringLiteral("\\d+(?:\\.\\d+)?"));
    auto it = re.globalMatch(text);
    while (it.hasNext()) out->append(it.next().captured(0).toDouble());
    return !out->isEmpty();
}

LineFit fitLine(const QVector<double>& c, const QVector<double>& a, bool throughZero) {
    LineFit f;
    QVector<double> x, y;
    for (int i = 0; i < c.size() && i < a.size(); ++i)
        if (std::isfinite(c[i]) && std::isfinite(a[i])) { x << c[i]; y << a[i]; }
    f.n = int(x.size());
    if (f.n < (throughZero ? 1 : 2)) return f;
    double sx = 0, sy = 0;
    for (int i = 0; i < f.n; ++i) { sx += x[i]; sy += y[i]; }
    const double mx = sx / f.n, my = sy / f.n;
    if (throughZero) {
        double sxy = 0, sxx = 0;
        for (int i = 0; i < f.n; ++i) { sxy += x[i] * y[i]; sxx += x[i] * x[i]; }
        if (sxx <= 0) return f;
        f.slope = sxy / sxx;
        f.intercept = 0;
    } else {
        double sxy = 0, sxx = 0;
        for (int i = 0; i < f.n; ++i) { sxy += (x[i] - mx) * (y[i] - my); sxx += (x[i] - mx) * (x[i] - mx); }
        if (sxx <= 0) return f;
        f.slope = sxy / sxx;
        f.intercept = my - f.slope * mx;
    }
    double ssr = 0, sst = 0;
    for (int i = 0; i < f.n; ++i) {
        const double e = y[i] - (f.slope * x[i] + f.intercept);
        ssr += e * e;
        sst += throughZero ? y[i] * y[i] : (y[i] - my) * (y[i] - my);   // through zero: about zero, not the mean
    }
    f.r2 = sst > 0 ? 1 - ssr / sst : NAN;
    f.ok = true;
    f.throughZero = throughZero;
    f.meanY = my;
    double sxx = 0, sx2 = 0;
    for (int i = 0; i < f.n; ++i) { sxx += (x[i] - mx) * (x[i] - mx); sx2 += x[i] * x[i]; }
    f.sxx = throughZero ? sx2 : sxx;
    const int dof = f.n - (throughZero ? 1 : 2);
    if (dof > 0) {
        f.syx = std::sqrt(ssr / dof);
        f.sSlope = f.syx / std::sqrt(f.sxx);
        f.sIntercept = throughZero ? 0.0 : f.syx * std::sqrt(sx2 / (f.n * sxx));
    }
    return f;
}

double concentrationSd(const LineFit& f, double y0, int m) {
    if (!f.ok || !std::isfinite(f.syx) || f.slope == 0 || m < 1 || !(f.sxx > 0)) return NAN;
    const double b = f.slope;
    const double q = f.throughZero ? 1.0 / m + y0 * y0 / (b * b * f.sxx)
                                   : 1.0 / m + 1.0 / f.n + (y0 - f.meanY) * (y0 - f.meanY) / (b * b * f.sxx);
    return std::abs(f.syx / b) * std::sqrt(q);
}

namespace {
// Regularised incomplete beta function I_x(a, b), by its continued fraction (Lentz's method).
double betaI(double a, double b, double x) {
    if (!(x > 0)) return 0;
    if (x >= 1) return 1;
    if (x > (a + 1) / (a + b + 2)) return 1 - betaI(b, a, 1 - x);
    const double tiny = 1e-300;
    auto safe = [tiny](double v) { return std::abs(v) < tiny ? tiny : v; };
    double c = 1, d = 1 / safe(1 - (a + b) * x / (a + 1)), h = d;
    for (int k = 1; k <= 500; ++k) {
        const double even = k * (b - k) * x / ((a + 2 * k - 1) * (a + 2 * k));
        d = 1 / safe(1 + even * d);
        c = safe(1 + even / c);
        h *= d * c;
        const double odd = -(a + k) * (a + b + k) * x / ((a + 2 * k) * (a + 2 * k + 1));
        d = 1 / safe(1 + odd * d);
        c = safe(1 + odd / c);
        h *= d * c;
        if (std::abs(d * c - 1) < 1e-14) break;
    }
    return h * std::exp(std::lgamma(a + b) - std::lgamma(a) - std::lgamma(b) + a * std::log(x) + b * std::log1p(-x)) / a;
}

ConcError withReadingVariance(const LineFit& f, double y0, double readVar, double readDof) {
    const double lineVar = f.syx * f.syx * (f.throughZero ? 0.0 : 1.0 / f.n) +
                           std::pow(f.syx * (f.throughZero ? y0 : y0 - f.meanY) / f.slope, 2) / f.sxx;
    const double var = readVar + lineVar;
    const int fitDof = f.n - (f.throughZero ? 1 : 2);
    return {std::sqrt(var) / std::abs(f.slope),
            var > 0 ? var * var / (readVar * readVar / readDof + lineVar * lineVar / fitDof) : double(fitDof)};
}
}   // namespace

double studentT95(double dof) {
    if (!(dof >= 1)) return NAN;
    double lo = 1.9, hi = 13;
    for (int i = 0; i < 60; ++i) {
        const double t = (lo + hi) / 2;
        (betaI(dof / 2, 0.5, dof / (dof + t * t)) > 0.05 ? lo : hi) = t;
    }
    return (lo + hi) / 2;
}

double ConcError::ci95() const { return studentT95(dof) * se; }

ConcError concentrationError(const LineFit& f, double y0, int m, double ownSd) {
    const double se = concentrationSd(f, y0, m);
    if (!std::isfinite(se)) return {};
    const int dof = f.n - (f.throughZero ? 1 : 2);
    if (m < 2 || !std::isfinite(ownSd)) return {se, double(dof)};
    // the replicates' own scatter, and one scatter for them and the standards: the wider 95 % range. No test chooses
    // between them: with a few standards and replicates a test does not see even a tenfold scatter.
    const ConcError own = withReadingVariance(f, y0, ownSd * ownSd / m, m - 1);
    const int all = dof + m - 1;
    const double pooled = (dof * f.syx * f.syx + (m - 1) * ownSd * ownSd) / all;
    const double line = se * se - std::pow(f.syx / f.slope, 2) / m;   // the variance from the line alone
    const ConcError one{std::sqrt(pooled / m / (f.slope * f.slope) + std::max(0.0, line)), double(all)};
    return own.ci95() > one.ci95() ? own : one;
}

ConcError concentrationErrorOfMean(const LineFit& f, double y0, double sd, int n) {
    const double se = concentrationSd(f, y0, 1);
    if (!std::isfinite(se)) return {};
    if (n < 2 || !std::isfinite(sd) || sd * sd / n <= f.syx * f.syx) return {se, double(f.n - (f.throughZero ? 1 : 2))};
    return withReadingVariance(f, y0, sd * sd / n, n - 1);
}

QString concentrationNote(const LineFit& f, double a, double lo, double hi) {
    if (!f.ok || f.slope == 0 || !std::isfinite(a)) return {};
    if (a > kMaxSureA) return QStringLiteral("A is above 2: too little light. Dilute it or use a shorter cuvette.");
    if (f.throughZero) lo = std::min(lo, 0.0);
    const double c = (a - f.intercept) / f.slope, slack = 0.05 * (hi - lo);   // the end standard measured again is not outside
    if (c > hi + slack) return QStringLiteral("Above the highest standard. Dilute it or measure a higher standard.");
    if (c < lo - slack) return QStringLiteral("Below the lowest standard. Measure a lower standard.");
    return {};
}

double absorptivity(double slope, double pathCm, const QString& unit) {
    if (!std::isfinite(slope) || pathCm <= 0) return NAN;
    const QString u = unit.trimmed();
    double toMolar = NAN;   // slope is A per <unit>; per mol/L multiply by this
    if (u == "M") toMolar = 1;
    else if (u == "mM") toMolar = 1e3;
    else if (u == "uM" || u == QStringLiteral("µM")) toMolar = 1e6;
    else if (u == "mg/L") return slope / pathCm;
    return slope * toMolar / pathCm;
}

bool parseStartTime(const QString& text, const QDateTime& now, QDateTime* out) {
    const QString t = text.trimmed().toLower();
    if (t.isEmpty() || t == "now") {
        *out = now;
        return true;
    }
    static const QRegularExpression hm(QStringLiteral("^(\\d{1,2})[:.](\\d{2})$"));
    const auto m = hm.match(t);
    if (m.hasMatch()) {
        const QTime tm(m.captured(1).toInt(), m.captured(2).toInt());
        if (!tm.isValid()) return false;
        QDateTime d(now.date(), tm);
        if (d < now.addSecs(-60)) d = d.addDays(1);
        *out = d;
        return true;
    }
    QDateTime d = QDateTime::fromString(text.trimmed(), Qt::ISODate);
    if (!d.isValid()) return false;
    *out = d;
    return true;
}

// ======================================================================= settings

WorkflowSettings::~WorkflowSettings() { vwr::clearKeyFileStore(this); }

QString WorkflowSettings::defaultFile() {
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + "/settings.ini";
}

WorkflowSettings::WorkflowSettings(const QString& file) {
    m_s = std::make_unique<QSettings>(file.isEmpty() ? defaultFile() : file, QSettings::IniFormat);
    gbc920::setLabConfirmed(m_s->value("gbc920/confirmed").toStringList());   // what the instrument test confirmed here
    vwr::setKeyFile(m_s->value("vwr/key_ini").toString());
    vwr::setKeyFileStore(this, [this](const QString& p) { put("vwr/key_ini", p); });   // a key file found by itself
    vwr::setNumbersFile(QFileInfo(m_s->fileName()).absolutePath() + "/vwr-instruments.ini");   // this computer's own
    if (!m_s->contains("operators/names")) put("operators/names", QStringList{"Guest"});   // first run
    // operators.txt next to the settings: one name per line (# comments)
    QFile f(QFileInfo(m_s->fileName()).absolutePath() + "/operators.txt");
    if (f.open(QIODevice::ReadOnly)) {
        QTextStream ts(&f);
        ts.setEncoding(QStringConverter::Utf8);
        while (!ts.atEnd()) {
            const QString l = ts.readLine().trimmed();
            if (!l.isEmpty() && !l.startsWith('#')) m_extraOperators << l;
        }
    }
}

QString WorkflowSettings::file() const { return m_s->fileName(); }

// Every setting change goes through here and is logged with its old and new value.
void WorkflowSettings::put(const QString& key, const QVariant& v) {
    const QVariant old = m_s->value(key);
    const bool same = old == v || (old.isValid() && old.toString() == v.toString() &&
                                   (v.typeId() != QMetaType::QStringList || old.toStringList() == v.toStringList()));
    m_s->setValue(key, v);
    if (same) return;
    AppLog::instance().write("setting", {{"key", key}, {"old", QJsonValue::fromVariant(old)}, {"new", QJsonValue::fromVariant(v)}});
}

QStringList WorkflowSettings::operators() const {
    QStringList v = m_s->value("operators/names").toStringList();
    for (const QString& n : m_extraOperators)
        if (!v.contains(n)) v << n;
    v.removeAll(QString());
    if (v.isEmpty()) v << "Guest";
    return v;
}

void WorkflowSettings::setOperators(const QStringList& names) {
    QStringList v;
    for (const QString& n : names)
        if (!n.trimmed().isEmpty() && !v.contains(n.trimmed())) v << n.trimmed();
    if (v.isEmpty()) v << "Guest";
    put("operators/names", v);
}

bool WorkflowSettings::signInEnabled() const { return m_s->value("users/sign_in", true).toBool(); }
void WorkflowSettings::setSignInEnabled(bool on) { put("users/sign_in", on); }
int WorkflowSettings::autoSignOutMin() const { return std::max(0, m_s->value("users/auto_signout_min", 15).toInt()); }
void WorkflowSettings::setAutoSignOutMin(int m) { put("users/auto_signout_min", std::max(0, m)); }

void WorkflowSettings::remove(const QString& key) {
    if (!m_s->contains(key)) return;
    const QVariant old = m_s->value(key);
    m_s->remove(key);
    AppLog::instance().write("setting", {{"key", key}, {"old", QJsonValue::fromVariant(old)}, {"new", QJsonValue()}});
}

QStringList WorkflowSettings::keys(const QString& group) const {
    QStringList v;
    for (const QString& k : m_s->allKeys())
        if (k.startsWith(group + "/")) v << k;
    return v;
}

QString WorkflowSettings::currentOperator() const {
    const QString c = m_s->value("operators/current").toString();
    return c.isEmpty() ? operators().first() : c;
}

void WorkflowSettings::setCurrentOperator(const QString& name) {
    if (!operators().contains(name)) setOperators(m_s->value("operators/names").toStringList() << name);
    put("operators/current", name);
}

QString WorkflowSettings::nickname(const QString& kind) const {
    // the model by default (the user: no lab nicknames in the software); old default nicknames count as unset
    const QString def = kind == "lambda750" ? "PerkinElmer Lambda 750" : kind == "uv2101pc" ? "Shimadzu UV-2101PC"
                      : kind == "gbc920" ? "GBC UV/VIS 920" : kind == "uv3100pc" ? "VWR UV-3100PC" : kind;
    const QString v = m_s->value("nicknames/" + kind).toString().trimmed();
    return v.isEmpty() || v == "Banshee" || v == "Frankie" ? def : v;
}

void WorkflowSettings::setNickname(const QString& kind, const QString& name) { put("nicknames/" + kind, name); }
QString WorkflowSettings::dataRoot() const { return m_s->value("data/root", DataStore::defaultRoot()).toString(); }
void WorkflowSettings::setDataRoot(const QString& root) { put("data/root", root); }
int WorkflowSettings::blankMaxAgeMin() const { return m_s->value("blank/max_age_min", 60).toInt(); }
void WorkflowSettings::setBlankMaxAgeMin(int m) { put("blank/max_age_min", m); }
bool WorkflowSettings::autoZeroEach() const { return true; }   // always: part of every blank (no longer a choice)
void WorkflowSettings::setAutoZeroEach(bool on) { put("measure/autozero_each", on); }
QString WorkflowSettings::lastBlankName() const { return m_s->value("blank/name", "water").toString(); }
void WorkflowSettings::setLastBlankName(const QString& n) { put("blank/name", n); }
QVariant WorkflowSettings::value(const QString& key, const QVariant& def) const { return m_s->value(key, def); }
void WorkflowSettings::setValue(const QString& key, const QVariant& v) { put(key, v); }

QJsonObject WorkflowSettings::toJson() const {
    QJsonObject nick;
    for (const QString& k : driverKinds()) nick[k] = nickname(k);
    return {{"file", file()}, {"operators", QJsonArray::fromStringList(operators())},
            {"operator", currentOperator()}, {"nicknames", nick}, {"data_root", dataRoot()},
            {"blank_max_age_min", blankMaxAgeMin()}, {"autozero_each", autoZeroEach()},
            {"blank_name", lastBlankName()}, {"sign_in", signInEnabled()}, {"auto_signout_min", autoSignOutMin()},
            {"vwr_key_ini", m_s->value("vwr/key_ini").toString()}};
}

// ======================================================================= workflow

Workflow::Workflow(Session* session, const QString& settingsFile, const QString& dataRoot, QObject* parent)
    : QObject(parent), m_session(session), m_settings(settingsFile) {
    m_store.setRoot(dataRoot.isEmpty() ? m_settings.dataRoot() : dataRoot);
    m_sampleName = m_settings.value("sample/name", "sample").toString();
    m_session->setExtension(this);
    connect(m_session, &Session::jobFinished, this, &Workflow::onJobFinished);
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &Workflow::tick);
    m_timer->start(50);
}

Workflow::~Workflow() {
    if (m_session->extension() == this) m_session->setExtension(nullptr);
}

void Workflow::setTickInterval(int ms) {
    if (ms <= 0) m_timer->stop();
    else m_timer->start(ms);
}

QString Workflow::currentFolder() const { return m_store.folder(now().date(), m_settings.currentOperator()); }

void Workflow::setSampleName(const QString& n) {
    m_sampleName = n.trimmed().isEmpty() ? QStringLiteral("sample") : n.trimmed();
    m_settings.setValue("sample/name", m_sampleName);
    emit changed();
}

int Workflow::nextNumber() const { return DataStore::nextNumber(currentFolder(), sanitizeSampleName(m_sampleName)); }

QString Workflow::blankReason() const { return readBlankReason({}); }

QString Workflow::readBlankReason(const QVector<double>& nms) const {
    if (isEnergy(m_session->params())) return {};
    const QString why = m_session->blankReason(m_blank, nms);
    return why.isEmpty() ? blankAgeReason(m_blank, now(), m_settings.blankMaxAgeMin()) : why;
}

QString Workflow::blankMisfits(const QVector<double>& nms) const {
    return m_blankSkipped.isEmpty() ? m_session->blankReason(m_blank, nms) : QString();
}

bool Workflow::blankUsed() const {
    return m_blank.valid && m_blankSkipped.isEmpty() && m_blank.id == m_session->usedBlank();
}

QList<QJsonObject> Workflow::today(bool all) const {
    return m_store.dayLog(now().date(), all ? QString() : m_settings.currentOperator());
}

QJsonObject Workflow::help() const {
    return {
        {"measure", "[name=] [prompt=true]: measure the sample with the current range; autosaved as <name>_NNN. "
                    "Asks for a blank first if there is none or it is stale (answer with continue, or skip_blank; "
                    "skip_blank=true scans without asking)"},
        {"blank", "[name=water] [prompt=false] [nm=520]: measure the blank now (it is in the beam); nm: read at that wavelength only (no scan)"},
        {"sample_read", "nm=520 [seconds=3] [name=] [repeat=<row>]: Single wavelength: read for that long, add a row (mean A, SD, n)"},
        {"samples", "the Single wavelength table; samples_delete index=, samples_new, samples_export path="},
        {"read", "nm=260,280 [name=] [save=true]: A at single wavelengths (and their ratio)"},
        {"continue", "[blank=<name>]: answer the current prompt (the operator pressed Enter): alias next, queue_next"},
        {"skip_blank", "scan without a blank (when measure asks for one; recorded as blank_skipped in the files)"},
        {"cancel", "drop the current prompt; stops a waiting queue"},
        {"sample", "name=<sample name> (the next file: <name>_NNN)"},
        {"series_start", "every=30s (for=2h | count=240) (wavelengths=273,350 | scan=true) [start=now|15:30] [name=]; "
                         "every=fast: each point as soon as the last is done; until_stop=true: until series_stop"},
        {"series_stop", "stop the time series (a point in progress finishes)"},
        {"series_change", "a running series: every=30s|fast and/or for=2h | count=240 | until_stop=true (the next point keeps its time)"},
        {"series_status", "progress, next point, data"},
        {"queue_set", "names=[...] or text=\"a\\nb\\nc\" [fresh=true]: the samples to measure (unchanged ones keep their status)"},
        {"queue_run", "[nm=520]: start the queue: it asks for each cuvette in turn (continue = Enter); with nm, a reading instead of a scan"},
        {"queue_skip", "skip the current sample"},
        {"queue_status", "the queue and each sample's status"},
        {"log_today", "[date=yyyy-mm-dd] [all=true]: the day's log (this operator, or everyone)"},
        {"operator_set", "name=<who is measuring> (added to the list if new)"},
        {"operators", "the operator list"},
        {"preset_set", "name=vis|uvvis|nir|uvvisnir|custom [start= end= step= slit= integration= speed=]"},
        {"presets", "the range presets"},
        {"export_day", "[date=] : all of the day's spectra as one sheet (wavelength + one column each)"},
        {"settings", "[data_root=] [blank_max_age_min=] [autozero_each=] [nickname_lambda750=] [nickname_uv2101pc=] [vwr_key_ini=]"},
        {"workflow", "the workflow state (also in state.workflow)"},
        {"calib_set", "[nm=] [path_cm=1] [unit=mM|M|uM|mg/L] [through_zero=false] [by=reading|scan]: the calibration's set-up"},
        {"calib_standard", "conc=<concentration> [name=]: measure a standard (asks for the blank first if needed); sim_conc=true: the simulator holds that concentration"},
        {"calib_unknown", "[name=]: measure an unknown; its concentration comes from the calibration line"},
        {"calib_use", "index=<standard> use=true|false: include or leave out a standard in the fit"},
        {"calib_remove", "kind=standard|unknown index=: remove a point"},
        {"calib_new", "start a new calibration (the old one stays saved)"},
        {"calib_status", "the standards, the fit (slope, intercept, R², epsilon) and the unknowns"},
        {"check", "the instrument check: which checks this instrument has (available, note), the running one, the last results"},
        {"check_noise", "[nm=500] [minutes=10]: noise and drift with the blank in the beam (a procedure; the check's result in check)"},
        {"check_wavelength", "the deuterium lines at 486.00 and 656.10 nm, both beams empty (where check.available.wavelength is \"\")"},
        {"check_dichromate", "mass_mg=<57.0-63.0 per L> [volume_ml=1000] [path_cm=1]: reads the blank (0.005 M sulfuric acid) at 235, 257, 313 and 350 nm, "
                             "then waits: put the dichromate solution in and continue"},
        {"check_history", "[n=10] [all=true]: the last results (this instrument, or all)"},
    };
}

QJsonObject Workflow::seriesJson() const {
    const Series& s = m_series;
    QJsonObject o{{"running", s.running}, {"waiting_to_start", s.waitingToStart}, {"name", s.number},
                  {"file", s.file}, {"every_s", s.schedule.everyS}, {"total", s.schedule.total},
                  {"done", s.next}, {"points", s.points}, {"missed", s.missed}, {"failures", s.failures},
                  {"full_scan", s.fullScan}, {"continuous", s.continuous}, {"until_stop", s.untilStop},
                  {"last_error", s.lastError}};
    const double rate = seriesRate();
    if (std::isfinite(rate)) o["rate_per_s"] = rate;
    QJsonArray wl;
    for (double w : s.wavelengths) wl.append(w);
    o["wavelengths"] = wl;
    if (s.schedule.start.isValid()) {
        o["start"] = s.schedule.start.toString(Qt::ISODate);
        if (!s.untilStop && !s.continuous) o["ends"] = s.schedule.end().toString(Qt::ISODate);
    }
    if (s.running && s.next < s.schedule.total) {
        const QDateTime d = s.retryAt.isValid() && s.retryAt > s.schedule.due(s.next) ? s.retryAt : s.schedule.due(s.next);
        o["next_at"] = d.toString(Qt::ISODate);
        o["next_in_s"] = std::max<qint64>(0, now().secsTo(d));
    }
    if (s.ended.isValid()) o["ended"] = s.ended.toString(Qt::ISODate);
    return o;
}

QJsonObject Workflow::queueJson() const {
    QJsonArray a;
    for (int i = 0; i < m_queue.size(); ++i)
        a.append(QJsonObject{{"n", i + 1}, {"name", m_queue[i].name}, {"status", m_queue[i].status},
                             {"file", m_queue[i].file}, {"error", m_queue[i].error}});
    return {{"running", m_queueRunning}, {"current", m_queueRunning ? m_queueIndex + 1 : 0}, {"items", a}};
}

QJsonObject Workflow::state() const {
    QJsonObject o;
    const QString op = m_settings.currentOperator();
    o["operator"] = op;
    o["operator_folder"] = operatorFolderName(op);
    o["operators"] = QJsonArray::fromStringList(m_settings.operators());
    o["data_root"] = m_store.root();
    o["folder"] = currentFolder();
    o["sample_name"] = m_sampleName;
    const int n = nextNumber();
    o["next_number"] = n;
    o["next_name"] = DataStore::numbered(sanitizeSampleName(m_sampleName), n);
    o["preset"] = presetFor(m_session->params());
    QJsonObject b = m_blank.toJson(now());
    const QString reason = blankReason();
    b["needed"] = !reason.isEmpty();
    if (!reason.isEmpty()) b["reason"] = reason;
    b["max_age_min"] = m_settings.blankMaxAgeMin();
    o["blank"] = b;
    o["busy"] = m_procActive;
    if (m_procActive) o["procedure"] = m_procName;
    if (hasPrompt()) o["prompt"] = QJsonObject{{"kind", m_prompt.kind}, {"text", m_prompt.text}, {"sample", m_prompt.sample},
                                               {"skippable", bool(m_onSkip)}};
    o["last_measurement"] = m_lastMeasurement;
    if (!m_lastResultError.isEmpty()) o["last_error"] = m_lastResultError;
    o["series"] = seriesJson();
    o["samples"] = samplesJson();
    o["calibration"] = calibJson();
    o["queue"] = queueJson();
    o["check"] = checkJson();
    QJsonObject nick;
    for (const QString& k : driverKinds()) nick[k] = m_settings.nickname(k);
    o["nicknames"] = nick;
    o["autozero_each"] = m_settings.autoZeroEach();
    return o;
}

bool Workflow::handle(const QJsonObject& r, QJsonObject* out) {
    QString cmd = r["cmd"].toString().toLower().trimmed();
    cmd.replace(' ', '_').replace('-', '_');
    // No other instrument (nor the simulator) under a series or queue, also from outside: between its points nothing
    // runs, so the session alone would allow a disconnect and a connect elsewhere. A reconnect (the workflow's own after
    // a dropped connection too) goes back to the same connection, so it stays allowed, and so does a disconnect.
    if (cmd == "connect" || cmd == "select") {
        if (m_series.running || m_series.waitingToStart) {
            *out = err("a time series is running: series_stop first");
            return true;
        }
        if (m_queueRunning) {
            *out = err("a queue is running: cancel all=true first");
            return true;
        }
    }
    if (cmd == "stop" && m_check.phase == "measuring") m_check.stopped = true;   // (the session stops the job)
    if (cmd == "workflow") *out = ok({{"workflow", state()}});
    else if (cmd == "measure") *out = cmdMeasure(r);
    else if (cmd == "blank") *out = cmdBlank(r);
    else if (cmd == "skip_blank") *out = cmdSkipBlank();
    else if (cmd == "read") *out = cmdRead(r);
    else if (cmd == "continue" || cmd == "next" || cmd == "enter" || cmd == "queue_next") *out = cmdContinue(r);
    else if (cmd == "cancel") *out = cmdCancel(r["all"].toBool());
    else if (cmd == "sample" || cmd == "sample_set") {
        if (r.contains("name")) setSampleName(r["name"].toString());
        *out = ok({{"sample_name", m_sampleName}, {"next_name", state()["next_name"]}});
    } else if (cmd.startsWith("calib")) *out = cmdCalib(cmd, r);
    else if (cmd == "check" || cmd.startsWith("check_")) *out = cmdCheck(cmd, r);
    else if (cmd == "series_start") *out = cmdSeriesStart(r);
    else if (cmd == "sample_read") *out = cmdSampleRead(r);
    else if (cmd == "samples" || cmd.startsWith("samples_")) *out = cmdSamples(cmd, r);
    else if (cmd == "series_stop") *out = cmdSeriesStop();
    else if (cmd == "series_change") *out = cmdSeriesChange(r);
    else if (cmd == "series_status" || cmd == "series") {
        QJsonObject s = seriesJson();
        QJsonArray data;
        for (const SeriesPoint& p : m_series.data) {
            QJsonArray v;
            for (double x : p.values) v.append(num(x));
            data.append(QJsonObject{{"t", p.t}, {"time", p.time.toString(Qt::ISODate)}, {"values", v}});
        }
        if (r["data"].toBool(true)) s["data"] = data;
        *out = ok({{"series", s}});
    } else if (cmd == "queue_set") *out = cmdQueueSet(r);
    else if (cmd == "queue_run") *out = cmdQueueRun(r);
    else if (cmd == "queue_status" || cmd == "queue") *out = ok({{"queue", queueJson()}, {"prompt", state()["prompt"]}});
    else if (cmd == "queue_skip") {
        if (!m_queueRunning || m_queueIndex < 0 || m_queueIndex >= m_queue.size() || m_procActive)
            *out = err("no queue sample is waiting");
        else {
            m_queue[m_queueIndex].status = "skipped";
            ++m_queueIndex;
            promptQueueItem();
            *out = ok({{"queue", queueJson()}});
        }
    } else if (cmd == "log_today" || cmd == "today") *out = cmdLogToday(r);
    else if (cmd == "operator_set" || cmd == "operator") *out = cmdOperator(r);
    else if (cmd == "operators") *out = ok({{"operators", QJsonArray::fromStringList(m_settings.operators())},
                                            {"operator", m_settings.currentOperator()}});
    else if (cmd == "preset_set" || cmd == "preset") *out = cmdPreset(r);
    else if (cmd == "methods" || cmd == "method_save" || cmd == "method_load" || cmd == "method_defaults") *out = cmdMethod(cmd, r);
    else if (cmd == "presets") {
        QJsonArray a;
        for (const Preset& p : rangePresets()) a.append(p.toJson());
        *out = ok({{"presets", a}, {"current", presetFor(m_session->params())}});
    } else if (cmd == "export_day") *out = cmdExportDay(r);
    else if (cmd == "settings") *out = cmdSettings(r);
    else return false;
    return true;
}

// ---------------------------------------------------------------- procedures

bool Workflow::runProcedure(const QString& name, QList<Step> steps, EndFn end, QString* error) {
    if (m_procActive || m_session->isBusy()) {
        if (error) *error = "busy" + (m_procName.isEmpty() ? QString() : " with " + m_procName);
        return false;
    }
    m_procActive = true;
    m_procName = name;
    m_steps = std::move(steps);
    m_procEnd = std::move(end);
    m_lastResultError.clear();
    emit changed();
    nextStep();
    return true;
}

void Workflow::nextStep() {
    while (m_procActive) {
        if (m_steps.isEmpty()) {
            endProcedure(true, {});
            return;
        }
        m_current = m_steps.takeFirst();
        const QJsonObject resp = m_current.start ? m_current.start() : ok();
        if (!resp["ok"].toBool()) {
            endProcedure(false, resp["error"].toString());
            return;
        }
        if (resp["started"].toBool()) {
            m_expectJob = resp["job"].toString();
            return;   // onJobFinished continues
        }
        QString e;
        if (m_current.done && !m_current.done(&e)) {
            endProcedure(false, e);
            return;
        }
    }
}

bool Workflow::dropSimulatedBlank() {
    if (!m_blank.valid || m_blank.connection.section('|', 2, 2) != QLatin1String("sim")) return false;   // (connKey: kind|port|sim)
    m_session->log()->note("the blank (" + m_blank.name + ") was dropped: taken with the simulator");
    m_blank = {};
    emit changed();
    return true;
}

void Workflow::leaveSimulator() {
    dropSimulatedBlank();
    crossSimulation(false);
    m_simBlankName.clear();
    if (m_session->leaveSimulator()) emit changed();
}

// The simulator's work never mixes with the instrument's: a calibration, samples table or queue made with one is not
// shown, extended or used with the other (simulated standards would give real samples a concentration).
void Workflow::crossSimulation(bool sim) {
    if (sim == m_workSim) return;
    if (sim) {
        m_realWork = {m_samples, m_samplesFile, m_cal, m_queue};
        QVector<QueueItem> names;   // the same list, nothing of it done
        for (const QueueItem& q : m_queue) {
            QueueItem item;
            item.name = q.name;
            names.append(item);
        }
        m_samples.clear();
        m_samplesFile.clear();
        m_cal = Calibration{};
        m_queue = names;
        m_session->log()->note("the simulator: the calibration, samples table and queue of the instrument are put aside");
    } else {
        m_samples = m_realWork.samples;
        m_samplesFile = m_realWork.samplesFile;
        m_cal = m_realWork.cal;
        m_queue = m_realWork.queue;
        m_realWork = {};
        m_simBlankName.clear();
        m_session->log()->note("back from the simulator: its calibration, samples table and queue were dropped");
    }
    m_queueIndex = -1;
    m_workSim = sim;
    emit changed();
}

QString Workflow::defaultBlankName() const {
    return isSimulated() && !m_simBlankName.isEmpty() ? m_simBlankName : m_settings.lastBlankName();
}

void Workflow::rememberBlankName(const QString& name) {
    if (isSimulated()) m_simBlankName = name;
    else m_settings.setLastBlankName(name);
}

QString Workflow::connectionKey() const {
    return m_session->state()["connection_key"].toString();   // (the VWR's include the instrument itself)
}

void Workflow::onJobFinished(const QString& job, bool r, const QString& e) {
    // A blank belongs to one connection: never reuse a simulated blank on the instrument (Frankie, 2026-12-02), nor
    // one from another port, nor one from before a Photometer On (the instrument starts afresh).
    if (job == "connect" && r) crossSimulation(m_session->isSimulated());
    if (job == "connect" && r) checkConnectionChanged();
    if (job == "connect" && r && m_blank.valid) {
        const QJsonObject id = m_session->state()["identity"].toObject();
        const bool coldStart = id.contains("initialised_before") && !id["initialised_before"].toBool();
        if (m_blank.connection != connectionKey() || coldStart) {
            m_session->log()->note("the blank (" + m_blank.name + ") was dropped: " +
                                   (coldStart ? "the instrument was initialised" : "a different connection"));
            m_blank = {};
            emit changed();
        }
    }
    if (job == "connect" && r && !m_pendingInst.isEmpty())
        QTimer::singleShot(0, this, [this] { sendPendingInstrumentSettings(); });
    if (job == "connect" && r && m_series.running) sendReaction();   // a new simulator: the reaction goes on where it was
    if (!m_procActive) endReactionIfFree();
    if (!m_procActive || m_expectJob.isEmpty() || job != m_expectJob) return;
    m_expectJob.clear();
    if (!r) {
        endProcedure(false, e);
        return;
    }
    QString e2;
    if (m_current.done && !m_current.done(&e2)) {
        endProcedure(false, e2);
        return;
    }
    nextStep();
}

void Workflow::endProcedure(bool r, const QString& e) {
    const QString name = m_procName;
    m_procActive = false;
    m_procName.clear();
    m_expectJob.clear();
    m_steps.clear();
    m_current = {};
    EndFn f = std::move(m_procEnd);
    m_procEnd = nullptr;
    m_lastResultError = r ? QString() : e;
    if (f) f(r, e);
    endReactionIfFree();   // before anyone waiting for idle measures again
    m_session->reportResult(name, r, e);
    emit changed();
}

QString Workflow::checkReady() const {
    if (!m_session->isConnected()) return QStringLiteral("not connected");
    if (m_session->needsInit()) return QStringLiteral("The instrument is not initialised. Initialise it first (about 3 minutes, all cells out).");
    if (m_procActive) return "busy with " + m_procName;
    if (m_session->isBusy()) return QStringLiteral("the instrument is busy");
    return {};
}

bool Workflow::isSimulated() const { return m_session->isSimulated(); }

QList<Workflow::Step> Workflow::simSample(bool in) const {
    if (!isSimulated()) return {};
    // simulator only: the operator's cuvette change
    Session* s = m_session;
    return {Step{[s, in] { s->handle({{"cmd", "sim"}, {"key", "sample"}, {"value", in}}); return ok(); }, nullptr}};
}

QJsonObject Workflow::sidecarBase(const QString& kind) const {
    const QJsonObject st = m_session->state();
    const QString k = st["instrument"].toString();
    QJsonObject o{{"software", "LibreUVVis " LIBREUVVIS_VERSION}, {"kind", kind},
            {"instrument", QJsonObject{{"kind", k}, {"name", st["instrument_name"]},
                                       {"nickname", m_settings.nickname(k)}, {"identity", st["identity"]},
                                       {"port", st["port"]}, {"simulated", st["simulated"]},
                                       {"dry_run", st["dry_run"]}}},
            {"operator", m_settings.currentOperator()}, {"params", m_session->params().toJson()},
            {"blank", m_blank.toJson(now())}, {"saved", now().toString(Qt::ISODateWithMs)},
            {"untested_on_hardware", false}};
    o["hardware_testing"] = k == "uv2101pc" ? "UV-2101PC tested 2026-12-02: cold connect, self-test, one scan"
                          : k == "uv3100pc" ? "VWR UV-3100PC tested in December 2026 on two instruments: link, baseline, scans, single wavelengths"
                          : k == "gbc920" ? "GBC UV/VIS 920 tested 2026-12-23: connect, initialise, readings and scans at 190 to 900 nm, stop, cell changer; "
                                             "the absorbance agrees with the original program within 0.4 %, not compared with a standard"
                                            : "Lambda 750 tested 2026-12-02: connect, 0 %T, scans";
    if (st["simulated"].toBool()) o["SIMULATED"] = "not a measurement: the simulator answered (no instrument)";
    if (!m_blankSkipped.isEmpty()) {   // no blank was used: don't name the stale one
        o["blank_skipped"] = m_blankSkipped;
        o["blank"] = QJsonObject{{"skipped", true}, {"reason", m_blankSkipped}};
    } else if (kind != "blank" && kind != "series" && !blankUsed()) {   // (single beam energy)
        o["blank"] = QJsonObject{{"used", false}};
    }
    return o;
}

QJsonObject Workflow::logRow(const QString& kind, const QString& name, const QString& file) const {
    const ScanParams p = m_session->params();
    const QString k = m_session->kind();
    const bool named = kind == "blank" || kind == "series" || kind == "calibration" ? m_blank.valid && m_blankSkipped.isEmpty() : blankUsed();
    return {{"time", now().toString(Qt::ISODate)}, {"name", name}, {"kind", kind}, {"file", file},
            {"operator", m_settings.currentOperator()}, {"instrument", k}, {"nickname", m_settings.nickname(k)},
            {"start_nm", p.startNm}, {"end_nm", p.endNm}, {"step_nm", num(p.stepNm)},
            {"blank", named ? m_blank.name : QString()},
            {"blank_time", named ? m_blank.time.toString(Qt::ISODate) : QString()},
            {"simulated", m_session->state()["simulated"].toBool()},
            {"blank_skipped", !m_blankSkipped.isEmpty()}};
}

bool Workflow::writeLog(QJsonObject row, QString* error) {
    if (!DataStore::appendLog(currentFolder(), row, error)) return false;
    row["folder"] = currentFolder();
    m_lastMeasurement = row;
    emit logged(row);
    return true;
}

bool Workflow::startMeasure(const QString& name0, const QString& logKind, EndFn end, QString* error,
                            QJsonObject extraSidecar) {
    QString why = checkReady();
    if (why.isEmpty() && !(why = blankMisfits({})).isEmpty()) why = "a new blank is needed: " + why;
    if (!why.isEmpty()) {
        if (error) *error = why;
        return false;
    }
    const QString name = sanitizeSampleName(name0);
    auto drv = makeDriver(m_session->kind());
    const Capabilities caps = drv->capabilities();
    QList<Step> steps = simSample(true);
    Session* s = m_session;
    const bool zero = m_settings.autoZeroEach() && caps.autoZero && caps.autoZeroKind == "dark";
    if (zero) steps << Step{[s] { return s->handle({{"cmd", "autozero"}}); }, nullptr};
    const QDateTime started = now();
    // a skipped blank: also no older baseline (only instruments whose baseline is kept as absorbance look at this)
    const bool bare = !m_blankSkipped.isEmpty();
    steps << Step{[s, name, bare] { return s->handle({{"cmd", "scan"}, {"title", name}, {"no_baseline", bare}}); },
                  [this, name, logKind, extraSidecar, zero, started](QString* e) {
                      Spectrum sp = m_session->spectrum();
                      if (sp.isEmpty()) {
                          *e = "the scan returned no data";
                          return false;
                      }
                      double lm, am;
                      lambdaMax(sp, &lm, &am);
                      QJsonObject side = sidecarBase(logKind);
                      for (auto it = extraSidecar.begin(); it != extraSidecar.end(); ++it) side[it.key()] = it.value();
                      side["sample"] = name;
                      side["started"] = started.toString(Qt::ISODateWithMs);
                      side["finished"] = now().toString(Qt::ISODateWithMs);
                      side["auto_zero_before"] = zero || sp.meta.value("zeroed").toBool();
                      side["ordinate"] = sp.ordinate;
                      side["lambda_max_nm"] = num(lm);
                      side["value_at_max"] = num(am);
                      side["points"] = sp.size();
                      if (sp.meta.contains("note")) side["note"] = sp.meta["note"];
                      DataStore::Saved saved;
                      if (!m_store.saveMeasurement(currentFolder(), name, sp, side, &saved, e)) return false;
                      sp.title = saved.name;
                      m_lastSpectrum = sp;
                      QJsonObject row = logRow(logKind, saved.name, saved.name + ".csv");
                      row["lambda_max_nm"] = num(lm);
                      row["a_max"] = num(am);
                      if (sp.ordinate != kAbs) row["note"] = "ordinate " + sp.ordinate + (sp.meta.contains("note") ? "; " + sp.meta["note"].toString() : "");
                      return writeLog(row, e);
                  }};
    return runProcedure("measure", steps, std::move(end), error);
}

bool Workflow::startBlank(const QString& blankName0, EndFn end, QString* error) {
    const QString why = checkReady();
    if (!why.isEmpty()) {
        if (error) *error = why;
        return false;
    }
    QString blankName = blankName0.trimmed().isEmpty() ? defaultBlankName() : blankName0.trimmed();
    if (!m_blankOverride.isEmpty()) blankName = m_blankOverride;
    m_blankOverride.clear();
    m_blankSkipped.clear();
    auto drv = makeDriver(m_session->kind());
    const Capabilities caps = drv->capabilities();
    if (!caps.baseline) {
        if (error) *error = "baseline is not available for this instrument";
        return false;
    }
    Session* s = m_session;
    QList<Step> steps = simSample(false);
    steps << Step{[s] { return s->handle({{"cmd", "baseline"}}); }, nullptr};
    // UV-2101PC: auto zero zeroes whatever is in the beam, so it is done here, with the blank in
    const bool zero = m_settings.autoZeroEach() && caps.autoZero && caps.autoZeroKind == "blank";
    if (zero) steps << Step{[s] { return s->handle({{"cmd", "autozero"}}); }, nullptr};
    steps << Step{nullptr, [this, blankName, zero, caps](QString* e) {
        BlankInfo b;
        static_cast<Blank&>(b) = m_session->scanBlank();
        b.name = blankName;
        b.time = now();
        b.autoZeroed = zero;
        m_blank = b;
        rememberBlankName(blankName);
        QJsonObject side = sidecarBase("blank");
        side["blank_name"] = blankName;
        side["baseline_kind"] = caps.baselineKind;
        side["auto_zero_after"] = zero;
        const bool data = caps.baselineKind != "instrument";   // a scan kept here; UV-2101PC: in the instrument
        Spectrum bg = data ? m_session->background() : Spectrum();
        if (!data) side["note"] = "baseline stored in the instrument; no data on the PC";
        DataStore::Saved saved;
        if (!m_store.saveMeasurement(currentFolder(), "blank_" + sanitizeSampleName(blankName), bg, side, &saved, e, data))
            return false;
        m_blank.file = saved.name;
        QJsonObject row = logRow("blank", saved.name, saved.name + (data ? ".csv" : ".json"));
        row["note"] = data ? caps.baselineKind == "pc" ? "background scan (raw)" : "baseline scan" : "baseline in the instrument";
        return writeLog(row, e);
    }};
    return runProcedure("blank", steps, std::move(end), error);
}

bool Workflow::startReadBlank(const QVector<double>& nms, const QString& blankName0, EndFn end, QString* error) {
    const QString why = checkReady();
    if (!why.isEmpty()) {
        if (error) *error = why;
        return false;
    }
    QString blankName = blankName0.trimmed().isEmpty() ? defaultBlankName() : blankName0.trimmed();
    if (!m_blankOverride.isEmpty()) blankName = m_blankOverride;
    m_blankOverride.clear();
    m_blankSkipped.clear();
    const Capabilities caps = makeDriver(m_session->kind())->capabilities();
    // UV-2101PC: auto zero at the wavelength, with the blank in (as its New blank does after the baseline)
    const bool zero = m_settings.autoZeroEach() && caps.autoZero && caps.autoZeroKind == "blank" && nms.size() == 1;
    Session* s = m_session;
    QJsonArray a;
    for (double nm : nms) a.append(nm);
    QList<Step> steps = simSample(false);
    steps << Step{[s, a, zero] { return s->handle({{"cmd", "read_at"}, {"nm", a}, {"blank", true}, {"zero", zero}}); },
                  [this, blankName, zero](QString* e) {
        const QJsonArray rd = m_session->readings();
        BlankInfo b;
        static_cast<Blank&>(b) = m_session->readBlank();
        b.name = blankName;
        b.time = now();
        b.autoZeroed = zero;
        m_blank = b;
        rememberBlankName(blankName);
        Spectrum sp;
        sp.instrument = m_session->kind();
        sp.time = now();
        QStringList vals;
        for (const QJsonValue& v : rd) {
            const QJsonObject o = v.toObject();
            sp.x << o["nm"].toDouble();
            sp.y << o["value"].toDouble(NAN);
            sp.ordinate = o["ordinate"].toString(kRaw);
            vals << QStringLiteral("%1 nm: %2").arg(nmText(o["nm"].toDouble())).arg(o["value"].toDouble(NAN), 0, 'g', 6);
        }
        QJsonObject side = sidecarBase("blank");
        side["blank_name"] = blankName;
        side["baseline_kind"] = "reading";
        side["auto_zero_after"] = zero;
        side["readings"] = rd;
        DataStore::Saved saved;
        if (!m_store.saveMeasurement(currentFolder(), "blank_" + sanitizeSampleName(blankName), sp, side, &saved, e))
            return false;
        m_blank.file = saved.name;
        QJsonObject row = logRow("blank", saved.name, saved.name + ".csv");
        row["values"] = vals.join("; ");
        row["note"] = zero ? "blank read at the wavelength, auto zero" : "blank read at the wavelength";
        return writeLog(row, e);
    }};
    return runProcedure("blank", steps, std::move(end), error);
}

bool Workflow::startRead(const QVector<double>& nms, const QString& name0, bool save, EndFn end, QString* error) {
    QString why = checkReady();
    if (why.isEmpty() && !(why = blankMisfits(nms)).isEmpty()) why = "a new blank is needed: " + why;
    if (!why.isEmpty()) {
        if (error) *error = why;
        return false;
    }
    Session* s = m_session;
    QJsonArray a;
    for (double nm : nms) a.append(nm);
    QList<Step> steps = simSample(true);
    const QString name = sanitizeSampleName(name0);
    const bool bare = !m_blankSkipped.isEmpty();
    const QString id = bare || !m_blank.valid ? QString() : m_blank.id;
    steps << Step{[s, a, bare, id] { return s->handle({{"cmd", "read_at"}, {"nm", a}, {"no_baseline", bare}, {"blank_id", id}}); }, [this, nms, name, save](QString* e) {
        const QJsonArray rd = m_session->readings();
        m_lastValues.clear();
        Spectrum sp;
        sp.ordinate = kAbs;
        sp.instrument = m_session->kind();
        sp.time = now();
        QStringList vals;
        for (const QJsonValue& v : rd) {
            const QJsonObject o = v.toObject();
            const double A = o.contains("A") ? o["A"].toDouble() : NAN;
            m_lastValues << A;
            sp.x << o["nm"].toDouble();
            sp.y << A;
            vals << QStringLiteral("A%1=%2").arg(nmText(o["nm"].toDouble()),
                                                 std::isfinite(A) ? QString::number(A, 'f', 4) : QStringLiteral("?"));
        }
        if (!save) return true;
        QJsonObject side = sidecarBase("reading");
        side["sample"] = name;
        side["readings"] = rd;
        if (m_lastValues.size() == 2 && std::isfinite(m_lastValues[0]) && std::isfinite(m_lastValues[1]) &&
            m_lastValues[1] != 0)
            side["ratio"] = m_lastValues[0] / m_lastValues[1];
        DataStore::Saved saved;
        if (!m_store.saveMeasurement(currentFolder(), name, sp, side, &saved, e)) return false;
        QJsonObject row = logRow("reading", saved.name, saved.name + ".csv");
        row["values"] = vals.join("; ");
        QString weak;
        for (const QJsonValue& v : rd)
            if (v.toObject()["note"].toString().startsWith("little light")) weak = "little light: uncertain; ";
        if (!weak.isEmpty()) row["note"] = weak.chopped(2);
        if (side.contains("ratio"))
            row["note"] = weak + QStringLiteral("A%1/A%2 = %3").arg(nmText(nms[0]), nmText(nms[1])).arg(side["ratio"].toDouble(), 0, 'f', 3);
        return writeLog(row, e);
    }};
    return runProcedure("read", steps, std::move(end), error);
}

// ---------------------------------------------------------------- prompts

void Workflow::setPrompt(const QString& kind, const QString& text, const QString& sample, ContinueFn onContinue) {
    m_prompt = {kind, text, sample};
    m_onContinue = std::move(onContinue);
    m_session->log()->note("waiting for the operator: " + text);
    emit changed();
}

void Workflow::clearPrompt() {
    m_prompt = {};
    m_onContinue = nullptr;
    m_onSkip = nullptr;
    emit changed();
}

static QJsonObject started(const QString& job, QJsonObject o = {}) {
    o["ok"] = true;
    o["started"] = true;
    o["job"] = job;
    return o;
}

QJsonObject Workflow::withBlank(const QString& reason, const QString& sample, bool prompt, const QString& blankName0,
                                ContinueFn then, const QString& thenText, bool skippable,
                                const QVector<double>& readNms) {
    m_blankSkipped.clear();
    m_onSkip = nullptr;
    if (reason.isEmpty()) return then();
    if (!prompt)
        return err("a blank is needed first (" + reason + "): insert the blank and run blank, or use prompt=true");
    const QString blankName = blankName0.isEmpty() ? defaultBlankName() : blankName0;
    const QString text = QStringLiteral("Blank needed (%1). Insert the blank (%2) and press Enter.").arg(reason, blankName);
    setPrompt("blank", text, blankName, [this, blankName, sample, then, thenText, readNms] {
        QString e;
        EndFn after = [this, sample, then, thenText](bool good, const QString&) {
            if (!good) {   // a series waiting for this blank does not start
                endSeriesStart();
                return;
            }
            if (m_idleAfterBlank) {   // the operator decides when to measure (Frankie/Banshee, 2026-12-02)
                m_session->log()->note("Blank done. Insert the sample and press Measure.");
                emit changed();
                return;
            }
            setPrompt("sample", thenText, sample, then);
        };
        const bool r = readNms.isEmpty() ? startBlank(blankName, after, &e) : startReadBlank(readNms, blankName, after, &e);
        if (!r) endSeriesStart();
        return r ? started("blank") : err(e);
    });
    if (skippable)   // a blank is best practice, not a requirement: the operator may scan without one
        m_onSkip = [this, reason, then] {
            m_blankSkipped = reason;
            m_session->log()->note("scan without a blank (" + reason + ")");
            return then();
        };
    return ok({{"waiting", "blank"}, {"prompt", text}, {"reason", reason}, {"skippable", skippable}});
}

QJsonObject Workflow::cmdSkipBlank() {
    if (!hasPrompt() || m_prompt.kind != "blank" || !m_onSkip) return err("nothing to skip: no blank is asked for before a scan");
    if (m_procActive) return err("busy with " + m_procName);
    ContinueFn f = std::move(m_onSkip);
    clearPrompt();
    QJsonObject out = f();
    emit changed();
    return out;
}

QJsonObject Workflow::cmdContinue(const QJsonObject& r) {
    if (!hasPrompt()) return err("nothing is waiting for the operator");
    if (m_procActive) return err("busy with " + m_procName);
    if (m_prompt.kind == "blank" && !r["blank"].toString().trimmed().isEmpty())
        m_blankOverride = r["blank"].toString().trimmed();
    ContinueFn f = std::move(m_onContinue);
    clearPrompt();
    QJsonObject out = f ? f() : ok();
    emit changed();
    return out;
}

// all: also a queue whose sample is being measured (it goes no further, and does not connect again)
QJsonObject Workflow::cmdCancel(bool all) {
    const bool had = hasPrompt();
    clearPrompt();
    if (m_queueRunning && (all || !m_procActive)) {
        m_queueRunning = false;
        for (QueueItem& q : m_queue)
            if (q.status != "done" && q.status != "skipped" && !q.status.startsWith("failed")) q.status = "waiting";
    }
    if (m_series.waitingToStart) m_series.waitingToStart = false;
    if (had && m_check.phase == "waiting") {   // the dichromate check: the solution never went in
        m_check.phase = "failed";
        m_check.error = "cancelled";
    }
    if (had && m_series.running) finishSeries("stopped: " + m_series.lastError);   // suspended, and no new blank
    emit changed();
    return ok({{"cancelled", had}});
}

// ---------------------------------------------------------------- calibration

namespace {
// Each unknown's concentration and standard error (one reading), and those of the mean of its replicates (the
// unknowns with the same name apart from the _NNN counter).
struct UnknownStat { double conc = NAN, meanConc = NAN; ConcError one, mean; int replicates = 1; QString note; };
QVector<UnknownStat> unknownStats(const Workflow::Calibration& c) {
    static const QRegularExpression counter(QStringLiteral("_\\d+$"));
    QVector<UnknownStat> out(c.unknowns.size());
    QHash<QString, QVector<int>> groups;
    for (int i = 0; i < c.unknowns.size(); ++i) groups[QString(c.unknowns[i].name).remove(counter)] << i;
    const bool ok = c.fit.ok && c.fit.slope != 0;
    for (const QVector<int>& g : groups) {
        double sum = 0;
        int m = 0;
        for (int i : g)
            if (std::isfinite(c.unknowns[i].a)) { sum += c.unknowns[i].a; ++m; }
        const double y0 = m ? sum / m : NAN;
        double ss = 0;
        for (int i : g)
            if (std::isfinite(c.unknowns[i].a)) ss += std::pow(c.unknowns[i].a - y0, 2);
        const double ownSd = m > 1 ? std::sqrt(ss / (m - 1)) : NAN;
        for (int i : g) {
            UnknownStat& u = out[i];
            const double a = c.unknowns[i].a;
            u.replicates = std::max(1, m);
            if (!ok) continue;
            u.conc = (a - c.fit.intercept) / c.fit.slope;
            u.one = concentrationError(c.fit, a, 1, NAN);
            u.note = c.note(a);
            u.meanConc = (y0 - c.fit.intercept) / c.fit.slope;
            u.mean = concentrationError(c.fit, y0, std::max(1, m), ownSd);
        }
    }
    return out;
}
}   // namespace

QString Workflow::Calibration::note(double a) const {
    double lo = INFINITY, hi = -INFINITY;
    for (const CalPoint& p : standards)
        if (p.use && std::isfinite(p.a) && std::isfinite(p.conc)) lo = std::min(lo, p.conc), hi = std::max(hi, p.conc);
    return concentrationNote(fit, a, lo, hi);
}

QJsonObject Workflow::calibJson() const {
    const Calibration& c = m_cal;
    auto pt = [&](const CalPoint& p, bool standard) {
        QJsonObject o{{"name", p.name}, {"A", num(p.a)}, {"file", p.file}, {"time", p.time.toString(Qt::ISODate)}};
        if (standard) {
            o["conc"] = num(p.conc);
            o["use"] = p.use;
            o["residual"] = num(c.fit.ok ? p.a - (c.fit.slope * p.conc + c.fit.intercept) : NAN);
        }
        return o;
    };
    QJsonArray st, un;
    for (const CalPoint& p : c.standards) st.append(pt(p, true));
    const QVector<UnknownStat> us = unknownStats(c);
    for (int i = 0; i < c.unknowns.size(); ++i) {
        QJsonObject o = pt(c.unknowns[i], false);
        o["conc"] = num(us[i].conc);
        o["conc_sd"] = num(us[i].one.se);
        o["conc_ci95"] = num(us[i].one.ci95());
        o["replicates"] = us[i].replicates;
        o["mean_conc"] = num(us[i].meanConc);
        o["mean_conc_sd"] = num(us[i].mean.se);
        o["mean_conc_ci95"] = num(us[i].mean.ci95());
        if (!us[i].note.isEmpty()) o["note"] = us[i].note;
        un.append(o);
    }
    const double sEps = absorptivity(c.fit.sSlope, c.pathCm, c.unit);
    QJsonObject fit{{"ok", c.fit.ok}, {"n", c.fit.n}, {"slope", num(c.fit.slope)}, {"intercept", num(c.fit.intercept)},
                    {"s_yx", num(c.fit.syx)}, {"s_slope", num(c.fit.sSlope)}, {"s_intercept", num(c.fit.sIntercept)},
                    {"r2", num(c.fit.r2)}, {"absorptivity", num(absorptivity(c.fit.slope, c.pathCm, c.unit))},
                    {"absorptivity_sd", num(sEps)}, {"absorptivity_ci95", num(studentT95(c.fit.n - (c.fit.throughZero ? 1 : 2)) * sEps)},
                    {"absorptivity_unit", c.unit == "mg/L" ? "L mg-1 cm-1" : "L mol-1 cm-1"}};
    return {{"nm", num(c.nm)}, {"path_cm", c.pathCm}, {"unit", c.unit}, {"through_zero", c.throughZero},
            {"by", c.scan ? "scan" : "reading"}, {"name", c.number}, {"file", c.file},
            {"standards", st}, {"unknowns", un}, {"fit", fit}};
}

static double numberIn(const QJsonValue& v) {   // a number, or text with a point or a comma; NaN for anything else
    if (!v.isString()) return v.toDouble(NAN);
    bool ok = false;
    const double d = v.toString().trimmed().replace(',', '.').toDouble(&ok);
    return ok ? d : NAN;
}

QJsonObject Workflow::cmdCalib(const QString& cmd, const QJsonObject& r) {
    Calibration& c = m_cal;
    if (cmd == "calib_status" || cmd == "calibration" || cmd == "calib") return ok({{"calibration", calibJson()}});
    if ((cmd == "calib_set" || cmd == "calib_new" || cmd == "calib_use" || cmd == "calib_remove") &&
        (m_procActive || hasPrompt()))   // never under a point being measured (or its blank asked for)
        return err("a measurement is running: change the calibration when it is done");
    if (cmd == "calib_set") {
        const bool hasPoints = !(c.standards.isEmpty() && c.unknowns.isEmpty());
        if (r.contains("by") && hasPoints && (r["by"].toString() == "scan") != c.scan)   // never two ways in one calibration
            return err(QStringLiteral("this calibration was measured by %1: start a new calibration first")
                           .arg(c.scan ? "whole spectra" : "readings"));
        const Calibration before = c;
        const double path = numberIn(r["path_cm"]);
        if (r.contains("path_cm") && !(path > 0)) return err("path_cm=<path length in cm, more than 0>");
        if (r.contains("nm")) {
            const double nm = r["nm"].isString() ? r["nm"].toString().toDouble() : r["nm"].toDouble(NAN);
            if (!std::isfinite(nm) || nm < 150 || nm > 3500) return err("nm=<wavelength in nm>");
        }
        if (r.contains("nm") && !(std::isfinite(c.nm) && std::abs(r["nm"].toDouble(r["nm"].toString().toDouble()) - c.nm) <= 1e-9)) {
            const double nm = r["nm"].isString() ? r["nm"].toString().toDouble() : r["nm"].toDouble(NAN);
            if (std::isfinite(c.nm) && !(c.standards.isEmpty() && c.unknowns.isEmpty())) {
                // spectra: every point is read again at the new wavelength; readings belong to theirs
                bool spectra = c.scan;
                for (const QVector<CalPoint>* v : {&c.standards, &c.unknowns})
                    for (const CalPoint& q : *v) spectra = spectra && !q.spectrum.isEmpty();
                if (!spectra)
                    return err("the standards were measured at " + nmText(c.nm) + " nm: start a new calibration first");
            }
            c.nm = nm;
            if (c.scan)
                for (QVector<CalPoint>* v : {&c.standards, &c.unknowns})
                    for (CalPoint& q : *v)
                        if (!q.spectrum.isEmpty()) q.a = valueAt(q.spectrum, nm);
        }
        if (r.contains("path_cm")) c.pathCm = path;
        if (r.contains("unit")) c.unit = r["unit"].toString();
        if (r.contains("through_zero")) c.throughZero = r["through_zero"].toBool();
        if (r.contains("by")) c.scan = r["by"].toString() == "scan";
        const bool same = before.nm == c.nm && before.pathCm == c.pathCm && before.unit == c.unit &&
                          before.throughZero == c.throughZero && before.scan == c.scan;
        if (same && hasPoints) return ok({{"calibration", calibJson()}});   // nothing changed: nothing written
        refitAndSaveCal();
        emit changed();
        return ok({{"calibration", calibJson()}});
    }
    if (cmd == "calib_new") {
        Calibration fresh;
        fresh.nm = c.nm;
        fresh.pathCm = c.pathCm;
        fresh.unit = c.unit;
        fresh.throughZero = c.throughZero;
        fresh.scan = c.scan;
        c = fresh;
        emit changed();
        return ok({{"calibration", calibJson()}});
    }
    if (cmd == "calib_use" || cmd == "calib_remove") {
        const bool standard = cmd == "calib_use" || r["kind"].toString("standard") == "standard";
        QVector<CalPoint>& v = standard ? c.standards : c.unknowns;
        const int i = r["index"].toInt(-1);
        if (i < 0 || i >= v.size()) return err("index= 0 to " + QString::number(v.size() - 1));
        if (cmd == "calib_use") v[i].use = r["use"].toBool(true);
        else v.remove(i);
        if (c.standards.isEmpty() && c.unknowns.isEmpty()) {   // nothing left: the next point starts a new file
            c.file.clear();
            c.number.clear();
        }
        refitAndSaveCal();
        emit changed();
        return ok({{"calibration", calibJson()}});
    }
    if (cmd == "calib_standard" || cmd == "calib_unknown") {
        if (!std::isfinite(c.nm)) return err("Set the wavelength first (calib_set nm=).");
        if (m_series.running) return err("a time series is running (series_stop first)");
        if (m_queueRunning) return err("the queue is running");
        const QString why = checkReady();
        if (!why.isEmpty()) return err(why);
        const bool standard = cmd == "calib_standard";
        const double conc = numberIn(r["conc"]);
        if (standard && (!std::isfinite(conc) || conc < 0)) return err("conc=<concentration in " + c.unit + ">");
        if (!standard && r.contains("name")) setSampleName(r["name"].toString());
        QString name = standard ? r["name"].toString() : m_sampleName;
        if (name.isEmpty())
            name = QStringLiteral("std_%1%2").arg(QString::number(conc, 'g', 6), QString(c.unit).remove('/'));
        // sim_conc=true (the GUI with the simulator): the simulated cuvette holds this standard, or an unknown in range
        return measureCalPoint(name, standard, conc, r["prompt"].toBool(true), r["blank"].toString(), r["sim_conc"].toBool(false));
    }
    return err("unknown calibration command " + cmd);
}

QJsonObject Workflow::measureCalPoint(const QString& name, bool standard, double conc, bool prompt,
                                      const QString& blankName, bool simConc) {
    const QVector<double> nms{m_cal.nm};
    auto then = [this, name, standard, conc, nms, simConc] {
        QString e;
        if (simConc && m_session->isSimulated()) {   // the simulator's cuvette holds this standard (an unknown: within the standards)
            double c = conc;
            if (!standard) {
                double hi = 0;
                for (const CalPoint& p : m_cal.standards) hi = std::max(hi, p.conc);
                c = (hi > 0 ? hi : 1.0) * (0.3 + 0.4 * QRandomGenerator::global()->generateDouble());
            }
            m_session->handle({{"cmd", "sim"}, {"key", "sample"}, {"value", true}});
            m_session->handle({{"cmd", "sim"}, {"key", "concentration"}, {"value", c}});
        }
        auto end = [this, name, standard, conc](bool good, const QString& er) {
            calPointDone(good, er, name, standard, conc);
        };
        const bool r = m_cal.scan ? startMeasure(name, "spectrum", end, &e) : startRead(nms, name, true, end, &e);
        return r ? started(standard ? "calib_standard" : "calib_unknown", {{"name", name}}) : err(e);
    };
    const QString text = QStringLiteral("Blank done. Insert %1 and press Enter.").arg(name);
    m_idleAfterBlank = true;
    return withBlank(m_cal.scan ? blankReason() : readBlankReason(nms), name, prompt, blankName, then, text, false,
                     m_cal.scan ? QVector<double>{} : nms);
}

void Workflow::calPointDone(bool good, const QString& error, const QString& name, bool standard, double conc) {
    if (!good) {
        m_lastResultError = error;
        emit changed();
        return;
    }
    CalPoint p;
    p.name = name;
    p.conc = conc;
    p.time = now();
    if (m_cal.scan && m_lastSpectrum.ordinate != kAbs) {   // E1, E2: energy is not absorbance
        m_lastResultError = QStringLiteral("this scan is not absorbance: set the ordinate to A and measure again");
        emit changed();
        return;
    }
    if (m_cal.scan) {   // the saved name (name_NNN), as in the day log
        p.a = valueAt(m_lastSpectrum, m_cal.nm);
        p.spectrum = m_lastSpectrum;   // read again if the wavelength changes
        if (!m_lastSpectrum.title.isEmpty()) p.name = m_lastSpectrum.title;
        p.file = p.name + ".csv";
    } else {
        p.a = m_lastValues.value(0, NAN);
        p.file = m_lastMeasurement["file"].toString();
        if (!m_lastMeasurement["name"].toString().isEmpty()) p.name = m_lastMeasurement["name"].toString();
    }
    (standard ? m_cal.standards : m_cal.unknowns).append(p);
    if (isSimulated()) m_cal.simulated = true;
    refitAndSaveCal();
    emit changed();
}

// Fits the standards in use and rewrites the calibration's CSV (made in the day folder with the first point).
void Workflow::refitAndSaveCal() {
    Calibration& c = m_cal;
    QVector<double> x, y;
    for (const CalPoint& p : c.standards)
        if (p.use) {
            x << p.conc;
            y << p.a;
        }
    c.fit = fitLine(x, y, c.throughZero);
    for (SampleRow& q : m_samples) concentrationFor(&q);   // the Single wavelength table follows the line
    if (c.standards.isEmpty() && c.unknowns.isEmpty()) return;
    QString e;
    if (c.file.isEmpty()) {
        DataStore::Saved saved;
        if (!m_store.reserve(currentFolder(), "calibration", "_calibration.csv", &saved, &e)) return;
        c.number = saved.name;
        c.file = saved.files.first();
        QJsonObject row = logRow("calibration", c.number, QFileInfo(c.file).fileName());
        row["note"] = QStringLiteral("A at %1 nm against concentration (%2)").arg(nmText(c.nm), c.unit);
        writeLog(row, &e);
    }
    QFile f(c.file);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    const double eps = absorptivity(c.fit.slope, c.pathCm, c.unit);
    QString t = "# LibreUVVis " LIBREUVVIS_VERSION " calibration " + c.number +
                " (Beer-Lambert: A = slope * c + intercept)\n";
    t += "# instrument: " + m_session->kind() + " (" + m_settings.nickname(m_session->kind()) +
         "), operator: " + m_settings.currentOperator() + "\n";
    if (c.simulated) t += "# SIMULATED: not a measurement\n";
    t += QStringLiteral("# wavelength_nm: %1, path_cm: %2, unit: %3, through_zero: %4, by: %5\n")
             .arg(nmText(c.nm)).arg(c.pathCm).arg(c.unit, c.throughZero ? "yes" : "no", c.scan ? "scan" : "reading");
    t += QStringLiteral("# fit: slope %1 per %2, intercept %3, R2 %4, n %5, absorptivity %6 %7\n")
             .arg(c.fit.slope, 0, 'g', 6).arg(c.unit).arg(c.fit.intercept, 0, 'g', 6).arg(c.fit.r2, 0, 'f', 5)
             .arg(c.fit.n).arg(eps, 0, 'g', 6).arg(c.unit == "mg/L" ? "L mg-1 cm-1" : "L mol-1 cm-1");
    t += QStringLiteral("# s(y/x) %1, s(slope) %2, s(intercept) %3, s(absorptivity) %4\n")
             .arg(c.fit.syx, 0, 'g', 4).arg(c.fit.sSlope, 0, 'g', 4).arg(c.fit.sIntercept, 0, 'g', 4)
             .arg(absorptivity(c.fit.sSlope, c.pathCm, c.unit), 0, 'g', 4);
    auto g = [](double v, int p) { return std::isfinite(v) ? QString::number(v, 'g', p) : QString(); };
    const QString cu = QString(c.unit).remove('/');
    t += "kind,name,conc_" + cu + ",A,used_in_fit,residual_A,conc_sd_" + cu + ",replicates,mean_conc_" + cu +
         ",mean_conc_sd_" + cu + ",time,file,ci95_conc_" + cu + ",ci95_mean_conc_" + cu + ",note\n";
    for (const CalPoint& p : c.standards)
        t += QStringLiteral("standard,%1,%2,%3,%4,%5,,,,,%6,%7,,,\n")
                 .arg(csvField(p.name), g(p.conc, 7), g(p.a, 7), p.use ? "yes" : "no",
                      g(c.fit.ok ? p.a - (c.fit.slope * p.conc + c.fit.intercept) : NAN, 4),
                      p.time.toString(Qt::ISODate), csvField(p.file));
    const QVector<UnknownStat> us = unknownStats(c);
    for (int i = 0; i < c.unknowns.size(); ++i) {
        const CalPoint& p = c.unknowns[i];
        t += QStringLiteral("unknown,%1,%2,%3,,,%4,%5,%6,%7,%8,%9")
                 .arg(csvField(p.name), g(us[i].conc, 7), g(p.a, 7), g(us[i].one.se, 3), QString::number(us[i].replicates),
                      g(us[i].meanConc, 7), g(us[i].mean.se, 3), p.time.toString(Qt::ISODate), csvField(p.file)) +
             QStringLiteral(",%1,%2,%3\n").arg(g(us[i].one.ci95(), 3), g(us[i].mean.ci95(), 3), csvField(us[i].note));
    }
    f.write(t.toUtf8());
}

// ---------------------------------------------------------------- commands

QJsonObject Workflow::cmdMeasure(const QJsonObject& r) {
    if (r.contains("name")) setSampleName(r["name"].toString());
    if (m_series.running) return err("a time series is running (series_stop first)");
    if (m_queueRunning) return err("the queue is running: continue measures its next sample");
    const QString why = checkReady();
    if (!why.isEmpty()) return err(why);
    const QString name = m_sampleName;
    auto then = [this, name] {
        QString e;
        return startMeasure(name, "spectrum", nullptr, &e) ? started("measure", {{"name", name}}) : err(e);
    };
    // the Lambda returns raw energy: A needs the blank (background), so it can't be skipped there
    const bool canSkip = makeDriver(m_session->kind())->capabilities().scanOrdinate == kAbs;
    if (r["skip_blank"].toBool() && !canSkip)
        return err("this instrument needs a blank first");
    if (r["skip_blank"].toBool()) {
        m_onSkip = nullptr;
        m_blankSkipped = blankReason();
        return then();
    }
    m_idleAfterBlank = true;
    return withBlank(blankReason(), name, r["prompt"].toBool(true), r["blank"].toString(), then,
                     QStringLiteral("Blank done. Insert %1 and press Enter.").arg(name), canSkip);
}

QJsonObject Workflow::cmdBlank(const QJsonObject& r) {
    if (m_series.running) return err("a time series is running (series_stop first)");
    const QString why = checkReady();
    if (!why.isEmpty()) return err(why);
    const QString name = r["name"].toString(r["blank"].toString());
    QVector<double> nms;   // nm=: the blank read at these wavelengths only (no scan)
    if (r["nm"].isArray()) for (const QJsonValue& v : r["nm"].toArray()) nms << v.toDouble();
    else if (r["nm"].isDouble()) nms << r["nm"].toDouble();
    else if (r.contains("nm") && !parseWavelengths(r["nm"].toString(), &nms)) return err("nm=<wavelength>[, ...]");
    auto go = [this, nms](const QString& b) {
        QString e;
        const bool ok2 = nms.isEmpty() ? startBlank(b, nullptr, &e) : startReadBlank(nms, b, nullptr, &e);
        return ok2 ? started("blank") : err(e);
    };
    if (r["prompt"].toBool(false)) {
        const QString b = name.isEmpty() ? defaultBlankName() : name;
        const QString text = QStringLiteral("New blank: insert the blank (%1) and press Enter.").arg(b);
        setPrompt("blank", text, b, [go, b] { return go(b); });
        return ok({{"waiting", "blank"}, {"prompt", text}});
    }
    return go(name);
}

QJsonObject Workflow::cmdRead(const QJsonObject& r) {
    QVector<double> nms;
    if (r["nm"].isArray()) {
        for (const QJsonValue& v : r["nm"].toArray()) nms << v.toDouble();
    } else if (r["nm"].isDouble()) {
        nms << r["nm"].toDouble();
    } else if (!parseWavelengths(r["nm"].toString(), &nms)) {
        return err("nm=260,280 (one or more wavelengths)");
    }
    if (m_series.running) return err("a time series is running (series_stop first)");
    const QString why = checkReady();
    if (!why.isEmpty()) return err(why);
    if (r.contains("name")) setSampleName(r["name"].toString());
    const QString name = m_sampleName;
    const bool save = r["save"].toBool(true);
    auto then = [this, nms, name, save] {
        QString e;
        return startRead(nms, name, save, nullptr, &e) ? started("read", {{"name", name}}) : err(e);
    };
    m_idleAfterBlank = true;
    return withBlank(readBlankReason(nms), name, r["prompt"].toBool(true), r["blank"].toString(), then,
                     QStringLiteral("Blank done. Insert %1 and press Enter.").arg(name), false, nms);
}

QJsonObject Workflow::cmdSeriesStart(const QJsonObject& r) {
    if (m_series.running) return err("a time series is already running");
    if (m_queueRunning) return err("the queue is running");
    const QString why = checkReady();
    if (!why.isEmpty()) return err(why);
    Series s;
    // every=fast (or continuous=true): each point starts as soon as the last is done
    const QString ev = r["every"].toString().trimmed().toLower();
    s.continuous = r["continuous"].toBool(false) || ev == "fast" || ev == "asap" || ev == "as fast as possible";
    double every = 0;
    if (s.continuous) every = 1;   // nominal (the schedule is not used)
    else if (r["every"].isDouble()) every = r["every"].toDouble();
    else if (!parseDuration(r["every"].toString(), &every)) return err("every=<interval>, e.g. every=30s, or every=fast");
    if (every <= 0) return err("every must be more than 0 s");
    s.schedule.everyS = every;
    s.untilStop = r["until_stop"].toBool(false) ||
                  (s.continuous && !r.contains("count") && !r.contains("for") && !r.contains("duration"));
    if (s.untilStop) {
        s.schedule.total = 1000000;   // until Stop
    } else if (r.contains("count")) {
        s.schedule.total = r["count"].isDouble() ? r["count"].toInt() : r["count"].toString().toInt();
    } else {
        const QJsonValue fv = r.contains("for") ? r["for"] : r["duration"];
        double dur = 0;
        if (fv.isDouble()) dur = fv.toDouble();
        else if (!parseDuration(fv.toString(), &dur)) return err("for=<duration> (e.g. 2h) or count=<points>");
        s.schedule.total = int(std::floor(dur / every + 1e-9));
    }
    if (s.schedule.total < 1) return err("the series needs at least one point");
    const QJsonValue wv = r["wavelengths"].isUndefined() ? r["nm"] : r["wavelengths"];
    if (wv.isArray()) {
        for (const QJsonValue& v : wv.toArray()) s.wavelengths << v.toDouble();
    } else if (wv.isDouble()) {
        s.wavelengths << wv.toDouble();
    } else if (wv.isString()) {
        parseWavelengths(wv.toString(), &s.wavelengths);
    }
    s.fullScan = r["scan"].toBool(false) || s.wavelengths.isEmpty();
    const ScanParams p = m_session->params();
    const double lo = std::min(p.startNm, p.endNm), hi = std::max(p.startNm, p.endNm);
    if (s.fullScan)   // the picked wavelengths come out of each spectrum
        for (double w : s.wavelengths)
            if (w < lo || w > hi)
                return err(QStringLiteral("%1 nm is outside the range %2–%3 nm: pick a range that covers it")
                               .arg(nmText(w), nmText(lo), nmText(hi)));
    QDateTime start;
    if (!parseStartTime(r["start"].toString(), now(), &start)) return err("start=now, start=15:30 or an ISO time");
    s.schedule.start = start;
    if (r.contains("name")) setSampleName(r["name"].toString());
    s.name = sanitizeSampleName(m_sampleName);
    s.waitingToStart = true;
    m_series = s;
    emit changed();
    const QString name = s.name;
    m_idleAfterBlank = false;   // a series starts by itself once the blank is done
    const QVector<double> readNms = s.fullScan ? QVector<double>{} : s.wavelengths;
    m_seriesBlankPending = true;   // a blank that fails now ends the waiting (withBlank)
    QJsonObject out = withBlank(s.fullScan ? blankReason() : readBlankReason(readNms), name, r["prompt"].toBool(true), r["blank"].toString(),
                     [this] {
                         m_seriesBlankPending = false;
                         if (!m_series.waitingToStart) return err("the series was cancelled");
                         beginSeries();
                         if (!m_series.running) return err(m_series.lastError);
                         return ok({{"series", seriesJson()}});
                     },
                     QStringLiteral("Blank done. Insert %1 and press Enter to start the series.").arg(name), false, readNms);
    if (!out["ok"].toBool()) endSeriesStart();   // not started (no blank, prompt=false; or the blank refused)
    return out;
}

// A series asked for that did not start (no blank: not taken, refused or failed): it waits no more, and nothing (Quit,
// the instrument menu) takes it for a running one.
void Workflow::endSeriesStart() {
    if (!m_seriesBlankPending) return;
    m_seriesBlankPending = false;
    if (!m_series.waitingToStart || m_series.running) return;
    m_series.waitingToStart = false;
    m_session->log()->note("the time series did not start: no blank");
    emit changed();
}

// A running (or waiting) series' interval and end, changed: the next point keeps its time, the ones after it follow
// the new interval; "for" counts from the series' start.
QJsonObject Workflow::cmdSeriesChange(const QJsonObject& r) {
    Series& s = m_series;
    if (!s.running && !s.waitingToStart) return err("no time series is running");
    bool cont = s.continuous;
    double every = s.schedule.everyS;
    if (r.contains("every") || r.contains("continuous")) {
        const QString ev = r["every"].toString().trimmed().toLower();
        cont = r["continuous"].toBool(false) || ev == "fast" || ev == "asap" || ev == "as fast as possible";
        if (cont) every = 1;
        else if (r["every"].isDouble()) every = r["every"].toDouble();
        else if (!parseDuration(r["every"].toString(), &every)) return err("every=<interval>, e.g. every=30s, or every=fast");
        if (every <= 0) return err("every must be more than 0 s");
    }
    const QDateTime t = now();
    QDateTime nextAt = s.continuous ? t : s.schedule.due(std::min(s.next, s.schedule.total - 1));
    if (s.waitingToStart && !s.running) nextAt = s.schedule.start;
    const QDateTime first = s.started.isValid() ? s.started : s.schedule.start;
    int total = s.schedule.total;
    bool untilStop = s.untilStop;
    if (r["until_stop"].toBool(false)) {
        untilStop = true;
        total = 1000000;
    } else if (r.contains("count")) {
        untilStop = false;
        total = r["count"].isDouble() ? r["count"].toInt() : r["count"].toString().toInt();
    } else if (r.contains("for")) {
        untilStop = false;
        double dur = 0;
        if (r["for"].isDouble()) dur = r["for"].toDouble();
        else if (!parseDuration(r["for"].toString(), &dur)) return err("for=<duration> (e.g. 2h) or count=<points>");
        const double left = nextAt.msecsTo(first.addMSecs(qint64(dur * 1000))) / 1000.0;
        total = left < 0 ? s.next : s.next + int(std::floor(left / every + 1e-9)) + 1;
    }
    if (total < 1) return err("the series needs at least one point");
    s.continuous = cont;
    s.untilStop = untilStop;
    s.schedule.everyS = every;
    s.schedule.total = std::max(total, s.next);
    s.schedule.start = nextAt.addMSecs(-qint64(std::llround(s.next * every * 1000)));
    m_session->log()->note(QStringLiteral("time series changed: %1, %2").arg(
        cont ? QStringLiteral("as fast as possible") : QStringLiteral("every %1 s").arg(every),
        untilStop ? QStringLiteral("until Stop") : QStringLiteral("%1 points").arg(s.schedule.total)));
    emit changed();
    return ok({{"series", seriesJson()}});
}

void Workflow::beginSeries() {
    Series& s = m_series;
    DataStore::Saved saved;
    QString e;
    if (!m_store.reserve(currentFolder(), s.name, "_series.csv", &saved, &e)) {
        s.lastError = e;
        s.waitingToStart = false;
        return;
    }
    s.number = saved.name;
    s.file = saved.files.first();
    if (s.schedule.start < now()) s.schedule.start = now();
    QFile f(s.file);
    if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
        QStringList cols{"time", "elapsed_s"};
        for (double w : s.wavelengths) cols << "A_" + nmText(w) + "nm";
        if (s.wavelengths.isEmpty()) cols << "lambda_max_nm" << "A_max";
        if (s.fullScan) cols << "file";
        const ScanParams p = m_session->params();
        QString head = "# LibreUVVis " LIBREUVVIS_VERSION " time series " + s.number + "\n";
        head += "# instrument: " + m_session->kind() + " (" + m_settings.nickname(m_session->kind()) + ")\n";
        head += "# operator: " + m_settings.currentOperator() + "\n";
        head += QStringLiteral("# every_s: %1, points: %2, start: %3\n")
                    .arg(s.continuous ? QStringLiteral("as fast as possible") : QString::number(s.schedule.everyS))
                    .arg(s.untilStop ? QStringLiteral("until stopped") : QString::number(s.schedule.total))
                    .arg(s.schedule.start.toString(Qt::ISODate));
        head += QStringLiteral("# mode: %1, range: %2-%3 nm\n").arg(s.fullScan ? "full scans" : "single wavelengths")
                    .arg(p.startNm).arg(p.endNm);
        head += "# blank: " + m_blank.name + " " + m_blank.time.toString(Qt::ISODate) + "\n";
        f.write((head + cols.join(',') + "\n").toUtf8());
    }
    QJsonObject side = sidecarBase("series");
    side["name"] = s.number;
    side["every_s"] = s.schedule.everyS;
    side["points_planned"] = s.schedule.total;
    side["start"] = s.schedule.start.toString(Qt::ISODate);
    QJsonArray wl;
    for (double w : s.wavelengths) wl.append(w);
    side["wavelengths"] = wl;
    side["full_scan"] = s.fullScan;
    side["continuous"] = s.continuous;
    side["until_stop"] = s.untilStop;
    QFile j(saved.base + ".json");
    if (j.open(QIODevice::WriteOnly | QIODevice::NewOnly)) j.write(QJsonDocument(side).toJson());
    QJsonObject row = logRow("series", s.number, QFileInfo(s.file).fileName());
    QStringList w;
    for (double x : s.wavelengths) w << nmText(x);
    row["note"] = QStringLiteral("%1, %2, %3")
                      .arg(s.continuous ? QStringLiteral("as fast as possible") : QStringLiteral("every %1 s").arg(s.schedule.everyS))
                      .arg(s.untilStop ? QStringLiteral("until stopped") : QStringLiteral("%1 points").arg(s.schedule.total))
                      .arg(s.fullScan ? (w.isEmpty() ? QStringLiteral("full scans") : "full scans, A at " + w.join(", ") + " nm")
                                      : "A at " + w.join(", ") + " nm");
    writeLog(row, &e);
    s.running = true;
    s.waitingToStart = false;
    s.started = now();
    m_session->setPollPaused(true);
    if (isSimulated()) {   // the simulator runs a reaction over the series: a band at 420 nm turns into one at 520 nm
        m_session->handle({{"cmd", "sim"}, {"key", "sample"}, {"value", true}});
        const double span = s.untilStop ? 900 : std::max(1, s.schedule.total - 1) * std::max(1.0, double(s.schedule.everyS));
        m_reactionTauWall = std::max(5.0, span / 3);   // wall-clock s: about 95 % turned over by the last spectrum
        m_reactionStart = s.schedule.start.isValid() && s.schedule.start > now() ? s.schedule.start : now();
        m_reactionEnd = false;
        sendReaction();
    }
    m_session->log()->note("time series " + s.number + " started: " + row["note"].toString());
    emit changed();
}

bool Workflow::appendSeriesRow(const SeriesPoint& p) {
    QFile f(m_series.file);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) return false;
    QStringList c{p.time.toString(Qt::ISODateWithMs), QString::number(p.t, 'f', 3)};
    for (double v : p.values) c << (std::isfinite(v) ? QString::number(v, 'g', 7) : QString());
    if (m_series.fullScan) c << csvField(m_lastSpectrum.title + ".csv");
    f.write((c.join(',') + "\n").toUtf8());
    return true;
}

void Workflow::seriesPointDone(int slot, bool good, const QString& e, const QVector<double>& values) {
    Series& s = m_series;
    if (good) {
        SeriesPoint p{s.schedule.start.msecsTo(now()) / 1000.0, now(), values,
                      s.fullScan ? currentFolder() + "/" + m_lastSpectrum.title + ".csv" : QString()};
        s.data.append(p);
        appendSeriesRow(p);
        ++s.points;
        s.next = slot + 1;
        s.failures = 0;
        s.lastError.clear();
        s.retryAt = {};
        emit seriesPoint();
    } else {
        ++s.failures;
        s.lastError = e;
        s.retryAt = now().addMSecs(qint64(m_retryDelayS * 1000));
        m_needReconnect = true;
        m_session->log()->note(QStringLiteral("series point %1 failed (%2); retrying").arg(slot + 1).arg(e));
    }
    if (s.running && s.next >= s.schedule.total) finishSeries("done");
    emit changed();
    // as fast as possible: the next point now, not at the next tick; a fixed interval: at its time
    if (s.running && m_timer->isActive()) {
        const qint64 in = s.continuous || !s.retryAt.isNull() ? 0 : std::max<qint64>(0, now().msecsTo(s.schedule.due(s.next)));
        if (in < m_timer->interval()) QTimer::singleShot(int(in), this, &Workflow::tick);
    }
}

double Workflow::seriesRate() const {
    const auto& d = m_series.data;
    const int n = std::min<int>(d.size(), 20);
    if (n < 2) return NAN;
    const double dt = d.last().t - d[d.size() - n].t;
    return dt > 0 ? (n - 1) / dt : NAN;
}

// the simulator's reaction for the running series, in its own (simulated) seconds, from the series' start
void Workflow::sendReaction() {
    if (m_reactionTauWall <= 0 || !isSimulated()) return;
    const double scale = m_session->simTimeScale() > 0 ? m_session->simTimeScale() : 1.0;
    const double fromWall = now().msecsTo(m_reactionStart) / 1000.0;   // negative once it has begun
    m_session->handle({{"cmd", "sim"}, {"key", "kinetics"},
                       {"value", QJsonObject{{"tau", m_reactionTauWall / scale}, {"from", fromWall / scale}}}});
}

void Workflow::endReactionIfFree() {
    if (!m_reactionEnd || m_session->isBusy()) return;
    m_reactionEnd = false;
    if (isSimulated()) m_session->handle({{"cmd", "sim"}, {"key", "kinetics"}, {"value", 0}});
}

void Workflow::finishSeries(const QString& why) {
    Series& s = m_series;
    if (!s.running && !s.waitingToStart) return;
    const bool wasRunning = s.running;
    s.running = false;
    s.waitingToStart = false;
    s.ended = now();
    if (hasPrompt()) clearPrompt();   // suspended: the blank is no longer asked for
    m_session->setPollPaused(false);
    if (m_reactionTauWall > 0) {   // the reaction ends with the series (sent once the session is free)
        m_reactionTauWall = 0;
        m_reactionEnd = true;
        endReactionIfFree();
    }
    if (wasRunning && !s.file.isEmpty()) {
        const QString side = s.file.left(s.file.size() - QStringLiteral("_series.csv").size()) + ".json";
        QFile j(side);
        if (j.open(QIODevice::ReadOnly)) {
            QJsonObject o = QJsonDocument::fromJson(j.readAll()).object();
            j.close();
            o["ended"] = s.ended.toString(Qt::ISODate);
            o["points"] = s.points;
            o["missed"] = s.missed;
            o["end_reason"] = why;
            const double rate = seriesRate();
            if (std::isfinite(rate)) o["rate_per_s"] = rate;
            if (j.open(QIODevice::WriteOnly | QIODevice::Truncate)) j.write(QJsonDocument(o).toJson());
        }
    }
    m_session->log()->note(QStringLiteral("time series %1 %2: %3 points, %4 missed").arg(s.number, why).arg(s.points).arg(s.missed));
    m_session->reportResult("series", true, {});
    emit changed();
}

QJsonObject Workflow::cmdSeriesStop() {
    if (!m_series.running && !m_series.waitingToStart) return err("no time series is running");
    if (m_series.waitingToStart) clearPrompt();
    finishSeries("stopped");
    return ok({{"series", seriesJson()}});
}

void Workflow::tryReconnect(std::function<void(bool)> after) {
    Session* s = m_session;
    QString e;
    const bool r = runProcedure("reconnect", {Step{[s] { return s->handle({{"cmd", "reconnect"}}); }, nullptr}},
                                [this, after](bool good, const QString& err2) {
                                    if (good) m_needReconnect = false;
                                    else m_session->log()->note("reconnect failed: " + err2);
                                    if (after) after(good);
                                }, &e);
    if (!r && after) after(false);
}

void Workflow::tick() {
    sendPendingInstrumentSettings();
    endReactionIfFree();
    Series& s = m_series;
    if (!s.running || m_procActive || hasPrompt() || m_session->isBusy()) return;
    const QDateTime t = now();
    if (s.retryAt.isValid() && t < s.retryAt) return;
    if (m_needReconnect || !m_session->isConnected()) {
        // the connection dropped (or the instrument stopped answering): connect again, then go on
        tryReconnect([this](bool good) {
            if (!good) {
                ++m_series.failures;
                m_series.lastError = "reconnect failed";
                m_series.retryAt = now().addMSecs(qint64(m_retryDelayS * 1000));
            } else {
                m_series.retryAt = {};
            }
            emit changed();
        });
        return;
    }
    const QVector<double> readNms = s.fullScan ? QVector<double>{} : s.wavelengths;
    if (const QString why = blankMisfits(readNms); !why.isEmpty()) {   // suspended until there is a new blank
        s.lastError = why;
        m_idleAfterBlank = false;
        withBlank(why, s.name, true, {}, [this] {
            m_series.lastError.clear();
            QFile j(QString(m_series.file).replace(QRegularExpression("(_series)?\\.csv$"), ".json"));   // its file names every blank
            if (j.open(QIODevice::ReadOnly)) {
                QJsonObject side = QJsonDocument::fromJson(j.readAll()).object();
                j.close();
                QJsonArray later = side["later_blanks"].toArray();
                later.append(QJsonObject{{"from_point", m_series.points + 1}, {"blank", m_blank.toJson(now())}});
                side["later_blanks"] = later;
                QSaveFile w(j.fileName());
                if (w.open(QIODevice::WriteOnly) && w.write(QJsonDocument(side).toJson()) > 0) w.commit();
            }
            emit changed();
            return ok({{"series", seriesJson()}});
        }, QStringLiteral("Blank done. Insert %1 and press Enter to go on with the series.").arg(s.name), false, readNms);
        m_prompt.text = "Time series suspended. " + m_prompt.text;
        m_session->log()->note("time series " + s.number + " suspended: " + why);
        emit changed();
        return;
    }
    int missed = 0;
    const int slot = s.continuous ? (t >= s.schedule.start && s.next < s.schedule.total ? s.next : -1)
                                  : s.schedule.slotNow(s.next, t, &missed);
    if (slot < 0) {
        if (s.next >= s.schedule.total) finishSeries("done");
        return;
    }
    s.missed += missed;
    s.next = slot;
    QString e;
    bool r;
    if (s.fullScan) {
        const QString nm = s.number + QStringLiteral("_t%1").arg(slot + 1, 4, 10, QChar('0'));
        r = startMeasure(nm, "series-scan", [this, slot](bool good, const QString& er) {
            QVector<double> v;
            if (good) {
                if (m_series.wavelengths.isEmpty()) {
                    double lm, am;
                    largestValue(m_lastSpectrum, &lm, &am);
                    v << lm << am;
                } else {
                    for (double w : m_series.wavelengths) v << valueAt(m_lastSpectrum, w);
                }
            }
            seriesPointDone(slot, good, er, v);
        }, &e, {{"series", s.number}, {"series_point", slot + 1}});
    } else {
        r = startRead(s.wavelengths, s.name, false, [this, slot](bool good, const QString& er) {
            seriesPointDone(slot, good, er, m_lastValues);
        }, &e);
    }
    if (!r) seriesPointDone(slot, false, e, {});
}

// ---------------------------------------------------------------- single wavelength: samples

QJsonObject Workflow::samplesJson() const {
    QJsonArray rows;
    for (int i = 0; i < m_samples.size(); ++i) {
        const SampleRow& q = m_samples[i];
        QJsonObject o{{"index", i + 1}, {"name", q.name}, {"A", num(q.a)}, {"sd", num(q.sd)}, {"n", q.n},
                      {"seconds", num(q.seconds)}, {"nm", num(q.nm)}, {"time", q.time.toString(Qt::ISODate)},
                      {"file", q.file}, {"blank", q.blank}};
        if (std::isfinite(q.conc)) {
            o["conc"] = q.conc;
            o["conc_se"] = num(q.concSe);
            o["conc_ci95"] = num(q.concCi95);
            if (!q.concNote.isEmpty()) o["conc_note"] = q.concNote;
            o["unit"] = m_cal.unit;
        }
        rows.append(o);
    }
    return {{"rows", rows}, {"file", m_samplesFile}};
}

void Workflow::concentrationFor(SampleRow* q) const {
    q->conc = q->concSe = q->concCi95 = NAN;
    q->concNote.clear();
    const LineFit& f = m_cal.fit;
    if (!f.ok || !std::isfinite(q->a) || !std::isfinite(m_cal.nm) || std::abs(m_cal.nm - q->nm) > 0.05 || f.slope == 0) return;
    q->conc = (q->a - (f.throughZero ? 0.0 : f.intercept)) / f.slope;
    const ConcError e = concentrationErrorOfMean(f, q->a, q->sd, q->n);
    q->concSe = e.se;
    q->concCi95 = e.ci95();
    q->concNote = m_cal.note(q->a);
}

bool Workflow::writeSamplesCsv(const QString& path, QString* error) const {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = "cannot write " + path;
        return false;
    }
    bool conc = false, sim = false;
    for (const SampleRow& q : m_samples)   // (a concentration from simulated standards, e.g. an opened calibration, too)
        conc = conc || std::isfinite(q.conc), sim = sim || q.simulated || (std::isfinite(q.conc) && m_cal.simulated);
    QString t = "# LibreUVVis " LIBREUVVIS_VERSION " single wavelength samples\n";
    t += "# instrument: " + m_session->kind() + "\n# operator: " + m_settings.currentOperator() + "\n";
    if (sim) t += "# SIMULATED: not a measurement\n";   // (from the rows: also when written while not connected)
    QStringList cols{"sample", "A", "SD", "n", "time", "wavelength_nm", "blank", "read_s"};
    if (conc) cols << "conc_" + m_cal.unit << "conc_SE_" + m_cal.unit << "CI95_conc_" + m_cal.unit << "note";
    t += cols.join(',') + "\n";
    auto n = [](double v, int d) { return std::isfinite(v) ? QString::number(v, 'f', d) : QString(); };
    for (const SampleRow& q : m_samples) {
        QStringList c{csvField(q.name), n(q.a, 5), n(q.sd, 5), QString::number(q.n), q.time.toString(Qt::ISODate), nmText(q.nm),
                      csvField(q.blank), n(q.seconds, 1)};
        if (conc) c << (std::isfinite(q.conc) ? QString::number(q.conc, 'g', 6) : QString())
                    << (std::isfinite(q.concSe) ? QString::number(q.concSe, 'g', 3) : QString())
                    << (std::isfinite(q.concCi95) ? QString::number(q.concCi95, 'g', 3) : QString()) << csvField(q.concNote);
        t += c.join(',') + "\n";
    }
    f.write(t.toUtf8());
    return true;
}

bool Workflow::startSampleRead(double nm, double seconds, const QString& name0, int replace, EndFn end, QString* error) {
    QString why = checkReady();
    if (why.isEmpty() && !(why = blankMisfits({nm})).isEmpty()) why = "a new blank is needed: " + why;
    if (!why.isEmpty()) {
        if (error) *error = why;
        return false;
    }
    Session* s = m_session;
    QList<Step> steps = simSample(true);
    // a repeat keeps the row's name; its file is <row name>_repeat_NNN
    const QString name = replace >= 0 ? sanitizeSampleName(m_samples[replace].name + "_repeat") : sanitizeSampleName(name0);
    const bool bare = !m_blankSkipped.isEmpty();
    const QString id = bare || !m_blank.valid ? QString() : m_blank.id;
    steps << Step{[s, nm, seconds, bare, id] { return s->handle({{"cmd", "read_at"}, {"nm", nm}, {"for_s", seconds}, {"no_baseline", bare}, {"blank_id", id}}); },
                  [this, nm, seconds, name, replace](QString* e) {
        const QJsonArray rd = m_session->readings();
        QVector<double> a;
        for (const QJsonValue& v : rd)
            if (v.toObject().contains("A")) a << v.toObject()["A"].toDouble();
        if (a.isEmpty()) {
            *e = "no absorbance: no light, or no blank at this wavelength";
            return false;
        }
        double mean = 0;
        for (double x : a) mean += x;
        mean /= a.size();
        double ss = 0;
        for (double x : a) ss += (x - mean) * (x - mean);
        const double sd = a.size() > 1 ? std::sqrt(ss / (a.size() - 1)) : NAN;
        Spectrum sp;
        sp.ordinate = kAbs;
        sp.instrument = m_session->kind();
        sp.time = now();
        sp.x << nm;
        sp.y << mean;
        QJsonObject side = sidecarBase("reading");
        side["sample"] = name;
        side["readings"] = rd;
        side["mean_A"] = mean;
        side["sd_A"] = num(sd);
        side["n"] = a.size();
        side["read_s"] = seconds;
        DataStore::Saved saved;
        if (!m_store.saveMeasurement(currentFolder(), name, sp, side, &saved, e)) return false;
        SampleRow row;
        row.name = replace >= 0 ? m_samples[replace].name : saved.name;
        row.file = saved.name + ".csv";
        row.blank = blankUsed() ? m_blank.name : QString();
        row.nm = nm;
        row.a = mean;
        row.sd = sd;
        row.n = a.size();
        row.seconds = seconds;
        row.time = now();
        row.simulated = isSimulated();
        concentrationFor(&row);
        if (replace >= 0 && replace < m_samples.size()) m_samples[replace] = row;
        else m_samples.append(row);
        m_lastValues = {mean};
        if (m_samplesFile.isEmpty()) {
            DataStore::Saved run;
            if (!m_store.reserve(currentFolder(), "samples", ".csv", &run, e)) return false;
            m_samplesFile = run.files.first();
        }
        if (!writeSamplesCsv(m_samplesFile, e)) return false;
        QJsonObject log = logRow("reading", saved.name, saved.name + ".csv");
        QString weak;
        for (const QJsonValue& v : rd)
            if (v.toObject()["note"].toString().startsWith("little light")) weak = "little light: uncertain; ";
        if (!weak.isEmpty()) log["note"] = weak.chopped(2);
        log["values"] = QStringLiteral("A%1=%2").arg(nmText(nm), QString::number(mean, 'f', 4));
        log["note"] = weak + QStringLiteral("mean of %1 readings over %2 s, SD %3%4").arg(a.size()).arg(seconds)
                          .arg(std::isfinite(sd) ? QString::number(sd, 'f', 4) : QStringLiteral("–"))
                          .arg(replace >= 0 ? "; repeat of " + row.name : QString());
        return writeLog(log, e);
    }};
    return runProcedure("read", steps, std::move(end), error);
}

QJsonObject Workflow::cmdSampleRead(const QJsonObject& r) {
    if (m_series.running) return err("a time series is running (series_stop first)");
    if (m_queueRunning) return err("the queue is running");
    const QString why = checkReady();
    if (!why.isEmpty()) return err(why);
    const double nm = r["nm"].toDouble(NAN);
    if (!std::isfinite(nm)) return err("nm=<wavelength>");
    const double seconds = std::clamp(r["seconds"].toDouble(3), 1.0, 60.0);
    const int replace = r.contains("repeat") ? r["repeat"].toInt() - 1 : -1;
    if (r.contains("repeat") && (replace < 0 || replace >= m_samples.size())) return err("repeat=<row number>");
    if (r.contains("name")) setSampleName(r["name"].toString());
    const QString name = m_sampleName;
    auto then = [this, nm, seconds, name, replace] {
        QString e;
        return startSampleRead(nm, seconds, name, replace, nullptr, &e) ? started("read", {{"name", name}}) : err(e);
    };
    m_idleAfterBlank = true;
    return withBlank(readBlankReason({nm}), name, r["prompt"].toBool(true), r["blank"].toString(), then,
                     QStringLiteral("Blank done. Insert %1 and press Enter.").arg(name), false, {nm});
}

QJsonObject Workflow::cmdSamples(const QString& cmd, const QJsonObject& r) {
    if (cmd == "samples" || cmd == "samples_status") return ok({{"samples", samplesJson()}});
    if (cmd == "samples_delete") {
        const int i = r["index"].toInt() - 1;
        if (i < 0 || i >= m_samples.size()) return err("index=<row number>");
        if (m_procActive) return err("busy with " + m_procName);
        m_samples.remove(i);
        QString e;
        if (!m_samplesFile.isEmpty() && !writeSamplesCsv(m_samplesFile, &e)) return err(e);
        emit changed();
        return ok({{"samples", samplesJson()}});
    }
    if (cmd == "samples_new" || cmd == "samples_clear") {   // a new table and file; the old file stays
        if (m_procActive) return err("busy with " + m_procName);
        m_samples.clear();
        m_samplesFile.clear();
        emit changed();
        return ok({{"samples", samplesJson()}});
    }
    if (cmd == "samples_export") {
        const QString path = r["path"].toString();
        if (path.isEmpty()) return err("path=<file.csv>");
        QString e;
        return writeSamplesCsv(path, &e) ? ok({{"path", path}}) : err(e);
    }
    return err("samples, samples_delete index=, samples_new, samples_export path=");
}

// ---------------------------------------------------------------- queue

QJsonObject Workflow::cmdQueueSet(const QJsonObject& r) {
    if (m_queueRunning) return err("the queue is running (cancel first)");
    QStringList names;
    if (r["names"].isArray()) {
        for (const QJsonValue& v : r["names"].toArray()) names << v.toString();
    } else {
        QString t = r.contains("text") ? r["text"].toString() : r["names"].toString();
        names = t.split(QRegularExpression(QStringLiteral("[\\r\\n\\t;,]+")));
    }
    // a sample keeps its status (done, its file) if its name at that place is unchanged, unless fresh=true
    const QVector<QueueItem> old = m_queue;
    const bool fresh = r["fresh"].toBool(false);
    m_queue.clear();
    for (const QString& n : names)
        if (!n.trimmed().isEmpty()) {
            QueueItem q;
            q.name = n.trimmed();
            const int i = m_queue.size();
            if (!fresh && i < old.size() && old[i].name == q.name) q = old[i];
            m_queue.append(q);
        }
    m_queueIndex = -1;
    emit changed();
    return ok({{"queue", queueJson()}});
}

QJsonObject Workflow::cmdQueueRun(const QJsonObject& r) {
    if (m_queue.isEmpty()) return err("the queue is empty (queue_set names=...)");
    if (m_queueRunning) return err("the queue is already running");
    if (m_series.running) return err("a time series is running");
    const QString why = checkReady();
    if (!why.isEmpty()) return err(why);
    m_blankSkipped.clear();
    m_queueNms.clear();
    if (r.contains("nm") && !parseWavelengths(r["nm"].toVariant().toString(), &m_queueNms))
        return err("nm: a wavelength in nm, e.g. 520");
    m_queueIndex = 0;
    while (m_queueIndex < m_queue.size() && (m_queue[m_queueIndex].status == "done" || m_queue[m_queueIndex].status == "skipped"))
        ++m_queueIndex;
    if (m_queueIndex >= m_queue.size()) return err("every sample in the queue is done (queue_set for a new list)");
    m_queueRunning = true;
    promptQueueItem();
    return ok({{"queue", queueJson()}, {"prompt", state()["prompt"]}});
}

void Workflow::promptQueueItem() {
    if (!m_queueRunning) return;
    if (m_queueIndex >= m_queue.size()) {
        m_queueRunning = false;
        clearPrompt();
        m_session->log()->note("queue finished");
        emit changed();
        return;
    }
    const int i = m_queueIndex;
    const QString name = m_queue[i].name;
    const QVector<double> nms = m_queueNms;
    const QString reason = nms.isEmpty() ? blankReason() : readBlankReason(nms);
    if (!reason.isEmpty()) {
        const QString b = defaultBlankName();
        if (!m_queue[i].status.startsWith("failed")) m_queue[i].status = "waiting";
        setPrompt("blank", QStringLiteral("Blank needed (%1). Insert the blank (%2) and press Enter.").arg(reason, b), b,
                  [this, b, nms] {
                      QString e;
                      EndFn after = [this](bool, const QString& er) {
                          if (!er.isEmpty()) m_lastResultError = er;
                          promptQueueItem();
                      };
                      const bool r = nms.isEmpty() ? startBlank(b, after, &e) : startReadBlank(nms, b, after, &e);
                      if (!r) promptQueueItem();
                      return r ? started("blank") : err(e);
                  });
        return;
    }
    const bool failed = m_queue[i].status.startsWith("failed");
    if (!failed) m_queue[i].status = "insert";
    const QString text = failed ? QStringLiteral("Measuring %1 failed (%2). Check the cuvette and press Enter to try again.")
                                      .arg(name, m_queue[i].error)
                                : QStringLiteral("Insert the cuvette with %1 and press Enter.").arg(name);
    setPrompt("queue", text, name, [this, i, name, nms] {
        if (const QString why = blankMisfits(nms); !why.isEmpty()) {   // changed since: the blank first
            promptQueueItem();
            return ok({{"waiting", "blank"}, {"reason", why}, {"prompt", m_prompt.text}});
        }
        m_queue[i].status = "measuring";
        QString e;
        EndFn end = [this, i](bool good, const QString& er) {
            if (!m_queueRunning) {   // cancelled meanwhile
                m_queue[i].status = good ? "done" : "waiting";
                if (good) m_queue[i].file = m_lastMeasurement["name"].toString();
                emit changed();
                return;
            }
            if (good) {
                m_queue[i].status = "done";
                m_queue[i].file = m_lastMeasurement["name"].toString();
                m_queue[i].error.clear();
                ++m_queueIndex;
                promptQueueItem();
            } else {
                m_queue[i].status = "failed: " + er;
                m_queue[i].error = er;
                // the connection may have dropped: connect again, then ask for the same sample
                tryReconnect([this](bool) { promptQueueItem(); });
            }
        };
        const bool r = m_queueNms.isEmpty() ? startMeasure(name, "spectrum", end, &e) : startRead(m_queueNms, name, true, end, &e);
        if (!r) {
            m_queue[i].status = "failed: " + e;
            m_queue[i].error = e;
            if (!m_session->isConnected()) tryReconnect([this](bool) { promptQueueItem(); });
            else promptQueueItem();
            return err(e);
        }
        emit changed();
        return started("measure", {{"name", name}});
    });
}

// ---------------------------------------------------------------- settings, log, export

QJsonObject Workflow::cmdPreset(const QJsonObject& r) {
    const QString id = r["name"].toString(r["preset"].toString()).toLower();
    QJsonObject set{{"cmd", "set"}};
    if (id == "custom") {
        for (const char* k : {"start", "end", "step", "slit", "integration", "speed", "ordinate"})
            if (r.contains(k)) set[k] = r[k];
    } else {
        bool found = false;
        for (const Preset& p : rangePresets()) {
            if (p.id != id) continue;
            if (!p.enabled) return err(p.tooltip);
            // %R (sphere) needs the integrating sphere: refused while the instrument names another module
            if (id == "sphere" && m_session->state()["connected"].toBool()
                && m_session->state()["identity"].toObject()["module"].toString() != "sphere")
                return err("%R needs the integrating sphere; the instrument has another detector module fitted.");
            if (id == "sphere" && m_session->kind() != "lambda750") return err("%R (sphere): Lambda 750 only.");
            set["start"] = p.startNm;
            set["end"] = p.endNm;
            // GBC 920: a step belongs to a speed, and a preset does not change the speed
            if (m_session->kind() != "gbc920") set["step"] = p.stepNm;
            if (!p.ordinate.isEmpty()) set["ordinate"] = p.ordinate;
            found = true;
        }
        if (!found) return err("name=vis|uvvis|custom");
    }
    QJsonObject resp = m_session->handle(set);
    if (!resp["ok"].toBool()) return resp;
    resp["preset"] = presetFor(m_session->params());
    resp["blank_needed"] = !blankReason().isEmpty();
    emit changed();
    return resp;
}

QJsonObject Workflow::cmdOperator(const QJsonObject& r) {
    const QString name = r["name"].toString(r["operator"].toString()).trimmed();
    if (name.isEmpty()) return ok({{"operator", m_settings.currentOperator()}, {"folder", currentFolder()}});
    if (name != m_settings.currentOperator()) {   // another operator: the open table and calibration are not theirs
        if (m_procActive || hasPrompt()) return err("busy: finish or stop the measurement first");
        m_samples.clear();
        m_samplesFile.clear();
        m_cal = Calibration{};
        m_realWork.samples.clear();   // (the queue's names stay, as they do outside the simulator)
        m_realWork.samplesFile.clear();
        m_realWork.cal = Calibration{};
    }
    m_settings.setCurrentOperator(name);
    emit changed();
    return ok({{"operator", name}, {"folder", currentFolder()}});
}

QJsonObject Workflow::cmdSettings(const QJsonObject& r) {
    if (r.contains("data_root")) {
        m_settings.setDataRoot(r["data_root"].toString());
        m_store.setRoot(r["data_root"].toString());
    }
    if (r.contains("blank_max_age_min")) m_settings.setBlankMaxAgeMin(r["blank_max_age_min"].toInt());
    if (r.contains("autozero_each")) m_settings.setAutoZeroEach(r["autozero_each"].toBool());
    if (r.contains("sign_in")) m_settings.setSignInEnabled(r["sign_in"].toBool());
    if (r.contains("auto_signout_min")) m_settings.setAutoSignOutMin(r["auto_signout_min"].toInt());
    if (r["operators"].isArray()) {
        QStringList v;
        for (const QJsonValue& x : r["operators"].toArray()) v << x.toString();
        m_settings.setOperators(v);
    }
    if (r.contains("vwr_key_ini")) {   // VWR UV-3100PC: the key file of the vendor installation
        m_settings.setValue("vwr/key_ini", r["vwr_key_ini"].toString());
        vwr::setKeyFile(m_settings.value("vwr/key_ini").toString());
    }
    for (const QString& k : driverKinds())
        if (r.contains("nickname_" + k)) m_settings.setNickname(k, r["nickname_" + k].toString());
    emit changed();
    QJsonObject s = m_settings.toJson();
    s["data_root"] = m_store.root();
    return ok({{"settings", s}});
}

QJsonObject Workflow::cmdLogToday(const QJsonObject& r) {
    QDate d = now().date();
    if (r.contains("date")) d = QDate::fromString(r["date"].toString(), Qt::ISODate);
    if (!d.isValid()) return err("date=yyyy-mm-dd");
    const bool all = r["all"].toBool(false);
    const QString op = r["operator"].toString(all ? QString() : m_settings.currentOperator());
    QJsonArray a;
    for (const QJsonObject& o : m_store.dayLog(d, op)) a.append(o);
    return ok({{"date", d.toString(Qt::ISODate)}, {"operator", all ? QStringLiteral("all") : op}, {"entries", a}});
}

QJsonObject Workflow::cmdExportDay(const QJsonObject& r) {
    QDate d = now().date();
    if (r.contains("date")) d = QDate::fromString(r["date"].toString(), Qt::ISODate);
    if (!d.isValid()) return err("date=yyyy-mm-dd");
    const QString op = r["operator"].toString(m_settings.currentOperator());
    QString path, e;
    int cols = 0;
    if (!m_store.exportDay(d, op, &path, &cols, &e)) return err(e);
    return ok({{"path", path}, {"spectra", cols}});
}

}  // namespace uvvis

namespace uvvis {

// ======================================================================= methods

// the modes' set-up (gui/...): everything except the program's own state (window, theme, ports, last choices)
static bool isModeKey(const QString& key) {
    static const QStringList own = {"gui/theme", "gui/approved_ports", "gui/last_instrument", "gui/last_choice",
                                    "gui/last_port", "gui/mode_panel_hidden", "gui/traffic_log"};
    return key.startsWith("gui/") && !own.contains(key);
}

QString Workflow::methodsDir() const {
    const QString op = m_settings.currentOperator();
    if (m_settings.signInEnabled()) return m_store.userFolder(op) + "/methods";
    return m_store.root() + "/methods-" + operatorFolderName(op);
}

QString Workflow::sharedMethodsDir() const { return m_store.root() + "/methods"; }

QJsonObject Workflow::methodSettings() const {
    const QJsonObject st = m_session->state();
    QString k = m_session->kind();
    if (k.isEmpty()) k = m_settings.value("gui/last_instrument", "lambda750").toString();
    QJsonObject inst;   // every instrument setting: as loaded, else as sent, else the default
    if (auto d = makeDriver(k)) {
        const QJsonObject sent = st["instrument_settings"].toObject();
        for (const QJsonValue& v : d->capabilities().settings) {
            const QString key = v.toObject()["key"].toString();
            inst[key] = m_pendingInst.contains(key) ? m_pendingInst[key] : sent.contains(key) ? sent[key] : v.toObject()["default"];
        }
    }
    QJsonObject mode;
    for (const QString& key : m_settings.keys("gui"))
        if (isModeKey(key)) mode[key.mid(4)] = QJsonValue::fromVariant(m_settings.value(key));
    return {{"instrument", k}, {"params", m_session->params().toJson()}, {"instrument_settings", inst}, {"mode", mode}};
}

bool Workflow::resume(const QJsonObject& state, QString* error) {
    if (!applyMethodSettings(state["settings"].toObject(), error)) return false;
    m_method = state["method"].toObject();
    emit changed();
    return true;
}

bool Workflow::applyMethodSettings(const QJsonObject& s, QString* error) {
    if (m_procActive || m_session->isBusy()) {
        if (error) *error = "busy" + (m_procName.isEmpty() ? QString() : " with " + m_procName);
        return false;
    }
    // scan parameters: the defaults (null = the instrument's default), then the method's
    QJsonObject set{{"cmd", "set"}, {"start", 800}, {"end", 400}, {"step", QJsonValue()}, {"slit", QJsonValue()},
                    {"integration", QJsonValue()}, {"speed", QJsonValue()}, {"ordinate", QJsonValue()}, {"sample_cell", 0}, {"blank_cell", 0},
                    {"fit", true}};
    const QJsonObject p = s["params"].toObject();
    for (auto it = p.begin(); it != p.end(); ++it) set[it.key()] = it.value();
    QJsonObject r = m_session->handle(set);
    if (!r["ok"].toBool()) {
        if (error) *error = r["error"].toString();
        return false;
    }
    // instrument settings: the defaults, then the method's; only those that differ from what was sent go out (a
    // default is not forced on an instrument this session has not set)
    m_pendingInst = {};
    const QString target = normalizeKind(m_session->kind().isEmpty() ? s["instrument"].toString() : m_session->kind());
    m_pendingInstKind = target;
    if (auto d = makeDriver(target)) {
        const QJsonObject sent = m_session->state()["instrument_settings"].toObject();
        // a method saved on another instrument: its instrument settings don't apply here
        const QString from = normalizeKind(s["instrument"].toString());
        const QJsonObject want = from.isEmpty() || from == target ? s["instrument_settings"].toObject() : QJsonObject();
        for (const QJsonValue& v : d->capabilities().settings) {
            const QString key = v.toObject()["key"].toString();
            const QJsonValue def = v.toObject()["default"];
            const QJsonValue x = want.contains(key) ? want[key] : def;
            if (sent.contains(key) ? sent[key] != x : x != def) m_pendingInst[key] = x;
        }
    }
    // the modes' set-up: as new, then the method's
    const QJsonObject mode = s["mode"].toObject();
    for (const QString& key : m_settings.keys("gui"))
        if (isModeKey(key) && !mode.contains(key.mid(4))) m_settings.remove(key);
    for (auto it = mode.begin(); it != mode.end(); ++it) m_settings.setValue("gui/" + it.key(), it.value().toVariant());
    sendPendingInstrumentSettings();
    emit changed();
    return true;
}

void Workflow::sendPendingInstrumentSettings() {
    if (m_pendingInst.isEmpty() || !m_session->isConnected() || m_session->isActive()) return;
    if (normalizeKind(m_session->kind()) != m_pendingInstKind) {   // staged for another instrument
        m_session->log()->note("method instrument settings dropped: they were for another instrument");
        m_pendingInst = {};
        return;
    }
    QJsonObject r = m_pendingInst;
    r["cmd"] = "instrument";
    m_pendingInst = {};
    const QJsonObject out = m_session->handle(r);
    if (!out["ok"].toBool()) m_session->log()->note("method: instrument settings not sent: " + out["error"].toString());
}

QJsonObject Workflow::cmdMethod(const QString& cmd, const QJsonObject& r) {
    auto list = [](const QVector<Method>& v) {
        QJsonArray a;
        for (const Method& m : v) a.append(QJsonObject{{"name", m.name}, {"note", m.note}, {"path", m.path}, {"shared", m.shared}});
        return a;
    };
    if (cmd == "methods")
        return ok({{"mine", list(listMethods(methodsDir(), false))}, {"shared", list(listMethods(sharedMethodsDir(), true))},
                   {"dir", methodsDir()}, {"shared_dir", sharedMethodsDir()}, {"loaded", m_method}});
    if (cmd == "method_defaults" || (cmd == "method_load" && r["name"].toString().compare("defaults", Qt::CaseInsensitive) == 0 &&
                                     !r.contains("path"))) {
        QString e;
        if (!applyMethodSettings({}, &e)) return err(e);
        m_method = {{"name", "Defaults"}, {"defaults", true}};
        return ok({{"method", m_method}, {"pending_instrument_settings", m_pendingInst}});
    }
    if (cmd == "method_load") {
        QString path = r["path"].toString();
        if (path.isEmpty() && !r["name"].toString().isEmpty()) {
            const QString f = methodFileName(r["name"].toString());
            path = QFileInfo::exists(methodsDir() + "/" + f) ? methodsDir() + "/" + f : sharedMethodsDir() + "/" + f;
        }
        Method m;
        QString e;
        if (!readMethod(path, &m, &e) || !applyMethodSettings(m.settings, &e)) return err(e);
        m_method = {{"name", m.name}, {"path", m.path}, {"shared", QFileInfo(m.path).absolutePath() == QFileInfo(sharedMethodsDir()).absoluteFilePath()}};
        return ok({{"method", m_method}, {"pending_instrument_settings", m_pendingInst}});
    }
    // method_save: name, note, shared (false: the user's own), path (a file anywhere), replace
    Method m;
    m.name = r["name"].toString().trimmed();
    m.note = r["note"].toString();
    m.savedBy = m_settings.currentOperator();
    m.settings = methodSettings();
    const QString path = r.contains("path") ? r["path"].toString()
                                            : (r["shared"].toBool() ? sharedMethodsDir() : methodsDir()) + "/" + methodFileName(m.name);
    if (QFileInfo::exists(path) && !r["replace"].toBool()) return err("a method with this name exists: " + path);
    QString e;
    if (!saveMethod(path, m, &e)) return err(e);
    m_method = {{"name", m.name}, {"path", QFileInfo(path).absoluteFilePath()}, {"shared", r["shared"].toBool()}};
    emit changed();
    return ok({{"path", QFileInfo(path).absoluteFilePath()}, {"method", m_method}});
}

// ---------------------------------------------------------------- opening saved files

namespace {
double num(const QString& t) {
    bool ok = false;
    const double v = t.toDouble(&ok);
    return ok ? v : NAN;
}
// a file named in a table: as written (a full path), else next to the table, else in its day's folder
QString besideTable(const QString& table, const QString& file, const QDateTime& when = {}) {
    if (file.isEmpty() || QFileInfo(file).isAbsolute()) return file;
    const QString here = QFileInfo(table).absolutePath() + "/" + file;
    if (!when.isValid()) return here;
    const QString day = QFileInfo(table).absolutePath() + "/../" + when.date().toString("yyyy-MM-dd") + "/" + file;
    return QFileInfo::exists(day) ? QFileInfo(day).absoluteFilePath() : here;   // the day it was measured first
}
}  // namespace

bool Workflow::openSamples(const QString& path, QString* error) {
    if (m_procActive || hasPrompt() || m_session->isActive() || m_queueRunning || m_series.running || m_series.waitingToStart) {
        if (error) *error = "a measurement is running: open it when it is done";
        return false;
    }
    OwnCsv t;
    if (!readOwnCsv(path, &t, error)) return false;
    auto col = [&t](const QString& n) { return int(t.columns.indexOf(n)); };
    int cConc = -1, cSe = -1;
    for (int k = 0; k < t.columns.size(); ++k) {
        if (t.columns[k].startsWith("conc_SE_")) cSe = k;
        else if (t.columns[k].startsWith("conc_")) cConc = k;
    }
    bool sim = false;   // a simulated table stays marked when it is written again
    for (const QString& h : t.header) sim = sim || h.startsWith("SIMULATED");
    QVector<SampleRow> rows;
    for (const QStringList& r : t.rows) {
        SampleRow q;
        q.simulated = sim;
        q.name = r.value(col("sample"));
        q.a = num(r.value(col("A")));
        q.sd = num(r.value(col("SD")));
        q.n = r.value(col("n")).toInt();
        q.time = QDateTime::fromString(r.value(col("time")), Qt::ISODate);
        q.nm = num(r.value(col("wavelength_nm")));
        q.blank = r.value(col("blank"));
        q.seconds = num(r.value(col("read_s")));
        if (cConc >= 0) q.conc = num(r.value(cConc));
        if (cSe >= 0) q.concSe = num(r.value(cSe));
        for (int k = 0; k < t.columns.size(); ++k)
            if (t.columns[k].startsWith("CI95_conc_")) q.concCi95 = num(r.value(k));
        q.concNote = r.value(col("note"));
        if (!q.name.isEmpty()) rows << q;
    }
    if (rows.isEmpty()) {
        if (error) *error = "no samples in " + QFileInfo(path).fileName();
        return false;
    }
    // the unit is in the column names; concentrations follow the calibration in use, if there is one
    QString unit;
    if (cConc >= 0) unit = t.columns[cConc].mid(5);
    if (!unit.isEmpty() && m_cal.standards.isEmpty()) m_cal.unit = unit;
    if (!unit.isEmpty() && unit != m_cal.unit)   // shown in the calibration's unit: worked out again (or left out)
        for (SampleRow& q : rows) concentrationFor(&q);
    m_samples = rows;
    m_samplesFile.clear();   // the opened file is kept as it is: new rows make a new table in today's folder
    m_session->log()->note("samples table opened from " + QFileInfo(path).fileName());
    emit changed();
    return true;
}

bool Workflow::openCalibration(const QString& path, QString* error) {
    if (m_procActive || hasPrompt() || m_session->isActive() || m_queueRunning || m_series.running || m_series.waitingToStart) {
        if (error) *error = "a measurement is running: open it when it is done";
        return false;
    }
    OwnCsv t;
    if (!readOwnCsv(path, &t, error)) return false;
    Calibration c;
    // its name is shown; the opened file is kept as it is: a change makes a new calibration file in today's folder
    c.number = QFileInfo(path).completeBaseName().remove(QRegularExpression("_calibration$"));
    c.nm = num(t.value("wavelength_nm"));
    c.pathCm = std::isfinite(num(t.value("path_cm"))) ? num(t.value("path_cm")) : 1.0;
    if (!t.value("unit").isEmpty()) c.unit = t.value("unit");
    c.throughZero = t.value("through_zero") == "yes";
    c.scan = t.value("by") == "scan";
    for (const QString& h : t.header) c.simulated = c.simulated || h.startsWith("SIMULATED");
    auto col = [&t](const QString& n) { return int(t.columns.indexOf(n)); };
    int cConc = -1;
    for (int k = 0; k < t.columns.size(); ++k)
        if (t.columns[k].startsWith("conc_") && !t.columns[k].startsWith("conc_sd_")) {
            cConc = k;
            break;
        }
    for (const QStringList& r : t.rows) {
        CalPoint p;
        const QString kind = r.value(col("kind"));
        p.name = r.value(col("name"));
        p.a = num(r.value(col("A")));
        p.time = QDateTime::fromString(r.value(col("time")), Qt::ISODate);
        p.file = besideTable(path, r.value(col("file")), p.time);
        if (!p.file.isEmpty() && QFileInfo::exists(p.file)) readSpectrumFile(p.file, &p.spectrum, nullptr);
        if (kind == "standard") {
            p.conc = num(r.value(cConc));
            p.use = r.value(col("used_in_fit")) != "no";
            c.standards << p;
        } else if (kind == "unknown") {
            c.unknowns << p;
        }
    }
    if (c.standards.isEmpty() && c.unknowns.isEmpty()) {
        if (error) *error = "no standards in " + QFileInfo(path).fileName();
        return false;
    }
    QVector<double> x, y;
    for (const CalPoint& p : c.standards)
        if (p.use) x << p.conc, y << p.a;
    c.fit = fitLine(x, y, c.throughZero);   // not written back: the file is as it was
    m_cal = c;
    for (SampleRow& q : m_samples) concentrationFor(&q);
    m_session->log()->note("opened the calibration " + QFileInfo(path).fileName());
    emit changed();
    return true;
}

}  // namespace uvvis

