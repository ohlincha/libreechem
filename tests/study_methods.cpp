// Accuracy of the analyses on calculated curves of known values (not part of the test suite): study_methods cyclic|cv|slow|drt
#include <QCoreApplication>
#include <cstdio>

#include "core/corrosion.h"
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

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QString what = argc > 1 ? argv[1] : "";
    if (what == "cyclic") cyclic();
    return 0;
}
