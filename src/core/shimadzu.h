#pragma once
// Shimadzu UV-2101PC over RS-232 (9600 7O1, RTS and DTR on). Protocol: protocols/shimadzu-uv-2101pc.md.
//
// Link layer (seen in the vendor program's traffic):
//   PC: ENQ   instrument: ACK   PC: <payload><checksum>NUL   instrument: ACK
//   then, for a command with an answer:  instrument: ENQ, PC: ACK, one or more <payload><checksum>NUL (each ACKed
//   by the PC), EOT (ACKed);  without an answer: instrument: EOT when the action is done (ACKed).
//   checksum = (sum(payload) & 0x3F) | 0x40.  Bit 7 of received bytes is parity and is stripped.
#include "core/driver.h"

#include <QByteArray>
#include <QHash>
#include <QVector>
#include <deque>
#include <random>

namespace uvvis {

namespace shimadzu {

constexpr char NUL = 0x00, EOT = 0x04, ENQ = 0x05, ACK = 0x06, NAK = 0x15, ESC = 0x1b;

char checksum(const QByteArray& payload);
QByteArray frame(const QByteArray& payload);           // payload + checksum + NUL

struct Token {
    enum Type { Enq, Ack, Eot, Nak, Esc, Frame, BadFrame } type;
    QByteArray payload;   // Frame/BadFrame: the payload without checksum
};

// Splits a byte stream into link-layer tokens. Keeps partial frames between feeds.
class Parser {
public:
    QVector<Token> feed(const QByteArray& bytes);
    void reset() { m_buf.clear(); }

private:
    QByteArray m_buf;
};

// Hex wavelength in tenths of a nm, 4 digits ("1f40" = 800.0 nm). The PC wrote W lower case and L/M upper case.
QByteArray wavelengthHex(double nm, bool upperCase);
bool parseWavelengthHex(const QByteArray& hex4, double* nm);
// A signed 24-bit value in 6 hex digits ("FFFF23" = -221). value / 65536 = absorbance (seen for L scan data).
bool parseSigned24(const QByteArray& hex6, qint32* value);
inline double toAbsorbance(qint32 v) { return v / 65536.0; }
QByteArray signed24Hex(qint32 v);

// "self-test 3/12 RAM check: passed" for an I<step><result> frame; empty for anything else.
QString selfTestStep(const QByteArray& frame);

// The instrument-parameter block for these settings (keys as in capabilities().settings), as UVPC sends it.
QVector<QByteArray> settingsCommands(const QJsonObject& s);
// Command forms the vendor program was seen to send (exact payloads, or W/L/M with wavelengths in range).
bool checkPayload(const QByteArray& payload, QString* why);

// Settings seen on the wire on 2026-12-01 (all values of each were sent by the vendor program):
//   data interval: last digit of L, 1..6 = 0.05, 0.1, 0.2, 0.5, 1.0, 2.0 nm
//   slit: S0..S7 = 0.1, 0.2, 0.3, 0.5, 0.8, 1.0, 2.0, 5.0 nm (S8, S9 are "(02)", "(05)": meaning unknown, not offered)
//   scan speed: J1..J4 = fast, medium, slow, very slow
const QVector<double>& intervals();
const QVector<double>& slits();
const QStringList& speeds();
int intervalCode(double nm);          // 1..6, 0 if not one of them
int slitCode(double nm);              // 0..7, -1 if not one of them
int speedCode(const QString& name);   // 1..4 ("" = fast, as the vendor's default), 0 if unknown

}  // namespace shimadzu

class ShimadzuDriver : public Driver {
public:
    QString kind() const override { return QStringLiteral("uv2101pc"); }
    QString displayName() const override { return QStringLiteral("Shimadzu UV-2101PC"); }
    SerialSettings serialSettings() const override;
    Capabilities capabilities() const override;
    QStringList connectPlan() const override;
    QStringList scanPlan(const ScanParams& p) const override;
    bool checkCommand(const QByteArray& command, QString* why) const override;

