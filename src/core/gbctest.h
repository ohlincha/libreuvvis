#pragma once
// The instrument test for the GBC UV/VIS 920 (LibreUVVisCLI gbc-test): tries, one step at a time and with somebody
// beside the instrument, what the driver expects of it but has never seen it do. Empty beams, compartment closed.
// - Every command is announced before it is sent: the bytes, what it does, what should happen, whether something moves.
// - A step in which something moves or a lamp is lit needs "go": true.
// - Anything unexpected ends the step. The instrument is brought to rest with what is known to work, and no further
//   step is taken until "status" finds it normal.
// - The results are kept in a file, so that each step can also be a call of its own.
#include "core/gbc920.h"

#include <atomic>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QMap>
#include <functional>

namespace uvvis {

class GbcTest {
public:
    using Emit = std::function<void(const QJsonObject&)>;
    // stateFile: "" = not kept. port: results from another port are not taken over.
    GbcTest(Transport* io, const QString& port, const QString& stateFile, Emit emitLine);

    // {"cmd": "list"|"status"|"next"|"step"|"init"|"rest"|"summary"|"help", "n": 3, "go": true, "holder": "standard"}
    QJsonObject handle(const QJsonObject& request);
    static QJsonObject parseLine(const QString& line);   // JSON, or words: "step 4 go"

    static QStringList stepTitles();
    QStringList confirmedKeys() const;     // for the settings key gbc920/confirmed
    QString settingsLine() const;
    QJsonObject summary() const;
    bool blocked() const { return m_blocked; }
    // From a signal handler (Ctrl-C, the terminal closed): the running step ends and the instrument is put to rest.
    static void interrupt() { s_interrupted = true; }
    static bool interrupted() { return s_interrupted; }
    static void clearInterrupt() { s_interrupted = false; }

private:
    struct Step {
        int n;
        const char* title;
        QStringList sends;
        const char* expect;
        const char* otherwise;
        const char* moves;                 // "" = nothing
        int seconds;
        bool go;
        QList<int> needs;
    };
    static const QVector<Step>& steps();
    static const Step* find(int n);
    struct Light { double sample = 0, reference = 0; };
    struct Transfer {
        int asked = 0, came = 0, late = 0; // late: after the stop
        double seconds = 0;                // first to last data
        double lowestNm = 1e9;             // reported on the way
        double stopS = NAN;                // from the stop to two status replies at rest
    };

    void say(const QJsonObject& o) { if (m_emit) m_emit(o); }
    double scale() const;
    int scaled(double s) const;            // a time-out in ms
    int pollMs() const;
    void nap(int ms);
    bool fail(const QString& why) { if (m_why.isEmpty()) m_why = why; return false; }
    void receive(int ms);
    bool send(gbc920::Place place, const QVector<QByteArray>& frames, const QString& what, const QString& expect,
              const QString& moves = {});
    bool question(int tries);              // the status question; false: no answer, or disturbed
    bool ask(int tries = 1);               // and the instrument is as it should be
    QString abnormal() const;              // "" = initialised, compartment closed
    bool waitFor(const std::function<bool()>& done, double limitS, const QString& what, bool giveUpEarly = true);
    bool settle(double limitS = 30);       // two status replies at rest
    bool port();
    bool moveCells(int steps, const QString& what);
    bool everyCell(const QString& holder);
    bool acrossHolder(const QString& holder);
    bool goTo(double nm, int filter);
    bool filter(int n);
    bool lamp(bool on);
    bool mirror(bool d2);
    bool read(Light* l);                   // 80 data
    bool transfer(gbc920::Place place, const QByteArray& command, int n, double stopAfterS, Transfer* t);
    bool scan(double from, double to, const gbc920::Interval& iv, int maxFrames, double stopAfterS, Transfer* t);
    bool changer(const QByteArray& command, const QString& what, bool homeAfter);

    bool run(int n, const QJsonObject& request);
    bool speedSteps();
    bool line(double from, double to, double expected, const char* key);
    void bringToRest(bool moves);          // moves: the mirror may go back too
    QJsonObject doStep(int n, const QJsonObject& request);
    QJsonObject doStatus();
    QJsonObject doInit(bool go);
    QJsonObject doRest(bool go);
    QJsonObject plan(const Step& s) const;
    int nextStep() const;                  // -1: none left
    QJsonObject statusJson() const;
    bool passed(int n) const { return m_results.value(n) == "passed"; }
    void load();
    void save() const;

    Transport* m_io;
    QString m_port, m_file;
    Emit m_emit;
    gbc920::Confirmed m_may = gbc920::Confirmed::everything();
    gbc920::Parser m_parser;
    gbc920::Status m_st;
    qint64 m_answers = 0, m_ports = 0, m_models = 0;
    int m_portValue = -1;
    QByteArray m_model;
    QVector<gbc920::Data> m_data;
    QVector<qint64> m_dataMs;
    QElapsedTimer m_clock;
    QString m_why;                         // why the step failed
    QJsonObject m_found;
    static std::atomic_bool s_interrupted;
    bool m_lampAsked = false, m_noAnswer = false;
    bool m_lost = false;                   // the port is gone
    bool m_resting = false;                // in bringToRest: not to be interrupted
    bool m_changerAsked = false;           // kept: moved since the last step 14
    // kept
    QMap<int, QString> m_results;          // "passed", "failed"
    QMap<int, QString> m_reasons;
    bool m_blocked = false;
    QString m_blockedWhy;
    int m_topSpeed = 0;
    double m_counts500 = NAN;
    bool m_changerMoving = false;          // a movement was started and not seen to end
    bool m_wentBack = false;               // step 9 has switched lamp and mirror back, not only found them so
};

}  // namespace uvvis
