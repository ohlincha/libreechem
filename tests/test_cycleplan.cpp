// Cycles and time left: the schedule's checks and text form, where the cycler's cycle counter puts a test in it, and
// the estimate on made-up tests with a known end (steady, fading, at a current not used yet, stopped, paused).
#include "core/cycleplan.h"

#include <QtTest>
#include <cmath>

using namespace echem;

class TestCyclePlan : public QObject {
    Q_OBJECT
    static PlanStep step(CycStep k, double current = 0, double seconds = 0) { return {k, false, false, 0, 0, current, seconds}; }
    static PlanStep loop(int start, int count) { return {CycStep::Other, true, false, start, count, 0, 0}; }
    static PlanStep end() { return {CycStep::Other, false, true, 0, 0, 0, 0}; }
    // rest, 3 formation cycles at 1, then `count` cycles at 2 with a rest between the halves
    static CyclePlan twoBlocks(int count) {
        return {step(CycStep::Rest, 0, 600), step(CycStep::CccvCharge, 1), step(CycStep::CcDischarge, 1), loop(2, 3),
                step(CycStep::CccvCharge, 2), step(CycStep::Rest, 0, 300), step(CycStep::CcDischarge, 2), loop(5, count), end()};
    }
    struct Place { int cycle, step; CycStep kind; };
    // every run of a schedule in order, with the cycler's counter: one up at each jump back
    static QVector<Place> places(const CyclePlan &p) {
        QVector<Place> out;
        QVector<int> done(p.size(), 0);
        int at = 0, cycle = 1;
        while (!p[at].end) {
            if (p[at].loop) {
                if (++done[at] < p[at].count) at = p[at].startStep - 1, ++cycle;
                else done[at] = 0, ++at;
                continue;
            }
            out << Place{cycle, at + 1, p[at].kind};
            ++at;
        }
        return out;
    }

private slots:
    void checksAndText() {
        const CyclePlan p = twoBlocks(100);
        QVERIFY(usablePlan(p));
        QCOMPARE(planFromText(planToText(p)), p);
        QVERIFY(planToText(p).endsWith(QStringLiteral("L5x100 E")));
        CyclePlan bad = p;
        bad.removeLast();                        // no end
        QVERIFY(!usablePlan(bad));
        bad = p, bad[7].count = 0;               // a loop without a number of times
        QVERIFY(!usablePlan(bad));
        bad = p, bad[3].startStep = 6;           // forwards
        QVERIFY(!usablePlan(bad));
        for (const char *t : {"", "nonsense", "1:2 E", "1:2:3 L9x5 E", "99:0:0 E", "1:nan:0 E", "1:2:3 L1x5"})
            QVERIFY2(planFromText(QString::fromLatin1(t)).isEmpty(), t);
        QCOMPARE(timeLeft({}, 1, 1, CycStep::Rest, 0, {}).state, TimeLeft::NoPlan);
    }

    // at every place of a steady test the cycles and the time left are the true ones
    void steadyEverywhere() {
        const CyclePlan p = twoBlocks(20);
        const auto all = places(p);
        QCOMPARE(all.size(), 1 + 3 * 2 + 20 * 3);
        const auto seconds = [&](const Place &x) { return p[x.step - 1].seconds > 0 ? p[x.step - 1].seconds : 7200.0 / p[x.step - 1].current; };
        double total = 0;
        for (const Place &x : all) total += seconds(x);
        double before = 0;
        QVector<StepRun> runs;
        for (int k = 0; k < all.size(); ++k) {
            const Place &x = all[k];
            const TimeLeft t = timeLeft(p, x.cycle, x.step, x.kind, 60, runs);
            int cycles = 0;
            for (int j = k + 1; j < all.size(); ++j) cycles += isCharge(all[j].kind);
            QCOMPARE(t.cycles, cycles);
            if (k < 3) QCOMPARE(t.state, TimeLeft::CyclesOnly);   // no charge and discharge finished yet
            else {
                QCOMPARE(t.state, TimeLeft::Estimated);
                QVERIFY2(std::abs(t.seconds - (total - before - 60)) < 1, qPrintable(QString::number(k)));
                QVERIFY(t.low <= t.seconds && t.seconds <= t.high && t.low >= 0);
            }
            QCOMPARE(t.state == TimeLeft::Estimated && t.newCurrents, k >= 3 && k < 10);
            before += seconds(x);
            runs << StepRun{x.step, x.kind, seconds(x), true};
        }
    }

