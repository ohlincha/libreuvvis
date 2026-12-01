#include "core/recording.h"

#include "core/driver.h"
#include "core/lambda.h"
#include "core/shimadzu.h"
#include "core/trafficlog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace uvvis {

bool readRecording(const QString& path0, QVector<RecordedChunk>* out, QString* error, bool swap) {
    QString path = path0;
    if (QFileInfo(path).isDir()) path = QDir(path).filePath("events.jsonl");
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "can't open " + path + ": " + f.errorString();
        return false;
    }
    // which tap line is the PC?
    QString pcLine = "a";
    QFile sj(QFileInfo(path).dir().filePath("session.json"));
    if (sj.open(QIODevice::ReadOnly)) {
        const QJsonObject s = QJsonDocument::fromJson(sj.readAll()).object();
        for (const QJsonValue& src : s["sources"].toArray()) {
            const QJsonObject names = src.toObject()["names"].toObject();
            if (names["b"].toString().compare("PC", Qt::CaseInsensitive) == 0) pcLine = "b";
        }
    }
    QVector<RecordedChunk> v;
    while (!f.atEnd()) {
        const QJsonObject e = QJsonDocument::fromJson(f.readLine()).object();
        if (e["kind"].toString() != "data" || !e.contains("hex")) continue;
        if (e["dry_run"].toBool()) continue;
        const QString dir = e["dir"].toString();
        RecordedChunk c;
        c.t = e["t"].toDouble();
        c.bytes = QByteArray::fromHex(e["hex"].toString().toLatin1());
        c.fromPc = (dir == "out") || (dir == pcLine);
        if (dir != "out" && dir != "in" && dir != "a" && dir != "b") continue;
        if (swap) c.fromPc = !c.fromPc;
        v.append(c);
    }
    std::stable_sort(v.begin(), v.end(), [](const RecordedChunk& a, const RecordedChunk& b) { return a.t < b.t; });
    *out = v;
    return true;
}

// Command form for the census: numbers replaced by N (Lambda), hex wavelengths by WL (UV-2101PC).
static QString lambdaForm(const QByteArray& l) {
    QString s = QString::fromLatin1(l);
    s.replace(QRegularExpression(R"(-?\d+\.\d+)"), "N");
    s.replace(QRegularExpression(R"(\s(\d+)$)"), " N");
    return s;
}

