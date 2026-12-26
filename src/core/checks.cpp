#include "core/checks.h"

#include <QLocale>
#include <algorithm>
#include <cmath>

namespace echem {

static constexpr double kPi = 3.14159265358979323846;

bool blocks(const Findings &f) {
    return std::any_of(f.begin(), f.end(), [](const Finding &x) { return x.level == Finding::Stop; });
}

Findings joinRepeated(const Findings &f) {
    const QString colon = QStringLiteral(": ");
    Findings out;
    QVector<QStringList> names;   // of each finding in out
    QStringList rest;
    for (const Finding &x : f) {
        const int c = int(x.text.indexOf(colon));
        const QString name = c > 0 ? x.text.left(c) : QString(), text = c > 0 ? x.text.mid(c + 2) : x.text;
        int k = 0;
        while (k < out.size() && !(c > 0 && !names[k].isEmpty() && rest[k] == text && out[k].level == x.level && out[k].advice == x.advice)) ++k;
        if (k == out.size()) {
            out << x;
            names << (c > 0 ? QStringList{name} : QStringList());
            rest << text;
        } else if (!names[k].contains(name)) {
            names[k] << name;
        }
    }
    for (int k = 0; k < out.size(); ++k)
        if (names[k].size() > 1) out[k].text = names[k].join(QStringLiteral(", ")) + colon + rest[k];
    return out;
}

QString levelName(Finding::Level l) {
    switch (l) {
    case Finding::Note: return QStringLiteral("Note");
    case Finding::Warning: return QStringLiteral("Warning");
    case Finding::Stop: return QStringLiteral("Not reportable");
    }
    return {};
}

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }

QString hz(double f) {
    if (f >= 1e6) return QStringLiteral("%1 MHz").arg(f / 1e6, 0, 'g', 3);
    if (f >= 1e3) return QStringLiteral("%1 kHz").arg(f / 1e3, 0, 'g', 3);
    if (f >= 1) return QStringLiteral("%1 Hz").arg(f, 0, 'g', 3);
    return QStringLiteral("%1 mHz").arg(f * 1e3, 0, 'g', 3);
}

QString amps(double a) {
    const double x = std::abs(a);
    if (x >= 1) return QStringLiteral("%1 A").arg(a, 0, 'g', 3);
    if (x >= 1e-3) return QStringLiteral("%1 mA").arg(a * 1e3, 0, 'g', 3);
    if (x >= 1e-6) return QStringLiteral("%1 µA").arg(a * 1e6, 0, 'g', 3);
    if (x >= 1e-9) return QStringLiteral("%1 nA").arg(a * 1e9, 0, 'g', 3);
    return QStringLiteral("%1 pA").arg(a * 1e12, 0, 'g', 3);
}

QString pct(double f) { return QStringLiteral("%1 %").arg(f * 100, 0, 'f', f < 0.1 ? 1 : 0); }
}  // namespace

// ------------------------------------------------------------------ spectra

