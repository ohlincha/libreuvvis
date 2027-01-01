#pragma once
// Byte transports for the drivers: a real serial port, or an instrument simulator. Blocking API, used from the
// session's worker thread only. Every byte goes through the traffic log.
#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonValue>
#include <QString>
#include <atomic>
#include <memory>
#include <vector>

class QSerialPort;

namespace uvvis {

class TrafficLog;

struct SerialSettings {
    int baud = 9600;
    int dataBits = 8;
    char parity = 'N';     // 'N', 'O', 'E'
    int stopBits = 1;
    bool rts = true;
    bool dtr = true;
    bool xonxoff = false;  // software flow control (the Lambda's vendor program enables it; never exercised)
    QString describe() const;   // "9600 8N1, RTS DTR on"
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual bool open(QString* error) = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
    virtual QString describe() const = 0;
    virtual bool isSimulated() const { return false; }
    virtual bool isDryRun() const { return false; }
    // True once the port itself has gone (USB adapter unplugged): nothing more can be sent or received.
    virtual bool lost() const { return false; }

    // Listen only: nothing is ever written (send() and sendHidden() refuse, noted), and a serial port keeps the input
    // waiting when it is opened and logs the line settings read back. Set before open().
    void setListenOnly(bool on) { m_listenOnly = on; }
    bool listenOnly() const { return m_listenOnly; }

    void setLog(TrafficLog* log) { m_log = log; }
    TrafficLog* log() const { return m_log; }

    // Set when the port delivers what no instrument sends (an adapter flooding NUL/0xFF, or bytes faster than the
    // baud rate can carry): the advice for the operator, which replaces "no answer" errors. "" if none.
    QString fault() const { return m_fault; }

    bool send(const QByteArray& bytes);         // logged as "out"
    // Sent, but its bytes (and so its checksum) never reach the log: one note with the direction, what it is (e.g.
    // "command 09"), its length, "data hidden" and the outcome; the entry's time is the time. For data made from the
    // user's key file.
    bool sendHidden(const QByteArray& bytes, const QString& what);
    // waits up to timeoutMs for some bytes; logged as "in". The bytes of a sendHidden() that come back (an echo: a
    // loopback or an adapter that repeats what it sends) are not logged: one note instead. A piece at the end of a chunk
    // that may begin such an echo is logged with the next chunk (or after 0.5 s without one).
    QByteArray receive(int timeoutMs);
    void note(const QString& text);

protected:
    virtual bool writeRaw(const QByteArray& bytes) = 0;
    virtual QByteArray readRaw(int timeoutMs) = 0;
    QString m_fault;
    bool m_listenOnly = false;

private:
    bool refuseInListen(int bytes);
    void logIn(const QByteArray& b);
    TrafficLog* m_log = nullptr;
    std::vector<QByteArray> m_hidden;   // the last few hidden sends (their echo is not logged)
    QByteArray m_held;                  // received, not logged yet: may begin an echo
    QElapsedTimer m_heldSince;
    void flushHeld();                   // logs m_held (its data hidden past a frame's head) and empties it
};

class SerialTransport : public Transport {
public:
    SerialTransport(const QString& portName, const SerialSettings& settings);
    ~SerialTransport() override;
    bool open(QString* error) override;
    void close() override;
    bool isOpen() const override;
    QString describe() const override;
    bool lost() const override;
    // Advice for the operator when a port will not open (QSerialPort::SerialPortError as int); "" if none.
    static QString openHint(int err, const QString& portName);

protected:
    bool writeRaw(const QByteArray& bytes) override;
    QByteArray readRaw(int timeoutMs) override;

private:
    QString m_portName;
    SerialSettings m_settings;
    std::unique_ptr<QSerialPort> m_port;
    // garbage detection (see fault())
    qint64 m_junkRun = 0, m_dropped = 0, m_windowBytes = 0;
    double m_windowSecs = 0;
    QElapsedTimer m_window;
    QByteArray checkGarbage(const QByteArray& b);
};

// ---- simulators

// Base class of the instrument simulators. They answer as the instruments did in the recordings, with the recorded
// timing (scaled by timeScale: 1 = real time, 0.01 = a hundred times faster). The simulated clock is
// elapsed real time / timeScale (since the last change of the scale, added to the simulated time then).
class Simulator {
public:
    virtual ~Simulator() = default;
    virtual QString kind() const = 0;
    void setTimeScale(double s);   // the simulated clock runs on from where it is (no jump when changed mid-session)
    double timeScale() const { return m_scale; }

