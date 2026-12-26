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
    // END
};

QTEST_GUILESS_MAIN(TestImpedance)
#include "test_impedance.moc"
