#include "core/cycling.h"

#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <algorithm>
#include <functional>
#include <cmath>
#include <map>
#include <optional>

namespace echem {

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }

double median(QVector<double> v) {
    if (v.isEmpty()) return kNaN;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

struct Line { double slope = kNaN, intercept = kNaN, slopeErr = kNaN; };
Line fitLine(const QVector<double> &x, const QVector<double> &y) {
    Line l;
    const int n = int(x.size());
    if (n < 3) return l;
    double mx = 0, my = 0;
    for (int k = 0; k < n; ++k) mx += x[k], my += y[k];
    mx /= n, my /= n;
    double sxx = 0, sxy = 0;
    for (int k = 0; k < n; ++k) sxx += (x[k] - mx) * (x[k] - mx), sxy += (x[k] - mx) * (y[k] - my);
    if (!(sxx > 0)) return l;
    l.slope = sxy / sxx;
    l.intercept = my - l.slope * mx;
    double ss = 0;
    for (int k = 0; k < n; ++k) ss += std::pow(y[k] - l.intercept - l.slope * x[k], 2);
    l.slopeErr = std::sqrt(ss / (n - 2) / sxx);
    return l;
}

QString hours(double s) {
    if (s < 3600) return QStringLiteral("%1 min").arg(s / 60, 0, 'f', 0);
    if (s < 3 * 86400) return QStringLiteral("%1 h").arg(s / 3600, 0, 'f', 1);
    return QStringLiteral("%1 days").arg(s / 86400, 0, 'f', 1);
}

// one run of a step: records a..b
struct Run { int a = 0, b = 0; CycStep kind = CycStep::Other; int cycle = 0; };
QVector<Run> runs(const CyclerData &d) {
    QVector<Run> out;
    const int n = d.size();
    for (int k = 0; k < n; ++k) {
        if (startsCyclingStep(d, k)) out << Run{k, k, d.kind[k], d.cycle[k]};
        else out.last().b = k;
    }
    return out;
}
}  // namespace

bool hasCyclingColumns(const CyclerData &d) {
    const int n = d.size();
    return d.cycle.size() == n && d.kind.size() == n && d.i.size() == n && d.t.size() == n;
}

bool startsCyclingStep(const CyclerData &d, int k) {
    if (k == 0 || d.cycle[k - 1] != d.cycle[k] || d.kind[k - 1] != d.kind[k] ||
        d.step.value(k - 1) != d.step.value(k)) return true;
    if (d.stepCount.size() == d.size() && d.stepCount[k] > 0)
        return d.stepCount[k - 1] != d.stepCount[k];
    return d.stepT.value(k - 1, kNaN) > d.stepT.value(k, kNaN);
}

double CyclingDetail::rateModel(double r, double qm, double tau, double n) {
    const double x = r * tau;
    if (!(x > 0)) return qm;
    const double xn = std::pow(x, n);
    return qm * (1 - xn * (1 - std::exp(-1 / xn)));
}

// Levenberg-Marquardt over (ln Qm, ln tau, n) on the relative deviations; uncertainties from the covariance scaled by
// the residual variance
CyclingDetail::RateFit fitRateCapability(const QVector<CyclingDetail::RateLevel> &levels) {
    CyclingDetail::RateFit out;
    QVector<double> R, Q;
    for (const auto &l : levels)
        if (!l.again && !l.longRun && l.mean > 0 && l.i > 0) R << l.i / l.mean, Q << l.mean;   // the measured rate, 1/h
    out.levels = int(R.size());
    const int m = out.levels;
    if (m < 4 || m > 64) return out;
    double qmax = 0, qmin = INFINITY, rmax = 0, rmin = INFINITY;
    for (int k = 0; k < m; ++k)
        qmax = std::max(qmax, Q[k]), qmin = std::min(qmin, Q[k]), rmax = std::max(rmax, R[k]), rmin = std::min(rmin, R[k]);
    out.drop = 1 - qmin / qmax;
    out.rmax = rmax;
    // no knee: the capacity hardly falls over the rates run, so tau and n are not determined (only bounded)
    if (out.drop < 0.15) return out;
    auto res = [&](const double p[3], double *r) {
        double ss = 0;
        for (int k = 0; k < m; ++k) {
            r[k] = (CyclingDetail::rateModel(R[k], std::exp(p[0]), std::exp(p[1]), p[2]) - Q[k]) / Q[k];
            ss += r[k] * r[k];
        }
        return ss;
    };
    double best[3] = {0, 0, 0}, bestSs = INFINITY;
    // starts: Qm a little above the largest, tau across the measured rates, n from diffusion to kinetic
    for (double tf : {0.1, 0.3, 1.0, 3.0})
        for (double n0 : {0.5, 1.0}) {
            double p[3] = {std::log(qmax * 1.02), std::log(tf / std::sqrt(rmin * rmax)), n0};
            double lambda = 1e-3;
            QVector<double> r(m), r2(m);
            double ss = res(p, r.data());
            for (int it = 0; it < 200 && std::isfinite(ss); ++it) {
                double J[64][3];
                for (int j = 0; j < 3; ++j) {
                    double q[3] = {p[0], p[1], p[2]};
                    const double h = 1e-6 * std::max(1.0, std::abs(p[j]));
                    q[j] += h;
                    res(q, r2.data());
                    for (int k = 0; k < m && k < 64; ++k) J[k][j] = (r2[k] - r[k]) / h;
                }
                double A[3][3] = {}, g[3] = {};
                for (int k = 0; k < m && k < 64; ++k)
                    for (int a = 0; a < 3; ++a) {
                        g[a] += J[k][a] * r[k];
                        for (int b = 0; b < 3; ++b) A[a][b] += J[k][a] * J[k][b];
                    }
                bool moved = false;
                for (int tries = 0; tries < 10 && !moved; ++tries) {
                    double M[3][4];
                    for (int a = 0; a < 3; ++a) {
                        for (int b = 0; b < 3; ++b) M[a][b] = A[a][b] + (a == b ? lambda * (A[a][a] + 1e-12) : 0);
                        M[a][3] = -g[a];
                    }
                    bool singular = false;
                    for (int c = 0; c < 3 && !singular; ++c) {   // Gauss-Jordan
                        int piv = c;
                        for (int k = c + 1; k < 3; ++k)
                            if (std::abs(M[k][c]) > std::abs(M[piv][c])) piv = k;
                        if (std::abs(M[piv][c]) < 1e-300) singular = true;
                        else {
                            std::swap(M[c], M[piv]);
                            for (int k = 0; k < 3; ++k)
                                if (k != c) {
                                    const double f = M[k][c] / M[c][c];
                                    for (int b = c; b < 4; ++b) M[k][b] -= f * M[c][b];
                                }
                        }
                    }
                    if (singular) break;
                    double q[3];
                    for (int a = 0; a < 3; ++a) q[a] = p[a] + M[a][3] / M[a][a];
                    q[2] = std::clamp(q[2], 0.05, 5.0);
                    const double s2 = res(q, r2.data());
                    if (s2 < ss) {
                        for (int a = 0; a < 3; ++a) p[a] = q[a];
                        const bool small = ss - s2 < 1e-12 * std::max(ss, 1e-30);
                        ss = s2;
                        r = r2;
                        lambda = std::max(lambda / 3, 1e-9);
                        moved = true;
                        if (small) it = 1000;
                    } else {
                        lambda *= 4;
                    }
                }
                if (!moved) break;
            }
            if (ss < bestSs) bestSs = ss, best[0] = p[0], best[1] = p[1], best[2] = p[2];
        }
    if (!std::isfinite(bestSs)) return out;
    // the covariance at the optimum
    QVector<double> r(m), r2(m);
    res(best, r.data());
    double A[3][3] = {};
    for (int j = 0; j < 3; ++j)
        for (int i2 = 0; i2 < 3; ++i2) A[j][i2] = 0;
    double J[64][3];
    for (int j = 0; j < 3; ++j) {
        double q[3] = {best[0], best[1], best[2]};
        const double h = 1e-6 * std::max(1.0, std::abs(best[j]));
        q[j] += h;
        res(q, r2.data());
        for (int k = 0; k < m && k < 64; ++k) J[k][j] = (r2[k] - r[k]) / h;
    }
    for (int k = 0; k < m && k < 64; ++k)
        for (int a = 0; a < 3; ++a)
            for (int b = 0; b < 3; ++b) A[a][b] += J[k][a] * J[k][b];
    // inverse of the 3x3
    const double det = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
                       A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
    const double var = m > 3 ? bestSs / (m - 3) : INFINITY;
    out.qm = std::exp(best[0]);
    out.tau = std::exp(best[1]);
    out.n = best[2];
    out.rms = std::sqrt(bestSs / m);
    if (std::abs(det) > 1e-300 && std::isfinite(var)) {
        const double c00 = (A[1][1] * A[2][2] - A[1][2] * A[2][1]) / det, c11 = (A[0][0] * A[2][2] - A[0][2] * A[2][0]) / det,
                     c22 = (A[0][0] * A[1][1] - A[0][1] * A[1][0]) / det;
        out.qmErr = out.qm * std::sqrt(std::max(0.0, c00 * var));
        out.tauErr = out.tau * std::sqrt(std::max(0.0, c11 * var));
        out.nErr = std::sqrt(std::max(0.0, c22 * var));
    } else {
        out.qmErr = out.tauErr = out.nErr = INFINITY;
    }
    out.ok = std::isfinite(out.qm) && std::isfinite(out.tau) && out.qm > 0 && out.tau > 0;
    // n stuck at a bound, or the curve far from the points: the model does not describe them; no numbers
    if (out.ok && (out.n <= 0.051 || out.n >= 4.99 || out.rms > 0.08)) out.ok = false, out.failed = true;
    // Qm far above every measured capacity: no plateau measured, the low-rate end is a guess (12-20: 1.73 vs 1.13 mAh)
    if (out.ok && out.qm > 1.3 * qmax) out.ok = false, out.failed = true;
    return out;
}

