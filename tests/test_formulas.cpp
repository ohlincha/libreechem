// Formulas pinned to the values their sources print: Evans, Vincent and Bruce (1987) Table 1, Nicholson (1965) Table I,
// Laviron (1979) eqs 20–22, ASTM G59 eqs 1–4 and G102 Table 1 / eqs 5, 7, 8, Boukamp and Bouwmeester (2003) eq 1,
// Bisquert et al. (2000) eqs 5 and 21, Schönleber et al. (2014) eqs 10–12, 17, 18, 21 and their synthetic circuit.
#include "core/corrosion.h"
#include "core/eis.h"
#include "core/voltammetry.h"
#include "core/methods.h"
#include "core/transients.h"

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
    void cpeEffectiveCapacitance() {   // Brug et al. 1984 and Hsu–Mansfeld 2001 (forms as in Hirschorn et al. 2010)
        auto fitted = [](const Circuit &c, const QHash<QString, double> &val) {
            FitResult f;
            f.ok = true;
            f.params = c.parameters();
            for (Parameter &p : f.params) p.value = val.value(p.name, p.value);
            return f;
        };
        const double re = 10, rct = 1000, q = 1e-5, n = 0.85;
        const Circuit a("R0-p(R1,Q1)");
        QStringList notes;
        const QVector<Quantity> v = cpeCapacitances(a, fitted(a, {{"R0", re}, {"R1", rct}, {"Q1", q}, {"n1", n}}), 0.5, &notes);
        QCOMPARE(v.size(), 2);
        const double brug = std::pow(q, 1 / n) * std::pow(1 / re + 1 / rct, (n - 1) / n);
        const double hsu = std::pow(q, 1 / n) * std::pow(rct, (1 - n) / n);
        QVERIFY(v[0].name.contains("Brug") && std::abs(v[0].value - brug * 1e6 / 0.5) < 1e-9 * v[0].value && v[0].unit == "µF/cm²");
        QVERIFY(v[1].name.contains("Hsu") && std::abs(v[1].value - hsu * 1e6 / 0.5) < 1e-9 * v[1].value);
        // Hsu–Mansfeld's own form: C = Q·ωmax^(n−1), ωmax where −Z″ of R‖Q peaks
        double wmax = 0, best = 0;
        for (double lw = -2; lw < 8; lw += 1e-4) {
            const double w = std::pow(10, lw);
            const cplx z = 1.0 / (1.0 / rct + q * std::pow(cplx(0, w), n));
            if (-z.imag() > best) best = -z.imag(), wmax = w;
        }
        QVERIFY(std::abs(q * std::pow(wmax, n - 1) - hsu) < 1e-3 * hsu);
        QVERIFY(brug < hsu && notes.size() == 1 && notes[0].contains("surface"));
        // n = 1: both give Q
        for (const Quantity &x : cpeCapacitances(a, fitted(a, {{"R0", re}, {"R1", rct}, {"Q1", q}, {"n1", 1.0}}), 0))
            QVERIFY(std::abs(x.value - 10.0) < 1e-9 && x.unit == "µF");
        // blocking electrode: Brug with the series resistance only
        const Circuit b("R0-Q1");
        const QVector<Quantity> vb = cpeCapacitances(b, fitted(b, {{"R0", re}, {"Q1", q}, {"n1", n}}), 0);
        QVERIFY(vb.size() == 1 && std::abs(vb[0].value - 1e6 * std::pow(q, 1 / n) * std::pow(re, (1 - n) / n)) < 1e-9 * vb[0].value);
        // two arcs: Hsu–Mansfeld for each, no Brug (derived for one element after the series resistance)
        const Circuit t("R0-p(R1,Q1)-p(R2,Q2)");
        QVERIFY(cpeCapacitances(t, fitted(t, {{"n1", n}, {"n2", n}}), 0).size() == 2);
        // nested groups: R1‖Q1‖C2 has no resistance alone in parallel with Q1; inside another branch R0 is not its electrolyte
        QVERIFY(cpeCapacitances(Circuit("R0-p(p(R1,Q1),C2)"), fitted(Circuit("R0-p(p(R1,Q1),C2)"), {{"n1", n}}), 0).isEmpty());
        const Circuit nest("R0-p(R2-p(R1,Q1),C2)");
        const QVector<Quantity> vn = cpeCapacitances(nest, fitted(nest, {{"n1", n}}), 0);
        QVERIFY(vn.size() == 1 && vn[0].name.contains("Hsu"));
        // extreme but valid values: no under- or overflow (n = 0.01, R = 1e5, Q = 1e-5: Hsu–Mansfeld 10 µF)
        const Circuit top("p(R1,Q1)");
        const QVector<Quantity> vx = cpeCapacitances(top, fitted(top, {{"R1", 1e5}, {"Q1", 1e-5}, {"n1", 0.01}}), 0);
        QVERIFY2(vx.size() == 1 && std::abs(vx[0].value - 1e6 * std::exp((std::log(1e-5) + 0.99 * std::log(1e5)) / 0.01)) < 1e-6 * vx[0].value,
                 qPrintable(QString::number(vx.isEmpty() ? -1 : vx[0].value)));
        // another element in the top-level series: no Brug (it assumes R0 and the one arc)
        const Circuit extra("R0-p(R1,Q1)-W1");
        const QVector<Quantity> ve = cpeCapacitances(extra, fitted(extra, {{"n1", n}}), 0);
        QVERIFY(ve.size() == 1 && ve[0].name.contains("Hsu"));
        // a Warburg in the branch: no resistance alone in parallel, and Brug needs one: a note names what is missing
        const Circuit w("R0-p(R1-W1,Q1)");
        notes.clear();
        QVERIFY(cpeCapacitances(w, fitted(w, {{"n1", n}}), 0, &notes).isEmpty() && notes.size() == 1 && notes[0].contains("parallel"));
    }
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

    // Worked examples (2027-01 calculation check), hand values beside the program's:
    // Stern and Geary, J. Electrochem. Soc. 104 (1957) 56 with ASTM G102 eq 5; Jones and Bradshaw, JACS 55 (1933) 1780 (KCl
    // table nodes); Cottrell (Bard and Faulkner, eq 5.2.11); Levich (Bard and Faulkner, eq 9.3.22)
    void workedExamples() {
        // βa = βc = 120 mV/decade: B = 0.0144/(2.3026 × 0.240) = 26.06 mV; Rp 1000 Ω·cm² → 26.06 µA/cm²; Fe (EW 27.92,
        // 7.87 g/cm³) → 3.27e-3 × 26.06 × 27.92 / 7.87 = 0.302 mm/year
        const double b = sternGeary(0.120, 0.120), ic = b / 1000, cr = corrosionRate(ic, 27.92, 7.87);
        qInfo("B %.5f V, icorr %.4e A/cm2, CR %.4f mm/y", b, ic, cr);
        QVERIFY(std::abs(b - 0.026058) < 2e-6 && std::abs(cr - 0.3023) < 5e-4);
        // the standards at their tabulated temperatures are the table's own values
        QVERIFY(std::abs(kclConductivity(12.8560e-3, 18) - 11.1667e-3) < 1e-9);
        QVERIFY(std::abs(kclConductivity(1.40877e-3, 0) - 0.77364e-3) < 1e-9);
        QVERIFY(std::abs(kclConductivity(111.342e-3, 18) - 97.838e-3) < 1e-8);
        qInfo("KCl 0.1 D at 20 C: %.4f mS/cm", kclConductivity(12.8560e-3, 20) * 1e3);
        // Cottrell: n 1, A 0.0707 cm², 1 mM, D 1e-5 cm²/s: I(1 s) = 96485 × 0.0707 × 1e-6 × √(1e-5/π) = 12.17 µA
        const double F = 96485.33212;
        {
            Curve c;
            for (int k = 1; k <= 2000; ++k) {
                const double t = k * 1e-3;
                c.t << t, c.v << -0.5, c.i << -F * 0.0707 * 1e-6 * std::sqrt(1e-5 / (kPi * t));
            }
            QVERIFY(std::abs(-c.i[999] - 12.17e-6) < 0.01e-6);
            CaInput in;
            in.curve = c, in.areaCm2 = 0.0707, in.electrons = 1, in.concMolL = 1e-3;
            CaDetail d;
            chronoamperometry(in, &d);
            qInfo("Cottrell D %.4e cm2/s (1e-5)", d.d);
            QVERIFY(std::abs(d.d / 1e-5 - 1) < 0.005);
        }
        // Levich: n 1, A 0.196 cm², 1 mM, D 7e-6 cm²/s, ν 0.01 cm²/s, 1600 rpm: iL = 0.620 × 96485 × 0.196 × D^⅔ × ω^½ ×
        // ν^-⅙ × 1e-6 = 119.6 µA; reversible waves at five rates give D back
        {
            RdeInput in;
            const double f = F / (8.314462618 * 298.15);
            for (double rpm : {400.0, 900.0, 1600.0, 2500.0, 3600.0}) {
                const double il = 0.620 * F * 0.196 * std::pow(7e-6, 2.0 / 3) * std::sqrt(2 * kPi * rpm / 60) * std::pow(0.01, -1.0 / 6) * 1e-6;
                if (rpm == 1600.0) QVERIFY(std::abs(il - 119.6e-6) < 0.1e-6);
                Curve c;
                for (int k = 0; k <= 300; ++k) {
                    const double e = 0.002 * k;
                    c.t << k * 0.2, c.v << e, c.i << il / (1 + std::exp(-f * (e - 0.25)));
                }
                in.curves << RdeCurve{c, rpm};
            }
            in.areaCm2 = 0.196, in.electrons = 1, in.concMolL = 1e-3, in.nuCm2s = 0.01;
            RdeDetail d;
            rotatingDisc(in, &d);
            qInfo("Levich D %.4e cm2/s (7e-6)", d.d);
            QVERIFY(std::abs(d.d / 7e-6 - 1) < 0.005);
        }
    }
};

QTEST_GUILESS_MAIN(TestFormulas)
#include "test_formulas.moc"