static QJsonObject analyzeLambda(const QVector<RecordedChunk>& chunks, QVector<Spectrum>* scans) {
    struct Line { double t; bool pc; QByteArray text; };
    QVector<Line> lines;
    QByteArray buf[2];
    for (const auto& c : chunks) {
        const int k = c.fromPc ? 1 : 0;
        buf[k] += c.bytes;
        int nl;
        while ((nl = buf[k].indexOf('\n')) >= 0) {
            QByteArray l = buf[k].left(nl);
            if (l.endsWith('\r')) l.chop(1);
            lines.append({c.t, bool(k), l});
            buf[k].remove(0, nl + 1);
        }
    }
    std::stable_sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.t < b.t; });
    QMap<QString, QPair<int, bool>> census;
    QMap<QString, QString> refusedExample;
    int pcLines = 0, inLines = 0, errors = 0;
    QMap<int, int> errorCodes;
    double sta = NAN, end = NAN, step = NAN;
    QByteArray lastQuery;
    Spectrum cur;
    bool inScan = false;
    QJsonArray phases;
    QString lastPhase;
    auto closeScan = [&](const QString& why) {
        if (!inScan) return;
        inScan = false;
        cur.meta["ended"] = why;
        const int n = lambda::pointCount(sta, end, step);
        cur.meta["expected_points"] = n;
        for (int i = 0; i < cur.y.size(); ++i) cur.x.append(sta - i * step);
        if (scans) scans->append(cur);
    };
    for (const Line& l : lines) {
        if (l.pc) {
            ++pcLines;
            QString why;
            const bool allowed = lambda::checkLine(l.text, &why);
            auto& e = census[lambdaForm(l.text)];
            e.first++;
            e.second = allowed;
            if (!allowed) refusedExample[lambdaForm(l.text)] = why;
            lastQuery = l.text;
            if (l.text.startsWith("REG:SCAN:STA ")) sta = l.text.mid(13).trimmed().toDouble();
            if (l.text.startsWith("REG:SCAN:END ")) end = l.text.mid(13).trimmed().toDouble();
            if (l.text.startsWith("REG:SCAN:INT ")) step = l.text.mid(13).trimmed().toDouble();
            if (l.text == "REG:SCAN:RUN") {
                closeScan("next scan");
                inScan = true;
                cur = Spectrum();
                cur.instrument = "lambda750";
                cur.ordinate = kRaw;
                cur.meta["start_nm"] = sta;
                cur.meta["end_nm"] = end;
                cur.meta["step_nm"] = step;
                cur.meta["t"] = l.t;
            }
            continue;
        }
        ++inLines;
        lambda::ErrorLine er;
        if (lambda::parseError(l.text, &er)) {
            ++errors;
            errorCodes[er.code]++;
            if (er.code == 111) closeScan("manual stop");
        }
        if (lastQuery == "SYST:STAT?") {
            QString ph, act;
            if (lambda::parseStatus(l.text, &ph, &act) && ph != lastPhase) {
                phases.append(ph);
                lastPhase = ph;
            }
        }
        if (inScan && lastQuery == "REG:SCAN:DATA?") {
            QVector<double> v;
            bool eod = false;
            if (lambda::parseData(l.text, &v, &eod) && !eod) {
                cur.y += v;
                if (cur.y.size() >= lambda::pointCount(sta, end, step)) closeScan("complete");
            }
        }
    }
    closeScan("recording ended");
    QJsonArray cmds;
    for (auto it = census.begin(); it != census.end(); ++it) {
        QJsonObject o{{"form", it.key()}, {"count", it.value().first}, {"libreuvvis_may_send", it.value().second}};
        if (refusedExample.contains(it.key())) o["refused_because"] = refusedExample[it.key()];
        cmds.append(o);
    }
    QJsonObject ec;
    for (auto it = errorCodes.begin(); it != errorCodes.end(); ++it) ec[QString::number(it.key())] = it.value();
    return {{"pc_lines", pcLines}, {"instrument_lines", inLines}, {"error_lines", errors}, {"error_codes", ec},
            {"status_phases", phases}, {"pc_commands", cmds}};
}