    void feed(const QByteArray& fromPc);   // bytes the PC sent
    QByteArray takeDue();                   // bytes the instrument has sent by now
    int msUntilNext();                // real ms until the next scheduled bytes, -1 if none
    QByteArray take(int timeoutMs);         // blocking: waits until something is due or the timeout

    // Simulation controls (not part of any protocol): e.g. "sample" true/false puts a sample in the beam.
    virtual bool setOption(const QString& key, const QJsonValue& value, QString* error);
    virtual QJsonValue option(const QString& key) const;
    QByteArray received() const { return m_received; }   // everything the PC sent (for tests)
    // A simulator that has "gone" (option gone_on, tests of a connection dropped mid-job): as the adapter pulled out
    bool gone() const { return m_gone; }

protected:
    virtual void onBytes(const QByteArray& bytes) = 0;
    // Schedules bytes `delay` simulated seconds after the previously scheduled output (or now, if later).
    void send(const QByteArray& bytes, double delay = 0);
    // Schedules bytes at a simulated time, between those already waiting (replies while a transfer runs).
    void sendAt(const QByteArray& bytes, double due);
    // Called before the output is looked at: a simulator that makes its output as time goes on adds it here.
    virtual void advance() {}
    double now() const;   // simulated seconds since start
    bool m_sample = false;
    // How much of the sample is "there": 1, or with the kinetics option (time constant τ, simulated s) rising as
    // 1 - exp(-t/τ) from when it was set. Simulator only, for demos of time series.
    double sampleAmount() const;
    // A slow drift of the absorbance scale (A), as a warm instrument shows: 0.0006 A per simulated hour
    double drift() const { return 0.0006 * now() / 3600; }
    // Option "dichromate" (mg/L, 0: off): the sample is potassium dichromate in 0.005 M sulfuric acid (synthetic curve
    // through the Ph. Eur. 2.2.25 values, 0.3 % high), for practising the photometric check. 0 while no sample is in.
    double dichromateA(double nm) const;
    bool dichromate() const { return m_dichromateMgL > 0; }
    double m_dichromateMgL = 0;
    double reactantAmount() const;   // with kinetics: what is left of the starting compound (band at 420 nm)
    double m_kineticsTau = 0, m_kineticsT0 = 0;
    double m_concentration = 1.0;   // option "concentration": scales the sample (calibrations)
    std::atomic_bool m_gone{false};

private:
    struct Pending { double due; QByteArray bytes; };
    std::vector<Pending> m_queue;
    double m_lastDue = 0;
    double m_scale = 1.0;
    double m_base = 0;   // simulated seconds at the last change of the time scale
    QElapsedTimer m_clock;
    QByteArray m_received;
};

class SimTransport : public Transport {
public:
    SimTransport(std::unique_ptr<Simulator> sim, bool dryRun);
    bool open(QString* error) override;
    void close() override { m_open = false; }
    bool isOpen() const override { return m_open; }
    QString describe() const override;
    bool isSimulated() const override { return true; }
    bool isDryRun() const override { return m_dryRun; }
    Simulator* simulator() const { return m_sim.get(); }
    // Simulates a pulled cable: writes fail and nothing arrives (tests of dropped connections).
    void setUnplugged(bool on) { m_unplugged = on; }
    bool unplugged() const { return m_unplugged; }
    // Simulates the USB-serial adapter itself pulled out: the port has gone, as SerialTransport::lost() reports it.
    void setAdapterGone(bool on) { m_adapterGone = on; m_unplugged = m_unplugged || on; }
    bool lost() const override { return m_adapterGone || m_sim->gone(); }

protected:
    bool writeRaw(const QByteArray& bytes) override;
    QByteArray readRaw(int timeoutMs) override;

private:
    std::unique_ptr<Simulator> m_sim;
    bool m_dryRun;
    bool m_open = false;
    std::atomic_bool m_unplugged{false};
    std::atomic_bool m_adapterGone{false};
};

}  // namespace uvvis
