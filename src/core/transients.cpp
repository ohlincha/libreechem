#include "core/transients.h"

#include "core/dta.h"
#include "core/regress.h"

#include <QFileInfo>
#include <algorithm>
#include <cmath>

namespace echem {

static constexpr double kPi = 3.14159265358979323846;
static constexpr double kFaraday = 96485.33212;   // C/mol

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }

struct Line {
    double slope = kNaN, intercept = kNaN, r2 = kNaN, slopeErr = 0, interceptErr = 0, sd = 0;
    int n = 0;
};
Line fitLine(const QVector<double> &x, const QVector<double> &y) {
    Line l;
    const int n = int(std::min(x.size(), y.size()));
    l.n = n;
    if (n < 2) return l;
    double sx = 0, sy = 0;
    for (int i = 0; i < n; ++i) sx += x[i], sy += y[i];
    const double mx = sx / n, my = sy / n;
    double sxx = 0, sxy = 0, syy = 0;
    for (int i = 0; i < n; ++i) {
        sxx += (x[i] - mx) * (x[i] - mx);
        sxy += (x[i] - mx) * (y[i] - my);
        syy += (y[i] - my) * (y[i] - my);
    }
    if (sxx == 0) return l;
    l.slope = sxy / sxx;
    l.intercept = my - l.slope * mx;
    l.r2 = syy > 0 ? sxy * sxy / (sxx * syy) : 1;
    if (n > 2) {
        double ss = 0;
        for (int i = 0; i < n; ++i) ss += std::pow(y[i] - l.intercept - l.slope * x[i], 2);
        const double s2 = ss / (n - 2);
        l.sd = std::sqrt(s2);
        l.slopeErr = std::sqrt(s2 / sxx);
        l.interceptErr = std::sqrt(s2 * (1.0 / n + mx * mx / sxx));
    }
    return l;
}

double median(QVector<double> v) {
    v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return !std::isfinite(x); }), v.end());
    if (v.isEmpty()) return kNaN;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

double meanOf(const QVector<double> &v, int a, int b) {   // [a, b]
    double s = 0;
    int m = 0;
    for (int k = std::max(0, a); k <= b && k < v.size(); ++k)
        if (std::isfinite(v[k])) s += v[k], ++m;
    return m ? s / m : kNaN;
}

// a current, charge or time in a readable unit
Quantity scaled(const QString &name, double value, double error, const QString &base) {
    const double x = std::abs(value);
    struct P {
        double f;
        const char *pre;
    };
    static const P ps[] = {{1, ""}, {1e3, "m"}, {1e6, "µ"}, {1e9, "n"}, {1e12, "p"}};
    P use = ps[0];
    if (std::isfinite(x) && x > 0)
        for (const P &p : ps) {
            use = p;
            if (x * p.f >= 1) break;
        }
    return Quantity{name, QString::fromUtf8(use.pre) + base, value * use.f, error * use.f};
}

QString amps(double a) {
    const Quantity q = scaled(QString(), a, 0, QStringLiteral("A"));
    return QStringLiteral("%1 %2").arg(q.value, 0, 'g', 3).arg(q.unit);
}
QString mv(double v) { return QStringLiteral("%1 mV").arg(v * 1e3, 0, 'g', 3); }
QString volts(double v) {
    if (std::abs(v) >= 0.1) return QStringLiteral("%1 V").arg(v, 0, 'g', 3);
    if (std::abs(v) >= 1e-4) return mv(v);
    return QStringLiteral("%1 µV").arg(v * 1e6, 0, 'g', 3);
}
QString hours(double s) {
    if (s >= 7200) return QStringLiteral("%1 h").arg(s / 3600, 0, 'f', 1);
    if (s >= 120) return QStringLiteral("%1 min").arg(s / 60, 0, 'f', 0);
    return QStringLiteral("%1 s").arg(s, 0, 'g', 3);
}

// trapezoid ∫ y dt over [a, b]
double integrate(const QVector<double> &t, const QVector<double> &y, int a, int b) {
    double s = 0;
    for (int k = std::max(a, 0) + 1; k <= b && k < t.size(); ++k) s += 0.5 * (y[k] + y[k - 1]) * (t[k] - t[k - 1]);
    return s;
}
}  // namespace

// ------------------------------------------------------------------ loading

Curve loadTransient(const QString &path) {
    Curve c = loadCurve(path);   // the metadata and the largest table
    if (!isDta(path)) return c;
    DtaFile d;
    try {
        d = read(path);
    } catch (const DtaError &e) {
        throw LoadError(e.message());
    }
    QVector<const Table *> use;
    const QVector<NamedTable> groups = d.tableGroups();
    for (const NamedTable &g : groups)
        if (!g.name.startsWith(QLatin1String("OCV")) && g.table.columns.contains(QStringLiteral("T")) &&
            g.table.columns.contains(QStringLiteral("Vf")) && !g.table.rows.isEmpty())
            use << &g.table;
    if (use.size() < 2) return c;
    Curve out;
    out.meta = c.meta;
    out.scanRate = c.scanRate;
    out.maxCurrent = c.maxCurrent;
    double offset = 0;
    for (const Table *t : use) {
        const int kt = int(t->columns.indexOf("T")), kv = int(t->columns.indexOf("Vf")), ki = int(t->columns.indexOf("Im")),
                  kg = int(t->columns.indexOf("IERange")), ko = int(t->columns.indexOf("Over"));
        auto num = [](const Row &r, int k) { return k >= 0 && k < r.size() && r[k].isNum ? r[k].num : kNaN; };
        const double first = num(t->rows.first(), kt);
        if (!out.t.isEmpty() && std::isfinite(first) && first <= out.t.last()) offset = out.t.last();   // times restart
        for (const Row &r : t->rows) {
            const double tt = num(r, kt);
            if (!std::isfinite(tt)) continue;
            out.t << tt + offset;
            out.v << num(r, kv);
            out.i << (ki >= 0 ? num(r, ki) : 0.0);
            const double g = num(r, kg);
            out.range << (std::isfinite(g) ? int(g) : -1);
            out.over << (ko >= 0 && ko < r.size() ? (r[ko].isNum ? r[ko].toString() : r[ko].text) : QString());
        }
    }
    if (out.t.isEmpty()) return c;
    return out;
}

// ------------------------------------------------------------------ chronoamperometry

