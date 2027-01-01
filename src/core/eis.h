// Impedance spectra: equivalent circuits, their impedance, and fitting them to measured spectra.
//
// A circuit is written as elements in series (joined by "-") and parallel groups p(a,b,...), e.g.
//     R0-p(R1,Q1)        a resistance in series with a resistance parallel to a constant-phase element
//     R0-p(R1-W1,Q1)     Randles with a Warburg element
// Elements (the number after the letter only names it): R resistance, C capacitance, L inductance, Q constant-phase
// element (parameters Q and n), W semi-infinite Warburg (sigma), Ws finite-length Warburg with a transmissive
// boundary (R, tau): R·tanh√(jωτ)/√(jωτ), Wo finite-length Warburg with a reflective boundary (R, tau):
// R·coth√(jωτ)/√(jωτ); G Gerischer (G_R, G_tau): R/√(1 + jωτ), i.e. Z0/√(k + jω) with R = Z0/√k, τ = 1/k (Boukamp and
// Bouwmeester, Solid State Ionics 157, 29, 2003); T transmission line of a porous electrode (T_Rion, T_Rct, T_Q, T_n):
// √(Rion·Zs)·coth√(Rion/Zs) with Rion the electrolyte resistance along the pores and Zs = Rct ‖ CPE the whole pore wall
// (de Levie, Electrochim. Acta 8, 751, 1963; Bisquert et al., J. Phys. Chem. B 104, 2287, 2000, eq 5); Tb the
// same with blocking walls (Zs = CPE; T_Rion, T_Q, T_n); H Havriliak–Negami (H_R, H_tau, H_a, H_b): R/(1 + (jωτ)^a)^b
// (Havriliak and Negami, Polymer 8, 161, 1967): b = 1 is a Cole–Cole arc (= R‖Q), a = 1 Cole–Davidson.
//
// Fitting: complex nonlinear least squares (Levenberg-Marquardt) on Z' and Z'' together, each residual divided by
// |Z| of the point (modulus weighting, the usual choice when |Z| spans decades); positive parameters are fitted on
// a log scale, CPE exponents between 0 and 1. Standard errors come from the covariance matrix at the minimum.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <complex>
#include <memory>
#include <stdexcept>

namespace echem {

using cplx = std::complex<double>;

struct Spectrum {
    QVector<double> freq;    // Hz
    QVector<cplx> z;         // Z' + j Z'' (ohm); Z'' is negative for a capacitive arc
    bool isEmpty() const { return freq.isEmpty(); }
};

struct Parameter {
    QString name;     // e.g. R1, Q1, n1, W1_tau
    QString unit;     // e.g. "Ω", "F", "S·sⁿ", "" (exponent)
    double value = 0;
    double error = 0;          // standard error after a fit (0: not fitted / fixed)
    bool fixed = false;
    enum Kind { Positive, Exponent, Free } kind = Positive;
    bool atLimit = false;      // after a fit: ran to a bound (an exponent at 1, a value to 0 or ∞); no uncertainty
};

class CircuitError : public std::runtime_error {
public:
    explicit CircuitError(const QString &m) : std::runtime_error(m.toStdString()) {}
    QString message() const { return QString::fromStdString(what()); }
};

class Circuit {
public:
    explicit Circuit(const QString &text);   // throws CircuitError
    ~Circuit();
    Circuit(const Circuit &other);
    Circuit &operator=(const Circuit &other);

