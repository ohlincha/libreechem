#include "core/simcell.h"

#include <QThread>
#include <algorithm>
#include <cmath>
#include <vector>

namespace echem {

namespace {
constexpr double kPi2 = 3.14159265358979323846;
using cd = std::complex<double>;

// sodium cell
constexpr double kRb = 12.0;          // electrolyte in the separator, ohm
constexpr double kRi0 = 40.0;         // interface at assembly, ohm
constexpr double kFilm = 0.018;       // interface growth of a conditioned cell, per hour
constexpr double kFresh = 0.4;        // extra growth of a fresh surface, per hour, fading with age and with charge passed
constexpr double kFreshAge = 6 * 3600;   // s
constexpr double kFreshCharge = 0.15;    // C: plating/stripping this much settles the surface
constexpr double kQi = 5e-6, kNi = 0.9;
constexpr double kSigmaW = 30;        // Warburg, ohm s^-1/2
constexpr double kTau = 900;          // concentration relaxation, s
// blocking cell
constexpr double kRbBlock = 2.6, kLeads = 2e-7, kQb = 1.2e-5, kNb = 0.92, kOcpBlock = 2.85;
// redox cell: reversible one-electron couple, only the reduced form in solution at the start
constexpr double kE0 = 0.40, kDiff = 2.4e-5, kConc = 1e-6 /* mol/cm³ = 1 mM */, kCdl = 20e-6 /* F/cm² */, kRu = 50, kOcpRedox = 0.10;
constexpr double kF = 96485.33212, kRT = 8.314462618 * 298.15;
// test cell
constexpr double kR0 = 100, kR1 = 1000, kC1 = 1e-6;
// capacitor
constexpr double kCap = 0.5, kEsr = 2.0, kLeak = 5e4;
// resistor
constexpr double kRes = 1000, kStray = 20e-12;
// redox cell: adsorbed reactant (chronocoulometry)
constexpr double kGammaAds = 2e-11;   // mol/cm²
// intercalation cell: a dense film, 5 mg of a host of M 97.87 g/mol and V_M 20.6 cm³/mol on 1 cm²
constexpr double kInsMassG = 5e-3, kInsMolar = 97.87, kInsVm = 20.6, kInsArea = 1.0;
constexpr double kInsL = kInsMassG * kInsVm / (kInsMolar * kInsArea);   // cm (about 10.5 µm)
constexpr double kInsR = 20;          // ohm, electrolyte and contacts
constexpr double kInsX0 = 0.9;        // stoichiometry at assembly
constexpr int kInsNodes = 200;
double insOcv(double x) {             // V: falls as the host fills (x up)
    x = std::clamp(x, 1e-6, 1 - 1e-6);
    return 3.9 - 0.0257 * std::log(x / (1 - x)) - 0.25 * (x - 0.5);
}
double insD(double x) { return 1e-9 * std::pow(10.0, -1.2 * (x - 0.6)); }   // cm²/s
// the concentration a step states, mol/cm³ (NaN: none)
double molPerCm3(double conc, const QString &unit) {
    if (!std::isfinite(conc)) return kNaN;
    const QString u = unit.trimmed();
    if (u == QLatin1String("M") || u == QLatin1String("mol/L")) return conc * 1e-3;
    if (u == QLatin1String("mM")) return conc * 1e-6;
    if (u == QLatin1String("nM")) return conc * 1e-12;
    return conc * 1e-9;   // µM
}
}  // namespace

SimInstrument::SimInstrument(Cell cell, double speed) : m_cell(cell), m_speed(speed) {}

QString SimInstrument::name() const {
    switch (m_cell) {
    case TestCell: return QStringLiteral("Practice run: test cell");
    case BlockingCell: return QStringLiteral("Practice run: blocking cell");
    case SodiumCell: return QStringLiteral("Practice run: sodium cell");
    case RedoxCell: return QStringLiteral("Practice run: redox couple (1 mM, 3 mm disc)");
    case CapacitorCell: return QStringLiteral("Practice run: capacitor (0.5 F)");
    case ResistorCell: return QStringLiteral("Practice run: resistor (1 kΩ)");
    case CorrodingCell: return QStringLiteral("Practice run: corroding steel (1 cm²)");
    case PassiveCell: return QStringLiteral("Practice run: stainless steel in chloride (1 cm²)");
    case RdeCell: return QStringLiteral("Practice run: rotating disc (1 mM, 5 mm disc)");
    case SemiconductorCell: return QStringLiteral("Practice run: n-type oxide electrode (1 cm²)");
    case IntercalationCell: return QStringLiteral("Practice run: insertion electrode (10 µm film)");
    }
    return {};
}

int SimInstrument::rangeFor(double i) {
    const double a = std::abs(i);
    if (!(a > 0)) return 3;
    return std::clamp(int(std::ceil(std::log10(a / 0.9) + 12)), 3, 11);   // full scale 10^(n-12) A
}

double SimInstrument::interfaceR() const { return kRi0 * (1 + m_film); }

double SimInstrument::ocpNow() const {
    switch (m_cell) {
    case TestCell: return 0;
    case BlockingCell: return kOcpBlock - 0.05 * std::exp(-m_age / 1800);
    case SodiumCell: return 0.0015 * std::exp(-m_age / 1800);   // two sodium electrodes: near zero, settling after assembly
    case RedoxCell: return kOcpRedox;
    case CapacitorCell: return m_vc;
    case ResistorCell: return 0;
    case CorrodingCell: return -0.45 + 0.03 * std::exp(-m_age / 900);   // settling after immersion
    case PassiveCell: return -0.15 + 0.05 * (1 - std::exp(-m_age / 1200));   // the passive film thickening
    case RdeCell: return 0.05;
    case SemiconductorCell: return -0.2;
    case IntercalationCell: return insOcv(m_x.empty() ? kInsX0 : m_x.front());
    }
    return 0;
}

cd SimInstrument::impedance(double f) const {
    const double w = 2 * kPi2 * f;
    const cd jw(0, w);
    switch (m_cell) {
    case TestCell:
    case RedoxCell: return kR0 + 1.0 / (1.0 / kR1 + jw * kC1);
    case CapacitorCell: return kEsr + 1.0 / (jw * kCap + 1.0 / kLeak);
    case ResistorCell: return 1.0 / (1.0 / kRes + jw * kStray);
    case BlockingCell: {
        if (std::isnan(m_tempC)) return jw * kLeads + kRbBlock + 1.0 / (kQb * std::pow(jw, kNb));
        // with a stated temperature: a polymer electrolyte film, 2 kΩ at 25 °C, following VTF (σ ∝ T^-½ exp(−B/(T − T0)))
        const double T = std::max(205.0, m_tempC + 273.15), T25 = 298.15, B = 1000, T0 = 200;
        const double ratio = std::sqrt(T25 / T) * std::exp(-B / (T - T0) + B / (T25 - T0));   // σ(T)/σ(25 °C)
        return jw * kLeads + 2000 / ratio + 1.0 / (2e-6 * std::pow(jw, kNb));
    }
    case IntercalationCell: {
        // electrolyte, charge transfer ‖ double layer, then finite diffusion into the film (reflective end)
        const double x = m_x.empty() ? kInsX0 : m_x.front();
        const double rct = 30, cdl = 2e-5, dEdx = 0.0257 / (x * (1 - x)) + 0.25;
        const double rd = dEdx * kInsL * kInsVm / (kF * insD(x) * kInsArea);   // ohm
        const double td = kInsL * kInsL / insD(x);
        const cd sq = std::sqrt(jw * td);
        const cd zd = rd * (sq.real() > 25 ? cd(1) : 1.0 / std::tanh(sq)) / sq;
        return kInsR + 1.0 / (1.0 / (rct + zd) + jw * cdl);
    }
    case SodiumCell: {
        const cd zq = 1.0 / (kQi * std::pow(jw, kNi));
        return kRb + 1.0 / (1.0 / interfaceR() + 1.0 / zq) + kSigmaW * cd(1, -1) / std::sqrt(w);
    }
    case CorrodingCell: {   // Ru + Rp ‖ Cdl at the corrosion potential: Rp = B/icorr
        const double b = 0.070 * 0.120 / (std::log(10.0) * (0.070 + 0.120)), rp = b / 5e-6;
        return 2.0 + 1.0 / (m_area / rp + 40e-6 * m_area * std::pow(jw, 0.9));   // a CPE double layer, as on real metals
    }
    case PassiveCell: return 5.0 + 1.0 / (m_area / 2e5 + 30e-6 * m_area * std::pow(jw, 0.9));
    case RdeCell: return 30.0 + 1.0 / (m_area / 100.0 + jw * 20e-6 * m_area);
    case SemiconductorCell: return impedanceAt(f, ocpNow());
    }
    return 0;
}

double SimInstrument::noise(double scale) {
    std::normal_distribution<double> n(0, 1);
    return scale * n(m_rng);
}

void SimInstrument::wait(double simSeconds, const std::atomic_bool &stop) {
    if (m_cell == SodiumCell)
        m_film += (kFilm + kFresh * std::exp(-m_age / kFreshAge) * std::exp(-m_charge / kFreshCharge)) * simSeconds / 3600;
    m_charge += std::abs(m_current) * simSeconds;
    if (m_cell == CapacitorCell && m_current == 0) m_vc -= m_vc / kLeak * simSeconds / kCap;   // at rest: the leak
    m_age += simSeconds;
    double ms = simSeconds * 1000 / std::max(1.0, m_speed);
    if (ms < 1) return;   // fast-forwarded: no sleep (a zero sleep still costs a scheduler round)
    while (ms > 0 && !stop) {
        QThread::msleep(ulong(std::min(ms, 50.0)));
        ms -= 50;
    }
}

bool SimInstrument::validSampleCount(const Step &s) {
    constexpr double maxSamples = 2000000;
    double count = 0;
    if (s.kind == Technique::Eis) {
        const double potentials = std::isfinite(s.msTo) ? std::abs(s.msTo - s.vdc) / s.msStep + 1 : 1;
        count = (std::abs(std::log10(s.fStart) - std::log10(s.fEnd)) * s.perDecade + 2) * potentials;
        if (!(s.fStart > 0 && s.fEnd > 0 && s.perDecade > 0) || (std::isfinite(s.msTo) && !(s.msStep > 0)))
            count = INFINITY;
    } else if (s.kind == Technique::Sweep) {
        const double span = std::abs(s.v1 - s.vInit);
        count = s.pulse != Step::NoPulse || s.lsv ? (span / s.vStep + 2) :
            (span + std::abs(s.v2 - s.v1) + std::abs(s.vFinal - s.v2) +
              2.0 * s.cycles * std::abs(s.v2 - s.v1)) / s.vStep + 2.0 * s.cycles + 2;
        if (!(s.vStep > 0 && s.rate > 0 && s.cycles >= 1 && s.cycles <= 10000)) count = INFINITY;
        if (s.pulse != Step::NoPulse && count > 10000) count = INFINITY;
    } else {
        const double total = s.kind == Technique::Current && s.pulses > 0 ? s.pulses * (s.duration + s.restS) :
                             s.kind == Technique::Current && s.reverseS > 0 ? 2 * s.reverseS * s.cycles :
                             s.kind == Technique::Hold && s.steps > 0 ? s.steps * s.duration :
                             s.duration + (s.coulometry ? std::max(0.0, s.step2S) : 0);
        count = total / s.interval + 1;
        if (!(s.interval > 0 && 60 / s.interval < INT32_MAX && s.duration > 0) ||
            s.cycles < 1 || s.cycles > 10000 || s.restS < 0) count = INFINITY;
    }
    return count > 0 && count <= maxSamples;
}

bool SimInstrument::run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
                        QString *error) {
    if (error) error->clear();
    if (!validSampleCount(s)) {
        if (error) *error = QStringLiteral("Invalid settings or too many simulated samples.");
        return false;
    }
    if (s.kind == Technique::Sweep && s.pulse != Step::NoPulse) {
        Step pulse = s;
        if (s.vsOcp) pulse.vInit += ocp, pulse.v1 += ocp;
        return runPulse(pulse, onPoint, stop, error);
    }
    if (s.kind == Technique::Hold && s.coulometry && s.steps <= 0) {
        Step chrono = s;
        if (s.vsOcp) chrono.value += ocp, chrono.step2V += ocp;
        chrono.vsOcp = false;
        return runCoulometry(chrono, onPoint, stop);
    }
    if (m_cell >= CorrodingCell && m_cell <= SemiconductorCell) return runKinetics(s, ocp, onPoint, stop, error);
    auto abs = [&](double v) { return s.vsOcp ? v + ocp : v; };
    switch (s.kind) {
    case Technique::Ocp: {
        double last = ocpNow(), t = 0;
        QVector<double> hist;
        for (int k = 0; t <= s.duration && !stop; ++k) {
            Point p;
            p.t = t;
            p.v = ocpNow() + noise(5e-6);
            p.i = 0;
            p.range = 3;
            onPoint(p);
            hist << p.v;
            // settled: the drift over the last minute (or more, with a long interval) below the limit, per minute
            const int back = std::max(1, int(std::ceil(60 / s.interval)));
            if (s.settleMvPerMin > 0 && hist.size() > back && t >= 60) {
                const double drift = std::abs(hist.last() - hist[hist.size() - 1 - back]) * 1e3 / (back * s.interval / 60);
                if (drift < s.settleMvPerMin) return true;
            }
            last = p.v;
            wait(s.interval, stop);
            t += s.interval;
        }
        Q_UNUSED(last);
        return !stop;
    }
    case Technique::Eis: {
        m_tempC = s.tempC;
        const int n = std::max(2, int(std::round(std::abs(std::log10(s.fStart / s.fEnd)) * s.perDecade)) + 1);
        double t = 0;
        for (int k = 0; k < n && !stop; ++k) {
            const double f = s.fStart * std::pow(s.fEnd / s.fStart, double(k) / (n - 1));
            const cd z = impedance(f);
            Point p;
            p.f = f;
            p.z = cd(z.real() * (1 + noise(0.002)), z.imag() * (1 + noise(0.002)) + noise(0.001) * std::abs(z));
            const double dt = std::max(1.0, 3.0 / f);   // a few periods, at least a second
            t += dt;
            p.t = t;
            p.v = abs(s.vdc);
            p.i = m_cell == SodiumCell ? (s.vsOcp ? s.vdc : p.v - ocpNow()) / (kRb / m_tPlus + interfaceR()) : 0;
            p.range = rangeFor(s.vacMv * 1e-3 * std::sqrt(2) / std::abs(z));
            wait(dt, stop);
            onPoint(p);
        }
        return !stop;
    }
    case Technique::Hold: {
        if (m_cell == IntercalationCell) return runInsertion(s, onPoint, stop);

        m_lastV = abs(s.value);
        // against the open circuit measured at the start of the sequence (the cell's emf is taken as constant within it)
        const double dv = s.vsOcp ? s.value : s.value - ocpNow();
        double t = s.t0;
        while (t <= s.t0 + s.duration && !stop) {
            double i = 0;
            switch (m_cell) {
            case TestCell: {
                const double tau = kR0 * kR1 * kC1 / (kR0 + kR1);
                i = dv / (kR0 + kR1) + (dv / kR0 - dv / (kR0 + kR1)) * std::exp(-t / tau);
                break;
            }
            case RedoxCell: {
                // a step from rest to E: the reduced form oxidised at the surface as far as the Nernst equation allows, its
                // supply by diffusion falling as 1/sqrt(t) (Cottrell), and the double layer charging through Ru
                const double e = s.vsOcp ? ocp + s.value : s.value, area = s.areaCm2 > 0 ? s.areaCm2 : 1;
                const double te = std::max(t, s.interval / 2);
                const double share = 1 / (1 + std::exp(-kF * (e - kE0) / kRT));
                i = kF * area * kConc * std::sqrt(kDiff / (3.14159265358979323846 * te)) * share +
                    (e - ocpNow()) / kRu * std::exp(-te / (kRu * kCdl * area));
                break;
            }
            case BlockingCell: i = dv / kRbBlock * std::exp(-t / (kRbBlock * 1e-5)) + dv / 2e7; break;
            case ResistorCell: i = dv / kRes; break;
            case CapacitorCell: {   // charging through the series resistance (exact over the interval)
                const double v = s.vsOcp ? ocp + s.value : s.value;
                i = (v - m_vc) / kEsr;
                m_vc = v - (v - m_vc) * std::exp(-s.interval / (kEsr * kCap));
                break;
            }
            case IntercalationCell: break;
            case SodiumCell: {
                // steady: the electrolyte's resistance raised by concentration polarisation, Rb/t+; relaxing from
                // dV/(Rb+Ri) with the separator's diffusion time; the interface keeps growing
                const double ri = interfaceR();
                const double ss = dv / (kRb / m_tPlus + ri), i0 = dv / (kRb + ri);
                i = ss + (i0 - ss) * std::exp(-t / kTau);
                break;
            }
            default: break;   // the kinetics cells run in runKinetics
            }
            Point p;
            p.t = t;
            p.v = abs(s.value) + noise(2e-6);
            p.i = i * (1 + noise(0.0005));
            p.range = rangeFor(i);
            onPoint(p);
            wait(s.interval, stop);
            t += s.interval;
        }
        return !stop;
    }
    case Technique::Current: {
        if (m_cell == IntercalationCell) return runInsertion(s, onPoint, stop);
        double t = 0;
        const double total = s.reverseS > 0 ? 2 * s.reverseS * s.cycles : s.duration;
        // reversing: the last point closes the last half (no point at the very end that starts a half of its own)
        while ((s.reverseS > 0 ? t < total - 1e-9 : t <= total) && !stop) {
            // plating/stripping: the current reverses every reverseS; each half starts its own polarisation
            // (the point at the very end belongs to the last half, not to a half of its own)
            const int half = s.reverseS > 0 ? std::min(int(t / s.reverseS), 2 * s.cycles - 1) : 0;
            const double i = (half % 2 ? -1 : 1) * s.value, tl = s.reverseS > 0 ? t - half * s.reverseS : t;
            double v = ocpNow();
            switch (m_cell) {
            case TestCell:
            case RedoxCell: v += i * (kR0 + kR1 * (1 - std::exp(-tl / (kR1 * kC1)))); break;
            case BlockingCell: v += i * kRbBlock + i * tl / 1e-5; break;   // charging the double layer
            case ResistorCell: v += i * kRes; break;
            case CapacitorCell:   // sampled at the end of each interval: the charge it brought, and the series R
                if (t > 0) m_vc += (i - m_vc / kLeak) * s.interval / kCap;
                v = m_vc + i * kEsr;
                break;
            case SodiumCell: v += i * (kRb + interfaceR()) + i * kRb * (1 / m_tPlus - 1) * (1 - std::exp(-tl / kTau)); break;
            default: break;
            }
            Point p;
            p.t = t;
            p.v = v + noise(5e-6);
            p.i = i;
            p.range = rangeFor(i);
            p.cycle = s.reverseS > 0 ? half / 2 + 1 : 1;
            onPoint(p);
            m_current = i;
            wait(s.interval, stop);
            t += s.interval;
        }
        m_current = 0;
        return !stop;
    }
    case Technique::Sweep: {

        const QVector<double> rates = sweepRates(s);
        for (double r : rates)
            if (!(r > 0)) {
                if (error) *error = QStringLiteral("The scan rates must be positive.");
                return false;
            }
        if (!(s.vStep > 0)) {
            if (error) *error = QStringLiteral("The step must be positive.");
            return false;
        }
        // vertices
        QVector<double> vs{abs(s.vInit), abs(s.v1)};
        if (!s.lsv) {
            for (int c = 0; c < s.cycles; ++c) {
                vs << abs(s.v2);
                vs << (c + 1 < s.cycles ? abs(s.v1) : abs(s.vFinal));
            }
        }
        double t = 0;
        int cycle = 1;
        const double area = s.areaCm2 > 0 ? s.areaCm2 : 1;
        for (int ri = 0; ri < rates.size() && !stop; ++ri) {
            const double rate = rates[ri], dt0 = s.vStep / rate;   // the nominal time per point (sets the grid)
            // redox cell: concentration of the reduced form on a grid from the electrode (backward Euler, the
            // Nernst equation at the surface); the solution is at rest (uniform) before each scan rate
            std::vector<double> cr, rhs, cp, ca, cb;
            double dx = 0;
            const int sub = 4;
            if (m_cell == RedoxCell) {
                double span = 0;
                for (int k = 0; k + 1 < vs.size(); ++k) span += std::abs(vs[k + 1] - vs[k]);
                const double total = span / rate;
                dx = std::sqrt(kDiff * dt0 / sub);
                const int n = std::clamp(int(6 * std::sqrt(kDiff * total) / dx) + 10, 50, 20000);
                cr.assign(n, kConc);
                rhs.assign(n, 0);
                cp.assign(n, 0);
                ca.assign(n, 0);
                cb.assign(n, 0);
            }
            // one backward-Euler step from cr with the surface held at surf, into out
            auto diffuse = [&](double surf, double lam, std::vector<double> &out) {
                const int m = int(cr.size());
                double *R = rhs.data(), *P = cp.data(), *O = out.data();
                for (int j = 0; j < m; ++j) R[j] = cr[j];
                R[1] += lam * surf;
                R[m - 2] += lam * kConc;
                const double bdiag = 1 + 2 * lam;
                P[1] = -lam / bdiag;
                R[1] /= bdiag;
                for (int j = 2; j < m - 1; ++j) {
                    const double den = bdiag + lam * P[j - 1];
                    P[j] = -lam / den;
                    R[j] = (R[j] + lam * R[j - 1]) / den;
                }
                O[m - 2] = R[m - 2];
                for (int j = m - 3; j >= 1; --j) O[j] = R[j] - P[j] * O[j + 1];
                O[0] = surf;
                O[m - 1] = kConc;
            };
            auto grad = [&](const std::vector<double> &c) { return (-3 * c[0] + 4 * c[1] - c[2]) / (2 * dx); };
            for (int seg = 0; seg + 1 < vs.size() && !stop; ++seg) {
                const double a = vs[seg], b = vs[seg + 1];
                if (std::abs(b - a) < 1e-12) continue;   // a leg of no length
                const int n = std::max(1, int(std::round(std::abs(b - a) / s.vStep)));
                // the time per point from the actual step of this leg, so that the rate is the one set
                const double dt = std::abs(b - a) / n / rate;
                for (int k = (seg == 0 ? 0 : 1); k <= n && !stop; ++k) {
                    const double e = a + (b - a) * k / n, dir = b > a ? 1 : -1;
                    double i = 0;
                    switch (m_cell) {
                    case TestCell: i = (e - ocpNow()) / (kR0 + kR1) + kC1 * rate * dir; break;
                    case BlockingCell:
                        // vs sodium: double-layer charging, oxidation of the electrolyte above ~4.6 V, a little reduction
                        // near 0.5 V
                        {   // the oxidation levels off near 20 mA/cm² (supply of the electrolyte to the surface)
                            const double ox = 2e-6 * std::exp((e - 4.6) / 0.06);
                            i = area * (2e-5 * rate * dir + ox / (1 + ox / 2e-2) - 1e-6 * std::exp(-(e - 0.5) / 0.08));
                        }
                        break;
                    case SodiumCell: i = (e - ocpNow()) / (kRb + interfaceR()) + 5e-6 * rate * dir; break;
                    case CapacitorCell: i = kCap * rate * dir + e / kLeak; m_vc = e; break;
                    case ResistorCell: i = e / kRes; break;
                    case IntercalationCell: i = 2e-5 * rate * dir + (e - ocpNow()) / 2000; break;
                    case RedoxCell: {
                        // the electrode sees e less the iR drop of this current: the diffusion step is linear in the
                        // surface concentration, so solve for surface held empty and full, then find the surface
                        // concentration consistent with the Nernst equation at e − i·Ru (bisection; monotonic)
                        const double cap = kCdl * area * rate * dir;
                        const double lam = kDiff * (dt / sub) / (dx * dx);
                        auto solveSurf = [&](double ia, double ib) {   // current = ia + (ib − ia)·surf/kConc
                            double lo = 0, hi = kConc;
                            for (int it = 0; it < 60; ++it) {
                                const double mid = (lo + hi) / 2, cur = ia + (ib - ia) * mid / kConc + cap;
                                const double nernst = kConc / (1 + std::exp(kF * (e - cur * kRu - kE0) / kRT));
                                (mid > nernst ? hi : lo) = mid;
                            }
                            return (lo + hi) / 2;
                        };
                        double surf;
                        if (seg > 0 || k > 0) {
                            for (int ss = 0; ss < sub; ++ss) {
                                diffuse(0, lam, ca);
                                diffuse(kConc, lam, cb);
                                const double ia = kF * area * kDiff * grad(ca), ib = kF * area * kDiff * grad(cb);
                                surf = solveSurf(ia, ib);
                                const double f = surf / kConc;
                                for (size_t j = 0; j < cr.size(); ++j) cr[j] = ca[j] + (cb[j] - ca[j]) * f;
                            }
                        } else {   // the first point: no time has passed, no faradaic current yet
                            surf = kConc / (1 + std::exp(kF * (e - cap * kRu - kE0) / kRT));
                            cr[0] = surf;
                        }
                        // oxidation current: the reduced form diffusing in to the surface
                        i = kF * area * kDiff * grad(cr) + cap;
                        break;
                    }
                    default: break;
                    }
                    Point p;
                    p.t = t;
                    p.v = e + noise(2e-6);
                    p.i = i * (1 + noise(0.003)) + noise(2e-10);
                    if (std::abs(p.i) > 0.3) {   // past the largest range: clipped and flagged, as the instrument would
                        p.i = std::copysign(0.3, p.i);
                        p.overload = true;
                    }
                    p.range = rangeFor(p.i);
                    p.cycle = cycle;
                    onPoint(p);
                    wait(dt, stop);
                    t += dt;
                }
                // a cycle (limit 1 → limit 2 → limit 1) ends with segments 2, 4, 6, ...; cycles number on across rates
                if (!s.lsv && seg >= 2 && seg % 2 == 0) ++cycle;
            }
        }
        return !stop;
    }
    }
    return false;
}

