#include "core/cv.h"

#include <QFileInfo>
#include <algorithm>
#include <cmath>
#include <functional>

namespace echem {
Curve readableRows(const Curve &c);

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
// The line under a sweep's first peak from i = a + b·E + c·exp(κ·E) up to the potential where the wave has a tenth of the
// peak's height. κ (F/RT for a reversible couple, less for a slow one) is not known: every κ counts by how well it
// fits, and its spread goes into the uncertainty of the peak current. start: the share of the sweep left out, where the
// double layer still charges through the cell resistance. False: too short, or the start is not of this form.
bool footLine(const Curve &c, const CvSweep &sw, int k, double ipk, double noise, const std::function<double(int)> &base, CvPeak *p, double start) {
    const double s = sw.anodic ? 1 : -1, ep = c.v[sw.first + k];
    const int n = sw.last - sw.first + 1;
    int to = k;
    while (to > 0 && !(s * c.i[sw.first + to] - base(to) < 0.10 * ipk)) --to;
    QVector<double> x, y;   // x: potential to the peak, positive before it; y in units of the peak
    for (int j = std::max(2, int(n * start)); j <= to; ++j)
        if (std::isfinite(c.i[sw.first + j]) && !c.overloadedAt(sw.first + j))
            x << s * (ep - c.v[sw.first + j]), y << s * c.i[sw.first + j] / ipk;
    const int m = int(x.size());
    if (m < 15 || x.first() - x.last() < 0.06) return false;
    // the scatter from point to point: that about a running median is too small, it follows the noise
    QVector<double> jump;
    for (int j = 1; j + 1 < m; ++j) jump << std::abs(y[j] - 0.5 * (y[j - 1] + y[j + 1])) / 1.2247;
    std::nth_element(jump.begin(), jump.begin() + jump.size() / 2, jump.end());
    noise = std::max(noise, 1.4826 * jump[jump.size() / 2] * ipk);
    struct Try { double rss, a, b, var; };
    QVector<Try> all;
    double best = INFINITY;
    for (double kap = 12; kap < 90; kap *= 1.12) {
        double M[3][4] = {}, I[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        for (int j = 0; j < m; ++j) {
            const double b[3] = {1, x[j], std::exp(-kap * (x[j] - x.last()))};
            for (int q = 0; q < 3; ++q) {
                for (int z = 0; z < 3; ++z) M[q][z] += b[q] * b[z];
                M[q][3] += b[q] * y[j];
            }
        }
        for (int q = 0; q < 3; ++q) {   // positive definite: no exchange of rows needed
            const double d = M[q][q];
            if (!(d > 1e-12)) return false;
            for (int z = 0; z < 4; ++z) M[q][z] /= d;
            for (int z = 0; z < 3; ++z) I[q][z] /= d;
            for (int r = 0; r < 3; ++r) {
                if (r == q) continue;
                const double w = M[r][q];
                for (int z = 0; z < 4; ++z) M[r][z] -= w * M[q][z];
                for (int z = 0; z < 3; ++z) I[r][z] -= w * I[q][z];
            }
        }
        if (M[2][3] < 0) {   // the wave adds to the current; none yet in the noise: the straight line alone
            double sx = 0, sy = 0, sxx = 0, sxy = 0;
            for (int j = 0; j < m; ++j) sx += x[j], sy += y[j], sxx += x[j] * x[j], sxy += x[j] * y[j];
            const double den = m * sxx - sx * sx;
            M[2][3] = 0, M[1][3] = (m * sxy - sx * sy) / den, M[0][3] = (sy - M[1][3] * sx) / m, I[0][0] = sxx / den;
        }
        double rss = 0;
        for (int j = 0; j < m; ++j) rss += std::pow(y[j] - M[0][3] - M[1][3] * x[j] - M[2][3] * std::exp(-kap * (x[j] - x.last())), 2);
        all << Try{rss, M[0][3], M[1][3], I[0][0]};
        best = std::min(best, rss);
    }
    if (all.isEmpty()) return false;
    const double s2 = std::max(best / (m - 4), 1e-8);   // at least 0.01 % of the peak: the form itself is no better
    if (std::sqrt(s2) > std::max(0.01, 1.5 * noise / ipk)) return false;
    double w = 0, a = 0, b = 0, aa = 0, var = 0;
    for (const Try &t : all) {
        const double g = std::exp(-(t.rss - best) / (2 * s2));
        w += g, a += g * t.a, b += g * t.b, aa += g * t.a * t.a, var += g * t.var * s2;
    }
    a /= w, b /= w;
    const double sd = std::sqrt(var / w + std::max(0.0, aa / w - a * a));   // of the line at the peak
    if (sd > 0.15) return false;
    // back to i = baseA + baseB·E
    p->baseB = -b * ipk;
    p->baseA = s * a * ipk - p->baseB * ep;
    p->eBase0 = std::min(c.v[sw.first], ep - s * x.last()), p->eBase1 = std::max(c.v[sw.first], ep - s * x.last());
    p->ipErr = std::hypot(sd, 0.01) * ipk;
    return true;
}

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
        double ipk = y[k] - base(k);
        if (!(ipk > 0)) continue;
        p.ipErr = (p.flatBaseline ? 0.15 : 0.07) * ipk;
        // the line and the foot of the wave fitted together: the flattest edge of a noisy or sloping start lies too low.
        // Again from the better line, which says more exactly where the foot ends.
        if (out.isEmpty() && ea >= 0) {
            const double first = ipk;
            bool fitted = false;
            double start = 0.03;
            for (int pass = 0; pass < 4; ++pass) {
                const double before = ipk;
                while (start < 0.3 && !footLine(c, sw, k, ipk, noise, base, &p, start)) start += 0.04;
                if (start >= 0.3) break;
                fitted = true;
                ipk = y[k] - base(k);
                if (!(ipk > 0) || std::abs(ipk - before) < 0.002 * before) break;
            }
            if (!(ipk > 0)) continue;
            if (!fitted) {   // how far another line, through the first half of the way to the peak, would move it
                double sw0 = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
                for (int j = s0; j <= s0 + (k - s0) / 2; ++j)
                    if (std::isfinite(y[j])) sw0 += 1, sx += e[j], sy += y[j], sxx += e[j] * e[j], sxy += e[j] * y[j];
                const double den = sw0 * sxx - sx * sx;
                if (den > 0) {
                    const double g = (sw0 * sxy - sx * sy) / den, other = y[k] - ((sy - g * sx) / sw0 + g * e[k]);
                    p.ipErr = std::max(p.ipErr, 0.7 * std::abs(other - first));
                }
            }
        }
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
        // how far noise shifts a flat top (the current near the top is a parabola),; and half a step
        p.epErr = std::hypot(0.5 * spanOf(c, sw.first, sw.last) / n, 0.050 * std::sqrt(noise / std::sqrt(double(std::max(1, int(pe.size())))) / ipk));
        p.iRaw = iPk;
        p.ip = s * (iPk - (p.baseA + p.baseB * p.ep));
        // the noise at the top; the background belongs to the potential at the interface, some 20 mV behind with a cell resistance
        p.ipErr = std::sqrt(p.ipErr * p.ipErr + std::pow(1.5 * noise, 2) / std::max(1, int(pe.size())) + std::pow(0.02 * p.baseB, 2));
        if (!(p.ip > 0)) continue;   // the background may be larger than the peak and of either sign
        p.at = kk0;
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

// the main peak of a sweep: the largest above its baseline
int mainPeak(const QVector<CvPeak> &ps) {
    int b = -1;
    for (int q = 0; q < ps.size(); ++q)
        if (b < 0 || ps[q].ip > ps[b].ip) b = q;
    return b;
}

// The current under a peak that follows another one: the earlier peak's current decays as K/√(t − t₀) (Cottrell; t₀ the
// time its half-wave potential was passed) and is still flowing. After a vertex the decay, the sloping background and
// the level of each direction (the charging current turns its sign) are fitted together to the two stretches on
// either side of the vertex that belong to no peak; for a second peak in one sweep the decay is laid under the
// current between the peaks. sw: consecutive sweeps, pk: their peaks (the first peak of the first sweep keeps its line).
struct Decay { double k, s0, wide = 1; };
struct UnderPeak {
    double a = 0, g = 0;       // a + g·E
    QVector<Decay> tails;
};
constexpr double kHalf = 0.0285, kTail = 1.24 * 0.0257 * 0.0257;   // V: Epa − E½; the second term of the decay (n = 1)
double decayAt(double x, double wide = 1) { return x > 0.02 ? (1 + kTail * wide * wide / (x * x)) / std::sqrt(x) : 0; }
// how much wider the front of a peak is than that of a reversible one (56.5 mV from half height, n = 1): slow kinetics
double frontWidth(const Curve &c, const CvSweep &sw, const CvPeak &p) {
    const double s = p.anodic ? 1 : -1;
    int k = p.at, below = 0;
    double sum = 0;
    for (; k >= sw.first && below < 3; --k)
        if (!c.overloadedAt(k) && s * (c.i[k] - p.baseA - p.baseB * c.v[k]) < 0.5 * p.ip) ++below, sum += c.v[k];
    return below < 3 ? 1.0 : std::clamp(std::abs(p.ep - sum / 3) / 0.0565, 1.0, 2.5);
}
void baselinesAfterPeaks(const Curve &c, const QVector<CvSweep> &sw, QVector<QVector<CvPeak>> &pk) {
    QVector<double> offset{0};
    for (int q = 1; q < sw.size(); ++q) offset << offset.last() + std::abs(c.v[sw[q - 1].last] - c.v[sw[q - 1].first]);
    auto path = [&](int q, double e) { return offset[q] + std::abs(e - c.v[sw[q].first]); };
    auto value = [](const UnderPeak &u, double e, double s) {
        double y = u.a + u.g * e;
        for (const Decay &t : u.tails) y += t.k * decayAt(s - t.s0, t.wide);
        return y;
    };
    QVector<UnderPeak> last(sw.size());
    for (int q = 0; q < sw.size(); ++q) {
        const double dir = sw[q].anodic ? 1 : -1;
        std::sort(pk[q].begin(), pk[q].end(), [](const CvPeak &a, const CvPeak &b) { return a.at < b.at; });
        for (int j = 0; j < pk[q].size(); ++j) {
            CvPeak &p = pk[q][j];
            UnderPeak u{p.baseA, p.baseB, {}};
            bool fitted = false, plain = false;
            double e0 = kNaN, underErr = 0;   // where the drawn baseline starts; A, of the baseline fitted
            if (j == 0 && q > 0 && !pk[q - 1].isEmpty()) {
                const CvPeak &f = pk[q - 1].last();
                const double ev = c.v[sw[q].first], gap = std::abs(ev - f.ep);
                const double skip = 0.03 * std::abs(c.v[sw[q].last] - ev);   // the double layer turning round
                const double wide = frontWidth(c, sw[q - 1], f), s0 = path(q - 1, f.ep) - kHalf * std::pow(wide, 1.25);
                const double keep = std::clamp(0.5 * gap, 0.05, 0.15);
                // on the way back a slow reaction ends sooner: only the stretch near the vertex still decays undisturbed
                const double keepBack = std::max(keep, std::min(gap - skip - 0.022, keep * wide));
                struct Pt { double b[4]; double i; };
                // the current past the earlier peak = offset (one for each direction) + slope·E + decay, fitted from `back` on
                struct Under { bool enough = false, ok = false; double x[4] = {}, at = 0, sd = 0, e0 = kNaN; };
                auto fit = [&](double back) {
                    Under o;
                    QVector<Pt> pts;
                    double reach = 0;
                    int nP = 0, nQ = 0;
                    for (int k = f.at; k <= sw[q].last; ++k) {
                        const bool before = k <= sw[q - 1].last;
                        if (!before && k <= sw[q].first) continue;
                        const double e = c.v[k];
                        if (c.overloadedAt(k) || std::abs(e - f.ep) < (before ? keep : back) || (e - f.ep) * (ev - f.ep) < 0) {
                            if (!before && !c.overloadedAt(k)) break;
                            continue;
                        }
                        if (!before && (std::abs(e - ev) < skip || std::abs(e - p.ep) < 0.12)) {
                            if (std::abs(e - ev) < skip) continue;
                            break;
                        }
                        pts << Pt{{before ? 1.0 : 0.0, before ? 0.0 : 1.0, e - ev, decayAt((before ? path(q - 1, e) : path(q, e)) - s0, wide)}, c.i[k]};
                        ++(before ? nP : nQ);
                        if (!before) reach = std::max(reach, std::abs(e - ev)), o.e0 = std::isfinite(o.e0) ? o.e0 : e;
                    }
                    if (!(nP >= 5 && nQ >= 5 && reach > skip + 0.02)) return o;
                    o.enough = true;
                    double A[4][8] = {};   // the normal equations and the unit matrix: solution and covariance
                    double rhs[4] = {};
                    for (const Pt &t : pts)
                        for (int a = 0; a < 4; ++a) {
                            for (int b = 0; b < 4; ++b) A[a][b] += t.b[a] * t.b[b];
                            rhs[a] += t.b[a] * t.i;
                        }
                    for (int a = 0; a < 4; ++a) A[a][4 + a] = 1;
                    for (int a = 0; a < 4; ++a) {
                        int best = a;
                        for (int b = a + 1; b < 4; ++b)
                            if (std::abs(A[b][a]) > std::abs(A[best][a])) best = b;
                        if (!(std::abs(A[best][a]) > 1e-12)) return o;
                        if (best != a) std::swap(A[best], A[a]);
                        const double d = A[a][a];
                        for (int z = 0; z < 8; ++z) A[a][z] /= d;
                        for (int b = 0; b < 4; ++b) {
                            if (b == a) continue;
                            const double w = A[b][a];
                            for (int z = 0; z < 8; ++z) A[b][z] -= w * A[a][z];
                        }
                    }
                    for (int a = 0; a < 4; ++a)
                        for (int b = 0; b < 4; ++b) o.x[a] += A[a][4 + b] * rhs[b];
                    double ss = 0, v = 0;
                    for (const Pt &t : pts) ss += std::pow(t.i - o.x[0] * t.b[0] - o.x[1] * t.b[1] - o.x[2] * t.b[2] - o.x[3] * t.b[3], 2);
                    const double g[4] = {0, 1, p.ep - ev, decayAt(path(q, p.ep) - s0, wide)};
                    for (int a = 0; a < 4; ++a) {
                        o.at += g[a] * o.x[a];
                        for (int b = 0; b < 4; ++b) v += g[a] * A[a][4 + b] * g[b];
                    }
                    o.sd = std::sqrt(std::max(0.0, v) * ss / std::max<double>(1, pts.size() - 4));
                    // the decay a peak of this height leaves is 0.20·ip/√(E in V) (n = 1); far from it the earlier peak is
                    // not one of a dissolved species: the plain baseline stays
                    const double part = o.x[3] * (sw[q - 1].anodic ? 1 : -1) / (0.203 * f.ip);
                    o.ok = part > 0.4 && part < 1.8;
                    return o;
                };
                const Under late = fit(keepBack), early = keepBack > keep ? fit(keep) : late;
                const Under &use = late.ok && (!early.ok || late.sd < 0.03 * f.ip || (wide > 1.25 && late.sd < 0.1 * f.ip)) ? late : early;
                fitted = use.ok;
                plain = use.enough && !use.ok;
                if (fitted) {
                    u = UnderPeak{use.x[1] - use.x[2] * ev, use.x[2], {}};
                    if (use.x[3] != 0) u.tails << Decay{use.x[3], s0, wide};
                    e0 = use.e0;
                    underErr = late.ok && early.ok ? std::hypot(use.sd, (wide > 1.25 ? 0.7 : 0.5) * (late.at - early.at)) : use.sd;
                }
                if (!fitted && !plain) p.flatBaseline = true;
            } else if (j > 0) {
                const CvPeak &f = pk[q][j - 1];
                const double gap = std::abs(p.ep - f.ep), s0 = path(q, f.ep) - kHalf;
                if (gap > 0.12) {
                    u = last[q];
                    double k0 = INFINITY;
                    const int w = std::max(1, (p.at - f.at) / 40);
                    for (int k = f.at; k <= p.at; ++k) {
                        const double e = c.v[k];
                        if (std::abs(e - f.ep) < 0.4 * gap || std::abs(e - p.ep) < 0.03) continue;
                        double s = 0;
                        int m = 0;
                        for (int z = std::max(f.at, k - w); z <= std::min(p.at, k + w); ++z)
                            if (!c.overloadedAt(z)) s += c.i[z] - value(u, c.v[z], path(q, c.v[z])), ++m;
                        if (m > 0) k0 = std::min(k0, dir * s / m / decayAt(path(q, e) - s0));
                    }
                    fitted = std::isfinite(k0);
                    if (fitted && k0 > 0) u.tails << Decay{dir * k0, s0};
                    e0 = f.ep + 0.4 * (p.ep - f.ep);
                }
                if (!fitted) p.flatBaseline = true;
            }
            if (fitted) {
                const double under = value(u, p.ep, path(q, p.ep)), ip = dir * (p.iRaw - under);
                if (ip > 0) {
                    p.ip = ip;
                    p.ipErr = std::sqrt(std::pow(0.03 * ip, 2) + underErr * underErr + std::pow(0.04 * u.g, 2));   // the slope: with a cell resistance the interface lags on both sweeps
                    p.flatBaseline = false;
                    p.eBase0 = std::min(e0, p.ep), p.eBase1 = std::max(e0, p.ep);
                    p.baseE.clear(), p.baseI.clear();
                    for (int z = 0; z <= 30; ++z) {
                        const double e = e0 + (p.ep - e0) * z / 30;
                        p.baseE << e, p.baseI << value(u, e, path(q, e));
                    }
                    p.baseB = (p.baseI[30] - p.baseI[29]) / (p.baseE[30] - p.baseE[29]);
                    p.baseA = under - p.baseB * p.ep;
                }
            }
            last[q] = u;
        }
    }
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

// How much lower than a reversible peak a slower couple's peak is, from its separation n·ΔEp (mV, 25 °C): calculated
// by us from the diffusion problem with Butler–Volmer kinetics (α = 0.5, turned 0.45 V past E½; tests/cvsim.h).
// forward: the sweep that converts the form in solution, whichever direction that is.
double heightRatio(double x, bool forward) {
    static const double dep[] = {57.5, 61, 64, 70.5, 82.5, 104.5, 142, 216.5, 284.5, 378.5, 450.5, 545};
    static const double fwd[] = {1, .9904, .9836, .9687, .9429, .9043, .8589, .8125, .7957, .7878, .7862, .7856};
    static const double back[] = {1, .9911, .9847, .9705, .9452, .9044, .8491, .7710, .7205, .6650, .6270, .5784};
    const double *y = forward ? fwd : back;
    if (!(x > dep[0])) return 1;
    for (int k = 1; k < 12; ++k)
        if (x <= dep[k]) return y[k - 1] + (y[k] - y[k - 1]) * (x - dep[k - 1]) / (dep[k] - dep[k - 1]);
    return y[11];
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

double separationByResistance(const CvCurveDetail &c, double ru, int electrons, double tempC) {
    if (!(ru > 0) || !c.anodic.found || !c.cathodic.found) return 0;
    const double raw = c.anodic.iRaw - c.cathodic.iRaw, ip = c.anodic.ip + c.cathodic.ip, sep = c.anodic.ep - c.cathodic.ep;
    double shift = raw * ru;
    for (int k = 0; k < 8; ++k) {   // the part of the peaks is smaller for a slower couple: from the separation left
        const double x = std::max(1, electrons) * (sep - shift) * 1e3 * 298.15 / (tempC + 273.15);
        shift = ru * (raw + std::clamp(0.37 - 0.002 * (x - 58), 0.15, 0.37) * ip + 2 * std::min(c.charging, ip));
    }
    return shift;
}

Curve turnedRound(Curve c) {
    for (double &x : c.i) x = -x;
    return c;
}

bool oxidationNegative(const Curve &c0) {
    const Curve c = readableRows(c0);
    const int n = int(c.v.size());
    if (n < 20) return false;
    const QVector<CvSweep> all = splitSweeps(c, 0, n - 1);
    double loop = 0, sum = 0;
    for (int j = 0; j + 1 < all.size(); ++j) {   // the area between each sweep and the next, over the potentials both cover
        const Interp x(c, all[j]), y(c, all[j + 1]);
        if (x.e.size() < 5 || y.e.size() < 5) continue;
        const double lo = std::max(x.e.first(), y.e.first()), hi = std::min(x.e.last(), y.e.last());
        if (!(hi > lo)) continue;
        for (int g = 1; g < 50; ++g) {
            const double e = lo + (hi - lo) * g / 50, a = x.at(e), b = y.at(e);
            if (!std::isfinite(a) || !std::isfinite(b)) continue;
            loop += (hi - lo) * (all[j].anodic ? a - b : b - a), sum += (hi - lo) * std::abs(a - b);
        }
    }
    if (!(loop < -0.5 * sum) || !(sum > 0)) return false;
    double me = 0, mi = 0, see = 0, sii = 0, sei = 0;
    for (int k = 0; k < n; ++k) me += c.v[k] / n, mi += c.i[k] / n;
    for (int k = 0; k < n; ++k) {
        const double e = c.v[k] - me, i = c.i[k] - mi;
        see += e * e, sii += i * i, sei += e * i;
    }
    return !(sei > 0.2 * std::sqrt(see * sii));
}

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
    int turned = 0;
    for (const Curve &c : in.curves) {
        const bool neg = oxidationNegative(c);
        rows << (neg ? turnedRound(readableRows(c)) : readableRows(c));
        if (neg) ++turned;
        d.curves << CvCurveDetail{};
        d.curves.last().turned = neg;
    }
    if (turned > 0)
        r.findings << make(Finding::Note, QStringLiteral("Oxidation is negative in %1: turned round here, oxidation is shown positive.")
                                              .arg(multi && turned < nc ? QStringLiteral("%1 of the files").arg(turned) : QStringLiteral("the file")));
    for (int f = 0; f < nc; ++f) {
        const Curve &c = rows[f];
        CvCurveDetail cd = d.curves[f];
        cd.rate = f < in.rates.size() && in.rates[f] > 0 ? in.rates[f] : scanRateOf(c);
        for (const Finding &x : checkCurve(c)) r.findings << Finding{x.level, tag(c, x.text), x.advice};
        const int n = int(c.v.size());
        if (n < 20) {
            r.findings << make(Finding::Stop, tag(c, QStringLiteral("Too few points for a voltammogram.")));
            d.curves[f] = cd;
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
        {   // from the end, so that the last full sweep each way is always the one used
            for (int j = int(all.size()) - 2; j >= 0;) {
                if (full(all[j]) && full(all[j + 1])) {
                    const CvSweep &x = all[j], &y = all[j + 1];
                    cycles.prepend(Cyc{c.cycle.size() == n ? c.cycle[x.last] : 0, x.anodic ? x : y, x.anodic ? y : x});
                    j -= 2;
                } else {
                    --j;
                }
            }
            if (c.cycle.size() != n)
                for (int j = 0; j < cycles.size(); ++j) cycles[j].number = j + 1;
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
                d.curves[f] = cd;
                continue;
            }
            // started inside the window (at the open-circuit potential): one direction comes in two parts; the part
            // with the larger peak, else the longer one
            CvSweep &miss = useA.first < 0 ? useA : useC;
            if (miss.first < 0) {
                double best = -1, len = 0;
                for (const CvSweep &s : all) {
                    const double l = std::abs(c.v[s.last] - c.v[s.first]);
                    if (s.anodic != miss.anodic || l < 0.2 * span) continue;
                    const QVector<CvPeak> ps = findPeaks(c, s);
                    const int m = mainPeak(ps);
                    const double ip = m >= 0 ? ps[m].ip : 0;
                    if (ip > best || (ip == best && l > len)) best = ip, len = l, miss = s;
                }
            }
            for (const CvSweep &s : {useA, useC})
                if (s.first >= 0) cd.sweeps << s;
            std::sort(cd.sweeps.begin(), cd.sweeps.end(), [](const CvSweep &a, const CvSweep &b) { return a.first < b.first; });
            r.findings << make(Finding::Note, tag(c, QStringLiteral("No complete cycle: the peaks are read from single sweeps.")));
        }
        if (useA.first >= 0) cd.peaksA = findPeaks(c, useA);
        if (useC.first >= 0) cd.peaksC = findPeaks(c, useC);
        {   // the sweeps used and the one before them, in time
            QVector<CvSweep> seq = cd.sweeps;
            for (const CvSweep &s : all)
                if (!seq.isEmpty() && std::abs(s.last - seq.first().first) <= 3 && s.anodic != seq.first().anodic) {
                    seq.prepend(s);
                    break;
                }
            if (seq.size() > 1 && std::abs(seq[seq.size() - 2].last - seq.last().first) <= 3) {
                QVector<QVector<CvPeak>> ps;
                for (const CvSweep &s : seq) ps << (s.first == useA.first && s.anodic ? cd.peaksA : s.first == useC.first && !s.anodic ? cd.peaksC : findPeaks(c, s));
                baselinesAfterPeaks(c, seq, ps);
                for (int q = 0; q < seq.size(); ++q)
                    if (seq[q].first == useA.first && seq[q].anodic) cd.peaksA = ps[q];
                    else if (seq[q].first == useC.first && !seq[q].anodic) cd.peaksC = ps[q];
            }
        }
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
            d.curves[f] = cd;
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
            else if (p->ipErr > 0.15 * p->ip)
                r.findings << make(Finding::Warning,
                                   tag(c, QStringLiteral("The %1 peak current is uncertain by %2 %: the baseline under it is not well defined.")
                                              .arg(which).arg(100 * p->ipErr / p->ip, 0, 'f', 0)),
                                   QStringLiteral("Start or turn the sweep further from the peak (0.3 V), and reduce noise."));
        }
        if (!cd.anodic.found && !cd.cathodic.found)
            r.findings << make(Finding::Note, tag(c, QStringLiteral("No peak: the current has no maximum that stands out from the "
                                                                   "curve (by 3 % of its current range) before the vertex.")));
        // from the second cycle on, the sweep starts from what the one before left at the electrode
        if (cd.cycles > 1) {
            for (CvPeak *p : {&cd.anodic, &cd.cathodic}) p->ipErr = std::hypot(p->ipErr, 0.03 * p->ip);
            for (QVector<CvPeak> *ps : {&cd.peaksA, &cd.peaksC})   // several rates read their peaks from these
                for (CvPeak &p : *ps) p.ipErr = std::hypot(p.ipErr, 0.03 * p.ip);
        }
        d.curves[f] = cd;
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
        r.findings = joinRepeated(r.findings);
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

    // ---- the same peak at every rate: from the slowest rate on, the peak nearest to the one before
    if (multi && ratesKnown) {
        double ea = kNaN, ec = kNaN;
        int na = 0, nc0 = 0;   // peaks at the rate before
        bool other = false;
        for (int f : order) {
            CvCurveDetail &cd = d.curves[f];
            int ma = mainPeak(cd.peaksA), mc = mainPeak(cd.peaksC);
            if (!std::isfinite(ea) && !std::isfinite(ec) && ma >= 0 && mc >= 0 && cd.peaksA[ma].ep < cd.peaksC[mc].ep)
                for (const CvCouple &k : cd.couples)   // both of one couple: the one of the larger peak
                    if (cd.peaksA[ma].ip >= cd.peaksC[mc].ip ? k.a == ma : k.c == mc) {
                        ma = k.a, mc = k.c;
                        break;
                    }
            auto follow = [&](const QVector<CvPeak> &ps, int main, double *e, int *count, CvPeak *out) {
                int b = main;
                if (std::isfinite(*e)) {
                    for (int q = 0; q < ps.size(); ++q)
                        if (std::abs(ps[q].ep - *e) < std::abs(ps[b].ep - *e)) b = q;
                    if (b >= 0 && std::abs(ps[b].ep - *e) > 0.15 && (ps.size() > 1 || *count > 1)) b = -1;
                }
                if (b != main) other = true;
                const bool an = out->anodic;
                *out = b >= 0 ? ps[b] : CvPeak{};
                out->anodic = an;
                if (b >= 0) *e = ps[b].ep, *count = int(ps.size());
            };
            cd.cathodic.anodic = false;
            follow(cd.peaksA, ma, &ea, &na, &cd.anodic);
            follow(cd.peaksC, mc, &ec, &nc0, &cd.cathodic);
        }
        if (other)
            r.findings << make(Finding::Note, QStringLiteral("The largest peak is not the same one at every scan rate: the values over the "
                                                             "scan rates follow the largest peak of the slowest rate."),
                               QStringLiteral("For another couple, narrow the potential range to it."));
    }

    // ---- b-value: log ip against log v
    auto bfit = [&](bool anodic, double *b, double *bErr, double *loga) {
        QVector<double> x, y, w;   // w: 1/variance of log ip
        for (const CvCurveDetail &cd : d.curves) {
            const CvPeak &p = anodic ? cd.anodic : cd.cathodic;
            if (p.found && cd.rate > 0) w << 1 / std::pow(std::max(0.01, p.ipErr / p.ip) / 2.3026, 2), x << std::log10(cd.rate), y << std::log10(p.ip);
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
        Fit1 l = line(x, y);
        // each rate counts by the uncertainty of its baseline; b's own from these and from the scatter about the line
        double sw = 0, mx = 0, my = 0, sxx = 0, sxy = 0, ss = 0;
        for (int j = 0; j < x.size(); ++j) sw += w[j], mx += w[j] * x[j], my += w[j] * y[j];
        mx /= sw, my /= sw;
        for (int j = 0; j < x.size(); ++j) sxx += w[j] * (x[j] - mx) * (x[j] - mx), sxy += w[j] * (x[j] - mx) * (y[j] - my);
        l.slope = sxy / sxx, l.intercept = my - l.slope * mx;
        for (int j = 0; j < x.size(); ++j) ss += w[j] * std::pow(y[j] - l.intercept - l.slope * x[j], 2);
        *b = l.slope, *loga = l.intercept;
        *bErr = std::sqrt((1 + ss / std::max(1, int(x.size()) - 2)) / sxx);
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

    // ---- capacitive share. i = k1·v + k2·v^½ (Dunn) at one potential fails where the peak moves with the scan rate, and a
    // steady background goes into k2. Half the area of the loop does not see either: ½∮i dE = Q·v + B·√v·G, with Q the
    // charge stored at the surface over the range. G is what a moving wave does to the area: the surface switches at the
    // half-wave of each sweep (X before the turning point, Y after it), and with planar diffusion each switch has passed
    // 2√(time since) of charge. One cycle over a range W: 2√X − √(X+W) + √(W−Y); earlier cycles add their switches.
    d.capShare = d.capShareErr = QVector<double>(nc, kNaN);
    if (rateSeries) {
        QVector<Interp> up, down;
        QVector<bool> upFirst;
        double lo = -INFINITY, hi = INFINITY, minSpan = INFINITY;
        for (int f : order) {
            const CvSweep *s = nullptr, *q = nullptr;
            for (const CvSweep &x : d.curves[f].sweeps) (x.anodic ? s : q) = &x;
            if (!s) break;
            up << Interp(rows[f], *s);
            if (up.last().e.size() < 2) { up.removeLast(); break; }
            auto cover = [&](const Interp &x) {
                lo = std::max(lo, x.e.first()), hi = std::min(hi, x.e.last());
                minSpan = std::min(minSpan, x.e.last() - x.e.first());
            };
            cover(up.last());
            if (!q) continue;
            const Interp back(rows[f], *q);
            if (back.e.size() < 2 || back.e.last() - back.e.first() < 0.5 * minSpan) continue;
            cover(back);
            down << back, upFirst << (s->first < q->first);
        }
        const bool loop = down.size() == nu;
        const CvCurveDetail &sl = d.curves[order.first()], &fa = d.curves[order.last()];
        const double moved = sl.anodic.found && fa.anodic.found ? std::abs(fa.anodic.ep - sl.anodic.ep) : 0;
        if (up.size() == nu && hi - lo >= 0.5 * minSpan) {
            const int m = 401;
            const double W = hi - lo;
            QVector<double> all(nu, 0), up1(nu, 0), half(nu, 0), root;
            for (int u = 0; u < nu; ++u) {
                root << std::sqrt(d.curves[order[u]].rate);
                for (int g = 0; g < m; ++g) {
                    const double e = lo + W * g / (m - 1), w = (g == 0 || g == m - 1 ? 0.5 : 1.0) / (m - 1), i = up[u].at(e);
                    all[u] += w * std::abs(i), up1[u] += w * i;
                    if (loop) half[u] += w * (i - down[u].at(e)) / 2;
                }
            }
            // the share is one of the anodic sweep without the steady background: the mean of the two sweeps has no
            // charging current, only the background and diffusion (√v), so the background is what is left at v = 0.
            // Taken off at every potential: a straight line through it left a curved background (a leak that grows with
            // the potential) in the denominator and the share came out several times too small.
            QVector<double> whole = all;
            if (loop) {
                QVector<double> bg(m, 0);
                for (int g = 0; g < m; ++g) {
                    const double e = lo + W * g / (m - 1);
                    double w0 = 0, wx = 0, wxx = 0, wy = 0, wxy = 0;
                    for (int u = 0; u < nu; ++u) {
                        const double w = 1 / (root[u] * root[u]), y = (up[u].at(e) + down[u].at(e)) / 2;
                        w0 += w, wx += w * root[u], wxx += w * root[u] * root[u], wy += w * y, wxy += w * root[u] * y;
                    }
                    bg[g] = (wy * wxx - wxy * wx) / (w0 * wxx - wx * wx);
                }
                for (int u = 0; u < nu; ++u) {
                    all[u] = 0;
                    for (int g = 0; g < m; ++g) {
                        const double e = lo + W * g / (m - 1);
                        all[u] += (g == 0 || g == m - 1 ? 0.5 : 1.0) / (m - 1) * std::abs(up[u].at(e) - bg[g]);
                    }
                }
            }
            // y = Q·√v + B·G over the rates, y = area/√v: every rate counts by its relative error
            auto split = [&](const QVector<double> &area, const QVector<double> &G, double *err) {
                double pp = 0, pq = 0, qq = 0, py = 0, qy = 0, ss = 0;
                for (int u = 0; u < nu; ++u) {
                    const double y = area[u] / root[u];
                    pp += G[u] * G[u], pq += G[u] * root[u], qq += root[u] * root[u], py += G[u] * y, qy += root[u] * y;
                }
                const double det = pp * qq - pq * pq, B = (py * qq - qy * pq) / det, Q = (qy * pp - py * pq) / det;
                for (int u = 0; u < nu; ++u) ss += std::pow(area[u] / root[u] - B * G[u] - Q * root[u], 2);
                const double t = nu > 5 ? 1.1 : nu > 4 ? 1.2 : nu > 3 ? 1.32 : 1.84;   // Student: few rates
                *err = t * std::sqrt(ss / (nu - 2) * pp / det);
                return Q;
            };
            QVector<double> G(nu, 1.0);
            const double toHalf = 0.0285 * (in.tempC + 273.15) / 298.15 / std::max(1, in.electrons);   // peak to half-wave
            bool waves = loop;
            for (int u = 0; waves && u < nu; ++u) {
                const CvCurveDetail &cd = d.curves[order[u]];
                if (!cd.anodic.found || !cd.cathodic.found) { waves = false; break; }
                double X = hi - (cd.anodic.ep - toHalf), Y = hi - (cd.cathodic.ep + toHalf);
                if (!upFirst[u]) { const double x = X; X = W - Y, Y = W - x; }
                if (X < 0.02 || W - Y < 0.02 || Y < 0) { waves = false; break; }
                auto passed = [&](double t) {
                    double s = 0;
                    for (int j = 0, n = std::clamp(cd.cycle > 0 ? cd.cycle : cd.cycles, 1, 50); j < n; ++j)
                        s += 2 * (std::sqrt(std::max(0.0, t - (W - X) + 2 * W * j)) - std::sqrt(std::max(0.0, t - (W + Y) + 2 * W * j)));
                    return s;
                };
                G[u] = passed(W) - (passed(0) + passed(2 * W)) / 2;
            }
            double e0 = 0, e1 = 0;
            const QVector<double> ones(nu, 1.0);
            const double q0 = split(loop ? half : up1, ones, &e0), q1 = waves ? split(half, G, &e1) : q0;
            if (!waves) G = ones, e1 = e0;
            bool negative = false, wide = false;
            for (int u = 0; u < nu; ++u) {
                if (!(all[u] > 0)) continue;
                const double v = root[u] * root[u], share = q1 * v / all[u];
                double err = std::hypot(e1 * v / all[u], (q1 - q0) * v / all[u] / 2);
                if (!loop) err = std::hypot(err, 0.15);   // the sweep back would remove the background
                else if (waves || moved > 0) err = std::hypot(err, 0.01);
                if (loop) err = std::hypot(err, 0.15 * share * (whole[u] / all[u] - 1));   // the background taken off is itself estimated
                if (share < -2 * err) { negative = true; continue; }
                d.curves[order[u]].charging = std::max(0.0, q1 * v);
                wide = wide || err > 0.10;
                d.capShare[order[u]] = std::clamp(share, 0.0, 1.0), d.capShareErr[order[u]] = err;
            }
            if (negative) {
                d.capShare = d.capShareErr = QVector<double>(nc, kNaN);
                r.findings << make(Finding::Warning,
                                   QStringLiteral("No capacitive share: the current grows more slowly than √v, so it has no part "
                                                  "that grows with v."),
                                   QStringLiteral("Common causes: iR drop or slow kinetics at the fast scans, unsettled cycles. Use slower "
                                                  "scans and iR compensation, or take the double layer from a potential range without a peak."));
            } else {
                r.findings << make(wide ? Finding::Warning : Finding::Note,
                                   QStringLiteral("Capacitive share: the part of the charge in the anodic sweep, %1 to %2 V, that grows with v "
                                                  "and not with √v%3.%4").arg(lo, 0, 'f', 2).arg(hi, 0, 'f', 2)
                                       .arg(loop ? QStringLiteral(", from the area between the two sweeps, without the steady background") : QString(),
                                            wide ? QStringLiteral(" It is uncertain by more than 10 percentage points here: give it as a range.")
                                                 : QString()),
                                   !loop  ? QStringLiteral("Record complete cycles: the sweep back removes the steady background.")
                                   : wide ? QStringLiteral("Measure more scan rates over a wider range, slow enough that the peak stays put.")
                                          : QStringLiteral("It cannot tell a double layer from a fast reaction of bound species: both grow with v."));
            }
        } else {
            r.findings << make(Finding::Note, QStringLiteral("The sweeps share too small a potential range for the capacitive share."));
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
            // the separation at each rate, without iR drop; one that stays put over the rates is not slow kinetics
            double ru = in.ruOhm > 0 ? in.ruOhm : 0;   // 0 for D without the resistance correction (below)
            auto separation = [&](const CvCurveDetail &cd) {   // n·ΔEp, mV at 25 °C
                return cd.anodic.found && cd.cathodic.found
                           ? n * (cd.anodic.ep - cd.cathodic.ep - separationByResistance(cd, ru, in.electrons, in.tempC)) * 1e3 * 298.15 / T : kNaN;
            };
            auto slowerNow = [&] {
                double sLo = INFINITY, sHi = -INFINITY;
                for (const CvCurveDetail &cd : d.curves) {
                    const double x = separation(cd);
                    if (std::isfinite(x)) sLo = std::min(sLo, x), sHi = std::max(sHi, x);
                }
                return sHi - sLo > 3;
            };
            bool slower = slowerNow();
            // a scan starts where the form in solution is stable: below the couple it is oxidised first
            auto oxidisedFirst = [&](int f) {
                for (double e : rows[f].v)
                    if (std::isfinite(e)) return e < (d.curves[f].anodic.ep + d.curves[f].cathodic.ep) / 2;
                return true;
            };
            bool fellSaid = false;   // once, not for either peak
            auto rs = [&](bool anodic, double *D, double *DErr) {
                const double b = anodic ? d.bA : d.bC;
                const QString which = anodic ? QStringLiteral("anodic") : QStringLiteral("cathodic");
                if (std::isfinite(b) && (b > 0.6 || b < 0.38)) {
                    r.findings << make(Finding::Warning,
                                       QStringLiteral("No diffusion coefficient from the %1 peak: b = %2, not 0.5, so the peak "
                                                      "current is not diffusion-limited and Randles–Ševčík does not apply.")
                                           .arg(which).arg(b, 0, 'f', 2));
                    return;
                }
                QVector<double> x, y, w;
                QStringList out;
                QString falling;
                double lowest = 1, under = 0;
                for (int f = 0; f < nc; ++f) {
                    const CvCurveDetail &cd = d.curves[f];
                    const CvPeak &p = anodic ? cd.anodic : cd.cathodic;
                    if (!p.found) continue;
                    // a peak that falls from cycle to cycle: the solution at the electrode does not recover in between
                    double first = kNaN;
                    const bool ox = cd.anodic.found && (!cd.cathodic.found || oxidisedFirst(f));
                    const CvPeak &fp = ox ? cd.anodic : cd.cathodic;   // the forward peak
                    for (double v : ox ? cd.cycleIpa : cd.cycleIpc)
                        if (!std::isfinite(first)) first = std::abs(v);
                    if (cd.cycle > 1 && fp.found && std::isfinite(first) && std::abs(fp.iRaw) < 0.92 * first) {
                        falling = ox ? QStringLiteral("anodic") : QStringLiteral("cathodic");
                        out << QString::number(cd.rate * 1e3, 'g', 3);
                        continue;
                    }
                    double h = 1;   // the peak of a slower couple is lower than the equation's: from the separation
                    if (slower && std::isfinite(separation(cd))) h = heightRatio(separation(cd), anodic == oxidisedFirst(f));
                    lowest = std::min(lowest, h);
                    const double byR = 0.06 * std::min(1.0, p.ip * ru * n * kFaraday / (kGas * T));   // and by the resistance
                    h *= 1 - byR;
                    if (ru > 0) d.irPeakRaise = std::max(d.irPeakRaise, 1 / (1 - byR) - 1);
                    x << std::sqrt(cd.rate), y << p.ip / h, w << std::pow(h / std::max(p.ipErr, 0.005 * p.ip), 2), under += p.ipErr / p.ip;
                }
                under /= std::max(1, int(x.size()));
                const QString fell = QStringLiteral("At %1 mV/s the %2 peak falls from cycle to cycle: the solution at the electrode does not "
                                                    "recover on the return sweep (slow couple, cell resistance), or the electrode changes.").arg(out.join(QStringLiteral(", ")), falling);
                {   // two different rates or more that have this peak
                    double xmin = INFINITY, xmax = 0;
                    for (double q : x) xmin = std::min(xmin, q), xmax = std::max(xmax, q);
                    if (x.size() < 2 || !(xmax > 1.01 * xmin)) {
                        if (!out.isEmpty() && !fellSaid)
                            r.findings << make(Finding::Warning, fell + QStringLiteral(" No diffusion coefficient."),
                                               QStringLiteral("Record one cycle at each scan rate, after a rest with stirring."));
                        fellSaid = fellSaid || !out.isEmpty();
                        return;
                    }
                }
                if (!out.isEmpty() && !fellSaid)
                    r.findings << make(Finding::Note, fell + QStringLiteral(" Left out of D."), QStringLiteral("Record one cycle at each scan rate, after a rest with stirring."));
                fellSaid = fellSaid || !out.isEmpty();
                // each rate counts by the uncertainty of its peak
                double sw = 0, mx = 0, my = 0, sxx = 0, sxy = 0, ss = 0;
                for (int j = 0; j < x.size(); ++j) sw += w[j], mx += w[j] * x[j], my += w[j] * y[j];
                mx /= sw, my /= sw;
                for (int j = 0; j < x.size(); ++j) sxx += w[j] * (x[j] - mx) * (x[j] - mx), sxy += w[j] * (x[j] - mx) * (y[j] - my);
                const double slope = sxy / sxx;
                if (!(slope > 0)) return;
                for (int j = 0; j < x.size(); ++j) ss += w[j] * std::pow(y[j] - my - slope * (x[j] - mx), 2);
                *D = std::pow(slope / k, 2);
                // from the uncertainties of the peaks, more when they scatter more than that (few rates can lie on a line by
                // chance); with the correction's own uncertainty (α between 0.4 and 0.6), and the baselines
                *DErr = 2 * *D * std::sqrt(std::max(1.0, x.size() > 2 ? ss / (x.size() - 2) : 1.0) / sxx / (slope * slope) + std::pow(0.4 * (1 - lowest), 2) + under * under);
                if (!std::isfinite(b))
                    r.findings << make(Finding::Warning,
                                       QStringLiteral("Diffusion control of the %1 peak is not confirmed (b needs three scan rates).").arg(which));
            };
            rs(true, &d.dA, &d.dAErr);
            rs(false, &d.dC, &d.dCErr);
            if (ru > 0 && (std::isfinite(d.dA) || std::isfinite(d.dC))) {   // the same without the resistance terms (findings said once)
                const int said = int(r.findings.size());
                const bool fellBefore = fellSaid;
                ru = 0, slower = slowerNow();
                rs(true, &d.dANoIr, &d.dANoIrErr);
                rs(false, &d.dCNoIr, &d.dCNoIrErr);
                r.findings.resize(said);
                fellSaid = fellBefore, ru = in.ruOhm, slower = slowerNow();
                if (std::isfinite(d.dANoIr) || std::isfinite(d.dCNoIr))
                    r.findings << make(Finding::Note,
                                   QStringLiteral("D with and without the cell resistance: the correction raises the peaks by up to %1 % and takes "
                                                  "the iR drop out of the separation. Its terms come from LibreEchem's own simulations "
                                                  "(diffusion with Butler–Volmer kinetics and the resistance), not from a published formula.")
                                       .arg(d.irPeakRaise * 100, 0, 'f', 1));
            }
            const CvCurveDetail &lo = d.curves[order.first()];
            if (lo.anodic.found && lo.cathodic.found) {
                const double sep = (lo.anodic.ep - lo.cathodic.ep) * 1e3, rev = 59.2 / n * T / 298.15;
                if (sep > 1.5 * rev)
                    r.findings << make(Finding::Warning,
                                       QStringLiteral("Peak separation %1 mV against %2 mV for a reversible couple: the reversible "
                                                      "Randles–Ševčík equation is corrected for the slower kinetics; the estimate of D takes α = 0.5.")
                                           .arg(sep, 0, 'f', 0).arg(rev, 0, 'f', 0),
                                       QStringLiteral("Enter the cell resistance: without it, iR drop counts as slow kinetics and D comes out too large."));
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
        peaks << Quantity{QStringLiteral("Anodic peak potential") + at, QStringLiteral("V"), slow.anodic.ep, slow.anodic.epErr}
              << Quantity{QStringLiteral("Anodic peak current") + at, QStringLiteral("mA"), slow.anodic.ip * 1e3, slow.anodic.ipErr * 1e3};
    if (slow.cathodic.found)
        peaks << Quantity{QStringLiteral("Cathodic peak potential") + at, QStringLiteral("V"), slow.cathodic.ep, slow.cathodic.epErr}
              << Quantity{QStringLiteral("Cathodic peak current") + at, QStringLiteral("mA"), slow.cathodic.ip * 1e3, slow.cathodic.ipErr * 1e3};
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
            peaks << Quantity{pre + QStringLiteral("anodic peak potential") + at, QStringLiteral("V"), a.ep, a.epErr}
                  << Quantity{pre + QStringLiteral("cathodic peak potential") + at, QStringLiteral("V"), b.ep, b.epErr};
        peaks << Quantity{pre + cap(QStringLiteral("Peak separation")) + at, QStringLiteral("mV"), (a.ep - b.ep) * 1e3, std::hypot(a.epErr, b.epErr) * 1e3}
              << Quantity{pre + cap(QStringLiteral("Midpoint potential E½")) + at, QStringLiteral("V"), (a.ep + b.ep) / 2, std::hypot(a.epErr, b.epErr) / 2}
              << Quantity{pre + cap(QStringLiteral("Peak current ratio ipa/ipc")) + at, QString(), a.ip / b.ip, a.ip / b.ip * std::hypot(a.ipErr / a.ip, b.ipErr / b.ip)};
    }
    if (slow.anodic.found && area > 0)
        peaks << Quantity{QStringLiteral("Anodic peak current density") + at, QStringLiteral("mA/cm²"), slow.anodic.ip * 1e3 / area, slow.anodic.ipErr * 1e3 / area};
    QVector<Quantity> shares;
    for (int j : order)
        if (std::isfinite(d.capShare[j]))
            shares << Quantity{QStringLiteral("Capacitive share at %1 mV/s").arg(d.curves[j].rate * 1e3, 0, 'g', 3), QStringLiteral("%"),
                               std::round(d.capShare[j] * 1000) / 10, d.capShareErr[j] * 100};
    QVector<Quantity> diff;
    const bool both = std::isfinite(d.dANoIr) || std::isfinite(d.dCNoIr);
    const QString corr = both ? QStringLiteral(", iR-corrected") : QString();
    if (std::isfinite(d.dA)) diff << Quantity{QStringLiteral("Diffusion coefficient (anodic peak)") + corr, QStringLiteral("cm²/s"), d.dA, d.dAErr};
    if (std::isfinite(d.dANoIr)) diff << Quantity{QStringLiteral("Diffusion coefficient (anodic peak), no iR correction"), QStringLiteral("cm²/s"), d.dANoIr, d.dANoIrErr};
    if (std::isfinite(d.dC)) diff << Quantity{QStringLiteral("Diffusion coefficient (cathodic peak)") + corr, QStringLiteral("cm²/s"), d.dC, d.dCErr};
    if (std::isfinite(d.dCNoIr)) diff << Quantity{QStringLiteral("Diffusion coefficient (cathodic peak), no iR correction"), QStringLiteral("cm²/s"), d.dCNoIr, d.dCNoIrErr};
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
    r.findings = joinRepeated(r.findings);
    return r;
}

}  // namespace echem
