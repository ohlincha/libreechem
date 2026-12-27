// Accuracy of the analyses on calculated curves of known values (not part of the test suite): study_methods cyclic|cv|slow|drt
#include <QCoreApplication>
#include <cstdio>

#include "core/samerandom.h"
#include "core/corrosion.h"
#include "core/cv.h"
#include "core/drt.h"
#include "cvsim.h"
#include "cycpolsim.h"

using namespace echem;

static void cyclic() {
    using M = CycPolModel;
    struct Case { const char *name; M m; const char *truth; };
    QVector<Case> cases;
    auto add = [&](const char *n, const char *truth, auto change) { M m; change(m); cases << Case{n, m, truth}; };
    add("pits, repassivate at -0.05 V", "likely", [](M &m) { m.kind = M::Pit; });
    add("same, thicker film on return", "likely", [](M &m) { m.film = 0.5; });
    add("same, 100 ohm cm2", "likely", [](M &m) { m.ru = 100; });
    add("same, noise 15 %", "likely", [](M &m) { m.noise = 0.15; });
    add("same, 5 mV steps", "likely", [](M &m) { m.step = 0.005; });
    add("same, 0.3 uA/cm2 noise", "likely", [](M &m) { m.noiseAbs = 3e-7; });
    add("same, 1.5 uA/cm2 noise", "likely", [](M &m) { m.noiseAbs = 1.5e-6; });
    add("same, noise 60 %", "likely/undecided", [](M &m) { m.noise = 0.6; });
    add("reverse ends 20 mV below vertex", "undecided", [](M &m) { m.bottom = m.top - 0.02; });
    add("reverse ends at Eb", "undecided", [](M &m) { m.bottom = m.eb; });
    add("reverse ends at 0 V", "likely", [](M &m) { m.bottom = 0; });
    add("pits, no repassivation", "likely", [](M &m) { m.kind = M::PitOpen; });
    add("same, 100 ohm cm2", "likely", [](M &m) { m.kind = M::PitOpen; m.ru = 100; });
    add("crevice, gradual rise", "likely", [](M &m) { m.kind = M::Crevice; });
    add("passive, thicker film", "not seen", [](M &m) { m.kind = M::Passive; m.film = 0.5; });
    add("passive, same film", "not seen", [](M &m) { m.kind = M::Passive; });
    add("passive, noise 30 %", "not seen", [](M &m) { m.kind = M::Passive; m.noise = 0.3; });
    add("transpassive", "not seen", [](M &m) { m.kind = M::Transpassive; });
    add("transpassive, thicker film", "not seen", [](M &m) { m.kind = M::Transpassive; m.film = 0.5; });
    add("transpassive, 100 ohm cm2", "not seen", [](M &m) { m.kind = M::Transpassive; m.ru = 100; });
    add("transpassive, noise 15 %", "not seen", [](M &m) { m.kind = M::Transpassive; m.noise = 0.15; });
    add("transpassive, roughened 1.3x", "not seen", [](M &m) { m.kind = M::Rough; });
    add("active dissolution", "not seen", [](M &m) { m.kind = M::Active; m.top = 0.02; });
    add("active, roughened 1.5x", "undecided", [](M &m) { m.kind = M::Active; m.top = 0.02; m.film = 0.5; });
    // a short loop (Erp 50 mV), and lower down a reverse current a little above the forward one
    const QVector<const char *> tails{"loop, no tail", "loop + tail 1.1x", "loop + tail 1.3x", "loop + tail 1.6x", "loop + tail 2x", "loop + tail 3x"};
    const double by[] = {1, 1.1, 1.3, 1.6, 2, 3};
    for (double j : {1.6e-3, 1e-4, 2.5e-5})
        for (int k = 0; k < 6; ++k)
            add(tails[k], j > 1e-3 ? "likely" : j > 5e-5 ? "likely, 1/16" : "likely, 1/64", [&](M &m) { m.erp = 0.05, m.eb = 0.12, m.top = 0.17, m.jpit = j, m.tail = by[k], m.tailTop = 0.02; });
    for (int k = 2; k < 6; ++k)
        add(tails[k], "likely, joined", [&](M &m) { m.erp = 0.05, m.eb = 0.12, m.top = 0.17, m.tail = by[k], m.tailTop = 0.06; });
    printf("%-33s %-17s likely / not seen / undecided   Erp error mV (rms, median +-)\n", "case", "truth");
    for (const Case &c : cases) {
        int n[3] = {0, 0, 0}, ne = 0;
        double s2 = 0;
        QVector<double> err;
        for (int s = 1; s <= 40; ++s) {
            M m = c.m;
            m.seed = s;
            CycPolDetail d;
            const Result r = cyclicPolarisation({m.curve(), 1.0, 1e-4}, &d);
#ifdef OLD
            QString all;
            for (const Finding &f : r.findings) all += f.text;
            ++n[all.contains("Positive hysteresis") ? 0 : all.contains("not pitting") || all.contains("No breakdown") ? 1 : 2];
            err << 0;
#else
            ++n[d.pitting == Pitting::Likely ? 0 : d.pitting == Pitting::NotSeen ? 1 : 2];
            err << d.erpErr * 1e3;
#endif
            if (std::isfinite(d.erp)) ++ne, s2 += std::pow((d.erp - m.erp) * 1e3, 2);
        }
        std::sort(err.begin(), err.end());
        printf("%-33s %-17s %3d %3d %3d", c.name, c.truth, n[0], n[1], n[2]);
        if (c.m.kind == M::Pit && ne) printf("   %d: %.1f  %.1f", ne, std::sqrt(s2 / ne), err[err.size() / 2]);
        else if (ne) printf("   %d Erp", ne);
        printf("\n");
    }
}