// ------------------------------------------------------------------ corrosion, rotating disc, semiconductor

namespace {
// corroding steel
constexpr double kIcorr = 5e-6, kBa = 0.070, kBc = 0.120, kRuCorr = 2.0, kCdlCorr = 40e-6;
// passive alloy: passive current, pitting and repassivation potentials, pit growth
constexpr double kIpass = 1e-6, kEpit = 0.35, kErp = 0.05, kPitStart = 1e-4, kPitGrowth = 0.004, kPitMax = 5e-3, kJpit = 1.0, kRuPass = 5.0;
// rotating disc: oxidation of the reduced form only present at the start
constexpr double kRdeC = 1e-6, kRdeD = 7e-6, kRdeNu = 0.01, kRdeK0 = 0.002, kRdeE0 = 0.25, kRuRde = 30;
// semiconductor (n-type): flat band, donor density (cm^-3), permittivity
constexpr double kEfb = -0.5, kNd = 1e19, kEpsR = 30, kRsSc = 20;
}  // namespace

cd SimInstrument::impedanceAt(double f, double e) const {
    if (m_cell != SemiconductorCell) return impedance(f);
    const double kT = kRT / kF, q = 1.602176634e-19, eps0 = 8.8541878128e-14;
    const double x = std::max(0.005, e - kEfb - kT);
    const double csc = std::sqrt(q * kEpsR * eps0 * kNd / (2 * x)) * std::pow(f / 1000, -0.01);   // F/cm², slight dispersion
    const cd jw(0, 2 * kPi2 * f);
    return kRsSc + 1.0 / (m_area / 1e7 + jw * csc * m_area);
}

