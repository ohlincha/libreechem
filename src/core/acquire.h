// Acquisition: the techniques a method runs, the instrument they run on (the 1010E, or the simulator), and the files
// they are saved in (Gamry's .DTA text format, so that every program that reads those files reads ours).
#pragma once

#include "core/measure.h"

#include <QDateTime>
#include <QHash>
#include <QString>
#include <QVector>
#include <atomic>
#include <complex>
#include <functional>

namespace echem {

enum class Technique {
    Ocp,       // open circuit: potential against time (optionally until it settles)
    Eis,       // potentiostatic impedance spectrum
    Hold,      // constant potential: current against time (chronoamperometry)
    Current,   // constant current: potential against time (chronopotentiometry)
    Sweep      // linear sweep or cyclic voltammetry
};
QString techniqueName(Technique t);

// a point without a reading, in the .DTA tables: always a number, for readers that take nothing else
inline constexpr double kNoTemp = -328;    // Temp: as the vendor's files without a sensor; isTemperature() refuses it
inline constexpr double kNoHumidity = -1;  // Humidity: no reading at this point
inline constexpr int kNoProbe = -99999;    // Probe1, ...: outside the 16 bits a reader sends

struct TempSensor {                // a thermometer read during the step
    QString key, name;
    bool atCell = false;           // in the chamber, else in the room
    double celsius = kNaN;         // (a reading now)
    QVector<int> probes = {};      // a thermocouple reader's inputs as sent (thermometer.h), else empty
    bool internal = false;         // inside a thermocouple reader's own box: neither the cell's temperature nor the room's
    double humidity = kNaN;        // %RH, of a sensor that has it
};

struct Step {
    Technique kind = Technique::Ocp;
    QString name;                  // e.g. "Spectrum before"
    QDateTime started;             // when the measurement began (the file's DATE/TIME); invalid: worked out at writing
    // Ocp, Hold, Current
    double duration = 60;          // s
    double interval = 1;           // s between points
    double settleMvPerMin = 0;     // Ocp: stop early once the drift is below this (0: run the full duration)
    double value = 0;              // Hold: V; Current: A
    double reverseS = 0;           // Current: the current reverses every this many s (plating/stripping; 0: steady).
                                   // Then the step lasts cycles × 2 × reverseS
    bool vsOcp = true;             // potentials against the open circuit measured at the start of the run
    // Eis
    double fStart = 1e5, fEnd = 0.1, perDecade = 10, vacMv = 10, vdc = 0;
    double zGuess = 100;      // EIS: the estimated |Z| (ohm) the first range is chosen for (Framework's "Estimated Z")
    // Sweep
    double vInit = 0, v1 = 1, v2 = 0, vFinal = 0;   // vInit -> v1 -> v2 (-> v1 ...) ; LSV: vInit -> v1
    double rate = 0.01, vStep = 0.002;               // V/s, V
    QVector<double> rates;                           // CV: several scan rates in turn, each for all cycles, all in one
                                                     // file (empty: rate only)
    int cycles = 1;
    bool lsv = false;
    double areaCm2 = 1;
    double t0 = 0;                 // Hold: the cell has been held at this potential for t0 s already (continuing after a
                                   // spectrum taken at the same potential); times run on from t0
    // corrosion and electrode kinetics (see core/corrosion.h)
    QString tag;                   // the file's TAG (TAFEL, POLRES, CYCPOL, ...); empty: from the technique
    double rpm = 0;                // Sweep: rotating disc electrode speed (0: not rotating)
    double apexI = 0;              // Sweep: reverse once |I| reaches this (A; cyclic polarisation), 0: at the limit only
    double msTo = kNaN;            // Eis: a Mott-Schottky series, the DC potential stepping from vdc to msTo (NaN: one)
    double msStep = 0.05;          // V between the potentials of the series
    // pulse voltammetry (a Sweep with pulse set): a staircase vInit → v1 in vStep, one pulse per step
    enum Pulse { NoPulse, Dpv, Swv };
    Pulse pulse = NoPulse;
    double pulseMv = 50;           // DPV: pulse height; SWV: square-wave amplitude (mV)
    double pulseS = 0.05;          // DPV: pulse width; SWV: half a period, 1/(2f) (s)
    double periodS = 0.5;          // DPV: time per step (s)
    // chronocoulometry (a Hold with coulometry): the charge is recorded; a second step back to step2V if step2S > 0
    bool coulometry = false;
    double step2V = 0, step2S = 0;
    // PITT (a Hold with steps > 0): `steps` potential steps of stepV from value, each held for duration
    int steps = 0;
    double stepV = 0.01;
    // GITT (a Current with pulses > 0): `pulses` pulses of value for duration, each followed by restS at open circuit
    int pulses = 0;
    double restS = 0;
    double tempC = kNaN;           // Eis: the cell's set temperature (written to the file; the simulator's cell follows it)
    QVector<TempSensor> sensors;   // the thermometers of Point::temps
    double conc = kNaN;            // the solution's analyte concentration in concUnit (written to the file; the
    QString concUnit = QStringLiteral("µM");   // simulator's redox cell follows it); NaN: none stated
};

struct Point {
    double t = kNaN, v = kNaN, i = kNaN;   // s, V, A
    double f = kNaN;                       // Hz (impedance)
    std::complex<double> z;                // ohm (impedance)
    int range = -1;                        // current range (as Gamry numbers it)
    int cycle = 1;
    bool overload = false;
    double q = kNaN;                       // C (chronocoulometry)
    QVector<double> temps;                 // °C, one per Step::sensors (USB thermometers; may be shorter)
    QVector<QVector<int>> probes;          // TempSensor::probes, likewise
    QVector<double> humidity;              // %RH, likewise
    double vf = kNaN, vr = kNaN, iF = kNaN, iR = kNaN;   // pulse voltammetry: forward and reverse potential and current;
                                           // v is the staircase potential, i the difference current
};

// a rest until stable: how it stands (the rule both the instrument and the simulator end the rest by: the change of
// potential over the last minute, per minute, below the limit, once a minute has passed)
struct SettleState {
    double elapsed = 0;            // s since the rest began
    double limit = 0;              // mV/min
    double drift = kNaN;           // mV/min over the last minute (NaN before a minute of points)
    double spread = kNaN;          // mV: highest minus lowest potential over the last minute (how much it fluctuates)
    double potential = kNaN;       // V, the last point
    bool minimumMet = false;       // a minute has passed
    bool stable = false;           // both: the rest is about to end
    double reference = NAN;   // V: the potential a minute back; stable while the latest stays within ±limit of it
};
SettleState settleState(const QVector<Point> &pts, double limitMvPerMin);

class Instrument {
public:
    virtual ~Instrument() = default;
    virtual QString name() const = 0;          // shown in the window, e.g. "Simulator: sodium symmetric cell"
    virtual bool simulated() const = 0;
    // runs one step; potentials with vsOcp are against ocp (V). Calls onPoint for every point; returns false with
    // *error set on a fault, or when stopped (then *error is empty).
    virtual bool run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
                     QString *error) = 0;
};