Result chronoamperometry(const CaInput &in, CaDetail *detail) {
    Result r;
    CaDetail d;
    const Curve &c = in.curve;
    r.findings << checkCurve(c);
    const int n = int(c.i.size());
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    if (n < 5) {
        r.findings << make(Finding::Stop, QStringLiteral("Too few points (%1) for a current transient.").arg(n),
                           QStringLiteral("Record at least 20 points per step (a shorter sample period)."));
        return done();
    }
    for (int k = 0; k < n; ++k)
        if (!std::isfinite(c.t[k]) || !std::isfinite(c.i[k]) || (k > 0 && c.t[k] <= c.t[k - 1])) {
            r.findings << make(Finding::Stop, QStringLiteral("The times are not increasing or a point has no current."));
            return done();
        }
    const bool haveV = std::all_of(c.v.begin(), c.v.end(), [](double v) { return std::isfinite(v); }) && c.v.size() == n;
    // steps: where the potential jumps by more than 5 mV (and well above the point-to-point scatter)
    {
        QVector<double> dv;
        for (int k = 1; haveV && k < n; ++k) dv << std::abs(c.v[k] - c.v[k - 1]);
        const double jump = std::max(0.005, 20 * (dv.isEmpty() ? 0 : median(dv)));
        int first = 0;
        for (int k = 1; k <= n; ++k) {
            if (k < n && !(haveV && std::abs(c.v[k] - c.v[k - 1]) > jump)) continue;
            CaStep s;
            s.first = first;
            s.last = k - 1;
            s.v = haveV ? meanOf(c.v, first, k - 1) : kNaN;
            const double dt0 = n > 1 ? c.t[1] - c.t[0] : 0;
            s.t0 = first > 0 ? c.t[first - 1] : (c.t[0] >= 0 && c.t[0] <= 1.5 * dt0 ? 0.0 : c.t[0]);
            s.t1 = c.t[k - 1];
            s.charge = integrate(c.t, c.i, first, k - 1) + (first > 0 ? 0.5 * (c.i[first] + c.i[first - 1]) * (c.t[first] - c.t[first - 1]) : 0);
            const int tail = std::max(1, (k - first) / 10);
            s.iEnd = meanOf(c.i, k - tail, k - 1);
            d.steps << s;
            first = k;
        }
    }
    d.charge = integrate(c.t, c.i, 0, n - 1);
    for (int s = 0; s < d.steps.size(); ++s)
        if (d.step < 0 || d.steps[s].t1 - d.steps[s].t0 > d.steps[d.step].t1 - d.steps[d.step].t0) d.step = s;
    const CaStep &st = d.steps[d.step];
    const int a = st.first, b = st.last, m = b - a + 1;
    const double span = st.t1 - st.t0;
    if (d.steps.size() > 1)
        r.findings << make(Finding::Note,
                           QStringLiteral("%1 potential steps; the longest (%2 V, %3) is analysed.")
                               .arg(d.steps.size()).arg(st.v, 0, 'f', 3).arg(hours(span)));
    if (m < 10) {
        r.findings << make(Finding::Stop, QStringLiteral("Only %1 points in the step: the transient cannot be judged.").arg(m),
                           QStringLiteral("Use a sample period of at most a twentieth of the step."));
        return done();
    }
    if (haveV) {
        double lo = INFINITY, hi = -INFINITY;
        for (int k = a; k <= b; ++k) lo = std::min(lo, c.v[k]), hi = std::max(hi, c.v[k]);
        if (hi - lo > std::max(0.01, 0.1 * std::abs(st.v))) {
            r.findings << make(Finding::Stop,
                               QStringLiteral("The potential changes by %1 within the step: this is not a potential step.").arg(mv(hi - lo)),
                               QStringLiteral("Open a chronoamperometry file (constant potential per step)."));
            return done();
        }
    }
    // current-range switches, and jumps at them
    for (int k = a + 1; k <= b; ++k) {
        if (k >= c.range.size() || c.range[k] < 0 || c.range[k - 1] < 0 || c.range[k] == c.range[k - 1]) continue;
        ++d.rangeSwitches;
        if (k - 2 >= a && k + 1 <= b) {
            const double before = std::abs(c.i[k - 1] - c.i[k - 2]), after = std::abs(c.i[k + 1] - c.i[k]);
            const double here = std::abs(c.i[k] - c.i[k - 1]);
            if (here > 3 * std::max(before, after) && here > 0.02 * std::abs(c.i[k])) ++d.rangeJumps;
        }
    }
    // the tail: the end current and its drift
    {
        const int tail = std::max(3, m / 10), win = std::max(5, m / 5);
        double s = 0, s2 = 0;
        int used = 0;
        for (int k = b - tail + 1; k <= b; ++k)
            if (!c.overloadedAt(k)) s += c.i[k], s2 += c.i[k] * c.i[k], ++used;
        d.iss = used ? s / used : c.i[b];
        d.issErr = used > 1 ? std::sqrt(std::max(0.0, s2 / used - d.iss * d.iss) / (used - 1)) : 0;
        QVector<double> tt, ii;
        for (int k = b - win + 1; k <= b; ++k)
            if (!c.overloadedAt(k)) tt << c.t[k], ii << c.i[k];
        const Line l = fitLine(tt, ii);
        const bool significant = std::isfinite(l.slope) && std::abs(l.slope) > 2 * l.slopeErr;
        d.driftPerHour = std::abs(d.iss) > 0 ? (significant ? l.slope : 0.0) * 3600 / std::abs(d.iss) * (d.iss < 0 ? -1 : 1) : kNaN;
        // driftPerHour > 0: |I| rising
        d.noise = std::abs(d.iss) > 0 ? l.sd / std::abs(d.iss) : kNaN;
    }
    // the decay: I = Iinf + A exp(-(t - t0)/tau), from the second point of the step
    bool slowDecay = false;
    {
        QVector<double> tt, ii;
        for (int k = a + 1; k <= b; ++k)
            if (!c.overloadedAt(k)) tt << c.t[k] - st.t0, ii << c.i[k];
        const int mm = int(tt.size());
        if (mm >= 8) {
            const double dt = std::max(1e-6, tt[1] - tt[0]);
            const double lo = dt / 2, hi = 10 * span;
            const int grid = 160;
            QVector<double> taus, sses;
            double best = 1e300;
            int bi = -1;
            Line bestLine;
            for (int g = 0; g <= grid; ++g) {
                const double tau = lo * std::pow(hi / lo, double(g) / grid);
                QVector<double> e(mm);
                for (int k = 0; k < mm; ++k) e[k] = std::exp(-tt[k] / tau);
                const Line l = fitLine(e, ii);
                double sse = 0;
                if (!std::isfinite(l.slope)) sse = 1e300;
                else
                    for (int k = 0; k < mm; ++k) sse += std::pow(ii[k] - l.intercept - l.slope * e[k], 2);
                taus << tau;
                sses << sse;
                if (sse < best) best = sse, bi = g, bestLine = l;
            }
            if (bi >= 0) {
                const double limit = best * (1 + 1.0 / std::max(1, mm - 3));
                int g0 = bi, g1 = bi;
                while (g0 > 0 && sses[g0 - 1] <= limit) --g0;
                while (g1 < grid && sses[g1 + 1] <= limit) ++g1;
                const double tau = taus[bi];
                if (tau > span / 3 || g1 == grid) {
                    slowDecay = std::abs(bestLine.slope) > 0.05 * std::abs(d.iss);
                } else if (std::abs(bestLine.slope) > 3 * bestLine.slopeErr) {
                    d.tau = tau;
                    d.tauErr = 0.5 * (taus[std::min(g1 + 1, grid)] - taus[std::max(g0 - 1, 0)]);
                    d.iInf = bestLine.intercept;
                    d.amp = bestLine.slope;
                    double var = 0;
                    for (double x : ii) var += std::pow(x - meanOf(ii, 0, mm - 1), 2);
                    const double r2 = var > 0 ? 1 - best / var : 1;
                    if (r2 < 0.98)
                        r.findings << make(Finding::Note,
                                           QStringLiteral("The decay is not a single exponential (r² = %1): τ is an effective value "
                                                          "for several processes.").arg(r2, 0, 'f', 3));
                }
            }
        }
    }
    // steady state
    const double drift = d.driftPerHour;
    const bool tiny = std::abs(d.iss) <= 3 * std::max(d.issErr, 1e-15) || !std::isfinite(drift);
    d.steady = !tiny && std::abs(drift) < 0.02 && !slowDecay && (!std::isfinite(d.tau) || span >= 5 * d.tau);
    if (tiny) {
        r.findings << make(Finding::Note, QStringLiteral("The current at the end is within its own scatter of zero."));
    } else if (!d.steady) {
        QString why;
        if (std::abs(drift) >= 0.02)
            why = QStringLiteral("the current still changes by %1 %/h at the end").arg(std::abs(drift) * 100, 0, 'f', 1);
        else if (slowDecay)
            why = QStringLiteral("the decay is slower than the step itself");
        else
            why = QStringLiteral("the step lasted only %1 decay times (τ = %2)").arg(span / d.tau, 0, 'f', 1).arg(hours(d.tau));
        r.findings << make(Finding::Warning,
                           QStringLiteral("No steady state: %1. The value given is the current at the end, not a steady-state "
                                          "current.").arg(why),
                           QStringLiteral("Hold the potential longer (at least five decay times, until the drift is below 2 %/h)."));
    } else {
        r.findings << make(Finding::Note, QStringLiteral("Steady state reached: drift %1 %/h over the last fifth of the step.")
                                              .arg(std::abs(drift) * 100, 0, 'f', 2));
    }
    if (!tiny && drift > 0.02 && std::isfinite(st.v))
        r.findings << make(Finding::Warning,
                           QStringLiteral("The current grows towards the end of the step (%1 %/h).").arg(drift * 100, 0, 'f', 1),
                           QStringLiteral("A growing current at constant potential points to a short forming (dendrites), a "
                                          "film breaking down or a leak. Inspect the cell."));
    // current against a small applied potential: the cell's own voltage drives it
    if (std::isfinite(st.v) && std::abs(st.v) < 0.1 && std::abs(st.v) > 1e-4) {
        int against = 0;
        for (int k = a; k <= b; ++k) against += (c.i[k] * st.v < 0);
        if (against > 0.8 * m)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The current flows against the applied %1 throughout: in a two-electrode cell "
                                              "the cell's own voltage drives it.").arg(mv(st.v)),
                               QStringLiteral("Rest the cell until its open-circuit voltage is stable, and set the step "
                                              "against the open circuit."));
    }
    if (d.rangeJumps > 0)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The current jumps at %1 of %2 current-range switches.").arg(d.rangeJumps).arg(d.rangeSwitches),
                           QStringLiteral("Use a fixed current range for the hold (the range of the end current)."));
    else if (d.rangeSwitches > 0)
        r.findings << make(Finding::Note, QStringLiteral("The current range switched %1 times during the step, without jumps.")
                                              .arg(d.rangeSwitches));
    if (std::isfinite(d.noise) && d.noise > 0.05 && !tiny)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The current scatters by %1 % about its trend at the end.").arg(d.noise * 100, 0, 'f', 0),
                           QStringLiteral("Measure in a Faraday cage; for small currents use a lower fixed current range."));
    if (m < 20)
        r.findings << make(Finding::Warning, QStringLiteral("Only %1 points in the step.").arg(m),
                           QStringLiteral("Use a shorter sample period (at least 50 points per step)."));

    // Cottrell: I = n F A c sqrt(D) / sqrt(pi t): a straight stretch of I against t^-1/2
    const double area = in.areaCm2 > 0 ? in.areaCm2 : c.meta.areaCm2;
    {
        QVector<double> xs, ys;
        QVector<int> idx;
        // up to 300 points spread evenly in log time (from the second point)
        const double tFirst = c.t[a + 1] - st.t0, tLast = c.t[b] - st.t0;
        double nextLog = -INFINITY;
        const double stepLog = tLast > tFirst && tFirst > 0 ? std::log(tLast / tFirst) / 300 : 0;
        for (int k = a + 1; k <= b; ++k) {
            const double tt = c.t[k] - st.t0;
            if (!(tt > 0) || c.overloadedAt(k)) continue;
            if (std::log(tt) < nextLog) continue;
            nextLog = std::log(tt) + stepLog;
            xs << 1 / std::sqrt(tt);
            ys << c.i[k];
            idx << k;
        }
        const int q = int(xs.size());
        double ys0 = 0;
        for (double y : ys) ys0 = std::max(ys0, std::abs(y));
        if (q >= 8 && ys0 > 0) {
            // prefix sums for O(1) linear and quadratic fits over any window
            QVector<double> P[8];
            for (auto &p : P) p.fill(0, q + 1);
            for (int k = 0; k < q; ++k) {
                const double x = xs[k], y = ys[k] / ys0;
                const double v[8] = {1, x, x * x, x * x * x, x * x * x * x, y, x * y, x * x * y};
                for (int j = 0; j < 8; ++j) P[j][k + 1] = P[j][k] + v[j];
            }
            QVector<double> Y2(q + 1, 0);
            for (int k = 0; k < q; ++k) Y2[k + 1] = Y2[k] + std::pow(ys[k] / ys0, 2);
            int bestA = -1, bestB = -1;
            for (int i0 = 0; i0 < q; ++i0)
                for (int i1 = i0 + 7; i1 < q; ++i1) {
                    if (bestA >= 0 && i1 - i0 <= bestB - bestA) continue;
                    // time spans at least a factor 4 (x a factor 2)
                    if (xs[i0] < 2 * xs[i1]) continue;
                    auto S = [&](int j) { return P[j][i1 + 1] - P[j][i0]; };
                    const double N = i1 - i0 + 1, sx = S(1), sxx = S(2), sy = S(5), sxy = S(6), syy = Y2[i1 + 1] - Y2[i0];
                    const double dxx = sxx - sx * sx / N;
                    if (!(dxx > 0)) continue;
                    const double slope = (sxy - sx * sy / N) / dxx, icpt = (sy - slope * sx) / N;
                    const double dyy = syy - sy * sy / N;
                    const double sse = std::max(0.0, dyy - slope * (sxy - sx * sy / N));
                    const double r2 = dyy > 0 ? 1 - sse / dyy : 1;
                    if (r2 < 0.995) continue;
                    if (slope * sy <= 0) continue;   // |I| must fall with time
                    // the t^-1/2 part carries most of the current at the window's start
                    if (std::abs(icpt) > 0.5 * std::abs(icpt + slope * xs[i0])) continue;
                    // no significant curvature: a quadratic term within twice its uncertainty
                    double A[3][3] = {{N, sx, sxx}, {sx, sxx, S(3)}, {sxx, S(3), S(4)}}, B[3] = {sy, sxy, S(7)};
                    const double det = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
                                       A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
                    if (!(std::abs(det) > 1e-300)) continue;
                    auto det3 = [](double M[3][3]) {
                        return M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                               M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
                    };
                    double M[3][3];
                    for (int u = 0; u < 3; ++u)
                        for (int w = 0; w < 3; ++w) M[u][w] = w == 2 ? B[u] : A[u][w];
                    const double c2 = det3(M) / det;
                    for (int u = 0; u < 3; ++u)
                        for (int w = 0; w < 3; ++w) M[u][w] = w == 1 ? B[u] : A[u][w];
                    const double c1 = det3(M) / det;
                    for (int u = 0; u < 3; ++u)
                        for (int w = 0; w < 3; ++w) M[u][w] = w == 0 ? B[u] : A[u][w];
                    const double c0 = det3(M) / det;
                    const double sse2 = std::max(0.0, syy - (c0 * sy + c1 * sxy + c2 * S(7)));
                    const double cof22 = A[0][0] * A[1][1] - A[0][1] * A[1][0];   // (A^-1)_22 = cofactor / det
                    const double se2 = std::sqrt(std::max(0.0, sse2 / std::max(1.0, N - 3) * cof22 / det));
                    if (std::abs(c2) > 2 * se2 && se2 > 0) continue;
                    bestA = i0, bestB = i1;
                }
            if (bestA >= 0) {
                QVector<double> wx, wy;
                for (int k = bestA; k <= bestB; ++k) wx << xs[k], wy << ys[k];
                const Line l = fitLine(wx, wy);
                d.cotFirst = idx[bestA];
                d.cotLast = idx[bestB];
                d.cotSlope = l.slope;
                d.cotSlopeErr = l.slopeErr;
                d.cotIntercept = l.intercept;
                d.cotR2 = l.r2;
            }
        }
    }
    const bool wantD = in.electrons > 0 && in.concMolL > 0;
    if (d.cotFirst >= 0) {
        const double tA = c.t[d.cotFirst] - st.t0, tB = c.t[d.cotLast] - st.t0;
        if (wantD && area > 0) {
            const double k = in.electrons * kFaraday * area * in.concMolL * 1e-3;   // A s^1/2 per sqrt(cm²/s)
            d.d = kPi * std::pow(d.cotSlope / k, 2);
            d.dErr = 2 * d.d * d.cotSlopeErr / std::abs(d.cotSlope);
            r.findings << make(Finding::Note,
                               QStringLiteral("Cottrell region %1 to %2 after the step (r² = %3); D assumes planar diffusion "
                                              "of the species at the concentration entered.")
                                   .arg(hours(tA), hours(tB)).arg(d.cotR2, 0, 'f', 4));
            if (tB > 20)
                r.findings << make(Finding::Warning,
                                   QStringLiteral("The straight stretch extends to %1: beyond about 20 s natural convection and, "
                                                  "in thin cells, the cell's own thickness limit the diffusion layer.").arg(hours(tB)),
                                   QStringLiteral("Check D against the first seconds of a fast-sampled step (sample period ≤ 10 ms)."));
        } else {
            r.findings << make(Finding::Note,
                               QStringLiteral("The current falls as t^-½ from %1 to %2 (slope %3 A·s^½).%4")
                                   .arg(hours(tA), hours(tB)).arg(d.cotSlope, 0, 'g', 3)
                                   .arg(tB > 20 ? QStringLiteral(" Over minutes to hours this shape alone does not show "
                                                                 "diffusion control.") : QString()),
                               wantD ? QStringLiteral("Enter the electrode area for a diffusion coefficient.")
                                     : QStringLiteral("Enter n and the concentration for a diffusion coefficient (planar "
                                                      "diffusion of a dissolved species only)."));
        }
    } else if (wantD) {
        r.findings << make(Finding::Warning,
                           QStringLiteral("No stretch where the current falls as t^-½: the transient is not diffusion-controlled "
                                          "(or too slowly sampled), so no diffusion coefficient is given."),
                           QStringLiteral("For Cottrell analysis step to a potential where the reaction is fast, sample every "
                                          "≤ 10 ms and use a solution with excess supporting electrolyte."));
    }

    // values
    r.values << scaled(d.steady ? QStringLiteral("Steady-state current") : QStringLiteral("Current at the end"), d.iss, d.issErr,
                       QStringLiteral("A"));
    if (area > 0)
        r.values << scaled(QStringLiteral("Current density at the end"), d.iss / area, d.issErr / area, QStringLiteral("A/cm²"));
    r.values << scaled(QStringLiteral("Charge passed"), d.charge, 0, QStringLiteral("C"));
    if (std::isfinite(d.driftPerHour) && !tiny) r.values << Quantity{QStringLiteral("Current drift at the end of the hold"), QStringLiteral("%/h"), d.driftPerHour * 100, 0};
    if (std::isfinite(d.tau)) r.values << Quantity{QStringLiteral("Decay time constant τ"), QStringLiteral("s"), d.tau, d.tauErr};
    if (std::isfinite(d.d)) r.values << Quantity{QStringLiteral("Diffusion coefficient (Cottrell)"), QStringLiteral("cm²/s"), d.d, d.dErr};
    return done();
}

