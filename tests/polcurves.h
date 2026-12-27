// Calculated polarisation curves with known answers: active, passivating and diffusion-limited metals, hydrogen evolution,
// cell resistance, noise, either scan direction and either sign convention.
#pragma once

#include "core/measure.h"

#include <cmath>
#include <random>
#include "core/samerandom.h"

struct PolModel {
    double ea = -0.45, i0 = 10e-6;     // V, A/cm²: the activation-controlled branches cross here
    double ba = 0.070, bc = 0.120;     // V/decade
    double jlim = INFINITY;            // A/cm², diffusion limit of the cathodic reaction
    double iher = 0, eher = 0, bher = 0.120;   // hydrogen evolution: iher at eher
    double epass = INFINITY, ipass = 0, wpass = 0.010;   // passivation around epass; ipass flows at every potential above it
    double ru = 0;                     // Ω·cm²
    double noise = 0;                  // relative, and as a share of icorr
    double from = -0.25, to = 0.25, step = 0.001;   // V against Ecorr
    bool down = false, us = false;     // scanned downwards; cathodic current positive
    unsigned seed = 1;

    double anodic(double e) const {
        const double act = i0 * std::pow(10, (e - ea) / ba);
        if (!std::isfinite(epass)) return act;
        const double th = 1 / (1 + std::pow(10, (e - epass) / wpass));
        return act * th + ipass * (1 - th);
    }
    double cathodic(double e) const {
        const double act = i0 * std::pow(10, -(e - ea) / bc);
        return act / (1 + act / jlim) + (iher > 0 ? iher * std::pow(10, -(e - eher) / bher) : 0);
    }
    double net(double e) const { return anodic(e) - cathodic(e); }
    double ecorr() const {
        double lo = ea - 1, hi = ea + 1;
        for (int k = 0; k < 80; ++k) (net(0.5 * (lo + hi)) > 0 ? hi : lo) = 0.5 * (lo + hi);
        return 0.5 * (lo + hi);
    }
    double icorr() const { return anodic(ecorr()); }
    double rp() const { return 2e-5 / (net(ecorr() + 1e-5) - net(ecorr() - 1e-5)); }

    echem::Curve curve() const {
        std::mt19937 rng(seed);
        echem::Normal g(0, 1);
        echem::Curve c;
        const double e0 = ecorr(), ic = icorr();
        const int n = int(std::round((to - from) / step));
        for (int k = 0; k <= n; ++k) {
            const double app = e0 + (down ? to - k * step : from + k * step);
            double lo = app - 5, hi = app + 5;   // E + i·Ru = applied
            if (ru > 0)
                for (int q = 0; q < 70; ++q) (0.5 * (lo + hi) + net(0.5 * (lo + hi)) * ru > app ? hi : lo) = 0.5 * (lo + hi);
            const double j = net(ru > 0 ? 0.5 * (lo + hi) : app), a = g(rng), b = g(rng);
            c.t << k * step / 1.667e-4;
            c.v << app;
            c.i << (us ? -1 : 1) * (j * (1 + noise * a) + noise * ic * b);
        }
        c.scanRate = 1.667e-4;
        c.meta.areaCm2 = 1;
        return c;
    }
};
