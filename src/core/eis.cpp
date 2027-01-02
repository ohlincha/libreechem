#include <random>
#include "core/samerandom.h"
#include <QRegularExpression>
#include "core/eis.h"

#include <QHash>
#include <algorithm>
#include <functional>
#include <cmath>
#include <limits>

namespace echem {

static constexpr double kPi = 3.14159265358979323846;

// ------------------------------------------------------------------ circuit tree

struct Circuit::Node {
    enum Type { Series, Parallel, R, C, L, Q, W, Ws, Wo, G, T, Tb, H } type;
    int first = 0;   // index of the element's first parameter
    std::vector<std::unique_ptr<Node>> kids;

    std::unique_ptr<Node> clone() const {
        auto n = std::make_unique<Node>();
        n->type = type;
        n->first = first;
        for (const auto &k : kids) n->kids.push_back(k->clone());
        return n;
    }

    cplx z(double w, const QVector<double> &p) const {
        const cplx jw(0, w);
        switch (type) {
        case Series: {
            cplx s = 0;
            for (const auto &k : kids) s += k->z(w, p);
            return s;
        }
        case Parallel: {
            cplx y = 0;
            for (const auto &k : kids) y += 1.0 / k->z(w, p);
            return 1.0 / y;
        }
        case R: return p[first];
        case C: return 1.0 / (jw * p[first]);
        case L: return jw * p[first];
        case Q: return 1.0 / (p[first] * std::pow(jw, p[first + 1]));
        case W: return p[first] * (1.0 - cplx(0, 1)) / std::sqrt(w);
        case Ws: {
            const cplx x = std::sqrt(jw * p[first + 1]);
            return p[first] * std::tanh(x) / x;
        }
        case Wo: {
            const cplx x = std::sqrt(jw * p[first + 1]);
            return p[first] / (std::tanh(x) * x);
        }
        case G:   // Gerischer: R/√(1 + jωτ) (= Z0/√(k + jω) with R = Z0/√k, τ = 1/k)
            return p[first] / std::sqrt(1.0 + jw * p[first + 1]);
        case T:   // transmission line (de Levie): √(Rion·Zs)·coth√(Rion/Zs), Zs = Rct ‖ Q (whole pore wall)
        case Tb: {   // the same with a blocking wall: Zs = Q
            const double rion = p[first];
            const int q = type == T ? first + 2 : first + 1;
            const cplx zq = 1.0 / (p[q] * std::pow(jw, p[q + 1]));
            const cplx zs = type == T ? 1.0 / (1.0 / p[first + 1] + 1.0 / zq) : zq;
            const cplx x = std::sqrt(rion / zs);
            if (std::abs(x) < 1e-4) return zs + rion / 3.0;   // coth x ≈ 1/x + x/3
            return std::sqrt(rion * zs) / std::tanh(x);
        }
        case H:   // Havriliak–Negami: R/(1 + (jωτ)^α)^β
        {   // a value run to 0 or ∞ during a fit: NaN, not std::pow's std::polar with NaN (an assertion in libstdc++)
            auto power = [](cplx x, double y) {
                const double r = std::abs(x);
                if (r > 0 && std::isfinite(r) && std::isfinite(y)) return std::pow(x, y);
                return r == 0 && y > 0 ? cplx(0.0) : cplx(std::numeric_limits<double>::quiet_NaN(), 0.0);
            };
            return p[first] / power(1.0 + power(jw * p[first + 1], p[first + 2]), p[first + 3]);
        }
        }
        return 0;
    }
};

namespace {
struct Parser {
    QString s;
    int i = 0;
    QVector<Parameter> *params;
    QStringList names;

    [[noreturn]] void fail(const QString &why) const {
        throw CircuitError(QStringLiteral("%1 (at character %2 of \"%3\")").arg(why).arg(i + 1).arg(s));
    }
    bool at(QChar c) const { return i < s.size() && s[i] == c; }

    std::unique_ptr<Circuit::Node> series() {
        auto n = std::make_unique<Circuit::Node>();
        n->type = Circuit::Node::Series;
        n->kids.push_back(term());
        while (at('-')) {
            ++i;
            n->kids.push_back(term());
        }
        if (n->kids.size() == 1) return std::move(n->kids.front());
        return n;
    }

    std::unique_ptr<Circuit::Node> term() {
        if (i + 1 < s.size() && s[i] == 'p' && s[i + 1] == '(') {
            i += 2;
            auto n = std::make_unique<Circuit::Node>();
            n->type = Circuit::Node::Parallel;
            n->kids.push_back(series());
            while (at(',')) {
                ++i;
                n->kids.push_back(series());
            }
            if (!at(')')) fail(QStringLiteral("a parallel group p(...) must end with ')'"));
            ++i;
            if (n->kids.size() < 2) fail(QStringLiteral("a parallel group needs at least two branches"));
            return n;
        }
        return element();
    }

    void add(Circuit::Node &n, const QString &name, const QString &unit, Parameter::Kind kind, double value) {
        Parameter p;
        p.name = name;
        p.unit = unit;
        p.kind = kind;
        p.value = value;
        params->append(p);
        Q_UNUSED(n);
    }

