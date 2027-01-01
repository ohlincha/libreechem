#include "core/voltammetry.h"

#include "core/cv.h"
#include "core/dta.h"
#include "core/regress.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace echem {

using rg::kFaraday;
using rg::kGas;
using rg::kPi;

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }

Quantity scaled(const QString &name, double value, double error, const QString &base) {
    const double x = std::abs(value);
    struct P {
        double f;
        const char *pre;
    };
    static const P ps[] = {{1, ""}, {1e3, "m"}, {1e6, "µ"}, {1e9, "n"}, {1e12, "p"}};
    P use = ps[0];
    if (std::isfinite(x) && x > 0)
        for (const P &p : ps) {
            use = p;
            if (x * p.f >= 1) break;
        }
    return Quantity{name, QString::fromUtf8(use.pre) + base, value * use.f, error * use.f};
}
QString tagOf(const Curve &c) {
    const QString n = QFileInfo(c.meta.path).fileName();
    return c.part.isEmpty() ? n : QStringLiteral("%1 (%2)").arg(n, c.part);
}
double rateOf(const QVector<Curve> &cs, const QVector<double> &rates, int k) {
    return k < rates.size() && rates[k] > 0 ? rates[k] : scanRateOf(cs[k]);
}
}  // namespace

// ================================================================== double-layer capacitance

Result doubleLayerCapacitance(const CdlInput &in, CdlDetail *detail) {
    Result r;
    CdlDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        r.findings = joinRepeated(r.findings);
        return r;
    };
    if (in.curves.isEmpty()) {
        r.findings << make(Finding::Stop, QStringLiteral("Open voltammograms at three or more scan rates."));
        return done();
    }
    for (const Curve &curve : in.curves) r.findings << checkCurve(curve);
    if (blocks(r.findings)) return done();
    // the window from the first curve; the reading potential its middle unless set
    double lo = INFINITY, hi = -INFINITY;
    for (double v : in.curves.first().v)
        if (std::isfinite(v)) lo = std::min(lo, v), hi = std::max(hi, v);
    d.eLo = lo, d.eHi = hi;
    d.eMid = std::isfinite(in.eMid) ? in.eMid : 0.5 * (lo + hi);
    if (!(hi - lo > 0)) {
        r.findings << make(Finding::Stop, QStringLiteral("The potential does not change: these are not voltammograms."));
        return done();
    }
    if (d.eMid <= lo || d.eMid >= hi) {
        r.findings << make(Finding::Stop, QStringLiteral("The reading potential %1 V lies outside the window %2 to %3 V.")
                                              .arg(d.eMid, 0, 'f', 3).arg(lo, 0, 'f', 3).arg(hi, 0, 'f', 3),
                           QStringLiteral("Leave the potential empty (the middle of the window) or enter one inside it."));
        return done();
    }
    if (hi - lo < 0.05)
        r.findings << make(Finding::Warning, QStringLiteral("The window is %1 mV wide: the charging current needs most of it to "
                                                            "settle at fast rates.").arg((hi - lo) * 1e3, 0, 'f', 0),
                           QStringLiteral("Use a window of 100–200 mV without reactions (e.g. ±50–100 mV about the open circuit)."));
    int turned = 0;
    for (int k = 0; k < in.curves.size(); ++k) {
        const bool neg = oxidationNegative(in.curves[k]);
        turned += neg;
        d.turned << neg;
        const Curve c = neg ? turnedRound(in.curves[k]) : in.curves[k];
        const double rate = rateOf(in.curves, in.rates, k);
        // the last cycle with both directions (the first one carries the start-up transient)
        int first = 0, last = int(c.v.size()) - 1, cyc = 1;
        if (!c.cycle.isEmpty() && c.cycle.size() == c.v.size()) {
            cyc = c.cycle.last();
            for (int tries = 0; tries < 3; ++tries) {
                first = int(c.cycle.indexOf(cyc));
                last = int(c.cycle.lastIndexOf(cyc));
                if (first >= 0 && last - first > 10) {
                    const QVector<CvSweep> sw = splitSweeps(c, first, last);
                    bool up = false, down = false;
                    for (const CvSweep &s : sw) (s.anodic ? up : down) = true;
                    if (up && down) break;
                }
                if (cyc > c.cycle.first()) --cyc;
            }
            if (first < 0) first = 0, last = int(c.v.size()) - 1;
        }
        double ia = kNaN, ic = kNaN, flat = 0;
        for (const CvSweep &s : splitSweeps(c, first, last)) {
            const double ex = rg::interpolate(c.v, c.i, s.first, s.last, d.eMid);
            if (!std::isfinite(ex)) continue;
            (s.anodic ? ia : ic) = ex;
        }
        // flatness inside the window: a capacitor's current stays level along each sweep once charged
        if (std::isfinite(ia) && std::isfinite(ic) && ia > ic) {
            const double half = 0.5 * (ia - ic), mid = 0.5 * (ia + ic);
            for (const CvSweep &s : splitSweeps(c, first, last)) {
                const double e0 = c.v[s.first], e1 = c.v[s.last], span = e1 - e0;
                for (int j = s.first; j <= s.last; ++j) {
                    const double f = (c.v[j] - e0) / span;
                    if (f < 0.25 || f > 0.9) continue;
                    const double want = s.anodic ? mid + half : mid - half;
                    flat = std::max(flat, std::abs(c.i[j] - want) / half);
                }
            }
        }
        d.rate << rate;
        d.ia << ia;
        d.ic << ic;
        d.cycle << cyc;
        if (std::isfinite(ia) && std::isfinite(ic)) d.flatness = std::isfinite(d.flatness) ? std::max(d.flatness, flat) : flat;
        if (!(rate > 0))
            r.findings << make(Finding::Stop, QStringLiteral("%1: the scan rate is unknown.").arg(tagOf(c)), QStringLiteral("Enter it in the table."));
        if (!std::isfinite(ia) || !std::isfinite(ic))
            r.findings << make(Finding::Stop, QStringLiteral("%1 does not sweep through %2 V both ways.").arg(tagOf(c)).arg(d.eMid, 0, 'f', 3));
        else if (!(ia > ic))
            r.findings << make(Finding::Stop, QStringLiteral("%1: the current on the way up is not above the current on the way down "
                                                             "at %2 V: no charging current to read.").arg(tagOf(c)).arg(d.eMid, 0, 'f', 3));
    }
    if (turned > 0)
        r.findings << make(Finding::Note, QStringLiteral("Oxidation is negative in the file: turned round here, oxidation is shown positive."));
    if (blocks(r.findings)) return done();
    if (in.curves.size() < 3) {
        r.findings << make(Finding::Stop, QStringLiteral("%1 scan rate(s): the capacitance needs three or more.").arg(in.curves.size()),
                           QStringLiteral("Measure at 5–6 rates, e.g. 10, 20, 50, 100, 200 mV/s."));
        return done();
    }
    QVector<double> y, ya, yc;
    for (int k = 0; k < d.rate.size(); ++k) y << 0.5 * (d.ia[k] - d.ic[k]), ya << d.ia[k], yc << -d.ic[k];
    const rg::Line l = rg::fitLine(d.rate, y), la = rg::fitLine(d.rate, ya), lc = rg::fitLine(d.rate, yc);
    d.cdl = l.slope, d.cdlErr = l.slopeErr, d.r2 = l.r2, d.intercept = l.intercept;
    d.slopeA = la.slope, d.slopeC = lc.slope;
    const double vmin = *std::min_element(d.rate.begin(), d.rate.end()), vmax = *std::max_element(d.rate.begin(), d.rate.end());
    if (vmax < 4 * vmin)
        r.findings << make(Finding::Warning, QStringLiteral("The scan rates span a factor of %1: the slope is poorly defined.").arg(vmax / vmin, 0, 'f', 1),
                           QStringLiteral("Use rates spanning a factor of ten or more."));
    if (!(d.cdl > 0)) {
        r.findings << make(Finding::Stop, QStringLiteral("The charging current does not grow with the scan rate: no double-layer "
                                                         "capacitance can be read."),
                           QStringLiteral("Check that the files are of one electrode at different scan rates."));
        return done();
    }
    // a reaction in the window: a peak or wave on top of the box
    d.faradaic = d.flatness > 0.5;
    if (d.faradaic)
        r.findings << make(Finding::Warning,
                           QStringLiteral("Inside the window the current departs from a flat box by up to %1 % of the charging "
                                          "current: a reaction (a peak or wave) adds to it, and the capacitance comes out too large.")
                               .arg(d.flatness * 100, 0, 'f', 0),
                           QStringLiteral("Move the window to where the voltammogram is a level box (no peaks), usually ±50 mV "
                                          "about the open circuit."));
    if (!(d.slopeA > 0) || !(d.slopeC > 0))
        r.findings << make(Finding::Stop,
                           QStringLiteral("The %1 current does not grow with the scan rate: what charges here is not the double "
                                          "layer.").arg(d.slopeA > 0 ? QStringLiteral("cathodic") : QStringLiteral("anodic")),
                           QStringLiteral("Move the window to where the voltammogram is a level box (no peaks), usually ±50 mV "
                                          "about the open circuit."));
    else if (std::abs(d.slopeA - d.slopeC) > 0.25 * d.cdl)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The anodic and cathodic currents grow differently with the rate (%1 %2 and %3 %4): a reaction "
                                          "or a drifting electrode.").arg(scaled({}, d.slopeA, 0, "F").value, 0, 'g', 3).arg(scaled({}, d.slopeA, 0, "F").unit)
                                             .arg(scaled({}, d.slopeC, 0, "F").value, 0, 'g', 3).arg(scaled({}, d.slopeC, 0, "F").unit),
                           QStringLiteral("Cycle until successive voltammograms overlap, then measure again."));
    if (d.r2 < 0.98)
        r.findings << make(Finding::Warning, QStringLiteral("The charging current is not proportional to the scan rate (r² = %1).").arg(d.r2, 0, 'f', 3),
                           QStringLiteral("Leave out the fastest rates if they bend away (resistance), or check for a reaction."));
    else if (d.rate.size() >= 4 && rg::curved(d.rate, y, 0, int(y.size()) - 1) && l.n > 0) {
        QVector<double> ord = d.rate;
        std::sort(ord.begin(), ord.end());
        r.findings << make(Finding::Note, QStringLiteral("The current against the scan rate bends slightly; at fast rates the cell's "
                                                         "resistance keeps the double layer from charging fully."),
                           QStringLiteral("If the fastest rate lies below the line, leave it out."));
    }
    const double area = in.areaCm2 > 0 ? in.areaCm2 : in.curves.first().meta.areaCm2;
    r.values << scaled(QStringLiteral("Double-layer capacitance"), d.cdl, d.cdlErr, QStringLiteral("F"));
    if (area > 0) r.values << Quantity{QStringLiteral("Capacitance per geometric area"), QStringLiteral("µF/cm²"), d.cdl / area * 1e6, d.cdlErr / area * 1e6};
    if (in.specificCapUFcm2 > 0) {
        const double cs = in.specificCapUFcm2 * 1e-6;
        d.ecsa = d.cdl / cs, d.ecsaErr = d.cdlErr / cs;
        r.values << Quantity{QStringLiteral("Electrochemically active area"), QStringLiteral("cm²"), d.ecsa, d.ecsaErr};
        if (area > 0) {
            d.roughness = d.ecsa / area;
            r.values << Quantity{QStringLiteral("Roughness factor"), QString(), d.roughness, d.ecsaErr / area};
        }
        r.findings << make(Finding::Note,
                           QStringLiteral("The active area takes %1 µF/cm² for a flat surface. Values for flat surfaces vary by "
                                          "about a factor of two between materials and electrolytes (e.g. 22–130 µF/cm² in alkaline "
                                          "solution, McCrory et al. 2013); the uncertainty given covers the slope only.")
                               .arg(in.specificCapUFcm2, 0, 'g', 3),
                           QStringLiteral("Compare areas of the same material in the same electrolyte; report the specific "
                                          "capacitance used."));
    } else {
        r.findings << make(Finding::Note, QStringLiteral("Enter the specific capacitance of a flat surface for the active area "
                                                         "(40 µF/cm² is a common general value in alkaline solution)."));
    }
    r.values << scaled(QStringLiteral("Anodic slope"), d.slopeA, la.slopeErr, QStringLiteral("F"));
    r.values << scaled(QStringLiteral("Cathodic slope"), d.slopeC, lc.slopeErr, QStringLiteral("F"));
    r.values << Quantity{QStringLiteral("Current read at potential"), QStringLiteral("V"), d.eMid, 0};
    return done();
}

