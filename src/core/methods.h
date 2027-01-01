// The analyses, each with the checks that stop a wrong number from being reported.
// A result carries its value only when no Stop finding stands (reportable()).
#pragma once

#include "core/checks.h"
#include "core/eis.h"
#include "core/measure.h"

#include <QString>
#include <QVector>

namespace echem {

struct Quantity {
    QString name, unit;
    double value = kNaN, error = 0;   // error: standard uncertainty (0: none estimated)
};

struct Result {
    QVector<Quantity> values;   // the main result first
    Findings findings;
    bool reportable() const { return !blocks(findings) && !values.isEmpty() && std::isfinite(values.first().value); }
};

// The polarisation resistance of a fitted circuit: Z′ at frequency zero less that at infinite frequency, with the
// uncertainties of the parameters. Not finite: the circuit ends in a capacitance or open diffusion, or has no arc.
Quantity polarisationResistanceOf(const Circuit &c, const FitResult &f, double fmin, double fmax);

// Effective capacitance of each constant-phase element of a fitted circuit, by two named formulas (Hirschorn et al.,
// Electrochim. Acta 55, 6218, 2010, say which applies to which distribution of time constants):
//   Brug et al. 1984 (over the surface): C = Q^(1/n)·(1/Re + 1/Rct)^((n−1)/n); blocking (R0-Q): C = Q^(1/n)·Re^((1−n)/n)
//   Hsu–Mansfeld 2001 (through a film's thickness): C = Q^(1/n)·R^((1−n)/n), R the resistance in parallel with it
// µF/cm² when areaCm2 > 0, else µF. notes: one line on which to quote, and a line for each element left without one
// (which resistance is missing).
QVector<Quantity> cpeCapacitances(const Circuit &c, const FitResult &f, double areaCm2, QStringList *notes = nullptr);

// ---- resistance of an electrolyte layer from a spectrum (blocking electrodes): the high-frequency intercept
struct Intercept {
    double r = kNaN;    // ohm: the resistance used
    double f = kNaN;    // the frequency it was read at
    bool crossing = false;   // -Z'' crosses zero there (else the point nearest the axis)
    double rHigh = kNaN;     // the high-frequency intercept
    bool arc = false;        // an arc lies between the high-frequency intercept and the blocking line
    bool arcOpen = false;    // ... and it is still open at the lowest frequency (no blocking line reached)
    double rArc = kNaN, fArc = kNaN;   // the foot of the blocking line (the arc's low-frequency end)
    bool bulkArc = false;    // r is the arc's end (polymer / solid electrolyte), not the high-frequency intercept
};
// bulkArc: for a polymer or solid electrolyte the bulk is the arc (R ∥ geometric capacitance): read at its end
Intercept readIntercept(const Spectrum &s, bool bulkArc = false);
Findings checkBlockingCell(const EisData &e, const Intercept &x);   // the spectrum suits a resistance reading
// how far off the resistance may be (ohm): the points next to the reading; only for a spectrum without frequencies, where
// neither a Kramers-Kronig check nor a fit can tell
double interceptError(const EisData &e, const Intercept &x);

// ---- resistances on both sides of an arc without the frequencies: the circle through its points. R‖Q is a circle in the
// Nyquist plot whatever its frequencies (its centre below the axis for a CPE), so the crossings are R0 and R0 + R1.
struct ArcCircle {
    bool ok = false;
    QString why;                     // not ok: in words
    double left = kNaN, leftErr = 0, right = kNaN, rightErr = 0;   // ohm, the crossings with the real axis
    double cx = kNaN, cy = kNaN, radius = kNaN;   // the circle, in Z' and -Z''
    double residual = 0;             // rms distance of the points from it, as a fraction of the radius
    int points = 0;
};
// the errors: the points' scatter, and how far the crossings move with the part of the falling side that is used (a
// diffusion tail or a second process pulls it)
ArcCircle arcCircle(const Spectrum &s);

// ---- calibration: cell constant (1/cm) from a KCl standard
// KCl conductivity at temperature T (°C) for a standard labelled sigma25 (S/cm at 25 °C); NaN outside 0–35 °C.
double kclConductivity(double sigma25, double tempC);
Result cellConstant(const EisData &standard, double sigma25, double tempC);

// ---- conductivity (S/cm) of an electrolyte or electrolyte-filled separator
// geometry: thickness (cm) and area (cm²); or cellConstant (1/cm) > 0 from a KCl calibration (used if given).
Result conductivity(const EisData &e, double thicknessCm, double areaCm2, double cellConstantPerCm = 0, bool bulkArc = false);

// ---- MacMullin number: electrolyte conductivity / conductivity of the soaked separator
struct Layered {
    EisData data;
    int layers = 1;
};
struct MacMullinInput {
    QVector<Layered> measurements;   // one per stack (1, 2, 3 ... layers) or a single one
    double layerThicknessCm = kNaN, areaCm2 = kNaN;
    double sigma0 = kNaN;            // electrolyte conductivity, S/cm
    double sigma0TempC = kNaN, measuredTempC = kNaN;
    double thicknessErrCm = 0;       // standard uncertainty of one layer's thickness (0: not given)
    double sigma0ErrRel = 0;         // relative standard uncertainty of the electrolyte conductivity
    double porosity = kNaN;          // 0..1, optional: tortuosity factor = N_M * porosity
};
struct MacMullinDetail {
    QVector<int> layers;
    QVector<double> r;               // ohm, per measurement (high-frequency intercept)
    QVector<double> lineR;           // ohm, the straight line's value at that stack (NaN: one stack size)
    double slope = kNaN, intercept = kNaN, interceptErr = 0, r2 = kNaN;
    double relThickness = 0, relSigma0 = 0, relFit = 0;   // contributions to the relative uncertainty
};
Result macMullin(const MacMullinInput &in, MacMullinDetail *detail = nullptr);

// ---- Bruce-Vincent transference number (Evans, Vincent, Bruce, Polymer 28, 2324, 1987)
struct BruceVincentInput {
    EisData before, after;
    Curve polarisation;               // chronoamperometry at a small constant voltage
    double dV = kNaN;                 // V; NaN: from the curve (its mean potential)
    QString circuit = QStringLiteral("R0-p(R1,Q1)");   // R0 = electrolyte, the other R's = interface
    bool symmetricMetalCell = false;  // the user confirms metal|electrolyte|metal
    QString metal = QStringLiteral("Na");   // "Na" or "Li"
    bool useMeasuredI0 = false;       // default: I0 = dV / (Rb + Ri) from the first spectrum
    QVector<EisData> during;          // spectra taken during the polarisation, at the same voltage (TPOL: when)
};
struct BruceVincentDetail {
    FitResult fitBefore, fitAfter;
    ArcCircle circleBefore, circleAfter;   // instead of the fit, for a spectrum without frequencies
    double fminBefore = 0, fmaxBefore = 0, fminAfter = 0, fmaxAfter = 0;
    double rb0 = kNaN, ri0 = kNaN, rbss = kNaN, riss = kNaN, i0 = kNaN, i0measured = kNaN, iss = kNaN, dV = kNaN;
    double relaxTau = kNaN;      // s, the current's relaxation time
    double driftPerHour = 0;     // fraction of the current per hour, after the relaxation (0: none found)
    // t+ from each spectrum during the polarisation (with the current just before it), and from the 'after' one
    QVector<double> duringT, duringRi, duringIss, duringTplus;
};
Result bruceVincent(const BruceVincentInput &in, BruceVincentDetail *detail = nullptr);

// ---- electrochemical stability window from a linear sweep
struct WindowInput {
    Curve sweep;
    double areaCm2 = kNaN;            // NaN: from the file
    double thresholdAcm2 = 1e-5;      // current density counted as breakdown (0.01 mA/cm²)
    QString metal = QStringLiteral("Na");   // the counter/reference metal: "Na" or "Li"
};
struct WindowDetail {
    bool anodic = true;
    int end = 0;                      // the first sweep: points 0..end-1
    double limit = kNaN;              // V, threshold method
    // tangent method: baseline j = baseA + baseB·E over [base0, base1], tangent j = tanA + tanB·E over [tan0, tan1] (A/cm²)
    double baseA = kNaN, baseB = kNaN, base0 = kNaN, base1 = kNaN;
    double tanA = kNaN, tanB = kNaN, tan0 = kNaN, tan1 = kNaN;
    double onset = kNaN;              // V, where they cross
    double peak = kNaN;               // V, a current peak after the threshold (an electrode reaction), NaN: none
};
Result stabilityWindow(const WindowInput &in, WindowDetail *detail = nullptr);

// ---- instrument check on a resistor of known value (measured with a multimeter)
// curve: a CV or LSV across the resistor; per current range, the measured resistance and its deviation.
struct RangeCheck {
    int range = -1;
    int points = 0;
    double r = kNaN, deviation = kNaN;   // ohm, fraction
    bool pass = false;
};
Result resistorCheckDc(const Curve &c, double nominalOhm, double tolerance, QVector<RangeCheck> *ranges = nullptr);
// spectrum: EIS on the resistor; |Z| should equal it and the phase be ~0 up to the instrument's bandwidth.
Result resistorCheckAc(const EisData &e, double nominalOhm, double tolerance);
// The AC dummy cell (R0 + R1 parallel C1, e.g. Gamry's: 200 Ω + 3 kΩ parallel ~860 nF): the circuit fitted to the spectrum,
// each value against its nominal (resistors within tolR, the capacitor within tolC), the fit within 1 % of the points.
Result dummyCellCheckAc(const EisData &e, double r0, double r1, double c1, double tolR, double tolC);

}  // namespace echem
