#include "core/sequence.h"

#include <QRegularExpression>
#include <cmath>

namespace echem {

QString engineering(double v, const QString &unit, int digits) {
    if (!std::isfinite(v)) return QStringLiteral("–");
    if (v == 0) return QStringLiteral("0 ") + unit;
    static const struct {
        double f;
        const char *p;
    } pre[] = {{1e9, "G"}, {1e6, "M"}, {1e3, "k"}, {1, ""}, {1e-3, "m"}, {1e-6, "µ"}, {1e-9, "n"}, {1e-12, "p"}};
    const double a = std::abs(v);
    for (const auto &p : pre)
        if (a >= p.f * 0.9999) return QString::number(v / p.f, 'g', digits) + ' ' + QString::fromUtf8(p.p) + unit;
    return QString::number(v / 1e-12, 'g', digits) + QStringLiteral(" p") + unit;
}

QString duration(double s) {
    if (!std::isfinite(s)) return QStringLiteral("–");
    // two units, never decimals of an hour or a minute
    const auto two = [](qint64 a, const char *ua, qint64 b, const char *ub) {
        const QString t = QStringLiteral("%1 ").arg(a) + QLatin1String(ua);
        return b ? t + QStringLiteral(" %1 ").arg(b) + QLatin1String(ub) : t;
    };
    if (const qint64 min = std::llround(s / 60); min >= 60) return two(min / 60, "h", min % 60, "min");
    if (s >= 600) return two(std::llround(s / 60), "min", 0, "");
    if (const qint64 sec = std::llround(s); sec >= 60) return two(sec / 60, "min", sec % 60, "s");
    return QStringLiteral("%1 s").arg(s, 0, 'g', s < 1 ? 2 : 3);   // a sample period of 0.05 s, of 1.5 s
}

QString techniqueTag(const Step &s) {
    switch (s.kind) {
    case Technique::Ocp: return QStringLiteral("OCP");
    case Technique::Eis: return QStringLiteral("EIS");
    case Technique::Hold: return s.steps > 0 ? QStringLiteral("PITT") : s.coulometry ? QStringLiteral("CC") : QStringLiteral("CA");
    case Technique::Current:
        return s.pulses > 0 ? QStringLiteral("GITT") : s.reverseS > 0 ? QStringLiteral("±I") : QStringLiteral("CP");
    case Technique::Sweep:
        if (s.pulse == Step::Dpv) return QStringLiteral("DPV");
        if (s.pulse == Step::Swv) return QStringLiteral("SWV");
        return s.lsv ? QStringLiteral("LSV") : QStringLiteral("CV");
    }
    return {};
}

namespace {
QString vs(const Step &s) { return s.vsOcp ? QStringLiteral(" vs OCP") : QStringLiteral(" vs ref."); }
QString mv(double v) { return engineering(v, QStringLiteral("V")); }
}  // namespace

QString stepSummary(const SequenceStep &q) {
    const Step &s = q.step;
    const QString dot = QStringLiteral(" · ");
    switch (s.kind) {
    case Technique::Ocp:
        return s.settleMvPerMin > 0
                   ? QStringLiteral("until the drift is below %1 mV/min · at most %2").arg(s.settleMvPerMin).arg(duration(s.duration))
                   : duration(s.duration);
    case Technique::Eis:
        if (std::isfinite(s.msTo))   // Mott-Schottky: the DC potential steps
            return mv(s.vdc) + QStringLiteral(" → ") + mv(s.msTo) + vs(s) + QStringLiteral(" in ") + mv(s.msStep) + dot +
                   engineering(s.fStart, QStringLiteral("Hz")) + QStringLiteral(" → ") + engineering(s.fEnd, QStringLiteral("Hz")) + dot +
                   QStringLiteral("%1 mV rms").arg(s.vacMv);
        return engineering(s.fStart, QStringLiteral("Hz")) + QStringLiteral(" → ") + engineering(s.fEnd, QStringLiteral("Hz")) + dot +
               QStringLiteral("%1 points/decade").arg(s.perDecade) + dot + QStringLiteral("%1 mV rms").arg(s.vacMv) + dot +
               (s.vdc == 0 && s.vsOcp ? QStringLiteral("at OCP") : QStringLiteral("at ") + mv(s.vdc) + vs(s)) +
               (std::isfinite(s.tempC) ? dot + QStringLiteral("%1 °C").arg(s.tempC) : QString());
    case Technique::Hold: {
        if (s.steps > 0)
            return mv(s.value) + vs(s) + QStringLiteral(" + %1 steps of ").arg(s.steps) + mv(s.stepV) + dot + duration(s.duration) +
                   QStringLiteral(" each") + dot + QStringLiteral("point every ") + duration(s.interval);
        if (s.coulometry)
            return mv(s.value) + vs(s) + QStringLiteral(" for ") + duration(s.duration) +
                   (s.step2S > 0 ? QStringLiteral(", then ") + mv(s.step2V) + QStringLiteral(" for ") + duration(s.step2S) : QString()) + dot +
                   QStringLiteral("charge, point every ") + engineering(s.interval, QStringLiteral("s"));
        QString t = mv(s.value) + vs(s) + dot +
                    (q.untilSteady && q.eisEveryS > 0 ? QStringLiteral("until t₊ is steady, at most %1").arg(duration(s.duration))
                                                     : duration(s.duration)) +
                    dot + QStringLiteral("point every ") + duration(s.interval);
        if (q.eisEveryS > 0) t += dot + QStringLiteral("spectrum every ") + duration(q.eisEveryS);
        return t;
    }
    case Technique::Current:
        if (s.pulses > 0)
            return QStringLiteral("%1 pulses of ").arg(s.pulses) + engineering(s.value, QStringLiteral("A")) + dot + duration(s.duration) +
                   QStringLiteral(" on, ") + duration(s.restS) + QStringLiteral(" rest") + dot + QStringLiteral("a point every ") +
                   duration(s.interval);
        if (s.reverseS > 0) {
            QString t = QStringLiteral("±") + engineering(std::abs(s.value), QStringLiteral("A")) + dot +
                        QStringLiteral("reverse every ") + duration(s.reverseS) + dot + QStringLiteral("%1 cycles").arg(s.cycles);
            if (q.inRounds())
                t += dot + QStringLiteral("until R steady to %1 % (≤ %2 rounds)").arg(q.stableIfPct).arg(q.maxRounds);
            return t;
        }
        return engineering(s.value, QStringLiteral("A")) + dot + duration(s.duration) + dot + QStringLiteral("a point every ") +
               duration(s.interval);
    case Technique::Sweep:
        if (s.pulse != Step::NoPulse) {
            QString t = mv(s.vInit) + QStringLiteral(" → ") + mv(s.v1) + vs(s) + dot + QStringLiteral("%1 mV steps").arg(s.vStep * 1e3) + dot +
                        QStringLiteral("%1 mV pulses").arg(s.pulseMv) + dot +
                        (s.pulse == Step::Dpv ? QStringLiteral("%1 ms every %2 s").arg(s.pulseS * 1e3).arg(s.periodS)
                                              : engineering(1 / (2 * s.pulseS), QStringLiteral("Hz")));
            if (std::isfinite(s.conc)) t += dot + QStringLiteral("%1 %2").arg(s.conc).arg(s.concUnit);
            return t;
        }
        if (s.lsv)
            return mv(s.vInit) + QStringLiteral(" → ") + mv(s.v1) + vs(s) + dot + engineering(s.rate, QStringLiteral("V/s")) +
                   (s.rpm > 0 ? dot + QStringLiteral("%1 rpm").arg(s.rpm) : QString());
        if (s.apexI > 0)   // cyclic polarisation: up until the apex current, back
            return mv(s.vInit) + QStringLiteral(" → ") + mv(s.v1) + QStringLiteral(" or ") + engineering(s.apexI, QStringLiteral("A")) +
                   QStringLiteral(" → ") + mv(s.v2) + vs(s) + dot + engineering(s.rate, QStringLiteral("V/s"));
    {
        QStringList rs;
        for (double r : sweepRates(s)) rs << QString::number(r * 1e3, 'g', 4);
        return mv(s.vInit) + QStringLiteral(" → ") + mv(s.v1) + QStringLiteral(" → ") + mv(s.v2) + vs(s) + dot + rs.join(QStringLiteral(", ")) +
               QStringLiteral(" mV/s") + dot + QStringLiteral("%1 cycles").arg(s.cycles) + (rs.size() > 1 ? QStringLiteral(" each") : QString());
    }
    }
    return {};
}

static double stepSeconds(const SequenceStep &q) {
    const Step &s = q.step;
    switch (s.kind) {
    case Technique::Ocp: return s.duration;
    case Technique::Hold: return s.steps > 0 ? s.steps * s.duration : s.duration + (s.coulometry ? s.step2S : 0);
    case Technique::Current:
        return s.pulses > 0 ? s.pulses * (s.duration + s.restS) : s.reverseS > 0 ? 2 * s.reverseS * s.cycles : s.duration;
    case Technique::Eis: {
        const int n = std::max(2, int(std::round(std::abs(std::log10(s.fStart / s.fEnd)) * s.perDecade)) + 1);
        double t = 0;
        for (int k = 0; k < n; ++k) t += std::max(1.0, 3.0 / (s.fStart * std::pow(s.fEnd / s.fStart, double(k) / (n - 1))));
        if (std::isfinite(s.msTo) && s.msStep > 0) t *= int(std::abs(s.msTo - s.vdc) / s.msStep + 1e-6) + 1;   // Mott-Schottky
        return t;
    }
    case Technique::Sweep: {
        if (s.pulse != Step::NoPulse) {
            const double n = s.vStep > 0 ? std::round(std::abs(s.v1 - s.vInit) / s.vStep) + 1 : 0;
            return n * (s.pulse == Step::Dpv ? s.periodS : 2 * s.pulseS);
        }
        double span = std::abs(s.v1 - s.vInit);
        // vInit → limit 1, then each cycle limit 1 → limit 2 → limit 1, the last one ending at vFinal instead
        if (!s.lsv && s.cycles > 0) span += s.cycles * 2 * std::abs(s.v1 - s.v2) - std::abs(s.v2 - s.v1) + std::abs(s.v2 - s.vFinal);
        double t = 0;
        for (double r : sweepRates(s)) t += r > 0 ? span / r : 0;
        return t;
    }
    }
    return 0;
}

double Sequence::expectedSeconds() const {
    double t = 0;
    for (const SequenceStep &q : steps) {
        t += stepSeconds(q) * (q.inRounds() ? std::max(1, q.maxRounds) : 1);
        // spectra between rounds use the sequence's first spectrum's settings, as the run does; during a hold they are
        // part of its time (the cell stays polarised)
        if (q.inRounds()) {
            SequenceStep e;
            e.step.kind = Technique::Eis;
            for (const SequenceStep &o : steps)
                if (o.step.kind == Technique::Eis) {
                    e = o;
                    break;
                }
            t += std::max(1, q.maxRounds) * stepSeconds(e);
        }
    }
    return t;
}

namespace {
SequenceStep rest(double maxS = 3600, double settle = 1) {
    SequenceStep q;
    q.step.kind = Technique::Ocp;
    q.step.name = QStringLiteral("Rest until stable");
    q.step.duration = maxS;
    q.step.interval = 5;
    q.step.settleMvPerMin = settle;
    return q;
}
SequenceStep spectrum(const QString &name, double fStart = 1e5, double fEnd = 0.1) {
    SequenceStep q;
    q.step.kind = Technique::Eis;
    q.step.name = name;
    q.step.fStart = fStart;
    q.step.fEnd = fEnd;
    q.step.perDecade = 10;
    q.step.vacMv = 10;
    q.analysed = true;
    return q;
}
}  // namespace

Sequence singleTechnique(Technique t) {
    Sequence s;
    s.name = techniqueName(t);
    s.simCell = SimInstrument::TestCell;
    SequenceStep q;
    q.step.kind = t;
    q.step.name = techniqueName(t);
    switch (t) {
    case Technique::Ocp: q.step.duration = 600; q.step.interval = 1; break;
    case Technique::Eis: q = spectrum(QStringLiteral("Impedance spectrum")); q.analysed = false; break;
    case Technique::Hold: q.step.value = 0.1; q.step.duration = 600; q.step.interval = 1; break;
    case Technique::Current: q.step.value = 1e-5; q.step.duration = 600; q.step.interval = 1; break;
    case Technique::Sweep: q.step.vInit = 0; q.step.v1 = 0.5; q.step.v2 = -0.5; q.step.vFinal = 0; q.step.rate = 0.05; q.step.vStep = 0.002; q.step.cycles = 3; break;
    }
    // its file opens in the analysis for its kind (an open circuit has none)
    q.analysed = t != Technique::Ocp;
    s.page = t == Technique::Eis     ? PageImpedance
             : t == Technique::Hold  ? PageChrono
             : t == Technique::Current ? PageGalvanostatic
             : t == Technique::Sweep ? PageCv
                                     : -1;
    s.steps << q;
    return s;
}

QString pageTopic(int page) {
    static const char *topics[] = {"impedance", "drt", "conductivity", "arrhenius", "macmullin", "transference", "window",
                                   "cv", "cdl", "electrontransfer", "pulse", "chronoamperometry", "chronocoulometry",
                                   "galvanostatic", "chargedischarge", "gitt",
                                   "corrosion", "rde", "mottschottky", "kinetics",
                                   "cellconstant", "instrument"};
    static_assert(sizeof(topics) / sizeof(topics[0]) == PageCount);
    return page >= 0 && page < PageCount ? QString::fromLatin1(topics[page]) : QString();
}

int legacyPage(int index) {
    constexpr PageId pages[] = {PageImpedance, PageConductivity, PageMacMullin, PageTransference, PageWindow,
                               PageCv, PageChrono, PageGalvanostatic, PageChargeDischarge, PageCellConstant, PageInstrument};
    return index >= 0 && index < int(std::size(pages)) ? pages[index] : -1;
}

QString pageGroup(int page) {
    if (page < PageCv) return QStringLiteral("Impedance and transport");
    if (page < PageGalvanostatic) return QStringLiteral("Voltammetry and steps");
    if (page < PageCorrosion) return QStringLiteral("Batteries");
    if (page < PageCellConstant) return QStringLiteral("Corrosion and kinetics");
    return QStringLiteral("Calibration");
}

int pageOfTopic(const QString &topic) {
    for (int p = 0; p < PageCount; ++p)
        if (pageTopic(p) == topic) return p;
    return -1;
}

Sequence defaultSequence(int page) {
    Sequence s;
    s.page = page;
    switch (page) {
    case PageImpedance:
        s.name = QStringLiteral("Impedance spectrum");
        s.simCell = SimInstrument::SodiumCell;
        s.steps << rest(1800) << spectrum(QStringLiteral("Impedance spectrum"));
        break;
    case PageConductivity:
        s.name = QStringLiteral("Conductivity");
        s.simCell = SimInstrument::BlockingCell;
        s.steps << rest(600) << spectrum(QStringLiteral("Impedance spectrum"), 1e5, 10);
        break;
    case PageMacMullin:   // MacMullin: one spectrum per stack; the operator changes the stack between runs
        s.name = QStringLiteral("MacMullin stack");
        s.simCell = SimInstrument::BlockingCell;
        s.steps << rest(600) << spectrum(QStringLiteral("Impedance spectrum"), 1e5, 10);
        break;
    case PageTransference: {   // Bruce–Vincent
        s.name = QStringLiteral("Transference number");
        s.simCell = SimInstrument::SodiumCell;
        SequenceStep hold;
        hold.step.kind = Technique::Hold;
        hold.step.name = QStringLiteral("Polarisation");
        hold.step.value = 0.010;
        hold.step.duration = 4 * 3600;
        hold.step.interval = 10;
        hold.analysed = true;
        hold.eisEveryS = 3600;
        hold.untilSteady = true;
        hold.step.duration = 8 * 3600;   // at most: the run ends once t₊ is steady
        SequenceStep after = spectrum(QStringLiteral("Spectrum after"));
        after.step.vdc = 0.010;   // the runner sets it to the hold's potential (and vs-OCP flag) when the hold ends
        // conditioning: small plating/stripping cycles until the interface stops changing (a fresh sodium or lithium
        // surface keeps growing its film otherwise, and the polarisation then measures a moving target)
        SequenceStep cond;
        cond.step.kind = Technique::Current;
        cond.step.name = QStringLiteral("Conditioning");
        cond.step.value = 50e-6;
        cond.step.reverseS = 900;
        cond.step.cycles = 2;
        cond.step.interval = 5;
        cond.stableIfPct = 5;
        cond.maxRounds = 5;
        // The conditioning step is constant current, which the 1010E driver refuses until a recording shows the
        // vendor software's galvanostatic commands; it stays out of the default so the sequence runs as it stands.
        Q_UNUSED(cond);
        s.steps << rest(4 * 3600) << spectrum(QStringLiteral("Spectrum before")) << hold << after;
        break;
    }
    case PageWindow: {   // stability window
        s.name = QStringLiteral("Stability window");
        s.simCell = SimInstrument::BlockingCell;
        SequenceStep lsv;
        lsv.step.kind = Technique::Sweep;
        lsv.step.lsv = true;
        lsv.step.name = QStringLiteral("Sweep to oxidation");
        lsv.step.vsOcp = false;
        lsv.step.vInit = 2.85;   // replaced by the open circuit when vsOcp is off and vInit is the OCP: kept explicit
        lsv.step.v1 = 5.5;
        lsv.step.rate = 0.001;
        lsv.step.vStep = 0.002;
        lsv.analysed = true;
        s.steps << rest(600) << lsv;
        break;
    }
    case PageCv: {   // cyclic voltammetry: the scan rates in turn, one file
        s.name = QStringLiteral("Cyclic voltammetry");
        s.simCell = SimInstrument::RedoxCell;
        SequenceStep cv;
        cv.step.kind = Technique::Sweep;
        cv.step.name = QStringLiteral("Voltammograms");
        cv.step.vsOcp = false;
        cv.step.vInit = 0;
        cv.step.v1 = 0.8;
        cv.step.v2 = 0;
        cv.step.vFinal = 0;
        cv.step.rate = 0.01;
        cv.step.rates = {0.01, 0.02, 0.05, 0.1, 0.2};
        cv.step.vStep = 0.002;
        cv.step.cycles = 3;
        cv.step.areaCm2 = 0.0707;   // 3 mm disc
        cv.analysed = true;
        s.steps << rest(60) << cv;
        break;
    }
    case PageChrono: {   // chronoamperometry: a potential step past E° of the redox couple (Cottrell)
        s.name = QStringLiteral("Chronoamperometry");
        s.simCell = SimInstrument::RedoxCell;
        SequenceStep hold;
        hold.step.kind = Technique::Hold;
        hold.step.name = QStringLiteral("Potential step");
        hold.step.vsOcp = false;
        hold.step.value = 0.7;
        hold.step.duration = 60;
        hold.step.interval = 0.05;
        hold.step.areaCm2 = 0.0707;   // 3 mm disc
        hold.analysed = true;
        s.steps << rest(120) << hold;
        break;
    }
    case PageGalvanostatic: {   // plating-stripping of a symmetric sodium cell
        s.name = QStringLiteral("Galvanostatic cycling");
        s.simCell = SimInstrument::SodiumCell;
        SequenceStep cyc;
        cyc.step.kind = Technique::Current;
        cyc.step.name = QStringLiteral("Plating-stripping");
        cyc.step.value = 100e-6;
        cyc.step.reverseS = 600;
        cyc.step.cycles = 10;
        cyc.step.interval = 5;
        cyc.analysed = true;
        s.steps << rest(1800) << cyc;
        break;
    }
    case PageChargeDischarge: {   // constant-current charge and discharge of a capacitor
        s.name = QStringLiteral("Charge-discharge");
        s.simCell = SimInstrument::CapacitorCell;
        SequenceStep cyc;
        cyc.step.kind = Technique::Current;
        cyc.step.name = QStringLiteral("Charge-discharge");
        cyc.step.value = 1e-3;
        cyc.step.reverseS = 300;
        cyc.step.cycles = 5;
        cyc.step.interval = 2;
        cyc.analysed = true;
        s.steps << rest(60) << cyc;
        break;
    }
    case PageCellConstant:
        s.name = QStringLiteral("Cell constant");
        s.simCell = SimInstrument::BlockingCell;
        s.steps << spectrum(QStringLiteral("Impedance spectrum"), 1e5, 10);
        break;
    case PageInstrument:
        s.name = QStringLiteral("Instrument check");
        s.simCell = SimInstrument::ResistorCell;
        s.steps << spectrum(QStringLiteral("Impedance spectrum"), 1e5, 1);
        break;
    default:
        if (!extraSequence(page, &s)) return singleTechnique(Technique::Eis);
    }
    return s;
}

// the sequences of the analyses added in 0.7 (PageDrt ... PageArrhenius: DRT, double-layer capacitance, electron transfer,
// chronocoulometry, pulse voltammetry, GITT/PITT, conductivity against temperature)
bool extraSequence(int page, Sequence *out) {
    Sequence &s = *out;
    s.page = page;
    s.steps.clear();
    auto cvStep = [](const QString &name, double lo, double hi, const QVector<double> &rates, int cycles) {
        SequenceStep cv;
        cv.step.kind = Technique::Sweep;
        cv.step.name = name;
        cv.step.vsOcp = false;
        cv.step.vInit = lo;
        cv.step.v1 = hi;
        cv.step.v2 = lo;
        cv.step.vFinal = lo;
        cv.step.rate = rates.first();
        cv.step.rates = rates;
        cv.step.vStep = 0.001;
        cv.step.cycles = cycles;
        cv.step.areaCm2 = 0.0707;   // 3 mm disc
        cv.analysed = true;
        return cv;
    };
    switch (page) {
    case PageDrt:   // distribution of relaxation times
        s.name = QStringLiteral("Relaxation times (DRT)");
        s.simCell = SimInstrument::SodiumCell;
        s.steps << rest(1800) << spectrum(QStringLiteral("Impedance spectrum"), 1e5, 0.1);
        return true;
    case PageCdl:   // double-layer capacitance: a window without reactions, several rates
        s.name = QStringLiteral("Double-layer capacitance");
        s.simCell = SimInstrument::RedoxCell;
        s.steps << rest(60) << cvStep(QStringLiteral("Voltammograms in the double-layer window"), -0.1, 0.1, {0.01, 0.02, 0.05, 0.1, 0.2}, 2);
        return true;
    case PageElectronTransfer:   // electron transfer: the couple's peaks at rates up to 1 V/s
        s.name = QStringLiteral("Electron transfer rate");
        s.simCell = SimInstrument::RedoxCell;
        s.steps << rest(60) << cvStep(QStringLiteral("Voltammograms"), 0, 0.8, {0.02, 0.05, 0.1, 0.2, 0.5, 1.0}, 2);
        return true;
    case PageChronocoulometry: {   // chronocoulometry: a pre-step where nothing reacts, then a double step
        s.name = QStringLiteral("Chronocoulometry");
        s.simCell = SimInstrument::RedoxCell;
        SequenceStep pre;
        pre.step.kind = Technique::Hold;
        pre.step.name = QStringLiteral("Pre-step");
        pre.step.vsOcp = false;
        pre.step.value = 0.0;
        pre.step.duration = 10;
        pre.step.interval = 0.1;
        pre.step.areaCm2 = 0.0707;
        SequenceStep cc;
        cc.step.kind = Technique::Hold;
        cc.step.name = QStringLiteral("Double step");
        cc.step.coulometry = true;
        cc.step.vsOcp = false;
        cc.step.value = 0.7;
        cc.step.duration = 1;
        cc.step.step2V = 0.0;
        cc.step.step2S = 1;
        cc.step.interval = 0.002;
        cc.step.areaCm2 = 0.0707;
        cc.analysed = true;
        s.steps << rest(60) << pre << cc;
        return true;
    }
    case PagePulse: {   // differential pulse voltammetry: a blank and five standards (the solution changed between steps)
        s.name = QStringLiteral("Pulse voltammetry");
        s.simCell = SimInstrument::RedoxCell;
        s.steps << rest(60);
        for (double c : {0.0, 2.0, 4.0, 6.0, 8.0, 10.0}) {
            SequenceStep d;
            d.step.kind = Technique::Sweep;
            d.step.pulse = Step::Dpv;
            d.step.name = c == 0 ? QStringLiteral("Blank") : QStringLiteral("Standard %1 µM").arg(c);
            d.step.vsOcp = false;
            d.step.vInit = 0.2;
            d.step.v1 = 0.6;
            d.step.vStep = 0.005;
            d.step.pulseMv = 50;
            d.step.pulseS = 0.05;
            d.step.periodS = 0.5;
            d.step.areaCm2 = 0.0707;
            d.step.conc = c;
            d.step.concUnit = QStringLiteral("µM");
            d.analysed = true;
            s.steps << d;
        }
        return true;
    }
    case PageGitt: {   // GITT: current pulses with rests on an insertion electrode
        s.name = QStringLiteral("GITT / PITT");
        s.simCell = SimInstrument::IntercalationCell;
        SequenceStep g;
        g.step.kind = Technique::Current;
        g.step.name = QStringLiteral("GITT pulses");
        g.step.value = 340e-6;
        g.step.duration = 60;
        g.step.restS = 900;
        g.step.pulses = 20;
        g.step.interval = 2;
        g.step.areaCm2 = 1;
        g.analysed = true;
        s.steps << rest(600) << g;
        return true;
    }
    case PageArrhenius:   // conductivity against temperature: a spectrum at each temperature after it settles
        s.name = QStringLiteral("Conductivity vs temperature");
        s.simCell = SimInstrument::BlockingCell;
        for (double t : {25.0, 35.0, 45.0, 55.0, 65.0, 75.0}) {
            SequenceStep r = rest(1800);
            r.step.name = QStringLiteral("Settle at %1 °C").arg(t);
            SequenceStep e = spectrum(QStringLiteral("Spectrum %1 °C").arg(t), 1e5, 10);
            e.step.tempC = t;
            s.steps << r << e;
        }
        return true;
    default: return false;
    }
}

QString stepFileName(int k, const SequenceStep &s) {
    QString n = s.step.name;
    n.replace(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]")), QStringLiteral("-"));
    return QStringLiteral("%1 %2.DTA").arg(k + 1, 2, 10, QChar('0')).arg(n);
}

}  // namespace echem
