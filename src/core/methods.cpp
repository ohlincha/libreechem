#include "core/methods.h"
#include "core/eis.h"

#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <algorithm>
#include <functional>
#include <QDateTime>
#include <QRegularExpression>
#include <cmath>

namespace echem {

static constexpr double kPi = 3.14159265358979323846;

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }

QString fileName(const Meta &m) { return QFileInfo(m.path).fileName(); }

// findings of one input file, each prefixed with the file name when there are several inputs
void addPrefixed(Findings *out, const Findings &f, const QString &prefix) {
    for (Finding x : f) {
        if (!prefix.isEmpty()) x.text = prefix + QStringLiteral(": ") + x.text;
        *out << x;
    }
}

// findings of several files: identical texts once, with the files named; the others prefixed with their file
Findings mergeFindings(const QVector<QPair<QString, Findings>> &perFile) {
    Findings out;
    QVector<QString> seen;
    for (int a = 0; a < perFile.size(); ++a)
        for (const Finding &f : perFile[a].second) {
            const QString key = QString::number(f.level) + f.text;
            if (seen.contains(key)) continue;
            seen << key;
            QStringList names;
            for (int b = 0; b < perFile.size(); ++b)
                for (const Finding &g : perFile[b].second)
                    if (g.level == f.level && g.text == f.text) {
                        names << perFile[b].first;
                        break;
                    }
            Finding x = f;
            if (perFile.size() > 1)
                x.text = (names.size() == perFile.size() ? QStringLiteral("All spectra") : names.join(QStringLiteral(", "))) + QStringLiteral(": ") + f.text;
            out << x;
        }
    return out;
}

double phaseDeg(cplx z) { return std::arg(z) * 180 / kPi; }

struct Line {
    double slope = kNaN, intercept = kNaN, r2 = kNaN, slopeErr = 0, interceptErr = 0;
};
Line fitLine(const QVector<double> &x, const QVector<double> &y) {
    Line l;
    const int n = int(x.size());
    if (n < 2) return l;
    double sx = 0, sy = 0;
    for (int i = 0; i < n; ++i) sx += x[i], sy += y[i];
    const double mx = sx / n, my = sy / n;
    double sxx = 0, sxy = 0, syy = 0;
    for (int i = 0; i < n; ++i) {
        sxx += (x[i] - mx) * (x[i] - mx);
        sxy += (x[i] - mx) * (y[i] - my);
        syy += (y[i] - my) * (y[i] - my);
    }
    if (sxx == 0) return l;
    l.slope = sxy / sxx;
    l.intercept = my - l.slope * mx;
    l.r2 = syy > 0 ? sxy * sxy / (sxx * syy) : 1;
    if (n > 2) {
        double ss = 0;
        for (int i = 0; i < n; ++i) ss += std::pow(y[i] - l.intercept - l.slope * x[i], 2);
        const double s2 = ss / (n - 2);
        l.slopeErr = std::sqrt(s2 / sxx);
        l.interceptErr = std::sqrt(s2 * (1.0 / n + mx * mx / sxx));
    }
    return l;
}
}  // namespace

// ------------------------------------------------------------------ intercept

namespace {
Intercept highIntercept(const Spectrum &s) {
    Intercept x;
    const int n = int(s.freq.size());
    if (n == 0) return x;
    QVector<int> idx(n);
    for (int i = 0; i < n; ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&s](int a, int b) { return s.freq[a] > s.freq[b]; });
    // a sign change of Z'' in the upper half of the frequencies (inductive above, capacitive below)
    for (int k = 0; k + 1 < n && k < n / 2 + 1; ++k) {
        const cplx a = s.z[idx[k]], b = s.z[idx[k + 1]];
        if (a.imag() >= 0 && b.imag() < 0) {
            const double t = a.imag() / (a.imag() - b.imag());
            x.r = a.real() + t * (b.real() - a.real());
            x.f = std::exp(std::log(s.freq[idx[k]]) + t * (std::log(s.freq[idx[k + 1]]) - std::log(s.freq[idx[k]])));
            x.crossing = true;
            return x;
        }
    }
    // else: the point nearest the real axis (smallest -Z''/Z') among the upper half
    int best = idx[0];
    double bestRatio = 1e300;
    for (int k = 0; k < std::max(1, n / 2); ++k) {
        const cplx z = s.z[idx[k]];
        const double ratio = std::abs(z.imag()) / std::max(std::abs(z.real()), 1e-300);
        if (ratio < bestRatio) {
            bestRatio = ratio;
            best = idx[k];
        }
    }
    x.r = s.z[best].real();
    x.f = s.freq[best];
    return x;
}
}  // namespace

QVector<Quantity> cpeCapacitances(const Circuit &c, const FitResult &f, double areaCm2, QStringList *notes) {
    QVector<Quantity> out;
    if (!f.ok) return out;
    const QVector<Circuit::CpeSite> sites = c.cpeSites();
    const int np = int(f.params.size());
    QVector<double> v;
    for (const Parameter &p : f.params) v << p.value;
    const bool dens = areaCm2 > 0;
    const double scale = 1e6 / (dens ? areaCm2 : 1.0);
    const QString unit = dens ? QStringLiteral("µF/cm²") : QStringLiteral("µF");
    // the value and its standard uncertainty from the parameters' covariance (their errors alone when there is none)
    auto quantity = [&](const QString &name, const std::function<double(const QVector<double> &)> &fn) {
        Quantity q{name, unit, fn(v) * scale, 0};
        if (!std::isfinite(q.value)) return;
        QVector<double> g(np, 0.0);
        QVector<double> x = v;
        for (int k = 0; k < np; ++k) {
            if (!(f.params[k].error > 0)) continue;
            const double dx = std::max(1e-6 * std::abs(v[k]), 1e-300);
            x[k] = v[k] + dx;
            g[k] = (fn(x) * scale - q.value) / dx;
            x[k] = v[k];
        }
        double s2 = 0;
        if (f.covariance.size() == np * np) {
            for (int a = 0; a < np; ++a)
                for (int b = 0; b < np; ++b) s2 += g[a] * f.covariance[a * np + b] * g[b];
        } else {
            for (int k = 0; k < np; ++k) s2 += std::pow(g[k] * f.params[k].error, 2);
        }
        q.error = s2 > 0 ? std::sqrt(s2) : 0;
        out << q;
    };
    bool brug = false, hsu = false;
    for (const Circuit::CpeSite &s : sites) {
        const QString qn = f.params[s.q].name;
        const int before = int(out.size());
        if (s.seriesR >= 0 && sites.size() == 1 && (s.parallelR >= 0 || s.blocking)) {
            const int re = s.seriesR, rct = s.parallelR, iq = s.q, in = s.n;
            quantity(QStringLiteral("Effective capacitance %1, Brug").arg(qn), [=](const QVector<double> &p) {
                const double n = p[in];   // in logarithms: Q^(1/n) and g^((n−1)/n) alone can under- and overflow
                const double g = rct >= 0 ? 1.0 / p[re] + 1.0 / p[rct] : 1.0 / p[re];
                return std::exp((std::log(p[iq]) + (n - 1.0) * std::log(g)) / n);
            });
            brug = brug || out.size() > before;
        }
        const int mid = int(out.size());
        if (s.parallelR >= 0) {
            const int r = s.parallelR, iq = s.q, in = s.n;
            quantity(QStringLiteral("Effective capacitance %1, Hsu–Mansfeld").arg(qn), [=](const QVector<double> &p) {
                const double n = p[in];
                return std::exp((std::log(p[iq]) + (1.0 - n) * std::log(p[r])) / n);
            });
            hsu = hsu || out.size() > mid;
        }
        if (notes && out.size() == before)
            *notes << (s.seriesR < 0 && s.parallelR < 0
                           ? QStringLiteral("%1: no effective capacitance; it needs a resistance in parallel with %1 (Hsu–Mansfeld) or "
                                            "one series resistance before it (Brug).").arg(qn)
                           : QStringLiteral("%1: no effective capacitance; it needs a resistance alone in parallel with %1 "
                                            "(Hsu–Mansfeld; Brug also needs one element after one series resistance).").arg(qn));
    }
    if (notes && (brug || hsu))
        notes->prepend(QStringLiteral("Effective capacitance: Brug (1984) if the time constants are spread over the electrode "
                                      "surface (a double layer on a rough or uneven electrode), Hsu–Mansfeld (2001) if they are "
                                      "spread through a film (oxide, coating); quote the one that fits the system."));
    return out;
}

Quantity polarisationResistanceOf(const Circuit &c, const FitResult &f, double fmin, double fmax) {
    Quantity q{QStringLiteral("Polarisation resistance Rp"), QStringLiteral("Ω"), kNaN, 0};
    QVector<double> v;
    for (const Parameter &p : f.params) v << p.value;
    // the high-frequency limit: far enough up that the real part no longer changes (a broad relaxation such as
    // Havriliak-Negami with a small αβ still adds several per cent at 1e9 × fmax); not reached: no Rp
    double hi = 1e9 * fmax;
    {
        const double span = std::abs(c.impedance(1e-12 * fmin, v).real() - c.impedance(hi, v).real());
        int tries = 0;
        while (tries < 40 && hi < 1e250 &&
               !(std::abs(c.impedance(hi, v).real() - c.impedance(1e6 * hi, v).real()) <= 1e-5 * span))
            hi *= 1e6, ++tries;
        if (!(std::abs(c.impedance(hi, v).real() - c.impedance(1e6 * hi, v).real()) <= 1e-5 * span)) return q;
    }
    auto at = [&](double lo) { return c.impedance(lo, v).real() - c.impedance(hi, v).real(); };
    const double r = at(1e-12 * fmin), before = at(1e-9 * fmin);
    if (!std::isfinite(r) || !(r > 1e-6 * std::abs(c.impedance(hi, v).real())) || std::abs(r - before) > 1e-3 * r ||
        std::abs(c.impedance(1e-12 * fmin, v).imag()) > 0.01 * r)
        return q;
    const int n = int(v.size());
    QVector<double> g(n, 0.0);   // dRp/dp
    for (int k = 0; k < n; ++k) {
        const double x = v[k], dx = std::max(1e-4 * std::abs(x), 1e-300);
        if (!(f.params[k].error > 0)) continue;
        v[k] = x + dx;
        g[k] = (at(1e-12 * fmin) - r) / dx;
        v[k] = x;
    }
    double s2 = 0;   // the errors of the parameters depend on each other: two overlapping arcs share one sum
    if (f.covariance.size() == n * n) {
        for (int a = 0; a < n; ++a)
            for (int b = 0; b < n; ++b) s2 += g[a] * g[b] * f.covariance[a * n + b];
    } else {
        for (int k = 0; k < n; ++k)
            if (f.params[k].error > 0) s2 += std::pow(g[k] * f.params[k].error, 2);
    }
    q.value = r, q.error = std::sqrt(std::max(0.0, s2));
    return q;
}

Intercept readIntercept(const Spectrum &s, bool bulkArc) {
    Intercept x = highIntercept(s);
    x.rHigh = x.r;
    const int n = int(s.freq.size());
    if (n < 5 || !(x.r > 0)) return x;
    QVector<int> idx(n);
    for (int i = 0; i < n; ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&s](int a, int b) { return s.freq[a] > s.freq[b]; });
    QVector<double> y(n), zr(n);
    double zmax = 0;
    for (int k = 0; k < n; ++k) {
        y[k] = -s.z[idx[k]].imag();
        zr[k] = s.z[idx[k]].real();
        zmax = std::max(zmax, std::abs(s.z[idx[k]]));
    }
    // noise allowance relative to the local size (the blocking line may be orders of magnitude larger than an arc)
    auto tol = [&](int k) { return 0.01 * std::abs(y[k]) + 1e-4 * std::hypot(zr[k], y[k]); };
    // the blocking line: from the lowest frequency upwards -Z'' falls; its foot is where it starts to rise again
    int m = n - 1;
    const bool tail = y[n - 1] > y[n - 2] - tol(n - 2);   // the lowest frequencies still rising: a blocking line
    if (tail)
        while (m > 0 && y[m - 1] <= y[m] + tol(m)) --m;
    // an arc above the foot (higher frequencies)?
    double peak = -INFINITY;
    for (int k = 0; k < m; ++k) peak = std::max(peak, y[k]);
    // the arc's high-frequency side: the smallest Z' above the foot
    double left = INFINITY;
    int kl = 0;
    for (int k = 0; k < m; ++k)
        if (zr[k] < left) left = zr[k], kl = k;
    const bool arc = tail && m > 0 && peak - y[m] > 0.05 * std::abs(cplx(zr[m], y[m])) && zr[m] - left > 0.1 * zr[m];
    if (!tail) {
        // the lowest frequencies fall back towards the axis: still inside an arc
        double top = -INFINITY;
        for (int k = 0; k < n; ++k) top = std::max(top, y[k]);
        double lo = INFINITY;
        for (int k = 0; k < n; ++k) lo = std::min(lo, zr[k]);
        if (top - y[n - 1] > 0.05 * std::abs(cplx(zr[n - 1], y[n - 1])) && zr[n - 1] - lo > 0.1 * zr[n - 1]) x.arcOpen = true;
        return x;
    }
    if (arc) {
        x.arc = true;
        x.rArc = zr[m];
        x.fArc = s.freq[idx[m]];
        if (!(x.rHigh < x.rArc - 0.05 * x.rArc)) {   // the axis reading landed at the foot: use the arc's high-frequency side
            x.r = x.rHigh = left;
            x.f = s.freq[idx[kl]];
            x.crossing = false;
        }
        if (bulkArc) {
            x.r = x.rArc;
            x.f = x.fArc;
            x.crossing = true;   // read at the foot, not at the axis
            x.bulkArc = true;
        }
    }
    return x;
}