// ================================================================== electron transfer

double nicholsonPsi(double x) {
    // Nicholson (1965) Table I: ψ and n·ΔEp (mV), 25 °C
    static const double psi[] = {20, 7, 6, 5, 4, 3, 2, 1, 0.75, 0.5, 0.35, 0.25, 0.1};
    static const double dep[] = {61, 63, 64, 65, 66, 68, 72, 84, 92, 105, 121, 141, 212};
    if (!(x >= dep[0] && x <= dep[12])) return kNaN;
    int k = 0;
    while (k < 11 && x > dep[k + 1]) ++k;
    const double w = (x - dep[k]) / (dep[k + 1] - dep[k]);
    return std::exp(std::log(psi[k]) * (1 - w) + std::log(psi[k + 1]) * w);
}

double lavironSeparation(double m, double alpha) {
    // dθ/dξ = m [(1 − θ) e^{(1−α)ξ} − θ e^{−αξ}], ξ = nF(E − E°')/RT swept up then down; backward Euler
    const double reach = 18 + 2.5 * std::max(0.0, -std::log(m)) / std::min(alpha, 1 - alpha);
    const double h = 0.01;
    double theta = 0;   // oxidised fraction; starts reduced
    double bestUp = -1, xiUp = 0, bestDn = 1, xiDn = 0;
    auto stepTo = [&](double xi, double dir) {   // returns dθ/dξ along the sweep
        const double ka = m * std::exp(std::min(700.0, (1 - alpha) * xi)), kc = m * std::exp(std::min(700.0, -alpha * xi));
        const double nt = (theta + h * ka) / (1 + h * (ka + kc));
        const double rate = (nt - theta) / h * dir;   // current ∝ dθ/dt
        theta = nt;
        return rate;
    };
    const int n = int(2 * reach / h);
    double xi = -reach;
    for (int k = 0; k <= n; ++k, xi += h) {
        const double rt = stepTo(xi, 1);
        if (rt > bestUp) bestUp = rt, xiUp = xi;
    }
    xi = reach;
    for (int k = 0; k <= n; ++k, xi -= h) {
        const double rt = stepTo(xi, 1);   // reduction: θ falls, the most negative rate is the peak
        if (rt < bestDn) bestDn = rt, xiDn = xi;
    }
    return xiUp - xiDn;
}

