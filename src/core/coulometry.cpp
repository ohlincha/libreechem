#include "core/coulometry.h"

#include "core/dta.h"
#include "core/regress.h"
#include "core/transients.h"

#include <QFileInfo>
#include <algorithm>
#include <cmath>

namespace echem {

using rg::kFaraday;
using rg::kPi;

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }
QString uc(double c) { return QStringLiteral("%1 µC").arg(c * 1e6, 0, 'g', 3); }

// segments of constant potential: a new one where the potential jumps by more than 20 mV
QVector<int> segments(const Curve &c) {
    QVector<int> s{0};
    for (int k = 1; k < c.v.size(); ++k)
        if (std::isfinite(c.v[k]) && std::isfinite(c.v[k - 1]) && std::abs(c.v[k] - c.v[k - 1]) > 0.02) s << k;
    return s;
}

// the charge from the forward step's start at each point (NaN before it)
QVector<double> chargeFrom(const CoulometryData &dd, int start, double t0, bool *integrated) {
    const Curve &c = dd.curve;
    const int n = int(c.t.size());
    QVector<double> q(n, kNaN);
    if (dd.q.size() == n) {
        *integrated = false;
        const double q0 = start > 0 ? dd.q[start - 1] : 0;
        for (int k = start; k < n; ++k) q[k] = dd.q[k] - q0;
        return q;
    }
    *integrated = true;
    double acc = 0;
    for (int k = start; k < n; ++k) {
        // each sample stands for one interval, half before and half after it: also the first after the step, whose half
        // interval before it is all that is counted there (a whole one counted the spike of the double layer 1.5 times)
        if (k == start) acc += 0.5 * c.i[k] * (c.t[k] - t0);
        else acc += 0.5 * (c.i[k] + c.i[k - 1]) * (c.t[k] - c.t[k - 1]);
        q[k] = acc;
    }
    return q;
}

// which segment is the forward step: a first segment that passes little charge is a pre-step
int forwardStep(const CoulometryData &dd, const QVector<int> &seg) {
    if (seg.size() != 2) return seg.size() >= 3 ? 1 : 0;
    bool dummy = false;
    const QVector<double> q0 = chargeFrom(dd, 0, dd.curve.t[0], &dummy);
    const double qa = std::abs(q0[seg[1] - 1] - q0[0]), qb = std::abs(q0.last() - q0[seg[1] - 1]);
    return qa < 0.2 * qb ? 1 : 0;
}
double stepStart(const Curve &c, int a) {
    if (a > 0) return c.t[a - 1];
    const double dt = c.t[1] - c.t[0];
    return c.t[0] >= 0 && c.t[0] <= 1.5 * dt ? 0 : c.t[0] - dt;
}

AnsonFit fitStretch(const QVector<double> &x, const QVector<double> &y, int a, int b) {
    AnsonFit f;
    int i0 = -1, i1 = -1;
    if (b - a + 1 < 6) return f;
    // skip the first points (the double layer charging through the cell resistance)
    const int skip = std::max(2, (b - a + 1) / 50);
    if (!rg::straightStretch(x, y, a + skip, b, std::max(6, (b - a + 1) / 5), 0.999, &i0, &i1) &&
        !rg::straightStretch(x, y, a + skip, b, std::max(6, (b - a + 1) / 5), 0.995, &i0, &i1))
        return f;
    const rg::Line l = rg::fitLine(x, y, i0, i1);
    f.first = i0, f.last = i1;
    f.slope = l.slope, f.slopeErr = l.slopeErr, f.intercept = l.intercept, f.interceptErr = l.interceptErr, f.r2 = l.r2, f.sd = l.sd;
    return f;
}
}  // namespace

CoulometryData loadCoulometry(const QString &path) {
    CoulometryData d;
    d.curve = loadTransient(path);
    if (!isDta(path)) return d;
    try {
        const DtaFile f = read(path);
        QVector<double> q;
        for (const NamedTable &g : f.tableGroups()) {
            const int kq = int(g.table.columns.indexOf(QStringLiteral("Q"))), kt = int(g.table.columns.indexOf(QStringLiteral("T")));
            if (kq < 0 || kt < 0) continue;
            for (const Row &r : g.table.rows)
                if (kt < r.size() && r[kt].isNum) q << (kq < r.size() && r[kq].isNum ? r[kq].num : kNaN);
        }
        if (q.size() == d.curve.t.size()) d.q = q;
    } catch (const DtaError &) {
    }
    return d;
}

