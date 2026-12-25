#pragma once
// Analyses of battery cycling: capacity and efficiency per cycle, retention and fade, rate steps, interruptions,
// voltage profiles and dQ/dV. Each comes with the checks that keep a misleading number from being reported.
#include "core/cycler.h"
#include "core/lsq.h"
#include "core/methods.h"

#include <QMap>
#include <QVector>

namespace echem {

struct CycleRow {
    int cycle = 0;
    bool complete = false;      // both a charge and a discharge in this cycle
    bool chargeFirst = true;    // the cycle starts with a charge (a cathode or full cell) or a discharge (anode half cell)
    double qCharge = 0, qDischarge = 0;   // Ah
    double eCharge = 0, eDischarge = 0;   // Wh
    double ce = kNaN;           // coulombic efficiency: the second half's charge over the first's (fraction)
    double ee = kNaN;           // energy efficiency, likewise
    double vCharge = kNaN, vDischarge = kNaN;   // V, mean (energy / charge)
    double iCharge = kNaN, iDischarge = kNaN;   // A, the constant-current part's current (median |I|)
    double cvShare = kNaN;      // fraction of the charge passed at constant voltage (CCCV charge)
    double retention = kNaN;    // the cycle's capacity over the reference cycle's
    double rCharge = kNaN, rDischarge = kNaN;   // ohm: DC resistance from the voltage step when the current switches on
    double rDelay = kNaN;       // s: how long after the switch the first record came (the resistance includes this much polarisation)
    bool flagged = false;       // a data-quality check marks this cycle (see the findings)
    double tStart = 0, tEnd = 0;   // s
};

// the temperatures of each cycle that has any (mean, lowest and highest of its records)
struct CycleTemperature {
    int cycle = 0;
    TemperatureMean t;
};
QVector<CycleTemperature> cycleTemperatures(const CyclerData &d);

struct CyclingInput {
    CyclerData data;
    double massG = 0;           // active material, g (0: from the file, or none)
    int referenceCycle = 0;     // retention relative to this cycle (0: the first complete cycle)
    bool running = false;       // still being measured: the last cycle is not finished
};

// a model of capacity fade fitted to retention against cycle number
struct FadeModel {
    QString name;               // "linear", "square root", "power law", "exponential"
    QString formula;            // e.g. "R = a − b·n"
    LsqResult fit;
    double n0 = 0;              // the first cycle fitted (n counts from there)
    double dAic = 0;            // AIC above the best model (0: the best)
    double cyclesTo80 = kNaN, cyclesTo80Err = 0;   // where the model crosses 80 % (NaN: not within reach)
    double eval(double n) const;
};

struct CyclingDetail {
    QVector<CycleRow> rows;     // every cycle that has charge passed
    bool chargeFirst = true;    // the test starts with a charge
    double massG = 0;           // the mass used for specific capacities (0: none)
    int referenceCycle = 0;
    QVector<int> rateBreaks;    // cycles where the current changes (a rate test)
    // a rate test: the capacity that comes back out at each block of cycles at one current (within 15 %), in the order
    // run (the formation cycle apart); again: a current run before (a return, e.g. to the first rate after the fastest)
    struct RateLevel { double i = 0; QVector<int> cycles; QVector<double> q; double mean = 0, sd = 0; bool again = false;
                       bool longRun = false; };   // longRun: long cycling after the rate test, not a rate step
    QVector<RateLevel> rateLevels;
    struct Transition { int cycle = 0; double i = 0, q = 0; };
    int longFrom = 0, longTo = 0;      // long cycling after a rate test (0: none); its retention against its own first cycle
    double longRetention = kNaN;
    QVector<Transition> transitions;   // first cycle at each new current: left out of means and fade (shown apart)
    // rate capability fitted to the first visit of each current (Tian et al., Nat. Commun. 10 (2019) 1933,
    // doi:10.1038/s41467-019-09792-9): Q(R) = Qm [1 - (R tau)^n (1 - exp(-(R tau)^-n))], R = I / Q the measured rate
    // (1/h). 1/tau: the rate where the capacity has fallen to 1/e of Qm; n = 1/2 for diffusion-limited electrodes
    struct RateFit { bool ok = false, failed = false; double qm = 0, qmErr = 0, tau = 0, tauErr = 0, n = 0, nErr = 0, rms = 0, drop = 0, rmax = 0; int levels = 0; };
    RateFit rateFit;
    static double rateModel(double r, double qm, double tau, double n);
    struct Gap { double at = 0, length = 0; int cycle = 0; };
    QVector<Gap> gaps;          // interruptions: no record for longer than the test's rhythm explains
    double fadePerCycle = kNaN; // fraction of the reference capacity lost per cycle, averaged over the last stretch at one rate
    double fadeErr = 0;
    int fadeFrom = 0, fadeTo = 0;   // the cycles the fade is averaged over
    int cyclesTo80 = 0;         // the first cycle below 80 % retention that stays below (0: not reached)
    int cyclesTo80After = 0;    // when cycles at other currents lie before that one (a rate test): the last cycle at the
                                // reference current still above 80 % (the crossing lies between the two); else 0
    int cyclesTo80Extrapolated = 0;   // from the fade, when not reached and not too far ahead (0: none)
    QVector<FadeModel> models;  // fitted fade models, best first
    QVector<double> fitCycles, fitRetention;   // the points the models were fitted to
    QVector<int> outliers;      // cycles whose retention lies far off the best model
};

Result cycling(const CyclingInput &in, CyclingDetail *detail = nullptr);
CyclingDetail::RateFit fitRateCapability(const QVector<CyclingDetail::RateLevel> &levels);

bool hasCyclingColumns(const CyclerData &d);
// True at the first record and where a new step begins. Requires cycle and kind columns.
bool startsCyclingStep(const CyclerData &d, int index);

struct StepSummary {
    int number = 0;
    CycStep kind = CycStep::Other;
    int first = 0, last = 0;     // inclusive record indices
    double duration = 0;         // s
    double chargeAh = 0, dischargeAh = 0;
    double startV = 0, endV = 0;
};

struct CycleSteps {
    int cycle = 0;
    bool open = false;
    double chargeAh = 0, dischargeAh = 0;
    double chargeTime = 0, dischargeTime = 0;
    double ce = kNaN;             // fraction
    QVector<StepSummary> steps;
};

QVector<CycleSteps> cycleSteps(const CyclerData &d, const CyclingDetail &detail, bool running);

// the capacity (Ah, in the cycle's own direction from the start of each half) against voltage for one cycle:
// x = capacity, y = voltage; charge and discharge separately
struct Profile { QVector<double> q, v; bool charge = true; };
QMap<int, QVector<Profile>> voltageProfiles(const CyclerData &d, int first, int last);
QVector<Profile> voltageProfile(const CyclerData &d, int cycle);

// dQ/dV against V for one cycle, from the constant-current parts (constant-voltage parts have no dV): bins of dv volts,
// smoothed over three bins. Charge positive, discharge negative (the usual layout).
struct Dqdv { QVector<double> v, dqdv; bool charge = true; };
QVector<Dqdv> dqdv(const CyclerData &d, int cycle, double dv = 0.005);

// several files of one cell (a test restarted after an interruption: the vendor software cannot resume) joined in
// time order: times continue (with the real gap when both start times are known), cycles numbered on
CyclerData joinRuns(QVector<CyclerData> parts);

}  // namespace echem
