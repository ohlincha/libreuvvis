#include "core/transport.h"

#include "core/trafficlog.h"

#include <QSerialPort>
#include <QSerialPortInfo>
#include <QThread>
#include <algorithm>
#include <iterator>
#include <cmath>

namespace uvvis {

QString SerialSettings::describe() const {
    return QStringLiteral("%1 %2%3%4, RTS %5, DTR %6%7")
        .arg(baud)
        .arg(dataBits)
        .arg(QChar(parity))
        .arg(stopBits)
        .arg(rts ? "on" : "off")
        .arg(dtr ? "on" : "off")
        .arg(xonxoff ? ", XON/XOFF" : "");
}

bool Transport::refuseInListen(int bytes) {
    if (!m_listenOnly) return false;
    if (m_log) m_log->note(QStringLiteral("listen only: %1 bytes not sent").arg(bytes));
    return true;
}

bool Transport::send(const QByteArray& bytes) {
    if (refuseInListen(int(bytes.size()))) return false;
    if (m_log) m_log->data("out", bytes, isDryRun());
    return writeRaw(bytes);
}

bool Transport::sendHidden(const QByteArray& bytes, const QString& what) {
    if (refuseInListen(int(bytes.size()))) return false;
    const bool ok = writeRaw(bytes);
    if (!bytes.isEmpty()) {   // also when the write failed: part of it may have gone out and come back
        m_hidden.push_back(bytes);
        if (m_hidden.size() > 4) m_hidden.erase(m_hidden.begin());
    }
    if (m_log)
        m_log->note(QStringLiteral("out: %1, %2 bytes, data hidden: %3")
                        .arg(what)
                        .arg(bytes.size())
                        .arg(!ok ? QStringLiteral("not sent (write failed)")
                                 : isDryRun() ? QStringLiteral("sent to the simulator (dry run)") : QStringLiteral("sent")));
    return ok;
}

QByteArray Transport::receive(int timeoutMs) {
    QByteArray b = readRaw(timeoutMs);
    if (m_log) logIn(b);
    return b;
}

void Transport::logIn(const QByteArray& b) {
    if (m_hidden.empty()) {
        if (!b.isEmpty()) m_log->data("in", b);
        return;
    }
    if (b.isEmpty()) {   // nothing more came: what was held is no echo
        if (!m_held.isEmpty() && m_heldSince.isValid() && m_heldSince.elapsed() > 500) flushHeld();
        return;
    }
    if (!m_held.isEmpty()) {   // what was held does not go on as an echo: it is no whole echo
        const QByteArray next = m_held + b;
        bool goesOn = false;
        for (const QByteArray& h : m_hidden) goesOn = goesOn || next.startsWith(h) || h.startsWith(next);
        if (!goesOn) flushHeld();
    }
    const QByteArray buf = m_held + b;
    m_held.clear();
    qsizetype pos = 0;
    for (;;) {   // whole echoes: one note each
        qsizetype at = -1, len = 0;
        for (const QByteArray& h : m_hidden) {
            const qsizetype i = buf.indexOf(h, pos);
            if (i >= 0 && (at < 0 || i < at)) {
                at = i;
                len = h.size();
            }
        }
        if (at < 0) break;
        if (at > pos) m_log->data("in", buf.mid(pos, at - pos));
        m_log->note(QStringLiteral("in: %1 bytes came back as sent (an echo of a hidden command), data hidden").arg(len));
        pos = at + len;
    }
    const QByteArray rest = buf.mid(pos);
    qsizetype hold = 0;   // the end may begin an echo: kept for the next chunk
    for (const QByteArray& h : m_hidden)
        for (qsizetype k = std::min(rest.size(), h.size() - 1); k > hold; --k)
            if (rest.endsWith(h.left(k))) {
                hold = k;
                break;
            }
    if (rest.size() > hold) m_log->data("in", rest.left(rest.size() - hold));
    m_held = rest.right(hold);
    if (hold) m_heldSince.start();
}

// Held bytes that turned out to be no whole echo (cut short, or stalled). They are the start of a hidden send: past
// the 4 bytes of a frame's head (start, address, command, length) they carry its data, so only their number is logged.
void Transport::flushHeld() {
    if (m_held.size() > 4)
        m_log->note(QStringLiteral("in: %1 bytes like the start of a hidden command (an incomplete echo), data hidden").arg(m_held.size()));
    else if (!m_held.isEmpty())
        m_log->data("in", m_held);
    m_held.clear();
}

void Transport::note(const QString& text) {
    if (m_log) m_log->note(text);
}

// ---- serial port
SerialTransport::SerialTransport(const QString& portName, const SerialSettings& s) : m_portName(portName), m_settings(s) {}
SerialTransport::~SerialTransport() { close(); }

// What to tell the operator when a port will not open. The installed packages set this up (the .deb's udev
// rule gives the person at the desktop access), so these are for ports or machines the installer did not cover.
QString SerialTransport::openHint(int err, const QString& portName) {
#ifdef Q_OS_WIN
    Q_UNUSED(portName);
    if (err == QSerialPort::DeviceNotFoundError)
        return QStringLiteral("No such port. Check the USB-to-serial adapter in Device Manager (Ports, COM & LPT).");
    if (err == QSerialPort::PermissionError)
        return QStringLiteral("The port is in use. Close any other program that uses it.");
#else
    if (err == QSerialPort::PermissionError)
        return QStringLiteral("No permission for %1. Install the package, or run sudo usermod -aG dialout $USER "
                              "and log in again.").arg(portName);
    if (err == QSerialPort::DeviceNotFoundError)
        return QStringLiteral("No such port. Plug the adapter in and check that it appears as /dev/ttyUSB0 or "
                              "/dev/ttyACM0 (dmesg | tail).");
#endif
    return {};
}

bool SerialTransport::open(QString* error) {
    m_port = std::make_unique<QSerialPort>();
    m_port->setPortName(m_portName);
    m_port->setBaudRate(m_settings.baud);
    m_port->setDataBits(m_settings.dataBits == 7 ? QSerialPort::Data7 : QSerialPort::Data8);
    m_port->setParity(m_settings.parity == 'O'   ? QSerialPort::OddParity
                      : m_settings.parity == 'E' ? QSerialPort::EvenParity
                                                 : QSerialPort::NoParity);
    m_port->setStopBits(m_settings.stopBits == 2 ? QSerialPort::TwoStop : QSerialPort::OneStop);
    // listening: no flow control (XON/XOFF would send bytes of its own), opened for reading only
    m_port->setFlowControl(m_settings.xonxoff && !m_listenOnly ? QSerialPort::SoftwareControl : QSerialPort::NoFlowControl);
    if (!m_port->open(m_listenOnly ? QIODevice::ReadOnly : QIODevice::ReadWrite)) {
        if (error) {
            *error = QStringLiteral("can't open %1: %2").arg(m_portName, m_port->errorString());
            const QString hint = openHint(m_port->error(), m_portName);
            if (!hint.isEmpty()) *error += ". " + hint;
        }
        m_port.reset();
        return false;
    }
    if (!m_listenOnly) {   // listening: RTS and DTR stay as the system has them (read back below), the input is kept
        m_port->setRequestToSend(m_settings.rts);
        m_port->setDataTerminalReady(m_settings.dtr);
        m_port->clear();
    }
    m_window.start();   // the buffer is empty now: rates count from here
    note(m_listenOnly ? QStringLiteral("opened %1 for reading only (%2 %3%4%5, no flow control, RTS and DTR not set)")
                            .arg(m_portName).arg(m_settings.baud).arg(m_settings.dataBits).arg(QChar(m_settings.parity))
                            .arg(m_settings.stopBits)
                      : QStringLiteral("opened %1 (%2)").arg(m_portName, m_settings.describe()));
    if (m_listenOnly) {   // what is in effect, as read back from the port
        QSerialPort& p = *m_port;
        note(QStringLiteral("line settings read back: %1 baud, %2 data bits, parity %3, stop bits %4, flow control %5, RTS %6, DTR %7")
                 .arg(p.baudRate())
                 .arg(int(p.dataBits()))
                 .arg(p.parity() == QSerialPort::NoParity ? "none" : p.parity() == QSerialPort::EvenParity ? "even"
                      : p.parity() == QSerialPort::OddParity ? "odd" : "other")
                 .arg(p.stopBits() == QSerialPort::OneStop ? "1" : p.stopBits() == QSerialPort::TwoStop ? "2" : "1.5")
                 .arg(p.flowControl() == QSerialPort::NoFlowControl ? "none" : p.flowControl() == QSerialPort::SoftwareControl ? "XON/XOFF" : "RTS/CTS")
                 .arg(p.isRequestToSend() ? "on" : "off")
                 .arg(p.isDataTerminalReady() ? "on" : "off"));
    }
    return true;
}

void SerialTransport::close() {
    if (m_dropped) {
        note(QStringLiteral("%1 more garbage bytes were dropped").arg(m_dropped));
        m_dropped = 0;
    }
    if (m_port && m_port->isOpen()) {
        m_port->close();
        note(QStringLiteral("closed %1").arg(m_portName));
    }
    m_port.reset();
}

bool SerialTransport::isOpen() const { return m_port && m_port->isOpen(); }
bool SerialTransport::lost() const {
    if (!m_port) return false;
    if (m_port->error() == QSerialPort::ResourceError) return true;   // Qt's "device removed" on all platforms
    const QString want = QSerialPortInfo(m_portName).portName();
    for (const QSerialPortInfo& i : QSerialPortInfo::availablePorts())
        if (i.portName() == want || i.systemLocation() == m_portName) return false;
    // ptys (the simulator) are never listed: only trust the list for ports it would show
    return !m_portName.startsWith("/dev/pts/");
}

QString SerialTransport::describe() const { return m_portName + " (" + m_settings.describe() + ")"; }

bool SerialTransport::writeRaw(const QByteArray& bytes) {
    if (!isOpen()) return false;
    if (m_port->write(bytes) != bytes.size()) return false;
    return m_port->waitForBytesWritten(2000) || m_port->bytesToWrite() == 0;
}

QByteArray SerialTransport::readRaw(int timeoutMs) {
    if (!isOpen()) return {};
    if (m_port->bytesAvailable() == 0) m_port->waitForReadyRead(timeoutMs);
    return checkGarbage(m_port->readAll());
}

// A PL2303 on Frankie once flooded 187,266 NUL bytes in 35 s after ESC EOT (5,290 B/s; 9600 7O1 carries 873),
// until it was replugged. Neither instrument sends long runs of NUL/0xFF, and no port delivers faster than its
// baud rate. Once seen, the rest is dropped (counted, not logged byte by byte) and fault() says what to do.
QByteArray SerialTransport::checkGarbage(const QByteArray& b) {
    if (!m_fault.isEmpty()) {
        m_dropped += b.size();
        return {};
    }
    for (char c : b) m_junkRun = (c == '\0' || uchar(c) == 0xff) ? m_junkRun + 1 : 0;
    // Rate: each readAll() empties the port's buffer, so every byte of this chunk arrived after the previous read.
    // Time is counted from read to read (not from the first byte), so bytes that waited in the buffer while
    // nobody read are never mistaken for a flood.
    const double dt = m_window.isValid() ? m_window.restart() / 1000.0 : 0;
    if (!m_window.isValid()) m_window.start();
    m_windowBytes += b.size();
    m_windowSecs += dt;
    const int bitsPerChar = 1 + m_settings.dataBits + (m_settings.parity == 'N' ? 0 : 1) + m_settings.stopBits;
    const double maxRate = double(m_settings.baud) / bitsPerChar;
    const bool tooFast = m_windowSecs >= 1.0 && m_windowBytes > 1.5 * maxRate * m_windowSecs + 64;
    if (m_windowSecs >= 2.0) {   // a fresh window every 2 s of reading
        m_windowBytes = 0;
        m_windowSecs = 0;
    }
    if (m_junkRun < 256 && !tooFast) return b;
    m_fault = QStringLiteral("The USB-serial adapter is sending garbage. Unplug it, plug it back in and connect again.");
    note(QStringLiteral("ADAPTER FAULT (%1): ").arg(tooFast ? QStringLiteral("bytes faster than %1 baud can carry").arg(m_settings.baud)
                                                            : QStringLiteral("%1 NUL/0xFF bytes in a row").arg(m_junkRun)) +
         m_fault + " Further bytes are counted, not logged.");
    return b;
}

// ---- simulator base
void Simulator::feed(const QByteArray& b) {
    if (!m_clock.isValid()) m_clock.start();
    m_received += b;
    onBytes(b);
}

double Simulator::now() const { return m_clock.isValid() ? m_base + m_clock.nsecsElapsed() / 1e9 / m_scale : m_base; }

void Simulator::setTimeScale(double s) {
    m_base = now();
    if (m_clock.isValid()) m_clock.restart();
    m_scale = s > 0 ? s : 1e-6;
}

void Simulator::send(const QByteArray& bytes, double delay) {
    if (!m_clock.isValid()) m_clock.start();
    const double due = std::max(now(), m_lastDue) + delay;
    m_lastDue = due;
    m_queue.push_back({due, bytes});
}

void Simulator::sendAt(const QByteArray& bytes, double due) {
    auto it = m_queue.end();
    while (it != m_queue.begin() && std::prev(it)->due > due) --it;
    m_queue.insert(it, {due, bytes});
}

QByteArray Simulator::takeDue() {
    advance();
    QByteArray out;
    const double t = now();
    auto it = m_queue.begin();
    while (it != m_queue.end() && it->due <= t) {
        out += it->bytes;
        ++it;
    }
    m_queue.erase(m_queue.begin(), it);
    return out;
}

int Simulator::msUntilNext() {
    advance();
    if (m_queue.empty()) return -1;
    const double dt = (m_queue.front().due - now()) * m_scale;
    return dt <= 0 ? 0 : int(dt * 1000) + 1;
}

QByteArray Simulator::take(int timeoutMs) {
    QByteArray b = takeDue();
    if (!b.isEmpty()) return b;
    const int next = msUntilNext();
    if (next < 0 || next > timeoutMs) {
        QThread::msleep(timeoutMs > 0 ? std::min(timeoutMs, 50) : 0);   // nothing due soon: short nap
        return takeDue();
    }
    QThread::msleep(next);
    return takeDue();
}

bool Simulator::setOption(const QString& key, const QJsonValue& value, QString* error) {
    if (key == "sample") {
        m_sample = value.toBool();
        return true;
    }
    if (key == "time_scale") {
        setTimeScale(value.toDouble(1.0));
        return true;
    }
    if (key == "kinetics") {   // tau (s, from now), or {"tau": s, "from": s from now (negative: began earlier)}
        if (value.isObject()) {
            m_kineticsTau = value.toObject()["tau"].toDouble(0);
            m_kineticsT0 = now() + value.toObject()["from"].toDouble(0);
        } else {
            m_kineticsTau = value.toDouble(0);
            m_kineticsT0 = now();
        }
        return true;
    }
    if (key == "dichromate") {
        m_dichromateMgL = std::max(0.0, value.toDouble(0));
        return true;
    }
    if (key == "concentration") {   // the sample's strength (1 = the usual sample), for calibrations
        m_concentration = value.toDouble(1.0);
        return true;
    }
    if (error) *error = QStringLiteral("unknown simulator option %1 (options: sample, time_scale, kinetics, concentration, dichromate)").arg(key);
    return false;
}

double Simulator::dichromateA(double nm) const {
    if (!m_sample || m_dichromateMgL <= 0) return 0;
    // A(1 %, 1 cm): the Ph. Eur. values at 235, 257, 313 and 350 nm, a synthetic shape between them
    static const double t[][2] = {{190, 60}, {220, 90}, {235, 124.5}, {257, 144.5}, {280, 85}, {313, 48.6},
                                  {350, 107.3}, {380, 75}, {430, 16}, {480, 2}, {520, 0}, {3300, 0}};
    double spec = 0;
    for (size_t i = 0; i + 1 < std::size(t); ++i)
        if (nm >= t[i][0] && nm <= t[i + 1][0]) {
            spec = t[i][1] + (t[i + 1][1] - t[i][1]) * (nm - t[i][0]) / (t[i + 1][0] - t[i][0]);
            break;
        }
    return 1.003 * spec * m_dichromateMgL / 10000.0;
}

double Simulator::sampleAmount() const {
    if (!m_sample) return 0;
    if (m_kineticsTau <= 0) return m_concentration;
    return m_concentration * (1 - std::exp(-std::max(0.0, now() - m_kineticsT0) / m_kineticsTau));
}

double Simulator::reactantAmount() const {
    if (!m_sample || m_kineticsTau <= 0) return 0;
    return m_concentration * std::exp(-std::max(0.0, now() - m_kineticsT0) / m_kineticsTau);
}

QJsonValue Simulator::option(const QString& key) const {
    if (key == "sample") return m_sample;
    if (key == "kinetics") return m_kineticsTau;
    if (key == "concentration") return m_concentration;
    if (key == "dichromate") return m_dichromateMgL;
    if (key == "time_scale") return m_scale;
    return {};
}

// ---- simulator transport
SimTransport::SimTransport(std::unique_ptr<Simulator> sim, bool dryRun) : m_sim(std::move(sim)), m_dryRun(dryRun) {}

bool SimTransport::open(QString*) {
    m_open = true;
    note(m_dryRun ? QStringLiteral("DRY RUN: nothing is sent to any port; the %1 simulator answers").arg(m_sim->kind())
                  : QStringLiteral("connected to the %1 simulator").arg(m_sim->kind()));
    return true;
}

QString SimTransport::describe() const {
    return (m_dryRun ? QStringLiteral("dry run (simulated %1)") : QStringLiteral("simulator %1")).arg(m_sim->kind());
}

bool SimTransport::writeRaw(const QByteArray& bytes) {
    if (!m_open || m_unplugged || m_sim->gone()) return false;
    m_sim->feed(bytes);
    return true;
}

QByteArray SimTransport::readRaw(int timeoutMs) {
    if (!m_open) return {};
    if (m_unplugged || m_sim->gone()) {
        QThread::msleep(std::min(std::max(timeoutMs, 0), 50));
        return {};
    }
    return m_sim->take(timeoutMs);
}

}  // namespace uvvis
