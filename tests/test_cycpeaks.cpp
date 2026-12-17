// dQ/dV peaks: a fit of two known Gaussian peaks in noise, the simulated cell's peak followed over 20 cycles, and a
// peak that disappears part-way (its track ends and the reading says so).
#include "core/cycpeaks.h"
#include "core/cyclesim.h"

#include <QRandomGenerator>
#include <QtTest>

#include <cmath>

using namespace echem;

namespace {
struct G { double c, s, a; };   // centre V, σ V, area Ah

double gauss(double v, const G &g) {
    return g.a / (g.s * std::sqrt(2 * 3.14159265358979324)) * std::exp(-0.5 * (v - g.c) * (v - g.c) / (g.s * g.s));
}
double gaussCum(double v, const G &g) { return g.a * 0.5 * (1 + std::erf((v - g.c) / (g.s * std::sqrt(2.0)))); }

// a cell whose charge and discharge both run 3.0–4.0 V at constant current, with the given peaks in each cycle;
// charge peaks moved up and discharge peaks down by shift V per cycle
CyclerData synthetic(int cycles, const std::function<QVector<G>(int)> &peaks, double shift) {
    CyclerData d;
    const double base = 0.0005;   // Ah/V between the peaks
    int sc = 0;
    double t = 0;
    for (int c = 1; c <= cycles; ++c) {
        for (int half = 0; half < 2; ++half) {
            const bool ch = half == 0;
            ++sc;
            QVector<G> pk = peaks(c);
            for (G &g : pk) g.c += (ch ? 1 : -1) * shift * (c - 1);
            auto q = [&](double v) {
                double s = base * (v - 3.0);
                for (const G &g : pk) s += gaussCum(v, g);
                return s;
            };
            const double qTop = q(4.0);
            for (int k = 0; k <= 1000; ++k) {
                const double v = ch ? 3.0 + k * 0.001 : 4.0 - k * 0.001;
                d.cycle << c;
                d.step << (ch ? 1 : 2);
                d.stepCount << sc;
                d.kind << (ch ? CycStep::CcCharge : CycStep::CcDischarge);
                d.t << (t += 10);
                d.stepT << k * 10.0;
                d.v << v;
                d.i << (ch ? 0.001 : -0.001);
                d.qCharge << (ch ? q(v) : 0.0);
                d.qDischarge << (ch ? 0.0 : qTop - q(v));
                d.eCharge << 0.0;
                d.eDischarge << 0.0;
            }
        }
    }
    return d;
}
}  // namespace

class TestCycPeaks : public QObject {
    Q_OBJECT
private slots:
    void twoGaussians() {
        const G a{3.40, 0.020, 0.0005}, b{3.62, 0.030, 0.0003};
        QRandomGenerator rng(11);
        const double top = gauss(a.c, a);
        for (bool charge : {true, false}) {
            Dqdv br;
            br.charge = charge;
            for (int k = 0; k < 200; ++k) {
                const double v = 3.0 + (k + 0.5) * 0.005;
                const double y = 0.0004 + 0.0002 * (v - 3.5) + gauss(v, a) + gauss(v, b)
                                 + 0.02 * top * (rng.generateDouble() * 2 - 1);   // noise 2 % of the taller peak
                br.v << v;
                br.dqdv << (charge ? y : -y);
            }
            const PeakFit f = fitDqdvPeaks(br);
            QVERIFY(f.ok);
            QCOMPARE(f.peaks.size(), 2);
            QVERIFY2(std::abs(f.peaks[0].v - a.c) < 0.005, qPrintable(QString::number(f.peaks[0].v)));
            QVERIFY2(std::abs(f.peaks[1].v - b.c) < 0.005, qPrintable(QString::number(f.peaks[1].v)));
            QVERIFY2(std::abs(f.peaks[0].area / a.a - 1) < 0.05, qPrintable(QString::number(f.peaks[0].area / a.a)));
            QVERIFY2(std::abs(f.peaks[1].area / b.a - 1) < 0.05, qPrintable(QString::number(f.peaks[1].area / b.a)));
            QVERIFY(f.peaks[0].vErr > 0 && f.peaks[0].vErr < 0.005);
            QVERIFY(f.r2 > 0.95);
            QCOMPARE(f.v.size(), f.fit.size());
            QVERIFY(charge ? f.fit[f.fit.size() / 2] > 0 : f.fit[f.fit.size() / 2] < 0);   // in the branch's sign
        }
    }
    void simulatedCell() {
        SimCycler s(0.002);
        CyclerData d;
        std::atomic_bool stop{false};
        s.run(CycleSchedule::standard(0.002, 0.5, 20), &d, stop);
        QVector<int> cyc;
        for (int c = 1; c <= 20; ++c) cyc << c;
        const QVector<PeakTrack> tr = trackPeaks(d, cyc);
        int nc = 0, nd = 0;
        for (const PeakTrack &t : tr) {
            (t.charge ? nc : nd)++;
            QVERIFY(t.cycles.size() >= 18);
            QVERIFY(std::isfinite(t.shiftPerCycle));
            QVERIFY(std::isfinite(t.areaLossPerCycle));
            QVERIFY(t.meanV > 3.5 && t.meanV < 3.9);
        }
        QCOMPARE(nc, 1);
        QCOMPARE(nd, 1);
        QVERIFY(!readTracks(tr).isEmpty());
    }
    void peakVanishes() {
        // two peaks until cycle 5, then only the lower one; 1 mV per cycle outward
        const CyclerData d = synthetic(10, [](int c) {
            QVector<G> p{{3.40, 0.02, 0.0005}};
            if (c <= 5) p << G{3.65, 0.025, 0.0003};
            return p;
        }, 0.001);
        QVector<int> cyc;
        for (int c = 1; c <= 10; ++c) cyc << c;
        const QVector<PeakTrack> tr = trackPeaks(d, cyc);
        QCOMPARE(tr.size(), 4);   // two per branch
        bool ended = false, full = false;
        for (const PeakTrack &t : tr) {
            if (t.meanV > 3.55) {
                QCOMPARE(t.cycles.last(), 5);
                ended = true;
            } else {
                QCOMPARE(t.cycles.size(), 10);
                QVERIFY(std::abs(std::abs(t.shiftPerCycle) - 0.001) < 0.0003);
                QVERIFY(std::abs(t.areaLossPerCycle) < 0.01);
                full = true;
            }
        }
        QVERIFY(ended && full);
        const Findings f = readTracks(tr);
        bool gone = false, resistance = false;
        for (const Finding &x : f) {
            QCOMPARE(x.level, Finding::Note);
            gone |= x.text.contains(QStringLiteral("not seen after cycle 5"));
            resistance |= x.text.contains(QStringLiteral("resistance"));
        }
        QVERIFY(gone && resistance);
    }
};

QTEST_GUILESS_MAIN(TestCycPeaks)
#include "test_cycpeaks.moc"