Findings checkBlockingCell(const EisData &e, const Intercept &x) {
    Findings out;
    const Spectrum &s = e.s;
    if (s.isEmpty()) return out;
    if (!(x.r > 0)) {
        out << make(Finding::Stop, QStringLiteral("No positive resistance can be read from the spectrum."));
        return out;
    }
    if (x.arcOpen) {
        out << make(Finding::Stop,
                    QStringLiteral("An arc is still open at the lowest frequency: the spectrum never reaches the blocking "
                                   "line, so the bulk resistance cannot be told apart from the other processes."),
                    QStringLiteral("Measure to lower frequencies until −Z'' rises steeply (the blocking line), and use "
                                   "blocking electrodes (stainless steel)."));
        return out;
    }
    if (x.arc && !x.bulkArc)
        out << make(Finding::Warning,
                    QStringLiteral("An arc of %1 Ω lies between the high-frequency intercept (%2 Ω) and the blocking line "
                                   "(%3 Ω). For a liquid electrolyte it comes from contacts or the electrode surface and is "
                                   "not counted.").arg(x.rArc - x.rHigh, 0, 'g', 3).arg(x.rHigh, 0, 'g', 3).arg(x.rArc, 0, 'g', 3),
                    QStringLiteral("For a polymer or solid electrolyte the arc is the bulk: choose that on the Conductivity "
                                   "page. For a liquid, press the cell together firmly and check the electrodes."));
    if (x.bulkArc)
        out << make(Finding::Note,
                    QStringLiteral("Bulk resistance read at the end of the arc (%1 Ω%2), where the blocking line begins.")
                        .arg(x.r, 0, 'g', 4).arg(e.noFrequency ? QString() : QStringLiteral(" at %1 Hz").arg(x.f, 0, 'g', 3)));
    if (!x.crossing) {
        int k = 0;
        for (int i = 0; i < s.freq.size(); ++i)
            if (s.freq[i] == x.f) k = i;
        const double ratio = std::abs(s.z[k].imag()) / std::abs(s.z[k].real());
        if (ratio > 0.3)
            out << make(Finding::Stop,
                        QStringLiteral("The spectrum does not reach the real axis at high frequency (−Z''/Z' = %1 at "
                                       "its closest), so the resistance cannot be read.").arg(ratio, 0, 'f', 2),
                        QStringLiteral("Measure to a higher frequency, or use a thinner sample or a larger area so the "
                                       "resistance falls into the measurable range."));
        else if (ratio > 0.1)
            out << make(Finding::Warning,
                        QStringLiteral("The spectrum only approaches the real axis (−Z''/Z' = %1 at its closest): the "
                                       "resistance is read at the nearest point and may be too high by a few per cent.")
                            .arg(ratio, 0, 'f', 2),
                        e.noFrequency ? QStringLiteral("Measure to a higher frequency.")
                                      : QStringLiteral("Fit R0-p(R1,Q1)-Q2 or R0-Q1 to cross-check, or measure to a higher frequency."));
    }
    // blocking electrodes: the low-frequency end must be capacitive
    const int lowest = int(std::min_element(s.freq.begin(), s.freq.end()) - s.freq.begin());
    const double ph = phaseDeg(s.z[lowest]);
    bool allResistive = true;
    for (const cplx &z : s.z)
        if (std::abs(phaseDeg(z)) > 5) allResistive = false;
    if (allResistive && x.r < 1)
        out << make(Finding::Stop,
                    QStringLiteral("The spectrum is a small pure resistance (%1 Ω) at all frequencies: the cell is short-circuited.")
                        .arg(x.r, 0, 'g', 3),
                    QStringLiteral("Check that the separator covers the electrodes and that the cell is not touching inside."));
    else if (ph > -45)
        out << make(Finding::Warning,
                    QStringLiteral("At the lowest frequency the phase is %1°: the electrodes do not behave as blocking "
                                   "(a reaction or a leak path).").arg(ph, 0, 'f', 0),
                    QStringLiteral("Use stainless-steel (or gold) electrodes and an inert electrolyte; check for a short "
                                   "through the separator."));
    // the reading frequency is in the cable-dominated range
    if (!e.noFrequency && std::isfinite(x.f) && x.r > 0.1 / (2 * kPi * x.f * kStrayCapacitance))
        out << make(Finding::Warning,
                    QStringLiteral("The resistance (%1 Ω) is read at %2 Hz, where the cables' capacitance already matters.")
                        .arg(x.r, 0, 'g', 3).arg(x.f, 0, 'g', 3),
                    QStringLiteral("Use a lower-resistance sample (thinner, larger area, or a KCl standard of higher "
                                   "conductivity) so the reading falls at lower |Z|."));
    if (x.r < 0.5)
        out << make(Finding::Warning,
                    QStringLiteral("The resistance is below 0.5 Ω, where leads and contacts add a large share."),
                    QStringLiteral("Stack more layers (and use the slope), or use a cell with a smaller area."));
    return out;
}

double interceptError(const EisData &e, const Intercept &x) {
    if (!e.noFrequency || !(x.r > 0)) return 0;
    // the resistance lies between its neighbours in the sweep: half their distance; and where the axis is not reached,
    // the part of Z' that a line through the point at the blocking line's slope would take off
    const Spectrum &s = e.s;
    const int n = int(s.z.size());
    int k = 0;
    for (int i = 0; i < n; ++i)
        if (std::abs(s.freq[i] - x.f) < std::abs(s.freq[k] - x.f)) k = i;
    double err = 0;
    for (int j : {k - 1, k + 1})
        if (j >= 0 && j < n) err = std::max(err, std::abs(s.z[j].real() - x.r) / 2);
    if (!x.crossing && !x.bulkArc) {
        const int j = k + 1 < n && s.freq[k + 1] < s.freq[k] ? k + 1 : k - 1;
        if (j >= 0 && j < n && s.z[j].imag() != s.z[k].imag()) {
            const double slope = (s.z[j].real() - s.z[k].real()) / (s.z[j].imag() - s.z[k].imag());
            err = std::max(err, 2 * std::abs(slope * s.z[k].imag()));   // twice: the line bends towards the axis
        }
    }
    return err;
}

namespace {
// the checks of a spectrum that need no frequency; without them the full ones
Findings checkAnySpectrum(const EisData &e) {
    if (!e.noFrequency) return checkSpectrum(e, linKK(e.s));
    Findings out;
    for (const QString &a : e.meta.assumptions) out << make(Finding::Note, a);
    if (e.s.z.size() < 10)
        out << make(Finding::Warning, QStringLiteral("Only %1 points.").arg(e.s.z.size()), QStringLiteral("Measure at least 5 points per decade over the frequency range."));
    out << make(Finding::Note,
                QStringLiteral("No frequencies in the export. Drift, noise and cables not checked."),
                QStringLiteral("Open the .DTA file or export the Bode panel, too."));
    return out;
}
}  // namespace

// ------------------------------------------------------------------ circle through an arc

namespace {
struct Circle {
    bool ok = false;
    double cx = 0, cy = 0, r = 0, rms = 0, left = 0, right = 0, leftErr = 0, rightErr = 0;
};
// least squares on the distances from the circle (Gauss–Newton from the algebraic fit)
Circle fitCircle(const QVector<double> &x, const QVector<double> &y) {
    Circle c;
    const int n = int(x.size());
    if (n < 5) return c;
    double mx = 0, my = 0;
    for (int k = 0; k < n; ++k) mx += x[k] / n, my += y[k] / n;
    double suu = 0, svv = 0, suv = 0, su = 0, sv = 0;
    for (int k = 0; k < n; ++k) {
        const double u = x[k] - mx, v = y[k] - my, q = u * u + v * v;
        suu += u * u, svv += v * v, suv += u * v, su += u * q / 2, sv += v * q / 2;
    }
    const double det = suu * svv - suv * suv;
    if (!(std::abs(det) > 1e-12 * suu * svv)) return c;   // a straight line
    const double uc = (su * svv - sv * suv) / det, vc = (sv * suu - su * suv) / det;
    c.cx = mx + uc, c.cy = my + vc, c.r = std::sqrt(uc * uc + vc * vc + (suu + svv) / n);
    double inv[3][3] = {};
    for (int it = 0; it < 50; ++it) {
        double A[3][3] = {}, b[3] = {};
        for (int k = 0; k < n; ++k) {
            const double dx = x[k] - c.cx, dy = y[k] - c.cy, d = std::max(std::hypot(dx, dy), 1e-300);
            const double j[3] = {-dx / d, -dy / d, -1}, e = d - c.r;
            for (int p = 0; p < 3; ++p) {
                b[p] -= j[p] * e;
                for (int q = 0; q < 3; ++q) A[p][q] += j[p] * j[q];
            }
        }
        const double D = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
                         A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
        if (!(std::abs(D) > 1e-14 * n * n * n)) return c;
        for (int p = 0; p < 3; ++p)
            for (int q = 0; q < 3; ++q) {
                const int a0 = (q + 1) % 3, a1 = (q + 2) % 3, b0 = (p + 1) % 3, b1 = (p + 2) % 3;
                inv[p][q] = (A[a0][b0] * A[a1][b1] - A[a0][b1] * A[a1][b0]) / D;
            }
        double s[3] = {};
        for (int p = 0; p < 3; ++p)
            for (int q = 0; q < 3; ++q) s[p] += inv[p][q] * b[q];
        c.cx += s[0], c.cy += s[1], c.r += s[2];
        if (std::abs(s[0]) + std::abs(s[1]) + std::abs(s[2]) < 1e-10 * std::abs(c.r)) break;
    }
    double sse = 0;
    for (int k = 0; k < n; ++k) sse += std::pow(std::hypot(x[k] - c.cx, y[k] - c.cy) - c.r, 2);
    c.rms = std::sqrt(sse / n);
    if (!(c.r > std::abs(c.cy)) || !std::isfinite(c.r)) return c;   // it does not reach the axis
    const double h = std::sqrt(c.r * c.r - c.cy * c.cy), s2 = sse / std::max(1, n - 3);
    c.left = c.cx - h, c.right = c.cx + h;
    for (int side : {-1, 1}) {
        const double g[3] = {1, -side * c.cy / h, side * c.r / h};
        double v = 0;
        for (int p = 0; p < 3; ++p)
            for (int q = 0; q < 3; ++q) v += g[p] * inv[p][q] * g[q];
        (side < 0 ? c.leftErr : c.rightErr) = std::sqrt(std::max(0.0, v * s2));
    }
    c.ok = true;
    return c;
}
}  // namespace

ArcCircle arcCircle(const Spectrum &s) {
    ArcCircle a;
    QVector<int> idx(s.z.size());
    for (int i = 0; i < idx.size(); ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&s](int p, int q) { return s.freq[p] > s.freq[q]; });
    QVector<double> x, y;
    for (int i : idx) {
        if (x.isEmpty() && !(s.z[i].imag() < 0)) continue;   // the cables' inductance above the arc
        x << s.z[i].real(), y << -s.z[i].imag();
    }
    const int n = int(x.size());
    a.why = QStringLiteral("no arc is found");
    if (n < 6) return a;
    auto tol = [&](int k) { return 0.01 * std::abs(y[k]) + 1e-4 * std::hypot(x[k], y[k]); };
    int foot = n - 1;   // where a tail begins, or the last point
    if (y[n - 1] > y[n - 2] - tol(n - 2))
        while (foot > 0 && y[foot - 1] <= y[foot] + tol(foot)) --foot;
    int top = 0;
    for (int k = 0; k < foot; ++k)
        if (y[k] > y[top]) top = k;
    if (foot < 4 || top < 1 || !(y[top] - y[foot] > 0.02 * std::hypot(x[foot], y[foot]))) return a;
    if (y[foot] > 0.8 * y[top]) {
        a.why = QStringLiteral("the arc is hardly past its top: its end cannot be read");
        return a;
    }
    // the falling side is used down to a share of the top's height; the others show how much that choice matters
    QVector<Circle> all;
    Circle best;
    int bestN = 0;
    for (double share : {0.5, 0.35, 0.65, 0.8, 0.0}) {
        int last = top;
        while (last < foot && y[last + 1] >= share * y[top]) ++last;
        if (last < top + 1) continue;
        const Circle c = fitCircle(x.mid(0, last + 1), y.mid(0, last + 1));
        if (!c.ok) continue;
        if (!best.ok) best = c, bestN = last + 1;
        if (share > 0) all << c;   // down to the foot: only when nothing else is there
    }
    if (!best.ok) {
        a.why = QStringLiteral("no circle can be drawn through the arc");
        return a;
    }
    double dl = 0, dr = 0;
    for (const Circle &c : all) dl = std::max(dl, std::abs(c.left - best.left)), dr = std::max(dr, std::abs(c.right - best.right));
    a.left = best.left, a.right = best.right;
    a.leftErr = std::hypot(best.leftErr, dl), a.rightErr = std::hypot(best.rightErr, dr);
    // where a tail follows, the arc ends somewhere between the circle's crossing and the tail's foot
    // (at least 3 % of the arc: fits of the same spectra with the tail in the circuit differ by about that)
    if (foot < n - 1) a.rightErr = std::hypot(a.rightErr, std::max(std::abs(x[foot] - best.right) / 2, 0.03 * (best.right - best.left)));
    // the high-frequency side by itself: a second small process there (contacts, a film) moves the crossing away from the
    // large circle's, which may even lie right of a measured point
    const Intercept hf = readIntercept(s);
    if (hf.crossing && !hf.bulkArc) {
        a.left = hf.rHigh;   // measured
        a.leftErr = std::max(std::abs(best.left - hf.rHigh) / 2, 0.03 * std::abs(hf.rHigh));   // the cables' inductance moves it
    } else {
        const double least = *std::min_element(x.cbegin(), x.cbegin() + top + 1);
        QVector<double> near;
        for (double share : {0.4, 0.6, 0.8, 1.0}) {
            int last = 0;
            while (last < top && y[last] < share * y[top]) ++last;
            if (last < 4) continue;
            const Circle c = fitCircle(x.mid(0, last + 1), y.mid(0, last + 1));
            if (c.ok && c.left > 0 && c.left < least) near << c.left;
        }
        if (best.left > 0 && best.left < least) near << best.left;
        if (near.isEmpty()) {   // between the axis' origin and the first point: that is all that can be said
            a.left = least * 0.75;
            a.leftErr = least * 0.25;
        } else {
            const auto [lo, hi] = std::minmax_element(near.cbegin(), near.cend());
            a.left = near.first();
            // the spread, and a tenth of the way from the first point: the crossing itself is not measured
            a.leftErr = std::hypot(std::max(*hi - a.left, a.left - *lo), 0.1 * (least - a.left));
        }
    }
    a.cx = best.cx, a.cy = best.cy, a.radius = best.r;
    a.residual = best.rms / best.r;
    a.points = bestN;
    if (a.residual > 0.05) {
        a.why = QStringLiteral("the points do not lie on one circle (more than one arc)");
        return a;
    }
    if (!(a.left > 0)) {
        a.why = QStringLiteral("the circle meets the axis below zero: the high-frequency side is not measured");
        return a;
    }
    a.ok = true;
    a.why.clear();
    return a;
}

