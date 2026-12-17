#include "core/cycling.h"

#include <QMap>
#include <algorithm>
#include <cmath>

namespace echem {

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }

double median(QVector<double> v) {
    if (v.isEmpty()) return kNaN;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

struct Line { double slope = kNaN, intercept = kNaN, slopeErr = kNaN; };
Line fitLine(const QVector<double> &x, const QVector<double> &y) {
    Line l;
    const int n = int(x.size());
    if (n < 3) return l;
    double mx = 0, my = 0;
    for (int k = 0; k < n; ++k) mx += x[k], my += y[k];
    mx /= n, my /= n;
    double sxx = 0, sxy = 0;
    for (int k = 0; k < n; ++k) sxx += (x[k] - mx) * (x[k] - mx), sxy += (x[k] - mx) * (y[k] - my);
    if (!(sxx > 0)) return l;
    l.slope = sxy / sxx;
    l.intercept = my - l.slope * mx;
    double ss = 0;
    for (int k = 0; k < n; ++k) ss += std::pow(y[k] - l.intercept - l.slope * x[k], 2);
    l.slopeErr = std::sqrt(ss / (n - 2) / sxx);
    return l;
}

QString hours(double s) {
    if (s < 3600) return QStringLiteral("%1 min").arg(s / 60, 0, 'f', 0);
    if (s < 3 * 86400) return QStringLiteral("%1 h").arg(s / 3600, 0, 'f', 1);
    return QStringLiteral("%1 days").arg(s / 86400, 0, 'f', 1);
}

// one run of a step: records a..b
struct Run { int a = 0, b = 0; CycStep kind = CycStep::Other; int cycle = 0; };
QVector<Run> runs(const CyclerData &d) {
    QVector<Run> out;
    const int n = d.size();
    for (int k = 0; k < n; ++k) {
        const int sc = k < d.stepCount.size() ? d.stepCount[k] : 0;
        const bool same = !out.isEmpty() && (d.stepCount.size() == n ? d.stepCount[out.last().b] == sc
                                                                       : d.step[out.last().b] == d.step[k] && d.kind[out.last().b] == d.kind[k]);
        if (same) out.last().b = k;
        else out << Run{k, k, d.kind[k], d.cycle[k]};
    }
    return out;
}
}  // namespace