Findings checkSpectrum(const EisData &e, const KkResult &kk) {
    Findings out;
    for (const QString &a : e.meta.assumptions) out << make(Finding::Note, a);
    if (e.meta.aborted) out << make(Finding::Stop, QStringLiteral("This measurement was stopped before its end: the data are incomplete. Measure again."));
    const Spectrum &s = e.s;
    const int n = int(s.freq.size());
    if (n == 0) {
        out << make(Finding::Stop, QStringLiteral("The file holds no impedance points."));
        return out;
    }
    const auto [fminIt, fmaxIt] = std::minmax_element(s.freq.begin(), s.freq.end());
    const double fmin = *fminIt, fmax = *fmaxIt;
    const int distinct = distinctFrequencies(s.freq);
    if (distinct < 10)
        out << make(Finding::Warning, (distinct < n ? QStringLiteral("Only %1 different frequencies.") : QStringLiteral("Only %1 points.")).arg(distinct),
                    QStringLiteral("Measure at least 5 points per decade over the frequency range."));
    else if (fmax > fmin && distinct / std::log10(fmax / fmin) < 4.5)
        out << make(Finding::Note, QStringLiteral("Fewer than 5 points per decade."),
                    QStringLiteral("Use 5–10 points per decade so arcs are well defined for fitting."));

    if (!kk.strays.isEmpty()) {
        QStringList at;
        for (int i : kk.strays) at << hz(s.freq[i]);
        at.removeDuplicates();
        const bool one = kk.strays.size() == 1;
        out << make(Finding::Warning,
                    (one ? QStringLiteral("The point at %1 does not fit the rest of the spectrum. It is left out of fits, the "
                                          "Kramers–Kronig check and the relaxation times.")
                         : QStringLiteral("The points at %1 do not fit the rest of the spectrum. They are left out of fits, the "
                                          "Kramers–Kronig check and the relaxation times."))
                        .arg(at.join(QStringLiteral(", "))),
                    QStringLiteral("One wrong point is usually a range change or a disturbance; the other points are valid. "
                                   "Measure again if it returns at the same frequency."));
    }

    // Kramers-Kronig
    const int kkBad = kk.bad - int(kk.strays.size());   // apart from the points named above
    if (!kk.ok) {
        out << make(Finding::Note, QStringLiteral("The Kramers–Kronig check could not be done (too few points)."));
    } else if (kkBad == 0) {
        out << make(Finding::Note, QStringLiteral("Kramers–Kronig check passed: the spectrum is consistent (mean residual %1, limit %2%3).")
                                        .arg(pct(kk.meanAbs), pct(kk.limit), kk.limit > KkResult::badLimit ? QStringLiteral(" from the noise") : QString()));
    } else {
        double lo = 1e300, hi = 0;
        double lowest = 1e300, highest = 0;   // the ends of what the check judged
        for (int i = 0; i < n; ++i)
            if (!kk.strays.contains(i)) lowest = std::min(lowest, s.freq[i]), highest = std::max(highest, s.freq[i]);
        int inLow = 0, inHigh = 0;   // failing points in the lower and upper half of the log-frequency range
        const double l0 = std::log10(fmin), span = std::log10(fmax) - l0;
        for (int i = 0; i < n; ++i)
            if (!kk.strays.contains(i) && kk.fails(i)) {
                lo = std::min(lo, s.freq[i]);
                hi = std::max(hi, s.freq[i]);
                const double pos = span > 0 ? (std::log10(s.freq[i]) - l0) / span : 0.5;
                if (pos < 0.5) ++inLow;
                if (pos > 0.5) ++inHigh;
            }
        const double share = double(kkBad) / n;
        QString where, why, advice;
        bool atEnd = true;   // failures at one end can be left out of fits; spread ones cannot
        if (inLow >= 0.8 * kkBad && lo <= lowest * 1.001) {
            where = QStringLiteral("at the low-frequency end (below %1)").arg(hz(hi * 1.01));
            why = QStringLiteral("The cell changed while the slow points were measured (drift, e.g. a film growing or the "
                                 "cell not yet at rest).");
            advice = QStringLiteral("Leave these points out of fits. Next time, rest the cell until its open-circuit "
                                    "potential is stable, or stop the sweep at a higher frequency.");
        } else if (inHigh >= 0.8 * kkBad && hi >= highest * 0.999) {
            where = QStringLiteral("at the high-frequency end (above %1)").arg(hz(lo * 0.99));
            why = QStringLiteral("At high frequencies the cables and the instrument's bandwidth distort the spectrum.");
            advice = QStringLiteral("Leave these points out of fits; use short leads.");
        } else {
            atEnd = false;
            where = QStringLiteral("between %1 and %2").arg(hz(lo), hz(hi));
            why = QStringLiteral("Noise, a non-linear response (amplitude too large) or a change in the cell during the "
                                 "measurement.");
            advice = QStringLiteral("Look at the marked points; repeat the measurement if they matter for the result.");
        }
        out << make(Finding::Warning,
                    QStringLiteral("%1 of %2 points fail the Kramers–Kronig check %3 (residual above %4). %5")
                        .arg(kkBad).arg(n).arg(where, pct(kk.limit) + (kk.limit > KkResult::badLimit ? QStringLiteral(", set by the noise") : QString()), why),
                    advice);
        if (share > 0.3 && !atEnd)
            out << make(Finding::Stop, QStringLiteral("A large part of the spectrum (%1) is inconsistent: results from it are unreliable.").arg(pct(share)),
                        QStringLiteral("Repeat the measurement after the cell has settled."));
    }

    // AC current
    if (e.vacRms > 0) {
        double iMin = 1e300;
        int below10p = 0, below1n = 0;
        for (int i = 0; i < n; ++i) {
            if (std::abs(s.z[i]) == 0) continue;   // a dropout, named above
            const double iac = e.vacRms / std::abs(s.z[i]);
            iMin = std::min(iMin, iac);
            if (iac < 10e-12) ++below10p;
            if (iac < 1e-9) ++below1n;
        }
        if (below10p > 0)
            out << make(Finding::Warning,
                        QStringLiteral("At %1 points the AC current was below 10 pA (smallest %2): too small to measure "
                                       "reliably; those points mostly show noise and the cables.")
                            .arg(below10p).arg(amps(iMin)),
                        QStringLiteral("Use a larger electrode area or a thinner sample, a larger amplitude, and a Faraday cage."));
        else if (below1n > 0)
            out << make(Finding::Note,
                        QStringLiteral("At %1 points the AC current was below 1 nA (smallest %2): sensitive to noise.")
                            .arg(below1n).arg(amps(iMin)),
                        QStringLiteral("Measure inside a Faraday cage."));
        if (e.vacRms > 0.0105)
            out << make(Finding::Note,
                        QStringLiteral("AC amplitude %1 mV rms: larger than the usual 5–10 mV.").arg(e.vacRms * 1e3, 0, 'g', 3),
                        QStringLiteral("Electrode reactions respond non-linearly to large amplitudes; keep 5–10 mV unless "
                                       "the cell has blocking electrodes only."));
    }

    // cables: stray capacitance (high |Z|) and inductance (low |Z|) at high frequency
    double strayFrom = 0;
    int stray = 0;
    for (int i = 0; i < n; ++i) {
        const double zs = 1 / (2 * kPi * s.freq[i] * kStrayCapacitance);
        if (std::abs(s.z[i]) > 0.1 * zs) {
            ++stray;
            strayFrom = strayFrom == 0 ? s.freq[i] : std::min(strayFrom, s.freq[i]);
        }
    }
    if (stray > 0)
        out << make(Finding::Warning,
                    QStringLiteral("At %1 points (from %2 up) |Z| is within a factor 10 of the cables' own impedance "
                                   "(about 20 pF): those points show the cables and cell holder more than the sample.")
                        .arg(stray).arg(hz(strayFrom)),
                    QStringLiteral("Leave them out of fits. For high-impedance samples use short shielded leads and a "
                                   "Faraday cage, or a sample with lower resistance (thinner, larger area)."));
    {
        int top = int(std::max_element(s.freq.begin(), s.freq.end()) - s.freq.begin());
        if (s.z[top].imag() > 0 && std::abs(s.z[top]) < 100)
            out << make(Finding::Note,
                        QStringLiteral("The highest frequencies are inductive (Z'' > 0): the inductance of the cables."),
                        QStringLiteral("The resistance is read where −Z'' crosses zero; fits should start below the "
                                       "inductive points or include an L element."));
    }

    // overloads recorded by the instrument
    if (e.fraOverloads > 0)
        out << make(Finding::Warning,
                    QStringLiteral("The instrument reported overloads in %1 of %2 measurement cycles.")
                        .arg(e.fraOverloads).arg(e.fraPoints),
                    QStringLiteral("Points measured during an overload may be wrong. Check the current range and the "
                                   "\"estimated Z\" setting; repeat with the same settings on the dummy cell to see if "
                                   "the instrument or the cell is the cause."));

    // Gamry "estimated Z"
    if (e.zGuess > 0) {
        int first = 0;   // the first measured point
        if (!e.time.isEmpty())
            first = int(std::min_element(e.time.begin(), e.time.end()) - e.time.begin());
        const double ratio = std::abs(s.z[first]) / e.zGuess;
        if (ratio > 10 || ratio < 0.1)
            out << make(Finding::Note,
                        QStringLiteral("The \"estimated Z\" setting (%1 Ω) was %2 times off the measured |Z| at the start "
                                       "(%3 Ω); the first points may have started in the wrong current range.")
                            .arg(e.zGuess, 0, 'g', 3).arg(ratio > 1 ? ratio : 1 / ratio, 0, 'g', 2)
                            .arg(std::abs(s.z[first]), 0, 'g', 3),
                        QStringLiteral("Set it near the expected |Z| at the starting frequency."));
    }

    // open-circuit potential before the measurement
    if (e.ocvT.size() >= 5) {
        const int k0 = e.ocvT.last() - e.ocvT.first() < 60 ? 0 : int(e.ocvT.size() * 0.7);   // short records: all of it
        double st = 0, sv = 0, stt = 0, stv = 0;
        int m = 0;
        for (int i = k0; i < e.ocvT.size(); ++i) {
            if (!std::isfinite(e.ocvT[i]) || !std::isfinite(e.ocvV[i])) continue;
            st += e.ocvT[i], sv += e.ocvV[i], stt += e.ocvT[i] * e.ocvT[i], stv += e.ocvT[i] * e.ocvV[i];
            ++m;
        }
        const double d = m * stt - st * st;
        if (m >= 5 && d > 0) {
            // the slope and its standard error; Gamry's record is often only 10 s, where noise alone gives a slope
            const double b = (m * stv - st * sv) / d, a = (sv - b * st) / m;
            double ss = 0;
            for (int i = k0; i < e.ocvT.size(); ++i)
                if (std::isfinite(e.ocvT[i]) && std::isfinite(e.ocvV[i])) ss += std::pow(e.ocvV[i] - a - b * e.ocvT[i], 2);
            const double se = std::sqrt(ss / (m - 2) / ((stt - st * st / m)));
            const double slope = b * 60e3;   // mV/min
            if (std::abs(slope) > 1 && std::abs(b) > 3 * se)
                out << make(Finding::Warning,
                            QStringLiteral("The open-circuit potential was still changing by %1 mV/min when the "
                                           "measurement started: the cell had not settled.")
                                .arg(slope, 0, 'f', 1),
                            QStringLiteral("Rest the cell longer before measuring (until the drift is below 1 mV/min)."));
        }
    }
    return out;
}