    std::unique_ptr<Circuit::Node> element() {
        const int start = i;
        while (i < s.size() && s[i].isLetter()) ++i;
        QString kind = s.mid(start, i - start);
        const int numStart = i;
        while (i < s.size() && (s[i].isDigit() || s[i] == '_')) ++i;
        const QString label = s.mid(start, i - start);
        if (kind.isEmpty()) fail(QStringLiteral("an element (R, C, L, Q, W, Ws, Wo, G, T, Tb, H) or p( was expected"));
        if (numStart == i) fail(QStringLiteral("give each element a number, e.g. R1"));
        if (names.contains(label)) fail(QStringLiteral("%1 appears twice").arg(label));
        names << label;
        auto n = std::make_unique<Circuit::Node>();
        n->first = int(params->size());
        const QString num = s.mid(numStart, i - numStart);
        if (kind == QLatin1String("CPE")) kind = QStringLiteral("Q");
        if (kind == QLatin1String("R")) {
            n->type = Circuit::Node::R;
            add(*n, label, QStringLiteral("Ω"), Parameter::Positive, 100);
        } else if (kind == QLatin1String("C")) {
            n->type = Circuit::Node::C;
            add(*n, label, QStringLiteral("F"), Parameter::Positive, 1e-6);
        } else if (kind == QLatin1String("L")) {
            n->type = Circuit::Node::L;
            add(*n, label, QStringLiteral("H"), Parameter::Positive, 1e-7);
        } else if (kind == QLatin1String("Q")) {
            n->type = Circuit::Node::Q;
            add(*n, label, QStringLiteral("S·sⁿ"), Parameter::Positive, 1e-6);
            add(*n, QStringLiteral("n") + num, QString(), Parameter::Exponent, 0.9);
        } else if (kind == QLatin1String("W")) {
            n->type = Circuit::Node::W;
            add(*n, label, QStringLiteral("Ω·s⁻½"), Parameter::Positive, 100);
        } else if (kind == QLatin1String("Ws") || kind == QLatin1String("Wo")) {
            n->type = kind == QLatin1String("Ws") ? Circuit::Node::Ws : Circuit::Node::Wo;
            add(*n, label + QStringLiteral("_R"), QStringLiteral("Ω"), Parameter::Positive, 100);
            add(*n, label + QStringLiteral("_tau"), QStringLiteral("s"), Parameter::Positive, 1);
        } else if (kind == QLatin1String("G")) {
            n->type = Circuit::Node::G;
            add(*n, label + QStringLiteral("_R"), QStringLiteral("Ω"), Parameter::Positive, 100);
            add(*n, label + QStringLiteral("_tau"), QStringLiteral("s"), Parameter::Positive, 1e-3);
        } else if (kind == QLatin1String("T") || kind == QLatin1String("Tb")) {
            n->type = kind == QLatin1String("T") ? Circuit::Node::T : Circuit::Node::Tb;
            add(*n, label + QStringLiteral("_Rion"), QStringLiteral("Ω"), Parameter::Positive, 10);
            if (kind == QLatin1String("T")) add(*n, label + QStringLiteral("_Rct"), QStringLiteral("Ω"), Parameter::Positive, 100);
            add(*n, label + QStringLiteral("_Q"), QStringLiteral("S·sⁿ"), Parameter::Positive, 1e-3);
            add(*n, label + QStringLiteral("_n"), QString(), Parameter::Exponent, 0.9);
        } else if (kind == QLatin1String("H")) {
            n->type = Circuit::Node::H;
            add(*n, label + QStringLiteral("_R"), QStringLiteral("Ω"), Parameter::Positive, 100);
            add(*n, label + QStringLiteral("_tau"), QStringLiteral("s"), Parameter::Positive, 1e-3);
            add(*n, label + QStringLiteral("_a"), QString(), Parameter::Exponent, 0.8);
            add(*n, label + QStringLiteral("_b"), QString(), Parameter::Exponent, 0.8);
        } else {
            i = start;
            fail(QStringLiteral("unknown element \"%1\" (R, C, L, Q, W, Ws, Wo, G, T, Tb, H)").arg(kind));
        }
        return n;
    }
};
}  // namespace

Circuit::Circuit(const QString &text) : text_(QString(text).remove(' ')) {
    Parser p{text_, 0, &params_, {}};
    if (text_.isEmpty()) throw CircuitError(QStringLiteral("no circuit given"));
    root_ = p.series();
    if (p.i != text_.size()) p.fail(QStringLiteral("unexpected \"%1\"").arg(text_.mid(p.i, 1)));
}

Circuit::~Circuit() = default;
Circuit::Circuit(const Circuit &o) : text_(o.text_), root_(o.root_->clone()), params_(o.params_) {}
Circuit &Circuit::operator=(const Circuit &o) {
    if (this != &o) {
        text_ = o.text_;
        root_ = o.root_->clone();
        params_ = o.params_;
    }
    return *this;
}

QVector<Circuit::CpeSite> Circuit::cpeSites() const {
    QVector<CpeSite> out;
    if (!root_) return out;
    int seriesR = -1;
    if (root_->type == Node::Series) {
        int nr = 0;
        for (const auto &k : root_->kids)
            if (k->type == Node::R) ++nr, seriesR = k->first;
        if (nr != 1 || root_->kids.size() != 2) seriesR = -1;   // Brug: R0 and the one element (or its group), nothing else
    }
    // R alone in parallel with Q: their group has just those two and is not itself one branch of a parallel group
    // (R0-p(p(R1,Q1),C2) is R1‖Q1‖C2). The series resistance is the element's electrolyte only when their group sits in
    // the top-level series itself (not inside another branch, R0-p(R2-p(R1,Q1),C2)).
    std::function<void(const Node &, const Node *, const Node *)> walk = [&](const Node &x, const Node *parent, const Node *grand) {
        if (x.type == Node::Q) {
            CpeSite c;
            c.q = x.first, c.n = x.first + 1;
            if (parent && parent->type == Node::Parallel && parent->kids.size() == 2 && !(grand && grand->type == Node::Parallel))
                for (const auto &k : parent->kids)
                    if (k.get() != &x && k->type == Node::R) c.parallelR = k->first;
            c.blocking = parent == root_.get() && parent->type == Node::Series;
            if (c.blocking || (c.parallelR >= 0 && grand == root_.get())) c.seriesR = seriesR;
            out << c;
        }
        for (const auto &k : x.kids) walk(*k, &x, parent);
    };
    walk(*root_, nullptr, nullptr);
    return out;
}

QVector<Parameter> Circuit::parameters() const { return params_; }
int Circuit::count() const { return int(params_.size()); }

cplx Circuit::impedance(double freq, const QVector<double> &v) const { return root_->z(2 * kPi * freq, v); }

QVector<cplx> Circuit::impedance(const QVector<double> &freq, const QVector<double> &v) const {
    QVector<cplx> out;
    out.reserve(freq.size());
    for (double f : freq) out << impedance(f, v);
    return out;
}

namespace {
QString subscriptDigits(const QString &s) {
    static const QString sub = QStringLiteral("₀₁₂₃₄₅₆₇₈₉");
    QString o;
    for (QChar c : s) o += c.isDigit() ? sub.at(c.digitValue()) : c;
    return o;
}
// split at top-level separators
QStringList splitTop(const QString &s, QChar sep) {
    QStringList parts;
    int depth = 0, from = 0;
    for (int i = 0; i < s.size(); ++i) {
        if (s[i] == '(') ++depth;
        else if (s[i] == ')') --depth;
        else if (s[i] == sep && depth == 0) { parts << s.mid(from, i - from); from = i + 1; }
    }
    parts << s.mid(from);
    return parts;
}
QString displaySeries(const QString &s);
QString displayTerm(const QString &t) {
    const QString x = t.trimmed();
    if (x.startsWith(QLatin1String("p(")) && x.endsWith(')')) {
        QStringList members;
        for (const QString &m : splitTop(x.mid(2, x.size() - 3), ',')) {
            const QString d = displaySeries(m);
            members << (splitTop(m.trimmed(), '-').size() > 1 ? QStringLiteral("(%1)").arg(d) : d);
        }
        return members.join(QStringLiteral("‖"));
    }
    return subscriptDigits(x);
}
QString displaySeries(const QString &s) {
    QStringList terms;
    for (const QString &t : splitTop(s.trimmed(), '-')) terms << displayTerm(t);
    return terms.join(QStringLiteral(" + "));
}
}  // namespace

QString circuitDisplay(const QString &code) { return displaySeries(code); }

QString subscriptNames(const QString &text) {
    static const QRegularExpression re(QStringLiteral("\\b(Ws|Wo|Tb|R|Q|C|W|L|G|T|H|n)(\\d+)\\b"));
    QString o;
    qsizetype last = 0;
    for (auto it = re.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        o += text.mid(last, m.capturedStart() - last) + m.captured(1) + subscriptDigits(m.captured(2));
        last = m.capturedEnd();
    }
    return o + text.mid(last);
}

QVector<Preset> presets() {
    return {
        {QStringLiteral("R + R‖Q"), QStringLiteral("R0-p(R1,Q1)"), QStringLiteral("one arc")},
        {QStringLiteral("R + Q (blocking electrodes)"), QStringLiteral("R0-Q1"),
         QStringLiteral("electrolyte between steel or other blocking electrodes: R0 is the bulk resistance")},
        {QStringLiteral("R + R‖Q + Q (blocking electrodes)"), QStringLiteral("R0-p(R1,Q1)-Q2"),
         QStringLiteral("bulk arc, then the electrodes' blocking line")},
        {QStringLiteral("R + R‖Q + R‖Q"), QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)"),
         QStringLiteral("two arcs, e.g. surface film and charge transfer in a symmetric cell")},
        {QStringLiteral("Randles with CPE (R + (R + W)‖Q)"), QStringLiteral("R0-p(R1-W1,Q1)"),
         QStringLiteral("charge transfer with semi-infinite diffusion")},
        {QStringLiteral("R + R‖Q + Ws"), QStringLiteral("R0-p(R1,Q1)-Ws1"),
         QStringLiteral("charge transfer, then diffusion through a finite layer")},
        {QStringLiteral("R + R‖Q + W"), QStringLiteral("R0-p(R1,Q1)-W1"), QStringLiteral("one arc, then a diffusion tail")},
        {QStringLiteral("R + R‖Q + R‖Q + W"), QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)-W1"),
         QStringLiteral("two arcs, then a diffusion tail (e.g. an electrode with a surface film)")},
        {QStringLiteral("R + R‖C"), QStringLiteral("R0-p(R1,C1)"), QStringLiteral("an ideal arc (resistor and capacitor)")},
        {QStringLiteral("Coated metal (R + Q‖(R + R‖Q))"), QStringLiteral("R0-p(Q1,R1-p(R2,Q2))"),
         QStringLiteral("a coating on a metal: coating capacitance Q1, pore resistance R1, then charge transfer R2 and double "
                        "layer Q2 at the metal under the coating")},
        {QStringLiteral("Inductive loop (R + R‖Q‖(R + L))"), QStringLiteral("R0-p(R1,Q1,R2-L2)"),
         QStringLiteral("an arc followed by a low-frequency loop below the real axis: adsorbed intermediates, e.g. in "
                        "corrosion or pitting")},
        {QStringLiteral("Battery (R + R‖Q + (R + Wo)‖Q)"), QStringLiteral("R0-p(R1,Q1)-p(R2-Wo1,Q2)"),
         QStringLiteral("an intercalation electrode: surface film (SEI) R1‖Q1, charge transfer R2 with double layer Q2, "
                        "solid-state diffusion into particles of finite size (Wo1, reflective)")},
        {QStringLiteral("R + G (Gerischer)"), QStringLiteral("R0-G1"),
         QStringLiteral("a reaction coupled to diffusion in a porous or mixed-conducting electrode (e.g. an SOFC cathode): "
                        "45° at high frequency, an arc at low frequency")},
        {QStringLiteral("R + T (porous electrode)"), QStringLiteral("R0-T1"),
         QStringLiteral("Pore-wall reaction: 45° at high frequency. DC resistance is √(Rion·Rct) coth√(Rion/Rct), "
                        "approximately Rct + Rion/3 when Rion ≪ Rct.")},
        {QStringLiteral("R + Tb (porous, blocking)"), QStringLiteral("R0-Tb1"),
         QStringLiteral("a porous electrode without reaction (supercapacitor carbon): 45° line, then a capacitive line; "
                        "the real part rises by Rion/3")},
        {QStringLiteral("R + H (Havriliak–Negami)"), QStringLiteral("R0-H1"),
         QStringLiteral("a broad, asymmetric relaxation arc (polymer or glass electrolytes); with H1_b = 1 it is a Cole–Cole "
                        "arc, the same as R‖Q")},
    };
}

// ------------------------------------------------------------------ shape