    void loopInsideLoop() {
        // (charge, discharge) x 3, a slow charge and discharge, all of it x 4
        const CyclePlan p{step(CycStep::CcCharge, 2), step(CycStep::CcDischarge, 2), loop(1, 3), step(CycStep::CcCharge, 1),
                          step(CycStep::CcDischarge, 1), loop(1, 4), end()};
        const auto all = places(p);
        QCOMPARE(all.size(), 4 * (3 * 2 + 2));
        for (int k = 0; k < all.size(); ++k) {
            int cycles = 0;
            for (int j = k + 1; j < all.size(); ++j) cycles += isCharge(all[j].kind);
            QCOMPARE(timeLeft(p, all[k].cycle, all[k].step, all[k].kind, 0, {}).cycles, cycles);
        }
    }

    void dischargeFirst() {
        const CyclePlan p{step(CycStep::Rest, 0, 60), step(CycStep::CcDischarge, 1), step(CycStep::CcCharge, 1), loop(2, 5), end()};
        QCOMPARE(timeLeft(p, 1, 2, CycStep::CcDischarge, 0, {}).cycles, 4);
        QCOMPARE(timeLeft(p, 1, 3, CycStep::CcCharge, 0, {}).cycles, 4);
        QCOMPARE(timeLeft(p, 5, 3, CycStep::CcCharge, 0, {}).cycles, 0);
        QCOMPARE(cyclesLeftText(timeLeft(p, 5, 3, CycStep::CcCharge, 0, {})), QStringLiteral("last cycle"));
    }

    // cells that fade: each cycle shorter than the one before, fast at first
    void fading() {
        const int n = 200, now = 100;
        const CyclePlan p{step(CycStep::CcCharge, 1), step(CycStep::CcDischarge, 1), loop(1, n), end()};
        QVector<StepRun> runs;
        double left = 0, flat = 0;
        for (int c = 1; c <= n; ++c) {
            const double s = 36000 * std::pow(c, -0.3);
            if (c < now) runs << StepRun{1, CycStep::CcCharge, s, true} << StepRun{2, CycStep::CcDischarge, s, true}, flat = s;
            else left += 2 * s;
        }
        const TimeLeft t = timeLeft(p, now, 1, CycStep::CcCharge, 0, runs);
        QCOMPARE(t.state, TimeLeft::Estimated);
        QVERIFY2(std::abs(t.seconds / left - 1) < 0.03, qPrintable(QString::number(t.seconds / left)));
        QVERIFY(2 * flat * (n - now + 1) / left > 1.1);   // what assuming the last cycle's length would give
    }

