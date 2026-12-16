#include "core/methods.h"

#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <algorithm>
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

Intercept readIntercept(const Spectrum &s) {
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

Findings checkBlockingCell(const EisData &e, const Intercept &x) {
    Findings out;
    const Spectrum &s = e.s;
    if (s.isEmpty()) return out;
    if (!(x.r > 0)) {
        out << make(Finding::Stop, QStringLiteral("No positive resistance can be read from the spectrum."));
        return out;
    }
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
                        QStringLiteral("Fit R0-p(R1,Q1)-Q2 or R0-Q1 to cross-check, or measure to a higher frequency."));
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
    if (std::isfinite(x.f) && x.r > 0.1 / (2 * kPi * x.f * kStrayCapacitance))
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

// ------------------------------------------------------------------ KCl

double kclConductivity(double sigma25, double t) {
    if (!(t >= 0 && t <= 40) || !(sigma25 > 0)) return kNaN;
    // ASTM D1125 / Jones & Bradshaw (1933): mS/cm at 0, 18, 25 °C for 0.01, 0.1 and 1 demal KCl
    struct Std { double s0, s18, s25; };
    static const Std tab[3] = {{0.77364, 1.22052, 1.40877}, {7.1379, 11.1667, 12.8560}, {65.144, 97.838, 111.342}};
    const double ms = sigma25 * 1e3;
    const Std &k = ms < 4 ? tab[0] : (ms < 40 ? tab[1] : tab[2]);
    // quadratic through the three points, as a ratio to 25 °C
    const double x0 = 0, x1 = 18, x2 = 25;
    const double l0 = (t - x1) * (t - x2) / ((x0 - x1) * (x0 - x2)), l1 = (t - x0) * (t - x2) / ((x1 - x0) * (x1 - x2)),
                 l2 = (t - x0) * (t - x1) / ((x2 - x0) * (x2 - x1));
    const double ratio = (k.s0 * l0 + k.s18 * l1 + k.s25 * l2) / k.s25;
    return sigma25 * ratio;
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
        r.findings << make(Finding::Stop, QStringLiteral("Enter the temperature of the standard (0–40 °C)."),
                           QStringLiteral("Measure it with a thermometer next to the cell; conductivity changes by about 2 % per °C."));
    const double k = sig * x.r;
    r.values << Quantity{QStringLiteral("Cell constant"), QStringLiteral("cm⁻¹"), k, 0};
    r.values << Quantity{QStringLiteral("Resistance"), QStringLiteral("Ω"), x.r, 0};
    r.values << Quantity{QStringLiteral("Standard at this temperature"), QStringLiteral("mS/cm"), sig * 1e3, 0};
    return r;
}

// ------------------------------------------------------------------ conductivity

Result conductivity(const EisData &e, double L, double A, double K) {
    Result r;
    r.findings << checkSpectrum(e, linKK(e.s));
    const Intercept x = readIntercept(e.s);
    r.findings << checkBlockingCell(e, x);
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
    r.values << Quantity{QStringLiteral("Conductivity"), QStringLiteral("mS/cm"), sigma * 1e3, 0};
    r.values << Quantity{QStringLiteral("Resistance"), QStringLiteral("Ω"), x.r, 0};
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
        Findings f = checkSpectrum(m.data, linKK(m.data.s));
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
            r.findings << make(Finding::Warning, QStringLiteral("The line through the stacks has a negative intercept (%1 Ω).").arg(l.intercept, 0, 'g', 3),
                               QStringLiteral("The thinner stacks may be compressed or shorted; check them."));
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
                           QStringLiteral("MacMullin number %1: unusually high (commercial separators lie between about 4 and 20).")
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
// R0 = electrolyte; the interface = the other plain resistances (not diffusion elements)
void splitResistances(const FitResult &f, double *rb, double *ri, double *riErr) {
    *rb = kNaN;
    *ri = 0;
    double var = 0;
    for (int k = 0; k < f.params.size(); ++k) {
        const Parameter &p = f.params[k];
        if (p.unit != QStringLiteral("Ω") || p.name.contains('_')) continue;
        if (k == 0) {
            *rb = p.value;
        } else {
            *ri += p.value;
            var += p.error * p.error;
        }
    }
    *riErr = std::sqrt(var);
}

FitResult fitArc(const Circuit &c, const EisData &e, double *fmin, double *fmax) {
    if (!firstArc(e.s, fmin, fmax)) {
        *fmin = 0;
        *fmax = 0;
    }
    QVector<Parameter> start = c.parameters();
    const QVector<double> g = initialGuess(c, e.s);
    for (int k = 0; k < start.size(); ++k) start[k].value = g[k];
    return fit(c, e.s, start, *fmin, *fmax);
}

double tPlus(double dV, double i0, double iss, double r0, double rss) { return bruceVincent(dV, i0, iss, r0, rss); }
}  // namespace

Result bruceVincent(const BruceVincentInput &in, BruceVincentDetail *detail) {
    Result r;
    BruceVincentDetail d;
    if (!in.symmetricMetalCell)
        r.findings << make(Finding::Stop,
                           QStringLiteral("Bruce–Vincent needs a symmetric cell with lithium (or sodium) metal on both sides."),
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
    addPrefixed(&r.findings, checkSpectrum(in.before, linKK(in.before.s)), QStringLiteral("Before"));
    addPrefixed(&r.findings, checkSpectrum(in.after, linKK(in.after.s)), QStringLiteral("After"));
    for (const EisData *e : {&in.before, &in.after}) {
        if (e->s.isEmpty()) continue;
        const int lowest = int(std::min_element(e->s.freq.begin(), e->s.freq.end()) - e->s.freq.begin());
        if (phaseDeg(e->s.z[lowest]) < -70) {
            r.findings << make(Finding::Stop,
                               QStringLiteral("%1: the spectrum ends in a near-vertical line, as with blocking (steel) "
                                              "electrodes, not lithium.").arg(e == &in.before ? "Before" : "After"),
                               QStringLiteral("Use the Li|electrolyte|Li cell's spectra."));
            break;
        }
    }
    d.fitBefore = fitArc(c, in.before, &d.fminBefore, &d.fmaxBefore);
    d.fitAfter = fitArc(c, in.after, &d.fminAfter, &d.fmaxAfter);
    if (d.fmaxBefore == 0 || d.fmaxAfter == 0)
        r.findings << make(Finding::Stop, QStringLiteral("No interface arc found in %1.").arg(d.fmaxBefore == 0 ? "the spectrum before" : "the spectrum after"),
                           QStringLiteral("The interfacial resistance is read from the arc; measure to higher frequency "
                                          "if the arc is cut off."));
    addPrefixed(&r.findings, checkFit(c, d.fitBefore), QStringLiteral("Fit before"));
    addPrefixed(&r.findings, checkFit(c, d.fitAfter), QStringLiteral("Fit after"));
    double ri0Err = 0, rissErr = 0;
    splitResistances(d.fitBefore, &d.rb0, &d.ri0, &ri0Err);
    splitResistances(d.fitAfter, &d.rbss, &d.riss, &rissErr);
    if (!(d.ri0 > 0) || !(d.riss > 0))
        r.findings << make(Finding::Stop, QStringLiteral("The circuit has no interface resistance (an R besides R0)."),
                           QStringLiteral("Use a circuit such as R0-p(R1,Q1)."));

    // polarisation
    const Curve &ca = in.polarisation;
    addPrefixed(&r.findings, checkCurve(ca), QStringLiteral("Polarisation"));
    const int n = int(ca.i.size());
    d.dV = in.dV;
    if (!std::isfinite(d.dV) && n > 0) {
        double s = 0;
        int m = 0;
        for (double v : ca.v)
            if (std::isfinite(v)) s += v, ++m;
        if (m) d.dV = std::abs(s / m);
    }
    d.dV = std::abs(d.dV);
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
    if (n < 10) {
        r.findings << make(Finding::Stop, QStringLiteral("The polarisation curve has too few points."));
    } else {
        // steady state: the last 5 % averaged; drift over the last 10 % of the time
        const int tail = std::max(3, n / 20);
        double s = 0;
        for (int k = n - tail; k < n; ++k) s += std::abs(ca.i[k]);
        d.iss = s / tail;
        // how far the current still is from its steady state: fit I = a + b exp(-t/tau) to the second half of the
        // run (tau on a log grid, a and b by least squares) and compare the remaining decay with a
        const double t0 = ca.t.first(), t1 = ca.t.last(), from = t0 + 0.5 * (t1 - t0);
        QVector<double> tt, ii;
        for (int k = 0; k < n; ++k)
            if (ca.t[k] >= from) tt << ca.t[k], ii << std::abs(ca.i[k]);
        double bestSse = 1e300, aBest = d.iss, remaining = 0;
        const double run = t1 - t0;
        for (int g = 0; g <= 80 && tt.size() >= 4; ++g) {
            const double tau = run / 100 * std::pow(1000.0, g / 80.0);   // run/100 .. 10 run
            QVector<double> e;
            for (double x : tt) e << std::exp(-(x - from) / tau);
            const Line l = fitLine(e, ii);   // I = intercept + slope * e
            if (!std::isfinite(l.slope)) continue;
            double sse = 0;
            for (int k = 0; k < tt.size(); ++k) sse += std::pow(ii[k] - l.intercept - l.slope * e[k], 2);
            if (sse < bestSse) {
                bestSse = sse;
                aBest = l.intercept;
                remaining = l.slope * e.last();
            }
        }
        const double drift = aBest > 0 ? std::abs(remaining) / aBest : 1;
        if (drift > 0.02)
            r.findings << make(Finding::Stop,
                               QStringLiteral("The current has not reached a steady state: it is still about %1 % away "
                                              "from where it is heading.").arg(std::min(drift, 9.99) * 100, 0, 'f', 0),
                               QStringLiteral("Polarise longer (often several hours) until the current is flat."));
        else if (drift > 0.005)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The current is still about %1 % from its steady value.").arg(drift * 100, 0, 'f', 1),
                               QStringLiteral("A longer polarisation would make the steady current more certain."));
        bool signFlip = false;
        for (int k = 1; k < n; ++k)
            if (ca.i[k] * ca.i[0] < 0) signFlip = true;
        if (signFlip)
            r.findings << make(Finding::Warning, QStringLiteral("The current changes sign during the polarisation."),
                               QStringLiteral("Check the connections; a steady current at a constant voltage keeps its sign."));
        // the measured initial current: the first point after the step
        d.i0measured = std::abs(ca.i[0]);
    }
    const double i0calc = d.dV / (d.rb0 + d.ri0);
    d.i0 = in.useMeasuredI0 ? d.i0measured : i0calc;
    if (std::isfinite(i0calc) && std::isfinite(d.i0measured) && i0calc > 0) {
        const double ratio = d.i0measured / i0calc;
        if (ratio > 2 || ratio < 0.5)
            r.findings << make(Finding::Stop,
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
    if (d.ri0 > 0 && d.riss > 0 && std::abs(d.riss / d.ri0 - 1) > 0.3)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The interfacial resistance changed by %1 % during the polarisation (a growing "
                                          "surface film).").arg((d.riss / d.ri0 - 1) * 100, 0, 'f', 0),
                           QStringLiteral("Let the cell rest until its spectrum is stable before polarising."));
    if (d.rb0 > 0 && d.rbss > 0 && std::abs(d.rbss / d.rb0 - 1) > 0.1)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The electrolyte resistance changed by %1 % between the two spectra.")
                               .arg((d.rbss / d.rb0 - 1) * 100, 0, 'f', 0),
                           QStringLiteral("Temperature change or loss of electrolyte; check the cell."));
    if (d.rb0 > 0 && d.ri0 > 10 * d.rb0)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The interface resistance is %1 times the electrolyte's: the result depends mostly "
                                          "on the interface and is uncertain (Bergstrom et al.).").arg(d.ri0 / d.rb0, 0, 'f', 0),
                           QStringLiteral("Report it as indicative; a thinner interface film (fresh lithium, resting) helps."));

    const double t = tPlus(d.dV, d.i0, d.iss, d.ri0, d.riss);
    double tErr = 0;
    if (std::isfinite(t)) {   // propagate the fit uncertainties of the two interface resistances
        const double h0 = std::max(ri0Err, 1e-12), hs = std::max(rissErr, 1e-12);
        const double d0 = (tPlus(d.dV, d.i0, d.iss, d.ri0 + h0, d.riss) - t) / h0 * ri0Err;
        const double ds = (tPlus(d.dV, d.i0, d.iss, d.ri0, d.riss + hs) - t) / hs * rissErr;
        tErr = std::sqrt(d0 * d0 + ds * ds);
    }
    if (std::isfinite(d.dV) && (d.dV - d.i0 * d.ri0 <= 0 || d.dV - d.iss * d.riss <= 0))
        r.findings << make(Finding::Stop,
                           QStringLiteral("ΔV is smaller than the voltage across the interface (I·Ri): the inputs are inconsistent."),
                           QStringLiteral("Check ΔV and that the spectra belong to this cell."));
    else if (std::isfinite(t) && (t <= 0 || t >= 1))
        r.findings << make(Finding::Stop, QStringLiteral("t+ = %1 lies outside 0–1.").arg(t, 0, 'f', 2),
                           QStringLiteral("Check the inputs; this cannot be reported."));
    r.findings << make(Finding::Note,
                       QStringLiteral("The Bruce–Vincent value assumes an ideal (dilute) electrolyte. For liquid electrolytes "
                                      "near 1 M it is a 'current fraction', comparable only with values measured the same way."));
    r.values << Quantity{QStringLiteral("Transference number t+"), QString(), t, tErr};
    r.values << Quantity{QStringLiteral("ΔV"), QStringLiteral("mV"), d.dV * 1e3, 0};
    r.values << Quantity{QStringLiteral("I0"), QStringLiteral("µA"), d.i0 * 1e6, 0};
    r.values << Quantity{QStringLiteral("Iss"), QStringLiteral("µA"), d.iss * 1e6, 0};
    r.values << Quantity{QStringLiteral("R interface before"), QStringLiteral("Ω"), d.ri0, ri0Err};
    r.values << Quantity{QStringLiteral("R interface after"), QStringLiteral("Ω"), d.riss, rissErr};
    r.values << Quantity{QStringLiteral("R electrolyte before"), QStringLiteral("Ω"), d.rb0, 0};
    r.values << Quantity{QStringLiteral("R electrolyte after"), QStringLiteral("Ω"), d.rbss, 0};
    if (detail) *detail = d;
    return r;
}