// the same instrument, with the thermometers' readings put to each point as it arrives
class WithTemperature : public Instrument {
public:
    // now: the readings at this moment (called for every point: must not wait)
    WithTemperature(Instrument &inner, std::function<QVector<TempSensor>()> now) : in_(inner), now_(std::move(now)) {}
    QString name() const override { return in_.name(); }
    bool simulated() const override { return in_.simulated(); }
    bool run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
             QString *error) override;
    const QVector<TempSensor> &sensors() const { return seen_; }   // those that gave a value, in the order seen
private:
    Instrument &in_;
    std::function<QVector<TempSensor>()> now_;
    QVector<TempSensor> seen_;
};

// the scan rates a sweep runs (V/s), in order: rates, else rate
QVector<double> sweepRates(const Step &s);

// a CV through several scan rates, one rate at a time on the instrument, into one table (times and cycles run on).
// A rate whose current is flagged as overloaded on 3 points in a row is stopped there, kept apart (overPts), and every
// rate as fast or faster is skipped (the current grows with the rate); slower rates still run.
struct RateRun {
    struct Overload {
        double rate = kNaN;      // V/s
        QVector<Point> pts;      // its points up to the overload
    };
    QVector<Point> pts;          // the rates run (the last one cut short when stopped or failed)
    QVector<double> done;        // V/s, the rates in pts, in the order run
    QVector<double> skipped;     // V/s, not run (as fast as or faster than an overloaded rate)
    QVector<Overload> overloads; // each rate that overloaded
    bool cutShort = false;       // stopped or failed during the last rate in pts
};
// onRateEnd(overloaded, points): after each rate; an overloaded rate's points (already passed to onPoint) are not in pts
bool runSweepRates(Instrument &inst, const Step &s, double ocp, const std::function<void(const Point &)> &onPoint,
                   const std::atomic_bool &stop, RateRun *out, QString *error,
                   const std::function<void(bool overloaded, int points)> &onRateEnd = {});

// the measured points as the analyses take them
EisData toSpectrum(const QVector<Point> &pts, const Meta &meta);
Curve toCurve(const Step &s, const QVector<Point> &pts, const Meta &meta);

// a .DTA file: Gamry's text layout (header, settings, the table), readable by its software and by ours
bool writeDta(const QString &path, const Step &s, const QVector<Point> &pts, const QString &title, double ocp,
              const QString &notes, const QString &instrument, QString *error, bool aborted = false);

}  // namespace echem
