// Formulas pinned to the values their sources print: Evans, Vincent and Bruce (1987) Table 1, Nicholson (1965) Table I,
// Laviron (1979) eqs 20–22, ASTM G59 eqs 1–4 and G102 Table 1 / eqs 5, 7, 8, Boukamp and Bouwmeester (2003) eq 1,
// Bisquert et al. (2000) eqs 5 and 21, Schönleber et al. (2014) eqs 10–12, 17, 18, 21 and their synthetic circuit.
#include "core/corrosion.h"
#include "core/eis.h"
#include "core/voltammetry.h"

#include <QTest>
#include <cmath>

using namespace echem;

static constexpr double kPi = 3.14159265358979323846;

class TestFormulas : public QObject {
    Q_OBJECT
private slots:
    // Evans et al., Polymer 28 (1987) 2324, Table 1: ΔV (mV), R° and Rs (Ω), I° and Is (µA), T+ (rows 2–6; row 1's I°
    // does not reproduce its printed T+ from eq 9 and is left out)
    void bruceVincentTable1() {
        struct Row {
            double dV, r0, rs, i0, is, t;
        } rows[] = {{10.0, 243, 250, 17.54, 10.78, 0.48},
                    {10.2, 150, 249, 21.00, 10.10, 0.44},
                    {10.2, 246, 244, 17.57, 10.18, 0.44},
                    {10.2, 136, 197, 19.93, 10.42, 0.48},
                    {10.2, 209, 213, 17.51, 10.10, 0.47}};
        for (const Row &r : rows) {
            const double t = bruceVincent(r.dV * 1e-3, r.i0 * 1e-6, r.is * 1e-6, r.r0, r.rs);
            QVERIFY2(std::abs(t - r.t) <= 0.005 + 1e-9, qPrintable(QString::number(t)));
        }
    }

    // Nicholson, Anal. Chem. 37 (1965) 1351, Table I (α = 0.5, 25 °C)
    void nicholsonTableI() {
        const double psi[] = {20, 7, 6, 5, 4, 3, 2, 1, 0.75, 0.5, 0.35, 0.25, 0.1};
        const double dep[] = {61, 63, 64, 65, 66, 68, 72, 84, 92, 105, 121, 141, 212};
        for (int k = 0; k < 13; ++k) QVERIFY(std::abs(nicholsonPsi(dep[k]) / psi[k] - 1) < 1e-12);
        QVERIFY(std::isnan(nicholsonPsi(60)) && std::isnan(nicholsonPsi(213)));
        // between rows: on the straight line of ln ψ
        QVERIFY(std::abs(nicholsonPsi(176.5) - std::sqrt(0.25 * 0.1)) < 1e-12);
    }

    // Laviron, J. Electroanal. Chem. 101 (1979) 19: for 1/m > 12 the general curve (computed here) follows eqs 20 and
    // 21 within about 2 %, and eq 22 returns ks
    void lavironLimitingForm() {
        for (double alpha : {0.5, 0.3, 0.7})
            for (double invM : {15.0, 30.0, 100.0}) {
                const double m = 1 / invM;
                // n(Ep − E°') in units of RT/F: cathodic −(1/α) ln(α/m), anodic (1/(1−α)) ln((1−α)/m)
                const double limit = std::log(alpha / m) / alpha + std::log((1 - alpha) / m) / (1 - alpha);
                const double num = lavironSeparation(m, alpha);
                QVERIFY2(std::abs(num / limit - 1) < 0.025, qPrintable(QStringLiteral("α %1, 1/m %2: %3 vs %4").arg(alpha).arg(invM).arg(num).arg(limit)));
                // eq 22: log k = α log(1−α) + (1−α) log α − log(RT/nFv) − α(1−α) nFΔEp/(2.3RT); with ΔEp in RT/F units and
                // v = RT/(nF) (so that k = 1/m), the right side must give log(1/m)
                const double logk = alpha * std::log10(1 - alpha) + (1 - alpha) * std::log10(alpha) - alpha * (1 - alpha) * limit / std::log(10.0);
                QVERIFY(std::abs(logk - std::log10(m)) < 1e-9);
            }
        // fast transfer: the peaks close up
        QVERIFY(lavironSeparation(100, 0.5) < 0.05);
    }

    // ASTM G59 eq 3 and G102 eq 7 / eq 8 (one branch diffusion-limited: B = b/2.303)
    void sternGearyB() {
        QVERIFY(std::abs(sternGeary(0.070, 0.120) - 0.070 * 0.120 / (2.302585093 * 0.190)) < 1e-12);
        QVERIFY(std::abs(sternGeary(0.120, INFINITY) - 0.120 / 2.302585093) < 1e-9);
    }

    // ASTM G102 eq 5 (K1 = 3.27e-3 mm g/(µA cm yr)) and Table 1's equivalent weights (lowest valences)
    void g102() {
        QVERIFY(std::abs(corrosionRate(20.3e-6, 27.92, 7.86) - 3.27e-3 * 20.3 * 27.92 / 7.86) < 1e-12);
        struct E {
            const char *name;
            double ew;
        } table[] = {{"Carbon steel", 27.92}, {"Stainless steel 304", 25.12}, {"Stainless steel 316", 25.50}, {"Copper", 31.77},
                     {"Aluminium", 8.99},     {"Zinc", 32.68},                {"Nickel", 29.36},              {"Magnesium", 12.15},
                     {"Titanium", 11.98}};
        const QVector<Metal> ms = metals();
        for (const E &e : table) {
            bool found = false;
            for (const Metal &m : ms)
                if (m.name.startsWith(QString::fromUtf8(e.name))) {
                    found = true;
                    QVERIFY2(std::abs(m.ew - e.ew) < 0.02, qPrintable(m.name));   // G102 used older atomic weights
                }
            QVERIFY2(found, e.name);
        }
        // X1: 27.0 µA on a disc of 1.30 cm diameter is 20.3 µA/cm²
        QVERIFY(std::abs(27.0 / (kPi * 1.30 * 1.30 / 4) - 20.3) < 0.05);
    }