// ------------------------------------------------------------------ KCl

double kclConductivity(double sigma25, double t) {
    if (!(t >= 0 && t <= 35) || !(sigma25 > 0)) return kNaN;
    // ASTM D1125 / Jones & Bradshaw (1933): mS/cm at 0, 18, 25 °C for 0.01, 0.1 and 1 demal KCl
    struct Std { double s0, s18, s25; };
    static const Std tab[3] = {{0.77364, 1.22052, 1.40877}, {7.1379, 11.1667, 12.8560}, {65.144, 97.838, 111.342}};
    // quadratic in temperature through the three points, as a ratio to 25 °C, for each standard
    const double x0 = 0, x1 = 18, x2 = 25;
    const double l0 = (t - x1) * (t - x2) / ((x0 - x1) * (x0 - x2)), l1 = (t - x0) * (t - x2) / ((x1 - x0) * (x1 - x2)),
                 l2 = (t - x0) * (t - x1) / ((x2 - x0) * (x2 - x1));
    double ratio[3], lg[3];
    for (int j = 0; j < 3; ++j) {
        ratio[j] = (tab[j].s0 * l0 + tab[j].s18 * l1 + tab[j].s25 * l2) / tab[j].s25;
        lg[j] = std::log(tab[j].s25 * 1e-3);
    }
    // between the standards: interpolate the ratio in log(σ25), so that it changes smoothly with the value entered
    const double x = std::clamp(std::log(sigma25), lg[0], lg[2]);
    const int j = x <= lg[1] ? 0 : 1;
    const double w = (x - lg[j]) / (lg[j + 1] - lg[j]);
    return sigma25 * (ratio[j] * (1 - w) + ratio[j + 1] * w);
}

Result cellConstant(const EisData &e, double sigma25, double tempC) {
    Result r;
    addPrefixed(&r.findings, checkSpectrum(e, linKK(e.s)), {});
    const Intercept x = readIntercept(e.s);
    r.findings << checkBlockingCell(e, x);
    const double sig = kclConductivity(sigma25, tempC);
    if (!(sigma25 > 0))
        r.findings << make(Finding::Stop, QStringLiteral("Enter the standard's conductivity at 25 °C (from its bottle)."));
    else if (!std::isfinite(sig))
        r.findings << make(Finding::Stop, QStringLiteral("Enter the temperature of the standard (0–35 °C)."),
                           QStringLiteral("Measure it with a thermometer next to the cell; conductivity changes by about 2 % per °C."));
    if (tempC > 25 && std::isfinite(sig))
        r.findings << make(Finding::Warning,
                           QStringLiteral("%1 °C lies above the highest tabulated temperature (25 °C): the standard's "
                                          "conductivity is extrapolated.").arg(tempC, 0, 'f', 1),
                           QStringLiteral("Calibrate at 18–25 °C, or use the certificate's value at this temperature (Other)."));
    const double k = sig * x.r;
    r.values << Quantity{QStringLiteral("Cell constant"), QStringLiteral("cm⁻¹"), k, 0};
    r.values << Quantity{QStringLiteral("Resistance"), QStringLiteral("Ω"), x.r, 0};
    r.values << Quantity{QStringLiteral("Standard at this temperature"), QStringLiteral("mS/cm"), sig * 1e3, 0};
    return r;
}

// ------------------------------------------------------------------ conductivity

Result conductivity(const EisData &e, double L, double A, double K, bool bulkArc) {
    Result r;
    r.findings << checkAnySpectrum(e);
    const Intercept x = readIntercept(e.s, bulkArc);
    if (bulkArc && !x.arc)
        r.findings << make(Finding::Note, QStringLiteral("No bulk arc is resolved in the spectrum: the high-frequency intercept is used."));
    r.findings << checkBlockingCell(e, x);
    const double rErr = interceptError(e, x);
    double sigma = kNaN;
    if (K > 0) {
        sigma = K / x.r;
        if (L > 0 && A > 0) {
            const double geo = L / A;
            if (std::abs(geo / K - 1) > 0.2)
                r.findings << make(Finding::Warning,
                                   QStringLiteral("The cell constant from the KCl calibration (%1 cm⁻¹) differs from "
                                                  "thickness/area (%2 cm⁻¹) by %3 %.")
                                       .arg(K, 0, 'g', 3).arg(geo, 0, 'g', 3).arg(std::abs(geo / K - 1) * 100, 0, 'f', 0),
                                   QStringLiteral("The calibrated value is used. Check the thickness and area; if the "
                                                  "cell was reassembled, calibrate again."));
        }
    } else {
        if (!(L > 0)) r.findings << make(Finding::Stop, QStringLiteral("Enter the thickness."), QStringLiteral("Measure it with a micrometer, in the cell's stack if possible."));
        if (!(A > 0)) r.findings << make(Finding::Stop, QStringLiteral("Enter the electrode area."), QStringLiteral("Use the smaller of the two electrodes."));
        sigma = L / (x.r * A);
        r.findings << make(Finding::Note, QStringLiteral("Conductivity from thickness and area, without a cell calibration."),
                           QStringLiteral("For an absolute value, calibrate the cell with a KCl standard first."));
    }
    if (std::isfinite(sigma) && (sigma > 1 || sigma < 1e-9))
        r.findings << make(Finding::Warning,
                           QStringLiteral("%1 S/cm is outside the range of liquid and polymer electrolytes.").arg(sigma, 0, 'g', 3),
                           QStringLiteral("Check the units of thickness (cm) and area (cm²)."));
    r.values << Quantity{QStringLiteral("Conductivity"), QStringLiteral("mS/cm"), sigma * 1e3, x.r > 0 ? sigma * 1e3 * rErr / x.r : 0};
    r.values << Quantity{QStringLiteral("Resistance"), QStringLiteral("Ω"), x.r, rErr};
    return r;
}

// ------------------------------------------------------------------ MacMullin

Result macMullin(const MacMullinInput &in, MacMullinDetail *detail) {
    Result r;
    MacMullinDetail dummy;
    MacMullinDetail &d = detail ? *detail : dummy;
    d = MacMullinDetail{};
    const int n = int(in.measurements.size());
    if (n == 0) {
        r.findings << make(Finding::Stop, QStringLiteral("Add at least one spectrum."));
        return r;
    }
    if (!(in.layerThicknessCm > 0)) r.findings << make(Finding::Stop, QStringLiteral("Enter the separator's thickness (one layer)."));
    if (!(in.areaCm2 > 0)) r.findings << make(Finding::Stop, QStringLiteral("Enter the electrode area."), QStringLiteral("Use the smaller of the two electrodes."));
    if (!(in.sigma0 > 0))
        r.findings << make(Finding::Stop, QStringLiteral("Enter the electrolyte's own conductivity."),
                           QStringLiteral("Measure it in a conductivity cell (calibrated with KCl) at the same temperature."));
    if (std::isfinite(in.sigma0TempC) && std::isfinite(in.measuredTempC) && std::abs(in.sigma0TempC - in.measuredTempC) > 2)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The electrolyte's conductivity is for %1 °C but the separator was measured at %2 °C "
                                          "(about 2 % per °C difference).").arg(in.sigma0TempC).arg(in.measuredTempC),
                           QStringLiteral("Use the electrolyte's conductivity at the same temperature."));
    else if (!std::isfinite(in.sigma0TempC) || !std::isfinite(in.measuredTempC))
        r.findings << make(Finding::Note, QStringLiteral("Temperatures not given: both conductivities must be at the same temperature."));

    QVector<double> layers, res;
    QVector<QPair<QString, Findings>> perFile;
    for (const Layered &m : in.measurements) {
        const Intercept x = readIntercept(m.data.s);
        Findings f = checkAnySpectrum(m.data);
        f << checkBlockingCell(m.data, x);
        perFile << qMakePair(fileName(m.data.meta), f);
        layers << m.layers;
        res << x.r;
        d.layers << m.layers;
        d.r << x.r;
        d.lineR << kNaN;
    }
    r.findings << mergeFindings(perFile);
    double rLayer = kNaN, rErr = 0;
    QMap<int, int> distinct;
    for (double l : layers) distinct[int(l)]++;
    if (distinct.size() == 1) {
        double sum = 0;
        for (double x : res) sum += x;
        rLayer = sum / n / layers[0];
        for (const Layered &m : in.measurements) rErr = std::max(rErr, interceptError(m.data, readIntercept(m.data.s)) / layers[0]);
        r.findings << make(Finding::Note,
                           QStringLiteral("One stack size only: the resistance includes the contacts between separator and "
                                          "electrodes, so the MacMullin number comes out somewhat too high."),
                           QStringLiteral("Measure stacks of 1, 2 and 3 (or 4) layers; the slope removes the contacts."));
    } else {
        const Line l = fitLine(layers, res);
        rLayer = l.slope;
        rErr = l.slopeErr;
        d.slope = l.slope;
        d.intercept = l.intercept;
        d.interceptErr = l.interceptErr;
        d.r2 = l.r2;
        for (int k = 0; k < n; ++k) d.lineR[k] = l.intercept + l.slope * layers[k];
        if (!(l.slope > 0))
            r.findings << make(Finding::Stop, QStringLiteral("The resistance does not rise with the number of layers."),
                               QStringLiteral("Check that the files and layer counts match, and that each stack was wetted."));
        if (distinct.size() < 3)
            r.findings << make(Finding::Warning, QStringLiteral("Only two stack sizes: the straight line cannot be checked."),
                               QStringLiteral("Add a third stack size."));
        else if (l.r2 < 0.95)
            r.findings << make(Finding::Stop,
                               QStringLiteral("The resistances are far from a straight line with the number of layers (r² = %1): "
                                              "the slope is not the resistance of one layer.").arg(l.r2, 0, 'f', 3),
                               QStringLiteral("Check the layer counts in the table, then rebuild the stacks with the same "
                                              "pressure and wetting."));
        else if (l.r2 < 0.98)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The resistances do not lie on a straight line with the number of layers (r² = %1).")
                                   .arg(l.r2, 0, 'f', 3),
                               QStringLiteral("Uneven wetting, pressure or pieces of different thickness; rebuild the stacks."));
        if (l.slope > 0 && l.intercept > 0.3 * (l.intercept + l.slope))
            r.findings << make(Finding::Note,
                               QStringLiteral("The contacts add %1 Ω, a large share of one layer's %2 Ω.")
                                   .arg(l.intercept, 0, 'g', 3).arg(l.slope, 0, 'g', 3));
        if (l.slope > 0 && l.intercept < -0.2 * l.slope)
            r.findings << make(Finding::Stop, QStringLiteral("The line through the stacks has a negative intercept (%1 Ω).").arg(l.intercept, 0, 'g', 3),
                               QStringLiteral("The thinner stacks may be compressed or shorted; check them."));
        else if (l.slope > 0 && l.intercept < 0) {
            // contacts cannot have a negative resistance: within its uncertainty the intercept is zero, beyond it the
            // stacks are not alike and the slope overstates one layer's resistance
            const bool clear = !(l.intercept + 2 * l.interceptErr >= 0);
            r.findings << make(clear ? Finding::Warning : Finding::Note,
                               clear ? QStringLiteral("The line through the stacks has a negative intercept (%1 ± %2 Ω); "
                                                      "contacts cannot have a negative resistance, so the stacks are not "
                                                      "alike and the slope overstates one layer.")
                                           .arg(l.intercept, 0, 'g', 3).arg(l.interceptErr, 0, 'g', 2)
                                     : QStringLiteral("The intercept (%1 ± %2 Ω) is zero within its uncertainty: the "
                                                      "contacts add little.")
                                           .arg(l.intercept, 0, 'g', 3).arg(l.interceptErr, 0, 'g', 2),
                               clear ? QStringLiteral("Rebuild the stacks with the same pressure and wetting; check the "
                                                      "thinner ones for compression or a short.")
                                     : QString());
        }
        r.values.reserve(4);
    }
    const double sigmaEff = in.layerThicknessCm / (rLayer * in.areaCm2);
    const double nm = in.sigma0 / sigmaEff;
    // relative uncertainties: the fit (slope), one layer's thickness, the electrolyte conductivity
    d.relFit = rLayer > 0 ? rErr / rLayer : 0;
    d.relThickness = in.layerThicknessCm > 0 ? in.thicknessErrCm / in.layerThicknessCm : 0;
    d.relSigma0 = in.sigma0ErrRel;
    const double relSep = std::hypot(d.relFit, d.relThickness);
    const double relNm = std::hypot(relSep, d.relSigma0);
    const double nmErr = nm * relNm;
    if (std::isfinite(nm)) {
        if (!(in.thicknessErrCm > 0))
            r.findings << make(Finding::Warning,
                               QStringLiteral("No uncertainty given for the thickness: the ± covers only the scatter of the "
                                              "resistances, which is usually the smallest part."),
                               QStringLiteral("Enter the spread of several thickness readings (or the micrometer's resolution)."));
        if (!(in.sigma0ErrRel > 0))
            r.findings << make(Finding::Note, QStringLiteral("No uncertainty given for the electrolyte conductivity."));
        const double parts[3] = {d.relThickness, d.relSigma0, d.relFit};
        const QString names[3] = {QStringLiteral("the thickness"), QStringLiteral("the electrolyte conductivity"),
                                  QStringLiteral("the scatter of the resistances")};
        int big = 0;
        for (int k = 1; k < 3; ++k)
            if (parts[k] > parts[big]) big = k;
        if (relNm > 0)
            r.findings << make(Finding::Note,
                               QStringLiteral("Uncertainty ±%1 %: thickness %2 %, electrolyte conductivity %3 %, scatter of the "
                                              "resistances %4 %; %5 dominates.")
                                   .arg(relNm * 100, 0, 'f', 1).arg(d.relThickness * 100, 0, 'f', 1)
                                   .arg(d.relSigma0 * 100, 0, 'f', 1).arg(d.relFit * 100, 0, 'f', 1).arg(names[big]));
    }
    if (std::isfinite(nm) && nm < 1)
        r.findings << make(Finding::Stop,
                           QStringLiteral("MacMullin number %1: below 1, the soaked separator would conduct better than the "
                                          "electrolyte itself, which is impossible.").arg(nm, 0, 'f', 2),
                           QStringLiteral("Check the thickness (one layer, in cm), the area, the electrolyte conductivity "
                                          "(S/cm, same temperature) and the layer counts."));
    else if (nm > 50)
        r.findings << make(Finding::Warning,
                           QStringLiteral("MacMullin number %1: unusually high (typical values lie between about 4 and 20).")
                               .arg(nm, 0, 'f', 0),
                           QStringLiteral("Poor wetting is the usual cause: soak longer or check that the electrolyte fills "
                                          "the pores."));
    r.values << Quantity{QStringLiteral("MacMullin number"), QString(), nm, nmErr};
    r.values << Quantity{QStringLiteral("Conductivity of the soaked separator"), QStringLiteral("mS/cm"), sigmaEff * 1e3,
                         sigmaEff * 1e3 * relSep};
    if (std::isfinite(in.porosity) && in.porosity > 0 && in.porosity < 1) {
        r.values << Quantity{QStringLiteral("Tortuosity factor (N_M × porosity)"), QString(), nm * in.porosity, nmErr * in.porosity};
        if (nm * in.porosity < 1)
            r.findings << make(Finding::Warning,
                               QStringLiteral("Tortuosity factor %1 is below 1, which no porous layer can have.").arg(nm * in.porosity, 0, 'f', 2),
                               QStringLiteral("Check the porosity (a fraction, 0–1) and the thickness."));
    }
    r.values << Quantity{QStringLiteral("Resistance of one layer"), QStringLiteral("Ω"), rLayer, rErr};
    r.values << Quantity{QStringLiteral("Areal resistance of one layer"), QStringLiteral("Ω cm²"), rLayer * in.areaCm2, rErr * in.areaCm2};
    if (std::isfinite(d.intercept))
        r.values << Quantity{QStringLiteral("Contact resistance (line at 0 layers)"), QStringLiteral("Ω"), d.intercept, d.interceptErr};
    return r;
}