// ------------------------------------------------------------------ fits

Findings checkFit(const Circuit &c, const FitResult &r) {
    Findings out;
    Q_UNUSED(c);
    if (!r.ok) {
        out << make(Finding::Stop, QStringLiteral("The fit failed: %1.").arg(r.message),
                    QStringLiteral("Try other starting values, a narrower frequency range or a simpler circuit."));
        return out;
    }
    if (r.meanError > 0.10)
        out << make(Finding::Stop,
                    QStringLiteral("The circuit does not describe the data (mean deviation %1).").arg(pct(r.meanError)),
                    QStringLiteral("Choose a circuit that matches the shape (count the arcs and tails), or limit the "
                                   "frequency range to the part the circuit is meant for."));
    else if (r.meanError > 0.03)
        out << make(Finding::Warning,
                    QStringLiteral("The circuit describes the data only roughly (mean deviation %1).").arg(pct(r.meanError)),
                    QStringLiteral("Look at where the fitted line leaves the points; a missing element or a range that "
                                   "includes drifting points are the usual causes."));
    if (!r.determined)
        out << make(Finding::Stop, QStringLiteral("Some parameters cannot be told apart by the data: their uncertainties are undefined."),
                    QStringLiteral("Fix one of them (tick Fixed) or use a simpler circuit."));
    else if (!r.message.isEmpty())
        out << make(Finding::Warning, r.message.left(1).toUpper() + r.message.mid(1) + QLatin1Char('.'));
    if (r.determined && !r.unique) {
        double alt = 0, now = 0;
        for (int k = 0; k < r.params.size() && k < r.altValues.size(); ++k)
            if (r.params[k].name == r.altParam) {
                alt = r.altValues[k];
                now = r.params[k].value;
            }
        out << make(Finding::Stop,
                    QStringLiteral("Another set of values fits as well (χ² within %1 %): %2 = %3 Ω instead of %4 Ω. The data do "
                                   "not decide between them.")
                        .arg(std::abs(r.altChi2 / r.chi2 - 1) * 100, 0, 'f', 1)
                        .arg(r.altParam)
                        .arg(alt, 0, 'g', 3)
                        .arg(now, 0, 'g', 3),
                    QStringLiteral("Do not report these values. Use a simpler circuit, fix a value known from another "
                                   "measurement, or measure over a wider frequency range."));
    }
    if (!r.converged)
        out << make(Finding::Stop, QStringLiteral("The fit stopped at its iteration limit without settling."),
                    QStringLiteral("Try other starting values (edit a parameter), a narrower range or a simpler circuit."));
    for (const Parameter &p : r.params) {
        if (p.fixed) continue;
        if (p.atLimit) {
            if (p.kind == Parameter::Exponent && p.value > 0.9)
                out << make(Finding::Warning,
                            QStringLiteral("%1 reached its upper limit (%2): the element acts as an ideal capacitor; "
                                           "the uncertainties of the other values hold with %1 at 1.")
                                .arg(p.name).arg(p.value, 0, 'f', 3),
                            QStringLiteral("Replace the Q element with a C."));
            else
                out << make(Finding::Stop,
                            QStringLiteral("%1 ran to the edge of its range (%2): the element is probably not needed.")
                                .arg(p.name).arg(p.value, 0, 'g', 3),
                            QStringLiteral("Remove it from the circuit."));
            continue;
        }
        if (!r.determined) continue;   // undetermined as a whole: said once above
        if (p.kind == Parameter::Positive) {
            if (p.value < 1e-9 && p.unit == QStringLiteral("Ω"))
                out << make(Finding::Warning, QStringLiteral("%1 went to zero: the element is not needed.").arg(p.name),
                            QStringLiteral("Remove it from the circuit."));
            else if (p.value > 1e12 && p.unit == QStringLiteral("Ω"))
                out << make(Finding::Warning, QStringLiteral("%1 went to infinity: the element is not needed.").arg(p.name),
                            QStringLiteral("Remove it from the circuit."));
            else if (!(p.error <= 0.5 * p.value))
                out << make(Finding::Stop,
                            QStringLiteral("%1 is not determined by the data (±%2).").arg(p.name, pct(p.error / p.value)),
                            QStringLiteral("Do not report it. Widen the frequency range, or fix or remove a parameter."));
        } else if (p.kind == Parameter::Exponent) {
            if (!(p.error <= 0.1))
                out << make(Finding::Stop, QStringLiteral("%1 is not determined by the data (±%2).").arg(p.name).arg(p.error, 0, 'f', 2),
                            QStringLiteral("Widen the frequency range, or fix or remove a parameter."));
            else if (p.value < 0.5)
                out << make(Finding::Note,
                            QStringLiteral("%1 = %2: below 0.5 the element behaves more like diffusion than a capacitance.")
                                .arg(p.name).arg(p.value, 0, 'f', 2),
                            QStringLiteral("Consider a Warburg element instead."));
        }
    }
    return out;
}

