// Analysis tests on synthetic data with known answers.
#include "core/acquire.h"
#include "core/checks.h"
#include "core/sequence.h"
#include "core/simcell.h"
#include "core/cv.h"
#include "core/drt.h"
#include "core/eis.h"
#include "core/measure.h"
#include "core/methods.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <functional>
#include <random>
#include "core/samerandom.h"

using namespace echem;

namespace {
QVector<double> logFreqs(double hi, double lo, int perDecade) {
    QVector<double> f;
    const int n = int(std::round(std::log10(hi / lo) * perDecade));
    for (int k = 0; k <= n; ++k) f << hi * std::pow(10.0, -double(k) / perDecade);
    return f;
}

EisData synth(const QString &circuit, const QVector<double> &values, double hi = 1e5, double lo = 0.1, double noise = 0,
              double vac = 0.005) {
    EisData e;
    const Circuit c(circuit);
    e.s.freq = logFreqs(hi, lo, 10);
    std::mt19937 rng(7);
    echem::Normal g(0, noise);
    for (double f : e.s.freq) {
        cplx z = c.impedance(f, values);
        if (noise > 0) z = cplx(z.real() + g(rng) * std::abs(z), z.imag() + g(rng) * std::abs(z));
        e.s.z << z;
    }
    e.vacRms = vac;
    e.meta.path = QStringLiteral("synthetic.DTA");
    return e;
}

bool has(const Findings &f, Finding::Level l, const QString &part) {
    for (const Finding &x : f)
        if (x.level == l && x.text.contains(part)) return true;
    return false;
}

// a Gamry CV file: VINIT inside the window, CURVE1 VINIT -> low -> high, CURVE2.. full cycles
// starting at the high limit (down, then up), the last CURVE the return from the high limit to VINIT (short of the
// low limit). i(E, anodic, curve) in A; autoranging current ranges with Gamry's flags at each range switch.
struct GamryCv {
    double vInit = 0.1, lo = 0.0, hi = 1.0, step = 0.002, rate = 0.01;   // V, V/s
    int cycles = 2;              // full cycles (CURVE2..)
    bool autoRange = true;
    double maxCurrentMa = 0.01;  // IRANGE: far below the currents (it only limits a fixed range)
    std::function<double(double, bool, int)> i;
    QString write(const QString &path) const {
        QString o;
        o += QStringLiteral("EXPLAIN\r\nTAG\tCV\r\nTITLE\tLABEL\tCyclic Voltammetry\tTest &Identifier\r\n");
        o += QStringLiteral("VINIT\tPOTEN\t%1\tF\tInitial &E (V)\r\n").arg(vInit);
        o += QStringLiteral("VLIMIT1\tPOTEN\t%1\tF\tScan Limit &1 (V)\r\n").arg(lo);
        o += QStringLiteral("VLIMIT2\tPOTEN\t%1\tF\tScan Limit &2 (V)\r\n").arg(hi);
        o += QStringLiteral("SCANRATE\tQUANT\t%1\t&Scan Rate (mV/s)\r\n").arg(rate * 1e3);
        o += QStringLiteral("CYCLES\tIQUANT\t%1\tC&ycles (#)\r\n").arg(cycles);
        o += QStringLiteral("IRANGE\tQUANT\t%1\t&Max Current (mA)\r\n").arg(maxCurrentMa);
        o += QStringLiteral("IERANGEMODE\tTOGGLE\t%1\tI/E AutoRange\r\n").arg(autoRange ? 'T' : 'F');
        o += QStringLiteral("IERANGE\tIQUANT\t%1\tI/E Range\r\n").arg(autoRange ? 5 : 7);
        QVector<QVector<double>> legs;   // per CURVE: the turning potentials
        legs << QVector<double>{vInit, lo, hi};
        for (int c = 0; c < cycles; ++c) legs << QVector<double>{hi, lo, hi};
        legs << QVector<double>{hi, vInit};
        double t = 0;
        int prevRange = -1;
        for (int c = 0; c < legs.size(); ++c) {
            o += QStringLiteral("CURVE%1\tTABLE\r\n\tPt\tT\tVf\tIm\tIERange\tOver\r\n\t#\ts\tV vs. Ref.\tA\t#\tbits\r\n").arg(c + 1);
            int pt = 0;
            for (int g = 0; g + 1 < legs[c].size(); ++g) {
                const double a = legs[c][g], b = legs[c][g + 1];
                const int n = int(std::round(std::abs(b - a) / step));
                for (int k = (g == 0 ? 0 : 1); k <= n; ++k) {
                    const double e = a + (b - a) * k / n;
                    const double cur = i(e, b > a, c + 1);
                    int range = std::max(4, int(std::ceil(std::log10(std::max(1e-15, std::abs(cur)) / 1.05))) + 12);
                    if (!autoRange) range = 7;
                    const bool sw = prevRange >= 0 && range != prevRange;
                    prevRange = range;
                    o += QStringLiteral("\t%1\t%2\t%3\t%4\t%5\t%6\r\n").arg(pt++).arg(t).arg(e, 0, 'g', 8).arg(cur, 0, 'g', 8).arg(range)
                             .arg(sw ? QStringLiteral("....ih..i..") : QStringLiteral("..........."));
                    t += step / rate;
                }
            }
        }
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return {};
        f.write(o.toLatin1());
        return path;
    }
};

// a peak shape: a diffusion peak at x = 0 (x in the sweep's direction) with its tail
double peakShape(double x, double w = 0.03) { return x < 0 ? std::exp(-x * x / (w * w)) : 0.6 + 0.4 * std::exp(-x * x / (w * w)); }

const Quantity *value(const Result &r, const QString &name) {
    for (const Quantity &q : r.values)
        if (q.name == name) return &q;
    return nullptr;
}
}  // namespace