// ------------------------------------------------------------------ stability window

Result stabilityWindow(const WindowInput &in) {
    Result r;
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
    const bool anodic = c.v.last() > c.v.first();
    double limit = kNaN;
    for (int k = 0; k + 3 < n; ++k) {
        bool above = true;
        for (int j = k; j < k + 3; ++j) {
            const double jd = (anodic ? c.i[j] : -c.i[j]) / area;
            if (!(jd > in.thresholdAcm2)) above = false;
        }
        if (above) {
            limit = c.v[k];
            break;
        }
    }
    bool reached = std::isfinite(limit);
    if (!reached) {
        limit = c.v.last();
        r.findings << make(Finding::Note,
                           QStringLiteral("The current stayed below the threshold up to the end of the sweep: stable to at "
                                          "least %1 V.").arg(limit, 0, 'f', 2),
                           QStringLiteral("Report it as \"≥ %1 V\".").arg(limit, 0, 'f', 2));
    }
    if (reached && std::abs(limit - c.v.first()) < 0.05)
        r.findings << make(Finding::Stop, QStringLiteral("The current exceeds the threshold right from the start."),
                           QStringLiteral("Start the sweep at the open-circuit potential; check for a short circuit."));
    r.findings << make(Finding::Note,
                       QStringLiteral("Breakdown taken where the current density first exceeds %1 mA/cm² for three points; "
                                      "potentials are as measured (vs. Li/Li⁺ in a Li|separator|steel cell).")
                           .arg(in.thresholdAcm2 * 1e3, 0, 'g', 3));
    r.values << Quantity{anodic ? QStringLiteral("Oxidation limit") : QStringLiteral("Reduction limit"), QStringLiteral("V"), limit, 0};
    r.values << Quantity{QStringLiteral("Scan rate"), QStringLiteral("mV/s"), rate * 1e3, 0};
    return r;
}