// ------------------------------------------------------------------ galvanostatic

namespace {
QVector<CpSegment> segmentByCurrent(const Curve &c) {
    QVector<CpSegment> out;
    const int n = int(c.i.size());
    if (n == 0) return out;
    double imax = 0;
    for (double x : c.i) imax = std::max(imax, std::abs(x));
    // a repeating chronopotentiometry: the schedule splits steps of the same current too
    const QString x = c.meta.experiment.toUpper();
    const double t1 = c.meta.setting(QStringLiteral("TSTEP1")), t2 = c.meta.setting(QStringLiteral("TSTEP2"));
    const bool schedule = x.contains(QLatin1String("REPEATING")) && t1 > 0 && t2 > 0;
    const double dt0 = n > 1 ? c.t[1] - c.t[0] : 0;
    const double tStart = c.t[0] - dt0;
    auto slot = [&](int k) {
        const double rel = c.t[k] - tStart - 1e-6 * (t1 + t2);
        const double per = t1 + t2;
        const double cyc = std::floor(rel / per);
        return int(cyc) * 2 + (rel - cyc * per < t1 ? 0 : 1);
    };
    int first = 0;
    for (int k = 1; k <= n; ++k) {
        bool split = k == n;
        if (!split) {
            const double a = c.i[k - 1], b = c.i[k];
            const double big = std::max(std::abs(a), std::abs(b));
            if (std::abs(b - a) > 0.05 * big + 1e-3 * imax) split = true;
            if (schedule && slot(k) != slot(k - 1)) split = true;
        }
        if (!split) continue;
        CpSegment s;
        s.first = first;
        s.last = k - 1;
        s.i = meanOf(c.i, first, k - 1);
        s.t0 = first > 0 ? c.t[first - 1] : tStart;
        s.t1 = c.t[k - 1];
        s.rest = std::abs(s.i) < 0.02 * imax;
        const int m = k - first;
        s.vMean = meanOf(c.v, first + m / 10, k - 1);
        s.vEnd = meanOf(c.v, k - std::min(3, m), k - 1);
        double va = 0;
        for (int j = first; j < k; ++j)
            if (std::isfinite(c.v[j])) va = std::max(va, std::abs(c.v[j]));
        s.vMaxAbs = va;
        out << s;
        first = k;
    }
    return out;
}
}  // namespace

