#pragma once
// A simulated cycler channel with a lithium-ion-like cell, for working offline and for tests: an open-circuit voltage
// curve, an internal resistance, a first-cycle loss, a slow fade, and the cycler's step types (CC, CCCV, rest).
#include "core/cycler.h"

#include <atomic>
#include <functional>

namespace echem {

// one step of a schedule
struct CycStepDef {
    CycStep kind = CycStep::Rest;   // Rest, CcCharge, CccvCharge, CcDischarge
    double current = 0;             // A, magnitude
    double vLimit = 0;              // V: the cut-off (CC) or the hold voltage (CCCV)
    double iCutoff = 0;             // A: CCCV ends when the current falls below this
    double duration = 0;            // s: a rest's length, or the longest a step may last (0: no limit)
};

// a schedule: the steps of one cycle, repeated; each block of cycles at its own current factor (a rate test)
struct CycleSchedule {
    QVector<CycStepDef> steps;
    int cycles = 10;
    QVector<QPair<int, double>> rateBlocks;   // (cycles, factor); empty: every cycle at factor 1
    double recordEvery = 30;                  // s between records (and at every 5 mV)
    // the usual: CCCV charge to 4.2 V at C/rate, cut-off C/20, 10 min rest, CC discharge to 3.0 V, 10 min rest
    static CycleSchedule standard(double capacityAh, double cRate, int cycles);
};

class SimCycler {
public:
    explicit SimCycler(double capacityAh = 0.002, double speed = 0);   // speed 0: as fast as possible; else × real time
    double capacityAh() const { return q0_; }
    void setPauseAt(int cycle, double seconds) { pauseCycle_ = cycle, pauseS_ = seconds; }   // an interruption, for tests
    // runs the schedule; each record goes to onRecord (index into out); stops early when stop is set
    bool run(const CycleSchedule &s, CyclerData *out, const std::atomic_bool &stop,
             const std::function<void(int)> &onRecord = {});

private:
    double ocv(double soc) const;
    double q0_, speed_;
    int pauseCycle_ = 0;
    double pauseS_ = 0;
};

}  // namespace echem