class TestEis : public QObject {
    Q_OBJECT
private slots:
    // a loop that the usual grid misses at one or two points, with ordinary noise: another grid settles it
    void inductiveLoopWithNoise() {
        int failing = 0;
        for (int seed = 1; seed <= 40; ++seed) {
            std::mt19937 g(seed);
            echem::Normal N(0, 1);
            Spectrum s;
            for (int k = 0; k <= 30; ++k) {
                const double f = 1e4 * std::pow(10.0, -k / 6.0), w = 2 * M_PI * f;
                const cplx z = 1.0 + 10.0 / cplx(1, w * 1e-3) - 3.0 / cplx(1, w * 0.2);
                s.freq << f, s.z << z + std::abs(z) * 0.003 * cplx(N(g), N(g)) / std::sqrt(2.0);
            }
            failing += linKK(s).bad > 0;
        }
        QVERIFY2(failing <= 2, qPrintable(QString::number(failing)));
    }
    // many wrong points outside the fitted range do not hide the one inside
    void strayInsideTheRange() {
        const Circuit c("R0-p(R1,Q1)");
        const QVector<double> v{10, 100, 1e-5, 0.9};
        Spectrum s;
        for (int k = 0; k <= 80; ++k) {
            const double f = 1e6 * std::pow(10.0, -k / 10.0);
            s.freq << f, s.z << c.impedance(f, v) * (k > 73 ? (k % 2 ? 3.0 : 0.3) : k == 30 ? 0.1 : 1.0);
        }
        s.freq << 0.008, s.z << cplx(400, 0), s.freq << 0.007, s.z << cplx(20, 0);
        QVector<Parameter> st = c.parameters();
        for (int k = 0; k < 4; ++k) st[k].value = v[k] * 1.3;
        const FitResult f = fit(c, s, st, 10, 1e5);
        QVERIFY2(std::abs(f.params[1].value - 100) < 0.5, qPrintable(QString::number(f.params[1].value)));
        QCOMPARE(f.strays.size(), 1);
        const Choice ch = chooseCircuit(s, 10, 1e5);
        QCOMPARE(ch.fit.strays.size(), 1);
    }
    // the uncertainty of Rp is the scatter of Rp over noisy spectra: the errors of the parameters are not independent
    void polarisationResistanceUncertainty() {
        const struct { const char *circuit; QVector<double> v; double fmin; } cases[] = {
            {"R0-p(R1,Q1,R2-L2)", {10, 200, 2e-5, 0.9, 400, 200}, 0.01}, {"R0-p(R1,C1)-p(R2,C2)", {10, 100, 1e-4, 150, 3e-4}, 0.1}};
        std::mt19937 rng(7);
        echem::Normal g(0, 0.01);
        for (const auto &x : cases) {
            const Circuit c(QString::fromLatin1(x.circuit));
            double s1 = 0, s2 = 0, e2 = 0;
            const int N = 60;
            for (int t = 0; t < N; ++t) {
                Spectrum s;
                for (double f = 1e4; f > x.fmin; f /= std::pow(10.0, 0.125)) {
                    const cplx z = c.impedance(f, x.v);
                    s.freq << f, s.z << z + std::abs(z) * cplx(g(rng), g(rng));
                }
                QVector<Parameter> st = c.parameters();
                for (int k = 0; k < st.size(); ++k) st[k].value = x.v[k];
                const Quantity q = polarisationResistanceOf(c, fit(c, s, st), x.fmin, 1e4);
                s1 += q.value, s2 += q.value * q.value, e2 += q.error * q.error;
            }
            const double sd = std::sqrt((s2 - s1 * s1 / N) / (N - 1)), ratio = std::sqrt(e2 / N) / sd;
            qInfo("%s: Rp %.1f, scatter %.2f, mean uncertainty %.2f", x.circuit, s1 / N, sd, std::sqrt(e2 / N));
            QVERIFY2(ratio > 0.75 && ratio < 1.35, qPrintable(QStringLiteral("%1: %2").arg(QLatin1String(x.circuit)).arg(ratio)));
        }
    }
    // a broad Havriliak-Negami relaxation (αβ = 0.1) still adds 4 Ω at 1e13 Hz: Rp is R_H = 100 Ω, not 95.9 Ω
    void polarisationResistanceBroadRelaxation() {
        const Circuit c(QStringLiteral("R0-H1"));
        FitResult f;
        f.ok = true;
        f.params = c.parameters();
        const double v[] = {10, 100, 1, 0.5, 0.2};
        for (int k = 0; k < f.params.size(); ++k) f.params[k].value = v[k], f.params[k].error = 0;
        const Quantity q = polarisationResistanceOf(c, f, 1e-3, 1e4);
        QVERIFY2(std::abs(q.value - 100) < 0.01, qPrintable(QString::number(q.value)));
    }
    // the last point of a blocking tail with few slow points is good
    void sparseBlockingEnd() {
        Spectrum s;
        for (int k = 0; k <= 50; ++k) s.freq << 1e5 * std::pow(10.0, -k / 10.0);
        s.freq << 0.5 << 0.1 << 0.01;
        for (double f : s.freq) s.z << 10.0 + 1.0 / cplx(0, 2 * M_PI * f * 1e-3);
        QCOMPARE(strayPoints(s).size(), 0);
    }
    // small arcs beside a much larger one
    void smallArcsBesideALargeOne() {
        auto near = [](const DrtDetail &d, double tau) {
            for (const DrtPeak &p : d.peaks)
                if (std::abs(std::log10(p.tau / tau)) < 0.3) return true;
            return false;
        };
        EisData a, b;
        const Circuit three("R0-p(R1,Q1)-p(R2,C2)-p(R3,C3)");
        for (int k = 0; k <= 90; ++k) {
            const double f = 1e6 * std::pow(10.0, -k / 10.0), w = 2 * M_PI * f;
            a.s.freq << f, a.s.z << 1.0 + 100.0 / cplx(1, w * 1e-3) + 20000.0 / cplx(1, w);
            b.s.freq << f, b.s.z << three.impedance(f, {15, 10, std::pow(1e-5, 0.85) / 10, 0.85, 200, 5e-5, 20000, 5e-4});
        }
        DrtInput ia, ib;
        ia.data = a, ib.data = b;
        DrtDetail da, db;
        distributionOfRelaxationTimes(ia, &da), distributionOfRelaxationTimes(ib, &db);
        QVERIFY(near(da, 1) && near(db, 10) && near(db, 1e-2));
        QVERIFY2(near(da, 1e-3), "small arc before a large one");
        for (cplx &z : a.s.z) z = 0;
        for (int k = 0; k < a.s.freq.size(); ++k) {   // the large one starts closer: -64° at the small arc's top
            const double w = 2 * M_PI * a.s.freq[k];
            a.s.z[k] = 1.0 + 100.0 / cplx(1, w * 1e-3) + 20000.0 / cplx(1, w * 0.4);
        }
        ia.data = a;
        distributionOfRelaxationTimes(ia, &da);
        QVERIFY2(near(da, 1e-3), "small arc close to a large one");
        QVERIFY2(near(db, 1e-5), "smaller of two small arcs");
    }
    // the lowest point a dropout, the next ones drifting: still the low-frequency end
    void driftBesideADropout() {
        EisData e;
        for (int k = 0; k <= 70; ++k) {
            const double f = 1e5 * std::pow(10.0, -k / 10.0), w = 2 * M_PI * f;
            const cplx z = 10.0 + 100.0 / cplx(1, w * 1e-3);
            e.s.freq << f, e.s.z << (k == 70 ? cplx(0, 0) : f < 0.3 ? z * (1 + 0.4 * std::pow(std::log10(0.3 / f), 1.5)) : z);
        }
        const KkResult kk = linKK(e.s);
        QVERIFY(kk.bad > 1);
        bool low = false;
        for (const Finding &f : checkSpectrum(e, kk)) low |= f.text.contains("low-frequency end");
        QVERIFY(low);
    }
    // one point beyond the limit does not switch off the search for stretches, and valid noisy spectra with many points pass
    void stretchBesideOnePoint() {
        const Circuit c("R0-p(R1,Q1)");
        int both = 0, bothOf = 0, failing = 0;
        for (int seed = 1; seed <= 100; ++seed) {
            std::mt19937 g(seed);
            echem::Normal N(0, 1);
            Spectrum s, valid;
            for (int k = 0; k <= 60; ++k) {
                const double f = 1e5 * std::pow(10.0, -k / 10.0);
                const cplx z = c.impedance(f, {10, 100, 1e-4, 0.9});
                s.freq << f, s.z << z * (1 + (k > 50 ? 0.04 : 0)) + std::abs(z) * 0.004 * cplx(N(g), N(g)) + (k == 8 ? 0.035 * std::abs(z) : 0.0);
            }
            for (int k = 0; k <= 96; ++k) {
                const double f = 1e5 * std::pow(10.0, -k / 16.0);
                const cplx z = c.impedance(f, {10, 100, 1e-4, 0.9});
                valid.freq << f, valid.z << z + std::abs(z) * 0.015 * cplx(N(g), N(g));
            }
            const KkResult r = linKK(s);
            int run = 0;
            for (bool x : r.inRun) run += x;
            if (r.bad > 0) ++bothOf, both += run > 0;
            failing += linKK(valid).bad > 0;
        }
        QVERIFY2(bothOf > 50 && both > bothOf / 4, qPrintable(QString("%1 of %2").arg(both).arg(bothOf)));
        QVERIFY2(failing <= 6, qPrintable(QString::number(failing)));
    }
    // the Kramers-Kronig limit follows the noise: a noisy valid spectrum passes, drift is found, a quiet one is judged at 2 %
    void kramersKronigLimitFollowsTheNoise() {
        const Circuit c("R0-p(R1,Q1)");
        for (double noise : {0.0, 0.001, 0.01, 0.03})
            for (double drift : {0.0, 0.3}) {
                int failing = 0;
                for (int seed = 1; seed <= 20; ++seed) {
                    std::mt19937 g(seed);
                    echem::Normal N(0, 1);
                    Spectrum s;
                    for (int k = 0; k <= 48; ++k) {
                        const double f = 1e5 * std::pow(10.0, -k / 8.0);
                        cplx z = c.impedance(f, {10, 100, 1e-4, 0.9});
                        z = cplx(z.real() * (1 + drift * std::pow(0.1 / f, 0.6)), z.imag());
                        s.freq << f, s.z << z + std::abs(z) * noise * cplx(N(g), N(g)) / std::sqrt(2.0);
                    }
                    const KkResult r = linKK(s);
                    QVERIFY(r.ok && r.limit >= KkResult::badLimit);
                    if (noise < 0.002) QCOMPARE(r.limit, KkResult::badLimit);
                    if (noise > 0.02) QVERIFY(r.limit > 0.05 && r.limit < 0.15);
                    failing += r.bad > 0;
                }
                const QString at = QString("noise %1 drift %2: %3 of 20").arg(noise).arg(drift).arg(failing);
                if (drift > 0) QVERIFY2(failing >= (noise > 0.02 ? 12 : 20), qPrintable(at));
                else QVERIFY2(failing <= 2, qPrintable(at));
            }
    }
    void circuitParsing() {
        const Circuit c(QStringLiteral("R0-p(R1,Q1)-Ws2"));
        const QVector<Parameter> p = c.parameters();
        QCOMPARE(p.size(), 6);
        QCOMPARE(p[0].name, QStringLiteral("R0"));
        QCOMPARE(p[3].name, QStringLiteral("n1"));
        QCOMPARE(p[4].name, QStringLiteral("Ws2_R"));
        QVERIFY_THROWS_EXCEPTION(CircuitError, Circuit(QStringLiteral("R0-p(R1")));
        QVERIFY_THROWS_EXCEPTION(CircuitError, Circuit(QStringLiteral("R0-X1")));
        QVERIFY_THROWS_EXCEPTION(CircuitError, Circuit(QStringLiteral("R1-R1")));
    }

