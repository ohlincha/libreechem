// Impedance on calculated spectra that used to mislead the fit, the Kramers-Kronig check or the DRT: a single wrong
// point, |Z| over decades, a peak beside a tail, repeated frequencies, an inductive loop, a limited range.
#include "core/checks.h"
#include "core/drt.h"
#include "core/eis.h"

#include <QtTest>
#include <cmath>
#include <random>

using namespace echem;

namespace {
Spectrum calculated(const char *circuit, const QVector<double> &v, double fmax, double fmin, int perDecade, double noise = 0) {
    const Circuit c{QString::fromLatin1(circuit)};
    const int n = int(std::round(std::log10(fmax / fmin) * perDecade)) + 1;
    std::mt19937 rng(1);
    std::normal_distribution<double> g(0, 1);
    Spectrum s;
    for (int i = 0; i < n; ++i) {
        const double f = fmax * std::pow(fmin / fmax, double(i) / (n - 1));
        const cplx z = c.impedance(f, v);
        s.freq << f;
        s.z << z + std::abs(z) * noise * cplx(g(rng), g(rng));
    }
    return s;
}
FitResult fitted(const char *circuit, const Spectrum &s, double fmin = 0, double fmax = 0) {
    const Circuit c{QString::fromLatin1(circuit)};
    QVector<Parameter> p = c.parameters();
    const QVector<double> g = initialGuess(c, s);
    for (int i = 0; i < p.size(); ++i) p[i].value = g[i];
    return fit(c, s, p, fmin, fmax);
}
bool near(double a, double b, double rel) { return std::abs(a - b) <= rel * std::abs(b); }
bool names(const Findings &f, const QString &t) {
    for (const Finding &x : f)
        if (x.text.contains(t)) return true;
    return false;
}
}  // namespace

