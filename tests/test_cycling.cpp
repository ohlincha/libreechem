// Battery cycling: the analysis on a simulated cell (known fade, first-cycle loss, a pause, a rate block), our own
// record file round trip, joining two files of one cell, dQ/dV.
#include "core/cycfile.h"
#include "core/cycling.h"
#include "core/cyclesim.h"

#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>
#include <functional>
#include <random>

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
    // a hand-made test: per cycle the charge and discharge passed (Ah) at a current (A); five records per half
    struct Cyc { double qc, qd, i; };
    static CyclerData cells(const QVector<Cyc> &cs, double massG = 0, const QString &remarks = {}) {
        CyclerData d;
        d.activeMassG = massG;
        d.remarks = remarks;
        double t = 0;
        int stepCount = 0;
        auto rec = [&](int cyc, int step, CycStep k, double st, double v, double i, double qc, double qd) {
            d.cycle << cyc, d.step << step, d.stepCount << stepCount, d.kind << k, d.t << t, d.stepT << st, d.v << v, d.i << i;
            d.qCharge << qc, d.qDischarge << qd, d.eCharge << qc * 3.7, d.eDischarge << qd * 3.5;
        };
        for (int c = 0; c < cs.size(); ++c) {
            const Cyc &x = cs[c];
            ++stepCount;
            rec(c + 1, 1, CycStep::Rest, 0, 3.0, 0, 0, 0);
            t += 60;
            rec(c + 1, 1, CycStep::Rest, 60, 3.0, 0, 0, 0);
            ++stepCount;
            const double tc = x.qc / x.i * 3600;
            for (int k = 0; k <= 4; ++k) {
                if (k) t += tc / 4;
                rec(c + 1, 2, CycStep::CcCharge, tc * k / 4, 3.4 + 0.2 * k, x.i, x.qc * k / 4, 0);
            }
            ++stepCount;
            t += 60;
            rec(c + 1, 3, CycStep::Rest, 60, 4.1, 0, 0, 0);
            ++stepCount;
            const double td = x.qd / x.i * 3600;
            for (int k = 0; k <= 4; ++k) {
                if (k) t += td / 4;
                rec(c + 1, 4, CycStep::CcDischarge, td * k / 4, 3.9 - 0.2 * k, -x.i, 0, x.qd * k / 4);
            }
        }
        return d;
    }
    static bool has(const Result &r, const char *t, Finding::Level lv) {
        for (const Finding &f : r.findings)
            if (f.level == lv && f.text.contains(QString::fromUtf8(t))) return true;
        return false;
    }
    static bool hasValue(const Result &r, const char *t) {
        for (const Quantity &q : r.values)
            if (q.name.contains(QString::fromUtf8(t))) return true;
        return false;
    }
    // CCCV cycles at 1 mA (discharge at `out` mA): per cycle the discharge capacity (mAh) and the charge's share at 4.3 V
    static CyclerData cccv(const QVector<QPair<double, double>> &cs, double out = 1) {
        CyclerData d;
        double t = 0;
        int count = 0;
        const auto rec = [&](int c, int step, CycStep k, double st, double v, double i, double q) {
            d.cycle << c, d.step << step, d.stepCount << count, d.kind << k, d.t << t + st, d.stepT << st, d.v << v, d.i << i / 1e3;
            d.qCharge << (i > 0 ? q / 1e3 : 0), d.qDischarge << (i < 0 ? q / 1e3 : 0), d.eCharge << 0, d.eDischarge << 0;
        };
        for (int c = 1; c <= cs.size(); ++c) {
            const double q = cs[c - 1].first, qCc = q * (1 - cs[c - 1].second), tCc = qCc * 3600, tCv = (q - qCc) * 4 * 3600;
            ++count;
            rec(c, 1, CycStep::Rest, 0, 3.4, 0, 0), rec(c, 1, CycStep::Rest, 60, 3.4, 0, 0);
            t += 60, ++count;
            rec(c, 2, CycStep::CccvCharge, 1, 3.7, 1, 0);
            rec(c, 2, CycStep::CccvCharge, 1 + tCc, 4.3, 1, qCc);
            for (int k = 1; k <= 10; ++k) rec(c, 2, CycStep::CccvCharge, 1 + tCc + tCv * k / 10, 4.3, std::pow(0.7, k), qCc + (q - qCc) * k / 10);
            t += 1 + tCc + tCv, ++count;
            rec(c, 3, CycStep::Rest, 0, 4.1, 0, 0), rec(c, 3, CycStep::Rest, 60, 4.1, 0, 0);
            t += 60, ++count;
            for (int k = 0; k <= 5; ++k) rec(c, 4, CycStep::CcDischarge, 1 + q / out * 3600 * k / 5, 3.82 - 0.1 * k, -out, q * k / 5);
            t += 1 + q / out * 3600;
        }
        return d;
    }
    static QString textOf(const Result &r, const char *t) {
        for (const Finding &f : r.findings)
            if (f.text.contains(QString::fromUtf8(t))) return f.text;
        return {};
    }