static QJsonObject analyzeShimadzu(const QVector<RecordedChunk>& chunks, QVector<Spectrum>* scans) {
    using namespace shimadzu;
    Parser p[2];
    int frames[2] = {0, 0}, bad[2] = {0, 0}, acks[2] = {0, 0}, enq[2] = {0, 0}, eot[2] = {0, 0}, esc = 0;
    QMap<QString, QPair<int, bool>> census;
    QMap<QString, QString> refusedWhy;
    QMap<QString, int> answers;
    QByteArray lastCmd;
    QByteArray lastV;      // the last ordinate command (V1 %T/%R, V2 Abs, V3 Energy)
    double scale = 1.0;    // wire/65536 -> A, or *100 for %T and Energy
    Spectrum cur;
    bool inScan = false;
    double start = NAN, end = NAN;
    auto closeScan = [&]() {
        if (!inScan) return;
        inScan = false;
        const int n = cur.y.size();
        const double step = cur.meta["step_nm"].toDouble(0);   // from the L command's interval digit
        for (int i = 0; i < n; ++i) cur.x.append(step > 0 ? start - step * i : n > 1 ? start + (end - start) * i / (n - 1) : start);
        if (scans) scans->append(cur);
    };
    for (const auto& c : chunks) {
        const int k = c.fromPc ? 1 : 0;
        for (const Token& t : p[k].feed(c.bytes)) {
            switch (t.type) {
            case Token::Ack: acks[k]++; break;
            case Token::Enq: enq[k]++; break;
            case Token::Esc: esc++; break;
            case Token::Nak: break;
            case Token::Eot:
                eot[k]++;
                if (!c.fromPc) closeScan();
                break;
            case Token::BadFrame: bad[k]++; break;
            case Token::Frame: {
                frames[k]++;
                if (c.fromPc) {
                    QString why;
                    const bool allowed = checkPayload(t.payload, &why);
                    QString form = QString::fromLatin1(t.payload);
                    auto& e = census[form];
                    e.first++;
                    e.second = allowed;
                    if (!allowed) refusedWhy[form] = why;
                    lastCmd = t.payload;
                    if (t.payload == "V1" || t.payload == "V2" || t.payload == "V3") lastV = t.payload;
                    if (t.payload.startsWith('L') && t.payload.size() == 10) {
                        closeScan();
                        inScan = true;
                        parseWavelengthHex(t.payload.mid(1, 4), &start);
                        parseWavelengthHex(t.payload.mid(5, 4), &end);
                        cur = Spectrum();
                        cur.instrument = "uv2101pc";
                        // the ordinate follows the last V<n> before the scan: V1 %T (also %R: the same command),
                        // V2 Abs, V3 Energy; %T and Energy values are wire/65536*100 (as the vendor's files)
                        cur.ordinate = lastV == "V1" ? kPercentT : lastV == "V3" ? QStringLiteral("energy") : kAbs;
                        if (lastV == "V1") cur.meta["note"] = "%T or %R (the instrument gets V1 for both)";
                        scale = lastV == "V2" || lastV.isEmpty() ? 1.0 : 100.0;
                        cur.meta["start_nm"] = start;
                        cur.meta["end_nm"] = end;
                        cur.meta["step_nm"] = intervals().value(t.payload[9] - '1', 0.0);
                        cur.meta["t"] = c.t;
                    }
                } else {
                    QString key = QString::fromLatin1(t.payload.left(1));
                    answers[key]++;
                    qint32 v;
                    if (inScan && t.payload.startsWith('L') && parseSigned24(t.payload.mid(1), &v))
                        cur.y.append(toAbsorbance(v) * scale);
                }
                break;
            }
            }
        }
    }
    closeScan();
    QJsonArray cmds;
    for (auto it = census.begin(); it != census.end(); ++it) {
        QJsonObject o{{"payload", it.key()}, {"count", it.value().first}, {"libreuvvis_may_send", it.value().second}};
        if (refusedWhy.contains(it.key())) o["refused_because"] = refusedWhy[it.key()];
        cmds.append(o);
    }
    QJsonObject ans;
    for (auto it = answers.begin(); it != answers.end(); ++it) ans[it.key()] = it.value();
    return {{"pc", QJsonObject{{"frames", frames[1]}, {"bad_checksum", bad[1]}, {"ack", acks[1]}, {"enq", enq[1]},
                               {"eot", eot[1]}, {"esc", esc}}},
            {"instrument", QJsonObject{{"frames", frames[0]}, {"bad_checksum", bad[0]}, {"ack", acks[0]},
                                       {"enq", enq[0]}, {"eot", eot[0]}}},
            {"pc_commands", cmds}, {"instrument_answers_by_letter", ans}};
}

QJsonObject analyzeRecording(const QString& kind, const QVector<RecordedChunk>& chunks, QVector<Spectrum>* scans) {
    QVector<Spectrum> s;
    QJsonObject o = normalizeKind(kind) == "uv2101pc" ? analyzeShimadzu(chunks, &s) : analyzeLambda(chunks, &s);
    QJsonArray a;
    for (const Spectrum& sp : s) {
        QJsonObject j = sp.toJson(false);
        a.append(j);
    }
    o["scans"] = a;
    o["chunks"] = chunks.size();
    if (scans) *scans = s;
    return o;
}

}  // namespace uvvis