class TestImpedance : public QObject {
    Q_OBJECT
private slots:
    void oneWrongPoint_data() {
        QTest::addColumn<double>("re");
        QTest::newRow("small") << 0.01;
        QTest::newRow("zero") << 0.0;
        QTest::newRow("large") << 1e6;
        QTest::newRow("a fifth off") << 60.0;
    }
    void oneWrongPoint() {
        QFETCH(double, re);
        const Spectrum clean = calculated("R0-p(R1,C1)", {10, 100, 1e-5}, 1e5, 0.1, 8, 0.002);
        EisData e;
        e.s = clean;
        e.s.z[24] = cplx(re, 0);   // 100 Hz
        QVERIFY(strayPoints(clean).isEmpty());
        const FitResult a = fitted("R0-p(R1,C1)", clean), b = fitted("R0-p(R1,C1)", e.s);
        QVERIFY(b.ok);
        for (int i = 0; i < 3; ++i) QVERIFY2(near(b.params[i].value, a.params[i].value, 0.002), qPrintable(QString::number(b.params[i].value)));
        const KkResult kk = linKK(e.s);
        QVERIFY(kk.ok);
        QCOMPARE(kk.bad, 1);
        QCOMPARE(kk.strays, QVector<int>{24});
        QVERIFY(std::isfinite(kk.maxAbs) && std::abs(kk.resReal[24]) < 1e6);
        QVERIFY(names(checkSpectrum(e, kk), QStringLiteral("The point at 100 Hz does not fit the rest")));
        DrtInput in;
        in.data = e;
        DrtDetail d;
        distributionOfRelaxationTimes(in, &d);
        QVERIFY(near(d.rPol, 100, 0.03));
        int inside = 0;
        for (const DrtPeak &p : d.peaks) inside += !p.nearEdge;
        QCOMPARE(inside, 1);
    }
    void stepIsNotHidden() {   // the cell changes for good at one frequency: no single point is to blame
        Spectrum s = calculated("R0-p(R1,C1)", {10, 100, 1e-5}, 1e5, 0.1, 8, 0.002);
        for (int i = 34; i < s.z.size(); ++i) s.z[i] *= 1.3;
        QVERIFY(strayPoints(s).isEmpty());
        QVERIFY(linKK(s).bad > 0);
    }
    void drtOverDecades() {   // a 20 ohm arc at 10 kHz before a 20 kohm arc at 1 Hz: one peak each
        DrtInput in;
        in.data.s = calculated("R0-p(R1,C1)-p(R2,C2)", {1, 20, 7.96e-7, 20000, 7.96e-6}, 1e6, 0.01, 10, 0.002);
        DrtDetail d;
        distributionOfRelaxationTimes(in, &d);
        int first = 0, second = 0, other = 0;
        double r1 = 0;
        for (const DrtPeak &p : d.peaks) {
            if (p.nearEdge) continue;
            if (std::abs(std::log10(p.f / 1e4)) < 0.3) ++first, r1 = p.r;
            else if (std::abs(std::log10(p.f)) < 0.3) ++second;
            else ++other;
        }
        QString all;
        for (const DrtPeak &p : d.peaks) all += QStringLiteral("%1 Hz %2 ohm; ").arg(p.f).arg(p.r);
        QVERIFY2(first == 1 && second == 1 && other == 0, qPrintable(all + QString::number(d.lambda)));
        QVERIFY2(near(r1, 20, 0.25), qPrintable(all));
    }
    void drtUncertainty() {   // ± covers the true resistance; what is not a process is at most "possible"
        int in2 = 0, extra = 0;
        double sum = 0;
        for (int seed = 1; seed <= 12; ++seed) {
            Spectrum s = calculated("R0-p(R1,Q1)-p(R2,Q2)", {10, 40, 5e-6, 0.92, 100, 8e-4, 0.88}, 1e5, 0.02, 8, 0);
            std::mt19937 g{unsigned(seed)};
            std::normal_distribution<double> nd(0, 0.003);
            for (cplx &z : s.z) z += std::abs(z) * cplx(nd(g), nd(g));
            if (seed % 2) s.z[26] *= 2.4;
            DrtInput in;
            in.data.s = s;
            DrtDetail d;
            distributionOfRelaxationTimes(in, &d);
            in2 += std::abs(d.rPol - 140) < 2 * d.rPolErr;
            sum += d.rPolErr / 12;
            int sure = 0;
            for (const DrtPeak &p : d.peaks) sure += !p.nearEdge && !p.possible;
            QVERIFY(sure >= 2);
            extra += sure - 2;
        }
        QVERIFY2(in2 >= 11 && sum < 3, qPrintable(QStringLiteral("%1 %2").arg(in2).arg(sum)));
        QVERIFY2(extra <= 1, qPrintable(QString::number(extra)));
    }
    void drtPeakBesideTail_data() {
        QTest::addColumn<QString>("circuit");
        QTest::addColumn<QVector<double>>("v");
        QTest::newRow("blocking") << QStringLiteral("R0-p(R1,Q1)-Q2") << QVector<double>{10, 20, 1.6e-5, 0.9, 5e-3, 0.95};
        QTest::newRow("diffusion") << QStringLiteral("R0-p(R1,Q1)-W1") << QVector<double>{10, 20, 1.6e-5, 0.9, 300};
    }
    void drtPeakBesideTail() {
        QFETCH(QString, circuit);
        QFETCH(QVector<double>, v);
        DrtInput in;
        in.data.s = calculated(circuit.toLatin1().constData(), v, 1e5, 0.01, 10, 0.002);
        DrtDetail d;
        distributionOfRelaxationTimes(in, &d);
        const double f1 = std::pow(20 * 1.6e-5, -1 / 0.9) / (2 * M_PI);
        QString all;
        bool found = false;
        for (const DrtPeak &p : d.peaks) {
            all += QStringLiteral("%1 Hz %2 ohm; ").arg(p.f).arg(p.r);
            if (std::abs(std::log10(p.f / f1)) < 0.35) found = true;
        }
        QVERIFY2(found, qPrintable(all));
    }
    void repeatedFrequencies() {   // eight frequencies measured four times are not 32 independent points
        const Spectrum one = calculated("R0-p(R1,C1)", {10, 100, 1e-5}, 1e5, 10, 2);
        EisData e;
        for (int k = 0; k < 4; ++k) e.s.freq << one.freq, e.s.z << one.z;
        QVERIFY(linKK(e.s).m <= int(one.freq.size()) / 2);
        DrtInput in;
        in.data = e;
        DrtDetail d;
        const Result r = distributionOfRelaxationTimes(in, &d);
        QVERIFY2(blocks(r.findings), qPrintable(QString::number(d.perDecade)));
        QVERIFY(d.peaks.isEmpty());
    }
    void inductiveLoop() {   // valid spectra without noise; the loop's place varies
        QString bad;
        for (int k = 0; k < 40; ++k) {
            const Spectrum s = calculated("R0-p(R1,Q1,R2-L2)", {10, 100, 1e-5, 0.9 + 0.1 * (k % 2), k % 4 < 2 ? 30.0 : 1200.0, 5 * std::pow(1.6, k / 2)}, 1e4, 0.01, 5 + k % 2);
            const KkResult r = linKK(s);
            if (!r.ok || r.bad > 0) bad += QStringLiteral("%1: %2 bad, %3 elements, mu %4; ").arg(k).arg(r.bad).arg(r.m).arg(r.mu);
        }
        QVERIFY2(bad.isEmpty(), qPrintable(bad));
    }
    void convergedMeansAtMinimum() {
        // started from the true values the fit is at the minimum; from elsewhere it must get there or not say converged
        const Circuit c(QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)"));
        QString bad;
        for (int k = 0; k < 12; ++k) {
            const QVector<double> v{10, 100, 1e-5 * std::pow(1.5, k), 0.55 + 0.03 * k, 150, 1e-3, 0.6};
            const Spectrum s = calculated("R0-p(R1,Q1)-p(R2,Q2)", v, 1e5, 0.1, 8, 0.002);
            QVector<Parameter> a = c.parameters(), b = a;
            for (int i = 0; i < v.size(); ++i) a[i].value = v[i], b[i].value = v[i] * std::pow(10.0, (i % 3 - 1) * 3);
            b[3].value = b[6].value = 0.999;
            const FitResult fa = fit(c, s, a), fb = fit(c, s, b);
            if (fb.converged && fb.chi2 > fa.chi2 * (1 + 1e-6)) bad += QStringLiteral("%1: %2 / %3; ").arg(k).arg(fb.chi2).arg(fa.chi2);
        }
        QVERIFY2(bad.isEmpty(), qPrintable(bad));
    }
    void choiceStartsFromItsRange() {   // the arc between an inductive end and a blocking end, chosen by the range
        const Spectrum s = calculated("L0-R0-p(R1,Q1)-Q2", {2e-6, 10, 50, 2e-5, 0.9, 1e-3, 0.97}, 1e6, 0.001, 10, 0.002);
        const double lo = 30, hi = 3e4;
        Spectrum part;
        for (int i = 0; i < s.freq.size(); ++i)
            if (s.freq[i] >= lo && s.freq[i] <= hi) part.freq << s.freq[i], part.z << s.z[i];
        const Choice a = chooseCircuit(s, lo, hi), b = chooseCircuit(part);
        QCOMPARE(a.circuit, b.circuit);
        QVERIFY2(near(a.fit.chi2, b.fit.chi2, 1e-6), qPrintable(QStringLiteral("%1 / %2").arg(a.fit.chi2).arg(b.fit.chi2)));
        for (int i = 0; i < a.fit.params.size(); ++i) QVERIFY(near(a.fit.params[i].value, b.fit.params[i].value, 1e-3));
    }
    // END
};

QTEST_GUILESS_MAIN(TestImpedance)
#include "test_impedance.moc"
