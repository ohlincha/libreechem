// Small numerical helpers shared by the analyses in drt.*, voltammetry.*, coulometry.*, gitt.*, arrhenius.*:
// straight lines with their uncertainties, the longest straight stretch of a curve, medians, dense linear algebra.
#pragma once

#include <QVector>
#include <algorithm>
#include <cmath>
#include <limits>

namespace echem {
namespace rg {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kPi = 3.14159265358979323846;
constexpr double kFaraday = 96485.33212;    // C/mol
constexpr double kGas = 8.314462618;        // J/(mol K)
constexpr double kBoltzmannEv = 8.617333262e-5;   // eV/K

struct Line {
    double slope = kNaN, intercept = kNaN, r2 = kNaN, slopeErr = 0, interceptErr = 0, sd = 0;
    int n = 0;
    double at(double x) const { return intercept + slope * x; }
};

// ordinary least squares y = a + b·x over points a..b (inclusive; default all)
inline Line fitLine(const QVector<double> &x, const QVector<double> &y, int first = 0, int last = -1) {
    Line l;
    if (last < 0) last = int(std::min(x.size(), y.size())) - 1;
    double sx = 0, sy = 0;
    int n = 0;
    for (int i = first; i <= last; ++i)
        if (std::isfinite(x[i]) && std::isfinite(y[i])) sx += x[i], sy += y[i], ++n;
    l.n = n;
    if (n < 2) return l;
    const double mx = sx / n, my = sy / n;
    double sxx = 0, sxy = 0, syy = 0;
    for (int i = first; i <= last; ++i) {
        if (!std::isfinite(x[i]) || !std::isfinite(y[i])) continue;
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
        for (int i = first; i <= last; ++i)
            if (std::isfinite(x[i]) && std::isfinite(y[i])) ss += std::pow(y[i] - l.intercept - l.slope * x[i], 2);
        const double s2 = ss / (n - 2);
        l.sd = std::sqrt(s2);
        l.slopeErr = std::sqrt(s2 / sxx);
        l.interceptErr = std::sqrt(s2 * (1.0 / n + mx * mx / sxx));
    }
    return l;
}

// is a quadratic term significant over first..last: beyond twice its standard error, and bending the line by more
// than relTol of y's range (so that noise-free data do not count every rounding as curvature)?
inline bool curved(const QVector<double> &x, const QVector<double> &y, int first, int last, double relTol = 1e-3) {
    int n = 0;
    double mx = 0;
    auto valid = [&](int i) { return std::isfinite(x[i]) && std::isfinite(y[i]); };
    for (int i = first; i <= last; ++i)
        if (valid(i)) mx += x[i], ++n;
    if (n < 5) return false;
    mx /= n;
    double A[3][3] = {{0}}, B[3] = {0};
    for (int i = first; i <= last; ++i) {
        if (!valid(i)) continue;
        const double u = x[i] - mx, v[3] = {1, u, u * u};
        for (int a = 0; a < 3; ++a) {
            B[a] += v[a] * y[i];
            for (int b = 0; b < 3; ++b) A[a][b] += v[a] * v[b];
        }
    }
    auto det3 = [](double M[3][3]) {
        return M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
               M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
    };
    const double det = det3(A);
    if (!(std::abs(det) > 0)) return false;
    double c[3];
    for (int k = 0; k < 3; ++k) {
        double M[3][3];
        for (int a = 0; a < 3; ++a)
            for (int b = 0; b < 3; ++b) M[a][b] = b == k ? B[a] : A[a][b];
        c[k] = det3(M) / det;
    }
    double ss = 0;
    for (int i = first; i <= last; ++i) {
        if (!valid(i)) continue;
        const double u = x[i] - mx;
        ss += std::pow(y[i] - c[0] - c[1] * u - c[2] * u * u, 2);
    }
    const double s2 = ss / std::max(1, n - 3);
    const double cof22 = A[0][0] * A[1][1] - A[0][1] * A[1][0];
    const double se2 = std::sqrt(std::max(0.0, s2 * cof22 / det));
    double xlo = INFINITY, xhi = -INFINITY, ylo = INFINITY, yhi = -INFINITY;
    for (int i = first; i <= last; ++i)
        if (valid(i)) xlo = std::min(xlo, x[i]), xhi = std::max(xhi, x[i]), ylo = std::min(ylo, y[i]), yhi = std::max(yhi, y[i]);
    const double bend = std::abs(c[2]) * std::pow(0.5 * (xhi - xlo), 2);
    return std::isfinite(se2) && std::abs(c[2]) > 2 * se2 && bend > relTol * (yhi - ylo);
}

// the longest stretch of at least minPts points within [from, to] where y is straight in x (r² ≥ r2min and no
// significant curvature); the start is searched over the first half, the end over the second. False: none.
inline bool straightStretch(const QVector<double> &x, const QVector<double> &y, int from, int to, int minPts, double r2min, int *a,
                            int *b) {
    int bestA = -1, bestB = -1;
    const int n = to - from + 1;
    if (n < minPts) return false;
    const int stepA = std::max(1, n / 60), stepB = std::max(1, n / 60);
    for (int i0 = from; i0 <= from + n / 2; i0 += stepA)
        for (int i1 = to; i1 >= i0 + minPts - 1; i1 -= stepB) {
            if (bestA >= 0 && i1 - i0 <= bestB - bestA) break;
            const Line l = fitLine(x, y, i0, i1);
            if (l.n < minPts || !(l.r2 >= r2min) || !std::isfinite(x[i0]) || !std::isfinite(y[i0]) ||
                !std::isfinite(x[i1]) || !std::isfinite(y[i1])) continue;
            if (curved(x, y, i0, i1)) continue;
            bestA = i0, bestB = i1;
            break;
        }
    if (bestA < 0) return false;
    *a = bestA, *b = bestB;
    return true;
}

inline double median(QVector<double> v) {
    v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return !std::isfinite(x); }), v.end());
    if (v.isEmpty()) return kNaN;
    std::sort(v.begin(), v.end());
    const int n = int(v.size());
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

