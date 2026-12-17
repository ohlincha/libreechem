// The measurements for corrosion and electrode kinetics (Set up), and the checks before Start. Each lands on its
// analysis page by topic (see core/corrosion.h), and runs on the simulator's matching cell.
#include "core/sequence.h"

#include <algorithm>
#include <cmath>

namespace echem {

namespace {
SequenceStep restUntilStable(double maxS, double settle) {
    SequenceStep q;
    q.step.kind = Technique::Ocp;
    q.step.name = QStringLiteral("Rest until stable");
    q.step.duration = maxS;
    q.step.interval = 5;
    q.step.settleMvPerMin = settle;
    return q;
}
SequenceStep sweep(const QString &name, const QString &tag, double from, double to, double rate, double step) {
    SequenceStep q;
    q.step.kind = Technique::Sweep;
    q.step.lsv = true;
    q.step.name = name;
    q.step.tag = tag;
    q.step.vsOcp = true;
    q.step.vInit = from;
    q.step.v1 = to;
    q.step.rate = rate;
    q.step.vStep = step;
    q.analysed = true;
    return q;
}
}  // namespace

QStringList kineticsKeys() {
    return {QStringLiteral("tafel"), QStringLiteral("lpr"), QStringLiteral("cycpol"), QStringLiteral("corpot"), QStringLiteral("rde"),
            QStringLiteral("mottschottky"), QStringLiteral("kinetics")};
}

Sequence kineticsSequence(const QString &key) {
    Sequence s;
    s.page = -1;
    if (key == QLatin1String("tafel")) {   // ±250 mV vs Eoc at 0.167 mV/s (0.6 V/h)
        s.name = QStringLiteral("Tafel");
        s.topic = QStringLiteral("corrosion");
        s.simCell = SimInstrument::CorrodingCell;
        s.steps << restUntilStable(3600, 0.1) << sweep(QStringLiteral("Tafel scan"), QStringLiteral("TAFEL"), -0.25, 0.25, 1.667e-4, 0.001);
    } else if (key == QLatin1String("lpr")) {   // ASTM G59: −30 → +30 mV vs Eoc at 0.6 V/h
        s.name = QStringLiteral("Polarisation resistance");
        s.topic = QStringLiteral("corrosion");
        s.simCell = SimInstrument::CorrodingCell;
        s.steps << restUntilStable(3600, 0.1)
                << sweep(QStringLiteral("Polarisation resistance"), QStringLiteral("POLRES"), -0.03, 0.03, 1.667e-4, 0.0005);
    } else if (key == QLatin1String("cycpol")) {   // up from Eoc until 5 mA (or +1.2 V), back to 0 V
        s.name = QStringLiteral("Cyclic polarisation");
        s.topic = QStringLiteral("corrosion");
        s.simCell = SimInstrument::PassiveCell;
        SequenceStep q = sweep(QStringLiteral("Cyclic polarisation"), QStringLiteral("CYCPOL"), -0.05, 1.2, 1.667e-4, 0.001);
        q.step.lsv = false;
        q.step.v2 = -0.05;
        q.step.vFinal = -0.05;
        q.step.cycles = 1;
        q.step.apexI = 5e-3;
        s.steps << restUntilStable(3600, 0.1) << q;
    } else if (key == QLatin1String("corpot")) {
        s.name = QStringLiteral("Corrosion potential");
        s.topic = QStringLiteral("corrosion");
        s.simCell = SimInstrument::CorrodingCell;
        SequenceStep q;
        q.step.kind = Technique::Ocp;
        q.step.name = QStringLiteral("Corrosion potential");
        q.step.tag = QStringLiteral("CORPOT");
        q.step.duration = 3600;
        q.step.interval = 5;
        q.analysed = true;
        s.steps << q;
    } else if (key == QLatin1String("rde")) {   // the same sweep at five rotation rates
        s.name = QStringLiteral("Rotating disc");
        s.topic = QStringLiteral("rde");
        s.simCell = SimInstrument::RdeCell;
        s.steps << restUntilStable(300, 1);
        for (double rpm : {400.0, 900.0, 1600.0, 2500.0, 3600.0}) {
            SequenceStep q = sweep(QStringLiteral("LSV %1 rpm").arg(rpm), QStringLiteral("LSV"), 0.0, 0.7, 0.01, 0.002);
            q.step.vsOcp = false;
            q.step.rpm = rpm;
            q.step.areaCm2 = 0.196;   // 5 mm disc
            s.steps << q;
        }
    } else if (key == QLatin1String("mottschottky")) {   // three frequencies at each potential, in one file
        s.name = QStringLiteral("Mott–Schottky");
        s.topic = QStringLiteral("mottschottky");
        s.simCell = SimInstrument::SemiconductorCell;
        SequenceStep q;
        q.step.kind = Technique::Eis;
        q.step.name = QStringLiteral("Mott-Schottky");
        q.step.tag = QStringLiteral("MOTTSCHOTTKY");
        q.step.vsOcp = false;
        q.step.vdc = 1.0;
        q.step.msTo = -0.4;
        q.step.msStep = 0.05;
        q.step.fStart = 5000;
        q.step.fEnd = 500;
        q.step.perDecade = 2;
        q.step.vacMv = 10;
        q.analysed = true;
        s.steps << restUntilStable(600, 1) << q;
    } else if (key == QLatin1String("kinetics")) {   // a spectrum at the open circuit (equilibrium or corrosion potential)
        s.name = QStringLiteral("Charge transfer");
        s.topic = QStringLiteral("kinetics");
        s.simCell = SimInstrument::CorrodingCell;
        SequenceStep q;
        q.step.kind = Technique::Eis;
        q.step.name = QStringLiteral("Impedance spectrum");
        q.step.fStart = 1e5;
        q.step.fEnd = 0.01;
        q.step.perDecade = 10;
        q.step.vacMv = 10;
        q.analysed = true;
        s.steps << restUntilStable(3600, 0.1) << q;
    }
    return s;
}

void kineticsChecks(const Sequence &s, QStringList *ok, QStringList *warn) {
    const SequenceStep *sw = nullptr, *eis = nullptr, *rest = nullptr;
    int sweeps = 0;
    QVector<double> rpms;
    for (const SequenceStep &q : s.steps) {
        if (q.step.kind == Technique::Sweep && q.analysed) {
            if (!sw) sw = &q;
            if (q.step.rpm > 0) rpms << q.step.rpm;
            ++sweeps;
        }
        if (q.step.kind == Technique::Eis && !eis) eis = &q;
        if (q.step.kind == Technique::Ocp && !q.analysed && !rest) rest = &q;
    }
    if (s.topic == QLatin1String("corrosion") && sw) {
        const QString tag = sw->step.tag;
        if (sw->step.rate > 1e-3) *warn << QStringLiteral("Scan rate above 1 mV/s: the curve near Ecorr is distorted (ASTM G59: 0.167 mV/s).");
        else *ok << QStringLiteral("Scan rate %1 mV/s: slow enough near Ecorr.").arg(sw->step.rate * 1e3, 0, 'g', 3);
        if (!sw->step.vsOcp) *warn << QStringLiteral("Potentials vs reference: the scan may miss the corrosion potential (use vs open circuit).");
        const double lo = std::min(sw->step.vInit, sw->step.v1), hi = std::max(sw->step.vInit, sw->step.v1);
        if (tag == QLatin1String("TAFEL")) {
            if (lo > -0.1 || hi < 0.1) *warn << QStringLiteral("A Tafel scan needs ±100 mV or more (±250 mV is usual).");
            else *ok << QStringLiteral("The scan spans %1 to %2 mV around Eoc.").arg(lo * 1e3, 0, 'f', 0).arg(hi * 1e3, 0, 'f', 0);
        }
        if (tag == QLatin1String("POLRES")) {
            if (hi - lo > 0.065) *warn << QStringLiteral("More than ±30 mV: Rp is read within ±10 mV, and a wide scan changes the surface.");
            else *ok << QStringLiteral("±%1 mV around Eoc: small enough not to change the surface.").arg((hi - lo) * 500, 0, 'f', 0);
        }
        if (tag == QLatin1String("CYCPOL")) {
            if (sw->step.apexI > 0) *ok << QStringLiteral("The scan reverses at %1 mA (ASTM G61: 5 mA).").arg(sw->step.apexI * 1e3, 0, 'g', 3);
            else *warn << QStringLiteral("No apex current: the scan reverses only at the upper limit.");
        }
        if (!rest) *warn << QStringLiteral("Without a rest first, the corrosion potential may still drift.");
        else if (rest->step.settleMvPerMin > 0.2) *warn << QStringLiteral("Rest until the drift is below 0.1–0.2 mV/min before polarising.");
        else *ok << QStringLiteral("The scan starts once the open circuit has settled.");
    }
    if (s.topic == QLatin1String("corrosion") && !sw) {
        for (const SequenceStep &q : s.steps)
            if (q.step.kind == Technique::Ocp && q.analysed) {
                if (q.step.duration < 600) *warn << QStringLiteral("Record at least 10 minutes (ASTM G59 takes 55 min).");
                else *ok << QStringLiteral("A %1 record shows whether the potential settles.").arg(duration(q.step.duration));
            }
    }
    if (s.topic == QLatin1String("rde")) {
        std::sort(rpms.begin(), rpms.end());
        if (rpms.size() >= 4 && rpms.last() / rpms.first() >= 4)
            *ok << QStringLiteral("%1 rotation rates over a factor of %2.").arg(rpms.size()).arg(rpms.last() / rpms.first(), 0, 'g', 2);
        else *warn << QStringLiteral("Levich and Koutecký–Levich need four or more rotation rates over a factor of four.");
        if (sw && sw->step.rate > 0.02) *warn << QStringLiteral("Scan at ≤ 10 mV/s so that the current is at steady state.");
        if (sweeps != rpms.size()) *warn << QStringLiteral("Every sweep needs its rotation rate.");
    }
    if (s.topic == QLatin1String("mottschottky") && eis) {
        const int pts = std::isfinite(eis->step.msTo) && eis->step.msStep > 0
                            ? int(std::abs(eis->step.msTo - eis->step.vdc) / eis->step.msStep + 1e-6) + 1 : 1;
        if (pts < 8) *warn << QStringLiteral("Fewer than 8 potentials: the straight stretch cannot be found reliably.");
        else *ok << QStringLiteral("%1 potentials, %2 mV apart.").arg(pts).arg(eis->step.msStep * 1e3, 0, 'f', 0);
        if (std::max(eis->step.fStart, eis->step.fEnd) < 3 * std::min(eis->step.fStart, eis->step.fEnd)) *warn << QStringLiteral("One frequency: dispersion cannot be checked (use 2–3).");
        else *ok << QStringLiteral("Several frequencies: the flat-band potential is checked for dispersion.");
        if (eis->step.vacMv > 15) *warn << QStringLiteral("An AC amplitude above 15 mV blurs the capacitance against potential.");
    }
    if (s.topic == QLatin1String("kinetics") && eis) {
        if (eis->step.vdc != 0 || !eis->step.vsOcp) *warn << QStringLiteral("Measure at the open circuit: Rct away from it is not the exchange one.");
        else *ok << QStringLiteral("At the open circuit: the arc gives the charge-transfer resistance.");
        if (eis->step.fEnd > 0.1) *warn << QStringLiteral("End at 0.1 Hz or lower so that the charge-transfer arc closes.");
    }
}

}  // namespace echem
