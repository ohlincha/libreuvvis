// VWR UV-3100PC: framing, table, allowlist, and the driver against the simulator. Synthetic table and key texts only.
#include "core/session.h"
#include "core/trafficlog.h"
#include "core/vwr.h"
#include "core/vwrlink.h"

#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <thread>

using namespace uvvis;
using namespace uvvis::vwr;

struct Rig {
    TrafficLog log;
    VwrSimulator* sim;
    std::unique_ptr<SimTransport> io;
    VwrDriver d;
    QString e;
    std::atomic_bool stop{false}, cancel{false};
    explicit Rig(double scale = 0.01) {
        auto s = std::make_unique<VwrSimulator>();
        sim = s.get();
        sim->setTimeScale(scale);
        io = std::make_unique<SimTransport>(std::move(s), false);
        io->setLog(&log);
        io->open(nullptr);
        d.setTransport(io.get());
        d.setCancel(&cancel);
    }
    bool connect() {
        QJsonObject id;
        return d.connectInstrument(&id, &e);
    }
    // the commands the simulator received
    QList<int> sent() const {
        QList<int> c;
        for (const Frame& f : sim->commands()) c << f.cmd;
        return c;
    }
};

// A port that gives back what was written (a loopback, or an adapter that echoes), in pieces of `piece` bytes.
struct LoopTransport : Transport {
    QByteArray buf;
    int piece = 7;
    bool fail = false;   // the write reports a failure (the bytes went out all the same)
    bool open(QString*) override { return true; }
    void close() override {}
    bool isOpen() const override { return true; }
    QString describe() const override { return QStringLiteral("loopback"); }
    bool writeRaw(const QByteArray& b) override {
        buf += b;
        return !fail;
    }
    QByteArray readRaw(int) override {
        const QByteArray b = buf.left(piece);
        buf.remove(0, b.size());
        return b;
    }
};

// A port whose adapter sends garbage after the first chunk (as SerialTransport's check reports it).
struct GarbageTransport : Transport {
    int reads = 0;
    bool open(QString*) override { return true; }
    void close() override {}
    bool isOpen() const override { return true; }
    QString describe() const override { return QStringLiteral("faulty adapter"); }
    bool writeRaw(const QByteArray&) override { return false; }
    QByteArray readRaw(int) override {
        if (++reads == 2) m_fault = QStringLiteral("The USB-serial adapter is sending garbage.");
        return reads <= 2 ? QByteArray(8, '\0') : QByteArray();
    }
};

#ifdef Q_OS_LINUX
// LibreUVVisCLI simulate: the VWR simulator behind a pseudo-terminal (a real port for the session); controls on its input.
struct PtySim {
    QProcess p;
    QString port;
    PtySim() {
        // (not much faster than real time: a port carries 3840 bytes/s, more counts as an adapter sending garbage)
        p.start(CLI_PATH, {"simulate", "--instrument", "vwr", "--time-scale", "0.5"});
        while (!p.canReadLine() && p.waitForReadyRead(5000)) {}
        if (p.canReadLine()) port = QJsonDocument::fromJson(p.readLine()).object()["port"].toString();
    }
    ~PtySim() {
        p.kill();
        p.waitForFinished();
    }
    bool option(const QString& key, const QJsonValue& v) {
        p.write(QJsonDocument(QJsonObject{{"key", key}, {"value", v}}).toJson(QJsonDocument::Compact) + "\n");
        while (!p.canReadLine() && p.waitForReadyRead(5000)) {}
        if (!p.canReadLine()) return false;
        return QJsonDocument::fromJson(p.readLine()).object()["ok"].toBool();
    }
};
#endif

static Table generatedInvolution() {   // random pairs swapped
    Table t{};
    QVector<int> v(256);
    for (int i = 0; i < 256; ++i) v[i] = i;
    std::mt19937 rng(7);
    std::shuffle(v.begin(), v.end(), rng);
    for (int i = 0; i < 256; i += 2) {
        t[v[i]] = quint8(v[i + 1]);
        t[v[i + 1]] = quint8(v[i]);
    }
    return t;
}

class TestVwr : public QObject {
    Q_OBJECT
private slots:
    void framing() {
        QCOMPARE(frame(kFromPc, 0x05).toHex(' '), QByteArray("fe 01 05 00 04"));
        QCOMPARE(frame(kFromPc, 0x17, u32(3400)).toHex(' '), QByteArray("fe 01 17 04 00 00 0d 48 6f"));
        const Table t = generatedInvolution();
        QVERIFY(isInvolution(t));
        QVERIFY(isInvolution(simulatorTable()));
        const QByteArray f = frame(kFromInstrument, 0x22, QByteArray(10, 'x'));
        QCOMPARE(code(code(f, t), t), f);
        Parser p(t, kFromInstrument, instrumentCodes());
        const auto got = p.feed(code(f, t));
        QCOMPARE(got.size(), 1);
        QCOMPARE(int(got[0].cmd), 0x22);
        QCOMPARE(got[0].data, QByteArray(10, 'x'));
        // in pieces
        Parser q(t, kFromInstrument, instrumentCodes());
        const QByteArray w = code(f + frame(kFromInstrument, 0xFF, "\x17"), t);
        QCOMPARE(q.feed(w.left(3)).size(), 0);
        QCOMPARE(q.feed(w.mid(3)).size(), 2);
    }

    void parserRejects() {
        const Table t = simulatorTable();
        Parser p(t, kFromInstrument, instrumentCodes());
        QByteArray bad = frame(kFromInstrument, 0x22, QByteArray(8, 'a'));
        bad[bad.size() - 1] = char(bad[bad.size() - 1] ^ 1);                 // sum
        QByteArray other = frame(kFromPc, 0x22, QByteArray(8, 'a'));           // address
        QByteArray unknown = frame(kFromInstrument, 0x77);                      // code
        QByteArray good = frame(kFromInstrument, 0x38);
        const auto got = p.feed(code(QByteArray("\x01\x02") + bad + other + unknown + good, t));
        QCOMPARE(got.size(), 1);
        QCOMPARE(int(got[0].cmd), 0x38);
        QVERIFY(p.skipped() > 0);
    }

    void readings() {
        Reading r;
        float s = 5000;
        quint32 bits;
        std::memcpy(&bits, &s, 4);
        QVERIFY(parseReading(u32(bits) + u16(50000) + QByteArray(2, '\0') + u16(4500), &r));
        QCOMPARE(r.nm, 450.0);
        QVERIFY(std::abs(r.absorbance() - 1.0) < 1e-6);
        QVERIFY(!parseReading(QByteArray(9, '\0'), &r));
        Reading z;
        z.s = 0;   // T = 0 -> factor 1 -> not 5; S outside 1..55000 counts as 1
        z.r = 100;
        QVERIFY(std::abs(z.absorbance() - 2.0) < 1e-9);
    }

    void allowlist() {
        QString why;
        QVERIFY(checkCommand(QByteArray(1, char(0x05)), &why));
        QVERIFY(checkCommand(QByteArray(1, char(0x09)) + QByteArray(31, 'k'), &why));
        QVERIFY(!checkCommand(QByteArray(1, char(0x09)) + QByteArray(5, 'k'), &why));
        QVERIFY(checkCommand(QByteArray(1, char(0x17)) + u32(3400), &why));
        QVERIFY(!checkCommand(QByteArray(1, char(0x17)) + u32(1500), &why));
        QVERIFY(checkCommand(QByteArray(1, char(0x30)) + u32(4000) + u32(3500) + u16(10) + u16(10) + QByteArray(1, char(5)), &why));
        QVERIFY(!checkCommand(QByteArray(1, char(0x30)) + u32(4000) + u32(3500) + u16(10) + u16(20) + QByteArray(1, char(5)), &why));
        QVERIFY(!checkCommand(QByteArray(1, char(0x30)) + u32(3500) + u32(4000) + u16(10) + u16(10) + QByteArray(1, char(5)), &why));
        QVERIFY(checkCommand(QByteArray(1, char(0xF2)), &why));
        for (int c : {0x02, 0x13, 0x29, 0x2B, 0x2D, 0x1B, 0x15, 0x80, 0x81, 0x82, 0x83, 0xF1, 0x03, 0x19, 0x21, 0x36})
            QVERIFY2(!checkCommand(QByteArray(1, char(c)), &why), qPrintable(QString::number(c, 16)));
        QVERIFY(!checkCommand(QByteArray(1, char(0x11)) + QByteArray("\x02\x01", 2), &why));
    }

    void builtInTable() {
        QVERIFY(isInvolution(instrumentTable()));
        QVERIFY(isKnownTable(instrumentTable()));
        QVERIFY(!isKnownTable(simulatorTable()));
        QVERIFY(!isKnownTable(generatedInvolution()));
        // with the key file required, a missing one stops the connect before anything is sent
        QTemporaryDir dir;
        Rig r;
        r.d.setRequireVendorFiles(true);
        r.d.setKeyFile(dir.path() + "/missing.ini");
        QVERIFY(!r.connect());
        QVERIFY2(r.e.contains("cannot be read"), qPrintable(r.e));
        QVERIFY(r.sim->received().isEmpty());
    }