Result electronTransfer(const EtInput &in, EtDetail *detail) {
    Result r;
    EtDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    if (in.curves.size() < 2) {
        r.findings << make(Finding::Stop, QStringLiteral("Open voltammograms at two or more scan rates (better five or more)."));
        return done();
    }
    const int n = std::max(1, in.electrons);
    const double T = in.tempC + 273.15, f = n * kFaraday / (kGas * T);
    CvInput ci;
    ci.curves = in.curves;
    ci.rates = in.rates;
    ci.areaCm2 = in.areaCm2;
    ci.ruOhm = in.ruOhm;
    ci.electrons = in.concMolL > 0 ? n : 0;
    ci.concMolL = in.concMolL;
    ci.tempC = in.tempC;
    CvDetail cd;
    const Result cr = cyclicVoltammetry(ci, &cd);
    for (const CvCurveDetail &x : cd.curves) d.turned << x.turned;
    for (const Finding &x : cr.findings)
        if (x.level == Finding::Stop || x.text.contains(QStringLiteral("turned round")) || x.text.contains(QStringLiteral("largest peak is not the same")))
            r.findings << x;
    if (blocks(r.findings)) return done();
    const double ru = in.ruOhm > 0 ? in.ruOhm : 0;
    for (int k = 0; k < cd.curves.size(); ++k) {
        const CvCurveDetail &c = cd.curves[k];
        if (c.excluded || !c.anodic.found || !c.cathodic.found) continue;
        // a dissolved couple: more than current times resistance, half of the rest at either peak
        const double more = in.plainIr || cd.bA > 0.75 ? 0 : (separationByResistance(c, ru, in.electrons, in.tempC) - (c.anodic.iRaw - c.cathodic.iRaw) * ru) / 2;
        const double ea = c.anodic.ep - c.anodic.iRaw * ru - more, ec = c.cathodic.ep - c.cathodic.iRaw * ru + more;
        if (!std::isfinite(ea) || !std::isfinite(ec) || ea <= ec) {
            r.findings << make(Finding::Stop, QStringLiteral("Corrected peak separation is zero or inverted."),
                               QStringLiteral("Check the cell resistance and peak assignments."));
            continue;
        }
        d.rate << c.rate;
        d.epa << ea;
        d.epc << ec;
        d.ipa << c.anodic.ip;
        d.ipc << c.cathodic.ip;
        d.dEp << ea - ec;
    }
    if (blocks(r.findings)) return done();
    // sort by rate
    QVector<int> ord(d.rate.size());
    for (int k = 0; k < ord.size(); ++k) ord[k] = k;
    std::sort(ord.begin(), ord.end(), [&](int a, int b) { return d.rate[a] < d.rate[b]; });
    auto reorder = [&](QVector<double> &v) {
        QVector<double> o;
        for (int k : ord) o << v[k];
        v = o;
    };
    for (QVector<double> *v : {&d.rate, &d.epa, &d.epc, &d.ipa, &d.ipc, &d.dEp}) reorder(*v);
    const int m = int(d.rate.size());
    if (m < 2) {
        r.findings << make(Finding::Stop, QStringLiteral("Both peaks (oxidation and reduction) are found at %1 scan rate(s): the "
                                                         "peak separation needs two or more.").arg(m),
                           QStringLiteral("Choose a window that holds both peaks of the couple."));
        return done();
    }
    d.e0 = 0.5 * (d.epa.first() + d.epc.first());
    d.b = std::isfinite(cd.bA) && std::isfinite(cd.bC) ? 0.5 * (cd.bA + cd.bC) : std::isfinite(cd.bA) ? cd.bA : cd.bC;
    d.regime = in.regime;
    if (d.regime == EtRegime::Auto) {
        if (std::isfinite(d.b)) d.regime = d.b >= 0.8 ? EtRegime::Surface : EtRegime::Diffusion;
        else d.regime = d.dEp.first() < 0.030 / n ? EtRegime::Surface : EtRegime::Diffusion;
        if (std::isfinite(d.b) && d.b > 0.65 && d.b < 0.8)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The peak current grows as v^%1: between diffusion (½) and a surface-bound couple (1). "
                                              "Neither Nicholson's nor Laviron's treatment strictly applies.").arg(d.b, 0, 'f', 2),
                               QStringLiteral("Choose the case by hand if the chemistry is known; treat the rate constant as an estimate."));
        r.findings << make(Finding::Note, d.regime == EtRegime::Surface
                                              ? QStringLiteral("Treated as a surface-bound couple (b = %1): Laviron.").arg(d.b, 0, 'f', 2)
                                              : QStringLiteral("Treated as a dissolved couple (b = %1): Nicholson.").arg(d.b, 0, 'f', 2));
    }
    if (!(ru > 0))
        r.findings << make(Finding::Warning,
                           QStringLiteral("No cell resistance entered: the peak separation includes the iR drop, which mimics slow "
                                          "electron transfer, so the rate constant is a lower limit."),
                           QStringLiteral("Enter the high-frequency resistance from an impedance spectrum of the same cell."));
    const double vmax = d.rate.last();
    if (d.regime == EtRegime::Diffusion) {
        d.dUsed = in.dCm2s > 0 ? in.dCm2s : std::isfinite(cd.dA) && std::isfinite(cd.dC) ? 0.5 * (cd.dA + cd.dC) :
                  std::isfinite(cd.dA) ? cd.dA : cd.dC;
        if (!(d.dUsed > 0)) {
            r.findings << make(Finding::Stop, QStringLiteral("Nicholson's method needs the diffusion coefficient."),
                               QStringLiteral("Enter D, or n, the concentration and the area (D from Randles–Ševčík)."));
            return done();
        }
        // Nicholson's Table I: ψ from n·ΔEp (scaled to 25 °C: ΔEp is proportional to T), within 63 … 212 mV (ψ 7 … 0.1;
        // below 63 mV ψ rises steeply and the separation can no longer be told from the reversible 59 mV)
        QVector<double> ks, rel;   // k₀ and its relative uncertainty from 2 mV in ΔEp
        int reversible = 0, wide = 0;
        const double dx = 2.0 * n * 298.15 / T;   // the 2 mV on the scale of the table
        for (int k = 0; k < m; ++k) {
            const double x = n * d.dEp[k] * 1e3 * 298.15 / T;
            double psi = kNaN, k0 = kNaN;
            if (x < 63) ++reversible;
            else if (x > 212) ++wide;
            else {
                psi = nicholsonPsi(x);
                k0 = psi * std::sqrt(kPi * d.dUsed * f * d.rate[k]);
                ks << k0;
                const double x1 = std::max(61.0, x - dx), x2 = std::min(212.0, x + dx);   // the table ends there: scaled to the full 2 mV
                rel << dx / (x2 - x1) * std::log(nicholsonPsi(x1) / nicholsonPsi(x2));
            }
            d.psi << psi;
            d.k0 << k0;
        }
        // Nicholson reads k0 from how ΔEp grows with v; a separation that stays put across the rates is not kinetic
        // (a reversible couple: the excess over 59/n mV is an uncorrected iR drop or the switching potential)
        double depLo = INFINITY, depHi = -INFINITY;
        for (double x : d.dEp) depLo = std::min(depLo, x), depHi = std::max(depHi, x);
        // judged by the rise of the fitted line of ΔEp against log v, not by the spread: the peak positions scatter by a
        // millivolt or two
        double sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (int k = 0; k < m; ++k) {
            const double lx = std::log10(d.rate[k]);
            sx += lx, sy += d.dEp[k], sxx += lx * lx, sxy += lx * d.dEp[k];
        }
        const double rise = m >= 2 ? (m * sxy - sx * sy) / (m * sxx - sx * sx) * std::log10(d.rate.last() / d.rate.first()) : kNaN;
        const bool flat = m >= 3 && n * rise < 0.003 && d.rate.last() >= 10 * d.rate.first() && !ks.isEmpty();
        if (flat) {
            d.k0Lower = nicholsonPsi(std::clamp(n * depHi * 1e3 * 298.15 / T, 63.0, 212.0)) * std::sqrt(kPi * d.dUsed * f * vmax);
            r.findings << make(Finding::Warning,
                               QStringLiteral("ΔEp stays between %1 and %2 mV over a %3-fold range of scan rates: it does not grow "
                                              "as slow electron transfer makes it, so the couple is reversible here and k₀ > %4 cm/s.")
                                   .arg(depLo * 1e3, 0, 'f', 1).arg(depHi * 1e3, 0, 'f', 1).arg(d.rate.last() / d.rate.first(), 0, 'f', 0)
                                   .arg(d.k0Lower, 0, 'g', 2),
                               QStringLiteral("Faster scan rates (or a microelectrode) are needed to measure k₀; enter the cell "
                                              "resistance so that the iR drop is not mistaken for kinetics."));
            ks.clear();
            for (double &x : d.k0) x = kNaN;
        }
        if (!ks.isEmpty()) {
            double s = 0, sw = 0;   // weighted: near 59 mV two millivolts change k₀ by half, at 100 mV by a tenth
            for (int k = 0; k < ks.size(); ++k) s += ks[k] / (rel[k] * rel[k]), sw += 1 / (rel[k] * rel[k]);
            d.k0Mean = s / sw;
            const double best = *std::min_element(rel.begin(), rel.end());
            const double dD = in.dCm2s > 0 ? 0 : std::isfinite(cd.dAErr) && std::isfinite(cd.dCErr) ? 0.25 * std::hypot(cd.dAErr, cd.dCErr) / d.dUsed
                              : 0.5 * (std::isfinite(cd.dAErr) ? cd.dAErr : std::isfinite(cd.dCErr) ? cd.dCErr : 0) / d.dUsed;
            if (ks.size() > 1) {
                double ss = 0;
                for (int k = 0; k < ks.size(); ++k) ss += std::pow((ks[k] - d.k0Mean) / rel[k], 2);   // weighted like the mean
                const double sd = std::sqrt(ss / sw * ks.size() / (ks.size() - 1));
                d.k0Err = std::hypot(sd / std::sqrt(double(ks.size())), d.k0Mean * std::hypot(best, dD, 0.1));   // 10 %: α and the turning potential in the table
                if (sd > 0.5 * d.k0Mean)
                    r.findings << make(Finding::Warning,
                                       QStringLiteral("k₀ from the single rates varies by %1 %: a constant k₀ would give the same value "
                                                      "at every rate; an uncorrected iR drop raises the separation more at fast rates.")
                                           .arg(sd / d.k0Mean * 100, 0, 'f', 0),
                                       QStringLiteral("Enter the cell resistance, or use only the slower rates."));
            } else {
                d.k0Err = d.k0Mean * std::hypot(best, dD, 0.1);
                r.findings << make(Finding::Note, QStringLiteral("Only one scan rate lies in Nicholson's range: k₀ is not checked against another."),
                                   QStringLiteral("Add faster rates (ΔEp between 63/n and 212/n mV)."));
            }
            if (best > 0.25)
                r.findings << make(Finding::Warning, QStringLiteral("k₀ is uncertain by a factor of two: ΔEp is at most %1 mV, hardly more than "
                                                                    "the 59/n mV of a fast couple.").arg(depHi * 1e3, 0, 'f', 0),
                                   QStringLiteral("Add faster scan rates, until ΔEp passes about 75/n mV."));
            r.values << Quantity{QStringLiteral("Standard rate constant k₀ (Nicholson)"), QStringLiteral("cm/s"), d.k0Mean, d.k0Err};
            if (ru > 0 && !in.plainIr) {   // the same with the peaks corrected by i·Ru alone: both when they differ noticeably
                EtInput plain = in;
                plain.plainIr = true;
                EtDetail pd;
                electronTransfer(plain, &pd);
                if (std::isfinite(pd.k0Mean) && std::abs(pd.k0Mean - d.k0Mean) > std::max(0.1 * d.k0Mean, d.k0Err)) {
                    d.k0PlainIr = pd.k0Mean;
                    r.values << Quantity{QStringLiteral("k₀ (Nicholson), peaks corrected by i·Ru only"), QStringLiteral("cm/s"), pd.k0Mean, 0};
                    r.findings << make(Finding::Note,
                                       QStringLiteral("k₀ with the full resistance correction and with i·Ru alone differ by %1 %. The full one also "
                                                      "takes out the part of the iR drop carried by the peak and charging currents; its terms come from "
                                                      "LibreEchem's own simulations, not from a published formula.")
                                           .arg(std::abs(pd.k0Mean / d.k0Mean - 1) * 100, 0, 'f', 0));
                }
            }
        } else if (flat) {
        } else if (reversible == m) {
            d.k0Lower = 7 * std::sqrt(kPi * d.dUsed * f * vmax);
            r.findings << make(Finding::Warning,
                               QStringLiteral("The peaks stay at the reversible separation (≤ 63/n mV) at every rate: the electron "
                                              "transfer is too fast to measure here; k₀ > %1 cm/s.").arg(d.k0Lower, 0, 'g', 2),
                               QStringLiteral("Faster scan rates (or a microelectrode) are needed to measure k₀."));
        } else {
            r.findings << make(Finding::Warning,
                               QStringLiteral("The peak separation exceeds 212/n mV at %1 rate(s) and is reversible at the rest: "
                                              "Nicholson's range is not reached.").arg(wide),
                               QStringLiteral("Use rates between these, and enter the cell resistance."));
        }
        if (wide > 0 && !ks.isEmpty())
            r.findings << make(Finding::Note, QStringLiteral("%1 rate(s) with ΔEp above 212/n mV are outside Nicholson's range and left out.").arg(wide));
        r.values << Quantity{QStringLiteral("Peak separation at the fastest rate"), QStringLiteral("mV"), d.dEp.last() * 1e3, 0};
        r.values << Quantity{QStringLiteral("Diffusion coefficient used"), QStringLiteral("cm²/s"), d.dUsed, 0};
    } else {
        // Laviron: α from the fast-rate slopes where n·ΔEp > 200 mV, then ks per rate from the working curve
        QVector<int> fast;
        for (int k = 0; k < m; ++k)
            if (n * d.dEp[k] > 0.2) fast << k;
        d.alpha = in.alpha > 0 && in.alpha < 1 ? in.alpha : 0.5;
        if (fast.size() >= 3 && !(in.alpha > 0)) {
            QVector<double> lx, ya, yc;
            for (int k : fast) lx << std::log10(d.rate[k]), ya << d.epa[k], yc << d.epc[k];
            const rg::Line la = rg::fitLine(lx, ya), lc = rg::fitLine(lx, yc);
            d.slopeA = la.slope, d.slopeC = lc.slope;
            const double g = std::log(10.0) / f;   // 2.303 RT/(nF)
            const double aC = -g / lc.slope, aA = 1 - g / la.slope;
            if (aC > 0 && aC < 1 && aA > 0 && aA < 1) {
                d.alpha = 0.5 * (aC + aA);
                d.alphaErr = 0.5 * std::abs(aC - aA);
            } else {
                r.findings << make(Finding::Warning, QStringLiteral("The peak potentials at the fast rates do not give a transfer coefficient "
                                                                    "between 0 and 1: α = 0.5 is used."));
            }
        } else if (!(in.alpha > 0)) {
            r.findings << make(Finding::Note, QStringLiteral("α = 0.5 is assumed (three rates with n·ΔEp above 200 mV would give it)."));
        }
        const double resolvable = 0.010 / n;
        QVector<double> ks;
        int reversible = 0;
        for (int k = 0; k < m; ++k) {
            double kv = kNaN;
            const double target = d.dEp[k] * f;
            if (d.dEp[k] < resolvable) ++reversible;
            else {
                // bisection on log m: the separation falls as m grows
                double lo = -12, hi = 8;
                for (int it = 0; it < 40; ++it) {
                    const double mid = 0.5 * (lo + hi);
                    (lavironSeparation(std::exp(mid), d.alpha) > target ? lo : hi) = mid;
                }
                kv = std::exp(0.5 * (lo + hi)) * f * d.rate[k];
                ks << kv;
            }
            d.ksRate << kv;
        }
        if (!ks.isEmpty()) {
            double s = 0;
            for (double x : ks) s += std::log(x);
            const double ml = s / ks.size();
            d.ks = std::exp(ml);
            if (ks.size() > 1) {
                double ss = 0;
                for (double x : ks) ss += std::pow(std::log(x) - ml, 2);
                const double sdl = std::sqrt(ss / (ks.size() - 1));
                d.ksErr = d.ks * sdl / std::sqrt(double(ks.size()));
                if (sdl > 0.4)
                    r.findings << make(Finding::Warning,
                                       QStringLiteral("ks from the single rates varies by a factor of %1: the couple does not follow "
                                                      "Laviron's model with one rate constant (iR drop, interactions, or dispersion).")
                                           .arg(std::exp(sdl), 0, 'f', 1),
                                       QStringLiteral("Enter the cell resistance; compare with fewer, faster rates."));
            }
            r.values << Quantity{QStringLiteral("Electron-transfer rate constant ks (Laviron)"), QStringLiteral("s⁻¹"), d.ks, d.ksErr};
            r.values << Quantity{QStringLiteral("Transfer coefficient α"), QString(), d.alpha, d.alphaErr};
        } else {
            double lo = -12, hi = 8;
            for (int it = 0; it < 40; ++it) {
                const double mid = 0.5 * (lo + hi);
                (lavironSeparation(std::exp(mid), d.alpha) > resolvable * f ? lo : hi) = mid;
            }
            d.ksLower = std::exp(0.5 * (lo + hi)) * f * vmax;
            r.findings << make(Finding::Warning,
                               QStringLiteral("The peaks hardly separate at any rate (< 10/n mV): ks > %1 s⁻¹.").arg(d.ksLower, 0, 'g', 2),
                               QStringLiteral("Measure at faster rates to see the separation grow."));
        }
        if (d.dEp.first() > 0.05 / n)
            r.findings << make(Finding::Warning,
                               QStringLiteral("At the slowest rate the peaks are %1 mV apart: a surface-bound couple should show almost "
                                              "none there.").arg(d.dEp.first() * 1e3, 0, 'f', 0),
                               QStringLiteral("Check that the couple is surface-bound (b ≈ 1) and that the cell resistance is entered."));
        Q_UNUSED(reversible);
        r.values << Quantity{QStringLiteral("Peak separation at the fastest rate"), QStringLiteral("mV"), d.dEp.last() * 1e3, 0};
    }
    r.values << Quantity{QStringLiteral("Formal potential (slowest rate)"), QStringLiteral("V"), d.e0, 0};
    r.values << Quantity{QStringLiteral("b (log ip against log v)"), QString(), d.b, 0};
    return done();
}

