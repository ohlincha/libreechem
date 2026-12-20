#include "core/cv.h"

#include <QFileInfo>
#include <algorithm>
#include <cmath>

namespace echem {

namespace {
constexpr double kFaraday = 96485.33212, kGas = 8.314462618;

Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }

struct Fit1 {
    double slope = kNaN, intercept = kNaN, r2 = kNaN, slopeErr = kNaN, interceptErr = kNaN;
};
Fit1 line(const QVector<double> &x, const QVector<double> &y) {
    Fit1 l;
    const int n = int(x.size());
    if (n < 2) return l;
    double mx = 0, my = 0;
    for (int i = 0; i < n; ++i) mx += x[i], my += y[i];
    mx /= n, my /= n;
    double sxx = 0, sxy = 0, syy = 0;
    for (int i = 0; i < n; ++i) {
        sxx += (x[i] - mx) * (x[i] - mx);
        sxy += (x[i] - mx) * (y[i] - my);
        syy += (y[i] - my) * (y[i] - my);
    }
    if (!(sxx > 0)) return l;
    l.slope = sxy / sxx;
    l.intercept = my - l.slope * mx;
    l.r2 = syy > 0 ? sxy * sxy / (sxx * syy) : 1;
    if (n > 2) {
        double ss = 0;
        for (int i = 0; i < n; ++i) ss += std::pow(y[i] - l.intercept - l.slope * x[i], 2);
        const double s2 = ss / (n - 2);
        l.slopeErr = std::sqrt(s2 / sxx);
        l.interceptErr = std::sqrt(s2 * (1.0 / n + mx * mx / sxx));
    }
    return l;
}

double spanOf(const Curve &c, int a, int b) {
    double lo = INFINITY, hi = -INFINITY;
    for (int k = a; k <= b; ++k)
        if (std::isfinite(c.v[k])) lo = std::min(lo, c.v[k]), hi = std::max(hi, c.v[k]);
    return hi > lo ? hi - lo : 0;
}

// every clear peak of one sweep. The current is smoothed with a running median (overload flags left out); a peak is
// a local maximum in the sweep's direction that stands out (prominence: the fall on either side before the current
// rises past it again) by 3 % of the sweep's current range and five times the noise, and is wide. Its baseline is a
// tangent from below: the edge of the lower convex hull of the current before the peak that is closest to level,
// so it lies below the curve up to the peak (never through the peak's own shoulder).
QVector<CvPeak> findPeaks(const Curve &c, const CvSweep &sw) {
    const int n = sw.last - sw.first + 1;
    if (n < 12) return {};
    const double s = sw.anodic ? 1 : -1;
    const int w = std::max(0, n / 100);   // running-median half width
    auto flagged = [&](int k) { return c.overloadedAt(sw.first + k); };
    QVector<double> y(n), ism(n), e(n);
    double noise = 0;
    QVector<double> win;
    for (int k = 0; k < n; ++k) {
        win.clear();
        for (int j = std::max(0, k - w); j <= std::min(n - 1, k + w); ++j)
            if (std::isfinite(c.i[sw.first + j]) && !flagged(j)) win << c.i[sw.first + j];
        if (!win.isEmpty()) std::nth_element(win.begin(), win.begin() + win.size() / 2, win.end());
        ism[k] = win.isEmpty() ? kNaN : win[win.size() / 2];
        y[k] = s * ism[k];
        e[k] = c.v[sw.first + k];
    }
    const int s0 = std::max(2, int(n * 0.03)), e0 = n - 1 - std::max(1, int(n * 0.02));
    // noise: the median absolute scatter of the raw current about the running median (robust to spikes and to the
    // steps of a range switch), as a standard deviation
    {
        QVector<double> dev;
        for (int k = s0; k <= e0; ++k)
            if (std::isfinite(c.i[sw.first + k]) && std::isfinite(ism[k]) && !flagged(k)) dev << std::abs(c.i[sw.first + k] - ism[k]);
        if (!dev.isEmpty()) {
            double mean = 0;
            for (double x : dev) mean += x;
            mean /= dev.size();
            std::nth_element(dev.begin(), dev.begin() + dev.size() / 2, dev.end());
            noise = 1.4826 * dev[dev.size() / 2];
            if (!(noise > 0)) noise = 1.2533 * mean;   // a coarsely stepped current: most points on the median itself
        }
    }
    const int half = std::max(2, w);   // a local maximum over the smoothing width; the prominence says whether it counts
    double lo = INFINITY, hi = -INFINITY;
    for (int k = s0; k <= e0; ++k)   // the switching transient at the start and the vertex left out
        if (std::isfinite(y[k])) lo = std::min(lo, y[k]), hi = std::max(hi, y[k]);
    if (!(hi > lo)) return {};
    const double minProm = std::max(5 * noise, 0.03 * (hi - lo));
    QVector<CvPeak> out;
    for (int k = s0 + 1; k < e0; ++k) {
        if (!std::isfinite(y[k])) continue;
        bool top = true;
        for (int j = std::max(s0, k - half); j <= std::min(e0, k + half) && top; ++j)
            if (j != k && std::isfinite(y[j]) && (y[j] > y[k] || (j < k && y[j] == y[k]))) top = false;
        if (!top) continue;
        // prominence (over the whole sweep: a peak just before the vertex still falls into it)
        double minL = y[k], minR = y[k];
        for (int j = k - 1; j >= 0; --j) {
            if (!std::isfinite(y[j])) continue;
            if (y[j] > y[k]) break;
            minL = std::min(minL, y[j]);
        }
        for (int j = k + 1; j < n; ++j) {
            if (!std::isfinite(y[j])) continue;
            if (y[j] > y[k]) break;
            minR = std::min(minR, y[j]);
        }
        const double prom = y[k] - std::max(minL, minR);
        if (!(prom >= minProm)) continue;
        // baseline: lower convex hull of (s·E, y) over the start of the sweep up to the peak
        QVector<int> idx;
        for (int j = s0; j <= k; ++j)
            if (std::isfinite(y[j]) && std::isfinite(e[j])) idx << j;
        std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) { return s * e[a] < s * e[b]; });
        QVector<int> hull;
        for (int j : idx) {
            while (hull.size() >= 2) {
                const int a = hull[hull.size() - 2], b = hull.last();
                const double cr = (s * e[b] - s * e[a]) * (y[j] - y[a]) - (y[b] - y[a]) * (s * e[j] - s * e[a]);
                if (cr <= 0) hull.removeLast();
                else break;
            }
            hull << j;
        }
        CvPeak p;
        p.anodic = sw.anodic;
        p.prominence = prom;
        int ea = -1;   // the hull edge (hull[ea], hull[ea+1]) closest to level, left of the edge into the peak
        for (int q = 0; q + 2 < hull.size(); ++q) {
            const double dx = s * (e[hull[q + 1]] - e[hull[q]]);
            if (!(dx > 0)) continue;
            const double sl = std::abs((y[hull[q + 1]] - y[hull[q]]) / dx);
            if (ea < 0 || sl < std::abs((y[hull[ea + 1]] - y[hull[ea]]) / (s * (e[hull[ea + 1]] - e[hull[ea]])))) ea = q;
        }
        if (ea >= 0) {
            const int a = hull[ea], b = hull[ea + 1];
            p.baseB = (ism[b] - ism[a]) / (e[b] - e[a]);
            p.baseA = ism[a] - p.baseB * e[a];
            p.eBase0 = std::min(e[a], e[b]), p.eBase1 = std::max(e[a], e[b]);
        } else {   // the current rises from the start of the sweep into the peak: a level line under it, at zero
                   // current when the sweep starts in the other direction's current (a decaying tail after the vertex)
            int kl = s0;
            for (int j = s0; j <= k; ++j)
                if (std::isfinite(y[j]) && y[j] < y[kl]) kl = j;
            p.baseA = y[kl] > 0 ? ism[kl] : 0.0, p.baseB = 0;
            p.eBase0 = p.eBase1 = e[kl];
            p.flatBaseline = true;
        }
        auto base = [&](int j) { return s * (p.baseA + p.baseB * e[j]); };
        const double ipk = y[k] - base(k);
        if (!(ipk > 0)) continue;
        // wide: half its height held over several points (not a spike)
        int wide = 1;
        for (int j = k - 1; j >= 0 && std::isfinite(y[j]) && y[j] - base(j) > ipk / 2; --j) ++wide;
        for (int j = k + 1; j < n && std::isfinite(y[j]) && y[j] - base(j) > ipk / 2; ++j) ++wide;
        if (wide < std::max(5, n / 200)) continue;
        // the peak itself: a parabola through the raw currents around the smoothed maximum (smoothing flattens it);
        // flagged points (a range switch's transient) left out
        const int kk0 = sw.first + k, h = std::max(2, w + 1);
        QVector<double> pe, pi;
        int inWin = 0, flags = 0;
        for (int j = std::max(sw.first, kk0 - h); j <= std::min(sw.last, kk0 + h); ++j) {
            ++inWin;
            if (c.overloadedAt(j)) {
                ++flags;
                if (!c.rangeSwitchAt(j)) p.overloaded = true;   // beyond the range it was on: not measured
                continue;
            }
            if (std::isfinite(c.i[j])) pe << c.v[j] - c.v[kk0], pi << c.i[j];
        }
        if (3 * flags > inWin) p.overloaded = true;   // switching back and forth at the top: no reading to trust
        double ePk = c.v[kk0], iPk = ism[k];
        if (pe.size() >= 5) {   // least squares i = a + b·x + c·x²
            double S[5] = {0, 0, 0, 0, 0}, T3[3] = {0, 0, 0};
            for (int j = 0; j < pe.size(); ++j) {
                double xp = 1;
                for (int q = 0; q < 5; ++q) S[q] += xp, xp *= pe[j];
                T3[0] += pi[j], T3[1] += pi[j] * pe[j], T3[2] += pi[j] * pe[j] * pe[j];
            }
            const double M[3][3] = {{S[0], S[1], S[2]}, {S[1], S[2], S[3]}, {S[2], S[3], S[4]}};
            auto det3 = [](const double q[3][3]) {
                return q[0][0] * (q[1][1] * q[2][2] - q[1][2] * q[2][1]) - q[0][1] * (q[1][0] * q[2][2] - q[1][2] * q[2][0]) +
                       q[0][2] * (q[1][0] * q[2][1] - q[1][1] * q[2][0]);
            };
            const double dm = det3(M);
            if (std::abs(dm) > 0) {
                double co[3];
                for (int q = 0; q < 3; ++q) {
                    double mm[3][3];
                    for (int r0 = 0; r0 < 3; ++r0)
                        for (int r1 = 0; r1 < 3; ++r1) mm[r0][r1] = r1 == q ? T3[r0] : M[r0][r1];
                    co[q] = det3(mm) / dm;
                }
                const double xv = co[2] != 0 ? -co[1] / (2 * co[2]) : kNaN;
                const double lim = std::abs(pe.last() - pe.first()) / 2;
                if (s * co[2] < 0 && std::isfinite(xv) && std::abs(xv) <= lim) {
                    ePk = c.v[kk0] + xv;
                    iPk = co[0] + co[1] * xv + co[2] * xv * xv;
                }
            }
        }
        p.ep = ePk;
        p.iRaw = iPk;
        p.ip = s * (iPk - (p.baseA + p.baseB * p.ep));
        if (!(p.ip > 0) || !(s * iPk > 0)) continue;   // a bump in the other direction's current is no peak of this sweep
        p.found = true;
        // at the current limit: on a fixed range, within 2 % of the largest current it was set to measure
        if (c.maxCurrent > 0 && std::abs(p.iRaw) >= 0.98 * c.maxCurrent) p.clipped = true;
        // autoranging: the reading at its ceiling on the range in use (about 1.09 × the range's full scale) without
        // the range moving up
        if (c.autoRange && kk0 < c.range.size() && c.range[kk0] >= 0 && !c.rangeSwitchAt(kk0)
            && std::abs(c.i[kk0]) >= 1.07 * gamryRangeFullScale(c.range[kk0]))
            p.clipped = true;
        // or a flat top: the raw current pinned at its extreme for five points or more
        {
            int pinned = 0;
            const double ext = s * iPk;
            for (int j = std::max(sw.first, kk0 - 3 * h); j <= std::min(sw.last, kk0 + 3 * h); ++j)
                if (std::isfinite(c.i[j]) && !c.overloadedAt(j)
                    && std::abs(s * c.i[j] - ext) <= 1e-9 * std::max(1e-12, std::abs(ext)) + 0.0005 * std::abs(ext))
                    ++pinned;
            if (pinned >= 5 && pinned >= (6 * h + 1) / 2) p.clipped = true;
        }
        out << p;
    }
    return out;
}

