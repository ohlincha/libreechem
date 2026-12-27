// Calculated voltammograms of known values for the tests: the diffusion problem solved numerically, not with the
// formulas the analysis uses. The surface concentrations follow from the convolution of the flux with (πDt)^-½ (product
// integration over a flux that is linear in each step), Butler–Volmer kinetics at the electrode; the double layer, a
// sloping background and the uncompensated resistance are solved together with it at every step.
#pragma once

#include <QVector>
#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include "core/samerandom.h"

#include "core/methods.h"

namespace cvsim {
constexpr double F = 96485.33212, R = 8.314462618, PI = 3.14159265358979323846;

struct Couple {
    double e0 = 0.25, k0 = 1, alpha = 0.5, D = 7e-6, c = 1e-6;   // V, cm/s, cm²/s, mol/cm³
    int n = 1;
    bool startOx = false;    // the oxidised form in solution at the start
    double gamma = 0;        // mol/cm²: bound to the surface instead (k0 is then ks in 1/s)
};
struct Cell {
    QVector<Couple> couples;
    double area = 0.0707, cdl = 0, ru = 0, g = 0, i0 = 0, tempC = 25;   // cm², F, Ω, S (background g·E + i0, A)
    double noise = 0;        // A
    unsigned seed = 1;
};
struct Trace { QVector<double> t, e, i; };

// potential programme: from path[0] to path[1], … at the rate, one point per dE
inline Trace run(const Cell &x, const QVector<double> &path, double rate, double dE = 1e-3, int holdFrom = -1) {
    Trace o;
    QVector<double> e{path[0]};
    for (int p = 1; p < path.size(); ++p) {
        const int m = std::max(1, int(std::lround(std::abs(path[p] - path[p - 1]) / dE)));
        for (int k = 1; k <= m; ++k) e << path[p - 1] + (path[p] - path[p - 1]) * k / m;
    }
    if (holdFrom >= 0)
        for (int k = holdFrom; k < e.size(); ++k) e[k] = e[holdFrom] ;
    const double h = dE / rate, f = F / (R * (x.tempC + 273.15));
    const int n = int(e.size());
    QVector<double> w(n);
    w[0] = 1;
    for (int k = 1; k < n; ++k) w[k] = std::pow(k + 1, 1.5) - 2 * std::pow(k, 1.5) + std::pow(k - 1, 1.5);
    QVector<QVector<double>> J(x.couples.size(), QVector<double>(n, 0.0));
    QVector<double> th;
    for (const Couple &c : x.couples) th << (c.startOx ? 1.0 : 0.0);
    std::mt19937 rng(x.seed);
    echem::Normal g(0, 1);
    double eOld = e[0];
    for (int k = 0; k < n; ++k) {
        QVector<double> conv(x.couples.size(), 0.0);
        for (int q = 0; q < x.couples.size(); ++q)
            if (!(x.couples[q].gamma > 0)) {
                const double *a = J[q].constData(), *b = w.constData();
                double s = 0;
                for (int j = 1; j < k; ++j) s += a[j] * b[k - j];
                conv[q] = s;
            }
        QVector<double> j(x.couples.size(), 0.0), tn = th;
        auto current = [&](double E) {
            double i = x.g * E + x.i0 + (k > 0 ? x.cdl * (E - eOld) / h : 0);
            for (int q = 0; q < x.couples.size(); ++q) {
                const Couple &c = x.couples[q];
                const double u = c.n * f * (E - c.e0);
                const double kf = c.k0 * std::exp((1 - c.alpha) * u), kb = c.k0 * std::exp(-c.alpha * u);
                if (c.gamma > 0) {
                    tn[q] = (th[q] + h * kf) / (1 + h * (kf + kb));
                    j[q] = c.gamma * (tn[q] - th[q]) / h;
                } else {
                    const double G = 4.0 / 3 * std::sqrt(h) / std::sqrt(PI * c.D);
                    j[q] = k == 0 ? 0
                                  : ((c.startOx ? -kb : kf) * c.c - (kf + kb) * G * conv[q]) / (1 + (kf + kb) * G);
                }
                i += c.n * F * x.area * j[q];
            }
            return i;
        };
        double E = e[k];
        if (x.ru > 0) {   // E + i(E)·Ru rises with E
            double lo = e[k] - 1, hi = e[k] + 1;
            for (int it = 0; it < 36; ++it) {   // one statement per step: the order of evaluation is fixed
                E = (lo + hi) / 2;
                if (E + current(E) * x.ru > e[k]) hi = E;
                else lo = E;
            }
        }
        const double i = current(E);
        for (int q = 0; q < x.couples.size(); ++q) J[q][k] = j[q];
        th = tn;
        eOld = E;
        o.t << k * h, o.e << e[k], o.i << i + x.noise * g(rng);
    }
    return o;
}
inline echem::Curve curve(const Trace &a, double rate, double area, int from = 0, double sign = 1) {
    echem::Curve c;
    c.meta.path = QStringLiteral("cv%1.csv").arg(rate);
    c.meta.areaCm2 = area;
    c.scanRate = rate;
    c.t = a.t.mid(from), c.v = a.e.mid(from), c.i = a.i.mid(from);
    for (double &y : c.i) y *= sign;
    return c;
}
}  // namespace cvsim
