// Diffusion into a sheet (one face blocked) and into a sphere, solved numerically (finite volumes, graded grid,
// extrapolated implicit steps), so that the analyses are tested against curves that do not come from their own formulas.
// Reduced units: length 1 (sheet thickness or sphere radius), D 1, time θ = D·t/L².
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

struct DiffusionTable {
    std::vector<double> theta, value;
    double at(double th) const {   // linear in θ^½ between the steps
        if (th <= 0) return 0;
        const auto it = std::lower_bound(theta.begin(), theta.end(), th);
        if (it == theta.begin()) return value.front() * std::sqrt(th / theta.front());   // semi-infinite start
        if (it == theta.end()) return value.back() + (value.back() - value[value.size() - 2]) / (theta.back() - theta[theta.size() - 2]) * (th - theta.back());
        const size_t k = it - theta.begin();
        const double a = std::sqrt(theta[k - 1]), b = std::sqrt(theta[k]), x = std::sqrt(th);
        return value[k - 1] + (value[k] - value[k - 1]) * (x - a) / (b - a);
    }
};

// constantFlux: unit flux at the surface, the table is the surface concentration.
// else: unit surface concentration, the table is the amount taken up per surface area (its derivative is the current).
inline DiffusionTable diffusionTable(bool sphere, bool constantFlux) {
    const int n = 500;
    std::vector<double> face(n + 1), x(n), vol(n), area(n + 1);
    const double q = 1.02;   // cells grow by 2 % from the surface inwards
    double sum = 0, w = 1;
    std::vector<double> width(n);
    for (int i = n - 1; i >= 0; --i) width[i] = w, sum += w, w *= q;
    face[0] = 0;
    for (int i = 0; i < n; ++i) face[i + 1] = face[i] + width[i] / sum;
    face[n] = 1;
    for (int i = 0; i <= n; ++i) area[i] = sphere ? face[i] * face[i] : 1;
    for (int i = 0; i < n; ++i) {
        x[i] = 0.5 * (face[i] + face[i + 1]);
        vol[i] = sphere ? (std::pow(face[i + 1], 3) - std::pow(face[i], 3)) / 3 : face[i + 1] - face[i];
    }
    const double half = 1 - x[n - 1];
    auto step = [&](std::vector<double> c, double dt) {
        std::vector<double> lo(n, 0.0), di(n), up(n, 0.0);
        for (int i = 0; i < n; ++i) {
            di[i] = vol[i] / dt;
            c[i] *= vol[i] / dt;
            if (i > 0) lo[i] = -area[i] / (x[i] - x[i - 1]), di[i] -= lo[i];
            if (i < n - 1) up[i] = -area[i + 1] / (x[i + 1] - x[i]), di[i] -= up[i];
        }
        if (constantFlux) c[n - 1] += 1;
        else di[n - 1] += 1 / half, c[n - 1] += 1 / half;
        for (int i = 1; i < n; ++i) {
            const double m = lo[i] / di[i - 1];
            di[i] -= m * up[i - 1];
            c[i] -= m * c[i - 1];
        }
        c[n - 1] /= di[n - 1];
        for (int i = n - 2; i >= 0; --i) c[i] = (c[i] - up[i] * c[i + 1]) / di[i];
        return c;
    };
    DiffusionTable t;
    std::vector<double> c(n, 0.0);
    double th = 0, dt = 2e-9;
    while (th < 12) {
        const std::vector<double> one = step(c, dt), two = step(step(c, dt / 2), dt / 2);
        for (int i = 0; i < n; ++i) c[i] = 2 * two[i] - one[i];
        th += dt;
        double v = 0;
        if (constantFlux) v = c[n - 1] + half;
        else
            for (int i = 0; i < n; ++i) v += vol[i] * c[i];
        t.theta.push_back(th), t.value.push_back(v);
        dt = std::max(dt, 0.012 * th);
    }
    return t;
}
