// Ionic conductivity against temperature from several impedance spectra: the conductivity of each (as on the
// Conductivity page), then
//     Arrhenius   σ = A · exp(−Ea / RT)
//     VTF         σ = A · T^(−½) · exp(−B / (T − T0))     (Vogel 1921, Tammann and Hesse 1926, Fulcher 1925; the T^−½
//                                                          form usual for polymer electrolytes), pseudo-activation
//                                                          energy Ea = R·B
// fitted by least squares on ln σ. VTF needs four or more temperatures.
#pragma once

#include "core/methods.h"

#include "core/dta.h"
#include <QPointF>

namespace echem {

// the temperature a file states (LibreEchem's TEMP setting, else "25C", "60 °C", "333 K" in the title or the file
// name), °C; NaN if none
double temperatureOf(const Meta &m);   // the cell's: cellTemperature(m).celsius

// What was set (typed) and what a thermometer measured are two quantities; the cell's temperature is
//   a thermometer at the cell: its mean, whatever was set;  in the room: the value set, and without one the room's;
//   no thermometer, or one inside a reader's own box ("reader"): the value set (or in the title or file name), else none
struct CellTemperature {
    enum Source { None, Set, Cell, Room } source = None;
    double celsius = kNaN;
    double set = kNaN;                              // typed, or from the title or the file name
    double mean = kNaN, lowest = kNaN, highest = kNaN;   // measured
    int with = 0, of = 0;   // points with a reading, of all; less than 90 %: said in text()
    // used: the page calculates with it ("... Measured value used.")
    QString text(bool used = false) const;   // "set", "measured at the cell", "room"; at the cell and more than 2 °C from the value set:
                            // "Set 60 °C, measured 54.2 °C at the cell."
};
CellTemperature cellTemperature(const Meta &m);

// The temperatures logged in a file, ours (columns Temp, Temp2) or the vendor's (Temp). A vendor file without a sensor
// has the column all the same, at -328 °C or 0: no curve
struct TemperatureCurve {
    QString key;            // "TEMP", "TEMP2": the header lines' beginning
    QString path, file, sensor;   // file name; the sensor's name (a vendor file: empty)
    QString place;          // "cell", "room"; empty: not known
    QVector<QPointF> points;   // s, °C
    int total = 0;             // the points of its tables, with a reading or not
    double mean = kNaN, lowest = kNaN, highest = kNaN;
    QString name() const;      // "chamber, at the cell"
    QString numbers() const;   // mean, lowest and highest: "54.2 °C (53.9 to 54.6)"
};
QVector<TemperatureCurve> temperatureCurves(const DtaFile &d);
QVector<TemperatureCurve> temperatureCurves(const QString &path);   // none for a file that cannot be read; kept until it changes
CellTemperature cellTemperature(const QString &path);              // from the same reading of the file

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
