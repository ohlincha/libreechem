#pragma once
// Battery cycler data: one channel's record of a cycling test, whatever instrument or file it came from (Neware
// .nda/.ndax, our own files). Units are SI throughout: s, V, A, Ah, Wh, °C. Shared by LibreCycler and LibreEchem.
#include <QDateTime>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>
#include <limits>

namespace echem {

// what a step does (the cycler's own step types, mapped)
enum class CycStep {
    Rest,
    CcCharge,
    CcDischarge,
    CvCharge,
    CvDischarge,
    CccvCharge,
    CccvDischarge,
    CpCharge,
    CpDischarge,
    CrDischarge,
    Pulse,
    Ocv,
    Pause,
    Other
};
bool isCharge(CycStep s);
bool isDischarge(CycStep s);
QString stepName(CycStep s);   // "CC charge", "Rest", ...

struct VoltageRange {
    double lower = std::numeric_limits<double>::quiet_NaN();
    double upper = std::numeric_limits<double>::quiet_NaN();
};
using StepVoltageLimits = QMap<int, VoltageRange>;  // by schedule step number, in V

// one step of the test's schedule (Neware's Step.xml, or the message that starts a test). Steps are numbered from 1.
struct PlanStep {
    CycStep kind = CycStep::Other;
    bool loop = false;       // go back to startStep until its steps have run `count` times in all
    bool end = false;
    int startStep = 0, count = 0;
    double current = 0;      // the set current, only for comparing the schedule's steps (its unit differs between files)
    double seconds = 0;      // the time limit (0: none)
    bool operator==(const PlanStep &o) const {
        return kind == o.kind && loop == o.loop && end == o.end && startStep == o.startStep && count == o.count &&
               current == o.current && seconds == o.seconds;
    }
};
using CyclePlan = QVector<PlanStep>;

struct CyclerData {
    // where it came from
    QString path;
    QString instrument;      // e.g. "Neware BTS 8.0"
    QString channel;         // e.g. "Unit 27 · channel 3-1" (empty if unknown)
    QString barcode;         // the cell's barcode or name in the vendor software
    QString remarks;
    QDateTime started;       // first record (invalid if unknown)
    double activeMassG = 0;  // g of active material as entered in the vendor software (0: unknown)
    double nominalAh = 0;    // nominal capacity (0: unknown)
    QStringList assumptions; // how the file was read where it was not certain (shown as notes)
    qint64 testId = 0;       // the test's number in the vendor software (0: unknown)
    StepVoltageLimits voltageLimits;
    CyclePlan plan;          // the schedule (empty: unknown)

    // one entry per record, all the same length
    QVector<int> cycle;        // from 1
    QVector<int> step;         // the step number in the schedule
    QVector<int> stepCount;    // counts each step run, from 1 (a new value every time a step starts)
    QVector<CycStep> kind;
    QVector<double> t;         // s since the start of the test
    QVector<double> stepT;     // s since the start of this step
    QVector<double> v;         // V
    QVector<double> i;         // A, positive = charge
    QVector<double> qCharge;   // Ah charged so far in this step (0 in discharge steps)
    QVector<double> qDischarge;// Ah discharged so far in this step, positive
    QVector<double> eCharge;   // Wh
    QVector<double> eDischarge;// Wh
    QVector<double> temp;      // °C from an auxiliary sensor (empty if none)
    QString tempPlace;        // of temp: "cell" or "room" (a USB thermometer); empty: the vendor file's own sensor
    QString tempSensor;       // the USB thermometer's name (empty: not known)
    QVector<double> humidity;  // %RH beside the cell, of a USB thermometer that has it (empty if none)
    QString humidityFrom;     // that thermometer: "name, room" or "name, at the cell"
    QVector<qint64> atMs;      // when each record was made, by the instrument's clock (ms since 1970, 0: unknown; empty if none)
    QVector<qint64> seq;       // the instrument's record number (empty if unknown; else one per record)

    bool hasTemperatures() const { return !temp.isEmpty() && temp.size() == v.size(); }
    // after reading a file: values no sensor measures become NaN; without any other the column goes
    void checkTemperatures();
    int size() const { return int(v.size()); }
    bool isEmpty() const { return v.isEmpty(); }
};

}  // namespace echem