// The cycles that lie off the trend of the cycles around them (not off one global curve: a steep start is no outlier).
// First, each cycle is set against its three nearest neighbours on either side (their median, carried on to it along
// their own slope), so a low neighbour does not make it look high, and it is a candidate only if both sides say so in
// the same direction: at a step in the capacity a cycle agrees with one of its sides. Then each candidate is held
// against a parabola through its six nearest neighbours that are no candidates (least squares), which follows a bent
// stretch. The ones found are left out as neighbours and the rest judged again, so two or three low cycles in a row
// are found together; four or more in a row are a step, not single cycles.
// Off: more than four robust standard deviations of the scatter, and more than 0.5 % of the reference capacity.
static QVector<int> offTrend(const QVector<double> &x, const QVector<double> &y) {
    const int n = int(x.size());
    using Flags = QVector<bool>;
    const auto middle = [](QVector<double> v) {
        std::sort(v.begin(), v.end());
        const int m = int(v.size());
        return m % 2 ? v[m / 2] : (v[m / 2 - 1] + v[m / 2]) / 2;
    };
    // up to three neighbours on each side of k that are not left out: the left ones in l, the right ones in r
    struct Side { QVector<double> x, y; };
    const auto sides = [&](int k, const Flags &out, Side &l, Side &r, int most = 3) {
        for (int q = k - 1; q >= 0 && l.x.size() < most; --q) if (!out[q]) l.x << x[q], l.y << y[q];
        for (int q = k + 1; q < n && r.x.size() < most; ++q) if (!out[q]) r.x << x[q], r.y << y[q];
        return l.x.size() >= 2 && r.x.size() >= 2;   // the ends of the stretch: no trend on both sides to judge by
    };
    const auto candidates = [&](const Flags &out, int most) {
        struct Judged { int k; double joint; bool bothSides; };
        QVector<Judged> judged;
        QVector<double> scatter;
        for (int k = 0; k < n; ++k) {
            Side l, r;
            if (out[k] || !sides(k, out, l, r, most)) continue;
            // how far y[k] lies from the side's median carried on to it, along the flattest slope between two of its
            // cycles (one low cycle among them bends the other slopes)
            const auto from = [&](const Side &s) {
                double slope = INFINITY;
                for (int p = 0; p < s.x.size(); ++p)
                    for (int q = p + 1; q < s.x.size(); ++q) {
                        const double b = (s.y[q] - s.y[p]) / (s.x[q] - s.x[p]);
                        if (std::abs(b) < std::abs(slope)) slope = b;
                    }
                return y[k] - middle(s.y) - slope * (x[k] - middle(s.x));
            };
            const double left = from(l), right = from(r), xl = middle(l.x), yl = middle(l.y);
            const double joint = y[k] - (yl + (middle(r.y) - yl) * (x[k] - xl) / (middle(r.x) - xl));
            const auto agrees = [&](double side) { return joint * side > 0 && std::abs(side) > std::abs(joint) / 2; };
            judged << Judged{k, joint, agrees(left) && agrees(right)};
            // the scatter from the side a cycle agrees with best: beside low cycles, and at a step, that is the good side
            scatter << std::min({std::abs(joint), std::abs(left), std::abs(right)});
        }
        Flags found(n, false);
        if (scatter.isEmpty()) return found;
        // a generous first choice; the parabola decides. In a short stretch up to half of the cycles judged may be low
        std::sort(scatter.begin(), scatter.end());
        const double limit = std::max(scatter.size() <= 12 ? 17 * scatter[(scatter.size() - 1) / 3] : 11 * middle(scatter), 0.005);
        for (const Judged &j : judged) found[j.k] = j.bothSides && std::abs(j.joint) > limit;
        return found;
    };
    const auto fromParabola = [&](int k, const Flags &out) {   // NaN: too few neighbours
        Side l, r;
        if (!sides(k, out, l, r)) return kNaN;
        const QVector<double> nx = l.x + r.x, ny = l.y + r.y;
        double s1 = 0, s2 = 0, s3 = 0, s4 = 0, t0 = 0, t1 = 0, t2 = 0;
        const double s0 = double(nx.size());
        for (int q = 0; q < nx.size(); ++q) {
            const double d = nx[q] - x[k], d2 = d * d;
            s1 += d, s2 += d2, s3 += d2 * d, s4 += d2 * d2, t0 += ny[q], t1 += d * ny[q], t2 += d2 * ny[q];
        }
        const double det = s0 * (s2 * s4 - s3 * s3) - s1 * (s1 * s4 - s2 * s3) + s2 * (s1 * s3 - s2 * s2);
        const double at0 = t0 * (s2 * s4 - s3 * s3) - s1 * (t1 * s4 - t2 * s3) + s2 * (t1 * s3 - t2 * s2);
        return y[k] - at0 / det;   // its value at the cycle itself (Cramer's rule)
    };
    QVector<double> from(n);   // of the last search: how far each cycle lies from its parabola
    const auto search = [&](int most) {
        Flags off(n, false);
        for (int pass = 0; pass < 6; ++pass) {
            Flags trial = off;
            for (int more = 0; more < 4; ++more) {   // the middle one of three low cycles shows first, then the others
                const Flags found = candidates(trial, most);
                if (!found.contains(true)) break;
                for (int k = 0; k < n; ++k) if (found[k]) trial[k] = true;
            }
            QVector<double> scatter;
            for (int k = 0; k < n; ++k) {
                from[k] = fromParabola(k, trial);
                if (!trial[k] && std::isfinite(from[k])) scatter << std::abs(from[k]);
            }
            const double limit = std::max(scatter.isEmpty() ? 0.0 : 4 * 1.4826 * middle(scatter), 0.005);
            Flags now(n, false);
            for (int k = 0; k < n; ++k) now[k] = trial[k] && std::abs(from[k]) > limit;
            if (now == off) break;
            off = now;
        }
        return off;
    };
    // a good cycle between two pairs of low ones looks high beside them, but not against the trend through seven
    // and through twelve neighbours a side of which the half that fits worst is left out: then the search is made with seven, which finds
    // the pairs
    const auto wide = [&](int k, const Flags &off, int most) {
        int first = k, last = k;   // the cycles named together with this one do not vouch for it
        while (first > 0 && off[first - 1]) --first;
        while (last + 1 < n && off[last + 1]) ++last;
        QVector<int> all;
        for (int q = std::max(0, k - most); q <= std::min(n - 1, k + most); ++q) if (q < first || q > last) all << q;
        if (all.size() < 5) return from[k];
        const int kept = std::max(4, (int(all.size()) + 1) / 2);
        // first a straight line of medians (four low ones beside the cycle do not bend it), then parabolas
        QVector<double> v;
        for (int p = 0; p < all.size(); ++p)
            for (int q = p + 1; q < all.size(); ++q) v << (y[all[q]] - y[all[p]]) / (x[all[q]] - x[all[p]]);
        double b = middle(v), c = 0;
        v.clear();
        for (int q : all) v << y[q] - b * (x[q] - x[k]);
        double a = middle(v);
        for (int round = 0; round < 4; ++round) {
            const auto miss = [&](int q) {
                const double d = x[q] - x[k];
                return std::abs(y[q] - (a + b * d + c * d * d));
            };
            std::stable_sort(all.begin(), all.end(), [&](int p, int q) { return miss(p) < miss(q); });
            double s[5] = {}, t[3] = {};
            for (int j = 0; j < kept; ++j) {
                const double d = x[all[j]] - x[k];
                double pw = 1;
                for (int e = 0; e < 5; ++e, pw *= d) {
                    s[e] += pw;
                    if (e < 3) t[e] += pw * y[all[j]];
                }
            }
            const double det = s[0] * (s[2] * s[4] - s[3] * s[3]) - s[1] * (s[1] * s[4] - s[2] * s[3]) + s[2] * (s[1] * s[3] - s[2] * s[2]);
            if (!(std::abs(det) > 1e-9)) break;
            a = (t[0] * (s[2] * s[4] - s[3] * s[3]) - s[1] * (t[1] * s[4] - t[2] * s[3]) + s[2] * (t[1] * s[3] - t[2] * s[2])) / det;
            b = (s[0] * (t[1] * s[4] - t[2] * s[3]) - t[0] * (s[1] * s[4] - s[2] * s[3]) + s[2] * (s[1] * t[2] - s[2] * t[1])) / det;
            c = (s[0] * (s[2] * t[2] - s[3] * t[1]) - s[1] * (s[1] * t[2] - s[2] * t[1]) + t[0] * (s[1] * s[3] - s[2] * s[2])) / det;
        }
        return y[k] - a;
    };
    const auto wrong = [&](const Flags &off) {
        Flags bad(n, false);
        for (int k = 0; k < n; ++k) {
            if (!off[k]) continue;
            for (int most : {7, 12}) {   // other low cycles may fill one of them
                const double far = wide(k, off, most);
                bad[k] = bad[k] || far * from[k] <= 0 || std::abs(far) < std::max(std::abs(from[k]) / 4, 0.005);
            }
        }
        return bad;
    };
    const auto withoutSteps = [&](Flags off) {   // four or more in a row are a level of their own
        for (int k = 0; k < n;) {
            int end = k;
            while (end < n && off[end]) ++end;
            if (end - k > 3) for (int q = k; q < end; ++q) off[q] = false;
            k = end + 1;
        }
        return off;
    };
    Flags off = withoutSteps(search(3));
    if (const Flags bad = wrong(off); bad.contains(true)) {
        Flags other = withoutSteps(search(7));
        const Flags badOther = wrong(other);
        for (int k = 0; k < n; ++k) {
            other[k] = other[k] && !badOther[k];
            off[k] = off[k] && !bad[k];
        }
        if (other.contains(true)) off = other;
    }
    QVector<int> cycles;
    for (int k = 0; k < n; ++k) if (off[k]) cycles << int(x[k]);
    return cycles;
}