Shape suggestCircuit(const Spectrum &all) {
    Shape out;
    const Spectrum s = withoutPoints(all, strayPoints(all));
    const int n = int(s.freq.size());
    if (n < 5) return out;
    QVector<int> idx(n);
    for (int i = 0; i < n; ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&s](int a, int b) { return s.freq[a] > s.freq[b]; });   // high f first
    QVector<double> y(n);   // -Z'' smoothed over three points
    for (int k = 0; k < n; ++k) {
        double sum = 0;
        int m = 0;
        for (int j = std::max(0, k - 1); j <= std::min(n - 1, k + 1); ++j) sum += -s.z[idx[j]].imag(), ++m;
        y[k] = sum / m;
    }
    double ymax = 0;
    for (double v : y) ymax = std::max(ymax, v);
    // maxima, kept only when the dip to the next maximum (or to the low-frequency end) is clear
    QVector<int> peaks;
    for (int k = 1; k + 1 < n; ++k)
        if (y[k] > 0.05 * std::abs(s.z[idx[k]]) && y[k] >= y[k - 1] && y[k] > y[k + 1]) peaks << k;   // not a ripple
    QVector<int> arcs;
    for (int a = 0; a < peaks.size(); ++a) {
        const int k = peaks[a], next = a + 1 < peaks.size() ? peaks[a + 1] : n;
        double dip = y[k];
        for (int j = k; j < next; ++j) dip = std::min(dip, y[j]);
        double prevDip = y[k];   // towards the previous kept arc (or the high-frequency end)
        for (int j = arcs.isEmpty() ? 0 : arcs.last(); j <= k; ++j) prevDip = std::min(prevDip, y[j]);
        if (dip < 0.85 * y[k] && prevDip < 0.85 * y[k]) arcs << k;
    }
    out.arcs = int(arcs.size());
    // the low-frequency end: rising -Z'' after the last arc, at about 45° (diffusion) or steeper (blocking)
    const cplx zl = s.z[idx[n - 1]];
    const double phase = -std::arg(zl) * 180 / kPi;
    const int lastArc = arcs.isEmpty() ? 0 : arcs.last();
    double minAfter = y[lastArc];
    for (int j = lastArc; j < n; ++j) minAfter = std::min(minAfter, y[j]);
    const bool rising = y[n - 1] > minAfter * 1.2 && y[n - 1] > 0.05 * ymax;
    out.blocking = rising && phase > 60;
    out.tail = rising && !out.blocking;
    if (out.arcs == 0 && (out.blocking || out.tail)) {
        out.circuit = QStringLiteral("R0-Q1");
        out.words = QStringLiteral("no arc, a capacitive line");
    } else if (out.arcs == 0) {
        out.circuit = QStringLiteral("R0-p(R1,Q1)");
        out.words = QStringLiteral("no clear arc");
    } else if (out.arcs == 1) {
        out.circuit = out.blocking ? QStringLiteral("R0-p(R1,Q1)-Q2") : out.tail ? QStringLiteral("R0-p(R1,Q1)-W1") : QStringLiteral("R0-p(R1,Q1)");
        out.words = out.blocking ? QStringLiteral("one arc and a blocking line") : out.tail ? QStringLiteral("one arc and a diffusion tail") : QStringLiteral("one arc");
    } else {
        out.circuit = out.tail || out.blocking ? QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)-W1") : QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)");
        if (out.blocking) out.circuit = QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)-Q3");
        out.words = QStringLiteral("%1 arcs%2").arg(out.arcs).arg(out.blocking ? QStringLiteral(" and a blocking line")
                                                                   : out.tail ? QStringLiteral(" and a diffusion tail") : QString());
        if (out.arcs > 2) out.words += QStringLiteral(" (fitted as two)");
    }
    return out;
}

// ------------------------------------------------------------------ stray points

int distinctFrequencies(const QVector<double> &freq) {
    QVector<double> f = freq;
    std::sort(f.begin(), f.end());
    int k = 0;
    double first = 0;
    for (double x : f)
        if (k == 0 || x > first * 1.01) ++k, first = x;
    return k;
}

Spectrum withoutPoints(const Spectrum &s, const QVector<int> &leaveOut) {
    if (leaveOut.isEmpty()) return s;
    Spectrum o;
    for (int i = 0; i < s.freq.size(); ++i)
        if (!leaveOut.contains(i)) o.freq << s.freq[i], o.z << s.z[i];
    return o;
}