// peak currents of calculated voltammograms, one scan rate each (5 to 1000 mV/s): error, and the truth within 2 sigma
static void peaks(int N) {
    const char *names[] = {"reversible", "quasi-reversible", "slow kinetics", "large capacitance", "sloping background", "drift",
                           "noise 1 %", "noise 3 %", "second couple 0.35 V on", "second couple, noise 1 %", "5 mV steps, noise 1 %", "cell resistance", "all together"};
    printf("%-26s %-4s %5s %8s %8s %7s %7s %6s\n", "case", "peak", "n", "median %", "90 % <", "1 sig", "2 sig", "none");
    int total[2] = {0, 0}, in2[2] = {0, 0}, inE = 0;
    for (int q = 0; q < 13; ++q) {
        QVector<double> er[2];
        int s1[2] = {0, 0}, s2[2] = {0, 0}, none[2] = {0, 0};
        for (int z = 0; z < N; ++z) {
            std::mt19937 g(1000 * q + z + 7);
            auto U = [&](double a, double b) { return echem::UniformReal(a, b)(g); };
            auto L = [&](double a, double b) { return std::exp(U(std::log(a), std::log(b))); };
            cvsim::Cell x;
            cvsim::Couple c;
            const bool all = q == 12, two = q == 8 || q == 9;
            c.D = L(4e-6, 1.5e-5), c.e0 = U(0.15, 0.25), c.k0 = q == 1 || all ? L(2e-3, 2e-2) : q == 2 ? L(2e-4, 2e-3) : 1, c.alpha = q == 1 || q == 2 ? U(0.4, 0.6) : 0.5;
            x.couples << c;
            const double v = L(0.005, 1), ip = 2.69e5 * x.area * std::sqrt(c.D * v) * c.c;
            const double lo = c.e0 - U(0.3, 0.45), hi = c.e0 + (two ? 0.65 : U(0.3, 0.45));
            if (two) {
                cvsim::Couple c2 = c;
                c2.e0 += 0.35, c2.c *= U(0.5, 1.5);
                x.couples << c2;
            }
            x.cdl = (q == 3 ? U(0.5, 1.5) : U(0, 0.15)) * ip / v;
            if (q == 4 || all) x.g = U(0.2, 1) * ip;
            x.noise = (q == 6 || q == 9 || q == 10 || all ? 0.01 : q == 7 ? 0.03 : 0.002) * ip;
            if (q == 11 || all) x.ru = U(5, 30) * 1e-3 / ip;
            x.seed = unsigned(z + 1);
            const double dE = q == 10 ? 0.005 : q % 2 ? 0.002 : 0.001;
            cvsim::Trace a = cvsim::run(x, {lo, hi, lo}, v, dE);
            if (q == 5 || all)
                for (int k = 0; k < a.i.size(); ++k) a.i[k] += ip * 0.15 * k / a.i.size();
            cvsim::Cell p = x;
            p.couples = {c}, p.cdl = p.g = p.noise = 0;
            const cvsim::Trace b = cvsim::run(p, {lo, hi, lo}, v, dE);
            const int m = int(b.i.size()) / 2;
            const cvsim::Trace t = cvsim::run(p, {lo, hi, lo}, v, dE, m);
            int ka = 0, kc = m;
            for (int k = 0; k <= m; ++k) if (b.i[k] > b.i[ka]) ka = k;
            for (int k = m; k < b.i.size(); ++k) if (b.i[k] < b.i[kc]) kc = k;
            const double truth[2] = {b.i[ka], t.i[kc] - b.i[kc]}, ep[2] = {b.e[ka], b.e[kc]};
            CvDetail d;
            cyclicVoltammetry({{cvsim::curve(a, v, x.area)}, {}, x.area, kNaN, 0, kNaN, 25}, &d);
            for (int w = 0; w < 2; ++w) {
                const QVector<CvPeak> &ps = w ? d.curves[0].peaksC : d.curves[0].peaksA;
                const CvPeak *best = nullptr;
                for (const CvPeak &r : ps)
                    if (std::abs(r.ep - ep[w]) < 0.05 && (!best || std::abs(r.ep - ep[w]) < std::abs(best->ep - ep[w]))) best = &r;
                if (!best) { ++none[w]; continue; }
                const double e = std::abs(best->ip - truth[w]);
                er[w] << 100 * e / truth[w];
                if (!(x.ru > 0)) inE += std::abs(best->ep - ep[w]) < 2 * best->epErr; else ++inE;
                s1[w] += e < best->ipErr, s2[w] += e < 2 * best->ipErr;
                if (e > 2 * best->ipErr && std::getenv("SHOW"))
                    printf("  %d.%d %s v %.3f err %+.1f %% +- %.1f %% level %d sep %.0f vertex %.0f mV\n", q, z, w ? "ipc" : "ipa", v, 100 * (best->ip / truth[w] - 1), 100 * best->ipErr / truth[w], best->flatBaseline, 1e3 * (ep[0] - ep[1]), 1e3 * (hi - ep[0]));
            }
        }
        for (int w = 0; w < 2; ++w) {
            std::sort(er[w].begin(), er[w].end());
            const int n = int(er[w].size());
            total[w] += n, in2[w] += s2[w];
            if (n) printf("%-26s %-4s %5d %8.2f %8.2f %6.0f%% %6.0f%% %6d\n", names[q], w ? "ipc" : "ipa", n, er[w][n / 2], er[w][9 * (n - 1) / 10], 100.0 * s1[w] / n, 100.0 * s2[w] / n, none[w]);
        }
    }
    printf("within 2 sigma: ipa %.1f %%, ipc %.1f %%, peak potentials (no cell resistance) %.1f %%\n", 100.0 * in2[0] / total[0], 100.0 * in2[1] / total[1], 100.0 * inE / (total[0] + total[1]));
}