Result cycling(const CyclingInput &in, CyclingDetail *detail) {
    Result r;
    CyclingDetail det;
    const CyclerData &d = in.data;
    for (const QString &a : d.assumptions) r.findings << make(Finding::Note, a);
    const int n = d.size();
    if (n < 2 || d.cycle.size() != n || d.kind.size() != n || d.i.size() != n) {
        r.findings << make(Finding::Stop, QStringLiteral("No cycling data in this file."));
        if (detail) *detail = det;
        return r;
    }
    det.massG = in.massG > 0 ? in.massG : d.activeMassG;
    const QVector<Run> rs = runs(d);

    // ---- per cycle: the charge and discharge passed, energies, currents
    QMap<int, CycleRow> rows;
    QMap<int, bool> sawCharge, sawDischarge, firstSet;
    for (const Run &u : rs) {
        const bool ch = isCharge(u.kind), dis = isDischarge(u.kind);
        if (!ch && !dis) continue;
        CycleRow &row = rows[u.cycle];
        row.cycle = u.cycle;
        if (!firstSet.value(u.cycle)) {
            row.chargeFirst = ch;
            row.tStart = d.t[u.a];
            firstSet[u.cycle] = true;
        }
        row.tEnd = d.t[u.b];
        double q = 0, e = 0, maxI = 0;
        for (int k = u.a; k <= u.b; ++k) {
            q = std::max(q, std::abs(ch ? d.qCharge.value(k) : d.qDischarge.value(k)));
            e = std::max(e, std::abs(ch ? d.eCharge.value(k) : d.eDischarge.value(k)));
            maxI = std::max(maxI, std::abs(d.i[k]));
        }
        // the constant-current part: within 5 % of the step's largest current
        QVector<double> cc;
        double qCv = 0;
        for (int k = u.a; k <= u.b; ++k) {
            if (std::abs(d.i[k]) >= 0.95 * maxI) cc << std::abs(d.i[k]);
            else if (ch && k > u.a) qCv += std::max(0.0, std::abs(d.qCharge.value(k)) - std::abs(d.qCharge.value(k - 1)));
        }
        if (u.kind == CycStep::CvCharge) qCv = q;
        if (ch) {
            row.qCharge += q, row.eCharge += e;
            if (u.kind != CycStep::CvCharge && !cc.isEmpty()) row.iCharge = median(cc);
            row.cvShare = (std::isfinite(row.cvShare) ? row.cvShare : 0) + qCv;   // Ah for now
            sawCharge[u.cycle] = sawCharge.value(u.cycle) || q > 0;
        } else {
            row.qDischarge += q, row.eDischarge += e;
            if (u.kind != CycStep::CvDischarge && !cc.isEmpty()) row.iDischarge = median(cc);
            sawDischarge[u.cycle] = sawDischarge.value(u.cycle) || q > 0;
        }
    }
    bool firstDone = false;
    for (CycleRow &row : rows) {
        if (row.qCharge <= 0 && row.qDischarge <= 0) continue;
        row.complete = sawCharge.value(row.cycle) && sawDischarge.value(row.cycle);
        row.cvShare = row.qCharge > 0 && std::isfinite(row.cvShare) ? row.cvShare / row.qCharge : kNaN;
        row.vCharge = row.qCharge > 0 && row.eCharge > 0 ? row.eCharge / row.qCharge : kNaN;
        row.vDischarge = row.qDischarge > 0 && row.eDischarge > 0 ? row.eDischarge / row.qDischarge : kNaN;
        if (row.complete) {
            const double qin = row.chargeFirst ? row.qCharge : row.qDischarge, qout = row.chargeFirst ? row.qDischarge : row.qCharge;
            const double ein = row.chargeFirst ? row.eCharge : row.eDischarge, eout = row.chargeFirst ? row.eDischarge : row.eCharge;
            row.ce = qin > 0 ? qout / qin : kNaN;
            row.ee = ein > 0 && eout > 0 ? eout / ein : kNaN;
        }
        if (!firstDone) det.chargeFirst = row.chargeFirst, firstDone = true;
        det.rows << row;
    }
    // the last cycle: still running, or cut short (its second half far below the cycle before): not a cycle to report
    if (det.rows.size() >= 1 && det.rows.last().complete) {
        CycleRow &l = det.rows.last();
        const double out = l.chargeFirst ? l.qDischarge : l.qCharge;
        double prev = 0;
        for (int k = int(det.rows.size()) - 2; k >= 0 && prev <= 0; --k)
            if (det.rows[k].complete) prev = det.rows[k].chargeFirst ? det.rows[k].qDischarge : det.rows[k].qCharge;
        if (in.running) {
            l.complete = false;
            l.ce = l.ee = kNaN;
        } else if (prev > 0 && out < 0.9 * prev) {
            l.complete = false;
            l.ce = l.ee = kNaN;
            r.findings << make(Finding::Note, QStringLiteral("The last cycle (%1) ends early, part-way through its second half: it is "
                                                             "left out.").arg(l.cycle));
        }
    }
    QVector<int> complete;
    for (int k = 0; k < det.rows.size(); ++k)
        if (det.rows[k].complete) complete << k;
    if (complete.isEmpty()) {
        r.findings << make(Finding::Stop, QStringLiteral("No complete cycle (a charge and a discharge) in this file."),
                           QStringLiteral("Open a file with at least one full cycle."));
        if (detail) *detail = det;
        return r;
    }

    // the capacity that counts: what comes back out (the second half of each cycle)
    auto cap = [&](const CycleRow &row) { return row.chargeFirst ? row.qDischarge : row.qCharge; };
    auto firstHalfI = [&](const CycleRow &row) { return row.chargeFirst ? row.iDischarge : row.iCharge; };
    const QString outName = det.chargeFirst ? QStringLiteral("discharge") : QStringLiteral("charge");

    // ---- rate steps: the current changes by more than 15 % from one complete cycle to the next
    for (int j = 1; j < complete.size(); ++j) {
        const double a = firstHalfI(det.rows[complete[j - 1]]), b = firstHalfI(det.rows[complete[j]]);
        if (a > 0 && b > 0 && std::abs(b / a - 1) > 0.15) det.rateBreaks << det.rows[complete[j]].cycle;
    }

    // ---- reference and retention
    int ref = -1;
    if (in.referenceCycle > 0)
        for (int k : complete)
            if (det.rows[k].cycle == in.referenceCycle) ref = k;
    if (ref < 0) {
        if (in.referenceCycle > 0)
            r.findings << make(Finding::Warning, QStringLiteral("Cycle %1 is not a complete cycle: retention is relative to the "
                                                                "first complete cycle.").arg(in.referenceCycle));
        ref = complete.first();
    }
    det.referenceCycle = det.rows[ref].cycle;
    const double qRef = cap(det.rows[ref]);
    // retention compares cycles at the reference cycle's current only (in a rate test the others measure the rate)
    const double iRef = firstHalfI(det.rows[ref]);
    auto atRefRate = [&](const CycleRow &row) {
        const double x = firstHalfI(row);
        return !(iRef > 0) || !(x > 0) || std::abs(x / iRef - 1) <= 0.15;
    };
    for (CycleRow &row : det.rows)
        if (row.complete && qRef > 0 && atRefRate(row)) row.retention = cap(row) / qRef;

    // ---- interruptions: a pause in the records far longer than the test's rhythm
    {
        QVector<double> dts;
        for (int k = 1; k < n; ++k)
            if (d.t[k] > d.t[k - 1]) dts << d.t[k] - d.t[k - 1];
        const double typical = median(dts);
        const double limit = std::max(900.0, 30 * (std::isfinite(typical) ? typical : 30));
        for (int k = 1; k < n; ++k) {
            const double dt = d.t[k] - d.t[k - 1];
            const bool pauseStep = d.kind[k] == CycStep::Pause && d.kind[k - 1] != CycStep::Pause;
            // a long rest is a step of its own and expected; a gap inside a step or between steps is not
            if (dt > limit && !(d.kind[k] == CycStep::Rest && d.kind[k - 1] == CycStep::Rest && d.stepT.value(k) > d.stepT.value(k - 1)))
                det.gaps << CyclingDetail::Gap{d.t[k - 1], dt, d.cycle[k]};
            else if (pauseStep)
                det.gaps << CyclingDetail::Gap{d.t[k - 1], 0, d.cycle[k]};
        }
        for (const auto &g : det.gaps)
            r.findings << make(Finding::Warning,
                               g.length > 0 ? QStringLiteral("The test was interrupted for %1 in cycle %2.").arg(hours(g.length)).arg(g.cycle)
                                            : QStringLiteral("The test was paused in cycle %1.").arg(g.cycle),
                               QStringLiteral("The cell relaxes during a pause: the capacity of the next cycle or two can jump. "
                                              "Report fade over cycles away from the pause, or say where it was."));
    }

    // ---- efficiency
    const CycleRow &first = det.rows[complete.first()];
    if (std::isfinite(first.ce) && first.ce > 1.05)
        r.findings << make(Finding::Warning,
                           QStringLiteral("First-cycle coulombic efficiency %1 %: more charge came out than went in, so the cell "
                                          "was not empty (or full) when the cycle started.").arg(first.ce * 100, 0, 'f', 0),
                           QStringLiteral("Do not report this first-cycle efficiency; start the test from a defined state of "
                                          "charge."));
    else if (std::isfinite(first.ce))
        r.findings << make(Finding::Note,
                           QStringLiteral("First-cycle coulombic efficiency %1 %").arg(first.ce * 100, 0, 'f', 1) +
                               (first.ce < 0.9 ? QStringLiteral(": charge lost to forming the surface layer (SEI) and to "
                                                                "irreversible reactions, normal for a new cell.")
                                               : QStringLiteral(".")));
    {
        QVector<double> later;
        for (int j = 1; j < complete.size(); ++j)
            if (std::isfinite(det.rows[complete[j]].ce)) later << det.rows[complete[j]].ce;
        const double mce = median(later);
        int over = 0;
        for (double c : later) over += c > 1.005;
        if (later.size() >= 3 && over > later.size() / 2)
            r.findings << make(Finding::Warning,
                               QStringLiteral("Coulombic efficiency above 100 % (median %1 %): more charge comes out than went in.")
                                   .arg(mce * 100, 0, 'f', 2),
                               QStringLiteral("Common causes: a cycle counted from discharge to charge for a cell that starts "
                                              "charged, a shuttle reaction, or a current offset in the channel. Check which half "
                                              "starts the cycle."));
        else if (later.size() >= 3 && mce < 0.98)
            r.findings << make(Finding::Warning,
                               QStringLiteral("Coulombic efficiency stays low (median %1 % after the first cycle): side reactions "
                                              "consume charge every cycle.").arg(mce * 100, 0, 'f', 2),
                               QStringLiteral("The cell will fade; check the electrolyte, the upper cut-off voltage and moisture."));
        else if (later.size() >= 3)
            r.findings << make(Finding::Note, QStringLiteral("Coulombic efficiency after the first cycle: median %1 %.").arg(mce * 100, 0, 'f', 2));
    }

    // ---- sudden capacity jumps (not part of a trend): more than 5 % from one cycle to the next at the same current
    for (int j = 1; j < complete.size(); ++j) {
        const CycleRow &a = det.rows[complete[j - 1]], &b = det.rows[complete[j]];
        if (det.rateBreaks.contains(b.cycle)) continue;
        const double qa = cap(a), qb = cap(b);
        if (qa > 0 && std::abs(qb / qa - 1) > 0.05 && j > 1)
            r.findings << make(Finding::Note,
                               QStringLiteral("The %1 capacity changes by %2 % from cycle %3 to %4.").arg(outName)
                                   .arg((qb / qa - 1) * 100, 0, 'f', 0).arg(a.cycle).arg(b.cycle),
                               QStringLiteral("A jump at one current usually means a pause, a temperature change or a contact "
                                              "problem, not the material."));
    }

    // ---- fade: over the last stretch at one current (from the last rate change), at least five cycles
    {
        int from = 0;
        for (int j = 0; j < complete.size(); ++j)
            if (det.rateBreaks.contains(det.rows[complete[j]].cycle)) from = j;
        if (from == 0 && complete.size() > 1 && complete.first() == 0) from = 1;   // the formation cycle left out
        QVector<double> x, y;
        for (int j = from; j < complete.size(); ++j) {
            const CycleRow &row = det.rows[complete[j]];
            if (std::isfinite(row.retention) && atRefRate(row)) x << row.cycle, y << row.retention;
        }
        if (x.size() >= 5) {
            const Line l = fitLine(x, y);
            det.fadePerCycle = -l.slope;
            det.fadeErr = l.slopeErr;
        }
        for (int k : complete)
            if (std::isfinite(det.rows[k].retention) && det.rows[k].retention < 0.8 && det.rows[k].cycle > det.referenceCycle) {
                det.cyclesTo80 = det.rows[k].cycle;
                break;
            }
        if (!det.cyclesTo80 && det.fadePerCycle > 0 && !x.isEmpty()) {
            const double lastRet = y.last();
            const double ahead = (lastRet - 0.8) / det.fadePerCycle;
            // extrapolate at most as far again as the cycles measured
            if (ahead > 0 && ahead < x.last() - x.first() + 1) det.cyclesTo80Extrapolated = int(std::ceil(x.last() + ahead));
        }
    }

    // ---- the values
    const double sc = det.massG > 0 ? 1e3 / det.massG : 1e3;   // Ah -> mAh/g or mAh
    const QString unit = det.massG > 0 ? QStringLiteral("mAh/g") : QStringLiteral("mAh");
    const CycleRow &last = det.rows[complete.last()];
    r.values << Quantity{QStringLiteral("%1 capacity, cycle %2").arg(outName.left(1).toUpper() + outName.mid(1)).arg(det.referenceCycle), unit, qRef * sc, 0};
    if (complete.size() > 1) {
        r.values << Quantity{QStringLiteral("%1 capacity, cycle %2").arg(outName.left(1).toUpper() + outName.mid(1)).arg(last.cycle), unit, cap(last) * sc, 0};
        const CycleRow *lastRef = nullptr;   // the last cycle at the reference current
        for (int k : complete)
            if (std::isfinite(det.rows[k].retention) && det.rows[k].cycle != det.referenceCycle) lastRef = &det.rows[k];
        if (lastRef)
            r.values << Quantity{QStringLiteral("Retention at cycle %1").arg(lastRef->cycle), QStringLiteral("%"), lastRef->retention * 100, 0};
    }
    if (std::isfinite(det.fadePerCycle))
        r.values << Quantity{QStringLiteral("Fade per cycle"), QStringLiteral("%"), det.fadePerCycle * 100, det.fadeErr * 100};
    if (det.cyclesTo80)
        r.values << Quantity{QStringLiteral("Cycles to 80 % retention"), QString(), double(det.cyclesTo80), 0};
    else if (det.cyclesTo80Extrapolated)
        r.values << Quantity{QStringLiteral("Cycles to 80 % retention (extrapolated)"), QString(), double(det.cyclesTo80Extrapolated), 0};
    if (std::isfinite(first.ce) && first.ce <= 1.05) r.values << Quantity{QStringLiteral("First-cycle coulombic efficiency"), QStringLiteral("%"), first.ce * 100, 0};
    if (std::isfinite(last.ee) && !(last.ce > 1.05)) r.values << Quantity{QStringLiteral("Energy efficiency, cycle %1").arg(last.cycle), QStringLiteral("%"), last.ee * 100, 0};
    if (std::isfinite(last.vCharge) && std::isfinite(last.vDischarge))
        r.values << Quantity{QStringLiteral("Voltage hysteresis, cycle %1").arg(last.cycle), QStringLiteral("V"),
                             std::abs(last.vCharge - last.vDischarge), 0};

    // a rate test: the capacity at each current (mean over its cycles, in the order run)
    if (!det.rateBreaks.isEmpty()) {
        struct Level { double i; QVector<int> cycles; double sum = 0; };
        QVector<Level> levels;
        for (int k : complete) {
            const CycleRow &row = det.rows[k];
            const double x = firstHalfI(row);
            if (!(x > 0) || row.cycle == det.rows[complete.first()].cycle) continue;   // the formation cycle apart
            Level *lv = nullptr;
            for (Level &l : levels)
                if (std::abs(x / l.i - 1) <= 0.15) lv = &l;
            if (!lv) levels << Level{x, {}, 0}, lv = &levels.last();
            lv->cycles << row.cycle;
            lv->sum += cap(row);
        }
        for (const Level &l : levels) {
            const QString cr = d.nominalAh > 0 ? QStringLiteral(" (%1 C)").arg(l.i / d.nominalAh, 0, 'g', 2) : QString();
            r.values << Quantity{QStringLiteral("Capacity at %1 mA%2 (%3 cycles)").arg(l.i * 1e3, 0, 'g', 3).arg(cr).arg(l.cycles.size()),
                                 unit, l.sum / l.cycles.size() * sc, 0};
        }
        QStringList b;
        for (int c : det.rateBreaks) b << QString::number(c);
        r.findings << make(Finding::Note,
                           QStringLiteral("The current changes at cycle %1: a rate test. Retention and fade use only the cycles at "
                                          "the reference cycle's current.").arg(b.join(QStringLiteral(", "))));
    }
    if (det.massG <= 0)
        r.findings << make(Finding::Note, QStringLiteral("No active mass: capacities are in mAh, not mAh/g."),
                           QStringLiteral("Enter the mass of active material to get specific capacities."));
    if (complete.size() < 5 && complete.size() > 1)
        r.findings << make(Finding::Note, QStringLiteral("Fewer than five complete cycles: no fade is fitted."));
    if (std::isfinite(det.fadePerCycle) && det.fadePerCycle < 0)
        r.findings << make(Finding::Note, QStringLiteral("The capacity rises over the last cycles (activation or wetting): no "
                                                         "fade yet."));
    if (detail) *detail = det;
    return r;
}

