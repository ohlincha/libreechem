#include "core/drt.h"

#include "core/checks.h"
#include "core/regress.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace echem {

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }
QString hz(double f) {
    if (f >= 1e3) return QStringLiteral("%1 kHz").arg(f / 1e3, 0, 'g', 3);
    if (f >= 1) return QStringLiteral("%1 Hz").arg(f, 0, 'g', 3);
    return QStringLiteral("%1 mHz").arg(f * 1e3, 0, 'g', 3);
}

// the hat function m's response: ∫ φ_m(u) / (1 + jω e^u) du over its two halves (Gauss–Legendre, 8 points each)
cplx hatKernel(double w, const QVector<double> &u, int m) {
    static const double gx[8] = {-0.9602898564975363, -0.7966664774136267, -0.5255324099163290, -0.1834346424956498,
                                 0.1834346424956498,  0.5255324099163290,  0.7966664774136267,  0.9602898564975363};
    static const double gw[8] = {0.1012285362903763, 0.2223810344533745, 0.3137066458778873, 0.3626837833783620,
                                 0.3626837833783620, 0.3137066458778873, 0.2223810344533745, 0.1012285362903763};
    cplx s = 0;
    const int M = int(u.size());
    for (int side = 0; side < 2; ++side) {
        const int a = side == 0 ? m - 1 : m, b = side == 0 ? m : m + 1;
        // the first and last hats are halves (no grid point beyond): only their inner side
        if (a < 0 || b >= M) continue;
        const double ua = u[a], ub = u[b], half = 0.5 * (ub - ua), mid = 0.5 * (ua + ub);
        for (int k = 0; k < 8; ++k) {
            const double x = mid + half * gx[k];
            const double phi = side == 0 ? (x - ua) / (ub - ua) : (ub - x) / (ub - ua);
            s += gw[k] * half * phi / cplx(1, w * std::exp(x));
        }
    }
    return s;
}

struct Problem {
    int rows = 0, cols = 0;   // rows: 2 per frequency; cols: R∞, L, then the grid
    QVector<double> A, b;
    QVector<double> D;        // the weight of each first difference of γ
    QVector<double> R;        // regularisation (cols×cols): the weighted first differences of γ
};

QVector<double> ridge(const Problem &p, double lambda, double *trace, double *res) {
    const int P = p.cols;
    QVector<double> N(P * P, 0.0), rhs(P * (P + 1), 0.0);
    for (int a = 0; a < P; ++a)
        for (int c = a; c < P; ++c) {
            double s = 0;
            for (int i = 0; i < p.rows; ++i) s += p.A[i * P + a] * p.A[i * P + c];
            N[a * P + c] = N[c * P + a] = s;
        }
    QVector<double> K(P * P);
    for (int k = 0; k < P * P; ++k) K[k] = N[k] + lambda * p.R[k];
    for (int a = 0; a < P; ++a) K[a * P + a] += 1e-12 * (1 + N[a * P + a]);
    // right-hand sides: the columns of N (for the trace) and Aᵀb
    for (int a = 0; a < P; ++a) {
        for (int c = 0; c < P; ++c) rhs[a * (P + 1) + c] = N[a * P + c];
        double s = 0;
        for (int i = 0; i < p.rows; ++i) s += p.A[i * P + a] * p.b[i];
        rhs[a * (P + 1) + P] = s;
    }
    if (!rg::choleskySolve(K, P, rhs, P + 1)) {
        *trace = kNaN;
        return {};
    }
    double tr = 0;
    for (int a = 0; a < P; ++a) tr += rhs[a * (P + 1) + a];
    QVector<double> x(P);
    for (int a = 0; a < P; ++a) x[a] = rhs[a * (P + 1) + P];
    double ss = 0;
    for (int i = 0; i < p.rows; ++i) {
        double m = 0;
        for (int a = 0; a < P; ++a) m += p.A[i * P + a] * x[a];
        ss += std::pow(p.b[i] - m, 2);
    }
    *trace = tr;
    *res = ss;
    return x;
}