double SimInstrument::kineticCurrent(double e, double rpm, double dt) {
    switch (m_cell) {
    case CorrodingCell: {
        const double eta = e - ocpNow();
        return kIcorr * (std::pow(10, eta / kBa) - std::pow(10, -eta / kBc));
    }
    case PassiveCell: {
        if (dt > 0) {   // pits start at the pitting potential, grow while above the repassivation potential
            if (m_pitArea == 0 && e >= kEpit) m_pitArea = kPitStart;
            if (m_pitArea > 0) m_pitArea = e < kErp ? 0 : std::min(kPitMax, m_pitArea * std::exp(kPitGrowth * dt));
        }
        const double eta = e - ocpNow();
        double i = kIpass * (1 - std::pow(10, -eta / 0.12)) + 1e-6 * std::pow(10, (e - 1.1) / 0.12);   // passive; oxygen
        if (m_pitArea > 0 && e > kErp) i += m_pitArea * kJpit * (1 - std::exp(-(e - kErp) / 0.05));
        return i;
    }
    case RdeCell: {
        const double f = kF / kRT, omega = 2 * kPi2 * std::max(rpm, 1.0) / 60;
        const double m = 0.620 * std::pow(kRdeD, 2.0 / 3) * std::sqrt(omega) * std::pow(kRdeNu, -1.0 / 6);   // cm/s
        const double kf = kRdeK0 * std::exp(0.5 * f * (e - kRdeE0)), kb = kRdeK0 * std::exp(-0.5 * f * (e - kRdeE0));
        return kF * kRdeC * kf / (1 + kf / m + kb / m);   // per cm²
    }
    case SemiconductorCell: return 1e-7 * (e - ocpNow());   // a small leakage
    default: return 0;
    }
}