// the main peak of a sweep: the largest current in the sweep's direction
int mainPeak(const QVector<CvPeak> &ps) {
    int b = -1;
    for (int q = 0; q < ps.size(); ++q)
        if (b < 0 || (ps[q].anodic ? ps[q].iRaw > ps[b].iRaw : ps[q].iRaw < ps[b].iRaw)) b = q;
    return b;
}

// anodic and cathodic peaks into couples: the two main peaks together when the anodic lies above the cathodic; the
// rest largest first, each with the nearest unpaired partner on the right side (Epa >= Epc)
QVector<CvCouple> pairPeaks(const QVector<CvPeak> &pa, const QVector<CvPeak> &pc, int ma, int mc) {
    QVector<CvCouple> out;
    QVector<bool> usedA(pa.size(), false), usedC(pc.size(), false);
    if (ma >= 0 && mc >= 0 && pa[ma].ep >= pc[mc].ep) {
        out << CvCouple{ma, mc, false};
        usedA[ma] = usedC[mc] = true;
    }
    struct P { bool an; int k; double ip; };
    QVector<P> order;
    for (int q = 0; q < pa.size(); ++q) order << P{true, q, pa[q].ip};
    for (int q = 0; q < pc.size(); ++q) order << P{false, q, pc[q].ip};
    std::stable_sort(order.begin(), order.end(), [](const P &a, const P &b) { return a.ip > b.ip; });
    for (const P &x : order) {
        if (x.an ? usedA[x.k] : usedC[x.k]) continue;
        const double ex = x.an ? pa[x.k].ep : pc[x.k].ep;
        int best = -1;
        double d1 = INFINITY, d2 = INFINITY;
        const QVector<CvPeak> &other = x.an ? pc : pa;
        for (int q = 0; q < other.size(); ++q) {
            if (x.an ? usedC[q] : usedA[q]) continue;
            const double sep = x.an ? ex - other[q].ep : other[q].ep - ex;
            if (!(sep >= 0)) continue;
            if (sep < d1) d2 = d1, d1 = sep, best = q;
            else d2 = std::min(d2, sep);
        }
        if (best < 0) continue;
        const bool amb = std::isfinite(d2) && d2 < 1.5 * d1 + 0.02;
        if (x.an) out << CvCouple{x.k, best, amb}, usedA[x.k] = usedC[best] = true;
        else out << CvCouple{best, x.k, amb}, usedC[x.k] = usedA[best] = true;
    }
    return out;
}

