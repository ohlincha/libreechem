#include "core/gitt.h"

#include "core/regress.h"

#include <algorithm>
#include <cmath>

namespace echem {

using rg::kFaraday;
using rg::kPi;

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }

struct Seg {
    int first, last;
    bool on;
};
QVector<Seg> byCurrent(const Curve &c, double thr) {
    QVector<Seg> s;
    for (int k = 0; k < c.i.size(); ++k) {
        const bool on = std::abs(c.i[k]) > thr;
        if (s.isEmpty() || s.last().on != on) s << Seg{k, k, on};
        else s.last().last = k;
    }
    return s;
}
QVector<Seg> byPotential(const Curve &c) {
    QVector<Seg> s{{0, 0, true}};
    for (int k = 1; k < c.v.size(); ++k) {
        if (std::abs(c.v[k] - c.v[k - 1]) > 0.002) s << Seg{k, k, true};
        else s.last().last = k;
    }
    return s;
}
// median and its standard uncertainty (1.253 σ/√N) on a log scale
void logMedian(const QVector<double> &v, double *med, double *err) {
    QVector<double> l;
    for (double x : v)
        if (x > 0 && std::isfinite(x)) l << std::log10(x);
    if (l.isEmpty()) return;
    const double m = rg::median(l);
    *med = std::pow(10.0, m);
    if (l.size() > 1) {
        double mean = 0, ss = 0;
        for (double x : l) mean += x;
        mean /= l.size();
        for (double x : l) ss += (x - mean) * (x - mean);
        const double sl = 1.2533 * std::sqrt(ss / (l.size() - 1)) / std::sqrt(double(l.size()));
        *err = *med * std::log(10.0) * sl;
    }
}
}  // namespace