// ------------------------------------------------------------------ instrument checks

Result resistorCheckDc(const Curve &c, double R, double tol, QVector<RangeCheck> *ranges) {
    Result r;
    r.findings << checkCurve(c);
    if (!(R > 0)) r.findings << make(Finding::Stop, QStringLiteral("Enter the resistor's value, as measured with a multimeter."));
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
        // with a narrow voltage span on a range, compare point by point instead of by slope
        double vmax = 0;
        for (double vv : by[g].first) vmax = std::max(vmax, std::abs(vv));
        double sum = 0;
        int m = 0;
        for (int k = 0; k < x.points; ++k) {   // V/I of the points away from zero volts
            const double vv = by[g].first[k], ii = by[g].second[k];
            if (std::abs(vv) > 0.1 * vmax && std::abs(ii) > 0) {
                sum += vv / ii;
                ++m;
            }
        }
        x.r = m > 0 ? sum / m : 1 / l.slope;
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
        r.findings << make(std::abs(dev) <= tol ? Finding::Note : Finding::Warning,
                           QStringLiteral("Overall: %1 Ω measured, %2 % from %3 Ω (tolerance %4 %).")
                               .arg(rMeas, 0, 'g', 5).arg(dev * 100, 0, 'f', 2).arg(R, 0, 'g', 5).arg(tol * 100, 0, 'g', 2));
        if (std::abs(all.intercept) * R > 0.002)
            r.findings << make(Finding::Note,
                               QStringLiteral("The line misses zero by %1 mV (offset).").arg(-all.intercept * rMeas * 1e3, 0, 'f', 1));
    }
    r.values << Quantity{QStringLiteral("Measured resistance"), QStringLiteral("Ω"), rMeas, 0};
    r.values << Quantity{QStringLiteral("Deviation"), QStringLiteral("%"), (rMeas / R - 1) * 100, 0};
    return r;
}

Result resistorCheckAc(const EisData &e, double R, double tol) {
    Result r;
    if (!(R > 0)) r.findings << make(Finding::Stop, QStringLiteral("Enter the resistor's value, as measured with a multimeter."));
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

}  // namespace echem