    void impedanceValues() {
        const Circuit c(QStringLiteral("R0-p(R1,C1)"));
        const QVector<double> v{10, 100, 1e-6};
        QVERIFY(std::abs(c.impedance(1e-6, v) - cplx(110, 0)) < 1e-3);   // DC: R0 + R1
        QVERIFY(std::abs(c.impedance(1e9, v) - cplx(10, 0)) < 1e-3);     // high f: R0
        const double fPeak = 1 / (2 * 3.14159265358979323846 * 100 * 1e-6);                 // top of the arc: -Z'' = R1/2
        QVERIFY(std::abs(-c.impedance(fPeak, v).imag() - 50) < 1e-6);
    }

    void fitRecoversParameters() {
        const QVector<double> truth{12, 340, 2e-5, 0.85};
        const EisData e = synth(QStringLiteral("R0-p(R1,Q1)"), truth, 1e5, 0.1, 0.002);
        const Circuit c(QStringLiteral("R0-p(R1,Q1)"));
        QVector<Parameter> start = c.parameters();
        const QVector<double> g = initialGuess(c, e.s);
        for (int k = 0; k < start.size(); ++k) start[k].value = g[k];
        const FitResult r = fit(c, e.s, start);
        QVERIFY2(r.ok, qPrintable(r.message));
        for (int k = 0; k < 4; ++k) QVERIFY2(std::abs(r.params[k].value / truth[k] - 1) < 0.03, qPrintable(r.params[k].name));
        QVERIFY(r.meanError < 0.01);
        QVERIFY(r.params[1].error > 0);
        QVERIFY(!blocks(checkFit(c, r)));
    }

    // an exponent started at its bound (n = 1) must still find its value (the logistic's derivative vanishes there)
    void fitExponentFromBound() {
        const QVector<double> truth{5, 40, 1e-5, 0.9, 200, 1e-3, 0.8};
        const EisData e = synth(QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)"), truth, 1e5, 0.01, 0.001);
        const Circuit c(QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)"));
        QVector<Parameter> start = c.parameters();
        for (int k = 0; k < start.size(); ++k) start[k].value = truth[k];
        start[6].value = 1.0;   // n2 at its upper bound
        const FitResult r = fit(c, e.s, start);
        QVERIFY2(r.ok, qPrintable(r.message));
        QVERIFY2(std::abs(r.params[6].value - 0.8) < 0.02, qPrintable(QString::number(r.params[6].value)));
        QVERIFY(r.unique);   // the two arcs swapping labels is not another solution
    }

    // a resistance that runs off to ∞ during the fit must be brought back (from the usual starting values the second
    // arc's R2 ran to 1e304 here, chi2 0.02 instead of 0; found against Echem Analyst on a lab spectrum)
    // a resistor (the 2 kOhm dummy cell, 12-19) is chosen as R0, not a two-arc circuit with elements at their limits;
    // an arc still gets an arc
    void chooseResistorAndArc() {
        Spectrum s;
        for (int i = 0; i < 31; ++i) {
            const double f = 1e5 * std::pow(10.0, -i / 6.0);
            s.freq << f;
            s.z << cplx(2000.0 * (1 + 1e-4 * std::sin(i)), 0.05 * std::cos(3.0 * i));
        }
        const Choice a = chooseCircuit(s);
        QCOMPARE(a.circuit, QStringLiteral("R0"));
        QVERIFY(std::abs(a.fit.params[0].value - 2000) < 1);
        const Circuit c(QStringLiteral("R0-p(R1,Q1)"));
        Spectrum arc;
        for (int i = 0; i < 41; ++i) {
            const double f = 1e5 * std::pow(10.0, -i / 6.0);
            arc.freq << f;
            arc.z << c.impedance(f, {12, 40, 2e-5, 0.9});
        }
        QCOMPARE(chooseCircuit(arc).circuit, QStringLiteral("R0-p(R1,Q1)"));
    }
    void fitResistanceRunOff() {
        const QVector<double> truth{4.38, 137, 8.16e-5, 0.903, 1.44e5, 1.26e-5, 0.868};
        const Circuit c(QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)"));
        Spectrum s;
        for (int i = 0; i < 61; ++i) {
            const double f = 1e6 * std::pow(10.0, -i / 10.0);
            s.freq << f;
            s.z << c.impedance(f, truth);
        }
        QVector<Parameter> start = c.parameters();
        const QVector<double> g = initialGuess(c, s);
        for (int k = 0; k < start.size(); ++k) start[k].value = g[k];
        const FitResult r = fit(c, s, start);
        QVERIFY2(r.ok, qPrintable(r.message));
        QVector<Parameter> p = r.params;   // the two arcs in series may come out with their labels swapped: the same fit
        if (p[1].value > p[4].value)
            for (int k = 1; k < 4; ++k) std::swap(p[k].value, p[k + 3].value);
        for (int k = 0; k < truth.size(); ++k)
            QVERIFY2(std::abs(p[k].value / truth[k] - 1) < 1e-3, qPrintable(p[k].name + " " + QString::number(p[k].value)));
    }