// ------------------------------------------------------------------ Bruce-Vincent

namespace {
// The electrolyte: the resistances in series at the top level of the circuit (outside any p(...)); the interface: the
// resistances inside parallel groups (not diffusion elements). Returns false if either is missing.
bool splitResistances(const QString &circuit, const FitResult &f, double *rb, double *rbErr, double *ri, double *riErr) {
    QStringList top;   // element names at depth 0
    int depth = 0;
    QString cur;
    for (QChar ch : circuit) {
        if (ch == QLatin1Char('(')) ++depth;
        if (ch == QLatin1Char(')')) --depth;
        if (depth == 0 && ch == QLatin1Char('-')) {
            top << cur.trimmed();
            cur.clear();
        } else {
            cur += ch;
        }
    }
    top << cur.trimmed();
    *rb = 0, *ri = 0;
    // the interface's resistance is the sum of the resistors inside the parallel elements only when each holds one
    // (R‖Q, R‖C); p(R1,R2,...) or nested elements need the circuit's own DC limit: not supported, said so by the caller
    static const QRegularExpression rName(QStringLiteral("\\bR\\d+\\b"));
    for (const QString &t : top)
        if (t.contains(QLatin1Char('(')) && t.count(rName) > 1) {
            *rb = *ri = kNaN;
            *rbErr = *riErr = 0;
            return false;
        }
    double vb = 0, vi = 0;
    int nb = 0, ni = 0;
    for (const Parameter &p : f.params) {
        if (p.unit != QStringLiteral("Ω") || p.name.contains('_') || !p.name.startsWith(QLatin1Char('R'))) continue;
        if (p.atLimit || !std::isfinite(p.error)) {   // an undetermined resistance makes the split undetermined
            *rb = *ri = kNaN;
            return false;
        }
        const double e2 = p.error * p.error;
        if (top.contains(p.name)) *rb += p.value, vb += e2, ++nb;
        else *ri += p.value, vi += e2, ++ni;
    }
    *rbErr = std::sqrt(vb);
    *riErr = std::sqrt(vi);
    if (!nb) *rb = kNaN;
    if (!ni) *ri = kNaN;
    return nb > 0 && ni > 0;
}

// the interface arcs: from the highest frequency down to the foot of the low-frequency diffusion tail (if any)
bool arcsRange(const Spectrum &s, double *fmin, double *fmax) {
    const int n = int(s.freq.size());
    if (n < 5) return false;
    QVector<int> idx(n);
    for (int i = 0; i < n; ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&s](int a, int b) { return s.freq[a] > s.freq[b]; });
    QVector<double> y(n);
    double zmax = 0;
    for (int k = 0; k < n; ++k) {
        y[k] = -s.z[idx[k]].imag();
        zmax = std::max(zmax, std::abs(s.z[idx[k]]));
    }
    QVector<double> zr(n);
    for (int k = 0; k < n; ++k) zr[k] = s.z[idx[k]].real();
    auto tol = [&](int k) { return 0.01 * std::abs(y[k]) + 1e-4 * std::hypot(zr[k], y[k]); };
    int m = n - 1;
    if (y[n - 1] > y[n - 2] - tol(n - 2))   // a rising tail at the lowest frequencies: walk up to its foot
        while (m > 0 && y[m - 1] <= y[m] + tol(m)) --m;
    double peak = -INFINITY;
    for (int k = 0; k < m; ++k) peak = std::max(peak, y[k]);
    if (!(peak - y[m] > 0.02 * std::hypot(zr[m], y[m]))) return false;   // no arc above the foot
    *fmax = s.freq[idx[0]] * 1.0001;
    *fmin = s.freq[idx[m]] * 0.9999;
    return true;
}

FitResult fitArcs(const Circuit &c, const EisData &e, double *fmin, double *fmax) {
    if (!arcsRange(e.s, fmin, fmax)) {
        *fmin = 0;
        *fmax = 0;
    }
    QVector<Parameter> start = c.parameters();
    const QVector<double> g = initialGuess(c, e.s);
    for (int k = 0; k < start.size(); ++k) start[k].value = g[k];
    return fit(c, e.s, start, *fmin, *fmax);
}

double tPlus(double dV, double i0, double iss, double r0, double rss) { return bruceVincent(dV, i0, iss, r0, rss); }

// when a file's measurement started: DATE as we write it ("2026-11-12") or as Gamry's software does ("8/15/2019",
// "10-2-2020", or "15.8.2019" on some systems), TIME "8:25:55" (or with AM/PM); invalid if unknown
QDateTime startOf(const Meta &m) {
    const QString ds = m.date.trimmed(), ts = m.time.trimmed();
    QDate d;
    for (const char *f : {"yyyy-M-d", "M/d/yyyy", "M-d-yyyy", "d.M.yyyy"})
        if (!d.isValid()) d = QDate::fromString(ds, QLatin1String(f));
    QTime t;
    for (const char *f : {"H:mm:ss", "h:mm:ss AP", "h:mm:ss ap", "H:mm"})
        if (!t.isValid()) t = QTime::fromString(ts, QLatin1String(f));
    return d.isValid() && t.isValid() ? QDateTime(d, t) : QDateTime();
}
}  // namespace

// the chronoamperometry's step that is the polarisation: of Gamry's pre-step, step 1 and step 2, the longest one present
// (only that step's "vs open circuit" flag matters)
static QString activeStep(const Meta &m) {
    QString best;
    double longest = -1;
    for (const auto &[v, t] : {std::pair{"VPRESTEP", "TPRESTEP"}, std::pair{"VSTEP1", "TSTEP1"}, std::pair{"VSTEP2", "TSTEP2"}}) {
        if (!m.settings.contains(QString::fromLatin1(v))) continue;
        const double d = m.setting(QString::fromLatin1(t));
        const double len = std::isfinite(d) ? d : 0;
        if (len > longest) longest = len, best = QString::fromLatin1(v);
    }
    return best;
}

// the potential a setting puts across the cell, against its open circuit: a value set "vs open circuit" (Gamry's T
// flag) as it is, one set against the reference less the open circuit (the file's EOC, else eocFallback); NaN unknown
static double cellBias(const Meta &m, const QString &key, double eocFallback) {
    const double v = m.setting(key);
    if (key.isEmpty() || !std::isfinite(v)) return kNaN;
    const QString flag = m.settings.value(key).split(' ').value(1);
    if (flag == QLatin1String("T")) return v;
    const double eoc = std::isfinite(m.setting(QStringLiteral("EOC"))) ? m.setting(QStringLiteral("EOC")) : eocFallback;
    return flag == QLatin1String("F") && std::isfinite(eoc) ? v - eoc : kNaN;
}

// a spectrum taken at the hold's potential (during or right after it): its bias agrees with the hold's in sign and
// size (within 20 %, at least 1 mV); unknown biases pass
static bool sameBias(double spectrum, double hold) {
    if (!std::isfinite(spectrum) || !std::isfinite(hold)) return true;
    return std::abs(spectrum - hold) <= std::max(0.001, 0.2 * std::abs(hold));
}

