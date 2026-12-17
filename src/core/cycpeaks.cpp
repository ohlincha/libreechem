#include "core/cycpeaks.h"

#include "core/lsq.h"

#include <algorithm>
#include <climits>
#include <cmath>

namespace echem {

namespace {

constexpr double kLn2 = 0.69314718055994531;
constexpr double kPi = 3.14159265358979324;   // M_PI is not standard (MSVC)

// a pseudo-Voigt peak: height h, full width at half maximum w, Lorentzian share eta
double pv(double x, double c, double h, double w, double eta) {
    const double u = (x - c) / w;
    return h * (eta / (1 + 4 * u * u) + (1 - eta) * std::exp(-4 * kLn2 * u * u));
}
double pvArea(double h, double w, double eta) {
    return h * w / 2 * (eta * kPi + (1 - eta) * std::sqrt(kPi / kLn2));
}

double median(QVector<double> a) {
    if (a.isEmpty()) return kNaN;
    std::nth_element(a.begin(), a.begin() + a.size() / 2, a.end());
    return a[a.size() / 2];
}

// Savitzky–Golay, quadratic over 7 points: keeps a peak's height and position better than a moving average of the
// same length; 7 bins (35 mV at 5 mV bins) is narrower than the electrode processes' peaks (usually 20–100 mV wide)
QVector<double> savgol7(const QVector<double> &y) {
    static const double c[7] = {-2, 3, 6, 7, 6, 3, -2};
    const int n = int(y.size());
    if (n < 7) return y;
    QVector<double> s = y;
    for (int i = 3; i < n - 3; ++i) {
        double a = 0;
        for (int j = -3; j <= 3; ++j) a += c[j + 3] * y[i + j];
        s[i] = a / 21;
    }
    return s;
}

struct Seed { int i; double prom, fwhm; };

// local maxima of the smoothed curve, by prominence (height above the higher of the two minima down to a taller peak)
QVector<Seed> findPeaks(const QVector<double> &y, const QVector<double> &ys, double dv, int maxPeaks) {
    const int n = int(ys.size());
    QVector<Seed> all;
    for (int i = 1; i < n - 1; ++i) {
        if (!(ys[i] > ys[i - 1] && ys[i] >= ys[i + 1])) continue;
        double mL = ys[i], mR = ys[i];
        for (int j = i - 1; j >= 0 && ys[j] <= ys[i]; --j) mL = std::min(mL, ys[j]);
        for (int j = i + 1; j < n && ys[j] <= ys[i]; ++j) mR = std::min(mR, ys[j]);
        const double prom = ys[i] - std::max(mL, mR);
        if (!(prom > 0)) continue;
        // the half width on each side: bins down to half the prominence, unless the curve climbs again first (by
        // more than a tenth of the prominence: a valley passed, the neighbouring peak) -- then that side is not used
        auto half = [&](int dir, bool *reached) {
            double run = ys[i];
            for (int j = i + dir; j >= 0 && j < n; j += dir) {
                if (ys[j] <= ys[i] - prom / 2) return *reached = true, std::abs(j - i) - 0.5;
                run = std::min(run, ys[j]);
                if (ys[j] > run + 0.1 * prom) break;
            }
            *reached = false;
            return 0.0;
        };
        bool rl = false, rr = false;
        const double hl = half(-1, &rl), hr = half(+1, &rr);
        // both sides: the narrower (the other may hold a hidden neighbour); one side: that one; neither: a shoulder
        // between two others, half its distance to its bases as a start
        const double hw = rl && rr ? std::min(hl, hr) : rl ? hl : rr ? hr : 2;
        all << Seed{i, prom, std::max(2.0, 2 * hw) * dv};
    }
    if (all.isEmpty()) return all;
    // the noise: the scatter of the data about the smoothed curve (robust: median absolute deviation)
    QVector<double> dev;
    for (int i = 0; i < n; ++i) dev << std::abs(y[i] - ys[i]);
    const double sigma = 1.4826 * median(dev);
    double maxProm = 0;
    for (const Seed &s : all) maxProm = std::max(maxProm, s.prom);
    std::sort(all.begin(), all.end(), [](const Seed &a, const Seed &b) { return a.prom > b.prom; });
    QVector<Seed> keep;
    for (const Seed &s : all) {
        // below 5 % of the largest peak: shoulders and ripple at the cycler's voltage resolution, not a process
        // worth following; below 4 σ of the noise (after smoothing over 7 bins): could be noise
        if (s.prom < 0.05 * maxProm || s.prom < 4 * sigma / std::sqrt(7.0)) continue;
        // within 2 bins of a taller peak: the same peak split by noise
        bool near = false;
        for (const Seed &k : keep) near |= std::abs(k.i - s.i) <= 2;
        if (near) continue;
        keep << s;
        if (keep.size() >= maxPeaks) break;
    }
    return keep;
}

// the background: a straight line given by its values at the window's ends
double background(const QVector<double> &p, int at, double x, double lo, double hi) {
    return p[at] + (p[at + 1] - p[at]) * (x - lo) / (hi - lo);
}

// one least-squares fit of np peaks (Gaussian: 3 parameters each; pseudo-Voigt: 4) + a linear background
LsqResult fitModel(const QVector<double> &x, const QVector<double> &y, const QVector<double> &p0, int np, bool voigt,
                   const QVector<double> &wmax, double lo, double hi, double dv, double ymax, int maxIter) {
    const int k = voigt ? 4 : 3;
    auto model = [np, k, voigt, lo, hi](const QVector<double> &p, double xx) {
        double s = background(p, np * k, xx, lo, hi);
        for (int j = 0; j < np; ++j) s += pv(xx, p[j * k], p[j * k + 1], p[j * k + 2], voigt ? p[j * k + 3] : 0.0);
        return s;
    };
    QVector<double> l, h;
    for (int j = 0; j < np; ++j) {
        l << lo << 0 << dv;
        h << hi << 3 * ymax << wmax[j];
        if (voigt) l << 0, h << 1;
    }
    // dQ/dV is never negative: a background below zero would let broad peaks and a tilted line trade off freely
    l << 0 << 0;
    h << ymax << ymax;
    return lsqFit(model, x, y, p0, l, h, {}, maxIter);
}

// a peak that ran to the window's edge, grew wider than the window or shrank to nothing is not a peak in the data
int badPeak(const LsqResult &r, int np, int k, double lo, double hi, double dv) {
    double hmax = 0;
    for (int j = 0; j < np; ++j) hmax = std::max(hmax, r.p[j * k + 1]);
    for (int j = 0; j < np; ++j) {
        const double c = r.p[j * k], h = r.p[j * k + 1], w = r.p[j * k + 2];
        if (c < lo + dv / 2 || c > hi - dv / 2 || w > 0.8 * (hi - lo) + dv || h < 0.03 * hmax) return j;
    }
    return -1;
}

double slope(const QVector<int> &x, const QVector<double> &y, double *intercept = nullptr) {
    const int n = int(x.size());
    if (n < 2) return kNaN;
    double mx = 0, my = 0;
    for (int i = 0; i < n; ++i) mx += x[i], my += y[i];
    mx /= n, my /= n;
    double sxy = 0, sxx = 0;
    for (int i = 0; i < n; ++i) sxy += (x[i] - mx) * (y[i] - my), sxx += (x[i] - mx) * (x[i] - mx);
    if (!(sxx > 0)) return kNaN;
    const double b = sxy / sxx;
    if (intercept) *intercept = my - b * mx;
    return b;
}

// the standard error of the least-squares slope of y against x (NaN below three points)
double slopeErr(const QVector<int> &x, const QVector<double> &y) {
    const int n = int(x.size());
    double a = kNaN;
    const double b = slope(x, y, &a);
    if (n < 3 || !std::isfinite(b)) return kNaN;
    double mx = 0, ssr = 0, sxx = 0;
    for (int i = 0; i < n; ++i) mx += x[i];
    mx /= n;
    for (int i = 0; i < n; ++i) ssr += std::pow(y[i] - a - b * x[i], 2), sxx += (x[i] - mx) * (x[i] - mx);
    return std::sqrt(ssr / (n - 2) / sxx);
}

// the median |I| of one half of a cycle (its constant-current part dominates; the CV tail is short in records)
double branchCurrent(const CyclerData &d, int cycle, bool charge) {
    QVector<double> a;
    for (int k = 0; k < d.size(); ++k)
        if (d.cycle.value(k) == cycle && (charge ? isCharge(d.kind.value(k)) : isDischarge(d.kind.value(k))))
            a << std::abs(d.i.value(k));
    return median(a);
}

Finding note(const QString &text, const QString &advice) { return Finding{Finding::Note, text, advice}; }

}  // namespace

PeakFit fitDqdvPeaks(const Dqdv &branch, int maxPeaks) {
    PeakFit out;
    const int n = int(branch.v.size());
    if (n < 7 || branch.dqdv.size() != n || maxPeaks < 1) return out;
    const double sign = branch.charge ? 1 : -1;
    const double dv = std::abs(branch.v[1] - branch.v[0]);
    if (!(dv > 0)) return out;
    QVector<double> y(n);
    for (int i = 0; i < n; ++i) y[i] = sign * branch.dqdv[i];
    const QVector<double> ys = savgol7(y);
    QVector<Seed> seeds = findPeaks(y, ys, dv, maxPeaks);
    if (seeds.isEmpty()) return out;
    std::sort(seeds.begin(), seeds.end(), [](const Seed &a, const Seed &b) { return a.i < b.i; });

    // start values: position, height above the lower window end, width
    QVector<double> c0, h0, w0;
    for (const Seed &s : seeds) c0 << branch.v[s.i], h0 << ys[s.i], w0 << s.fwhm;
    LsqResult g;
    QVector<double> x, yw;
    double lo = 0, hi = 0, ymax = 0;
    int np = 0;
    // twice at most: the start widths of overlapping peaks are often far too small, so the window is set again
    // from the first fit's widths when they reach past it
    for (int pass = 0; pass < 2; ++pass) {
        // the fit window: 3 widths beyond the outer peaks (a Gaussian has fallen to 10⁻⁵ there), at least 10 bins,
        // so the background only has to be linear locally (the full branch curves up at the steep ends)
        double l = INFINITY, h = -INFINITY;
        for (int j = 0; j < c0.size(); ++j) {
            l = std::min(l, c0[j] - std::max(3 * w0[j], 10 * dv));
            h = std::max(h, c0[j] + std::max(3 * w0[j], 10 * dv));
        }
        l = std::max(l, branch.v.first()), h = std::min(h, branch.v.last());
        if (pass == 1 && l >= lo - dv / 2 && h <= hi + dv / 2) break;   // the first window was wide enough
        if (!(h > l)) return out;
        lo = l, hi = h;
        x.clear(), yw.clear();
        ymax = 0;
        for (int i = 0; i < n; ++i)
            if (branch.v[i] >= lo && branch.v[i] <= hi) x << branch.v[i], yw << y[i], ymax = std::max(ymax, y[i]);
        if (!(ymax > 0)) return out;

        // Gaussian peaks (fewer parameters, steadier on noisy data); a peak that runs off is dropped, the rest refitted
        QVector<double> p0, wmax;
        const double base = std::max(0.0, std::min(yw.first(), yw.last()));
        np = int(c0.size());
        for (int j = 0; j < np; ++j) {
            p0 << c0[j] << std::clamp(h0[j] - (pass ? 0 : base), 1e-30, 3 * ymax) << std::min(w0[j], hi - lo);
            // at most 5 times the start width or 40 % of the window (a shoulder's start width is often far too
            // small); broader, a peak stands in for the background
            wmax << std::min(hi - lo, std::max({5 * w0[j], 0.4 * (hi - lo), 10 * dv}));
        }
        p0 << std::clamp(yw.first(), 0.0, ymax) << std::clamp(yw.last(), 0.0, ymax);
        for (;;) {
            if (x.size() < 3 * np + 2 + 3) return out;   // too few points to determine the parameters
            // the first pass only sets the window and drops runaway peaks: fewer iterations will do (time: a few
            // hundred branches are fitted when peaks are followed over a long test)
            g = fitModel(x, yw, p0, np, false, wmax, lo, hi, dv, ymax, pass == 0 ? 40 : 100);
            const int bad = g.ok ? badPeak(g, np, 3, lo, hi, dv) : -1;
            if (g.ok && bad < 0) break;
            const int drop = bad >= 0 ? bad : np - 1;
            if (np == 1) return out;
            p0 = g.ok ? g.p : p0;
            p0.remove(drop * 3, 3);
            wmax.remove(drop);
            --np;
        }
        c0.clear(), h0.clear(), w0.clear();
        for (int j = 0; j < np; ++j) c0 << g.p[j * 3], h0 << g.p[j * 3 + 1], w0 << g.p[j * 3 + 2];
    }
    // pseudo-Voigt, from the Gaussian result: kept if the Akaike criterion prefers it and its peaks stay sensible
    QVector<double> q0, wmax;
    for (int j = 0; j < np; ++j) {
        q0 << g.p[j * 3] << g.p[j * 3 + 1] << g.p[j * 3 + 2] << 0.3;
        wmax << std::min(hi - lo, std::max({2 * g.p[j * 3 + 2], 0.4 * (hi - lo), 10 * dv}));
    }
    q0 << g.p[np * 3] << g.p[np * 3 + 1];
    bool voigt = false;
    LsqResult best = g;
    if (x.size() > 4 * np + 2 + 3) {
        const LsqResult r = fitModel(x, yw, q0, np, true, wmax, lo, hi, dv, ymax, 100);
        if (r.ok && badPeak(r, np, 4, lo, hi, dv) < 0 && r.aic() < g.aic()) best = r, voigt = true;
    }
    const int k = voigt ? 4 : 3;
    for (int j = 0; j < np; ++j) {
        DqdvPeak pk;
        pk.charge = branch.charge;
        pk.v = best.p[j * k];
        pk.vErr = best.err.value(j * k);
        pk.height = best.p[j * k + 1];
        pk.width = best.p[j * k + 2];
        const double eta = voigt ? best.p[j * k + 3] : 0.0;
        pk.area = pvArea(pk.height, pk.width, eta);
        // from the height's and width's uncertainties (their correlation and η's are left out)
        const double rh = best.err.value(j * k + 1) / pk.height, rw = best.err.value(j * k + 2) / pk.width;
        pk.areaErr = pk.area * std::sqrt(rh * rh + rw * rw);
        out.peaks << pk;
    }
    std::sort(out.peaks.begin(), out.peaks.end(), [](const DqdvPeak &a, const DqdvPeak &b) { return a.v < b.v; });
    double my = 0, sst = 0, ssr = 0;
    for (double v : yw) my += v;
    my /= yw.size();
    for (int i = 0; i < x.size(); ++i) {
        double f = background(best.p, np * k, x[i], lo, hi);
        for (int j = 0; j < np; ++j)
            f += pv(x[i], best.p[j * k], best.p[j * k + 1], best.p[j * k + 2], voigt ? best.p[j * k + 3] : 0.0);
        out.v << x[i];
        out.fit << sign * f;
        ssr += (yw[i] - f) * (yw[i] - f), sst += (yw[i] - my) * (yw[i] - my);
    }
    out.r2 = sst > 0 ? 1 - ssr / sst : kNaN;
    out.ok = true;
    return out;
}

QVector<PeakTrack> trackPeaks(const CyclerData &d, const QVector<int> &cyclesIn, double dv) {
    QVector<int> cycles = cyclesIn;
    std::sort(cycles.begin(), cycles.end());
    cycles.erase(std::unique(cycles.begin(), cycles.end()), cycles.end());
    // a peak moves at most a few mV per cycle in practice, while neighbouring electrode processes lie 50 mV or more
    // apart: 20 mV (at least 4 bins) tells the same peak from its neighbour
    const double window = std::max(0.02, 4 * dv);
    struct Open { PeakTrack t; int last; };
    QVector<Open> tracks;
    for (int ci = 0; ci < cycles.size(); ++ci) {
        for (const Dqdv &br : dqdv(d, cycles[ci], dv)) {
            PeakFit f = fitDqdvPeaks(br);
            if (!f.ok) continue;
            // a peak whose area the fit cannot tell from its neighbour's or the background's is not followed
            f.peaks.erase(std::remove_if(f.peaks.begin(), f.peaks.end(),
                                         [](const DqdvPeak &p) { return !(p.areaErr < p.area); }), f.peaks.end());
            const double cur = branchCurrent(d, cycles[ci], br.charge);
            // pairs (track, peak) within the window, nearest first; a track missed in one cycle (a noisy fit) may
            // carry on, one missed in two in a row has ended
            struct Pair { int t, p; double dist; };
            QVector<Pair> pairs;
            for (int t = 0; t < tracks.size(); ++t) {
                const Open &o = tracks[t];
                if (o.t.charge != br.charge || ci - o.last > 2 || o.last == ci) continue;
                // peaks move with the current (overpotential): a track never crosses a change of rate; 10 % apart
                // is a different rate (rate steps differ by 25 % or more, a cycler holds its current within 1 %)
                if (!(std::abs(cur - o.t.current) <= 0.1 * std::max(cur, o.t.current))) continue;
                for (int p = 0; p < f.peaks.size(); ++p) {
                    const double dist = std::abs(f.peaks[p].v - o.t.v.last());
                    if (dist <= window) pairs << Pair{t, p, dist};
                }
            }
            std::sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) { return a.dist < b.dist; });
            QVector<bool> usedP(f.peaks.size(), false);
            QVector<int> usedT;
            for (const Pair &pr : pairs) {
                if (usedP[pr.p] || usedT.contains(pr.t)) continue;
                usedP[pr.p] = true, usedT << pr.t;
                Open &o = tracks[pr.t];
                o.t.cycles << cycles[ci], o.t.v << f.peaks[pr.p].v, o.t.area << f.peaks[pr.p].area;
                o.last = ci;
            }
            for (int p = 0; p < f.peaks.size(); ++p) {
                if (usedP[p]) continue;
                Open o{PeakTrack{}, ci};
                o.t.charge = br.charge;
                o.t.current = cur;
                o.t.cycles << cycles[ci], o.t.v << f.peaks[p].v, o.t.area << f.peaks[p].area;
                tracks << o;
            }
        }
    }
    QVector<PeakTrack> out;
    for (Open &o : tracks) {
        PeakTrack &t = o.t;
        // seen once among several cycles: a noise peak, not a process
        if (cycles.size() >= 2 && t.cycles.size() < 2) continue;
        double s = 0;
        for (double v : t.v) s += v;
        t.meanV = s / t.v.size();
        t.shiftPerCycle = slope(t.cycles, t.v);
        double a0 = kNaN;
        const double b = slope(t.cycles, t.area, &a0);
        // relative to the fitted area at the first cycle: steadier than the first single fit
        const double first = std::isfinite(b) ? a0 + b * t.cycles.first() : kNaN;
        t.areaLossPerCycle = first > 0 ? -b / first : kNaN;
        out << t;
    }
    std::sort(out.begin(), out.end(), [](const PeakTrack &a, const PeakTrack &b) {
        if (a.charge != b.charge) return a.charge;
        if (a.current != b.current) return a.current < b.current;
        return a.meanV < b.meanV;
    });
    return out;
}