// ================================================================== pulse voltammetry

namespace {
// the factor to A or V from a unit in a column title
double unitFactor(const QString &u0) {
    const QString u = u0.trimmed().toLower();
    if (u.startsWith(QLatin1String("ma")) || u.startsWith(QLatin1String("mv"))) return 1e-3;
    if (u.startsWith(QStringLiteral("µ")) || u.startsWith(QStringLiteral("μ")) || u.startsWith(QLatin1String("ua")) ||
        u.startsWith(QLatin1String("uv")))
        return 1e-6;
    if (u.startsWith(QLatin1String("na"))) return 1e-9;
    if (u.startsWith(QLatin1String("pa"))) return 1e-12;
    return 1;
}
}  // namespace

double pulseConcentration(const PulseData &pulse, const QString &unit) {
    auto normal = [](QString s) {
        return s.trimmed().replace(QChar(0x03bc), QChar(0x00b5)).replace(QStringLiteral("u"), QStringLiteral("µ"));
    };
    const QString from = normal(pulse.concUnit), to = normal(unit);
    if (pulse.concFromFile == 0 || from.isEmpty() || from == to) return pulse.concFromFile;
    const QMap<QString, double> molar{{"M", 1}, {"mM", 1e-3}, {"µM", 1e-6}, {"nM", 1e-9}};
    const QMap<QString, double> mass{{"g/L", 1}, {"mg/L", 1e-3}, {"µg/L", 1e-6}};
    for (const auto *family : {&molar, &mass})
        if (family->contains(from) && family->contains(to))
            return pulse.concFromFile * (family->value(from) / family->value(to));
    return kNaN;
}