bool SimInstrument::runKinetics(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
                                QString *error) {
    auto abs = [&](double v) { return s.vsOcp ? v + ocp : v; };
    const double ru = m_cell == CorrodingCell ? kRuCorr : m_cell == PassiveCell ? kRuPass : m_cell == RdeCell ? kRuRde : kRsSc;
    m_area = s.areaCm2 > 0 ? s.areaCm2 : 1;   // currents and impedances follow the area the file will carry
    const double area = m_area;
    const double cdl = (m_cell == CorrodingCell ? kCdlCorr : m_cell == RdeCell ? 20e-6 : 30e-6) * area;
    // the current at an applied potential: the electrode sees it less the iR drop (bisection; the current rises with it)
    auto solve = [&](double eApplied, double rpm) {
        double lo = -0.5, hi = 0.5;
        for (int it = 0; it < 90; ++it) {
            const double mid = 0.5 * (lo + hi);
            (mid - area * kineticCurrent(eApplied - mid * ru, rpm, 0) > 0 ? hi : lo) = mid;
        }
        return 0.5 * (lo + hi);
    };
    switch (s.kind) {
    case Technique::Ocp: {
        double t = 0, transient = 0;
        std::uniform_real_distribution<double> u(0, 1);
        QVector<double> hist;
        while (t <= s.duration && !stop) {
            if (m_cell == PassiveCell && u(m_rng) < 0.004) transient = -0.004;   // a metastable pit
            Point p;
            p.t = t;
            p.v = ocpNow() + transient + noise(2e-5);
            transient *= 0.6;
            p.i = 0;
            p.range = 3;
            onPoint(p);
            hist << p.v;
            const int back = std::max(1, int(std::ceil(60 / s.interval)));
            if (s.settleMvPerMin > 0 && hist.size() > back && t >= 60) {
                const double drift = std::abs(hist.last() - hist[hist.size() - 1 - back]) * 1e3 / (back * s.interval / 60);
                if (drift < s.settleMvPerMin) return true;
            }
            wait(s.interval, stop);
            t += s.interval;
        }
        return !stop;
    }
    case Technique::Eis: {
        const int n = std::max(2, int(std::round(std::abs(std::log10(s.fStart / s.fEnd)) * s.perDecade)) + 1);
        QVector<double> vs{abs(s.vdc)};
        if (std::isfinite(s.msTo) && s.msStep > 0) {   // a Mott-Schottky series
            const double to = abs(s.msTo), dir = to >= vs[0] ? 1 : -1;
            for (double v = vs[0] + dir * s.msStep; (to - v) * dir > -1e-9; v += dir * s.msStep) vs << v;
        }
        double t = 0;
        for (double v : vs)
            for (int k = 0; k < n && !stop; ++k) {
                const double f = s.fStart * std::pow(s.fEnd / s.fStart, double(k) / (n - 1));
                const cd z = impedanceAt(f, v);
                Point p;
                p.f = f;
                p.z = cd(z.real() * (1 + noise(0.002)), z.imag() * (1 + noise(0.002)) + noise(0.001) * std::abs(z));
                const double dt = std::max(1.0, 3.0 / f);
                t += dt;
                p.t = t;
                p.v = v;
                p.i = area * kineticCurrent(v, s.rpm, 0);
                p.range = rangeFor(s.vacMv * 1e-3 * std::sqrt(2) / std::abs(z));
                wait(dt, stop);
                onPoint(p);
            }
        return !stop;
    }
    case Technique::Hold: {
        double t = s.t0;
        while (t <= s.t0 + s.duration && !stop) {
            kineticCurrent(abs(s.value), s.rpm, s.interval);
            const double i = solve(abs(s.value), s.rpm);
            Point p;
            p.t = t;
            p.v = abs(s.value) + noise(2e-6);
            p.i = i * (1 + noise(0.001));
            p.range = rangeFor(i);
            onPoint(p);
            wait(s.interval, stop);
            t += s.interval;
        }
        return !stop;
    }
    case Technique::Current: {
        double t = 0;
        while (t <= s.duration && !stop) {
            double lo = -3, hi = 3;   // the electrode potential that carries the current
            for (int it = 0; it < 80; ++it) {
                const double mid = 0.5 * (lo + hi);
                (area * kineticCurrent(mid, s.rpm, 0) > s.value ? hi : lo) = mid;
            }
            kineticCurrent(0.5 * (lo + hi), s.rpm, s.interval);
            Point p;
            p.t = t;
            p.v = 0.5 * (lo + hi) + s.value * ru + noise(2e-5);
            p.i = s.value;
            p.range = rangeFor(s.value);
            onPoint(p);
            wait(s.interval, stop);
            t += s.interval;
        }
        return !stop;
    }
    case Technique::Sweep: {
        if (!(s.rate > 0) || !(s.vStep > 0)) {
            if (error) *error = QStringLiteral("The scan rate and the step must be positive.");
            return false;
        }
        QVector<double> vs{abs(s.vInit), abs(s.v1)};
        if (!s.lsv)
            for (int c = 0; c < s.cycles; ++c) vs << abs(s.v2) << (c + 1 < s.cycles ? abs(s.v1) : abs(s.vFinal));
        double t = 0;
        for (int seg = 0; seg + 1 < vs.size() && !stop; ++seg) {
            const double a = vs[seg], b = vs[seg + 1];
            if (std::abs(b - a) < 1e-12) continue;
            const int n = std::max(1, int(std::round(std::abs(b - a) / s.vStep)));
            const double dt = std::abs(b - a) / n / s.rate, dir = b > a ? 1 : -1;
            for (int k = (seg == 0 ? 0 : 1); k <= n && !stop; ++k) {
                const double e = a + (b - a) * k / n;
                kineticCurrent(e, s.rpm, dt);   // pits grow
                const double i = solve(e, s.rpm) + cdl * s.rate * dir * (1 - std::exp(-t / 2.0));
                Point p;
                p.t = t;
                p.v = e + noise(2e-6);
                p.i = i * (1 + noise(0.002)) + noise(2e-10);
                p.range = rangeFor(p.i);
                p.cycle = 1;
                onPoint(p);
                wait(dt, stop);
                t += dt;
                // cyclic polarisation: reverse once the current reaches the apex current
                if (seg == 0 && s.apexI > 0 && std::abs(p.i) >= s.apexI && k < n) {
                    vs[1] = e;
                    break;
                }
            }
        }
        return !stop;
    }
    }
    return false;
}

