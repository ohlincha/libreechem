#include "core/cycleplan.h"

#include "core/cycling.h"

#include <QStringList>
#include <algorithm>
#include <cmath>
#include <map>

namespace echem {

namespace {
constexpr int kMaxWalk = 300000;   // steps of a schedule walked through before giving up (years of cycling)

double medianOf(QVector<double> v) {
    if (v.isEmpty()) return std::numeric_limits<double>::quiet_NaN();
    std::sort(v.begin(), v.end());
    const auto n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

// the test's way through the schedule, one step at a time
class Walk {
public:
    explicit Walk(const CyclePlan &p) : p_(p), passes_(p.size(), 0) {}
    int index() const { return at_; }          // of the step it is in
    int backs() const { return backs_; }       // how often a loop sent it back
    // to the next step that is not a loop; false at the end (or beyond any sensible length)
    bool next() {
        ++at_;
        while (at_ < p_.size() && p_[at_].loop) {
            if (++walked_ > kMaxWalk) return false;
            if (++passes_[at_] < p_[at_].count) {
                at_ = p_[at_].startStep - 1;
                ++backs_;
            } else {
                passes_[at_] = 0;   // an outer loop may come here again
                ++at_;
            }
        }
        return ++walked_ <= kMaxWalk && at_ < p_.size() && !p_[at_].end;
    }
    bool tooLong() const { return walked_ > kMaxWalk; }

private:
    const CyclePlan &p_;
    QVector<int> passes_;
    int at_ = 0, backs_ = 0, walked_ = 0;
};

// How far the estimate from `done` runs of a step lies off over the next `left` runs (ln of the
// ratio): set so that most of the lab's tests, cut at 10, 25, 50, 75 and 90 % of their length, end within it.
double spread(double done, double left) {
    static const double x[] = {0, 0.1, 0.25, 0.5, 0.75, 0.9, 1}, y[] = {0.9, 0.7, 0.35, 0.12, 0.05, 0.04, 0.04};
    const double f = done / std::max(1.0, done + left);
    for (int k = 1; k < 7; ++k)
        if (f <= x[k]) return y[k - 1] + (y[k] - y[k - 1]) * (f - x[k - 1]) / (x[k] - x[k - 1]);
    return y[6];
}

// what is known of one step's duration
struct Pace {
    bool known = false, scaled = false, fixed = false;
    double base = 0;       // s, the last runs
    double power = 0;      // fading cells: duration ~ (number of the run)^power, from the last 20 runs
    int before = 0;        // runs before the present one
    int seen = 0;          // runs heard
    double factor = 1;     // set-current ratio, for a current not run yet
    double at(int j) const {   // the j-th run from now (1: the next, 0: the present one)
        if (power == 0 || before < 3) return base;
        return base * std::pow(double(before + j) / (before - 2), power);
    }
};
}  // namespace

bool usablePlan(const CyclePlan &p) {
    if (p.size() < 2 || p.size() > 10000 || !p.last().end || p.first().loop || p.first().end) return false;
    for (int k = 0; k < p.size(); ++k)
        if (p[k].loop ? p[k].startStep < 1 || p[k].startStep > k || p[p[k].startStep - 1].loop || p[k].count < 1
                      : p[k].end && k + 1 < p.size()) return false;
    return true;
}

QString planToText(const CyclePlan &p) {
    QStringList o;
    for (const PlanStep &s : p)
        o << (s.loop  ? QStringLiteral("L%1x%2").arg(s.startStep).arg(s.count)
              : s.end ? QStringLiteral("E")
                      : QStringLiteral("%1:%2:%3").arg(int(s.kind)).arg(s.current, 0, 'g', 9).arg(s.seconds, 0, 'g', 9));
    return o.join(QLatin1Char(' '));
}

CyclePlan planFromText(const QString &text) {
    CyclePlan p;
    for (const QString &t : text.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        PlanStep s;
        bool a = true, b = true, c = true;
        if (t == QLatin1String("E")) {
            s.end = true;
        } else if (t.startsWith(QLatin1Char('L'))) {
            s.loop = true;
            s.startStep = t.mid(1).section(QLatin1Char('x'), 0, 0).toInt(&a);
            s.count = t.section(QLatin1Char('x'), 1, 1).toInt(&b);
        } else {
            const int kind = t.section(QLatin1Char(':'), 0, 0).toInt(&a);
            if (kind < 0 || kind > int(CycStep::Other)) return {};
            s.kind = CycStep(kind);
            s.current = t.section(QLatin1Char(':'), 1, 1).toDouble(&b);
            s.seconds = t.section(QLatin1Char(':'), 2, 2).toDouble(&c);
        }
        if (!a || !b || !c || !(s.current >= 0) || !(s.seconds >= 0) || !std::isfinite(s.current) || !std::isfinite(s.seconds)) return {};
        p << s;
    }
    return usablePlan(p) ? p : CyclePlan{};
}

QVector<StepRun> stepRuns(const CyclerData &d) {
    QVector<StepRun> out;
    if (!hasCyclingColumns(d) || d.step.size() != d.size() || d.stepT.size() != d.size()) return out;
    const bool numbered = d.seq.size() == d.size();
    for (int k = 0; k < d.size(); ++k) {
        // (cycles are counted by the reader and can change inside a step: not a new run)
        if (k == 0 || d.step[k] != d.step[k - 1] || d.kind[k] != d.kind[k - 1] || d.stepT[k] < d.stepT[k - 1]) {
            if (k > 0) out.last().complete = (!numbered || d.seq[k] == d.seq[k - 1] + 1) && d.kind[k] != CycStep::Pause;
            out << StepRun{d.step[k], d.kind[k], 0, false};
        }
        out.last().seconds = d.stepT[k];
    }
    return out;
}

TimeLeft timeLeft(const CyclePlan &plan, int cycle, int step, CycStep kind, double stepSeconds, const QVector<StepRun> &runs) {
    TimeLeft r;
    if (!usablePlan(plan)) return r;
    r.state = TimeLeft::NoMatch;
    if (cycle < 1 || step < 1 || step > plan.size() || plan[step - 1].loop || plan[step - 1].end ||
        (plan[step - 1].kind != kind && kind != CycStep::Pause))
        return r;

    // the place: the only one with this many jumps back and this step
    Walk w(plan);
    QVector<int> before(plan.size(), 0);   // earlier runs of each step
    while (!(w.backs() == cycle - 1 && w.index() == step - 1)) {
        ++before[w.index()];
        if (!w.next() || w.backs() > cycle - 1) return r;
    }

    // each step's pace so far
    std::map<int, QVector<double>> history;
    for (const StepRun &s : runs)
        if (s.complete && s.step >= 1 && s.step <= plan.size() && plan[s.step - 1].kind == s.kind && s.seconds > 0)
            history[s.step - 1] << s.seconds;
    std::map<int, Pace> paces;
    const auto own = [&](int k) {
        Pace p;
        p.before = before[k];
        const auto it = history.find(k);
        if (plan[k].kind == CycStep::Rest && plan[k].seconds > 0) {
            p.known = p.fixed = true;
            p.base = plan[k].seconds;
        } else if (it != history.end()) {
            const QVector<double> &h = it->second;
            p.known = true;
            p.seen = int(h.size());
            p.before = std::max(p.before, p.seen);
            p.base = medianOf(h.mid(std::max<qsizetype>(0, h.size() - 5)));
            const QVector<double> last = h.mid(std::max<qsizetype>(0, h.size() - 20));
            if (last.size() >= 6) {   // shorter from run to run: the slope of ln(duration), first against last third
                const auto third = last.size() / 3;
                const double slope = std::log(medianOf(last.mid(last.size() - third)) / medianOf(last.mid(0, third))) /
                                     double(last.size() - third);
                p.power = std::clamp(slope, -0.05, 0.0) * p.before;
            }
        }
        return p;
    };
    const auto pace = [&](int k) -> const Pace & {
        const auto known = paces.find(k);
        if (known != paces.end()) return known->second;
        Pace p = own(k);
        if (!p.known && plan[k].current > 0) {
            // not run yet: as long as the last step of the same kind at the same current; else the nearest current's,
            // in proportion (the same charge at another current: too long for a faster step, whose capacity is less)
            int best = -1;
            double nearest = INFINITY;
            for (const auto &[j, h] : history) {
                if (plan[j].kind != plan[k].kind || !(plan[j].current > 0)) continue;
                const double off = std::abs(std::log(plan[j].current / plan[k].current));
                if (off <= nearest + 1e-9 || off < 0.05) best = j, nearest = off;
            }
            if (best >= 0) {
                p = own(best);
                p.factor = nearest < 0.05 ? 1 : plan[best].current / plan[k].current;
                p.base *= p.factor;
                p.power = 0;
                p.scaled = true;
                if (plan[k].seconds > 0) p.base = std::min(p.base, plan[k].seconds);
            }
        }
        return paces.emplace(k, p).first->second;
    };

    bool chargeFirst = true;
    for (const PlanStep &s : plan)
        if (isCharge(s.kind) || isDischarge(s.kind)) {
            chargeFirst = isCharge(s.kind);
            break;
        }
    // -1: the schedule's second kind of half was last, +1: the first (its cycle has begun). Within a rest: what comes
    // before it in the schedule
    const auto half = [&](CycStep k) { return isCharge(k) ? (chargeFirst ? 1 : -1) : isDischarge(k) ? (chargeFirst ? -1 : 1) : 0; };
    int last = 0;
    {
        Walk again(plan);
        while (true) {
            if (const int h = half(plan[again.index()].kind)) last = h;
            if (again.backs() == cycle - 1 && again.index() == step - 1) break;
            if (!again.next()) break;
        }
    }

    std::map<int, int> ahead;   // later runs of each step
    double total = 0;
    bool allKnown = true;
    const auto add = [&](int k, int j) {
        const Pace &p = pace(k);
        allKnown = allKnown && p.known;
        return p.known ? p.at(j) : 0.0;
    };
    total = std::max(0.0, add(step - 1, 0) - std::max(0.0, stepSeconds));
    std::map<int, double> sums;
    sums[step - 1] = total;
    while (w.next()) {
        const int k = w.index();
        if (const int h = half(plan[k].kind)) {
            if (h > 0 && last <= 0) ++r.cycles;
            last = h;
        }
        const double s = add(k, ++ahead[k]);
        total += s;
        sums[k] += s;
    }
    if (w.tooLong()) return r;
    if (kind == CycStep::Pause) {
        r.state = TimeLeft::Paused;
        return r;
    }
    r.state = TimeLeft::CyclesOnly;
    if (!allKnown || !std::isfinite(total)) return r;
    r.state = TimeLeft::Estimated;
    r.seconds = r.low = r.high = total;
    for (const auto &[k, s] : sums) {
        const Pace &p = pace(k);
        if (p.fixed) continue;
        double down, up;
        if (p.scaled) {
            r.newCurrents = r.newCurrents || p.factor != 1;
            // a faster step falls short of the same charge, a slower one goes beyond it; and the cell may have faded since
            down = p.factor > 1 ? 0.5 : 0.65;
            up = p.factor > 1 ? 1.0 : 0.3;
        } else {
            const double u = spread(p.seen, ahead[k]);
            down = 1 - std::exp(-u);
            up = std::exp(u) - 1;
        }
        r.low -= s * down;
        r.high += s * up;
    }
    return r;
}

namespace {
QString one(double x) { return QString::number(x, 'f', x < 9.95 ? 1 : 0); }
struct Unit { double seconds; const char *name; };
Unit unitFor(double s) { return s < 3600 ? Unit{60, "min"} : s < 2 * 86400 ? Unit{3600, "h"} : Unit{86400, "days"}; }
QString in(double s, const Unit &u) {
    const double x = s / u.seconds;
    return u.seconds == 60 ? QString::number(std::max(1.0, std::round(x))) : one(x);
}
}  // namespace

QString durationText(double seconds) {
    const Unit u = unitFor(seconds);
    return QStringLiteral("%1 %2").arg(in(seconds, u), QLatin1String(u.name));
}

QString cyclesLeftText(const TimeLeft &t) {
    if (t.state == TimeLeft::NoPlan || t.state == TimeLeft::NoMatch || t.state == TimeLeft::Finished) return {};
    return t.cycles == 0 ? QStringLiteral("last cycle") : t.cycles == 1 ? QStringLiteral("1 cycle left")
                                                                         : QStringLiteral("%1 cycles left").arg(t.cycles);
}

QString timeLeftText(const TimeLeft &t) {
    if (t.state != TimeLeft::Estimated) return {};
    if (t.certain()) return QStringLiteral("≈ %1").arg(durationText(t.seconds));
    const Unit u = unitFor(t.high);
    const bool whole = t.high / u.seconds >= 9.95;
    const QString hi = in(t.high, u), lo = whole ? QString::number(std::round(t.low / u.seconds)) : in(t.low, u);
    return lo == hi ? QStringLiteral("≈ %1 %2").arg(hi, QLatin1String(u.name))
                    : QStringLiteral("≈ %1–%2 %3").arg(lo, hi, QLatin1String(u.name));
}

}  // namespace echem
