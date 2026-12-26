// Chronoamperometry, galvanostatic cycling, charge-discharge and the stability window's tangent onset, on synthetic data.
#include "core/methods.h"
#include "core/transients.h"

#include <QTest>
#include <cmath>
#include <random>

using namespace echem;

static bool has(const Findings &f, Finding::Level l, const QString &part) {
    for (const Finding &x : f)
        if (x.level == l && x.text.contains(part)) return true;
    return false;
}
static double value(const Result &r, const QString &name) {
    for (const Quantity &q : r.values)
        if (q.name.startsWith(name)) return q.value;
    return kNaN;
}

class TestTransients : public QObject {
    Q_OBJECT
private slots:
    void cottrell() {
        // n = 1, A = 0.07 cm², c = 1 mM, D = 1e-5 cm²/s, sampled every ms for 2 s after a step at t = 0
        const double n = 1, F = 96485.33212, A = 0.07, c = 1e-6, D = 1e-5;   // c in mol/cm³
        std::mt19937 rng(3);
        std::normal_distribution<double> noise(0, 2e-9);
        Curve cv;
        for (int k = 1; k <= 2000; ++k) {
            const double t = k * 1e-3;
            cv.t << t, cv.v << -0.5, cv.i << -(n * F * A * c * std::sqrt(D / (M_PI * t))) + noise(rng);
        }
        CaInput in;
        in.curve = cv;
        in.areaCm2 = A;
        in.electrons = 1;
        in.concMolL = 1e-3;
        CaDetail d;
        const Result r = chronoamperometry(in, &d);
        QVERIFY(r.reportable());
        QVERIFY(d.cotFirst >= 0);
        QVERIFY2(std::abs(d.d / D - 1) < 0.02, qPrintable(QString::number(d.d)));
        QVERIFY(d.dErr > 0 && d.dErr < 0.02 * D);
        QVERIFY(std::abs(value(r, QStringLiteral("Diffusion coefficient")) - d.d) < 1e-12);
        // an RC decay is not diffusion: no straight stretch in I against t^-1/2, so no D
        for (int k = 0; k < cv.i.size(); ++k) cv.i[k] = -1e-5 * std::exp(-cv.t[k] / 0.1) - 1e-7;
        in.curve = cv;
        const Result rc = chronoamperometry(in, &d);
        QVERIFY(d.cotFirst < 0);
        QVERIFY(!std::isfinite(value(rc, QStringLiteral("Diffusion coefficient"))));
        QVERIFY(has(rc.findings, Finding::Warning, QStringLiteral("No stretch")));
    }

    void steadyState() {
        // a polarisation: 10 mV, I = 1 µA + 5 µA e^(-t/300 s), 5000 s every 10 s
        Curve c;
        for (int k = 0; k <= 500; ++k) {
            const double t = k * 10.0;
            c.t << t, c.v << 0.010, c.i << 1e-6 + 5e-6 * std::exp(-t / 300);
        }
        CaInput in;
        in.curve = c;
        CaDetail d;
        Result r = chronoamperometry(in, &d);
        QVERIFY(r.reportable());
        QVERIFY(d.steady);
        QCOMPARE(r.values[0].name, QStringLiteral("Steady-state current"));
        QVERIFY(std::abs(r.values[0].value - 1.0) < 0.01);   // µA
        QCOMPARE(r.values[0].unit, QStringLiteral("µA"));
        QVERIFY2(std::abs(d.tau / 300 - 1) < 0.05, qPrintable(QString::number(d.tau)));
        // charge: 1 µA·5000 s + 5 µA·300 s (the decay's integral)
        QVERIFY(std::abs(d.charge - (5e-3 + 1.5e-3)) < 0.05e-3);
        // a slow decay (τ = 3000 s) has not settled: the end current, with a warning
        for (int k = 0; k < c.i.size(); ++k) c.i[k] = 1e-6 + 5e-6 * std::exp(-c.t[k] / 3000);
        in.curve = c;
        r = chronoamperometry(in, &d);
        QVERIFY(!d.steady);
        QCOMPARE(r.values[0].name, QStringLiteral("Current at the end"));
        QVERIFY(has(r.findings, Finding::Warning, QStringLiteral("No steady state")));
        // a current flowing against the applied 10 mV
        for (double &i : c.i) i = -i;
        in.curve = c;
        QVERIFY(has(chronoamperometry(in).findings, Finding::Warning, QStringLiteral("against the applied")));
    }