Result bruceVincent(const BruceVincentInput &in, BruceVincentDetail *detail) {
    Result r;
    BruceVincentDetail d;
    const QString metal = in.metal == QLatin1String("Li") ? QStringLiteral("Li") : QStringLiteral("Na");
    const QString metalName = metal == QLatin1String("Li") ? QStringLiteral("lithium") : QStringLiteral("sodium");
    if (!in.symmetricMetalCell)
        r.findings << make(Finding::Stop,
                           QStringLiteral("Bruce–Vincent needs a symmetric cell with %1 metal on both sides.").arg(metalName),
                           QStringLiteral("Confirm the cell type. Steel or other blocking electrodes give no steady current "
                                          "and cannot be used."));
    Circuit c(QStringLiteral("R0"));
    try {
        c = Circuit(in.circuit);
    } catch (const CircuitError &e) {
        r.findings << make(Finding::Stop, e.message());
        return r;
    }
    // spectra
    addPrefixed(&r.findings, checkAnySpectrum(in.before), QStringLiteral("Before"));
    addPrefixed(&r.findings, checkAnySpectrum(in.after), QStringLiteral("After"));
    for (const EisData *e : {&in.before, &in.after}) {
        if (e->s.isEmpty()) continue;
        const int lowest = int(std::min_element(e->s.freq.begin(), e->s.freq.end()) - e->s.freq.begin());
        if (phaseDeg(e->s.z[lowest]) < -70) {
            r.findings << make(Finding::Stop,
                               QStringLiteral("%1: the spectrum ends in a near-vertical line, as with blocking (steel) "
                                              "electrodes, not %2.").arg(e == &in.before ? "Before" : "After", metalName),
                               QStringLiteral("Use the %1|electrolyte|%1 cell's spectra.").arg(metal));
            break;
        }
    }
    if (in.before.noFrequency) d.circleBefore = arcCircle(in.before.s);
    else d.fitBefore = fitArcs(c, in.before, &d.fminBefore, &d.fmaxBefore);
    if (in.after.noFrequency) d.circleAfter = arcCircle(in.after.s);
    else d.fitAfter = fitArcs(c, in.after, &d.fminAfter, &d.fmaxAfter);
    if ((!in.before.noFrequency && d.fmaxBefore == 0) || (!in.after.noFrequency && d.fmaxAfter == 0))
        r.findings << make(Finding::Stop, QStringLiteral("No interface arc found in %1.").arg(d.fmaxBefore == 0 ? "the spectrum before" : "the spectrum after"),
                           QStringLiteral("The interfacial resistance is read from the arc; measure to higher frequency "
                                          "if the arc is cut off."));
    if (!in.before.noFrequency) addPrefixed(&r.findings, checkFit(c, d.fitBefore), QStringLiteral("Fit before"));
    if (!in.after.noFrequency) addPrefixed(&r.findings, checkFit(c, d.fitAfter), QStringLiteral("Fit after"));
    // without frequencies: the circle through the arc in place of the fit
    auto fromCircle = [&r](const ArcCircle &a, const QString &which, double *rb, double *rbErr, double *ri, double *riErr) {
        if (!a.ok) {
            r.findings << make(Finding::Stop, QStringLiteral("%1: %2.").arg(which, a.why),
                               QStringLiteral("Open the .DTA file or export the Bode panel, too."));
            return false;
        }
        *rb = a.left, *rbErr = a.leftErr;
        *ri = a.right - a.left, *riErr = std::hypot(a.leftErr, a.rightErr);
        r.findings << make(*riErr > 0.2 * *ri ? Finding::Warning : Finding::Note,
                           QStringLiteral("%1: electrolyte %2 ± %3 Ω and interface %4 ± %5 Ω from the circle through the arc.")
                               .arg(which).arg(*rb, 0, 'g', 4).arg(*rbErr, 0, 'g', 2).arg(*ri, 0, 'g', 4).arg(*riErr, 0, 'g', 2));
        return true;
    };
    double ri0Err = 0, rissErr = 0, rb0Err = 0, rbssErr = 0;
    const bool split0 = in.before.noFrequency ? fromCircle(d.circleBefore, QStringLiteral("Before"), &d.rb0, &rb0Err, &d.ri0, &ri0Err)
                                              : splitResistances(in.circuit, d.fitBefore, &d.rb0, &rb0Err, &d.ri0, &ri0Err);
    const bool split1 = in.after.noFrequency ? fromCircle(d.circleAfter, QStringLiteral("After"), &d.rbss, &rbssErr, &d.riss, &rissErr)
                                             : splitResistances(in.circuit, d.fitAfter, &d.rbss, &rbssErr, &d.riss, &rissErr);
    if ((!split0 && !in.before.noFrequency) || (!split1 && !in.after.noFrequency) || (split0 && split1 && !(d.ri0 > 0 && d.riss > 0 && d.rb0 > 0)))
        r.findings << make(Finding::Stop,
                           QStringLiteral("The electrolyte and interface resistances could not be read from the fits: the "
                                          "circuit needs a series resistance and one resistance per parallel group, each "
                                          "determined by the fit."),
                           QStringLiteral("Use R0-p(R1,Q1), or R0-p(R1,Q1)-p(R2,Q2) when the interface shows two arcs."));

    // polarisation
    const Curve &ca = in.polarisation;
    addPrefixed(&r.findings, checkCurve(ca), QStringLiteral("Polarisation"));
    const int n = int(ca.i.size());
    d.dV = in.dV;
    double signedV = kNaN;   // V, the hold's mean potential with its sign (against the open circuit if set so)
    if (!std::isfinite(d.dV) && n > 0) {
        double s = 0, s2 = 0;
        int m = 0;
        for (double v : ca.v)
            if (std::isfinite(v)) s += v, s2 += v * v, ++m;
        if (m) {
            // a step set "vs open circuit" (Gamry's T flag) is stored against the reference: take the open circuit off
            double eoc = 0;
            const QString st = ca.meta.settings.value(activeStep(ca.meta));
            if (st.split(' ').value(1) == QLatin1String("T") && std::isfinite(ca.meta.setting(QStringLiteral("EOC"))))
                eoc = ca.meta.setting(QStringLiteral("EOC"));
            signedV = s / m - eoc;
            d.dV = std::abs(signedV);
            const double sd = std::sqrt(std::max(0.0, s2 / m - (s / m) * (s / m)));
            if (d.dV > 0 && sd > 0.05 * d.dV)
                r.findings << make(Finding::Stop,
                                   QStringLiteral("The voltage in the polarisation file is not constant (spread %1 mV around "
                                                  "%2 mV): this is not a potentiostatic step.").arg(sd * 1e3, 0, 'f', 1).arg(d.dV * 1e3, 0, 'f', 1),
                                   QStringLiteral("Use a chronoamperometry at a constant ΔV, or enter ΔV if the file holds "
                                                  "something else in its voltage column."));
        }
    }
    d.dV = std::abs(d.dV);
    // a step set against the reference (not vs open circuit): in a symmetric cell the reference is the other electrode,
    // so the cell sees the set voltage minus its own open circuit, measured with the spectrum before
    {
        const bool vsRef = ca.meta.settings.value(activeStep(ca.meta)).split(' ').value(1) == QLatin1String("F");
        const double eoc = in.before.meta.setting(QStringLiteral("EOC"));
        if (vsRef && std::isfinite(eoc) && std::abs(eoc) > 0.002 && !std::isfinite(in.dV) && d.dV > 0 && std::isfinite(signedV)) {
            // with the sign: -10 mV against the reference with the open circuit at +20 mV is 30 mV across the cell
            const double seen = std::abs(signedV - eoc);
            r.findings << make(std::abs(seen - d.dV) > 0.2 * d.dV ? Finding::Stop : Finding::Warning,
                               QStringLiteral("The polarisation was set to %1 mV against the reference, but the cell's open "
                                              "circuit was %2 mV: the cell saw about %3 mV, not %1 mV.")
                                   .arg(d.dV * 1e3, 0, 'f', 0).arg(eoc * 1e3, 0, 'f', 0).arg(seen * 1e3, 0, 'f', 0),
                               QStringLiteral("Set the step 'vs open circuit'. A symmetric sodium cell should rest near "
                                              "0 mV; %1 mV means the two electrodes differ: rebuild or rest the cell.")
                                   .arg(eoc * 1e3, 0, 'f', 0));
        }
    }
    // the spectrum after at the hold's potential: one at another bias (the hold edited, the spectrum not) describes
    // another steady state
    const double eocBefore = in.before.meta.setting(QStringLiteral("EOC"));
    const double holdBias = cellBias(ca.meta, activeStep(ca.meta), eocBefore);
    {
        const double afterBias = cellBias(in.after.meta, QStringLiteral("VDC"), eocBefore);
        if (std::isfinite(afterBias) && std::isfinite(holdBias) && std::abs(holdBias) > 0.001) {
            if (std::abs(afterBias) < 0.001)
                r.findings << make(Finding::Warning,
                                   QStringLiteral("The spectrum after was taken at open circuit: the steady state relaxes "
                                                  "while it is measured."),
                                   QStringLiteral("Take it at the polarisation voltage (a sequence does this)."));
            else if (!sameBias(afterBias, holdBias))
                r.findings << make(Finding::Stop,
                                   QStringLiteral("The spectrum after was taken at %1 mV, the polarisation at %2 mV: it does "
                                                  "not describe the cell's steady state.")
                                       .arg(afterBias * 1e3, 0, 'f', 1).arg(holdBias * 1e3, 0, 'f', 1),
                                   QStringLiteral("Take the spectrum after at the polarisation voltage, straight after it."));
        }
    }
    // the order and timing of the three files: the spectra must be taken right before and right after the polarisation
    {
        const QDateTime b = startOf(in.before.meta), c = startOf(ca.meta), a = startOf(in.after.meta);
        // a simulated run is written faster than its own time: its clock times say nothing about the gaps
        const bool clockKnown = !ca.meta.settings.value(QStringLiteral("PSTAT")).contains(QRegularExpression(QStringLiteral("Simulator|Practice run")));
        if (clockKnown && b.isValid() && c.isValid() && a.isValid() && !ca.t.isEmpty()) {
            const double runS = ca.t.last() - ca.t.first();
            // the spectrum before takes its own time: the gap is from its end
            const double beforeS = in.before.time.size() > 1 && std::isfinite(in.before.time.last()) ? std::max(0.0, in.before.time.last() - in.before.time.first()) : 0;
            const double gapBefore = (b.secsTo(c) - beforeS) / 60.0, gapAfter = (c.secsTo(a) - runS) / 60.0;
            if (gapBefore < -1 || gapAfter < -5)
                r.findings << make(Finding::Stop,
                                   QStringLiteral("The files are not in the order spectrum, polarisation, spectrum (by their "
                                                  "start times)."),
                                   QStringLiteral("Check that the right three files are combined."));
            else {
                if (gapAfter > 10)
                    r.findings << make(Finding::Stop,
                                       QStringLiteral("The spectrum after was taken %1 after the polarisation ended: the "
                                                      "steady state had relaxed and the interface had changed.")
                                           .arg(gapAfter > 90 ? QStringLiteral("%1 h").arg(gapAfter / 60, 0, 'f', 1)
                                                              : QStringLiteral("%1 min").arg(gapAfter, 0, 'f', 0)),
                                       QStringLiteral("Take it straight after the polarisation (a sequence does this)."));
                if (gapBefore > 30)
                    r.findings << make(Finding::Warning,
                                       QStringLiteral("The polarisation started %1 after the spectrum before: the interface "
                                                      "may have changed in between.")
                                           .arg(gapBefore > 90 ? QStringLiteral("%1 h").arg(gapBefore / 60, 0, 'f', 1)
                                                               : QStringLiteral("%1 min").arg(gapBefore, 0, 'f', 0)),
                                       QStringLiteral("Start the polarisation right after the spectrum."));
            }
        }
    }
    if (!(d.dV > 0))
        r.findings << make(Finding::Stop, QStringLiteral("The applied voltage is unknown."), QStringLiteral("Enter ΔV."));
    else if (d.dV > 0.05)
        r.findings << make(Finding::Stop,
                           QStringLiteral("ΔV = %1 mV: far beyond the small-polarisation assumption (ΔV well below RT/F ≈ 26 mV).")
                               .arg(d.dV * 1e3, 0, 'f', 0),
                           QStringLiteral("Repeat with 10 mV."));
    else if (d.dV > 0.02)
        r.findings << make(Finding::Warning,
                           QStringLiteral("ΔV = %1 mV: larger than the usual 10 mV.").arg(d.dV * 1e3, 0, 'f', 0),
                           QStringLiteral("10 mV keeps the polarisation small."));
    double issErr = 0;
    if (n < 10) {
        r.findings << make(Finding::Stop, QStringLiteral("The polarisation curve has too few points."));
    } else {
        // how far the current still is from its steady state, in the second half of the run. Two descriptions:
        //   A: relaxation only, I = a + b exp(-t/tau), tau up to twice the run;
        //   B: a finished relaxation plus a slow drift, I = a + b exp(-t/tau) + c (t - t_end), tau at most a fifth of
        //      the run (so it has run its course): the interface still changing (a growing film) while the ions in
        //      the electrolyte have settled.
        // B is taken only when it describes the current clearly better (BIC); the drift is then reported, not blocked.
        const double t0 = ca.t.first(), t1 = ca.t.last(), from = t0 + 0.5 * (t1 - t0);
        QVector<double> tt, ii;
        bool timeOk = true;
        for (int k = 0; k < n; ++k) {
            if (!std::isfinite(ca.t[k]) || (k > 0 && ca.t[k] < ca.t[k - 1])) timeOk = false;
            // points the instrument flagged as overloaded say nothing about the current
            if (ca.t[k] >= from && std::isfinite(ca.i[k]) && !ca.overloadedAt(k)) tt << ca.t[k], ii << std::abs(ca.i[k]);
        }
        const double run = t1 - t0;
        const int m = int(tt.size());
        struct Model {
            double sse = 1e300, a = kNaN, remaining = 0, remainingErr = 0, c = 0, cErr = 0, tau = kNaN;
        } A, B;
        for (int g = 0; g <= 80 && m >= 8; ++g) {
            // tau up to the run's length: a longer "relaxation" is indistinguishable from a drift (model B)
            const double tau = run / 100 * std::pow(100.0, g / 80.0);
            QVector<double> e;
            for (double x : tt) e << std::exp(-(x - from) / tau);
            const Line l = fitLine(e, ii);   // I = intercept + slope * e
            if (!std::isfinite(l.slope)) continue;
            double sse = 0;
            for (int k = 0; k < m; ++k) sse += std::pow(ii[k] - l.intercept - l.slope * e[k], 2);
            if (sse < A.sse) A = Model{sse, l.intercept, l.slope * e.last(), l.slopeErr * e.last(), 0, 0, tau};
            if (tau > run / 5 || m < 12) continue;
            // B: three linear parameters (1, e, t - t_end) by normal equations
            double S[3][3] = {}, T[3] = {};
            for (int k = 0; k < m; ++k) {
                const double x[3] = {1, e[k], tt[k] - t1};
                for (int r0 = 0; r0 < 3; ++r0) {
                    T[r0] += x[r0] * ii[k];
                    for (int r1 = 0; r1 < 3; ++r1) S[r0][r1] += x[r0] * x[r1];
                }
            }
            double inv[3][3];
            const double det = S[0][0] * (S[1][1] * S[2][2] - S[1][2] * S[2][1]) - S[0][1] * (S[1][0] * S[2][2] - S[1][2] * S[2][0]) +
                               S[0][2] * (S[1][0] * S[2][1] - S[1][1] * S[2][0]);
            if (!(std::abs(det) > 0)) continue;
            for (int r0 = 0; r0 < 3; ++r0)
                for (int r1 = 0; r1 < 3; ++r1) {
                    const int a0 = (r1 + 1) % 3, a1 = (r1 + 2) % 3, b0 = (r0 + 1) % 3, b1 = (r0 + 2) % 3;
                    inv[r0][r1] = (S[a0][b0] * S[a1][b1] - S[a0][b1] * S[a1][b0]) / det;
                }
            double co[3];
            for (int r0 = 0; r0 < 3; ++r0) co[r0] = inv[r0][0] * T[0] + inv[r0][1] * T[1] + inv[r0][2] * T[2];
            double sse3 = 0;
            for (int k = 0; k < m; ++k) sse3 += std::pow(ii[k] - co[0] - co[1] * e[k] - co[2] * (tt[k] - t1), 2);
            const double s2 = sse3 / std::max(1, m - 3);
            if (sse3 < B.sse)
                B = Model{sse3, co[0], co[1] * e.last(), std::sqrt(std::max(0.0, inv[1][1] * s2)) * e.last(), co[2],
                          std::sqrt(std::max(0.0, inv[2][2] * s2)), tau};
        }
        auto bic = [m](const Model &x, int k) { return m * std::log(std::max(x.sse, 1e-300) / m) + k * std::log(double(m)); };
        const bool driftModel = B.sse < 1e299 && std::isfinite(B.a) && B.a > 0 && bic(B, 4) < bic(A, 3) - 6 &&
                                std::abs(B.c) > 2 * B.cErr;
        const Model &use = driftModel ? B : A;
        d.iss = std::isfinite(use.a) && use.a > 0 ? std::abs(ii.isEmpty() ? use.a : ii.last()) : kNaN;
        {   // the steady current: the last 5 % averaged (with a drift, the current at the end, when the "after" spectrum
            // is taken); overloaded and missing points left out
            const int tail = std::max(3, n / 20);
            double sum = 0, sum2 = 0;
            int used = 0;
            for (int k = n - tail; k < n; ++k)
                if (std::isfinite(ca.i[k]) && !ca.overloadedAt(k)) sum += std::abs(ca.i[k]), sum2 += ca.i[k] * ca.i[k], ++used;
            d.iss = used ? sum / used : kNaN;
            issErr = used > 1 ? std::sqrt(std::max(0.0, sum2 / used - d.iss * d.iss) / (used - 1)) : 0;
        }
        // a remaining decay within twice its own uncertainty is noise, not drift
        const double relax = !(use.a > 0) ? 1 : std::abs(use.remaining) <= 2 * use.remainingErr ? 0 : std::abs(use.remaining) / use.a;
        d.relaxTau = use.tau;
        // the decline actually seen over the second half (a fit's extrapolation alone does not block)
        double observedDrop = 1;
        if (m >= 8) {
            const int w = std::max(2, m / 10);
            double a0 = 0, a1 = 0;
            for (int k = 0; k < w; ++k) a0 += ii[k], a1 += ii[m - 1 - k];
            observedDrop = a0 > 0 ? (a0 - a1) / a0 : 1;
        }
        d.driftPerHour = driftModel ? B.c * 3600 / B.a : 0;
        if (!timeOk || !(run > 0) || m < 8)
            r.findings << make(Finding::Stop,
                               QStringLiteral("The polarisation file's times are not increasing, or the second half of the run "
                                              "has fewer than 8 points: the steady state cannot be judged."),
                               QStringLiteral("Record the current at least every few minutes over the whole run."));
        else if (observedDrop < -0.02)
            r.findings << make(Finding::Stop,
                               QStringLiteral("The current rose by %1 % over the second half of the polarisation: a cell "
                                              "settling into a steady state does not do that.").arg(-observedDrop * 100, 0, 'f', 0),
                               QStringLiteral("A rising current usually means a short forming through the separator "
                                              "(dendrites) or a contact problem. Check the cell; build a new one."));
        else if (!(use.a > 0) || (relax > 0.02 && observedDrop > 0.01))
            r.findings << make(Finding::Stop,
                               QStringLiteral("The current has not reached a steady state: it is still about %1 % away "
                                              "from where it is heading.").arg(std::min(relax, 0.99) * 100, 0, 'f', 0),
                               QStringLiteral("Polarise longer (often several hours) until the current is flat."));
        else if (relax > 0.005)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The current is still about %1 % from its steady value.").arg(std::min(relax, 0.99) * 100, 0, 'f', 1),
                               QStringLiteral("A longer polarisation would make the steady current more certain."));
        if (driftModel && relax <= 0.02) {
            const double overHalf = std::abs(B.c) * (t1 - from) / B.a;
            const QString text = QStringLiteral("The current still drifts %1 %/h after settling: the interface film is "
                                                "growing. The value holds for the end of the run.")
                                     .arg(std::abs(d.driftPerHour) * 100, 0, 'f', 1);
            const QString advice = QStringLiteral("Take the 'after' spectrum straight away, and spectra during the "
                                                  "polarisation to show t₊ stays the same.");
            r.findings << make(overHalf > 0.25 ? Finding::Stop : Finding::Warning,
                               overHalf > 0.25 ? text + QStringLiteral(" The drift is too large (%1 % over the second half of "
                                                                       "the run) for one number.").arg(overHalf * 100, 0, 'f', 0)
                                               : text,
                               advice);
        }
        bool signFlip = false;
        for (int k = 1; k < n; ++k)
            if (ca.i[k] * ca.i[0] < 0) signFlip = true;
        if (signFlip)
            r.findings << make(Finding::Warning, QStringLiteral("The current changes sign during the polarisation."),
                               QStringLiteral("Check the connections; a steady current at a constant voltage keeps its sign."));
        // the measured initial current: the first usable point after the step
        for (int k = 0; k < n; ++k)
            if (std::isfinite(ca.i[k]) && !ca.overloadedAt(k)) {
                d.i0measured = std::abs(ca.i[k]);
                break;
            }
    }
    const double i0calc = d.dV / (d.rb0 + d.ri0);
    d.i0 = in.useMeasuredI0 ? d.i0measured : i0calc;
    if (std::isfinite(i0calc) && std::isfinite(d.i0measured) && i0calc > 0) {
        const double ratio = d.i0measured / i0calc;
        if (ratio > 2 || ratio < 0.5)
            r.findings << make(in.useMeasuredI0 ? Finding::Stop : Finding::Warning,
                               QStringLiteral("The first measured current (%1 µA) and the one expected from the spectrum before "
                                              "(ΔV/(Rb+Ri) = %2 µA) differ by a factor %3: the spectrum and the polarisation "
                                              "do not describe the same cell state.")
                                   .arg(d.i0measured * 1e6, 0, 'g', 3).arg(i0calc * 1e6, 0, 'g', 3).arg(ratio > 1 ? ratio : 1 / ratio, 0, 'f', 1),
                               QStringLiteral("Measure the first spectrum right before the polarisation, on the same cell."));
        else if (ratio > 1.2 || ratio < 0.8)
            r.findings << make(Finding::Note,
                               QStringLiteral("The first measured current differs from ΔV/(Rb+Ri) by %1 % (charging of the "
                                              "interface and the sampling delay).").arg(std::abs(ratio - 1) * 100, 0, 'f', 0),
                               QStringLiteral("The value from the spectrum is used, as is usual."));
    }
    if (std::isfinite(d.iss) && std::isfinite(d.i0) && d.iss >= d.i0)
        r.findings << make(Finding::Stop, QStringLiteral("The steady current is not smaller than the initial current."),
                           QStringLiteral("Check that the right files are combined."));
    // interface stability and the share of the interface
    // the interface: Bruce–Vincent corrects for a change, but not for one this large (the value then depends on when
    // the run is stopped); spectra during the run can show it does not
    const double riChange = d.ri0 > 0 && d.riss > 0 ? d.riss / d.ri0 - 1 : 0;
    // (a change over 50 % is judged after the spectra during the run, below: only they can show t+ steady)
    if (std::abs(riChange) > 0.3 && std::abs(riChange) <= 0.5)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The interface resistance changed by %1 % during the polarisation (a growing film).")
                               .arg(riChange * 100, 0, 'f', 0),
                           QStringLiteral("Rest the cell until its spectrum is stable before polarising."));
    if (d.rb0 > 0 && d.rbss > 0 && std::abs(d.rbss / d.rb0 - 1) > 0.1)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The electrolyte resistance changed by %1 % between the two spectra.")
                               .arg((d.rbss / d.rb0 - 1) * 100, 0, 'f', 0),
                           QStringLiteral("Temperature change or loss of electrolyte; check the cell."));
    if (d.rb0 > 0 && d.ri0 > 10 * d.rb0)
        r.findings << make(d.ri0 > 25 * d.rb0 ? Finding::Stop : Finding::Warning,
                           d.ri0 > 25 * d.rb0
                               ? QStringLiteral("The interface resistance is %1 times the electrolyte's: a few per cent error in "
                                                "it moves t₊ more than the value itself can tell (Bergstrom et al.).")
                                     .arg(d.ri0 / d.rb0, 0, 'f', 0)
                               : QStringLiteral("The interface resistance is %1 times the electrolyte's: the result depends mostly "
                                                "on the interface and is uncertain (Bergstrom et al.).").arg(d.ri0 / d.rb0, 0, 'f', 0),
                           metal == QLatin1String("Na")
                               ? QStringLiteral("Report it as indicative. Sodium's interface film grows quickly: cut or roll the "
                                                "sodium just before assembly, let the cell rest until its impedance is steady, "
                                                "and keep the time from assembly to measurement the same for every cell.")
                               : QStringLiteral("Report it as indicative; a thinner interface film (freshly scraped lithium, "
                                                "a rest until the impedance is steady) helps."));

    const double t = tPlus(d.dV, d.i0, d.iss, d.ri0, d.riss);
    double tErr = 0;
    const double den = d.dV - d.iss * d.riss;
    if (std::isfinite(t) && den > 0) {
        // analytical derivatives. With I0 = ΔV/(Rb0+Ri0), t+ = Iss·Rb0/(ΔV − Iss·Rss): Ri0 drops out
        const double dRss = t * d.iss / den;
        double dRb0 = 0, dRi0 = 0;
        if (in.useMeasuredI0) dRi0 = -d.iss / den;
        else dRb0 = t / d.rb0;
        const double dIss = t / d.iss + t * d.riss / den;   // the steady current's own scatter
        tErr = std::sqrt(std::pow(dRss * rissErr, 2) + std::pow(dRb0 * rb0Err, 2) + std::pow(dRi0 * ri0Err, 2) +
                         std::pow(dIss * issErr, 2));
    }
    if (std::isfinite(d.dV) && (d.dV - d.i0 * d.ri0 <= 0 || d.dV - d.iss * d.riss <= 0))
        r.findings << make(Finding::Stop,
                           QStringLiteral("ΔV is smaller than the voltage across the interface (I·Ri): the inputs are inconsistent."),
                           QStringLiteral("Check ΔV and that the spectra belong to this cell."));
    else if (std::isfinite(t) && (t <= 0 || t >= 1))
        r.findings << make(Finding::Stop, QStringLiteral("t₊ = %1 lies outside 0–1.").arg(t, 0, 'f', 2),
                           QStringLiteral("Check the inputs; this cannot be reported."));
    // t+ along the polarisation: each spectrum during it gives the interface then, the current just before it the
    // steady current then. A value that keeps moving means no steady state to report. Only checked spectra count:
    // complete, a resolved arc, an acceptable fit, a valid polarisation time, the hold's bias and a physical t+.
    bool steadyShown = false;
    if (!in.during.isEmpty() && std::isfinite(t) && std::isfinite(d.i0) && d.ri0 > 0) {
        const Curve &cc = in.polarisation;
        struct Estimate {
            double when, ri, iss, tp;
        };
        QVector<Estimate> est;
        QStringList leftOut;
        for (const EisData &e : in.during) {
            const QString name = e.meta.path.isEmpty() ? QStringLiteral("a spectrum") : QFileInfo(e.meta.path).completeBaseName();
            auto skip = [&](const QString &why) { leftOut << QStringLiteral("%1 (%2)").arg(name, why); };
            const double when = e.meta.setting(QStringLiteral("TPOL"));
            if (e.meta.aborted) {
                skip(QStringLiteral("stopped before its end"));
                continue;
            }
            if (cc.t.isEmpty() || !std::isfinite(when) || !(when > cc.t.first()) || when > cc.t.last() + 1) {
                skip(QStringLiteral("no valid polarisation time"));
                continue;
            }
            if (!sameBias(cellBias(e.meta, QStringLiteral("VDC"), eocBefore), holdBias)) {
                skip(QStringLiteral("not at the polarisation voltage"));
                continue;
            }
            double fmin = 0, fmax = 0, rb = kNaN, rbE = 0, ri = kNaN, riE = 0;
            const FitResult f = fitArcs(c, e, &fmin, &fmax);
            if (fmax == 0) {
                skip(QStringLiteral("no interface arc"));
                continue;
            }
            if (!f.ok || blocks(checkFit(c, f)) || !splitResistances(in.circuit, f, &rb, &rbE, &ri, &riE) || !(ri > 0)) {
                skip(QStringLiteral("the fit is not acceptable"));
                continue;
            }
            // the current over the last minute (or 3 points) before the spectrum
            double sum = 0;
            int used = 0;
            for (int k = int(cc.t.size()) - 1; k >= 0; --k) {
                if (cc.t[k] > when) continue;
                if (cc.t[k] < when - 60 && used >= 3) break;
                if (std::isfinite(cc.i[k]) && !cc.overloadedAt(k)) sum += std::abs(cc.i[k]), ++used;
            }
            if (!used) {
                skip(QStringLiteral("no current before it"));
                continue;
            }
            const double iss = sum / used, tp = tPlus(d.dV, d.i0, iss, d.ri0, ri);
            if (!std::isfinite(tp) || tp <= 0 || tp >= 1) {
                skip(QStringLiteral("t₊ outside 0–1"));
                continue;
            }
            est << Estimate{when, ri, iss, tp};
        }
        // in time order (file names put "spectrum 10" before "spectrum 2"); one estimate per time
        std::sort(est.begin(), est.end(), [](const Estimate &x, const Estimate &y) { return x.when < y.when; });
        for (int k = int(est.size()) - 1; k > 0; --k)
            if (est[k].when - est[k - 1].when < 1) est.remove(k);
        if (!leftOut.isEmpty())
            r.findings << make(Finding::Warning,
                               QStringLiteral("Spectra during the polarisation left out: %1.").arg(leftOut.join(QStringLiteral("; "))),
                               QStringLiteral("Only checked spectra can show t₊ steady."));
        const double tEnd = cc.t.isEmpty() ? kNaN : cc.t.last();
        // a spectrum at the very end of the hold is the end point itself: the 'after' spectrum stands for it
        while (!est.isEmpty() && std::isfinite(tEnd) && tEnd - est.last().when < 1) est.removeLast();
        for (const Estimate &x : est) d.duringT << x.when, d.duringRi << x.ri, d.duringIss << x.iss, d.duringTplus << x.tp;
        if (!est.isEmpty() && t > 0 && t < 1 && std::isfinite(tEnd)) {
            d.duringT << tEnd;
            d.duringRi << d.riss;
            d.duringIss << d.iss;
            d.duringTplus << t;
            // the later half of the values, at least two distinct estimates: they should agree
            QStringList shown;
            for (double x : d.duringTplus) shown << QString::number(x, 'f', 2);
            const int from = std::min(int(d.duringTplus.size()) / 2, int(d.duringTplus.size()) - 2);
            double lo = 1e300, hi = -1e300;
            for (int k = from; k < d.duringTplus.size(); ++k) lo = std::min(lo, d.duringTplus[k]), hi = std::max(hi, d.duringTplus[k]);
            const double spread = hi - lo;
            if (spread > std::max(0.05, 3 * tErr))
                r.findings << make(Finding::Warning,
                                   QStringLiteral("t₊ is not steady during the polarisation (%1): it changed by %2 in the "
                                                  "second half.").arg(shown.join(QStringLiteral(", "))).arg(spread, 0, 'f', 2),
                                   QStringLiteral("Polarise longer, or report the range rather than one value."));
            else {
                steadyShown = true;
                r.findings << make(Finding::Note,
                                   QStringLiteral("t₊ during the polarisation: %1. Steady.").arg(shown.join(QStringLiteral(", "))));
                // the spectra during the run answer the drift warning: t+ does not depend on when the run stops
                for (Finding &f : r.findings)
                    if (f.level == Finding::Warning && (f.text.startsWith(QLatin1String("The current still drifts")) ||
                                                        f.text.startsWith(QLatin1String("The current is still about")))) {
                        f.level = Finding::Note;
                        f.text += QStringLiteral(" The spectra during the run show t₊ does not depend on it.");
                        f.advice.clear();
                    }
            }
        } else {
            r.findings << make(Finding::Warning,
                               QStringLiteral("No usable spectrum during the polarisation: t₊ cannot be shown steady."),
                               QStringLiteral("Check the spectra during the run (arc, fit, bias)."));
        }
    }
    // the interface: Bruce–Vincent corrects for a change, but not for one this large (the value then depends on when
    // the run is stopped); only checked spectra during the run that show t+ steady can answer it
    if (std::abs(riChange) > 0.5) {
        if (!steadyShown)
            r.findings << make(Finding::Stop,
                               QStringLiteral("The interface resistance changed by %1 % during the polarisation: the cell is "
                                              "not the same at the end, so the value depends on when the run was stopped%2.")
                                   .arg(riChange * 100, 0, 'f', 0)
                                   .arg(in.during.isEmpty() ? QString()
                                                            : QStringLiteral(" (the spectra during the run do not show t₊ steady)")),
                               QStringLiteral("Condition the cell first (rest, or a few small plating/stripping cycles) until "
                                              "its spectrum stops changing, then polarise with spectra taken during the run."));
        else
            r.findings << make(Finding::Warning,
                               QStringLiteral("The interface resistance changed by %1 % during the polarisation (a growing "
                                              "film); the spectra during the run show t₊ steady.").arg(riChange * 100, 0, 'f', 0),
                               QStringLiteral("Rest the cell until its spectrum is stable before polarising."));
    }
    r.findings << make(Finding::Note,
                       QStringLiteral("The Bruce–Vincent value assumes an ideal (dilute) electrolyte. For liquid electrolytes "
                                      "near 1 M it is a 'current fraction', comparable only with values measured the same way."));
    r.values << Quantity{QStringLiteral("Transference number t₊"), QString(), t, tErr};
    r.values << Quantity{QStringLiteral("Polarisation voltage ΔV"), QStringLiteral("mV"), d.dV * 1e3, 0};
    r.values << Quantity{QStringLiteral("Initial current I₀"), QStringLiteral("µA"), d.i0 * 1e6, 0};
    r.values << Quantity{QStringLiteral("Steady current Iₛₛ"), QStringLiteral("µA"), d.iss * 1e6, 0};
    r.values << Quantity{QStringLiteral("Interface resistance Rᵢ, before"), QStringLiteral("Ω"), d.ri0, ri0Err};
    r.values << Quantity{QStringLiteral("Interface resistance Rᵢ, after"), QStringLiteral("Ω"), d.riss, rissErr};
    r.values << Quantity{QStringLiteral("Electrolyte resistance, before"), QStringLiteral("Ω"), d.rb0, rb0Err};
    r.values << Quantity{QStringLiteral("Electrolyte resistance, after"), QStringLiteral("Ω"), d.rbss, rbssErr};
    if (detail) *detail = d;
    return r;
}

