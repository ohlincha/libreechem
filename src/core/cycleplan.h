#pragma once
// Cycles and time left of a running test, from its schedule (CyclePlan), the cycler's own cycle and step, and how long
// the steps took so far.
//
// The cycler's cycle counter goes up by one each time a loop step sends the test back, not when a loop is left (seen in
// records of tests with six and seven blocks). So (cycle, step) names one place in the schedule, also when
// LibreCycler heard nothing of the test before.
#include "core/cycler.h"

namespace echem {

// steps from 1, every loop going back to an earlier step a known number of times, an end
bool usablePlan(const CyclePlan &p);
// one compact line of text, to keep a schedule with the program's settings; empty if it cannot be read back
QString planToText(const CyclePlan &p);
CyclePlan planFromText(const QString &s);

// one run of a step as recorded
struct StepRun {
    int step = 0;
    CycStep kind = CycStep::Other;
    double seconds = 0;      // step time at its last record
    bool complete = false;   // the next step's first record followed without a gap
    double current = 0;      // A, the largest
};
QVector<StepRun> stepRuns(const CyclerData &d);

struct TimeLeft {
    enum State {
        NoPlan,        // the schedule is not known
        NoMatch,       // the cycler's cycle or step is not one the schedule has: it was changed during the test
        NotRunning,    // stopped, or halted by a protection: the cycles are known, there is no finishing time
        Paused,        // the same, in a pause
        CyclesOnly,    // running, but the duration of the steps left is not known yet
        Estimated,
        Finished
    };
    State state = NoPlan;
    int cycles = 0;          // cycles not begun yet (a cycle begins with the schedule's first kind of half)
    double seconds = 0;      // the estimate
    double low = 0, high = 0;// its likely range
    bool fromCycles = false; // from the last cycles alone, no schedule: cycles as typed (-1: number not known)
    bool newCurrents = false;// some steps left run at a current not run yet
    bool certain() const { return state == Estimated && high <= 1.5 * low; }   // one number says it; else the range
};

// where the test is: the cycler's cycle (from 1), step (from 1) and the time spent in that step
TimeLeft timeLeft(const CyclePlan &plan, int cycle, int step, CycStep kind, double stepSeconds, const QVector<StepRun> &runs);

// The running step, from its last runs in this test (no schedule needed): seconds left. Nothing in the first cycle, for a
// current not run before, or once the step has taken longer than any of them.
struct StepLeft {
    bool known = false;
    CycStep kind = CycStep::Other;
    double low = 0, high = 0;
};
StepLeft stepLeft(int step, CycStep kind, double stepSeconds, const QVector<StepRun> &runs);
// What remains between two bounds: the middle, no finer than the bounds are apart ("23 min", "1 h 25 min", "2 d 5 h", "41 d");
// the range where it is wider than a factor of two ("2 to 7 d")
QString remainingText(double low, double high);

// The end of a test whose schedule is not known, from its last cycles and the number of cycles in all (the cycler's own count)
TimeLeft timeLeftFromCycles(int cyclesInTotal, int cycle, int step, CycStep kind, double stepSeconds, const QVector<StepRun> &runs);

QString durationText(double seconds);         // "25 min", "14 h", "12 days"
QString cyclesLeftText(const TimeLeft &t);    // "34 cycles", "last cycle"; empty if not known
QString timeLeftText(const TimeLeft &t);      // "12 d", "8 to 17 d"; empty if not known

}  // namespace echem
