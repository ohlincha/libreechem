// Distribution of relaxation times (DRT) from an impedance spectrum.
//
// Z(ω) = R∞ + jωL + ∫ γ(ln τ) / (1 + jωτ) d ln τ, with γ ≥ 0 described by piecewise-linear (hat) functions on a grid
// of ln τ (Wan et al., Electrochim. Acta 184, 483, 2015). Real and imaginary parts are fitted together, each residual
// divided by |Z|; Tikhonov (ridge) regularisation on the first derivative of γ keeps the inversion stable. The
// regularisation parameter λ is taken at the corner of the L-curve, the point of largest curvature of log |residual|
// against log |Dγ|, each step of γ taken relative to |Z| at its time constant (Hansen, SIAM Rev. 34, 561, 1992); generalised cross-validation (Golub, Heath and Wahba,
// Technometrics 21, 215, 1979; for DRT: Saccoccio et al., Electrochim. Acta 147, 470, 2014) is the alternative and the
// fallback when the curve has no corner. Both are worked out for the unconstrained ridge problem; the final γ is then
// fitted with γ ≥ 0 (non-negative least squares). Cross-validation mostly chose the weakest
// regularisation searched and split arcs into many small peaks, hence the L-curve by default.
#pragma once

#include "core/methods.h"

namespace echem {

struct DrtInput {
    EisData data;
    double lambda = 0;          // > 0: use this λ; 0: chosen automatically
    enum Choice { LCurve, Gcv } choice = LCurve;   // how: the L-curve's corner (default) or cross-validation
    bool trimEnds = true;       // leave out end points that fail the Kramers–Kronig check (as the impedance fit does)
};

struct DrtPeak {
    double tau = kNaN, f = kNaN;       // s, Hz (f = 1/(2πτ))
    double tauErr = 0;                 // s
    double r = kNaN, rErr = 0;         // Ω: the area under the peak; uncertainty from parts of the spectrum and other λ
    double gammaMax = kNaN;            // Ω, the height
    int first = 0, last = 0;           // grid indices of the peak's span
    bool nearEdge = false;             // within half a decade of the measured range's limits: maybe an artefact
    bool possible = false;             // gone with part of the points left out, or with a λ that describes the spectrum as well
};

struct DrtDetail {
    QVector<double> tau, gamma;        // the grid (s) and γ (Ω per unit ln τ)
    QVector<double> gammaLo, gammaHi;  // γ with λ/3 and 3λ
    double rInf = kNaN, rInfErr = 0, inductance = kNaN;
    double lambda = kNaN, lambdaMax = kNaN;   // the λ used; the largest that still describes the spectrum as well
    QString lambdaSelector;
    QVector<double> lambdas, gcv;      // the λ scanned and its score
    QVector<double> fitFreq;           // the frequencies used
    QVector<cplx> zFit;                // the model at them
    double meanError = kNaN;           // mean |Z_model − Z| / |Z|
    double rPol = kNaN, rPolErr = 0;   // Ω, the area under γ
    QVector<DrtPeak> peaks;            // by τ, short first
    double fmin = kNaN, fmax = kNaN;   // the range used
    double perDecade = kNaN;           // measured frequencies per decade (repeats counted once)
    int leftOut = 0;                   // end points left out (Kramers–Kronig)
    KkResult kk;
};

Result distributionOfRelaxationTimes(const DrtInput &in, DrtDetail *detail = nullptr);

}  // namespace echem