Result cycling(const CyclingInput &in, CyclingDetail *detail) {
    Result r;
    CyclingDetail det;
    const CyclerData &d = in.data;
    for (const QString &a : d.assumptions) r.findings << make(Finding::Note, a);
    const int n = d.size();
    if (n < 2 || !hasCyclingColumns(d)) {
        r.findings << make(Finding::Stop, in.running ? QStringLiteral("No cycling data yet.") : QStringLiteral("No cycling data in this file."));
        if (detail) *detail = det;
        return r;
    }
    det.massG = in.massG > 0 ? in.massG : d.activeMassG;
    // the mass: entered here against the file's, and against a mass the cell's name or remarks mention ("NaCoO2 2mg")
    // (the GUI's field holds 0.01 mg: a difference within its rounding is the file's mass)
    if (in.massG > 0 && d.activeMassG > 0 && std::abs(in.massG / d.activeMassG - 1) > 1e-3 && std::abs(in.massG - d.activeMassG) > 6e-6)
        r.findings << make(Finding::Note, QStringLiteral("Active mass %1 mg entered here; the file says %2 mg.")
                                              .arg(in.massG * 1e3, 0, 'g', 4).arg(d.activeMassG * 1e3, 0, 'g', 4));
    {
        static const QRegularExpression mg(QStringLiteral("(\\d+(?:[.,]\\d+)?)\\s*mg\\b"), QRegularExpression::CaseInsensitiveOption);
        QStringList said;
        for (const QString &text : {d.remarks, d.barcode, QFileInfo(d.path).completeBaseName()}) {
            auto it = mg.globalMatch(text);
            while (it.hasNext()) {
                const double m = it.next().captured(1).replace(QLatin1Char(','), QLatin1Char('.')).toDouble() / 1e3;   // g
                const QString t = QStringLiteral("%1 mg").arg(m * 1e3, 0, 'g', 4);
                if (m > 0 && (det.massG <= 0 || std::abs(m / det.massG - 1) > 0.02) && !said.contains(t)) said << t;
            }
        }
        if (!said.isEmpty())
            r.findings << make(Finding::Note,
                               det.massG > 0 ? QStringLiteral("The cell's name or remarks say %1, but the active mass used is %2 mg.")
                                                   .arg(said.join(QStringLiteral(", "))).arg(det.massG * 1e3, 0, 'g', 4)
                                             : QStringLiteral("The cell's name or remarks say %1, but no active mass is given.").arg(said.join(QStringLiteral(", "))),
                               QStringLiteral("Check which is right and enter the active mass: specific capacities scale with it."));
    }
    const QVector<Run> rs = runs(d);

    // ---- per cycle: the charge and discharge passed, energies, currents
    QMap<int, CycleRow> rows;
    QMap<int, bool> sawCharge, sawDischarge, firstSet;
    QMap<int, double> mainQCharge, mainQDischarge;   // the largest step of each half: its current is the cycle's
    for (const Run &u : rs) {
        const bool ch = isCharge(u.kind), dis = isDischarge(u.kind);
        if (!ch && !dis) continue;
        CycleRow &row = rows[u.cycle];
        row.cycle = u.cycle;
        if (!firstSet.value(u.cycle)) {
            row.chargeFirst = ch;
            row.tStart = d.t[u.a];
            firstSet[u.cycle] = true;
        }
        row.tEnd = d.t[u.b];
        double q = 0, e = 0, maxI = 0;
        for (int k = u.a; k <= u.b; ++k) {
            q = std::max(q, std::abs(ch ? d.qCharge.value(k) : d.qDischarge.value(k)));
            e = std::max(e, std::abs(ch ? d.eCharge.value(k) : d.eDischarge.value(k)));
            maxI = std::max(maxI, std::abs(d.i[k]));
        }
        // the constant-current part: within 5 % of the step's largest current
        QVector<double> cc;
        double qCv = 0, vTop = 0;
        for (int k = u.a; k <= u.b; ++k) vTop = std::max(vTop, d.v[k]);
        for (int k = u.a; k <= u.b; ++k) {
            if (std::abs(d.i[k]) >= 0.95 * maxI) cc << std::abs(d.i[k]);
            else if (u.kind == CycStep::CccvCharge && k > u.a && d.v[k] >= vTop - 0.005) qCv += std::max(0.0, std::abs(d.qCharge.value(k)) - std::abs(d.qCharge.value(k - 1)));
        }
        if (u.kind == CycStep::CvCharge) qCv = q;
        if (ch) {
            row.qCharge += q, row.eCharge += e;
            if (u.kind != CycStep::CvCharge && !cc.isEmpty() && q > mainQCharge.value(u.cycle, -1)) row.iCharge = median(cc), mainQCharge[u.cycle] = q;
            if (u.kind == CycStep::CccvCharge || u.kind == CycStep::CvCharge)
                row.cvShare = (std::isfinite(row.cvShare) ? row.cvShare : 0) + qCv;   // Ah for now
            sawCharge[u.cycle] = sawCharge.value(u.cycle) || q > 0;
        } else {
            row.qDischarge += q, row.eDischarge += e;
            if (u.kind != CycStep::CvDischarge && !cc.isEmpty() && q > mainQDischarge.value(u.cycle, -1)) row.iDischarge = median(cc), mainQDischarge[u.cycle] = q;
            sawDischarge[u.cycle] = sawDischarge.value(u.cycle) || q > 0;
        }
    }
    bool firstDone = false;
    for (CycleRow &row : rows) {
        if (row.qCharge <= 0 && row.qDischarge <= 0) continue;
        row.complete = sawCharge.value(row.cycle) && sawDischarge.value(row.cycle);
        row.cvShare = row.qCharge > 0 && std::isfinite(row.cvShare) ? row.cvShare / row.qCharge : kNaN;
        row.vCharge = row.qCharge > 0 && row.eCharge > 0 ? row.eCharge / row.qCharge : kNaN;
        row.vDischarge = row.qDischarge > 0 && row.eDischarge > 0 ? row.eDischarge / row.qDischarge : kNaN;
        if (row.complete) {
            const double qin = row.chargeFirst ? row.qCharge : row.qDischarge, qout = row.chargeFirst ? row.qDischarge : row.qCharge;
            const double ein = row.chargeFirst ? row.eCharge : row.eDischarge, eout = row.chargeFirst ? row.eDischarge : row.eCharge;
            row.ce = qin > 0 ? qout / qin : kNaN;
            row.ee = ein > 0 && eout > 0 ? eout / ein : kNaN;
        }
        det.rows << row;
    }
    // the last cycle: still running, or cut short (its second half far below the cycle before): not a cycle to report
    if (det.rows.size() >= 1 && det.rows.last().complete) {
        CycleRow &l = det.rows.last();
        const double out = l.chargeFirst ? l.qDischarge : l.qCharge;
        double prev = 0;
        for (int k = int(det.rows.size()) - 2; k >= 0 && prev <= 0; --k)
            if (det.rows[k].complete) prev = det.rows[k].chargeFirst ? det.rows[k].qDischarge : det.rows[k].qCharge;
        if (in.running && l.cycle == d.cycle.last()) {
            l.complete = false;
            l.ce = l.ee = kNaN;
        } else if (!in.running && prev > 0 && out < 0.9 * prev) {
            l.complete = false;
            l.ce = l.ee = kNaN;
            r.findings << make(Finding::Note, QStringLiteral("The last cycle (%1) ends early, part-way through its second half: it is "
                                                             "left out.").arg(l.cycle));
        }
    }
    // the test's direction: that of its first complete cycle (a lone discharge before it, as BTS's cycle 1 often is when
    // the cell is first brought down, says nothing about how the cycles run); else that of the first cycle
    for (const CycleRow &row : det.rows)
        if (!firstDone && row.complete) det.chargeFirst = row.chargeFirst, firstDone = true;
    if (!firstDone && !det.rows.isEmpty()) det.chargeFirst = det.rows.first().chargeFirst;
    QVector<int> complete;
    for (int k = 0; k < det.rows.size(); ++k)
        if (det.rows[k].complete) complete << k;
    if (complete.isEmpty()) {
        if (in.running)
            r.findings << make(Finding::Stop, QStringLiteral("No complete cycle (a charge and a discharge) yet."),
                               QStringLiteral("Results appear once a full cycle is in."));
        else
            r.findings << make(Finding::Stop, QStringLiteral("No complete cycle (a charge and a discharge) in this file."),
                               QStringLiteral("Open a file with at least one full cycle."));
        if (detail) *detail = det;
        return r;
    }

    // the capacity that counts: what comes back out (the second half of each cycle)
    // one quantity for the whole test, in the test's direction (a cycle that runs the other way, after a pause or a
    // changed schedule, still reports the same half: retention and fade never mix charge with discharge)
    auto cap = [&](const CycleRow &row) { return det.chargeFirst ? row.qDischarge : row.qCharge; };
    auto firstHalfI = [&](const CycleRow &row) { return det.chargeFirst ? row.iDischarge : row.iCharge; };
    const QString outName = det.chargeFirst ? QStringLiteral("discharge") : QStringLiteral("charge");
    {
        QStringList other;
        for (const CycleRow &row : det.rows)
            if (row.complete && row.chargeFirst != det.chargeFirst) other << QString::number(row.cycle);
        if (!other.isEmpty())
            r.findings << make(Finding::Note,
                               QStringLiteral("%1 %2 the other way round (%3 first); capacities are the %4 capacity "
                                              "throughout, the coulombic efficiency follows each cycle's own order.")
                                   .arg(other.size() == 1 ? QStringLiteral("Cycle") : QStringLiteral("Cycles"),
                                        (other.size() > 8 ? other.mid(0, 8).join(QStringLiteral(", ")) + QStringLiteral(", …")
                                                          : other.join(QStringLiteral(", "))) +
                                            (other.size() == 1 ? QStringLiteral(" runs") : QStringLiteral(" run")),
                                        det.chargeFirst ? QStringLiteral("discharge") : QStringLiteral("charge"), outName));
    }

    // ---- rate steps: the current changes by more than 15 % from one complete cycle to the next
    for (int j = 1; j < complete.size(); ++j) {
        const double a = firstHalfI(det.rows[complete[j - 1]]), b = firstHalfI(det.rows[complete[j]]);
        if (a > 0 && b > 0 && std::abs(b / a - 1) > 0.15) det.rateBreaks << det.rows[complete[j]].cycle;
    }
    auto segment = [&](int cycle) {   // which stretch at one current a cycle belongs to (0 before the first change)
        int s = 0;
        for (int c : det.rateBreaks) s += cycle >= c;
        return s;
    };

    // ---- reference and retention
    auto sameRate = [&](const CycleRow &a, const CycleRow &b) {
        const double x = firstHalfI(a), y = firstHalfI(b);
        return !(x > 0) || !(y > 0) || std::abs(y / x - 1) <= 0.15;
    };
    int ref = -1;
    if (in.referenceCycle > 0)
        for (int k : complete)
            if (det.rows[k].cycle == in.referenceCycle) ref = k;
    if (ref < 0) {
        if (in.referenceCycle > 0)
            r.findings << make(Finding::Warning, QStringLiteral("Cycle %1 is not a complete cycle: retention is relative to the "
                                                                "first complete cycle after formation.").arg(in.referenceCycle));
        // the first complete cycle after formation: leading cycles of the first stretch at one current whose coulombic
        // efficiency lies far below the typical one at that current (below 0.9 × the median of the later cycles), or
        // above 105 % (the cell was not empty or full at the start) are formation, not a capacity to compare with
        ref = complete.first();
        QVector<double> later;
        for (int j = 1; j < complete.size(); ++j)
            if (sameRate(det.rows[complete.first()], det.rows[complete[j]]) && std::isfinite(det.rows[complete[j]].ce))
                later << det.rows[complete[j]].ce;
        const double typical = median(later);
        if (later.size() >= 3 && typical > 0) {
            auto formation = [&](const CycleRow &row) { return !std::isfinite(row.ce) || row.ce > 1.05 || row.ce < 0.9 * typical; };
            int j = 0;
            while (j < complete.size() && !(j > 0 && det.rateBreaks.contains(det.rows[complete[j]].cycle)) && formation(det.rows[complete[j]])) ++j;
            const bool found = j < complete.size() && !(j > 0 && det.rateBreaks.contains(det.rows[complete[j]].cycle));
            if (!found) {   // efficiency far below typical through the whole first stretch: the first defined cycle
                j = 0;
                while (j + 1 < complete.size() && det.rows[complete[j]].ce > 1.05 && !det.rateBreaks.contains(det.rows[complete[j + 1]].cycle)) ++j;
            }
            ref = complete[j];
            if (j > 0) {
                double lo = INFINITY, hi = -INFINITY;
                for (int q = 0; q < j; ++q) lo = std::min(lo, det.rows[complete[q]].ce), hi = std::max(hi, det.rows[complete[q]].ce);
                const QString range = lo == hi ? QStringLiteral("%1 %").arg(lo * 100, 0, 'f', 0)
                                               : QStringLiteral("%1–%2 %").arg(lo * 100, 0, 'f', 0).arg(hi * 100, 0, 'f', 0);
                const QString before = j == 1 ? QStringLiteral("cycle %1").arg(det.rows[complete.first()].cycle)
                                              : QStringLiteral("cycles %1–%2").arg(det.rows[complete.first()].cycle).arg(det.rows[complete[j - 1]].cycle);
                if (found)
                    r.findings << make(Finding::Note,
                                       QStringLiteral("Retention is relative to cycle %1, the first complete cycle after formation (%2: "
                                                      "coulombic efficiency %3, the test's typical %4 % at this current).")
                                           .arg(det.rows[ref].cycle).arg(before, range).arg(typical * 100, 0, 'f', 1),
                                       QStringLiteral("To measure against another cycle: set Reference below the plot."));
                else
                    r.findings << make(Finding::Note,
                                       QStringLiteral("Retention is relative to cycle %1 (%2: coulombic efficiency above 105 %, the cell "
                                                      "was not empty or full at the start).").arg(det.rows[ref].cycle).arg(before));
            }
            if (!found) {
                double hi = -INFINITY;
                int last = 0;
                for (int q = 0; q < complete.size() && !(q > 0 && det.rateBreaks.contains(det.rows[complete[q]].cycle)); ++q)
                    hi = std::max(hi, det.rows[complete[q]].ce <= 1.05 ? det.rows[complete[q]].ce : -INFINITY), last = det.rows[complete[q]].cycle;
                r.findings << make(Finding::Warning,
                                   QStringLiteral("The coulombic efficiency stays far below the test's typical %1 % up to cycle %2 (at "
                                                  "most %3 %): formation is not over before the current changes, so no cycle is a clean "
                                                  "reference.").arg(typical * 100, 0, 'f', 1).arg(last).arg(hi * 100, 0, 'f', 0),
                                   QStringLiteral("Read retention with care, or set a later Reference below the plot."));
            }
        }
    }
    // activation: the capacity first rises for some cycles, then fades (24-2-8: 0.2514 -> 0.256 by cycle 15, then down).
    // The fade starts at the top of the rise, so "after formation" is the capacity maximum (a running median of five
    // cycles, so one high cycle does not decide it), when the rise is clear and the capacity falls after it
    if (in.referenceCycle <= 0) {
        const int p0 = int(complete.indexOf(ref));
        QVector<int> st;
        for (int j = p0; j < complete.size(); ++j) {
            if (j > p0 && det.rateBreaks.contains(det.rows[complete[j]].cycle)) break;
            if (cap(det.rows[complete[j]]) > 0) st << complete[j];
        }
        if (st.size() >= 10) {
            QVector<double> sm(st.size());
            for (int j = 0; j < st.size(); ++j) {
                QVector<double> w;
                for (int k = std::max(0, j - 2); k <= std::min(int(st.size()) - 1, j + 2); ++k) w << cap(det.rows[st[k]]);
                sm[j] = median(w);
            }
            const int top = int(std::max_element(sm.begin(), sm.end()) - sm.begin());
            const double rise = sm[top] / cap(det.rows[ref]) - 1, fall = 1 - sm.last() / sm[top];
            if (top >= 3 && top + 3 < st.size() && rise > 0.005 && fall > 0.002) {
                const int before = det.rows[ref].cycle;
                ref = st[top];
                r.findings << make(Finding::Note,
                                   QStringLiteral("Activation: the capacity rises by %1 % from cycle %2 to cycle %3, then fades. Retention "
                                                  "and fade are relative to cycle %3, the top of the rise.")
                                       .arg(rise * 100, 0, 'f', 1).arg(before).arg(det.rows[ref].cycle),
                                   QStringLiteral("To measure against another cycle: set Reference below the plot."));
            }
        }
    }
    det.referenceCycle = det.rows[ref].cycle;
    const QString refName = in.referenceCycle > 0 && det.rows[ref].cycle == in.referenceCycle
                                ? QStringLiteral("cycle %1").arg(det.referenceCycle)
                                : QStringLiteral("cycle %1, after formation").arg(det.referenceCycle);
    const double qRef = cap(det.rows[ref]);
    // retention compares cycles at the reference cycle's current only (in a rate test the others measure the rate)
    auto atRefRate = [&](const CycleRow &row) { return sameRate(det.rows[ref], row); };
    for (CycleRow &row : det.rows)
        if (row.complete && qRef > 0 && atRefRate(row)) row.retention = cap(row) / qRef;

    // ---- interruptions: a pause in the records far longer than the test's rhythm
    {
        QVector<double> dts;
        for (int k = 1; k < n; ++k)
            if (d.t[k] > d.t[k - 1]) dts << d.t[k] - d.t[k - 1];
        const double typical = median(dts);
        const double limit = std::max(900.0, 30 * (std::isfinite(typical) ? typical : 30));
        for (int k = 1; k < n; ++k) {
            const double dt = d.t[k] - d.t[k - 1];
            const bool pauseStep = d.kind[k] == CycStep::Pause && d.kind[k - 1] != CycStep::Pause;
            // a long rest is a step of its own and expected; a gap inside a step or between steps is not
            if (dt > limit && !(d.kind[k] == CycStep::Rest && d.kind[k - 1] == CycStep::Rest && d.stepT.value(k) > d.stepT.value(k - 1)))
                det.gaps << CyclingDetail::Gap{d.t[k - 1], dt, d.cycle[k]};
            else if (pauseStep)
                det.gaps << CyclingDetail::Gap{d.t[k - 1], 0, d.cycle[k]};
        }
        for (const auto &g : det.gaps)
            r.findings << make(Finding::Warning,
                               g.length > 0 ? QStringLiteral("The test was interrupted for %1 in cycle %2.").arg(hours(g.length)).arg(g.cycle)
                                            : QStringLiteral("The test was paused in cycle %1.").arg(g.cycle),
                               QStringLiteral("The cell relaxes during a pause: the capacity of the next cycle or two can jump. "
                                              "Report fade over cycles away from the pause, or say where it was."));
    }

    // ---- efficiency
    const CycleRow &first = det.rows[complete.first()];
    if (std::isfinite(first.ce) && first.ce > 1.05)
        r.findings << make(Finding::Warning,
                           QStringLiteral("First-cycle coulombic efficiency %1 %: more charge came out than went in, so the cell "
                                          "was not empty (or full) when the cycle started.").arg(first.ce * 100, 0, 'f', 0),
                           QStringLiteral("Do not report this first-cycle efficiency; start the test from a defined state of "
                                          "charge."));
    else if (std::isfinite(first.ce))
        r.findings << make(Finding::Note,
                           QStringLiteral("First-cycle coulombic efficiency %1 %").arg(first.ce * 100, 0, 'f', 1) +
                               (first.ce < 0.9 ? QStringLiteral(": charge lost to forming the surface layer (SEI) and to "
                                                                "irreversible reactions, normal for a new cell.")
                                               : QStringLiteral(".")));
    {
        QVector<double> later;
        for (int j = 1; j < complete.size(); ++j)
            if (std::isfinite(det.rows[complete[j]].ce)) later << det.rows[complete[j]].ce;
        const double mce = median(later);
        int over = 0;
        for (double c : later) over += c > 1.005;
        if (later.size() >= 3 && over > later.size() / 2)
            r.findings << make(Finding::Warning,
                               QStringLiteral("Coulombic efficiency above 100 % (median %1 %): more charge comes out than went in.")
                                   .arg(mce * 100, 0, 'f', 2),
                               QStringLiteral("Common causes: a cycle counted from discharge to charge for a cell that starts "
                                              "charged, a shuttle reaction, or a current offset in the channel. Check which half "
                                              "starts the cycle."));
        // below 95 % more than one part in twenty of the charge is lost every cycle: poor for any chemistry (good
        // lithium- and sodium-ion cells reach 99.5–99.9 % after formation; 95–99.5 % is common for half cells at slow
        // rates and new materials, and is stated as a note)
        else if (later.size() >= 3 && mce < 0.95)
            r.findings << make(Finding::Warning,
                               QStringLiteral("Coulombic efficiency is poor: median %1 % after the first cycle, so %2 % of the charge "
                                              "is lost to side reactions every cycle.").arg(mce * 100, 0, 'f', 1).arg((1 - mce) * 100, 0, 'f', 1),
                               QStringLiteral("The cell will fade; check the electrolyte (and its amount), the upper cut-off voltage "
                                              "and moisture."));
        else if (later.size() >= 3 && mce < 0.995)
            r.findings << make(Finding::Note,
                               QStringLiteral("Coulombic efficiency after the first cycle: median %1 % (%2 % of the charge lost per "
                                              "cycle).").arg(mce * 100, 0, 'f', 1).arg((1 - mce) * 100, 0, 'f', 1));
        else if (later.size() >= 3)
            r.findings << make(Finding::Note, QStringLiteral("Coulombic efficiency after the first cycle: median %1 %.").arg(mce * 100, 0, 'f', 2));
    }
    // the same per current (a rate test): a slow block can lose a tenth of its charge every cycle while fast blocks
    // near 100 % pull the overall median up
    if (!det.rateBreaks.isEmpty() && complete.size() > 1) {
        struct Block { double i; QVector<double> ce; int first, last; };
        QVector<Block> blocks;
        for (int j = 1; j < complete.size(); ++j) {
            const CycleRow &row = det.rows[complete[j]];
            const double x = firstHalfI(row);
            if (!(x > 0) || !std::isfinite(row.ce) || row.ce > 1.05 || det.rateBreaks.contains(row.cycle)) continue;
            Block *b = nullptr;
            for (Block &q : blocks) if (std::abs(x / q.i - 1) <= 0.15) b = &q;
            if (!b) blocks << Block{x, {}, row.cycle, row.cycle}, b = &blocks.last();
            b->ce << row.ce, b->last = row.cycle;
        }
        const Block *worst = nullptr;
        double wm = 1;
        for (const Block &b : blocks)
            if (b.ce.size() >= 5 && median(b.ce) < wm) wm = median(b.ce), worst = &b;
        double all = 0;
        {
            QVector<double> later;
            for (int j = 1; j < complete.size(); ++j) if (std::isfinite(det.rows[complete[j]].ce)) later << det.rows[complete[j]].ce;
            all = median(later);
        }
        if (worst && wm < 0.95 && !(all < 0.95))
            r.findings << make(Finding::Warning,
                               QStringLiteral("Coulombic efficiency is poor at %1 mA: median %2 % over %3 cycles (cycles %4–%5), so %6 % "
                                              "of the charge is lost to side reactions every cycle at that current.")
                                   .arg(worst->i * 1e3, 0, 'g', 3).arg(wm * 100, 0, 'f', 1).arg(worst->ce.size())
                                   .arg(worst->first).arg(worst->last).arg((1 - wm) * 100, 0, 'f', 1),
                               QStringLiteral("Slow cycles show side reactions most (electrolyte decomposition, a shuttle); check the "
                                              "electrolyte, the upper cut-off voltage and moisture."));
    }

    // ---- sudden capacity jumps (not part of a trend): more than 5 % from one cycle to the next at the same current
    // (the first two cycles after a change of current settle and are left out, like the first cycle of the test)
    for (int j = 1; j < complete.size(); ++j) {
        const CycleRow &a = det.rows[complete[j - 1]], &b = det.rows[complete[j]];
        if (det.rateBreaks.contains(b.cycle) || det.rateBreaks.contains(a.cycle) ||
            (j >= 2 && det.rateBreaks.contains(det.rows[complete[j - 2]].cycle)))
            continue;
        const double qa = cap(a), qb = cap(b);
        if (qa > 0 && std::abs(qb / qa - 1) > 0.05 && j > 1)
            r.findings << make(Finding::Note,
                               QStringLiteral("The %1 capacity changes by %2 % from cycle %3 to %4.").arg(outName)
                                   .arg((qb / qa - 1) * 100, 0, 'f', 0).arg(a.cycle).arg(b.cycle),
                               QStringLiteral("A jump at one current usually means a pause, a temperature change or a contact "
                                              "problem, not the material."));
    }

    // ---- fade: over the last stretch at one current (from the last rate change), at least five cycles
    int stretchFrom = 0, stretchTo = 0;   // indices into complete: the stretch the fade is taken over
    {
        // the stretches at one current, from the reference on; the last with five cycles at the reference current
        // (a short final block, e.g. a repeat after a rate test, gives way to the one before)
        const int refPos = int(complete.indexOf(ref));
        QVector<int> starts{refPos};
        for (int j = refPos + 1; j < complete.size(); ++j)
            if (det.rateBreaks.contains(det.rows[complete[j]].cycle)) starts << j;
        int from = refPos, to = int(complete.size());
        QVector<double> x, y;
        for (int sIdx = int(starts.size()) - 1; sIdx >= 0; --sIdx) {
            from = starts[sIdx], to = sIdx + 1 < starts.size() ? starts[sIdx + 1] : int(complete.size());
            int a = from;
            if (a == 0 && complete.size() > 1 && in.referenceCycle <= 0 && ref == complete.first()) a = 1;   // the first cycle left out
            x.clear(), y.clear();
            for (int j = a; j < to; ++j) {
                const CycleRow &row = det.rows[complete[j]];
                if (det.rateBreaks.contains(row.cycle)) continue;   // the first cycle at a new current: a transition
                if (std::isfinite(row.retention) && atRefRate(row)) x << row.cycle, y << row.retention;
            }
            if (x.size() >= 5) break;
        }
        const bool fromRef = from == refPos;   // the stretch starts at the reference cycle
        stretchFrom = from, stretchTo = to;
        if (x.size() >= 5) {
            // the average over the stretch: the mean of its first three cycles against the mean of its last three. A
            // straight-line fit would weigh the long slow tail and hide a steep start
            // when the stretch starts at the reference, it is the start itself (retention 1 by definition)
            const int m = 3, k = int(x.size());
            double x0 = 0, y0 = 0, x1 = 0, y1 = 0, v0 = 0, v1 = 0;
            for (int j = 0; j < m; ++j) x0 += x[j] / m, y0 += y[j] / m, x1 += x[k - 1 - j] / m, y1 += y[k - 1 - j] / m;
            for (int j = 0; j < m; ++j) v0 += std::pow(y[j] - y0, 2), v1 += std::pow(y[k - 1 - j] - y1, 2);
            if (fromRef) x0 = det.referenceCycle, y0 = 1, v0 = 0;
            det.fadePerCycle = (y0 - y1) / (x1 - x0);
            det.fadeErr = std::sqrt((v0 + v1) / (m - 1) / m) / (x1 - x0);
            det.fadeFrom = fromRef ? det.referenceCycle : int(x.first()), det.fadeTo = int(x.last());
        }
        // the first cycle below 80 % that stays below: the next three cycles at the reference current are below too
        QVector<int> refRows;
        for (int k : complete)
            if (std::isfinite(det.rows[k].retention) && det.rows[k].cycle > det.referenceCycle) refRows << k;
        for (int j = 0; j < refRows.size(); ++j) {
            if (!(det.rows[refRows[j]].retention < 0.8)) continue;
            bool stays = true;
            for (int q = j + 1; q < std::min(int(refRows.size()), j + 4); ++q) stays &= det.rows[refRows[q]].retention < 0.8;
            if (stays) {
                det.cyclesTo80 = det.rows[refRows[j]].cycle;
                const int prev = j > 0 ? det.rows[refRows[j - 1]].cycle : det.referenceCycle;
                if (det.cyclesTo80 - prev > 1) det.cyclesTo80After = prev;
                break;
            }
        }
        if (!det.cyclesTo80 && det.fadePerCycle > 0 && !x.isEmpty()) {
            const double lastRet = y.last();
            const double ahead = (lastRet - 0.8) / det.fadePerCycle;
            // extrapolate at most as far again as the cycles measured
            if (ahead > 0 && ahead < x.last() - x.first() + 1) det.cyclesTo80Extrapolated = int(std::ceil(x.last() + ahead));
        }
    }

    // ---- fade models: retention against cycle number at the reference current (formation cycle left out), four
    // shapes compared by AIC; the best gives cycles to 80 % with its uncertainty. The shape says something: √n is
    // typical of surface-layer (SEI) growth, an accelerating power law (z > 1) of a "knee" coming
    {
        QVector<double> x, y;
        for (int j = stretchFrom; j < stretchTo; ++j) {   // one current only: never across a rate step
            const CycleRow &row = det.rows[complete[j]];
            if (row.cycle < det.referenceCycle) continue;                                     // formation
            if (det.rateBreaks.contains(row.cycle)) continue;                                   // a transition cycle
            if (j == 0 && complete.size() > 6 && in.referenceCycle <= 0) continue;              // the first cycle
            if (std::isfinite(row.retention)) x << row.cycle, y << row.retention;
        }
        if (x.size() >= 8) {
            const double n0 = x.first();
            struct Def { const char *name, *formula; std::function<double(const QVector<double> &, double)> f; QVector<double> p0, lo, hi; };
            const QVector<Def> defs = {
                {"linear", "R = a − b·n", [n0](const QVector<double> &p, double n) { return p[0] - p[1] * (n - n0); }, {1, 0.001}, {}, {}},
                {"square root", "R = a − b·√n", [n0](const QVector<double> &p, double n) { return p[0] - p[1] * std::sqrt(std::max(0.0, n - n0)); },
                 {1, 0.01}, {}, {}},
                {"power law", "R = a − b·nᶻ", [n0](const QVector<double> &p, double n) { return p[0] - p[1] * std::pow(std::max(0.0, n - n0), p[2]); },
                 {1, 0.001, 1}, {-INFINITY, -INFINITY, 0.2}, {INFINITY, INFINITY, 3}},
                {"exponential", "R = a·e^(−b·n)", [n0](const QVector<double> &p, double n) { return p[0] * std::exp(-p[1] * (n - n0)); }, {1, 0.001}, {}, {}}};
            const double span = x.last() - x.first();
            for (const Def &df : defs) {
                FadeModel m;
                m.name = QString::fromUtf8(df.name);
                m.formula = QString::fromUtf8(df.formula);
                m.n0 = n0;
                m.fit = lsqFit(df.f, x, y, df.p0, df.lo, df.hi);
                if (!m.fit.ok) continue;
                // where it crosses 80 %: searched up to twice the cycles measured beyond the last (no further: the
                // shape is not known beyond the data)
                auto cross = [&](const QVector<double> &p) {
                    if (df.f(p, x.last()) < 0.8) {
                        for (double n = x.first(); n <= x.last(); n += 0.25)
                            if (df.f(p, n) < 0.8) return n;
                    }
                    for (double n = x.last(); n <= x.last() + 2 * span; n += 0.25)
                        if (df.f(p, n) < 0.8) return n;
                    return kNaN;
                };
                m.cyclesTo80 = cross(m.fit.p);
                if (std::isfinite(m.cyclesTo80)) {   // uncertainty: the crossing with each parameter moved by its error
                    double var = 0;
                    for (int j = 0; j < m.fit.p.size(); ++j) {
                        QVector<double> q = m.fit.p;
                        q[j] += m.fit.err[j];
                        const double c2 = cross(q);
                        var += std::pow(std::isfinite(c2) ? c2 - m.cyclesTo80 : 2 * span, 2);
                    }
                    m.cyclesTo80Err = std::sqrt(var);
                }
                det.models << m;
            }
            std::sort(det.models.begin(), det.models.end(), [](const FadeModel &a, const FadeModel &b) { return a.fit.aic() < b.fit.aic(); });
            for (FadeModel &m : det.models) m.dAic = m.fit.aic() - det.models.first().fit.aic();
            det.fitCycles = x, det.fitRetention = y;
            if (!det.models.isEmpty()) {
                const FadeModel &b = det.models.first();
                det.outliers = offTrend(x, y);
                QString alt;
                for (int k = 1; k < det.models.size(); ++k)
                    if (det.models[k].dAic < 2) alt += (alt.isEmpty() ? QString() : QStringLiteral(", ")) + det.models[k].name;
                r.findings << make(Finding::Note,
                                   QStringLiteral("Fade follows %4 %1 shape best (%2)%3.").arg(b.name, b.formula)
                                       .arg(alt.isEmpty() ? QString() : QStringLiteral("; %1 fits about as well").arg(alt))
                                       .arg(b.name.startsWith(QLatin1Char('e')) ? QStringLiteral("an") : QStringLiteral("a")),
                                   b.name == QLatin1String("square root") ? QStringLiteral("A √n fade is typical of a growing surface layer (SEI).")
                                   : b.name == QLatin1String("power law") && b.fit.p.value(2) > 1.2
                                       ? QStringLiteral("The fade accelerates (z = %1): a knee may be coming; do not extrapolate far.").arg(b.fit.p[2], 0, 'f', 2)
                                       : QString());
                if (!det.outliers.isEmpty()) {
                    QStringList c;
                    for (int o : det.outliers) c << QString::number(o);
                    r.findings << make(Finding::Warning, (c.size() == 1 ? QStringLiteral("Cycle %1 lies far off the fade trend.").arg(c.first())
                                                     : QStringLiteral("Cycles %1 and %2 lie far off the fade trend.")
                                                           .arg(c.mid(0, c.size() - 1).join(QStringLiteral(", ")), c.last())),
                                       QStringLiteral("Look at those cycles (pause, temperature, contact); they are kept in the fit."));
                }
            }
        }
    }

    // ---- retention far above 100 %: the reference is no measure of the cell (activation, an erratic or failing cell);
    // cycles to 80 % against it means nothing
    bool erratic = false;
    {
        double hi = 0;
        int at = 0;
        for (int k : complete)
            if (det.rows[k].cycle > det.referenceCycle && det.rows[k].retention > hi) hi = det.rows[k].retention, at = det.rows[k].cycle;
        if (hi > 1.2) {
            erratic = true;
            r.findings << make(Finding::Warning,
                               QStringLiteral("Retention reaches %1 % (cycle %2): the capacity rises far above the reference cycle's, so "
                                              "cycles to 80 % is not given.").arg(hi * 100, 0, 'f', 0).arg(at),
                               QStringLiteral("A rising capacity means activation or wetting (set a later Reference below the plot) or an "
                                              "erratic cell (look at the voltage curves)."));
        }
    }
    // measured and fitted cycles to 80 %: say why they differ when they do
    const bool modelInGap = det.cyclesTo80After && !det.models.isEmpty() && det.models.first().cyclesTo80 > det.cyclesTo80After &&
                            det.models.first().cyclesTo80 <= det.cyclesTo80;
    if (!erratic && det.cyclesTo80After)
        r.findings << make(Finding::Note,
                           QStringLiteral("Retention is above 80 % at cycle %1 and below from cycle %2; the cycles between run at other "
                                          "currents, so the crossing lies somewhere between.%3")
                               .arg(det.cyclesTo80After).arg(det.cyclesTo80)
                               .arg(modelInGap ? QStringLiteral(" The %1 fade model puts it at cycle %2 ± %3, which is reported.")
                                                     .arg(det.models.first().name).arg(det.models.first().cyclesTo80, 0, 'f', 0)
                                                     .arg(det.models.first().cyclesTo80Err, 0, 'f', 0)
                                               : QStringLiteral(" The upper end is reported.")),
                           QStringLiteral("Cycle at one current (no rate test in between) to measure cycles to 80 % directly."));
    else if (!erratic && det.cyclesTo80 && !det.models.isEmpty() && std::isfinite(det.models.first().cyclesTo80) &&
             !det.fitCycles.isEmpty() && det.fitCycles.first() <= det.cyclesTo80) {   // a model fitted after the crossing says nothing on it
        const FadeModel &b = det.models.first();
        const double diff = std::abs(b.cyclesTo80 - det.cyclesTo80);
        if (diff > std::max({3.0, 2 * b.cyclesTo80Err, 0.15 * det.cyclesTo80})) {
            const double lo = std::min(b.cyclesTo80, double(det.cyclesTo80)), hi = std::max(b.cyclesTo80, double(det.cyclesTo80));
            bool gap = true;   // no cycle at the reference current between the two
            for (double c : det.fitCycles) gap &= !(c > lo && c < hi);
            r.findings << make(Finding::Note,
                               QStringLiteral("Measured, retention stays below 80 % from cycle %1; the %2 fade model crosses 80 % at "
                                              "cycle %3 ± %4. %5 The measured cycle is reported.")
                                   .arg(det.cyclesTo80).arg(b.name).arg(b.cyclesTo80, 0, 'f', 0).arg(b.cyclesTo80Err, 0, 'f', 0)
                                   .arg(gap ? QStringLiteral("No cycle at the reference current lies between the two (a rate test), "
                                                             "so the model only interpolates there.")
                                            : QStringLiteral("The model averages over all cycles at this current and does not follow "
                                                             "the early ones closely.")));
        }
    }

    // ---- DC resistance: the voltage step over the current step where a charge or discharge starts after a rest
    {
        for (int u = 1; u < rs.size(); ++u) {
            const Run &prev = rs[u - 1], &cur = rs[u];
            if (prev.kind != CycStep::Rest || !(isCharge(cur.kind) || isDischarge(cur.kind))) continue;
            const int a = prev.b, b = cur.a + (cur.b > cur.a ? 1 : 0);   // last rest record, first record carrying current
            int k = cur.a;
            while (k <= cur.b && std::abs(d.i[k]) < 1e-12) ++k;
            if (k > cur.b) continue;
            Q_UNUSED(b);
            const double di = d.i[k] - d.i[a], dv = d.v[k] - d.v[a];
            if (std::abs(di) < 1e-9) continue;
            const double rr = dv / di, delay = d.t[k] - d.t[a];
            if (!(rr > 0) || !std::isfinite(rr)) continue;
            for (CycleRow &row : det.rows)
                if (row.cycle == cur.cycle) {
                    (isCharge(cur.kind) ? row.rCharge : row.rDischarge) = rr;
                    row.rDelay = std::isfinite(row.rDelay) ? std::max(row.rDelay, delay) : delay;
                }
        }
        QVector<double> rx, ry, delays;
        for (int k : complete) {
            const CycleRow &row = det.rows[k];
            const double rv = std::isfinite(row.rDischarge) ? row.rDischarge : row.rCharge;
            if (std::isfinite(rv)) rx << row.cycle, ry << rv, delays << row.rDelay;
        }
        if (ry.size() >= 3) {
            const double dmed = median(delays);
            if (dmed > 2)
                r.findings << make(Finding::Note,
                                   QStringLiteral("The DC resistance is read %1 s after the current starts (the first record): it includes "
                                                  "polarisation over that time, not only the ohmic part.").arg(dmed, 0, 'f', 0),
                                   QStringLiteral("For an ohmic value, record at 0.1 s or faster at the start of each step."));
            const Line l = fitLine(rx, ry);
            const double r0 = ry.first();
            if (std::isfinite(l.slope) && r0 > 0 && rx.last() > rx.first()) {
                const double growth = l.slope * (rx.last() - rx.first()) / r0;
                if (growth > 0.2)
                    r.findings << make(Finding::Note, QStringLiteral("The DC resistance grows by %1 % over the test.").arg(growth * 100, 0, 'f', 0),
                                       QStringLiteral("Resistance growth limits capacity at high rates and raises the voltage hysteresis."));
            }
        }
    }

    // ---- charge at constant voltage: a cell that reaches its upper voltage early takes the rest at a falling current.
    // Half or more of the charge: resistance limits the cell, and the capacity at this current says little about how much
    // active material is left. Ordinary CCCV cycling lies at a few per cent, fast charging at a few tens of per cent, so the line is drawn at half
    std::optional<Quantity> cvShare;
    {
        QVector<const CycleRow *> cv;
        for (int k : complete) {
            const CycleRow &row = det.rows[k];
            // (a charge at constant voltage only, without a constant-current part, is the schedule's choice)
            if (row.cycle >= det.referenceCycle && atRefRate(row) && std::isfinite(row.cvShare) && row.iCharge > 0) cv << &row;
        }
        // one charging current: a share that changes with the current says nothing about the cell
        if (!cv.isEmpty()) {
            // (nearly all of it at constant voltage: the first record has already fallen from the set current)
            const CycleRow *last = cv.last();
            cv.erase(std::remove_if(cv.begin(), cv.end(), [last](const CycleRow *row) {
                         return last->cvShare < 0.8 && row->cvShare < 0.8 && std::abs(row->iCharge / last->iCharge - 1) > 0.15;
                     }), cv.end());
        }
        if (cv.size() >= 3) {
            const auto m = std::min<qsizetype>(5, cv.size());
            const auto over = [&](qsizetype from, qsizetype to, auto f) {
                QVector<double> v;
                for (auto k = from; k < to; ++k)
                    if (std::isfinite(f(*cv[k]))) v << f(*cv[k]);
                return median(v);
            };
            const auto share = [](const CycleRow &row) { return row.cvShare; };
            const double now = over(cv.size() - m, cv.size(), share), then = over(0, std::min<qsizetype>(3, cv.size()), share);
            const double iCh = over(cv.size() - m, cv.size(), [](const CycleRow &row) { return row.iCharge; });
            const double iDis = over(cv.size() - m, cv.size(), [](const CycleRow &row) { return row.iDischarge; });
            const double res = over(cv.size() - m, cv.size(), [](const CycleRow &row) { return std::isfinite(row.rDischarge) ? row.rDischarge : row.rCharge; });
            const auto pc = [](double x) { return QString::number(x * 100, 'f', 0); };
            const auto mA = [](double x) { return QString::number(x * 1e3, 'g', 3); };
            const QString cycles = QStringLiteral("cycles %1–%2").arg(cv[cv.size() - m]->cycle).arg(cv.last()->cycle);
            const QString early = QStringLiteral("cycles %1–%2").arg(cv.first()->cycle).arg(cv[std::min<qsizetype>(3, cv.size()) - 1]->cycle);
            const QString slow = iDis > 0 ? QStringLiteral("Run a few slow cycles (a tenth of the current: %1 mA). If most of the capacity returns, the "
                                                           "loss was mostly resistance; if not, active material or lithium was probably lost.").arg(mA(iDis / 10))
                                          : QString();
            if (now >= 0.5 && iDis >= 0.5 * iCh) {
                r.findings << make(Finding::Warning,
                                   QStringLiteral("Capacity and retention at %1 mA may largely reflect resistance (polarisation), not lost active "
                                                  "material: %2 % of the charge goes in at constant voltage (%3%4), because the cell "
                                                  "reaches its upper voltage %5.%6 The capacities hold for this current; they do not show how "
                                                  "much active material is left.")
                                       .arg(mA(iDis), pc(now), cycles,
                                            cv.size() < 8 ? QString()   // too few to compare first with last
                                            : (std::abs(now - then) < 0.05 ? QStringLiteral(", as in ") : QStringLiteral(", ") + pc(then) + QStringLiteral(" % in ")) + early)
                                       .arg(now >= 0.8 ? QStringLiteral("almost at once") : QStringLiteral("early in the charge"),
                                            std::isfinite(res) ? QStringLiteral(" The DC resistance, %1 Ω, takes %2 V at this current.")
                                                                     .arg(res, 0, 'g', 3).arg(res * iDis, 0, 'f', 2)
                                                               : QString()),
                                   slow);
                cvShare = Quantity{QStringLiteral("Charge at constant voltage, %1").arg(cycles), QStringLiteral("%"), now * 100, 0};
            } else if (now >= 0.5 && iDis > 0) {
                r.findings << make(Finding::Note,
                                   QStringLiteral("The discharge capacity at %1 mA stands, but the charge is limited by resistance: %2 % of it goes in "
                                                  "at constant voltage (%3), so %4 mA is more than the cell takes.")
                                       .arg(mA(iDis), pc(now), cycles, mA(iCh)),
                                   QStringLiteral("Charge at a lower current to compare charge curves or dQ/dV between cycles."));
            } else if (now >= 0.25 && now < 0.5 && now - then >= 0.15 && cv.size() >= 8 && iDis >= 0.5 * iCh) {
                r.findings << make(Finding::Note,
                                   QStringLiteral("A change in capacity may in part be growing resistance (polarisation), not lost active material: the share of the "
                                                  "charge that goes in at constant voltage grows from %1 % (%2) to %3 % (%4).")
                                       .arg(pc(then), early, pc(now), cycles),
                                   slow);
            }
        }
    }

    // ---- data quality: what in the records themselves makes numbers less trustworthy
    {
        // time running backwards or repeated records
        int back = 0;
        for (int k = 1; k < n; ++k) back += d.t[k] < d.t[k - 1] - 1e-6;
        if (back)
            r.findings << make(Finding::Warning, QStringLiteral("Time runs backwards %1 times in the records.").arg(back),
                               QStringLiteral("The file joins tests out of order, or the clock was reset; open the parts separately."));
        // current regulation in constant-current steps: the spread of the current about its setting
        QVector<int> wander;
        double worst = 0;
        for (const Run &u : rs) {
            if (u.kind != CycStep::CcCharge && u.kind != CycStep::CcDischarge && u.kind != CycStep::CccvCharge && u.kind != CycStep::CccvDischarge) continue;
            if (u.b - u.a < 10) continue;
            QVector<double> cc;
            double mx = 0;
            for (int k = u.a; k <= u.b; ++k) mx = std::max(mx, std::abs(d.i[k]));
            for (int k = u.a + 1; k <= u.b; ++k)
                if (std::abs(d.i[k]) >= 0.9 * mx) cc << std::abs(d.i[k]);
            if (cc.size() < 8) continue;
            const double med = median(cc);
            QVector<double> dev;
            for (double c : cc) dev << std::abs(c / med - 1);
            const double spread = median(dev) * 1.4826;   // robust relative standard deviation
            if (spread > 0.01) {
                if (!wander.contains(u.cycle)) wander << u.cycle;
                worst = std::max(worst, spread);
            }
        }
        if (!wander.isEmpty())
            r.findings << make(Finding::Warning,
                               QStringLiteral("The constant current scatters by up to %1 % in %2 cycle(s) (first: %3).").arg(worst * 100, 0, 'f', 1)
                                   .arg(wander.size()).arg(wander.first()),
                               QStringLiteral("A channel that does not hold its current: check the channel and the leads (try another channel)."));
        // voltage spikes: one record far from both neighbours inside a step
        int spikes = 0;
        QVector<int> spikeCycles;
        for (int k = 1; k + 1 < n; ++k) {
            if (d.stepCount.size() == n && (d.stepCount[k] != d.stepCount[k - 1] || d.stepCount[k] != d.stepCount[k + 1])) continue;
            const double a = d.v[k] - d.v[k - 1], b = d.v[k + 1] - d.v[k];
            if (std::abs(a) > 0.05 && std::abs(b) > 0.05 && a * b < 0 && std::abs(d.v[k + 1] - d.v[k - 1]) < 0.02) {
                ++spikes;
                if (!spikeCycles.contains(d.cycle[k])) spikeCycles << d.cycle[k];
            }
        }
        if (spikes)
            r.findings << make(Finding::Warning,
                               QStringLiteral("%1 voltage spikes (single records 50 mV or more off both neighbours) in %2 cycle(s).").arg(spikes).arg(spikeCycles.size()),
                               QStringLiteral("Loose contacts or interference: check the cell holder and the sense leads."));
        // noise in rests: the scatter of the voltage about a smooth relaxation (second differences), per rest
        QVector<int> noisyCycles;
        double noisiest = 0;
        for (const Run &u : rs) {
            if (u.kind != CycStep::Rest || u.b - u.a < 12) continue;
            QVector<double> d2;
            for (int k = u.a + 2; k <= u.b; ++k) d2 << std::abs(d.v[k] - 2 * d.v[k - 1] + d.v[k - 2]);
            const double nz = median(d2) * 1.4826 / std::sqrt(6.0);   // robust σ of one record
            if (nz > 0.002) {
                if (!noisyCycles.contains(u.cycle)) noisyCycles << u.cycle;
                noisiest = std::max(noisiest, nz);
            }
        }
        if (!noisyCycles.isEmpty())
            r.findings << make(Finding::Warning,
                               QStringLiteral("The voltage is noisy at rest (up to %1 mV) in %2 cycle(s) (first: %3).").arg(noisiest * 1e3, 0, 'f', 1)
                                   .arg(noisyCycles.size()).arg(noisyCycles.first()),
                               QStringLiteral("Check the contacts and the sense leads; dQ/dV will be noisy."));
        // sampling too coarse for dQ/dV: the voltage step between records in constant-current parts
        QVector<double> dvs;
        for (const Run &u : rs)
            if (u.kind == CycStep::CcCharge || u.kind == CycStep::CcDischarge)
                for (int k = u.a + 1; k <= u.b; ++k) dvs << std::abs(d.v[k] - d.v[k - 1]);
        const double mdv = median(dvs);
        if (std::isfinite(mdv) && mdv > 0.01)
            r.findings << make(Finding::Note,
                               QStringLiteral("Records are %1 mV apart in the constant-current parts: dQ/dV peaks are blurred.").arg(mdv * 1e3, 0, 'f', 0),
                               QStringLiteral("Record every 2–5 mV (a voltage condition in the schedule) for dQ/dV."));
        // short cycles: far below their neighbours (contact loss, an early cut-off)
        QVector<int> shortC;
        for (int j = 0; j < complete.size(); ++j) {
            QVector<double> nb;
            // neighbours within three cycles on either side, in the same stretch at one current (a rate step between
            // them would make the comparison one of rates)
            const int seg = segment(det.rows[complete[j]].cycle);
            for (int o = std::max(0, j - 3); o <= std::min(int(complete.size()) - 1, j + 3); ++o)
                if (o != j && segment(det.rows[complete[o]].cycle) == seg) nb << cap(det.rows[complete[o]]);
            const double m = median(nb);
            if (nb.size() >= 3 && m > 0 && cap(det.rows[complete[j]]) < 0.5 * m && j > 0) shortC << det.rows[complete[j]].cycle;
        }
        if (!shortC.isEmpty()) {
            QStringList c;
            for (int x : shortC) c << QString::number(x);
            r.findings << make(Finding::Warning, (c.size() == 1 ? QStringLiteral("Cycle %1 delivered less than half its neighbours' capacity.")
                                                                         : QStringLiteral("Cycles %1 delivered less than half their neighbours' capacity."))
                                                       .arg(c.join(QStringLiteral(", "))),
                               QStringLiteral("Usually a contact problem or a cut-off reached at once (high resistance); not the material."));
        }
        // the cut-off voltage reached at the end of constant-current steps: should repeat from cycle to cycle
        QVector<double> endCh, endDis;
        for (const Run &u : rs) {
            if (u.kind == CycStep::CcCharge) endCh << d.v[u.b];
            if (u.kind == CycStep::CcDischarge) endDis << d.v[u.b];
        }
        for (auto *e : {&endCh, &endDis}) {
            if (e->size() < 5) continue;
            const double med = median(*e);
            QVector<double> dev;
            for (double v : *e) dev << std::abs(v - med);
            const double sp = median(dev) * 1.4826;
            if (sp > 0.02)
                r.findings << make(Finding::Note,
                                   QStringLiteral("The %1 cut-off is reached at varying voltages (scatter %2 mV).").arg(e == &endCh ? QStringLiteral("charge") : QStringLiteral("discharge"))
                                       .arg(sp * 1e3, 0, 'f', 0),
                                   QStringLiteral("Records too far apart to catch the cut-off, or noise: capacities scatter accordingly."));
        }
        // temperature
        if (d.temp.size() == n) {
            const TemperatureMean tm = temperatureMean(d.temp);
            const double tmin = tm.lowest, tmax = tm.highest;
            if (tmax - tmin > 5)
                r.findings << make(Finding::Warning, QStringLiteral("The temperature varied from %1 to %2 °C during the test.").arg(tmin, 0, 'f', 1).arg(tmax, 0, 'f', 1),
                                   QStringLiteral("Capacity and resistance depend on temperature: use a climate chamber, or report the range."));
        }
        // the sign of the current against the step type
        int wrong = 0;
        for (int k = 0; k < n; ++k)
            if ((isCharge(d.kind[k]) && d.i[k] < -1e-9) || (isDischarge(d.kind[k]) && d.i[k] > 1e-9)) ++wrong;
        if (wrong > n / 100 + 2)
            r.findings << make(Finding::Warning, QStringLiteral("The current has the wrong sign for its step type in %1 records.").arg(wrong),
                               QStringLiteral("The leads may be reversed, or the file reads the sign differently."));
        // mark the cycles the checks point at
        for (CycleRow &row : det.rows)
            row.flagged = det.outliers.contains(row.cycle) || shortC.contains(row.cycle) || wander.contains(row.cycle) ||
                          spikeCycles.contains(row.cycle) || noisyCycles.contains(row.cycle);
    }

    // ---- the values
    const double sc = det.massG > 0 ? 1e3 / det.massG : 1e3;   // Ah -> mAh/g or mAh
    const QString unit = det.massG > 0 ? QStringLiteral("mAh/g") : QStringLiteral("mAh");
    const CycleRow &last = det.rows[complete.last()];
    r.values << Quantity{QStringLiteral("%1 capacity, cycle %2").arg(outName.left(1).toUpper() + outName.mid(1)).arg(det.referenceCycle), unit, qRef * sc, 0};
    if (complete.size() > 1) {
        r.values << Quantity{QStringLiteral("%1 capacity, cycle %2").arg(outName.left(1).toUpper() + outName.mid(1)).arg(last.cycle), unit, cap(last) * sc, 0};
        const CycleRow *lastRef = nullptr;   // the last cycle at the reference current
        for (int k : complete)
            if (std::isfinite(det.rows[k].retention) && det.rows[k].cycle != det.referenceCycle) lastRef = &det.rows[k];
        if (lastRef)
            r.values << Quantity{QStringLiteral("Retention at cycle %1 vs %2").arg(lastRef->cycle).arg(refName), QStringLiteral("%"), lastRef->retention * 100, 0};
    }
    if (std::isfinite(det.fadePerCycle))   // signed as a change: negative = capacity lost
        r.values << Quantity{QStringLiteral("Capacity change per cycle, cycles %1–%2 vs cycle %3").arg(det.fadeFrom).arg(det.fadeTo).arg(det.referenceCycle), QStringLiteral("%"),
                             -det.fadePerCycle * 100, det.fadeErr * 100};
    // a fitted crossing whose uncertainty is a large part of it says nothing: a note instead of a number
    auto tooUncertain = [&](const FadeModel &m) {
        if (!(m.cyclesTo80Err > 0.25 * m.cyclesTo80)) return false;
        r.findings << make(Finding::Note, QStringLiteral("The %1 fade model reaches 80 % retention near cycle %2, but ± %3: too uncertain to report.")
                                              .arg(m.name).arg(m.cyclesTo80, 0, 'f', 0).arg(m.cyclesTo80Err, 0, 'f', 0),
                           QStringLiteral("Cycle longer at one current."));
        return true;
    };
    if (erratic) {   // withheld (see the finding)
        det.cyclesTo80 = det.cyclesTo80Extrapolated = det.cyclesTo80After = 0;
    } else if (modelInGap && !tooUncertain(det.models.first())) {
        r.values << Quantity{QStringLiteral("Cycles to 80 % of %4 (%1 fit, between cycle %2 and %3)").arg(det.models.first().name)
                                 .arg(det.cyclesTo80After).arg(det.cyclesTo80).arg(refName),
                             QString(), std::round(det.models.first().cyclesTo80), det.models.first().cyclesTo80Err};
    } else if (det.cyclesTo80After) {
        r.values << Quantity{QStringLiteral("Cycles to 80 % of %3 (between cycle %1 and %2)").arg(det.cyclesTo80After).arg(det.cyclesTo80).arg(refName),
                             QString(), double(det.cyclesTo80), 0};
    } else if (det.cyclesTo80) {
        r.values << Quantity{QStringLiteral("Cycles to 80 % of %1").arg(refName), QString(), double(det.cyclesTo80), 0};
    } else if (!det.models.isEmpty() && std::isfinite(det.models.first().cyclesTo80) && !tooUncertain(det.models.first())) {
        r.values << Quantity{QStringLiteral("Cycles to 80 % of %2 (%1 fit, extrapolated)").arg(det.models.first().name).arg(refName), QString(),
                             std::round(det.models.first().cyclesTo80), det.models.first().cyclesTo80Err};
    } else if (det.cyclesTo80Extrapolated) {
        r.values << Quantity{QStringLiteral("Cycles to 80 % of %1 (extrapolated)").arg(refName), QString(), double(det.cyclesTo80Extrapolated), 0};
    }
    {
        const double rl = std::isfinite(last.rDischarge) ? last.rDischarge : last.rCharge;
        if (std::isfinite(rl)) r.values << Quantity{QStringLiteral("DC resistance, cycle %1").arg(last.cycle), QStringLiteral("Ω"), rl, 0};
    }
    if (cvShare) r.values << *cvShare;
    if (std::isfinite(first.ce) && first.ce <= 1.05) r.values << Quantity{QStringLiteral("First-cycle coulombic efficiency"), QStringLiteral("%"), first.ce * 100, 0};
    if (std::isfinite(last.ee) && !(last.ce > 1.05)) r.values << Quantity{QStringLiteral("Energy efficiency, cycle %1").arg(last.cycle), QStringLiteral("%"), last.ee * 100, 0};
    if (std::isfinite(last.vCharge) && std::isfinite(last.vDischarge))
        r.values << Quantity{QStringLiteral("Voltage hysteresis, cycle %1").arg(last.cycle), QStringLiteral("V"),
                             std::abs(last.vCharge - last.vDischarge), 0};

    // a rate test: the capacity at each current (mean over its cycles, in the order run)
    if (!det.rateBreaks.isEmpty()) {
        for (int k : complete) {
            const CycleRow &row = det.rows[k];
            const double x = firstHalfI(row);
            if (!(x > 0) || row.cycle == det.rows[complete.first()].cycle) continue;   // the formation cycle apart
            if (det.rateBreaks.contains(row.cycle)) {   // its other half often still ran at the old current: a transition
                det.transitions << CyclingDetail::Transition{row.cycle, x, cap(row)};
                continue;
            }
            // the block in progress if the current is still its own; else a new block (marked when that current ran before)
            CyclingDetail::RateLevel *lv = !det.rateLevels.isEmpty() && std::abs(x / det.rateLevels.last().i - 1) <= 0.15
                                               ? &det.rateLevels.last() : nullptr;
            if (!lv) {
                const bool again = std::any_of(det.rateLevels.cbegin(), det.rateLevels.cend(),
                                               [x](const auto &l) { return std::abs(x / l.i - 1) <= 0.15; });
                det.rateLevels << CyclingDetail::RateLevel{x, {}, {}, 0, 0, again};
                lv = &det.rateLevels.last();
            }
            lv->cycles << row.cycle;
            lv->q << cap(row);
        }
        for (auto &l : det.rateLevels) {
            double sum = 0, ss = 0;
            for (double q : l.q) sum += q;
            l.mean = sum / l.q.size();
            for (double q : l.q) ss += (q - l.mean) * (q - l.mean);
            l.sd = l.q.size() > 1 ? std::sqrt(ss / (l.q.size() - 1)) : 0;
        }
        // a long block at the end, much longer than the rate steps: long cycling after the rate test, not a rate
        if (det.rateLevels.size() >= 3) {
            QVector<double> sizes;
            for (int k = 0; k + 1 < det.rateLevels.size(); ++k) sizes << det.rateLevels[k].cycles.size();
            CyclingDetail::RateLevel &L = det.rateLevels.last();
            if (L.cycles.size() >= std::max(20.0, 3 * median(sizes))) L.longRun = true;
        }
        det.rateFit = fitRateCapability(det.rateLevels);
        if (det.rateFit.failed)
            r.findings << make(Finding::Warning,
                               QStringLiteral("Rate fit failed (Tian et al., Nat. Commun. 10 (2019) 1933): %1, so no rate-capability numbers are given.")
                                   .arg(det.rateFit.n <= 0.051 || det.rateFit.n >= 4.99
                                            ? QStringLiteral("the exponent n runs to its limit (%1)").arg(det.rateFit.n, 0, 'f', 2)
                                        : det.rateFit.rms > 0.08
                                            ? QStringLiteral("the curve misses the points by %1 % on average").arg(det.rateFit.rms * 100, 0, 'f', 0)
                                            : QStringLiteral("even the slowest rate is past the knee, so the low-rate capacity "
                                                             "would be a guess well above every measured one")),
                               QStringLiteral("Read the capacities at each current directly; for a fit, run a rate test with a slow "
                                              "current where the capacity levels off and fast ones well past the knee."));
        // the long cycling after the rate test: its own fade, against its own first cycle
        if (!det.rateLevels.isEmpty() && det.rateLevels.last().longRun) {
            const auto &L = det.rateLevels.last();
            const int k0 = L.cycles.first(), k1 = L.cycles.last();
            const double q0 = L.q.first(), q1 = L.q.last();
            const int m = std::min(3, int(L.q.size()));
            double tail = 0;
            for (int j = 0; j < m; ++j) tail += L.q[L.q.size() - 1 - j] / m;
            if (q0 > 0 && k1 > k0) {
                const double ret = q1 / q0, perCycle = (tail / q0 - 1) / (k1 - (m - 1) / 2.0 - k0);
                det.longFrom = k0, det.longTo = k1, det.longRetention = ret;
                // the main result of such a test: first in the list (the summary shows the first values)
                r.values.insert(0, Quantity{QStringLiteral("Long cycling: capacity change per cycle, cycles %1–%2").arg(k0).arg(k1),
                                            QStringLiteral("%"), perCycle * 100, 0});
                r.values.insert(0, Quantity{QStringLiteral("Long cycling at %1 mA: retention at cycle %2 (vs cycle %3)").arg(L.i * 1e3, 0, 'g', 3).arg(k1).arg(k0),
                                            QStringLiteral("%"), ret * 100, 0});
                // interruptions inside the block, and capacity jumps up at one cycle (often after a pause or a restart)
                QStringList events;
                for (const auto &g : det.gaps)
                    if (g.cycle > k0 && g.cycle <= k1)
                        events << (g.length > 0 ? QStringLiteral("a %1 h pause before cycle %2").arg(g.length / 3600, 0, 'f', 1).arg(g.cycle)
                                                 : QStringLiteral("a restart at cycle %1").arg(g.cycle));
                for (int j = 1; j + 1 < L.q.size(); ++j)
                    if (L.q[j] > 1.08 * L.q[j - 1] && L.q[j - 1] > 0) {
                        bool known = false;
                        for (const auto &g : det.gaps) known = known || std::abs(g.cycle - L.cycles[j]) <= 1;
                        if (!known) events << QStringLiteral("a jump up at cycle %1 with no pause in the records").arg(L.cycles[j]);
                    }
                const QString ev = events.isEmpty() ? QString() : QStringLiteral(" Within the block: %1.").arg(events.join(QStringLiteral("; ")));
                r.findings << make(ret < 0.8 ? Finding::Warning : Finding::Note,
                                   QStringLiteral("After the rate test the cell cycles %1 times at %2 mA (cycles %3–%4): the %5 capacity "
                                                  "goes from %6 to %7 mAh, %8 % of cycle %3's. Fade and retention for this block are "
                                                  "against cycle %3, not the reference cycle.%9")
                                       .arg(L.cycles.size()).arg(L.i * 1e3, 0, 'g', 3).arg(k0).arg(k1).arg(outName)
                                       .arg(q0 * 1e3, 0, 'f', 4).arg(q1 * 1e3, 0, 'f', 4).arg(ret * 100, 0, 'f', 1).arg(ev),
                                   ret < 0.8 ? QStringLiteral("The cell fades in long cycling; look at the resistance and the voltage profiles "
                                                              "over these cycles.")
                                             : QString());
            }
        }
        if (!det.transitions.isEmpty()) {
            QStringList c;
            for (const auto &t : det.transitions) c << QString::number(t.cycle);
            r.findings << make(Finding::Note,
                               QStringLiteral("The first cycle at each new current (%1) is a transition: shown apart (open circles) and "
                                              "left out of the capacity at each current and of the fade.").arg(c.join(QStringLiteral(", "))));
        }
        // a current repeated after faster ones: how much of its first visit's capacity comes back
        for (const auto &l : det.rateLevels) {
            if (!l.again) continue;
            const auto first = std::find_if(det.rateLevels.cbegin(), det.rateLevels.cend(),
                                            [&](const auto &f) { return !f.again && std::abs(l.i / f.i - 1) <= 0.15; });
            if (first == det.rateLevels.cend() || !(first->mean > 0)) continue;
            const double rec = l.mean / first->mean;
            r.values << Quantity{QStringLiteral("Recovery at %1 mA after the faster rates").arg(l.i * 1e3, 0, 'g', 3), QStringLiteral("%"),
                                 std::round(rec * 1000) / 10, 0};
            r.findings << make(rec < 0.95 ? Finding::Warning : Finding::Note,
                               QStringLiteral("Repeated rate %1 mA recovers %2 % of its first capacity: %3")
                                   .arg(l.i * 1e3, 0, 'g', 3).arg(rec * 100, 0, 'f', 1)
                                   .arg(rec < 0.95   ? QStringLiteral("the fast rates did lasting harm (or the cell fades).")
                                        : rec > 1.03 ? QStringLiteral("more than at first, so the cell was still forming when the test began.")
                                                     : QStringLiteral("the fast rates did no lasting harm.")),
                               rec < 0.95 ? QStringLiteral("Compare with the fade at a constant rate before blaming the fast rates.")
                                          : QString());
        }
        for (const auto &l : det.rateLevels) {
            const QString cr = d.nominalAh > 0 ? QStringLiteral(" (%1 C)").arg(l.i / d.nominalAh, 0, 'g', 2) : QString();
            r.values << Quantity{QStringLiteral("Capacity %1at %2 mA%3 (%4 cycles)").arg(l.again ? QStringLiteral("again ") : QString())
                                     .arg(l.i * 1e3, 0, 'g', 3).arg(cr).arg(l.cycles.size()),
                                 unit, l.mean * sc, l.sd * sc};   // the spread over its cycles
        }
        const auto &rf = det.rateFit;
        if (rf.ok) {
            r.values << Quantity{QStringLiteral("Rate fit: low-rate capacity Qm"), unit, rf.qm * sc, rf.qmErr * sc}
                     << Quantity{QStringLiteral("Rate fit: characteristic time τ"), QStringLiteral("min"), rf.tau * 60, rf.tauErr * 60}
                     << Quantity{QStringLiteral("Rate fit: exponent n"), QString(), rf.n, rf.nErr};
            const bool loose = !(rf.tauErr < 0.5 * rf.tau) || !(rf.nErr < 0.5 * rf.n) || !(rf.qmErr < 0.25 * rf.qm) || rf.rms > 0.05;
            // what is missing: no plateau at the slow end (Qm extrapolated well above the slowest rate's capacity), or
            // no fall-off at the fast end
            double qTop = 0;
            for (const auto &l : det.rateLevels)
                if (!l.again) qTop = std::max(qTop, l.mean);
            const bool noPlateau = rf.qm > 1.15 * qTop;
            r.findings << make(loose ? Finding::Warning : Finding::Note,
                               QStringLiteral("Rate capability fitted over %1 currents (Tian et al., Nat. Commun. 10 (2019) 1933): the capacity falls "
                                              "to 1/e of %2 at %3 C-equivalent (1/τ); n = %4%5. Mean deviation %6 %.")
                                   .arg(rf.levels).arg(rf.qm * sc, 0, 'g', 3).arg(1 / rf.tau, 0, 'g', 2).arg(rf.n, 0, 'f', 2)
                                   .arg(std::abs(rf.n - 0.5) < 0.1 ? QStringLiteral(" (close to ½: diffusion-limited)") : QString())
                                   .arg(rf.rms * 100, 0, 'f', 1),
                               !loose ? QString()
                               : noPlateau ? QStringLiteral("Even the slowest rate is past the knee (Qm %1 is extrapolated above the "
                                                            "%2 measured): add a slower rate to pin Qm.")
                                                 .arg(rf.qm * sc, 0, 'g', 3).arg(qTop * sc, 0, 'g', 3)
                                           : QStringLiteral("The rates do not reach far enough past the knee to pin τ and n: add faster rates."));
        } else if (rf.levels >= 4 && rf.drop < 0.15) {
            r.findings << make(Finding::Note,
                               QStringLiteral("The capacity falls only %1 % from the slowest to the fastest rate (%2 C-equivalent): "
                                              "rate is not yet limiting, so no rate-capability fit (τ is shorter than %3 min).")
                                   .arg(rf.drop * 100, 0, 'f', 1).arg(rf.rmax, 0, 'g', 2).arg(60 / rf.rmax, 0, 'g', 2),
                               QStringLiteral("Add faster rates to find where the capacity falls off."));
        } else if (rf.levels > 0 && rf.levels < 4) {
            r.findings << make(Finding::Note, QStringLiteral("A rate-capability fit needs four or more currents (here %1).").arg(rf.levels));
        }
        QStringList b;
        for (int c : det.rateBreaks) b << QString::number(c);
        r.findings << make(Finding::Note,
                           QStringLiteral("The current changes at cycle %1: a rate test. Retention and fade use only the cycles at "
                                          "the reference cycle's current.").arg(b.join(QStringLiteral(", "))));
    }
    if (det.massG <= 0)
        r.findings << make(Finding::Note, QStringLiteral("No active mass: capacities are in mAh, not mAh/g."),
                           QStringLiteral("Enter the mass of active material to get specific capacities."));
    if (complete.size() < 5 && complete.size() > 1)
        r.findings << make(Finding::Note, QStringLiteral("Fewer than five complete cycles: no fade is fitted."));
    if (std::isfinite(det.fadePerCycle) && det.fadePerCycle < 0)
        r.findings << make(Finding::Note, QStringLiteral("The capacity rises over the last cycles (activation or wetting): no "
                                                         "fade yet."));
    if (detail) *detail = det;
    return r;
}