// ------------------------------------------------------------------ stability window

Result stabilityWindow(const WindowInput &in, WindowDetail *detail) {
    Result r;
    WindowDetail wd;
    const Curve &c = in.sweep;
    r.findings << checkCurve(c);
    const double area = in.areaCm2 > 0 ? in.areaCm2 : c.meta.areaCm2;
    if (!(area > 0)) {
        r.findings << make(Finding::Stop, QStringLiteral("Enter the working electrode's area."),
                           QStringLiteral("The breakdown is judged by current density."));
        return r;
    }
    const int n = int(c.i.size());
    double rate = c.scanRate;
    if (!std::isfinite(rate) && n > 2) {   // from the data
        QVector<double> rs;
        for (int k = 1; k < n; ++k)
            if (c.t[k] > c.t[k - 1] && std::isfinite(c.v[k])) rs << std::abs((c.v[k] - c.v[k - 1]) / (c.t[k] - c.t[k - 1]));
        if (!rs.isEmpty()) {
            std::nth_element(rs.begin(), rs.begin() + rs.size() / 2, rs.end());
            rate = rs[rs.size() / 2];
        }
    }
    if (rate > 0.0011)
        r.findings << make(Finding::Warning,
                           QStringLiteral("Scan rate %1 mV/s: fast scans push the apparent limit to higher voltages.").arg(rate * 1e3, 0, 'g', 3),
                           QStringLiteral("Use 0.1–1 mV/s for a stability window, and state the scan rate with the result."));
    if (n < 10) {
        r.findings << make(Finding::Stop, QStringLiteral("Too few points."));
        return r;
    }
    for (int k = 0; k < n; ++k)
        if (!std::isfinite(c.v[k]) || !std::isfinite(c.i[k])) {
            r.findings << make(Finding::Stop, QStringLiteral("The file has points without a potential or current."));
            return r;
        }
    // the first sweep: from the start to where the potential turns back (a CV) or the end
    double vmin = c.v[0], vmax = c.v[0];
    for (double v : c.v) vmin = std::min(vmin, v), vmax = std::max(vmax, v);
    if (vmax - vmin < 0.1) {
        r.findings << make(Finding::Stop, QStringLiteral("The potential hardly changes (%1 mV): this is not a sweep.").arg((vmax - vmin) * 1e3, 0, 'f', 0),
                           QStringLiteral("Open a linear sweep voltammetry file."));
        return r;
    }
    int k0 = 1;
    while (k0 < n && std::abs(c.v[k0] - c.v[0]) < 0.02) ++k0;   // the direction from the first 20 mV
    const bool anodic = k0 < n && c.v[k0] > c.v[0];
    int end = n;
    double ext = c.v[0];
    for (int k = 1; k < n; ++k) {
        if (anodic ? c.v[k] > ext : c.v[k] < ext) ext = c.v[k];
        if (std::abs(c.v[k] - ext) > 0.05) {   // turned back by more than 50 mV
            end = k;
            break;
        }
    }
    if (end < n)
        r.findings << make(Finding::Note, QStringLiteral("The potential turns back at %1 V: only the first sweep is used.").arg(ext, 0, 'f', 2));
    double limit = kNaN;
    for (int k = 0; k + 2 < end; ++k) {
        bool above = true;
        for (int j = k; j < k + 3; ++j) {
            const double jd = (anodic ? c.i[j] : -c.i[j]) / area;
            if (!(jd > in.thresholdAcm2) || c.overloadedAt(j)) above = false;
        }
        if (above) {
            limit = c.v[k];
            break;
        }
    }
    bool reached = std::isfinite(limit);
    if (!reached) {
        limit = ext;
        const QString sign = anodic ? QStringLiteral("≥") : QStringLiteral("≤");
        r.findings << make(Finding::Note,
                           QStringLiteral("The current stayed below the threshold up to the end of the sweep: stable to at "
                                          "least %1 V.").arg(limit, 0, 'f', 2),
                           QStringLiteral("Report it as \"%1 %2 V\".").arg(sign).arg(limit, 0, 'f', 2));
    }
    if (reached && std::abs(limit - c.v.first()) < 0.05)
        r.findings << make(Finding::Stop, QStringLiteral("The current exceeds the threshold right from the start."),
                           QStringLiteral("Start the sweep at the open-circuit potential; check for a short circuit."));
    r.findings << make(Finding::Note,
                       QStringLiteral("Breakdown taken where the current density first exceeds %1 mA/cm² for three points; "
                                      "potentials are as measured (vs. %2/%2⁺ in a %2|separator|steel cell).")
                           .arg(in.thresholdAcm2 * 1e3, 0, 'g', 3)
                           .arg(in.metal == QLatin1String("Li") ? QStringLiteral("Li") : QStringLiteral("Na")));
    // the tangent method (independent of the threshold): the baseline before the rise and the steepest tangent after the
    // threshold, crossing at the onset; x runs in the sweep's direction
    wd.anodic = anodic;
    wd.end = end;
    wd.limit = reached ? limit : kNaN;
    int kLim = -1;
    for (int k = 0; reached && k < end; ++k)
        if (c.v[k] == limit) {
            kLim = k;
            break;
        }
    if (kLim > 5 && end - kLim >= 6) {
        auto x = [&](int k) { return anodic ? c.v[k] : -c.v[k]; };
        auto j = [&](int k) { return (anodic ? c.i[k] : -c.i[k]) / area; };
        const int w = std::max(5, (end - kLim) / 10);
        Line best;
        int bestK = -1;
        for (int k = kLim; k + w <= end; ++k) {
            QVector<double> tx, ty;
            bool over = false;
            for (int q = k; q < k + w; ++q) {
                over |= c.overloadedAt(q);
                tx << x(q), ty << j(q);
            }
            if (over) continue;
            const Line l = fitLine(tx, ty);
            if (std::isfinite(l.slope) && (bestK < 0 || l.slope > best.slope)) best = l, bestK = k;
        }
        // the baseline: the flattest stretch (same width) before the tangent, the last one if several are as flat
        Line base;
        int baseK = -1;
        for (int k = 0; bestK >= 0 && k + w <= bestK; k += std::max(1, w / 2)) {
            QVector<double> bx, by;
            for (int q = k; q < k + w; ++q)
                if (!c.overloadedAt(q)) bx << x(q), by << j(q);
            const Line l = fitLine(bx, by);
            if (std::isfinite(l.slope) && (baseK < 0 || std::abs(l.slope) <= std::abs(base.slope))) base = l, baseK = k;
        }
        if (baseK >= 0 && bestK >= 0 && best.slope > 3 * std::max(base.slope, 0.0) && best.slope > 0) {
            const double xs = (base.intercept - best.intercept) / (best.slope - base.slope);
            if (xs >= x(0) && xs <= x(bestK + w - 1)) {
                const double sgn = anodic ? 1 : -1;
                wd.onset = sgn * xs;
                // as j(E) in the measured direction (for plotting against E)
                wd.baseB = base.slope * sgn;
                wd.baseA = base.intercept;
                wd.tanB = best.slope * sgn;
                wd.tanA = best.intercept;
                wd.base0 = c.v[baseK];
                wd.base1 = wd.onset;
                wd.tan0 = wd.onset;
                wd.tan1 = c.v[bestK + w - 1];
            }
        }
        if (!std::isfinite(wd.onset))
            r.findings << make(Finding::Note, QStringLiteral("No clear rise for the tangent method: only the threshold value is given."));
        // a peak after the threshold: the current falls back by half
        double runMax = 0;
        int kMax = -1;
        for (int k = kLim; k < end; ++k) {
            if (c.overloadedAt(k)) continue;
            if (j(k) > runMax) runMax = j(k), kMax = k;
            if (kMax >= 0 && runMax > 2 * in.thresholdAcm2 && j(k) < 0.5 * runMax) {
                wd.peak = c.v[kMax];
                break;
            }
        }
        // ... or levels off well above the threshold (within 20 % over 0.3 V) before rising to twice that (a plateau)
        bool plateau = false;
        for (int k = kLim; !std::isfinite(wd.peak) && k < end; ++k) {
            if (!(j(k) > 10 * in.thresholdAcm2)) continue;
            double lo = j(k), hi = j(k);
            int q = k;
            while (q + 1 < end && std::abs(c.v[q + 1] - c.v[k]) < 0.3) {
                ++q;
                lo = std::min(lo, j(q)), hi = std::max(hi, j(q));
            }
            double later = 0;   // and rises well above it afterwards
            for (int u = q + 1; u < end; ++u) later = std::max(later, j(u));
            if (q + 1 < end && std::abs(c.v[q] - c.v[k]) >= 0.29 && hi <= 1.2 * lo && lo > 10 * in.thresholdAcm2 && later > 2 * hi) {
                wd.peak = c.v[k];
                plateau = true;
            }
        }
        if (std::isfinite(wd.peak))
            r.findings << make(Finding::Warning,
                               QStringLiteral("The current %1 at %2 V: an electrode reaction (e.g. an active cathode material or a "
                                              "passivating film), not continuous decomposition of the electrolyte.")
                                   .arg(plateau ? QStringLiteral("levels off (a plateau)") : QStringLiteral("passes a peak and falls again"))
                                   .arg(wd.peak, 0, 'f', 2),
                               QStringLiteral("Measure the stability window on an inert working electrode (stainless steel, "
                                              "platinum, aluminium), not on a cathode."));
    }
    if (detail) *detail = wd;
    const QString name = reached ? (anodic ? QStringLiteral("Oxidation limit") : QStringLiteral("Reduction limit"))
                                 : (anodic ? QStringLiteral("Stable up to at least") : QStringLiteral("Stable down to at least"));
    r.values << Quantity{name, QStringLiteral("V"), limit, 0};
    if (std::isfinite(wd.onset)) r.values << Quantity{QStringLiteral("Onset (tangent method)"), QStringLiteral("V"), wd.onset, 0};
    if (std::isfinite(rate)) r.values << Quantity{QStringLiteral("Scan rate"), QStringLiteral("mV/s"), rate * 1e3, 0};
    return r;
}

