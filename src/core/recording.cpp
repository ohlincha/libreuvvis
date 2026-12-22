#include "core/recording.h"

#include "core/driver.h"
#include "core/gbc920.h"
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
#include <deque>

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

// GBC 920: every scan command gives one spectrum (a long scan has several parts), as absorbance above the last reading
// of 80 data frames at 800 nm; a baseline kept in the PC does not show on the wire.
static QJsonObject analyzeGbc920(const QVector<RecordedChunk>& chunks, QVector<Spectrum>* scans) {
    using namespace gbc920;
    struct Transfer { int n, code, pos, high; double t; QVector<Data> data; };
    RequestParser out;
    Parser in;
    std::deque<Transfer> open;
    QMap<QString, int> commands, answers;
    int pos = 0, asked = 0, came = 0, extra = 0, doorOpen = 0, framesOut = 0, framesIn = 0;
    double a0 = 0;
    int unfinished = 0, idle = 0;   // idle: status replies at rest since the last data
    bool stopped = false;
    const auto absorbance = [](const QVector<Data>& d, int from, int n) {
        double s = 0, r = 0;
        for (int i = from; i < from + n; ++i) {
            s += d[i].sample - kDark;
            r += d[i].reference - kDark;
        }
        return s > 0 && r > 0 ? -std::log10(s / r) : NAN;
    };
    const auto finish = [&](const Transfer& t) {
        if (!t.code) {
            const double a = t.n == kZeroFrames && t.pos == position(kZeroNm) ? absorbance(t.data, 0, t.n) : NAN;
            if (std::isfinite(a)) a0 = a;
            return;
        }
        // 48 nm/min: 8 data frames per point if the range starts 3 units above the present position, else 6
        const Interval* iv = findInterval(t.code, t.code == 0x30 && t.high - t.pos == 3 ? 0.08 : NAN);
        if (!iv || iv->frames > t.n) return;
        Spectrum s;
        s.instrument = "gbc920";
        s.ordinate = kAbs;
        for (int i = 0; (i + 1) * iv->frames <= t.n; ++i) {
            s.x.append(wavelength(t.pos) - i * iv->nm);
            s.y.append(absorbance(t.data, i * iv->frames, iv->frames) - a0);
        }
        s.meta = QJsonObject{{"start_nm", s.x.first()}, {"end_nm", s.x.last()}, {"step_nm", iv->nominal},
                             {"t", t.t}, {"a0", a0}};
        if (scans) scans->append(s);
    };
    for (const auto& c : chunks) {
        if (c.fromPc) {
            for (const QByteArray& f : out.feed(c.bytes)) {
                ++framesOut;
                commands[QString::fromLatin1(f.mid(1, 1).toHex() + " " + f.mid(3, 1).toHex())]++;
                const auto word = [&f](int i) { return quint8(f[i]) | (quint8(f[i + 1]) << 8); };
                if (f[1] != char(0x20)) continue;
                if (f[3] == 0x02) stopped = true;   // ends the running transfer and empties the queue
                if (f[3] == 0x05 && f.size() == 6) pos = word(4);
                const bool read = f[3] == 0x08 && f.size() == 6, scan = f[3] == 0x07 && f.size() == 12;
                if (!read && !scan) continue;
                Transfer t{read ? word(4) : word(10), read ? 0 : word(8), pos, read ? 0 : word(6), c.t, {}};
                if (stopped) {   // what did not come before does not come any more
                    unfinished += int(open.size());
                    open.clear();
                }
                stopped = false;
                asked += t.n;
                if (t.n) open.push_back(t);
            }
            continue;
        }
        for (const QByteArray& f : in.feed(c.bytes)) {
            ++framesIn;
            answers[QString(QLatin1Char(f[1]))]++;
            Status st;
            Data d;
            if (parseStatus(f, &st)) {
                doorOpen += st.door;
                idle = st.idle() ? idle + 1 : 0;
                if (idle >= 2 && !open.empty() && !open.front().data.isEmpty()) {   // at rest: the missing data do not come
                    ++unfinished;
                    open.pop_front();
                }
            }
            if (!parseData(f, &d)) continue;
            ++came;
            idle = 0;
            if (open.empty()) {
                ++extra;
                continue;
            }
            open.front().data.append(d);
            if (open.front().data.size() < open.front().n) continue;
            finish(open.front());
            open.pop_front();
        }
    }
    QJsonObject cmds, ans;
    for (auto it = commands.begin(); it != commands.end(); ++it) cmds[it.key()] = it.value();
    for (auto it = answers.begin(); it != answers.end(); ++it) ans[it.key()] = it.value();
    return {{"pc", QJsonObject{{"frames", framesOut}, {"bytes_left_out", out.skipped()}}},
            {"from_instrument", QJsonObject{{"frames", framesIn}, {"bytes_left_out", in.skipped()}}},
            {"pc_commands", cmds}, {"instrument_answers_by_letter", ans}, {"data_asked", asked}, {"data_came", came},
            {"data_not_asked_for", extra}, {"unfinished_transfers", unfinished + int(open.size())},
            {"status_with_door_open", doorOpen}};
}

QJsonObject analyzeRecording(const QString& kind, const QVector<RecordedChunk>& chunks, QVector<Spectrum>* scans) {
    QVector<Spectrum> s;
    QJsonObject o = normalizeKind(kind) == "uv2101pc" ? analyzeShimadzu(chunks, &s)
                  : normalizeKind(kind) == "gbc920" ? analyzeGbc920(chunks, &s) : analyzeLambda(chunks, &s);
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