// ------------------------------------------------------------------ curves

Findings checkCurve(const Curve &c) {
    Findings out;
    for (const QString &a : c.meta.assumptions) out << make(Finding::Note, a);
    if (c.meta.aborted) out << make(Finding::Stop, QStringLiteral("This measurement was stopped before its end: the data are incomplete. Measure again."));
    const int n = int(c.i.size());
    if (n == 0) {
        out << make(Finding::Stop, QStringLiteral("The file holds no points."));
        return out;
    }
    // overloads, and whether they sit at a current-range change
    int over = 0, atChange = 0, first = 0;
    for (int j = 0; j < n && j < c.over.size(); ++j) {
        const QString &o = c.over[j];
        if (!(o.size() > 8 && (o[4] != '.' || o[5] != '.' || o[8] != '.'))) continue;
        ++over;
        if (j == 0) {
            ++first;
            continue;
        }
        const bool change = c.range.size() == n && ((j > 0 && c.range[j - 1] != c.range[j]) || (j + 1 < n && c.range[j + 1] != c.range[j]));
        if (change) ++atChange;
    }
    if (over > 0) {
        const int steady = over - atChange - first;
        if (atChange > 0)
            out << make(Finding::Warning,
                        QStringLiteral("%1 points overloaded as the instrument switched current range: the current rose "
                                       "faster than the range followed, so those values are clipped.")
                            .arg(atChange),
                        QStringLiteral("Leave the marked points out. Next time start in a higher current range (\"max "
                                       "current\"), or use a fixed range, or scan more slowly."));
        if (steady > 0)
            out << make(Finding::Warning,
                        QStringLiteral("%1 points overloaded on a steady current range: sudden current spikes from the "
                                       "cell (e.g. breakdown or a short circuit) or a fault.")
                            .arg(steady),
                        QStringLiteral("Look at where they occur. If a resistor or the dummy cell also gives them, the "
                                       "instrument needs service."));
        if (first > 0)
            out << make(Finding::Note, QStringLiteral("The first point overloaded (switching on)."),
                        QStringLiteral("Leave it out."));
    }
    // clipping (files without overload flags): the current pinned at exactly the same largest value; not for
    // experiments that control the current, where a constant current is the point
    const QString x = c.meta.experiment.toUpper();
    const bool currentControlled = x.contains(QLatin1String("CHRONOP")) || x.contains(QLatin1String("GALVANO"))
                                   || x.contains(QLatin1String("PWR")) || x.contains(QLatin1String("CHARGE"));
    double imax = 0;
    for (double v : c.i) imax = std::max(imax, std::abs(v));
    if (!currentControlled && c.over.isEmpty() && imax > 0) {
        int run = 0, longest = 0, atMax = 0;
        for (int k = 0; k < n; ++k) {
            const bool pinned = std::abs(c.i[k]) == imax;
            atMax += pinned;
            run = pinned ? run + 1 : 0;
            longest = std::max(longest, run);
        }
        if (longest >= 5 && atMax < n / 2)
            out << make(Finding::Warning,
                        QStringLiteral("The current is pinned at exactly %1 for %2 points in a row: the signal clipped.")
                            .arg(amps(imax)).arg(longest),
                        QStringLiteral("Raise the current range and repeat."));
    }
    return out;
}

