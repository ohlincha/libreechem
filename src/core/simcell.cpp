#include "core/simcell.h"

#include <QThread>
#include <algorithm>
#include <cmath>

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
// test cell
constexpr double kR0 = 100, kR1 = 1000, kC1 = 1e-6;
}  // namespace

SimInstrument::SimInstrument(Cell cell, double speed) : m_cell(cell), m_speed(speed) {}

QString SimInstrument::name() const {
    switch (m_cell) {
    case TestCell: return QStringLiteral("Simulator: test cell");
    case BlockingCell: return QStringLiteral("Simulator: blocking cell");
    case SodiumCell: return QStringLiteral("Simulator: sodium cell");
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
    }
    return 0;
}

cd SimInstrument::impedance(double f) const {
    const double w = 2 * kPi2 * f;
    const cd jw(0, w);
    switch (m_cell) {
    case TestCell: return kR0 + 1.0 / (1.0 / kR1 + jw * kC1);
    case BlockingCell: return jw * kLeads + kRbBlock + 1.0 / (kQb * std::pow(jw, kNb));
    case SodiumCell: {
        const cd zq = 1.0 / (kQi * std::pow(jw, kNi));
        return kRb + 1.0 / (1.0 / interfaceR() + 1.0 / zq) + kSigmaW * cd(1, -1) / std::sqrt(w);
    }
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
    m_age += simSeconds;
    double ms = simSeconds * 1000 / std::max(1.0, m_speed);
    while (ms > 0 && !stop) {
        QThread::msleep(ulong(std::min(ms, 50.0)));
        ms -= 50;
    }
}

bool SimInstrument::run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
                        QString *error) {
    if (error) error->clear();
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
            case BlockingCell: i = dv / kRbBlock * std::exp(-t / (kRbBlock * 1e-5)) + dv / 2e7; break;
            case SodiumCell: {
                // steady: the electrolyte's resistance raised by concentration polarisation, Rb/t+; relaxing from
                // dV/(Rb+Ri) with the separator's diffusion time; the interface keeps growing
                const double ri = interfaceR();
                const double ss = dv / (kRb / m_tPlus + ri), i0 = dv / (kRb + ri);
                i = ss + (i0 - ss) * std::exp(-t / kTau);
                break;
            }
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
        double t = 0;
        const double total = s.reverseS > 0 ? 2 * s.reverseS * s.cycles : s.duration;
        while (t <= total && !stop) {
            // plating/stripping: the current reverses every reverseS; each half starts its own polarisation
            const int half = s.reverseS > 0 ? int(t / s.reverseS) : 0;
            const double i = (half % 2 ? -1 : 1) * s.value, tl = s.reverseS > 0 ? t - half * s.reverseS : t;
            double v = ocpNow();
            switch (m_cell) {
            case TestCell: v += i * (kR0 + kR1 * (1 - std::exp(-tl / (kR1 * kC1)))); break;
            case BlockingCell: v += i * kRbBlock + i * tl / 1e-5; break;   // charging the double layer
            case SodiumCell: v += i * (kRb + interfaceR()) + i * kRb * (1 / m_tPlus - 1) * (1 - std::exp(-tl / kTau)); break;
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
        if (!(s.rate > 0) || !(s.vStep > 0)) {
            if (error) *error = QStringLiteral("The scan rate and the step must be positive.");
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
        double t = 0, prevE = vs.first();
        int cycle = 1;
        const double dt = s.vStep / s.rate;
        for (int seg = 0; seg + 1 < vs.size() && !stop; ++seg) {
            const double a = vs[seg], b = vs[seg + 1];
            const int n = std::max(1, int(std::round(std::abs(b - a) / s.vStep)));
            for (int k = (seg == 0 ? 0 : 1); k <= n && !stop; ++k) {
                const double e = a + (b - a) * k / n, dir = b > a ? 1 : -1;
                double i = 0;
                switch (m_cell) {
                case TestCell: i = (e - ocpNow()) / (kR0 + kR1) + kC1 * s.rate * dir; break;
                case BlockingCell: {
                    const double area = s.areaCm2 > 0 ? s.areaCm2 : 1;
                    // vs sodium: double-layer charging, oxidation of the electrolyte above ~4.6 V, a little reduction
                    // near 0.5 V
                    i = area * (2e-5 * s.rate * dir + 2e-6 * std::exp((e - 4.6) / 0.06) - 1e-6 * std::exp(-(e - 0.5) / 0.08));
                    break;
                }
                case SodiumCell: i = (e - ocpNow()) / (kRb + interfaceR()) + 5e-6 * s.rate * dir; break;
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
                prevE = e;
                wait(dt, stop);
                t += dt;
            }
            // a cycle (limit 1 → limit 2 → limit 1) ends with segments 2, 4, 6, ...
            if (!s.lsv && seg >= 2 && seg % 2 == 0) ++cycle;
        }
        Q_UNUSED(prevE);
        return !stop;
    }
    }
    return false;
}

}  // namespace echem