// linear interpolation of y at x0 along a monotonic or any run of x (first crossing); NaN outside
inline double interpolate(const QVector<double> &x, const QVector<double> &y, int first, int last, double x0) {
    for (int k = first; k < last; ++k) {
        const double a = x[k], b = x[k + 1];
        if (!std::isfinite(a) || !std::isfinite(b)) continue;
        if ((a <= x0 && x0 <= b) || (b <= x0 && x0 <= a)) {
            if (a == b) return 0.5 * (y[k] + y[k + 1]);
            return y[k] + (y[k + 1] - y[k]) * (x0 - a) / (b - a);
        }
    }
    return kNaN;
}

// Cholesky solve of the symmetric positive definite n×n matrix A (row-major) for each column of B (n×m); false if
// A is not positive definite. A is overwritten by its factor.
inline bool choleskySolve(QVector<double> &A, int n, QVector<double> &B, int m) {
    for (int j = 0; j < n; ++j) {
        double s = A[j * n + j];
        for (int k = 0; k < j; ++k) s -= A[j * n + k] * A[j * n + k];
        if (!(s > 0)) return false;
        const double d = std::sqrt(s);
        A[j * n + j] = d;
        for (int i = j + 1; i < n; ++i) {
            double t = A[i * n + j];
            for (int k = 0; k < j; ++k) t -= A[i * n + k] * A[j * n + k];
            A[i * n + j] = t / d;
        }
    }
    for (int c = 0; c < m; ++c) {
        for (int i = 0; i < n; ++i) {
            double t = B[i * m + c];
            for (int k = 0; k < i; ++k) t -= A[i * n + k] * B[k * m + c];
            B[i * m + c] = t / A[i * n + i];
        }
        for (int i = n - 1; i >= 0; --i) {
            double t = B[i * m + c];
            for (int k = i + 1; k < n; ++k) t -= A[k * n + i] * B[k * m + c];
            B[i * m + c] = t / A[i * n + i];
        }
    }
    return true;
}

// non-negative least squares min |A x − b|, x ≥ 0 (Lawson and Hanson, on the normal equations); A is rows×cols,
// row-major
inline QVector<double> nnls(const QVector<double> &A, int rows, int cols, const QVector<double> &b, int maxIter = 0) {
    QVector<double> G(cols * cols, 0.0), c(cols, 0.0);
    for (int i = 0; i < rows; ++i) {
        const double *ai = A.constData() + i * cols;
        for (int j = 0; j < cols; ++j) {
            if (ai[j] == 0) continue;
            c[j] += ai[j] * b[i];
            for (int k = j; k < cols; ++k) G[j * cols + k] += ai[j] * ai[k];
        }
    }
    for (int j = 0; j < cols; ++j)
        for (int k = 0; k < j; ++k) G[j * cols + k] = G[k * cols + j];
    QVector<double> x(cols, 0.0), w(cols), z(cols);
    QVector<bool> P(cols, false);
    if (maxIter <= 0) maxIter = 3 * cols + 30;
    auto gradient = [&] {
        for (int j = 0; j < cols; ++j) {
            double s = c[j];
            for (int k = 0; k < cols; ++k) s -= G[j * cols + k] * x[k];
            w[j] = s;
        }
    };
    auto solveP = [&]() -> bool {
        QVector<int> idx;
        for (int j = 0; j < cols; ++j)
            if (P[j]) idx << j;
        const int m = int(idx.size());
        QVector<double> N(m * m), r(m);
        for (int a = 0; a < m; ++a) {
            for (int k = 0; k < m; ++k) N[a * m + k] = G[idx[a] * cols + idx[k]];
            N[a * m + a] *= 1 + 1e-12;
            r[a] = c[idx[a]];
        }
        if (!choleskySolve(N, m, r, 1)) return false;
        z.fill(0);
        for (int a = 0; a < m; ++a) z[idx[a]] = r[a];
        return true;
    };
    double gmax = 0;
    for (int j = 0; j < cols; ++j) gmax = std::max(gmax, G[j * cols + j]);
    const double tol = 1e-12 * std::max(1.0, gmax);
    for (int it = 0; it < maxIter; ++it) {
        gradient();
        int jmax = -1;
        double wmax = tol;
        for (int j = 0; j < cols; ++j)
            if (!P[j] && w[j] > wmax) wmax = w[j], jmax = j;
        if (jmax < 0) break;
        P[jmax] = true;
        for (int inner = 0; inner < 3 * cols; ++inner) {
            if (!solveP()) {
                P[jmax] = false;
                return x;
            }
            bool allPos = true;
            for (int j = 0; j < cols; ++j)
                if (P[j] && z[j] <= 0) allPos = false;
            if (allPos) {
                x = z;
                break;
            }
            double alpha = 1;
            for (int j = 0; j < cols; ++j)
                if (P[j] && z[j] <= 0) alpha = std::min(alpha, x[j] / (x[j] - z[j]));
            for (int j = 0; j < cols; ++j) {
                x[j] += alpha * (z[j] - x[j]);
                if (P[j] && x[j] <= 1e-15 * (1 + std::abs(z[j]))) P[j] = false, x[j] = 0;
            }
        }
    }
    return x;
}

}  // namespace rg
}  // namespace echem