    QString text() const { return text_; }
    QVector<Parameter> parameters() const;            // in order, with default values
    cplx impedance(double freq, const QVector<double> &values) const;
    QVector<cplx> impedance(const QVector<double> &freq, const QVector<double> &values) const;
    int count() const;
    // each constant-phase element and the resistances around it (parameter indices, -1: none), for its effective capacitance
    struct CpeSite {
        int q = -1, n = -1;
        int parallelR = -1;   // a resistance alone in parallel with it: p(R,Q)
        int seriesR = -1;     // the one resistance in series at the top level (the electrolyte), if exactly one
        bool blocking = false;   // the element itself in series at the top level (R0-Q1)
    };
    QVector<CpeSite> cpeSites() const;
    struct Node;   // the parsed tree (eis.cpp)

private:
    QString text_;
    std::unique_ptr<Node> root_;
    QVector<Parameter> params_;
};

struct Preset {
    QString name;      // in words
    QString circuit;   // e.g. R0-p(R1,Q1)
    QString use;       // when it applies
};
QVector<Preset> presets();
// a circuit code as people write it: "R0-p(R1,Q1)" → "R₀ + R₁‖Q₁" (subscript numbers, + in series, ‖ in parallel)
QString circuitDisplay(const QString &code);
// parameter names in a text with subscript numbers: "R0 and n1" → "R₀ and n₁"
QString subscriptNames(const QString &text);

// The spectrum's shape: arcs (maxima of -Z''), a low-frequency tail (diffusion, about 45°) or a steep line
// (blocking electrodes, near 90°), and the circuit that matches it.
struct Shape {
    int arcs = 0;
    bool tail = false, blocking = false;
    QString circuit;   // e.g. R0-p(R1,Q1)-p(R2,Q2)-W1
    QString words;     // e.g. "two arcs and a diffusion tail"
};
Shape suggestCircuit(const Spectrum &s);

// Single points that do not belong to the spectrum (a range change, a dropout, |Z| = 0), as indices in increasing order.
// Each point is compared with a curve through its neighbours in frequency; it is named only when it lies far outside the
// scatter of the whole spectrum (and by at least 5 %) and its neighbours agree with each other once it is left out. So a
// step or a drift, which many points show, is not hidden. Never more than a tenth of the points (at least 2), else none.
// The fits, the Kramers-Kronig check and the DRT leave these points out: weighted by 1/|Z|, one of them with a small |Z|
// would outweigh all the others together.
QVector<int> strayPoints(const Spectrum &s);
int distinctFrequencies(const QVector<double> &freq);   // repeats (within 1 %) counted once
Spectrum withoutPoints(const Spectrum &s, const QVector<int> &leaveOut);

// Starting values from the spectrum's shape (high-frequency intercept, arc width, the frequency of the arc's top).
QVector<double> initialGuess(const Circuit &c, const Spectrum &s);

struct FitResult {
    bool ok = false;
    QString message;            // why it failed, or a note
    QVector<Parameter> params;  // fitted values and standard errors
    QVector<double> covariance; // of params, row-major; 0 for a fixed one or one at its limit; empty when not determined
    double chi2 = 0;            // sum of weighted squared residuals
    double chi2nu = 0;          // per degree of freedom
    double meanError = 0;       // mean |Z_fit - Z| / |Z| over the points (fraction)
    int iterations = 0;
    int points = 0;             // used (stray points are not counted)
    QVector<double> strays;     // the frequencies of the stray points left out (see strayPoints)
    bool converged = true;      // false: stopped at the iteration limit
    bool determined = true;     // false: some parameters cannot be told apart (no finite uncertainties)
    bool unique = true;         // false: another set of values fits within 5 % of chi2 with a resistance >2x different
    double altChi2 = 0;         // that other fit's chi2
    QString altParam;           // the first resistance that differs
    QVector<double> altValues;  // its values, in the circuit's order
};

// Fits the circuit to the points of s with fmin <= f <= fmax (0: no limit), from the starting values in start
// (fixed ones kept). Tries a few scalings of the starting values and keeps the best.
FitResult fit(const Circuit &c, const Spectrum &s, const QVector<Parameter> &start, double fmin = 0, double fmax = 0);

// The simplest circuit the data support: each candidate is fitted; one whose parameters are all determined wins
// over one with an undetermined parameter, then the lowest Bayesian information criterion.
struct Choice {
    QString circuit, words;
    FitResult fit;
    int tried = 0;
};
Choice chooseCircuit(const Spectrum &s, double fmin = 0, double fmax = 0);

// The high-frequency intercept with the real axis: where -Z'' crosses 0 at the high-frequency end (interpolated),
// else Z' at the point with the smallest |Z''| there. NaN when there is no data.
double highFrequencyIntercept(const Spectrum &s);

// Kramers-Kronig check (Lin-KK, Schönleber et al., Electrochim. Acta 131, 20, 2014): fits the spectrum with a
// series resistance, inductance and capacitance plus M resistor-capacitor elements whose time constants are spread
// over the measured frequency range; M grows until over-fitting starts (mu <= 0.85). A spectrum from a linear,
// stable, causal system is described to within its noise; large residuals mean drift, non-linearity or a bad point.
struct KkResult {
    bool ok = false;
    int m = 0;                      // RC elements used
    double mu = 0;
    QVector<double> resReal, resImag;   // (Z - Z_KK) / |Z| per point, in the spectrum's order
    QVector<cplx> zKk;
    double meanAbs = 0, maxAbs = 0; // over both parts
    int bad = 0;                    // points that fail
    QVector<int> strays;            // points left out of the check's fit (see strayPoints); they count as bad, too
    static constexpr double badLimit = 0.02;
    // The limit used: 2 %, or more when the spectrum's own noise needs it. A valid spectrum of n points has 2n residuals; the
    // limit is what the largest of them passes in about one of a hundred spectra. The noise comes from the differences between
    // neighbouring residuals, so that a drift (smooth over the frequency) does not count as noise.
    double limit = badLimit;
    double noise = 0;               // of one part of one point, relative to |Z|
    QVector<bool> inRun;            // points in a stretch whose mean residual is beyond its noise (drift below the limit)
    bool fails(int i) const {
        if (i < 0 || i >= resReal.size()) return false;
        return strays.contains(i) || (i < inRun.size() && inRun[i]) || !(std::max(std::abs(resReal[i]), std::abs(resImag[i])) <= limit);
    }
};
KkResult linKK(const Spectrum &s);

// The frequency range of the first (highest-frequency) arc: from the highest frequency down to the minimum of -Z''
// that follows the arc's top (where a diffusion tail or a second process begins). Returns false if there is no arc.
bool firstArc(const Spectrum &s, double *fmin, double *fmax);

// Conductivity (S/cm) of a layer of thickness (cm) and area (cm²) with resistance R (ohm).
inline double conductivity(double resistance, double thicknessCm, double areaCm2) {
    return thicknessCm / (resistance * areaCm2);
}

// Bruce-Vincent (Evans, Vincent and Bruce 1987): t+ = Iss (dV - I0 R0) / (I0 (dV - Iss Rss)).
inline double bruceVincent(double dV, double i0, double iss, double r0, double rss) {
    return iss * (dV - i0 * r0) / (i0 * (dV - iss * rss));
}

}  // namespace echem