// linear interpolation of i(E) over a sweep (sorted by E)
struct Interp {
    QVector<double> e, i;
    explicit Interp(const Curve &c, const CvSweep &sw) {
        QVector<QPair<double, double>> pts;
        for (int k = sw.first; k <= sw.last; ++k)
            if (std::isfinite(c.v[k]) && std::isfinite(c.i[k])) pts << qMakePair(c.v[k], c.i[k]);
        std::sort(pts.begin(), pts.end());
        for (const auto &q : pts) e << q.first, i << q.second;
    }
    double at(double x) const {   // NaN outside the sweep
        if (e.size() < 2 || !std::isfinite(x)) return kNaN;
        const double tol = 1e-9 * std::max(1.0, std::abs(e.last() - e.first()));   // the range's own ends (rounding)
        if (x < e.first() - tol || x > e.last() + tol) return kNaN;
        x = std::clamp(x, e.first(), e.last());
        const int k = int(std::upper_bound(e.begin(), e.end(), x) - e.begin());
        if (k <= 0) return i.first();
        if (k >= e.size()) return i.last();
        const double de = e[k] - e[k - 1];
        return de > 0 ? i[k - 1] + (i[k] - i[k - 1]) * (x - e[k - 1]) / de : i[k];
    }
};

QString fileTag(const Curve &c) {
    const QString n = QFileInfo(c.meta.path).fileName();
    return c.part.isEmpty() ? n : QStringLiteral("%1 (%2)").arg(n, c.part);
}
}  // namespace

double scanRateOf(const Curve &c) {
    if (c.scanRate > 0) return c.scanRate;
    QVector<double> rs;
    for (int k = 1; k < c.t.size(); ++k)
        if (c.t[k] > c.t[k - 1] && std::isfinite(c.v[k]) && std::isfinite(c.v[k - 1]))
            rs << std::abs((c.v[k] - c.v[k - 1]) / (c.t[k] - c.t[k - 1]));
    if (rs.isEmpty()) return kNaN;
    std::nth_element(rs.begin(), rs.begin() + rs.size() / 2, rs.end());
    return rs[rs.size() / 2] > 0 ? rs[rs.size() / 2] : kNaN;
}

namespace {
// a part of a curve, points a..b, cycles from 1, at this rate
Curve cvPart(const Curve &c, int a, int b, double rate) {
    const int n = int(c.v.size());
    Curve p;
    p.meta = c.meta;
    p.maxCurrent = c.maxCurrent;
    p.autoRange = c.autoRange;
    auto slice = [&](const auto &src, auto &dst) {
        if (src.size() == n) dst = src.mid(a, b - a + 1);
    };
    slice(c.t, p.t);
    slice(c.v, p.v);
    slice(c.i, p.i);
    slice(c.cycle, p.cycle);
    slice(c.range, p.range);
    slice(c.over, p.over);
    if (!p.cycle.isEmpty()) {
        const int c0 = *std::min_element(p.cycle.begin(), p.cycle.end());
        for (int &x : p.cycle) x -= c0 - 1;
    }
    p.scanRate = rate;
    p.part = QStringLiteral("%1 mV/s").arg(rate * 1e3, 0, 'g', 3);
    return p;
}
// a sweep's rate: the median point-to-point |dE/dt| inside it (the ends and any jump between rates left out)
double sweepRate(const Curve &c, const CvSweep &s) {
    const int len = s.last - s.first;
    const int a = s.first + std::max(1, len / 10), b = s.last - std::max(1, len / 10);
    QVector<double> r;
    for (int k = a + 1; k <= b; ++k)
        if (c.t[k] > c.t[k - 1] && std::isfinite(c.v[k]) && std::isfinite(c.v[k - 1]))
            r << std::abs((c.v[k] - c.v[k - 1]) / (c.t[k] - c.t[k - 1]));
    if (r.size() < 3) return kNaN;
    std::nth_element(r.begin(), r.begin() + r.size() / 2, r.end());
    return r[r.size() / 2];
}
}  // namespace

// the curve without its unreadable rows (a potential or current that is not a number: empty cells, text)
Curve readableRows(const Curve &c) {
    const int n = int(c.v.size());
    bool all = c.i.size() == n;
    for (int k = 0; k < n && all; ++k) all = std::isfinite(c.v[k]) && std::isfinite(c.i[k]);
    if (all) return c;
    Curve o = c;
    auto keep = [&](const auto &src, auto &dst) {
        if (src.size() != n) return;
        dst.clear();
        for (int k = 0; k < n; ++k)
            if (std::isfinite(c.v[k]) && k < c.i.size() && std::isfinite(c.i[k])) dst << src[k];
    };
    keep(c.t, o.t);
    keep(c.v, o.v);
    keep(c.i, o.i);
    keep(c.cycle, o.cycle);
    keep(c.range, o.range);
    keep(c.over, o.over);
    return o;
}