PulseData loadPulse(const QString &path) {
    PulseData p;
    if (isDta(path)) {
        DtaFile d;
        try {
            d = read(path);
        } catch (const DtaError &e) {
            throw LoadError(e.message());
        }
        p.meta.path = path;
        p.meta.title = d.title();
        p.meta.date = d.date();
        p.meta.time = d.time();
        p.meta.experiment = d.experiment;
        p.meta.gamry = true;
        p.meta.aborted = d.aborted;
        for (const Setting &s : d.settings) p.meta.settings.insert(s.name, s.text());
        const double a = p.meta.setting(QStringLiteral("AREA"));
        if (a > 0) p.meta.areaCm2 = a;
        const QString x = d.experiment.toUpper();
        if (x.contains(QLatin1String("SQUARE")) || x.contains(QLatin1String("SWV"))) p.mode = QStringLiteral("SWV");
        else if (x.contains(QLatin1String("DPV")) || x.contains(QLatin1String("DIFF")) || x.contains(QLatin1String("PULSE"))) p.mode = QStringLiteral("DPV");
        if (const Setting *c = d.setting(QStringLiteral("CONC"))) {
            p.concFromFile = p.meta.setting(QStringLiteral("CONC"));
            const QRegularExpressionMatch mt = QRegularExpression(QStringLiteral("\\(([^)]*)\\)")).match(c->label);
            p.concUnit = mt.hasMatch() ? mt.captured(1) : QString();
        }
        const Table *t = nullptr;
        for (const Table &tb : d.tables)
            if (tb.columns.contains(QStringLiteral("Vstep")) && tb.columns.contains(QStringLiteral("Idif")) && (!t || tb.rows.size() > t->rows.size()))
                t = &tb;
        if (!t) throw LoadError(QStringLiteral("%1 holds no pulse voltammetry table (columns Vstep and Idif)").arg(path));
        const int ke = int(t->columns.indexOf("Vstep")), kd = int(t->columns.indexOf("Idif")), kf = int(t->columns.indexOf("Ifwd")),
                  kr = int(t->columns.indexOf("Irev"));
        auto num = [](const Row &r, int k) { return k >= 0 && k < r.size() && r[k].isNum ? r[k].num : kNaN; };
        for (const Row &r : t->rows) {
            const double e = num(r, ke), di = num(r, kd);
            if (!std::isfinite(e) || !std::isfinite(di)) continue;
            p.e << e, p.di << di, p.iFwd << num(r, kf), p.iRev << num(r, kr);
        }
        if (p.e.size() < 5) throw LoadError(QStringLiteral("%1: too few points").arg(path));
        return p;
    }
    // CSV: a potential column and a (difference) current column with units in the titles
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw LoadError(QStringLiteral("cannot open %1").arg(path));
    const QStringList lines = QString::fromUtf8(f.readAll()).split(QRegularExpression(QStringLiteral("[\r\n]+")), Qt::SkipEmptyParts);
    p.meta.path = path;
    p.meta.experiment = QStringLiteral("CSV");
    int ke = -1, ki = -1;
    double fe = 1, fi = 1;
    QChar sep = ',';
    bool decComma = false;
    for (const QString &ln : lines) {
        if (ke < 0) {
            sep = ln.contains('\t') ? QChar('\t') : ln.contains(';') ? QChar(';') : QChar(',');
            decComma = sep == ';';
            const QStringList h = ln.split(sep);
            for (int k = 0; k < h.size(); ++k) {
                QString name = h[k].trimmed().toLower(), unit;
                const QRegularExpressionMatch m = QRegularExpression(QStringLiteral("^(.*?)\\s*[\\(\\[/]\\s*([^\\)\\]]*)[\\)\\]]?\\s*$")).match(name);
                if (m.hasMatch()) name = m.captured(1).trimmed(), unit = m.captured(2);
                const bool isE = name == "e" || name == "v" || name.startsWith("pot") || name == "vstep" || name == "ewe" || name == "e step";
                const bool isI = name == "i" || name.startsWith("cur") || name == "idif" || name == "di" || name.startsWith("delta i") || name == "δi";
                if (isE && ke < 0) ke = k, fe = unitFactor(unit);
                else if (isI && ki < 0) ki = k, fi = unitFactor(unit);
            }
            if (ke < 0 || ki < 0) throw LoadError(QStringLiteral("%1: no potential and current columns found").arg(path));
            continue;
        }
        QStringList fl = ln.split(sep);
        if (std::max(ke, ki) >= fl.size()) continue;
        QString a = fl[ke].trimmed(), b = fl[ki].trimmed();
        if (decComma) a.replace(',', '.'), b.replace(',', '.');
        bool ok1 = false, ok2 = false;
        const double e = a.toDouble(&ok1), di = b.toDouble(&ok2);
        if (ok1 && ok2) p.e << e * fe, p.di << di * fi, p.iFwd << kNaN, p.iRev << kNaN;
    }
    if (p.e.size() < 5) throw LoadError(QStringLiteral("%1: too few points").arg(path));
    return p;
}

