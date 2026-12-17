// Ionic conductivity against temperature from several impedance spectra: the conductivity of each (as on the
// Conductivity page), then
//     Arrhenius   σ = A · exp(−Ea / RT)
//     VTF         σ = A · T^(−½) · exp(−B / (T − T0))     (Vogel 1921, Tammann and Hesse 1926, Fulcher 1925; the T^−½
//                                                          form usual for polymer electrolytes), pseudo-activation
//                                                          energy Ea = R·B
// fitted by least squares on ln σ. VTF needs four or more temperatures.
#pragma once

#include "core/methods.h"

namespace echem {

// the temperature a file states (LibreEchem's TEMP setting, else "25C", "60 °C", "333 K" in the title or the file
// name), °C; NaN if none
double temperatureOf(const Meta &m);

struct ArrheniusInput {
    QVector<EisData> spectra;
    QVector<double> tempC;          // per spectrum; NaN: from the file
    double thicknessCm = kNaN, areaCm2 = kNaN, cellConstantPerCm = 0;
    bool bulkArc = false;
};
struct ArrheniusDetail {
    QVector<double> tK, sigma, r;   // K, S/cm, Ω per spectrum (NaN: not reportable)
    QVector<bool> used;
    double ea = kNaN, eaErr = 0;    // kJ/mol (Arrhenius)
    double lnA = kNaN, r2 = kNaN;
    bool curved = false;
    // VTF
    bool vtf = false;
    double vA = kNaN, vB = kNaN, vBErr = 0, vT0 = kNaN, vT0Err = 0;   // S/cm·K^½, K, K
    double eaVtf = kNaN, eaVtfErr = 0;   // kJ/mol
    double aicArr = kNaN, aicVtf = kNaN;
    bool vtfBetter = false;
    bool relative = false;   // no geometry: "σ" is the conductance 1/R (S); Ea and T0 do not depend on it
};
Result conductivityTemperature(const ArrheniusInput &in, ArrheniusDetail *detail = nullptr);

}  // namespace echem