double FadeModel::eval(double n) const {
    if (!fit.ok || fit.p.size() < 2) return kNaN;
    const QVector<double> &p = fit.p;
    const double m = std::max(0.0, n - n0);
    if (name == QLatin1String("linear")) return p[0] - p[1] * m;
    if (name == QLatin1String("square root")) return p[0] - p[1] * std::sqrt(m);
    if (name == QLatin1String("power law") && p.size() > 2) return p[0] - p[1] * std::pow(m, p[2]);
    if (name == QLatin1String("exponential")) return p[0] * std::exp(-p[1] * m);
    return kNaN;
}

QVector<CycleSteps> cycleSteps(const CyclerData &d, const CyclingDetail &detail, bool running) {
    if (d.cycle.size() != d.size() || d.kind.size() != d.size()) return {};
    QMap<int, CycleSteps> cycles;
    for (const Run &r : runs(d)) {
        CycleSteps &c = cycles[r.cycle];
        c.cycle = r.cycle;
        StepSummary step;
        step.number = d.step.value(r.a);
        step.kind = r.kind;
        step.first = r.a;
        step.last = r.b;
        step.duration = d.stepT.value(r.b, kNaN);
        if (!std::isfinite(step.duration))
            step.duration = d.t.value(r.b, kNaN) - d.t.value(r.a, kNaN);
        step.startV = d.v[r.a];
        step.endV = d.v[r.b];
        for (int k = r.a; k <= r.b; ++k) {
            const bool mixed = r.kind == CycStep::Pulse || r.kind == CycStep::Other;
            if (isCharge(r.kind) || (mixed && d.i.value(k) > 0))
                step.chargeAh = std::max(step.chargeAh, std::abs(d.qCharge.value(k)));
            if (isDischarge(r.kind) || (mixed && d.i.value(k) < 0))
                step.dischargeAh = std::max(step.dischargeAh, std::abs(d.qDischarge.value(k)));
        }
        c.chargeAh += step.chargeAh;
        c.dischargeAh += step.dischargeAh;
        if (isCharge(r.kind)) c.chargeTime += step.duration;
        if (isDischarge(r.kind)) c.dischargeTime += step.duration;
        c.steps << step;
    }
    for (const CycleRow &row : detail.rows) {
        auto it = cycles.find(row.cycle);
        if (it != cycles.end() && row.complete) it->ce = row.ce;
    }
    if (!d.isEmpty()) {
        auto &last = cycles[d.cycle.last()];
        const auto row = std::find_if(detail.rows.crbegin(), detail.rows.crend(),
                                      [&](const CycleRow &r) { return r.cycle == last.cycle; });
        last.open = running || (row != detail.rows.crend() ? !row->complete
                                                            : last.chargeAh == 0 || last.dischargeAh == 0);
        if (last.open) last.ce = kNaN;
    }
    return cycles.values();
}

