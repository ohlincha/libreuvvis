#pragma once
// VWR UV-3100PC (single beam, 190 to 1100 nm) over its USB serial port (CP210x, 38400 8N1). Protocol:
// protocols/vwr-uv-3100pc.md. Worked out from the vendor program's code; checked on two instruments (link, baseline,
// scans, single wavelengths).
//
//   frame:  FE addr cmd len data[len] sum     addr 01 from the PC, 00 from the instrument; sum = low byte of the rest
//   on the wire every byte (FE and sum too) is replaced through a 256-byte table that is its own inverse.
// The table is built in (instrumentTable). The link command (09) carries data made from one entry of the vendor's key
// file of the user's own installation (core/vwrlink.h); the entry is the instrument's (keyEntries, instrument numbers
// below). The simulator uses a table of its own.
#include "core/driver.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QMap>
#include <QSet>
#include <QVector>
#include <array>
#include <functional>
#include <random>

class TestVwr;   // (tests: the refusal of a command before it is sent)

namespace uvvis {

namespace vwr {

using Table = std::array<quint8, 256>;
constexpr int kMaxData = 64;
constexpr quint8 kFromPc = 0x01, kFromInstrument = 0x00;
// Error prefix of a connect stopped by a start-up question, followed by its number (7 or 14), ": " and the text (the
// window offers "No" for that question and connects again with answer_no=<number>).
inline constexpr const char* kQuestion = "instrument question ";

bool isInvolution(const Table& t);         // t[t[x]] == x for every x
bool isKnownTable(const Table& t);         // the SHA-256 of the instrument's table (the simulator's is exempt)
const Table& instrumentTable();            // the instrument's table (built in)
Table simulatorTable();                    // a table of LibreUVVis's own, for the simulator and the tests

QByteArray frame(quint8 addr, quint8 cmd, const QByteArray& data = QByteArray());   // plain, with its sum
QByteArray code(const QByteArray& bytes, const Table& t);                           // either direction
QByteArray u32(quint32 v);
QByteArray u16(quint16 v);

struct Frame {
    quint8 addr = 0, cmd = 0;
    QByteArray data;
};

// Splits wire bytes into frames: decoded, from FE on, the address expected, len at most 64, the sum right, the code
// known. Anything else is skipped byte by byte and counted, as the vendor program drops it without a reply.
class Parser {
public:
    Parser(const Table& t, quint8 addr, const QSet<quint8>& known) : m_t(t), m_addr(addr), m_known(known) {}
    QVector<Frame> feed(const QByteArray& wire);
    qint64 skipped() const { return m_skipped; }
    void setTable(const Table& t) { m_t = t; m_buf.clear(); }

private:
    Table m_t;
    quint8 m_addr;
    QSet<quint8> m_known;
    QByteArray m_buf;   // decoded
    qint64 m_skipped = 0;
};
// A frame for logs and printed output: the plain frame in hex ("FE 01 05 00 04"); the link frame with data (09, made
// from the user's key file) only as "09 (link), 31 data bytes, data hidden", without its data or sum.
QString logText(const Frame& f);
const QSet<quint8>& instrumentCodes();   // what the instrument sends
const QSet<quint8>& pcCodes();           // what the vendor program sends

// A reading (22 live, 3F scan point). One channel: len 8 or 10, S float, R u16, 2 bytes, [nm u16]; two channels:
// len 12 or 14, S float, R float, g1 u16, g2 u16, [nm u16]. nm is NaN without the field.
struct Reading {
    double s = NAN, r = NAN, g1 = 1, g2 = 1, nm = NAN;
    bool two = false;   // the two-channel layout
    // S/R; two channels, live (22): S x g2 / (R x g1), scan point (3F): S/R. Factors outside 1 to 55000 count as 1.
    double transmittance(bool scanPoint = false) const;
    double absorbance(bool scanPoint = false) const;   // 2 - log10(100 T); T = 0 gives 5
};
bool parseReading(const QByteArray& data, Reading* r);

// The scan speed is the instrument's filter (time constant): 5, 10, 30, 50.
struct Speed { quint8 filter; const char* name; };
const QVector<Speed>& speeds();
const QVector<double>& steps();   // nm

// The start-up steps the instrument reports (06 n), in words; n = 7 and 14 are questions to the operator.
QString startupText(int n);
bool isStartupQuestion(int n);

// The allowlist: cmd + data. Only the forms in the protocol file's list (link, unlink, questions, lamps, go to, zero,
// scan settings and start, stop); never reset, calibrations, slit, cell, stored files.
bool checkCommand(const QByteArray& body, QString* why);

// The vendor's key file of the user's installation (setting vwr/key_ini).
void setKeyFile(const QString& keyIni);
QString keyIni();
// The key file chosen by the operator or a remote client: set and stored through the store (the settings).
void chooseKeyFile(const QString& keyIni);

// The key file found by itself when none is set. The vendor program (UV-Vis Analyst) keeps it in its config folder;
// only its usual places on Windows are looked at: <Program Files (x86) or Program Files>\UV-Vis Analyst\config, the
// same one folder deeper (<Program Files>\*\UV-Vis Analyst\config), C:\UV-Vis Analyst\config. Nowhere else, and
// nothing on Linux or macOS. LIBREUVVIS_VWR_SEARCH_ROOT (for tests) stands in for all of those roots.
inline constexpr const char* kKeyFileName = "macroeasy.uva.key.uvs.ini";
QStringList keyFileCandidates();   // in the order looked at
QString findKeyFile();             // the first that exists, "" if none
// The key file to use: the one set, else the one found (then set, and stored through the store: the settings). "".
QString usableKeyIni();
void setKeyFileStore(const void* owner, std::function<void(const QString&)> store);
void clearKeyFileStore(const void* owner);   // only if owner's store is the one set

// A plain reader of a Windows ini file: section and key names in lower case.
QMap<QString, QMap<QString, QString>> readIni(const QByteArray& bytes);

// The entries of the key file: entry number (section "Instrument N", N from 1) and the serial number written there
// (SN1, as on the label at the back of the instrument). index: the file's own [Instrument] Index + 1
// (the entry the vendor program uses), 0 if none. false and a plain message if the file cannot be read.
struct KeyEntry {
    int entry = 0;
    QString serial;
};
// Only entries with all three link texts are listed (one without them cannot link).
bool keyEntries(const QString& iniPath, QVector<KeyEntry>* entries, int* index, QString* error);
// The same from the file's bytes read once (connect reads the link texts and the serial from one reading).
bool readKeyFile(const QString& iniPath, QByteArray* bytes, QString* error);
void keyEntriesOf(const QMap<QString, QMap<QString, QString>>& ini, QVector<KeyEntry>* entries, int* index);
QString plainSerialOf(const QString& serial);   // letters and digits, upper case (as the serials are compared)
// The instrument's answer to 0A is its serial number (as on the rear label, letters then digits). Text that does not
// look like one (a model name, nothing) says nothing about which instrument it is.
bool looksLikeSerial(const QString& reported);
// The serial number chosen (from the key file) against the one the instrument reported (0A): "match", "mismatch",
// or "unknown" when either is empty or the reply does not look like a serial. Compared as plainSerialOf.
QString serialMatch(const QString& selected, const QString& reported);
// The warning for a mismatch (non-blocking): "Serial mismatch: selected X, instrument reported Y. ..."
QString serialMismatchText(const QString& selected, const QString& reported);

// The instrument numbers (written on the front of each instrument) and the serial number each belongs to. Kept in
// a file of this computer (vwr-instruments.ini next to the settings), never in the program: learned the first time an
// instrument links, or set from outside. number -> serial.
void setNumbersFile(const QString& path);
QString numbersFile();
QMap<int, QString> instrumentNumbers();
bool setInstrumentNumber(int number, const QString& serial, QString* error);   // number 0: forget that serial's number
int numberOf(const QString& serial);                                           // 0: not known
// The key entry last linked on a port (0: none), kept in the same file; and the entry of an instrument number (0 and a
// plain message if the number or its serial is not known).
int rememberedEntry(const QString& port);
void rememberEntry(const QString& port, int entry);
int entryForNumber(int number, const QString& iniPath, QString* error);
// The key entry a connect uses: entry if given, else that of the instrument number (serial: its serial number, to
// be checked against the file when linking), else on a real port the entry last linked there, else 0 (the file's
// own). -1 and a plain message if the number is not known.
int connectEntry(int entry, int number, bool sim, const QString& port, const QString& iniPath, QString* serial,
                 QString* error);

// What the connect list shows for one key entry: "Instrument 2  —  ABC0000002", or the serial alone when no number is
// known. The list: numbered entries first (by number), then the rest (by entry).
struct InstrumentChoice {
    int entry = 0, number = 0;
    QString serial, label;
};
QVector<InstrumentChoice> instrumentChoices(const QVector<KeyEntry>& entries);

}  // namespace vwr

class VwrDriver : public Driver {
public:
    QString kind() const override { return QStringLiteral("uv3100pc"); }
    QString displayName() const override { return QStringLiteral("VWR UV-3100PC"); }
    SerialSettings serialSettings() const override;
    Capabilities capabilities() const override;
    QStringList connectPlan() const override;
    QStringList scanPlan(const ScanParams& p) const override;
    bool checkCommand(const QByteArray& command, QString* why) const override { return vwr::checkCommand(command, why); }