QVector<Profile> voltageProfile(const CyclerData &d, int cycle) {
    QVector<Profile> out;
    for (const Run &u : runs(d)) {
        if (u.cycle != cycle) continue;
        const bool ch = isCharge(u.kind), dis = isDischarge(u.kind);
        if (!ch && !dis) continue;
        // a CC then a CV step of the same half continue one profile
        if (out.isEmpty() || out.last().charge != ch) out << Profile{{}, {}, ch};
        Profile &p = out.last();
        const double base = p.q.isEmpty() ? 0 : p.q.last();
        for (int k = u.a; k <= u.b; ++k) {
            p.q << base + std::abs(ch ? d.qCharge.value(k) : d.qDischarge.value(k));
            p.v << d.v[k];
        }
    }
    return out;
}

QVector<Dqdv> dqdv(const CyclerData &d, int cycle, double dv) {
    QVector<Dqdv> out;
    if (!(dv > 0)) return out;
    for (const Profile &p : voltageProfile(d, cycle)) {
        if (p.q.size() < 3) continue;
        double vmin = INFINITY, vmax = -INFINITY;
        for (double v : p.v) vmin = std::min(vmin, v), vmax = std::max(vmax, v);
        const int nb = int(std::ceil((vmax - vmin) / dv));
        if (nb < 3 || nb > 100000) continue;
        QVector<double> acc(nb, 0);
        for (int k = 1; k < p.q.size(); ++k) {
            const double v0 = p.v[k - 1], v1 = p.v[k], dq = p.q[k] - p.q[k - 1];
            if (std::abs(v1 - v0) < 1e-9) continue;   // constant voltage: no dV, left out
            // the charge spread over the bins the step crosses
            const double lo = std::min(v0, v1), hi = std::max(v0, v1);
            const int b0 = std::clamp(int((lo - vmin) / dv), 0, nb - 1), b1 = std::clamp(int((hi - vmin) / dv), 0, nb - 1);
            for (int b = b0; b <= b1; ++b) {
                const double a = std::max(lo, vmin + b * dv), c = std::min(hi, vmin + (b + 1) * dv);
                if (c > a) acc[b] += dq * (c - a) / (hi - lo);
            }
        }
        Dqdv r;
        r.charge = p.charge;
        for (int b = 0; b < nb; ++b) {
            double s = 0;
            int m = 0;
            for (int j = std::max(0, b - 1); j <= std::min(nb - 1, b + 1); ++j) s += acc[j], ++m;
            r.v << vmin + (b + 0.5) * dv;
            r.dqdv << (p.charge ? 1 : -1) * s / m / dv;
        }
        out << r;
    }
    return out;
}

