// The text export of Gamry's analysis program ("XY" text): what its plots show, without the measurement's settings.
//
// A file is a series of panels, one per plot. A panel starts with a line "XY"; then a line of titles and the points,
// curves side by side as pairs of columns (x, y), all tab separated; a line of only tabs ends it:
//
//     XY
//     <tab>CURVE1 (name.dta)<tab><tab>CURVE2 (name.dta)
//     2.001e+000<tab>-1.9e-004<tab>2.003e+000<tab>-7.0e-005
//
// CURVE, CURVE1, ...   current (A) or potential (V) against time (s) or potential (V): the file does not say which
// ZCURVE               alone in its panel: -Z'' against Z' (ohm); with "Y2 - ZCURVE": |Z| and phase (deg) against Hz
// T^-½STEP1, ...       the same data transformed (Cottrell plot): read only as proof that the curve is a current
// TFLSTEP1, ...        potential against (τ/t)^½ - 1, of a constant-current record: proof of a potential
//
// Values have four significant digits. What the file does not say is decided from the data where they leave no doubt;
// the rest is a question (XyQuestion), answered once per file and kept for the session.
#pragma once

#include "core/measure.h"

namespace echem {

struct XyAnswer {
    enum X { XOpen, XTime, XPotential } x = XOpen;
    enum Y { YOpen, YCurrent, YPotential } y = YOpen;
    double scanRate = kNaN;   // V/s, for a curve against potential
    double current = kNaN;    // A, the set current of a potential-time curve
};

struct XyQuestion {
    bool curve = false;                   // a curve (else an impedance spectrum: nothing to ask)
    bool askX = false, askY = false;      // not certain from the data
    XyAnswer::X x = XyAnswer::XOpen;      // what it is, or the likelier of the two
    XyAnswer::Y y = XyAnswer::YOpen;
    double suggestedRate = kNaN;          // V/s, from the curve's title or the file's name
    QString suggestedFrom;                // "the file's name" or "the curve's title"
    // anything to ask: x or y in doubt, the scan rate of a curve against potential, the current of a potential-time curve
    bool open() const { return curve && (askX || askY || x == XyAnswer::XPotential || y == XyAnswer::YPotential); }
};

bool isXyText(const QString &path);            // by content: the first line is "XY"
Kind xyKind(const QString &path);              // Unknown: neither a curve nor a spectrum in it
XyQuestion xyQuestion(const QString &path);    // throws LoadError
void setXyAnswer(const QString &path, const XyAnswer &a);   // for this session
bool hasXyAnswer(const QString &path);
XyAnswer xyAnswer(const QString &path);

// e.noFrequency is set when the file holds the Nyquist plot only: s.freq is then the points' rank (n ... 1, highest
// frequency first), good for their order and nothing else
EisData loadXyImpedance(const QString &path);
Curve loadXyCurve(const QString &path);        // with the answers given so far, else the likelier reading, said in the notes

// the frequencies of a sweep: in even steps on a log scale over more than a decade
bool looksLikeFrequencies(const QVector<double> &x);
// "0.1mV", "50 mV/s", "5 mVs-1" in a name: V/s, NaN if there is none
double scanRateIn(const QString &name);

}  // namespace echem