    // ASTM G59 eq 1: Rp is the tangent dE/di at i = 0; on a Butler–Volmer curve without noise B/Rp returns icorr
    void g59Tangent() {
        const double ba = 0.070, bc = 0.120, icorr = 5e-6, ecorr = -0.45;
        Curve c;
        for (int k = 0; k <= 600; ++k) {
            const double e = ecorr - 0.03 + 0.06 * k / 600, eta = e - ecorr;
            c.t << k * 0.6;
            c.v << e;
            c.i << icorr * (std::pow(10, eta / ba) - std::pow(10, -eta / bc));
        }
        c.scanRate = 1e-4;
        c.meta.areaCm2 = 1;
        LprInput in;
        in.curve = c;
        in.areaCm2 = 1;
        LprDetail d;
        polarisationResistance(in, &d);
        const double rp = sternGeary(ba, bc) / icorr;
        QVERIFY2(std::abs(d.rp / rp - 1) < 0.004, qPrintable(QString::number(d.rp / rp - 1)));
    }

    // Boukamp and Bouwmeester, Solid State Ionics 157 (2003) 29, eq 1: Z = Z0/√(k + jω); our G has R = Z0/√k, τ = 1/k
    void gerischer() {
        const Circuit c(QStringLiteral("G1"));
        const double z0 = 50, k = 20;
        for (double f : {0.01, 1.0, 3.2, 100.0, 1e4}) {
            const cplx want = z0 / std::sqrt(cplx(k, 2 * kPi * f));
            QVERIFY(std::abs(c.impedance(f, {z0 / std::sqrt(k), 1 / k}) - want) < 1e-9 * std::abs(want));
        }
    }

    // Bisquert et al., J. Phys. Chem. B 104 (2000) 2287: eq 5 Z = (ζχ)^½ coth(L/λ) with the totals R1 = χL, Z3 = ζ/L, so
    // Z = (R1 Z3)^½ coth (R1/Z3)^½; eq 21 at ω → 0 (Z3 = R3): Zdc = (R1 R3)^½ coth (R1/R3)^½. Blocking walls: Z → Z3 + R1/3
    void transmissionLine() {
        const double r1 = 40, r3 = 200, q = 1e-3, n = 0.9;
        const Circuit t(QStringLiteral("T1")), tb(QStringLiteral("Tb1"));
        const cplx zdc = t.impedance(1e-9, {r1, r3, q, n});
        QVERIFY(std::abs(zdc.real() - std::sqrt(r1 * r3) / std::tanh(std::sqrt(r1 / r3))) < 1e-4);
        for (double f : {0.1, 10.0, 1e3}) {
            const cplx jw(0, 2 * kPi * f), z3 = 1.0 / (1.0 / r3 + q * std::pow(jw, n));
            const cplx want = std::sqrt(r1 * z3) / std::tanh(std::sqrt(r1 / z3));
            QVERIFY(std::abs(t.impedance(f, {r1, r3, q, n}) - want) < 1e-9 * std::abs(want));
        }
        const cplx zq = 1.0 / (q * std::pow(cplx(0, 2 * kPi * 1e-4), n));
        QVERIFY(std::abs(tb.impedance(1e-4, {r1, q, n}) - (zq + r1 / 3)) < 1e-3 * std::abs(zq));
    }

    // Havriliak and Negami, Polymer 8 (1967) 161: b = 1 is the Cole–Cole arc, R‖Q with Q = τ^a/R
    void havriliakNegami() {
        const Circuit h(QStringLiteral("H1")), rq(QStringLiteral("p(R1,Q1)"));
        const double r = 300, tau = 2e-3, a = 0.8;
        for (double f : {0.1, 10.0, 1e3})
            QVERIFY(std::abs(h.impedance(f, {r, tau, a, 1.0}) - rq.impedance(f, {r, std::pow(tau, a) / r, a})) < 1e-9 * r);
    }

    // Schönleber et al., Electrochim. Acta 131 (2014) 20: their synthetic circuit IS1 (eqs 17, 18, Table 1) without noise
    // is valid; a time-variant version of it (R2 drifting by 10 % across the sweep) is not
    void linKKSynthetic() {
        auto z = [](double f, double drift) {
            const cplx jw(0, 2 * kPi * f), w5 = 1.0 / (0.4e-3 * std::sqrt(jw));
            const double r2 = 200 * (1 + drift);
            return 100.0 + r2 / (1.0 + jw * r2 * 0.8e-6) + 500.0 * w5 / (500.0 + w5);
        };
        Spectrum ok, bad;
        const int n = 71;
        for (int k = 0; k < n; ++k) {
            const double f = 1e5 * std::pow(10, -7.0 * k / (n - 1));   // 100 kHz → 10 mHz, 10 per decade
            ok.freq << f, bad.freq << f;
            ok.z << z(f, 0);
            bad.z << z(f, 0.1 * k / (n - 1));
        }
        const KkResult a = linKK(ok), b = linKK(bad);
        QVERIFY(a.ok && a.meanAbs < 0.002 && a.bad == 0);
        QVERIFY(b.ok && b.maxAbs > a.maxAbs * 5);
    }
};

QTEST_GUILESS_MAIN(TestFormulas)
#include "test_formulas.moc"