QVector<int> strayPoints(const Spectrum &s) {
    const int n = int(s.freq.size());
    QVector<int> out;
    QVector<bool> gone(n, false), usable(n, false);
    QVector<int> idx;
    for (int i = 0; i < n; ++i) {
        usable[i] = s.freq[i] > 0 && std::isfinite(s.freq[i]) && std::isfinite(s.z[i].real()) && std::isfinite(s.z[i].imag());
        if (usable[i] && std::abs(s.z[i]) == 0) gone[i] = true, out << i;   // no impedance is zero: a dropout
        if (usable[i]) idx << i;
    }
    if (idx.size() - out.size() < 8) return out;
    std::sort(idx.begin(), idx.end(), [&s](int a, int b) { return s.freq[a] < s.freq[b]; });
    // points at the same frequency (within 1 %) form one group: they are neighbours of the others, not of each other
    QVector<QVector<int>> groups;
    for (int i : idx) {
        if (groups.isEmpty() || s.freq[i] > s.freq[groups.last().first()] * 1.01) groups << QVector<int>();
        groups.last() << i;
    }
    const int G = int(groups.size());
    if (G < 8) return out;
    auto median = [](QVector<double> v) {
        std::sort(v.begin(), v.end());
        const int k = int(v.size());
        return k % 2 ? v[k / 2] : 0.5 * (v[k / 2 - 1] + v[k / 2]);
    };
    QVector<double> x(G);
    for (int g = 0; g < G; ++g) x[g] = std::log(s.freq[groups[g].first()]);
    auto mean = [&](int g, cplx *z) {   // the group's value: the median of its points that are still in
        QVector<double> re, im;
        for (int i : groups[g])
            if (!gone[i]) re << s.z[i].real(), im << s.z[i].imag();
        if (re.isEmpty()) return false;
        *z = cplx(median(re), median(im));
        return true;
    };
    struct Dev { double d = 0, t = 0, floor = 0; };   // off by d (share of the neighbours' |Z|); t: d per unit of noise
    auto deviation = [&](int g, int i) {
        Dev o;
        QVector<int> lo, hi;
        QVector<cplx> zg(G);
        for (int k = g - 1; k >= 0 && lo.size() < 3; --k)
            if (mean(k, &zg[k])) lo << k;
        for (int k = g + 1; k < G && hi.size() < 3; ++k)
            if (mean(k, &zg[k])) hi << k;
        const bool end = lo.isEmpty() || hi.isEmpty();
        QVector<int> use;   // two on each side; near an end one and three; beyond the end three on one side
        if (end) use = lo.isEmpty() ? hi : lo;
        else {
            const int a = hi.size() < 2 ? 3 : lo.size() < 2 ? 1 : 2;
            use = lo.mid(0, a) + hi.mid(0, 4 - a);
        }
        if (use.size() < 3) return o;
        cplx p = 0;
        double ww = 1, prod = 1;
        QVector<double> mod;
        for (int a : use) {   // Lagrange's polynomial in ln f through them
            double w = 1;
            for (int b : use)
                if (b != a) w *= (x[g] - x[b]) / (x[a] - x[b]);
            p += w * zg[a];
            ww += w * w;
            mod << std::abs(zg[a]);
            prod *= std::abs(x[g] - x[a]);
        }
        const double scale = median(mod), largest = *std::max_element(mod.cbegin(), mod.cend());
        if (!(scale > 0)) return o;
        o.d = std::abs(s.z[i] - p) / scale;
        o.t = o.d / std::sqrt(ww);
        // what the curve itself can be off by between points this far apart: the polynomial's error term, Π|x − x_a| / k!
        // times the k-th derivative, which is about |Z| at most (1/ω); three times that
        // (at an end |Z| may grow outwards as 1/ω or ω does: its largest neighbour counts there)
        o.floor = end ? std::max(0.3, prod / 2 * largest / scale) : std::max(0.05, prod / 8);
        return o;
    };
    QVector<int> groupOf(n, -1);
    for (int g = 0; g < G; ++g)
        for (int i : groups[g]) groupOf[i] = g;
    double sigma = 0;
    auto stands = [&](int i) {
        const Dev v = deviation(groupOf[i], i);
        return v.d > v.floor && v.t > 8 * sigma ? v.t / std::max(sigma, 1e-12) : 0.0;
    };
    auto calm = [&](int g) {   // everything near group g agrees with its neighbours
        for (int k = std::max(0, g - 3); k <= std::min(G - 1, g + 3); ++k)
            for (int i : groups[k])
                if (!gone[i] && stands(i) > 0) return false;
        return true;
    };
    // off the straight line through the next two points on either side, too: a point beside a step follows its own side
    auto alone = [&](int i) {
        const int g = groupOf[i];
        const double whole = deviation(g, i).d;
        for (int dir : {-1, 1}) {
            QVector<int> near;
            cplx a, b;
            for (int k = g + dir; k >= 0 && k < G && near.size() < 2; k += dir)
                if (mean(k, near.isEmpty() ? &a : &b)) near << k;
            if (near.size() < 2) continue;
            const cplx p = a + (b - a) * (x[g] - x[near[0]]) / (x[near[1]] - x[near[0]]);
            if (!(std::abs(s.z[i] - p) > 0.5 * whole * std::max(std::abs(a), std::abs(b)))) return false;
        }
        return true;
    };
    const int most = std::max(2, n / 10);
    QVector<bool> kept(n, false);   // stood out, but leaving it out does not settle its surroundings
    while (true) {
        QVector<double> ts;
        for (int i : idx)
            if (!gone[i]) ts << deviation(groupOf[i], i).t;
        sigma = median(ts) / 1.18;   // the median modulus of complex noise is 1.18 times the scatter of one part
        int worst = -1;
        double big = 0;
        for (int i : idx)
            if (!gone[i] && !kept[i])
                if (const double v = stands(i); v > big) big = v, worst = i;
        if (worst < 0) break;
        const int g = groupOf[worst];
        gone[worst] = true;
        QVector<int> found;
        if (calm(g)) found << worst;
        else {   // two bad points close to each other
            for (int k = std::max(0, g - 3); k <= std::min(G - 1, g + 3) && found.isEmpty(); ++k)
                for (int i : groups[k]) {
                    if (gone[i] || !(stands(i) > 0)) continue;
                    gone[i] = true;
                    if (calm(g) && alone(worst) && alone(i)) {
                        found << worst << i;
                        break;
                    }
                    gone[i] = false;
                }
        }
        if (found.isEmpty()) gone[worst] = false, kept[worst] = true;
        out << found;
        if (out.size() > most) {   // not single points any more: only the zeros stay out
            out.clear();
            for (int i : idx)
                if (std::abs(s.z[i]) == 0) out << i;
            break;
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ------------------------------------------------------------------ starting values

namespace {
// the stray points for a fit from fmin to fmax: those of the whole spectrum and those of the range by itself, which many
// wrong points outside it cannot hide
QVector<int> straysWithin(const Spectrum &s, double fmin, double fmax) {
    QVector<int> out = strayPoints(s), at;
    Spectrum part;
    for (int i = 0; i < s.freq.size(); ++i)
        if (!(fmin > 0 && s.freq[i] < fmin) && !(fmax > 0 && s.freq[i] > fmax)) part.freq << s.freq[i], part.z << s.z[i], at << i;
    if (at.size() < s.freq.size())
        for (int k : strayPoints(part))
            if (!out.contains(at[k])) out << at[k];
    return out;
}
}  // namespace

Choice chooseCircuit(const Spectrum &all, double fmin, double fmax) {
    Choice best;
    // only the range asked for: starting values from an inductive or blocking end outside it would be far off
    Spectrum s;
    const QVector<int> strays = straysWithin(all, fmin, fmax);
    for (int i = 0; i < all.freq.size(); ++i)
        if (!(fmin > 0 && all.freq[i] < fmin) && !(fmax > 0 && all.freq[i] > fmax) && !strays.contains(i)) s.freq << all.freq[i], s.z << all.z[i];
    double bestBic = std::numeric_limits<double>::max();
    bool bestDetermined = false;
    // simplest first: a resistor (a dummy cell, a calibration resistor; 12-19 a 2 kOhm cell got R0-p(R1,Q1)-p(R2,Q2)
    // with R0 at 1e-305), a resistor with a capacitor across or in series, then the electrochemical shapes
    static const QStringList candidates = {
        QStringLiteral("R0"),             QStringLiteral("p(R0,C1)"),             QStringLiteral("R0-C1"),
        QStringLiteral("R0-p(R1,C1)"),    QStringLiteral("R0-Q1"),          QStringLiteral("R0-p(R1,Q1)"),          QStringLiteral("R0-p(R1,Q1)-Q2"),
        QStringLiteral("R0-p(R1,Q1)-W1"), QStringLiteral("R0-p(R1-W1,Q1)"),       QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)"),
        QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)-Q3"), QStringLiteral("R0-p(R1,Q1)-p(R2,Q2)-W1")};
    for (const QString &text : candidates) {
        const Circuit c(text);
        QVector<Parameter> start = c.parameters();
        const QVector<double> g = initialGuess(c, s);
        for (int k = 0; k < start.size(); ++k) start[k].value = g[k];
        const FitResult r = fit(c, s, start);
        ++best.tried;
        if (!r.ok || !(r.chi2 >= 0)) continue;
        const int npts = 2 * r.points, k = int(start.size());
        const double bic = npts * std::log(std::max(r.chi2, 1e-300) / npts) + k * std::log(double(npts));
        // determined (the same limits as checkFit) and adequate (within 5 % on average): a resistor fitted to an arc is
        // determined but not adequate
        bool determined = r.determined && r.converged && r.meanError < 0.05;
        for (const Parameter &p : r.params)
            if (!p.fixed && (p.atLimit || (p.kind == Parameter::Positive ? !(p.error <= 0.5 * p.value) : !(p.error <= 0.1))))
                determined = false;
        // a circuit whose parameters are all determined beats one that is not; then the lower BIC
        if ((determined && !bestDetermined) || (determined == bestDetermined && bic < bestBic)) {
            bestBic = bic;
            bestDetermined = determined;
            best.circuit = text;
            best.fit = r;
        }
    }
    for (const Preset &p : presets())
        if (p.circuit == best.circuit) best.words = p.use;
    for (int i : strays)   // left out before the fits: named all the same
        if (!(fmin > 0 && all.freq[i] < fmin) && !(fmax > 0 && all.freq[i] > fmax) && !best.fit.strays.contains(all.freq[i])) best.fit.strays << all.freq[i];
    return best;
}

double highFrequencyIntercept(const Spectrum &s) {
    if (s.isEmpty()) return std::numeric_limits<double>::quiet_NaN();
    QVector<int> idx(s.freq.size());
    for (int i = 0; i < idx.size(); ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&s](int a, int b) { return s.freq[a] > s.freq[b]; });   // high f first
    for (int k = 0; k + 1 < idx.size(); ++k) {   // -Z'' changes sign between two neighbours
        const cplx a = s.z[idx[k]], b = s.z[idx[k + 1]];
        if ((-a.imag()) * (-b.imag()) <= 0 && a.imag() != b.imag()) {
            const double t = a.imag() / (a.imag() - b.imag());
            return a.real() + t * (b.real() - a.real());
        }
        if (k > idx.size() / 2) break;
    }
    // no crossing: the point with the smallest |Z''| among the highest-frequency third
    int best = idx[0];
    for (int k = 0; k < std::max<int>(1, int(idx.size()) / 3); ++k)
        if (std::abs(s.z[idx[k]].imag()) < std::abs(s.z[best].imag())) best = idx[k];
    return s.z[best].real();
}

QVector<double> initialGuess(const Circuit &c, const Spectrum &all) {
    const Spectrum s = withoutPoints(all, strayPoints(all));
    QVector<Parameter> ps = c.parameters();
    QVector<double> v;
    for (const Parameter &p : ps) v << p.value;
    if (s.isEmpty()) return v;
    const int n = int(s.freq.size());
    double zmin = std::numeric_limits<double>::max(), fmin = s.freq[0], fmax = s.freq[0];
    int lowest = 0;
    for (int i = 0; i < n; ++i) {
        zmin = std::min(zmin, s.z[i].real());
        if (s.freq[i] < fmin) fmin = s.freq[i], lowest = i;
        fmax = std::max(fmax, s.freq[i]);
    }
    double r0 = highFrequencyIntercept(s);
    if (!(r0 > 0)) r0 = std::max(zmin, 1e-3);
    // the real part where -Z'' has its last minimum before the low-frequency end (the arcs' end), else at the end
    QVector<int> idx(n);
    for (int i = 0; i < n; ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&s](int a2, int b2) { return s.freq[a2] > s.freq[b2]; });
    double arcEnd = s.z[idx[n - 1]].real();
    for (int k = n - 2; k >= 1; --k)
        if (-s.z[idx[k]].imag() < -s.z[idx[k - 1]].imag() && -s.z[idx[k]].imag() < -s.z[idx[k + 1]].imag()) {
            arcEnd = s.z[idx[k]].real();
            break;
        }
    // arcs: an R and a C or Q with the same number (R1 with Q1); spread their time constants over the range
    auto number = [](const QString &name) {
        QString d;
        for (QChar ch : name)
            if (ch.isDigit()) d += ch;
        return d;
    };
    QStringList arcNums;
    for (const Parameter &p : ps)
        if (p.unit == QStringLiteral("Ω") && !p.name.contains('_')) {
            const QString k = number(p.name);
            for (const Parameter &q : ps)
                if ((q.name == QStringLiteral("Q") + k || q.name == QStringLiteral("C") + k) && !arcNums.contains(k)) arcNums << k;
        }
    const int m = int(arcNums.size());
    const double spread = std::max(arcEnd - r0, std::max(r0 * 0.1, 1e-6));
    const double rArc = spread / std::max(1, m);
    QHash<QString, double> rOf, fOf;
    for (int a = 0; a < m; ++a) {
        rOf[arcNums[a]] = rArc;
        fOf[arcNums[a]] = fmax * std::pow(fmin / fmax, (a + 0.5) / m);
    }
    const double zImLow = std::max(-s.z[lowest].imag(), 1e-6 * std::abs(s.z[lowest]));
    for (int k = 0; k < ps.size(); ++k) {
        const Parameter &p = ps[k];
        const QString num = number(p.name);
        if (p.unit == QStringLiteral("Ω")) {
            v[k] = k == 0 ? r0 : (rOf.contains(num) ? rOf[num] : rArc);
        } else if (p.unit == QStringLiteral("F") || p.unit == QStringLiteral("S·sⁿ")) {
            if (fOf.contains(num)) v[k] = 1.0 / (2 * kPi * fOf[num] * std::max(rOf[num], 1e-9));
            else v[k] = 1.0 / (2 * kPi * fmin * zImLow);   // a series element: from the lowest frequency
        } else if (p.kind == Parameter::Exponent) {
            v[k] = 0.9;
        } else if (p.unit == QStringLiteral("H")) {
            // an inductive loop (an R in series with the L inside a branch: R2-L2): its time constant within the range
            const QString r = QStringLiteral("R") + num, l = p.name;
            if (c.text().contains(r + '-' + l) || c.text().contains(l + '-' + r))
                v[k] = rArc / (2 * kPi * std::sqrt(fmin * std::max(fmin, fmax * 1e-3)));
            else v[k] = 1e-7;
        } else if (p.unit == QStringLiteral("s") && (p.name.startsWith('G') || p.name.startsWith('H'))) {
            v[k] = 1.0 / (2 * kPi * std::sqrt(fmin * fmax));   // Gerischer, Havriliak–Negami: mid-range
        } else if (p.unit == QStringLiteral("Ω·s⁻½")) {
            v[k] = zImLow * std::sqrt(2 * kPi * fmin) / 2;
        } else if (p.unit == QStringLiteral("s")) {
            v[k] = 1.0 / (2 * kPi * fmin);
        }
    }
    return v;
}

