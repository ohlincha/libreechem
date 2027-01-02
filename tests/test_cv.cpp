// Voltammetry on calculated voltammograms of known values (cvsim.h): peaks, baselines, sign convention, several
// peaks, D, k0, the capacitive share, pulse voltammetry.
#include <QtTest>

#include "core/samerandom.h"
#include "core/cv.h"
#include "core/voltammetry.h"
#include "cvsim.h"

using namespace echem;
using namespace cvsim;

static bool says(const Result &r, const QString &part) {
    for (const Finding &f : r.findings)
        if (f.text.contains(part)) return true;
    return false;
}
#define NEAR(a, b, tol) QVERIFY2(std::abs((a) - (b)) <= (tol), qPrintable(QStringLiteral("%1 against %2").arg(a).arg(b)))

class TestCv : public QObject {
    Q_OBJECT
    const QVector<double> rates{0.01, 0.02, 0.05, 0.1, 0.2, 0.5};
    static CvInput series(Cell x, const QVector<double> &path, const QVector<double> &rates, double sign = 1) {
        CvInput in;
        for (double v : rates) in.curves << curve(run(x, path, v), v, x.area, 0, sign);
        in.areaCm2 = x.area;
        return in;
    }
    static double rs(const Couple &c, double area, double v) {
        return 0.4463 * F * area * c.c * std::sqrt(c.D * v * F / (R * 298.15));
    }
private slots:
    void solver() {   // the solver itself, against Nicholson and Shain (1964) and Nicholson's table (1965)
        Cell x;
        x.couples << Couple{};
        x.couples[0].k0 = 100;
        auto peak = [&](double hi, double *dep, double dE) {
            const Trace a = run(x, {-0.15, hi, -0.15}, 0.1, dE);
            const int m = int(std::lround((hi + 0.15) / dE));
            int ka = 1, kc = m;
            for (int k = 1; k <= m; ++k) if (a.i[k] > a.i[ka]) ka = k;
            for (int k = m; k < a.i.size() - 1; ++k) if (a.i[k] < a.i[kc]) kc = k;
            auto fine = [&](int k) { return a.e[k] + (a.e[k + 1] - a.e[k]) * 0.5 * (a.i[k - 1] - a.i[k + 1]) / (a.i[k - 1] - 2 * a.i[k] + a.i[k + 1]); };
            *dep = (fine(ka) - fine(kc)) * 1e3;
            return a.i[ka];
        };
        double dep = 0;
        const double ip = peak(0.55, &dep, 2.5e-4);
        NEAR(ip / rs(x.couples[0], x.area, 0.1), 1.0, 0.003);
        NEAR(dep, 58.0, 1.0);
        const double psi[] = {7, 2, 1, 0.5, 0.25, 0.1}, want[] = {63, 72, 84, 105, 141, 212};
        for (int k = 0; k < 6; ++k) {
            x.couples[0].k0 = psi[k] * std::sqrt(PI * x.couples[0].D * 0.1 * F / (R * 298.15));
            peak(0.25 + 0.141, &dep, 2.5e-4);
            NEAR(dep, want[k], k < 5 ? 2.0 : 4.0);
        }
    }
    void capacitiveShare() {   // 1: no double layer at all, a quasi-reversible couple: nothing is capacitive
        Cell x;
        x.couples << Couple{};
        x.couples[0].k0 = 3e-3;
        CvInput in = series(x, {-0.2, 0.65, -0.2}, rates);
        CvDetail d;
        cyclicVoltammetry(in, &d);
        for (double s : d.capShare) NEAR(s, 0.0, 0.035);
        x.cdl = 3e-5, x.g = 1e-5, x.ru = 100;   // with a double layer, a steady background and iR drop
        in = series(x, {-0.2, 0.65, -0.2}, rates);
        cyclicVoltammetry(in, &d);
        for (int k = 0; k < rates.size(); ++k) {
            double all = 0;
            for (int j = 0; j < 850; ++j) all += std::abs(in.curves[k].i[j] - x.g * in.curves[k].v[j]);   // without the background
            NEAR(d.capShare[k], 850 * x.cdl * rates[k] / all, std::min(0.03, 2 * d.capShareErr[k]));
        }
    }
    // a capacitor beside a leak whose steady current is a cubic in the potential: all the charge that grows with v is
    // capacitive, so the share is 1 (0.8.2 took off only a straight-line background and gave 8–30 %)
    void capacitiveShareCurvedBackground() {
        CvInput in;
        for (double v : {0.01, 0.02, 0.04}) {
            Curve c;
            for (int k = 0; k <= 2000; ++k) {
                const bool back = k > 1000;
                const double e = back ? 0.5 - (k - 1000) * 1e-3 : -0.5 + k * 1e-3, x = e / 0.5;
                c.t << k * 1e-3 / v, c.v << e, c.i << 100e-6 * x * x * x + (back ? -1 : 1) * 100e-6 * v;
            }
            c.scanRate = v;
            in.curves << c, in.rates << v;
        }
        CvDetail d;
        const Result r = cyclicVoltammetry(in, &d);
        QCOMPARE(d.capShare.size(), 3);
        for (int k = 0; k < 3; ++k)
            QVERIFY2(!std::isfinite(d.capShare[k]) || std::abs(d.capShare[k] - 1) < std::max(0.05, 2 * d.capShareErr[k]),
                     qPrintable(QStringLiteral("%1 ± %2 (%3 findings)").arg(d.capShare[k]).arg(d.capShareErr[k]).arg(r.findings.size())));
    }
    void otherSign() {   // 2: oxidation drawn negative
        Cell x;
        x.couples << Couple{};
        x.couples[0].k0 = 5e-3, x.cdl = 1e-6, x.ru = 200;
        EtInput e;
        const CvInput a = series(x, {-0.15, 0.6, -0.15}, rates), b = series(x, {-0.15, 0.6, -0.15}, rates, -1);
        CvDetail da, db;
        cyclicVoltammetry(a, &da);
        const Result r = cyclicVoltammetry(b, &db);
        QVERIFY(says(r, QStringLiteral("turned")));
        QVERIFY(db.curves[3].anodic.found && db.curves[3].cathodic.found);
        NEAR(db.curves[3].anodic.ep, da.curves[3].anodic.ep, 1e-9);
        NEAR(db.curves[3].anodic.ip / da.curves[3].anodic.ip, 1.0, 1e-9);
        e.curves = b.curves, e.dCm2s = 7e-6, e.ruOhm = 200, e.areaCm2 = x.area;
        EtDetail ed;
        electronTransfer(e, &ed);
        NEAR(ed.k0Mean / 5e-3, 1.0, 0.15);
        x.couples.clear();
        CdlInput c;
        c.curves = series(x, {-0.05, 0.05, -0.05}, rates, -1).curves;
        CdlDetail cd;
        QVERIFY(doubleLayerCapacitance(c, &cd).reportable());
        NEAR(cd.cdl / 1e-6, 1.0, 0.02);
        // a pit that keeps dissolving on the way back is not the other sign
        CvInput pit;
        Curve p;
        for (int k = 0; k <= 1000; ++k) {
            const double E = k <= 500 ? k * 1e-3 : 1 - k * 1e-3, on = k <= 500 ? 0.35 : 0.15;
            p.t << k, p.v << E, p.i << 1e-5 * std::max(0.0, E - on) + 1e-9;
        }
        pit.curves << p;
        QVERIFY(!says(cyclicVoltammetry(pit), QStringLiteral("turned")));
    }
    void reverseBaseline() {   // 3: a reversible couple returns what it took: ipa/ipc = 1
        for (const double hi : {0.45, 0.55, 0.7}) {
            Cell x;
            x.couples << Couple{};
            for (int bg = 0; bg < 2; ++bg) {
                if (bg) x.cdl = 1.5e-5, x.g = 3e-6;
                CvInput in = series(x, {-0.15, hi, -0.15}, {0.1});
                CvDetail d;
                cyclicVoltammetry(in, &d);
                const double want = rs(x.couples[0], x.area, 0.1);
                NEAR(d.curves[0].anodic.ip / want, 1.0, 0.03);
                NEAR(d.curves[0].cathodic.ip / want, 1.0, hi < 0.5 ? 0.08 : 0.05);
            }
        }
        // two couples: the second peak rides on the decay of the first
        Cell x;
        x.couples << Couple{} << Couple{};
        x.couples[0].e0 = 0.1, x.couples[1].e0 = 0.45;
        CvDetail d;
        cyclicVoltammetry(series(x, {-0.3, 0.8, -0.3}, {0.1}), &d);
        QCOMPARE(d.curves[0].peaksA.size(), 2);
        QCOMPARE(d.curves[0].peaksC.size(), 2);
        const double want = rs(x.couples[0], x.area, 0.1);
        for (const CvPeak &p : d.curves[0].peaksA + d.curves[0].peaksC) NEAR(p.ip / want, 1.0, 0.07);
    }
    void backgroundOfTheOtherSign() {   // 4
        Cell x;
        x.couples << Couple{};
        x.i0 = 4e-5;   // more than the cathodic peak
        CvDetail d;
        cyclicVoltammetry(series(x, {-0.15, 0.6, -0.15}, {0.1}), &d);
        QVERIFY(d.curves[0].anodic.found && d.curves[0].cathodic.found);
        NEAR(d.curves[0].cathodic.ep, 0.221, 0.004);
        x.i0 = 0, x.g = 2.5e-5;
        x.couples << Couple{};
        x.couples[0].e0 = 0.1, x.couples[1].e0 = 0.6, x.couples[1].c = 0.5e-6;
        cyclicVoltammetry(series(x, {-0.3, 0.9, -0.3}, {0.1}), &d);
        QCOMPARE(d.curves[0].peaksA.size(), 2);
        NEAR(d.curves[0].anodic.ep, 0.129, 0.006);
    }
    void diffusionWithoutIr() {   // a cell resistance: D with and without its correction, both named; the corrected one nearer
        Cell x;
        x.couples << Couple{};
        x.couples[0].k0 = 1e-2, x.cdl = 5e-7, x.ru = 200;
        CvInput in = series(x, {-0.3, 0.8, -0.3}, rates);
        in.electrons = 1, in.concMolL = 1e-3, in.ruOhm = 200;
        CvDetail d;
        const Result r = cyclicVoltammetry(in, &d);
        NEAR(d.dA / 7e-6, 1.0, 0.12);
        QVERIFY(std::isfinite(d.dANoIr) && std::abs(d.dANoIr / 7e-6 - 1) > std::abs(d.dA / 7e-6 - 1) && d.irPeakRaise > 0);
        bool named = false;
        for (const Quantity &q : r.values) named = named || q.name.contains("no iR correction");
        QVERIFY(named && says(r, QStringLiteral("own simulations")));
        for (const double k0 : {1e-2, 3e-3}) for (const double ru : {200.0, 1000.0}) {   // k₀: the full correction right; i·Ru alone shown only when noticeably different
            Cell y = x;
            y.couples[0].k0 = k0, y.ru = ru;
            EtInput e;
            e.curves = series(y, {-0.3, 0.8, -0.3}, rates).curves, e.dCm2s = 7e-6, e.ruOhm = ru, e.areaCm2 = y.area;
            EtDetail ed;
            electronTransfer(e, &ed);
            NEAR(ed.k0Mean / k0, 1.0, ru > 500 ? 0.2 : 0.15);
            QVERIFY(!std::isfinite(ed.k0PlainIr) || std::abs(ed.k0PlainIr / ed.k0Mean - 1) > 0.1);
            if (ru > 500 && k0 > 5e-3)   // 1000 Ω, k₀ = 0.01 cm/s: i·Ru alone 0.75×, the full correction 1.15×
                QVERIFY(std::isfinite(ed.k0PlainIr) && std::abs(ed.k0PlainIr / k0 - 1) > std::abs(ed.k0Mean / k0 - 1));
        }
        in.ruOhm = 0;   // none entered: one D, not named
        CvDetail z;
        cyclicVoltammetry(in, &z);
        QVERIFY(!std::isfinite(z.dANoIr));
    }
    void diffusionCoefficient() {   // 5: k0 = 3e-3 cm/s: the peak is lower than a reversible one
        for (const double k0 : {1.0, 1e-2, 3e-3, 5e-4}) {
            Cell x;
            x.couples << Couple{};
            x.couples[0].k0 = k0, x.cdl = 5e-7;
            CvInput in = series(x, {-0.3, 0.8, -0.3}, rates);
            in.electrons = 1, in.concMolL = 1e-3, in.ruOhm = 1;
            CvDetail d;
            cyclicVoltammetry(in, &d);
            NEAR(d.dA / 7e-6, 1.0, 0.08);
            NEAR(d.dC / 7e-6, 1.0, 0.12);
            EtInput e;
            e.curves = in.curves, e.concMolL = 1e-3, e.areaCm2 = x.area, e.ruOhm = 1;
            EtDetail ed;
            const Result r = electronTransfer(e, &ed);
            if (k0 < 0.5 && k0 > 1e-3) NEAR(ed.k0Mean / k0, 1.0, 0.12);
            if (k0 > 0.5) QVERIFY(!(ed.k0Mean > 0) && ed.k0Lower > 0.02 && ed.k0Lower < 1.0);
        }
    }
    void reductionFirst() {   // the oxidised form in solution: the cathodic peak is the forward one
        for (const QVector<double> &p : {QVector<double>{0.8, -0.3, 0.8}, QVector<double>{0.5, 0.8, -0.3, 0.5}})
            for (const double k0 : {3e-3, 5e-4}) {
                Cell x;
                x.couples << Couple{};
                x.couples[0].k0 = k0, x.couples[0].startOx = true;
                CvInput in = series(x, p, rates);
                in.electrons = 1, in.concMolL = 1e-3, in.ruOhm = 1;
                CvDetail d;
                cyclicVoltammetry(in, &d);
                NEAR(d.dC / 7e-6, 1.0, 0.05);   // 1.35 with the tables of the two sweeps exchanged
                NEAR(d.dA / 7e-6, 1.0, 0.05);
                EtInput e;
                e.curves = in.curves, e.concMolL = 1e-3, e.areaCm2 = x.area, e.ruOhm = 1;
                EtDetail ed;
                electronTransfer(e, &ed);
                if (k0 > 1e-3) NEAR(ed.k0Mean / k0, 1.0, 0.05);
            }
    }
    void shareWithSteadyBackground() {   // the share of the anodic sweep is that without the background, either way
        for (const bool ox : {false, true})
            for (const double bg : {0.0, -0.3, 0.3})
                for (const double slope : {0.0, 0.3}) {
                    Cell x;
                    x.couples << Couple{};
                    x.couples[0].startOx = ox;
                    const double ip = rs(x.couples[0], x.area, 0.1);
                    x.cdl = 4 * ip;
                    Cell y = x;
                    y.i0 = bg * ip, y.g = slope * ip;
                    const QVector<double> p = ox ? QVector<double>{0.65, -0.2, 0.65} : QVector<double>{-0.2, 0.65, -0.2};
                    const CvInput in = series(y, p, rates), pure = series(x, p, rates);
                    CvDetail d;
                    cyclicVoltammetry(in, &d);
                    for (int k = 0; k < rates.size(); ++k) {
                        double all = 0;
                        for (int j = ox ? 851 : 1; j < (ox ? 1701 : 851); ++j) all += std::abs(pure.curves[k].i[j]);
                        NEAR(d.capShare[k], 850 * x.cdl * rates[k] / all, 0.02);
                    }
                }
    }
    void cyclesUncertainty() {   // the 3 % between cycles reaches the peaks and b of several rates as well
        Cell x;
        x.couples << Couple{};
        const QVector<double> p{-0.2, 0.65, -0.2, 0.65, -0.2};
        CvDetail one, many;
        cyclicVoltammetry(series(x, p, {0.1}), &one);
        cyclicVoltammetry(series(x, p, rates), &many);
        const CvPeak &a = one.curves[0].anodic, &b = many.curves[3].anodic;
        QVERIFY(one.curves[0].cycles == 2);
        NEAR(b.ipErr / b.ip, a.ipErr / a.ip, 1e-6);
    }
    void cathodicOnlyFalling() {   // no anodic peak at all: the cathodic one is checked from cycle to cycle, too
        Cell x;
        x.couples << Couple{};
        x.couples[0].k0 = 1e-6, x.couples[0].startOx = true;
        auto dOf = [&](const QVector<double> &p, QString *text) {
            CvInput in = series(x, p, {0.02, 0.05, 0.1, 0.2});
            in.electrons = 1, in.concMolL = 1e-3, in.ruOhm = 1;
            CvDetail d;
            const Result r = cyclicVoltammetry(in, &d);
            for (const CvCurveDetail &c : d.curves) if (c.anodic.found || !c.cathodic.found) return -1.0;
            for (const Finding &f : r.findings) *text += f.text + QLatin1Char('\n');
            return std::isfinite(d.dC) ? d.dC / 7e-6 : 0.0;
        };
        QString one, more;
        const double a = dOf({0.45, -0.6, 0.45}, &one), b = dOf({0.45, -0.6, 0.45, -0.6, 0.45}, &more);
        QVERIFY2(a > 0.3 && !one.contains("falls from cycle"), qPrintable(QString::number(a) + one));
        QVERIFY2(b == 0 && more.count("the cathodic peak falls from cycle") >= 1 && more.contains("No diffusion coefficient"), qPrintable(QString::number(b) + more));
    }
    void diffusionFromTwoRates() {   // two rates lie on a line by construction: the uncertainty of D comes from the peaks'
        Cell x;
        x.couples << Couple{};
        x.noise = 2e-7;
        CvInput in = series(x, {-0.15, 0.6, -0.15}, {0.05, 0.1});
        in.electrons = 1, in.concMolL = 1e-3, in.ruOhm = 1;
        CvDetail d;
        const Result r = cyclicVoltammetry(in, &d);
        QVERIFY2(r.reportable() && std::isfinite(d.dA) && d.curves.size() == 2, qPrintable(QString::number(d.dA)));
        const CvPeak &a = d.curves[0].anodic, &b = d.curves[1].anodic;
        const double slopeRel = std::hypot(a.ipErr, b.ipErr) / (b.ip - a.ip);   // of (ip2 − ip1)/(√v2 − √v1)
        QVERIFY2(d.dAErr / d.dA > 0.9 * 2 * slopeRel, qPrintable(QStringLiteral("%1 against %2").arg(d.dAErr / d.dA).arg(2 * slopeRel)));
    }
    void rateConstantAtTheTablesEnd() {   // near 212/n mV the 2 mV reach past the table: the uncertainty stays that of 2 mV
        const int n = 2;
        Cell x;
        x.couples << Couple{};
        x.couples[0].n = n;
        for (double k0 = 1.7e-3; k0 > 9e-4; k0 *= 0.985) {
            x.couples[0].k0 = k0;
            EtInput e;
            e.curves = series(x, {-0.15, 0.6, -0.15}, {0.1, 2}).curves;   // the faster one lies beyond the table
            e.electrons = n, e.dCm2s = 7e-6, e.ruOhm = 1, e.areaCm2 = x.area;
            EtDetail d;
            electronTransfer(e, &d);
            const double sep = n * d.dEp.first() * 1e3;
            if (sep < 210 || !std::isfinite(d.k0Mean)) continue;
            NEAR(d.k0Err / d.k0Mean, std::hypot(0.1, 2 * n * std::log(0.25 / 0.1) / (212 - 141)), 0.002);
            return;
        }
        QFAIL("no separation near the table's end");
    }
    void rateConstantTwoElectrons() {   // 2 mV in the separation are 4 mV on the scale of Nicholson's table
        auto run1 = [&](int n, double k0) {
            Cell x;
            x.couples << Couple{};
            x.couples[0].n = n, x.couples[0].k0 = k0;
            EtInput e;
            e.curves = series(x, {-0.15, 0.6, -0.15}, rates).curves;
            e.electrons = n, e.dCm2s = 7e-6, e.ruOhm = 1, e.areaCm2 = x.area;
            EtDetail d;
            electronTransfer(e, &d);
            return d;
        };
        // the same couple on the table's scale: k0 larger by the root of n
        const EtDetail a = run1(1, 0.04), b = run1(2, 0.04 * std::sqrt(2.0));
        QVERIFY(a.k0Mean > 0 && b.k0Mean > 0);
        QVERIFY2(b.k0Err / b.k0Mean > 1.4 * a.k0Err / a.k0Mean, qPrintable(QStringLiteral("%1 %2").arg(a.k0Err / a.k0Mean).arg(b.k0Err / b.k0Mean)));
    }
    void slopingNoisyBackground() {   // b and k0 with a sloping background, noise, a double layer and iR drop
        Cell x;
        x.couples << Couple{};
        x.couples[0].k0 = 5e-3;
        const double ip = rs(x.couples[0], x.area, 0.1);
        x.cdl = 0.6 * ip, x.g = 0.2 * ip, x.noise = 0.002 * ip, x.ru = 0.01 / ip;
        CvInput in = series(x, {-0.15, 0.6, -0.15}, rates);
        CvDetail d;
        cyclicVoltammetry(in, &d);
        for (int k = 0; k < rates.size(); ++k) {
            Cell p = x;
            p.cdl = p.g = p.noise = 0;
            const Trace t = run(p, {-0.15, 0.6}, rates[k]);
            const double want = *std::max_element(t.i.begin(), t.i.end());
            NEAR(d.curves[k].anodic.ip / want, 1.0, std::max(0.02, 3 * d.curves[k].anodic.ipErr / want));
            QVERIFY(d.curves[k].anodic.ipErr < 0.05 * want);
        }
        EtInput e;
        e.curves = in.curves, e.dCm2s = 7e-6, e.ruOhm = x.ru, e.areaCm2 = x.area;
        EtDetail ed;
        electronTransfer(e, &ed);
        NEAR(ed.k0Mean / 5e-3, 1.0, 0.12);
        NEAR(ed.k0Mean, 5e-3, 2 * ed.k0Err);
    }
    void samePeakAcrossRates() {   // 6: a dissolved couple and a bound one that overtakes it
        Cell x;
        x.couples << Couple{} << Couple{};
        x.couples[0].e0 = 0.1, x.couples[1].e0 = 0.5, x.couples[1].k0 = 1e4, x.couples[1].gamma = 4e-9;
        const CvInput in = series(x, {-0.25, 0.8, -0.25}, {0.01, 0.02, 0.05, 0.1, 0.2, 0.5});
        CvDetail d;
        const Result r = cyclicVoltammetry(in, &d);
        NEAR(d.bA, 0.5, 0.05);
        NEAR(d.bC, 0.5, 0.05);
        for (const CvCurveDetail &c : d.curves) NEAR(c.anodic.ep, 0.13, 0.02);
    }
    void pulseNoise() {   // 7: a pulse peak in noise
        double sum = 0, worst = 0;
        std::mt19937 g(5);
        echem::Normal nd(0, 1);
        for (int q = 0; q < 40; ++q) {
            PulseInput in;
            PulseData p;
            for (int k = 0; k < 200; ++k) {
                const double e = -0.4 + 0.004 * k;
                p.e << e, p.di << 1e-6 * std::exp(-0.5 * std::pow(e / 0.04, 2)) + 2e-7 + 2e-7 * e + 5e-8 * nd(g);
            }
            in.files << p;
            PulseDetail d;
            pulseVoltammetry(in, &d);
            sum += d.peaks[0].ip * 1e6 / 40, worst = std::max(worst, std::abs(d.peaks[0].ip * 1e6 - 1));
        }
        NEAR(sum, 1.0, 0.05);
        QVERIFY2(worst < 0.15, qPrintable(QString::number(worst)));
    }
    // slow scans in noise: the flattest edge of the noise is not the baseline; the ± covers the true height
    void noisySlowScan() {
        Cell x;
        Couple c;
        c.k0 = 6e-3;
        x.couples << c;
        x.cdl = 3e-5, x.g = 3e-6;
        const double lo = -0.15, hi = 0.6;
        for (double v : {0.01, 0.02}) {
            Cell p = x;
            p.cdl = p.g = 0;
            const Trace b = run(p, {lo, hi, lo}, v, 2e-3);
            const double want = *std::max_element(b.i.begin(), b.i.end());
            x.noise = 4e-8;
            for (unsigned seed = 1; seed <= 25; ++seed) {
                x.seed = seed;
                CvDetail d;
                CvInput in;
                in.curves << curve(run(x, {lo, hi, lo}, v, 2e-3), v, x.area);
                const Result r = cyclicVoltammetry(in, &d);
                const CvPeak &a = d.curves[0].anodic;
                QVERIFY2(std::abs(a.ip / want - 1) < 0.06 && std::abs(a.ip - want) < 2.5 * a.ipErr,
                         qPrintable(QStringLiteral("seed %1: %2 +- %3, true %4").arg(seed).arg(a.ip).arg(a.ipErr).arg(want)));
                for (const Quantity &q : r.values)
                    if (q.name.contains("current")) QVERIFY(q.error > 0);
            }
        }
    }
    // a slow couple with a large resistance, cycled fast: the solution does not recover, D is left out and not too low
    void slowCoupleCycled() {
        Cell x;
        Couple c;
        c.k0 = 2e-3;
        x.couples << c;
        x.ru = 1500, x.cdl = 3e-6;
        CvInput in = series(x, {-0.15, 0.6, -0.15, 0.6, -0.15, 0.6, -0.15}, {0.005, 0.05, 0.1, 0.2, 1});
        in.electrons = 1, in.concMolL = 1e-3, in.ruOhm = x.ru;
        CvDetail d;
        const Result r = cyclicVoltammetry(in, &d);
        QString all;
        for (const Finding &f : r.findings) all += f.text;
        QVERIFY2(all.contains("falls from cycle to cycle"), qPrintable(all));
        Cell y = x;   // the same couple reduced first: its forward peak is the cathodic one
        y.couples[0].startOx = true;
        CvInput m = series(y, {0.65, -0.1, 0.65, -0.1, 0.65, -0.1, 0.65}, {0.005, 0.05, 0.1, 0.2, 1});
        m.electrons = 1, m.concMolL = 1e-3, m.ruOhm = x.ru;
        CvDetail md;
        all.clear();
        for (const Finding &f : cyclicVoltammetry(m, &md).findings) all += f.text;
        QVERIFY2(all.contains("cathodic peak falls from cycle to cycle"), qPrintable(all));
        QCOMPARE(std::isfinite(md.dC), std::isfinite(d.dA));
        if (std::isfinite(d.dA)) QVERIFY2(std::abs(d.dA - c.D) < 2.5 * d.dAErr && d.dA > 0.6 * c.D, qPrintable(QStringLiteral("%1 +- %2").arg(d.dA).arg(d.dAErr)));
    }
    void startInside() {   // 8: from the open-circuit potential
        Cell x;
        x.couples << Couple{};
        CvDetail d;
        for (const QVector<double> &p : {QVector<double>{0.0, 0.6, -0.4, 0.0}, QVector<double>{0.0, -0.4, 0.6, 0.0}}) {
            cyclicVoltammetry(series(x, p, {0.1}), &d);
            QVERIFY(d.curves[0].anodic.found && d.curves[0].cathodic.found);
            NEAR(d.curves[0].anodic.ep, 0.279, 0.004);
            NEAR(d.curves[0].cathodic.ep, 0.221, 0.004);
        }
        CvInput in = series(x, {0.0, 0.6, -0.4, 0.6, -0.4, 0.0}, {0.1});
        for (int k = 600; k < 1600; ++k) in.curves[0].i[k] *= 1.2;   // the first cathodic sweep not settled
        cyclicVoltammetry(in, &d);
        QVERIFY(d.curves[0].sweeps.last().first >= 2500);
    }
};
QTEST_APPLESS_MAIN(TestCv)
#include "test_cv.moc"