Result chronocoulometry(const AnsonInput &in, AnsonDetail *detail) {
    Result r;
    AnsonDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    const Curve &c = in.data.curve;
    const int n = int(c.t.size());
    if (n < 10) {
        r.findings << make(Finding::Stop, QStringLiteral("Open a chronocoulometry or chronoamperometry file."));
        return done();
    }
    if (c.meta.aborted)
        r.findings << make(Finding::Stop, QStringLiteral("This measurement was stopped before its end: the data are incomplete."),
                           QStringLiteral("Measure again."));
    d.segStart = segments(c);
    const int ns = int(d.segStart.size());
    auto segEnd = [&](int s) { return s + 1 < ns ? d.segStart[s + 1] - 1 : n - 1; };
    d.fwd = forwardStep(in.data, d.segStart);
    if (d.fwd + 1 < ns) d.rev = d.fwd + 1;
    const int a = d.segStart[d.fwd], b = segEnd(d.fwd);
    d.t0 = stepStart(c, a);
    d.tau = c.t[b] - d.t0;
    d.q = chargeFrom(in.data, a, d.t0, &d.integrated);
    d.x.fill(kNaN, n);
    d.y.fill(kNaN, n);
    d.xr.fill(kNaN, n);
    d.yr.fill(kNaN, n);
    for (int k = a; k <= b; ++k) {
        const double t = c.t[k] - d.t0;
        if (t > 0) d.x[k] = std::sqrt(t), d.y[k] = d.q[k];
    }
    // the blank: Qdl and a residual current (linear in t), or a trace of reactant (linear in t^½), whichever fits better
    bool blankLate = false;
    double blankCov = 0, perResidual = 0;   // the blank's cov(Qdl, residual); the forward intercept per ampere of residual
    double blankDelay = 0;
    if (in.blank.curve.t.size() >= 10 && !in.blank.curve.meta.aborted) {
        const Curve &bc = in.blank.curve;
        const QVector<int> bs = segments(bc);
        const int bf = forwardStep(in.blank, bs), ba = bs[bf], bb = bf + 1 < bs.size() ? bs[bf + 1] - 1 : int(bc.t.size()) - 1;
        const double bt0 = stepStart(bc, ba);
        bool integ = false;
        const QVector<double> bq = chargeFrom(in.blank, ba, bt0, &integ);
        // integrated current: its intercept is Qdl only if the samples resolve the charging transient. Otherwise the
        // double-layer charge passed before the first sample and the intercept is near 0, which would count the sample's
        // whole double layer as adsorbed. Resolved: the first two samples stand clearly above the steady current and
        // decay, the second still with ≥ 5 % of the first (a time constant of at least a third of the interval), and the
        // first comes within three time constants of the step; the charge missed before it counts in the uncertainty.
        blankDelay = bc.t[ba] - bt0;
        double blankMissed = 0;
        if (integ) {
            blankLate = true;
            const int half = (ba + bb) / 2;
            if (bb - half >= 4 && ba + 1 <= bb) {
                QVector<double> late, step;
                for (int k = half; k <= bb; ++k) late << bc.i[k];
                for (int k = half + 1; k <= bb; ++k) step << bc.i[k] - bc.i[k - 1];
                const double steady = rg::median(late);
                for (double &v : step) v = std::abs(v - rg::median(step));
                const double sd = 1.48 * rg::median(step) / std::sqrt(2.0);
                const double e0 = bc.i[ba] - steady, e1 = bc.i[ba + 1] - steady, r01 = e0 != 0 ? e1 / e0 : 0;
                if (std::abs(e1) > 3 * sd && r01 >= 0.05 && r01 < 1) {
                    const double tc = (bc.t[ba + 1] - bc.t[ba]) / std::log(1 / r01);
                    if (blankDelay <= 3 * tc) {
                        blankLate = false;
                        blankMissed = std::abs(e0) * (tc * std::expm1(blankDelay / tc) - 0.5 * blankDelay);
                    }
                }
            }
        }
        QVector<double> bt(bc.t.size(), kNaN), bx(bc.t.size(), kNaN);
        for (int k = ba; k <= bb; ++k)
            if (bc.t[k] > bt0) bt[k] = bc.t[k] - bt0, bx[k] = std::sqrt(bt[k]);
        const int from = ba + std::max(2, (bb - ba + 1) / 50);   // after the double layer has charged
        if (bb - from >= 5) {
            const rg::Line lt = rg::fitLine(bt, bq, from, bb), lx = rg::fitLine(bx, bq, from, bb);
            const bool linear = lt.sd <= lx.sd;
            const rg::Line &l = linear ? lt : lx;
            d.blankFit.first = from, d.blankFit.last = bb, d.blankFit.r2 = l.r2;
            d.blankFit.slope = l.slope, d.blankFit.slopeErr = l.slopeErr, d.blankFit.intercept = l.intercept;
            // where the two cannot be told apart their difference is part of the uncertainty
            const bool alike = std::min(lt.sd, lx.sd) > 0.97 * std::max(lt.sd, lx.sd);
            d.blankFit.interceptErr = std::hypot(std::hypot(l.interceptErr, ba > 0 && !integ ? l.sd : 0),
                                                 std::hypot(alike ? 0.5 * (lt.intercept - lx.intercept) : 0, blankMissed));
            if (linear && std::abs(l.slope) > 3 * l.slopeErr) {
                d.residual = l.slope, d.residualErr = l.slopeErr;
                double mt = 0;   // one line: cov(intercept, slope) = −mean(t)·σ²(slope)
                for (int k = from; k <= bb; ++k) mt += bt[k];
                blankCov = -mt / (bb - from + 1) * l.slopeErr * l.slopeErr;
            }
        }
        if (d.residual != 0)   // the same current flows with the reactant present
            for (int k = a; k <= b; ++k) d.y[k] -= d.residual * (c.t[k] - d.t0);
    }
    d.forward = fitStretch(d.x, d.y, a, b);
    if (d.forward.first < 0 || !std::isfinite(d.forward.slope) || d.forward.slope == 0) {
        r.findings << make(Finding::Stop, QStringLiteral("The charge does not grow as t^½ over any stretch of the step: the step is "
                                                         "not diffusion-controlled (or the sampling is too slow)."),
                           QStringLiteral("Step from a potential where nothing reacts to one well past the peak (≥ 200 mV), "
                                          "sample every 1–10 ms for 0.25–2 s, in a solution with excess supporting electrolyte."));
        return done();
    }
    const double area = in.areaCm2 > 0 ? in.areaCm2 : c.meta.areaCm2;
    const double sgn = d.forward.slope < 0 ? -1 : 1;   // a reduction gives negative charge: work with magnitudes
    // reverse step: Qr = Q(τ) − Q(t) against θ = τ^½ + (t − τ)^½ − t^½
    if (d.rev >= 0) {
        const int ra = d.segStart[d.rev], rb = segEnd(d.rev);
        const QVector<double> qq = d.q;
        const double qTau = qq[b];
        for (int k = ra; k <= rb; ++k) {
            const double t = c.t[k] - d.t0;
            if (t <= d.tau) continue;
            d.xr[k] = std::sqrt(d.tau) + std::sqrt(t - d.tau) - std::sqrt(t);
            d.yr[k] = qTau - qq[k];
        }
        d.reverse = fitStretch(d.xr, d.yr, ra, rb);
    }
    if (d.residualErr > 0) {   // the residual current taken off is known only as well as the blank gives it
        QVector<double> ys = d.y;
        for (int k = a; k <= b; ++k) ys[k] -= d.residualErr * (c.t[k] - d.t0);
        const rg::Line l = rg::fitLine(d.x, ys, d.forward.first, d.forward.last), own = rg::fitLine(d.x, d.y, d.forward.first, d.forward.last);
        d.forward.slopeErr = std::hypot(d.forward.slopeErr, l.slope - own.slope);
        d.forward.interceptErr = std::hypot(d.forward.interceptErr, l.intercept - own.intercept);
        perResidual = (l.intercept - own.intercept) / d.residualErr;
    }
    // charges are read against one point, the last before the step: its scatter shifts the whole line
    if (!d.integrated && d.fwd > 0) d.forward.interceptErr = std::hypot(d.forward.interceptErr, d.forward.sd);
    if (!d.integrated && d.reverse.first >= 0) d.reverse.interceptErr = std::hypot(d.reverse.interceptErr, d.reverse.sd);
    // integrated current: the charge between a step and its first sample is seen only as that sample's current, which for
    // a current falling as t^-½ misses 0.73 of its slope × Δt^½ (-ζ(½)/2: the sum over 1/√k against its integral)
    if (d.integrated) {
        // a file that starts at the step itself (t = 0): the first interval is the one after it
        const double dt = c.t[a] > d.t0 ? c.t[a] - d.t0 : a < b ? c.t[a + 1] - c.t[a] : 0;
        d.forward.interceptErr = std::hypot(d.forward.interceptErr, 0.73 * std::abs(d.forward.slope) * std::sqrt(dt));
        // and a sample may stand for its instant or for the interval before it: half an interval in t
        QVector<double> xs = d.x;
        for (int k = a; k <= b; ++k) xs[k] = std::sqrt(std::max(0.0, c.t[k] - d.t0 - 0.5 * dt));
        d.forward.slopeErr = std::hypot(d.forward.slopeErr, rg::fitLine(xs, d.y, d.forward.first, d.forward.last).slope - d.forward.slope);
        if (d.reverse.first >= 0) {
            const int ra = d.segStart[d.rev];
            d.reverse.interceptErr = std::hypot(d.reverse.interceptErr, 0.73 * std::abs(d.reverse.slope) * std::sqrt(c.t[ra] - c.t[ra - 1]));
        }
    }
    // the double-layer charge: reverse intercept, blank, or entered
    const double mismatch = d.reverse.first >= 0 ? std::abs(d.reverse.slope / d.forward.slope - 1) : INFINITY;
    if (d.reverse.first >= 0 && !(mismatch <= 0.1))
        r.findings << make(Finding::Warning, QStringLiteral("The forward and reverse slopes differ. Use a blank for Qdl."));
    if (std::isfinite(in.qdl)) {
        d.qdl = sgn * std::abs(in.qdl);
        d.qdlFrom = QStringLiteral("the value entered");
    } else if (d.blankFit.first >= 0 && !blankLate) {
        d.qdl = d.blankFit.intercept, d.qdlErr = d.blankFit.interceptErr;
        d.qdlFrom = QStringLiteral("the blank's intercept");
    } else if (mismatch <= 0.1) {
        d.qdl = d.reverse.intercept;
        d.qdlErr = d.reverse.interceptErr;
        d.qdlFrom = QStringLiteral("the reverse step's intercept");
    }
    if (blankLate && !std::isfinite(in.qdl))
        r.findings << make(Finding::Warning,
                           QStringLiteral("The blank is sampled current whose first sample comes %1 ms after the step, too late "
                                          "or too sparse to resolve the charging: its double-layer charge is missed, so its "
                                          "intercept is not used as Qdl.").arg(blankDelay * 1e3, 0, 'f', 1),
                           QStringLiteral("Measure the blank with the chronocoulometry technique (it integrates in the instrument), or enter Qdl."));
    if (d.residual != 0)
        r.findings << make(Finding::Note, QStringLiteral("The blank carries a residual current of %1 µA; its charge is subtracted.")
                                              .arg(d.residual * 1e6, 0, 'g', 3));
    // diffusion coefficient
    if (in.electrons > 0 && in.concMolL > 0 && area > 0) {
        const double k = 2 * in.electrons * kFaraday * area * in.concMolL * 1e-3 / std::sqrt(kPi);   // C/s^½ per √(cm²/s)
        d.d = std::pow(d.forward.slope / k, 2);
        d.dErr = 2 * d.d * d.forward.slopeErr / std::abs(d.forward.slope);
    }
    const double tA = std::pow(d.x[d.forward.first], 2), tB = std::pow(d.x[d.forward.last], 2);
    r.findings << make(Finding::Note, QStringLiteral("Anson plot straight from %1 to %2 s after the step (r² = %3).%4")
                                          .arg(tA, 0, 'g', 3).arg(tB, 0, 'g', 3).arg(d.forward.r2, 0, 'f', 4)
                                          .arg(d.integrated ? QStringLiteral(" The charge is the integrated current.") : QString()));
    if (tA > 20) {
        r.findings << make(Finding::Stop,
                           QStringLiteral("The charge is straight in t^½ only from %1 s on: at minutes to hours natural convection "
                                          "and the cell's thickness set the transport, so the Anson analysis (semi-infinite "
                                          "diffusion) does not apply. This looks like a long polarisation, not a chronocoulometry "
                                          "step.").arg(tA, 0, 'f', 0),
                           QStringLiteral("For Anson: a step of 0.25–2 s sampled every 1–10 ms in a still solution with excess "
                                          "supporting electrolyte. For a long polarisation use Chronoamperometry."));
        return done();
    }
    if (tB > 20)
        r.findings << make(Finding::Warning, QStringLiteral("The straight stretch reaches %1 s: beyond about 10–20 s natural convection "
                                                            "adds to diffusion.").arg(tB, 0, 'f', 0),
                           QStringLiteral("Use steps of 0.25–2 s for the Anson analysis."));
    if (d.integrated && n > 1 && c.t[a] - d.t0 > 0.002)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The charge is the integrated current and the first sample comes %1 ms after the step: the "
                                          "double-layer charge passed before it is missed, so the intercept (and Γ) is not reliable; "
                                          "D is not affected.").arg((c.t[a] - d.t0) * 1e3, 0, 'f', 1),
                           QStringLiteral("Use the chronocoulometry technique (it integrates in the instrument) for adsorption."));
    // adsorbed amount
    if (std::isfinite(d.qdl)) {
        d.qAds = d.forward.intercept - d.qdl;
        d.qAdsErr = std::hypot(d.forward.interceptErr, d.qdlErr);
        // the residual and Qdl from the same blank line: Qads = I(residual) − Qdl carries −2·∂I/∂res·cov(res, Qdl)
        if (d.qdlFrom == QStringLiteral("the blank's intercept") && blankCov != 0)
            d.qAdsErr = std::sqrt(std::max(0.0, d.qAdsErr * d.qAdsErr - 2 * perResidual * blankCov));
        if (in.electrons > 0 && area > 0) {
            d.gamma = sgn * d.qAds / (in.electrons * kFaraday * area);
            d.gammaErr = d.qAdsErr / (in.electrons * kFaraday * area);
        }
        const double qa = sgn * d.qAds;
        if (qa < -2 * d.qAdsErr && qa < -0.05 * std::abs(d.forward.intercept))
            r.findings << make(Finding::Warning,
                               QStringLiteral("The forward intercept is smaller than the double-layer charge (%1 against %2): the "
                                              "double layer is charged differently in the two measurements.").arg(uc(d.forward.intercept), uc(d.qdl)),
                               QStringLiteral("Measure the blank with the same electrode and steps, or use a double step."));
        else if (qa < 2 * d.qAdsErr)
            r.findings << make(Finding::Note, QStringLiteral("No adsorption is detected: the intercept equals the double-layer charge within its uncertainty."));
        if (std::isfinite(d.gamma) && d.gamma > 1e-9)
            r.findings << make(Finding::Warning,
                               QStringLiteral("Γ = %1 mol/cm² is more than a close-packed monolayer of most molecules (about 1e-10 "
                                              "mol/cm²): the intercept holds more than adsorbed reactant.").arg(d.gamma, 0, 'g', 2),
                               QStringLiteral("Check the double-layer charge (blank) and the area."));
    } else {
        r.findings << make(Finding::Warning,
                           QStringLiteral("No double-layer charge: the intercept holds both the double-layer charge and any adsorbed "
                                          "reactant, so Γ cannot be separated."),
                           QStringLiteral("Add a reverse step (double-step chronocoulometry), a blank file, or enter Qdl."));
    }
    if (!(in.electrons > 0 && in.concMolL > 0))
        r.findings << make(Finding::Note, QStringLiteral("Enter n and the concentration for the diffusion coefficient and Γ."));
    else if (!(area > 0))
        r.findings << make(Finding::Warning, QStringLiteral("The electrode area is unknown."), QStringLiteral("Enter it."));

    if (std::isfinite(d.d)) r.values << Quantity{QStringLiteral("Diffusion coefficient (Anson)"), QStringLiteral("cm²/s"), d.d, d.dErr};
    if (std::isfinite(d.gamma)) r.values << Quantity{QStringLiteral("Adsorbed amount Γ"), QStringLiteral("mol/cm²"), d.gamma, d.gammaErr};
    r.values << Quantity{QStringLiteral("Anson slope"), QStringLiteral("µC/s^½"), d.forward.slope * 1e6, d.forward.slopeErr * 1e6};
    r.values << Quantity{QStringLiteral("Intercept (forward)"), QStringLiteral("µC"), d.forward.intercept * 1e6, d.forward.interceptErr * 1e6};
    if (std::isfinite(d.qdl)) r.values << Quantity{QStringLiteral("Double-layer charge"), QStringLiteral("µC"), d.qdl * 1e6, d.qdlErr * 1e6};
    if (std::isfinite(d.qAds)) r.values << Quantity{QStringLiteral("Adsorbed charge nFAΓ"), QStringLiteral("µC"), d.qAds * 1e6, d.qAdsErr * 1e6};
    if (std::isfinite(d.qdl))
        r.findings << make(Finding::Note, QStringLiteral("Qdl from %1.").arg(d.qdlFrom));
    return done();
}

}  // namespace echem