    // no schedule: the running step and the end of the test from the last cycles; begun to listen in cycle 40
    void lastCyclesOnly_data() {
        QTest::addColumn<double>("fade");
        QTest::newRow("equal") << 0.0;
        QTest::newRow("fading") << 0.1;
        QTest::newRow("strongly fading") << 0.3;
    }
    void lastCyclesOnly() {
        QFETCH(double, fade);
        const int n = 200;
        const auto lasts = [&](int c, int s) { return s % 2 ? 600.0 : (s == 2 ? 7600 : 7200) * std::pow(c, -fade); };
        const auto kind = [](int s) { return s % 2 ? CycStep::Rest : s == 2 ? CycStep::CccvCharge : CycStep::CcDischarge; };
        double worstStep = 0, worstEnd = 0, early = 0;
        int inside = 0, all = 0;
        QVector<StepRun> runs;
        for (int c = 40; c <= n; ++c)
            for (int s = 1; s <= 4; ++s) {
                const double d = lasts(c, s), gone = 0.4 * d;
                const StepLeft l = stepLeft(s, kind(s), gone, runs);
                const TimeLeft t = timeLeftFromCycles(n, c, s, kind(s), gone, runs);
                QCOMPARE(t.cycles, n - c);
                QCOMPARE(l.known, c > 40);
                if (c == 40) QCOMPARE(t.state, TimeLeft::CyclesOnly);
                if (c > 42) {
                    double left = d - gone;
                    for (int s2 = s + 1; s2 <= 4; ++s2) left += lasts(c, s2);
                    for (int c2 = c + 1; c2 <= n; ++c2) for (int s2 = 1; s2 <= 4; ++s2) left += lasts(c2, s2);
                    QCOMPARE(t.state, TimeLeft::Estimated);
                    QVERIFY(t.fromCycles);
                    worstStep = std::max(worstStep, std::abs((l.low + l.high) / 2 / (d - gone) - 1));
                    if (n - c > 5) {
                        double &w = c < 50 ? early : worstEnd;   // after 3 to 9 cycles heard; after 10 and more
                        w = std::max(w, std::abs(t.seconds / left - 1));
                    }
                    ++all;
                    inside += left >= t.low - 1 && left <= t.high + 1;
                }
                runs << StepRun{s, kind(s), d, true, s % 2 ? 0 : 1e-3};
            }
        qInfo("step within %.1f %%, end within %.1f %% (first 10 cycles heard: %.1f %%), inside the range %d of %d", 100 * worstStep, 100 * worstEnd, 100 * early, inside, all);
        QVERIFY(worstStep < 0.03);
        QVERIFY(worstEnd < 0.12);
        QVERIFY(inside > 0.9 * all);
        QCOMPARE(timeLeftFromCycles(0, 50, 2, CycStep::CccvCharge, 0, runs).state, TimeLeft::NoPlan);
        QCOMPARE(timeLeftFromCycles(49, 50, 2, CycStep::CccvCharge, 0, runs).state, TimeLeft::NoPlan);   // the number is wrong
        QCOMPARE(cyclesLeftText(timeLeftFromCycles(50, 50, 2, CycStep::CccvCharge, 0, runs)), QStringLiteral("last cycle"));
    }

    void changedSchedule() {
        QVector<StepRun> runs;
        for (int c = 0; c < 10; ++c) runs << StepRun{1, CycStep::CcCharge, 7200, true, 1e-3} << StepRun{2, CycStep::CcDischarge, 7200, true, 1e-3};
        // twice the current: nothing until it has run once, then the new length
        QVERIFY(!stepLeft(1, CycStep::CcCharge, 600, runs + QVector<StepRun>{{1, CycStep::CcCharge, 600, false, 2e-3}}).known);
        runs << StepRun{1, CycStep::CcCharge, 3500, true, 2e-3} << StepRun{2, CycStep::CcDischarge, 3500, true, 2e-3};
        QCOMPARE(remainingText(stepLeft(1, CycStep::CcCharge, 500, runs).low, stepLeft(1, CycStep::CcCharge, 500, runs).high), QStringLiteral("50 min"));
        QVERIFY(!stepLeft(1, CycStep::CcDischarge, 500, runs).known);   // another kind of step in its place
        QVERIFY(!stepLeft(1, CycStep::CcCharge, 3600, runs).known);     // longer than ever: nothing to go by
        const TimeLeft t = timeLeftFromCycles(21, 12, 1, CycStep::CcCharge, 0, runs);
        QVERIFY(std::abs(t.seconds / 70000 - 1) < 0.02);
        QVERIFY(!stepLeft(1, CycStep::CcCharge, 10, {}).known);         // the first cycle
        QCOMPARE(remainingText(2.45 * 3600, 2.5 * 3600), QStringLiteral("2 h 30 min"));
        QCOMPARE(remainingText(2.1 * 3600, 2.6 * 3600), QStringLiteral("2 h 20 min"));
        QCOMPARE(remainingText(1370, 1390), QStringLiteral("23 min"));
        QCOMPARE(remainingText(5000, 5080), QStringLiteral("1 h 25 min"));
        QCOMPARE(remainingText(190000, 191600), QStringLiteral("2 d 5 h"));
        QCOMPARE(remainingText(39 * 86400.0, 43 * 86400.0), QStringLiteral("41 d"));
        QCOMPARE(remainingText(2 * 86400.0, 7 * 86400.0), QStringLiteral("2 to 7 d"));
        QCOMPARE(remainingText(10, 40), QStringLiteral("< 1 min"));
        QCOMPARE(remainingText(0, 300), QStringLiteral("< 5 min"));
    }

