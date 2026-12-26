// Corrosion and electrode kinetics: Tafel analysis, polarisation resistance (LPR), cyclic polarisation, the corrosion
// (open-circuit) potential, rotating disc (Levich, Koutecký–Levich), Mott–Schottky and the exchange current from the
// charge-transfer resistance of a spectrum. Units SI (V, A, Ω, s) with areas in cm² and current densities in A/cm².
// Potentials as in the file (vs the reference electrode). Each analysis returns a Result whose findings say what to do.
#pragma once

#include "core/methods.h"

#include <cmath>

namespace echem {

constexpr double kRgas = 8.314462618, kFaradayC = 96485.33212;

// ---- corrosion rate (ASTM G102): CR (mm/y) = 3.27e-3 · icorr (µA/cm²) · EW / ρ (g/cm³)
struct Metal {
    QString name;
    double ew = kNaN;        // equivalent weight, g (molar mass / electrons per atom)
    double density = kNaN;   // g/cm³
};
QVector<Metal> metals();     // pure metals (EW = molar mass / valence), carbon steel, 304 and 316 (ASTM G102 EW)
double corrosionRate(double icorrAcm2, double ew, double density);   // mm/year, NaN when EW or ρ are missing
// Stern–Geary constant B (V) from the Tafel slopes (V/decade); an infinite slope (a diffusion-limited branch) allowed
double sternGeary(double ba, double bc);

// ---- what a polarisation file holds
enum class PolKind { Unknown, Ocp, Lpr, Tafel, Cyclic };
// the TAG first (CORPOT, POLRES, TAFEL, POTENTIODYNAMIC, CYCPOL, LSV), else the shape: no current or no potential
// change = open circuit; a sweep that turns back = cyclic; a span of ≤ 60 mV = LPR; else Tafel
PolKind polKindOf(const Curve &c);
QString polKindName(PolKind k);
// a polarisation or open-circuit file: Gamry (also CORPOT tables without a current column) or CSV (time and potential,
// with or without current). Throws LoadError.
Curve loadPolarisation(const QString &path);

// ---- Tafel analysis
struct TafelInput {
    Curve curve;
    double areaCm2 = kNaN;    // NaN: from the file (else 1 cm² with a note)
    double ruOhm = 0;         // uncompensated resistance; 0: no ohmic correction
    double ew = kNaN, density = kNaN;   // for the corrosion rate (optional)
};
struct TafelLine {
    bool ok = false;
    int first = -1, last = -1;          // indices into TafelDetail::e/j
    double slope = kNaN, slopeErr = 0;  // V/decade (positive for both branches)
    double a = kNaN, b = kNaN;          // log10|j| = a + b·E
    double decades = 0, r2 = kNaN;
    double sd = 0, mx = 0, sxx = 0;     // scatter about the line, mean potential, Σ(E − mean)²
    int n = 0;
    double errAt(double e) const { return n > 2 && sxx > 0 ? sd * std::sqrt(1.0 / n + (e - mx) * (e - mx) / sxx) : 0; }   // of log10|j|
};
struct TafelDetail {
    QVector<double> e, j;               // the sweep used: iR-corrected potential (V) and current density (A/cm²)
    QVector<double> eRaw;               // the potential as measured
    double area = kNaN;
    double ecorr0 = kNaN;               // where the current changes sign
    bool bvOk = false;                  // Butler–Volmer (Stern–Geary) fit near Ecorr
    double ecorr = kNaN, ecorrErr = 0, icorr = kNaN, icorrErr = 0;   // A/cm²
    double ba = kNaN, baErr = 0, bc = kNaN, bcErr = 0;             // V/decade
    double window = kNaN;               // V, the largest |η| of the fit
    double fitAbove = kNaN, fitBelow = kNaN;   // V above and below Ecorr that the fit uses
    double rho = 0;                     // icorr·(1 + ρ)/ρ is the cathodic limiting current; 0: none (or βc infinite)
    TafelLine anodic, cathodic;         // linear Tafel regions
    double ecorrT = kNaN, icorrT = kNaN, icorrTErr = 0;   // where the two lines cross
    double maxIrDrop = 0;               // V, the largest correction applied
    bool cathodicLimited = false;       // the cathodic branch flattens (diffusion-limited oxygen reduction)
    double rate = kNaN, rateErr = 0;    // mm/year
};
// the fitted equation's current density at a potential (needs bvOk)
double tafelCurrent(const TafelDetail &d, double e);
Result tafel(const TafelInput &in, TafelDetail *detail = nullptr);

// ---- polarisation resistance (ASTM G59)
struct LprInput {
    Curve curve;
    double areaCm2 = kNaN;
    double ruOhm = 0;          // subtracted from the measured slope
    double ba = kNaN, bc = kNaN;   // V/decade, for B (bc may be infinite: diffusion-limited)
    double bV = kNaN;          // Stern–Geary B in V, entered directly (used when the slopes are not given)
    double windowV = 0.010;    // ± about Ecorr for the slope
    double ew = kNaN, density = kNaN;
};
struct LprDetail {
    QVector<double> e, j;      // potential (V) and current density (A/cm²)
    double area = kNaN;
    double ecorr = kNaN, ecorrErr = 0;   // V, where the fitted curve passes zero current
    double rp = kNaN, rpErr = 0;     // Ω·cm² (Ru subtracted)
    double slope = kNaN, intercept = kNaN;   // the tangent there: E = intercept + slope·j (Ω·cm²)
    double rpNarrow = kNaN, rpWide = kNaN;   // Ω·cm² over half and twice the window (linearity)
    double b = kNaN;                 // V
    bool bAssumed = false;
    double icorr = kNaN, icorrErr = 0;   // A/cm²
    double rate = kNaN, rateErr = 0;
    int points = 0;
};
Result polarisationResistance(const LprInput &in, LprDetail *detail = nullptr);

// ---- cyclic polarisation (pitting)
struct CycPolInput {
    Curve curve;
    double areaCm2 = kNaN;
    double thresholdAcm2 = 1e-4;     // breakdown: the forward current density passes this (100 µA/cm²)
};
enum class Pitting { NotDecided, Likely, NotSeen };
struct CycPolDetail {
    QVector<double> e, j;            // the whole curve
    double area = kNaN;
    int apex = -1;                   // index of the reversal (highest potential)
    double ecorr = kNaN;
    bool passive = false;
    double passiveFrom = kNaN, passiveTo = kNaN;   // V
    double ipass = kNaN, ipassErr = 0;            // A/cm²
    double ebreak = kNaN;            // V, breakdown (pitting) potential; NaN: none up to the apex
    double erp = kNaN, erpErr = 0;   // V, repassivation (protection) potential: the reverse scan meets the forward one
    Pitting pitting = Pitting::NotDecided;
    double loopTop = kNaN, loopBottom = kNaN;   // V: here the reverse current is clearly above the forward one
    double loopFactor = kNaN;        // ... by up to this factor
    bool positiveHysteresis = false; // there is such a range
    double loopArea = kNaN;          // A·V/cm² between the reverse and the forward scan, over the loop (else from the vertex to Ecorr)
    double apexE = kNaN, apexJ = kNaN;
};
Result cyclicPolarisation(const CycPolInput &in, CycPolDetail *detail = nullptr);

// ---- open-circuit (corrosion) potential against time
struct OcpDetail {
    double eFinal = kNaN, eFinalErr = 0;   // V, mean over the last tenth (at least the last 10 points)
    double drift = kNaN, driftErr = 0;     // V/s over the last fifth
    double einf = kNaN, einfErr = 0, tau = kNaN, tauErr = 0;   // E = E∞ + A·exp(−t/τ) over the record
    double noise = kNaN;                   // V, scatter about the tail line
    int transients = 0;                    // sudden drops that recover (metastable pits)
    double span = 0;                       // s
    bool steady = false;
};
Result openCircuit(const Curve &c, OcpDetail *detail = nullptr);

// ---- rotating disc: Levich and Koutecký–Levich
struct RdeCurve {
    Curve curve;
    double rpm = kNaN;         // NaN: from the file (setting or name), else unknown
};
// the rotation rate of a file: a setting (ROTATION, RPM, ROTATIONRATE, ...) or "1600rpm" in its name; NaN if none
double rotationOf(const Curve &c);
struct RdeInput {
    QVector<RdeCurve> curves;
    double areaCm2 = kNaN;
    int electrons = 0;         // n (0: unknown)
    double concMolL = kNaN;    // bulk concentration
    double nuCm2s = 0.01;      // kinematic viscosity (water 0.010 cm²/s at 20 °C)
    double diffCm2s = kNaN;    // D, if known (then n follows)
    double potential = kNaN;   // V for the limiting current; NaN: chosen where the curves are flattest
    double klPotential = kNaN; // V for Koutecký–Levich; NaN: where the current is half the limiting one at the top rate
};
struct RdeDetail {
    QVector<double> rpm, omegaHalf;        // rad^½ s^-½
    QVector<double> iLim, iKl;             // A (magnitude) at the two potentials, per curve (sorted by rpm)
    QVector<int> order;                    // curve index per row
    double area = kNaN;
    double potential = kNaN, klPotential = kNaN;
    double levSlope = kNaN, levSlopeErr = 0, levIntercept = kNaN, levInterceptErr = 0, levR2 = kNaN;   // A per rad^½ s^-½
    double d = kNaN, dErr = 0;             // cm²/s
    double nLev = kNaN, nLevErr = 0;
    double klSlope = kNaN, klSlopeErr = 0, klIntercept = kNaN, klInterceptErr = 0, klR2 = kNaN;   // 1/A vs ω^-½
    double ik = kNaN, ikErr = 0;           // A
    double nKl = kNaN, nKlErr = 0;
    double plateauSlope = kNaN;            // relative change of the top curve's current per 100 mV at the potential
    bool cathodic = false;
};
Result rotatingDisc(const RdeInput &in, RdeDetail *detail = nullptr);

// ---- Mott–Schottky
struct MsInput {
    QVector<EisData> files;    // one file with a DC sweep (Gamry), or one file per potential, at one or more frequencies
    double areaCm2 = kNaN;
    double permittivity = kNaN;   // relative; NaN: no carrier density
    double tempC = 25;
};
struct MsSeries {
    double f = kNaN;
    QVector<double> e, invC2;      // V, cm⁴/F²
    QVector<double> phase;         // degrees (−Z'' positive: capacitive)
    int first = -1, last = -1;     // the straight stretch (indices into e)
    double slope = kNaN, slopeErr = 0, intercept = kNaN, interceptErr = 0, r2 = kNaN;
    double e0 = kNaN;              // V, where the line reaches 1/C² = 0
    double efb = kNaN, efbErr = 0; // V, e0 ∓ kT/e
    double n = kNaN, nErr = 0;     // cm⁻³
    bool nType = true;
};
struct MsDetail {
    QVector<MsSeries> series;      // by frequency, high to low
    int main = -1;                 // the frequency reported
    double efbSpread = kNaN;       // V, largest minus smallest flat-band potential over the frequencies
    double nSpread = kNaN;         // relative spread of the carrier density
    double area = kNaN;
};
Result mottSchottky(const MsInput &in, MsDetail *detail = nullptr);

// ---- charge transfer from a spectrum: Rct → exchange current density, or (at Ecorr) Rp → icorr
struct KineticsInput {
    EisData data;
    QString circuit = QStringLiteral("R0-p(R1,Q1)");   // the charge-transfer resistance is R1
    int electrons = 1;
    double tempC = 25;
    double areaCm2 = kNaN;
    bool corroding = false;    // a corroding metal at its corrosion potential: R1 is Rp, icorr = B/Rp
    double bV = kNaN;          // Stern–Geary B (corroding)
    double concMolL = kNaN;    // redox couple: equal concentrations of both forms → k⁰
    double ew = kNaN, density = kNaN;
};
struct KineticsDetail {
    KkResult kk;
    FitResult fit;
    double fmin = 0, fmax = 0;
    double rct = kNaN, rctErr = 0;   // Ω
    double ru = kNaN;                // Ω, the series resistance (R0)
    double area = kNaN;
};
Result chargeTransfer(const KineticsInput &in, KineticsDetail *detail = nullptr);

}  // namespace echem
