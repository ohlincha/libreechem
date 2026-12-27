// Current and potential transients: chronoamperometry (a potential step: charge, steady current, decay, Cottrell),
// galvanostatic cycling of symmetric metal cells or a resistor (overpotential per cycle, short circuits, Sand's
// transition time, V/I), and charge-discharge of capacitors and batteries (capacitance, ESR, efficiencies, retention,
// self-discharge). Units SI: s, V, A, C, F; areas in cm² as the files give them.
#pragma once

#include "core/methods.h"

namespace echem {

// The tables of a Gamry file joined in time (a charge then a rest table, a self-discharge's hold then its decay), as one
// curve; a table without a current column counts as open circuit (I = 0). Other files: loadCurve. Throws LoadError.
Curve loadTransient(const QString &path);

// ---- chronoamperometry
struct CaInput {
    Curve curve;
    double areaCm2 = kNaN;    // NaN: from the file
    int electrons = 0;        // Cottrell: n (0: no diffusion coefficient wanted)
    double concMolL = kNaN;   // Cottrell: bulk concentration of the reacting species
};
struct CaStep {
    int first = 0, last = 0;  // indices (inclusive)
    double v = kNaN;          // V, the mean potential
    double t0 = 0, t1 = 0;    // s, start (the previous step's last point, or the first point) and end
    double charge = 0;        // C
    double iEnd = kNaN;       // A, the current at the end (mean of the last points)
};
struct CaDetail {
    QVector<CaStep> steps;
    int step = -1;                       // the step analysed (the longest)
    double charge = 0;                   // C, the whole file
    double iss = kNaN, issErr = 0;       // A, the current at the end of the step analysed (last 10 %)
    double driftPerHour = kNaN;          // fraction of the end current per hour, from the last 20 % of the step
    bool steady = false;
    double tau = kNaN, tauErr = 0;       // s, I = Iinf + A·exp(−t/τ) over the step
    double iInf = kNaN, amp = kNaN;      // A, the fit's limit and amplitude
    double noise = kNaN;                 // relative scatter of the current about the tail line
    int rangeSwitches = 0, rangeJumps = 0;
    // Cottrell: I against t^-1/2 over a straight stretch (indices into the curve), slope in A·s^1/2
    int cotFirst = -1, cotLast = -1;
    double cotSlope = kNaN, cotSlopeErr = 0, cotIntercept = kNaN, cotR2 = kNaN;
    double d = kNaN, dErr = 0;           // cm²/s
};
Result chronoamperometry(const CaInput &in, CaDetail *detail = nullptr);

// ---- galvanostatic steps and cycling
enum class CpCell { SodiumSymmetric, LithiumSymmetric, Resistor };
struct CpInput {
    Curve curve;
    CpCell cell = CpCell::SodiumSymmetric;
    double areaCm2 = kNaN;    // NaN: from the file
};
struct CpSegment {
    int first = 0, last = 0;  // indices (inclusive)
    double i = 0;             // A, the mean current
    double t0 = 0, t1 = 0;    // s
    double vMean = kNaN;      // V, mean over the segment after its first tenth
    double vEnd = kNaN, vMaxAbs = kNaN;
    int cycle = 0;            // 1-based: a plating and a stripping step make one cycle
    bool rest = false;        // no current
    bool shorted = false;     // the voltage had collapsed in this step
    double sandTau = kNaN;    // s, a transition (sharp rise of |V|) seen in this step
};
struct CpDetail {
    QVector<CpSegment> segs;
    QVector<double> cycleEta;            // V, per cycle: the mean |V| of its two steps (NaN: shorted)
    QVector<double> cycleEtaEnd;         // V, per cycle: the larger |V| at the end of its steps
    int cycles = 0;                      // complete cycles
    int shortSeg = -1;                   // the segment in which the voltage first collapsed
    double shortTime = kNaN;             // s
    int softShorts = 0;                  // collapses that recovered
    double growthPerCycle = kNaN, growthErr = 0;   // V per cycle, before any short
    double r = kNaN, rErr = 0, offset = kNaN;      // resistor: V = offset + R·I
    double sandITau = kNaN, sandSpread = kNaN;     // A·s^1/2 (median), relative spread over the steps with one
};
Result galvanostatic(const CpInput &in, CpDetail *detail = nullptr);

// ---- charge-discharge of a capacitor or battery, and self-discharge
struct GcdInput {
    Curve curve;
    double massMg = kNaN;     // active mass (both electrodes of a two-electrode cell), optional
    QVector<double> switchTimes;   // s, the steps' recorded start times (a file's step table), optional
};
struct GcdCycle {
    int charge = -1, discharge = -1;     // segment indices (−1: missing)
    double qCharge = kNaN, qDischarge = kNaN;     // C
    double eCharge = kNaN, eDischarge = kNaN;     // J
    double cap = kNaN, capErr = 0;       // F, from the slope of the discharge after the IR drop
    double capIntegral = kNaN;           // F, I·Δt/ΔV over the discharge after the IR drop
    double linearity = kNaN;             // r² of the discharge's straight-line fit
    double irDrop = kNaN, esr = kNaN, esrErr = 0;    // V, Ω
    bool esrFit = false;                 // extrapolated from a straight stretch (else the first point)
    double ce = kNaN, ee = kNaN;         // coulombic and energy efficiency (0..1); no energy efficiency (NaN) below 0 V
    double qErr = 0;                     // of the discharge, relative: its end is known to a sample interval
    double ceErr = 0;                    // relative, of both: each step's ends are known to a sample interval
};
struct GcdSegment {
    int first = 0, last = 0;
    double i = 0;
    double t0 = 0, t1 = 0;
    enum Kind { Charge, Discharge, Rest, Hold } kind = Rest;   // Hold: at a constant voltage (current falls)
};
struct GcdDetail {
    QVector<GcdSegment> segs;
    QVector<GcdCycle> cycles;
    double retention = kNaN;             // last cycle's capacitance (else discharge charge) / first's
    // self-discharge: the first open-circuit rest after a charge or hold
    int restSeg = -1;
    double v0 = kNaN, vEnd = kNaN, restS = kNaN;   // V at the start and end of the rest, its length
    double vErr = 0;                     // V: the noise of one reading during the rest
    double vRetention = kNaN;            // vEnd / v0
    double dropPerHour = kNaN;           // V/h over the rest's first hour (or all of it)
    double leakage = kNaN;               // A, current at the end of a constant-voltage hold
    double holdV = kNaN, holdSet = kNaN; // V: measured at the end of the hold, and the setting
    QString decayModel;                  // "diffusion" (V ∝ √t), "ohmic leakage" (exp) or empty
};
Result chargeDischarge(const GcdInput &in, GcdDetail *detail = nullptr);

}  // namespace echem