    void wrongPlace() {
        const CyclePlan p = twoBlocks(20);
        QCOMPARE(timeLeft(p, 1, 5, CycStep::CccvCharge, 0, {}).state, TimeLeft::NoMatch);   // the second block starts at cycle 3
        QCOMPARE(timeLeft(p, 3, 5, CycStep::CccvCharge, 0, {}).state, TimeLeft::CyclesOnly);
        QCOMPARE(timeLeft(p, 3, 5, CycStep::CcCharge, 0, {}).state, TimeLeft::NoMatch);     // another kind of step
        QCOMPARE(timeLeft(p, 23, 5, CycStep::CccvCharge, 0, {}).state, TimeLeft::NoMatch);  // beyond the end (cycle 22)
        QCOMPARE(timeLeft(p, 0, 1, CycStep::Rest, 0, {}).state, TimeLeft::NoMatch);
        QCOMPARE(timeLeft(p, 3, 8, CycStep::Other, 0, {}).state, TimeLeft::NoMatch);        // the loop step itself
        QCOMPARE(timeLeft(p, 5, 7, CycStep::Pause, 0, {}).state, TimeLeft::Paused);
        QCOMPARE(timeLeftText(timeLeft(p, 5, 7, CycStep::Pause, 0, {})), QString());
    }

    void unfinishedRunsAreNoMeasure() {
        const CyclePlan p{step(CycStep::CcCharge, 1), step(CycStep::CcDischarge, 1), loop(1, 10), end()};
        const QVector<StepRun> cut{{1, CycStep::CcCharge, 100, false}, {2, CycStep::CcDischarge, 3600, true}};
        QCOMPARE(timeLeft(p, 2, 1, CycStep::CcCharge, 0, cut).state, TimeLeft::CyclesOnly);
        CyclerData d;   // a charge cut short by a pause, then finished
        const auto add = [&](CycStep k, double st) {
            d.cycle << 1, d.step << 1, d.kind << k, d.stepT << st, d.t << d.t.size(), d.v << 3, d.i << 0, d.seq << d.seq.size() + 1;
        };
        add(CycStep::CcCharge, 0), add(CycStep::CcCharge, 900), add(CycStep::Pause, 0), add(CycStep::CcCharge, 900), add(CycStep::CcCharge, 7200), add(CycStep::Rest, 0);
        const auto runs = stepRuns(d);
        QCOMPARE(runs.size(), 4);
        QVERIFY(!runs[0].complete && runs[2].complete);
        QCOMPARE(runs[2].seconds, 7200.0);
    }

    void texts() {
        QCOMPARE(durationText(20), QStringLiteral("1 min"));
        QCOMPARE(durationText(1500), QStringLiteral("25 min"));
        QCOMPARE(durationText(14 * 3600), QStringLiteral("14 h"));
        QCOMPARE(durationText(3.24 * 86400), QStringLiteral("3.2 days"));
        TimeLeft t;
        QCOMPARE(timeLeftText(t), QString());
        t = {TimeLeft::Estimated, 34, 12 * 86400., 11 * 86400., 13 * 86400., false};
        QCOMPARE(timeLeftText(t), QStringLiteral("12 d"));
        QCOMPARE(cyclesLeftText(t), QStringLiteral("34 cycles"));
        t.low = 8 * 86400., t.high = 16 * 86400.;
        QCOMPARE(timeLeftText(t), QStringLiteral("12 d"));
    }
};

QTEST_GUILESS_MAIN(TestCyclePlan)
#include "test_cycleplan.moc"