// ------------------------------------------------------------------ fitting

namespace {
// parameter <-> fitted variable (log for positive values, logistic for exponents in (0, 1])
double toU(const Parameter &p, double v) {
    switch (p.kind) {
    case Parameter::Positive: return std::log(std::max(v, 1e-300));
    case Parameter::Exponent: {
        const double x = std::clamp(v, 1e-6, 1 - 1e-9);
        return std::log(x / (1 - x));
    }
    case Parameter::Free: return v;
    }
    return v;
}
double fromU(const Parameter &p, double u) {
    switch (p.kind) {
    case Parameter::Positive: return std::exp(std::clamp(u, -700.0, 700.0));
    case Parameter::Exponent: return 1.0 / (1.0 + std::exp(-u));
    case Parameter::Free: return u;
    }
    return u;
}
double dVdU(const Parameter &p, double v) {
    switch (p.kind) {
    case Parameter::Positive: return v;
    case Parameter::Exponent: return v * (1 - v);
    case Parameter::Free: return 1;
    }
    return 1;
}

// solves A x = b (A symmetric positive definite, small); false if singular
bool solve(QVector<double> A, QVector<double> b, int n, QVector<double> *x) {
    for (int c = 0; c < n; ++c) {
        int piv = c;
        for (int r = c + 1; r < n; ++r)
            if (std::abs(A[r * n + c]) > std::abs(A[piv * n + c])) piv = r;
        if (std::abs(A[piv * n + c]) < 1e-300) return false;
        if (piv != c) {
            for (int k = 0; k < n; ++k) std::swap(A[c * n + k], A[piv * n + k]);
            std::swap(b[c], b[piv]);
        }
        for (int r = c + 1; r < n; ++r) {
            const double f = A[r * n + c] / A[c * n + c];
            for (int k = c; k < n; ++k) A[r * n + k] -= f * A[c * n + k];
            b[r] -= f * b[c];
        }
    }
    x->resize(n);
    for (int r = n - 1; r >= 0; --r) {
        double s = b[r];
        for (int k = r + 1; k < n; ++k) s -= A[r * n + k] * (*x)[k];
        (*x)[r] = s / A[r * n + r];
    }
    return true;
}

bool invert(const QVector<double> &A, int n, QVector<double> *inv) {
    inv->fill(0, n * n);
    for (int c = 0; c < n; ++c) {
        QVector<double> e(n, 0), x;
        e[c] = 1;
        if (!solve(A, e, n, &x)) return false;
        for (int r = 0; r < n; ++r) (*inv)[r * n + c] = x[r];
    }
    return true;
}

struct Problem {
    const Circuit &c;
    QVector<double> f;
    QVector<cplx> z;
    QVector<Parameter> params;
    QVector<int> free;   // indices of the fitted parameters

    QVector<double> values(const QVector<double> &u) const {
        QVector<double> v;
        for (const Parameter &p : params) v << p.value;
        for (int k = 0; k < free.size(); ++k) v[free[k]] = fromU(params[free[k]], u[k]);
        return v;
    }
    // weighted residuals: (Z_fit - Z) / |Z|, real and imaginary parts
    bool residuals(const QVector<double> &u, QVector<double> *r) const {
        const QVector<double> v = values(u);
        r->resize(2 * f.size());
        for (int i = 0; i < f.size(); ++i) {
            const cplx m = c.impedance(f[i], v);
            if (!std::isfinite(m.real()) || !std::isfinite(m.imag())) return false;
            const double w = 1.0 / std::max(std::abs(z[i]), 1e-300);
            (*r)[2 * i] = (m.real() - z[i].real()) * w;
            (*r)[2 * i + 1] = (m.imag() - z[i].imag()) * w;
        }
        return true;
    }
    static double sumsq(const QVector<double> &r) {
        double s = 0;
        for (double x : r) s += x * x;
        return s;
    }
};

struct Run {
    QVector<double> u;
    double chi2 = std::numeric_limits<double>::max();
    int iterations = 0;
    bool converged = true;
    bool ok = false;
};

Run levenbergMarquardt(const Problem &P, QVector<double> u) {
    Run run;
    const int n = int(u.size()), m = int(P.f.size()) * 2;
    QVector<double> r;
    if (!P.residuals(u, &r)) return run;
    double chi = Problem::sumsq(r);
    double lambda = 1e-3;
    QVector<double> J(m * n), rp, rm;
    for (int it = 0; it < 500; ++it) {
        run.iterations = it + 1;
        for (int k = 0; k < n; ++k) {   // central differences
            const double h = 1e-6 * std::max(1.0, std::abs(u[k]));
            QVector<double> up = u, um = u;
            up[k] += h;
            um[k] -= h;
            if (!P.residuals(up, &rp) || !P.residuals(um, &rm)) return run;
            for (int i = 0; i < m; ++i) J[i * n + k] = (rp[i] - rm[i]) / (2 * h);
        }
        QVector<double> JtJ(n * n, 0), Jtr(n, 0);
        for (int i = 0; i < m; ++i)
            for (int a = 0; a < n; ++a) {
                Jtr[a] += J[i * n + a] * r[i];
                for (int b = 0; b < n; ++b) JtJ[a * n + b] += J[i * n + a] * J[i * n + b];
            }
        bool improved = false;
        for (int tries = 0; tries < 30; ++tries) {
            QVector<double> A = JtJ, step, g(n);
            for (int a = 0; a < n; ++a) {
                A[a * n + a] += lambda * std::max(JtJ[a * n + a], 1e-12);
                g[a] = -Jtr[a];
            }
            if (!solve(A, g, n, &step)) {
                lambda *= 10;
                continue;
            }
            QVector<double> un = u;
            for (int a = 0; a < n; ++a) un[a] += step[a];
            QVector<double> rn;
            if (P.residuals(un, &rn)) {
                const double cn = Problem::sumsq(rn);
                if (cn < chi) {
                    const double rel = (chi - cn) / std::max(chi, 1e-300);
                    u = un;
                    r = rn;
                    chi = cn;
                    lambda = std::max(lambda / 10, 1e-12);
                    improved = true;
                    // a tiny gain ends the fit only when the step was a full one: a step cut short by a large λ gains
                    // little anywhere, also far from the minimum
                    if (rel < 1e-12 && lambda <= 1e-2) {
                        run.u = u;
                        run.chi2 = chi;
                        run.ok = true;
                        return run;
                    }
                    break;
                }
            }
            lambda *= 10;
            if (lambda > 1e12) break;
        }
        if (!improved) break;   // no step lowers chi²: at the minimum
    }
    run.u = u;
    run.chi2 = chi;
    run.ok = true;
    // at a minimum the full (Gauss-Newton) step has nothing left to gain; otherwise the search was stuck on its way
    run.converged = run.iterations < 500 && [&] {
        QVector<double> A(n * n), b(n), d(n), x;
        QVector<double> JtJ(n * n, 0), Jtr(n, 0);
        for (int i = 0; i < m; ++i)
            for (int a = 0; a < n; ++a) {
                Jtr[a] += J[i * n + a] * r[i];
                for (int c = 0; c < n; ++c) JtJ[a * n + c] += J[i * n + a] * J[i * n + c];
            }
        double dmax = 0;
        for (int a = 0; a < n; ++a) d[a] = std::sqrt(JtJ[a * n + a]), dmax = std::max(dmax, d[a]);
        for (int a = 0; a < n; ++a) {   // a parameter at its limit has no slope: left out
            const bool in = d[a] > 1e-7 * dmax;
            b[a] = in ? -Jtr[a] / d[a] : 0;
            for (int c = 0; c < n; ++c)
                A[a * n + c] = a == c ? 1 + 1e-8 : in && d[c] > 1e-7 * dmax ? JtJ[a * n + c] / (d[a] * d[c]) : 0;
        }
        if (!solve(A, b, n, &x)) return false;
        double gain = 0;
        for (int a = 0; a < n; ++a) gain += b[a] * x[a];
        return !(gain > 1e-4 * chi) || chi < 1e-16 * m;
    }();
    return run;
}
}  // namespace