    // The key entries with their serial numbers, the instrument numbers and the entry chosen. Synthetic serials.
    void numbersAndEntries() {
        QTemporaryDir dir;
        QFile f(dir.path() + "/key.ini");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("[Instrument]\r\nIndex=0\r\nNum =3\r\n"
                "[Instrument 1]\r\nSN1=XYZ0000001\r\nSN2=ab12\r\nSN3=cd34\r\nPASS1=FIRSTKEY01\r\nPASS2=FIRST002\r\nPASS3=FIRS03\r\n"
                "[Instrument 2]\r\nSN1=XYZ0000002\r\nSN2=ab12\r\nSN3=cd34\r\nPASS1=OTHERKEY01\r\nPASS2=OTHER002\r\nPASS3=OTHE03\r\n"
                "[Instrument 3]\r\nSN1=XYZ0000003\r\nSN2=ab12\r\nSN3=cd34\r\nPASS1=THIRDKEY01\r\nPASS2=THIRD002\r\nPASS3=THIR03\r\n");
        f.close();
        QVector<KeyEntry> entries;
        int index = -1;
        QString e;
        QVERIFY2(keyEntries(f.fileName(), &entries, &index, &e), qPrintable(e));
        QCOMPARE(entries.size(), 3);
        QCOMPARE(index, 1);
        QCOMPARE(entries[1].entry, 2);
        QCOMPARE(entries[1].serial, QStringLiteral("XYZ0000002"));
        QStringList t;
        QVERIFY(readKeyTexts(f.fileName(), 2, &t, &e));
        QCOMPARE(t.value(0), QStringLiteral("OTHERKEY01"));
        QVERIFY(!readKeyTexts(f.fileName(), 7, &t, &e));
        QVERIFY(e.contains("no entry 7"));

        setNumbersFile(dir.path() + "/vwr-instruments.ini");
        QVERIFY(instrumentNumbers().isEmpty());
        auto choices = instrumentChoices(entries);
        QCOMPARE(choices.size(), 3);
        QCOMPARE(choices[0].label, QStringLiteral("XYZ0000001"));   // no numbers yet: the serials, by entry
        QVERIFY(setInstrumentNumber(5, "xyz 0000 003", &e));        // spaces and case do not matter
        QVERIFY(setInstrumentNumber(2, "XYZ0000002", &e));
        QCOMPARE(numberOf("XYZ0000003"), 5);
        choices = instrumentChoices(entries);
        QCOMPARE(choices[0].label, QStringLiteral("Instrument 2  —  XYZ0000002"));   // numbered first, by number
        QCOMPARE(choices[1].number, 5);
        QCOMPARE(choices[1].entry, 3);
        QCOMPARE(choices[2].label, QStringLiteral("XYZ0000001"));
        QVERIFY(setInstrumentNumber(2, "XYZ0000001", &e));   // number 2 moves to another serial
        QCOMPARE(numberOf("XYZ0000002"), 0);
        QCOMPARE(numberOf("XYZ0000001"), 2);
        QVERIFY(!setInstrumentNumber(3, "", &e));
        QCOMPARE(entryForNumber(5, f.fileName(), &e), 3);
        QCOMPARE(entryForNumber(9, f.fileName(), &e), 0);
        QVERIFY(e.contains("not known"));
        rememberEntry("/dev/ttyUSB0", 3);
        QCOMPARE(rememberedEntry("/dev/ttyUSB0"), 3);
        QCOMPARE(rememberedEntry("COM4"), 0);
        QCOMPARE(numberOf("XYZ0000003"), 5);   // the ports do not disturb the numbers

        // the driver uses the chosen entry, not the file's Index, and says which instrument it was
        Rig r;
        r.d.setKeyFile(f.fileName());
        r.d.setKeyEntry(3);
        r.sim->setOption("key_texts", QJsonArray{"THIRDKEY01", "THIRD002", "THIR03"}, nullptr);
        QJsonObject id;
        QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
        QCOMPARE(id["key_entry"].toInt(), 3);
        QCOMPARE(id["serial"].toString(), QStringLiteral("XYZ0000003"));
        QCOMPARE(id["instrument_number"].toInt(), 5);
        Rig w;   // the wrong instrument chosen: one link, refused, and the message names the choice
        w.d.setKeyFile(f.fileName());
        w.d.setKeyEntry(2);
        w.sim->setOption("key_texts", QJsonArray{"THIRDKEY01", "THIRD002", "THIR03"}, nullptr);
        QVERIFY(!w.connect());
        QVERIFY2(w.e.contains("refused the PC link (09 00)") && w.e.contains("Selected: XYZ0000002.") &&
                     w.e.contains("switch both units off") && !w.e.contains(f.fileName()), qPrintable(w.e));
        QCOMPARE(w.sent().count(0x09), 1);

        // the session: vwr_number, and the list for the connect dialog
        setKeyFile(f.fileName());
        Session s;
        const QJsonObject list = s.handle({{"cmd", "vwr_instruments"}, {"port", "/dev/ttyUSB0"}});
        QVERIFY(list["ok"].toBool());
        QCOMPARE(list["instruments"].toArray().size(), 3);
        QCOMPARE(list["last_entry"].toInt(), 3);
        // the simulator: no key file, no serial number of a real instrument
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"vwr_number", 5}, {"time_scale", 0.01}})["ok"].toBool());
        for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
        QVERIFY(!s.isBusy());
        QVERIFY2(s.isConnected(), qPrintable(s.state()["last_error"].toString()));
        QVERIFY(!s.state()["identity"].toObject().contains("serial"));
        s.handle({{"cmd", "disconnect"}});
        for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
        // a real port: the number and the serial number checked before anything is kept (the last connect stays)
        const QString none = dir.path() + "/no-such-port";
        QJsonObject a = s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", none}, {"vwr_number", 9}, {"yes", true}});
        QVERIFY(!a["ok"].toBool());
        QVERIFY2(a["error"].toString().contains("not known"), qPrintable(a["error"].toString()));
        a = s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", none}, {"vwr_number", 5}, {"vwr_serial", "XYZ0000009"},
                      {"yes", true}});
        QVERIFY(!a["ok"].toBool());
        QVERIFY2(a["error"].toString().contains("not the serial number of instrument 5"), qPrintable(a["error"].toString()));
        QVERIFY(s.handle({{"cmd", "reconnect"}})["ok"].toBool());
        for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
        QVERIFY2(s.isConnected() && s.state()["simulated"].toBool(), qPrintable(s.state()["last_error"].toString()));
        s.handle({{"cmd", "disconnect"}});
        for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
        // the serial given is compared as the driver compares it (letters and digits, any case)
        a = s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", none}, {"vwr_number", 5}, {"vwr_serial", "xyz-0000003"},
                      {"yes", true}});
        QVERIFY2(!a["error"].toString().contains("not the serial number"), qPrintable(a["error"].toString()));
        QVERIFY(s.waitIdle(30000));
        QVERIFY(s.handle({{"cmd", "vwr_number"}, {"number", 0}, {"serial", "XYZ0000003"}})["ok"].toBool());
        QCOMPARE(numberOf("XYZ0000003"), 0);
        setKeyFile(QString());
        setNumbersFile(QString());
    }

    // No key file set: the one in the vendor program's folder is found and used (stored), by the session too. A
    // temporary folder stands in for Program Files; made-up entries only.
    void keyFileFound() {
        QTemporaryDir root;
        qputenv("LIBREUVVIS_VWR_SEARCH_ROOT", root.path().toUtf8());
        setKeyFile(QString());
        QString stored;
        int tag = 0;
        struct Cleanup {   // also when a check fails half-way: no store left pointing at this stack
            int* tag;
            ~Cleanup() {
                clearKeyFileStore(tag);
                setKeyFile(QString());
                qunsetenv("LIBREUVVIS_VWR_SEARCH_ROOT");
            }
        } cleanup{&tag};
        setKeyFileStore(&tag, [&stored](const QString& p) { stored = p; });
        QVERIFY(findKeyFile().isEmpty());
        QVERIFY(usableKeyIni().isEmpty());
        Session s;
        QJsonObject list = s.handle({{"cmd", "vwr_instruments"}});
        QVERIFY(!list["ok"].toBool());
        QVERIFY2(list["error"].toString().contains("none found"), qPrintable(list["error"].toString()));
        const auto write = [](const QString& dir, const QByteArray& serial) {
            QDir().mkpath(dir);
            QFile f(dir + "/" + kKeyFileName);
            if (!f.open(QIODevice::WriteOnly)) return QString();
            f.write("[Instrument]\r\nIndex=0\r\n[Instrument 1]\r\nSN1=" + serial +
                    "\r\nPASS1=MADEUPKEY1\r\nPASS2=MADEUP02\r\nPASS3=MADE03\r\n");
            return f.fileName();
        };
        const QString deep = write(root.path() + "/Vendor/UV-Vis Analyst/config", "ABC0000002");
        QVERIFY(!deep.isEmpty());
        write(root.path() + "/Elsewhere/config", "ABC0000009");   // not a place looked at
        QCOMPARE(findKeyFile(), QDir::toNativeSeparators(deep));
        const QString direct = write(root.path() + "/UV-Vis Analyst/config", "ABC0000001");
        QCOMPARE(keyFileCandidates().value(0), root.path() + "/UV-Vis Analyst/config/" + kKeyFileName);
        QCOMPARE(findKeyFile(), QDir::toNativeSeparators(direct));   // directly under Program Files first
        QVERIFY(keyIni().isEmpty());
        list = s.handle({{"cmd", "vwr_instruments"}});   // key_ini not given, none set: the found one, stored
        QVERIFY2(list["ok"].toBool(), qPrintable(list["error"].toString()));
        QCOMPARE(list["key_ini"].toString(), QDir::toNativeSeparators(direct));
        QCOMPARE(list["instruments"].toArray().size(), 1);
        QCOMPARE(list["instruments"].toArray()[0].toObject()["serial"].toString(), QStringLiteral("ABC0000001"));
        QCOMPARE(keyIni(), QDir::toNativeSeparators(direct));
        QCOMPARE(stored, QDir::toNativeSeparators(direct));
        QVERIFY(QFile::remove(direct));   // a file set is kept, even when gone; nothing else is looked for
        QCOMPARE(usableKeyIni(), QDir::toNativeSeparators(direct));
        // connect to a real port looks for it too when none is set (the simulator does not)
        setKeyFile(QString());
        stored.clear();
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"time_scale", 0.01}})["ok"].toBool());
        for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
        QVERIFY(keyIni().isEmpty() && stored.isEmpty());
        s.handle({{"cmd", "disconnect"}});
        for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", root.path() + "/no-such-port"}, {"vwr_entry", 1},
                          {"yes", true}})["ok"].toBool());   // the port fails to open afterwards
        QCOMPARE(keyIni(), QDir::toNativeSeparators(deep));
        QCOMPARE(stored, QDir::toNativeSeparators(deep));
        for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
        QVERIFY(!s.isConnected());
        clearKeyFileStore(&stored);   // not the owner: kept
        setKeyFile(QString());
        stored.clear();
        QCOMPARE(usableKeyIni(), QDir::toNativeSeparators(deep));
        QCOMPARE(stored, QDir::toNativeSeparators(deep));
        clearKeyFileStore(&tag);
        setKeyFile(QString());
        qunsetenv("LIBREUVVIS_VWR_SEARCH_ROOT");
        QVERIFY(keyFileCandidates().isEmpty() || QSysInfo::productType() == "windows");
    }

    void keyFile() {
        QTemporaryDir dir;
        QFile f(dir.path() + "/key.ini");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("[Instrument]\r\nIndex=1\r\n[Instrument 1]\r\nPASS1=WRONG\r\n[Instrument 2]\r\nPASS1=ALPHABETA1\r\n"
                "PASS2=GAMMA002\r\nPASS3=DELTA3\r\n");
        f.close();
        QStringList texts;
        QString e;
        QVERIFY2(readKeyTexts(f.fileName(), 0, &texts, &e), qPrintable(e));
        QCOMPARE(texts, (QStringList{"ALPHABETA1", "GAMMA002", "DELTA3"}));
        QVERIFY(!readKeyTexts(dir.path() + "/none.ini", 0, &texts, &e));
        // the vendor file spells keys (and maybe sections) in lower case: read without regard to case
        QFile lc(dir.path() + "/lower.ini");
        QVERIFY(lc.open(QIODevice::WriteOnly));
        lc.write("[instrument]\nindex=0\n[instrument 1]\npass1=lowerkey01\npass2=lowkey02\npass3=lowk03\n");
        lc.close();
        QVERIFY2(readKeyTexts(lc.fileName(), 0, &texts, &e), qPrintable(e));
        QCOMPARE(texts, (QStringList{"lowerkey01", "lowkey02", "lowk03"}));
        QFile em(dir.path() + "/empty.ini");   // one text empty: refused
        QVERIFY(em.open(QIODevice::WriteOnly));
        em.write("[INSTRUMENT 1]\nPass1=abc\nPASS2=\npass3=def\n");
        em.close();
        QVERIFY(!readKeyTexts(em.fileName(), 0, &texts, &e));
        QVERIFY(e.contains("no link texts"));
        QCOMPARE(linkData("A", "B", "C").size(), kLinkBytes);
        QVERIFY(linkData("A", "B", "C") != linkData("A", "B", "D"));
        // the simulator checks the link data made from its texts
        Rig r;
        r.d.setKeyFile(f.fileName());
        r.sim->setOption("key_texts", QJsonArray{"ALPHABETA1", "GAMMA002", "DELTA3"}, nullptr);
        QVERIFY2(r.connect(), qPrintable(r.e));
        Rig w;
        w.sim->setOption("key_texts", QJsonArray{"OTHER", "TEXTS", "HERE"}, nullptr);
        w.d.setKeyFile(f.fileName());
        QVERIFY(!w.connect());
        QVERIFY(w.e.contains("refused the PC link"));
    }

    void linkAndQueries() {
        Rig r;
        QJsonObject id;
        QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
        QCOMPARE(r.sent().mid(0, 6), (QList<int>{0x09, 0x0A, 0x05, 0x07, 0x10, 0x30}));
        const Frame set = r.sim->commands()[5];   // the session's scan settings (here the default, 800 to 400 nm)
        QCOMPARE(qFromBigEndian<quint32>(set.data.constData()), quint32(8000));
        QCOMPARE(id["channels"].toInt(), 1);
        QCOMPARE(id["text_0a"].toString(), QStringLiteral("XYZ0000001"));
        InstrumentStatus st;
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY(st.ready);
        QCOMPARE(st.extra["items"].toObject()["auto_sipper"].toInt(), 0);
        QVERIFY(r.d.readValue(&st, &r.e));
        QVERIFY(std::isfinite(st.reading));
        r.d.disconnect();
        QCOMPARE(r.sent().last(), 0x01);
    }

    void refusedAndSilent() {
        Rig r;
        r.sim->setOption("refuse_link", true, nullptr);
        QVERIFY(!r.connect());
        QVERIFY(r.e.contains("refused the PC link"));
        Rig s;
        s.sim->setOption("off", true, nullptr);
        QVERIFY(!s.connect());
        QVERIFY(s.e.contains("No answer"));
    }

    void startUp() {
        Rig r;
        r.sim->setOption("cold", true, nullptr);
        QVERIFY2(r.connect(), qPrintable(r.e));   // listens through the steps
        InstrumentStatus st;
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY(st.ready);
        const auto f2s = [](const Rig& x) { return int(x.sent().count(0xF2)); };
        for (int q : {7, 14}) {
            Rig a;   // no choice: the question, nothing answered
            a.sim->setOption("question", q, nullptr);
            QVERIFY(!a.connect());
            QVERIFY2(a.e.startsWith(QString(kQuestion) + QString::number(q) + ": "), qPrintable(a.e));
            QVERIFY(!a.sent().contains(0xF2) && !a.sent().contains(0xF1));
            Rig w;   // No chosen for the other question: nothing answered
            w.sim->setOption("question", q, nullptr);
            w.d.setAnswerNo(q == 7 ? 14 : 7);
            QVERIFY(!w.connect());
            QCOMPARE(f2s(w), 0);
            Rig b;
            b.sim->setOption("question", q, nullptr);
            b.d.setAnswerNo(q);
            QVERIFY2(b.connect(), qPrintable(b.e));
            QCOMPARE(f2s(b), 1);
            QVERIFY(!b.sent().contains(0xF1));
            QVERIFY(b.d.status(&st, &b.e));
            QVERIFY(st.ready);
        }
        // 14 after 13: the No to 7 does not answer 14; a new choice does, once
        Rig t;
        t.sim->setOption("question", QJsonArray{7, 14}, nullptr);
        t.d.setAnswerNo(7);
        QVERIFY(!t.connect());
        QVERIFY2(t.e.startsWith(QString(kQuestion) + "14: "), qPrintable(t.e));
        QCOMPARE(f2s(t), 1);
        QVERIFY(!t.connect());   // the permission is used up
        QCOMPARE(f2s(t), 1);
        t.d.setAnswerNo(14);
        QVERIFY2(t.connect(), qPrintable(t.e));
        QCOMPARE(f2s(t), 2);
        // the same question twice: the second needs a new choice
        Rig two;
        two.sim->setOption("question", QJsonArray{7, 7}, nullptr);
        two.d.setAnswerNo(7);
        QVERIFY(!two.connect());
        QVERIFY(two.e.startsWith(QString(kQuestion) + "7: "));
        QCOMPARE(f2s(two), 1);
        // no step after the No: not a success
        Rig m;
        m.sim->setOption("question", 7, nullptr);
        m.sim->setOption("mute_after_no", true, nullptr);
        m.d.setAnswerNo(7);
        QVERIFY(!m.connect());
        QVERIFY2(m.e.contains("did not go on"), qPrintable(m.e));
        Rig c;   // cancelled: not a success either
        c.sim->setOption("question", 7, nullptr);
        c.d.setAnswerNo(7);
        c.cancel = true;
        QVERIFY(!c.connect());
    }

    void lateQuestion() {
        Rig c;   // a slow start-up (14 steps of 10 s): connecting does not wait for it; the steps are information
        c.sim->setOption("cold", true, nullptr);
        c.sim->setOption("step_s", 10.0, nullptr);
        QVERIFY2(c.connect(), qPrintable(c.e));
        InstrumentStatus st;
        QVERIFY2(c.d.status(&st, &c.e), qPrintable(c.e));
        QVERIFY(st.ready);
        QVERIFY2(st.phase.startsWith("Instrument: "), qPrintable(st.phase));
        // a question after connecting: status and every action stop with the question, as at connect
        Rig r;
        QVERIFY(r.connect());
        QVERIFY(r.d.status(&st, &r.e));
        QCOMPARE(st.phase, QStringLiteral("Ready"));
        QVERIFY(r.sim->setOption("ask", 7, nullptr));
        QVERIFY(!r.d.status(&st, &r.e) || !r.d.status(&st, &r.e));
        QVERIFY2(r.e.startsWith(QString(kQuestion) + "7: "), qPrintable(r.e));
        QVERIFY(!st.ready);
        QVERIFY(!r.d.gotoWavelength(500, &r.e));
        QVERIFY2(r.e.startsWith(QString(kQuestion) + "7: "), qPrintable(r.e));
        QVERIFY(!r.sent().contains(0xF2) && !r.sent().contains(0xF1));
        QVERIFY(!r.d.answerNo(14, &r.e));   // not the question asked
        QVERIFY(!r.sent().contains(0xF2));
        const int links = int(r.sent().count(0x09));
        QVERIFY2(r.d.answerNo(7, &r.e), qPrintable(r.e));   // one F2, no new link
        QCOMPARE(int(r.sent().count(0xF2)), 1);
        QCOMPARE(int(r.sent().count(0x09)), links);
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY(st.ready);
        QVERIFY(!r.d.answerNo(7, &r.e));   // asked no more: nothing sent
        QCOMPARE(int(r.sent().count(0xF2)), 1);
        // in the session: the status error carries the question, answer_no answers it in place
        Session s;
        const auto run = [&s](QJsonObject o) {
            const QJsonObject x = s.handle(o);
            if (!x["ok"].toBool()) return x["error"].toString();
            for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
            return s.state()["last_ok"].toBool() ? QString() : s.state()["last_error"].toString() + " ";
        };
        QCOMPARE(run({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"time_scale", 0.01}}), QString());
        QVERIFY(s.handle({{"cmd", "sim"}, {"key", "ask"}, {"value", 14}})["ok"].toBool());
        s.handle({{"cmd", "poll"}, {"interval_ms", 50}});
        QTRY_VERIFY_WITH_TIMEOUT(s.state()["status_error"].toString().startsWith(QString(kQuestion) + "14: "), 3000);
        QVERIFY(!s.handle({{"cmd", "answer_no"}, {"question", 9}})["ok"].toBool());
        QCOMPARE(run({{"cmd", "answer_no"}, {"question", 14}}), QString());
        QVERIFY(run({{"cmd", "answer_no"}, {"question", 14}}).contains("not asking"));
        s.handle({{"cmd", "disconnect"}});
        QVERIFY(!s.isConnected());
    }

    void linkEnded() {
        for (const char* how : {"01", "02", "09"}) {   // the link ends during the questions after it: no success
            Rig r;
            r.sim->setOption("drop_link", how, nullptr);
            QVERIFY(!r.connect());
            QVERIFY2(r.e.contains("ended the link"), qPrintable(how + (" " + r.e)));
            InstrumentStatus st;
            QVERIFY(r.d.status(&st, &r.e));
            QVERIFY(!st.ready);
        }
        // an unsolicited 09 01 after connecting: linked, nothing sent
        Rig u;
        QVERIFY(u.connect());
        const int before = int(u.sim->commands().size());
        QVERIFY(u.sim->setOption("relink", true, nullptr));
        InstrumentStatus st;
        QVERIFY(u.d.status(&st, &u.e));
        u.d.pump();
        QVERIFY(u.d.status(&st, &u.e));
        QVERIFY(st.ready);
        QCOMPARE(int(u.sim->commands().size()), before);
        bool noted = false;
        for (const TrafficEntry& x : u.log.tail(200)) noted = noted || x.text.contains("outside connecting");
        QVERIFY(noted);
        // ... also while disconnecting: only the unlink goes out
        QVERIFY(u.sim->setOption("relink", true, nullptr));
        u.d.disconnect();
        QCOMPARE(int(u.sim->commands().size()), before + 1);
        QCOMPARE(u.sent().last(), 0x01);
    }

    void linkAnswers() {
        Rig a;   // 00 at once: 09 without data; the link it gives is kept (not sent again)
        a.sim->setOption("ask_link", true, nullptr);
        QVERIFY2(a.connect(), qPrintable(a.e));
        QCOMPARE(a.sent().mid(0, 6), (QList<int>{0x09, 0x0A, 0x05, 0x07, 0x10, 0x30}));
        QVERIFY(a.sim->commands().first().data.isEmpty());
        Rig f;   // FF: 09 again without data
        f.sim->setOption("link_reply", 0xFF, nullptr);
        QVERIFY2(f.connect(), qPrintable(f.e));
        const auto c = f.sim->commands();
        QCOMPARE(int(c[0].cmd), 0x09);
        QCOMPARE(c[0].data.size(), kLinkBytes);
        QCOMPARE(int(c[1].cmd), 0x09);
        QVERIFY(c[1].data.isEmpty());
        Rig z;   // 00: refused
        z.sim->setOption("link_reply", 0, nullptr);
        QVERIFY(!z.connect());
        QVERIFY(z.e.contains("refused the PC link"));
        bool noted = false;
        for (const TrafficEntry& x : z.log.tail(200)) noted = noted || x.text.contains("09 00: link refused");
        QVERIFY(noted);
        Rig u;   // anything else: an error, no retry
        u.sim->setOption("link_reply", 2, nullptr);
        QVERIFY(!u.connect());
        QVERIFY2(u.e.contains("unknown answer"), qPrintable(u.e));
        QCOMPARE(int(u.sent().count(0x09)), 1);
    }

    void gotoAndZero() {
        Rig r;
        QVERIFY(r.connect());
        QVERIFY2(r.d.gotoWavelength(340, &r.e), qPrintable(r.e));
        QCOMPARE(r.sim->option("wavelength").toDouble(), 340.0);
        InstrumentStatus st;
        QVERIFY(r.d.status(&st, &r.e));
        QCOMPARE(st.wavelengthNm, 340.0);
        QVERIFY(r.d.autoZero(&r.e));
        QCOMPARE(r.sent().last(), 0x16);
        QVERIFY(r.d.readValue(&st, &r.e));
        QVERIFY(std::abs(st.reading) < 0.005);
        r.sim->setOption("sample", true, nullptr);
        QVERIFY(r.d.gotoWavelength(450, &r.e));
        QVERIFY(r.d.readValue(&st, &r.e));
        // band 0.85 at 450 nm plus the empty beam's difference between 450 and 340 nm
        const double want = 0.85 + r.sim->emptyAt(450) - r.sim->emptyAt(340);
        QVERIFY2(std::abs(st.reading - want) < 0.01, qPrintable(QString::number(st.reading)));
        QVERIFY(!r.d.gotoWavelength(1200, &r.e));
        // no "arrived": our own time-out
        Rig n(0.002);
        n.sim->setOption("no_ff", true, nullptr);
        QVERIFY(n.connect());
        QVERIFY(!n.d.gotoWavelength(600, &n.e));
        QVERIFY(n.e.contains("did not report"));
    }

    void twoChannels() {
        Rig r;
        r.sim->setOption("channels", 2, nullptr);
        QJsonObject id;
        QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
        QCOMPARE(id["channels"].toInt(), 2);
        r.sim->setOption("sample", true, nullptr);
        QVERIFY(r.d.gotoWavelength(450, &r.e));
        InstrumentStatus st;
        QVERIFY(r.d.readValue(&st, &r.e));   // live: S g2 / (R g1)
        const double want = r.sim->absorbanceAt(450);
        QVERIFY2(std::abs(st.reading - want) < 0.01, qPrintable(QString::number(st.reading)));
        ScanParams p;
        p.startNm = 460;
        p.endNm = 440;
        p.stepNm = 1;
        Spectrum s;
        QVERIFY2(r.d.scan(p, &s, {}, r.stop, &r.e), qPrintable(r.e));   // scan: S / R
        QVERIFY2(std::abs(s.y[s.x.indexOf(450.0)] - want) < 0.01, qPrintable(QString::number(s.y[10])));
        Reading x;   // one channel: S / R, whatever the two bytes after R hold
        x.s = 5000;
        x.r = 50000;
        x.g1 = 3;
        x.g2 = 7;
        QVERIFY(std::abs(x.absorbance() - 1.0) < 1e-9);
        QVERIFY(std::abs(x.absorbance(true) - 1.0) < 1e-9);
    }

    void zeroKeptOnFailure() {
        Rig r;
        QVERIFY(r.connect());
        QVERIFY(r.d.autoZero(&r.e));
        const double z = r.d.zero();
        QVERIFY(std::isfinite(z));
        QCOMPARE(r.sent().last(), 0x16);
        r.sim->setOption("sample", true, nullptr);
        r.io->setUnplugged(true);   // 16 cannot be sent: the old zero stays
        QVERIFY(!r.d.autoZero(&r.e));
        QCOMPARE(r.d.zero(), z);
    }

    void scan() {
        Rig r;
        QVERIFY(r.connect());
        r.sim->setOption("sample", true, nullptr);
        ScanParams p;
        p.startNm = 400;
        p.endNm = 500;
        p.stepNm = 1;
        Spectrum s;
        QVERIFY2(r.d.scan(p, &s, {}, r.stop, &r.e), qPrintable(r.e));
        QCOMPARE(s.size(), 101);
        QCOMPARE(s.x.first(), 500.0);
        QCOMPARE(s.x.last(), 400.0);
        const int i450 = s.x.indexOf(450.0);
        const double want = r.sim->absorbanceAt(450);
        QVERIFY(std::abs(s.y[i450] - want) < 0.01);
        QCOMPARE(s.meta["zero"].toString(), QStringLiteral("none"));
        const auto sent = r.sim->commands();
        const Frame& set = sent[sent.size() - 2];
        QCOMPARE(int(set.cmd), 0x30);
        QCOMPARE(qFromBigEndian<quint32>(set.data.constData()), quint32(5000));
        QCOMPARE(qFromBigEndian<quint32>(set.data.constData() + 4), quint32(4000));
        QCOMPARE(int(sent.last().cmd), 0x33);
        // a baseline (empty beam), then the sample scan against it
        r.sim->setOption("sample", false, nullptr);
        QVERIFY(r.d.baseline(p, {}, r.stop, &r.e));
        r.sim->setOption("sample", true, nullptr);
        QVERIFY(r.d.scan(p, &s, {}, r.stop, &r.e));
        QCOMPARE(s.meta["zero"].toString(), QStringLiteral("baseline"));
        QVERIFY(std::abs(s.y[i450] - 0.85) < 0.01);
        // a range that is not a whole number of steps: the low end moves down
        p.endNm = 401.5;
        p.startNm = 410;
        p.stepNm = 2;
        r.sim->setOption("sample", false, nullptr);
        QVERIFY(r.d.scan(p, &s, {}, r.stop, &r.e));
        QCOMPARE(s.x.last(), 400.0);
        QCOMPARE(s.size(), 6);
    }

    void scanEnds() {
        ScanParams p;
        p.startNm = 420;
        p.endNm = 400;
        p.stepNm = 1;
        for (const char* mode : {"extra", "point"}) {
            Rig r;
            r.sim->setOption("scan_end", mode, nullptr);
            QVERIFY(r.connect());
            Spectrum s;
            QVERIFY2(r.d.scan(p, &s, {}, r.stop, &r.e), qPrintable(r.e));
            QCOMPARE(s.size(), 21);
            QCOMPARE(s.x.last(), 400.0);
            QVERIFY2(r.d.scan(p, &s, {}, r.stop, &r.e), qPrintable(r.e));   // nothing left over from the first
            QCOMPARE(s.size(), 21);
            QCOMPARE(s.x.first(), 420.0);
        }
        Rig n;   // points without their wavelength: from the grid, high to low
        n.sim->setOption("point_nm", false, nullptr);
        QVERIFY(n.connect());
        Spectrum s;
        p.stepNm = 2;
        QVERIFY2(n.d.scan(p, &s, {}, n.stop, &n.e), qPrintable(n.e));
        QCOMPARE(s.size(), 11);
        QCOMPARE(s.x[0], 420.0);
        QCOMPARE(s.x[1], 418.0);
        QCOMPARE(s.x.last(), 400.0);
    }

    void gotoConfirmed() {
        Rig f;   // FF 17 without positions: the reading's wavelength confirms it
        f.sim->setOption("goto", "ff_only", nullptr);
        QVERIFY(f.connect());
        QVERIFY2(f.d.gotoWavelength(345, &f.e), qPrintable(f.e));
        InstrumentStatus st;
        QVERIFY(f.d.status(&st, &f.e));
        QCOMPARE(st.wavelengthNm, 345.0);
        // already there: FF 17 alone, readings without wavelength; the position known before counts
        Rig a;
        QVERIFY(a.connect());
        QVERIFY(a.d.gotoWavelength(345, &a.e));
        a.sim->setOption("goto", "ff_only", nullptr);
        a.sim->setOption("live_nm", false, nullptr);
        QVERIFY2(a.d.gotoWavelength(345, &a.e), qPrintable(a.e));
        QVERIFY(!a.d.gotoWavelength(400, &a.e));   // elsewhere, and no position: not confirmed
        QVERIFY2(a.e.contains("not at 400"), qPrintable(a.e));
        // stopped while waiting for the position: "stopped", not a position error
        a.cancel = false;
        std::thread t([&a] {   // well inside the 400 ms the position is waited for
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            a.cancel = true;
        });
        const bool moved = a.d.gotoWavelength(420, &a.e);
        t.join();   // (before any check can return)
        a.cancel = false;
        QVERIFY(!moved);
        QCOMPARE(a.e, QStringLiteral("stopped"));
        Rig w;   // FF 17, but somewhere else: an error, and the position is the reported one
        w.sim->setOption("goto", "wrong_stop", nullptr);
        QVERIFY(w.connect());
        QVERIFY(!w.d.gotoWavelength(345, &w.e));
        QVERIFY2(w.e.contains("stopped at 350"), qPrintable(w.e));
    }

    void stopMidScan() {
        Rig r(0.05);
        QVERIFY(r.connect());
        ScanParams p;
        p.startNm = 900;
        p.endNm = 300;
        p.stepNm = 1;
        Spectrum s;
        p.speed = QStringLiteral("very slow");   // 6 s of points: stopped long before the end, also on a slow machine
        const bool ok = r.d.scan(p, &s, [&r](int done, int, const Spectrum&) { if (done > 20) r.stop = true; }, r.stop, &r.e);
        QVERIFY(!ok);
        QVERIFY(r.e.startsWith("stopped after"));
        QVERIFY(s.size() > 20 && s.size() < 601);
        QVERIFY(s.meta["stopped"].toBool());
        QCOMPARE(r.sent().last(), 0x04);
        r.stop = false;
        QVERIFY(r.d.gotoWavelength(500, &r.e));   // usable afterwards
    }

    void kinetics() {
        Rig r;
        QVERIFY(r.connect());
        QVERIFY(r.d.gotoWavelength(450, &r.e));
        Spectrum s;
        // the band comes after the fifth point (began long ago: all there), whatever the machine's speed: every point
        // after the progress call is a reading made after it
        QVERIFY2(r.d.kinetics(1, 11, &s, [&r](int done, int, const Spectrum&) {
            if (done != 5) return;
            r.sim->setOption("sample", true, nullptr);
            r.sim->setOption("kinetics", QJsonObject{{"tau", 1.0}, {"from", -100.0}}, nullptr);
        }, r.stop, &r.e), qPrintable(r.e));
        QCOMPARE(s.size(), 11);
        QCOMPARE(s.x.last(), 10.0);
        QVERIFY(std::abs(s.y[4] - s.y.first()) < 0.01);
        QVERIFY(s.y[5] > s.y.first() + 0.5);   // the band at once
        QVERIFY(s.y.last() > s.y.first() + 0.5);
        QVERIFY(!r.d.kinetics(0.01, 5, &s, {}, r.stop, &r.e));
        // the link ends, or the connection is lost, in the middle: an error, not repeated readings
        Rig u;
        QVERIFY(u.connect());
        QVERIFY(!u.d.kinetics(1, 20, &s, [&u](int done, int, const Spectrum&) {
            if (done == 3) u.sim->setOption("unlink", true, nullptr);
        }, u.stop, &u.e));
        QVERIFY2(u.e.contains("ended the link"), qPrintable(u.e));
        QVERIFY(s.size() >= 3 && s.size() < 20);
        Rig g;
        QVERIFY(g.connect());
        QVERIFY(!g.d.kinetics(1, 20, &s, [&g](int done, int, const Spectrum&) {
            if (done == 3) g.io->setAdapterGone(true);
        }, g.stop, &g.e));
        QVERIFY2(g.e.contains("connection was lost"), qPrintable(g.e));
        QCOMPARE(s.size(), 3);
    }

    void stateChecks() {
        Rig r(0.1);   // a reading needs ready(): not during the deuterium lamp's 30 s (3 s here)
        QVERIFY(r.connect());
        QJsonObject lamps;
        QVERIFY(r.d.setLamp("d2", true, &lamps, &r.e));
        InstrumentStatus st;
        QVERIFY(!r.d.readValue(&st, &r.e));
        QVERIFY2(r.e.contains("warming up"), qPrintable(r.e));
        Rig c;   // the port already closed: disconnect still clears the link
        QVERIFY(c.connect());
        c.io->close();
        c.d.disconnect();
        QVERIFY(c.d.status(&st, &c.e));
        QVERIFY(!st.ready);
        QCOMPARE(st.phase, QStringLiteral("Not linked"));
        QVERIFY(!c.d.readValue(&st, &c.e));
        QVERIFY(c.e.contains("not linked"));
    }

    void lamps() {
        Rig r(0.1);   // the 30 s are 3 s here
        QVERIFY(r.connect());
        QJsonObject st;
        QVERIFY2(r.d.setLamp("w", false, &st, &r.e), qPrintable(r.e));
        QCOMPARE(st["w"].toString(), QStringLiteral("off"));
        QVERIFY(r.d.setLamp("d2", true, &st, &r.e));
        QVERIFY(!r.d.gotoWavelength(300, &r.e));   // warming up
        QVERIFY(r.e.contains("warming up"));
        InstrumentStatus is;
        QVERIFY(r.d.status(&is, &r.e));
        QVERIFY(!is.ready);
        QVERIFY(is.phase.contains("warming up"));
        QVERIFY(r.d.setLamp("d2", false, &st, &r.e));   // off: the wait ends
        QVERIFY(r.d.status(&is, &r.e));
        QVERIFY2(is.ready, qPrintable(is.phase));
        QVERIFY2(r.d.gotoWavelength(500, &r.e), qPrintable(r.e));
        r.io->setUnplugged(true);   // not sent: the state known stays
        QVERIFY(!r.d.setLamp("w", true, &st, &r.e));
        r.io->setUnplugged(false);
        QVERIFY(r.d.status(&is, &r.e));
        QCOMPARE(is.extra["lamps"].toObject()["w"].toString(), QStringLiteral("off"));
        QCOMPARE(is.extra["lamps"].toObject()["d2"].toString(), QStringLiteral("off"));
        // no answer: the 30 s run from the command all the same
        Rig n(0.1);
        QVERIFY(n.connect());
        n.sim->setOption("lamp_reply", "none", nullptr);
        QVERIFY(!n.d.setLamp("d2", true, &st, &n.e));
        QVERIFY(n.e.contains("did not report"));
        QVERIFY(n.d.status(&is, &n.e));
        QVERIFY(!is.ready);
        QVERIFY(!n.d.gotoWavelength(300, &n.e));
        QVERIFY(n.e.contains("warming up"));
        // the other state reported: an error
        Rig w;
        QVERIFY(w.connect());
        w.sim->setOption("lamp_reply", "wrong", nullptr);
        QVERIFY(!w.d.setLamp("w", false, &st, &w.e));
        QVERIFY2(w.e.contains("tungsten lamp on"), qPrintable(w.e));
        // the deuterium lamp reported off after "on": nothing to wait for
        Rig o(0.1);
        QVERIFY(o.connect());
        o.sim->setOption("lamp_reply", "wrong", nullptr);
        QVERIFY(!o.d.setLamp("d2", true, &st, &o.e));
        QVERIFY2(o.e.contains("deuterium lamp off"), qPrintable(o.e));
        QVERIFY(o.d.status(&is, &o.e));
        QVERIFY2(is.ready, qPrintable(is.phase));
        // not linked, or a question asked: refused, nothing sent
        Rig u;
        QVERIFY(!u.d.setLamp("w", true, &st, &u.e));
        QVERIFY2(u.e.contains("not linked"), qPrintable(u.e));
        QVERIFY(!u.sent().contains(0x11));
        Rig q;
        QVERIFY(q.connect());
        QVERIFY(q.sim->setOption("ask", 7, nullptr));
        QVERIFY(!q.d.status(&is, &q.e) || !q.d.status(&is, &q.e));
        QVERIFY(!q.d.setLamp("w", true, &st, &q.e));
        QVERIFY2(q.e.startsWith(QString(kQuestion) + "7: "), qPrintable(q.e));
        QVERIFY(!q.sent().contains(0x11));
    }

    void statusWarnings() {
        Rig r;
        r.sim->setOption("warnings", true, nullptr);
        QVERIFY(r.connect());
        InstrumentStatus st;
        QVERIFY(r.d.status(&st, &r.e));
        QCOMPARE(st.extra["warnings"].toArray().size(), 2);   // both, though their value is 0
        QCOMPARE(st.extra["items"].toObject()["d2_energy"].toInt(), 0);   // 0B clears item 5
    }

    // A single-wavelength reading corrected by the baseline scan applies it (finding: only the auto zero was taken).
    void readingUsesBaseline() {
        Rig r;
        QVERIFY(r.connect());
        ScanParams p;
        p.startNm = 520;
        p.endNm = 480;
        p.stepNm = 2;
        QVERIFY2(r.d.baseline(p, {}, r.stop, &r.e), qPrintable(r.e));   // the empty beam
        r.sim->setOption("sample", true, nullptr);
        QVERIFY2(r.d.gotoWavelength(500, &r.e), qPrintable(r.e));
        InstrumentStatus st;
        QVERIFY2(r.d.readValue(&st, &r.e), qPrintable(r.e));
        const double net = r.sim->absorbanceAt(500) - r.sim->emptyAt(500);
        QVERIFY2(std::abs(st.reading - net) < 0.01, qPrintable(QString::number(st.reading)));
        QVERIFY(r.d.status(&st, &r.e));   // the status reading too
        QVERIFY2(std::abs(st.reading - net) < 0.01, qPrintable(QString::number(st.reading)));
        r.d.setBaselineData({});   // uncorrected (the session clears it when the scan is not the blank)
        QVERIFY(r.d.readValue(&st, &r.e));
        QVERIFY(std::abs(st.reading - r.sim->absorbanceAt(500)) < 0.01);
        // in the session: read_at after a baseline scan names that blank and is corrected by it
        Session s;
        const auto run = [&s](QJsonObject o) {
            const QJsonObject a = s.handle(o);
            if (!a["ok"].toBool()) return a["error"].toString();
            for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
            if (s.isBusy()) return QStringLiteral("still busy ");
            return s.state()["last_ok"].toBool() ? QString() : s.state()["last_error"].toString() + " ";
        };
        QCOMPARE(run({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"time_scale", 0.01}}), QString());
        QCOMPARE(run({{"cmd", "set"}, {"start", 520}, {"end", 480}, {"step", 2}}), QString());
        QCOMPARE(run({{"cmd", "baseline"}}), QString());
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 500}}), QString());
        const QJsonArray rows = s.state()["readings"].toArray();
        QVERIFY2(!rows.isEmpty(), qPrintable(QJsonDocument(s.state()).toJson()));
        const QJsonObject row = rows[0].toObject();
        QCOMPARE(row["blank_id"].toString(), s.scanBlank().id);
        QVERIFY2(std::abs(row["A"].toDouble()) < 0.01, qPrintable(QJsonDocument(row).toJson()));   // the empty beam: 0
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
    }

    // The entry asked for by its instrument number is used on a real port, not the port's last one.
    void entryForRealPort() {
        QTemporaryDir dir;
        QFile f(dir.path() + "/key.ini");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("[Instrument]\r\nIndex=0\r\n"
                "[Instrument 1]\r\nSN1=XYZ0000001\r\nPASS1=FIRSTKEY01\r\nPASS2=FIRST002\r\nPASS3=FIRS03\r\n"
                "[Instrument 3]\r\nSN1=XYZ0000003\r\nPASS1=THIRDKEY01\r\nPASS2=THIRD002\r\nPASS3=THIR03\r\n"
                "[Instrument 4]\r\nSN1=XYZ0000004\r\n");   // no link texts: not listed
        f.close();
        struct Cleanup { ~Cleanup() { setNumbersFile(QString()); } } cleanup;
        setNumbersFile(dir.path() + "/vwr-instruments.ini");
        QString e, serial;
        QVERIFY(setInstrumentNumber(5, "XYZ0000003", &e));
        rememberEntry("COM7", 1);
        QCOMPARE(connectEntry(0, 5, false, "COM7", f.fileName(), &serial, &e), 3);
        QCOMPARE(serial, QStringLiteral("XYZ0000003"));
        QCOMPARE(connectEntry(0, 0, false, "COM7", f.fileName(), &serial, &e), 1);   // nothing asked: the port's last
        QVERIFY(serial.isEmpty());
        QCOMPARE(connectEntry(2, 5, false, "COM7", f.fileName(), &serial, &e), 2);   // the entry itself wins
        QCOMPARE(connectEntry(0, 0, true, "COM7", f.fileName(), &serial, &e), 0);    // the simulator: the file's own
        QCOMPARE(connectEntry(0, 9, false, "COM7", f.fileName(), &serial, &e), -1);
        QVERIFY(e.contains("not known"));
        QVector<KeyEntry> entries;
        QVERIFY(keyEntries(f.fileName(), &entries, nullptr, &e));
        QCOMPARE(entries.size(), 2);   // entry 4 has no link texts
        Session s;   // a fractional number is refused, not taken as 0 (which would forget a number)
        QVERIFY(!s.handle({{"cmd", "vwr_number"}, {"number", 1.5}, {"serial", "XYZ0000003"}})["ok"].toBool());
        QVERIFY(!s.handle({{"cmd", "vwr_number"}, {"number", 5}, {"serial", 1234}})["ok"].toBool());
        QCOMPARE(numberOf("XYZ0000003"), 5);
        QVERIFY(!s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"vwr_entry", 1.5}})["ok"].toBool());
    }

    // The key file replaced between choosing the instrument and linking: refused before anything is sent.
    void keyFileChangedSinceChoice() {
        QTemporaryDir dir;
        QFile f(dir.path() + "/key.ini");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("[Instrument]\r\nIndex=0\r\n"
                "[Instrument 1]\r\nSN1=XYZ0000001\r\nPASS1=FIRSTKEY01\r\nPASS2=FIRST002\r\nPASS3=FIRS03\r\n"
                "[Instrument 2]\r\nSN1=XYZ0000009\r\nPASS1=OTHERKEY01\r\nPASS2=OTHER002\r\nPASS3=OTHE03\r\n");
        f.close();
        Rig r;
        r.d.setKeyFile(f.fileName());
        r.d.setKeyEntry(2);
        r.d.setExpectedSerial("XYZ0000002");   // what the dialog showed for entry 2
        QVERIFY(!r.connect());
        QVERIFY2(r.e.contains("changed since") && r.e.contains("XYZ0000009"), qPrintable(r.e));
        QVERIFY(r.sim->received().isEmpty());
        Rig g;   // the same serial: links
        g.d.setKeyFile(f.fileName());
        g.d.setKeyEntry(2);
        g.d.setExpectedSerial("xyz 0000009");
        g.sim->setOption("key_texts", QJsonArray{"OTHERKEY01", "OTHER002", "OTHE03"}, nullptr);
        QVERIFY2(g.connect(), qPrintable(g.e));
    }

    // A practice run never links with the user's key file: the simulator's own texts (unless a test chooses the file).
    void simulatorUsesOwnTexts() {
        QTemporaryDir dir;
        QFile f(dir.path() + "/key.ini");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("[Instrument]\r\nIndex=0\r\n[Instrument 1]\r\nSN1=XYZ0000001\r\nPASS1=REALKEY001\r\nPASS2=REALK002\r\nPASS3=REAL03\r\n");
        f.close();
        struct Cleanup { ~Cleanup() { setKeyFile(QString()); } } cleanup;
        setKeyFile(f.fileName());   // set in the settings
        Rig r;
        r.sim->setOption("key_texts", QJsonArray{"SIMULATOR1", "SIMKEY02", "SIMK03"}, nullptr);
        QJsonObject id;
        QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
        QVERIFY(!id.contains("serial"));
        const QByteArray real = linkData("REALKEY001", "REALK002", "REAL03").toHex();
        for (const TrafficEntry& x : r.log.tail(500)) QVERIFY(!x.text.toLatin1().contains(real));
    }

    // Blanks belong to the instrument: another one on the same port (another key entry) does not use them.
    void blankBelongsToInstrument() {
        Session s;
        const auto run = [&s](QJsonObject o) {
            const QJsonObject a = s.handle(o);
            if (!a["ok"].toBool()) return a["error"].toString();
            for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
            if (s.isBusy()) return QStringLiteral("still busy ");
            return s.state()["last_ok"].toBool() ? QString() : s.state()["last_error"].toString() + " ";
        };
        QCOMPARE(run({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"vwr_entry", 1}, {"time_scale", 0.01}}), QString());
        QCOMPARE(run({{"cmd", "set"}, {"start", 520}, {"end", 480}, {"step", 2}}), QString());
        QCOMPARE(run({{"cmd", "baseline"}}), QString());
        QVERIFY(s.scanBlank().valid);
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
        QCOMPARE(run({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"vwr_entry", 1}, {"time_scale", 0.01}}), QString());
        QVERIFY(s.scanBlank().valid);   // the same instrument again: kept
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
        QCOMPARE(run({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"vwr_entry", 2}, {"time_scale", 0.01}}), QString());
        QVERIFY(!s.scanBlank().valid);
        QVERIFY(s.background().isEmpty());
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
    }

    // connect key_ini=FILE is kept in the settings (through the store); for another instrument it changes nothing.
    void keyIniFromConnectKept() {
        QTemporaryDir dir;
        QString stored;
        int tag = 0;
        struct Cleanup {
            int* tag;
            ~Cleanup() {
                clearKeyFileStore(tag);
                setKeyFile(QString());
            }
        } cleanup{&tag};
        setKeyFile(QString());
        setKeyFileStore(&tag, [&stored](const QString& p) { stored = p; });
        Session s;
        const QString file = dir.path() + "/chosen.ini";
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "uv2101pc"}, {"port", "sim"}, {"key_ini", file}})["ok"].toBool());
        QVERIFY(s.waitIdle(30000));
        QVERIFY(keyIni().isEmpty() && stored.isEmpty());
        s.handle({{"cmd", "disconnect"}});
        QVERIFY(s.waitIdle(30000));
        // the simulator links with its own texts: the file is not kept
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"key_ini", file}, {"time_scale", 0.01}})["ok"].toBool());
        QVERIFY(s.waitIdle(30000));
        QVERIFY(keyIni().isEmpty() && stored.isEmpty());
        s.handle({{"cmd", "disconnect"}});
        QVERIFY(s.waitIdle(30000));
        // a real port (here one that does not exist: the connection fails afterwards): kept
        QVERIFY(!s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", dir.path() + "/no-such-port"}, {"key_ini", ""},
                           {"yes", true}})["ok"].toBool());   // an empty name: refused, nothing kept
        QVERIFY(keyIni().isEmpty() && stored.isEmpty());
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", dir.path() + "/no-such-port"}, {"key_ini", file},
                          {"vwr_entry", 1}, {"yes", true}})["ok"].toBool());
        QVERIFY(s.waitIdle(30000));
        QVERIFY(!s.isConnected());
        QCOMPARE(keyIni(), file);
        QCOMPARE(stored, file);
    }

    // The instrument ends the link after connecting (leaves PC mode, the adapter still there): status fails, a wait
    // ends at once, and the session disconnects.
    void linkEndedAfterConnect() {
        Rig r;
        QVERIFY(r.connect());
        QVERIFY(r.sim->setOption("unlink", true, nullptr));
        InstrumentStatus st;
        QElapsedTimer t;
        t.start();
        QVERIFY(!r.d.gotoWavelength(700, &r.e) || !r.d.gotoWavelength(300, &r.e));
        QVERIFY2(r.e.contains("ended the link") || r.e.contains("not linked"), qPrintable(r.e));
        QVERIFY(t.elapsed() < 5000);
        QVERIFY(!r.d.status(&st, &r.e));
        QVERIFY2(r.e.contains("ended the link"), qPrintable(r.e));
        QVERIFY(r.d.linkEnded());
        r.d.disconnect();
        QVERIFY(!r.d.linkEnded());
        Session s;
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"time_scale", 0.01}})["ok"].toBool());
        QVERIFY(s.waitIdle(30000));
        QVERIFY(s.isConnected());
        QVERIFY(s.handle({{"cmd", "sim"}, {"key", "unlink"}, {"value", true}})["ok"].toBool());
        QVERIFY(s.handle({{"cmd", "read_at"}, {"nm", 500}})["ok"].toBool());
        QVERIFY(s.waitIdle(30000));
        for (int i = 0; i < 300 && s.isConnected(); ++i) QTest::qWait(10);
        QVERIFY(!s.isConnected());
        QVERIFY2(s.state()["last_error"].toString().contains("ended the link"), qPrintable(s.state()["last_error"].toString()));
    }

    // A silent instrument (the port still open): no old reading shown as the present one; kinetics stops.
    void silentInstrument() {
        Rig r;
        QVERIFY(r.connect());
        InstrumentStatus st;
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY(std::isfinite(st.reading));
        r.sim->setOption("off", true, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));   // past the 400 ms floor of the 3 s
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY(std::isnan(st.reading));
        QVERIFY(st.extra.contains("readings"));
        Spectrum s;
        QVERIFY(!r.d.kinetics(1, 5, &s, {}, r.stop, &r.e));
        QVERIFY2(r.e.contains("no readings"), qPrintable(r.e));
        QVERIFY(s.size() <= 1);
    }

    // The adapter gone right after the last point: the points are kept, and the loss is reported.
    void lostAtScanEnd() {
        Rig r(1.0);
        QVERIFY(r.connect());
        ScanParams p;
        p.startNm = 504;
        p.endNm = 500;
        p.stepNm = 1;
        Spectrum s;
        const bool ok = r.d.scan(p, &s, [&r](int done, int total, const Spectrum&) {
            if (done == total) {
                r.sim->setOption("off", true, nullptr);   // no end frame
                r.io->setAdapterGone(true);
            }
        }, r.stop, &r.e);
        QVERIFY(!ok);
        QVERIFY2(r.e.contains("connection was lost"), qPrintable(r.e));
        QCOMPARE(s.size(), 5);
    }

    // Where the grating is after a scan: at its low end after a whole scan, unknown after a stop.
    void positionAfterScan() {
        Rig r;
        r.sim->setOption("live_nm", false, nullptr);   // readings without their wavelength: only the scan tells
        QVERIFY(r.connect());
        ScanParams p;
        p.startNm = 420;
        p.endNm = 400;
        p.stepNm = 1;
        Spectrum s;
        QVERIFY2(r.d.scan(p, &s, {}, r.stop, &r.e), qPrintable(r.e));
        InstrumentStatus st;
        QVERIFY(r.d.status(&st, &r.e));
        QCOMPARE(st.wavelengthNm, 400.0);
        const int before = int(r.sim->commands().size());
        QVERIFY2(r.d.scan(p, &s, {}, r.stop, &r.e), qPrintable(r.e));   // the next scan drives to 420 first
        const QList<int> next = r.sent().mid(before);
        QVERIFY(next.contains(0x17) && next.contains(0x33));
        QVERIFY(next.indexOf(0x17) < next.indexOf(0x33));
        QCOMPARE(s.x.first(), 420.0);
        Rig h(0.05);   // stopped: unknown
        h.sim->setOption("live_nm", false, nullptr);
        QVERIFY(h.connect());
        p.speed = QStringLiteral("very slow");   // 6 s of points: stopped long before the end, also on a slow machine
        p.startNm = 900;
        p.endNm = 300;
        QVERIFY(!h.d.scan(p, &s, [&h](int done, int, const Spectrum&) { if (done > 20) h.stop = true; }, h.stop, &h.e));
        QVERIFY2(h.e.startsWith("stopped after"), qPrintable(h.e));
        h.stop = false;
        QVERIFY(h.d.status(&st, &h.e));
        QVERIFY(std::isnan(st.wavelengthNm));
    }

    // The blank of a time series is that of a single reading: the baseline scan, or a newer auto zero where it was taken.
    void blanksOfReadings() {
        Rig r;
        QVERIFY(r.connect());
        ScanParams p;
        p.startNm = 460;
        p.endNm = 440;
        p.stepNm = 1;
        QVERIFY2(r.d.baseline(p, {}, r.stop, &r.e), qPrintable(r.e));   // the empty beam
        r.sim->setOption("sample", true, nullptr);
        QVERIFY(r.d.gotoWavelength(450, &r.e));
        const double net = r.sim->absorbanceAt(450) - r.sim->emptyAt(450);
        Spectrum k;
        QVERIFY2(r.d.kinetics(1, 3, &k, {}, r.stop, &r.e), qPrintable(r.e));
        QCOMPARE(k.size(), 3);
        for (double y : k.y) QVERIFY2(std::abs(y - net) < 0.01, qPrintable(QString::number(y)));
        // an auto zero after the baseline: the newer blank at its wavelength, the baseline elsewhere
        QVERIFY(r.d.autoZero(&r.e));
        InstrumentStatus st;
        QVERIFY(r.d.readValue(&st, &r.e));
        QVERIFY2(std::abs(st.reading) < 0.01, qPrintable(QString::number(st.reading)));
        QVERIFY(r.d.gotoWavelength(445, &r.e));
        QVERIFY(r.d.readValue(&st, &r.e));
        const double net445 = r.sim->absorbanceAt(445) - r.sim->emptyAt(445);
        QVERIFY2(std::abs(st.reading - net445) < 0.01, qPrintable(QString::number(st.reading)));
        // a baseline after the auto zero: the baseline again
        r.sim->setOption("sample", false, nullptr);
        QVERIFY(r.d.baseline(p, {}, r.stop, &r.e));
        r.sim->setOption("sample", true, nullptr);
        QVERIFY(r.d.gotoWavelength(450, &r.e));
        QVERIFY(r.d.readValue(&st, &r.e));
        QVERIFY2(std::abs(st.reading - net) < 0.01, qPrintable(QString::number(st.reading)));
        // a baseline given upward (a loaded one) counts, up to its ends
        Spectrum b;
        for (int nm = 440; nm <= 460; ++nm) {
            b.x.append(nm);
            b.y.append(0.3);
        }
        r.d.setBaselineData(b);
        QVERIFY(r.d.readValue(&st, &r.e));
        QVERIFY2(std::abs(st.reading - (r.sim->absorbanceAt(450) - 0.3)) < 0.01, qPrintable(QString::number(st.reading)));
        QVERIFY(r.d.gotoWavelength(460, &r.e));
        QVERIFY(r.d.readValue(&st, &r.e));
        QVERIFY2(std::abs(st.reading - (r.sim->absorbanceAt(460) - 0.3)) < 0.01, qPrintable(QString::number(st.reading)));
        Spectrum s;   // a scan against it: every point corrected
        QVERIFY2(r.d.scan(p, &s, {}, r.stop, &r.e), qPrintable(r.e));
        QCOMPARE(s.meta["zero"].toString(), QStringLiteral("baseline"));
        for (int i = 0; i < s.size(); ++i)
            QVERIFY2(std::abs(s.y[i] - (r.sim->absorbanceAt(s.x[i]) - 0.3)) < 0.01, qPrintable(QString::number(s.x[i])));
    }

    // The instrument leaves PC mode during a scan, or before its end frame: the link's end, at once.
    void linkEndedInScan() {
        Rig r(0.05);
        QVERIFY(r.connect());
        ScanParams p;
        p.startNm = 900;
        p.endNm = 300;
        p.stepNm = 1;
        p.speed = QStringLiteral("very slow");   // 6 s of points: stopped long before the end, also on a slow machine
        Spectrum s;
        QElapsedTimer t;
        t.start();
        QVERIFY(!r.d.scan(p, &s, [&r](int done, int, const Spectrum&) {
            if (done > 20) r.sim->setOption("unlink", true, nullptr);
        }, r.stop, &r.e));
        QVERIFY2(r.e.contains("ended the link"), qPrintable(r.e));
        QVERIFY(t.elapsed() < 5000);   // not the 15 s without points
        Rig a(1.0);   // 02 instead of 38 (from the simulator: an unlink from the progress call can come after the 38)
        a.sim->setOption("scan_end", "unlink_only", nullptr);
        QVERIFY(a.connect());
        p.speed.clear();
        p.startNm = 504;
        p.endNm = 500;
        QVERIFY(!a.d.scan(p, &s, {}, a.stop, &a.e));
        QVERIFY2(a.e.contains("ended the link"), qPrintable(a.e));
        QCOMPARE(s.size(), 5);
    }

    // Nothing of an earlier link counts after disconnecting or connecting again.
    void stateReset() {
        Rig r(0.1);
        QVERIFY(r.connect());
        QVERIFY(r.d.autoZero(&r.e));
        r.d.setBaselineData(Spectrum{{440, 460}, {0.1, 0.1}});
        QJsonObject lamps;
        QVERIFY(r.d.setLamp("d2", true, &lamps, &r.e));   // warming up
        r.d.disconnect();
        QVERIFY(std::isnan(r.d.zero()));
        QVERIFY(r.d.baselineData().isEmpty());
        QVERIFY2(r.d.connectInstrument(&lamps, &r.e), qPrintable(r.e));
        InstrumentStatus st;
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY2(st.ready, qPrintable(st.phase));   // no warm-up left over
        // the link ended, then connect again without disconnecting
        r.sim->setOption("unlink", true, nullptr);
        QTRY_VERIFY((r.d.pump(), r.d.linkEnded()));
        QVERIFY2(r.d.connectInstrument(&lamps, &r.e), qPrintable(r.e));
        QVERIFY(!r.d.linkEnded());
        QVERIFY(r.d.status(&st, &r.e));
        QVERIFY(st.ready);
    }

    // A key file that starts with a UTF-8 mark (Windows editors): its first section is read.
    void keyFileMark() {
        QTemporaryDir dir;
        QFile f(dir.path() + "/key.ini");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("\xEF\xBB\xBF[Instrument]\r\nIndex=1\r\n[Instrument 1]\r\nPASS1=WRONG\r\n[Instrument 2]\r\n"
                "PASS1=ALPHABETA1\r\nPASS2=GAMMA002\r\nPASS3=DELTA3\r\n");
        f.close();
        QStringList texts;
        QString e;
        QVERIFY2(readKeyTexts(f.fileName(), 0, &texts, &e), qPrintable(e));
        QCOMPARE(texts, (QStringList{"ALPHABETA1", "GAMMA002", "DELTA3"}));
    }

    void inTheSession() {
        Session s;
        const auto run = [&s](QJsonObject o) {
            const QJsonObject r = s.handle(o);
            if (!r["ok"].toBool()) return r["error"].toString();
            for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
            if (s.isBusy()) return QStringLiteral("still busy ");   // never the previous job's result
            return s.state()["last_ok"].toBool() ? QString() : s.state()["last_error"].toString() + " ";
        };
        QCOMPARE(run({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"time_scale", 0.01}}), QString());
        QVERIFY(s.isConnected());
        QCOMPARE(s.kind(), QStringLiteral("uv3100pc"));
        QCOMPARE(run({{"cmd", "set"}, {"start", 520}, {"end", 480}, {"step", 2}}), QString());
        QCOMPARE(run({{"cmd", "scan"}, {"no_baseline", true}}), QString());
        QCOMPARE(s.spectrum().size(), 21);
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 500}}), QString());
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
    }

    // The serial chosen (key file) and the one the instrument reports (0A): match, missing, mismatch, late, cleared.
    void serialIdentity() {
        QTemporaryDir dir;
        QFile f(dir.path() + "/key.ini");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("[Instrument]\r\nIndex=0\r\n[Instrument 1]\r\nSN1=XYZ0000001\r\nPASS1=FIRSTKEY01\r\nPASS2=FIRST002\r\nPASS3=FIRS03\r\n");
        f.close();
        struct Cleanup { ~Cleanup() { setNumbersFile(QString()); } } cleanup;
        setNumbersFile(dir.path() + "/vwr-instruments.ini");
        const auto rig = [&f](Rig& r, const QString& reported) {
            r.d.setKeyFile(f.fileName());
            r.sim->setOption("key_texts", QJsonArray{"FIRSTKEY01", "FIRST002", "FIRS03"}, nullptr);
            r.sim->setOption("text_0a", reported, nullptr);
        };
        QCOMPARE(serialMatch("xyz-0000001", "XYZ 0000001"), QStringLiteral("match"));
        QCOMPARE(serialMatch("XYZ0000001", ""), QStringLiteral("unknown"));
        QCOMPARE(serialMatch("", "XYZ0000001"), QStringLiteral("unknown"));
        QCOMPARE(serialMatch("XYZ0000001", "XYZ0000002"), QStringLiteral("mismatch"));
        {   // the same (written differently)
            Rig r;
            rig(r, "xyz-0000001");
            QJsonObject id;
            QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
            QCOMPARE(id["serial"].toString(), QStringLiteral("XYZ0000001"));
            QCOMPARE(id["selected_serial"].toString(), QStringLiteral("XYZ0000001"));
            QCOMPARE(id["reported_serial"].toString(), QStringLiteral("xyz-0000001"));
            QCOMPARE(id["text_0a"].toString(), QStringLiteral("xyz-0000001"));
            QCOMPARE(id["serial_match"].toString(), QStringLiteral("match"));
            QVERIFY(!id["prom"].toString().isEmpty());
            QCOMPARE(id["key_entry"].toInt(), 1);
            InstrumentStatus st;
            QVERIFY(r.d.status(&st, &r.e));
            QVERIFY(!st.extra.contains("warnings"));
        }
        {   // none reported: unknown; reported late: updated
            Rig r;
            rig(r, "");
            QJsonObject id;
            QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
            QCOMPARE(id["text_0a"].toString(), QString());
            QCOMPARE(id["reported_serial"].toString(), QString());
            QCOMPARE(id["serial_match"].toString(), QStringLiteral("unknown"));
            r.sim->setOption("send_0a", "XYZ0000002", nullptr);
            InstrumentStatus st;
            for (int i = 0; i < 50 && r.d.liveIdentity()["reported_serial"].toString().isEmpty(); ++i) r.d.status(&st, &r.e);
            QCOMPARE(r.d.liveIdentity()["reported_serial"].toString(), QStringLiteral("XYZ0000002"));
            QCOMPARE(r.d.liveIdentity()["serial_match"].toString(), QStringLiteral("mismatch"));
            QVERIFY(r.d.status(&st, &r.e));   // not blocking: a warning
            const QString w = st.extra["warnings"].toArray().last().toString();
            QCOMPARE(w, QStringLiteral("Serial mismatch: selected XYZ0000001, instrument reported XYZ0000002. Check the rear "
                                       "label and the selected instrument before measuring."));
            bool noted = false;
            for (const TrafficEntry& e : r.log.tail(100000)) noted = noted || e.text.contains("0A after connecting");
            QVERIFY(noted);
            r.d.disconnect();   // nothing of it stays
            QCOMPARE(r.d.liveIdentity()["reported_serial"].toString(), QString());
            QCOMPARE(r.d.liveIdentity()["serial_match"].toString(), QStringLiteral("unknown"));
            QVERIFY(!r.d.liveIdentity().contains("selected_serial"));
        }
        {   // a reply that is no serial (a model name): kept as text, not compared
            QCOMPARE(serialMatch("XYZ0000001", "UV-3100PC"), QStringLiteral("unknown"));
            QVERIFY(looksLikeSerial("ABC0000001") && looksLikeSerial("abc-0000001"));
            QVERIFY(!looksLikeSerial("UV-3100PC") && !looksLikeSerial("") && !looksLikeSerial("1234567890"));
            Rig r;
            rig(r, "UV-3100PC");
            QJsonObject id;
            QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
            QCOMPARE(id["text_0a"].toString(), QStringLiteral("UV-3100PC"));
            QCOMPARE(id["reported_serial"].toString(), QString());
            QCOMPARE(id["serial_match"].toString(), QStringLiteral("unknown"));
            InstrumentStatus st;
            QVERIFY(r.d.status(&st, &r.e));
            QVERIFY(!st.extra.contains("warnings"));
        }
        {   // another: mismatch at connect, warned in the log
            Rig r;
            rig(r, "XYZ0000009");
            QJsonObject id;
            QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
            QCOMPARE(id["serial_match"].toString(), QStringLiteral("mismatch"));
            bool warned = false;
            for (const TrafficEntry& e : r.log.tail(100000)) warned = warned || e.text.startsWith("Serial mismatch: selected XYZ0000001");
            QVERIFY(warned);
        }
        // the session: a late 0A updates the identity (and the log); disconnecting clears what was reported
        Session s;
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"time_scale", 0.01}})["ok"].toBool());
        for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
        QVERIFY(s.isConnected());
        QJsonObject idn = s.state()["identity"].toObject();
        QCOMPARE(idn["reported_serial"].toString(), QStringLiteral("XYZ0000001"));
        QCOMPARE(idn["serial_match"].toString(), QStringLiteral("unknown"));   // the simulator: no serial chosen
        QVERIFY(s.handle({{"cmd", "sim"}, {"key", "send_0a"}, {"value", "SIM0000042"}})["ok"].toBool());
        s.handle({{"cmd", "poll"}, {"interval_ms", 50}});
        for (int i = 0; i < 300 && s.state()["identity"].toObject()["reported_serial"].toString() != "SIM0000042"; ++i) QTest::qWait(10);
        QCOMPARE(s.state()["identity"].toObject()["reported_serial"].toString(), QStringLiteral("SIM0000042"));
        QCOMPARE(s.state()["identity"].toObject()["text_0a"].toString(), QStringLiteral("SIM0000042"));
        bool logged = false;
        for (const TrafficEntry& e : s.log()->tail(100000)) logged = logged || e.text.contains("reported serial SIM0000042");
        QVERIFY(logged);
        QVERIFY(s.handle({{"cmd", "disconnect"}})["ok"].toBool());
        QVERIFY(s.waitIdle(30000));
        idn = s.state()["identity"].toObject();
        QVERIFY(!idn.contains("reported_serial") && !idn.contains("text_0a") && !idn.contains("prom"));
        QCOMPARE(idn["serial_match"].toString(), QStringLiteral("unknown"));
    }

    // 09 00: one try, no retry, a plain message without the file's path
    void refusalText() {
        Rig r;
        r.sim->setOption("refuse_link", true, nullptr);
        QVERIFY(!r.connect());
        QCOMPARE(r.e, QStringLiteral("The instrument refused the PC link (09 00). Check the selected instrument and allow "
                                     "start-up to finish. For a fresh test, switch both units off, disconnect the A-102 "
                                     "cable, then restart the spectrophotometer."));
        QCOMPARE(r.sent().count(0x09), 1);
        // refused while the port was still being listened to (the instrument asked for the link, the answer 09 without
        // data was refused): that is the answer; the link data are not sent after it
        Rig a;
        a.sim->setOption("ask_link", true, nullptr);
        a.sim->setOption("refuse_link", true, nullptr);
        QVERIFY(!a.connect());
        QVERIFY2(a.e.startsWith("The instrument refused the PC link (09 00)."), qPrintable(a.e));
        QCOMPARE(a.sent(), QList<int>{0x09});
        QVERIFY(a.sim->commands()[0].data.isEmpty());
    }

    // The link's answer late in the start-up, after a long quiet time: waited for (to 60 s in all); a silent
    // instrument is still given up after one quiet window; Stop ends the wait.
    void lateLinkAnswer() {
        Rig r(0.1);   // windows of 0.4 s (4 s simulated), the 60 s cap 6 s
        r.sim->setOption("late_link", 15, nullptr);   // 1.5 s quiet after a first step
        QElapsedTimer t;
        t.start();
        QVERIFY2(r.connect(), qPrintable(r.e));
        QVERIFY(t.elapsed() >= 1000);
        QCOMPARE(r.sent().count(0x09), 1);
        Rig s(0.1);
        s.sim->setOption("off", true, nullptr);
        t.restart();
        QVERIFY(!s.connect());
        QVERIFY(s.e.contains("No answer"));
        QVERIFY(t.elapsed() < 1500);
        Rig c(0.1);
        c.sim->setOption("late_link", 50, nullptr);
        std::thread stopper([&c] {
            std::this_thread::sleep_for(std::chrono::milliseconds(1200));
            c.cancel = true;
        });
        t.restart();
        const bool linked = c.connect();
        stopper.join();   // before any check can leave the test
        QVERIFY(!linked);
        QCOMPARE(c.e, QStringLiteral("stopped"));
        QVERIFY(t.elapsed() < 2500);
    }

    // Listen only: nothing written, not even the driver's own answer to 00; every chunk and frame logged with its time.
    void listenOnly() {
        Rig r;
        r.io->setListenOnly(true);
        r.sim->setOption("ask_link", true, nullptr);   // the instrument asks for the link as the port opens
        std::atomic_bool stop{false};
        QString e;
        QVERIFY2(Session::listenLoop(r.io.get(), "uv3100pc", true, 0.5, stop, &e), qPrintable(e));
        QVERIFY(r.sim->received().isEmpty());
        QString all;
        for (const TrafficEntry& x : r.log.tail(100000)) {
            QVERIFY(x.kind != "out");
            all += x.text + "\n";
        }
        QVERIFY2(all.contains(QRegularExpression("listen \\+\\d+\\.\\d{3} s, gap \\d+\\.\\d{3} s: 5 bytes")), qPrintable(all));
        QVERIFY2(all.contains(QRegularExpression("listen \\+\\d+\\.\\d{3} s: frame FE 00 00 00 FE")), qPrintable(all));
        QVERIFY(all.contains("nothing sent"));
        // a driver on a listening port: its answers are refused, nothing reaches the instrument
        r.d.pump();
        QVERIFY(!r.connect());
        QVERIFY(r.sim->received().isEmpty());
        bool refused = false;
        for (const TrafficEntry& x : r.log.tail(100000)) refused = refused || x.text.startsWith("listen only: ");
        QVERIFY(refused);

        // the session: connect listen=SECONDS ends by itself; listen=1 until stop; no connection, nothing sent
        Session s;
        QVERIFY(s.handle({{"cmd", "select"}, {"instrument", "lambda750"}})["ok"].toBool());   // the last connection's
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"listen", 1.5}})["ok"].toBool());
        QCOMPARE(s.state()["job"].toString(), QStringLiteral("listen"));
        const QJsonObject listening = s.state()["listening"].toObject();   // what is listened to, apart from it
        QCOMPARE(listening["instrument"].toString(), QStringLiteral("uv3100pc"));
        QCOMPARE(listening["port"].toString(), QStringLiteral("sim:uv3100pc"));
        QVERIFY(listening["simulated"].toBool());
        for (int i = 0; i < 400 && s.isBusy(); ++i) QTest::qWait(10);
        QVERIFY(!s.isBusy());
        QVERIFY(!s.state().contains("listening"));
        QVERIFY(s.state()["last_ok"].toBool());
        QVERIFY(!s.isConnected());
        QVERIFY(s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"listen", 1}})["ok"].toBool());
        QTest::qWait(300);
        QVERIFY(s.isBusy());
        s.handle({{"cmd", "stop"}});
        for (int i = 0; i < 300 && s.isBusy(); ++i) QTest::qWait(10);
        QVERIFY(!s.isBusy());
        QString sl;
        for (const TrafficEntry& x : s.log()->tail(100000)) {
            QVERIFY(x.kind != "out");
            sl += x.text + "\n";
        }
        QVERIFY(sl.contains("listen only on simulator uv3100pc: nothing is sent, for 1.5 s"));
        QVERIFY(sl.contains("until stopped"));
        QVERIFY(sl.contains("(stopped)"));
        QVERIFY(sl.contains("listen: port closed"));
        QVERIFY(!s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"listen", "x"}})["ok"].toBool());
        const QJsonObject half = s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"listen", 0.5}});
        QVERIFY(!half["ok"].toBool());   // not "until stopped"
        QVERIFY2(half["error"].toString().contains("listen=SECONDS"), qPrintable(half["error"].toString()));
    }

    // The link data (from the key file) never reach a log, a note, printed output or a file: not as the texts, not as
    // bytes in hex (upper or lower case, with or without spaces), not coded with either table, not rendered. What
    // stays: the direction, the command, the time, the length and the outcome. Synthetic marker texts.
    void logPrivacy() {
        QTemporaryDir dir;
        QFile f(dir.path() + "/key.ini");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("[Instrument]\r\nIndex=0\r\n[Instrument 1]\r\nSN1=XYZ0000001\r\nPASS1=MARKQZJ001\r\nPASS2=MARKQZ02\r\n"
                "PASS3=MRKQ03\r\n");
        f.close();
        const QByteArray ld = linkData("MARKQZJ001", "MARKQZ02", "MRKQ03");
        const QByteArray plain = frame(kFromPc, 0x09, ld);
        QStringList markers{"MARKQZJ001", "MARKQZ02", "MRKQ03", "markqzj001"};
        for (const QByteArray& b : {ld, plain, code(plain, simulatorTable()), code(plain, instrumentTable())}) {
            for (const QByteArray& part : {b, b.mid(4, 8)}) {   // whole, and a piece of the data
                for (const QByteArray& h : {part.toHex(), part.toHex(' ')}) {
                    markers << QString::fromLatin1(h) << QString::fromLatin1(h).toUpper();
                }
                markers << TrafficLog::render(part);
            }
        }
        const auto leak = [&markers](const QString& text) {
            for (const QString& m : markers)
                if (text.contains(m, Qt::CaseSensitive)) return m;
            return QString();
        };
        const auto logText = [](const TrafficLog& log) {
            QString all;
            for (const TrafficEntry& e : log.tail(100000)) all += QJsonDocument(e.toJson()).toJson() + "\n";
            return all;
        };
        const auto readAll = [](const QString& path) {
            QFile g(path);
            return g.open(QIODevice::ReadOnly) ? QString::fromLatin1(g.readAll()) : QString();
        };

        // linked, then scanned and saved; refused by the instrument; refused here before sending
        Rig r;
        QVERIFY(r.log.setFile(dir.path() + "/ok/events.jsonl"));
        r.d.setKeyFile(f.fileName());
        r.sim->setOption("key_texts", QJsonArray{"MARKQZJ001", "MARKQZ02", "MRKQ03"}, nullptr);
        QJsonObject id;
        QVERIFY2(r.d.connectInstrument(&id, &r.e), qPrintable(r.e));
        QVERIFY(r.sim->received().contains(code(plain, simulatorTable())));   // it was sent
        ScanParams p;
        p.startNm = 510;
        p.endNm = 490;
        p.stepNm = 1;
        Spectrum sp;
        QVERIFY2(r.d.scan(p, &sp, {}, r.stop, &r.e), qPrintable(r.e));
        sp.meta["identity"] = id;
        QVERIFY(saveSpectrumFile(sp, dir.path() + "/saved.csv", &r.e));
        Rig w;
        QVERIFY(w.log.setFile(dir.path() + "/refused/events.jsonl"));
        w.d.setKeyFile(f.fileName());
        w.sim->setOption("refuse_link", true, nullptr);
        QVERIFY(!w.connect());
        QVERIFY(w.d.sendCmd(0x09, ld + ld.left(3), &w.e) == false);   // a wrong length: refused, not sent
        QVERIFY(w.e.contains("refused"));
        // the emulator's output: the PC's link frame, as the vendor program sends it
        Parser pc(instrumentTable(), kFromPc, pcCodes());
        const auto frames = pc.feed(code(plain, instrumentTable()));
        QCOMPARE(frames.size(), 1);
        const QString printed = vwr::logText(frames[0]);
        QCOMPARE(printed, QStringLiteral("09 (link), 31 data bytes, data hidden"));
        QCOMPARE(vwr::logText(Frame{kFromPc, 0x05, {}}), QStringLiteral("FE 01 05 00 04"));
        // the instrument's answer to the link is shown; one byte from the PC is not
        QCOMPARE(vwr::logText(Frame{kFromInstrument, 0x09, QByteArray(1, '\x01')}), QStringLiteral("FE 00 09 01 01 09"));
        QCOMPARE(vwr::logText(Frame{kFromPc, 0x09, QByteArray(1, '\x01')}), QStringLiteral("09 (link), 1 data bytes, data hidden"));

        const QString texts[] = {logText(r.log), logText(w.log), readAll(dir.path() + "/ok/events.jsonl"),
                                 readAll(dir.path() + "/refused/events.jsonl"), readAll(dir.path() + "/saved.csv"),
                                 QJsonDocument(id).toJson(), r.e, w.e, printed};
        for (const QString& t : texts) QVERIFY2(leak(t).isEmpty(), qPrintable("leaked: " + leak(t)));
        // what stays: direction, command, time, length, outcome
        bool sent = false, refused = false, notSent = false;
        for (const TrafficEntry& e : r.log.tail(100000))
            if (e.kind == "note" && e.text.startsWith("out: command 09 (link), 31 data bytes, 36 bytes, data hidden: sent")) {
                sent = true;
                QVERIFY(e.t > 1.7e9);
            }
        for (const TrafficEntry& e : w.log.tail(100000)) {
            if (e.kind == "note" && e.text.startsWith("out: command 09 (link), 31 data bytes, 36 bytes, data hidden: sent")) refused = true;
            if (e.kind == "note" && e.text.startsWith("refused, not sent: command 09, 34 data bytes, data hidden")) notSent = true;
        }
        QVERIFY(sent && refused && notSent);
        QVERIFY(readAll(dir.path() + "/ok/events.jsonl").contains("data hidden: sent"));
        QVERIFY(logText(w.log).contains("09 00: link refused"));
        // the link without data (an answer to 00 or FF) carries nothing of the file: logged as it is
        Rig a;
        a.d.setKeyFile(f.fileName());
        a.sim->setOption("key_texts", QJsonArray{"MARKQZJ001", "MARKQZ02", "MRKQ03"}, nullptr);
        a.sim->setOption("link_reply", 255, nullptr);
        QVERIFY2(a.connect(), qPrintable(a.e));
        QVERIFY(logText(a.log).contains(QString::fromLatin1(code(frame(kFromPc, 0x09), simulatorTable()).toHex())));
        QVERIFY(leak(logText(a.log)).isEmpty());
        // an echo of the link (a loopback, or an adapter that repeats it), split across reads: not in the log, the
        // memory or the file; what follows is logged as it is
        LoopTransport lp;
        TrafficLog ll;
        QVERIFY(ll.setFile(dir.path() + "/echo/events.jsonl"));
        lp.setLog(&ll);
        const QByteArray wire = code(plain, instrumentTable());
        QVERIFY(lp.sendHidden(wire, "command 09 (link), 31 data bytes"));
        lp.buf += QByteArray::fromHex("fe00010001");   // and something else after it
        QByteArray back;
        for (int i = 0; i < 20; ++i) back += lp.receive(0);
        QCOMPARE(back, wire + QByteArray::fromHex("fe00010001"));   // the driver gets every byte
        QStringList pieces;   // every 4 bytes of the wire, also those shorter than a read
        for (int i = 4; i + 4 <= wire.size(); ++i)
            for (const QByteArray& h : {wire.mid(i, 4).toHex(), wire.mid(i, 4).toHex(' ')})
                pieces << QString::fromLatin1(h) << QString::fromLatin1(h).toUpper();
        const auto leakPiece = [&](const QString& text) {
            for (const QString& m : pieces)
                if (text.contains(m)) return m;
            return leak(text);
        };
        const QString echoed = logText(ll) + readAll(dir.path() + "/echo/events.jsonl");
        QVERIFY2(leakPiece(echoed).isEmpty(), qPrintable("leaked: " + leakPiece(echoed)));
        QVERIFY(echoed.contains("36 bytes came back as sent (an echo of a hidden command), data hidden"));
        QList<QByteArray> ins;
        for (const TrafficEntry& e : ll.tail(1000))
            if (e.kind == "in") ins << e.bytes;
        QCOMPARE(ins, QList<QByteArray>{QByteArray::fromHex("fe00010001")});   // nothing else as data
        // an echo cut short and followed by something else, one that stalls, and one of a write that failed: the
        // start of the frame only as a number of bytes
        const auto incomplete = [&](bool failWrite, bool stall, const QString& file) {
            LoopTransport lt;
            TrafficLog tl;
            if (!tl.setFile(dir.path() + file)) return QStringLiteral("no log file");
            lt.setLog(&tl);
            lt.fail = failWrite;
            lt.sendHidden(wire, "command 09 (link), 31 data bytes");
            lt.buf.truncate(20);
            for (int i = 0; i < 5; ++i) lt.receive(0);
            if (stall) {
                QThread::msleep(550);
                lt.receive(0);
            } else {
                lt.buf = QByteArray::fromHex("fe00010001");
                for (int i = 0; i < 5; ++i) lt.receive(0);
            }
            const QString text = logText(tl) + readAll(dir.path() + file);
            if (!leakPiece(text).isEmpty()) return "leaked: " + leakPiece(text);
            if (!text.contains("in: 20 bytes like the start of a hidden command (an incomplete echo), data hidden"))
                return "no note: " + text;
            for (const TrafficEntry& e : tl.tail(1000))
                if (e.kind == "in" && e.bytes != QByteArray::fromHex("fe00010001")) return "data logged: " + text;
            return QString();
        };
        QCOMPARE(incomplete(false, false, "/cut/events.jsonl"), QString());
        QCOMPARE(incomplete(false, true, "/stall/events.jsonl"), QString());
        QCOMPARE(incomplete(true, true, "/failed/events.jsonl"), QString());
    }

    // A reading against a named blank uses that blank, not a newer auto zero; an uncorrected one uses neither.
    void namedBlankAndUncorrected() {
        Session s;
        const auto run = [&s](QJsonObject o) {
            const QJsonObject a = s.handle(o);
            if (!a["ok"].toBool()) return a["error"].toString();
            for (int i = 0; i < 3000 && s.isBusy(); ++i) QTest::qWait(10);
            if (s.isBusy()) return QStringLiteral("still busy ");
            return s.state()["last_ok"].toBool() ? QString() : s.state()["last_error"].toString() + " ";
        };
        const auto a450 = [&s] { return s.state()["readings"].toArray()[0].toObject(); };
        VwrSimulator ref;   // the simulator's sample without noise
        ref.setOption("sample", true, nullptr);
        const double total = ref.absorbanceAt(450), net = total - ref.emptyAt(450);
        QCOMPARE(run({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", "sim"}, {"time_scale", 0.01}}), QString());
        QCOMPARE(run({{"cmd", "set"}, {"start", 460}, {"end", 440}, {"step", 1}}), QString());
        QCOMPARE(run({{"cmd", "baseline"}}), QString());   // the empty beam
        const QString b = s.scanBlank().id;
        QVERIFY(!b.isEmpty());
        QVERIFY(s.handle({{"cmd", "sim"}, {"key", "sample"}, {"value", true}})["ok"].toBool());
        QCOMPARE(run({{"cmd", "goto"}, {"nm", 450}}), QString());
        QCOMPARE(run({{"cmd", "autozero"}}), QString());   // with the sample in the beam: zero = its absorbance
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 450}, {"blank_id", b}}), QString());
        QCOMPARE(a450()["blank_id"].toString(), b);
        QVERIFY2(std::abs(a450()["A"].toDouble() - net) < 0.02, qPrintable(QJsonDocument(a450()).toJson()));
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 450}, {"no_baseline", true}}), QString());
        QVERIFY(a450()["uncorrected"].toBool());
        QVERIFY2(std::abs(a450()["A"].toDouble() - total) < 0.02, qPrintable(QJsonDocument(a450()).toJson()));
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 450}}), QString());   // no blank named: the newest (the auto zero)
        QVERIFY2(std::abs(a450()["A"].toDouble()) < 0.02, qPrintable(QJsonDocument(a450()).toJson()));
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
    }

    // A reading against a named baseline with the grating up to one step past its end: that end, not NaN.
    void namedBaselineEnds() {
        Rig r;
        QVERIFY2(r.connect(), qPrintable(r.e));
        Spectrum b;
        b.x = {410.0, 405.0, 400.0};
        b.y = {0.25, 0.25, 0.25};
        r.d.setBaselineData(b);
        r.d.setReadingZero(VwrDriver::Zero::Baseline);
        const auto readAt = [&r](double nm) {
            InstrumentStatus st;
            if (!r.d.gotoWavelength(nm, &r.e) || !r.d.readValue(&st, &r.e)) return -1e9;
            return st.reading;
        };
        QVERIFY2(std::isfinite(readAt(399.9)), qPrintable(r.e));
        QVERIFY2(std::isfinite(readAt(410.1)), qPrintable(r.e));
        QVERIFY(std::isnan(readAt(399.5)));   // farther out: not this baseline's
    }

    // The instrument's end frame and the end of the link in one batch: the link's end is reported, the points kept.
    void linkEndsWithScanEnd() {
        Rig r;
        r.sim->setOption("scan_end", "unlink", nullptr);
        QVERIFY(r.connect());
        ScanParams p;
        p.startNm = 504;
        p.endNm = 500;
        p.stepNm = 1;
        Spectrum s;
        QVERIFY(!r.d.scan(p, &s, {}, r.stop, &r.e));
        QVERIFY2(r.e.contains("ended the link"), qPrintable(r.e));
        QCOMPARE(s.size(), 5);
    }

    // Listen only: an adapter sending garbage ends the capture as incomplete (the rest would be dropped unlogged).
    void listenGarbage() {
        GarbageTransport g;
        TrafficLog log;
        g.setLog(&log);
        g.setListenOnly(true);
        std::atomic_bool stop{false};
        QString e;
        QElapsedTimer t;
        t.start();
        QVERIFY(!Session::listenLoop(&g, "uv3100pc", false, 0, stop, &e));   // until stopped: ends all the same
        QVERIFY2(e.contains("garbage") && e.contains("capture ended"), qPrintable(e));
        QVERIFY(t.elapsed() < 5000);
    }

    // The emulator plays the instrument for the vendor program: frames coded with the instrument's table both ways.
    void simulatorWithInstrumentTable() {
        VwrSimulator sim;
        sim.setTimeScale(0.001);
        QVERIFY(sim.setOption("instrument_table", true, nullptr));
        sim.feed(code(frame(kFromPc, 0x09, linkData("SOMEKEY001", "SOMEK002", "SOME03")), instrumentTable()));
        Parser in(instrumentTable(), kFromInstrument, instrumentCodes());
        QVector<Frame> got;
        for (int i = 0; i < 20 && got.isEmpty(); ++i) got = in.feed(sim.take(50));
        QVERIFY(!got.isEmpty());   // the link's answer first (live readings follow)
        QCOMPARE(int(got[0].cmd), 0x09);
        QCOMPARE(got[0].data, QByteArray(1, '\1'));
    }

    // The command line: Ctrl+C (or terminate) ends listen=1 and prints what was captured.
    void listenStoppedFromCommandLine() {
#ifdef Q_OS_UNIX
        QProcess p;
        p.start(CLI_PATH, {"connect", "--instrument", "vwr", "--port", "sim", "--listen", "1", "--time-scale", "0.01"});
        QVERIFY(p.waitForStarted(5000));
        QTest::qWait(1500);
        QCOMPARE(p.state(), QProcess::Running);   // not ended by a time limit
        p.terminate();
        QVERIFY(p.waitForFinished(10000));
        const QString out = QString::fromUtf8(p.readAllStandardOutput());
        QVERIFY2(out.contains("(stopped)") && out.contains("listen: port closed"), qPrintable(out));
        QCOMPARE(p.exitCode(), 0);
#endif
    }