QVector<Curve> splitByRate(const Curve &c0) {
    const Curve c = readableRows(c0);
    const int n = int(c.v.size());
    if (n < 6 || c.t.size() != n || c.meta.experiment == QLatin1String("LSV")) return {c};
    // our own files: the rates in turn (SCANRATES) and each rate's cycles numbered on (CYCLES per rate): exact
    const QStringList listed = c.meta.settings.value(QStringLiteral("SCANRATES")).split(' ', Qt::SkipEmptyParts);
    const int perRate = int(c.meta.setting(QStringLiteral("CYCLES")));
    if (listed.size() > 1 && perRate > 0 && c.cycle.size() == n) {
        QVector<Curve> out;
        int a = 0;
        for (int r = 0; r < listed.size() && a < n; ++r) {
            const int lastCycle = (r + 1) * perRate;
            int b = a;
            while (b + 1 < n && c.cycle[b + 1] <= lastCycle) ++b;
            const double rate = listed[r].toDouble() * 1e-3;
            if (b > a && rate > 0) out << cvPart(c, a, b, rate);
            a = b + 1;
        }
        if (out.size() > 1) return out;
        if (out.size() == 1) return {c};
    }
    // other files: a new rate where the sweeps' rate changes by more than 3 % and stays changed (two sweeps or more)
    const QVector<CvSweep> sw = splitSweeps(c, 0, n - 1);
    struct G { int first; QVector<double> rates; };
    QVector<G> groups;
    for (const CvSweep &s : sw) {
        if (s.last - s.first < 8) continue;
        const double r = sweepRate(c, s);
        if (!(r > 0)) continue;
        if (groups.isEmpty() || std::abs(r / groups.last().rates.first() - 1) > 0.03) groups << G{s.first, {}};
        groups.last().rates << r;
    }
    for (int g = groups.size() - 1; g >= 0 && groups.size() > 1; --g)   // a lone sweep is not a rate of its own
        if (groups[g].rates.size() < 2) {
            if (g > 0) groups[g - 1].rates += groups[g].rates;
            else groups[1].first = groups[0].first, groups[1].rates = groups[0].rates + groups[1].rates;
            groups.removeAt(g);
        }
    if (groups.size() < 2) return {c};
    groups.first().first = 0;
    // with a cycle column, a rate starts with a new cycle: put the boundary there (the lowest point of a turn is
    // decided by noise and can fall either side)
    if (c.cycle.size() == n)
        for (int g = 1; g < groups.size(); ++g)
            for (int d = 0; d <= 5; ++d) {
                const int j = groups[g].first;
                if (j + d + 1 < n && c.cycle[j + d] != c.cycle[j + d + 1]) { groups[g].first = j + d; break; }
                if (j - d >= 0 && j - d + 1 < n && c.cycle[j - d] != c.cycle[j - d + 1]) { groups[g].first = j - d; break; }
            }
    QVector<Curve> out;
    for (int g = 0; g < groups.size(); ++g) {
        // the turning point between two rates ends the earlier part (it was measured at the earlier rate)
        const int a = g == 0 ? 0 : groups[g].first + 1, b = g + 1 < groups.size() ? groups[g + 1].first : n - 1;
        QVector<double> rs = groups[g].rates;
        std::sort(rs.begin(), rs.end());
        const double r = rs[rs.size() / 2];
        const double mag = std::pow(10.0, std::floor(std::log10(r)) - 2);   // three significant digits
        out << cvPart(c, a, b, std::round(r / mag) * mag);
    }
    return out;
}

QVector<CvSweep> splitSweeps(const Curve &c, int first, int last) {
    QVector<CvSweep> out;
    if (last - first < 2) return out;
    const double thr = std::max(0.002, 0.01 * spanOf(c, first, last));
    int start = first, ext = first, dir = 0;
    for (int k = first + 1; k <= last; ++k) {
        const double v = c.v[k];
        if (!std::isfinite(v)) continue;
        if (dir == 0) {
            if (std::abs(v - c.v[first]) > thr) dir = v > c.v[first] ? 1 : -1, ext = k;
            continue;
        }
        if ((dir > 0 && v > c.v[ext]) || (dir < 0 && v < c.v[ext])) {
            ext = k;
        } else if (std::abs(c.v[ext] - v) > thr) {
            out << CvSweep{start, ext, dir > 0};
            start = ext, dir = -dir, ext = k;
        }
    }
    if (dir != 0 && last > start) out << CvSweep{start, last, dir > 0};
    return out;
}

