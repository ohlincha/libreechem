// Checks on measurements, fits and results: each finding is a plain verdict and what to do about it.
// Stop findings block a result: the program shows no number while one stands.
// The thresholds are here and in checks.cpp, with the reason for each.
#pragma once

#include "core/eis.h"
#include "core/measure.h"

#include <QString>
#include <QVector>

namespace echem {

struct Finding {
    enum Level { Note, Warning, Stop } level = Note;
    QString text;     // what is wrong, in one or two sentences
    QString advice;   // what to do
};

using Findings = QVector<Finding>;
bool blocks(const Findings &f);
QString levelName(Finding::Level l);
// "a.csv: text", "b.csv: text" (same level, text and advice) become one finding "a.csv, b.csv: text"
Findings joinRepeated(const Findings &f);

// The spectrum itself: Kramers-Kronig residuals, AC current size, cable limits at both ends, overloads, settings.
Findings checkSpectrum(const EisData &e, const KkResult &kk);

// A fit: how well the circuit describes the data and whether each parameter is determined.
Findings checkFit(const Circuit &c, const FitResult &r);

// A current-time or sweep curve: overloads (and whether they come from autoranging), clipping at the maximum
// current, scan rate and sampling.
Findings checkCurve(const Curve &c);

// The stray capacitance of cables and cell holder; above |Z| ≈ 1/(2π f Cstray)/10 a point shows the cables.
constexpr double kStrayCapacitance = 20e-12;
// The fit range: leaves out the points at either end that fail the Kramers-Kronig check or that the cables' stray
// capacitance dominates; everything when too little is left. Returns how many points were left out.
int autoFitRange(const Spectrum &s, const KkResult &kk, double *fmin, double *fmax);
// after a first fit over [fmin, fmax]: the end points the circuit cannot follow (deviation above 5 % and above three
// times the median, e.g. a cable artefact at the highest frequencies) left out too, at most a quarter of the points;
// returns how many were left out
int trimPoorEnds(const Spectrum &s, const QVector<cplx> &zFit, double *fmin, double *fmax);

}  // namespace echem