int trimPoorEnds(const Spectrum &s, const QVector<cplx> &zFit, double *fmin, double *fmax) {
    QVector<int> idx;   // the points in range, by frequency
    for (int i = 0; i < s.freq.size() && i < zFit.size(); ++i)
        if (s.freq[i] >= *fmin * 0.999 && s.freq[i] <= *fmax * 1.001) idx << i;
    const int n = int(idx.size());
    if (n < 8) return 0;
    std::sort(idx.begin(), idx.end(), [&](int a, int b) { return s.freq[a] < s.freq[b]; });
    QVector<double> dev(n);
    for (int k = 0; k < n; ++k) dev[k] = std::abs(zFit[idx[k]] - s.z[idx[k]]) / std::max(std::abs(s.z[idx[k]]), 1e-300);
    QVector<double> sorted = dev;
    std::sort(sorted.begin(), sorted.end());
    const double median = sorted[n / 2], limit = std::max(0.05, 3 * median);
    int a = 0, b = n - 1;
    const int most = n / 4;
    while (b - a > n - 1 - most && (dev[a] > limit || dev[b] > limit)) {
        if (dev[b] >= dev[a]) --b;
        else ++a;
    }
    // only a run at an end: a point that fits well before a failing one stays out too (the run is cut at its start)
    *fmin = s.freq[idx[a]];
    *fmax = s.freq[idx[b]];
    return a + n - 1 - b;
}

int autoFitRange(const Spectrum &s, const KkResult &kk, double *fmin, double *fmax) {
    const int n = int(s.freq.size());
    if (n == 0) return 0;
    QVector<int> idx(n);
    for (int i = 0; i < n; ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&](int a, int b) { return s.freq[a] < s.freq[b]; });
    auto bad = [&](int i) {
        const bool kkBad = kk.ok && kk.fails(i);
        const bool stray = std::abs(s.z[i]) > 0.1 / (2 * kPi * s.freq[i] * kStrayCapacitance);
        return kkBad || stray;
    };
    int a = 0, b = n - 1;
    while (a < b && bad(idx[a])) ++a;
    while (b > a && bad(idx[b])) --b;
    if (b - a < 4) a = 0, b = n - 1;   // too little left: use everything
    *fmin = s.freq[idx[a]];
    *fmax = s.freq[idx[b]];
    return a + n - 1 - b;
}

}  // namespace echem