CyclerData joinRuns(QVector<CyclerData> parts) {
    parts.erase(std::remove_if(parts.begin(), parts.end(), [](const CyclerData &p) { return p.isEmpty(); }), parts.end());
    if (parts.isEmpty()) return {};
    std::stable_sort(parts.begin(), parts.end(), [](const CyclerData &a, const CyclerData &b) {
        return a.started.isValid() && b.started.isValid() ? a.started < b.started : false;
    });
    CyclerData o = parts.first();
    for (int p = 1; p < parts.size(); ++p) {
        const CyclerData &x = parts[p];
        double tOff = o.t.last();
        if (o.started.isValid() && x.started.isValid()) {
            const double real = o.started.msecsTo(x.started) / 1000.0;
            if (real >= o.t.last()) tOff = real;
        } else {
            o.assumptions << QStringLiteral("%1 joined straight after the previous file (no start time to place it).")
                                 .arg(x.path.section(QLatin1Char('/'), -1));
        }
        const int cOff = o.cycle.last() - (x.cycle.isEmpty() ? 1 : x.cycle.first()) + 1;
        const int sOff = o.stepCount.isEmpty() ? 0 : o.stepCount.last();
        auto cat = [](auto &dst, const auto &src) { dst += src; };
        for (int k = 0; k < x.size(); ++k) {
            o.t << x.t[k] + tOff;
            o.cycle << x.cycle[k] + cOff;
            if (k < x.stepCount.size()) o.stepCount << x.stepCount[k] + sOff;
        }
        cat(o.step, x.step);
        cat(o.kind, x.kind);
        cat(o.stepT, x.stepT);
        cat(o.v, x.v);
        cat(o.i, x.i);
        cat(o.qCharge, x.qCharge);
        cat(o.qDischarge, x.qDischarge);
        cat(o.eCharge, x.eCharge);
        cat(o.eDischarge, x.eDischarge);
        const bool temps = !o.temp.isEmpty() && x.temp.size() == x.size();   // only when every part has the sensor
        if (temps) cat(o.temp, x.temp);
        else o.temp.clear();
        o.assumptions << QStringLiteral("Joined: %1 continues from cycle %2.").arg(x.path.section(QLatin1Char('/'), -1)).arg(cOff + (x.cycle.isEmpty() ? 1 : x.cycle.first()));
    }
    if (o.temp.size() != o.size()) o.temp.clear();
    return o;
}

}  // namespace echem