    void shapes() {
        QCOMPARE(suggestCircuit(synth(QStringLiteral("R0-p(R1,Q1)"), {10, 100, 1e-5, 0.9}, 1e5, 0.1).s).circuit, QStringLiteral("R0-p(R1,Q1)"));
        QCOMPARE(suggestCircuit(synth(QStringLiteral("R0-Q1"), {10, 1e-5, 0.92}, 1e6, 1).s).circuit, QStringLiteral("R0-Q1"));
        QCOMPARE(suggestCircuit(synth(QStringLiteral("R0-p(R1,Q1)-W1"), {10, 100, 1e-6, 0.9, 50}, 1e6, 0.05).s).circuit,
                 QStringLiteral("R0-p(R1,Q1)-W1"));
        QCOMPARE(suggestCircuit(synth(QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)-W1"), {4, 18, 4e-6, 0.88, 65, 2e-4, 0.82, 30}, 1e5, 0.05).s).circuit,
                 QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)-W1"));
        QCOMPARE(suggestCircuit(synth(QStringLiteral("R0-p(R1,Q1)-Q2"), {5, 300, 1e-7, 0.9, 1e-5, 0.93}, 1e6, 0.1).s).circuit,
                 QStringLiteral("R0-p(R1,Q1)-Q2"));
    }

    void kramersKronig() {
        const EisData good = synth(QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)"), {5, 50, 1e-6, 0.9, 200, 1e-3, 0.8}, 1e5, 0.01, 0.001);
        const KkResult a = linKK(good.s);
        QVERIFY(a.ok);
        QCOMPARE(a.bad, 0);
        // drift: the low-frequency points grow by 30 % as if a film formed during the slow points
        EisData drift = good;
        // drift: the cell's resistance grows with time (the slow, low-frequency points come last)
        const int nd = int(drift.s.freq.size());
        for (int i = 0; i < nd; ++i) {
            const double t = double(i) / (nd - 1);
            drift.s.z[i] = cplx(drift.s.z[i].real() * (1 + 0.25 * t * t * t), drift.s.z[i].imag());
        }
        const KkResult b = linKK(drift.s);
        QVERIFY(b.bad > 0);
        // an exact RC circuit over seven decades (the simulator's test cell): its time constant falls between the
        // grid's at some M, which must not make it fail
        EisData rc;
        for (int k = 0; k < 71; ++k) {
            const double f = 1e6 * std::pow(1e-7, k / 70.0), w = 2 * M_PI * f;
            rc.s.freq << f;
            rc.s.z << 100.0 + 1.0 / (1.0 / 1000 + cplx(0, w * 1e-6));
        }
        QCOMPARE(linKK(rc.s).bad, 0);
        QVERIFY(has(checkSpectrum(drift, b), Finding::Warning, QStringLiteral("low-frequency end")));
    }

    void blockingIntercept() {
        // steel|electrolyte|steel: bulk resistance in series with the electrodes' CPE
        const EisData e = synth(QStringLiteral("R0-Q1"), {25, 1e-5, 0.92}, 1e6, 1);
        const Intercept x = readIntercept(e.s);
        QVERIFY(std::abs(x.r / 25 - 1) < 0.05);
        QVERIFY(!blocks(checkBlockingCell(e, x)));
        // with cable inductance the crossing is used
        const EisData l = synth(QStringLiteral("L0-R0-Q1"), {2e-7, 1.5, 1e-4, 0.92}, 1e6, 1);
        const Intercept y = readIntercept(l.s);
        QVERIFY(y.crossing);
        QVERIFY(std::abs(y.r / 1.5 - 1) < 0.05);
    }

    void strayCapacitanceAndTinyCurrent() {
        // 96 kΩ water-like sample with 20 pF in parallel, 5 mV: the high-frequency points are the cables'
        const EisData e = synth(QStringLiteral("p(R0,C0)-Q1"), {96e3, 20e-12, 1e-8, 0.9}, 1e5, 0.1);
        const Findings f = checkSpectrum(e, linKK(e.s));
        QVERIFY(has(f, Finding::Warning, QStringLiteral("cables' own impedance")));
        EisData tiny = synth(QStringLiteral("R0-Q1"), {1e9, 1e-12, 0.9}, 1e3, 0.1);
        QVERIFY(has(checkSpectrum(tiny, linKK(tiny.s)), Finding::Warning, QStringLiteral("below 10 pA")));
    }

    void kclAndConductivity() {
        QVERIFY(std::abs(kclConductivity(1.413e-3, 25) / 1.413e-3 - 1) < 1e-9);
        QVERIFY(std::abs(kclConductivity(12.856e-3, 18) / 12.856e-3 - 11.1667 / 12.856) < 1e-6);
        QVERIFY(std::abs(kclConductivity(12.88e-3, 18) / 12.88e-3 - 11.1667 / 12.856) < 1e-3);
        // no jump between the standards (review: 39.999 vs 40 mS/cm at 0 °C)
        QVERIFY(std::abs(kclConductivity(39.999e-3, 0) / kclConductivity(40.0e-3, 0) - 1) < 1e-4);
        QVERIFY(std::isnan(kclConductivity(1.413e-3, 60)));
        // a cell of 0.0254 cm over 2 cm² with 12.88 mS/cm at 25 °C: R = L / (σ A)
        const double K = 0.0254 / 2.0, R = K / 12.88e-3;
        const EisData std25 = synth(QStringLiteral("R0-Q1"), {R, 1e-5, 0.93}, 1e6, 1);
        const Result cal = cellConstant(std25, 12.88e-3, 25);
        QVERIFY(cal.reportable());
        QVERIFY(std::abs(cal.values[0].value / K - 1) < 0.03);
        const Result s = conductivity(std25, 0, 0, cal.values[0].value);
        QVERIFY(s.reportable());
        QVERIFY(std::abs(s.values[0].value / 12.88 - 1) < 0.03);
        QVERIFY(!conductivity(std25, 0, 2.0).reportable());   // thickness missing
    }

    void macMullinStack() {
        // 25 µm layers over 1.0 cm²; electrolyte 10 mS/cm; NM = 8 -> 2 Ω per layer, 0.3 Ω contacts
        const double L = 25e-4, A = 1.0, s0 = 10e-3, nm = 8, rl = nm * L / (s0 * A);
        MacMullinInput in;
        in.layerThicknessCm = L, in.areaCm2 = A, in.sigma0 = s0, in.sigma0TempC = 25, in.measuredTempC = 25;
        for (int n : {1, 2, 3, 4}) in.measurements << Layered{synth(QStringLiteral("R0-Q1"), {0.3 + n * rl, 1e-5, 0.93}, 1e6, 1), n};
        const Result r = macMullin(in);
        QVERIFY(r.reportable());
        QVERIFY(std::abs(r.values[0].value / nm - 1) < 0.03);
        // a wrong thickness (µm typed as cm) gives NM < 1: blocked
        in.layerThicknessCm = 25;
        const Result bad = macMullin(in);
        QVERIFY(!bad.reportable());
        QVERIFY(has(bad.findings, Finding::Stop, QStringLiteral("impossible")));
    }

    void bruceVincentSynthetic() {
        // Li|electrolyte|Li: Rb 20 Ω, Ri 80 Ω before, 90 Ω after; ΔV 10 mV; t+ = 0.40 -> Iss from the formula
        const double rb = 20, ri0 = 80, riss = 90, dV = 0.010, t = 0.40;
        const double i0 = dV / (rb + ri0);
        // t = Iss (dV - I0 Ri0) / (I0 (dV - Iss Riss))  ->  Iss = t I0 dV / (dV - I0 Ri0 + t I0 Riss)
        const double iss = t * i0 * dV / (dV - i0 * ri0 + t * i0 * riss);
        BruceVincentInput in;
        in.before = synth(QStringLiteral("R0-p(R1,Q1)-W1"), {rb, ri0, 5e-6, 0.9, 30}, 1e6, 0.1);
        in.after = synth(QStringLiteral("R0-p(R1,Q1)-W1"), {rb, riss, 5e-6, 0.9, 30}, 1e6, 0.1);
        Curve ca;
        for (int k = 0; k <= 400; ++k) {
            const double tt = k * 25.0;
            ca.t << tt;
            ca.v << dV;
            ca.i << iss + (i0 - iss) * std::exp(-tt / 600);
        }
        in.polarisation = ca;
        in.symmetricMetalCell = true;
        BruceVincentDetail d;
        const Result r = bruceVincent(in, &d);
        for (const Finding &f : r.findings) qDebug() << levelName(f.level) << f.text;
        QVERIFY(r.reportable());
        QVERIFY2(std::abs(r.values[0].value - t) < 0.03, qPrintable(QString::number(r.values[0].value)));
        // without confirming the cell type: blocked
        in.symmetricMetalCell = false;
        QVERIFY(!bruceVincent(in).reportable());
        // not at steady state (cut the run short): blocked
        in.symmetricMetalCell = true;
        Curve shortRun;
        for (int k = 0; k <= 40; ++k) shortRun.t << ca.t[k], shortRun.v << ca.v[k], shortRun.i << ca.i[k];
        in.polarisation = shortRun;
        QVERIFY(has(bruceVincent(in).findings, Finding::Stop, QStringLiteral("steady state")));
    }

    // a Bruce–Vincent set with known t+ = 0.40 (Rb 20, Ri 80 -> riss, ΔV 10 mV), for the review findings below
    static BruceVincentInput bvSet(double riss, double *issOut = nullptr) {
        const double rb = 20, ri0 = 80, dV = 0.010, t = 0.40, i0 = dV / (rb + ri0);
        const double iss = t * i0 * dV / (dV - i0 * ri0 + t * i0 * riss);
        if (issOut) *issOut = iss;
        BruceVincentInput in;
        in.before = synth(QStringLiteral("R0-p(R1,Q1)-W1"), {rb, ri0, 5e-6, 0.9, 30}, 1e6, 0.1);
        in.after = synth(QStringLiteral("R0-p(R1,Q1)-W1"), {rb, riss, 5e-6, 0.9, 30}, 1e6, 0.1);
        for (int k = 0; k <= 400; ++k) {
            const double tt = k * 25.0;
            in.polarisation.t << tt;
            in.polarisation.v << dV;
            in.polarisation.i << iss + (i0 - iss) * std::exp(-tt / 600);
        }
        in.symmetricMetalCell = true;
        return in;
    }
    static EisData duringSpectrum(double ri, double tpol, const QString &name) {
        EisData e = synth(QStringLiteral("R0-p(R1,Q1)-W1"), {20, ri, 5e-6, 0.9, 30}, 1e6, 0.1);
        if (std::isfinite(tpol)) e.meta.settings.insert(QStringLiteral("TPOL"), QString::number(tpol));
        e.meta.path = name;
        return e;
    }
    void bruceVincentOneDuringSpectrum() {
        // #6: one spectrum during the run is compared with the end, not taken as steady on its own; spectra are
        // ordered by their polarisation time, not by name
        BruceVincentInput in = bvSet(90);
        in.during << duringSpectrum(40, 6000, QStringLiteral("hold spectrum 1.DTA"));   // t+ ≈ 0.20 then
        BruceVincentDetail d;
        Result r = bruceVincent(in, &d);
        QVERIFY(has(r.findings, Finding::Warning, QStringLiteral("not steady")));
        QVERIFY(!has(r.findings, Finding::Note, QStringLiteral("Steady")));
        in.during.clear();
        in.during << duringSpectrum(90, 8000, QStringLiteral("hold spectrum 10.DTA")) << duringSpectrum(90, 4000, QStringLiteral("hold spectrum 2.DTA"));
        r = bruceVincent(in, &d);
        QCOMPARE(d.duringT.size(), 3);
        QVERIFY(d.duringT[0] < d.duringT[1] && d.duringT[1] < d.duringT[2]);
        QVERIFY(has(r.findings, Finding::Note, QStringLiteral("Steady")));
    }
    void bruceVincentUnusableDuringKeepsStop() {
        // #7: a 60 % interface change stays blocked unless checked spectra show t+ steady
        BruceVincentInput in = bvSet(130);
        QVERIFY(has(bruceVincent(in).findings, Finding::Stop, QStringLiteral("interface resistance changed")));
        in.during << duringSpectrum(130, kNaN, QStringLiteral("no time.DTA"));
        QVERIFY(has(bruceVincent(in).findings, Finding::Stop, QStringLiteral("interface resistance changed")));
        EisData aborted = duringSpectrum(130, 6000, QStringLiteral("aborted.DTA"));
        aborted.meta.aborted = true;
        in.during = {aborted};
        const Result r = bruceVincent(in);
        QVERIFY(has(r.findings, Finding::Stop, QStringLiteral("interface resistance changed")));
        QVERIFY(has(r.findings, Finding::Warning, QStringLiteral("left out")));
        QVERIFY(!r.reportable());
    }
    void bruceVincentAfterBias() {
        // #18: the spectrum after at another bias than the hold is blocked
        BruceVincentInput in = bvSet(90);
        in.polarisation.meta.settings.insert(QStringLiteral("VSTEP1"), QStringLiteral("0.01 T"));
        in.polarisation.meta.settings.insert(QStringLiteral("TSTEP1"), QStringLiteral("10000"));
        in.after.meta.settings.insert(QStringLiteral("VDC"), QStringLiteral("0.01 T"));
        QVERIFY(!has(bruceVincent(in).findings, Finding::Stop, QStringLiteral("spectrum after was taken at")));
        in.after.meta.settings.insert(QStringLiteral("VDC"), QStringLiteral("-0.01 T"));
        const Result r = bruceVincent(in);
        QVERIFY(has(r.findings, Finding::Stop, QStringLiteral("spectrum after was taken at")));
        QVERIFY(!r.reportable());
    }
    void bruceVincentReferenceSign() {
        // #19: -10 mV against the reference with the open circuit at +20 mV is 30 mV across the cell
        BruceVincentInput in = bvSet(90);
        for (double &v : in.polarisation.v) v = -0.010;
        in.polarisation.meta.settings.insert(QStringLiteral("VSTEP1"), QStringLiteral("-0.01 F"));
        in.polarisation.meta.settings.insert(QStringLiteral("TSTEP1"), QStringLiteral("10000"));
        in.before.meta.settings.insert(QStringLiteral("EOC"), QStringLiteral("0.02"));
        const Result r = bruceVincent(in);
        QVERIFY(has(r.findings, Finding::Stop, QStringLiteral("the cell saw about 30 mV")));
    }

    void stabilityWindowSweep() {
        Curve c;
        for (int k = 0; k <= 300; ++k) {   // 3.0 -> 6.0 V at 1 mV/s; exponential breakdown near 4.6 V
            const double v = 3.0 + k * 0.01;
            c.t << k * 10.0;
            c.v << v;
            c.i << 1e-7 + 1e-6 * std::exp((v - 4.6) / 0.05);
        }
        WindowInput in;
        in.sweep = c;
        in.areaCm2 = 1.0;
        const Result r = stabilityWindow(in);
        QVERIFY(r.reportable());
        QVERIFY(std::abs(r.values[0].value - 4.72) < 0.03);
        // at 10 mV/s: warned
        for (double &t : in.sweep.t) t /= 10;
        QVERIFY(has(stabilityWindow(in).findings, Finding::Warning, QStringLiteral("Scan rate")));
    }

    void resistorChecks() {
        Curve c;
        for (int k = 0; k <= 200; ++k) {   // -1..1 V across 1 kΩ that reads 0.5 % high on range 7
            const double v = -1 + k * 0.01;
            const int range = std::abs(v) < 0.1 ? 6 : 7;
            c.t << k, c.v << v, c.range << range, c.over << QStringLiteral("...........");
            c.i << v / (range == 7 ? 1005.0 : 1000.0);
        }
        QVector<RangeCheck> rc;
        const Result r = resistorCheckDc(c, 1000, 0.002, &rc);
        QVERIFY(has(r.findings, Finding::Warning, QStringLiteral("Current range 7")));
        bool six = false;
        for (const RangeCheck &x : rc)
            if (x.range == 6) six = x.pass;
        QVERIFY(six);
        const EisData e = synth(QStringLiteral("p(R0,C0)"), {1000, 20e-12}, 1e6, 1);
        const Result ac = resistorCheckAc(e, 1000, 0.01);
        QVERIFY(ac.values[0].value > 5e4 && ac.values[0].value < 2e5);   // 1 % at about 1/(2π·1k·20p)/7
    }

    void dummyCellCheck() {
        // the AC dummy cell: 200 Ω + 3 kΩ‖860 nF passes against its own values, fails when C1 is 10 % off
        const EisData e = synth(QStringLiteral("R0-p(R1,C1)"), {201, 2990, 865e-9}, 1e5, 1);
        const Result ok = dummyCellCheckAc(e, 200, 3000, 860e-9, 0.01, 0.05);
        QVERIFY(has(ok.findings, Finding::Note, QStringLiteral("Pass")));
        const Result bad = dummyCellCheckAc(e, 200, 3000, 960e-9, 0.01, 0.05);
        QVERIFY(has(bad.findings, Finding::Warning, QStringLiteral("C1")));
    }

    void bulkArc() {
        // leads 5 Ω, a bulk arc of 95 Ω (polymer: R ∥ geometric capacitance), then the blocking line
        const EisData e = synth(QStringLiteral("R0-p(R1,C1)-Q1"), {5, 95, 1e-8, 1e-6, 0.9}, 1e7, 0.1);
        const Intercept liquid = readIntercept(e.s);
        QVERIFY(liquid.arc);
        QVERIFY(std::abs(liquid.r - 5) < 1);
        QVERIFY(has(checkBlockingCell(e, liquid), Finding::Warning, QStringLiteral("An arc of")));
        const Intercept polymer = readIntercept(e.s, true);
        QVERIFY(std::abs(polymer.r - 100) < 5);
        // the same arc, but the spectrum stops inside it: no blocking line, not reportable
        const EisData open = synth(QStringLiteral("R0-p(R1,C1)-Q1"), {5, 95, 1e-7, 1e-4, 0.9}, 1e6, 8e3);
        const Intercept x = readIntercept(open.s, true);
        QVERIFY(x.arcOpen);
        QVERIFY(blocks(checkBlockingCell(open, x)));
    }

    void windowFirstSweepAndBounds() {
        Curve c;   // a CV: 3 -> 4.5 V and back, never reaching the threshold
        for (int k = 0; k <= 300; ++k) {
            const double v = k <= 150 ? 3.0 + k * 0.01 : 4.5 - (k - 150) * 0.01;
            c.t << k * 10.0, c.v << v, c.i << 1e-8;
        }
        WindowInput in;
        in.sweep = c;
        in.areaCm2 = 1;
        Result r = stabilityWindow(in);
        QVERIFY(r.values[0].name.startsWith(QStringLiteral("Stable up to")));
        QVERIFY(std::abs(r.values[0].value - 4.5) < 0.02);
        QVERIFY(has(r.findings, Finding::Note, QStringLiteral("only the first sweep")));
        for (double &v : in.sweep.v) v = 6 - v;   // cathodic
        for (double &i : in.sweep.i) i = -i;
        r = stabilityWindow(in);
        QVERIFY(r.values[0].name.startsWith(QStringLiteral("Stable down to")));
        // a crossing in the last three points is found (loop bound)
        Curve d;
        for (int k = 0; k < 20; ++k) d.t << k, d.v << 3 + k * 0.1, d.i << (k >= 17 ? 1e-3 : 1e-9);
        in.sweep = d;
        r = stabilityWindow(in);
        QVERIFY(std::abs(r.values[0].value - 4.7) < 1e-9);
    }

    void csvUnits() {
        QTemporaryDir dir;
        const QString p = dir.filePath(QStringLiteral("z.csv"));
        QFile f(p);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("Freq (Hz),Z' (Ohm.cm2),-Z'' (Ohm.cm2)\n1000,1,1\n100,2,2\n10,3,3\n");
        f.close();
        bool refused = false;
        try {
            loadImpedance(p);
        } catch (const LoadError &e) {
            refused = e.message().contains(QStringLiteral("per area"));
        }
        QVERIFY(refused);
        // a text column (time stamp) does not stop the rows being read; "mV vs. Ref." is mV
        const QString q = dir.filePath(QStringLiteral("ca.csv"));
        QFile g(q);
        QVERIFY(g.open(QIODevice::WriteOnly));
        g.write("Stamp,Time (s),E (mV vs. Ref.),I (mA)\n12:00:00,0,10,0.5\n12:00:01,1,10,0.4\n");
        g.close();
        const Curve c = loadCurve(q);
        QCOMPARE(c.t.size(), 2);
        QCOMPARE(c.v[0], 0.01);
    }

    void cyclicVoltammetry() {
        // i = Cdl·v + A·√v·shape: a diffusion peak at 0.55 V (anodic) and 0.45 V (cathodic) over a charging current
        const double cdl = 2e-4, n = 1, area = 1, conc = 1e-3, D = 1e-5, T = 298.15, F = 96485.33212, Rg = 8.314462618;
        const double A = 0.4463 * n * F * area * conc * 1e-3 * std::sqrt(n * F * D / (Rg * T));
        auto shape = [](double x) { return x < 0 ? std::exp(-x * x / 9e-4) : 0.6 + 0.4 * std::exp(-x * x / 9e-4); };
        CvInput in;
        for (double v : {0.001, 0.002, 0.005, 0.01, 0.02}) {
            Curve c;
            c.scanRate = v;
            double t = 0;
            for (int cyc = 0; cyc < 3; ++cyc)
                for (int k = 0; k < 400; ++k) {
                    const bool up = k < 200;
                    const double e = up ? k * 0.005 : 1 - (k - 200) * 0.005;
                    const double i = up ? cdl * v + A * std::sqrt(v) * shape(e - 0.55) : -cdl * v - A * std::sqrt(v) * shape(0.45 - e);
                    c.t << t, c.v << e, c.i << i;
                    t += 0.005 / v;
                }
            c.meta.path = QStringLiteral("cv%1.csv").arg(v * 1e3);
            in.curves << c;
        }
        in.areaCm2 = area;
        in.electrons = 1;
        in.concMolL = conc;
        CvDetail d;
        Result r = echem::cyclicVoltammetry(in, &d);
        QVERIFY2(r.reportable(), qPrintable(r.findings.isEmpty() ? QString() : r.findings.first().text));
        QVERIFY(std::abs(d.bA - 0.5) < 0.02);
        QVERIFY(std::abs(d.bC - 0.5) < 0.02);
        QVERIFY(std::abs(d.curves[0].anodic.ep - 0.55) < 0.006);
        QVERIFY(std::abs(d.curves[0].cathodic.ep - 0.45) < 0.006);
        QVERIFY(std::abs(d.curves[0].anodic.ip / (A * std::sqrt(0.001)) - 1) < 0.02);
        QVERIFY(std::abs(d.dA / D - 1) < 0.05);
        QCOMPARE(d.curves[0].cycles, 3);
        // capacitive share: Cdl·v against the total, more of it at the faster scan
        QVERIFY(d.capShare[0] > 0 && d.capShare[0] < d.capShare[4]);
        // an overloaded peak: one of several rates is left out with a warning; a single file is not reportable
        Curve &c = in.curves[0];
        c.over = QStringList(c.i.size(), QStringLiteral("..........."));
        const int kp = 800 + 110;   // third cycle, at 0.55 V
        c.over[kp] = QStringLiteral("....I......");
        CvDetail d2;
        const Result r2 = echem::cyclicVoltammetry(in, &d2);
        QVERIFY(r2.reportable());
        QVERIFY(has(r2.findings, Finding::Warning, QStringLiteral("left out")));
        QVERIFY(!d2.curves[0].anodic.found);
        QVERIFY(std::abs(d2.bA - 0.5) < 0.02);   // from the other rates
        CvInput one;
        one.curves = {c};
        QVERIFY(!echem::cyclicVoltammetry(one).reportable());
        // capacitor only: b near 1, no peaks, the capacitive share is the result
        CvInput cap;
        for (double v : {0.01, 0.02, 0.05, 0.1}) {
            Curve k;
            k.scanRate = v;
            double t = 0;
            for (int cyc = 0; cyc < 2; ++cyc)
                for (int j = 0; j < 200; ++j) {
                    const bool up = j < 100;
                    k.t << t, k.v << (up ? j * 0.01 : 1 - (j - 100) * 0.01), k.i << (up ? 1 : -1) * cdl * v;
                    t += 0.01 / v;
                }
            cap.curves << k;
        }
        r = echem::cyclicVoltammetry(cap, &d);
        QVERIFY(r.reportable());
        QVERIFY(std::abs(d.capShare[0] - 1) < 0.02);   // the turning point itself is one of 100 points
    }

    void csvLoading() {
        QTemporaryDir dir;
        const QString p = dir.filePath(QStringLiteral("z.csv"));
        QFile f(p);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("f/Hz;Re(Z)/Ohm;-Im(Z)/Ohm\n1000;10,5;2,25\n100;12;5\n10;20;9\n1;40;30\n0,1;80;70\n0,01;120;140\n");
        f.close();
        QCOMPARE(kindOf(p), Kind::Impedance);
        const EisData e = loadImpedance(p);
        QCOMPARE(e.s.freq.size(), 6);
        QCOMPARE(e.s.z[0], cplx(10.5, -2.25));
        QCOMPARE(e.s.freq[4], 0.1);
        const QString q = dir.filePath(QStringLiteral("ca.csv"));
        QFile g(q);
        QVERIFY(g.open(QIODevice::WriteOnly));
        g.write("Time (s),E (V),I (mA)\n0,0.01,0.5\n1,0.01,0.4\n");
        g.close();
        QCOMPARE(kindOf(q), Kind::Curve);
        const Curve c = loadCurve(q);
        QCOMPARE(c.i[1], 0.4e-3);
    }

    void simulatorCvRates() {
        // the built-in CV run: the simulator's redox couple through five scan rates in one file, read back, split by
        // rate and analysed: b near 0.5 and D near the model's 2.4e-5 cm²/s
        const Sequence seq = defaultSequence(PageCv);
        QCOMPARE(seq.simCell, SimInstrument::RedoxCell);
        const Step st = seq.steps.last().step;
        QCOMPARE(sweepRates(st).size(), 5);
        SimInstrument sim(SimInstrument::RedoxCell, 1e12);
        std::atomic_bool stop{false};
        QString err;
        QVector<Point> pts;
        RateRun rr;
        QVERIFY2(runSweepRates(sim, st, sim.ocpNow(), [&](const Point &) {}, stop, &rr, &err), qPrintable(err));
        pts = rr.pts;
        QCOMPARE(rr.done.size(), 5);
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("cv.DTA"));
        QVERIFY(writeDta(path, st, pts, QStringLiteral("cv"), sim.ocpNow(), QString(), sim.name(), &err));
        const QVector<Curve> parts = splitByRate(loadCurve(path));
        QCOMPARE(parts.size(), 5);
        for (int k = 0; k < 5; ++k) {
            QVERIFY(std::abs(parts[k].scanRate / sweepRates(st)[k] - 1) < 0.02);
            QCOMPARE(*std::max_element(parts[k].cycle.begin(), parts[k].cycle.end()), st.cycles);
        }
        CvInput in;
        in.curves = parts;
        in.areaCm2 = st.areaCm2;
        in.electrons = 1;
        in.concMolL = 1e-3;
        CvDetail d;
        const Result r = echem::cyclicVoltammetry(in, &d);
        for (const Finding &f : r.findings) qDebug() << f.text;
        QVERIFY(r.reportable());
        QVERIFY2(std::abs(d.bA - 0.5) < 0.05, qPrintable(QString::number(d.bA)));
        QVERIFY2(std::abs(d.dA / 2.4e-5 - 1) < 0.2, qPrintable(QString::number(d.dA)));
        const double sep = d.curves[0].anodic.ep - d.curves[0].cathodic.ep;
        QVERIFY2(sep > 0.050 && sep < 0.075, qPrintable(QString::number(sep)));
        // a file with one rate stays whole
        QCOMPARE(splitByRate(parts[0]).size(), 1);
    }
    void cvSplitRates() {
        // vendor-like data without a cycle column: 10 then 20 mV/s, each from 0.2 V (a jump back to the start between
        // rates), 2 cycles 0.2 -> 0.8 -> 0 -> 0.8 ...; then 100 and 105 mV/s kept apart; an LSV never split
        auto tri = [](Curve *c, double rate, double vInit, int cycles, double *t) {
            QVector<double> vs{vInit, 0.8};
            for (int k = 0; k < cycles; ++k) vs << 0.0 << (k + 1 < cycles ? 0.8 : 0.0);
            for (int g = 0; g + 1 < vs.size(); ++g) {
                const int n = int(std::round(std::abs(vs[g + 1] - vs[g]) / 0.002));
                for (int k = (g == 0 ? 0 : 1); k <= n; ++k) {
                    c->v << vs[g] + (vs[g + 1] - vs[g]) * k / n;
                    c->t << *t;
                    c->i << 1e-6 * std::sin(c->v.last() * 7);
                    *t += 0.002 / rate;
                }
            }
        };
        Curve c;
        double t = 0;
        tri(&c, 0.010, 0.2, 2, &t);
        tri(&c, 0.020, 0.2, 2, &t);
        QVector<Curve> parts = splitByRate(c);
        QCOMPARE(parts.size(), 2);
        QVERIFY(std::abs(parts[0].scanRate - 0.010) < 1e-4);
        QVERIFY(std::abs(parts[1].scanRate - 0.020) < 1e-4);
        Curve d;
        t = 0;
        tri(&d, 0.100, 0.0, 2, &t);
        tri(&d, 0.105, 0.0, 2, &t);
        QCOMPARE(splitByRate(d).size(), 2);
        Curve l = c;
        l.meta.experiment = QStringLiteral("LSV");
        QCOMPARE(splitByRate(l).size(), 1);
    }
    void cvRatesOverload() {
        // an instrument whose current overloads from 50 mV/s: 50 mV/s stops at the overload and is kept apart, 100 and
        // 200 are skipped, the slower 5 mV/s after them still runs (a short range flag does not count)
        struct Fake : Instrument {
            QString name() const override { return QStringLiteral("fake"); }
            bool simulated() const override { return true; }
            bool run(const Step &s, double, const std::function<void(const Point &)> &on, const std::atomic_bool &stop, QString *) override {
                for (int k = 0; k < 100 && !stop; ++k) {
                    Point p;
                    p.t = k;
                    p.v = k * 0.01;
                    p.i = s.rate;
                    p.cycle = 1 + k / 50;
                    p.overload = (s.rate >= 0.05 && k >= 40) || k == 10;   // k == 10: one flag while switching range
                    on(p);
                }
                return !stop;
            }
        } fake;
        Step st;
        st.kind = Technique::Sweep;
        st.rates = {0.01, 0.02, 0.05, 0.1, 0.2, 0.005};
        st.vStep = 0.002;
        std::atomic_bool stop{false};
        RateRun rr;
        QString err;
        QVERIFY(runSweepRates(fake, st, 0, [](const Point &) {}, stop, &rr, &err));
        QCOMPARE(rr.done, (QVector<double>{0.01, 0.02, 0.005}));
        QCOMPARE(rr.skipped, (QVector<double>{0.1, 0.2}));
        QCOMPARE(rr.overloads.size(), 1);
        QCOMPARE(rr.overloads[0].rate, 0.05);
        QCOMPARE(rr.overloads[0].pts.size(), 43);   // up to the third overloaded point
        QCOMPARE(rr.pts.size(), 300);
        QCOMPARE(rr.pts.last().cycle, 6);  // cycles run on across rates
        QVERIFY(rr.pts[100].t > rr.pts[99].t);
    }
    // ---- CV on Gamry-like files: bugs found by the independent check of 2026-12-17
    void cvRenamedGamryFile() {
        // users rename Gamry files ("NAME.DTA 0.5 mV"): read by content, not taken for CSV
        QTemporaryDir dir;
        GamryCv g;
        g.i = [](double e, bool up, int) { return up ? 5e-6 + 5e-5 * peakShape(e - 0.53) : -5e-6 - 5e-5 * peakShape(0.47 - e); };
        const QString p = g.write(dir.filePath(QStringLiteral("NANiGCO2.DTA 0.5 mv 1.5 to 4V")));
        QVERIFY(!p.isEmpty());
        QCOMPARE(kindOf(p), Kind::Curve);
        const Curve c = loadCurve(p);
        QVERIFY(c.meta.gamry);
        QVERIFY(c.autoRange);
        QVERIFY(!(c.maxCurrent > 0));   // autoranging: "max current" limits nothing
        QVERIFY(c.cycle.size() == c.v.size());
    }
    void cvAutorangeNoFalseLimit() {
        // max current 0.01 mA, peaks of 55 µA: with autoranging no "current limit"; the range switches carry Gamry's
        // overload flags, which are transients, not an overloaded peak
        QTemporaryDir dir;
        GamryCv g;
        g.i = [](double e, bool up, int) { return up ? 5e-6 + 5e-5 * peakShape(e - 0.53) : -5e-6 - 5e-5 * peakShape(0.47 - e); };
        Curve c = loadCurve(g.write(dir.filePath(QStringLiteral("auto.DTA"))));
        QVERIFY(c.overloaded() > 0);
        CvInput in;
        in.curves = {c};
        CvDetail d;
        Result r = echem::cyclicVoltammetry(in, &d);
        QVERIFY2(r.reportable(), qPrintable(r.findings.isEmpty() ? QString() : r.findings.first().text));
        QVERIFY(!has(r.findings, Finding::Stop, QStringLiteral("current limit")));
        QVERIFY(std::abs(d.curves[0].anodic.ep - 0.53) < 0.006);
        QVERIFY(std::abs(d.curves[0].cathodic.ep - 0.47) < 0.006);
        // a range switch right at the peak: its one flagged point is left out, the peak stands
        int kp = -1;
        for (int k = d.curves[0].sweeps.last().first; k <= d.curves[0].sweeps.last().last; ++k)
            if (d.curves[0].sweeps.last().anodic && std::abs(c.v[k] - 0.53) < 0.0011) kp = k;
        QVERIFY(kp > 0);
        Curve sw = c;
        sw.range[kp] = sw.range[kp - 1] + 1;
        sw.over[kp] = QStringLiteral("....ih..i..");
        sw.i[kp] = 1e-5;   // the clipped reading while switching
        in.curves = {sw};
        r = echem::cyclicVoltammetry(in, &d);
        QVERIFY(r.reportable());
        QVERIFY(!d.curves[0].anodic.overloaded);
        QVERIFY(std::abs(d.curves[0].anodic.ep - 0.53) < 0.006);
        // a flag on a steady range at the peak: overloaded, not reportable
        Curve st = c;
        st.over[kp] = QStringLiteral("....i......");
        in.curves = {st};
        r = echem::cyclicVoltammetry(in, &d);
        QVERIFY(!r.reportable());
        QVERIFY(has(r.findings, Finding::Stop, QStringLiteral("overloaded")));
        // the same file on a fixed range with max current 0.01 mA: the peaks are beyond it
        g.autoRange = false;
        const Curve fx = loadCurve(g.write(dir.filePath(QStringLiteral("fixed.DTA"))));
        QVERIFY(std::abs(fx.maxCurrent - 1e-5) < 1e-12);
        in.curves = {fx};
        r = echem::cyclicVoltammetry(in, &d);
        QVERIFY(has(r.findings, Finding::Stop, QStringLiteral("current limit")));
    }
    void cvGamryCycles() {
        // cycles as the file numbers them (CURVE2, CURVE3 full; CURVE1 from VINIT, CURVE4 the return to VINIT); the
        // truncated return sweep (here with a much larger peak) is never used
        QTemporaryDir dir;
        GamryCv g;
        g.i = [](double e, bool up, int curve) {
            const double big = curve == 4 ? 2.0 : 1.0;
            return up ? 5e-6 + 5e-5 * peakShape(e - 0.53) : -5e-6 - big * 5e-5 * peakShape(0.47 - e);
        };
        CvInput in;
        in.curves = {loadCurve(g.write(dir.filePath(QStringLiteral("cycles.DTA"))))};
        CvDetail d;
        const Result r = echem::cyclicVoltammetry(in, &d);
        QVERIFY(r.reportable());
        QCOMPARE(d.curves[0].cycles, 2);
        QCOMPARE(d.curves[0].cycle, 3);
        QVERIFY(std::abs(d.curves[0].cathodic.iRaw + 5.5e-5) < 2e-6);   // not the 105 µA of CURVE4
        QVERIFY(has(r.findings, Finding::Note, QStringLiteral("Cycle 3 used")));
    }
    void cvShoulderBaseline() {
        // the cathodic sweep starts in a steep decaying anodic tail (battery CVs): the peak must be found, over a
        // baseline below the curve, and no "No peak" note
        QTemporaryDir dir;
        GamryCv g;
        g.i = [](double e, bool up, int) {
            if (up) return 5e-6 + 4e-5 * peakShape(e - 0.65);
            return 3e-4 * std::exp(-(1.0 - e) / 0.06) - 5e-6 - 4e-5 * peakShape(0.6 - e);
        };
        CvInput in;
        in.curves = {loadCurve(g.write(dir.filePath(QStringLiteral("tail.DTA"))))};
        CvDetail d;
        const Result r = echem::cyclicVoltammetry(in, &d);
        const CvPeak &pc = d.curves[0].cathodic;
        QVERIFY(pc.found);
        QVERIFY2(std::abs(pc.ep - 0.6) < 0.01, qPrintable(QString::number(pc.ep)));
        QVERIFY(pc.ip > 0 && pc.ip < 6e-5);
        QVERIFY(!has(r.findings, Finding::Note, QStringLiteral("No peak")));
    }
    void cvMultiCouple() {
        // two couples, A at 0.30 V (small) and B at 0.70 V (large): paired by potential, each reported
        QTemporaryDir dir;
        GamryCv g;
        auto make = [](double a1, double a2) {   // a1, a2: anodic heights of A and B; cathodic heights swapped if crossed
            return [a1, a2](double e, bool up, int) {
                if (up) return 3e-6 + a1 * peakShape(e - 0.33) + a2 * peakShape(e - 0.74);
                return -3e-6 - (a1 == a2 ? a1 : 2e-5) * peakShape(0.27 - e) - (a1 > a2 ? 6e-5 : a2) * peakShape(0.66 - e);
            };
        };
        g.i = make(2e-5, 6e-5);
        CvInput in;
        in.curves = {loadCurve(g.write(dir.filePath(QStringLiteral("two.DTA"))))};
        CvDetail d;
        Result r = echem::cyclicVoltammetry(in, &d);
        QVERIFY(r.reportable());
        const CvCurveDetail &cd = d.curves[0];
        QCOMPARE(cd.couples.size(), 2);
        QVERIFY(std::abs(cd.anodic.ep - 0.74) < 0.006);
        QVERIFY(std::abs(cd.cathodic.ep - 0.66) < 0.006);
        for (const CvCouple &k : cd.couples) QVERIFY(cd.peaksA[k.a].ep > cd.peaksC[k.c].ep);
        const Quantity *s1 = value(r, QStringLiteral("Couple 1: peak separation")), *s2 = value(r, QStringLiteral("Couple 2: peak separation"));
        QVERIFY(s1 && s2);
        QVERIFY2(std::abs(s1->value - 80) < 6, qPrintable(QString::number(s1->value)));
        QVERIFY2(std::abs(s2->value - 60) < 6, qPrintable(QString::number(s2->value)));
        QVERIFY(has(r.findings, Finding::Note, QStringLiteral("Several peaks")));
        // crossed: the largest anodic peak (A, 0.33 V) lies below the largest cathodic (B, 0.66 V): warned, never a
        // negative separation, the couples still paired by potential
        g.i = make(6e-5, 2e-5);
        in.curves = {loadCurve(g.write(dir.filePath(QStringLiteral("crossed.DTA"))))};
        r = echem::cyclicVoltammetry(in, &d);
        QVERIFY(has(r.findings, Finding::Warning, QStringLiteral("lies below the largest cathodic")));
        QVERIFY(!value(r, QStringLiteral("Peak separation")));
        for (const Quantity &q : r.values)
            if (q.name.contains(QStringLiteral("separation"))) QVERIFY2(q.value > 0, qPrintable(q.name));
        QCOMPARE(d.curves[0].couples.size(), 2);
    }
    void cvWeakBump() {
        // a bump of 1 % of the sweep's current range on a sloping background is not a peak
        QTemporaryDir dir;
        GamryCv g;
        g.i = [](double e, bool up, int) {
            const double bg = 1e-4 * (e - 0.5);
            return up ? 2e-6 + bg + 1e-6 * std::exp(-std::pow((e - 0.5) / 0.02, 2)) : -2e-6 + bg;
        };
        CvInput in;
        in.curves = {loadCurve(g.write(dir.filePath(QStringLiteral("bump.DTA"))))};
        CvDetail d;
        const Result r = echem::cyclicVoltammetry(in, &d);
        QVERIFY(!d.curves[0].anodic.found);
        QVERIFY(d.curves[0].peaksA.isEmpty());
        QVERIFY(has(r.findings, Finding::Note, QStringLiteral("No peak")));
    }
    void simulatorBruceVincent() { bruceVincentRun(true); }
    void simulatorBruceVincentUnconditioned() { bruceVincentRun(false); }

private:
    void bruceVincentRun(bool condition) {
        // the simulator's sodium cell through a whole Bruce–Vincent sequence, saved as .DTA, read back and analysed:
        // conditioned, t+ must come out as the model's; unconditioned, the growing interface must stop the result
        QTemporaryDir dir;
        SimInstrument sim(SimInstrument::SodiumCell, 1e9);
        std::atomic_bool stop{false};
        QString err;
        auto runTo = [&](const Step &s, double ocp, const QString &name) {
            QVector<Point> pts;
            QVERIFY2(sim.run(s, ocp, [&](const Point &p) { pts << p; }, stop, &err), qPrintable(err));
            QVERIFY(writeDta(dir.filePath(name), s, pts, name, ocp, QStringLiteral("cell: Na|Na"), sim.name(), &err));
        };
        Step rest;
        rest.kind = Technique::Ocp;
        rest.duration = 4 * 3600;
        rest.interval = 10;
        rest.settleMvPerMin = 0.05;
        runTo(rest, 0, QStringLiteral("rest.DTA"));
        const double ocp = sim.ocpNow();
        if (condition) {
            Step cond;
            cond.kind = Technique::Current;
            cond.value = 50e-6;
            cond.reverseS = 900;
            cond.cycles = 8;
            cond.interval = 5;
            runTo(cond, ocp, QStringLiteral("conditioning.DTA"));
        }
        Step eis;
        eis.kind = Technique::Eis;
        eis.fStart = 1e6;
        eis.fEnd = 0.1;
        runTo(eis, ocp, QStringLiteral("before.DTA"));
        Step hold;
        hold.kind = Technique::Hold;
        hold.value = 0.010;
        hold.duration = 4 * 3600;
        hold.interval = 10;
        runTo(hold, ocp, QStringLiteral("ca.DTA"));
        eis.vdc = 0.010;
        runTo(eis, ocp, QStringLiteral("after.DTA"));
        BruceVincentInput in;
        in.before = loadImpedance(dir.filePath(QStringLiteral("before.DTA")));
        in.after = loadImpedance(dir.filePath(QStringLiteral("after.DTA")));
        in.polarisation = loadCurve(dir.filePath(QStringLiteral("ca.DTA")));
        in.symmetricMetalCell = true;
        QCOMPARE(in.before.s.freq.size(), 71);
        QCOMPARE(in.polarisation.t.size(), 1441);
        BruceVincentDetail d;
        const Result r = bruceVincent(in, &d);
        for (const Finding &f : r.findings) qDebug() << levelName(f.level) << f.text;
        if (!condition) {
            QVERIFY(!r.reportable());
            return;
        }
        QVERIFY(r.reportable());
        // the fitted R‖Q takes up part of the model's diffusion (Warburg) arc, so Ri comes out a little high and t+
        // about 0.03 above the model's; the formula itself is exact for this model
        QVERIFY2(std::abs(r.values[0].value - sim.tPlus()) < 0.045, qPrintable(QString::number(r.values[0].value)));
    }
};

QTEST_GUILESS_MAIN(TestEis)
#include "test_eis.moc"