    bool connectInstrument(QJsonObject* identity, QString* error) override;
    void disconnect() override;   // stop if a scan runs, then unlink (01)
    bool status(InstrumentStatus* st, QString* error) override;
    bool readValue(InstrumentStatus* st, QString* error) override;   // the next live reading
    bool validate(const ScanParams& p, QString* error) const override;
    QStringList fitParams(ScanParams* p, const QString& chosen = QString()) const override;
    double estimateScanSeconds(const ScanParams& p) const override;
    bool scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
              QString* error) override;
    bool autoZero(QString* error) override;   // 16, and the next live reading becomes the zero of the readings
    bool baseline(const ScanParams& p, const ProgressFn& progress, const std::atomic_bool& stop, QString* error) override;
    Spectrum baselineData() const override { return m_baseline; }
    void setBaselineData(const Spectrum& s) override { m_baseline = s; }
    bool gotoWavelength(double nm, QString* error) override;
    bool setLamp(const QString& key, bool on, QJsonObject* state, QString* error) override;
    void pump() override { receive(0); }
    bool linkEnded() const override { return m_linkEnded; }   // left PC mode after connecting
    // text_0a (the 0A reply, "" if none yet) and reported_serial (the same if it looks like a serial, else ""), selected_serial (the key file's serial chosen, if
    // any), serial_match, prom (once 05 was answered)
    QJsonObject liveIdentity() const override;

