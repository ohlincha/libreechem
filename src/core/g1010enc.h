#pragma once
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
    bool valid() const { return coarse > 0 && fine[0] > 0 && fine[1] > 0 && fine[2] > 0; }
};
// from the whole 0x0492 answer message; false if it is too short
bool calibrationFromAnswer(const QByteArray &answer, Calibration *c);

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

// object kinds: the create request (on tag 1) and its destroy (create + 2)
enum Create : uint16_t {
    MakeOcv = 0x0325, MakeChrono = 0x032d, MakeCpiv = 0x0311, MakeEis = 0x0335,
    MakeConst = 0x0349, MakeRamp = 0x0345, MakeRupdn = 0x0351, MakeStep = 0x0355
};
enum ChronoType : int32_t { ChronoAmp = 1, ChronoCoul = 2, ChronoPot = 3 };
QByteArray create(Create kind, uint8_t tag, int32_t chronoType = 0);   // EIS: use eisCreate
QByteArray destroy(Create kind, uint8_t tag);

// signals (potentiostatic; false with *error when the vendor software would refuse the values)
bool constSignal(const Calibration &c, uint8_t tag, float volts, float seconds, float period, QByteArray *out,
                 QString *error, bool tweak = false);
bool stepSignal(const Calibration &c, uint8_t tag, float v1, float t1, float v2, float t2, float period,
                QByteArray *out, QString *error);
bool rampSignal(const Calibration &c, uint8_t tag, float vInit, float vFinal, float rate, float period,
                QByteArray *out, QString *error);
// a cyclic sweep v[0] -> v[1] -> v[2] -> v[3], rates per segment (V/s), holds at v[1..3] (s), cycles
bool cycleSignal(const Calibration &c, uint8_t tag, const float v[4], const float rate[3], const float hold[3],
                 float period, int32_t cycles, QByteArray *out, QString *error);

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
QByteArray eisCycleMax(uint8_t tag, int32_t cycles);   // 0x0d04

// running an acquisition
QByteArray attachSignal(uint8_t signalTag);   // 0x0601
QByteArray detachSignal(uint8_t signalTag);   // 0x0602
QByteArray initSignal();                       // 0x0477 on the potentiostat
QByteArray attachDtaq(uint8_t tag);           // 0x0501
QByteArray dtaqFlags(uint8_t tag);            // 0x050f request; the answer's u16 at 16 tells how to arm
QByteArray dtaqArm(uint8_t tag, int32_t mode); // 0x0511 request
int32_t armMode(uint16_t flags);              // 0x0511's value for the 0x050f answer (-1: cannot run)
QByteArray dtaqRun(uint8_t tag);              // 0x0503 (automatic run)
QByteArray dtaqStop(uint8_t tag);             // 0x0504

// ---- data -----------------------------------------------------------------------------------------------------
// a measured point of a chronoamperometry, -potentiometry, open-circuit or sweep acquisition (code 0x0901)
struct DataPoint {
    uint32_t index = 0;
    int ieRange = 0;
    float t = 0, vsig = 0, im = 0, vf = 0, vu = 0, ach = 0, temp = 0, q = 0;
    uint16_t overload = 0, stopTest = 0;
};
bool parseDataPoint(const QByteArray &frame, DataPoint *p);
// one sample of an impedance acquisition (code 0x0d01)
struct EisSample {
    uint16_t index = 0, status = 0, flags = 0;
    float i = 0, v = 0, third = 0;
};
bool parseEisSample(const QByteArray &frame, EisSample *s);

// ---- plans ----------------------------------------------------------------------------------------------------
// The messages for one step, in order, as the vendor software sends them for the same experiment: making the objects,
// their settings, potentiostat settings, the run. Requests carry id 0 here; the link numbers them per tag.
struct Plan {
    QVector<QByteArray> setup;        // up to attaching the acquisition (0x0501)
    uint8_t signalTag = 0, dtaqTag = 0;
    Create signalKind = MakeConst, dtaqKind = MakeChrono;
    bool eis = false;
    QVector<double> frequencies;      // EIS: one acquisition per frequency
    uint32_t expectedPoints = 0;      // 0: unknown (the step ends by time or by the user)
    float period = 0;                 // s between points as the instrument runs it
    QVector<QByteArray> teardown;     // after the run: cell off, objects released
};
struct PlanOptions {
    uint8_t firstTag = 3;
    int32_t ieRange = 11;     // explicit current range index (the vendor's default for a fresh run)
    int32_t caSpeed = 2;      // control amplifier speed index (unconfirmed)
    int32_t ieLowerLimit = 0; // unconfirmed
};
// false with *error when the step cannot be run (values outside what the vendor software accepts, or a technique
// not available yet); levels are absolute (the caller adds the open circuit for vsOcp steps)
bool planStep(const Step &s, double ocp, const Calibration &c, const PlanOptions &o, Plan *p, QString *error);
// the codes a plan may contain (for the list of confirmed messages)
QVector<uint16_t> planCodes();

}  // namespace echem::g1010