QMap<int, QVector<Profile>> voltageProfiles(const CyclerData &d, int first, int last) {
    QMap<int, QVector<Profile>> out;
    if (!hasCyclingColumns(d)) return out;
    for (const Run &u : runs(d)) {
        if (u.cycle < first || u.cycle > last) continue;
        const bool ch = isCharge(u.kind), dis = isDischarge(u.kind);
        if (!ch && !dis) continue;
        auto &profiles = out[u.cycle];
        if (profiles.isEmpty() || profiles.last().charge != ch) profiles << Profile{{}, {}, ch};
        Profile &p = profiles.last();
        const double base = p.q.isEmpty() ? 0 : p.q.last();
        for (int k = u.a; k <= u.b; ++k) {
            p.q << base + std::abs(ch ? d.qCharge.value(k) : d.qDischarge.value(k));
            p.v << d.v[k];
        }
    }
    return out;
}

QVector<Profile> voltageProfile(const CyclerData &d, int cycle) {
    return voltageProfiles(d, cycle, cycle).value(cycle);
}

QVector<Dqdv> dqdv(const CyclerData &d, int cycle, double dv) {
    QVector<Dqdv> out;
    if (!(dv > 0)) return out;
    for (const Profile &p : voltageProfile(d, cycle)) {
        if (p.q.size() < 3) continue;
        double vmin = INFINITY, vmax = -INFINITY;
        for (double v : p.v) vmin = std::min(vmin, v), vmax = std::max(vmax, v);
        const int nb = int(std::ceil((vmax - vmin) / dv));
        if (nb < 3 || nb > 100000) continue;
        QVector<double> acc(nb, 0);
        for (int k = 1; k < p.q.size(); ++k) {
            const double v0 = p.v[k - 1], v1 = p.v[k], dq = p.q[k] - p.q[k - 1];
            if (std::abs(v1 - v0) < 1e-9) continue;   // constant voltage: no dV, left out
            // the charge spread over the bins the step crosses
            const double lo = std::min(v0, v1), hi = std::max(v0, v1);
            const int b0 = std::clamp(int((lo - vmin) / dv), 0, nb - 1), b1 = std::clamp(int((hi - vmin) / dv), 0, nb - 1);
            for (int b = b0; b <= b1; ++b) {
                const double a = std::max(lo, vmin + b * dv), c = std::min(hi, vmin + (b + 1) * dv);
                if (c > a) acc[b] += dq * (c - a) / (hi - lo);
            }
        }
        Dqdv r;
        r.charge = p.charge;
        for (int b = 0; b < nb; ++b) {
            double s = 0;
            int m = 0;
            for (int j = std::max(0, b - 1); j <= std::min(nb - 1, b + 1); ++j) s += acc[j], ++m;
            r.v << vmin + (b + 0.5) * dv;
            r.dqdv << (p.charge ? 1 : -1) * s / m / dv;
        }
        out << r;
    }
    return out;
}