// ---- pulse voltammetry on the redox cell: reversible, so the surface holds the Nernst ratio of each potential and the
// current is the sum of the Cottrell responses to every change of it (equal diffusion coefficients)
bool SimInstrument::runPulse(const Step &s, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
                             QString *error) {
    if (!(s.vStep > 0) || !(s.pulseS > 0) || (s.pulse == Step::Dpv && !(s.periodS > s.pulseS))) {
        if (error) *error = QStringLiteral("The step, pulse width and period must be positive (period longer than the pulse).");
        return false;
    }
    const double area = s.areaCm2 > 0 ? s.areaCm2 : 1;
    const double c = m_cell == RedoxCell ? (std::isfinite(s.conc) ? molPerCm3(s.conc, s.concUnit) : kConc) : 0;
    const double k = kF * area * c * std::sqrt(kDiff / kPi2);
    auto theta = [](double e) { return 1 / (1 + std::exp(-kF * (e - kE0) / kRT)); };   // fraction oxidised at the surface
    struct Change {
        double t, d;
    };
    std::vector<Change> ch;
    double last = theta(kOcpRedox);
    auto setE = [&](double t, double e) {
        const double th = theta(e);
        if (th != last) ch.push_back({t, th - last});
        last = th;
    };
    auto current = [&](double t) {
        double i = 0;
        for (const Change &x : ch)
            if (t > x.t) i += x.d / std::sqrt(t - x.t);
        return k * i;
    };
    // a background that rises toward the anodic end (the electrolyte), the same with and without analyte
    auto background = [&](double e) { return area * (2e-7 + 1.5e-7 * std::exp((e - 0.4) / 0.2)); };
    const double dir = s.v1 >= s.vInit ? 1 : -1;
    const int n = std::max(1, int(std::round(std::abs(s.v1 - s.vInit) / s.vStep)));
    const double amp = s.pulseMv * 1e-3 * dir;
    const double period = s.pulse == Step::Dpv ? s.periodS : 2 * s.pulseS;
    double t = 0;
    for (int j = 0; j <= n && !stop; ++j) {
        const double eb = s.vInit + dir * s.vStep * j;
        Point p;
        if (s.pulse == Step::Dpv) {
            setE(t, eb);
            const double tr = t + period - s.pulseS;   // the base current is sampled just before the pulse
            const double ir = current(tr - 1e-6) + background(eb);
            setE(tr, eb + amp);
            const double tf = t + period;
            const double iF = current(tf - 1e-6) + background(eb + amp);
            p.vf = eb + amp, p.vr = eb;
            p.iF = iF + noise(1e-9), p.iR = ir + noise(1e-9);
        } else {
            setE(t, eb + amp);
            const double iF = current(t + s.pulseS - 1e-6) + background(eb + amp);
            setE(t + s.pulseS, eb - amp);
            const double ir = current(t + period - 1e-6) + background(eb - amp);
            p.vf = eb + amp, p.vr = eb - amp;
            p.iF = iF + noise(1e-9), p.iR = ir + noise(1e-9);
        }
        t += period;
        p.t = t;
        p.v = eb;
        p.i = p.iF - p.iR;
        p.range = rangeFor(std::max(std::abs(p.iF), std::abs(p.iR)));
        onPoint(p);
        wait(period, stop);
    }
    return !stop;
}

