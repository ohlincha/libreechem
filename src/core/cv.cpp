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

// the main peak of one sweep: local maxima of the current (in the sweep's direction), each over a baseline fitted to
// the flattest stretch before it (the charging current), kept when it is wide, clear of the noise and falls again
CvPeak findPeak(const Curve &c, const CvSweep &sw) {
    const int n = sw.last - sw.first + 1;
    if (n < 12) return {};
    const double s = sw.anodic ? 1 : -1;
    const int w = std::max(0, n / 100);   // moving-average half width
    QVector<double> y(n), ism(n), e(n);
    double noise = 0;
    int nn = 0;
    QVector<double> win;
    for (int k = 0; k < n; ++k) {
        win.clear();
        for (int j = std::max(0, k - w); j <= std::min(n - 1, k + w); ++j)
            if (std::isfinite(c.i[sw.first + j])) win << c.i[sw.first + j];
        if (!win.isEmpty()) std::nth_element(win.begin(), win.begin() + win.size() / 2, win.end());
        ism[k] = win.isEmpty() ? kNaN : win[win.size() / 2];
        y[k] = s * ism[k];
        e[k] = c.v[sw.first + k];
        if (std::isfinite(c.i[sw.first + k]) && std::isfinite(ism[k])) noise += std::pow(c.i[sw.first + k] - ism[k], 2), ++nn;
    }
    noise = nn ? std::sqrt(noise / nn) : 0;
    double yMax = 0;
    for (double v : ism)
        if (std::isfinite(v)) yMax = std::max(yMax, std::abs(v));
    const int s0 = std::max(2, int(n * 0.03)), e0 = n - 1 - std::max(1, int(n * 0.01));
    const int half = std::max(3, n / 50), m = std::max(2, n / 40), L = std::max(8, n / 10);
    // local slope of y against E (per volt, in the sweep's direction)
    QVector<double> g(n, kNaN);
    for (int k = s0 + m; k + m < n; ++k) {
        const double de = e[k + m] - e[k - m];
        if (std::abs(de) > 0) g[k] = (y[k + m] - y[k - m]) / std::abs(de);
    }
    CvPeak best;
    for (int k = s0 + 1; k < e0; ++k) {
        if (!std::isfinite(y[k])) continue;
        bool top = true;
        for (int j = std::max(s0, k - half); j <= std::min(e0, k + half) && top; ++j)
            if (j != k && std::isfinite(y[j]) && y[j] > y[k]) top = false;
        if (!top) continue;
        // baseline: the flattest stretch before the peak's rise
        int js = -1;
        for (int j = s0 + m; j <= k - 2 * m; ++j)
            if (std::isfinite(g[j]) && (js < 0 || std::abs(g[j]) < std::abs(g[js]))) js = j;
        CvPeak p;
        p.anodic = sw.anodic;
        QVector<double> be, bi;
        if (js >= 0) {
            const int a0 = std::max(s0, js - L / 2), a1 = std::min(k - m, js + L / 2);
            for (int j = a0; j <= a1; ++j)
                if (std::isfinite(ism[j])) be << e[j], bi << ism[j];
        }
        const Fit1 b = be.size() >= 5 ? line(be, bi) : Fit1{};
        if (std::isfinite(b.slope)) {
            p.baseA = b.intercept, p.baseB = b.slope;
            p.eBase0 = std::min(be.first(), be.last()), p.eBase1 = std::max(be.first(), be.last());
        } else {
            int kl = s0;
            for (int j = s0; j <= k; ++j)
                if (y[j] < y[kl]) kl = j;
            p.baseA = ism[kl], p.baseB = 0;
            p.eBase0 = p.eBase1 = e[kl];
            p.flatBaseline = true;
        }
        auto base = [&](int j) { return s * (p.baseA + p.baseB * e[j]); };
        const double ip = y[k] - base(k);
        if (!(ip > 5 * noise) || !(ip > 0.01 * yMax)) continue;
        // it falls again by a tenth of its height before the vertex
        double after = y[k];
        for (int j = k; j < n; ++j)
            if (std::isfinite(y[j])) after = std::min(after, y[j] - base(j) + base(k));
        if (y[k] - after < 0.1 * ip) continue;
        // and is wide: half its height held over several points (not a spike)
        int wide = 1;
        for (int j = k - 1; j >= 0 && std::isfinite(y[j]) && y[j] - base(j) > ip / 2; --j) ++wide;
        for (int j = k + 1; j < n && std::isfinite(y[j]) && y[j] - base(j) > ip / 2; ++j) ++wide;
        if (wide < std::max(5, n / 200)) continue;
        // the peak itself: a parabola through the raw currents around the smoothed maximum (smoothing flattens it)
        const int kk0 = sw.first + k, h = std::max(2, w + 1);
        QVector<double> pe, pi;
        for (int j = std::max(sw.first, kk0 - h); j <= std::min(sw.last, kk0 + h); ++j)
            if (std::isfinite(c.i[j])) pe << c.v[j] - c.v[kk0], pi << c.i[j];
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
        if (!(p.ip > 0)) continue;
        p.found = true;
        // overloads anywhere in the points the peak and its baseline were read from
        for (int j = std::max(sw.first, kk0 - h - w); j <= std::min(sw.last, kk0 + h + w); ++j)
            if (c.overloadedAt(j)) p.overloaded = true;
        if (js >= 0)
            for (int j = std::max(s0, js - L / 2); j <= std::min(k - m, js + L / 2); ++j)
                if (c.overloadedAt(sw.first + j)) p.overloaded = true;
        // at the current limit: the peak's current within 2 % of the largest the instrument was set to measure
        if (c.maxCurrent > 0 && std::abs(p.iRaw) >= 0.98 * c.maxCurrent) p.clipped = true;
        // or a flat top: the raw current pinned at its extreme for five points or more
        {
            int pinned = 0;
            const double ext = s * iPk;
            for (int j = std::max(sw.first, kk0 - 3 * h); j <= std::min(sw.last, kk0 + 3 * h); ++j)
                if (std::isfinite(c.i[j]) && std::abs(s * c.i[j] - ext) <= 1e-9 * std::max(1e-12, std::abs(ext)) + 0.0005 * std::abs(ext)) ++pinned;
            if (pinned >= 5 && pinned >= (6 * h + 1) / 2) p.clipped = true;
        }
        if (!best.found || p.ip > best.ip) best = p;
    }
    return best;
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
    auto tag = [&](const Curve &c, const QString &t) { return multi ? fileTag(c) + QStringLiteral(": ") + t : t; };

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
        const double span = spanOf(c, 0, n - 1);
        auto full = [&](const CvSweep &s) { return std::abs(c.v[s.last] - c.v[s.first]) >= 0.8 * span; };
        QVector<QPair<CvSweep, CvSweep>> cycles;
        for (int j = 0; j + 1 < all.size();) {
            if (full(all[j]) && full(all[j + 1])) {
                cycles << qMakePair(all[j], all[j + 1]);
                j += 2;
            } else {
                ++j;
            }
        }
        cd.cycles = int(cycles.size());
        for (const auto &cy : cycles) {
            const CvPeak a = findPeak(c, cy.first.anodic ? cy.first : cy.second);
            const CvPeak b = findPeak(c, cy.first.anodic ? cy.second : cy.first);
            cd.cycleIpa << (a.found ? a.ip : kNaN);
            cd.cycleIpc << (b.found ? b.ip : kNaN);
        }
        if (!cycles.isEmpty()) {
            cd.cycle = int(cycles.size());
            cd.sweeps = {cycles.last().first, cycles.last().second};
        } else {
            for (const CvSweep &s : all)
                if (full(s)) cd.sweeps << s;
            if (cd.sweeps.isEmpty()) {
                r.findings << make(Finding::Stop, tag(c, QStringLiteral("No complete sweep: the potential turns back before "
                                                                       "covering its range.")));
                d.curves << cd;
                continue;
            }
            r.findings << make(Finding::Note, tag(c, QStringLiteral("No complete cycle: the peaks are read from single sweeps.")));
        }
        for (const CvSweep &s : cd.sweeps) {
            const CvPeak p = findPeak(c, s);
            if (!p.found) continue;
            CvPeak &slot = s.anodic ? cd.anodic : cd.cathodic;
            if (!slot.found || p.ip > slot.ip) slot = p;
        }
        // settled from cycle to cycle?
        if (cd.cycles >= 2) {
            auto change = [&](const QVector<double> &v) {
                const double a = v[v.size() - 2], b = v.last();
                return std::isfinite(a) && std::isfinite(b) && a > 0 ? std::abs(b - a) / a : 0.0;
            };
            const double ch = std::max(change(cd.cycleIpa), change(cd.cycleIpc));
            if (ch > 0.05)
                r.findings << make(Finding::Warning,
                                   tag(c, QStringLiteral("The peak current changes by %1 % between the last two cycles: the "
                                                         "electrode has not settled.").arg(std::round(ch * 100))),
                                   QStringLiteral("Run more cycles, until two in a row agree within a few per cent, and use the last."));
            else
                r.findings << make(Finding::Note, tag(c, QStringLiteral("Cycle %1 of %2 used; the last two cycles agree within 5 %.")
                                                             .arg(cd.cycle).arg(cd.cycles)));
        } else if (cd.cycles == 1) {
            r.findings << make(Finding::Note, tag(c, QStringLiteral("One complete cycle: whether the electrode has settled cannot be "
                                                                   "checked.")),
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
            r.findings << make(Finding::Note, tag(c, QStringLiteral("No peak: the current rises to the vertex or has no maximum.")));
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
                                   QStringLiteral("At %1 % of the potentials the current does not split into a positive k1·v and "
                                                  "k2·v^½: the capacitive shares are unreliable.").arg(std::round(100.0 * bad / m)),
                                   QStringLiteral("Common causes: iR drop at the fast scans, a mechanism that changes with scan "
                                                  "rate, unsettled cycles."));
            r.findings << make(Finding::Note, QStringLiteral("Capacitive share from the anodic sweeps between %1 and %2 V, assuming "
                                                             "the current is k1·v + k2·v^½ at every potential (Dunn).")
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
    if (slow.anodic.found && slow.cathodic.found) {
        peaks << Quantity{QStringLiteral("Peak separation") + at, QStringLiteral("mV"), (slow.anodic.ep - slow.cathodic.ep) * 1e3, 0}
              << Quantity{QStringLiteral("Midpoint potential E½") + at, QStringLiteral("V"), (slow.anodic.ep + slow.cathodic.ep) / 2, 0}
              << Quantity{QStringLiteral("Peak current ratio ipa/ipc") + at, QString(), slow.anodic.ip / slow.cathodic.ip, 0};
        if (area > 0)
            peaks << Quantity{QStringLiteral("Anodic peak current density") + at, QStringLiteral("mA/cm²"), slow.anodic.ip * 1e3 / area, 0};
    }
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
    if (r.values.isEmpty())
        r.findings << make(Finding::Stop, QStringLiteral("No peak found in any voltammogram."),
                           QStringLiteral("A peak needs the current to fall again before the vertex: extend the potential range."));
    if (detail) *detail = d;
    return r;
}

}  // namespace echem