    bool connectInstrument(QJsonObject* identity, QString* error) override;
    bool status(InstrumentStatus* st, QString* error) override;
    bool validate(const ScanParams& p, QString* error) const override;
    double estimateScanSeconds(const ScanParams& p) const override;
    bool scan(const ScanParams& p, Spectrum* out, const ProgressFn& progress, const std::atomic_bool& stop,
              QString* error) override;
    bool autoZero(QString* error) override;
    bool baseline(const ScanParams& p, const ProgressFn& progress, const std::atomic_bool& stop, QString* error) override;
    bool gotoWavelength(double nm, QString* error) override;
    bool readValue(InstrumentStatus* st, QString* error) override;
    bool applySettings(const QJsonObject& values, QJsonObject* now, QString* error) override;
    bool setLamp(const QString& key, bool on, QJsonObject* state, QString* error) override;
    void pump() override;

    // One transaction: optional ESC, ENQ/ACK, the frame, then answers until EOT. Frames are passed to onFrame
    // as they arrive (and collected in replies). quietMs: the longest silence allowed while waiting.
    // stop: when it becomes true while frames stream in, the next frame is answered with ESC ENQ instead of ACK
    // (the vendor program's Stop); *stopped is then set and the command ends after the instrument's ACK.
    bool command(const QByteArray& payload, QVector<QByteArray>* replies, int quietMs, QString* error,
                 bool esc = false, const std::function<void(const QByteArray&)>& onFrame = {},
                 const std::atomic_bool* stop = nullptr, bool* stopped = nullptr);

private:
    bool nextToken(shimadzu::Token* t, int timeoutMs);
    void ackUnsolicited(const shimadzu::Token& t);
    bool query(const QByteArray& payload, QByteArray* answer, QString* error);
    shimadzu::Parser m_parser;
    std::deque<shimadzu::Token> m_tokens;
    bool waitSelfTest(QString* error);
    QString m_selfTest;   // last I<step><result> frame
    QString m_firmware;   // "Rev.A(7D 4F)" from I@... during Photometer On
    // Instrument parameters (Configure > Instrument in UVPC). Start: Frankie's vendor settings (2026-12-01 recording);
    // the instrument keeps what the vendor program last sent, so these are only known once LibreUVVis has sent them.
    QJsonObject m_settings{{"source_change_nm", 360.0}, {"detector_change_nm", 830.0},
                           {"sr_exchange", "normal"}, {"detector", "pm"}};
    bool m_settingsSent = false;
};

// Answers like the UV-2101PC did in the recording; spectra are synthetic (a band near 520 nm with a sample in).
class ShimadzuSimulator : public Simulator {
public:
    ShimadzuSimulator();
    QString kind() const override { return QStringLiteral("uv2101pc"); }
    double absorbanceAt(double nm) const;   // what the simulated sample gives (without noise)
    // "power_on": true starts the 12-step self-test as after Photometer On (I B0 .. I M0, about 270 s).
    // "cold": true = photometer not initialised (ESC EOT answered with NAK; Photometer On needed).
    // "self_test_s": seconds between self-test steps (default 22.5, as seen).
    bool setOption(const QString& key, const QJsonValue& value, QString* error) override;

protected:
    void onBytes(const QByteArray& bytes) override;

private:
    struct Item { QByteArray bytes; double delay; };
    void handle(const QByteArray& payload);
    void reply(const QVector<QByteArray>& frames, double firstDelay, double between = 0.012);
    void sendNext();
    shimadzu::Parser m_parser;
    std::deque<Item> m_script;     // waiting for the PC's ACK between items
    double m_stepS = 22.5;
    bool m_waitAck = false;
    int m_wl = 8000;               // tenths of nm
    bool m_baseline = false;
    bool m_wiOn = true, m_d2On = true;
    bool m_initialised = true;     // false: as after power-on, until C/A/B/I (Photometer On)
    bool m_hung = false;           // Y sent before initialisation: the real instrument stops answering
    bool m_esc = false;            // the last token was ESC
    bool m_streaming = false;      // L data frames are going out (ESC ENQ instead of ACK stops them)
    int m_interval = 4;
    std::mt19937 m_rng{2101};
    QHash<QByteArray, QByteArray> m_answers;   // option "answer": fixed answers for experiments
};

}  // namespace uvvis