FitResult fit(const Circuit &c, const Spectrum &s, const QVector<Parameter> &start, double fmin, double fmax) {
    FitResult out;
    out.params = start;
    Problem P{c, {}, {}, start, {}};
    const QVector<int> strays = straysWithin(s, fmin, fmax);
    for (int i = 0; i < s.freq.size(); ++i) {
        if ((fmin > 0 && s.freq[i] < fmin) || (fmax > 0 && s.freq[i] > fmax)) continue;
        if (!std::isfinite(s.z[i].real()) || !std::isfinite(s.z[i].imag()) || std::abs(s.z[i]) == 0) {
            if (std::abs(s.z[i]) == 0) out.strays << s.freq[i];
            continue;
        }
        if (strays.contains(i)) {
            out.strays << s.freq[i];
            continue;
        }
        P.f << s.freq[i];
        P.z << s.z[i];
    }
    for (int k = 0; k < start.size(); ++k)
        if (!start[k].fixed) P.free << k;
    out.points = int(P.f.size());
    const int n = int(P.free.size());
    if (start.size() != c.count()) {
        out.message = QStringLiteral("the parameters do not match the circuit");
        return out;
    }
    if (n == 0) {
        out.message = QStringLiteral("every parameter is fixed");
        return out;
    }
    if (2 * out.points <= n) {
        out.message = QStringLiteral("too few points for %1 parameters").arg(n);
        return out;
    }
    // starting points: as given, and with every capacitance-like value (and time constant) scaled by 10^±1 and ±2
    Run best;
    QVector<Run> runs;   // every converged run: other minima as good as the best mean the values are not unique
    auto tryRun = [&](const QVector<double> &u) {
        const Run run = levenbergMarquardt(P, u);
        if (!run.ok) return false;
        runs << run;
        if (run.chi2 < best.chi2 * (1 - 1e-9)) {
            best = run;
            return true;
        }
        return false;
    };
    auto startU = [&](double capScale, int rIndex, double rScale) {
        QVector<double> u;
        for (int a = 0; a < P.free.size(); ++a) {
            const int k = P.free[a];
            double v = start[k].value;
            if (start[k].unit == QStringLiteral("F") || start[k].unit == QStringLiteral("S·sⁿ") || start[k].unit == QStringLiteral("s"))
                v *= capScale;
            if (a == rIndex) v *= rScale;
            u << toU(start[k], v);
        }
        return u;
    };
    for (double scale : {1.0, 0.1, 10.0, 0.01, 100.0}) tryRun(startU(scale, -1, 1));
    // one resistance at a time much smaller or larger: arcs can trade places (a different minimum of the same circuit)
    for (int a = 0; a < n; ++a)
        if (start[P.free[a]].unit == QStringLiteral("Ω"))
            for (double rs : {0.03, 30.0}) tryRun(startU(1, a, rs));
    if (!best.ok) {
        out.message = QStringLiteral("the fit did not converge (the circuit gives no finite impedance from these values)");
        return out;
    }
    // random starting points (a fixed seed: the same file always gives the same fit): resistances over 10^-2..10^3,
    // capacitances over 10^-2..10^2 times the start, exponents 0.4..1; several values must change at once to reach
    // another assignment of the arcs, which the restarts above cannot do; 100 of them: with 40, two strongly overlapping
    // arcs fitted from a far start stopped at another assignment (chi2 1.7x) for 4 of 10 seeds
    {
        std::mt19937 rng(20261217u);
        echem::UniformReal uni(0.0, 1.0);
        for (int trial = 0; trial < 100; ++trial) {
            QVector<double> u;
            for (int a = 0; a < n; ++a) {
                const Parameter &pa = start[P.free[a]];
                double v = pa.value;
                if (pa.kind == Parameter::Exponent) v = 0.4 + 0.6 * uni(rng);
                else if (pa.unit == QStringLiteral("Ω")) v *= std::pow(10.0, -2 + 5 * uni(rng));
                else if (pa.kind == Parameter::Positive) v *= std::pow(10.0, -2 + 4 * uni(rng));
                u << toU(pa, v);
            }
            tryRun(u);
        }
        // then hops from the best: every value moved at once (resistances by up to 10^±2.5, capacitances 10^±1.5,
        // an exponent redrawn now and then); a better fit becomes the new centre
        for (int hop = 0; hop < 60; ++hop) {
            QVector<double> u = best.u;
            for (int a = 0; a < n; ++a) {
                const Parameter &pa = start[P.free[a]];
                if (pa.kind == Parameter::Exponent) {
                    if (uni(rng) < 0.3) u[a] = toU(pa, 0.4 + 0.6 * uni(rng));
                } else if (pa.unit == QStringLiteral("Ω")) u[a] += std::log(10.0) * (-2.5 + 5 * uni(rng));
                else if (pa.kind == Parameter::Positive) u[a] += std::log(10.0) * (-1.5 + 3 * uni(rng));
            }
            tryRun(u);
        }
    }
    // from the best fit, each resistance moved far off and each exponent reset to 0.5: another arc assignment (one
    // element taking over another's part of the spectrum) is found this way; keep the lowest chi2
    for (int round = 0; round < 2; ++round) {
        bool moved = false;
        const QVector<double> ub = best.u;
        for (int a = 0; a < n; ++a) {
            const Parameter &pa = start[P.free[a]];
            if (pa.unit == QStringLiteral("Ω")) {
                for (double f : {0.01, 100.0}) {
                    QVector<double> u = ub;
                    u[a] += std::log(f);
                    if (tryRun(u)) moved = true;
                }
            } else if (pa.kind == Parameter::Exponent) {
                QVector<double> u = ub;
                u[a] = toU(pa, 0.5);
                if (tryRun(u)) moved = true;
            }
        }
        if (!moved) break;
    }
    // an exponent that ran to 0 or 1 cannot come back on its own (its derivative vanishes there): restart it from
    // inside its range and keep the better fit
    for (int round = 0; round < 3; ++round) {
        bool moved = false;
        const QVector<double> vb = P.values(best.u);
        for (int a = 0; a < n; ++a) {
            const int k = P.free[a];
            if (start[k].kind != Parameter::Exponent) continue;
            const double x = vb[k];
            if (x > 1 - 1e-4 || x < 1e-4) {
                for (double inside : {0.8, 0.6}) {
                    QVector<double> u = best.u;
                    u[a] = toU(start[k], x > 0.5 ? inside : 1 - inside);
                    if (tryRun(u)) moved = true;
                }
            }
        }
        if (!moved) break;
    }
    // the same for a value that ran off on its log scale (a resistance to ∞ or 0, a CPE's Q with it): once far
    // off, its element no longer changes the impedance and the fit cannot bring it back; a relative move (above)
    // leaves it far off. Restart such values from their starting value (each alone, then all together) and keep
    // the better fit. Echem Analyst found 2-10x lower chi2 for two-arc spectra where R2 had run to 1e304 here.
    for (int round = 0; round < 3; ++round) {
        bool moved = false;
        const QVector<double> vb = P.values(best.u);
        QVector<int> off;
        for (int a = 0; a < n; ++a) {
            const int k = P.free[a];
            if (start[k].kind != Parameter::Positive || !(start[k].value > 0)) continue;
            const double ratio = vb[k] / start[k].value;
            if (ratio > 1e6 || ratio < 1e-6) off << a;
        }
        if (off.isEmpty()) break;
        // exponents at a bound go back inside in the joint restart (an arc's Q and n run off together)
        QVector<int> bound;
        for (int a = 0; a < n; ++a) {
            const int k = P.free[a];
            if (start[k].kind == Parameter::Exponent && (vb[k] > 1 - 1e-4 || vb[k] < 1e-4)) bound << a;
        }
        for (double s : {1.0, 0.1, 10.0, 100.0}) {
            for (int a : off) {
                QVector<double> u = best.u;
                u[a] = toU(start[P.free[a]], start[P.free[a]].value * s);
                if (tryRun(u)) moved = true;
            }
            if (off.size() > 1 || !bound.isEmpty()) {
                QVector<double> u = best.u;
                for (int a : off) u[a] = toU(start[P.free[a]], start[P.free[a]].value * s);
                for (int a : bound) u[a] = toU(start[P.free[a]], 0.8);
                if (tryRun(u)) moved = true;
            }
        }
        if (!moved) break;
    }
    const QVector<double> v = P.values(best.u);
    for (int k = 0; k < start.size(); ++k) {
        out.params[k].value = v[k];
        out.params[k].error = 0;
    }
    out.chi2 = best.chi2;
    // another minimum about as good as the best, with a resistance different by more than a factor of 2: the data
    // do not decide between them. Arcs in series can swap labels (R1 <-> R2 with their Q's) without changing the
    // fit, so the resistances are compared sorted by size, not name by name.
    {
        QVector<int> rk;
        for (int k = 0; k < start.size(); ++k)
            if (!start[k].fixed && start[k].unit == QStringLiteral("Ω")) rk << k;
        auto sortedR = [&rk](const QVector<double> &vals) {
            QVector<QPair<double, int>> r;
            for (int k : rk) r << qMakePair(vals[k], k);
            std::sort(r.begin(), r.end());
            return r;
        };
        const auto rb = sortedR(v);
        const double rmax = rb.isEmpty() ? 0 : rb.last().first;
        for (const Run &run : runs) {
            if (run.chi2 > best.chi2 * 1.05) continue;
            const QVector<double> w = P.values(run.u);
            const auto rw = sortedR(w);
            for (int i = 0; i < rb.size(); ++i) {
                const double hi = std::max(rb[i].first, rw[i].first), lo = std::min(rb[i].first, rw[i].first);
                if (hi > 1e-3 * rmax && hi > 2 * lo) {
                    if (out.unique || run.chi2 < out.altChi2) {
                        out.altChi2 = run.chi2;
                        out.altParam = start[rb[i].second].name;
                        out.altValues = v;
                        out.altValues[rb[i].second] = rw[i].first;
                    }
                    out.unique = false;
                    break;
                }
            }
        }
    }
    const int dof = 2 * out.points - n;
    out.chi2nu = best.chi2 / dof;
    out.iterations = best.iterations;
    out.converged = best.converged;
    double sumErr = 0;
    for (int i = 0; i < P.f.size(); ++i) sumErr += std::abs(c.impedance(P.f[i], v) - P.z[i]) / std::abs(P.z[i]);
    out.meanError = sumErr / std::max(1, out.points);
    // standard errors: covariance = s² (JᵀJ)⁻¹ in u, then to the parameters' own scale
    QVector<double> r, rp, rm;
    if (!P.residuals(best.u, &r)) {
        out.message = QStringLiteral("the fitted circuit gives no finite impedance");
        return out;   // ok stays false
    }
    const int m = int(r.size());
    QVector<double> J(m * n), JtJ(n * n, 0), cov;
    for (int k = 0; k < n; ++k) {
        const double h = 1e-6 * std::max(1.0, std::abs(best.u[k]));
        QVector<double> up = best.u, um = best.u;
        up[k] += h;
        um[k] -= h;
        // a step that leaves the circuit's valid range gives no derivative: that parameter is undetermined
        if (!P.residuals(up, &rp) || !P.residuals(um, &rm) || rp.size() != m || rm.size() != m) {
            for (int i = 0; i < m; ++i) J[i * n + k] = std::numeric_limits<double>::quiet_NaN();
            continue;
        }
        for (int i = 0; i < m; ++i) J[i * n + k] = (rp[i] - rm[i]) / (2 * h);
    }
    for (int i = 0; i < m; ++i)
        for (int a = 0; a < n; ++a)
            for (int b = 0; b < n; ++b) JtJ[a * n + b] += J[i * n + a] * J[i * n + b];
    // parameters at a bound (an exponent at 1, a log-scaled value run off to 0 or ∞) have a vanishing column: they
    // are reported as at their limit and left out; the others' covariance is computed without them
    QVector<double> d(n);
    double dmax = 0;
    for (int k = 0; k < n; ++k) {
        d[k] = std::sqrt(JtJ[k * n + k]);
        if (std::isfinite(d[k])) dmax = std::max(dmax, d[k]);
    }
    QVector<int> act;
    bool undetermined = false;
    for (int k = 0; k < n; ++k) {
        if (std::isfinite(d[k]) && d[k] > 1e-7 * dmax) act << k;
        else {
            out.params[P.free[k]].atLimit = true;
            // an exponent at 1 is a legitimate bound (an ideal capacitor); any other parameter run off to its limit
            // means the circuit does not fit the data: no uncertainties
            if (out.params[P.free[k]].kind != Parameter::Exponent) undetermined = true;
        }
    }
    const int na = int(act.size());
    bool good = na > 0;
    QVector<double> S(na * na), L(na * na, 0), cs;
    for (int a = 0; a < na; ++a)
        for (int b = 0; b < na; ++b) S[a * na + b] = JtJ[act[a] * n + act[b]] / (d[act[a]] * d[act[b]]);
    // smallest pivot of a Cholesky factorisation of the scaled matrix: below 1e-10 it is numerically singular
    for (int j = 0; j < na && good; ++j) {
        double sum = S[j * na + j];
        for (int k = 0; k < j; ++k) sum -= L[j * na + k] * L[j * na + k];
        if (!(sum > 1e-10)) {
            good = false;
            break;
        }
        L[j * na + j] = std::sqrt(sum);
        for (int i = j + 1; i < na; ++i) {
            double t = S[i * na + j];
            for (int k = 0; k < j; ++k) t -= L[i * na + k] * L[j * na + k];
            L[i * na + j] = t / L[j * na + j];
        }
    }
    if (good) good = invert(S, na, &cs);
    for (int a = 0; a < na; ++a) {
        const int k = act[a], idx = P.free[k];
        // the parameter's own (unscaled) variance; a perfect fit (chi2 = 0) gives zero, which is a valid answer
        const bool posDef = good && cs[a * na + a] > 0;
        const double var = posDef ? cs[a * na + a] / (d[k] * d[k]) * out.chi2nu : std::numeric_limits<double>::quiet_NaN();
        out.params[idx].error = var >= 0 && std::isfinite(var) ? std::sqrt(var) * std::abs(dVdU(start[idx], v[idx]))
                                                                : std::numeric_limits<double>::quiet_NaN();
        if (!posDef || !(var >= 0) || !std::isfinite(var)) good = false;
    }
    if (good) {
        const int np = int(out.params.size());
        out.covariance.fill(0, np * np);
        for (int a = 0; a < na; ++a)
            for (int b = 0; b < na; ++b) {
                const int i = P.free[act[a]], j = P.free[act[b]];
                out.covariance[i * np + j] = cs[a * na + b] / (d[act[a]] * d[act[b]]) * out.chi2nu * dVdU(start[i], v[i]) * dVdU(start[j], v[j]);
            }
    }
    for (int k = 0; k < n; ++k)
        if (out.params[P.free[k]].atLimit) out.params[P.free[k]].error = std::numeric_limits<double>::quiet_NaN();
    out.determined = good && !undetermined;
    if (!good) out.message = QStringLiteral("some parameters cannot be told apart (no uncertainties): fix one or use a simpler circuit");
    out.ok = true;
    return out;
}