QVector<CycleTemperature> cycleTemperatures(const CyclerData &d) {
    QVector<CycleTemperature> v;
    if (!d.hasTemperatures() || d.cycle.size() != d.size()) return v;
    std::map<int, QVector<double>> of;
    for (int k = 0; k < d.size(); ++k)
        if (std::isfinite(d.temp[k])) of[d.cycle[k]] << d.temp[k];
    for (const auto &[cycle, t] : of) v << CycleTemperature{cycle, temperatureMean(t)};
    return v;
}

void CyclerData::checkTemperatures() {
    if (tempPlace.isEmpty())   // (a thermometer of ours: as it was read)
        for (double &t : temp)
            if (!isTemperature(t)) t = kNaN;
    const TemperatureMean m = temperatureMean(temp);
    if (!std::isfinite(m.mean) || (tempPlace.isEmpty() && noSensor(m))) temp.clear();
}

CyclerData joinRuns(QVector<CyclerData> parts) {
    parts.erase(std::remove_if(parts.begin(), parts.end(), [](const CyclerData &p) { return p.isEmpty(); }), parts.end());
    if (parts.isEmpty()) return {};
    std::stable_sort(parts.begin(), parts.end(), [](const CyclerData &a, const CyclerData &b) {
        return a.started.isValid() && b.started.isValid() ? a.started < b.started : false;
    });
    CyclerData o = parts.first();
    for (int p = 1; p < parts.size(); ++p) {
        const CyclerData &x = parts[p];
        double tOff = o.t.last();
        if (o.started.isValid() && x.started.isValid()) {
            const double real = o.started.msecsTo(x.started) / 1000.0;
            if (real >= o.t.last()) tOff = real;
        } else {
            o.assumptions << QStringLiteral("%1 joined straight after the previous file (no start time to place it).")
                                 .arg(x.path.section(QLatin1Char('/'), -1));
        }
        const int cOff = o.cycle.last() - (x.cycle.isEmpty() ? 1 : x.cycle.first()) + 1;
        const int sOff = o.stepCount.isEmpty() ? 0 : o.stepCount.last();
        auto cat = [](auto &dst, const auto &src) { dst += src; };
        for (int k = 0; k < x.size(); ++k) {
            o.t << x.t[k] + tOff;
            o.cycle << x.cycle[k] + cOff;
            if (k < x.stepCount.size()) o.stepCount << x.stepCount[k] + sOff;
        }
        cat(o.step, x.step);
        cat(o.kind, x.kind);
        cat(o.stepT, x.stepT);
        cat(o.v, x.v);
        cat(o.i, x.i);
        cat(o.qCharge, x.qCharge);
        cat(o.qDischarge, x.qDischarge);
        cat(o.eCharge, x.eCharge);
        cat(o.eDischarge, x.eDischarge);
        const bool temps = !o.temp.isEmpty() && x.temp.size() == x.size() && x.tempPlace == o.tempPlace && x.tempSensor == o.tempSensor;   // only when every part has the sensor
        if (temps) cat(o.temp, x.temp);
        else o.temp.clear();
        if (o.humidity.size() == o.v.size() - x.size() && x.humidity.size() == x.size() && x.humidityFrom == o.humidityFrom) cat(o.humidity, x.humidity);
        else o.humidity.clear();
        o.assumptions << QStringLiteral("Joined: %1 continues from cycle %2.").arg(x.path.section(QLatin1Char('/'), -1)).arg(cOff + (x.cycle.isEmpty() ? 1 : x.cycle.first()));
    }
    if (o.temp.size() != o.size()) o.temp.clear();
    if (o.humidity.size() != o.size()) o.humidity.clear(), o.humidityFrom.clear();
    if (parts.size() > 1) o.atMs.clear(), o.seq.clear();   // record numbers of different runs do not continue
    return o;
}

}  // namespace echem