    void steps() {
        // pre-step 0 V (10 s), step 1 at 0.5 V (100 s), step 2 at 0 V (60 s), 1 s sampling
        Curve c;
        for (int k = 0; k <= 170; ++k) {
            const double v = k < 10 ? 0 : k < 110 ? 0.5 : 0;
            const double t0 = k < 10 ? 0 : k < 110 ? 10 : 110;
            c.t << k, c.v << v, c.i << (v - 0.25) * 1e-4 * std::exp(-(k - t0) / 5) + 1e-8;
        }
        CaInput in;
        in.curve = c;
        CaDetail d;
        chronoamperometry(in, &d);
        QCOMPARE(d.steps.size(), 3);
        QCOMPARE(d.step, 1);
        QVERIFY(std::abs(d.steps[1].v - 0.5) < 1e-9);
        // a sweep is not a step
        for (int k = 0; k < c.v.size(); ++k) c.v[k] = k * 0.001;
        in.curve = c;
        QVERIFY(has(chronoamperometry(in).findings, Finding::Stop, QStringLiteral("not a potential step")));
    }

    static Curve cycling(int cycles, int shortAt, double growth) {
        // ±1 mA, 600 s each step, 5 s sampling; |V| = 20 mV + growth per cycle; from cycle shortAt the cell is shorted
        Curve c;
        c.meta.experiment = QStringLiteral("REPEATING_CHRONOP");
        c.meta.settings.insert(QStringLiteral("TSTEP1"), QStringLiteral("600"));
        c.meta.settings.insert(QStringLiteral("TSTEP2"), QStringLiteral("600"));
        c.meta.areaCm2 = 1;
        for (int cy = 1; cy <= cycles; ++cy)
            for (int half = 0; half < 2; ++half)
                for (int k = 1; k <= 120; ++k) {
                    const double t = (cy - 1) * 1200 + half * 600 + k * 5;
                    const double sign = half == 0 ? 1 : -1;
                    double v = sign * (0.020 + growth * (cy - 1));
                    if (shortAt > 0 && (cy > shortAt || (cy == shortAt && (half == 1 || k > 60)))) v = sign * 1e-4;
                    c.t << t, c.i << sign * 1e-3, c.v << v;
                }
        return c;
    }

    void platingStripping() {
        CpInput in;
        in.curve = cycling(20, 15, 0.0005);
        CpDetail d;
        Result r = galvanostatic(in, &d);
        QVERIFY(r.reportable());
        QCOMPARE(d.cycles, 20);
        QVERIFY(d.shortSeg >= 0);
        QCOMPARE(d.segs[d.shortSeg].cycle, 15);
        QVERIFY(std::abs(d.shortTime - (14 * 1200 + 61 * 5)) < 6);
        QCOMPARE(value(r, QStringLiteral("Cycles before short")), 14.0);
        QVERIFY(std::abs(d.growthPerCycle - 0.0005) < 1e-5);
        QVERIFY(std::abs(value(r, QStringLiteral("Overpotential, first")) - 20) < 0.1);
        QVERIFY(has(r.findings, Finding::Warning, QStringLiteral("Short circuit")));
        QVERIFY(has(r.findings, Finding::Warning, QStringLiteral("grew")));
        // no short, flat: no warnings of either kind
        in.curve = cycling(10, 0, 0);
        r = galvanostatic(in, &d);
        QVERIFY(r.reportable());
        QVERIFY(d.shortSeg < 0);
        QVERIFY(std::abs(r.values[0].value - 20) < 1e-6);
        QVERIFY(!has(r.findings, Finding::Warning, QStringLiteral("Short")));
        // the same current in both steps: not plating-stripping
        for (double &i : in.curve.i) i = std::abs(i);
        QVERIFY(has(galvanostatic(in).findings, Finding::Stop, QStringLiteral("same direction")));
        // a short in the first cycle: nothing to report
        in.curve = cycling(5, 1, 0);
        QVERIFY(!galvanostatic(in).reportable());
    }