// ------------------------------------------------------------------ Kramers-Kronig

namespace {
// least squares min |A x - b| by Householder QR (A: rows x cols, row-major); false if rank-deficient
bool lstsq(QVector<double> A, QVector<double> b, int rows, int cols, QVector<double> *x) {
    QVector<double> scale(cols, 1);
    for (int c = 0; c < cols; ++c) {   // unit columns (the RC columns differ by orders of magnitude)
        double s = 0;
        for (int r = 0; r < rows; ++r) s += A[r * cols + c] * A[r * cols + c];
        s = std::sqrt(s);
        if (s == 0) return false;
        scale[c] = s;
        for (int r = 0; r < rows; ++r) A[r * cols + c] /= s;
    }
    for (int c = 0; c < cols; ++c) {
        double norm = 0;
        for (int r = c; r < rows; ++r) norm += A[r * cols + c] * A[r * cols + c];
        norm = std::sqrt(norm);
        if (norm < 1e-13) return false;
        const double alpha = A[c * cols + c] > 0 ? -norm : norm;
        QVector<double> v(rows, 0);
        for (int r = c; r < rows; ++r) v[r] = A[r * cols + c];
        v[c] -= alpha;
        double vv = 0;
        for (int r = c; r < rows; ++r) vv += v[r] * v[r];
        if (vv == 0) continue;
        for (int k = c; k < cols; ++k) {
            double d = 0;
            for (int r = c; r < rows; ++r) d += v[r] * A[r * cols + k];
            d = 2 * d / vv;
            for (int r = c; r < rows; ++r) A[r * cols + k] -= d * v[r];
        }
        double d = 0;
        for (int r = c; r < rows; ++r) d += v[r] * b[r];
        d = 2 * d / vv;
        for (int r = c; r < rows; ++r) b[r] -= d * v[r];
    }
    x->resize(cols);
    for (int r = cols - 1; r >= 0; --r) {
        double s = b[r];
        for (int k = r + 1; k < cols; ++k) s -= A[r * cols + k] * (*x)[k];
        (*x)[r] = s / A[r * cols + r];
    }
    for (int c = 0; c < cols; ++c) (*x)[c] /= scale[c];
    return true;
}
}  // namespace

namespace {
KkResult linKKused(const Spectrum &s, const Spectrum &all, const QVector<int> &strays);

// the limit from the noise and the number of points, and the points that fail
void judge(const Spectrum &s, KkResult *r) {
    QVector<int> o;
    for (int i = 0; i < s.freq.size(); ++i)
        if (!r->strays.contains(i)) o << i;
    std::sort(o.begin(), o.end(), [&s](int a, int b) { return s.freq[a] < s.freq[b]; });
    const int n = int(o.size());
    double z = 0;      // the largest of the noise, in standard deviations
    double left = 0;   // the noise that the fit leaves in the residuals
    QVector<double> d;
    for (const QVector<double> *v : {&r->resReal, &r->resImag})
        for (int k = 0; k + 3 < n; ++k) d << std::abs((*v)[o[k]] - 3 * (*v)[o[k + 1]] + 3 * (*v)[o[k + 2]] - (*v)[o[k + 3]]);
    if (d.size() >= 6) {
        std::sort(d.begin(), d.end());
        const double free = std::max(0.3, 1 - (r->m + 3) / (2.0 * n));   // the fit takes a part of the noise with it
        left = 0.5 * (d[d.size() / 2] + d[(d.size() - 1) / 2]) / (0.6745 * std::sqrt(20.0));
        r->noise = left / std::sqrt(free);
        // the two-sided 2 % point of the largest of 2n normal values, and what the noise itself is uncertain by
        const double p = 0.02 / (4.0 * n), u = std::sqrt(-2 * std::log(p));
        z = u - (2.515517 + 0.802853 * u + 0.010328 * u * u) / (1 + 1.432788 * u + 0.189269 * u * u + 0.001308 * u * u * u);
        z *= 1 + 1.7 / std::sqrt(2.0 * n);
        r->limit = std::max(KkResult::badLimit, left * z);
    }
    r->inRun = QVector<bool>(s.freq.size(), false);
    auto count = [&]() {
        r->bad = 0;
        for (int i = 0; i < s.freq.size(); ++i) r->bad += r->fails(i);
    };
    count();
    QVector<int> in;   // the points within the limit
    for (int i : o)
        if (!r->fails(i)) in << i;
    // what the limit lets through: a stretch of points that are off together, by more than 1.5 % on average. One point beyond
    // the limit counts by itself; beside several (drift) the model itself is pulled off, and stretches elsewhere are its error
    if (left > 0 && n - in.size() <= 1)
        for (const QVector<double> *v : {&r->resReal, &r->resImag})
            for (int len : {3, 5, 8})
                for (int k = 0; k + len <= in.size(); ++k) {
                    double sum = 0;
                    for (int q = k; q < k + len; ++q) sum += (*v)[in[q]];
                    if (std::abs(sum / len) > std::max(0.75 * KkResult::badLimit, z * left / std::sqrt(len)))
                        for (int q = k; q < k + len; ++q)
                            if ((*v)[in[q]] * sum > 0) r->inRun[in[q]] = true;
                }
    count();
}
}