Result cyclicVoltammetry(const CvInput &in, CvDetail *detail) {
    Result r;
    CvDetail d;
    const int nc = int(in.curves.size());
    if (nc == 0) {
        r.findings << make(Finding::Stop, QStringLiteral("Open a cyclic voltammogram."));
        return r;
    }
    const bool multi = nc > 1;
    // which curve a finding is about: its scan rate first (several rates in one file: the rate alone)
    bool oneFile = true;
    for (const Curve &c : in.curves) oneFile = oneFile && c.meta.path == in.curves.front().meta.path;
    auto tag = [&](const Curve &c, const QString &t) {
        if (!multi) return t;
        const QString who = !c.part.isEmpty() ? (oneFile ? c.part : QStringLiteral("%1 (%2)").arg(c.part, QFileInfo(c.meta.path).fileName()))
                                              : fileTag(c);
        return who + QStringLiteral(": ") + t;
    };

    // ---- each curve: sweeps, complete cycles, peaks (the sweeps index the readable rows)
    QVector<Curve> rows;
    for (const Curve &c : in.curves) rows << readableRows(c);
    for (int f = 0; f < nc; ++f) {
        const Curve &c = rows[f];
        CvCurveDetail cd;
        cd.rate = f < in.rates.size() && in.rates[f] > 0 ? in.rates[f] : scanRateOf(c);
        for (const Finding &x : checkCurve(c)) r.findings << Finding{x.level, tag(c, x.text), x.advice};
        const int n = int(c.v.size());
        if (n < 20) {
            r.findings << make(Finding::Stop, tag(c, QStringLiteral("Too few points for a voltammogram.")));
            d.curves << cd;
            continue;
        }
        const QVector<CvSweep> all = splitSweeps(c, 0, n - 1);
        double vlo = INFINITY, vhi = -INFINITY;
        for (double v : c.v)
            if (std::isfinite(v)) vlo = std::min(vlo, v), vhi = std::max(vhi, v);
        const double span = vhi - vlo, tol = 0.03 * span;
        // a full sweep runs from one end of the potential range to the other (the final return to the initial
        // potential, short of the limit, is not one)
        auto full = [&](const CvSweep &s) {
            const double a = c.v[s.first], b = c.v[s.last];
            return std::min(a, b) <= vlo + tol && std::max(a, b) >= vhi - tol;
        };
        struct Cyc { int number; CvSweep an, ca; };
        QVector<Cyc> cycles;
        // the file's own cycles (Gamry's CURVEn, joined with a Cycle column): those holding a full sweep each way,
        // numbered as the file numbers them
        if (c.cycle.size() == n) {
            for (int a = 0; a < n;) {
                int b = a;
                while (b + 1 < n && c.cycle[b + 1] == c.cycle[a]) ++b;
                const CvSweep *an = nullptr, *ca = nullptr;
                const QVector<CvSweep> sw = splitSweeps(c, a, b);
                for (const CvSweep &s : sw)
                    if (full(s)) (s.anodic ? an : ca) = &s;
                if (an && ca) cycles << Cyc{c.cycle[a], *an, *ca};
                a = b + 1;
            }
        }
        // otherwise consecutive pairs of full sweeps (numbered by the cycle column where there is one)
        if (cycles.isEmpty())
            for (int j = 0; j + 1 < all.size();) {
                if (full(all[j]) && full(all[j + 1])) {
                    const CvSweep &x = all[j], &y = all[j + 1];
                    const int num = c.cycle.size() == n ? c.cycle[x.last] : int(cycles.size()) + 1;
                    cycles << Cyc{num, x.anodic ? x : y, x.anodic ? y : x};
                    j += 2;
                } else {
                    ++j;
                }
            }
        cd.cycles = int(cycles.size());
        for (const Cyc &cy : cycles) {
            const QVector<CvPeak> pa = findPeaks(c, cy.an), pc = findPeaks(c, cy.ca);
            const int ma = mainPeak(pa), mc = mainPeak(pc);
            // settled or not: whether the voltammogram repeats, so the measured current at the peak (the baseline
            // under it is extrapolated from a few points and moves more from cycle to cycle than the data do)
            cd.cycleIpa << (ma >= 0 ? pa[ma].iRaw : kNaN);   // signed: a reversal is a change, not agreement
            cd.cycleIpc << (mc >= 0 ? pc[mc].iRaw : kNaN);
        }
        CvSweep useA{-1, -1, true}, useC{-1, -1, false};
        if (!cycles.isEmpty()) {
            cd.cycle = cycles.last().number;
            useA = cycles.last().an, useC = cycles.last().ca;
            cd.sweeps = useA.first < useC.first ? QVector<CvSweep>{useA, useC} : QVector<CvSweep>{useC, useA};
        } else {
            for (const CvSweep &s : all)
                if (full(s)) (s.anodic ? useA : useC) = s;
            if (useA.first < 0 && useC.first < 0) {
                r.findings << make(Finding::Stop, tag(c, QStringLiteral("No complete sweep: the potential turns back before "
                                                                       "covering its range.")));
                d.curves << cd;
                continue;
            }
            for (const CvSweep &s : {useA, useC})
                if (s.first >= 0) cd.sweeps << s;
            std::sort(cd.sweeps.begin(), cd.sweeps.end(), [](const CvSweep &a, const CvSweep &b) { return a.first < b.first; });
            r.findings << make(Finding::Note, tag(c, QStringLiteral("No complete cycle: the peaks are read from single sweeps.")));
        }
        if (useA.first >= 0) cd.peaksA = findPeaks(c, useA);
        if (useC.first >= 0) cd.peaksC = findPeaks(c, useC);
        auto byE = [](const CvPeak &a, const CvPeak &b) { return a.ep < b.ep; };
        std::sort(cd.peaksA.begin(), cd.peaksA.end(), byE);
        std::sort(cd.peaksC.begin(), cd.peaksC.end(), byE);
        const int ma = mainPeak(cd.peaksA), mc = mainPeak(cd.peaksC);
        if (ma >= 0) cd.anodic = cd.peaksA[ma];
        if (mc >= 0) cd.cathodic = cd.peaksC[mc];
        cd.couples = pairPeaks(cd.peaksA, cd.peaksC, ma, mc);
        {
            auto list = [](const QVector<CvPeak> &ps) {
                QStringList t;
                for (const CvPeak &p : ps) t << QString::number(p.ep, 'f', 3);
                return t.join(QStringLiteral(", "));
            };
            if (cd.peaksA.size() > 1 || cd.peaksC.size() > 1)
                r.findings << make(Finding::Note,
                                   tag(c, QStringLiteral("Several peaks: anodic at %1 V, cathodic at %2 V. The largest in each "
                                                         "sweep is reported as the anodic and cathodic peak.")
                                              .arg(cd.peaksA.isEmpty() ? QStringLiteral("—") : list(cd.peaksA),
                                                   cd.peaksC.isEmpty() ? QStringLiteral("—") : list(cd.peaksC))));
            if (ma >= 0 && mc >= 0 && cd.peaksA[ma].ep < cd.peaksC[mc].ep)
                r.findings << make(Finding::Warning,
                                   tag(c, QStringLiteral("The largest anodic peak (%1 V) lies below the largest cathodic peak (%2 V): "
                                                         "they belong to different redox couples, so no peak separation is "
                                                         "given for them.")
                                              .arg(cd.peaksA[ma].ep, 0, 'f', 3).arg(cd.peaksC[mc].ep, 0, 'f', 3)),
                                   QStringLiteral("Look at the plot: pick the couple that matters and read it from the couples "
                                                  "listed, or narrow the potential range to one couple."));
            bool amb = false;
            for (const CvCouple &k : cd.couples) {
                amb = amb || k.ambiguous;
                const double sep = cd.peaksA[k.a].ep - cd.peaksC[k.c].ep;
                if (sep > 0.5)
                    r.findings << make(Finding::Warning,
                                       tag(c, QStringLiteral("The peaks at %1 V (anodic) and %2 V (cathodic) are %3 mV apart: wide for "
                                                             "one couple, they may be different processes.")
                                                  .arg(cd.peaksA[k.a].ep, 0, 'f', 3).arg(cd.peaksC[k.c].ep, 0, 'f', 3)
                                                  .arg(sep * 1e3, 0, 'f', 0)),
                                       QStringLiteral("Check on the plot that they are one couple before reporting the separation."));
            }
            if (amb)
                r.findings << make(Finding::Warning,
                                   tag(c, QStringLiteral("The peaks pair into couples in more than one way: the couples are paired "
                                                         "by nearest potential, which may not be the chemistry.")),
                                   QStringLiteral("Check each couple on the plot before reporting its separation."));
        }
        // settled from cycle to cycle?
        if (cd.cycles >= 2) {
            auto change = [&](const QVector<double> &v) {
                const double a = v[v.size() - 2], b = v.last();
                return std::isfinite(a) && std::isfinite(b) && a != 0 ? std::abs(b - a) / std::abs(a) : 0.0;
            };
            const double ch = std::max(change(cd.cycleIpa), change(cd.cycleIpc));
            if (ch > 0.05)
                r.findings << make(Finding::Warning,
                                   tag(c, QStringLiteral("The peak current changes by %1 % between the last two cycles: the "
                                                         "electrode has not settled.").arg(std::round(ch * 100))),
                                   QStringLiteral("Run more cycles, until two in a row agree within a few per cent, and use the last."));
            else
                r.findings << make(Finding::Note, tag(c, QStringLiteral("Cycle %1 used (numbered as in the file), the last of %2 "
                                                                       "complete cycles; the last two agree within 5 %.")
                                                             .arg(cd.cycle).arg(cd.cycles)));
        } else if (cd.cycles == 1) {
            r.findings << make(Finding::Note, tag(c, QStringLiteral("One complete cycle (cycle %1 as the file numbers it): whether "
                                                                   "the electrode has settled cannot be checked.").arg(cd.cycle)),
                               QStringLiteral("The first cycle often differs (surface films, wetting); run three or more."));
        }
        // one of several rates overloaded at a peak: the whole rate is left out (both peaks, the capacitive share, the
        // rate coverage); the others carry the result
        const bool badA = cd.anodic.found && (cd.anodic.overloaded || cd.anodic.clipped);
        const bool badC = cd.cathodic.found && (cd.cathodic.overloaded || cd.cathodic.clipped);
        if (multi && (badA || badC)) {
            r.findings << make(Finding::Warning,
                               tag(c, QStringLiteral("The current is %1 at the %2 peak: this scan rate is left out of the results.")
                                          .arg((badA ? cd.anodic.clipped : cd.cathodic.clipped) ? QStringLiteral("at the current limit")
                                                                                                : QStringLiteral("overloaded"),
                                               badA && badC ? QStringLiteral("anodic and cathodic") : badA ? QStringLiteral("anodic") : QStringLiteral("cathodic"))),
                               QStringLiteral("For this rate, measure again with a higher current range (or a smaller electrode)."));
            cd.excluded = true;
            cd.anodic.found = cd.cathodic.found = false;
            cd.peaksA.clear(), cd.peaksC.clear(), cd.couples.clear();
            d.curves << cd;
            continue;
        }
        for (CvPeak *p : {&cd.anodic, &cd.cathodic}) {
            if (!p->found) continue;
            const QString which = p->anodic ? QStringLiteral("anodic") : QStringLiteral("cathodic");
            if (p->overloaded || p->clipped)
                r.findings << make(Finding::Stop,
                                   tag(c, QStringLiteral("The %1 peak is %2: its current is not measured.")
                                              .arg(which, p->clipped ? QStringLiteral("at the current limit") : QStringLiteral("overloaded"))),
                                   QStringLiteral("Measure again with a higher current range (or a smaller electrode)."));
            if (p->flatBaseline)
                r.findings << make(Finding::Warning,
                                   tag(c, QStringLiteral("Too little flat current before the %1 peak for a baseline: the peak "
                                                         "current is read over a level line and is approximate.").arg(which)),
                                   QStringLiteral("Start the sweep further from the peak."));
        }
        if (!cd.anodic.found && !cd.cathodic.found)
            r.findings << make(Finding::Note, tag(c, QStringLiteral("No peak: the current has no maximum that stands out from the "
                                                                   "curve (by 3 % of its current range) before the vertex.")));
        d.curves << cd;
    }

    // ---- scan rates
    QVector<int> order;   // the curves used (not left out), by scan rate
    bool ratesKnown = true;
    for (int f = 0; f < nc; ++f) {
        if (d.curves[f].excluded) continue;
        order << f;
        if (!(d.curves[f].rate > 0)) ratesKnown = false;
    }
    if (order.isEmpty()) {
        r.findings << make(Finding::Stop, QStringLiteral("Every scan rate is overloaded at a peak: nothing to report."),
                           QStringLiteral("Measure again with a higher current range (or a smaller electrode)."));
        if (detail) *detail = d;
        return r;
    }
    const int nu = int(order.size());   // curves used
    if (multi && !ratesKnown)
        r.findings << make(Finding::Stop, QStringLiteral("The scan rate of a voltammogram is unknown."),
                           QStringLiteral("Enter it in the table."));
    std::sort(order.begin(), order.end(), [&](int a, int b) { return d.curves[a].rate < d.curves[b].rate; });
    int distinct = 0;
    double vmin = INFINITY, vmax = 0;
    for (int f : order)
        if (d.curves[f].rate > 0) vmin = std::min(vmin, d.curves[f].rate), vmax = std::max(vmax, d.curves[f].rate);
    for (int j = 0; j < order.size(); ++j)
        if (d.curves[order[j]].rate > 0 && (j == 0 || std::abs(d.curves[order[j]].rate / d.curves[order[j - 1]].rate - 1) > 0.02))
            ++distinct;
    if (multi && ratesKnown && distinct < nu)
        r.findings << make(Finding::Warning, QStringLiteral("Two voltammograms have the same scan rate."),
                           QStringLiteral("Each file should be a different scan rate."));
    const bool rateSeries = multi && ratesKnown && distinct >= 3 && vmax / vmin >= 4;
    if (multi && ratesKnown && !rateSeries)
        r.findings << make(Finding::Note, QStringLiteral("The b-value and the capacitive share need at least three scan rates "
                                                         "spanning a factor of four or more."));

    // ---- b-value: log ip against log v
    auto bfit = [&](bool anodic, double *b, double *bErr, double *loga) {
        QVector<double> x, y;
        for (const CvCurveDetail &cd : d.curves) {
            const CvPeak &p = anodic ? cd.anodic : cd.cathodic;
            if (p.found && cd.rate > 0) x << std::log10(cd.rate), y << std::log10(p.ip);
        }
        // the rates that have this peak must themselves span the range (a rate without the peak does not count)
        QVector<double> xs = x;
        std::sort(xs.begin(), xs.end());
        int dx = xs.isEmpty() ? 0 : 1;
        for (int j = 1; j < xs.size(); ++j)
            if (xs[j] - xs[j - 1] > std::log10(1.02)) ++dx;
        if (dx < 3 || xs.last() - xs.first() < std::log10(4.0)) {
            if (!x.isEmpty())
                r.findings << make(Finding::Note, QStringLiteral("No b for the %1 peak: it is found at too few scan rates (three or "
                                                                 "more spanning a factor of four are needed).")
                                                      .arg(anodic ? QStringLiteral("anodic") : QStringLiteral("cathodic")));
            return;
        }
        const Fit1 l = line(x, y);
        *b = l.slope, *bErr = l.slopeErr, *loga = l.intercept;
        const QString which = anodic ? QStringLiteral("anodic") : QStringLiteral("cathodic");
        if (l.r2 < 0.98)
            r.findings << make(Finding::Warning,
                               QStringLiteral("log ip is not a straight line in log v for the %1 peak (r² = %2): b changes "
                                              "across the scan rates.").arg(which).arg(l.r2, 0, 'f', 3),
                               QStringLiteral("Report b over the range where it is straight, or report it with this caveat."));
        if (l.slope > 1.1 || l.slope < 0.4)
            r.findings << make(Finding::Warning,
                               QStringLiteral("b = %1 for the %2 peak lies outside 0.5–1, the range that has a meaning: the "
                                              "peak currents are distorted (iR drop, baseline, overlapping peaks).")
                                   .arg(l.slope, 0, 'f', 2).arg(which));
    };
    if (rateSeries) {
        bfit(true, &d.bA, &d.bAErr, &d.logaA);
        bfit(false, &d.bC, &d.bCErr, &d.logaC);
        const double b = std::isfinite(d.bA) ? d.bA : d.bC;
        if (std::isfinite(b))
            r.findings << make(Finding::Note,
                               b <= 0.6   ? QStringLiteral("b near 0.5: the peak current is limited by diffusion.")
                               : b >= 0.9 ? QStringLiteral("b near 1: surface-controlled (capacitive or pseudocapacitive) charge storage.")
                                          : QStringLiteral("b between 0.6 and 0.9: diffusion and surface processes both contribute."),
                               QStringLiteral("b is an apparent value: iR drop and slow kinetics lower it at high scan rates."));
    }

    // ---- iR drop
    double worst = 0;
    for (const CvCurveDetail &cd : d.curves)
        for (const CvPeak *p : {&cd.anodic, &cd.cathodic})
            if (p->found && in.ruOhm > 0) worst = std::max(worst, std::abs(p->iRaw) * in.ruOhm);
    if (in.ruOhm > 0) {
        if (worst > 0.010)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The cell resistance shifts the peaks by up to %1 mV (peak current × %2 Ω).")
                                   .arg(worst * 1e3, 0, 'f', 0).arg(in.ruOhm, 0, 'g', 3),
                               QStringLiteral("Peak separations and b-values are distorted: use iR compensation, a smaller "
                                              "electrode or slower scans."));
        else
            r.findings << make(Finding::Note, QStringLiteral("The cell resistance shifts the peaks by at most %1 mV.").arg(worst * 1e3, 0, 'f', 1));
    } else if (multi && ratesKnown) {
        const CvCurveDetail &lo = d.curves[order.first()], &hi = d.curves[order.last()];
        if (lo.anodic.found && lo.cathodic.found && hi.anodic.found && hi.cathodic.found) {
            const double s0 = lo.anodic.ep - lo.cathodic.ep, s1 = hi.anodic.ep - hi.cathodic.ep;
            if (s0 > 0 && s1 > 1.5 * s0)
                r.findings << make(Finding::Note,
                                   QStringLiteral("The peak separation grows from %1 to %2 mV with scan rate: slow kinetics or iR "
                                                  "drop.").arg(s0 * 1e3, 0, 'f', 0).arg(s1 * 1e3, 0, 'f', 0),
                                   QStringLiteral("Enter the cell resistance (high-frequency intercept of an impedance spectrum) "
                                                  "to tell them apart."));
        }
    }

    // ---- Dunn: i(E) = k1·v + k2·v^½ over the anodic sweeps
    d.capShare = QVector<double>(nc, kNaN);
    if (rateSeries) {
        QVector<Interp> ip;   // per used curve (order)
        double lo = -INFINITY, hi = INFINITY, minSpan = INFINITY;
        for (int f : order) {
            const CvCurveDetail &cd = d.curves[f];
            const CvSweep *s = nullptr;
            for (const CvSweep &x : cd.sweeps)
                if (x.anodic) s = &x;
            if (!s) break;
            ip << Interp(rows[f], *s);
            if (ip.last().e.size() < 2) break;
            lo = std::max(lo, ip.last().e.first());
            hi = std::min(hi, ip.last().e.last());
            minSpan = std::min(minSpan, ip.last().e.last() - ip.last().e.first());
        }
        if (ip.size() == nu && hi - lo >= 0.5 * minSpan) {
            const int m = 101;
            int bad = 0;
            QVector<double> sumCap(nu, 0), sumAll(nu, 0);
            for (int g = 0; g < m; ++g) {
                const double e = lo + (hi - lo) * g / (m - 1);
                QVector<double> x, y, cur;
                bool ok = true;
                for (int u = 0; u < nu; ++u) {
                    const double i = ip[u].at(e), v = d.curves[order[u]].rate;
                    if (!std::isfinite(i)) ok = false;
                    x << std::sqrt(v), y << i / std::sqrt(v), cur << i;
                }
                if (!ok) continue;   // a potential not covered by every sweep
                const Fit1 l = line(x, y);
                d.dunnE << e, d.dunnK1 << l.slope, d.dunnK2 << l.intercept;
                double mean = 0;
                for (double i : cur) mean += i;
                if (l.slope * mean < 0 || l.intercept * mean < 0) ++bad;
                for (int u = 0; u < nu; ++u) {
                    sumCap[u] += std::abs(l.slope * d.curves[order[u]].rate);
                    sumAll[u] += std::abs(cur[u]);
                }
            }
            for (int u = 0; u < nu; ++u)
                d.capShare[order[u]] = sumAll[u] > 0 && std::isfinite(sumCap[u]) ? std::min(1.0, sumCap[u] / sumAll[u]) : kNaN;
            if (bad > 0.2 * m)
                r.findings << make(Finding::Warning,
                                   QStringLiteral("At %1 % of the potentials the current does not split into a positive k₁·v and "
                                                  "k₂·√v: the capacitive shares are unreliable.").arg(std::round(100.0 * bad / m)),
                                   QStringLiteral("Common causes: iR drop at the fast scans, a mechanism that changes with scan "
                                                  "rate, unsettled cycles."));
            r.findings << make(Finding::Note, QStringLiteral("Capacitive share from the anodic sweeps between %1 and %2 V, assuming "
                                                             "the current is k₁·v + k₂·√v at every potential (Dunn).")
                                                  .arg(lo, 0, 'f', 2).arg(hi, 0, 'f', 2));
        } else {
            r.findings << make(Finding::Note, QStringLiteral("The anodic sweeps share too small a potential range for the "
                                                             "capacitive share."));
        }
    }

    // ---- Randles–Ševčík
    const double area = in.areaCm2 > 0 ? in.areaCm2 : in.curves.first().meta.areaCm2;
    if (in.electrons > 0 && in.concMolL > 0) {
        if (!(area > 0)) {
            r.findings << make(Finding::Warning, QStringLiteral("Randles–Ševčík needs the electrode area."));
        } else if (!(multi && ratesKnown && distinct >= 2)) {
            r.findings << make(Finding::Warning, QStringLiteral("Randles–Ševčík needs voltammograms at two or more scan rates."));
        } else {
            const double T = in.tempC + 273.15, n = in.electrons, C = in.concMolL * 1e-3;
            const double k = 0.4463 * n * kFaraday * area * C * std::sqrt(n * kFaraday / (kGas * T));
            auto rs = [&](bool anodic, double *D, double *DErr) {
                const double b = anodic ? d.bA : d.bC;
                const QString which = anodic ? QStringLiteral("anodic") : QStringLiteral("cathodic");
                if (std::isfinite(b) && std::abs(b - 0.5) > 0.1) {
                    r.findings << make(Finding::Warning,
                                       QStringLiteral("No diffusion coefficient from the %1 peak: b = %2, not 0.5, so the peak "
                                                      "current is not diffusion-limited and Randles–Ševčík does not apply.")
                                           .arg(which).arg(b, 0, 'f', 2));
                    return;
                }
                QVector<double> x, y;
                for (const CvCurveDetail &cd : d.curves) {
                    const CvPeak &p = anodic ? cd.anodic : cd.cathodic;
                    if (p.found) x << std::sqrt(cd.rate), y << p.ip;
                }
                {   // two different rates or more that have this peak
                    double xmin = INFINITY, xmax = 0;
                    for (double q : x) xmin = std::min(xmin, q), xmax = std::max(xmax, q);
                    if (x.size() < 2 || !(xmax > 1.01 * xmin)) return;
                }
                const Fit1 l = line(x, y);
                if (!(l.slope > 0)) return;
                *D = std::pow(l.slope / k, 2);
                *DErr = std::isfinite(l.slopeErr) ? 2 * *D * l.slopeErr / l.slope : kNaN;
                if (!std::isfinite(b))
                    r.findings << make(Finding::Warning,
                                       QStringLiteral("Diffusion control of the %1 peak is not confirmed (b needs three scan rates).").arg(which));
            };
            rs(true, &d.dA, &d.dAErr);
            rs(false, &d.dC, &d.dCErr);
            const CvCurveDetail &lo = d.curves[order.first()];
            if (lo.anodic.found && lo.cathodic.found) {
                const double sep = (lo.anodic.ep - lo.cathodic.ep) * 1e3, rev = 59.2 / n * T / 298.15;
                if (sep > 1.5 * rev)
                    r.findings << make(Finding::Warning,
                                       QStringLiteral("Peak separation %1 mV against %2 mV for a reversible couple: the reversible "
                                                      "Randles–Ševčík equation gives only an estimate of D.")
                                           .arg(sep, 0, 'f', 0).arg(rev, 0, 'f', 0),
                                       QStringLiteral("For a quasi-reversible or irreversible couple fit the whole voltammogram instead."));
            }
            r.findings << make(Finding::Note, QStringLiteral("D from ip = 0.4463·nFAC·(nFvD/RT)^½ with n = %1, C = %2 mol/L, A = %3 cm², "
                                                             "%4 °C. For an insertion electrode C and A are not well defined: "
                                                             "compare D only between like electrodes.")
                                                  .arg(in.electrons).arg(in.concMolL).arg(area).arg(in.tempC));
        }
    }

    // ---- values: the most telling first
    QVector<Quantity> first, rest;
    if (std::isfinite(d.bA)) first << Quantity{QStringLiteral("b (anodic peak)"), QString(), d.bA, d.bAErr};
    if (std::isfinite(d.bC)) (first.isEmpty() ? first : rest) << Quantity{QStringLiteral("b (cathodic peak)"), QString(), d.bC, d.bCErr};
    const CvCurveDetail &slow = d.curves[order.first()];
    const QString at = multi ? QStringLiteral(" at %1 mV/s").arg(slow.rate * 1e3, 0, 'g', 3) : QString();
    QVector<Quantity> peaks;
    if (slow.anodic.found)
        peaks << Quantity{QStringLiteral("Anodic peak potential") + at, QStringLiteral("V"), slow.anodic.ep, 0}
              << Quantity{QStringLiteral("Anodic peak current") + at, QStringLiteral("mA"), slow.anodic.ip * 1e3, 0};
    if (slow.cathodic.found)
        peaks << Quantity{QStringLiteral("Cathodic peak potential") + at, QStringLiteral("V"), slow.cathodic.ep, 0}
              << Quantity{QStringLiteral("Cathodic peak current") + at, QStringLiteral("mA"), slow.cathodic.ip * 1e3, 0};
    // couples (Epa >= Epc by construction: never a negative separation); one couple of the two main peaks keeps the
    // plain names
    QVector<CvCouple> good;
    for (const CvCouple &k : slow.couples) {
        const CvPeak &a = slow.peaksA[k.a], &b = slow.peaksC[k.c];
        if (!(a.overloaded || a.clipped || b.overloaded || b.clipped)) good << k;
    }
    const bool plain = good.size() == 1 && slow.anodic.found && slow.cathodic.found
                       && slow.peaksA[good[0].a].ep == slow.anodic.ep && slow.peaksC[good[0].c].ep == slow.cathodic.ep;
    for (int q = 0; q < good.size(); ++q) {
        const CvPeak &a = slow.peaksA[good[q].a], &b = slow.peaksC[good[q].c];
        const QString pre = plain ? QString() : QStringLiteral("Couple %1: ").arg(q + 1);
        auto cap = [&](const QString &t) { return plain ? t : t.left(1).toLower() + t.mid(1); };
        if (!plain)
            peaks << Quantity{pre + QStringLiteral("anodic peak potential") + at, QStringLiteral("V"), a.ep, 0}
                  << Quantity{pre + QStringLiteral("cathodic peak potential") + at, QStringLiteral("V"), b.ep, 0};
        peaks << Quantity{pre + cap(QStringLiteral("Peak separation")) + at, QStringLiteral("mV"), (a.ep - b.ep) * 1e3, 0}
              << Quantity{pre + cap(QStringLiteral("Midpoint potential E½")) + at, QStringLiteral("V"), (a.ep + b.ep) / 2, 0}
              << Quantity{pre + cap(QStringLiteral("Peak current ratio ipa/ipc")) + at, QString(), a.ip / b.ip, 0};
    }
    if (slow.anodic.found && area > 0)
        peaks << Quantity{QStringLiteral("Anodic peak current density") + at, QStringLiteral("mA/cm²"), slow.anodic.ip * 1e3 / area, 0};
    QVector<Quantity> shares;
    for (int j : order)
        if (std::isfinite(d.capShare[j]))
            shares << Quantity{QStringLiteral("Capacitive share at %1 mV/s").arg(d.curves[j].rate * 1e3, 0, 'g', 3), QStringLiteral("%"),
                               std::round(d.capShare[j] * 1000) / 10, 0};
    QVector<Quantity> diff;
    if (std::isfinite(d.dA)) diff << Quantity{QStringLiteral("Diffusion coefficient (anodic peak)"), QStringLiteral("cm²/s"), d.dA, d.dAErr};
    if (std::isfinite(d.dC)) diff << Quantity{QStringLiteral("Diffusion coefficient (cathodic peak)"), QStringLiteral("cm²/s"), d.dC, d.dCErr};
    if (first.isEmpty()) {
        if (!peaks.isEmpty()) first << peaks.takeFirst();
        else if (!shares.isEmpty()) first << shares.takeFirst();
    }
    r.values = first + rest + diff + shares + peaks;
    // no peaks and every voltammogram a straight line through its points: a resistor (a dummy cell, a calibration
    // resistor); its resistance is the result, not a failure (12-19, the 2 kOhm cell)
    if (r.values.isEmpty()) {
        bool straight = !rows.isEmpty();
        double rSum = 0, rSq = 0;
        int nR = 0;
        for (const Curve &c : rows) {
            double sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0;
            int n = 0;
            for (int k = 0; k < c.v.size() && k < c.i.size(); ++k) {
                const double x = c.v[k], y = c.i[k];
                if (!std::isfinite(x) || !std::isfinite(y)) continue;
                sx += x, sy += y, sxx += x * x, sxy += x * y, syy += y * y;
                ++n;
            }
            if (n < 20) {
                straight = false;
                break;
            }
            const double vx = sxx - sx * sx / n, vy = syy - sy * sy / n, cxy = sxy - sx * sy / n;
            const double r2 = vx > 0 && vy > 0 ? cxy * cxy / (vx * vy) : 0;
            const double slope = vx > 0 ? cxy / vx : 0;   // A/V
            if (!(r2 > 0.9995) || !(slope > 0)) {
                straight = false;
                break;
            }
            rSum += 1 / slope, rSq += 1 / (slope * slope), ++nR;
        }
        if (straight && nR > 0) {
            const double mean = rSum / nR;
            const double sd = nR > 1 ? std::sqrt(std::max(0.0, (rSq - rSum * rSum / nR) / (nR - 1))) : 0;
            r.values << Quantity{QStringLiteral("Resistance (straight line)"), QStringLiteral("Ω"), mean, sd};
            r.findings.erase(std::remove_if(r.findings.begin(), r.findings.end(),
                                            [](const Finding &f) { return f.text.contains(QStringLiteral("No peak: ")); }),
                             r.findings.end());
            r.findings << make(Finding::Note,
                               QStringLiteral("The voltammogram is a straight line: the cell behaves as a resistor of %1 Ω "
                                              "(a dummy cell or resistor). No peaks are expected.").arg(mean, 0, 'g', 5));
        }
    }
    if (r.values.isEmpty())
        r.findings << make(Finding::Stop, QStringLiteral("No peak found in any voltammogram."),
                           QStringLiteral("A peak needs the current to fall again before the vertex: extend the potential range."));
    if (detail) *detail = d;
    return r;
}

}  // namespace echem