    void sandTransition() {
        // one plating step at 1 mA/cm²: 20 mV until τ = 200 s, then a sharp rise to 300 mV
        Curve c;
        c.meta.areaCm2 = 1;
        for (int k = 1; k <= 120; ++k) {
            const double t = k * 5;
            c.t << t, c.i << 1e-3, c.v << 0.020 + 0.28 / (1 + std::exp(-(t - 200) / 4));
        }
        for (int k = 1; k <= 120; ++k) c.t << 600 + k * 5, c.i << -1e-3, c.v << -0.020;
        CpInput in;
        in.curve = c;
        CpDetail d;
        galvanostatic(in, &d);
        QVERIFY(std::isfinite(d.segs[0].sandTau));
        QVERIFY2(std::abs(d.segs[0].sandTau - 200) < 6, qPrintable(QString::number(d.segs[0].sandTau)));
        QVERIFY(!std::isfinite(d.segs[1].sandTau));
        QVERIFY(std::abs(d.sandITau - 1e-3 * std::sqrt(d.segs[0].sandTau)) < 1e-9);
    }

    void resistor() {
        // 100 Ω with a 1 mV offset, steps 10, 20, -10, -20 µA (cycled), noise 1 µV
        std::mt19937 rng(5);
        std::normal_distribution<double> noise(0, 1e-6);
        Curve c;
        const double is[4] = {10e-6, 20e-6, -10e-6, -20e-6};
        for (int s = 0; s < 12; ++s)
            for (int k = 1; k <= 50; ++k) c.t << s * 5 + k * 0.1, c.i << is[s % 4], c.v << 0.001 + 100 * is[s % 4] + noise(rng);
        CpInput in;
        in.curve = c;
        in.cell = CpCell::Resistor;
        CpDetail d;
        const Result r = galvanostatic(in, &d);
        QVERIFY(r.reportable());
        QVERIFY(std::abs(d.r - 100) < 0.2);
        QVERIFY(d.rErr > 0 && d.rErr < 0.2);
        QVERIFY(std::abs(d.offset - 0.001) < 1e-5);
        // a short: the voltage does not follow the current
        for (double &v : c.v) v = 5e-6;
        in.curve = c;
        QVERIFY(has(galvanostatic(in).findings, Finding::Stop, QStringLiteral("hardly follows")));
    }

    void capacitor() {
        // C = 1 F, ESR 0.1 Ω, ±10 mA between 0 and 1 V, 5 cycles, 1 s sampling
        Curve c;
        const double C = 1, R = 0.1, I = 0.01;
        double q = 0, t = 0;
        for (int cy = 0; cy < 5; ++cy)
            for (int dir : {1, -1}) {
                for (int k = 0; k < 100; ++k) {
                    t += 1;
                    q += dir * I * 1;
                    c.t << t, c.i << dir * I, c.v << q / C + dir * I * R;
                }
            }
        GcdInput in;
        in.curve = c;
        in.massMg = 10;
        GcdDetail d;
        const Result r = chargeDischarge(in, &d);
        QVERIFY(r.reportable());
        QCOMPARE(d.cycles.size(), 5);
        QVERIFY(std::abs(r.values[0].value - 1) < 0.01);                      // F
        QVERIFY(std::abs(value(r, QStringLiteral("Specific capacitance")) - 100) < 1);   // F/g
        QVERIFY(std::abs(value(r, QStringLiteral("ESR")) - 0.1) < 0.01);
        QVERIFY(std::abs(value(r, QStringLiteral("Coulombic")) - 100) < 2);
        QVERIFY(value(r, QStringLiteral("Energy")) < 100);
        QVERIFY(std::abs(value(r, QStringLiteral("Retention")) - 100) < 1);
        // a short: the voltage does not move
        for (double &v : c.v) v = 1e-5;
        in.curve = c;
        QVERIFY(has(chargeDischarge(in).findings, Finding::Stop, QStringLiteral("does not fall")));
    }

