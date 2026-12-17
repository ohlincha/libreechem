#pragma once
// Nonlinear least squares (Levenberg–Marquardt, numerical Jacobian) for real-valued models: fade curves, dQ/dV peaks.
// Uncertainties from the covariance matrix scaled by the residual variance (k = 1).
#include <QVector>
#include <functional>

namespace echem {

struct LsqResult {
    QVector<double> p, err;   // parameters and their standard uncertainties
    QVector<double> covariance;   // row-major, empty when the Jacobian is singular
    double ssr = 0;           // sum of squared residuals
    int n = 0, iterations = 0;
    bool ok = false;
    double aic() const;       // Akaike information criterion (small-sample corrected), to compare models
};

// model(p, x) -> y; lo/hi: bounds per parameter (may be empty); weights: 1/σ² per point (may be empty)
LsqResult lsqFit(const std::function<double(const QVector<double> &p, double x)> &model, const QVector<double> &x,
                 const QVector<double> &y, QVector<double> p0, const QVector<double> &lo = {}, const QVector<double> &hi = {},
                 const QVector<double> &weights = {}, int maxIter = 200);

}  // namespace echem
