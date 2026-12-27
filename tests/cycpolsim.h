// Calculated cyclic polarisation curves whose cause is known: pits that repassivate or not, a crevice, transpassive
// dissolution, a passive film that thickens, active dissolution; with noise, cell resistance and a limited vertex.
#pragma once

#include "core/measure.h"

#include <cmath>
#include <random>
#include "core/samerandom.h"

struct CycPolModel {
    enum Kind { Pit, PitOpen, Crevice, Passive, Transpassive, Rough, Active } kind = Pit;
    double ecorr = -0.22, ipass = 1.2e-6;   // V, A/cm²
    double eb = 0.12, erp = -0.05;          // V: breakdown; the pits stop growing
    double film = 0;                        // the passive current on the way back is lower by this share (thicker film)
    double tail = 1, tailTop = 0;           // on the way back the passive current is this many times higher below tailTop (V)
    double top = 0.25, bottom = -0.30, step = 0.001;   // V
    double jpit = 1.6e-3;                   // A/cm²: growth of open pits (limited by transport)
    double ru = 0, noise = 0.02, noiseAbs = 0;   // Ω·cm², relative, A/cm²
    unsigned seed = 1;

    double at(double e, bool back) const {
        const double x = e - ecorr;
        if (kind == Active) return 5e-6 * (std::pow(10, x / 0.07) - std::pow(10, -x / 0.12)) * (back ? 1 + film : 1);
        double j = ipass * (1 - std::pow(10, -x / 0.12));
        if (back && j > 0) j *= (1 - film) * (e < tailTop ? tail : 1);
        double p = 0;
        if (kind == Transpassive || kind == Rough) p = 1e-4 * std::pow(10, (e - eb) / 0.06) * (back && kind == Rough ? 1.3 : 1);
        else if (kind != Passive) {
            const double w = kind == Crevice ? 0.12 : 0.03;   // a crevice starts gradually
            if (!back) p = 1e-4 * std::pow(10, (e - eb) / w), p /= 1 + p / jpit;
            else if (kind == Pit) p = jpit * std::pow(10, (e - top) / 0.12) * std::max(0.0, 1 - std::pow(10, -(e - erp) / 0.03));
            else p = (kind == Crevice ? 0.4 : 0.8) * jpit * std::pow(10, (e - top) / (kind == Crevice ? 0.25 : 0.2));   // grows down to Ecorr
        }
        return j + p;
    }
    echem::Curve curve() const {
        std::mt19937 rng(seed);
        echem::Normal g(0, 1);
        echem::Curve c;
        const int up = int(std::lround((top + 0.30) / step)), down = int(std::lround((top - bottom) / step));
        for (int k = 0; k <= up + down; ++k) {
            const bool back = k > up;
            const double app = back ? top - (k - up) * step : -0.30 + k * step;
            double lo = app - 2, hi = app + 2;
            if (ru > 0)
                for (int q = 0; q < 50; ++q) (0.5 * (lo + hi) + at(0.5 * (lo + hi), back) * ru > app ? hi : lo) = 0.5 * (lo + hi);
            const double j = at(ru > 0 ? 0.5 * (lo + hi) : app, back), a = g(rng), b = g(rng);
            c.t << k * step / 1.667e-4;
            c.v << app;
            c.i << j * (1 + noise * a) + noiseAbs * b;
        }
        c.scanRate = 1.667e-4;
        c.meta.areaCm2 = 1;
        return c;
    }
};
