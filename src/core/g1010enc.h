#pragma once
#include <cmath>
#include <complex>
#include <vector>
// Interface 1010E experiment messages: our own encoder for the potentiostat's signals (what it applies) and data
// acquisitions (what it measures), and the plan of messages for each technique LibreEchem runs.
//
// Everything here only builds bytes; nothing talks to the instrument (G1010Instrument sends them, see g1010dev.h).
// The layouts and the arithmetic (which numbers are single precision, how they are rounded) were worked out from
// the instrument's traffic; tests/test_g1010.cpp checks them against messages logged from the vendor software.
//
// Two kinds of message:
//   order    [len][0][tag][tag][code hi][code lo][0][0][fields from byte 8 ...]   no answer
//   request  [len][0][tag][tag][code hi][code lo][0][0][id: 4 bytes, little-endian][fields from byte 12 ...]
//            answered with code + 1, the same id, and a status (0 = OK) at byte 12
// Objects (signals, acquisitions) are numbered by the computer: the lowest free tag (0 and 1 are fixed, the
// potentiostat is 2 after connecting, so the first object made is 3) is announced in a request on tag 1.
#include "core/acquire.h"

#include <QByteArray>
#include <QString>
#include <QVector>
#include <cstdint>

namespace echem::g1010 {

constexpr uint8_t TagSystem = 1, TagPstat = 2;

// what the instrument tells about its digital-to-analogue converters (the 0x0491 answer, read when connecting)
struct Calibration {
    float coarse = 0;              // V per step of the bias converter
    float fine[3] = {0, 0, 0};     // V per step of the scan converter in its ranges 0 (finest), 1, 2
    float duty = 0.2f;             // the timer's duty cycle (the vendor's default)
    uint16_t model = 0;            // the identification's model number (0x0305 answer, byte 0x10)
    bool valid() const { return coarse > 0 && coarse <= 1 && fine[0] > 0 && fine[0] <= fine[1] &&
        fine[1] <= fine[2] && fine[2] <= 1 && duty > 0 && duty <= 1; }
};
// from the whole 0x0492 answer message; false if it is too short
bool calibrationFromAnswer(const QByteArray &answer, Calibration *c);

// the instrument's own AC calibration (the 61 0x0485 key reads when connecting): each entry is a response
// fmax, scale, a1, a2, scale', b1, b2 (the 0x0486 answer's floats at 0x24)
struct AcCalibration {
    float elBase[7] = {};        // the electrometer (in rad/s)
    float ichFilter[5][7] = {};  // the current channel's filters (in Hz)
    float ichRange[3][7] = {};   // the current channel's gain ranges (in Hz)
    float vchRange[4][7] = {};   // the voltage channel's gain ranges (in Hz)
    float ieRes[16] = {};        // each current range's resistor against its nominal value (IERANGERES)
    bool ieResRead = false;
    bool read[1 + 5 + 3 + 4] = {};
    bool valid() const { for (bool b : read) if (!b) return false; return true; }
};
// the current ranges' responses, measured by LibreEchem itself on a known resistor (calibrate current ranges) and kept
// per instrument: Z_true = Z × (1 - c2 w^2 + j c1 w) / (1 - d2 w^2 + j d1 w), w in rad/s
struct IeTable {
    double c1[16] = {}, c2[16] = {}, d1[16] = {}, d2[16] = {};
    bool measured[16] = {};
};
// fits one range's response from Z measured on a resistor of r ohm (the true value, with parallelF across it) at frequencies f; false if the data
// cannot hold it (fewer than three frequencies, or a fit that does not reproduce them within 0.1 %)
// the largest EIS amplitude (V rms): the vendor software's DDS range 0, the only one it was seen to use
constexpr float kEisMaxAmplitude = 0.1266f;
// the highest EIS frequency (Hz): the highest recorded from the vendor software on the instrument
constexpr double kEisMaxFrequency = 1e5;
// the amplitude (V rms) for calibrating range r on ohms: the peak current at half the range's full scale, at most
// kEisMaxAmplitude; 0 if the resistor does not suit the range (under 5 mV rms needed, or under 5 % of full scale at the
// largest amplitude): suitable from 0.01414/FS to 3.58/FS ohm, e.g. the 2 kOhm cell for ranges 7 to 9
double ieCalibrationAmplitude(double ohms, int32_t range);
bool fitIeRange(const std::vector<double> &f, const std::vector<std::complex<double>> &z, double r, IeTable *t,
                int range, double parallelF = 0);   // parallelF: capacitance across the resistor (F)
// the connect sequence on the real instrument (12-18 recording), message for message; ids are filled in when sent
QVector<QByteArray> connectFrames();
// a 0x0485 key read: name, index
QByteArray calibKey(const char *name, int32_t index);
// keep the answer to one of connectFrames' key reads if it is an entry the impedance needs
void keepCalibKey(const QByteArray &question, const QByteArray &answer, AcCalibration *ac);
// Framework's correction of an impedance measured with the given filter and ranges at f (Hz): Z_true = Z × this.
// Reproduces Framework's EIS-1 and EIS-2 (12-18) from its own samples within 0.1 % at all 57 frequencies.
// *known = false if a calibration entry or the current range's row is missing (then nothing is corrected for it)
struct EisSettings {
    int32_t filter = 0, ieRange = 0, ichRange = 0, vchRange = 0;
};
std::complex<double> eisCorrection(const AcCalibration &ac, const IeTable &ie, const EisSettings &s, double f,
                                   bool *known = nullptr);

struct EisTiming;
// ---- EIS as Framework's Potentiostatic EIS runs it (per frequency: one acquisition, the first frequency twice) ----
// the current ranges' nominal resistors (ohm) and full scale (A); ranges 4 (most sensitive) to 12
double ieNominalOhm(int32_t range);
float ieFullScale(int32_t range);
// the lowest range from 4 whose full scale holds |amps| (12 if none)
int32_t ieRangeForCurrent(double amps);
// the highest frequency each current range is used for (Hz); ours, not the vendor's: 30 Hz × 10^(r-4) up to range 8
struct EisRangeLimits {
    double fmax[16] = {};
};
EisRangeLimits defaultEisRangeLimits();
// what is carried from one frequency to the next: |Z| measured (the first estimate: zGuess), the DC current, the
// control amplifier's gain (applied/measured amplitude), the DC potential (V vs reference)
struct EisState {
    double zmod = 100, idc = 0, gain = 1, vdc = 0;
};
struct EisChoice {
    int32_t ieRange = 0, ichRange = 0, vchRange = 0, ichFilter = 0, vchFilter = 0;
    float ichOffset = 0, vchOffset = 0, amplitude = 0;   // V, V, V rms
    int32_t cycMin = 0, cycMax = 0;
};
// the settings for one acquisition at the requested frequency f with vacRms requested
EisChoice eisChoose(const EisState &st, double f, double vacRms, const EisRangeLimits &lim, const AcCalibration &ac,
                    int32_t forceRange = -1);   // forceRange: that current range whatever |Z| (calibration)
// one acquisition: the settings, the acquisition (0x0335 on tag), the previous one released (previous: 0 = none),
// its cycle limit, filters and start
QVector<QByteArray> eisAcquire(const EisChoice &c, double f, uint8_t tag, uint8_t previous);
// the open-circuit phase before an EIS (signal tag a, range check and open-circuit acquisition on tag b): setup to
// the cell in monitor mode; the range check run to its end; then its release and the open-circuit acquisition
// (seconds long at 0.25 s, ending at stability V/s if > 0); then the signal's end
struct EisPhases {
    QVector<QByteArray> setup, check, checkDone, eocEnd;
};
bool eisOpenCircuitPhase(const Calibration &c, uint8_t a, uint8_t b, float seconds, float stability, double lineHz,
                         EisPhases *out, QString *error);
// the potentiostat as Framework sets it for EIS at vdc (V vs reference), the first current range for zGuess, the
// reads, the cell on; then MeasureI (range check acquisition on tag a, mode 5; releases b) and its release
QVector<QByteArray> eisMainBlock(float vdc, double zGuess);
QVector<QByteArray> eisMeasureI(uint8_t a, uint8_t releasePrevious);
QVector<QByteArray> eisMeasureIDone(uint8_t a);
// the range check's point (0x0801): DC current (A); false if it is not one
bool parseReadzPoint(const QByteArray &frame, double *amps, double *volts);
// per cycle: whether the averaged waveform (per sample index) meets the precision on both channels
bool eisPrecise(const std::vector<double> &vMean, const std::vector<double> &iMean, const EisTiming &e, double precision);
// the rms of the fundamental of an averaged waveform (Framework's measured amplitude)
double eisRms(const std::vector<double> &mean, const EisTiming &e);

// the sample period as the instrument's timer runs it
struct Timebase {
    int32_t mode = 1;       // 0: fast timer (periods below 0.1 ms), 1: normal
    float tick = 0;         // s per timer count
    float duty = 0.2f;
    float period = 0;       // s, the requested period rounded to whole counts
    uint32_t counts = 0;
};
bool timebase(float period, float duty, Timebase *t);   // false if the period is shorter than half a count

// a potential split over the two converters: coarse (bias) + fine (scan), and the scan range the fine part needs
struct Split {
    float coarse = 0;
    int32_t scanRange = 0;   // 0..2; -2: out of range
};
int32_t scanRange(const Calibration &c, float a, float b);   // the finest range that holds both fine values
Split splitQuantised(const Calibration &c, float mid);         // coarse rounded to whole bias steps

// ---- messages -------------------------------------------------------------------------------------------------
QByteArray order(uint8_t tag, uint16_t code, const QByteArray &fields = {});      // fields from byte 8
QByteArray request(uint8_t tag, uint16_t code, const QByteArray &fields = {});    // id 0 at 8..11, fields from 12
void setRequestId(QByteArray &frame, uint32_t id);                                // little-endian at 8..11
bool isRequest(const QByteArray &frame);   // the messages that wait for an answer (by code)

// potentiostat settings (orders on the potentiostat's tag, one 32-bit value)
enum PstatCode : uint16_t {
    CtrlMode = 0x040d, Cell = 0x0411, CASpeed = 0x0415, Stability = 0x0419, IConvention = 0x041b, Ground = 0x041d,
    SenseSpeed = 0x041f, IchRangeMode = 0x0421, IchRange = 0x0423, IchOffsetEnable = 0x0425, IchFilter = 0x042b,
    VchRangeMode = 0x042d, VchRange = 0x042f, VchOffsetEnable = 0x0431, VchFilter = 0x0437, AchRange = 0x043b,
    IERangeMode = 0x0442, IERange = 0x0444, IERangeLowerLimit = 0x0446, AnalogOut = 0x0450, ThermoSelect = 0x04a0,
    DDSRange = 0x04c6
};
enum CellState : int32_t { CellOff = 0, CellOn = 1, CellMonitor = 2 };
QByteArray pstatInt(uint16_t code, int32_t v);
QByteArray pstatFloat(uint16_t code, float v);
QVector<QByteArray> setVoltage(float volts);   // the four orders that set the potential while no signal runs

// object kinds: the create request (on tag 1) and its destroy (create + 2). All seen from the vendor software
// (VM runs 2026-12-17).
enum Create : uint16_t {
    MakeOcv = 0x0325, MakeChrono = 0x032d, MakeCpiv = 0x0311, MakeEis = 0x0335,
    MakeConst = 0x0349, MakeRamp = 0x0345, MakeUpdn = 0x034d, MakeDstep = 0x0359,
    MakeReadz = 0x0319,  // Framework's short autorange acquisition before an open circuit or EIS (12-18)
    MakeRupdn = 0x0351,  // the cyclic sweep Framework's CV makes, even for one cycle (12-18)
    MakeCvDtaq = 0x0321  // the acquisition Framework's CV makes (settings 0x1302, points 0x1301; 12-18)
};
enum ChronoType : int32_t { ChronoAmp = 1, ChronoCoul = 2, ChronoPot = 3 };
QByteArray create(Create kind, uint8_t tag, int32_t chronoType = 0);   // EIS: use eisCreate
QByteArray destroy(Create kind, uint8_t tag);

// signals (potentiostatic; false with *error when the vendor software would refuse the values)
// constant potential (0x1801)
bool constSignal(const Calibration &c, uint8_t tag, float volts, float seconds, float period, QByteArray *out,
                 QString *error);
// three levels in turn, v[k] for t[k] s (0x1901): the vendor's chronoamperometry (pre-step, step 1, step 2)
// galvanostatic (gstatRange >= 0): v[] are the currents already turned into volts (gstatVolts) and the range is sent
bool dstepSignal(const Calibration &c, uint8_t tag, const float v[3], const float t[3], float period, QByteArray *out,
                 QString *error, int32_t gstatRange = -1);
// galvanostatic control: the current range the vendor's DLL picks for a current (from range 4 up; -1: none), and the
// volts the signal sets for a current on that range (the range's resistor as calibrated, ieRes[r]; null: nominal)
int32_t gstatRange(float amps, const float *ieRes);
float gstatVolts(float amps, int32_t range, const float *ieRes);
// the cyclic sweep (0x1e01): v[0] -> v[1] -> v[2] (-> v[1] -> v[2] ...) -> v[3], `cycles` times; rates[i] V/s for
// the three segments; no holds at the vertices
bool rupdnSignal(const Calibration &c, uint8_t tag, const float v[4], const float rates[3], float period, int32_t cycles,
                 QByteArray *out, QString *error);
// a linear sweep (0x1b01)
bool rampSignal(const Calibration &c, uint8_t tag, float vInit, float vFinal, float rate, float period,
                QByteArray *out, QString *error);
// one cycle vInit -> vApex -> vFinal (0x1d01); rates V/s
bool updnSignal(const Calibration &c, uint8_t tag, float vInit, float vApex, float vFinal, float rateUp, float rateDown,
                float period, QByteArray *out, QString *error);
// acquisitions' settings (stop tests and thresholds all off: the state right after making the object)
QByteArray chronoSettings(uint8_t tag);   // 0x0902
QByteArray ocvSettings(uint8_t tag);      // 0x1202
QByteArray cpivSettings(uint8_t tag);     // 0x0b02

// impedance at one frequency: the request that makes and sets up the acquisition
struct EisTiming {
    uint16_t perCycle = 0;      // samples per cycle
    int32_t decimation = 1, repeat = 1, stride = 1;   // stride: the sample order within the cycle (not sent)
    double frequency = 0;       // Hz, as the instrument will run it
    double samplePeriod = 0;    // s
    double pointTime = 0;       // s between sample indices
    int32_t cycleMax = 3;       // the default largest number of cycles
    bool high = false;          // 100 Hz and above
};
EisTiming eisTiming(double frequency);
QByteArray eisCreate(uint8_t tag, double frequency, float amplitude, int32_t cyclesDelay = 1, int32_t continuous = 0);

// running an acquisition
QByteArray attachSignal(uint8_t signalTag);   // 0x0601
QByteArray detachSignal(uint8_t signalTag);   // 0x0602
QByteArray initSignal();                       // 0x0477 on the potentiostat
QByteArray attachDtaq(uint8_t tag);           // 0x0501
QByteArray detachDtaq(uint8_t tag);           // 0x0502
QByteArray dtaqArm(uint8_t tag, int32_t mode = 0); // 0x0511 request (the vendor software sends 0)
QByteArray dtaqRun(uint8_t tag);              // 0x0503 (automatic run)
QByteArray dtaqStop(uint8_t tag);             // 0x0504
// the vendor software's sequences around an acquisition (as seen in every VM run)
QVector<QByteArray> startDtaq(uint8_t tag);   // 0501, 0511 (0), 0503 (1)
// stopping: 0504, cell off; when the instrument has ended the acquisition itself (0x050a sent), the vendor software
// sends no 0504 here nor in releaseDtaq (VM run chrono_points)
QVector<QByteArray> stopDtaq(uint8_t tag, bool running = true);
// closing the potentiostat: 0469, 0454 (15), 0450 (0), 04c2 (0), 0446 (6), [0602 signal,] 0471
QVector<QByteArray> closePstat(uint8_t signalTag);   // signalTag 0: no signal attached
// releasing an acquisition after the close: 0504 x3 (if still running), 0502, destroy
QVector<QByteArray> releaseDtaq(Create kind, uint8_t tag, bool running = true);

// ---- data -----------------------------------------------------------------------------------------------------
// a measured point of a chronoamperometry, -potentiometry, open-circuit or sweep acquisition (code 0x0901)
struct DataPoint {
    uint32_t index = 0;
    int ieRange = 0;
    float t = 0, vsig = 0, im = 0, vf = 0, vu = 0, ach = 0, temp = 0, q = 0;
    uint16_t overload = 0, stopTest = 0;
    int32_t segment = 0;   // CV points (0x1301): the curve the point belongs to, from 0 (the .DTA's CURVEn - 1)
};
bool parseDataPoint(const QByteArray &frame, DataPoint *p);
// one sample of an impedance acquisition (code 0x0d01)
struct EisSample {
    uint16_t index = 0, status = 0, flags = 0;
    float i = 0, v = 0, third = 0;
};
bool parseEisSample(const QByteArray &frame, EisSample *s);
// Z = V/I at the frequency from whole cycles of samples (v[j], i[j] for j = 0 .. perCycle-1, summed over cycles):
// sample j sits at phase j × stride / perCycle of a cycle
std::complex<double> eisImpedance(const std::vector<double> &vSum, const std::vector<double> &iSum, const EisTiming &e);

// ---- plans ----------------------------------------------------------------------------------------------------
// The messages for one step, in order, as the vendor software sends them for the same experiment: making the objects,
// their settings, potentiostat settings, the run. Requests carry id 0 here; the link numbers them per tag.
struct Plan {
    QVector<QByteArray> setup;        // potentiostat settings, the objects, the potential, the cell
    QVector<QByteArray> start;        // attach, arm, run (EIS: empty, see eisStart)
    QVector<QByteArray> stop;         // stop the acquisition, cell off
    QVector<QByteArray> teardown;     // close the potentiostat, release the objects
    QVector<QByteArray> stopDone, teardownDone;   // the same after the instrument ended the acquisition (0x050a)
    uint8_t signalTag = 0, dtaqTag = 0;
    Create signalKind = MakeConst, dtaqKind = MakeChrono;
    int32_t ctrlMode = 1;             // the control mode the plan runs in (0x040d: 0 galvanostat, 1 potentiostat)
    bool eis = false;
    QVector<double> frequencies;      // EIS: one acquisition per frequency
    float amplitude = 0;              // EIS: V
    uint32_t expectedPoints = 0;      // 0: unknown (the step ends by time or by the user)
    // a short acquisition run to its own end (0x050a) before the main one: Framework's autorange (ReadZ) before an
    // open circuit. preStart makes, attaches, arms and runs it; preAfter closes and releases it and sets the cell.
    QVector<QByteArray> preStart, preAfter;
    uint8_t preTag = 0;
    float period = 0;                 // s between points as the instrument runs it
    // EIS (Framework's Potentiostatic EIS): open circuit first (preStart: range check on preTag, preAfter: its release
    // and the open-circuit acquisition on preTag, eocEnd after it), then the potentiostat block at vdc (+ Eoc if
    // vsOcp), MeasureI, and one acquisition per requested frequency (the first twice), on two alternating tags
    QVector<QByteArray> eocEnd;
    double vac = 0, vdc = 0, zGuess = 100;
    bool vsOcp = true;
    uint8_t eisTags[2] = {0, 0};
    int32_t eisForceRange = -1;   // calibrating this current range: fixed, its own correction left out
};
// whether the potentials lo..hi (V vs reference) are within the instrument's range
bool potentialsWithin(uint16_t model, float lo, float hi, QString *error);
// closing an EIS as Framework does, then (ours) the last acquisition and the open-circuit object released
// Framework's close after a run, with the signal's release when signalTag is set
QVector<QByteArray> releaseRun(uint8_t signalTag);
QVector<QByteArray> eisEnd(uint8_t current, uint8_t ocvTag);
// EIS, per frequency: make the acquisition (0x0335 on tag 1), 04c6 (DDS range), then startDtaq
QVector<QByteArray> eisStart(uint8_t tag, double frequency, float amplitude);
// EIS, between two frequencies: stop, detach, release (the next frequency makes its acquisition again)
QVector<QByteArray> eisNext(uint8_t tag);
struct PlanOptions {
    uint8_t firstTag = 3;
    // mains frequency: the vendor software re-sends each signal with its duty cycle cut to whole mains cycles
    // (12-18 recording, where Framework was set to 60 Hz). The lab is on 50 Hz.
    double lineHz = 50;
    int32_t ieRange = -1;   // a fixed current range (the vendor's index, e.g. 10 = 3 mA as in CA-5); -1: automatic
    // chronoamperometry: the instrument's own stop when |I| passes this (A). Framework sends its "Limit I" times the
    // electrode area (12-18: 1 mA/cm² × 1.53 cm² = 1.53 mA); ours sits at the instrument's largest current, so it
    // never ends a run, only guards against a short
    float caCurrentLimit = 1.0f;
    // the control mode the instrument is in (as Framework, 0x040d is sent only when it changes; Framework assumes the
    // potentiostat after opening it, as here); -1: not known, always sent
    int32_t ctrlModeNow = 1;
    // constant current: the instrument's own stop when the potential leaves ±this (V; Framework's Limit V)
    float cpVoltLimit = 10.0f;
    // galvanostatic signals: each current range's resistor against its nominal value (read at connect); null: nominal
    const float *ieRes = nullptr;
};


// false with *error when the step cannot be run (values outside what the vendor software accepts, or a technique
// not available yet); levels are absolute (the caller adds the open circuit for vsOcp steps)
bool planStep(const Step &s, double ocp, const Calibration &c, const PlanOptions &o, Plan *p, QString *error);
// the limits of planStep() that need no instrument (sample period, EIS amplitude, frequencies, points per decade):
// checked before connecting (g1010run) and by planStep itself
bool stepLimits(const Step &s, QString *error);
// ---- the vendor software's run sequence (Framework, 2026-12-18 recording on the real 1010E) ----------------------
// the duty cycle after InitSignal: the integration time duty × period cut to whole mains cycles (unchanged below one)
float lineDuty(float duty, float period, double lineHz);
// a signal message with another duty cycle (the timebase block is the last 16 bytes of every signal)
QByteArray withDuty(const QByteArray &signal, float duty);
// the filter and range indices the vendor's DLL picks from Hz and volts
int32_t ichFilterIndex(double hz);
int32_t vchFilterIndex(double hz);
int32_t vchRangeIndex(float volts);
// the reads before each run: the licence check (e.g. "PHE200"), the cable id twice, the calibration date
QVector<QByteArray> preRunReads(const char *licence);
// the reads Framework repeats just before making the objects: the cable id three times, both calibration dates
QVector<QByteArray> objectReads();
// the potentiostat's settings before a run, in the vendor's order
struct PstatBlock {
    int32_t stability = 0, caSpeed = 4, ichRangeMode = 1, filter = 3, ieRange = 10, ieAuto = 1;
    bool lowerLimit = true;   // 0x0446 = 4 (absent where Framework measures Eoc first)
    float volts = 0;
};
QVector<QByteArray> pstatBlock(const PstatBlock &b);
// chronoamperometry as Framework runs it: three levels (absolute V) for t[k] s each, sampled every period s
bool caPlan(const Calibration &c, const float v[3], const float t[3], float period, const PlanOptions &o, Plan *p,
            QString *error);
// the open circuit as Framework's Corrosion Potential runs it (duration and period as the user gives them; Framework
// samples every period + 0.01 s and so do we)
bool ocpPlan(const Calibration &c, float seconds, float period, const PlanOptions &o, Plan *p, QString *error);
// constant current as Framework's Chronopotentiometry runs it: three currents (A) for t[k] s each
bool cpPlan(const Calibration &c, const float amps[3], const float t[3], float period, const PlanOptions &o, Plan *p,
            QString *error);
// cyclic voltammetry as Framework runs it: v[0] -> v[1] -> v[2] (-> v[1] ...) -> v[3] (absolute V), `cycles` times
bool cvPlan(const Calibration &c, const float v[4], float rate, float period, int32_t cycles, const PlanOptions &o,
            Plan *p, QString *error);
// 0x040d after ThermoSelect when the plan's control mode differs from the instrument's (now < 0: not known)
void applyCtrlMode(QVector<QByteArray> *setup, int32_t want, int32_t now);
// the codes a plan may contain (for the list of confirmed messages)
QVector<uint16_t> planCodes();

}  // namespace echem::g1010