Result galvanostatic(const CpInput &in, CpDetail *detail) {
    Result r;
    CpDetail d;
    const Curve &c = in.curve;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    r.findings << checkCurve(c);
    const int n = int(c.i.size());
    if (n < 5) {
        r.findings << make(Finding::Stop, QStringLiteral("Too few points (%1).").arg(n),
                           QStringLiteral("Use a sample period of at most a twentieth of a step."));
        return done();
    }
    if (c.v.size() != n || std::any_of(c.v.begin(), c.v.end(), [](double v) { return !std::isfinite(v); })) {
        r.findings << make(Finding::Stop, QStringLiteral("The file has points without a potential."));
        return done();
    }
    const double area = in.areaCm2 > 0 ? in.areaCm2 : c.meta.areaCm2;
    d.segs = segmentByCurrent(c);
    QVector<int> active;   // segments with current
    for (int s = 0; s < d.segs.size(); ++s)
        if (!d.segs[s].rest) active << s;
    if (active.isEmpty()) {
        r.findings << make(Finding::Stop, QStringLiteral("No current flows in this file."));
        return done();
    }
    int thin = 0;
    for (int s : active) thin += (d.segs[s].last - d.segs[s].first + 1) < 3;
    const QString x = c.meta.experiment.toUpper();
    const bool sweep = x.contains(QLatin1String("GALVANODYNAMIC"));
    for (int k = 0; k < active.size(); ++k) d.segs[active[k]].cycle = k / 2 + 1;

    // ---- a resistor or solid sample: V = offset + R·I
    if (in.cell == CpCell::Resistor) {
        QVector<double> is, vs;
        if (!sweep && thin > 0) {
            const double per = c.meta.setting(QStringLiteral("SAMPLETIME"));
            r.findings << make(Finding::Stop,
                               QStringLiteral("%1 of %2 steps have fewer than 3 points%3: their voltage cannot be followed.")
                                   .arg(thin).arg(active.size())
                                   .arg(per > 0 ? QStringLiteral(" (sample period %1 s)").arg(per, 0, 'g', 3) : QString()),
                               QStringLiteral("Use a sample period of at most a twentieth of a step."));
            return done();
        }
        if (sweep) {
            for (int k = 0; k < n; ++k) is << c.i[k], vs << c.v[k];
        } else if (d.segs.size() < 3) {   // few steps: every point of each step's second half
            for (const CpSegment &s : d.segs)
                for (int k = s.first + (s.last - s.first + 1) / 2; k <= s.last; ++k) is << c.i[k], vs << c.v[k];
        } else {
            for (const CpSegment &s : d.segs) {
                const int m = s.last - s.first + 1;
                is << meanOf(c.i, s.first + m / 2, s.last);
                vs << meanOf(c.v, s.first + m / 2, s.last);
            }
        }
        double ilo = INFINITY, ihi = -INFINITY, vabs = 0;
        for (double v : is) ilo = std::min(ilo, v), ihi = std::max(ihi, v);
        for (double v : vs) vabs = std::max(vabs, std::abs(v));
        if (is.size() < 2 || ihi - ilo < 0.1 * std::max(std::abs(ilo), std::abs(ihi))) {
            // one current: V/I, assuming no offset
            const double i0 = meanOf(is, 0, int(is.size()) - 1), v0 = meanOf(vs, 0, int(vs.size()) - 1);
            d.r = v0 / i0;
            d.offset = 0;
            r.findings << make(Finding::Note, QStringLiteral("One current only: R = V/I, assuming no voltage offset."),
                               QStringLiteral("Step through two or more currents (both signs) so the offset drops out."));
            if (n < 10) r.findings << make(Finding::Stop, QStringLiteral("Too few points for a resistance."));
        } else {
            const Line l = fitLine(is, vs);
            d.r = l.slope;
            d.rErr = l.slopeErr;
            d.offset = l.intercept;
            if (!(std::abs(d.r) > 3 * d.rErr) || std::abs(d.r) * (ihi - ilo) < 1e-6)
                r.findings << make(Finding::Stop,
                                   QStringLiteral("The voltage hardly follows the current (it changes by %1 µV over the current "
                                                  "range, R = %2 ± %3 Ω): the sample is shorted or the leads do not reach it.")
                                       .arg(std::abs(d.r) * (ihi - ilo) * 1e6, 0, 'g', 2).arg(d.r, 0, 'g', 3).arg(d.rErr, 0, 'g', 2),
                                   QStringLiteral("Check the connections (sense leads on the sample), then use a larger current."));
            else if (l.r2 < 0.99 && [&] {   // three or more distinct currents: linearity can be judged
                         QVector<double> levels;
                         for (double v : is) {
                             bool seen = false;
                             for (double w : levels) seen |= std::abs(v - w) <= 0.1 * std::max(std::abs(v), std::abs(w));
                             if (!seen) levels << v;
                         }
                         return levels.size() >= 3;
                     }())
                r.findings << make(Finding::Warning,
                                   QStringLiteral("Voltage and current are not proportional (r² = %1): the sample is not ohmic over "
                                                  "this current range.").arg(l.r2, 0, 'f', 3),
                                   QStringLiteral("Report the resistance for a stated current range, or use smaller currents."));
            if (d.r < 0 && std::abs(d.r) > 3 * d.rErr)
                r.findings << make(Finding::Stop, QStringLiteral("The voltage falls as the current rises: the leads are swapped."),
                                   QStringLiteral("Swap the working and counter leads, or the sense leads."));
        }
        if (vabs < 1e-3)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The voltages are below 1 mV (largest %1 µV): offsets, thermoelectric voltages and "
                                              "noise are a large share of them.").arg(vabs * 1e6, 0, 'f', 1),
                               QStringLiteral("Use a larger current so the voltage is at least a few mV."));
        // time dependence within the steps: not a pure resistance
        if (!sweep && thin == 0) {
            int drifting = 0;
            for (const CpSegment &s : d.segs) {
                const int m = s.last - s.first + 1;
                if (m < 10) continue;
                const double early = meanOf(c.v, s.first + m / 10, s.first + m / 4), late = meanOf(c.v, s.last - m / 4, s.last);
                const double scale = std::max(std::abs(late), 1e-4);
                if (std::abs(late - early) > 0.1 * scale) ++drifting;
            }
            if (drifting > int(d.segs.size()) / 2)
                r.findings << make(Finding::Note,
                                   QStringLiteral("The voltage changes during most steps: the sample is not purely resistive "
                                                  "(capacitance or electrode reactions), so V/I depends on time."),
                                   QStringLiteral("Read the resistance from an impedance spectrum instead."));
        }
        r.values << Quantity{QStringLiteral("Resistance"), QStringLiteral("Ω"), d.r, d.rErr};
        if (area > 0) r.values << Quantity{QStringLiteral("Resistance × geometric area"), QStringLiteral("Ω·cm²"), d.r * area, d.rErr * area};
        r.values << scaled(QStringLiteral("Voltage offset"), d.offset, 0, QStringLiteral("V"));
        return done();
    }

    // ---- a symmetric metal cell: plating and stripping
    const QString metal = in.cell == CpCell::LithiumSymmetric ? QStringLiteral("lithium") : QStringLiteral("sodium");
    if (sweep) {
        r.findings << make(Finding::Stop, QStringLiteral("This file sweeps the current: it holds no constant-current steps."),
                           QStringLiteral("Use repeating chronopotentiometry (plating and stripping steps) for cycling."));
        return done();
    }
    if (thin > 0) {
        const double per = c.meta.setting(QStringLiteral("SAMPLETIME"));
        r.findings << make(Finding::Stop,
                           QStringLiteral("%1 of %2 steps have fewer than 3 points%3: their voltage cannot be followed.")
                               .arg(thin).arg(active.size())
                               .arg(per > 0 ? QStringLiteral(" (sample period %1 s)").arg(per, 0, 'g', 3) : QString()),
                           QStringLiteral("Use a sample period of at most a twentieth of a step."));
        return done();
    }
    bool pos = false, neg = false;
    for (int s : active) (d.segs[s].i > 0 ? pos : neg) = true;
    if (active.size() >= 2 && !(pos && neg))
        r.findings << make(Finding::Stop,
                           QStringLiteral("Every step passes current in the same direction: %1 is only moved from one electrode "
                                          "to the other, never back. This is not plating–stripping cycling.").arg(metal),
                           QStringLiteral("Give the second step the opposite sign (e.g. +I then −I). For a resistor or "
                                          "solid sample choose it under Cell."));
    // short circuits: a sudden collapse of |V| at constant current
    QVector<double> recent;
    int events = 0;
    double preLevel = kNaN;
    for (int s : active) {
        const CpSegment &g = d.segs[s];
        for (int k = g.first + 1; k <= g.last; ++k) {
            const double a = std::abs(c.v[k]), prev = std::abs(c.v[k - 1]);
            recent << prev;
            if (recent.size() > 20) recent.removeFirst();
            if (recent.size() < 5) continue;
            const double ref = median(recent);
            if (!(ref > 0.002)) continue;
            if (prev >= 0.5 * ref && a < 0.2 * ref) {
                QVector<double> next;
                for (int j = k; j <= std::min(g.last, k + 4); ++j) next << std::abs(c.v[j]);
                if (median(next) < 0.25 * ref) {
                    ++events;
                    if (d.shortSeg < 0) {
                        d.shortSeg = s;
                        d.shortTime = c.t[k];
                        preLevel = ref;
                    }
                    recent.clear();
                }
            }
        }
    }
    if (d.shortSeg >= 0) {
        int recovered = 0;
        bool after = false;
        for (int s : active) {
            CpSegment &g = d.segs[s];
            if (s == d.shortSeg) after = true;
            if (!after) continue;
            QVector<double> va;
            for (int k = g.first; k <= g.last; ++k) va << std::abs(c.v[k]);
            g.shorted = s == d.shortSeg || median(va) < 0.25 * preLevel;
            if (!g.shorted) ++recovered;
        }
        d.softShorts = events > 1 || recovered > 0 ? events : 0;
        const int cyc = d.segs[d.shortSeg].cycle;
        r.findings << make(Finding::Warning,
                           QStringLiteral("Short circuit: in cycle %1, %2 after the start, the voltage collapsed from about %3 to "
                                          "near zero at constant current. Cycles from there on are left out.")
                               .arg(cyc).arg(hours(d.shortTime - c.t.first())).arg(mv(preLevel)),
                           QStringLiteral("Metal filaments (dendrites) through the separator. Report the time and charge to "
                                          "short circuit with the current density; open the cell to confirm."));
        if (recovered > 0)
            r.findings << make(Finding::Note,
                               QStringLiteral("The voltage recovered in %1 later steps (%2 collapses in all): soft shorts that burn "
                                              "open again. The cell has failed nonetheless.").arg(recovered).arg(events));
    }
    // the voltage must follow the current's sign (else the cell is shorted or the leads miss it)
    if (pos && neg) {
        int follow = 0, counted = 0;
        for (int s : active) {
            const CpSegment &g = d.segs[s];
            if (g.shorted || (d.shortSeg >= 0 && s >= d.shortSeg)) continue;
            ++counted;
            follow += g.vMean * g.i > 0;
        }
        if (counted >= 2 && follow < 0.8 * counted)
            r.findings << make(Finding::Stop,
                               QStringLiteral("The voltage does not follow the sign of the current (in %1 of %2 steps): the cell is "
                                              "shorted or the leads do not reach it.").arg(counted - follow).arg(counted),
                               QStringLiteral("Check the connections and the cell; measure its impedance."));
    }
    // overpotential per cycle (both steps, neither shorted)
    QVector<double> cyc, eta;
    for (int k = 0; k + 1 < active.size(); k += 2) {
        const CpSegment &a = d.segs[active[k]], &b = d.segs[active[k + 1]];
        ++d.cycles;
        if (a.shorted || b.shorted || (d.shortSeg >= 0 && active[k + 1] >= d.shortSeg)) {
            d.cycleEta << kNaN;
            d.cycleEtaEnd << kNaN;
            continue;
        }
        const double e = 0.5 * (std::abs(a.vMean) + std::abs(b.vMean));
        d.cycleEta << e;
        d.cycleEtaEnd << std::max(std::abs(a.vEnd), std::abs(b.vEnd));
        cyc << d.cycles;
        eta << e;
    }
    if (active.size() % 2)
        r.findings << make(Finding::Note, QStringLiteral("The last step has no partner: %1 complete cycles.").arg(d.cycles));
    // Sand's transition: a plateau, then a sharp rise of |V| within the step
    QVector<double> itau;
    int sands = 0;
    for (int s : active) {
        CpSegment &g = d.segs[s];
        const int m = g.last - g.first + 1;
        if (m < 12 || g.shorted) continue;
        QVector<double> va;
        for (int k = g.first; k <= g.last; ++k) {
            QVector<double> w;
            for (int j = std::max(g.first, k - 1); j <= std::min(g.last, k + 1); ++j) w << std::abs(c.v[j]);
            va << median(w);
        }
        QVector<double> plateau;
        for (int k = m / 10; k < std::max(m / 10 + 1, m * 3 / 10); ++k) plateau << va[k];
        const double p = median(plateau), end = meanOf(va, m - std::max(2, m / 20), m - 1);
        if (!(p > 0) || end < 2 * p || end - p < 0.01) continue;
        const double mid = 0.5 * (p + end), lo = p + 0.1 * (end - p), hi = p + 0.9 * (end - p);
        int kLo = -1, kMid = -1, kHi = -1;
        for (int k = m / 10; k < m; ++k) {
            if (kLo < 0 && va[k] > lo) kLo = k;
            if (kMid < 0 && va[k] > mid) kMid = k;
            if (kHi < 0 && va[k] > hi) kHi = k;
        }
        if (kLo < 0 || kMid < 0 || kHi < 0) continue;
        const double dur = g.t1 - g.t0;
        const double rise = c.t[g.first + kHi] - c.t[g.first + kLo];
        const double tau = c.t[g.first + kMid] - g.t0;
        if (rise > 0.3 * dur || tau < 0.15 * dur) continue;
        // stays up: no fall back below the midpoint afterwards
        bool stays = true;
        for (int k = kHi; k < m; ++k)
            if (va[k] < mid) stays = false;
        if (!stays) continue;
        g.sandTau = tau;
        ++sands;
        itau << std::abs(g.i) / (area > 0 ? area : 1) * std::sqrt(tau);
    }
    if (sands > 0) {
        d.sandITau = median(itau);
        double lo = INFINITY, hi = 0;
        for (double v : itau) lo = std::min(lo, v), hi = std::max(hi, v);
        d.sandSpread = d.sandITau > 0 ? (hi - lo) / d.sandITau : kNaN;
        QVector<double> currents;
        for (int s : active)
            if (std::isfinite(d.segs[s].sandTau)) currents << std::abs(d.segs[s].i);
        double cmin = *std::min_element(currents.begin(), currents.end()), cmax = *std::max_element(currents.begin(), currents.end());
        const bool severalCurrents = cmax > 1.3 * cmin;
        r.findings << make(Finding::Note,
                           QStringLiteral("%1 steps show a transition (|V| rises sharply after a plateau), median τ = %2.")
                               .arg(sands).arg(hours(median([&] {
                                   QVector<double> t;
                                   for (int s : active)
                                       if (std::isfinite(d.segs[s].sandTau)) t << d.segs[s].sandTau;
                                   return t;
                               }()))),
                           severalCurrents ? (d.sandSpread < 0.2 ? QStringLiteral("i·τ^½ is constant over the currents: consistent "
                                                                                    "with Sand's law (salt depletion at the electrode).")
                                                                 : QStringLiteral("i·τ^½ varies over the currents: not Sand behaviour; "
                                                                                  "more likely the stripping electrode's surface "
                                                                                  "(pits, dead metal)."))
                                           : QStringLiteral("In a symmetric cell such a rise may also come from the stripping "
                                                            "electrode running out of accessible metal; Sand's law holds if "
                                                            "i·τ^½ stays constant when the current is changed."));
    }
    if (eta.isEmpty()) {
        r.findings << make(Finding::Stop,
                           d.shortSeg >= 0 ? QStringLiteral("The cell short-circuited in its first cycle: no overpotential to report.")
                                           : QStringLiteral("No complete plating–stripping cycle in the file."),
                           QStringLiteral("Build a new cell; check the separator for holes and the metal for burrs."));
        if (d.shortSeg >= 0)
            r.values << Quantity{QStringLiteral("Time to short circuit"), QStringLiteral("h"), (d.shortTime - c.t.first()) / 3600, 0};
        return done();
    }
    double mean = 0, s2 = 0;
    for (double e : eta) mean += e;
    mean /= eta.size();
    for (double e : eta) s2 += (e - mean) * (e - mean);
    const double sem = eta.size() > 1 ? std::sqrt(s2 / (eta.size() - 1) / eta.size()) : 0;
    if (eta.size() >= 3) {
        const Line l = fitLine(cyc, eta);
        d.growthPerCycle = l.slope;
        d.growthErr = l.slopeErr;
        const double change = (eta.last() - eta.first()) / eta.first();
        if (std::abs(l.slope) > 2 * l.slopeErr && std::abs(change) > 0.2)
            r.findings << make(change > 0 ? Finding::Warning : Finding::Note,
                               QStringLiteral("The overpotential %1 from %2 to %3 over %4 cycles: a single mean value describes "
                                              "the cell only roughly.")
                                   .arg(change > 0 ? QStringLiteral("grew") : QStringLiteral("fell"), mv(eta.first()), mv(eta.last()))
                                   .arg(eta.size()),
                               change > 0 ? QStringLiteral("Growth means a thickening interphase or dead metal; report the "
                                                           "first and last cycle with the mean.")
                                          : QStringLiteral("A falling overpotential is usual in the first cycles (the surface "
                                                           "roughens and the interphase forms); a sudden fall may be an incipient "
                                                           "short."));
    }
    double iabs = 0;
    for (int s : active) iabs += std::abs(d.segs[s].i);
    iabs /= active.size();
    if (mean < 0.002 && d.shortSeg < 0)
        r.findings << make(Finding::Note,
                           QStringLiteral("The overpotential is only %1 (%2 Ω·cm²): check the cell is not shorted from the "
                                          "start (compare with its impedance).").arg(mv(mean))
                               .arg(area > 0 ? mean / iabs * area : mean / iabs, 0, 'g', 3));
    const double vlo = c.meta.setting(QStringLiteral("VLIMITLOWER")), vhi = c.meta.setting(QStringLiteral("VLIMITUPPER"));
    double vmin = INFINITY, vmax = -INFINITY;
    for (double v : c.v) vmin = std::min(vmin, v), vmax = std::max(vmax, v);
    if ((std::isfinite(vhi) && vmax >= vhi * 0.995) || (std::isfinite(vlo) && vmin <= vlo * 0.995))
        r.findings << make(Finding::Warning, QStringLiteral("The voltage reached the set limit: those steps were cut short."),
                           QStringLiteral("The cell's resistance is very high (separator dry or electrolyte lost)."));

    r.values << Quantity{QStringLiteral("Mean overpotential"), QStringLiteral("mV"), mean * 1e3, sem * 1e3};
    r.values << Quantity{QStringLiteral("Overpotential, first cycle"), QStringLiteral("mV"), eta.first() * 1e3, 0};
    r.values << Quantity{QStringLiteral("Overpotential, last cycle"), QStringLiteral("mV"), eta.last() * 1e3, 0};
    if (std::isfinite(d.growthPerCycle))
        r.values << Quantity{QStringLiteral("Growth per cycle"), QStringLiteral("mV"), d.growthPerCycle * 1e3, d.growthErr * 1e3};
    r.values << Quantity{d.shortSeg >= 0 ? QStringLiteral("Cycles before short circuit") : QStringLiteral("Cycles"), QString(), double(eta.size()), 0};
    if (d.shortSeg >= 0)
        r.values << Quantity{QStringLiteral("Time to short circuit"), QStringLiteral("h"), (d.shortTime - c.t.first()) / 3600, 0};
    else
        r.values << Quantity{QStringLiteral("No short circuit within"), QStringLiteral("h"), (c.t.last() - c.t.first()) / 3600, 0};
    r.values << scaled(area > 0 ? QStringLiteral("Current density") : QStringLiteral("Current"), area > 0 ? iabs / area : iabs, 0,
                       area > 0 ? QStringLiteral("A/cm²") : QStringLiteral("A"));
    if (std::isfinite(d.sandITau))
        r.values << Quantity{area > 0 ? QStringLiteral("i·τ^½ (Sand), per area") : QStringLiteral("i·τ^½ (Sand)"),
                             area > 0 ? QStringLiteral("A·s^½/cm²") : QStringLiteral("A·s^½"), d.sandITau, 0};
    return done();
}