QVector<double> solveNonNegative(const Problem &p, double lambda) {
    const int P = p.cols;
    // augmented rows: the data, then √λ times the differences of γ
    const int G = P - 2;
    const int rows = p.rows + std::max(0, G - 1);
    QVector<double> A(rows * P, 0.0), b(rows, 0.0);
    for (int i = 0; i < p.rows; ++i) {
        for (int a = 0; a < P; ++a) A[i * P + a] = p.A[i * P + a];
        b[i] = p.b[i];
    }
    const double s = std::sqrt(lambda);
    for (int k = 0; k + 1 < G; ++k) {
        A[(p.rows + k) * P + 2 + k] = -s * p.D[k];
        A[(p.rows + k) * P + 2 + k + 1] = s * p.D[k];
    }
    return rg::nnls(A, rows, P, b);
}
}  // namespace

Result distributionOfRelaxationTimes(const DrtInput &in, DrtDetail *detail) {
    Result r;
    DrtDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    const Spectrum &s0 = in.data.s;
    const int distinct = distinctFrequencies(s0.freq);
    if (distinct < 8) {
        r.findings << make(Finding::Stop, QStringLiteral("The spectrum has %1 different frequencies: a distribution of relaxation times needs at least 8.")
                                              .arg(distinct),
                           QStringLiteral("Measure from 1 MHz (or the highest frequency the cell allows) to 0.1 Hz or lower, "
                                          "10 points per decade."));
        return done();
    }
    d.kk = linKK(s0);
    r.findings << checkSpectrum(in.data, d.kk);
    double fmin = 0, fmax = 0;
    if (in.trimEnds) d.leftOut = autoFitRange(s0, d.kk, &fmin, &fmax);
    else {
        fmin = *std::min_element(s0.freq.begin(), s0.freq.end());
        fmax = *std::max_element(s0.freq.begin(), s0.freq.end());
    }
    QVector<double> fq;
    QVector<cplx> zq;
    QVector<int> kkIdx;
    for (int i = 0; i < s0.freq.size(); ++i)
        if (s0.freq[i] >= fmin * 0.999 && s0.freq[i] <= fmax * 1.001 && s0.freq[i] > 0 && std::abs(s0.z[i]) > 0 && !d.kk.strays.contains(i)) {
            fq << s0.freq[i];
            zq << s0.z[i];
            kkIdx << i;
        }
    d.fmin = fmin, d.fmax = fmax;
    const int n = int(fq.size());
    const double decades = std::log10(fmax / fmin);
    d.perDecade = decades > 0 ? (distinctFrequencies(fq) - 1) / decades : 0;   // repeats add no resolution
    if (d.leftOut > 0)
        r.findings << make(Finding::Note, QStringLiteral("%1 points at the ends of the spectrum fail the Kramers–Kronig check or "
                                                         "show the cables; the DRT uses %2 to %3.").arg(d.leftOut).arg(hz(fmin), hz(fmax)));
    // the DRT holds only for a spectrum of a linear, stable, causal system
    int bad = 0;
    for (int i : kkIdx)
        if (d.kk.ok && d.kk.fails(i)) ++bad;
    if (!d.kk.ok)
        r.findings << make(Finding::Warning, QStringLiteral("The Kramers–Kronig check could not be made: the DRT cannot be validated."));
    else if (bad > std::max(1, n / 10))
        r.findings << make(Finding::Stop,
                           QStringLiteral("%1 of the %2 points used fail the Kramers–Kronig check: the cell changed during the "
                                          "measurement or responded non-linearly, and a DRT of such data shows peaks that are not "
                                          "processes.").arg(bad).arg(n),
                           QStringLiteral("Let the cell settle (open circuit stable to < 1 mV/min) and measure again with a "
                                          "smaller amplitude (5–10 mV rms)."));
    else if (bad > 0)
        r.findings << make(Finding::Warning, QStringLiteral("%1 points used fail the Kramers–Kronig check; small peaks near their "
                                                            "frequencies may be noise.").arg(bad));
    if (decades < 2) {
        r.findings << make(Finding::Stop, QStringLiteral("The spectrum used spans %1 decades: too little for a DRT.").arg(decades, 0, 'f', 1),
                           QStringLiteral("Measure over at least four decades of frequency."));
        return done();
    }
    if (d.perDecade < 5) {
        r.findings << make(Finding::Stop,
                           QStringLiteral("%1 points per decade: too few for a DRT (peaks closer than a decade cannot be "
                                          "told apart).").arg(d.perDecade, 0, 'f', 1),
                           QStringLiteral("Measure with 10 points per decade."));
        return done();
    }
    if (d.perDecade < 7)
        r.findings << make(Finding::Warning, QStringLiteral("%1 points per decade: neighbouring processes may merge into one "
                                                            "peak.").arg(d.perDecade, 0, 'f', 1),
                           QStringLiteral("Measure with 10 points per decade."));

    // ---- the grid: half a decade beyond the measured range at each end, at least 10 points per decade
    const double tauLo = 1 / (2 * rg::kPi * fmax), tauHi = 1 / (2 * rg::kPi * fmin);
    const double ppd = std::clamp(std::round(d.perDecade), 10.0, 20.0);
    int M = int(std::round((decades + 1) * ppd)) + 1;
    if (M > 140) M = 140;
    QVector<double> u(M);
    const double u0 = std::log(tauLo) - 0.5 * std::log(10.0), u1 = std::log(tauHi) + 0.5 * std::log(10.0);
    for (int m = 0; m < M; ++m) u[m] = u0 + (u1 - u0) * m / (M - 1);
    const double h = (u1 - u0) / (M - 1);
    double zref = 0;
    for (const cplx &z : zq) zref = std::max(zref, std::abs(z));
    const double wmax = 2 * rg::kPi * fmax;

    Problem p;
    p.rows = 2 * n;
    p.cols = M + 2;
    p.A.fill(0.0, p.rows * p.cols);
    p.b.resize(p.rows);
    for (int i = 0; i < n; ++i) {
        const double w = 2 * rg::kPi * fq[i], wt = 1 / std::abs(zq[i]);
        // scaled unknowns: R∞/zref, L·ωmax/zref, γ_m/zref
        p.A[(2 * i) * p.cols + 0] = zref * wt;
        p.A[(2 * i + 1) * p.cols + 1] = zref / wmax * w * wt;
        for (int m = 0; m < M; ++m) {
            const cplx k = hatKernel(w, u, m) * zref * wt;
            p.A[(2 * i) * p.cols + 2 + m] = k.real();
            p.A[(2 * i + 1) * p.cols + 2 + m] = k.imag();
        }
        p.b[2 * i] = zq[i].real() * wt;
        p.b[2 * i + 1] = zq[i].imag() * wt;
    }
    // the residuals are shares of |Z|, so the roughness is, too: a step of γ counts relative to |Z| at that time constant.
    // Without this an arc of 20 Ω before one of 20 kΩ is hardly regularised at all, or the large one far too much
    QVector<int> byF(n);
    for (int i = 0; i < n; ++i) byF[i] = i;
    std::sort(byF.begin(), byF.end(), [&fq](int a, int b) { return fq[a] > fq[b]; });   // short τ first
    auto modulusAt = [&](double lnTau) {
        const double lf = -lnTau - std::log(2 * rg::kPi);
        if (lf >= std::log(fq[byF[0]])) return std::abs(zq[byF[0]]);
        for (int k = 1; k < n; ++k) {
            const double a = std::log(fq[byF[k - 1]]), b = std::log(fq[byF[k]]);
            if (lf >= b) {
                const double t = a > b ? (a - lf) / (a - b) : 0;
                return std::exp((1 - t) * std::log(std::abs(zq[byF[k - 1]])) + t * std::log(std::abs(zq[byF[k]])));
            }
        }
        return std::abs(zq[byF[n - 1]]);
    };
    p.D.resize(M - 1);
    p.R.fill(0.0, p.cols * p.cols);
    for (int k = 0; k + 1 < M; ++k) {   // ((γ_{k+1} − γ_k) / |Z|)²
        const int a = 2 + k, b = 3 + k;
        p.D[k] = zref / modulusAt(0.5 * (u[k] + u[k + 1]));
        const double q = p.D[k] * p.D[k];
        p.R[a * p.cols + a] += q, p.R[b * p.cols + b] += q;
        p.R[a * p.cols + b] -= q, p.R[b * p.cols + a] -= q;
    }

    // ---- λ: the L-curve's corner (Hansen 1992), or generalised cross-validation; both on the unconstrained ridge
    double lambda = in.lambda;
    if (!(lambda > 0)) {
        double best = INFINITY;
        QVector<double> lr, le;   // log residual norm, log seminorm |Dγ|
        for (int k = 0; k <= 48; ++k) {
            const double lam = std::pow(10.0, -6 + 7.0 * k / 48);
            double tr = 0, res = 0;
            const QVector<double> x = ridge(p, lam, &tr, &res);
            if (x.isEmpty() || !std::isfinite(tr)) continue;
            const double g = p.rows * res / std::pow(std::max(1e-9, p.rows - tr), 2);
            double eta = 0;
            for (int m = 0; m + 1 < M; ++m) eta += std::pow((x[3 + m] - x[2 + m]) * p.D[m], 2);
            d.lambdas << lam;
            d.gcv << g;
            lr << 0.5 * std::log(std::max(res, 1e-300));
            le << 0.5 * std::log(std::max(eta, 1e-300));
            if (in.choice == DrtInput::Gcv && g < best) best = g, lambda = lam;
        }
        if (in.choice == DrtInput::LCurve) {
            // curvature of (log ρ, log η) against log λ: the corner (the roughness falling steeply at a nearly constant
            // residual, then the residual rising at a nearly constant roughness) turns counter-clockwise as λ grows,
            // so it is the largest positive curvature (Hansen & O'Leary 1993); the bend at large λ, where the solution
            // is smoothed away, has negative curvature and is not the corner
            int bestK = -1;
            double bestKappa = 0;
            for (int k = 2; k + 2 < lr.size(); ++k) {
                const double r1 = (lr[k + 1] - lr[k - 1]) / 2, e1 = (le[k + 1] - le[k - 1]) / 2;
                const double r2 = (lr[k + 2] - 2 * lr[k] + lr[k - 2]) / 4, e2 = (le[k + 2] - 2 * le[k] + le[k - 2]) / 4;
                const double den = std::pow(r1 * r1 + e1 * e1, 1.5);
                if (!(den > 0) || !(r1 > 0) || !(e1 < 0)) continue;
                const double kappa = (r1 * e2 - r2 * e1) / den;
                if (kappa > bestKappa) bestKappa = kappa, bestK = k;
            }
            if (bestK >= 0) {
                lambda = d.lambdas[bestK];
                d.lambdaSelector = QStringLiteral("L-curve");
            } else {
                for (int k = 0; k < d.gcv.size(); ++k)
                    if (d.gcv[k] < best) best = d.gcv[k], lambda = d.lambdas[k];
            }
        }
        if (d.lambdaSelector.isEmpty()) d.lambdaSelector = QStringLiteral("GCV");
        if (!(lambda > 0)) {
            r.findings << make(Finding::Stop, QStringLiteral("The inversion failed (the equations could not be solved)."));
            return done();
        }
        if (lambda <= 1.01e-6 || lambda >= 9.9)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The automatic choice gave λ = %1, at the end of the range searched: the "
                                              "regularisation may be too weak or too strong.").arg(lambda, 0, 'g', 2),
                               QStringLiteral("Compare with a fixed λ (1e-3 is a common start) before trusting small peaks."));
    }
    d.lambda = lambda;
    if (d.lambdaSelector.isEmpty()) d.lambdaSelector = QStringLiteral("Fixed");
    auto gammaOf = [&](double lam, double *rinf, double *ind) {
        const QVector<double> x = solveNonNegative(p, lam);
        QVector<double> g(M);
        for (int m = 0; m < M; ++m) g[m] = x[2 + m] * zref;
        if (rinf) *rinf = x[0] * zref;
        if (ind) *ind = x[1] * zref / wmax;
        return g;
    };
    d.gamma = gammaOf(lambda, &d.rInf, &d.inductance);
    d.gammaLo = gammaOf(lambda / 3, nullptr, nullptr);
    d.gammaHi = gammaOf(lambda * 3, nullptr, nullptr);
    d.tau.resize(M);
    for (int m = 0; m < M; ++m) d.tau[m] = std::exp(u[m]);
    // the model at the measured frequencies
    double err = 0;
    for (int i = 0; i < n; ++i) {
        const double w = 2 * rg::kPi * fq[i];
        cplx z = cplx(d.rInf, w * d.inductance);
        for (int m = 0; m < M; ++m) z += d.gamma[m] * hatKernel(w, u, m);
        d.fitFreq << fq[i];
        d.zFit << z;
        err += std::abs(z - zq[i]) / std::abs(zq[i]);
    }
    d.meanError = err / n;
    auto area = [&](const QVector<double> &g, int a, int b) {
        if (a == b) return 0.0;
        double s = 0;
        for (int m = a; m <= b; ++m) s += g[m] * ((m == a || m == b) ? 0.5 : 1.0);
        return s * h;
    };
    d.rPol = area(d.gamma, 0, M - 1);

    // ---- peaks: local maxima above 3 % of the largest or 10 % of |Z| at their own frequency, split at the minima between them
    auto topsOf = [&](const QVector<double> &g) {
        double gmax = 0;
        for (double x : g) gmax = std::max(gmax, x);
        QVector<int> tops, weak;   // weak: below 3 % of the largest
        for (int m = 0; m < M; ++m) {
            const double l = m > 0 ? g[m - 1] : -1, rr = m + 1 < M ? g[m + 1] : -1;
            if (!(g[m] >= l && g[m] > rr)) continue;
            // a small peak beside a tail or a much larger arc counts when it is a visible part of the impedance there
            if (!(g[m] > 0.03 * gmax)) {
                if (!(g[m] > 0.1 * modulusAt(u[m]))) continue;
                // but not a ripple on the tail itself: there the cell is mostly capacitive, or γ does not fall to half
                int at = 0;
                for (int i = 1; i < n; ++i)
                    if (std::abs(std::log(fq[i] * 2 * rg::kPi) + u[m]) < std::abs(std::log(fq[at] * 2 * rg::kPi) + u[m])) at = i;
                const double angle = -std::arg(zq[at]) * 180 / rg::kPi;   // an arc just before a large one reaches 50-70°, and stands out more
                if (angle > 70 || (angle > 50 && !(g[m] > 0.3 * modulusAt(u[m])))) continue;
                auto falls = [&](int dir) {
                    for (int k = m + dir; k >= 0 && k < M && g[k] <= g[m]; k += dir)
                        if (g[k] < 0.5 * g[m]) return true;
                    return false;
                };
                if (!falls(-1) || !falls(1)) continue;
                weak << m;
            }
            // two tops within a factor of 2 in τ are one process: no DRT resolves them (a sharp arc between grid points)
            if (!tops.isEmpty() && u[m] - u[tops.last()] < std::log(2.0)) {
                if (g[m] > g[tops.last()]) tops.last() = m;
                continue;
            }
            tops << m;
        }
        // of the weak ones, those at least half as large (relative to |Z|) as any other weak one within 1.5 decades, a
        // quarter further away: the arc, not its ripples
        tops.erase(std::remove_if(tops.begin(), tops.end(), [&](int m) {
            double strongest = 0;
            for (int k : weak)
                strongest = std::max(strongest, g[k] / modulusAt(u[k]) * (std::abs(u[k] - u[m]) < std::log(30.0) ? 1 : 0.5));
            return weak.contains(m) && g[m] / modulusAt(u[m]) < 0.5 * strongest; }), tops.end());
        return tops;
    };
    const QVector<int> tops = topsOf(d.gamma);
    QVector<int> boundaries{0};
    for (int k = 1; k < tops.size(); ++k) {
        const auto first = d.gamma.cbegin() + tops[k - 1];
        const auto last = d.gamma.cbegin() + tops[k] + 1;
        const auto low = std::min_element(first, last);
        auto end = low;
        while (end + 1 < last && *(end + 1) == *low) ++end;
        boundaries << int(low - d.gamma.cbegin() + (end - low) / 2);
    }
    boundaries << M - 1;
    // ---- what the spectrum fixes: γ again with the largest λ that still describes it as well (a peak that is gone there is
    // not needed), and from eight parts of the points, two thirds each, with either λ
    struct Again { QVector<double> gamma; QVector<int> tops; double rInf = 0; };
    QVector<Again> parts;
    Again smooth{d.gamma, tops, d.rInf};
    {
        auto misfit = [&](const QVector<double> &g, double rinf, double ind) {
            double ss = 0;
            for (int i = 0; i < p.rows; ++i) {
                double m = p.A[i * p.cols] * rinf / zref + p.A[i * p.cols + 1] * ind * wmax / zref;
                for (int k = 0; k < M; ++k) m += p.A[i * p.cols + 2 + k] * g[k] / zref;
                ss += std::pow(p.b[i] - m, 2);
            }
            return ss;
        };
        const double limit = 1.15 * misfit(d.gamma, d.rInf, d.inductance) + p.rows * 9e-8;   // 0.03 % of |Z|: the model itself
        d.lambdaMax = lambda;
        for (double lam = 3 * lambda; lam < 300 && lam < 3000 * lambda; lam *= 3) {
            double rinf = 0, ind = 0;
            const QVector<double> g = gammaOf(lam, &rinf, &ind);
            if (misfit(g, rinf, ind) > limit) break;
            d.lambdaMax = lam, smooth = Again{g, topsOf(g), rinf};
        }
        std::mt19937 rng(1);
        const Problem whole = p;
        for (int part = 0; part < 8; ++part) {
            QVector<int> pick(n);
            for (int i = 0; i < n; ++i) pick[i] = i;
            for (int i = n - 1; i > 0; --i) std::swap(pick[i], pick[int(rng() % unsigned(i + 1))]);
            for (int i = 2 * n / 3; i < n; ++i)   // a third of the points without weight
                for (int row = 2 * pick[i]; row < 2 * pick[i] + 2; ++row) {
                    for (int c = 0; c < p.cols; ++c) p.A[row * p.cols + c] = 0;
                    p.b[row] = 0;
                }
            Again x;
            x.gamma = gammaOf(part % 2 ? d.lambdaMax : lambda, &x.rInf, nullptr);
            x.tops = topsOf(x.gamma);
            parts << x;
            p = whole;
        }
    }
    // the scatter over the parts, less points each (delete-a-third jackknife: twice the variance), and the choice of λ
    auto spread = [&](auto value) {
        const double v0 = value(Again{d.gamma, tops, d.rInf}), dv = value(smooth) - v0;
        double sum[2] = {0, 0}, ss = 0;
        for (int q = 0; q < parts.size(); ++q) sum[q % 2] += value(parts[q]) / (parts.size() / 2);
        for (int q = 0; q < parts.size(); ++q) ss += std::pow(value(parts[q]) - sum[q % 2], 2);
        return std::sqrt(2 * ss / std::max<double>(1, parts.size() - 2) + dv * dv);
    };
    double beyond = 0;   // the area at time constants outside the range measured: extrapolated
    for (int m = 0; m < M; ++m)
        if (u[m] < std::log(tauLo) || u[m] > std::log(tauHi)) beyond += d.gamma[m] * h;
    d.rPolErr = std::sqrt(std::pow(spread([&](const Again &x) { return area(x.gamma, 0, M - 1); }), 2) + std::pow(0.5 * beyond, 2) +
                          std::pow(0.002 * d.rPol, 2));   // 0.2 %: the grid
    d.rInfErr = spread([&](const Again &x) { return x.rInf; });
    for (int k = 0; k < tops.size(); ++k) {
        DrtPeak pk;
        const int t = tops[k];
        const int a = boundaries[k], b = boundaries[k + 1];
        pk.first = a, pk.last = b;
        // the top by a parabola through the three grid points
        double ut = u[t];
        if (t > 0 && t + 1 < M) {
            const double y0 = d.gamma[t - 1], y1 = d.gamma[t], y2 = d.gamma[t + 1], den = y0 - 2 * y1 + y2;
            if (den < 0) ut += 0.5 * h * (y0 - y2) / den;
        }
        pk.tau = std::exp(ut);
        pk.f = 1 / (2 * rg::kPi * pk.tau);
        pk.gammaMax = d.gamma[t];
        pk.r = area(d.gamma, a, b);
        pk.rErr = spread([&](const Again &x) { return area(x.gamma, a, b); });
        auto samePeak = [&](const Again &x) {   // the same peak there: the nearest top within a factor of 2.5 in τ
            double best = std::log(2.5), at = kNaN;
            for (int m : x.tops)
                if (std::abs(u[m] - u[t]) < best) best = std::abs(u[m] - u[t]), at = u[m];
            return at;
        };
        int seen = 0;
        double s2 = 0;
        for (const Again &x : parts)
            if (const double at = samePeak(x); std::isfinite(at)) ++seen, s2 += std::pow(at - u[t], 2);
        pk.possible = seen < 7 || !std::isfinite(samePeak(smooth));
        pk.tauErr = pk.tau * std::sqrt(2 * s2 / std::max(1, seen) + h * h / 12);
        pk.nearEdge = pk.tau < tauLo * std::sqrt(10.0) || pk.tau > tauHi / std::sqrt(10.0);
        d.peaks << pk;
    }

    // the flank of a depressed arc (a constant-phase element) shows small side peaks at either side of it
    for (int k = 0; k < d.peaks.size(); ++k)
        for (int q = std::max(0, k - 1); q <= std::min(int(d.peaks.size()) - 1, k + 1); ++q)
            if (q != k && d.peaks[k].r < 0.08 * d.peaks[q].r && std::abs(std::log10(d.peaks[k].tau / d.peaks[q].tau)) < 1.6) d.peaks[k].possible = true;

    // ---- findings on the result
    if (d.meanError > 0.03)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The DRT describes the spectrum to %1 % on average: part of it is not a sum of "
                                          "relaxations (a series capacitance of blocking electrodes, or diffusion that does not "
                                          "end within the range).").arg(d.meanError * 100, 0, 'f', 1),
                           QStringLiteral("Read only the peaks well inside the range; fit a circuit for the rest."));
    {   // capacitive low-frequency end: blocking electrodes or open diffusion
        int lo = 0;
        for (int i = 1; i < n; ++i)
            if (fq[i] < fq[lo]) lo = i;
        const double ph = -std::arg(zq[lo]) * 180 / rg::kPi;
        if (ph > 60)
            r.findings << make(Finding::Warning,
                               QStringLiteral("At the lowest frequency the phase is %1°: the cell is capacitive there (blocking "
                                              "electrodes or diffusion), which a DRT cannot hold; the rise of γ at the long-τ end "
                                              "is not a process.").arg(ph, 0, 'f', 0),
                               QStringLiteral("Read the peaks at shorter τ; for blocking cells use Conductivity instead."));
    }
    int edge = 0;
    for (const DrtPeak &pk : d.peaks) edge += pk.nearEdge;
    if (edge > 0)
        r.findings << make(Finding::Warning,
                           QStringLiteral("%1 peak(s) lie within half a decade of the measured range's ends: such peaks are often "
                                          "artefacts of the inversion (a process only partly inside the range).").arg(edge),
                           QStringLiteral("Extend the frequency range by a decade on that side before reporting them."));
    QStringList maybe;
    for (int k = 0; k < d.peaks.size(); ++k)
        if (d.peaks[k].possible && !d.peaks[k].nearEdge) maybe << QString::number(k + 1);
    if (!maybe.isEmpty())
        r.findings << make(Finding::Warning,
                           (maybe.size() == 1 ? QStringLiteral("Peak %1 is only possible: it") : QStringLiteral("Peaks %1 are only possible: each"))
                                   .arg(maybe.join(QStringLiteral(", "))) +
                               QStringLiteral(" disappears when some points or the regularisation change, or is a small side peak such as a depressed "
                                              "arc has. It need not be a process."),
                           QStringLiteral("Repeat the spectrum: a process returns at the same τ."));
    if (d.peaks.isEmpty())
        r.findings << make(Finding::Warning, QStringLiteral("No peak was found: the spectrum shows no relaxation in its range."));
    if (d.inductance > 0 && fmax * d.inductance * 2 * rg::kPi > 0.05 * d.rInf)
        r.findings << make(Finding::Note, QStringLiteral("An inductance of %1 H (cables) is part of the model.").arg(d.inductance, 0, 'g', 2));
    r.findings << make(Finding::Note,
                       QStringLiteral("λ = %1 (%2); the ± is the spread over parts of the spectrum and over λ up to %3.")
                           .arg(lambda, 0, 'g', 2)
                           .arg(in.lambda > 0 ? QStringLiteral("set by hand")
                                            : in.choice == DrtInput::LCurve ? QStringLiteral("the L-curve's corner")
                                                                             : QStringLiteral("generalised cross-validation"))
                           .arg(d.lambdaMax, 0, 'g', 2));

    r.values << Quantity{QStringLiteral("Polarisation resistance (area under γ)"), QStringLiteral("Ω"), d.rPol, d.rPolErr};
    r.values << Quantity{QStringLiteral("High-frequency resistance R∞"), QStringLiteral("Ω"), d.rInf, d.rInfErr};
    int stable = 0;
    for (const DrtPeak &pk : d.peaks) stable += !pk.possible && !pk.nearEdge;
    r.values << Quantity{QStringLiteral("Stable peaks"), QString(), double(stable), 0};
    for (int k = 0; k < d.peaks.size(); ++k) {
        const DrtPeak &pk = d.peaks[k];
        const QString pre = QStringLiteral("Peak %1%2: ").arg(k + 1).arg(pk.nearEdge ? QStringLiteral(" (edge)") : pk.possible ? QStringLiteral(" (possible)") : QString());
        r.values << Quantity{pre + QStringLiteral("τ"), QStringLiteral("s"), pk.tau, pk.tauErr};
        r.values << Quantity{pre + QStringLiteral("frequency"), QStringLiteral("Hz"), pk.f, pk.f * pk.tauErr / pk.tau};
        r.values << Quantity{pre + QStringLiteral("R"), QStringLiteral("Ω"), pk.r, pk.rErr};
    }
    return done();
}

}  // namespace echem