// ---- chronocoulometry on the redox cell: a step from the last potential held to the step's, then (double step) to
// step2V; Cottrell charge of the dissolved couple, the double layer through the cell resistance, and adsorbed reactant
// oxidised with the forward step (its product leaves the surface)
bool SimInstrument::runCoulometry(const Step &s, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop) {
    const double area = s.areaCm2 > 0 ? s.areaCm2 : 1;
    const double c = m_cell == RedoxCell ? (std::isfinite(s.conc) ? molPerCm3(s.conc, s.concUnit) : kConc) : 0;
    const double k = 2 * kF * area * c * std::sqrt(kDiff / kPi2);
    auto theta = [](double e) { return 1 / (1 + std::exp(-kF * (e - kE0) / kRT)); };
    const double e0 = std::isfinite(m_lastV) ? m_lastV : kOcpRedox;
    const double e1 = s.vsOcp ? s.value + kOcpRedox : s.value, e2 = s.vsOcp ? s.step2V + kOcpRedox : s.step2V;
    const double th0 = theta(e0), th1 = theta(e1), th2 = theta(e2);
    const double tau = s.duration, total = s.step2S > 0 ? tau + s.step2S : tau;
    const double rc = kRu * kCdl * area;
    const double qdl1 = kCdl * area * (e1 - e0), qdl2 = kCdl * area * (e2 - e1);
    const double qads = kF * area * kGammaAds * (th1 - th0);
    auto charge = [&](double t) {
        double q = k * (th1 - th0) * std::sqrt(std::max(0.0, t)) + (qdl1 + qads) * (1 - std::exp(-t / rc));
        if (s.step2S > 0 && t > tau + 1e-12) q += k * (th2 - th1) * std::sqrt(t - tau) + qdl2 * (1 - std::exp(-(t - tau) / rc));
        return q;
    };
    auto currentAt = [&](double t) {
        double i = k * (th1 - th0) * 0.5 / std::sqrt(t) + (qdl1 + qads) / rc * std::exp(-t / rc);
        if (s.step2S > 0 && t > tau + 1e-12) i += k * (th2 - th1) * 0.5 / std::sqrt(t - tau) + qdl2 / rc * std::exp(-(t - tau) / rc);
        return i;
    };
    double qnoise = 0;
    const int count = int(std::round(total / s.interval));
    for (int j = 1; j <= count && !stop; ++j) {
        const double t = j * s.interval;
        Point p;
        p.t = t;
        p.v = (s.step2S > 0 && t > tau + 1e-12 ? e2 : e1) + noise(2e-6);
        p.i = currentAt(t) * (1 + noise(0.001));
        qnoise = 0.9 * qnoise + noise(3e-10);
        p.q = charge(t) + qnoise;
        p.range = rangeFor(p.i);
        onPoint(p);
        wait(s.interval, stop);
    }
    m_lastV = s.step2S > 0 ? e2 : e1;
    return !stop;
}