// ------------------------------------------------------------------ charge-discharge

Result chargeDischarge(const GcdInput &in, GcdDetail *detail) {
    Result r;
    GcdDetail d;
    const Curve &c = in.curve;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    r.findings << checkCurve(c);
    const int n = int(c.i.size());
    if (n < 5 || c.v.size() != n) {
        r.findings << make(Finding::Stop, QStringLiteral("Too few points (%1) for a charge–discharge analysis.").arg(n),
                           QStringLiteral("Use a sample period of at most a fiftieth of a charge or discharge."));
        return done();
    }
    double imax = 0;
    for (double x : c.i) imax = std::max(imax, std::abs(x));
    const bool selfDischargeRun = c.meta.experiment.toUpper().contains(QLatin1String("SELFDISCHARGE"));
    // segments by the sign of the current (charge, discharge, rest)
    // a rest: practically no current (a hold's tail of a few % is still the hold)
    auto cls = [&](int k) { return std::abs(c.i[k]) < 0.002 * imax ? 0 : (c.i[k] > 0 ? 1 : -1); };
    {
        int first = 0;
        for (int k = 1; k <= n; ++k) {
            if (k < n && cls(k) == cls(k - 1)) continue;
            GcdSegment s;
            s.first = first;
            s.last = k - 1;
            s.i = meanOf(c.i, first, k - 1);
            s.t0 = first > 0 ? c.t[first - 1] : c.t[0];
            s.t1 = c.t[k - 1];
            const int z = cls(first);
            s.kind = z == 0 ? GcdSegment::Rest : z > 0 ? GcdSegment::Charge : GcdSegment::Discharge;
            if (z != 0) {   // at a constant voltage while the current falls: a potentiostatic hold
                double vlo = INFINITY, vhi = -INFINITY, ilo = INFINITY, ihi = 0;
                for (int j = first; j < k; ++j)
                    vlo = std::min(vlo, c.v[j]), vhi = std::max(vhi, c.v[j]), ilo = std::min(ilo, std::abs(c.i[j])),
                    ihi = std::max(ihi, std::abs(c.i[j]));
                const bool flatV = vhi - vlo < std::max(0.005, 0.02 * std::abs(0.5 * (vhi + vlo)));
                if (flatV && (selfDischargeRun || ilo < 0.7 * ihi) && k - first >= 3) s.kind = GcdSegment::Hold;
            }
            d.segs << s;
            first = k;
        }
    }
    // where a segment starts: one interval before its first point. That interval is the gap to the point before, except
    // after a rest logged more slowly than the segment (its own spacing as long as the gap): then the segment began one
    // of its own intervals before its first point, not at the last rest reading. A gap after a charge is a lost reading.
    auto slowRestBefore = [&](int si) {
        const GcdSegment &x = d.segs[si];
        if (si == 0 || x.first < 1 || x.last <= x.first || d.segs[si - 1].kind != GcdSegment::Rest) return false;
        const double step1 = c.t[x.first + 1] - c.t[x.first], gap = c.t[x.first] - c.t[x.first - 1];
        const double restStep = x.first >= 2 && d.segs[si - 1].first <= x.first - 2 ? c.t[x.first - 1] - c.t[x.first - 2] : gap;
        return step1 > 0 && gap > 1.5 * step1 && restStep > 1.5 * step1;
    };
    // the earliest and the latest time the segment can have started. After such a slow rest the times alone cannot tell a
    // late switch (one interval before the first point) from lost readings (the switch at the last rest reading): a
    // recorded switch time decides, else both ends are kept and carried into the ± of charge and ESR
    bool startUnsure = false;
    auto startRange = [&](int si) {
        const GcdSegment &x = d.segs[si];
        if (x.first == 0) return std::make_pair(x.last > x.first ? 2 * c.t[0] - c.t[1] : c.t[0], x.last > x.first ? 2 * c.t[0] - c.t[1] : c.t[0]);
        const double prev = c.t[x.first - 1];
        if (!slowRestBefore(si)) return std::make_pair(prev, prev);
        const double late = c.t[x.first] - (c.t[x.first + 1] - c.t[x.first]);
        for (double ts : in.switchTimes)
            if (ts >= prev - 1e-9 && ts <= c.t[x.first]) return std::make_pair(ts, ts);
        startUnsure = true;
        return std::make_pair(prev, late);
    };
    // cycles: each discharge with the charge (or hold) before it
    for (int s = 0; s < d.segs.size(); ++s) {
        const GcdSegment &g = d.segs[s];
        if (g.kind != GcdSegment::Discharge) continue;
        GcdCycle cy;
        cy.discharge = s;
        for (int p = s - 1; p >= 0; --p) {
            if (d.segs[p].kind == GcdSegment::Rest) continue;
            if (d.segs[p].kind == GcdSegment::Charge || d.segs[p].kind == GcdSegment::Hold) cy.charge = p;
            break;
        }
        const int m = g.last - g.first + 1;
        // the charge (or energy) from the segment's start, the middle of its possible starts; *spread: half their range
        auto charge = [&](int si, bool energy, double *spread = nullptr) {
            const GcdSegment &x = d.segs[si];
            QVector<double> y;
            for (int k = 0; k < n; ++k) y << std::abs(c.i[k]) * (energy ? c.v[k] : 1.0);
            const double q = integrate(c.t, y, x.first, x.last);
            // each point stands for one sample interval: the one before it, or for the file's first point the one after
            // (without that the file's first charge lacks an interval and the first cycle's efficiency is over 100 %)
            const auto [early, late] = startRange(si);
            if (spread) *spread = 0.5 * y[x.first] * (late - early);
            return q + y[x.first] * (c.t[x.first] - 0.5 * (early + late));
        };
        auto endError = [&](const GcdSegment &x) {   // one interval, evenly distributed
            const int points = x.last - x.first;
            return points > 0 ? 1 / (points * std::sqrt(12.0)) : 1.0;
        };
        double spreadD = 0, spreadC = 0;
        cy.qDischarge = charge(s, false, &spreadD);
        cy.eDischarge = charge(s, true);
        cy.qErr = std::hypot(endError(g), cy.qDischarge > 0 ? spreadD / cy.qDischarge : 0);
        if (cy.charge >= 0) {
            cy.qCharge = charge(cy.charge, false, &spreadC);
            cy.eCharge = charge(cy.charge, true);
            cy.ce = cy.qDischarge / cy.qCharge;
            // against a reference electrode (potentials below 0 V) ∫VI dt is no stored energy
            const GcdSegment &ch = d.segs[cy.charge];
            double lo = INFINITY, hi = -INFINITY;
            for (const GcdSegment *x : {&ch, &g})
                for (int k = x->first; k <= x->last; ++k) lo = std::min(lo, c.v[k]), hi = std::max(hi, c.v[k]);
            if (lo > -0.05 * (hi - lo) && cy.eCharge > 0) cy.ee = cy.eDischarge / cy.eCharge;
            cy.ceErr = std::hypot(std::hypot(endError(ch), cy.qCharge > 0 ? spreadC / cy.qCharge : 0), cy.qErr);
        }
        Line l;
        if (m >= 5) {
            QVector<double> tt, vv;
            for (int k = g.first + std::max(1, m / 20); k <= g.last; ++k) tt << c.t[k], vv << c.v[k];
            l = fitLine(tt, vv);
            if (std::isfinite(l.slope) && l.slope < 0) {
                cy.cap = std::abs(g.i) / -l.slope;
                cy.capErr = cy.cap * l.slopeErr / -l.slope;
                cy.linearity = l.r2;
            }
            const double dv = c.v[g.first] - c.v[g.last];
            if (dv > 0) cy.capIntegral = std::abs(g.i) * (c.t[g.last] - c.t[g.first]) / dv;
        }
        // the IR drop: the voltage before the switch less the discharge line extrapolated back to the switch (the first
        // point alone would include the discharge during the first sample interval)
        if (g.first > 0) {
            const double vPrev = c.v[g.first - 1], iPrev = c.i[g.first - 1];
            // the longest stretch from the switch on that is straight: all of a capacitor's discharge, the first part of
            // a curved one
            double vAt = c.v[g.first], vErr = 0;
            // after a slow rest the switch is somewhere from the last rest reading to one interval before the first point
            const auto [early, late] = startRange(s);
            const double tSwitch = 0.5 * (early + late);
            int end = g.last;
            const int from = m >= 8 ? g.first + 1 : g.first;
            while (end - from >= 8 && rg::curved(c.t, c.v, from, end)) end = from + (end - from) * 2 / 3;
            if (end - from >= 4) {
                const rg::Line first = rg::fitLine(c.t, c.v, from, end);
                vAt = first.at(tSwitch);
                double spreadV = 0.5 * std::abs(first.at(late) - first.at(early));   // the two ends of the possible switch
                // and what a bend hidden in the scatter could change: for a parabola the line over the whole stretch is off by
                // 4/3 of its difference from the line over the first half
                const rg::Line part = rg::fitLine(c.t, c.v, from, from + (end - from) / 2);
                const double at = std::hypot(first.sd / std::sqrt(double(first.n)),
                                             first.slopeErr * (0.5 * (c.t[from] + c.t[end]) - tSwitch));
                // (its own scatter counts, too: a bend may cancel against the noise)
                const double bend = end - from >= 8 ? std::hypot(part.at(tSwitch) - vAt, part.sd / std::sqrt(double(part.n)),
                                                                 part.slopeErr * (0.25 * (3 * c.t[from] + c.t[end]) - tSwitch)) : 0;
                vErr = std::sqrt(at * at + first.sd * first.sd + 16.0 / 9 * bend * bend);   // sd: the point before the switch
                if (end < g.last) {   // the discharge is curved: a parabola over half as much again, instead of the line
                    const int to = std::min(g.last, end + (end - from) / 2);
                    const double mid = 0.5 * (c.t[from] + c.t[to]), half = 0.5 * (c.t[to] - c.t[from]);
                    double A[3][4] = {}, I[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, ss = 0;
                    auto basis = [&](double t, double *b) { const double u = (t - mid) / half; b[0] = 1, b[1] = u, b[2] = u * u - 1.0 / 3; };
                    double b[3];
                    for (int k = from; k <= to; ++k) {
                        basis(c.t[k], b);
                        for (int q = 0; q < 3; ++q) {
                            for (int z = 0; z < 3; ++z) A[q][z] += b[q] * b[z];
                            A[q][3] += b[q] * c.v[k];
                        }
                    }
                    for (int q = 0; q < 3; ++q) {
                        const double w = A[q][q];
                        for (int z = 0; z < 4; ++z) A[q][z] /= w;
                        for (int z = 0; z < 3; ++z) I[q][z] /= w;
                        for (int r2 = 0; r2 < 3; ++r2) {
                            if (r2 == q) continue;
                            const double f = A[r2][q];
                            for (int z = 0; z < 4; ++z) A[r2][z] -= f * A[q][z];
                            for (int z = 0; z < 3; ++z) I[r2][z] -= f * I[q][z];
                        }
                    }
                    for (int k = from; k <= to; ++k) {
                        basis(c.t[k], b);
                        ss += std::pow(c.v[k] - b[0] * A[0][3] - b[1] * A[1][3] - b[2] * A[2][3], 2);
                    }
                    basis(tSwitch, b);
                    const double s2 = ss / std::max(1, to - from - 2), line = vAt;
                    double var = 0;
                    for (int q = 0; q < 3; ++q)
                        for (int z = 0; z < 3; ++z) var += b[q] * I[q][z] * b[z] * s2;
                    auto fitAt = [&](double t) { double e[3]; basis(t, e); return e[0] * A[0][3] + e[1] * A[1][3] + e[2] * A[2][3]; };
                    vAt = 0.5 * (fitAt(early) + fitAt(late));
                    spreadV = 0.5 * std::abs(fitAt(late) - fitAt(early));
                    vErr = std::sqrt(var + s2 + (line - vAt) * (line - vAt) / 9);   // a third of the step: the next term
                }
                vErr = std::hypot(vErr, spreadV);
                cy.esrFit = true;
            }
            cy.irDrop = vPrev - vAt;
            const double di = std::abs(iPrev - c.i[g.first]);
            cy.esrErr = di > 0 ? vErr / di : 0;
            cy.esr = di > 0 ? cy.irDrop / di : kNaN;
        }
        d.cycles << cy;
    }
    if (startUnsure)
        r.findings << make(Finding::Note,
                           QStringLiteral("After a rest read less often than the step, the step started between the last rest "
                                          "reading and one interval before its first reading: lost readings and a late switch look "
                                          "the same. Charge and ESR are for the middle of that time, both ends in their ±."),
                           QStringLiteral("Read the rest as often as the steps."));
    // self-discharge: the first rest after a charge or hold
    for (int s = 1; s < d.segs.size(); ++s) {
        const GcdSegment &g = d.segs[s];
        const GcdSegment &p = d.segs[s - 1];
        if (g.kind != GcdSegment::Rest || (p.kind != GcdSegment::Charge && p.kind != GcdSegment::Hold)) continue;
        if (g.last - g.first + 1 < 5) continue;
        d.restSeg = s;
        d.v0 = c.v[g.first];
        d.vEnd = c.v[g.last];
        d.restS = c.t[g.last] - c.t[g.first];
        d.vRetention = d.v0 != 0 ? d.vEnd / d.v0 : kNaN;
        double ss = 0;   // the noise of a reading: each against the line through the two before (the decay itself drops out)
        for (int k = g.first + 2; k <= g.last; ++k) {
            const double w = c.t[k - 1] > c.t[k - 2] ? (c.t[k] - c.t[k - 1]) / (c.t[k - 1] - c.t[k - 2]) : 1;   // the sampling may slow down
            ss += std::pow(c.v[k] - (1 + w) * c.v[k - 1] + w * c.v[k - 2], 2) / (1 + (1 + w) * (1 + w) + w * w);
        }
        d.vErr = std::sqrt(ss / (g.last - g.first - 1));
        // the drop over the first hour (or the whole rest if shorter)
        const double tEnd = std::min(c.t[g.first] + 3600, c.t[g.last]);
        int kEnd = g.first;
        while (kEnd < g.last && c.t[kEnd + 1] <= tEnd) ++kEnd;
        if (c.t[kEnd] > c.t[g.first]) d.dropPerHour = (c.v[g.first] - c.v[kEnd]) / (c.t[kEnd] - c.t[g.first]) * 3600;
        // the decay's form (Conway): V against √t (diffusion), ln V against t (ohmic leakage), V against log t (activation)
        QVector<double> sq, lin, lg, vv, lv;
        for (int k = g.first + 1; k <= g.last; ++k) {
            const double tt = c.t[k] - c.t[g.first];
            if (!(tt > 0) || !(c.v[k] * d.v0 > 0)) continue;
            sq << std::sqrt(tt), lin << tt, lg << std::log(tt), vv << c.v[k], lv << std::log(std::abs(c.v[k]));
        }
        if (vv.size() >= 8 && std::abs(d.v0 - d.vEnd) > 0.005) {
            const double rs = fitLine(sq, vv).r2, re = fitLine(lin, lv).r2, rl = fitLine(lg, vv).r2;
            const double best = std::max({rs, re, rl});
            if (best >= 0.98) {
                d.decayModel = best == rs ? QStringLiteral("diffusion-controlled (V falls as √t)")
                               : best == re ? QStringLiteral("ohmic leakage (V falls exponentially)")
                                            : QStringLiteral("activation-controlled (V falls as log t)");
                r.findings << make(Finding::Note,
                                   QStringLiteral("The voltage decay is best described as %1 (r² = %2; √t %3, exponential %4, "
                                                  "log t %5).").arg(d.decayModel).arg(best, 0, 'f', 3).arg(rs, 0, 'f', 3)
                                       .arg(re, 0, 'f', 3).arg(rl, 0, 'f', 3),
                                   QStringLiteral("The forms are told apart reliably only over more than a decade of time."));
            }
        }
        if (p.kind == GcdSegment::Hold) {
            d.leakage = meanOf(c.i, p.last - 2, p.last);
            d.holdV = meanOf(c.v, p.last - 2, p.last);
        }
        break;
    }
    // a hold that never reached its setting
    d.holdSet = c.meta.setting(QStringLiteral("VOLTAGE"));
    for (const GcdSegment &g : d.segs)
        if (g.kind == GcdSegment::Hold && std::isfinite(d.holdSet)) {
            const double v = meanOf(c.v, g.last - 2, g.last);
            if (std::abs(v - d.holdSet) > std::max(0.05, 0.05 * std::abs(d.holdSet)))
                r.findings << make(Finding::Stop,
                                   QStringLiteral("The cell reached only %1 of the %2 set for the charge, with %3 flowing: it "
                                                  "behaves like a short circuit or a resistor, not a capacitor.")
                                       .arg(volts(v), volts(d.holdSet), amps(meanOf(c.i, g.last - 2, g.last))),
                                   QStringLiteral("Check the cell for a short (the separator) and the leads; measure its impedance."));
            break;
        }
    // ---- findings and values
    const bool anyCycle = !d.cycles.isEmpty();
    if (!anyCycle && d.restSeg < 0) {
        bool charging = false;
        for (const GcdSegment &g : d.segs) charging |= g.kind == GcdSegment::Charge || g.kind == GcdSegment::Hold;
        r.findings << make(Finding::Stop,
                           selfDischargeRun ? QStringLiteral("The file holds no open-circuit decay after the charge.")
                           : charging       ? QStringLiteral("The file holds a charge only: no discharge to analyse.")
                                            : QStringLiteral("No charge or discharge steps found (the current never changes sign)."),
                           selfDischargeRun ? QStringLiteral("Let the run finish its decay time.")
                                            : QStringLiteral("Record charge and discharge steps (galvanostatic cycling)."));
        return done();
    }
    // the discharges usable for a capacitance or capacity
    QVector<int> good;
    for (int k = 0; k < d.cycles.size(); ++k) {
        const GcdCycle &cy = d.cycles[k];
        const GcdSegment &g = d.segs[cy.discharge];
        const int m = g.last - g.first + 1;
        const double dv = c.v[g.first] - c.v[g.last];
        if (m < 5) continue;
        if (!(dv > 0.005)) continue;
        good << k;
    }
    if (anyCycle && good.isEmpty()) {
        int few = 0;
        for (const GcdCycle &cy : d.cycles) few += d.segs[cy.discharge].last - d.segs[cy.discharge].first + 1 < 5;
        r.findings << make(Finding::Stop,
                           few == d.cycles.size()
                               ? QStringLiteral("Every discharge has fewer than 5 points: its slope cannot be read.")
                               : QStringLiteral("The voltage does not fall during the discharge: no charge is stored (short "
                                                "circuit, resistor or open leads)."),
                           few == d.cycles.size() ? QStringLiteral("Use a sample period of at most a fiftieth of a discharge.")
                                                  : QStringLiteral("Check the cell and the connections; measure its impedance."));
        return done();
    }
    const double mass = in.massMg > 0 ? in.massMg * 1e-3 : kNaN;   // g
    if (!good.isEmpty()) {
        QVector<double> lin;
        for (int k : good) lin << d.cycles[k].linearity;
        const double linear = median(lin);
        const bool capacitive = linear >= 0.995;
        const GcdCycle &first = d.cycles[good.first()], &last = d.cycles[good.last()];
        if (capacitive) {
            QVector<double> caps;
            for (int k : good) caps << d.cycles[k].cap;
            const double cap = last.cap;
            d.retention = good.size() > 1 ? last.cap / first.cap : kNaN;
            r.values << Quantity{QStringLiteral("Cell capacitance (last cycle)"), QStringLiteral("F"), cap, last.capErr};
            if (mass > 0)
                r.values << Quantity{QStringLiteral("Specific capacitance (cell)"), QStringLiteral("F/g"), cap / mass, last.capErr / mass};
            r.findings << make(Finding::Note,
                               QStringLiteral("Capacitance from the slope of the discharge after the IR drop (C = I / (dV/dt)), "
                                              "for the whole cell."),
                               mass > 0 ? QStringLiteral("For a symmetric two-electrode cell one electrode's specific capacitance is "
                                                         "4 × C / (mass of both electrodes).")
                                        : QStringLiteral("Enter the active mass for a specific capacitance."));
            if (std::isfinite(last.capIntegral) && std::abs(last.capIntegral / cap - 1) > 0.1)
                r.findings << make(Finding::Note,
                                   QStringLiteral("The integral capacitance (I·Δt/ΔV = %1 F) differs from the slope value by "
                                                  "%2 %: the discharge is not quite straight.")
                                       .arg(last.capIntegral, 0, 'g', 3).arg((last.capIntegral / cap - 1) * 100, 0, 'f', 0));
        } else {
            d.retention = good.size() > 1 ? last.qDischarge / first.qDischarge : kNaN;
            r.values << Quantity{QStringLiteral("Discharge capacity (last cycle)"), QStringLiteral("mAh"), last.qDischarge / 3.6, last.qDischarge / 3.6 * last.qErr};
            if (mass > 0)
                r.values << Quantity{QStringLiteral("Specific discharge capacity (last cycle)"), QStringLiteral("mAh/g"), last.qDischarge / 3.6 / mass, last.qDischarge / 3.6 / mass * last.qErr};
            r.findings << make(Finding::Note,
                               QStringLiteral("The discharge is not a straight line (r² = %1): battery-like or pseudocapacitive. "
                                              "The capacity is given; a capacitance from such a curve means little. Its ± is one sample "
                                              "interval at the end; the accuracy of the current and the mass comes on top.")
                                   .arg(linear, 0, 'f', 3));
        }
        if (std::isfinite(last.esr)) {
            r.values << Quantity{QStringLiteral("ESR (IR drop)"), QStringLiteral("Ω"), last.esr, last.esrErr};
            if (!last.esrFit)
                r.findings << make(Finding::Note,
                                   QStringLiteral("The IR drop is read at the first point after the switch (too few points to "
                                                  "extrapolate): it includes some discharge and has no uncertainty."),
                                   QStringLiteral("Sample faster around the switch, or take the resistance from an impedance spectrum."));
        }
        QVector<double> ces, ees;
        double ceErr = 0;
        for (int k : good)
            if (std::isfinite(d.cycles[k].ce)) ces << d.cycles[k].ce, ees << d.cycles[k].ee, ceErr = d.cycles[k].ceErr;
        if (!ces.isEmpty()) {
            r.values << Quantity{QStringLiteral("Coulombic efficiency (last cycle)"), QStringLiteral("%"), ces.last() * 100, ces.last() * 100 * ceErr};
            if (std::isfinite(ees.last()))
                r.values << Quantity{QStringLiteral("Energy efficiency (last cycle)"), QStringLiteral("%"), ees.last() * 100, ees.last() * 100 * ceErr};
            else
                r.findings << make(Finding::Note,
                                   QStringLiteral("No energy efficiency: the potential goes below 0 V. Against a reference electrode the "
                                                  "energy depends on the choice of reference; it needs the voltage of the whole cell."));
            if (ces.last() > 1.05)
                r.findings << make(Finding::Warning,
                                   QStringLiteral("More charge came out than went in (%1 %).").arg(ces.last() * 100, 0, 'f', 0),
                                   QStringLiteral("The charge before it was cut short or started from a partly charged cell; "
                                                  "compare later cycles."));
            else if (ces.last() > 1.005)
                r.findings << make(Finding::Note,
                                   QStringLiteral("The coulombic efficiency is above 100 % (%1 %): a cell cannot give back more "
                                                  "than it was given.").arg(ces.last() * 100, 0, 'f', 1),
                                   QStringLiteral("The charge was likely cut short or the cell started partly charged; compare "
                                                  "later cycles, and sample faster around the switches."));
            else if (ces.last() < 0.9)
                r.findings << make(Finding::Warning,
                                   QStringLiteral("Only %1 % of the charge came back: side reactions or leakage.").arg(ces.last() * 100, 0, 'f', 0),
                                   QStringLiteral("Lower the upper voltage limit or check the electrolyte's stability window."));
        }
        if (std::isfinite(d.retention)) r.values << Quantity{QStringLiteral("Retention (last / first cycle)"), QStringLiteral("%"), d.retention * 100,
                                 d.retention * 100 * (capacitive ? std::hypot(last.capErr / last.cap, first.capErr / first.cap)
                                                                 : std::hypot(last.qErr, first.qErr))};
        r.values << Quantity{QStringLiteral("Cycles"), QString(), double(good.size()), 0};
        for (int k : good) {
            const GcdSegment &g = d.segs[d.cycles[k].discharge];
            if (g.last - g.first + 1 < 20) {
                r.findings << make(Finding::Warning, QStringLiteral("Some discharges have fewer than 20 points."),
                                   QStringLiteral("Use a sample period of at most a fiftieth of a discharge."));
                break;
            }
        }
        if (good.size() == 1)
            r.findings << make(Finding::Note, QStringLiteral("One cycle only: the first cycle often differs from later ones."),
                               QStringLiteral("Run several cycles and report a later one."));
    }
    if (d.restSeg >= 0) {
        const bool main = r.values.isEmpty();
        r.values << Quantity{QStringLiteral("Voltage retention"), QStringLiteral("%"), d.vRetention * 100,
                             100 * d.vErr / std::abs(d.v0) * std::hypot(1.0, d.vRetention)};
        r.values << Quantity{QStringLiteral("Voltage after the rest"), QStringLiteral("V"), d.vEnd, d.vErr};
        r.values << Quantity{QStringLiteral("Length of the rest"), QStringLiteral("h"), d.restS / 3600, 0};
        if (std::isfinite(d.dropPerHour)) r.values << Quantity{QStringLiteral("Voltage drop, first hour"), QStringLiteral("mV/h"), d.dropPerHour * 1e3, 0};
        if (std::isfinite(d.leakage)) r.values << scaled(QStringLiteral("Leakage current (end of hold)"), d.leakage, 0, QStringLiteral("A"));
        if (d.restS < 3600)
            r.findings << make(main ? Finding::Warning : Finding::Note,
                               QStringLiteral("The rest lasted only %1.").arg(hours(d.restS)),
                               QStringLiteral("Self-discharge is usually followed for 12–24 h."));
    }
    return done();
}

}  // namespace echem
