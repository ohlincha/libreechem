// Study: calculated voltammograms (cvsim.h) of known values through the functions the window uses; not a test of the
// suite. study_cv SEED N [clean]: errors (median, 90 %), truth within 1 and 2 sigma, values off by 2 without a warning.
#include <cstdio>
#include <map>

#include "core/samerandom.h"
#include "core/cv.h"
#include "core/voltammetry.h"
#include "cvsim.h"

using namespace echem;
using cvsim::F;
struct Stat { double bias = 0; QVector<double> err; int s1 = 0, s2 = 0, ns = 0, silent = 0, missing = 0; };
static std::map<QString, Stat> st;
static void add(const QString &k, double v, double truth, bool rel, bool warned = true, double sd = kNaN) {
    Stat &s = st[k];
    if (!std::isfinite(v)) { ++s.missing; return; }
    s.bias += rel ? 100 * (v / truth - 1) : 1e3 * (v - truth);
    s.err << (rel ? 100 * std::abs(v / truth - 1) : 1e3 * std::abs(v - truth));
    if (std::isfinite(sd)) { ++s.ns; if (std::abs(v - truth) <= sd) ++s.s1; if (std::abs(v - truth) <= 2 * sd) ++s.s2; }
    if (rel && !warned && (v > 2 * truth || v < truth / 2)) ++s.silent;
}
static bool warns(const Result &r, const QStringList &words) {
    for (const Finding &f : r.findings)
        if (f.level != Finding::Note)
            for (const QString &w : words)
                if (f.text.contains(w)) return true;
    return false;
}
int main(int argc, char **argv) {
    const int seed = argc > 1 ? atoi(argv[1]) : 1, N = argc > 2 ? atoi(argv[2]) : 50;
    const bool clean = argc > 3;
    for (int q = 0; q < N; ++q) {
        std::mt19937 g(seed * 100003 + q);
        auto U = [&](double a, double b) { return echem::UniformReal(a, b)(g); };
        auto L = [&](double a, double b) { return std::exp(U(std::log(a), std::log(b))); };
        cvsim::Cell x;
        cvsim::Couple c;
        const int kind = clean ? 0 : q % 4;   // reversible, quasi-reversible, slow, quasi-reversible in the other sign
        c.D = L(3e-6, 2e-5), c.c = L(0.5e-6, 5e-6), c.e0 = U(0.15, 0.3);
        c.alpha = kind == 0 ? 0.5 : U(0.4, 0.6);
        c.k0 = kind == 0 ? 10 : kind == 2 ? L(5e-4, 2e-3) : L(2e-3, 2e-2);
        x.couples << c;
        const QVector<double> rates{std::getenv("WIDE") ? 0.005 : 0.02, 0.05, 0.1, 0.2, std::getenv("WIDE") ? 1.0 : 0.5};
        const double lo = c.e0 - U(0.35, 0.45), hi = c.e0 + U(0.3, 0.45);
        const double ip1 = 2.69e5 * x.area * std::sqrt(c.D * 0.1) * c.c;
        if (!clean) {
            x.cdl = U(0.02, 0.3) * ip1 / 0.1, x.g = U(0, 0.25) * ip1, x.i0 = U(-0.1, 0.1) * ip1;
            x.noise = L(0.001, 0.01) * ip1, x.ru = q % 3 ? U(1, 15e-3 / ip1 / 2.3) : 0;
        }
        CvInput in;
        QVector<double> share, epa, epc, ipa, ipc;
        for (double v : rates) {
            x.seed = unsigned(seed * 7919 + q * 11 + int(v * 1e3));
            const cvsim::Trace a = cvsim::run(x, {lo, hi, lo}, v);
            in.curves << cvsim::curve(a, v, x.area, 0, kind == 3 ? -1 : 1);
            cvsim::Cell p = x;   // the truth: the couple alone
            p.cdl = p.g = p.i0 = p.noise = 0;
            const cvsim::Trace b = cvsim::run(p, {lo, hi, lo}, v);
            const int m = int(b.i.size()) / 2;
            const cvsim::Trace t = cvsim::run(p, {lo, hi, lo}, v, 1e-3, m);
            int ka = 0, kc = m;
            for (int k = 0; k <= m; ++k) if (b.i[k] > b.i[ka]) ka = k;
            for (int k = m; k < b.i.size(); ++k) if (b.i[k] < b.i[kc]) kc = k;
            epa << b.e[ka], epc << b.e[kc], ipa << b.i[ka], ipc << t.i[kc] - b.i[kc];
            double cap = 0, all = 0;
            for (int k = 0; k < m; ++k) cap += x.cdl * v, all += std::abs(a.i[k]);
            share << cap / all;
        }
        if (q % 5 == 4)   // three cycles instead of one: the last counts
            for (int k = 0; k < rates.size(); ++k) {
                in.curves[k] = cvsim::curve(cvsim::run(x, {lo, hi, lo, hi, lo, hi, lo}, rates[k]), rates[k], x.area, 0, kind == 3 ? -1 : 1);
                double cap = 0, all = 0;
                const int m = int(std::lround((hi - lo) / 1e-3));
                for (int j = 4 * m; j < 5 * m; ++j) cap += x.cdl * rates[k], all += std::abs(in.curves[k].i[j]);
                share[k] = cap / all;
            }
        in.electrons = 1, in.concMolL = c.c * 1e3, in.areaCm2 = x.area;
        if (x.ru > 0) in.ruOhm = x.ru;
        CvDetail d;
        const Result r = cyclicVoltammetry(in, &d);
        const bool one = q % 5 != 4;   // the peaks of a later cycle are not those of the first: not compared
        for (int k = 0; k < rates.size(); ++k) {
            const CvCurveDetail &w = d.curves[k];
            const bool fl = warns(r, {QStringLiteral("anodic peak"), QStringLiteral("cathodic peak")});
            add("Epa (mV)", w.anodic.found ? w.anodic.ep : kNaN, epa[k], false);
            add("Epc (mV)", w.cathodic.found ? w.cathodic.ep : kNaN, epc[k], false);
            add("E1/2 (mV)", w.anodic.found && w.cathodic.found ? (w.anodic.ep + w.cathodic.ep) / 2 : kNaN, (epa[k] + epc[k]) / 2, false);
            if (one) add("ipa (%)", w.anodic.found ? w.anodic.ip : kNaN, ipa[k], true, fl, w.anodic.ipErr);
            if (one) add("ipc (%)", w.cathodic.found ? w.cathodic.ip : kNaN, ipc[k], true, fl, w.cathodic.ipErr);
            if (std::getenv("SHOW") && std::abs(d.capShare[k] - share[k]) > 2 * d.capShareErr[k])
                printf("%d kind %d rate %g share %.3f found %.3f +- %.3f\n", q, kind, rates[k], share[k], d.capShare[k], d.capShareErr[k]);
            if (!clean) add("cap. share (points)", k < d.capShare.size() ? d.capShare[k] * .1 : kNaN, share[k] * .1, false, true, k < d.capShareErr.size() ? d.capShareErr[k] * .1 : kNaN);
        }
        const bool dw = warns(r, {QStringLiteral("estimate of D"), QStringLiteral("D ")});
        add(one ? "D anodic (%)" : "D anodic, cycle 3", d.dA, c.D, true, dw, d.dAErr);
        add(one ? "D cathodic (%)" : "D cathodic, cycle 3", d.dC, c.D, true, dw, d.dCErr);
        if (std::getenv("SHOWB")) {
            printf("%3d kind %d ru %4.0f b %.3f+-%.3f:", q, kind, x.ru, d.bA, d.bAErr);
            for (int k = 0; k < 5; ++k) printf(" %6.1f+-%.1f", 100 * (d.curves[k].anodic.ip / ipa[k] - 1), 100 * d.curves[k].anodic.ipErr / ipa[k]);
            printf("  noise %.4f g %.2f cdl %.2f flat %d\n", x.noise / ip1, x.g / ip1, x.cdl * .1 / ip1, d.curves[0].anodic.flatBaseline);
        }
        double sa = 0, sb = 0, sab = 0, saa = 0;   // the true b of the couple alone
        for (int k = 0; k < 5; ++k) { const double u = std::log(rates[k]), y = std::log(ipa[k]); sa += u, sb += y, sab += u * y, saa += u * u; }
        if (one) add("b anodic (x1000)", d.bA, (5 * sab - sa * sb) / (5 * saa - sa * sa), false, true, d.bAErr);
        if (kind != 0) {
            EtInput e;
            e.curves = in.curves, e.concMolL = in.concMolL, e.areaCm2 = x.area, e.ruOhm = in.ruOhm;
            EtDetail ed;
            const Result er = electronTransfer(e, &ed);
            if (std::getenv("SHOWK")) {
                printf("%3d kind %d al %.2f ru %4.0f k0/true %.3f+-%.3f D/true %.3f:", q, kind, c.alpha, x.ru, ed.k0Mean / c.k0, ed.k0Err / c.k0, ed.dUsed / c.D);
                for (int k = 0; k < ed.k0.size(); ++k) printf(" %4.0f:%5.2f", ed.dEp[k] * 1e3, ed.k0[k] / c.k0);
                printf("\n");
            }
            add(one ? "k0 (%)" : "k0, cycle 3", ed.k0Mean, c.k0, true, warns(er, {QStringLiteral("k₀"), QStringLiteral("resistance"), QStringLiteral("rate constant")}), ed.k0Err);
        }
        if (!clean) {   // the double layer alone
            CdlInput ci;
            cvsim::Cell p = x;
            p.couples.clear();
            for (double v : rates) p.seed++, ci.curves << cvsim::curve(cvsim::run(p, {-0.05, 0.05, -0.05, 0.05, -0.05}, v), v, x.area, 0, kind == 3 ? -1 : 1);
            CdlDetail cd;
            const Result cr = doubleLayerCapacitance(ci, &cd);
            add("Cdl (%)", cd.cdl, x.cdl, true, !cr.reportable(), cd.cdlErr);
        }
    }
    for (auto &p : st) {
        Stat &s = p.second;
        std::sort(s.err.begin(), s.err.end());
        const int n = int(s.err.size());
        printf("%-20s n %4d none %4d  median %7.2f  90%% %7.2f", qPrintable(p.first), n, s.missing, n ? s.err[n / 2] : 0, n ? s.err[int(0.9 * (n - 1))] : 0);
        printf("  mean %6.2f", n ? s.bias / n : 0);
        if (s.ns) printf("  1s %3.0f%% 2s %3.0f%%", 100. * s.s1 / s.ns, 100. * s.s2 / s.ns);
        printf("  silent x2 %d\n", s.silent);
    }
}