#ifdef Q_OS_LINUX
    // A real port (a pseudo-terminal): listening needs the operator's approval as connecting does, but gives none for
    // connecting; opened for reading only, without flow control and without setting RTS/DTR.
    void listenOnRealPort() {
        PtySim sim;
        QVERIFY(!sim.port.isEmpty());
        Session s;
        QJsonObject r = s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", sim.port}, {"listen", 1}});
        QVERIFY(!r["ok"].toBool());
        QVERIFY2(r["error"].toString().contains("yes=true"), qPrintable(r["error"].toString()));
        r = s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", sim.port}, {"listen", 1}, {"yes", true}});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QTest::qWait(300);
        QVERIFY(s.isBusy());
        s.handle({{"cmd", "stop"}});
        QVERIFY(s.waitIdle(10000));
        QVERIFY2(s.state()["last_ok"].toBool(), qPrintable(s.state()["last_error"].toString()));
        QString all;
        for (const TrafficEntry& x : s.log()->tail(100000)) {
            QVERIFY(x.kind != "out");
            all += x.text + "\n";
        }
        QVERIFY2(all.contains("for reading only") && all.contains("RTS and DTR not set"), qPrintable(all));
        QVERIFY2(all.contains("flow control none, RTS "), qPrintable(all));
        QVERIFY(s.approvedPorts().isEmpty());
        r = s.handle({{"cmd", "connect"}, {"instrument", "vwr"}, {"port", sim.port}});   // connecting: asked again
        QVERIFY(!r["ok"].toBool());
    }

    // The instrument reports another serial than the one chosen (at connect, or later): the blanks kept are not used.
    // The live instrument number follows the file when the number is given to another serial.
    void mismatchDropsBlanks() {
        PtySim sim;
        QVERIFY(!sim.port.isEmpty());
        QTemporaryDir dir;
        QFile f(dir.path() + "/key.ini");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("[Instrument]\r\nIndex=0\r\n[Instrument 1]\r\nSN1=XYZ0000001\r\nPASS1=FIRSTKEY01\r\nPASS2=FIRST002\r\nPASS3=FIRS03\r\n");
        f.close();
        struct Cleanup {
            ~Cleanup() {
                setKeyFile(QString());
                setNumbersFile(QString());
            }
        } cleanup;
        setNumbersFile(dir.path() + "/vwr-instruments.ini");
        Session s;
        s.setPollInterval(0);
        const auto run = [&s](QJsonObject o) {
            const QJsonObject a = s.handle(o);
            if (!a["ok"].toBool()) return a["error"].toString();
            if (!s.waitIdle(60000)) return QStringLiteral("still busy ");
            return s.state()["last_ok"].toBool() ? QString() : s.state()["last_error"].toString() + " ";
        };
        const QJsonObject conn{{"cmd", "connect"}, {"instrument", "vwr"}, {"port", sim.port}, {"key_ini", f.fileName()},
                               {"vwr_entry", 1}, {"yes", true}};
        const auto identity = [&s] { return s.state()["identity"].toObject(); };
        QCOMPARE(run(conn), QString());
        QCOMPARE(identity()["serial_match"].toString(), QStringLiteral("match"));
        // the number follows the file: given to this instrument, then to another
        QCOMPARE(run({{"cmd", "vwr_number"}, {"number", 3}, {"serial", "XYZ0000001"}}), QString());
        QCOMPARE(identity()["instrument_number"].toInt(), 3);
        QCOMPARE(run({{"cmd", "vwr_number"}, {"number", 3}, {"serial", "XYZ0000005"}}), QString());
        QVERIFY(!identity().contains("instrument_number"));
        QCOMPARE(run({{"cmd", "set"}, {"start", 520}, {"end", 480}, {"step", 2}}), QString());
        QCOMPARE(run({{"cmd", "baseline"}}), QString());
        const QString old = s.scanBlank().id;
        QVERIFY(!old.isEmpty());
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 500}, {"blank", true}}), QString());   // a blank reading, too
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
        const auto mismatchNotes = [&s] {
            int n = 0;
            for (const TrafficEntry& x : s.log()->tail(100000)) n += x.text.contains("serial mismatch: the blanks kept were dropped");
            return n;
        };
        const int notesBefore = mismatchNotes();
        // the same port and entry, another instrument behind it
        QVERIFY(sim.option("text_0a", "XYZ0000009"));
        QCOMPARE(run(conn), QString());
        QCOMPARE(identity()["serial_match"].toString(), QStringLiteral("mismatch"));
        QVERIFY(!s.scanBlank().valid);
        QVERIFY(s.background().isEmpty());
        QCOMPARE(mismatchNotes(), notesBefore + 1);   // told, although the other connection's blanks were dropped first
        QVERIFY(s.handle({{"cmd", "read_at"}, {"nm", 500}, {"blank_id", old}})["error"].toString().contains("not kept"));
        QCOMPARE(run({{"cmd", "read_at"}, {"nm", 500}}), QString());
        QVERIFY(!s.state()["readings"].toArray()[0].toObject().contains("blank_id"));
        // a blank taken on it is its own: not used for the instrument chosen
        QCOMPARE(run({{"cmd", "baseline"}}), QString());
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
        QVERIFY(sim.option("text_0a", "XYZ0000001"));
        QCOMPARE(run(conn), QString());
        QVERIFY(!s.scanBlank().valid);
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
        // late: nothing reported at connect, a blank taken, then another serial reported
        QVERIFY(sim.option("text_0a", ""));
        QCOMPARE(run(conn), QString());
        QCOMPARE(identity()["serial_match"].toString(), QStringLiteral("unknown"));
        QCOMPARE(run({{"cmd", "baseline"}}), QString());
        QVERIFY(s.scanBlank().valid);
        QCOMPARE(run({{"cmd", "goto"}, {"nm", 500}}), QString());
        QCOMPARE(run({{"cmd", "autozero"}}), QString());
        const auto zeroKept = [&s] { return s.state()["status"].toObject()["extra"].toObject().contains("zero"); };
        s.setPollInterval(50);
        for (int i = 0; i < 500 && !zeroKept(); ++i) QTest::qWait(10);
        QVERIFY(zeroKept());
        QVERIFY(sim.option("send_0a", "XYZ0000009"));
        s.setPollInterval(50);
        for (int i = 0; i < 500 && identity()["serial_match"].toString() != "mismatch"; ++i) QTest::qWait(10);
        QCOMPARE(identity()["serial_match"].toString(), QStringLiteral("mismatch"));
        QVERIFY(!s.scanBlank().valid);
        QVERIFY(s.background().isEmpty());
        bool noted = false;
        for (const TrafficEntry& x : s.log()->tail(100000)) noted = noted || x.text.contains("take a new blank");
        QVERIFY(noted);
        for (int i = 0; i < 500 && zeroKept(); ++i) QTest::qWait(10);
        QVERIFY(!zeroKept());   // nor the auto zero taken on it
        s.setPollInterval(0);
        QCOMPARE(run({{"cmd", "disconnect"}}), QString());
    }
#endif
};

QTEST_GUILESS_MAIN(TestVwr)
#include "test_vwr.moc"
