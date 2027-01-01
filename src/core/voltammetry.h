// Voltammetry beyond peak finding: the double-layer capacitance and electrochemically active surface area from CVs at
// several scan rates in a window without reactions; electron-transfer rate constants from the peak separation over
// the scan rates (Nicholson for dissolved species, Laviron for surface-bound ones); differential pulse and square-wave
// voltammetry (peaks over a baseline, calibration across files, limit of detection). Units SI (V, A, s) except where
// the name says otherwise.
#pragma once

#include "core/methods.h"

namespace echem {

// ---- double-layer capacitance / electrochemically active surface area
struct CdlInput {
    QVector<Curve> curves;     // one per scan rate (splitByRate applied)
    QVector<double> rates;     // V/s per curve; NaN or missing: from the file
    double eMid = kNaN;        // V, where the current is read; NaN: the middle of the window
    double specificCapUFcm2 = kNaN;   // µF/cm², the capacitance of a flat surface of the material (for ECSA)
    double areaCm2 = kNaN;     // geometric area (roughness factor); NaN: from the file
};
struct CdlDetail {
    QVector<double> rate, ia, ic;   // V/s; A at eMid on the anodic and cathodic sweep
    QVector<int> cycle;             // the cycle used per curve
    QVector<bool> turned;           // per input curve: oxidation is negative in the file, turned round here
    double eMid = kNaN, eLo = kNaN, eHi = kNaN;
    double slopeA = kNaN, slopeC = kNaN;          // F: dia/dv and −dic/dv
    double cdl = kNaN, cdlErr = 0, r2 = kNaN, intercept = kNaN;   // from (ia − ic)/2 against v
    double ecsa = kNaN, ecsaErr = 0, roughness = kNaN;
    double flatness = kNaN;         // largest deviation of the current from a flat box inside the window, relative
    bool faradaic = false;          // a reaction's peak or wave in the window
};
Result doubleLayerCapacitance(const CdlInput &in, CdlDetail *detail = nullptr);

// ---- electron-transfer rate constant from CVs at several scan rates
enum class EtRegime { Auto, Diffusion, Surface };
struct EtInput {
    QVector<Curve> curves;
    QVector<double> rates;
    int electrons = 1;
    double tempC = 25;
    double dCm2s = kNaN;       // diffusion coefficient (Nicholson); NaN: from Randles–Ševčík with concMolL and the area
    double concMolL = kNaN;
    double areaCm2 = kNaN;
    double ruOhm = kNaN;       // uncompensated resistance: the peaks are corrected by i·Ru
    double alpha = kNaN;       // transfer coefficient (Laviron); NaN: from the fast-rate slopes, else 0.5
    EtRegime regime = EtRegime::Auto;
    // a dissolved couple's separation is corrected by i·Ru plus a part of the peak and charging currents (our simulations,
    // cv.h separationByResistance); true: by i·Ru alone (for the comparison k0PlainIr)
    bool plainIr = false;
};
struct EtDetail {
    QVector<double> rate, epa, epc, ipa, ipc, dEp;   // per curve; dEp corrected for i·Ru (V)
    QVector<bool> turned;         // per input curve: oxidation is negative in the file, turned round here
    QVector<double> psi, k0;      // Nicholson per curve (NaN outside its range)
    QVector<double> ksRate;       // Laviron per curve, s⁻¹
    EtRegime regime = EtRegime::Auto;
    double b = kNaN;              // log ip against log v (mean of both peaks)
    double k0Mean = kNaN, k0Err = 0;   // cm/s
    double k0Lower = kNaN;        // cm/s: reversible at every rate, k0 is above this
    double e0 = kNaN;             // V, formal potential (mid-peak at the slowest rate)
    double alpha = kNaN, alphaErr = 0;
    double slopeA = kNaN, slopeC = kNaN;   // V per decade of v (Laviron, fast rates)
    double ks = kNaN, ksErr = 0;  // s⁻¹
    double ksLower = kNaN;        // s⁻¹, separation too small at every rate
    double dUsed = kNaN;
    double k0PlainIr = kNaN;      // Nicholson's k₀ with the peaks corrected by i·Ru alone (shown when it differs noticeably)
};
Result electronTransfer(const EtInput &in, EtDetail *detail = nullptr);
// Laviron's peak separation (V) of a surface-bound couple for m = ks·RT/(nFv) and α (numerical, Butler–Volmer)
double lavironSeparation(double m, double alpha);
// Nicholson's ψ for a peak separation n·ΔEp (mV) at 25 °C, from his Table I (Anal. Chem. 37, 1351, 1965; α = 0.5,
// switching 141/n mV past E½): ln ψ interpolated linearly in n·ΔEp between the table's rows; NaN outside 61–212 mV
double nicholsonPsi(double nDeltaEpMv);

// ---- differential pulse and square-wave voltammetry
struct PulseData {
    Meta meta;
    QString mode;              // "DPV", "SWV" or "" (unknown)
    QVector<double> e;         // V, the staircase potential
    QVector<double> di;        // A, the difference current
    QVector<double> iFwd, iRev;
    double concFromFile = kNaN;   // the concentration the file states (LibreEchem's CONC setting), in concUnit
    QString concUnit;
};
// Convert imported concentrations within the same unit family.
double pulseConcentration(const PulseData &pulse, const QString &unit);
PulseData loadPulse(const QString &path);   // Gamry DPV/SWV (Vstep, Idif) or CSV (potential, current); throws LoadError

struct PulseInput {
    QVector<PulseData> files;
    QVector<double> conc;      // per file in the unit below (NaN: no concentration: not part of the calibration)
    QString concUnit = QStringLiteral("µM");
    double ePeak = kNaN;       // V: the peak to read (NaN: the largest)
};
struct PulsePeak {
    bool found = false;
    int index = -1;
    double ep = kNaN, ip = kNaN, iRaw = kNaN;      // V; A above the baseline (signed as the peak)
    double baseA = kNaN, baseB = kNaN;              // baseline i = baseA + baseB·E
    int left = -1, right = -1;                      // baseline anchors (indices)
    double halfWidth = kNaN;                        // V, full width at half height
    double noise = kNaN;                            // A, scatter about the baseline outside the peak
    bool atEdge = false;
};
struct PulseDetail {
    QVector<PulsePeak> peaks;   // per file
    QVector<int> used;          // files in the calibration
    double slope = kNaN, slopeErr = 0, intercept = kNaN, interceptErr = 0, r2 = kNaN;   // A per conc unit
    double sigma = kNaN;        // A: the blank's standard deviation, else the baseline noise
    QString sigmaFrom;
    double lod = kNaN, loq = kNaN;   // conc unit
    int blanks = 0;
};
Result pulseVoltammetry(const PulseInput &in, PulseDetail *detail = nullptr);

}  // namespace echem