// ---- the intercalation cell: diffusion in the film (implicit), flux set by the current at the surface, no flux at the
// back. current: A (> 0 empties the host, x falls); returns the potential. With a finite surfaceV the surface is held at
// the stoichiometry of that potential instead and the current is returned.
double SimInstrument::insertionStep(double dt, double current, double surfaceV) {
    const int n = kInsNodes;
    if (m_x.empty()) m_x.assign(n, kInsX0);
    const double dz = kInsL / (n - 1), cHost = 1 / kInsVm;   // mol/cm³
    std::vector<double> a(n), b(n), c(n), r(n);
    for (int j = 0; j < n; ++j) {
        const double dl = j > 0 ? insD(0.5 * (m_x[j] + m_x[j - 1])) : 0, dr = j + 1 < n ? insD(0.5 * (m_x[j] + m_x[j + 1])) : 0;
        const double w = (j == 0 || j == n - 1) ? 2 : 1;   // half cells at the faces
        a[j] = -w * dl * dt / (dz * dz);
        c[j] = -w * dr * dt / (dz * dz);
        b[j] = 1 - a[j] - c[j];
        r[j] = m_x[j];
    }
    const bool held = std::isfinite(surfaceV);
    const std::vector<double> before = m_x;
    if (held) {   // the surface at the stoichiometry whose OCV is surfaceV (bisection; OCV falls with x)
        double lo = 1e-6, hi = 1 - 1e-6;
        for (int it = 0; it < 60; ++it) {
            const double mid = 0.5 * (lo + hi);
            (insOcv(mid) > surfaceV ? lo : hi) = mid;
        }
        a[0] = 0, c[0] = 0, b[0] = 1, r[0] = 0.5 * (lo + hi);
    } else {
        // flux at z = 0: ions leave at I/(F S) mol/(cm² s) for a positive current
        r[0] -= 2 * dt / dz * current / (kF * kInsArea * cHost);
    }
    for (int j = 1; j < n; ++j) {   // Thomas algorithm
        const double m = a[j] / b[j - 1];
        b[j] -= m * c[j - 1];
        r[j] -= m * r[j - 1];
    }
    m_x[n - 1] = r[n - 1] / b[n - 1];
    for (int j = n - 2; j >= 0; --j) m_x[j] = (r[j] - c[j] * m_x[j + 1]) / b[j];
    for (double &x : m_x) x = std::clamp(x, 1e-6, 1 - 1e-6);
    if (held) {
        // the current from the change of the film's content (ions in: negative current)
        double dn = 0;
        for (int j = 0; j < n; ++j) dn += (m_x[j] - before[j]) * ((j == 0 || j == n - 1) ? 0.5 : 1.0);
        return -dn * dz * cHost * kInsArea * kF / dt;
    }
    return insOcv(m_x[0]) + current * kInsR;
}