namespace {
// successive-difference noise of y over [a, b]
double diffNoise(const QVector<double> &y, int a, int b) {
    double s = 0;
    int m = 0;
    for (int k = std::max(0, a); k < b && k + 1 < y.size(); ++k) s += std::pow(y[k + 1] - y[k], 2), ++m;
    return m > 2 ? std::sqrt(s / (2.0 * m)) : kNaN;
}

PulsePeak findPeak(const PulseData &p, double sign, double ePeak) {
    PulsePeak pk;
    const int n = int(p.e.size());
    QVector<double> y(n), ys(n);
    for (int k = 0; k < n; ++k) y[k] = sign * p.di[k];
    const int w = std::max(1, n / 150);
    for (int k = 0; k < n; ++k) {
        double s = 0;
        int c = 0;
        for (int j = std::max(0, k - w); j <= std::min(n - 1, k + w); ++j) s += y[j], ++c;
        ys[k] = s / c;
    }
    int top = -1;
    if (std::isfinite(ePeak)) {
        double best = INFINITY;
        for (int k = 0; k < n; ++k)
            if (std::abs(p.e[k] - ePeak) < best) best = std::abs(p.e[k] - ePeak), top = k;
        // climb to the nearest local maximum (a few points)
        for (int it = 0; it < 3 * w + 3; ++it) {
            if (top > 0 && ys[top - 1] > ys[top]) --top;
            else if (top + 1 < n && ys[top + 1] > ys[top]) ++top;
            else break;
        }
    } else {
        double best = -INFINITY;
        for (int k = 1; k + 1 < n; ++k)
            if (ys[k] > best) best = ys[k], top = k;
    }
    if (top < 0 || (top > 0 && ys[top - 1] > ys[top]) || (top + 1 < n && ys[top + 1] > ys[top])) return pk;
    // down either flank to its foot: past wiggles within the noise (third differences: a smooth trace has next to
    // none), to the first point as low as the lowest before the trace rises again; the foot's level is the mean of up
    // to a tenth of the trace beyond it
    QVector<double> dv;
    for (int k = 0; k + 3 < n; ++k) dv << std::abs(y[k + 3] - 3 * y[k + 2] + 3 * y[k + 1] - y[k]);
    const double sm = dv.isEmpty() ? 0 : rg::median(dv) / 0.6745 / std::sqrt(20.0) / std::sqrt(2.0 * w + 1);
    int L = top, R = top;
    double yL = 0, yR = 0;
    for (const int dir : {-1, 1}) {
        int low = top, k = top;
        while (k + dir >= 0 && k + dir < n && ys[k + dir] <= ys[low] + 4 * sm) {
            k += dir;
            if (ys[k] < ys[low]) low = k;
        }
        int foot = top;
        while (foot != low && ys[foot] > ys[low] + 1.5 * sm) foot += dir;
        double s = 0;
        int m = 0;
        for (int j = foot; j >= 0 && j < n && m < std::max(1, n / 10) && std::abs(ys[j] - ys[foot]) <= 4 * sm; j += dir) s += ys[j], ++m;
        const double level = m > 0 ? s / m : ys[foot];
        const int mid = foot + dir * ((m > 0 ? m - 1 : 0) / 2);
        (dir < 0 ? L : R) = mid, (dir < 0 ? yL : yR) = level;
    }
    pk.left = L, pk.right = R;
    pk.atEdge = L == 0 || R == n - 1;
    const double eL = p.e[L], eR = p.e[R];
    pk.baseB = eR != eL ? (yR - yL) / (eR - eL) : 0;
    pk.baseA = yL - pk.baseB * eL;
    // the top refined by a parabola
    double et = p.e[top], yt = y[top];
    if (top > 0 && top + 1 < n) {
        const double y0 = ys[top - 1], y1 = ys[top], y2 = ys[top + 1], den = y0 - 2 * y1 + y2;
        const double h = 0.5 * (p.e[top + 1] - p.e[top - 1]);
        const double off = den < 0 ? 0.5 * (y0 - y2) / den : INFINITY;
        if (std::abs(off) <= 0.5) {
            et = p.e[top] + off * h;
            yt = y1 - 0.25 * (y0 - y2) * off;
        } else {
            yt = y1;
        }
    }
    pk.found = true;
    pk.index = top;
    pk.ep = et;
    pk.ip = yt - (pk.baseA + pk.baseB * et);
    pk.iRaw = p.di[top];
    // full width at half height
    const double half = 0.5 * pk.ip;
    auto above = [&](int k) { return ys[k] - (pk.baseA + pk.baseB * p.e[k]) - half; };
    double e1 = kNaN, e2 = kNaN;
    for (int k = top; k > L; --k)
        if (above(k - 1) < 0 && above(k) >= 0) {
            e1 = p.e[k - 1] + (p.e[k] - p.e[k - 1]) * (-above(k - 1)) / (above(k) - above(k - 1));
            break;
        }
    for (int k = top; k < R; ++k)
        if (above(k + 1) < 0 && above(k) >= 0) {
            e2 = p.e[k] + (p.e[k + 1] - p.e[k]) * above(k) / (above(k) - above(k + 1));
            break;
        }
    pk.halfWidth = std::abs(e2 - e1);
    // noise on the flanks outside the peak
    const double n1 = diffNoise(y, 0, L), n2 = diffNoise(y, R, n - 1);
    pk.noise = std::isfinite(n1) && std::isfinite(n2) ? 0.5 * (n1 + n2) : std::isfinite(n1) ? n1 : n2;
    // back to the file's sign
    pk.baseA *= sign, pk.baseB *= sign;
    return pk;
}
double signOf(const PulseData &p) {
    const double med = rg::median(p.di);
    double hi = 0, lo = 0;
    for (double x : p.di) hi = std::max(hi, x - med), lo = std::min(lo, x - med);
    return hi >= -lo ? 1 : -1;
}
}  // namespace