// ------------------------------------------------------------------ instrument checks

Result resistorCheckDc(const Curve &c, double R, double tol, QVector<RangeCheck> *ranges) {
    Result r;
    r.findings << checkCurve(c);
    if (!(R > 0)) {
        r.findings << make(Finding::Stop, QStringLiteral("Enter the resistor's value, as measured with a multimeter."));
        return r;
    }
    if (!(tol > 0)) tol = 0.01;
    QVector<double> v, i;
    QHash<int, QPair<QVector<double>, QVector<double>>> by;
    for (int k = 0; k < c.i.size(); ++k) {
        if (!std::isfinite(c.v.value(k, kNaN))) continue;
        v << c.v[k];
        i << c.i[k];
        const int g = k < c.range.size() ? c.range[k] : -1;
        by[g].first << c.v[k];
        by[g].second << c.i[k];
    }
    const Line all = fitLine(v, i);
    const double rMeas = 1 / all.slope;
    QList<int> keys = by.keys();
    std::sort(keys.begin(), keys.end());
    QVector<RangeCheck> rc;
    for (int g : keys) {
        RangeCheck x;
        x.range = g;
        x.points = int(by[g].first.size());
        if (x.points < 5) continue;
        const Line l = fitLine(by[g].first, by[g].second);
        double vmax = 0, lo = INFINITY, hi = -INFINITY;
        for (double vv : by[g].first) vmax = std::max(vmax, std::abs(vv)), lo = std::min(lo, vv), hi = std::max(hi, vv);
        if (hi - lo > 0.2 * vmax && l.slope > 0) {
            x.r = 1 / l.slope;   // a wide span on this range: the slope, free of any offset
        } else {
            // a narrow span: point by point, with the overall offset taken off the current
            double sum = 0;
            int m = 0;
            for (int k = 0; k < x.points; ++k) {
                const double vv = by[g].first[k], ii = by[g].second[k] - (std::isfinite(all.intercept) ? all.intercept : 0);
                if (std::abs(vv) > 0.1 * vmax && std::abs(ii) > 0) {
                    sum += vv / ii;
                    ++m;
                }
            }
            x.r = m > 0 ? sum / m : kNaN;
        }
        x.deviation = x.r / R - 1;
        x.pass = std::abs(x.deviation) <= tol;
        rc << x;
        if (!x.pass && R > 0)
            r.findings << make(Finding::Warning,
                               QStringLiteral("Current range %1: the resistor reads %2 Ω, %3 % from its value.")
                                   .arg(g).arg(x.r, 0, 'g', 5).arg(x.deviation * 100, 0, 'f', 2),
                               QStringLiteral("If this range is off on every resistor, the instrument needs calibration or service."));
    }
    if (ranges) *ranges = rc;
    if (R > 0 && std::isfinite(rMeas)) {
        const double dev = rMeas / R - 1;
        // far off (more than ten times the tolerance and 10 %): not the resistor entered, or not connected as one
        if (std::abs(dev) > std::max(10 * tol, 0.1))
            r.findings << make(Finding::Stop,
                               QStringLiteral("The measurement does not match a %1 Ω resistor (%2 Ω measured).").arg(R, 0, 'g', 5).arg(rMeas, 0, 'g', 5),
                               QStringLiteral("Check the value entered, that the file is the resistor's, and the leads; then measure again."));
        r.findings << make(std::abs(dev) <= tol ? Finding::Note : Finding::Warning,
                           QStringLiteral("Overall: %1 Ω measured, %2 % from %3 Ω (tolerance %4 %).")
                               .arg(rMeas, 0, 'g', 5).arg(dev * 100, 0, 'f', 2).arg(R, 0, 'g', 5).arg(tol * 100, 0, 'g', 2));
        if (std::abs(all.intercept) * R > 0.002)
            r.findings << make(Finding::Note,
                               QStringLiteral("The line misses zero by %1 mV (offset).").arg(-all.intercept * rMeas * 1e3, 0, 'f', 1));
    }
    r.values << Quantity{QStringLiteral("Measured resistance"), QStringLiteral("Ω"), rMeas, 0};
    r.values << Quantity{QStringLiteral("Deviation from the resistor's nominal value"), QStringLiteral("%"), (rMeas / R - 1) * 100, 0};
    return r;
}