private slots:
    // most of the charge at constant voltage: retention may be resistance; ordinary CCCV cells give no such warning
    void chargeAtConstantVoltage() {
        const auto run = [](double from, double to, double fade, double out = 1.0) {
            QVector<QPair<double, double>> cs;
            for (int c = 0; c < 40; ++c) cs << qMakePair(3 * std::pow(fade, c / 39.0), from + (to - from) * c / 39);
            CyclingInput in;
            in.data = cccv(cs, out);
            return cycling(in);
        };
        Result r = run(0.6, 0.97, 0.25);
        const QString t = textOf(r, "Capacity and retention at 1 mA may largely reflect resistance");
        QVERIFY(!t.isEmpty());
        QVERIFY2(t.contains(QStringLiteral("95 % of the charge")) && t.contains(QStringLiteral("cycles 36–40")) && t.contains(QStringLiteral("almost at once")), qPrintable(t));
        QVERIFY2(t.contains(QStringLiteral("61 % in cycles 1–3")), qPrintable(t));
        QVERIFY2(t.contains(QStringLiteral("DC resistance, 280 Ω, takes 0.28 V")), qPrintable(t));
        QVERIFY(has(r, "Capacity and retention at", Finding::Warning));
        QVERIFY(hasValue(r, "Charge at constant voltage, cycles 36–40"));
        for (const Finding &f : r.findings)
            if (f.text == t) QVERIFY(f.advice.contains(QStringLiteral("0.1 mA")) && f.advice.contains(QStringLiteral("If most of the capacity returns")));
        QVERIFY(!run(0.95, 0.95, 0.25).findings.isEmpty());
        QVERIFY(textOf(run(0.95, 0.95, 0.25), "constant voltage").contains(QStringLiteral("as in cycles")));
        // ordinary cells: a few per cent; a fast-charged cell 30 %; steady
        for (double share : {0.01, 0.05, 0.11, 0.3, 0.45}) QVERIFY2(textOf(run(share, share, 0.8), "constant voltage").isEmpty(), qPrintable(QString::number(share)));
        QVERIFY(textOf(run(0.05, 0.12, 0.8), "constant voltage").isEmpty());
        {   // one record of too high a current at the start of the charge is no constant voltage
            CyclingInput in;
            QVector<QPair<double, double>> cs(20, qMakePair(3.0, 0.05));
            in.data = cccv(cs);
            for (int k = 1; k < in.data.size(); ++k)
                if (in.data.kind[k] == CycStep::CccvCharge && in.data.kind[k - 1] == CycStep::Rest) in.data.i[k] *= 1.3, in.data.v[k + 1] = 4.25;
            QVERIFY(textOf(cycling(in), "constant voltage").isEmpty());
        }
        // the current of the charge raised half way: more at constant voltage because of that, not of the cell
        {
            QVector<QPair<double, double>> cs;
            for (int c = 0; c < 40; ++c) cs << qMakePair(3.0, c < 20 ? 0.05 : 0.4);
            CyclingInput in;
            in.data = cccv(cs);
            for (int k = 0; k < in.data.size(); ++k)
                if (in.data.cycle[k] > 20 && in.data.i[k] > 0) in.data.i[k] *= 2;
            QVERIFY(textOf(cycling(in), "constant voltage").isEmpty());
            for (auto &k : in.data.kind)   // constant power: the current falls as the voltage rises, nothing is held
                if (k == CycStep::CccvCharge) k = CycStep::CpCharge;
            QVERIFY(textOf(cycling(in), "constant voltage").isEmpty());
        }
        // growing: a note
        r = run(0.05, 0.4, 0.6);
        QVERIFY(has(r, "A change in capacity may in part be growing resistance", Finding::Note));
        // discharged much slower than charged: the capacity stands
        r = run(0.7, 0.7, 0.9, 0.2);
        QVERIFY(has(r, "The discharge capacity at 0.2 mA stands", Finding::Note));
        QVERIFY(textOf(r, "Capacity and retention at").isEmpty());
    }

    // one cycle lies, two lie
    void pluralOfCycles() {
        QVector<Cyc> cs;
        for (int c = 0; c < 40; ++c) cs << Cyc{2e-3 * (1 - 0.002 * c), 1.99e-3 * (1 - 0.002 * c + 0.0005 * std::sin(3 * c)), 1e-3};
        const auto run = [&](QVector<int> at, double by) {
            auto off = cs;
            for (int k : at) off[k].qd *= by;
            CyclingInput in;
            in.data = cells(off);
            return cycling(in);
        };
        QVERIFY(has(run({30}, 0.992), "Cycle 31 lies far off", Finding::Warning));
        QVERIFY(has(run({20, 30}, 0.992), "Cycles 21 and 31 lie far off", Finding::Warning));
        QVERIFY(has(run({30}, 0.4), "Cycle 31 delivered less than half its", Finding::Warning));
        QVERIFY(has(run({20, 30}, 0.4), "Cycles 21, 31 delivered less than half their", Finding::Warning));
    }

    // only the cycles that are off, not their neighbours; a step or noise is no single cycle off the trend
    void offTheFadeTrend() {
        const auto outliers = [](const QVector<double> &retention) {
            QVector<Cyc> cs;
            for (double q : retention) cs << Cyc{2e-3 * q, 1.99e-3 * q, 1e-3};
            CyclingInput in;
            in.data = cells(cs);
            CyclingDetail det;
            const Result r = cycling(in, &det);
            [&] { QCOMPARE(has(r, "off the fade trend", Finding::Warning), !det.outliers.isEmpty()); }();
            return det.outliers;
        };
        const auto fade = [](int n, double noise, const std::function<double(int)> &shape) {
            QVector<double> y;
            for (int c = 1; c <= n; ++c) y << shape(c) + noise * std::sin(3.0 * c) * std::cos(1.7 * c * c);
            return y;
        };
        using Cycles = QVector<int>;
        const auto linear = [](int c) { return 1 - 0.002 * c; };
        const auto steep = [](int c) { return 1 - 0.05 * std::sqrt(double(c)); };
        const auto knee = [](int c) { return 1 - 0.001 * c - 0.3 * std::pow(c / 40.0, 8); };
        for (const auto &shape : {std::function<double(int)>(linear), std::function<double(int)>(steep), std::function<double(int)>(knee)})
            for (double noise : {0.0, 0.0004, 0.002}) {
                const QVector<double> good = fade(40, noise, shape);
                QCOMPARE(outliers(good), Cycles{});
                for (double by : {0.3, 0.7, 0.95, 1.05}) {   // one cycle, two and three in a row, two apart
                    for (const Cycles &at : {Cycles{20}, Cycles{20, 21}, Cycles{20, 21, 22}, Cycles{20, 22}, Cycles{12, 25}}) {
                        if (by > 1 && at.size() > 2) continue;   // three high in a row read as activation: the reference moves
                        auto y = good;
                        for (int c : at) y[c - 1] *= by;
                        const Cycles found = outliers(y);
                        if (found != at) qWarning() << "noise" << noise << "by" << by << "at" << at << "found" << found;
                        QCOMPARE(found, at);
                    }
                }
                {   // two unequal ones
                    auto y = good;
                    y[19] *= 0.4, y[20] *= 0.9;
                    QCOMPARE(outliers(y), (Cycles{20, 21}));
                }
                for (double by : {0.97, 0.9, 0.7, 1.05}) {   // a step to another level is no outlier
                    auto y = good;
                    for (int c = 21; c <= 40; ++c) y[c - 1] *= by;
                    QCOMPARE(outliers(y), Cycles{});
                }
            }
        const auto low = [&](const QVector<double> &good, const Cycles &at, double by, const char *what) {
            auto y = good;
            for (int c : at) y[c - 1] -= by;
            const Cycles found = outliers(y);
            if (found != at) qWarning() << what << good.size() << "cycles, by" << by << "at" << at << "found" << found;
            return found == at;
        };
        bool ok = true;
        for (double noise : {0.0, 0.0004, 0.002})   // a short test: the low cycles are a large part of it
            for (int n : {9, 10, 12})
                for (const Cycles &at : {Cycles{5}, Cycles{5, 6}, Cycles{5, 6, 7}}) ok &= low(fade(n, noise, linear), at, 0.1, "short");
        // in the bend of a knee, and near the ends
        for (const Cycles &at : {Cycles{28}, Cycles{31}, Cycles{36}, Cycles{37}, Cycles{27, 28}, Cycles{33, 34}, Cycles{27, 28, 29}, Cycles{31, 32, 33}})
            for (double by : {0.05, 0.1, 0.3}) {
                if (at.size() == 3 && at[0] == 31 && by < 0.1) continue;   // three in a row, 5 % low, where the knee falls 5 % too: not told apart
                ok &= low(fade(40, 0.0004, knee), at, by, "knee");
            }
        for (const Cycles &at : {Cycles{4}, Cycles{38}, Cycles{37, 38}})
            for (double by : {0.02, 0.1, -0.02}) ok &= low(fade(40, 0.0004, linear), at, by, "ends");
        for (int c = 32; c <= 38; ++c) ok &= low(fade(40, 0.0004, knee), {c}, 0.025, "steep part of the knee");
        {   // two good cycles between two stretches of four low ones
            QVector<double> y(40, 1.0);
            for (int c : {13, 14, 15, 16, 19, 20, 21, 22}) y[c - 1] = 0.9;
            const Cycles between = outliers(y);
            QVERIFY2(between.isEmpty(), qPrintable(QDebug::toString(between)));
        }
        {   // good cycles between stretches of low ones, near the start and further on
            const auto levels = [&](const Cycles &at) {
                QVector<double> y(40, 1.0);
                for (int c : at) y[c - 1] = 0.9;
                return outliers(y);
            };
            for (const Cycles &at : {Cycles{5, 6, 7, 8, 11, 12, 13, 14}, Cycles{10, 11, 12, 13, 14, 16, 17, 18, 19, 20}, Cycles{10, 11, 12, 13, 14, 17, 18, 19, 20, 21}})
                for (int c : levels(at)) QVERIFY2(at.contains(c), qPrintable(QString::number(c)));
        }
        {   // a step of six cycles beside two pairs: the pairs at most
            auto y = fade(40, 0.0004, linear);
            for (int c : {10, 11, 13, 14}) y[c - 1] -= 0.05;
            for (int c = 20; c <= 25; ++c) y[c - 1] -= 0.1;
            for (int c : outliers(y)) QVERIFY2(QVector<int>({10, 11, 13, 14}).contains(c), qPrintable(QString::number(c)));
        }
        // pairs with one good cycle between
        for (const auto &shape : {std::function<double(int)>(linear), std::function<double(int)>([](int) { return 1.0; })})
            for (const Cycles &at : {Cycles{20, 21, 23, 24}, Cycles{20, 21, 23}, Cycles{20, 22, 24}})
                for (double by : {0.02, 0.1}) ok &= low(fade(40, 0.0004, shape), at, by, "pairs");
        // four in a row are a level of their own; the good cycles beside them are never named
        for (const auto &shape : {std::function<double(int)>(linear), std::function<double(int)>(knee)}) {
            auto y = fade(40, 0.0004, shape);
            for (int c = 20; c <= 23; ++c) y[c - 1] -= c == 21 ? 0.12 : 0.1;
            const Cycles lower = outliers(y);
            QVERIFY(lower.isEmpty() || lower == Cycles{21});
            for (int c = 24; c <= 40; ++c) y[c - 1] += 0.1;
            const Cycles stepped = outliers(y);
            QVERIFY(stepped.isEmpty() || stepped == Cycles{21});
        }
        {
            auto y = fade(40, 0.0, knee);
            for (int c = 30; c <= 40; ++c) y[c - 1] += 0.1;
            QCOMPARE(outliers(y), Cycles{});
        }
        QVERIFY(ok);
        // random scatter of 0.5 %: a false alarm is rare
        std::mt19937 rng(20261222);
        const auto normal = [&] {   // the same on every platform (std::normal_distribution is not)
            const double u = (rng() + 1.0) / 4294967297.0, v = rng() / 4294967296.0;
            return std::sqrt(-2 * std::log(u)) * std::cos(2 * M_PI * v);
        };
        for (int n : {9, 12, 40, 100}) {
            int alarms = 0;
            for (int run = 0; run < 200; ++run) {
                QVector<double> y;
                for (int c = 1; c <= n; ++c) y << 1 - 0.002 * c + 0.005 * normal();
                alarms += !outliers(y).isEmpty();
            }
            qInfo() << n << "cycles:" << alarms << "of 200 with a false alarm";
            QVERIFY(alarms <= 10);
        }
    }

    // Tian et al.'s rate equation: the fit recovers Qm, tau and n from capacities at six rates (Ah, A)
    void rateCapabilityFit() {
        const double qm = 1.5e-3, tau = 0.2, n = 0.5;
        QVector<CyclingDetail::RateLevel> lv;
        for (double r : {0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0}) {
            const double q = CyclingDetail::rateModel(r, qm, tau, n) * (1 + 0.002 * std::sin(13 * r));
            CyclingDetail::RateLevel l;
            l.i = r * q;   // measured rate R = I / Q
            l.mean = q;
            lv << l;
        }
        const auto f = fitRateCapability(lv);
        QVERIFY(f.ok);
        QVERIFY2(std::abs(f.qm / qm - 1) < 0.02, qPrintable(QString::number(f.qm)));
        QVERIFY2(std::abs(f.tau / tau - 1) < 0.1, qPrintable(QString::number(f.tau)));
        QVERIFY2(std::abs(f.n - n) < 0.05, qPrintable(QString::number(f.n)));
        QVERIFY(f.tauErr > 0 && f.tauErr < 0.2 * f.tau);
    }
    void analysis() {
        CyclingInput in;
        in.data = sim(30, true, true);
        in.massG = 0.012;
        CyclingDetail det;
        const Result r = cycling(in, &det);
        QVERIFY(r.reportable());
        QCOMPARE(det.rows.size(), 30);
        QVERIFY(std::abs(det.rows[0].ce - 0.88) < 0.01);              // the simulated first-cycle loss
        QVERIFY2(std::abs(det.fadePerCycle - 0.0012) < 0.0003, qPrintable(QString::number(det.fadePerCycle) + " breaks " + QString::number(det.rateBreaks.size()) + " ref " + QString::number(det.referenceCycle)));   // the simulated fade (0.12 %/cycle)
        QCOMPARE(det.gaps.size(), 1);
        QCOMPARE(det.gaps[0].cycle, 12);
        QCOMPARE(det.rateBreaks, (QVector<int>{21, 26}));
        QVERIFY(!std::isfinite(det.rows[22].retention));                 // a cycle at twice the current: no retention
        bool perRate = false;
        for (const Quantity &q : r.values) perRate |= q.name.contains(QStringLiteral(" mA"));
        QVERIFY(perRate);
    }
    void loneFirstDischarge() {
        // BTS's cycle 1 is often only the first discharge of a cell built charged; the cycles after it run charge ->
        // discharge, so the capacity is the discharge's
        const CyclerData full = cells({{1e-3, 0.99e-3, 5e-4}, {1e-3, 0.98e-3, 5e-4}, {1e-3, 0.97e-3, 5e-4},
                                       {1e-3, 0.96e-3, 5e-4}, {1e-3, 0.95e-3, 5e-4}});
        CyclerData d;
        for (int k = 0; k < full.size(); ++k) {
            if (full.cycle[k] == 1 && full.kind[k] == CycStep::CcCharge) continue;
            d.cycle << full.cycle[k], d.step << full.step[k], d.stepCount << full.stepCount[k], d.kind << full.kind[k];
            d.t << full.t[k], d.stepT << full.stepT[k], d.v << full.v[k], d.i << full.i[k];
            d.qCharge << full.qCharge[k], d.qDischarge << full.qDischarge[k], d.eCharge << full.eCharge[k], d.eDischarge << full.eDischarge[k];
        }
        CyclingInput in;
        in.data = d;
        CyclingDetail det;
        const Result r = cycling(in, &det);
        QVERIFY(!det.rows.first().complete);
        QVERIFY(det.chargeFirst);
        QVERIFY(hasValue(r, "Discharge capacity, cycle 2"));
        QVERIFY(!hasValue(r, "Charge capacity, cycle"));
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
        QVERIFY(cycleSteps(d, det, false).last().open);
    }
    void cycleStepTree() {
        CyclingInput in;
        in.data = cells({{0.002, 0.0018, 0.001}, {0.002, 0.0021, 0.001}}, 0.01);
        in.data.stepCount.clear();  // older files can lack a cumulative step index
        in.running = true;
        CyclingDetail detail;
        cycling(in, &detail);
        auto rows = cycleSteps(in.data, detail, in.running);
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows[0].cycle, 1);
        QVERIFY(!rows[0].open);
        QCOMPARE(rows[0].steps.size(), 4);
        QCOMPARE(rows[0].steps[0].kind, CycStep::Rest);
        QCOMPARE(rows[0].steps[0].duration, 60.0);
        const auto &charge = rows[0].steps[1];
        QCOMPARE(charge.number, 2);
        QCOMPARE(charge.first, 2);
        QCOMPARE(charge.last, 6);
        QCOMPARE(charge.kind, CycStep::CcCharge);
        QCOMPARE(charge.chargeAh, 0.002);
        QCOMPARE(charge.dischargeAh, 0.0);
        QCOMPARE(charge.startV, 3.4);
        QCOMPARE(charge.endV, 4.2);
        QCOMPARE(rows[0].chargeAh, 0.002);
        QCOMPARE(rows[0].dischargeAh, 0.0018);
        QCOMPARE(rows[0].chargeTime, 7200.0);
        QCOMPARE(rows[0].dischargeTime, 6480.0);
        QCOMPARE(rows[0].ce, 0.9);
        QVERIFY(rows[1].open);
        QCOMPARE(rows[1].dischargeAh, 0.0021);
        QVERIFY(std::isnan(rows[1].ce));
        QVERIFY(std::isnan(detail.rows[1].ce));

        // A newly started rest-only cycle gets its own row and leaves the preceding CE intact.
        in.data.cycle << 3;
        in.data.kind << CycStep::Rest;
        in.data.step << 1;
        in.data.stepT << 1;
        in.data.t << in.data.t.last() + 1;
        in.data.v << 3.2;
        in.data.i << 0;
        cycling(in, &detail);
        rows = cycleSteps(in.data, detail, in.running);
        QCOMPARE(rows.size(), 3);
        QVERIFY(std::isfinite(rows[1].ce));
        QVERIFY(rows.last().open);
        QCOMPARE(rows.last().steps.size(), 1);
        QVERIFY(std::isnan(rows.last().ce));
    }

    void repeatedStepsWithoutCounter() {
        CyclerData d;
        d.cycle = {4, 4, 4, 4, 5};
        d.kind.fill(CycStep::CcCharge, 5);
        d.step.fill(2, 5);
        d.stepT = {0, 60, 0, 60, 90};
        d.v = {3.1, 3.2, 3.3, 3.4, 3.5};
        d.qCharge = {0, 0.001, 0, 0.002, 0.003};
        const auto rows = cycleSteps(d, {}, true);
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows[0].steps.size(), 2);
        QCOMPARE(rows[0].steps[0].last, 1);
        QCOMPARE(rows[0].steps[1].first, 2);
        QCOMPARE(rows[0].chargeAh, 0.003);
        QCOMPARE(rows[0].chargeTime, 120.0);
        QCOMPARE(rows[1].steps.size(), 1);
        QVERIFY(rows[1].open);
    }

    void mixedKindsAndMissingTimes() {
        CyclerData d;
        d.cycle.fill(1, 4);
        d.step.fill(2, 4);
        d.stepCount.fill(1, 4);
        d.kind = {CycStep::CcCharge, CycStep::CcCharge, CycStep::CcDischarge, CycStep::Pulse};
        d.stepT.fill(kNaN, 4);
        d.t = {5, 65, 75, 95};
        d.v = {3.1, 3.2, 3.1, 3.2};
        d.i = {0.005, 0.005, -0.005, -0.005};
        d.qCharge = {0, 0.001, 0.001, 0.001};
        d.qDischarge = {0, 0, 0.0009, 0.0001};
        CyclingDetail detail;
        CyclingInput in;
        in.data = d;
        cycling(in, &detail);
        const auto tree = cycleSteps(d, detail, false);
        QCOMPARE(tree.first().steps.size(), 3);
        QCOMPARE(tree.first().chargeTime, 60.0);
        QCOMPARE(tree.first().steps.last().dischargeAh, 0.0001);
        QCOMPARE(voltageProfile(d, 1).size(), 2);
        in.data.t.removeLast();
        QVERIFY(blocks(cycling(in).findings));
        QVERIFY(voltageProfile(in.data, 1).isEmpty());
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
    void referenceAfterFormation() {
        QVector<Cyc> cs{{1.0e-3, 0.55e-3, 1e-4}};   // formation: 55 % coulombic efficiency
        for (int c = 0; c < 30; ++c) cs << Cyc{0.62e-3 * (1 - 0.003 * c), 0.60e-3 * (1 - 0.003 * c), 1e-4};
        CyclingInput in;
        in.data = cells(cs);
        CyclingDetail det;
        Result r = cycling(in, &det);
        QCOMPARE(det.referenceCycle, 2);
        QVERIFY(has(r, "first complete cycle after formation", Finding::Note));
        QVERIFY(std::abs(det.rows[1].retention - 1) < 1e-9);
        in.referenceCycle = 1;   // chosen by the user: kept
        cycling(in, &det);
        QCOMPARE(det.referenceCycle, 1);
        // a cell that starts charged (first cycle above 105 %): the next cycle is the reference
        cs[0] = Cyc{0.1e-3, 0.6e-3, 1e-4};
        in.data = cells(cs);
        in.referenceCycle = 0;
        r = cycling(in, &det);
        QCOMPARE(det.referenceCycle, 2);
    }
    void shortCycleSameCurrentOnly() {
        QVector<Cyc> cs;
        for (int c = 0; c < 8; ++c) cs << Cyc{1.0e-3, 0.99e-3, 1e-4};
        for (int c = 0; c < 8; ++c) cs << Cyc{0.3e-3, 0.297e-3, 1e-3};   // ten times the current: a third of the capacity
        for (int c = 0; c < 8; ++c) cs << Cyc{1.0e-3, 0.99e-3, 1e-4};
        CyclingInput in;
        in.data = cells(cs);
        CyclingDetail det;
        Result r = cycling(in, &det);
        QCOMPARE(det.rateBreaks, (QVector<int>{9, 17}));
        QVERIFY(!has(r, "less than half", Finding::Warning));
        QVERIFY(!has(r, "capacity changes by", Finding::Note));
        cs[11] = Cyc{0.3e-3, 0.1e-3, 1e-3};   // a real short cycle inside the fast block
        in.data = cells(cs);
        r = cycling(in, &det);
        QVERIFY(has(r, "Cycle 12 delivered less than half", Finding::Warning));
    }
    void jumpsIgnoreSettling() {
        QVector<Cyc> cs;
        for (int c = 0; c < 8; ++c) cs << Cyc{1.0e-3, 0.99e-3, 1e-4};
        cs << Cyc{0.5e-3, 0.40e-3, 5e-4} << Cyc{0.5e-3, 0.45e-3, 5e-4} << Cyc{0.5e-3, 0.495e-3, 5e-4};   // settling after the change
        for (int c = 0; c < 6; ++c) cs << Cyc{0.5e-3, 0.495e-3, 5e-4};
        CyclingInput in;
        in.data = cells(cs);
        CyclingDetail det;
        Result r = cycling(in, &det);
        QVERIFY(!has(r, "capacity changes by", Finding::Note));
        cs[14] = Cyc{0.5e-3, 0.44e-3, 5e-4};   // a jump in the middle of the stretch
        in.data = cells(cs);
        r = cycling(in, &det);
        QVERIFY(has(r, "from cycle 14 to 15", Finding::Note));
    }
    // channel 37-1-5 (a coin cell, 77 cycles at one current): cycles 1-13 as the cycler reported them, the rest read
    // off its capacity plot. Formation-steep start, slow fade, a bump near cycle 40, below 80 % of cycle 2 from about 31
    static QVector<Cyc> channel3715() {
        const double qd[] = {2.136, 1.046, 0.9833, 0.9549, 0.9330, 0.9174, 0.9069, 0.9002, 0.8968, 0.8894, 0.8848, 0.8782, 0.8741};
        const double qc[] = {0, 1.124, 1.000, 0.9588, 0.9341, 0.9169, 0.9032, 0.8965, 0.8903, 0.8873, 0.8799, 0.8753, 0.8702};
        QVector<Cyc> cs;
        for (int k = 0; k < 13; ++k) cs << Cyc{qc[k] * 1e-3, qd[k] * 1e-3, 1.4e-4};
        const QVector<QPair<int, double>> at{{13, 0.8741}, {20, 0.8545}, {25, 0.847}, {30, 0.839}, {34, 0.829}, {36, 0.829}, {40, 0.834},
                                             {45, 0.832}, {50, 0.826}, {55, 0.822}, {58, 0.821}, {60, 0.813}, {65, 0.808}, {70, 0.807},
                                             {77, 0.8038}};
        for (int c = 14; c <= 77; ++c) {
            int j = 0;
            while (at[j + 1].first < c) ++j;
            const double f = double(c - at[j].first) / (at[j + 1].first - at[j].first);
            const double d = (at[j].second + f * (at[j + 1].second - at[j].second) + 0.0008 * std::sin(c * 2.3)) * 1e-3;
            cs << Cyc{0.997 * d, d, 1.4e-4};
        }
        return cs;
    }
    void channel3715Fade() {
        CyclingInput in;
        in.data = cells(channel3715());
        CyclingDetail det;
        Result r = cycling(in, &det);
        QCOMPARE(det.referenceCycle, 2);
        QCOMPARE(det.outliers, QVector<int>{});                // the steep start is the trend, not an outlier
        QVERIFY(!has(r, "off the fade trend", Finding::Warning));
        // the average loss since cycle 2: (1 − 0.769) / 75 ≈ 0.31 %, reported as a negative change with its range
        QVERIFY(hasValue(r, "Capacity change per cycle, cycles 2–77"));
        QVERIFY(std::abs(det.fadePerCycle - 0.0031) < 0.0002);
        QVERIFY(det.cyclesTo80 >= 30 && det.cyclesTo80 <= 34);   // 80 % of 1.046 mAh = 0.837 mAh, crossed near cycle 31
        // a real outlier in the slow part is still found
        QVector<Cyc> cs = channel3715();
        cs[49].qd *= 0.95;
        in.data = cells(cs);
        r = cycling(in, &det);
        QCOMPARE(det.outliers, QVector<int>{50});
    }
    void rateTestFade() {
        // ten cycles each at 0.11, 0.2, 0.4, 0.8, 1.5, 3 mA, then 0.11 mA again, recovering: fade only within one
        // current, never across the rate steps; a recovering stretch is a rise
        QVector<Cyc> cs;
        const double cur[] = {0.11e-3, 0.2e-3, 0.4e-3, 0.8e-3, 1.5e-3, 3e-3};
        const double q0[] = {1.10, 0.95, 0.84, 0.72, 0.58, 0.40};
        for (int b = 0; b < 6; ++b)
            for (int c = 0; c < 10; ++c) cs << Cyc{q0[b] * 1e-3, q0[b] * (1 - 0.002 * c) * 1e-3, cur[b]};
        for (int c = 0; c < 11; ++c) cs << Cyc{1.0e-3, (0.99 + 0.0035 * c) * 1e-3, 0.11e-3};
        CyclingInput in;
        in.data = cells(cs);
        CyclingDetail det;
        Result r = cycling(in, &det);
        QVERIFY(hasValue(r, "Capacity change per cycle, cycles 62–71"));
        QVERIFY(det.fadePerCycle < 0);                         // capacity rises in that stretch: a positive change
        for (double c : det.fitCycles) QVERIFY(c >= 62);
        QVERIFY(!hasValue(r, "fit, extrapolated"));
    }
    void poorEfficiencyAtOneCurrent() {
        // batch 3: CE about 90 % at the slow current, near 100 % at the fast ones; a warning about the slow current
        QVector<Cyc> cs;
        for (int b = 0; b < 3; ++b) {
            for (int c = 0; c < 10; ++c) cs << Cyc{1.0e-3, 0.9e-3, 0.05e-3};
            for (int c = 0; c < 10; ++c) cs << Cyc{0.8e-3, 0.8e-3, 0.4e-3};
        }
        CyclingInput in;
        in.data = cells(cs);
        CyclingDetail det;
        Result r = cycling(in, &det);
        QVERIFY(has(r, "Coulombic efficiency is poor at 0.05 mA", Finding::Warning));
        QVERIFY(!det.transitions.isEmpty());
        for (const auto &t : det.transitions) QVERIFY(det.rateBreaks.contains(t.cycle));
    }
    void activationThenFade() {
        // 24-2-8: cycle 1 formation (CE 84 %), the capacity rises 0.2514 -> 0.256 by cycle 15, then fades slowly; no
        // outliers, reference at the top of the rise, fade from there
        QVector<Cyc> cs;
        cs << Cyc{0.2954e-3, 0.2483e-3, 0.02e-3};
        const double early[] = {0.2514, 0.2527, 0.2536, 0.2540, 0.2544, 0.2547, 0.2549, 0.2551, 0.2553, 0.2555};
        for (double q : early) cs << Cyc{q * 1.08e-3, q * 1e-3, 0.02e-3};
        for (int c = 12; c <= 16; ++c) cs << Cyc{0.2765e-3, (0.2555 + 0.0001 * (c - 11)) * 1e-3, 0.02e-3};
        for (int c = 17; c <= 91; ++c) cs << Cyc{0.27e-3, (0.2560 - 0.00004 * (c - 16)) * 1e-3, 0.02e-3};
        CyclingInput in;
        in.data = cells(cs);
        CyclingDetail det;
        Result r = cycling(in, &det);
        QVERIFY(det.outliers.isEmpty());
        QVERIFY2(det.referenceCycle >= 13 && det.referenceCycle <= 17, qPrintable(QString::number(det.referenceCycle)));
        QVERIFY(has(r, "Activation: the capacity rises", Finding::Note));
        QVERIFY2(det.fadePerCycle > 0.0001 && det.fadePerCycle < 0.0003, qPrintable(QString::number(det.fadePerCycle)));
    }
    void rateTestThenLongCycling() {
        // 24-1-7: a rate test (8 cycles per current), then 150 cycles at a slow current fading to about half; the
        // long block is not a rate (fit over the rate steps only) and gets its own retention against its first cycle
        QVector<Cyc> cs;
        const double cur[] = {0.06e-3, 0.1e-3, 0.15e-3, 0.2e-3, 0.25e-3, 0.3e-3};
        const double q0[] = {0.596, 0.57, 0.55, 0.53, 0.50, 0.47};
        for (int b = 0; b < 6; ++b)
            for (int c = 0; c < 8; ++c) cs << Cyc{q0[b] * 1e-3, q0[b] * 1e-3, cur[b]};
        for (int c = 0; c < 150; ++c) cs << Cyc{0.63e-3 * (1 - 0.0035 * c), 0.63e-3 * (1 - 0.0035 * c) * 0.99, 0.035e-3};
        CyclingInput in;
        in.data = cells(cs);
        CyclingDetail det;
        Result r = cycling(in, &det);
        QVERIFY(!det.rateLevels.isEmpty() && det.rateLevels.last().longRun);
        QCOMPARE(det.rateFit.levels, 6);
        QCOMPARE(det.longFrom, 50);   // cycle 49 is the transition
        QVERIFY2(std::abs(det.longRetention - 0.48) < 0.03, qPrintable(QString::number(det.longRetention)));
        QVERIFY(r.values.first().name.startsWith("Long cycling"));
        QVERIFY(has(r, "After the rate test the cell cycles", Finding::Warning));
    }
    void erraticRetentionBlocksCyclesTo80() {
        QVector<Cyc> cs;
        for (int c = 0; c < 20; ++c) cs << Cyc{1.0e-3, 0.97e-3 * (1 - 0.03 * c), 1e-4};   // below 80 % from cycle 8
        CyclingInput in;
        in.data = cells(cs);
        CyclingDetail det;
        Result r = cycling(in, &det);
        QCOMPARE(det.cyclesTo80, 8);
        QVERIFY(hasValue(r, "Cycles to 80"));
        cs[17] = Cyc{1.0e-3, 1.3e-3, 1e-4};   // a failing cell: one cycle far above the reference
        in.data = cells(cs);
        r = cycling(in, &det);
        QVERIFY(has(r, "Retention reaches 134 %", Finding::Warning));
        QVERIFY(!hasValue(r, "Cycles to 80"));
        QCOMPARE(det.cyclesTo80, 0);
        // a single dip below 80 % that recovers is not the crossing
        cs.clear();
        for (int c = 0; c < 20; ++c) cs << Cyc{1.0e-3, 0.97e-3 * (1 - 0.003 * c), 1e-4};
        cs[6] = Cyc{1.0e-3, 0.7e-3, 1e-4};
        in.data = cells(cs);
        cycling(in, &det);
        QCOMPARE(det.cyclesTo80, 0);
    }
    void measuredAndFittedCyclesTo80() {
        // a rate test: fast early fade at the reference current, a long block at five times the current, then the
        // reference current again: measured and fitted cycles to 80 % agree, and no note explains a difference
        QVector<Cyc> cs;
        for (int c = 0; c < 8; ++c) cs << Cyc{1.0e-3, 0.97e-3 * (1 - 0.035 * c), 1e-4};
        for (int c = 0; c < 48; ++c) cs << Cyc{0.5e-3, 0.49e-3, 5e-4};
        for (int c = 0; c < 60; ++c) cs << Cyc{0.5e-3, 0.97e-3 * (0.40 - 0.0042 * c), 1e-4};
        CyclingInput in;
        in.data = cells(cs);
        CyclingDetail det;
        Result r = cycling(in, &det);
        QCOMPARE(det.cyclesTo80, 7);
        QVERIFY(!det.models.isEmpty());
        for (double c : det.fitCycles) QVERIFY(c >= 57);   // the fade models never span the rate block
        QVERIFY(!has(r, "Measured, retention stays below", Finding::Note));
        // a dip below 80 % before the rate block that recovers afterwards: the crossing is the later, lasting one
        for (int c = 0; c < 60; ++c) cs[56 + c] = Cyc{0.9e-3, 0.97e-3 * (0.85 - 0.003 * c), 1e-4};
        in.data = cells(cs);
        cycling(in, &det);
        QCOMPARE(det.cyclesTo80, 74);
        QCOMPARE(det.cyclesTo80After, 0);
        // above 80 % before the rate block, below after it: the crossing lies in between and is reported as such
        for (int c = 0; c < 8; ++c) cs[c] = Cyc{1.0e-3, 0.97e-3 * (1 - 0.01 * c), 1e-4};
        for (int c = 0; c < 60; ++c) cs[56 + c] = Cyc{0.8e-3, 0.97e-3 * (0.70 - 0.002 * c), 1e-4};
        in.data = cells(cs);
        r = cycling(in, &det);
        QCOMPARE(det.cyclesTo80, 57);
        QCOMPARE(det.cyclesTo80After, 8);
        QVERIFY(has(r, "the crossing lies somewhere between", Finding::Note));
        QVERIFY(hasValue(r, "between cycle 8 and 57"));
    }
    void efficiencyThresholds() {
        auto run = [&](double ce) {
            QVector<Cyc> cs;
            for (int c = 0; c < 10; ++c) cs << Cyc{1.0e-3, ce * 1.0e-3, 1e-4};
            CyclingInput in;
            in.data = cells(cs);
            return cycling(in);
        };
        Result r = run(0.97);
        QVERIFY(!has(r, "poor", Finding::Warning));
        QVERIFY(has(r, "median 97.0 % (3.0 % of the charge lost per cycle)", Finding::Note));
        r = run(0.90);
        QVERIFY(has(r, "Coulombic efficiency is poor: median 90.0 %", Finding::Warning));
        r = run(0.999);
        QVERIFY(!has(r, "poor", Finding::Warning) && !has(r, "lost per cycle", Finding::Note));
    }
    void massFromFileAndRemarks() {
        QVector<Cyc> cs;
        for (int c = 0; c < 6; ++c) cs << Cyc{1.0e-4, 0.99e-4, 1e-5};
        CyclingInput in;
        in.data = cells(cs, 0.001, QStringLiteral("NaCoO2 CA 0.5 2mg"));
        CyclingDetail det;
        Result r = cycling(in, &det);
        QCOMPARE(det.massG, 0.001);
        QVERIFY(has(r, "say 2 mg, but the active mass used is 1 mg", Finding::Note));
        QVERIFY(std::abs(r.values.first().value - 99) < 1e-6);   // mAh/g with the file's mass
        in.massG = 0.002;   // overridden here: matches the remarks
        r = cycling(in, &det);
        QCOMPARE(det.massG, 0.002);
        QVERIFY(has(r, "Active mass 2 mg entered here; the file says 1 mg", Finding::Note));
        QVERIFY(!has(r, "say 2 mg", Finding::Note));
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
