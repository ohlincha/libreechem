// Cyclic voltammetry: peaks over a baseline, cycle to cycle, and over several scan rates the b-value
// (i = a·v^b), the capacitive share (k1·v + k2·v^½ over the loop area) and Randles–Ševčík diffusion coefficients.
#pragma once

#include "core/methods.h"

namespace echem {

struct CvPeak {
    bool found = false;
    bool anodic = true;
    double ep = kNaN, epErr = 0;   // V
    double ip = kNaN;          // A above the baseline (positive for both directions)
    double ipErr = kNaN;       // A, 1 sigma: the baseline under the peak
    double iRaw = kNaN;        // A, the measured current at the peak
    double baseA = kNaN, baseB = kNaN;   // baseline: i = baseA + baseB·E (a decaying one: its tangent at the peak)
    QVector<double> baseE, baseI;        // the baseline as drawn, where it is not straight (V, A)
    int at = -1;                         // index of the peak in the readable rows
    double eBase0 = kNaN, eBase1 = kNaN; // the potentials the baseline was fitted over
    bool flatBaseline = false; // too little charging current before the peak: a level baseline
    double prominence = kNaN;  // A, how far the current falls on either side before rising past the peak again
    bool overloaded = false;   // an overload flag at the peak (not a range switch's one-point transient)
    bool clipped = false;      // at the current limit
};

struct CvCouple {              // an anodic and a cathodic peak paired by potential (Epa >= Epc)
    int a = -1, c = -1;        // indices into CvCurveDetail::peaksA / peaksC
    bool ambiguous = false;    // another partner lay nearly as close
};

struct CvSweep {
    int first = 0, last = 0;   // indices into the curve (inclusive)
    bool anodic = true;        // potential increasing
};

struct CvCurveDetail {
    double rate = kNaN;             // V/s
    bool turned = false;            // oxidation is negative in the file; every current here is turned round
    QVector<CvSweep> sweeps;        // of the cycle used
    int cycle = 0;                  // the cycle used, numbered as in the file (Gamry's CURVEn), 0: none complete
    int cycles = 0;                 // complete cycles (a full sweep each way) in the file
    CvPeak anodic, cathodic;        // the main peaks of the cycle used: the largest current in each sweep
    QVector<CvPeak> peaksA, peaksC; // every clear peak of the cycle used, by potential
    QVector<CvCouple> couples;      // the peaks paired into redox couples, the main one first
    QVector<double> cycleIpa, cycleIpc;   // per complete cycle: the measured current at the main peak (A, signed; NaN: no peak)
    double charging = 0;            // A, the mean current that grows with v (several rates; 0: not known)
    bool excluded = false;          // one of several rates, overloaded at a peak: left out of every result
};

struct CvInput {
    QVector<Curve> curves;     // one per scan rate
    QVector<double> rates;     // V/s per curve; NaN or missing: from the file
    double areaCm2 = kNaN;     // for current densities and Randles–Ševčík
    double ruOhm = kNaN;       // uncompensated resistance (from the impedance high-frequency intercept), optional
    int electrons = 0;         // Randles–Ševčík: n (0: not wanted)
    double concMolL = kNaN;    // Randles–Ševčík: bulk concentration
    double tempC = 25;
};

struct CvDetail {
    QVector<CvCurveDetail> curves;
    double bA = kNaN, bAErr = kNaN, bC = kNaN, bCErr = kNaN;   // log|ip| against log v
    double logaA = kNaN, logaC = kNaN;                          // intercepts (A, V/s)
    QVector<double> capShare;             // per curve, 0..1 (NaN: not worked out): the charge that grows with v
    QVector<double> capShareErr;          // 1 sigma, 0..1
    double dA = kNaN, dAErr = kNaN, dC = kNaN, dCErr = kNaN;   // cm²/s
    // with a cell resistance: the same without its correction (as if none were entered), and how much it raised a peak at most
    double dANoIr = kNaN, dANoIrErr = kNaN, dCNoIr = kNaN, dCNoIrErr = kNaN, irPeakRaise = 0;   // cm²/s; fraction
};

// the file draws oxidation negative: the current runs clockwise the wrong way round the loop (below on the way up) and
// does not rise with the potential either (a pit that goes on dissolving on the way back does)
bool oxidationNegative(const Curve &c);
Curve turnedRound(Curve c);   // every current with the other sign
QVector<CvSweep> splitSweeps(const Curve &c, int first, int last);   // at the turning points
double scanRateOf(const Curve &c);                                  // V/s: the file's setting, else from the data
// a file with several scan rates in turn (one run stepping the rate) as one curve per rate, cycles numbered from 1 in
// each; a file with one rate comes back as it is
QVector<Curve> splitByRate(const Curve &c);
// V: what the resistance adds to the separation of the main peaks. More than the current times Ru, because the interface
// also scans more slowly while the current rises (calculated: planar diffusion, Butler-Volmer kinetics, a double layer)
double separationByResistance(const CvCurveDetail &c, double ruOhm, int electrons, double tempC);
Result cyclicVoltammetry(const CvInput &in, CvDetail *detail = nullptr);

}  // namespace echem