Findings readTracks(const QVector<PeakTrack> &tracks) {
    Findings f;
    int first = INT_MAX, last = INT_MIN;
    QVector<double> currents;
    for (const PeakTrack &t : tracks) {
        if (t.cycles.isEmpty()) continue;
        first = std::min(first, t.cycles.first()), last = std::max(last, t.cycles.last());
        bool known = false;
        for (double c : currents) known |= std::abs(c - t.current) <= 0.1 * std::max(c, t.current);
        if (!known && std::isfinite(t.current)) currents << t.current;
    }
    if (tracks.isEmpty() || last - first < 2) {
        f << note(QStringLiteral("Too few cycles with dQ/dV peaks to follow them."),
                  QStringLiteral("Choose at least three cycles whose dQ/dV curves show peaks."));
        return f;
    }
    if (currents.size() > 1)
        f << note(QStringLiteral("The cycles run at %1 different currents: peaks are followed within each current only, "
                                 "since they move with the current.").arg(currents.size()),
                  QStringLiteral("For ageing, compare cycles at one current (for example the repeated slow cycles)."));
    const QString ref = QStringLiteral(" (differential capacity analysis: Bloom et al., J. Power Sources 139 (2005) 295)");
    auto name = [](const PeakTrack &t) {
        return QStringLiteral("The %1 peak at %2 V").arg(t.charge ? QStringLiteral("charge") : QStringLiteral("discharge"))
            .arg(t.meanV, 0, 'f', 3);
    };
    auto sameGroup = [](const PeakTrack &a, const PeakTrack &b) {
        return a.charge == b.charge && std::abs(a.current - b.current) <= 0.1 * std::max(a.current, b.current);
    };
    // 5 mV over the span: one 5 mV bin; fitted positions of clear peaks scatter by 1–2 mV
    constexpr double kShift = 0.005;
    // 10 % of the area over the span: well above the scatter of fitted areas (a few %); below 5 % counts as little
    constexpr double kLoss = 0.10, kLittle = 0.05;
    int outward[2] = {0, 0}, changed = 0, judged = 0;
    for (const PeakTrack &t : tracks) {
        if (t.cycles.isEmpty()) continue;
        const int span = t.cycles.last() - t.cycles.first();
        double shift = t.shiftPerCycle * span, loss = t.areaLossPerCycle * span;
        if (!std::isfinite(shift) || !std::isfinite(loss)) shift = loss = 0;
        // a trend is read only from 5 cycles or more and when the slope is more than twice its standard error:
        // the areas of overlapping peaks trade off by 10–30 % from one fit to the next, which 3 or 4 points cannot
        // tell from a trend; a trend that does not stand out counts as none
        const bool enough = t.cycles.size() >= 5;
        judged += enough;
        if (!(enough && std::abs(t.shiftPerCycle) > 2 * slopeErr(t.cycles, t.v))) shift = 0;
        if (!(enough && std::abs(slope(t.cycles, t.area)) > 2 * slopeErr(t.cycles, t.area))) loss = 0;
        const QString range = QStringLiteral("cycles %1–%2").arg(t.cycles.first()).arg(t.cycles.last());
        const QString dir = t.charge ? QStringLiteral("up") : QStringLiteral("down");
        // outward: to higher voltage on charge, lower on discharge (the direction a larger overpotential moves it)
        const bool out = t.charge ? shift > kShift : shift < -kShift;
        const bool still = std::abs(shift) <= kShift;
        if (out) ++outward[t.charge ? 0 : 1];
        if (out && std::abs(loss) < kLittle) {
            ++changed;
            f << note(QStringLiteral("%1 moves %2 by %3 mV over %4 with little change in area: this points to growing "
                                     "resistance or a loss of lithium inventory%5.")
                          .arg(name(t), dir).arg(std::abs(shift) * 1000, 0, 'f', 0).arg(range, ref),
                      QStringLiteral("An impedance spectrum or a slow cycle tells the two apart: resistance moves the "
                                     "peaks back at low current, lost lithium does not."));
        } else if (out && loss >= kLittle) {
            ++changed;
            f << note(QStringLiteral("%1 moves %2 by %3 mV and loses %4 % of its area over %5: consistent with growing "
                                     "resistance or lost lithium together with a loss of active material%6.")
                          .arg(name(t), dir).arg(std::abs(shift) * 1000, 0, 'f', 0).arg(loss * 100, 0, 'f', 0)
                          .arg(range, ref),
                      QStringLiteral("Compare with the other peaks: a loss in one peak only belongs to one electrode."));
        } else if (still && loss > kLoss) {
            ++changed;
            f << note(QStringLiteral("%1 keeps its position but loses %2 % of its area over %3: this points to a loss "
                                     "of active material in the electrode behind this peak%4.")
                          .arg(name(t)).arg(loss * 100, 0, 'f', 0).arg(range, ref),
                      QStringLiteral("Cracking, loss of contact or dissolution of that material are the usual causes; "
                                     "a post-mortem look at the electrode can confirm."));
        } else if (!still || std::abs(loss) > kLoss) {
            // moves inward, or grows: not one of the ageing patterns
            ++changed;
            f << note(QStringLiteral("%1 changes over %2 (%3%4 mV, area %5%6 %) in a way that is not a usual sign of "
                                     "ageing; in early cycles the cell is often still settling (formation, wetting).")
                          .arg(name(t), range, shift >= 0 ? QStringLiteral("+") : QStringLiteral("−"))
                          .arg(std::abs(shift) * 1000, 0, 'f', 0)
                          .arg(loss <= 0 ? QStringLiteral("+") : QStringLiteral("−"))
                          .arg(std::abs(loss) * 100, 0, 'f', 0),
                      QStringLiteral("Read the peaks again over later cycles."));
        }
        // there from the group's first cycle but gone before its last: no longer reached
        int gFirst = INT_MAX, gLast = INT_MIN;
        for (const PeakTrack &u : tracks)
            if (sameGroup(t, u) && !u.cycles.isEmpty())
                gFirst = std::min(gFirst, u.cycles.first()), gLast = std::max(gLast, u.cycles.last());
        if (t.cycles.size() >= 3 && t.cycles.first() == gFirst && t.cycles.last() < gLast) {
            ++changed;
            f << note(QStringLiteral("%1 is not seen after cycle %2: consistent with a phase transition that is no "
                                     "longer reached within the voltage limits%3.")
                          .arg(name(t)).arg(t.cycles.last()).arg(ref),
                      QStringLiteral("Its electrode's window has slipped (lost lithium) or its material is lost; "
                                     "the other peaks' shifts tell which."));
        }
    }
    if (outward[0] > 0 && outward[1] > 0)
        f << note(QStringLiteral("Charge peaks move up and discharge peaks down: together this is consistent with a "
                                 "growing overpotential (cell resistance)%1.").arg(ref),
                  QStringLiteral("Check the cell's resistance with an impedance spectrum or a current pulse."));
    if (changed == 0 && judged == 0)
        f << note(QStringLiteral("Too few cycles at one current to read a trend in the dQ/dV peaks."),
                  QStringLiteral("Choose at least five cycles run at the same current."));
    else if (changed == 0)
        f << note(QStringLiteral("The dQ/dV peaks keep their positions and areas over cycles %1–%2%3: no sign of a "
                                 "change in the electrode processes.")
                      .arg(first).arg(last).arg(currents.size() > 1 ? QStringLiteral(" (at each current)") : QString()),
                  QString());
    return f;
}

}  // namespace echem
