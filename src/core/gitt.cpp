#include "core/gitt.h"

#include "core/regress.h"

#include <algorithm>
#include <cmath>
#include <utility>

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
// The surface concentration of a sphere (radius 1, D = 1) under a constant unit flux at time θ (Crank, ch. 6):
// 3θ + 1/5 − 2Σ exp(−α²θ)/α² with tan α = α; at short times exp(θ)(1 + erf θ^½) − 1.
double sphereSurface(double th) {
    if (th < 0.05) return std::exp(th) * (1 + std::erf(std::sqrt(th))) - 1;
    static const QVector<double> a2 = [] {
        QVector<double> v;
        for (int n = 1; n <= 12; ++n) {
            double a = (n + 0.5) * kPi;
            for (int k = 0; k < 30; ++k) a = n * kPi + std::atan(a);
            v << a * a;
        }
        return v;
    }();
    double s = 3 * th + 0.2;
    for (double x : a2) s -= 2 * std::exp(-x * th) / x;
    return s;
}
// θ = Dτ/R² at which ΔEt/ΔEs of a sphere has the measured value (it falls from ∞ to 1); NaN: none
double sphereTheta(double ratio) {
    double lo = -16, hi = 2;   // ln θ
    if (!(ratio > sphereSurface(std::exp(hi)) / (3 * std::exp(hi))) || !(ratio < sphereSurface(std::exp(lo)) / (3 * std::exp(lo)))) return kNaN;
    for (int k = 0; k < 60; ++k) {
        const double m = 0.5 * (lo + hi), th = std::exp(m);
        (sphereSurface(th) / (3 * th) > ratio ? lo : hi) = m;
    }
    return std::exp(0.5 * (lo + hi));
}

// I = Iinf + A·exp(−t/τ) over points a..b, by least squares (the two linear terms solved for each τ); Iinf free or 0
struct Decay {
    double tau = kNaN, tauErr = 0, amp = kNaN, inf = 0, infErr = 0, sd = kNaN;
};
Decay fitDecay(const QVector<double> &t, const QVector<double> &y, int a, int b, bool residual) {
    Decay best;
    const int n = b - a + 1;
    if (n < 6) return best;
    const double T = t[b] - t[a];
    double bestS = INFINITY;
    auto solve = [&](double tau, Decay *out) {
        double se = 0, see = 0, sy = 0, sey = 0;
        for (int k = a; k <= b; ++k) {
            const double e = std::exp(-(t[k] - t[a]) / tau);
            se += e, see += e * e, sy += y[k], sey += e * y[k];
        }
        double A, I = 0;
        if (residual) {
            const double det = n * see - se * se;
            A = (n * sey - se * sy) / det, I = (sy - A * se) / n;
        } else {
            A = sey / see;
        }
        double ss = 0;
        for (int k = a; k <= b; ++k) ss += std::pow(y[k] - I - A * std::exp(-(t[k] - t[a]) / tau), 2);
        if (out) out->tau = tau, out->amp = A, out->inf = I;
        return ss;
    };
    double dt = T / n;   // the shortest interval: a step may be sampled closer at its start
    for (int k = a + 1; k <= b; ++k)
        if (t[k] > t[k - 1]) dt = std::min(dt, t[k] - t[k - 1]);
    const double l0 = std::log(dt), l1 = std::log(30 * T);
    int kb = 0;
    for (int k = 0; k <= 60; ++k) {
        const double ss = solve(std::exp(l0 + (l1 - l0) * k / 60), nullptr);
        if (ss < bestS) bestS = ss, kb = k;
    }
    if (kb == 0 || kb == 60) return best;
    double lo = l0 + (l1 - l0) * (kb - 1) / 60, hi = l0 + (l1 - l0) * (kb + 1) / 60;
    for (int k = 0; k < 45; ++k) {
        const double u = lo + 0.381966 * (hi - lo), v = hi - 0.381966 * (hi - lo);
        if (solve(std::exp(u), nullptr) < solve(std::exp(v), nullptr)) hi = v;
        else lo = u;
    }
    const int np = residual ? 3 : 2;
    best.sd = std::sqrt(solve(std::exp(0.5 * (lo + hi)), &best) / (n - np));
    // the uncertainties from the normal matrix of (τ, A, Iinf)
    QVector<double> N(np * np, 0.0), inv(np * np, 0.0);
    for (int k = a; k <= b; ++k) {
        const double x = (t[k] - t[a]) / best.tau, e = std::exp(-x), g[3] = {best.amp * e * x, e, 1};   // the first per ln τ
        for (int i = 0; i < np; ++i)
            for (int j = 0; j < np; ++j) N[i * np + j] += g[i] * g[j];
    }
    for (int i = 0; i < np; ++i) inv[i * np + i] = 1;
    if (!rg::choleskySolve(N, np, inv, np)) return Decay{};
    best.tauErr = best.tau * best.sd * std::sqrt(inv[0]);
    if (residual) best.infErr = best.sd * std::sqrt(inv[8]);
    return best;
}