    // A time series at the present wavelength, as the vendor program takes it: the latest live reading at each tick of
    // a timer of stepS seconds (the first at once). x = time (s), y = A.
    bool kinetics(double stepS, int points, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
                  QString* error);

    // The key file (default: vwr::keyIni()). With the simulator it is used only when required or chosen here; otherwise
    // the simulator links with texts of its own.
    void setKeyFile(const QString& keyIni) { m_ini = keyIni; m_ownFiles = true; }
    // The key file's entry for this instrument (1 to 12; 0: the file's own Index). One entry, one try per connect: the
    // instrument stops answering after about five refused links until it is switched off and on.
    void setKeyEntry(int entry) { m_entry = entry; }
    // The serial number the operator chose with that entry: connect refuses, before sending anything, if the key file
    // now has another serial there (the file replaced since the choice).
    void setExpectedSerial(const QString& serial) { m_expectSerial = serial; }
    // The operator chose "No" for start-up question 7 (recalibrate) or 14 (initialise the file system): connect sends one
    // F2 when the instrument asks exactly that question, and the permission is used up. Another question, or the same
    // one again, needs a new choice. "Yes" (F1) is never sent.
    void setAnswerNo(int question) { m_answerNo = isQuestionCode(question) ? question : 0; }
    // The operator chose "No" to a question the instrument asks after connecting (status() and ready() fail with
    // vwr::kQuestion and its number): one F2 now, if it still asks exactly that question.
    bool answerNo(int question, QString* error);
    // The scan settings sent (30) right after the link, as the vendor program does; invalid ones are not used.
    void setScanSettings(const ScanParams& p);
    void setRequireVendorFiles(bool on) { m_requireVendor = on; }   // tests: the simulator, but with the vendor files
    int channels() const { return m_channels; }
    double zero() const { return m_zero; }
    void clearZero();   // the auto zero forgotten (another instrument than the one chosen reported its serial)
    // What corrects the live readings: Newest (the auto zero where it was taken when newer than the baseline scan, else
    // the baseline scan there, else the auto zero), Baseline (the baseline scan only: a reading against a named blank;
    // NaN where it has none), None (an uncorrected reading). Set by the session for one job.
    enum class Zero { Newest, Baseline, None };
    void setReadingZero(Zero z) { m_zeroMode = z; }

private:
    friend class ::TestVwr;
    int scaled(int ms) const;
    static bool isQuestionCode(int n) { return n == 7 || n == 14; }
    bool sendCmd(quint8 cmd, const QByteArray& data, QString* error);
    bool connectLink(QJsonObject* identity, QString* error);
    bool linkFollowUp(QString* error);   // after 09 01, in connect only: 0A, 05, 07, 10, then 30
    static bool linkLost(QString* error);
    bool answerQuestion(QString* error);   // F2 to m_question if the operator allowed it, else the question as error
    static QString questionError(int q);   // vwr::kQuestion, the number, ": ", the text
    bool stepShown() const;                // a start-up step to show (less than 5 s old)
    void receive(int ms);
    void listen(int ms);
    void handle(const vwr::Frame& f);
    bool waitFor(const std::function<bool()>& done, int ms, QString* error, const QString& what);
    bool ready(QString* error);      // linked, no question, no lamp warm-up, idle (as the vendor program)
    // the next live reading; a set stop flag ends the wait at once (true, with *r untouched)
    bool freshReading(vwr::Reading* r, QString* error, const std::atomic_bool* stop = nullptr);
    void resetState();               // nothing of an earlier link counts (connect, disconnect)
    bool rawScan(const ScanParams& p, bool isBaseline, Spectrum* out, const ProgressFn& progress,
                 const std::atomic_bool& stop, QString* error);
    double baselineAt(double nm) const;
    // a live reading's correction: the auto zero within 0.1 nm of where it was taken (when newer than the baseline
    // scan), else the baseline there, else the auto zero, else 0 (as m_zeroMode says: see setReadingZero)
    double zeroAt(double nm) const;
    void fill(InstrumentStatus* st) const;
    QJsonObject lampState() const;