Result titration(const GittInput &in, GittDetail *detail) {
    Result r;
    GittDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    const Curve &c = in.curve;
    const int n = int(c.t.size());
    if (n < 10) {
        r.findings << make(Finding::Stop, QStringLiteral("Open a GITT (current pulses with rests) or PITT (potential steps) file."));
        return done();
    }
    if (c.meta.aborted)
        r.findings << make(Finding::Warning, QStringLiteral("The measurement was stopped before its end: the last pulse may be incomplete."));
    const double area = in.areaCm2 > 0 ? in.areaCm2 : c.meta.areaCm2;
    if (in.lengthCm > 0) d.length = in.lengthCm;
    else if (in.massMg > 0 && in.molarMassGmol > 0 && in.molarVolumeCm3 > 0 && area > 0)
        d.length = in.massMg * 1e-3 * in.molarVolumeCm3 / (in.molarMassGmol * area);
    const double L = d.length;
    double imax = 0;
    for (double i : c.i)
        if (std::isfinite(i)) imax = std::max(imax, std::abs(i));
    const QVector<Seg> cs = byCurrent(c, 0.02 * imax);
    // pulses: segments with current whose current stays level (a falling current is a potential step's response)
    auto constantPulse = [&](const Seg &s) {
        if (!s.on || s.last - s.first < 3) return false;
        double lo = INFINITY, hi = -INFINITY;
        for (int j = s.first; j <= s.last; ++j) lo = std::min(lo, std::abs(c.i[j])), hi = std::max(hi, std::abs(c.i[j]));
        return hi - lo < 0.1 * hi;
    };
    const auto pulsesOn = std::count_if(cs.cbegin(), cs.cend(), constantPulse);
    // a constant current held in pulses with rests: GITT; the potential held in steps: PITT
    const QVector<Seg> ps = byPotential(c);
    d.pitt = pulsesOn < 2 && ps.size() >= 2;
    if (!d.pitt && pulsesOn < 1) {
        r.findings << make(Finding::Stop, QStringLiteral("No current pulses and no potential steps found."),
                           QStringLiteral("GITT: constant-current pulses each followed by a rest at open circuit."));
        return done();
    }
    if (d.pitt && (in.geometry == PittGeometry::Unspecified ||
                   (in.geometry == PittGeometry::Sphere && !(in.lengthCm > 0)))) {
        r.findings << make(Finding::Stop, QStringLiteral("Choose slab or sphere geometry. Enter the radius for a sphere."));
        return done();
    }
    if (!(L > 0) || !std::isfinite(L))
        r.findings << make(Finding::Stop, QStringLiteral("The diffusion length is unknown."),
                           QStringLiteral("Enter the active mass, molar mass, molar volume and area (or the diffusion length)."));
    double xAcc = 0;
    const double perCharge = in.massMg > 0 && in.molarMassGmol > 0 ? in.molarMassGmol / (kFaraday * in.massMg * 1e-3) : kNaN;
    QVector<double> ds, dsq;
    if (!d.pitt) {
        int notRelaxed = 0, notLinear = 0, plateaus = 0, longOnes = 0;
        for (int k = 0; k < cs.size(); ++k) {
            const Seg &s = cs[k];
            if (!constantPulse(s)) continue;
            GittPulse p;
            p.first = s.first, p.last = s.last;
            p.restLast = k + 1 < cs.size() && !cs[k + 1].on ? cs[k + 1].last : -1;
            double si = 0;
            for (int j = s.first; j <= s.last; ++j) si += c.i[j];
            p.i = si / (s.last - s.first + 1);
            p.tStart = s.first > 0 ? c.t[s.first - 1] : c.t[s.first] - (s.last > s.first ? c.t[s.first + 1] - c.t[s.first] : 0);
            p.tau = c.t[s.last] - p.tStart;
            if (!(p.tau > 0)) continue;
            p.e0 = s.first > 0 ? c.v[s.first - 1] : kNaN;
            p.eEnd = c.v[s.last];
            if (p.restLast >= 0) p.eRelaxed = c.v[p.restLast];
            QVector<double> x(n, kNaN), y(n, kNaN);
            for (int j = s.first; j <= s.last; ++j) x[j] = std::sqrt(c.t[j] - p.tStart), y[j] = c.v[j];
            int a = -1, b = -1;
            if (rg::straightStretch(x, y, s.first, s.last, std::max(4, (s.last - s.first + 1) / 4), 0.99, &a, &b)) {
                const rg::Line l = rg::fitLine(x, y, a, b);
                p.slope = l.slope, p.slopeErr = l.slopeErr, p.sqrtR2 = l.r2, p.sqrtFirst = a, p.sqrtLast = b;
                p.e0plus = l.intercept;
                // the √t region should start at the pulse's beginning and cover a good part of it
                p.linear = c.t[b] - p.tStart >= 0.3 * p.tau && a - s.first <= std::max(3, (s.last - s.first) / 10);
            } else {
                p.linear = false;
                p.e0plus = c.v[s.first];
            }
            notLinear += !p.linear;
            p.ir = p.e0plus - p.e0;
            p.dEt = p.eEnd - p.e0plus;
            p.dEs = p.eRelaxed - p.e0;
            if (std::isfinite(perCharge)) {
                xAcc += p.i * p.tau * perCharge;
                p.x = xAcc;
            }
            // relaxation: the change over the rest's last fifth, per hour
            if (p.restLast >= 0) {
                const int ra = cs[k + 1].first, rb = p.restLast;
                const int m = ra + int(0.8 * (rb - ra));
                const double dt = c.t[rb] - c.t[m];
                if (dt > 0) p.relaxDrift = (c.v[rb] - c.v[m]) / dt * 3.6e6;
                const double change = std::abs(c.v[rb] - c.v[m]);
                p.relaxed = dt > 0 && change < std::max(0.1 * std::abs(p.dEs), 2e-4);
            } else {
                p.relaxed = false;
            }
            notRelaxed += !p.relaxed;
            p.plateau = std::isfinite(p.dEs) && std::abs(p.dEs) < 1e-3;
            plateaus += p.plateau;
            if (L > 0 && std::isfinite(p.dEs) && std::isfinite(p.dEt) && std::abs(p.dEt) > 0 && p.relaxed && !p.plateau && p.dEs * p.dEt > 0) {
                p.d = 4 / (kPi * p.tau) * L * L * std::pow(p.dEs / p.dEt, 2);
                if (std::isfinite(p.slope) && std::abs(p.slope) > 0) {
                    p.dSqrt = 4 / kPi * L * L * std::pow(p.dEs / (p.tau * p.slope), 2);
                    p.dSqrtErr = 2 * p.dSqrt * p.slopeErr / std::abs(p.slope);
                }
                p.longPulse = p.tau * p.d / (L * L) > 0.1;
                longOnes += p.longPulse;
                if (p.linear && !p.longPulse) ds << p.d, dsq << p.dSqrt;
            }
            d.pulses << p;
        }
        if (d.pulses.isEmpty()) {
            r.findings << make(Finding::Stop, QStringLiteral("No complete pulse found."));
            return done();
        }
        if (d.pulses.last().restLast < 0)
            r.findings << make(Finding::Note, QStringLiteral("The last pulse has no rest after it and gives no ΔEs."));
        if (notRelaxed > 0)
            r.findings << make(Finding::Warning,
                               QStringLiteral("%1 of %2 rests had not relaxed (the potential still moved by more than a tenth of ΔEs "
                                              "over the rest's last fifth): their ΔEs is too small and those pulses are left out.")
                                   .arg(notRelaxed).arg(d.pulses.size()),
                               QStringLiteral("Lengthen the rests (until the drift is below about 1 mV/h)."));
        if (notLinear > 0)
            r.findings << make(Finding::Warning,
                               QStringLiteral("In %1 pulse(s) the potential is not straight against √t from the start: the short-time "
                                              "condition of Weppner and Huggins is not met there, and those pulses are left out.").arg(notLinear),
                               QStringLiteral("Use shorter pulses or a smaller current."));
        if (longOnes > 0)
            r.findings << make(Finding::Warning,
                               QStringLiteral("In %1 pulse(s) τ·D/L² exceeds 0.1: the pulse is not short against the diffusion time "
                                              "L²/D, and the formula overestimates D's change; left out.").arg(longOnes),
                               QStringLiteral("Shorten the pulses."));
        if (plateaus > 0)
            r.findings << make(Finding::Note,
                               QStringLiteral("%1 pulse(s) lie on a plateau (ΔEs < 1 mV, two phases): the formula does not apply "
                                              "there; no D is given for them.").arg(plateaus));
        int irBig = 0;
        for (const GittPulse &p : d.pulses)
            if (std::isfinite(p.ir) && std::isfinite(p.dEt) && std::abs(p.ir) > 3 * std::abs(p.dEt)) ++irBig;
        if (irBig > d.pulses.size() / 2)
            r.findings << make(Finding::Note, QStringLiteral("The iR jump at the pulses' start is larger than the change during them: "
                                                             "the pulses are small for this cell's resistance, and ΔEt is read less precisely."));
    } else {
        // PITT: each potential step's current decay
        const double Lr = L;
        for (int k = 1; k < ps.size(); ++k) {
            const Seg &s = ps[k];
            if (s.last - s.first < 8) continue;
            PittStep st;
            st.first = s.first, st.last = s.last;
            st.v = c.v[s.last];
            st.tStart = c.t[s.first - 1];
            for (int j = s.first; j <= s.last; ++j) st.charge += c.i[j] * (c.t[j] - c.t[j - 1]);
            QVector<double> x(n, kNaN), y(n, kNaN);
            for (int j = s.first; j <= s.last; ++j)
                if (std::abs(c.i[j]) > 0) x[j] = c.t[j] - st.tStart, y[j] = std::log(std::abs(c.i[j]));
            int a = -1, b = -1;
            const int from = s.first + (s.last - s.first) / 5;
            if (rg::straightStretch(x, y, from, s.last, std::max(6, (s.last - s.first) / 5), 0.995, &a, &b)) {
                const rg::Line l = rg::fitLine(x, y, a, b);
                st.slope = l.slope, st.slopeErr = l.slopeErr, st.fitFirst = a, st.fitLast = b;
                if (Lr > 0 && l.slope < 0) {
                    const double scale = in.geometry == PittGeometry::Sphere ? 1 : 4;
                    st.d = -l.slope * scale * Lr * Lr / (kPi * kPi);
                    st.dErr = st.d * l.slopeErr / std::abs(l.slope);
                    st.early = x[a] < 0.1 * Lr * Lr / st.d;
                }
            }
            if (std::isfinite(perCharge)) {
                xAcc += st.charge * perCharge;
                st.x = xAcc;
            }
            if (std::isfinite(st.d) && !st.early) ds << st.d;
            d.steps << st;
        }
        int early = 0, none = 0;
        for (const PittStep &st : d.steps) early += st.early, none += !std::isfinite(st.slope);
        if (d.steps.isEmpty()) {
            r.findings << make(Finding::Stop, QStringLiteral("No potential step long enough to analyse."));
            return done();
        }
        if (none > 0)
            r.findings << make(Finding::Warning, QStringLiteral("In %1 step(s) ln|I| does not become straight in time: no D there.").arg(none),
                               QStringLiteral("Hold each step until the current has fallen to about 1 % of its start."));
        if (early > 0)
            r.findings << make(Finding::Warning, QStringLiteral("In %1 step(s) the straight part starts before 0.1 L²/D, where the long-time "
                                                                "form is not yet valid: left out.").arg(early),
                               QStringLiteral("Hold the steps longer."));
    }
    if (blocks(r.findings)) return done();
    if (ds.isEmpty()) {
        r.findings << make(Finding::Stop, QStringLiteral("No pulse or step passes the checks: no diffusion coefficient."),
                           QStringLiteral("See the findings above for what to change."));
        return done();
    }
    logMedian(ds, &d.dMedian, &d.dMedianErr);
    double e2 = 0;
    logMedian(dsq, &d.dSqrtMedian, &e2);
    d.dMin = *std::min_element(ds.begin(), ds.end());
    d.dMax = *std::max_element(ds.begin(), ds.end());
    r.findings << make(Finding::Note,
                       QStringLiteral("D from %1 of %2 %3, diffusion length %4 µm. D changes with the state of charge: the median "
                                      "summarises; read the per-pulse plot.")
                           .arg(ds.size()).arg(d.pitt ? d.steps.size() : d.pulses.size()).arg(d.pitt ? QStringLiteral("steps") : QStringLiteral("pulses"))
                           .arg(L * 1e4, 0, 'g', 3));
    if (!d.pitt && std::isfinite(d.dSqrtMedian) && std::abs(std::log10(d.dSqrtMedian / d.dMedian)) > 0.3)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The full formula and the √t slope differ by a factor of %1: the potential is not straight in √t "
                                          "over the pulse.").arg(std::pow(10, std::abs(std::log10(d.dSqrtMedian / d.dMedian))), 0, 'f', 1),
                           QStringLiteral("Shorter pulses; prefer the √t-slope value."));
    if (d.pitt)
        r.findings << make(Finding::Note, in.geometry == PittGeometry::Sphere
            ? QStringLiteral("Sphere model with the entered radius.")
            : QStringLiteral("Slab model with one blocked face."));
    else
        r.findings << make(Finding::Note, QStringLiteral("L = m·V_M/(M·S) assumes a dense film of the area entered; for particles the "
                                                         "area is the particles' surface (or enter their radius as the length)."));
    r.values << Quantity{d.pitt ? QStringLiteral("Diffusion coefficient (PITT, median)") : QStringLiteral("Diffusion coefficient (GITT, median)"),
                         QStringLiteral("cm²/s"), d.dMedian, d.dMedianErr};
    if (!d.pitt && std::isfinite(d.dSqrtMedian))
        r.values << Quantity{QStringLiteral("Diffusion coefficient from the √t slope (median)"), QStringLiteral("cm²/s"), d.dSqrtMedian, e2};
    r.values << Quantity{QStringLiteral("Lowest D"), QStringLiteral("cm²/s"), d.dMin, 0};
    r.values << Quantity{QStringLiteral("Highest D"), QStringLiteral("cm²/s"), d.dMax, 0};
    r.values << Quantity{d.pitt ? QStringLiteral("Steps used") : QStringLiteral("Pulses used"), QString(), double(ds.size()), 0};
    r.values << Quantity{QStringLiteral("Diffusion length L"), QStringLiteral("µm"), L * 1e4, 0};
    return done();
}

}  // namespace echem
