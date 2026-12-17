// Battery cycling: the analysis on a simulated cell (known fade, first-cycle loss, a pause, a rate block), our own
// record file round trip, joining two files of one cell, dQ/dV.
#include "core/cycfile.h"
#include "core/cycling.h"
#include "core/cyclesim.h"

#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>

using namespace echem;

class TestCycling : public QObject {
    Q_OBJECT
    CyclerData sim(int cycles, bool pause, bool rates) {
        SimCycler s(0.002);
        if (pause) s.setPauseAt(12, 3 * 3600);
        CycleSchedule sch = CycleSchedule::standard(0.002, 0.5, cycles);
        if (rates) sch.rateBlocks = {{20, 1.0}, {5, 2.0}, {5, 1.0}};
        CyclerData d;
        std::atomic_bool stop{false};
        s.run(sch, &d, stop);
        return d;
    }
private slots:
    void analysis() {
        CyclingInput in;
        in.data = sim(30, true, true);
        in.massG = 0.012;
        CyclingDetail det;
        const Result r = cycling(in, &det);
        QVERIFY(r.reportable());
        QCOMPARE(det.rows.size(), 30);
        QVERIFY(std::abs(det.rows[0].ce - 0.88) < 0.01);              // the simulated first-cycle loss
        QVERIFY(std::abs(det.fadePerCycle - 0.0012) < 0.0003);        // the simulated fade (0.12 %/cycle)
        QCOMPARE(det.gaps.size(), 1);
        QCOMPARE(det.gaps[0].cycle, 12);
        QCOMPARE(det.rateBreaks, (QVector<int>{21, 26}));
        QVERIFY(!std::isfinite(det.rows[22].retention));                 // a cycle at twice the current: no retention
        bool perRate = false;
        for (const Quantity &q : r.values) perRate |= q.name.contains(QStringLiteral(" mA"));
        QVERIFY(perRate);
    }
    void stoppedEarly() {
        CyclerData d = sim(5, false, false);
        // cut part-way through the last discharge
        int k = d.size() - 1;
        while (d.kind[k] != CycStep::CcDischarge) --k;
        const int cut = k - 150;
        for (auto *v : {&d.t, &d.stepT, &d.v, &d.i, &d.qCharge, &d.qDischarge, &d.eCharge, &d.eDischarge}) v->resize(cut);
        d.cycle.resize(cut), d.step.resize(cut), d.stepCount.resize(cut), d.kind.resize(cut);
        CyclingInput in;
        in.data = d;
        CyclingDetail det;
        cycling(in, &det);
        QVERIFY(!det.rows.last().complete);
    }
    void fileRoundTripAndJoin() {
        QTemporaryDir dir;
        const CyclerData d = sim(4, false, false);
        const QString a = dir.filePath(QStringLiteral("a.csv")), b = dir.filePath(QStringLiteral("b.csv"));
        QString err;
        QVERIFY2(writeCyclerCsv(a, d, &err), qPrintable(err));
        CyclerData back;
        QVERIFY2(readCyclerFile(a, &back, &err), qPrintable(err));
        QCOMPARE(back.size(), d.size());
        QVERIFY(std::abs(back.qDischarge.last() - d.qDischarge.last()) < 1e-12);
        QCOMPARE(back.kind, d.kind);
        // a restarted test: the second file starts two hours after the first ended
        CyclerData second = d;
        second.started = d.started.addSecs(qint64(d.t.last()) + 7200);
        QVERIFY(writeCyclerCsv(b, second, &err));
        CyclerData x, y;
        QVERIFY(readCyclerFile(a, &x, &err) && readCyclerFile(b, &y, &err));
        const CyclerData j = joinRuns({y, x});
        QCOMPARE(j.size(), 2 * d.size());
        QCOMPARE(j.cycle.last(), 8);
        QVERIFY(std::abs(j.t[d.size()] - (d.t.last() + 7200)) < 2);
        CyclingInput in;
        in.data = j;
        CyclingDetail det;
        cycling(in, &det);
        QCOMPARE(det.gaps.size(), 1);   // the restart shows as an interruption
        QString xerr;
        QVERIFY2(writeCyclerXlsx(dir.filePath(QStringLiteral("c.xlsx")), j, det, &xerr), qPrintable(xerr));
    }
    void qualityChecks() {
        CyclerData d = sim(20, false, false);
        auto has = [](const Result &r, const char *t, Finding::Level lv) {
            for (const Finding &f : r.findings)
                if (f.level == lv && f.text.contains(QString::fromUtf8(t))) return true;
            return false;
        };
        CyclingInput in;
        in.data = d;
        CyclingDetail det;
        Result clean = cycling(in, &det);
        QVERIFY(!has(clean, "spikes", Finding::Warning));
        QVERIFY(!has(clean, "scatters", Finding::Warning));
        QVERIFY(!has(clean, "noisy", Finding::Warning));
        QVERIFY(!det.models.isEmpty());
        QCOMPARE(det.models.first().name, QStringLiteral("linear"));   // the simulator fades linearly
        QVERIFY(std::isfinite(det.rows[5].rDischarge) && std::abs(det.rows[5].rDischarge - 20.4) < 1.5);   // 0.04/Q0 · (1 + 0.004·5)
        // damage it: spikes in cycle 5, a wandering current in cycle 8, noise in the rests of cycle 10, cycle 14 cut to a third
        CyclerData bad = d;
        QRandomGenerator rng(3);
        int spikes = 0;
        for (int k = 2; k + 2 < bad.size() && spikes < 3; ++k)
            if (bad.cycle[k] == 5 && bad.kind[k] == CycStep::CcDischarge && bad.stepCount[k - 1] == bad.stepCount[k] && bad.stepCount[k + 1] == bad.stepCount[k] && k % 7 == 0)
                bad.v[k] += 0.2, ++spikes, k += 5;
        for (int k = 0; k < bad.size(); ++k) {
            if (bad.cycle[k] == 8 && bad.kind[k] == CycStep::CcDischarge) bad.i[k] *= 1 + 0.05 * (rng.generateDouble() - 0.5);
            if (bad.cycle[k] == 10 && bad.kind[k] == CycStep::Rest) bad.v[k] += 0.01 * (rng.generateDouble() - 0.5);
            if (bad.cycle[k] == 14) bad.qDischarge[k] /= 3, bad.eDischarge[k] /= 3;
        }
        in.data = bad;
        Result r = cycling(in, &det);
        QVERIFY(has(r, "spikes", Finding::Warning));
        QVERIFY(has(r, "scatters", Finding::Warning));
        QVERIFY(has(r, "less than half", Finding::Warning));
        QVERIFY(has(r, "noisy at rest", Finding::Warning));
        QVERIFY(det.rows[13].flagged && det.rows[4].flagged && det.rows[7].flagged && det.rows[9].flagged);
        QVERIFY(!det.rows[2].flagged);
    }
    void dqdvPeak() {
        const CyclerData d = sim(3, false, false);
        const QVector<Dqdv> q = dqdv(d, 2);
        QCOMPARE(q.size(), 2);
        // the simulated flatter stretch near half charge: a charge peak between 3.6 and 3.8 V
        double best = 0, at = 0;
        for (int b = 0; b < q[0].v.size(); ++b)
            if (q[0].v[b] > 3.5 && q[0].v[b] < 4.0 && q[0].dqdv[b] > best) best = q[0].dqdv[b], at = q[0].v[b];
        QVERIFY(at > 3.6 && at < 3.8);
    }
};

QTEST_GUILESS_MAIN(TestCycling)
#include "test_cycling.moc"
