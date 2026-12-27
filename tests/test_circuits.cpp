// Equivalent-circuit elements: impedance at known limits, and fits that recover known values.
#include "core/eis.h"

#include <QTest>
#include <cmath>
#include <random>
#include "core/samerandom.h"

using namespace echem;

namespace {
constexpr double kPi = 3.14159265358979323846;

QVector<double> logFreqs(double hi, double lo, int perDecade) {
    QVector<double> f;
    const int n = int(std::round(std::log10(hi / lo) * perDecade));
    for (int k = 0; k <= n; ++k) f << hi * std::pow(10.0, -double(k) / perDecade);
    return f;
}

Spectrum synth(const Circuit &c, const QVector<double> &v, double hi, double lo, double noise) {
    Spectrum s;
    s.freq = logFreqs(hi, lo, 10);
    std::mt19937 rng(11);
    echem::Normal g(0, noise);
    for (double f : s.freq) {
        cplx z = c.impedance(f, v);
        if (noise > 0) z = cplx(z.real() + g(rng) * std::abs(z), z.imag() + g(rng) * std::abs(z));
        s.z << z;
    }
    return s;
}

double phaseDeg(cplx z) { return -std::arg(z) * 180 / kPi; }
}  // namespace

class TestCircuits : public QObject {
    Q_OBJECT
private slots:
    void parameterNames() {
        // existing names unchanged (saved settings and reports use them)
        const Circuit a(QStringLiteral("R0-p(R1,Q1)-Ws1-Wo2-W3"));
        QStringList n;
        for (const Parameter &p : a.parameters()) n << p.name;
        QCOMPARE(n, QStringList({"R0", "R1", "Q1", "n1", "Ws1_R", "Ws1_tau", "Wo2_R", "Wo2_tau", "W3"}));
        const Circuit b(QStringLiteral("G1-T2-Tb3-H4"));
        n.clear();
        for (const Parameter &p : b.parameters()) n << p.name;
        QCOMPARE(n, QStringList({"G1_R", "G1_tau", "T2_Rion", "T2_Rct", "T2_Q", "T2_n", "Tb3_Rion", "Tb3_Q", "Tb3_n", "H4_R",
                                 "H4_tau", "H4_a", "H4_b"}));
        QVERIFY_THROWS_EXCEPTION(CircuitError, Circuit(QStringLiteral("R0-X1")));
    }

    void warburgFinite() {
        const Circuit ws(QStringLiteral("Ws1")), wo(QStringLiteral("Wo1"));
        const QVector<double> v{50, 2};
        // transmissive: Z -> R at low frequency; reflective: Re Z -> R/3, -Im Z -> 1/(ωC) with C = τ/R
        const cplx zs = ws.impedance(1e-5, v), zo = wo.impedance(1e-5, v);
        QVERIFY(std::abs(zs - cplx(50, 0)) < 0.01);
        QVERIFY(std::abs(zo.real() - 50.0 / 3) < 0.01);
        const double w = 2 * kPi * 1e-5;
        QVERIFY(std::abs(-zo.imag() * w * (2.0 / 50) - 1) < 1e-3);
        // both 45° at high frequency
        QVERIFY(std::abs(phaseDeg(ws.impedance(1e4, v)) - 45) < 0.1);
        QVERIFY(std::abs(phaseDeg(wo.impedance(1e4, v)) - 45) < 0.1);
    }

    void gerischer() {
        const Circuit g(QStringLiteral("G1"));
        const QVector<double> v{80, 1e-3};
        QVERIFY(std::abs(g.impedance(1e-4, v) - cplx(80, 0)) < 1e-3);
        QVERIFY(std::abs(phaseDeg(g.impedance(1e6, v)) - 45) < 0.5);
        // Z0/√(k + jω) with Z0 = R√k, k = 1/τ
        const double k = 1e3, z0 = 80 * std::sqrt(k), w = 2 * kPi * 300;
        QVERIFY(std::abs(g.impedance(300, v) - z0 / std::sqrt(cplx(k, w))) < 1e-9);
    }

    void transmissionLine() {
        // with reaction: low frequency -> √(Rion·Rct)·coth√(Rion/Rct) (≈ Rct + Rion/3 when Rion << Rct)
        const Circuit t(QStringLiteral("T1"));
        const QVector<double> v{20, 200, 1e-3, 1.0};
        const cplx z0 = t.impedance(1e-6, v);
        const double x = std::sqrt(20.0 / 200);
        QVERIFY(std::abs(z0.real() - std::sqrt(20.0 * 200) / std::tanh(x)) < 0.01);
        QVERIFY(std::abs(z0.real() - (200 + 20.0 / 3)) < 0.1);
        // high frequency: half the wall's phase (45° for an ideal capacitor)
        QVERIFY(std::abs(phaseDeg(t.impedance(1e5, v)) - 45) < 0.5);
        // blocking: Re Z -> Rion/3 at low frequency, -Im Z -> 1/(ωC)
        const Circuit tb(QStringLiteral("Tb1"));
        const QVector<double> vb{30, 1e-3, 1.0};
        const cplx zb = tb.impedance(1e-4, vb);
        QVERIFY(std::abs(zb.real() - 10) < 0.01);
        QVERIFY(std::abs(-zb.imag() * 2 * kPi * 1e-4 * 1e-3 - 1) < 1e-3);
        QVERIFY(std::abs(phaseDeg(tb.impedance(1e5, vb)) - 45) < 0.5);
        // a pore with no resistance is the wall itself
        const cplx zw = tb.impedance(10, {1e-9, 1e-3, 1.0});
        QVERIFY(std::abs(zw - 1.0 / cplx(0, 2 * kPi * 10 * 1e-3)) < 1e-6);
    }

