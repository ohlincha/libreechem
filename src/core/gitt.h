// Galvanostatic and potentiostatic intermittent titration (GITT, PITT) of an insertion electrode: the chemical
// diffusion coefficient per pulse and per state of charge.
//
// GITT (Weppner and Huggins, J. Electrochem. Soc. 124, 1569, 1977): for a current pulse of length τ ≪ L²/D,
//     D = 4/(πτ) · (m V_M / (M S))² · (ΔEs/ΔEt)²                                  (the full formula)
//     D = 4/π · (m V_M / (M S))² · (ΔEs / (τ · dE/d√t))²                          (from the slope against √t)
// with m the active mass, M its molar mass, V_M its molar volume, S the area, ΔEs the change of the relaxed potential
// over the pulse and its rest, ΔEt the change during the pulse without the iR jump. The two agree when E is straight
// in √t during the pulse.
// PITT (Wen, Boukamp, Huggins and Weppner, J. Electrochem. Soc. 126, 2258, 1979): after a small potential step the
// current at long times falls as exp(−π²Dt/(4L²)), L = m V_M/(M S), one face blocked.
//
// The core takes a Curve (time, potential, current) so that LibreCycler can pass a cycler's record (Neware GITT steps)
// once its data model is mapped to one; nothing here depends on the file format.
#pragma once

#include "core/methods.h"

namespace echem {

enum class PittGeometry { Unspecified, Slab, Sphere };

struct GittInput {
    Curve curve;
    double massMg = kNaN;          // active mass
    double molarMassGmol = kNaN;   // g/mol of the host formula unit
    double molarVolumeCm3 = kNaN;  // cm³/mol
    double areaCm2 = kNaN;         // electrode–electrolyte area (NaN: from the file)
    PittGeometry geometry = PittGeometry::Unspecified;
    double lengthCm = kNaN;        // optional: the diffusion length directly; replaces m V_M/(M S)
};

struct GittPulse {
    int first = 0, last = 0;       // the pulse (indices, inclusive)
    int restLast = -1;             // end of the rest after it
    double i = 0;                  // A
    double tStart = 0, tau = 0;    // s
    double e0 = kNaN;              // V, relaxed before
    double e0plus = kNaN;          // V, start of the pulse without the iR jump (√t line at t = 0)
    double eEnd = kNaN;            // V, end of the pulse
    double eRelaxed = kNaN;        // V, end of the rest after it
    double dEs = kNaN, dEt = kNaN, ir = kNaN;   // V
    double slope = kNaN, slopeErr = 0, sqrtR2 = kNaN;   // V/s^½ over the straight stretch
    int sqrtFirst = -1, sqrtLast = -1;
    double d = kNaN;               // cm²/s, full formula
    double dSqrt = kNaN, dSqrtErr = 0;   // cm²/s, from the √t slope
    double x = kNaN;               // cumulative change of the stoichiometry at the pulse's end (per formula unit, z = 1)
    double relaxDrift = kNaN;      // mV/h at the end of the rest
    bool relaxed = true, linear = true, plateau = false, longPulse = false;
};

struct PittStep {
    int first = 0, last = 0;
    double v = kNaN, tStart = 0;
    double charge = 0;             // C
    double slope = kNaN, slopeErr = 0;   // 1/s of ln|I| against t
    int fitFirst = -1, fitLast = -1;
    double d = kNaN, dErr = 0;     // cm²/s
    double x = kNaN;
    bool early = false;            // the fit starts before t ≈ 0.1 L²/D (the long-time form not yet valid)
};

struct GittDetail {
    bool pitt = false;
    double length = kNaN;          // cm, m V_M/(M S) or as entered
    QVector<GittPulse> pulses;
    QVector<PittStep> steps;
    double dMedian = kNaN, dMedianErr = 0, dSqrtMedian = kNaN;
    double dMin = kNaN, dMax = kNaN;
};

Result titration(const GittInput &in, GittDetail *detail = nullptr);

}  // namespace echem
