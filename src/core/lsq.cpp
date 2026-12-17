#include "core/lsq.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <limits>

namespace echem {

double LsqResult::aic() const {
    const int k = int(p.size());
    if (n <= k + 1 || !(ssr > 0)) return std::numeric_limits<double>::infinity();
    return n * std::log(ssr / n) + 2.0 * k + 2.0 * k * (k + 1) / (n - k - 1);
}

namespace {
// solves A x = b (A symmetric positive definite, n small) by Gaussian elimination with partial pivoting; false if singular
bool solve(QVector<double> a, QVector<double> b, int n, QVector<double> *x) {
    for (int c = 0; c < n; ++c) {
        int piv = c;
        for (int r = c + 1; r < n; ++r)
            if (std::abs(a[r * n + c]) > std::abs(a[piv * n + c])) piv = r;
        if (!(std::abs(a[piv * n + c]) > 1e-300)) return false;
        if (piv != c) {
            for (int k = 0; k < n; ++k) std::swap(a[c * n + k], a[piv * n + k]);
            std::swap(b[c], b[piv]);
        }
        for (int r = c + 1; r < n; ++r) {
            const double f = a[r * n + c] / a[c * n + c];
            for (int k = c; k < n; ++k) a[r * n + k] -= f * a[c * n + k];
            b[r] -= f * b[c];
        }
    }
    x->resize(n);
    for (int r = n - 1; r >= 0; --r) {
        double s = b[r];
        for (int k = r + 1; k < n; ++k) s -= a[r * n + k] * (*x)[k];
        (*x)[r] = s / a[r * n + r];
    }
    return true;
}
bool invert(const QVector<double> &a, int n, QVector<double> *inv) {
    *inv = QVector<double>(n * n, 0);
    for (int c = 0; c < n; ++c) {
        QVector<double> e(n, 0), col;
        e[c] = 1;
        if (!solve(a, e, n, &col)) return false;
        for (int r = 0; r < n; ++r) (*inv)[r * n + c] = col[r];
    }
    return true;
}
}  // namespace

LsqResult lsqFit(const std::function<double(const QVector<double> &, double)> &model, const QVector<double> &x,
                 const QVector<double> &y, QVector<double> p, const QVector<double> &lo, const QVector<double> &hi,
                 const QVector<double> &weights, int maxIter) {
    LsqResult r;
    const int m = int(x.size()), k = int(p.size());
    r.n = m;
    if (m == 0 || y.size() != m || k == 0) return r;
    auto clampP = [&](QVector<double> &q) {
        for (int j = 0; j < k; ++j) {
            if (j < lo.size() && std::isfinite(lo[j])) q[j] = std::max(q[j], lo[j]);
            if (j < hi.size() && std::isfinite(hi[j])) q[j] = std::min(q[j], hi[j]);
        }
    };
    auto w = [&](int i) { return i < weights.size() ? weights[i] : 1.0; };
    auto ssr = [&](const QVector<double> &q) {
        double s = 0;
        for (int i = 0; i < m; ++i) {
            const double d = y[i] - model(q, x[i]);
            s += w(i) * d * d;
        }
        return std::isfinite(s) ? s : std::numeric_limits<double>::infinity();
    };
    clampP(p);
    double cur = ssr(p), lambda = 1e-3;
    QVector<double> J(m * k), res(m);
    for (int it = 0; it < maxIter; ++it) {
        r.iterations = it + 1;
        for (int i = 0; i < m; ++i) res[i] = y[i] - model(p, x[i]);
        for (int j = 0; j < k; ++j) {
            QVector<double> q = p;
            const double h = 1e-6 * std::max(std::abs(p[j]), 1e-6);
            q[j] += h;
            for (int i = 0; i < m; ++i) J[i * k + j] = (model(q, x[i]) - model(p, x[i])) / h;
        }
        QVector<double> A(k * k, 0), g(k, 0);
        for (int i = 0; i < m; ++i)
            for (int a = 0; a < k; ++a) {
                g[a] += w(i) * J[i * k + a] * res[i];
                for (int b = 0; b < k; ++b) A[a * k + b] += w(i) * J[i * k + a] * J[i * k + b];
            }
        bool improved = false;
        for (int tries = 0; tries < 12 && !improved; ++tries) {
            QVector<double> B = A, dp;
            for (int a = 0; a < k; ++a) B[a * k + a] *= 1 + lambda;
            for (int a = 0; a < k; ++a) B[a * k + a] += 1e-12;
            if (!solve(B, g, k, &dp)) {
                lambda *= 10;
                continue;
            }
            QVector<double> q = p;
            for (int a = 0; a < k; ++a) q[a] += dp[a];
            clampP(q);
            const double s = ssr(q);
            if (s < cur) {
                const double rel = (cur - s) / std::max(cur, 1e-300);
                p = q, cur = s, lambda = std::max(lambda / 10, 1e-12), improved = true;
                if (rel < 1e-10) it = maxIter;   // converged
            } else {
                lambda *= 10;
            }
        }
        if (!improved) break;
    }
    r.p = p;
    r.ssr = cur;
    r.ok = std::isfinite(cur);
    // uncertainties: (JᵀWJ)⁻¹ · ssr/(n − k)
    r.err = QVector<double>(k, std::numeric_limits<double>::quiet_NaN());
    if (m > k) {
        for (int j = 0; j < k; ++j) {
            QVector<double> q = p;
            const double h = 1e-6 * std::max(std::abs(p[j]), 1e-6);
            q[j] += h;
            for (int i = 0; i < m; ++i) J[i * k + j] = (model(q, x[i]) - model(p, x[i])) / h;
        }
        QVector<double> A(k * k, 0), inv;
        for (int i = 0; i < m; ++i)
            for (int a = 0; a < k; ++a)
                for (int b = 0; b < k; ++b) A[a * k + b] += w(i) * J[i * k + a] * J[i * k + b];
        if (invert(A, k, &inv)) {
            const double s2 = cur / (m - k);
            r.covariance = inv;
            for (double &v : r.covariance) v *= s2;
            for (int j = 0; j < k; ++j) r.err[j] = std::sqrt(std::max(0.0, inv[j * k + j] * s2));
        }
    }
    return r;
}

}  // namespace echem