    void havriliakNegami() {
        const Circuit h(QStringLiteral("H1"));
        QVERIFY(std::abs(h.impedance(1e-6, {100, 1e-3, 0.7, 0.6}) - cplx(100, 0)) < 0.01);
        // b = 1 is a Cole–Cole arc: R‖Q with Q = τ^a / R
        const Circuit rq(QStringLiteral("p(R1,Q1)"));
        const double r = 100, tau = 1e-3, a = 0.8;
        for (double f : {0.1, 10.0, 159.0, 1e4}) {
            const cplx zh = h.impedance(f, {r, tau, a, 1}), zq = rq.impedance(f, {r, std::pow(tau, a) / r, a});
            QVERIFY(std::abs(zh - zq) < 1e-9 * r);
        }
        // a = b = 1 is a Debye arc (R‖C, C = τ/R)
        const Circuit rc(QStringLiteral("p(R1,C1)"));
        QVERIFY(std::abs(h.impedance(50, {r, tau, 1, 1}) - rc.impedance(50, {r, tau / r})) < 1e-9 * r);
    }

    void presetsParse() {
        for (const Preset &p : presets()) {
            const Circuit c(p.circuit);
            QVERIFY(c.count() > 0);
            QVERIFY(!circuitDisplay(p.circuit).isEmpty());
            QVERIFY(!p.use.isEmpty());
        }
        QCOMPARE(circuitDisplay(QStringLiteral("R0-T1")), QStringLiteral("R₀ + T₁"));
    }

    void fitRecovery_data() {
        QTest::addColumn<QString>("circuit");
        QTest::addColumn<QVector<double>>("values");
        QTest::addColumn<double>("lo");
        QTest::addColumn<double>("hi");
        QTest::newRow("Gerischer") << "R0-G1" << QVector<double>{10, 100, 1e-2} << 0.01 << 1e5;
        QTest::newRow("transmission line") << "R0-T1" << QVector<double>{5, 40, 400, 1e-3, 0.9} << 0.01 << 1e5;
        QTest::newRow("blocking transmission line") << "R0-Tb1" << QVector<double>{5, 60, 0.02, 0.95} << 0.01 << 1e5;
        QTest::newRow("Havriliak-Negami") << "R0-H1" << QVector<double>{10, 500, 1e-3, 0.8, 0.6} << 0.01 << 1e5;
        QTest::newRow("coated metal") << "R0-p(Q1,R1-p(R2,Q2))" << QVector<double>{100, 1e-9, 0.95, 1e4, 1e5, 1e-6, 0.85} << 0.01 << 1e6;
        QTest::newRow("inductive loop") << "R0-p(R1,Q1,R2-L2)" << QVector<double>{10, 200, 2e-5, 0.9, 400, 200} << 0.005 << 1e5;
        QTest::newRow("battery") << "R0-p(R1,Q1)-p(R2-Wo1,Q2)" << QVector<double>{5, 15, 2e-6, 0.9, 30, 50, 20, 2e-4, 0.85} << 1e-3 << 1e5;
    }
    void fitRecovery() {
        QFETCH(QString, circuit);
        QFETCH(QVector<double>, values);
        QFETCH(double, lo);
        QFETCH(double, hi);
        const Circuit c(circuit);
        const Spectrum s = synth(c, values, hi, lo, 0.002);
        QVector<Parameter> start = c.parameters();
        const QVector<double> g = initialGuess(c, s);
        for (int k = 0; k < start.size(); ++k) start[k].value = g[k];
        const FitResult r = fit(c, s, start);
        QVERIFY2(r.ok, qPrintable(r.message));
        QVERIFY2(r.meanError < 0.01, qPrintable(QString::number(r.meanError)));
        for (int k = 0; k < values.size(); ++k) {
            const double rel = std::abs(r.params[k].value - values[k]) / values[k];
            QVERIFY2(rel < 0.1, qPrintable(QStringLiteral("%1 = %2, expected %3").arg(r.params[k].name).arg(r.params[k].value).arg(values[k])));
        }
    }
};

QTEST_GUILESS_MAIN(TestCircuits)
#include "test_circuits.moc"