    vwr::Table m_table{};
    vwr::Parser m_parser{vwr::Table{}, vwr::kFromInstrument, vwr::instrumentCodes()};
    QString m_ini, m_expectSerial;
    QString m_selectedSerial;        // the serial of the key entry used for the link ("": simulator, or none)
    int m_entry = 0;
    bool m_ownFiles = false, m_requireVendor = false;
    int m_answerNo = 0;              // the question the operator allowed one "No" to (0: none)
    bool m_linked = false;
    int m_linkReply = -1;            // last 09 value (FF is answered at once and not kept)
    int m_linkAgain = 0;             // 09 FF received
    qint64 m_framesIn = 0;   // every frame handled (the link waits on while the instrument still talks)
    bool m_connecting = false;       // inside connectInstrument()
    bool m_disconnecting = false;    // inside disconnect()
    bool m_linkEnded = false;        // the instrument ended the link after connecting (01, 02, 09 00)
    quint32 m_set[3] = {8000, 4000, 10};   // scan settings sent after the link: high, low, step (nm x 10)
    quint8 m_setFilter = 5;
    int m_channels = 1;
    quint32 m_version = 0;
    bool m_versionSeen = false;
    QString m_text07, m_text0A;
    int m_progress = -1;             // last start-up step reported (-1: none); information only
    int m_question = 0;              // a start-up question (7, 14) not answered yet
    qint64 m_steps = 0;              // 06 frames received
    QElapsedTimer m_lastStep;
    QMap<int, int> m_items;          // 10 item value
    bool m_warnRange = false, m_warnD2 = false;   // 10 0A, 10 0B: events, whatever the value
    qint64 m_lampSeq[2] = {0, 0};    // valid 11 answers per lamp (0 deuterium, 1 tungsten)
    int m_d2 = -1, m_w = -1;         // lamps: -1 not known
    QElapsedTimer m_d2On;            // since the switch-on command for the deuterium lamp was sent
    double d2WaitS() const;          // seconds of the 30 s after switching on still to go (0: none)
    double m_lastNm = NAN;           // last position the instrument reported (NaN: unknown, or searching)
    bool m_searching = false;        // it reported 20000 or more
    qint64 m_posSeq = 0;             // positions reported (17/18, or 22 with nm)
    QSet<int> m_acks;                // FF cmd received
    vwr::Reading m_live;
    qint64 m_liveCount = 0;
    QElapsedTimer m_liveAge;         // since the last live reading
    double m_zero = NAN, m_zeroNm = NAN;
    Zero m_zeroMode = Zero::Newest;
    bool m_zeroNewer = false;        // the auto zero was taken after the last baseline scan
    // scan
    bool m_scanning = false, m_scanStarted = false, m_scanEnded = false;
    int m_expected = 0;              // points of the running scan; one more ends it
    QVector<vwr::Reading> m_points;
    Spectrum m_baseline;
};