// relaxation times of calculated spectra: one to three arcs, noise and a bad point
static void drt(int N) {
#ifdef OLD
    #define possible nearEdge
#endif
    printf("%-34s %8s %8s %8s %8s | %8s %8s %6s %6s\n", "case (per spectrum)", "false", "possible", "missed", "unsure", "Rp err %", "+- %", "1 sig", "2 sig");
    int f0 = 0, sp = 0, in2 = 0;
    for (int arcs = 1; arcs <= 3; ++arcs)
        for (int cpe = 0; cpe < 2; ++cpe)
            for (double noise : {0.001, 0.003, 0.01, 0.02}) {
                int wrong = 0, maybe = 0, missed = 0, unsure = 0, s1 = 0, s2 = 0;
                QVector<double> er, sd;
                for (int z = 0; z < N; ++z) {
                    std::mt19937 g(unsigned(arcs * 1000 + cpe * 500 + noise * 1e4 + z * 7919));
                    auto U = [&](double a, double b) { return echem::UniformReal(a, b)(g); };
                    echem::Normal nd(0, 1);
                    const double r0 = U(3, 30);
                    QVector<double> R, T, P;
                    double lt = U(-4.2, -3.6), rp = 0;
                    for (int k = 0; k < arcs; ++k) R << std::pow(10, U(1.2, 2.2)), T << std::pow(10, lt), P << (cpe ? U(0.78, 0.92) : 1.0), lt += U(1.3, 1.7), rp += R[k];
                    EisData e;
                    const int bad = z % 2 ? int(U(5, 50)) : -1;
                    for (int k = 0; k < 57; ++k) {
                        const double fr = std::pow(10, 5 - k / 8.0);
                        std::complex<double> v(r0, 0);
                        for (int q = 0; q < arcs; ++q) v += R[q] / (1.0 + std::pow(std::complex<double>(0, 2 * M_PI * fr * T[q]), P[q]));
                        v += std::abs(v) * noise * std::complex<double>(nd(g), nd(g));
                        if (k == bad) v *= 2.4;
                        e.s.freq << fr, e.s.z << v;
                    }
                    DrtInput in;
                    in.data = e;
                    DrtDetail d;
                    distributionOfRelaxationTimes(in, &d);
                    const int before = wrong;
                    QVector<int> got(arcs, 0);   // 2: found, 1: only as possible
                    for (const DrtPeak &pk : d.peaks) {
                        int m = -1;
                        for (int q = 0; q < arcs; ++q) if (std::abs(std::log(pk.tau / T[q])) < std::log(2.0) && got[q] < 2) m = q;
                        const bool sure = !pk.nearEdge && !pk.possible;
                        if (m >= 0) got[m] = std::max(got[m], sure ? 2 : 1);
                        else if (sure) ++wrong;
                        else ++maybe;
                    }
                    for (int q : got) missed += q == 0, unsure += q == 1;
                    const double e1 = std::abs(d.rPol - rp);
                    er << 100 * e1 / rp, sd << 100 * d.rPolErr / rp, s1 += e1 < d.rPolErr, s2 += e1 < 2 * d.rPolErr;
                    if (std::getenv("SHOW") && (e1 > 2 * d.rPolErr || wrong > before)) {
                        printf("  Rp %.4g true %.4g +- %.2g lambda %.2g bad %d:", d.rPol, rp, d.rPolErr, d.lambda, bad);
                        for (int q = 0; q < arcs; ++q) printf(" [%.1e %.0f %.2f]", T[q], R[q], P[q]);
                        for (const DrtPeak &pk : d.peaks) printf(" %.1e %.3g%s", pk.tau, pk.r, pk.nearEdge ? "e" : pk.possible ? "?" : "");
                        printf("\n");
                    }
                }
                std::sort(er.begin(), er.end()), std::sort(sd.begin(), sd.end());
                f0 += wrong, sp += N, in2 += s2;
                printf("%d arc%s, %-9s noise %.1f %%   %8.2f %8.2f %8.2f %8.2f | %8.2f %8.2f %5.0f%% %5.0f%%\n", arcs, arcs > 1 ? "s" : " ", cpe ? "depressed" : "ideal", noise * 100,
                       double(wrong) / N, double(maybe) / N, double(missed) / N, double(unsure) / N, er[N / 2], sd[N / 2], 100.0 * s1 / N, 100.0 * s2 / N);
            }
    printf("false peaks per spectrum %.2f, Rp within 2 sigma %.0f %%\n", double(f0) / sp, 100.0 * in2 / sp);
}

