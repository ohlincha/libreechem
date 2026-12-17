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
        if (k == start) acc += c.i[k] * (c.t[k] - t0);   // nothing is known before the first sample
        else acc += 0.5 * (c.i[k] + c.i[k - 1]) * (c.t[k] - c.t[k - 1]);
        q[k] = acc;
    }
    return q;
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
    f.slope = l.slope, f.slopeErr = l.slopeErr, f.intercept = l.intercept, f.interceptErr = l.interceptErr, f.r2 = l.r2;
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
    // which segment is the forward step: a short or quiet first segment is the pre-step
    d.fwd = 0;
    if (ns >= 3) d.fwd = 1;
    else if (ns == 2) {
        bool dummy = false;
        const QVector<double> q0 = chargeFrom(in.data, 0, c.t[0], &dummy);
        const double qa = std::abs(q0[segEnd(0)]), qb = std::abs(q0[n - 1] - q0[segEnd(0)]);
        d.fwd = qa < 0.2 * qb ? 1 : 0;
    }
    if (d.fwd + 1 < ns) d.rev = d.fwd + 1;
    const int a = d.segStart[d.fwd], b = segEnd(d.fwd);
    if (d.fwd > 0) d.t0 = c.t[a - 1];
    else {
        const double dt = n > 1 ? c.t[1] - c.t[0] : 0;
        d.t0 = c.t[0] >= 0 && c.t[0] <= 1.5 * dt ? 0 : c.t[0] - dt;
    }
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
    d.forward = fitStretch(d.x, d.y, a, b);
    if (d.forward.first < 0) {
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
    // the double-layer charge: reverse intercept, blank, or entered
    if (d.reverse.first >= 0) {
        d.qdl = d.reverse.intercept, d.qdlErr = d.reverse.interceptErr;
        d.qdlFrom = QStringLiteral("the reverse step's intercept");
        const double rel = std::abs(d.reverse.slope / d.forward.slope - 1);
        if (rel > 0.1)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The forward and reverse slopes differ by %1 %: the product is not stable on the time "
                                              "scale of the step, or it adsorbs, so the reverse intercept is not Qdl alone.").arg(rel * 100, 0, 'f', 0),
                               QStringLiteral("Use a blank (supporting electrolyte alone, same steps) for the double-layer charge."));
    } else if (in.blank.curve.t.size() >= 10) {
        // the blank's charge at the forward step's end, measured the same way
        const Curve &bc = in.blank.curve;
        const QVector<int> bs = segments(bc);
        const int bf = bs.size() >= 3 ? 1 : (bs.size() == 2 ? 1 : 0);
        const int ba = bs[std::min<int>(bf, bs.size() - 1)];
        const int bb = bf + 1 < bs.size() ? bs[bf + 1] - 1 : int(bc.t.size()) - 1;
        bool integ = false;
        const double bt0 = ba > 0 ? bc.t[ba - 1] : 0;
        const QVector<double> bq = chargeFrom(in.blank, ba, bt0, &integ);
        QVector<double> bx(bc.t.size(), kNaN), by(bc.t.size(), kNaN);
        for (int k = ba; k <= bb; ++k)
            if (bc.t[k] - bt0 > 0) bx[k] = std::sqrt(bc.t[k] - bt0), by[k] = bq[k];
        d.blankFit = fitStretch(bx, by, ba, bb);
        if (d.blankFit.first >= 0) {
            d.qdl = d.blankFit.intercept, d.qdlErr = d.blankFit.interceptErr;
            d.qdlFrom = QStringLiteral("the blank's intercept");
        } else {
            d.qdl = bq[bb], d.qdlErr = 0;
            d.qdlFrom = QStringLiteral("the blank's charge at the end of the step");
        }
    } else if (std::isfinite(in.qdl)) {
        d.qdl = sgn * std::abs(in.qdl);
        d.qdlFrom = QStringLiteral("the value entered");
    }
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
