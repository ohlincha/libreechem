#include "core/cyclesim.h"

#include <QRandomGenerator>
#include <chrono>
#include <cmath>
#include <thread>

namespace echem {

CycleSchedule CycleSchedule::standard(double capacityAh, double cRate, int cycles) {
    CycleSchedule s;
    const double i = capacityAh * cRate;
    s.steps = {CycStepDef{CycStep::CccvCharge, i, 4.2, capacityAh / 20, 0},
               CycStepDef{CycStep::Rest, 0, 0, 0, 600},
               CycStepDef{CycStep::CcDischarge, i, 3.0, 0, 0},
               CycStepDef{CycStep::Rest, 0, 0, 0, 600}};
    s.cycles = cycles;
    return s;
}

SimCycler::SimCycler(double capacityAh, double speed) : q0_(capacityAh), speed_(speed) {}

double SimCycler::ocv(double soc) const {
    soc = std::clamp(soc, 0.0, 1.0);
    // a sloping curve with a flatter stretch near half charge (a dQ/dV peak, as at a phase change) and steep ends
    return 3.4 + 0.6 * soc + 0.05 * std::log((soc + 0.005) / (1.005 - soc)) - 0.02 * std::tanh((soc - 0.55) / 0.04);
}

bool SimCycler::run(const CycleSchedule &s, CyclerData *out, const std::atomic_bool &stop,
                    const std::function<void(int)> &onRecord) {
    *out = CyclerData{};
    out->instrument = QStringLiteral("Simulator");
    out->channel = QStringLiteral("simulated channel");
    out->barcode = QStringLiteral("Simulated cell");
    out->started = QDateTime::currentDateTime();
    out->nominalAh = q0_;
    QRandomGenerator rng(7);
    auto noise = [&](double a) { return a * (rng.generateDouble() * 2 - 1); };
    double stored = 0.0, t = 0;   // Ah held in the cell (starts empty: discharged)
    double slept = 0;
    const auto wall0 = std::chrono::steady_clock::now();
    int count = 0;
    double lastRecT = -1e9, lastRecV = -1e9;
    for (int cyc = 1; cyc <= s.cycles && !stop; ++cyc) {
        // the current factor of this cycle's block
        double factor = 1;
        int c = 0;
        for (const auto &b : s.rateBlocks) {
            c += b.first;
            if (cyc <= c) { factor = b.second; break; }
        }
        const double cap = q0_ * (1 - 0.0012 * (cyc - 1));         // capacity fades slowly
        const double r = 0.04 / q0_ * (1 + 0.004 * (cyc - 1));      // ohm: resistance grows
        if (cyc == pauseCycle_ && pauseS_ > 0) t += pauseS_;         // an interruption: no records
        for (const CycStepDef &st : s.steps) {
            if (stop) break;
            ++count;
            const bool ch = isCharge(st.kind), dis = isDischarge(st.kind);
            const double iSet = st.current * factor;
            double tStep = 0, q = 0, e = 0;
            bool cv = false, done = false;
            const double dt = std::min(10.0, s.recordEvery / 3);
            auto record = [&](double v, double i, bool force) {
                if (!force && t - lastRecT < s.recordEvery && std::abs(v - lastRecV) < 0.005) return;
                out->cycle << cyc;
                out->step << int(&st - s.steps.data()) + 1;
                out->stepCount << count;
                out->kind << st.kind;
                out->t << t;
                out->stepT << tStep;
                out->v << v + noise(0.0005);
                out->i << i * (1 + noise(0.001));
                out->qCharge << (ch ? q : 0);
                out->qDischarge << (dis ? q : 0);
                out->eCharge << (ch ? e : 0);
                out->eDischarge << (dis ? e : 0);
                lastRecT = t, lastRecV = v;
                if (onRecord) onRecord(out->size() - 1);
            };
            double i = ch ? iSet : dis ? -iSet : 0;
            record(ocv(stored / cap) + i * r, i, true);
            while (!done && !stop) {
                // the current this step
                if (st.kind == CycStep::Rest) {
                    i = 0;
                } else if (ch) {
                    if (!cv && ocv(stored / cap) + iSet * r >= st.vLimit && st.kind == CycStep::CccvCharge) cv = true;
                    i = cv ? std::max(0.0, (st.vLimit - ocv(stored / cap)) / r) : iSet;
                } else {
                    i = -iSet;
                }
                // first cycle: part of the charge forms the surface layer; later a little is lost every cycle
                const double eff = i > 0 ? (cyc == 1 ? 0.88 : 0.9995) : 1.0;
                stored = std::clamp(stored + i * dt / 3600 * eff, 0.0, cap * 1.02);
                tStep += dt, t += dt;
                q += std::abs(i) * dt / 3600;
                const double v = ocv(stored / cap) + i * r;
                e += std::abs(i) * dt / 3600 * v;
                // the end of the step
                if (st.kind == CycStep::Rest) done = tStep >= st.duration;
                else if (st.kind == CycStep::CccvCharge) done = cv && i < st.iCutoff;
                else if (ch) done = v >= st.vLimit;
                else done = v <= st.vLimit || stored <= 0;
                if (st.duration > 0 && tStep >= st.duration) done = true;
                record(v, i, done);
                if (speed_ > 0) {
                    slept += dt / speed_;
                    if (slept > 0.02) {
                        std::this_thread::sleep_until(wall0 + std::chrono::microseconds(qint64(t / speed_ * 1e6)));
                        slept = 0;
                    }
                }
            }
        }
    }
    return !stop;
}

}  // namespace echem