KkResult linKK(const Spectrum &s) {
    const QVector<int> strays = strayPoints(s);
    KkResult r = linKKused(withoutPoints(s, strays), s, strays);
    r.strays = strays;
    if (r.ok) judge(s, &r);
    return r;
}

namespace {
// the model from the points of s; the residuals of all points against it
KkResult linKKused(const Spectrum &s, const Spectrum &all, const QVector<int> &strays) {
    KkResult out;
    const int n = int(s.freq.size());
    const int nf = distinctFrequencies(s.freq);   // a repeated frequency says nothing new about the shape
    if (nf < 6) return out;
    double fmin = s.freq[0], fmax = s.freq[0];
    for (double f : s.freq) {
        fmin = std::min(fmin, f);
        fmax = std::max(fmax, f);
    }
    if (!(fmin > 0) || fmax <= fmin) return out;
    for (int i = 0; i < n; ++i)
        if (!(s.freq[i] > 0) || !std::isfinite(s.z[i].real()) || !std::isfinite(s.z[i].imag())) return out;
    const double tmin = 1 / (2 * kPi * fmax), tmax = 1 / (2 * kPi * fmin);
    const int mMax = std::min(80, nf / 2);   // at most one element per two frequencies: more would follow any noise
    const int mStart = std::min(mMax, std::max(3, int(std::ceil(2 * std::log10(fmax / fmin)))));
    // fit with m RC elements; mu = 1 - (sum of negative weights / sum of positive ones)
    auto fitM = [&](int m, double shift, QVector<double> *x, double *mu) {
        QVector<double> tau(m);
        for (int k = 0; k < m; ++k) tau[k] = tmin * std::pow(tmax / tmin, (k + shift) / (m - 1));
        const int cols = m + 3, rows = 2 * n;   // R0, L, 1/C, R1..Rm
        QVector<double> A(rows * cols, 0), b(rows);
        for (int i = 0; i < n; ++i) {
            const double w = 2 * kPi * s.freq[i], wt = 1 / std::max(std::abs(s.z[i]), 1e-300);
            double *re = &A[(2 * i) * cols], *im = &A[(2 * i + 1) * cols];
            re[0] = wt;
            im[1] = w * wt;
            im[2] = -wt / w;
            for (int k = 0; k < m; ++k) {
                const cplx e = 1.0 / cplx(1, w * tau[k]);
                re[3 + k] = e.real() * wt;
                im[3 + k] = e.imag() * wt;
            }
            b[2 * i] = s.z[i].real() * wt;
            b[2 * i + 1] = s.z[i].imag() * wt;
        }
        if (!lstsq(A, b, rows, cols, x)) return false;
        double pos = 0, neg = 0;
        for (int k = 0; k < m; ++k) ((*x)[3 + k] >= 0 ? pos : neg) += std::abs((*x)[3 + k]);
        *mu = pos > 0 ? 1 - neg / pos : 0;
        return true;
    };
    // the residuals of a fit with m elements
    auto residuals = [&](int m, double shift, const QVector<double> &x) {
        KkResult r;
        r.ok = true;
        r.m = m;
        QVector<double> tau(m);
        for (int k = 0; k < m; ++k) tau[k] = tmin * std::pow(tmax / tmin, (k + shift) / (m - 1));
        double sum = 0;
        for (int i = 0; i < all.freq.size(); ++i) {
            const double w = 2 * kPi * all.freq[i];
            cplx z = x[0] + cplx(0, w * x[1]) + cplx(0, -x[2] / w);
            for (int k = 0; k < m; ++k) z += x[3 + k] / cplx(1, w * tau[k]);
            r.zKk << z;
            const bool stray = strays.contains(i);   // as a share of the model: its own |Z| is wrong, or 0
            const double mod = std::max(std::abs(stray ? z : all.z[i]), 1e-300);
            const double dr = (all.z[i].real() - z.real()) / mod, di = (all.z[i].imag() - z.imag()) / mod;
            r.resReal << dr;
            r.resImag << di;
            if (stray) {
                ++r.bad;
                continue;
            }
            sum += std::abs(dr) + std::abs(di);
            r.maxAbs = std::max({r.maxAbs, std::abs(dr), std::abs(di)});
            if (!(std::max(std::abs(dr), std::abs(di)) <= KkResult::badLimit)) ++r.bad;   // NaN counts as failing
        }
        r.meanAbs = sum / (2 * n);
        if (!std::isfinite(r.meanAbs)) r.ok = false;
        return r;
    };
    // M: the first one where over-fitting starts (mu <= 0.85, Schönleber 2014); below about two elements per decade
    // mu can dip by chance before the fit is any good, so the criterion applies from there on
    int mStop = 0;
    for (int m = 3; m <= mMax; ++m) {
        QVector<double> x;
        double mu = 1;
        if (!fitM(m, 0, &x, &mu)) break;
        mStop = m;
        if (mu <= 0.85 && m >= mStart) break;
    }
    if (mStop == 0) return out;
    // how well a few elements per decade follow a process depends on where its time constant falls between the
    // grid's; so of the M from two per decade up to the μ-optimum (the first M with μ ≤ c, Schönleber's step 4; more
    // elements would be over-fitting), the one that follows the data best is kept (fewest failing points, then the
    // smallest mean residual; an exact RC circuit otherwise fails by up to 3 % at an unlucky M)
    bool have = false;
    // an ideal RC (a dummy cell) needs a time constant between the grid's: μ then swings below c long before any
    // over-fitting, and at an unlucky M the arc's peak fails by 2-3 % (12-19, Gamry's AC dummy cell: 13 points failed
    // at M = 11 and none at M = 12). So the search goes on to at least 2.5 elements per decade (at most one per three
    // points): still far too few to follow noise
    const double decades = std::log10(fmax / fmin);
    mStop = std::max(mStop, std::min(std::max(3, nf / 3), int(std::ceil(2.5 * decades))));
    // Points that still fail: the same numbers of elements with the grid moved by a fraction of its spacing. An inductive
    // loop (a second sharp time constant, with a negative weight) measured with 5-6 points per decade otherwise fails by
    // up to 4 % without any error in it; moving the grid adds no element that could follow drift.
    // Last, 2.5 elements per decade even where that is more than one per three points (never more than one per two).
    double plain = 0, plainMax = 0;   // the mean and the largest residual with the grid in its usual place
    const int mLast = std::max(mStop, std::min(mMax, int(std::ceil(2.5 * decades))));
    for (const auto &[shift, mTop] : {std::pair<double, int>{0.0, mStop}, {1.0 / 3, mStop}, {-1.0 / 3, mStop}, {0.5, mStop}, {0.0, mLast}}) {
        const bool first = !have;
        for (int m = std::min(mStart, mStop); m <= mTop; ++m) {
            QVector<double> x;
            double mu = 1;
            if (!fitM(m, shift, &x, &mu)) break;
            KkResult r = residuals(m, shift, x);
            r.mu = mu;
            // a moved grid counts only when it settles the matter: no point fails (by the limit that allows for the noise) and the mean or the largest residual falls
            // to less than half (the mean cannot fall below the noise). Drift and noise fall by little, whatever the grid
            if (!first) {
                if (!(r.meanAbs < 0.5 * plain || r.maxAbs < 0.5 * plainMax)) continue;
                KkResult q = r;
                q.strays = strays;
                judge(all, &q);
                if (q.bad != int(strays.size())) continue;
            }
            if (r.ok && (!have || r.bad < out.bad || (r.bad == out.bad && r.meanAbs < out.meanAbs))) {
                out = r;
                have = true;
            }
        }
        if (!have || out.bad == int(strays.size())) break;
        if (first) plain = out.meanAbs, plainMax = out.maxAbs;
    }
    if (!std::isfinite(out.meanAbs)) out.ok = false;
    return out;
}
}  // namespace

bool firstArc(const Spectrum &s, double *fmin, double *fmax) {
    const int n = int(s.freq.size());
    if (n < 4) return false;
    QVector<int> idx(n);
    for (int i = 0; i < n; ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&s](int a, int b) { return s.freq[a] > s.freq[b]; });
    auto mz = [&](int k) { return -s.z[idx[k]].imag(); };
    // the arc's top: the first local maximum of -Z'' (positive) going down in frequency
    int top = -1;
    for (int k = 1; k + 1 < n; ++k)
        if (mz(k) > 0 && mz(k) >= mz(k - 1) && mz(k) > mz(k + 1)) {
            top = k;
            break;
        }
    if (top < 0) return false;
    int low = n - 1;
    for (int k = top + 1; k + 1 < n; ++k)
        if (mz(k) <= mz(k - 1) && mz(k) < mz(k + 1)) {
            low = k;
            break;
        }
    *fmax = s.freq[idx[0]];
    *fmin = s.freq[idx[low]];
    return true;
}

}  // namespace echem