// Answers as the vendor program expects the instrument to (protocols/vwr-uv-3100pc.md), with a table of its own.
// Live readings 10 per second, the grating at 200 nm/s, 50 scan points per second (guesses, no instrument seen yet).
// Synthetic sample: a band at 450 nm (A 0.8, 30 nm wide) on 0.05; the empty beam has a small sloping absorbance.
// Options besides the common ones: "cold" (reports the start-up steps after the link), "step_s" (between the steps,
// 0.2 s), "ask" (7 or 14: that question now, after connecting), "drop_link" ("01", "02", "09": ends the link that
// way when asked 10), "relink" (an unsolicited 09 01 now), "unlink" (02 now), "live_nm" (false: one-channel live readings without
// wavelength), "question" (7 or 14: the
// start-up stops at that question; a list [7, 14]: one after the other, each after an F2), "refuse_link" (09 00),
// "text_0a" (the answer to 0A: the serial, default "XYZ0000001"; "": no answer), "send_0a" (an unsolicited 0A with this text now),
// "late_link" (seconds: a start-up step at once, then the link's answer this late, nothing in between),
// "link_reply" (this answer to the link data, e.g. 255: then 09 without data links), "ask_link" (00 once the port is
// open), "mute_after_no" (silent after an F2), "warnings" (status
// 0A and 0B with the value 0), "lamp_reply" ("none", "wrong"), "scan_end" ("point", "extra"),
// "instrument_table" (true: the instrument's own table both ways, for the vendor program), "scan_end" also "unlink"
// (02 with the end frame) and "unlink_only" (02 instead of it), "point_nm" (false: scan points without wavelength), "goto" ("ff_only", "wrong_stop"), "channels" (2: the two-channel
// layout), "off" (no answer), "key_texts" (three texts: the link data must be made from these), "no_ff" (goto never
// reports arrival).
class VwrSimulator : public Simulator {
public:
    QString kind() const override { return QStringLiteral("uv3100pc"); }
    double absorbanceAt(double nm) const;     // sample and empty beam, without noise
    double emptyAt(double nm) const;          // the empty beam alone
    bool setOption(const QString& key, const QJsonValue& value, QString* error) override;
    QJsonValue option(const QString& key) const override;
    QVector<vwr::Frame> commands() const { return m_commands; }   // the valid frames the PC sent, the last 4000+ (tests)

protected:
    void onBytes(const QByteArray& bytes) override;
    void advance() override;

private:
    void reply(quint8 cmd, const QByteArray& data = QByteArray(), double delay = 0.002);
    void handle(const vwr::Frame& f);
    QByteArray reading(double nm10, bool scanPoint = false);

    vwr::Table m_table = vwr::simulatorTable();
    vwr::Parser m_parser{vwr::simulatorTable(), vwr::kFromPc, vwr::pcCodes()};
    QVector<vwr::Frame> m_commands;
    bool m_linked = false, m_cold = false, m_refuse = false, m_off = false, m_noFf = false;
    QVector<int> m_questions;   // start-up questions still to come (7, 14)
    double m_stepS = 0.2;       // between start-up steps
    bool m_liveNm = true;       // live readings (one channel) with their wavelength
    QString m_dropLink;         // "01", "02", "09": ends the link that way when asked 10
    bool m_waiting = false;     // at the first of them, until F2
    int m_linkReply = -1;       // a set answer to the link data (FF, 00, other), -1: as the key texts say
    bool m_askLink = false, m_muteAfterNo = false, m_warnings = false;
    QString m_lampReply;        // "none": no answer to 11; "wrong": the other state
    QString m_scanEndMode;      // "point": a point after the last instead of 38; "extra": points after 38
    bool m_pointNm = true;      // scan points with their wavelength
    int m_channels = 1;
    QString m_gotoMode;         // "ff_only": FF 17 without positions; "wrong_stop": 5 nm off
    QStringList m_keyTexts;
    QString m_text0A = QStringLiteral("XYZ0000001");   // synthetic, as entry 1 of the tests' key files
    double m_lateLink = 0;
    int m_nm = 5000, m_target = -1;   // nm x 10
    int m_d2 = 1, m_w = 1;
    double m_nextTick = -1;
    bool m_scanning = false;
    int m_scanNm = 0, m_scanEnd = 0, m_scanStep = 10;
    double m_nextPoint = 0;
    quint32 m_set[3] = {7000, 5000, 10};
    quint8 m_filter = 5;
    std::mt19937 m_rng{3100};
};

}  // namespace uvvis