// the median on a log scale and its standard uncertainty: the scatter of the values (1.253 σ/√N), and the uncertainty
// of the single value (all of it where there is one value only)
void logMedian(const QVector<double> &v, const QVector<double> &err, double *med, double *medErr) {
    QVector<double> l, e;
    for (int k = 0; k < v.size(); ++k)
        if (v[k] > 0 && std::isfinite(v[k])) l << std::log10(v[k]), e << err[k] / v[k];
    if (l.isEmpty()) return;
    *med = std::pow(10.0, rg::median(l));
    double sl = 0;
    if (l.size() > 1) {
        double mean = 0, ss = 0;
        for (double x : l) mean += x;
        mean /= l.size();
        for (double x : l) ss += (x - mean) * (x - mean);
        sl = std::log(10.0) * 1.2533 * std::sqrt(ss / (l.size() - 1)) / std::sqrt(double(l.size()));
    }
    *medErr = *med * std::hypot(sl, rg::median(e));
}
}  // namespace

double pulseAbscissa(const GittPulse &p, double t) {
    if (!(t > 0)) return 0;
    if (!(p.shape > 0)) return std::sqrt(t);
    return sphereSurface(p.shape * t) * std::sqrt(kPi / p.shape) / 2;
}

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
    // a length by itself can be a film's thickness (volume/area) or a radius (volume/area = r/3): a factor of 9 in D
    if (!d.pitt && in.lengthCm > 0 && in.geometry == PittGeometry::Unspecified) {
        r.findings << make(Finding::Stop, QStringLiteral("Choose slab or sphere: the length is a film's thickness or a particle's radius."));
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
    // GITT: the formula's length is volume/area; for a sphere entered by its radius r/3
    const bool sphere = in.geometry == PittGeometry::Sphere;
    const double radius = in.lengthCm > 0 ? L : 3 * L, Lv = sphere ? radius / 3 : L, Ldiff = sphere ? radius : L;
    QVector<double> ds, dsq, dsErr, dsqErr;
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
            // a last rest point well before the pulse is not its start: one sample interval before the first point is
            double startErr = 0;
            if (s.first > 0) {
                const double step1 = c.t[s.first + 1] - c.t[s.first];
                if (step1 > 0 && c.t[s.first] - c.t[s.first - 1] > 1.5 * step1) p.tStart = c.t[s.first] - step1, startErr = 0.5 * step1;
            }
            p.tau = c.t[s.last] - p.tStart;
            if (!(p.tau > 0)) continue;
            p.e0 = s.first > 0 ? c.v[s.first - 1] : kNaN;
            p.eEnd = c.v[s.last];
            if (p.restLast >= 0) p.eRelaxed = c.v[p.restLast];
            QVector<double> x(n, kNaN), y(n, kNaN);
            // for a sphere the abscissa is its surface concentration, scaled to t^½ at short times; it needs D: iterated
            double shapeD = kNaN;
            auto setX = [&]() {
                p.shape = shapeD / (radius * radius);
                for (int j = s.first; j <= s.last; ++j) x[j] = pulseAbscissa(p, c.t[j] - p.tStart);
            };
            for (int j = s.first; j <= s.last; ++j) y[j] = c.v[j];
            setX();
            const double rise = p.restLast >= 0 ? c.v[p.restLast] - p.e0 : kNaN;
            auto fromSlope = [&](double slope) { return 4 / kPi * Lv * Lv * std::pow(rise / (p.tau * slope), 2); };
            if (sphere && radius > 0 && std::isfinite(rise))
                for (int pass = 0; pass < 15; ++pass) {
                    const double next = fromSlope(rg::fitLine(x, y, s.first + std::min(2, (s.last - s.first) / 5), s.last).slope);
                    if (!(next > 0) || !std::isfinite(next) || next * p.tau > radius * radius) break;
                    shapeD = next;
                    setX();
                }
            int a = -1, b = -1;
            if (rg::straightStretch(x, y, s.first, s.last, std::max(4, (s.last - s.first + 1) / 4), 0.99, &a, &b)) {
                const rg::Line l = rg::fitLine(x, y, a, b);
                p.slope = l.slope, p.slopeErr = l.slopeErr, p.sqrtR2 = l.r2, p.noise = l.sd, p.sqrtFirst = a, p.sqrtLast = b;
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
                p.dEsErr = std::hypot(std::sqrt(2.0) * p.noise, change > 3 * p.noise ? change : 0);
                p.relaxed = dt > 0 && change < std::max(0.1 * std::abs(p.dEs), 2e-4);
            } else {
                p.relaxed = false;
            }
            notRelaxed += !p.relaxed;
            p.plateau = std::isfinite(p.dEs) && std::abs(p.dEs) < 1e-3;
            plateaus += p.plateau;
            if (L > 0 && std::isfinite(p.dEs) && std::isfinite(p.dEt) && std::abs(p.dEt) > 0 && p.relaxed && !p.plateau && p.dEs * p.dEt > 0) {
                const double esRel = 2 * p.dEsErr / std::abs(p.dEs);
                double sens = 1;   // how much more a sphere's D changes with ΔEt/ΔEs than as its square
                if (sphere) {
                    const double q = p.dEt / p.dEs, s = std::abs(std::log(sphereTheta(q * 1.001) / sphereTheta(q * 0.999))) / 0.004;
                    if (std::isfinite(s)) sens = s;
                }
                p.d = sphere ? sphereTheta(p.dEt / p.dEs) * radius * radius / p.tau : 4 / (kPi * p.tau) * Lv * Lv * std::pow(p.dEs / p.dEt, 2);
                if (std::isfinite(p.slope) && std::abs(p.slope) > 0) {
                    const rg::Line l = rg::fitLine(x, y, p.sqrtFirst, p.sqrtLast);
                    p.dSqrt = fromSlope(p.slope);
                    double startRel = 0;   // the start of the pulse is known to half a sample interval
                    if (startErr > 0) {
                        p.tStart += startErr;
                        setX();
                        startRel = std::abs(std::pow(p.slope / rg::fitLine(x, y, p.sqrtFirst, p.sqrtLast).slope, 2) - 1);
                        p.tStart -= startErr;
                    }
                    // a sphere's abscissa is iterated with D, which comes from ΔEs: with ΔEs changed by ±0.1 % the
                    // iteration and the fit are repeated (D then changes by more than as the square of ΔEs)
                    double esSens = 1, endSens = sens;   // the latter: of the endpoint D, through ΔEt/ΔEs and the intercept
                    if (sphere && radius > 0 && std::isfinite(shapeD)) {
                        const double keep = shapeD;
                        auto dWith = [&](double f) {
                            shapeD = keep;
                            setX();
                            for (int pass = 0; pass < 15; ++pass) {
                                const double next = f * f * fromSlope(rg::fitLine(x, y, s.first + std::min(2, (s.last - s.first) / 5), s.last).slope);
                                if (!(next > 0) || !std::isfinite(next) || next * p.tau > radius * radius) break;
                                shapeD = next;
                                setX();
                            }
                            const rg::Line fit = rg::fitLine(x, y, p.sqrtFirst, p.sqrtLast);
                            const double endD = sphereTheta((p.eEnd - fit.intercept) / (f * p.dEs)) * radius * radius / p.tau;
                            return std::make_pair(f * f * fromSlope(fit.slope), endD);
                        };
                        const auto up = dWith(1.001), down = dWith(0.999);
                        shapeD = keep;
                        setX();
                        const double sv = std::abs(std::log(up.first / down.first)) / 0.002 / 2;
                        if (std::isfinite(sv) && sv > 0) esSens = sv;
                        const double se = std::abs(std::log(up.second / down.second)) / 0.002 / 2;
                        if (std::isfinite(se) && se > 0) endSens = se;
                    }
                    const double slopeRel = 2 * p.slopeErr / std::abs(p.slope);
                    p.dSqrtErr = p.dSqrt * std::sqrt(slopeRel * slopeRel + esSens * esSens * esRel * esRel + startRel * startRel);
                    const double etRel = 2 * std::hypot(l.interceptErr, p.noise) / std::abs(p.dEt);
                    p.dErr = p.d * std::sqrt(sens * sens * etRel * etRel + endSens * endSens * esRel * esRel + startRel * startRel);
                }
                p.longPulse = !std::isfinite(p.d) || p.tau * p.d / (Ldiff * Ldiff) > 0.1;
                longOnes += p.longPulse;
                if (p.linear && !p.longPulse) ds << p.d, dsErr << p.dErr, dsq << p.dSqrt, dsqErr << p.dSqrtErr;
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
                               QStringLiteral("In %1 of %2 pulses the potential is not straight against √t from the start: the short-time "
                                              "condition of Weppner and Huggins is not met there, and those pulses are left out.").arg(notLinear).arg(d.pulses.size()),
                               QStringLiteral("Use shorter pulses or a smaller current."));
        if (longOnes > 0)
            r.findings << make(Finding::Warning,
                               QStringLiteral("In %1 of %2 pulses τ·D/L² exceeds 0.1: the pulse is not short against the diffusion time "
                                              "L²/D (r²/D for a sphere); left out.").arg(longOnes).arg(d.pulses.size()),
                               QStringLiteral("Shorten the pulses."));
        if (plateaus > 0)
            r.findings << make(Finding::Note,
                               QStringLiteral("%1 of %2 pulses lie on a plateau (ΔEs < 1 mV, two phases): the formula does not apply "
                                              "there; no D is given for them.").arg(plateaus).arg(d.pulses.size()));
        int irBig = 0;
        for (const GittPulse &p : d.pulses)
            if (std::isfinite(p.ir) && std::isfinite(p.dEt) && std::abs(p.ir) > 3 * std::abs(p.dEt)) ++irBig;
        if (irBig > d.pulses.size() / 2)
            r.findings << make(Finding::Note, QStringLiteral("The iR jump at the pulses' start is larger than the change during them: "
                                                             "the pulses are small for this cell's resistance, and ΔEt is read less precisely."));
    } else {
        // PITT: each potential step's current decay
        int few = 0;   // steps with fewer than six points in the exponential part
        for (int k = 1; k < ps.size(); ++k) {
            const Seg &s = ps[k];
            if (s.last - s.first < 8) continue;
            PittStep st;
            st.first = s.first, st.last = s.last;
            st.v = c.v[s.last];
            st.tStart = c.t[s.first - 1];
            for (int j = s.first; j <= s.last; ++j) st.charge += c.i[j] * (c.t[j] - c.t[j - 1]);
            // I = Iinf + A·exp(−t/τ) from where the second term of the series has died out (below 0.3 %): 0.74 τ for a
            // sheet, 2 τ for a sphere, found by repeating the fit
            const double from = sphere ? 2 : 0.74, scale = sphere ? 1 : 4;
            int a = s.first;
            Decay f;
            bool sparse = false;
            for (int pass = 0; pass < 12; ++pass) {
                f = fitDecay(c.t, c.i, a, s.last, true);
                if (!std::isfinite(f.tau)) break;
                int next = s.first;
                while (next < s.last && c.t[next] - st.tStart < from * f.tau) ++next;
                if (s.last - next < 5) {   // the fit takes six points
                    sparse = c.t[s.last] - st.tStart > (from + 1.5) * f.tau;
                    if (sparse) f = Decay{};
                    break;
                }
                if (next == a) break;
                a = next;
            }
            // a residual current that is not significant is taken as zero; what it could change is in the uncertainty
            const Decay zero = sparse ? Decay{} : fitDecay(c.t, c.i, a, s.last, false);
            few += sparse;
            const bool free = std::isfinite(f.tau) && (std::abs(f.inf) > 3 * f.infErr || !std::isfinite(zero.tau));
            const Decay use = free ? f : zero;
            if (std::isfinite(use.tau)) {
                // the same decay over the later half of the stretch, or it is not an exponential
                int half = a;
                while (half < s.last && c.t[half] - c.t[a] < 0.5 * std::min(c.t[s.last] - c.t[a], 4 * use.tau)) ++half;
                const Decay late = fitDecay(c.t, c.i, half, s.last, free);
                const bool same = !std::isfinite(late.tau) || std::abs(late.tau - use.tau) < std::max(0.1 * use.tau, 4 * late.tauErr);
                const double range = std::abs(use.amp) * (1 - std::exp(-(c.t[s.last] - c.t[a]) / use.tau));
                if (same && range > 5 * use.sd) {
                    const double other = !free && std::isfinite(f.tau) ? std::min(std::abs(f.tau - zero.tau), zero.tau) : 0;
                    st.slope = -1 / use.tau, st.slopeErr = std::hypot(use.tauErr, other) / (use.tau * use.tau);
                    st.residual = use.inf, st.residualErr = use.infErr, st.fitFirst = a, st.fitLast = s.last;
                    if (L > 0) {
                        st.d = scale * L * L / (kPi * kPi * use.tau);
                        st.dErr = st.d * std::hypot(st.slopeErr * use.tau, 0.003);   // 0.3 %: the terms left out
                        st.early = c.t[a] - st.tStart < 0.9 * from * use.tau || st.dErr > 0.5 * st.d;
                    }
                }
            }
            if (std::isfinite(perCharge)) {
                xAcc += st.charge * perCharge;
                st.x = xAcc;
            }
            if (std::isfinite(st.d) && !st.early) ds << st.d, dsErr << st.dErr;
            d.steps << st;
        }
        int early = 0, none = 0, residual = 0;
        for (const PittStep &st : d.steps) residual += st.residual != 0;
        if (residual > 0)
            r.findings << make(Finding::Note, QStringLiteral("%1 of %2 steps end at a constant residual current; it is fitted with the decay and "
                                                             "does not enter D.").arg(residual).arg(d.steps.size()));
        for (const PittStep &st : d.steps) early += st.early, none += !std::isfinite(st.slope);
        none -= few;
        if (d.steps.isEmpty()) {
            r.findings << make(Finding::Stop, QStringLiteral("No potential step long enough to analyse."));
            return done();
        }
        if (few > 0)
            r.findings << make(Finding::Warning, QStringLiteral("%1 of %2 steps have fewer than six points in the last, exponential part of the current: no D there.").arg(few).arg(d.steps.size()),
                               QStringLiteral("Sample evenly in time towards the end of a step, not logarithmically."));
        if (none > 0)
            r.findings << make(Finding::Warning, QStringLiteral("In %1 of %2 steps the current does not end as one exponential (plus a constant): no D there.").arg(none).arg(d.steps.size()),
                               QStringLiteral("Hold each step until the current has fallen to about 1 % of its start."));
        if (early > 0)
            r.findings << make(Finding::Warning, QStringLiteral("In %1 of %2 steps the current has not yet reached its last, exponential part, or "
                                                                "too little of it is seen: left out.").arg(early).arg(d.steps.size()),
                               QStringLiteral("Hold the steps longer."));
    }
    if (blocks(r.findings)) return done();
    if (ds.isEmpty()) {
        r.findings << make(Finding::Stop, QStringLiteral("No pulse or step passes the checks: no diffusion coefficient."),
                           QStringLiteral("The warnings say why and what to change."));
        return done();
    }
    logMedian(ds, dsErr, &d.dMedian, &d.dMedianErr);
    double e2 = 0;
    logMedian(dsq, dsqErr, &d.dSqrtMedian, &e2);
    d.dMin = *std::min_element(ds.begin(), ds.end());
    d.dMax = *std::max_element(ds.begin(), ds.end());
    r.findings << make(Finding::Note,
                       QStringLiteral("D from %1 of %2 %3, %4 %5 µm, taken as exact (1 % in it is 2 % in D). D changes with the state of charge: the median "
                                      "summarises; D of each one is in the plot.")
                           .arg(ds.size()).arg(d.pitt ? d.steps.size() : d.pulses.size()).arg(d.pitt ? QStringLiteral("steps") : QStringLiteral("pulses"))
                           .arg(sphere ? QStringLiteral("radius") : QStringLiteral("length"))
                           .arg((d.pitt ? L : Ldiff) * 1e4, 0, 'g', 3));
    if (!d.pitt && std::isfinite(d.dSqrtMedian) && std::abs(std::log10(d.dSqrtMedian / d.dMedian)) > 0.3)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The full formula and the √t slope differ by a factor of %1: the potential is not straight in √t "
                                          "over the pulse.").arg(std::pow(10, std::abs(std::log10(d.dSqrtMedian / d.dMedian))), 0, 'f', 1),
                           QStringLiteral("Shorter pulses; prefer the √t-slope value."));
    if (d.pitt)
        r.findings << make(Finding::Note, in.geometry == PittGeometry::Sphere
            ? QStringLiteral("Sphere model with the entered radius.")
            : QStringLiteral("Slab model with one blocked face."));
    else if (sphere)
        r.findings << make(Finding::Note, QStringLiteral("Spheres of one radius r: volume/area = r/3; the curvature of the sphere is included."));
    else if (in.lengthCm > 0)
        r.findings << make(Finding::Note, QStringLiteral("Film of the thickness entered, one face blocked (volume/area = thickness)."));
    else
        r.findings << make(Finding::Note, QStringLiteral("L = m·V_M/(M·S) is volume/area: a dense film of the area entered; for particles "
                                                         "enter the particles' surface as the area, or choose sphere and enter the radius."));
    r.values << Quantity{d.pitt ? QStringLiteral("Diffusion coefficient (PITT, median)") : QStringLiteral("Diffusion coefficient (GITT, median)"),
                         QStringLiteral("cm²/s"), d.dMedian, d.dMedianErr};
    if (!d.pitt && std::isfinite(d.dSqrtMedian))
        r.values << Quantity{QStringLiteral("Diffusion coefficient from the √t slope (median)"), QStringLiteral("cm²/s"), d.dSqrtMedian, e2};
    r.values << Quantity{QStringLiteral("Lowest D"), QStringLiteral("cm²/s"), d.dMin, dsErr[int(std::min_element(ds.begin(), ds.end()) - ds.begin())]};
    r.values << Quantity{QStringLiteral("Highest D"), QStringLiteral("cm²/s"), d.dMax, dsErr[int(std::max_element(ds.begin(), ds.end()) - ds.begin())]};
    r.values << Quantity{d.pitt ? QStringLiteral("Steps used") : QStringLiteral("Pulses used"), QString(), double(ds.size()), 0};
    r.values << Quantity{sphere ? QStringLiteral("Particle radius") : QStringLiteral("Diffusion length L"), QStringLiteral("µm"),
                         (d.pitt ? L : Ldiff) * 1e4, 0};
    return done();
}

}  // namespace echem