static void files(const QStringList &names) {   // the peaks of given files, one scan rate each
    CvInput in;
    for (const QString &f : names) in.curves << loadPolarisation(f);
    CvDetail d;
    const Result r = cyclicVoltammetry(in, &d);
    for (const CvCurveDetail &c : d.curves)
        for (const CvPeak *p : {&c.anodic, &c.cathodic})
            printf("%7.1f mV/s  Ep %.4f  ip %.4g +- %.2g A  raw %.4g  base %.3g %+.3g E over %.3f to %.3f%s\n", c.rate * 1e3, p->ep, p->ip, p->ipErr, p->iRaw,
                   p->baseA, p->baseB, p->eBase0, p->eBase1, p->flatBaseline ? "  level" : "");
    for (const Finding &f : r.findings) printf("%d %s\n", int(f.level), qPrintable(f.text));
    for (const Quantity &q : r.values) printf("%s %g +- %g %s\n", qPrintable(q.name), q.value, q.error, qPrintable(q.unit));
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QString what = argc > 1 ? argv[1] : "";
    if (what == "cyclic") cyclic();
    if (what == "cv") peaks(argc > 2 ? atoi(argv[2]) : 40);
    if (what == "drt") drt(argc > 2 ? atoi(argv[2]) : 20);
    if (what == "files") files(app.arguments().mid(2));
    return 0;
}