Result resistorCheckAc(const EisData &e, double R, double tol) {
    Result r;
    if (!(R > 0)) {   // nothing to compare with: no verdict on the spectrum yet
        r.findings << make(Finding::Stop, QStringLiteral("Enter the resistor's value, as measured with a multimeter."));
        return r;
    }
    if (!(tol > 0)) tol = 0.01;
    const Spectrum &s = e.s;
    QVector<int> idx(s.freq.size());
    for (int k = 0; k < idx.size(); ++k) idx[k] = k;
    std::sort(idx.begin(), idx.end(), [&s](int a, int b) { return s.freq[a] < s.freq[b]; });
    double fGood = kNaN;   // the highest frequency up to which every point is within tolerance and 1°
    double worstLow = 0;
    for (int k : idx) {
        const double dev = std::abs(s.z[k]) / R - 1, ph = phaseDeg(s.z[k]);
        if (std::abs(dev) <= tol && std::abs(ph) <= 1) {
            fGood = s.freq[k];
        } else {
            worstLow = dev;
            break;
        }
    }
    Q_UNUSED(worstLow);
    if (!std::isfinite(fGood))
        r.findings << make(Finding::Warning,
                           QStringLiteral("Even at the lowest frequency |Z| is off the resistor's value by more than %1 % or the "
                                          "phase by more than 1°.").arg(tol * 100, 0, 'g', 2),
                           QStringLiteral("Check the connections; if it persists, the instrument needs service."));
    else
        r.findings << make(Finding::Note,
                           QStringLiteral("|Z| within %1 % and phase within 1° up to %2 Hz at %3 Ω.")
                               .arg(tol * 100, 0, 'g', 2).arg(fGood, 0, 'g', 3).arg(R, 0, 'g', 3),
                           QStringLiteral("Above that, the cables and the instrument's bandwidth matter at this impedance."));
    if (e.fraOverloads > 0)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The instrument overloaded on a plain resistor (%1 of %2 cycles).").arg(e.fraOverloads).arg(e.fraPoints),
                           QStringLiteral("A resistor should never overload at a sensible amplitude: if the settings are "
                                          "right, the instrument needs service."));
    r.values << Quantity{QStringLiteral("Accurate up to"), QStringLiteral("Hz"), fGood, 0};
    return r;
}

Result dummyCellCheckAc(const EisData &e, double r0, double r1, double c1, double tolR, double tolC) {
    Result r;
    if (!(r0 > 0 && r1 > 0 && c1 > 0)) {
        r.findings << make(Finding::Stop, QStringLiteral("Enter the dummy cell's R0, R1 and C1."));
        return r;
    }
    if (e.s.freq.size() < 5) {
        r.findings << make(Finding::Stop, QStringLiteral("The spectrum has too few points for the dummy cell check."));
        return r;
    }
    const Circuit c(QStringLiteral("R0-p(R1,C1)"));
    QVector<Parameter> start = c.parameters();
    for (Parameter &p : start) p.value = p.name == QLatin1String("R0") ? r0 : p.name == QLatin1String("R1") ? r1 : c1;
    const FitResult f = fit(c, e.s, start);
    if (!f.ok) {
        r.findings << make(Finding::Warning, QStringLiteral("R0 + R1‖C1 could not be fitted to the spectrum (%1).").arg(f.message),
                           QStringLiteral("Check the connections and that the dummy cell position matches the values entered."));
        return r;
    }
    bool pass = f.meanError <= 0.01;
    QStringList bad;
    for (const Parameter &p : f.params) {
        const double nom = p.name == QLatin1String("R0") ? r0 : p.name == QLatin1String("R1") ? r1 : c1;
        const double tol = p.name.startsWith(QLatin1Char('C')) ? tolC : tolR, dev = p.value / nom - 1;
        r.values << Quantity{p.name, p.unit, p.value, p.error};
        if (std::abs(dev) > tol) pass = false, bad << QStringLiteral("%1 %2 % off").arg(p.name).arg(dev * 100, 0, 'f', 1);
    }
    const double apex = 1 / (2 * M_PI * f.params[1].value * f.params[2].value);
    r.values << Quantity{QStringLiteral("Arc top frequency"), QStringLiteral("Hz"), apex, 0}
             << Quantity{QStringLiteral("Mean deviation of the fit from the data"), QStringLiteral("%"), f.meanError * 100, 0};
    if (pass)
        r.findings << make(Finding::Note,
                           QStringLiteral("Pass: R0, R1 within %1 %, C1 within %2 % of the dummy cell's values; the fit is within %3 % "
                                          "of the spectrum.").arg(tolR * 100, 0, 'g', 2).arg(tolC * 100, 0, 'g', 2).arg(f.meanError * 100, 0, 'f', 2));
    else
        r.findings << make(Finding::Warning,
                           QStringLiteral("Fail: %1.").arg(bad.isEmpty() ? QStringLiteral("the fit misses the spectrum by %1 %").arg(f.meanError * 100, 0, 'f', 1)
                                                                     : bad.join(QStringLiteral(", "))),
                           QStringLiteral("Check the leads (green and blue to one side, white and red to the other) and the dummy "
                                          "cell position; if it persists, run Instrument ▸ Calibrate current ranges or have the "
                                          "instrument serviced."));
    if (e.fraOverloads > 0)
        r.findings << make(Finding::Warning, QStringLiteral("The instrument overloaded on the dummy cell (%1 of %2 cycles).").arg(e.fraOverloads).arg(e.fraPoints));
    return r;
}

}  // namespace echem
