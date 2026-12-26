// Chronocoulometry: the charge after a potential step against t^½ (Anson plot). For planar diffusion of a dissolved
// species Q = 2nFAC·D^½·t^½/π^½ + Qdl + nFAΓ (Anson, Anal. Chem. 36, 932, 1964; Bard and Faulkner ch. 5): the slope
// gives D, the intercept the double-layer charge plus the charge of adsorbed reactant. A reverse step (double-step
// chronocoulometry, Christie, Osteryoung and Anson, J. Electroanal. Chem. 13, 236, 1967) gives Qdl alone from the
// reverse plot's intercept (when the product does not adsorb); else a blank or an entered Qdl.
#pragma once

#include "core/methods.h"

namespace echem {

struct CoulometryData {
    Curve curve;
    QVector<double> q;     // C, the file's charge column (Gamry CHRONOC "Q"); empty: integrate the current
};
CoulometryData loadCoulometry(const QString &path);   // CHRONOC, CHRONOA, CSV; throws LoadError

struct AnsonInput {
    CoulometryData data;
    double areaCm2 = kNaN;     // NaN: from the file
    int electrons = 0;         // n (0: no D)
    double concMolL = kNaN;
    double qdl = kNaN;         // C, entered double-layer charge (used when there is no reverse step or blank)
    CoulometryData blank;      // optional: the same step in supporting electrolyte alone
};
struct AnsonFit {
    int first = -1, last = -1;            // indices into the curve
    double slope = kNaN, slopeErr = 0, intercept = kNaN, interceptErr = 0, r2 = kNaN, sd = 0;   // C/s^½, C
};
struct AnsonDetail {
    QVector<int> segStart;                // indices where the potential steps
    int fwd = -1, rev = -1;               // segment numbers
    double t0 = 0, tau = kNaN;            // s: forward step start, its length
    QVector<double> q;                    // C from the forward step's start, per point (NaN before it)
    QVector<double> x, y, xr, yr;         // Anson plots: t^½ against Q (forward), θ against Qr (reverse)
    AnsonFit forward, reverse, blankFit;
    bool integrated = false;              // Q from the current (no charge column)
    double d = kNaN, dErr = 0;            // cm²/s
    double residual = 0, residualErr = 0;  // A, the blank's constant current (0: not significant)
    double qdl = kNaN, qdlErr = 0;
    QString qdlFrom;
    double qAds = kNaN, qAdsErr = 0;      // C
    double gamma = kNaN, gammaErr = 0;    // mol/cm²
};
Result chronocoulometry(const AnsonInput &in, AnsonDetail *detail = nullptr);

}  // namespace echem