    void selfDischarge() {
        // a hold at 1 V (current falling to 10 µA), then 2 h at open circuit, V = 1 − 0.002·√t
        Curve c;
        c.meta.experiment = QStringLiteral("PWR800_SELFDISCHARGE");
        c.meta.settings.insert(QStringLiteral("VOLTAGE"), QStringLiteral("1.0"));
        for (int k = 1; k <= 60; ++k) c.t << k * 10, c.v << 1.0, c.i << 1e-5 + 1e-3 * std::exp(-k / 5.0);
        for (int k = 1; k <= 720; ++k) c.t << 600 + k * 10, c.v << 1.0 - 0.002 * std::sqrt(k * 10.0), c.i << 0;
        GcdInput in;
        in.curve = c;
        GcdDetail d;
        const Result r = chargeDischarge(in, &d);
        QVERIFY(r.reportable());
        QVERIFY(d.restSeg >= 0);
        QVERIFY(std::abs(value(r, QStringLiteral("Voltage retention")) - (1 - 0.002 * std::sqrt(7200.0)) / (1 - 0.002 * std::sqrt(10.0)) * 100) < 0.5);
        QVERIFY(d.decayModel.startsWith(QStringLiteral("diffusion")));
        QVERIFY(std::abs(d.leakage - 1e-5) < 1e-6);
        // the hold never reached its voltage: shorted
        for (int k = 0; k < 60; ++k) c.v[k] = 4e-5;
        in.curve = c;
        QVERIFY(has(chargeDischarge(in).findings, Finding::Stop, QStringLiteral("reached only")));
    }

    void windowTangent() {
        Curve c;   // a flat 0.1 µA/cm² baseline, then a straight rise of 1 mA/cm² per V from 4.5 V
        for (int k = 0; k <= 300; ++k) {
            const double v = 3.0 + k * 0.01;
            c.t << k * 10.0, c.v << v, c.i << 1e-7 + (v > 4.5 ? 1e-3 * (v - 4.5) : 0);
        }
        WindowInput in;
        in.sweep = c;
        in.areaCm2 = 1;
        WindowDetail d;
        const Result r = stabilityWindow(in, &d);
        QVERIFY(r.reportable());
        QVERIFY2(std::abs(d.onset - 4.5) < 0.02, qPrintable(QString::number(d.onset)));
        QVERIFY(std::abs(value(r, QStringLiteral("Onset")) - d.onset) < 1e-12);
        QVERIFY(!std::isfinite(d.peak));
        // a cathode's peak instead of a rise: warned
        for (int k = 0; k < c.i.size(); ++k) c.i[k] = 1e-7 + 1e-3 * std::exp(-std::pow((c.v[k] - 4.0) / 0.1, 2));
        in.sweep = c;
        QVERIFY(has(stabilityWindow(in, &d).findings, Finding::Warning, QStringLiteral("passes a peak")));
        // a plateau (an electrode's own reaction) before the final rise: warned too
        for (int k = 0; k < c.i.size(); ++k) {
            const double v = c.v[k];
            c.i[k] = 1e-7 + (v > 3.5 ? 1e-3 : 0) + (v > 5.5 ? 1e-2 * (v - 5.5) : 0);
        }
        in.sweep = c;
        QVERIFY(has(stabilityWindow(in, &d).findings, Finding::Warning, QStringLiteral("plateau")));
    }
    void curvedDischarge() {   // the IR drop of a curved discharge: within its uncertainty; capacity and retention have one
        GcdInput in;
        const double I = 0.01, R = 5, dt = 0.5;
        Curve &c = in.curve;
        double x = 0, t = 0;
        c.t << 0, c.v << 0.05, c.i << -I;
        for (int cy = 0; cy < 2; ++cy)
            for (int dir : {1, -1})
                for (;;) {
                    x += dir * I / 2 * dt, t += dt;
                    c.t << t, c.v << x - 0.4 * (1 - x) * (1 - x) + 0.4 + dir * I * R + 1e-4 * std::sin(12.9 * c.t.size() * c.t.size()), c.i << dir * I;
                    if (dir > 0 ? x >= 1 : x <= 0.05) break;
                }
        GcdDetail d;
        const Result r = chargeDischarge(in, &d);
        QVERIFY(!d.cycles.isEmpty());
        const GcdCycle &k = d.cycles.last();
        QVERIFY2(std::abs(k.esr - R) < std::max(0.05, 2 * k.esrErr) && k.esrErr < 0.3, qPrintable(QStringLiteral("%1 ± %2").arg(k.esr).arg(k.esrErr)));
        for (const Quantity &q : r.values)
            if (q.name.startsWith(QStringLiteral("Discharge capacity")) || q.name.startsWith(QStringLiteral("Retention"))) QVERIFY(q.error > 0);
    }
};

QTEST_GUILESS_MAIN(TestTransients)
#include "test_transients.moc"