bool SimInstrument::runInsertion(const Step &s, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop) {
    const int sub = 4;
    if (s.kind == Technique::Current) {
        // GITT: pulses of the current, each followed by a rest (or one constant-current step)
        const bool gitt = s.pulses > 0;
        const double per = s.duration + (gitt ? s.restS : 0), total = gitt ? s.pulses * per : s.duration;
        double v = ocpNow();
        const int count = int(std::round(total / s.interval));
        for (int j = 0; j <= count && !stop; ++j) {
            const double t = j * s.interval;
            const double inCycle = gitt ? t - std::floor((t - 1e-9) / per) * per : t;
            const bool on = t > 0 && inCycle <= s.duration + 1e-9;
            const double i = on ? s.value : 0;
            if (t > 0)
                for (int k = 0; k < sub; ++k) v = insertionStep(s.interval / sub, i, kNaN);
            Point p;
            p.t = t;
            p.v = v + noise(5e-5);
            p.i = i;
            p.range = rangeFor(i);
            onPoint(p);
            m_current = i;
            wait(s.interval, stop);
        }
        m_current = 0;
        return !stop;
    }
    // PITT: potential steps (or one hold), the current from the film's uptake
    const int steps = std::max(1, s.steps);
    const double e0 = s.vsOcp ? s.value + ocpNow() : s.value;
    const double total = steps * s.duration;
    double i = 0;
    const int count = int(std::round(total / s.interval));
    for (int j = 0; j <= count && !stop; ++j) {
        const double t = j * s.interval;
        const int k = t > 0 ? std::min(steps - 1, int((t - 1e-9) / s.duration)) : 0;
        const double e = t == 0 ? ocpNow() : e0 + (s.steps > 0 ? (k + 1) * s.stepV : 0);
        if (t > 0)
            for (int q = 0; q < sub; ++q) i = insertionStep(s.interval / sub, 0, e);
        Point p;
        p.t = t;
        p.v = e + noise(2e-6);
        p.i = i * (1 + noise(0.002)) + noise(2e-10);
        p.range = rangeFor(i);
        onPoint(p);
        wait(s.interval, stop);
    }
    m_lastV = e0;
    return !stop;
}

}  // namespace echem
