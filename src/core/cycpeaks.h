#pragma once
// dQ/dV peaks of battery cycling: each peak is one electrode process (a phase change, a staging step); its position,
// size and how both move over the cycles show how a cell ages (Bloom et al., J. Power Sources 139 (2005) 295).
#include "core/checks.h"
#include "core/cycler.h"
#include "core/cycling.h"
#include "core/measure.h"

#include <QVector>

namespace echem {

struct DqdvPeak {
    double v = kNaN, vErr = 0;        // V: the position and its standard uncertainty
    double height = kNaN;             // Ah/V, magnitude (both branches positive)
    double width = kNaN;              // V, full width at half maximum
    double area = kNaN, areaErr = 0;  // Ah: the charge passed in this peak
    bool charge = true;
};

struct PeakFit {
    QVector<DqdvPeak> peaks;          // by position
    QVector<double> v, fit;           // the fitted curve over the fit window, in the branch's own sign (to overlay)
    double r2 = kNaN;                 // over the fit window
    bool ok = false;
};

// one branch (charge or discharge) of one cycle: peaks found in the smoothed dQ/dV, then a sum of pseudo-Voigt (or
// Gaussian, whichever the Akaike criterion prefers) peaks plus a linear background fitted by least squares
PeakFit fitDqdvPeaks(const Dqdv &branch, int maxPeaks = 6);

// the same peaks followed over cycles: matched cycle to cycle by position (nearest within a window), so each track is
// one electrode process; per track the position and area against cycle. Tracks stop at a change of current (a rate
// test): peaks move with the current, which says nothing about ageing.
struct PeakTrack {
    bool charge = true;
    QVector<int> cycles;
    QVector<double> v, area;          // V, Ah
    double meanV = kNaN;
    double current = kNaN;            // A, the half cycle's current: a track never crosses a change of rate
    double shiftPerCycle = kNaN;      // V per cycle (least-squares slope)
    double areaLossPerCycle = kNaN;   // fraction of its first area lost per cycle (positive: shrinking)
};
QVector<PeakTrack> trackPeaks(const CyclerData &d, const QVector<int> &cycles, double dv = 0.005);

// a plain-language reading of the tracks (Notes only): what the shifts and area changes point to
Findings readTracks(const QVector<PeakTrack> &tracks);

}  // namespace echem