Result pulseVoltammetry(const PulseInput &in, PulseDetail *detail) {
    Result r;
    PulseDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        r.findings = joinRepeated(r.findings);
        return r;
    };
    const int nf = int(in.files.size());
    if (nf == 0) {
        r.findings << make(Finding::Stop, QStringLiteral("Open a differential pulse or square-wave voltammogram."));
        return done();
    }
    for (const PulseData &p : in.files) {
        const auto finite = [](double x) { return std::isfinite(x); };
        if (p.e.size() < 5 || p.e.size() != p.di.size() ||
            !std::all_of(p.e.cbegin(), p.e.cend(), finite) || !std::all_of(p.di.cbegin(), p.di.cend(), finite)) {
            r.findings << make(Finding::Stop, QStringLiteral("A pulse trace is empty or invalid."));
            return done();
        }
    }
    auto concOf = [&](int k) { return k < in.conc.size() ? in.conc[k] : kNaN; };
    // the direction from the standards (or all files)
    double sign = 0;
    for (int k = 0; k < nf; ++k)
        if (!(concOf(k) == 0)) sign += signOf(in.files[k]) * std::abs(*std::max_element(in.files[k].di.begin(), in.files[k].di.end()) -
                                                                      *std::min_element(in.files[k].di.begin(), in.files[k].di.end()));
    sign = sign >= 0 ? 1 : -1;
    for (int k = 0; k < nf; ++k) d.peaks << findPeak(in.files[k], sign, in.ePeak);
    // the common peak: the median potential of the standards' peaks; every file read there
    QVector<double> eps;
    for (int k = 0; k < nf; ++k)
        if (d.peaks[k].found && concOf(k) > 0) eps << d.peaks[k].ep;
    if (eps.isEmpty())
        for (int k = 0; k < nf; ++k)
            if (d.peaks[k].found) eps << d.peaks[k].ep;
    const double eRef = std::isfinite(in.ePeak) ? in.ePeak : rg::median(eps);
    int lowest = -1;
    for (int k = 0; k < nf; ++k)
        if (concOf(k) > 0 && (lowest < 0 || concOf(k) < concOf(lowest))) lowest = k;
    for (int k = 0; k < nf; ++k)
        if (concOf(k) != 0 && std::isfinite(eRef) && d.peaks[k].found && std::abs(d.peaks[k].ep - eRef) > 0.01)
            d.peaks[k] = findPeak(in.files[k], sign, eRef);
    for (int k = 0; k < nf; ++k) {
        if (concOf(k) == 0 && lowest >= 0) {
            // a blank: read at the standards' peak, over the lowest standard's baseline anchors
            const PulseData &p = in.files[k];
            const PulsePeak &s = d.peaks[lowest];
            if (!s.found || s.left < 0 || s.right < 0 || !std::isfinite(eRef)) {
                d.peaks[k] = PulsePeak{};
                continue;
            }
            const double eL = in.files[lowest].e[s.left], eR = in.files[lowest].e[s.right];
            const auto [low, high] = std::minmax_element(p.e.cbegin(), p.e.cend());
            if (std::min({eL, eR, eRef}) < *low || std::max({eL, eR, eRef}) > *high) {
                d.peaks[k] = PulsePeak{};
                continue;
            }
            auto at = [&](double e0) {
                double best = INFINITY, v = kNaN;
                for (int j = 0; j < p.e.size(); ++j)
                    if (std::abs(p.e[j] - e0) < best) best = std::abs(p.e[j] - e0), v = p.di[j];
                return v;
            };
            PulsePeak b;
            b.found = true;
            b.ep = eRef;
            const double yL = at(eL), yR = at(eR);
            b.baseB = eR != eL ? (yR - yL) / (eR - eL) : 0;
            b.baseA = yL - b.baseB * eL;
            b.iRaw = at(eRef);
            b.ip = sign * (b.iRaw - (b.baseA + b.baseB * eRef));
            b.noise = diffNoise(p.di, 0, int(p.di.size()) - 1);
            d.peaks[k] = b;
            ++d.blanks;
        }
    }
    // checks per file
    for (int k = 0; k < nf; ++k) {
        const PulsePeak &p = d.peaks[k];
        const QString name = QFileInfo(in.files[k].meta.path).fileName();
        if (in.files[k].meta.aborted)
            r.findings << make(Finding::Stop, QStringLiteral("%1 was stopped before its end: the data are incomplete.").arg(name),
                               QStringLiteral("Measure again or remove it."));
        if (!p.found) {
            r.findings << make(Finding::Stop, QStringLiteral("%1: no peak found.").arg(name));
            continue;
        }
        if (concOf(k) == 0) continue;
        if (p.atEdge)
            r.findings << make(Finding::Warning,
                               QStringLiteral("%1: the peak's baseline reaches the end of the scan, so its foot is not measured and the "
                                              "height depends on where the scan stops.").arg(name),
                               QStringLiteral("Start and end the scan 150–200 mV either side of the peak."));
        if (std::isfinite(p.noise) && p.ip < 3 * p.noise)
            r.findings << make(Finding::Warning, QStringLiteral("%1: the peak is less than three times the noise: below the detection limit.").arg(name));
        if (std::isfinite(eRef) && std::abs(p.ep - eRef) > std::max(0.02, 0.5 * p.halfWidth))
            r.findings << make(Finding::Warning,
                               QStringLiteral("%1: the peak lies at %2 V, %3 mV from the others: another species, or the reference "
                                              "electrode drifted.").arg(name).arg(p.ep, 0, 'f', 3).arg((p.ep - eRef) * 1e3, 0, 'f', 0),
                               QStringLiteral("Check the reference electrode and the solutions."));
    }
    if (blocks(r.findings)) return done();
    // calibration
    QVector<double> x, y;
    QVector<double> distinct;
    for (int k = 0; k < nf; ++k)
        if (std::isfinite(concOf(k)) && concOf(k) >= 0) {
            d.used << k;
            x << concOf(k), y << d.peaks[k].ip;
            if (!distinct.contains(concOf(k))) distinct << concOf(k);
        }
    const QString cu = in.concUnit;
    if (distinct.size() >= 3) {
        const rg::Line l = rg::fitLine(x, y);
        d.slope = l.slope, d.slopeErr = l.slopeErr, d.intercept = l.intercept, d.interceptErr = l.interceptErr, d.r2 = l.r2;
        // σ: the blanks' spread, else one blank's noise, else the lowest standard's baseline noise
        QVector<double> bl;
        double noiseDf = 0;
        for (int k = 0; k < nf; ++k)
            if (concOf(k) == 0) bl << d.peaks[k].ip;
        if (bl.size() >= 2) {
            double m = 0, ss = 0;
            for (double v : bl) m += v;
            m /= bl.size();
            for (double v : bl) ss += (v - m) * (v - m);
            noiseDf = bl.size() - 1;
            d.sigma = std::sqrt(ss / noiseDf);
            d.sigmaFrom = QStringLiteral("the spread of %1 blanks").arg(bl.size());
        } else if (bl.size() == 1) {
            for (int k = 0; k < nf; ++k)
                if (concOf(k) == 0) {
                    d.sigma = d.peaks[k].noise;
                    noiseDf = (in.files[k].di.size() - 1) / 2.0;
                }
            d.sigmaFrom = QStringLiteral("the blank's noise");
        } else if (lowest >= 0) {
            const PulsePeak &p = d.peaks[lowest];
            d.sigma = p.noise;
            const int a = p.left > 2 ? p.left : 0, b = in.files[lowest].di.size() - 1 - p.right;
            noiseDf = (a + (b > 2 ? b : 0)) / 2.0;
            d.sigmaFrom = QStringLiteral("the baseline noise of the lowest standard");
            r.findings << make(Finding::Note, QStringLiteral("No blank: σ is the baseline noise of the lowest standard, which "
                                                             "underestimates the scatter between solutions."),
                               QStringLiteral("Measure the supporting electrolyte alone (concentration 0), three times if possible."));
        }
        if (!(d.slope > 0)) {
            r.findings << make(Finding::Stop, QStringLiteral("The peak current does not grow with the concentration."),
                               QStringLiteral("Check the concentrations entered and that the files belong to one series."));
            return done();
        }
        d.lod = 3 * d.sigma / d.slope;
        d.loq = 10 * d.sigma / d.slope;
        if (d.r2 < 0.99)
            r.findings << make(Finding::Warning, QStringLiteral("The calibration is not straight (r² = %1).").arg(d.r2, 0, 'f', 4),
                               QStringLiteral("Look at the plot: leave out a point that is clearly off, or the highest ones if the line bends."));
        else if (x.size() >= 5 && rg::curved(x, y, 0, int(x.size()) - 1))
            r.findings << make(Finding::Warning, QStringLiteral("The calibration bends: the response is not linear over the whole range "
                                                                "(saturation or adsorption at high concentration)."),
                               QStringLiteral("Use the linear part only (remove the highest standards)."));
        if (l.interceptErr > 0 && std::abs(d.intercept) > 3 * l.interceptErr && std::isfinite(d.sigma) && std::abs(d.intercept) > 3 * d.sigma)
            r.findings << make(Finding::Note, QStringLiteral("The line does not pass through zero (intercept %1 %2): the blank gives a "
                                                             "signal, or the baseline is drawn differently at low concentration.")
                                                  .arg(scaled({}, d.intercept, 0, "A").value, 0, 'g', 3).arg(scaled({}, d.intercept, 0, "A").unit));
        double minStd = INFINITY;
        for (double c : distinct)
            if (c > 0) minStd = std::min(minStd, c);
        if (std::isfinite(d.lod) && d.lod > minStd)
            r.findings << make(Finding::Warning, QStringLiteral("The lowest standard (%1 %2) lies below the detection limit.").arg(minStd).arg(cu),
                               QStringLiteral("Use higher standards, or reduce the noise (more pulses, longer pulse, shielded cell)."));
        else if (std::isfinite(d.lod) && d.lod < minStd / 10)
            r.findings << make(Finding::Note, QStringLiteral("The detection limit is extrapolated far below the lowest standard (%1 %2).").arg(minStd).arg(cu),
                               QStringLiteral("Confirm it with a standard near the detection limit."));
        r.findings << make(Finding::Note, QStringLiteral("LOD = 3σ/slope and LOQ = 10σ/slope, σ from %1.").arg(d.sigmaFrom));
        if (!std::isfinite(d.sigma)) r.findings << make(Finding::Warning, QStringLiteral("No noise estimate: no detection limit."));
        // For normal replicate blanks, their sample variance is independent of
        // their mean, which is the only blank statistic entering the slope.
        // For baseline noise, use one degree of freedom per nonoverlapping difference.
        const double ratioRelErr = noiseDf > 0 ? std::hypot(d.slopeErr / d.slope, 1 / std::sqrt(2 * noiseDf)) : kNaN;
        if (std::isfinite(d.lod)) r.values << Quantity{QStringLiteral("Limit of detection (3σ/slope)"), cu, d.lod, d.lod * ratioRelErr};
        const Quantity sl = scaled({}, d.slope, d.slopeErr, QStringLiteral("A"));
        r.values << Quantity{QStringLiteral("Sensitivity (slope)"), sl.unit + QStringLiteral("/") + cu, sl.value, sl.error};
        if (std::isfinite(d.loq)) r.values << Quantity{QStringLiteral("Limit of quantification (10σ/slope)"), cu, d.loq, d.loq * ratioRelErr};
        r.values << Quantity{QStringLiteral("r² of the calibration"), QString(), d.r2, 0};
        r.values << Quantity{QStringLiteral("Peak potential (median)"), QStringLiteral("V"), eRef, 0};
    } else {
        if (nf > 1 || !distinct.isEmpty())
            r.findings << make(Finding::Note, QStringLiteral("A calibration needs three or more different concentrations (%1 entered).").arg(distinct.size()),
                               QStringLiteral("Enter the concentration of each file in the table; 0 for a blank."));
        const PulsePeak &p = d.peaks.first();
        r.values << scaled(QStringLiteral("Peak current"), p.ip, std::isfinite(p.noise) ? p.noise : 0, QStringLiteral("A"));
        r.values << Quantity{QStringLiteral("Peak potential"), QStringLiteral("V"), p.ep, 0};
        if (std::isfinite(p.halfWidth)) r.values << Quantity{QStringLiteral("Width at half height"), QStringLiteral("mV"), p.halfWidth * 1e3, 0};
    }
    return done();
}

}  // namespace echem
