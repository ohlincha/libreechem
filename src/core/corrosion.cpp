#include "core/corrosion.h"

#include "core/dta.h"
#include "core/lsq.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace echem {

namespace {
constexpr double kLn10 = 2.302585092994046;
constexpr double kE = 1.602176634e-19;        // C
constexpr double kEps0 = 8.8541878128e-14;    // F/cm
constexpr double kPiC = 3.14159265358979323846;

Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }

struct Line {
    double slope = kNaN, intercept = kNaN, r2 = kNaN, slopeErr = 0, interceptErr = 0, sd = 0, mx = 0, sxx = 0;
    int n = 0;
};
Line fitLine(const QVector<double> &x, const QVector<double> &y) {
    Line l;
    const int n = int(std::min(x.size(), y.size()));
    l.n = n;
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
    l.mx = mx;
    l.sxx = sxx;
    l.slope = sxy / sxx;
    l.intercept = my - l.slope * mx;
    l.r2 = syy > 0 ? sxy * sxy / (sxx * syy) : 1;
    if (n > 2) {
        double ss = 0;
        for (int i = 0; i < n; ++i) ss += std::pow(y[i] - l.intercept - l.slope * x[i], 2);
        const double s2 = ss / (n - 2);
        l.sd = std::sqrt(s2);
        l.slopeErr = std::sqrt(s2 / sxx);
        l.interceptErr = std::sqrt(s2 * (1.0 / n + mx * mx / sxx));
    }
    return l;
}

// y as a polynomial in x (degree 1 to 3) by least squares
struct Poly {
    bool ok = false;
    int deg = 0, n = 0;
    double sc = 1, s2 = 0;
    double c[4] = {0, 0, 0, 0}, cov[4][4] = {};   // in u = x/sc; cov without s2
    double at(double x, int derivative = 0) const {
        const double u = x / sc;
        double v = 0;
        for (int q = deg; q >= derivative; --q) v = v * u + c[q] * (derivative ? q : 1);
        return derivative ? v / sc : v;
    }
    double err(double x, int derivative = 0) const {   // standard uncertainty of at()
        const double u = x / sc;
        double g[4], v = 0;
        for (int q = 0; q <= deg; ++q) g[q] = derivative ? (q ? q * std::pow(u, q - 1) / sc : 0) : std::pow(u, q);
        for (int a = 0; a <= deg; ++a)
            for (int b = 0; b <= deg; ++b) v += g[a] * cov[a][b] * g[b];
        return std::sqrt(std::max(0.0, v * s2));
    }
};
Poly polyFit(const QVector<double> &x, const QVector<double> &y, int deg) {
    Poly f;
    const int n = int(std::min(x.size(), y.size())), k = deg + 1;
    f.deg = deg;
    f.n = n;
    double sc = 0;
    for (double v : x) sc = std::max(sc, std::abs(v));
    if (n <= k || !(sc > 0)) return f;
    f.sc = sc;
    double A[4][8] = {}, t[4] = {};   // normal equations with the unit matrix beside them (Gauss–Jordan)
    for (int i = 0; i < n; ++i)
        for (int a = 0; a < k; ++a) {
            const double ua = std::pow(x[i] / sc, a);
            t[a] += ua * y[i];
            for (int b = 0; b < k; ++b) A[a][b] += ua * std::pow(x[i] / sc, b);
        }
    for (int a = 0; a < k; ++a) A[a][k + a] = 1;
    for (int c = 0; c < k; ++c) {
        int piv = c;
        for (int r = c + 1; r < k; ++r)
            if (std::abs(A[r][c]) > std::abs(A[piv][c])) piv = r;
        if (!(std::abs(A[piv][c]) > 1e-9 * n)) return f;
        for (int q = 0; q < 2 * k; ++q) std::swap(A[c][q], A[piv][q]);
        const double d = A[c][c];
        for (int q = 0; q < 2 * k; ++q) A[c][q] /= d;
        for (int r = 0; r < k; ++r) {
            if (r == c) continue;
            const double m = A[r][c];
            for (int q = 0; q < 2 * k; ++q) A[r][q] -= m * A[c][q];
        }
    }
    for (int a = 0; a < k; ++a)
        for (int b = 0; b < k; ++b) f.cov[a][b] = A[a][k + b], f.c[a] += A[a][k + b] * t[b];
    double ss = 0;
    for (int i = 0; i < n; ++i) ss += std::pow(y[i] - f.at(x[i]), 2);
    f.s2 = ss / (n - k);
    f.ok = std::isfinite(ss);
    return f;
}
// the x where the line reaches y = 0, and its standard uncertainty
double xIntercept(const Line &l, double *err) {
    const double x0 = -l.intercept / l.slope;
    if (err) *err = l.n > 2 ? std::abs(l.sd / l.slope) * std::sqrt(1.0 / l.n + std::pow(x0 - l.mx, 2) / l.sxx) : 0;
    return x0;
}

double median(QVector<double> v) {
    v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return !std::isfinite(x); }), v.end());
    if (v.isEmpty()) return kNaN;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

// a value in a readable unit: µA/cm², mV, ...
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
QString withUnit(double v, const QString &base, int sig = 3) {
    const Quantity q = scaled(QString(), v, 0, base);
    return QStringLiteral("%1 %2").arg(q.value, 0, 'g', sig).arg(q.unit);
}
QString mv(double v) { return QStringLiteral("%1 mV").arg(v * 1e3, 0, 'f', 0); }
QString volts(double v) { return QStringLiteral("%1 V").arg(v, 0, 'f', 3); }

double areaOf(double given, const Meta &m, Findings *f) {
    if (given > 0) return given;
    if (m.areaCm2 > 0) return m.areaCm2;
    *f << make(Finding::Note, QStringLiteral("No electrode area in the file or the inputs: current densities are per 1 cm²."),
               QStringLiteral("Enter the exposed area of the working electrode."));
    return 1;
}

// the first sweep in one direction: [0, end]; a reversal is a move back from the running extreme by more than tol
int firstSweepEnd(const QVector<double> &v, double tol) {
    const int n = int(v.size());
    if (n < 3) return n - 1;
    int dir = 0;
    double ext = v[0];
    int extAt = 0;
    for (int k = 1; k < n; ++k) {
        if (!std::isfinite(v[k])) continue;
        if (dir == 0) {
            if (std::abs(v[k] - v[0]) > tol) dir = v[k] > v[0] ? 1 : -1;
            ext = v[k];
            extAt = k;
            continue;
        }
        if ((v[k] - ext) * dir > 0) {
            ext = v[k];
            extAt = k;
        } else if ((ext - v[k]) * dir > tol) {
            return extAt;
        }
    }
    return n - 1;
}

double sweepRate(const Curve &c, int a, int b) {
    if (c.scanRate > 0) return c.scanRate;
    QVector<double> r;
    for (int k = std::max(a, 1); k <= b && k < c.t.size(); ++k)
        if (c.t[k] > c.t[k - 1]) r << std::abs(c.v[k] - c.v[k - 1]) / (c.t[k] - c.t[k - 1]);
    return median(r);
}

// where the current changes sign along a monotonic sweep: the split that puts the fewest points on the wrong side (points
// of exactly zero count for neither). With noise around the crossing several splits are equally good and the two points
// beside one of them say little: the line through the points of the noisy stretch then gives the potential.
double signChange(const QVector<double> &e, const QVector<double> &j, int a, int b, int *at = nullptr) {
    if (b - a < 2) return kNaN;
    auto sign = [&](int k) { return (j[k] > 0) - (j[k] < 0); };
    int ends = 0;   // the sign at the end of the sweep: the majority of its last points, never a single one
    for (int k = b, used = 0; k >= a && used < std::clamp((b - a) / 5, 1, 7); --k)
        if (sign(k)) ends += sign(k), ++used;
    const int endSign = ends ? (ends > 0 ? 1 : -1) : sign(b);
    if (!endSign) return kNaN;
    int wrongAfter = 0, wrongBefore = 0, first = -1, last = -1, bestErr = 1 << 30;
    for (int k = a; k <= b; ++k) wrongAfter += sign(k) == -endSign;
    for (int k = a; k <= b; ++k) {
        // split before k: points a..k-1 should have -endSign, k..b endSign
        const int err = wrongBefore + wrongAfter;
        if (k > a && err < bestErr) bestErr = err, first = k;
        if (k > a && err == bestErr) last = k;
        wrongBefore += sign(k) == endSign;
        wrongAfter -= sign(k) == -endSign;
    }
    if (first <= a) return kNaN;
    const int best = (first + last) / 2;
    // both sides must hold points of their sign
    int lo = b + 1, hi = a - 1;   // the noisy stretch: from the first point of the end's sign to the last of the other
    bool before = false, after = false;
    for (int k = a; k <= b; ++k) {
        if (k < best) before |= sign(k) == -endSign;
        else after |= sign(k) == endSign;
        if (sign(k) == endSign) lo = std::min(lo, k);
        if (sign(k) == -endSign) hi = std::max(hi, k);
    }
    if (!before || !after) return kNaN;
    if (at) *at = best;
    if (lo < hi) {
        // (a lone spike far away does not belong to the crossing)
        const int reach = std::max(3, 2 * bestErr + (last - first));
        lo = std::clamp(lo - 2, std::max(a, best - reach), best - 1);
        hi = std::clamp(hi + 2, best, std::min(b, best + reach - 1));
        QVector<double> x, y;
        for (int k = lo; k <= hi; ++k) x << e[k], y << j[k];
        const Line l = fitLine(x, y);
        const double e0 = -l.intercept / l.slope;
        if (l.n >= 4 && (e0 - e[lo]) * (e0 - e[hi]) <= 0) return e0;
    }
    const double j0 = j[best - 1], j1 = j[best];
    if (j1 == j0 || j0 * j1 > 0) return 0.5 * (e[best - 1] + e[best]);
    return e[best - 1] + (e[best] - e[best - 1]) * (0 - j0) / (j1 - j0);
}

// true when the file counts cathodic currents as positive: the current is negative at the high end of the potential and
// positive at the low end. In the usual convention (ASTM G3) a polarisation curve can only do the opposite. A long scan
// may reach only little below Ecorr, and a cyclic polarisation may start at or above it (fromEcorr): then the negative
// current grows with the potential, which the usual convention cannot do either.
bool cathodicPositive(const QVector<double> &e, const QVector<double> &i, int a, int b, bool fromEcorr = false) {
    double lo = INFINITY, hi = -INFINITY;
    for (int k = a; k <= b; ++k) lo = std::min(lo, e[k]), hi = std::max(hi, e[k]);
    QVector<double> low, lowest, high, highest;
    for (int k = a; k <= b; ++k) {
        if (e[k] < lo + 0.2 * (hi - lo)) low << i[k];
        if (e[k] < lo + 0.03 * (hi - lo)) lowest << i[k];
        if (e[k] > hi - 0.2 * (hi - lo)) high << i[k];
        if (e[k] > hi - 0.03 * (hi - lo)) highest << i[k];   // a scan reversed soon after the breakdown
    }
    const double top = median(high);
    if (!(top < 0)) return false;
    if (median(low) > 0) return true;
    if (hi - lo > 0.4 && lowest.size() >= 3 && median(lowest) > 0) return true;
    return fromEcorr && !lowest.isEmpty() && std::min(top, median(highest)) < 3 * std::min(0.0, median(lowest));
}
Finding turnedRound() {
    return make(Finding::Note, QStringLiteral("The file counts the cathodic current as positive; its sign was turned round (anodic positive, ASTM G3)."));
}

// linear interpolation of y at x along a curve whose x is monotonic (either direction); NaN outside
double interp(const QVector<double> &x, const QVector<double> &y, int a, int b, double at) {
    for (int k = a + 1; k <= b; ++k) {
        const double x0 = x[k - 1], x1 = x[k];
        if ((at - x0) * (at - x1) <= 0 && x0 != x1) return y[k - 1] + (y[k] - y[k - 1]) * (at - x0) / (x1 - x0);
    }
    return kNaN;
}

Finding scanRateFinding(double rate, const QString &what) {
    return make(Finding::Warning,
                QStringLiteral("The scan rate is %1 mV/s: too fast for %2. The double-layer charging current and a surface "
                               "that has not kept up distort the curve near the corrosion potential.")
                    .arg(rate * 1e3, 0, 'g', 3).arg(what),
                QStringLiteral("Scan at 0.167 mV/s (0.6 V/h, ASTM G59) or at most 1 mV/s."));
}
}  // namespace

// ------------------------------------------------------------------ corrosion rate

QVector<Metal> metals() {
    // EW = molar mass / electrons per atom (ASTM G102's definition; Fe 27.92, Cu 31.77, Al 8.99 as in its table); alloys:
    // EW = 1 / Σ(n·f/W) over the major elements, the G102 values for 304 (Fe²⁺, Cr³⁺, Ni²⁺) and 316 (also Mo³⁺)
    return {{QStringLiteral("Carbon steel (Fe → Fe²⁺)"), 55.845 / 2, 7.86},
            {QStringLiteral("Stainless steel 304"), 25.12, 7.93},
            {QStringLiteral("Stainless steel 316"), 25.50, 7.98},
            {QStringLiteral("Iron (Fe → Fe²⁺)"), 55.845 / 2, 7.874},
            {QStringLiteral("Copper (Cu → Cu²⁺)"), 63.546 / 2, 8.96},       {QStringLiteral("Aluminium (Al → Al³⁺)"), 26.982 / 3, 2.70},
            {QStringLiteral("Zinc (Zn → Zn²⁺)"), 65.38 / 2, 7.13},          {QStringLiteral("Nickel (Ni → Ni²⁺)"), 58.693 / 2, 8.90},
            {QStringLiteral("Magnesium (Mg → Mg²⁺)"), 24.305 / 2, 1.74},    {QStringLiteral("Titanium (Ti → Ti⁴⁺)"), 47.867 / 4, 4.51},
            {QStringLiteral("Lead (Pb → Pb²⁺)"), 207.2 / 2, 11.34}};
}

double corrosionRate(double icorrAcm2, double ew, double density) {
    if (!(ew > 0) || !(density > 0) || !std::isfinite(icorrAcm2)) return kNaN;
    return 3.27e-3 * (icorrAcm2 * 1e6) * ew / density;
}

double sternGeary(double ba, double bc) {
    if (!(ba > 0) || !(bc > 0)) return kNaN;
    const bool ia = std::isinf(ba), ic = std::isinf(bc);
    if (ia && ic) return kNaN;
    if (ic) return ba / kLn10;
    if (ia) return bc / kLn10;
    return ba * bc / (kLn10 * (ba + bc));
}

// ------------------------------------------------------------------ loading

QString polKindName(PolKind k) {
    switch (k) {
    case PolKind::Ocp: return QStringLiteral("Corrosion potential");
    case PolKind::Lpr: return QStringLiteral("Polarisation resistance");
    case PolKind::Tafel: return QStringLiteral("Tafel");
    case PolKind::Cyclic: return QStringLiteral("Cyclic polarisation");
    case PolKind::Unknown: break;
    }
    return QStringLiteral("Unknown");
}

PolKind polKindOf(const Curve &c) {
    const QString x = c.meta.experiment.toUpper();
    if (x == QLatin1String("CORPOT") || x.contains(QLatin1String("OCV")) || x == QLatin1String("OCP")) return PolKind::Ocp;
    if (x.contains(QLatin1String("POLRES"))) return PolKind::Lpr;
    if (x.contains(QLatin1String("CYCPOL")) || x.contains(QLatin1String("CYCLIC POL")) || x.contains(QLatin1String("PITTING")))
        return PolKind::Cyclic;
    if (x.contains(QLatin1String("TAFEL"))) return PolKind::Tafel;
    // the shape
    double vmin = INFINITY, vmax = -INFINITY, imax = 0;
    for (int k = 0; k < c.v.size(); ++k) {
        if (std::isfinite(c.v[k])) vmin = std::min(vmin, c.v[k]), vmax = std::max(vmax, c.v[k]);
        if (k < c.i.size() && std::isfinite(c.i[k])) imax = std::max(imax, std::abs(c.i[k]));
    }
    if (!(imax > 0) || !(vmax - vmin > 0.005)) return PolKind::Ocp;
    const int end = firstSweepEnd(c.v, 0.005);
    if (end < c.v.size() - 1 - 5) return PolKind::Cyclic;
    if (vmax - vmin <= 0.065) return PolKind::Lpr;
    return PolKind::Tafel;
}

namespace {
// a CSV of time and potential (no current column): the open-circuit record
Curve loadTimePotentialCsv(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw LoadError(QStringLiteral("cannot open %1").arg(path));
    const QString text = decode(f.readAll());
    const bool ended = text.endsWith('\n') || text.endsWith('\r');
    const QStringList lines = text.split(QRegularExpression(QStringLiteral("\r\n|\n|\r")));
    Curve c;
    c.meta.path = path;
    c.meta.experiment = QStringLiteral("CSV");
    QStringList header;
    int kt = -1, kv = -1;
    double ft = 1, fv = 1;
    for (const QString &line : lines) {
        if (line.trimmed().isEmpty()) continue;
        const QChar sep = line.contains('\t') ? '\t' : line.contains(';') ? ';' : ',';
        const QStringList fields = line.split(sep);
        QVector<double> vals;
        bool allNum = true;
        for (QString x : fields) {
            bool ok = false;
            if (sep != ',') x.replace(',', '.');   // a decimal comma
            const double d = x.trimmed().toDouble(&ok);
            allNum &= ok;
            vals << d;
        }
        if (!allNum) {
            if (c.t.isEmpty()) {
                header = fields;
                for (QString& h : header) {   // "Elapsed Time (min)" in quotes
                    h = h.trimmed();
                    if (h.size() >= 2 && h.startsWith('"') && h.endsWith('"')) h = h.mid(1, h.size() - 2);
                }
            } else {
                bool anyNum = false;
                for (QString x : fields) {
                    bool ok = false;
                    if (sep != ',') x.replace(',', '.');
                    x.trimmed().toDouble(&ok);
                    anyNum |= ok;
                }
                if (!anyNum && std::any_of(fields.begin(), fields.end(), [](const QString& x) { return x.contains(QRegularExpression(QStringLiteral("[A-Za-z]"))); })) {
                    c.meta.assumptions << QStringLiteral("The file holds more than one table; the first table was read.");
                    break;   // a second table: its columns may be in another order
                }
                if (&line == &lines.last() && !ended) {   // the file stops inside this row ("-1.23E-")
                    c.meta.assumptions << QStringLiteral("The file is cut short: it ends in the middle of a line, which was left out.");
                    break;
                }
            }
            continue;
        }
        if (kt < 0) {
            for (int k = 0; k < header.size() && kt < 0; ++k) {   // the time (not a temperature)
                const QString h = header[k].trimmed().toLower();
                static const QRegularExpression tempUnit(QString::fromUtf8("^t\\s*[\\(\\[]\\s*(°\\s*)?[ckf]\\s*[\\)\\]]"));   // "T (°C)"
                const bool temp = h.startsWith(QLatin1String("temp")) || h.contains(tempUnit);
                if (h.contains(QLatin1String("time")) || (h.startsWith('t') && !temp)) kt = k;
            }
            if (kt >= 0) {   // its unit, in brackets or after a slash: "Time (min)", "t/h"; none: s
                static const QRegularExpression unitRe(QStringLiteral("(?:[\\(\\[]\\s*([^\\)\\]]*?)\\s*[\\)\\]]|/\\s*(\\S+))\\s*$"));
                const auto m = unitRe.match(header[kt].trimmed());
                QString u = m.hasMatch() ? (m.captured(1).isEmpty() ? m.captured(2) : m.captured(1)).toLower() : QString();
                if (u.endsWith('.')) u.chop(1);   // "min."
                if (u == QLatin1String("time") || u == QLatin1String("elapsed")) {   // "Date/Time", "Time (elapsed)": no unit given
                    c.meta.assumptions << QStringLiteral("Column \"%1\" gives no unit: seconds assumed.").arg(header[kt].trimmed());
                    u.clear();
                }
                static const QHash<QString, double> secs{{"", 1},      {"s", 1},        {"sec", 1},      {"secs", 1},  {"second", 1},
                                                         {"seconds", 1}, {"ms", 1e-3},  {"min", 60},     {"mins", 60}, {"minute", 60},
                                                         {"minutes", 60}, {"h", 3600},  {"hr", 3600},    {"hrs", 3600}, {"hour", 3600},
                                                         {"hours", 3600}, {"d", 86400}, {"day", 86400}, {"days", 86400}};
                if (!secs.contains(u))
                    throw LoadError(QStringLiteral("%1: the unit \"%2\" of column \"%3\" is not understood").arg(path, u, header[kt].trimmed()));
                ft = secs.value(u);
            }
            for (int k = 0; k < header.size(); ++k) {
                const QString h = header[k].trimmed().toLower();
                if (k == kt) {
                } else if (kv < 0 && (h.startsWith('e') || h.startsWith('v') || h.contains(QLatin1String("potential")) ||
                                      h.contains(QLatin1String("ocp")))) {
                    kv = k;
                    if (h.contains(QLatin1String("mv"))) fv = 1e-3;
                }
            }
            if (kt < 0) {   // no column named time: the first one that is neither the potential nor a temperature
                for (int k = 0; k < std::max<int>(header.size(), vals.size()) && kt < 0; ++k)
                    if (k != kv && !header.value(k).trimmed().toLower().startsWith(QLatin1String("temp"))) kt = k;
                if (kt < 0) throw LoadError(QStringLiteral("%1: no time column").arg(path));
            }
            if (kv < 0) {
                kv = kt == 0 ? 1 : 0;
                const QString h = header.value(kv).trimmed();
                if (!h.isEmpty()) {   // a name that does not say potential: taken as it, and said so
                    if (h.toLower().contains(QLatin1String("mv"))) fv = 1e-3;
                    c.meta.assumptions << QStringLiteral("Column \"%1\" was taken as the potential (%2).").arg(h, fv == 1 ? QStringLiteral("V") : QStringLiteral("mV"));
                }
            }
        }
        if (std::max(kt, kv) >= vals.size()) continue;
        c.t << vals[kt] * ft;
        c.v << vals[kv] * fv;
        c.i << 0.0;
    }
    if (c.t.isEmpty()) throw LoadError(QStringLiteral("%1: no rows of time and potential").arg(path));
    return c;
}
}  // namespace

Curve loadPolarisation(const QString &path) {
    try {
        return loadCurve(path);
    } catch (const LoadError &first) {
        if (!isDta(path)) {
            try {
                return loadTimePotentialCsv(path);
            } catch (const LoadError &) {
                throw first;
            }
        }
        // a Gamry table of time and potential without a current (CORPOT)
        DtaFile d;
        try {
            d = read(path);
        } catch (const DtaError &e) {
            throw LoadError(e.message());
        }
        Curve c;
        c.meta.path = d.path;
        c.meta.title = d.title();
        c.meta.date = d.date();
        c.meta.time = d.time();
        c.meta.experiment = d.experiment;
        c.meta.gamry = true;
        c.meta.aborted = d.aborted;
        for (const Setting &s : d.settings) c.meta.settings.insert(s.name, s.text());
        const double a = c.meta.setting(QStringLiteral("AREA"));
        if (a > 0) c.meta.areaCm2 = a;
        const Table *t = nullptr;
        for (const Table &x : d.tables)
            if (x.columns.contains(QStringLiteral("T")) && x.columns.contains(QStringLiteral("Vf")) && (!t || x.rows.size() > t->rows.size()))
                t = &x;
        if (!t) throw first;
        const int kt = int(t->columns.indexOf("T")), kv = int(t->columns.indexOf("Vf"));
        for (const Row &r : t->rows) {
            if (kt >= r.size() || kv >= r.size() || !r[kt].isNum || !r[kv].isNum) continue;
            c.t << r[kt].num;
            c.v << r[kv].num;
            c.i << 0.0;
        }
        if (c.t.isEmpty()) throw LoadError(QStringLiteral("%1: no points").arg(path));
        return c;
    }
}

// ------------------------------------------------------------------ Tafel

namespace {
// the best straight stretch of log10|j| against E on one branch: points with sign s and |η| between lo and hi
TafelLine tafelRegion(const QVector<double> &e, const QVector<double> &j, int a, int b, double ecorr, int s, double lo, double hi) {
    QVector<int> idx;
    for (int k = a; k <= b; ++k) {
        const double eta = (e[k] - ecorr) * s;
        if (eta >= lo && eta <= hi && j[k] * s > 0) idx << k;
    }
    TafelLine best;
    const int n = int(idx.size());
    if (n < 6) return best;
    // sorted by η
    std::sort(idx.begin(), idx.end(), [&](int p, int q) { return (e[p] - ecorr) * s < (e[q] - ecorr) * s; });
    const int stride = std::max(1, n / 70);
    double bestScore = -1;
    for (int p = 0; p < n; p += stride)
        for (int q = p + 5; q < n; q += stride) {
            QVector<double> x, y;
            for (int k = p; k <= q; ++k) x << e[idx[k]], y << std::log10(std::abs(j[idx[k]]));
            if (std::abs(x.last() - x.first()) < 0.04) continue;   // at least 40 mV
            const Line l = fitLine(x, y);
            if (!(l.r2 >= 0.995) || !(l.slope * s > 0)) continue;
            const double dec = std::abs(*std::max_element(y.begin(), y.end()) - *std::min_element(y.begin(), y.end()));
            const double score = dec + 0.01 * l.r2;
            if (score > bestScore) {
                bestScore = score;
                best.ok = true;
                best.first = idx[p];
                best.last = idx[q];
                best.a = l.intercept;
                best.b = l.slope;
                best.slope = std::abs(1 / l.slope);
                best.slopeErr = l.slopeErr / (l.slope * l.slope);
                best.sd = l.sd, best.mx = l.mx, best.sxx = l.sxx, best.n = l.n;
                best.decades = dec;
                best.r2 = l.r2;
            }
        }
    return best;
}

// The corrosion equation near Ecorr: the anodic Tafel law against the cathodic one, which diffusion may limit:
// j = icorr·(10^(η/βa) − q·(1 + ρ)/(1 + ρ·q)), q = 10^(−η/βc). ρ = 0 is Butler–Volmer (Stern–Geary); the limiting current is
// icorr·(1 + ρ)/ρ; ρ → ∞ a cathodic current that is limited already at Ecorr (icorr = the limiting current, βc = ∞).
// Parameters: Ecorr, log10 icorr, 1/βa, 1/βc, log10 ρ (reciprocal slopes: a flat branch is 0, not a run to infinity).
struct CorrFit {
    enum Kind { Limited = 3, Plain = 4, Mixed = 5 };   // the number of parameters
    bool ok = false;
    Kind kind = Plain;
    double p[5] = {0, 0, 0, 0, -9}, cov[5][5] = {};
    double other[5] = {0, 0, 0, 0, 0};   // limited: how far the form with a cathodic slope, which fits as well, is away
    double ssr = INFINITY;
    int n = 0;
    double rho() const { return kind == Mixed ? std::pow(10, p[4]) : 0; }
    double aic() const { return n * std::log(std::max(ssr / n, 1e-14)) + 2 * kind; }
    double err(int k) const { return std::sqrt(std::max(0.0, cov[k][k])); }
    static double relative(const double *p, int kind, double e) {   // j/icorr
        const double eta = e - p[0];
        double c = 1;
        if (kind != Limited) {
            const double q = std::pow(10, -eta * p[3]);
            const double r = kind == Mixed ? std::pow(10, p[4]) : 0;
            c = r > 0 ? (1 + r) / (1 / q + r) : q;
        }
        return std::pow(10, eta * p[2]) - c;
    }
};
// rho: the share of the diffusion limit when it is given instead of fitted (kind Plain then)
CorrFit fitCorrosion(const QVector<double> &x, const QVector<double> &y, double sc, CorrFit start, CorrFit::Kind kind, double e0, double rho = 0) {
    CorrFit f = start;
    f.kind = kind;
    f.ok = false;
    f.n = int(x.size());
    if (f.n < kind + 2) return f;
    auto model = [sc, kind, rho](const QVector<double> &p, double e) {
        if (rho > 0) {
            const double q[5] = {p[0], p[1], p[2], p[3], std::log10(rho)};
            return std::asinh(std::pow(10, q[1]) * CorrFit::relative(q, CorrFit::Mixed, e) / (2 * sc));
        }
        return std::asinh(std::pow(10, p[1]) * CorrFit::relative(p.constData(), kind, e) / (2 * sc));
    };
    if (kind == CorrFit::Mixed && !(f.p[4] > -1.5)) f.p[4] = -0.5;
    QVector<double> p0, lo{e0 - 0.05, -16, 0.01, 0.01, -3}, hi{e0 + 0.05, 1, 100, 100, 3};
    for (int k = 0; k < kind; ++k) p0 << f.p[k];
    lo.resize(kind), hi.resize(kind);
    const LsqResult r = lsqFit(model, x, y, p0, lo, hi);
    f.ssr = r.ssr;
    if (!r.ok || r.covariance.isEmpty()) return f;
    for (int a = 0; a < kind; ++a) {
        f.p[a] = r.p[a];
        for (int b = 0; b < kind; ++b) f.cov[a][b] = r.covariance[a * kind + b];
    }
    f.ok = true;
    for (int k : {0, 1}) f.ok &= f.p[k] > lo[k] + 1e-9 && f.p[k] < hi[k] - 1e-9;   // (a slope at its limit is a flat branch)
    f.ok &= f.p[2] < 99.9 && (kind == CorrFit::Limited || f.p[3] < 99.9);
    return f;
}
// the simplest of the three forms that describes the points
CorrFit bestCorrosion(const QVector<double> &x, const QVector<double> &y, double sc, const CorrFit &start, double e0) {
    CorrFit f = fitCorrosion(x, y, sc, start, CorrFit::Plain, e0);
    const CorrFit m = fitCorrosion(x, y, sc, f.ok ? f : start, CorrFit::Mixed, e0);
    if (m.ok && (!f.ok || (m.aic() < f.aic() - 10 && m.ssr < 0.9 * f.ssr))) f = m;
    // no slope left in the cathodic reaction, or none that could be told: limited
    const bool flat = f.kind == CorrFit::Mixed ? (f.p[4] > 0.5 || !(f.err(3) < 0.3 * f.p[3])) : f.p[3] < 1 / 0.4;
    if (!f.ok || flat) {
        CorrFit l = fitCorrosion(x, y, sc, f.ok ? f : start, CorrFit::Limited, e0);
        for (int k = 0; k < 3 && f.ok; ++k) l.other[k] = f.p[k] - l.p[k];
        if (l.ok && (!f.ok || l.aic() < f.aic() + 6)) f = l;
    }
    return f;
}

struct Points {
    QVector<double> e, j;   // ascending in e
    QVector<int> n;
};
// means over stretches of the potential of the given width
Points binned(const QVector<double> &e, const QVector<double> &j, double width) {
    QVector<int> o(e.size());
    for (int k = 0; k < o.size(); ++k) o[k] = k;
    std::sort(o.begin(), o.end(), [&](int a, int b) { return e[a] < e[b]; });
    Points r;
    double x0 = NAN;
    for (int k : o) {
        if (r.e.isEmpty() || e[k] - x0 >= width) r.e << 0, r.j << 0, r.n << 0, x0 = e[k];
        r.e.last() += e[k], r.j.last() += j[k], ++r.n.last();
    }
    for (int k = 0; k < r.e.size(); ++k) r.e[k] /= r.n[k], r.j[k] /= r.n[k];
    return r;
}

// How far one branch (s = 1 anodic, -1 cathodic) can follow a single Tafel law with or without a limiting current: |η| in V.
// Its local slope d log|j|/dη only falls with |η|; where the current itself falls the metal passivates, and where the
// slope rises again another reaction adds to it (hydrogen evolution after an oxygen plateau, pitting after a passive range).
struct Reach {
    double eta = INFINITY;
    double fallsTo = kNaN;   // passivation: the lowest current after the peak, as a share of the peak
    bool second = false;     // another reaction further out
};
Reach branchReach(const Points &b, double ecorr, int s, double noise) {
    Reach r;
    QVector<double> x, y, se;
    for (int i = 0; i < b.e.size(); ++i) {
        const int k = s > 0 ? i : int(b.e.size()) - 1 - i;
        const double eta = (b.e[k] - ecorr) * s;
        if (eta < 0.015 || b.j[k] * s <= 0) continue;
        x << eta, y << std::log10(b.j[k] * s), se << noise / kLn10 / std::sqrt(b.n[k]);
    }
    if (s > 0) {
        // the deepest fall behind any peak: the current may rise above the active peak again (transpassive, pitting). Two
        // neighbours must have fallen, or the last one: one low point alone is not a passive film
        double top = -INFINITY, topSd = 0, peak = 0, sd = 0, fall = 0, after = 0;
        for (int k = 0; k < x.size(); ++k) {
            if (y[k] > top) {
                top = y[k], topSd = se[k];
                continue;
            }
            const double both = k + 1 < x.size() ? std::max(y[k], y[k + 1]) : y[k];
            if (both - top < fall) fall = both - top, after = std::min(y[k], both), peak = top, sd = topSd;
        }
        if (fall < std::min(-0.1, -6 * sd)) {
            r.fallsTo = std::pow(10, after - peak);
            for (int k = 0; k < x.size() && !std::isfinite(r.eta); ++k)
                if (y[k] > peak - 0.3) r.eta = std::max(0.015, k ? x[k - 1] : x[k]);
            return r;
        }
    }
    double low = INFINITY, lowErr = 0, lowAt = 0;
    int rising = 0;
    for (int a = 0; a + 2 < x.size(); ++a) {
        QVector<double> u, v;
        double w = 0;
        for (int k = a; k < x.size() && (x[k] - x[a] <= 0.040 || u.size() < 3); ++k) u << x[k], v << y[k], w = std::max(w, se[k]);
        if (u.size() < 3 || u.last() - u.first() < 0.02) break;
        const Line l = fitLine(u, v);
        const double err = std::hypot(w / std::sqrt(l.sxx), l.slopeErr);
        if (l.slope < low) low = l.slope, lowErr = err, lowAt = l.mx, rising = 0;
        else if (l.slope - low > std::max(1.5, 3 * std::hypot(err, lowErr))) ++rising;
        if (rising >= 2 || (rising && u.last() == x.last())) {
            r.eta = std::max(0.045, 0.7 * lowAt);   // (the other reaction is already in the lowest slope)
            r.second = true;
            break;
        }
    }
    return r;
}
}  // namespace

double tafelCurrent(const TafelDetail &d, double e) {
    const double p[5] = {d.ecorr, 0, 1 / d.ba, std::isinf(d.bc) ? 0 : 1 / d.bc, d.rho > 0 ? std::log10(d.rho) : -9};
    return d.icorr * CorrFit::relative(p, std::isinf(d.bc) ? CorrFit::Limited : d.rho > 0 ? CorrFit::Mixed : CorrFit::Plain, e);
}

Result tafel(const TafelInput &in, TafelDetail *detail) {
    Result r;
    TafelDetail d;
    const Curve &c = in.curve;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    r.findings << checkCurve(c);
    const int n = int(c.i.size());
    if (n < 20 || c.v.size() != n) {
        r.findings << make(Finding::Stop, QStringLiteral("Too few points (%1) for a Tafel analysis.").arg(n),
                           QStringLiteral("Record a sweep of at least ±250 mV around the corrosion potential in steps of ≤ 1 mV."));
        return done();
    }
    d.area = areaOf(in.areaCm2, c.meta, &r.findings);
    const int end = firstSweepEnd(c.v, 0.005);
    if (end < n - 6)
        r.findings << make(Finding::Note, QStringLiteral("The sweep turns back; only the first direction (%1 points) is used.").arg(end + 1));
    const bool turned = cathodicPositive(c.v, c.i, 0, end);
    if (turned) r.findings << turnedRound();
    for (int k = 0; k <= end; ++k) {
        const double i = turned ? -c.i[k] : c.i[k];
        d.eRaw << c.v[k];
        d.e << c.v[k] - i * in.ruOhm;
        d.j << i / d.area;
        d.maxIrDrop = std::max(d.maxIrDrop, std::abs(c.i[k] * in.ruOhm));
    }
    const int m = int(d.e.size());
    const double rate = sweepRate(c, 0, end);
    if (rate > 1.05e-3) r.findings << scanRateFinding(rate, QStringLiteral("Tafel analysis"));
    if (in.ruOhm > 0)
        r.findings << make(Finding::Note, QStringLiteral("Potentials corrected for %1 Ω (largest correction %2).").arg(in.ruOhm).arg(mv(d.maxIrDrop)));
    d.ecorr0 = signChange(d.e, d.j, 0, m - 1);
    if (!std::isfinite(d.ecorr0)) {
        r.findings << make(Finding::Stop, QStringLiteral("The current does not change sign: the scan does not pass the corrosion potential."),
                           QStringLiteral("Start the scan 250 mV below the open-circuit potential and end 250 mV above it (vs Eoc)."));
        return done();
    }
    double anodicExt = 0, cathodicExt = 0;
    for (int k = 0; k < m; ++k) {
        anodicExt = std::max(anodicExt, d.e[k] - d.ecorr0);
        cathodicExt = std::max(cathodicExt, d.ecorr0 - d.e[k]);
    }
    if (anodicExt < 0.045 || cathodicExt < 0.045) {
        r.findings << make(Finding::Stop,
                           QStringLiteral("The scan reaches only %1 above and %2 below the corrosion potential: too little for Tafel slopes.")
                               .arg(mv(anodicExt)).arg(mv(cathodicExt)),
                           QStringLiteral("Scan ±250 mV around the open-circuit potential. For a scan of ±10–30 mV use the "
                                          "polarisation resistance instead."));
        return done();
    }
    // the scale of asinh(j/2s): linear near Ecorr, logarithmic further out
    QVector<double> near;
    double scale = INFINITY;
    for (double w = 0.02; near.size() < 4; w *= 1.5) {
        near.clear();
        for (int k = 0; k < m; ++k)
            if (std::abs(d.e[k] - d.ecorr0) < w) near << std::abs(d.j[k]);
        scale = std::max(median(near), 1e-15);
    }
    auto toY = [scale](double j) { return std::asinh(j / (2 * scale)); };
    // the noise of one point in that scale, from the second differences (free of any model)
    double noise = 0;
    {
        QVector<double> dd;
        for (int k = 1; k + 1 < m; ++k) dd << std::abs(toY(d.j[k - 1]) - 2 * toY(d.j[k]) + toY(d.j[k + 1]));
        noise = median(dd) / (0.6745 * std::sqrt(6.0));
    }
    // how far each branch can follow the equation at all
    const Points wide = binned(d.e, d.j, 0.005);
    const Reach up = branchReach(wide, d.ecorr0, 1, noise), down = branchReach(wide, d.ecorr0, -1, noise);
    const bool passivates = std::isfinite(up.fallsTo);
    if (passivates)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The anodic current falls to %1 of its peak as the potential rises: the metal passivates. "
                                          "icorr and the slopes come from the cathodic branch and the anodic one up to %2 above Ecorr; "
                                          "they do not describe the passive metal.").arg(up.fallsTo, 0, 'g', 2).arg(mv(up.eta)),
                           QStringLiteral("For the passive behaviour record a cyclic polarisation."));
    if (up.second)
        r.findings << make(Finding::Note, QStringLiteral("More than %1 above Ecorr the anodic current rises again (pitting or another reaction); "
                                                         "that part is not used.").arg(mv(up.eta)));
    if (down.second)
        r.findings << make(Finding::Note, QStringLiteral("More than %1 below Ecorr another reaction adds to the cathodic current (hydrogen "
                                                         "evolution); that part is not used.").arg(mv(down.eta)));
    // the fit near Ecorr, over the part of the curve that the equation describes: where the points leave it by more than
    // 3 % and their noise, the branch that spoils it is shortened
    CorrFit fit;
    double upTo = std::min({0.25, anodicExt, up.eta}), downTo = std::min({0.25, cathodicExt, down.eta});
    const double upMax = upTo, downMax = downTo;
    bool leaves = false;
    {
        const Points fine = binned(d.e, d.j, 0.002);
        auto window = [&](const QVector<double> &e, const QVector<double> &j, double a, double c, QVector<double> *x, QVector<double> *y) {
            x->clear(), y->clear();
            for (int k = 0; k < e.size(); ++k)
                if (e[k] - d.ecorr0 <= a + 1e-9 && d.ecorr0 - e[k] <= c + 1e-9) *x << e[k], *y << toY(j[k]);
        };
        auto side = [&](double reach, int s) {
            int q = 0;
            for (double e : fine.e) q += (e - d.ecorr0) * s > 0 && (e - d.ecorr0) * s <= reach + 1e-9;
            return q;
        };
        // the mean residuals over stretches of 15 mV: the largest against what is allowed, and their scatter against the points'
        auto misfit = [&](const CorrFit &f, double a, double c, double *inflate) {
            double worst = 0, between = 0, within = 0;
            int nb = 0, np = 0, count = 0;
            double sum = 0, x0 = NAN;
            auto close = [&]() {
                if (!count) return;
                const double mean = sum / count;
                worst = std::max(worst, std::abs(mean) / std::max(0.03, 3 * (1 + 2 / std::sqrt(m)) * noise / std::sqrt(count)));
                between += count * mean * mean, ++nb;
            };
            QVector<int> o;
            for (int k = 0; k < m; ++k)
                if (d.e[k] - d.ecorr0 <= a + 1e-9 && d.ecorr0 - d.e[k] <= c + 1e-9) o << k;
            for (int k : o) {
                if (!(std::abs(d.e[k] - x0) < 0.015)) close(), sum = 0, count = 0, x0 = d.e[k];
                const double res = toY(d.j[k]) - toY(std::pow(10, f.p[1]) * CorrFit::relative(f.p, f.kind, d.e[k]));
                sum += res, ++count, ++np, within += res * res;
            }
            close();
            if (inflate) *inflate = nb > f.kind && np > f.kind && within > 0 ? std::max(1.0, between / (nb - f.kind) / (within / (np - f.kind))) : 1;
            return worst;
        };
        CorrFit start;
        start.p[0] = d.ecorr0, start.p[1] = std::log10(3 * scale), start.p[2] = 1 / 0.1, start.p[3] = 1 / 0.12;
        QVector<double> x, y;
        window(fine.e, fine.j, upTo, downTo, &x, &y);
        fit = bestCorrosion(x, y, scale, start, d.ecorr0);
        for (int it = 0; it < 16 && (!fit.ok || misfit(fit, upTo, downTo, nullptr) > 1); ++it) {
            CorrFit best;
            double bestVar = INFINITY, a1 = upTo, c1 = downTo;
            for (int s : {1, -1}) {
                const double a = s > 0 ? upTo * 0.82 : upTo, c = s < 0 ? downTo * 0.82 : downTo;
                if ((s > 0 ? a : c) < 0.045 || side(s > 0 ? a : c, s) < 4) continue;
                window(fine.e, fine.j, a, c, &x, &y);
                const CorrFit f = bestCorrosion(x, y, scale, fit.ok ? fit : start, d.ecorr0);
                const double var = f.ssr / std::max(1, f.n - f.kind);
                if (f.ok && var < bestVar) best = f, bestVar = var, a1 = a, c1 = c;
            }
            if (!best.ok) break;
            fit = best, upTo = a1, downTo = c1;
        }
        // once more with every point
        if (fit.ok) {
            window(d.e, d.j, upTo, downTo, &x, &y);
            const CorrFit f = fitCorrosion(x, y, scale, fit, fit.kind, d.ecorr0);
            double sst = 0, mean = 0;
            for (double v : y) mean += v / y.size();
            for (double v : y) sst += (v - mean) * (v - mean);
            fit = f;
            fit.ok &= f.ssr < 0.5 * sst;
            double inflate = 1;
            leaves = misfit(fit, upTo, downTo, &inflate) > 1.5;
            if (leaves && kLn10 * fit.err(1) * std::sqrt(inflate) > 1) fit.ok = false;   // says nothing: the Tafel lines then
            if (!fit.ok) upTo = upMax, downTo = downMax;
            for (auto &row : fit.cov)
                for (double &v : row) v *= inflate;   // residuals that hang together count for less
            for (int a = 0; a < 3 && fit.kind == CorrFit::Limited; ++a)
                for (int b = 0; b < 3; ++b) fit.cov[a][b] += fit.other[a] * fit.other[b];
            // what the values change by over a window shorter by 30 %, beyond the noise, is part of their uncertainty
            window(d.e, d.j, 0.7 * upTo, 0.7 * downTo, &x, &y);
            const CorrFit g = fit.ok ? fitCorrosion(x, y, scale, fit, fit.kind, d.ecorr0) : CorrFit{};
            if (g.ok) {
                double grow[5];
                for (int k = 0; k < fit.kind; ++k) {
                    const double v = fit.cov[k][k], extra = std::pow(g.p[k] - fit.p[k], 2) - 2 * std::max(0.0, g.cov[k][k] - v);
                    grow[k] = v > 0 && extra > 0 ? std::sqrt(1 + extra / v) : 1;
                }
                for (int a = 0; a < fit.kind; ++a)
                    for (int b = 0; b < fit.kind; ++b) fit.cov[a][b] *= grow[a] * grow[b];
            }
        }
    }
    // The cell resistance is not known: the same part of the curve is fitted with each resistance that the scan allows. It is
    // smaller than the smallest slope dE/dj of the whole curve. What the values change by, weighted by how well each
    // resistance describes the points, is part of their uncertainty. The values themselves stay those without a correction.
    double ruMax = 0;   // Ω·cm²
    if (fit.ok && in.ruOhm <= 0) {
        ruMax = INFINITY;
        for (int s : {1, -1}) {
            for (int a = 0; a + 2 < wide.e.size(); ++a) {
                QVector<double> u, v;
                for (int k = a; k < wide.e.size() && (wide.e[k] - wide.e[a] <= 0.040 || u.size() < 3); ++k)
                    if ((wide.e[k] - d.ecorr0) * s > 0) u << wide.e[k], v << wide.j[k];
                if (u.size() < 3 || u.last() - u.first() < 0.02) continue;
                const Line l = fitLine(u, v);
                if (l.slope > 3 * l.slopeErr) ruMax = std::min(ruMax, 1 / (l.slope - l.slopeErr));
            }
        }
        const Points fine = binned(d.e, d.j, 0.002);
        QVector<double> x0, j0, y;
        for (int k = 0; k < fine.e.size(); ++k)
            if (fine.e[k] - d.ecorr0 <= upTo + 1e-9 && d.ecorr0 - fine.e[k] <= downTo + 1e-9) x0 << fine.e[k], j0 << fine.j[k], y << toY(fine.j[k]);
        QVector<CorrFit> tried;
        double least = INFINITY;
        for (int q = 0; q < 10 && std::isfinite(ruMax); ++q) {
            QVector<double> x = x0;
            for (int k = 0; k < x.size(); ++k) x[k] -= 0.1 * q * ruMax * j0[k];
            const CorrFit f = fitCorrosion(x, y, scale, tried.isEmpty() ? fit : tried.last(), fit.kind, d.ecorr0);
            if (f.ok) tried << f, least = std::min(least, f.ssr);
            else if (!q) break;
        }
        double sum = 0, off[5] = {};
        for (const CorrFit &f : tried) {
            const double w = std::exp(-0.5 * (f.ssr - least) / std::max(least, 1e-12) * std::max(1, f.n - f.kind));
            sum += w;
            for (int k = 0; k < fit.kind; ++k) off[k] += w * std::pow(f.p[k] - tried[0].p[k], 2);
        }
        double grow[5];
        for (int k = 0; k < fit.kind; ++k) grow[k] = sum > 0 && fit.cov[k][k] > 0 ? std::sqrt(1 + off[k] / sum / fit.cov[k][k]) : 1;
        for (int a = 0; a < fit.kind; ++a)
            for (int b = 0; b < fit.kind; ++b) fit.cov[a][b] *= grow[a] * grow[b];
    }
    // βc with a diffusion limit that the curve may hide: over the inner part of the cathodic branch, where hydrogen evolution
    // counts least, the equation is fitted with a series of limits. The slopes of those that describe the points about as
    // well (0.5 % is allowed for what the equation leaves out) are part of the uncertainty of βc.
    if (fit.ok && (fit.kind == CorrFit::Plain || (fit.kind == CorrFit::Mixed && (down.second || fit.p[3] < 1 / 0.18)))) {
        const Points fine = binned(d.e, d.j, 0.002);
        const double inner = std::max(0.045, 0.6 * downTo);
        QVector<double> x, y;
        for (int k = 0; k < fine.e.size(); ++k)
            if (fine.e[k] - d.ecorr0 <= upTo + 1e-9 && d.ecorr0 - fine.e[k] <= inner + 1e-9) x << fine.e[k], y << toY(fine.j[k]);
        QVector<CorrFit> tried;
        double least = INFINITY;
        for (double g = -4; g < 1.1; g += 0.5) {
            const CorrFit f = fitCorrosion(x, y, scale, tried.isEmpty() ? fit : tried.last(), CorrFit::Plain, d.ecorr0, std::pow(10, g));
            if (f.ok) tried << f, least = std::min(least, f.ssr);
        }
        double sum = 0, off = 0;
        for (const CorrFit &f : tried) {
            const double w = std::exp(-0.5 * (f.ssr - least) / (least / std::max(1, f.n - f.kind) + f.n * 2.5e-5));
            sum += w, off += w * std::max(0.0, std::pow(f.p[3] - fit.p[3], 2) - 2 * f.cov[3][3]);
        }
        const double v = fit.cov[3][3], grow = sum > 0 && v > 0 ? std::sqrt(1 + off / sum / v) : 1;
        for (int k = 0; k < fit.kind; ++k) fit.cov[3][k] *= grow, fit.cov[k][3] *= grow;
    }
    // another reaction further out (hydrogen evolution) has a small share in the part that is fitted, too, seen or not
    if (fit.ok && fit.kind != CorrFit::Limited && (down.second || fit.kind == CorrFit::Mixed))
        fit.cov[3][3] += std::pow((down.second ? 0.08 : 0.04) * fit.p[3], 2);
    d.bvOk = fit.ok;
    // a cathodic slope this large belongs to a diffusion limit, not to a reaction
    auto noSlope = [&](double bc) { return bc > (down.second ? 0.2 : 0.4); };
    d.window = std::max(upTo, downTo);
    d.fitAbove = upTo, d.fitBelow = downTo;
    if (fit.ok) {
        d.ecorr = fit.p[0], d.ecorrErr = std::hypot(fit.err(0), 0.1 * (anodicExt + cathodicExt) / (m - 1));
        d.icorr = std::pow(10, fit.p[1]), d.icorrErr = d.icorr * kLn10 * fit.err(1);
        d.ba = 1 / fit.p[2], d.baErr = fit.err(2) / (fit.p[2] * fit.p[2]);
        d.rho = fit.rho();
        d.cathodicLimited = fit.kind != CorrFit::Plain || noSlope(1 / fit.p[3]);
        const bool flat = fit.kind == CorrFit::Limited;
        d.bc = flat ? INFINITY : 1 / fit.p[3], d.bcErr = flat ? 0 : fit.err(3) / (fit.p[3] * fit.p[3]);
        if (leaves)
            r.findings << make(Finding::Warning, QStringLiteral("The curve does not follow the corrosion equation even near Ecorr: icorr is an "
                                                                "estimate within a factor of a few."),
                               QStringLiteral("Measure the polarisation resistance instead."));
        else if (upTo < 0.8 * upMax || downTo < 0.8 * downMax)
            r.findings << make(Finding::Note, QStringLiteral("Only the part from %1 below to %2 above Ecorr is fitted: further out the curve leaves "
                                                             "the equation (cell resistance, diffusion or a film).").arg(mv(downTo), mv(upTo)));
    } else {
        r.findings << make(Finding::Warning, QStringLiteral("The fit near Ecorr failed: values from the Tafel lines alone."),
                           QStringLiteral("Check the curve's shape."));
    }
    if (d.cathodicLimited)
        r.findings << make(Finding::Note,
                           d.rho > 0 ? QStringLiteral("The cathodic current levels off at %1: diffusion limits it (often oxygen reduction); %2; "
                                                      "B and Rp include the diffusion.")
                                           .arg(withUnit(d.icorr * (1 + d.rho) / d.rho, QStringLiteral("A/cm²")),
                                                d.bcErr < 0.3 * d.bc && !noSlope(d.bc) ? QStringLiteral("βc is that of the reaction before the limit")
                                                                                       : QStringLiteral("this curve does not fix βc"))
                           : fit.kind == CorrFit::Plain
                               ? QStringLiteral("The cathodic current hardly rises with the potential: diffusion limits it (often oxygen reduction). "
                                                "icorr is close to the limiting current; there is no cathodic Tafel slope.")
                                     : QStringLiteral("The cathodic current levels off: the cathodic reaction is limited by diffusion (often "
                                                      "oxygen reduction). icorr is then the limiting current; βc is taken as infinite."),
                           QStringLiteral("For an activation-controlled cathode, de-aerate the solution."));
    // the classic Tafel lines, from where the reverse reaction is below 2 % of the current, over the same part of the curve
    // (the anodic one also beyond it to 300 mV when nothing bends it)
    {
        const double upHi = upTo < upMax || std::isfinite(up.eta) ? upTo : 0.30, downHi = downTo < downMax || std::isfinite(down.eta) ? downTo : 0.30;
        double lo = 0.06;
        for (int it = 0; it < (fit.ok ? 1 : 2); ++it) {
            if (fit.ok) {
                const double u = fit.p[2] + (fit.kind == CorrFit::Limited ? 0 : fit.p[3]);
                lo = std::max(0.03, (1.7 + std::log10(1 + d.rho)) / u);
            } else if (d.anodic.ok && d.cathodic.ok) {
                lo = std::max(0.03, 1.7 / (1 / d.anodic.slope + 1 / d.cathodic.slope));
            }
            d.anodic = tafelRegion(d.e, d.j, 0, m - 1, d.ecorr0, 1, lo, upHi);
            d.cathodic = d.cathodicLimited ? TafelLine{} : tafelRegion(d.e, d.j, 0, m - 1, d.ecorr0, -1, lo, downHi);
        }
    }
    const bool shortScan = fit.ok && std::min(anodicExt, cathodicExt) < 0.095;
    if (shortScan)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The scan reaches only %1 from Ecorr: icorr and the slopes rest on the bend near Ecorr and can be wrong by a "
                                          "factor of 2 or more; Rp holds.").arg(mv(std::min(anodicExt, cathodicExt))),
                           QStringLiteral("Scan to ±250 mV."));
    for (const TafelLine *t : {&d.anodic, &d.cathodic}) {
        const bool an = t == &d.anodic;
        if (shortScan || (an ? passivates : d.cathodicLimited)) continue;
        const QString which = an ? QStringLiteral("anodic") : QStringLiteral("cathodic");
        if (!t->ok)
            r.findings << make(fit.ok ? Finding::Note : Finding::Warning,
                               QStringLiteral("No straight Tafel region on the %1 branch.").arg(which),
                               QStringLiteral("Scan further (to ±250 mV) and slowly; correct for the cell resistance if it is large."));
        else if (t->decades < 1)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The %1 Tafel region spans only %2 decades of current (at least one is needed for a "
                                              "reliable slope).").arg(which).arg(t->decades, 0, 'f', 2),
                               QStringLiteral("Rely on the fit near Ecorr; scan further if the current allows."));
    }
    double icorrTErr = 0, ecorrTErr = 0;   // the lines' own uncertainties
    if (d.anodic.ok && d.cathodic.ok && d.anodic.b != d.cathodic.b) {
        const double bA = d.anodic.b, bC = d.cathodic.b;
        d.ecorrT = (d.cathodic.a - d.anodic.a) / (bA - bC);
        d.icorrT = std::pow(10, d.anodic.a + bA * d.ecorrT);
        const double sA = d.anodic.errAt(d.ecorrT), sC = d.cathodic.errAt(d.ecorrT);
        ecorrTErr = std::hypot(sA, sC) / std::abs(bA - bC);
        icorrTErr = d.icorrT * kLn10 * std::hypot(bA * sC, bC * sA) / std::abs(bA - bC);
        // the lines should cross where the current passes zero: what they miss it by is their error, too
        ecorrTErr = std::hypot(ecorrTErr, d.ecorrT - d.ecorr0);
    } else if (d.anodic.ok || d.cathodic.ok) {   // one line, read at Ecorr
        const TafelLine &t = d.anodic.ok ? d.anodic : d.cathodic;
        const double step = (anodicExt + cathodicExt) / (m - 1);
        d.ecorrT = fit.ok ? d.ecorr : d.ecorr0;
        ecorrTErr = fit.ok ? d.ecorrErr : step;
        d.icorrT = std::pow(10, t.a + t.b * d.ecorrT);
        icorrTErr = d.icorrT * kLn10 * std::hypot(t.errAt(d.ecorrT), t.b * ecorrTErr);
    }
    d.icorrTErr = icorrTErr;
    const bool useBv = d.bvOk;
    const double icorr = useBv ? d.icorr : d.icorrT;
    // the fit's own ± is statistical only; the two methods' spread is the more honest measure of how well icorr is known
    const double spread = useBv && std::isfinite(d.icorrT) ? std::abs(d.icorr - d.icorrT) / 2 : 0;
    const double icorrErr = useBv ? std::hypot(d.icorrErr, spread) : icorrTErr;
    double ba = useBv ? d.ba : d.anodic.slope, bc = useBv ? d.bc : d.cathodic.slope;
    const double baErr = useBv ? d.baErr : d.anodic.slopeErr, bcErr = useBv ? d.bcErr : d.cathodic.slopeErr;
    if (!std::isfinite(icorr) || !(icorr > 0)) {
        r.findings << make(Finding::Stop, QStringLiteral("Neither the fit nor the Tafel lines give a corrosion current."),
                           QStringLiteral("Measure a slow (0.167 mV/s) scan of ±250 mV around Eoc; enter the cell resistance."));
        return done();
    }
    if (useBv && std::isfinite(d.icorrT) && (d.icorrT / d.icorr > 2 || d.icorr / d.icorrT > 2))
        r.findings << make(Finding::Warning,
                           QStringLiteral("The fit near Ecorr (%1) and the Tafel lines (%2) differ by more than a factor of 2.")
                               .arg(withUnit(d.icorr, QStringLiteral("A/cm²"))).arg(withUnit(d.icorrT, QStringLiteral("A/cm²"))),
                           QStringLiteral("The curve is not simple Butler–Volmer kinetics (diffusion, passivation or iR). Treat "
                                          "icorr as an estimate within a factor of a few."));
    // a slope is given only when the curve fixes it
    const bool baFlat = useBv && fit.p[2] + 2 * fit.err(2) < 1 / 0.4, baKnown = baErr < 0.3 * ba && !baFlat, bcFlat = useBv && noSlope(bc), 
               bcKnown = bcErr < (down.second || bc > 0.18 ? 0.12 : 0.3) * bc && !bcFlat && !(down.second && useBv && fit.kind != CorrFit::Mixed);
    if (baFlat)
        r.findings << make(Finding::Warning, QStringLiteral("The anodic current hardly rises with the potential: the metal is passive at Ecorr. icorr is the "
                                                            "passive current; there is no anodic Tafel slope."),
                           QStringLiteral("Enter B yourself for a polarisation resistance (βa infinite: B = βc/2.303)."));
    else if (!baKnown || !(bcKnown || bcFlat || d.rho > 0))
        r.findings << make(Finding::Warning,
                           QStringLiteral("This curve does not fix %1.").arg(!baKnown && !(bcKnown || bcFlat || d.rho > 0) ? QStringLiteral("the Tafel slopes") : !baKnown ? QStringLiteral("βa") : QStringLiteral("βc")),
                           passivates ? QStringLiteral("The active range is too short; use the polarisation resistance.")
                                      : QStringLiteral("Scan to ±250 mV, slowly and with less noise."));
    if (icorrErr > 0.5 * icorr)
        r.findings << make(Finding::Warning, QStringLiteral("icorr is uncertain by %1 %: this curve hardly fixes it.").arg(100 * icorrErr / icorr, 0, 'f', 0),
                           QStringLiteral("Scan to ±250 mV, or measure the polarisation resistance."));
    for (double b : {baKnown ? ba : kNaN, bcKnown ? bc : kNaN})
        if (std::isfinite(b) && (b < 0.02 || b > 0.3)) {
            r.findings << make(Finding::Warning,
                               QStringLiteral("A Tafel slope of %1 mV/decade is outside the usual 20–300 mV/decade.").arg(b * 1e3, 0, 'f', 0),
                               QStringLiteral("Large slopes come from an uncorrected cell resistance, diffusion or a film; enter the cell "
                                              "resistance (high-frequency intercept of a spectrum)."));
            break;
        }
    if (in.ruOhm <= 0) {
        double imax = 0;
        for (int k = 0; k <= end; ++k) imax = std::max(imax, std::abs(c.i[k]));
        r.findings << make(Finding::Note,
                           QStringLiteral("No ohmic correction. Each 1 Ω of cell resistance shifts the ends of the curve by up to %1.").arg(mv(imax)) +
                               (useBv && std::isfinite(ruMax) && ruMax > 0
                                    ? QStringLiteral(" The ± allows for up to %1 Ω, as far as the curve does.").arg(ruMax / d.area, 0, 'g', 2)
                                    : QString()),
                           QStringLiteral("Enter the cell resistance from an impedance spectrum's high-frequency intercept."));
    }
    d.rate = corrosionRate(icorr, in.ew, in.density);
    d.rateErr = std::isfinite(d.rate) ? d.rate * icorrErr / icorr : 0;
    r.values << scaled(QStringLiteral("Corrosion current icorr"), icorr, icorrErr, QStringLiteral("A/cm²"));
    r.values << Quantity{QStringLiteral("Corrosion potential Ecorr"), QStringLiteral("V"), useBv ? d.ecorr : d.ecorrT, useBv ? d.ecorrErr : ecorrTErr};
    if (std::isfinite(ba) && baKnown) r.values << Quantity{QStringLiteral("Anodic Tafel slope βa"), QStringLiteral("mV/decade"), ba * 1e3, baErr * 1e3};
    if (std::isfinite(bc) && bcKnown) r.values << Quantity{QStringLiteral("Cathodic Tafel slope βc"), QStringLiteral("mV/decade"), bc * 1e3, bcErr * 1e3};
    if (std::isfinite(d.rate)) r.values << Quantity{QStringLiteral("Corrosion rate"), QStringLiteral("mm/year"), d.rate, d.rateErr};
    else
        r.findings << make(Finding::Note, QStringLiteral("No corrosion rate: the metal (equivalent weight and density) is not set."),
                           QStringLiteral("Choose the metal to convert icorr into mm/year (ASTM G102)."));
    // B = 1/(ln 10·(1/βa + 1/(βc·(1 + ρ)))): the slope of the fitted equation at Ecorr; Rp = B/icorr
    const double uc = std::isinf(bc) ? 0 : 1 / bc, b = 1 / (kLn10 * (1 / ba + uc / (1 + d.rho)));
    if (std::isfinite(b)) {
        double bErr, rpErr;
        const double dA = -b * b * kLn10, dC = dA / (1 + d.rho);   // by 1/βa and 1/βc
        if (useBv) {
            const double dR = -dA * uc * d.rho * kLn10 / std::pow(1 + d.rho, 2);
            const double gB[5] = {0, 0, dA, dC, dR}, gR[5] = {0, -kLn10 * b / icorr, dA / icorr, dC / icorr, dR / icorr};
            auto uncertainty = [&](const double *g) {
                double v = 0;
                for (int i = 0; i < fit.kind; ++i)
                    for (int j = 0; j < fit.kind; ++j) v += g[i] * fit.cov[i][j] * g[j];
                return std::sqrt(std::max(0.0, v));
            };
            bErr = uncertainty(gB);
            rpErr = std::hypot(uncertainty(gR), b / icorr * spread / icorr);
        } else {
            bErr = std::hypot(dA * baErr / (ba * ba), std::isinf(bc) ? 0 : dC * bcErr / (bc * bc));
            rpErr = b / icorr * std::hypot(bErr / b, icorrErr / icorr);
        }
        r.values << Quantity{QStringLiteral("Stern–Geary B"), QStringLiteral("mV"), b * 1e3, bErr * 1e3};
        r.values << Quantity{QStringLiteral("Rp = B/icorr"), QStringLiteral("Ω·cm²"), b / icorr, rpErr};
    }
    if (useBv && std::isfinite(d.icorrT)) {
        r.values << scaled(QStringLiteral("icorr from the Tafel lines"), d.icorrT, icorrTErr, QStringLiteral("A/cm²"));
        r.findings << make(Finding::Note,
                           QStringLiteral("The ± on icorr includes half the difference between the fit and the Tafel lines (%1 %).")
                               .arg(100 * std::abs(d.icorrT / d.icorr - 1), 0, 'f', 0),
                           QString());
    }
    return done();
}

// ------------------------------------------------------------------ polarisation resistance

Result polarisationResistance(const LprInput &in, LprDetail *detail) {
    Result r;
    LprDetail d;
    const Curve &c = in.curve;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    r.findings << checkCurve(c);
    const int n = int(c.i.size());
    if (n < 8 || c.v.size() != n) {
        r.findings << make(Finding::Stop, QStringLiteral("Too few points (%1) for the polarisation resistance.").arg(n),
                           QStringLiteral("Scan from 30 mV below to 30 mV above the corrosion potential at 0.167 mV/s."));
        return done();
    }
    d.area = areaOf(in.areaCm2, c.meta, &r.findings);
    const int end = firstSweepEnd(c.v, 0.003);
    const bool turned = cathodicPositive(c.v, c.i, 0, end);
    if (turned) r.findings << turnedRound();
    for (int k = 0; k <= end; ++k) d.e << c.v[k], d.j << (turned ? -c.i[k] : c.i[k]) / d.area;
    const int m = int(d.e.size());
    const double rate = sweepRate(c, 0, end);
    if (rate > 1.05e-3) r.findings << scanRateFinding(rate, QStringLiteral("the polarisation resistance"));
    d.ecorr = signChange(d.e, d.j, 0, m - 1);
    if (!std::isfinite(d.ecorr)) {
        r.findings << make(Finding::Stop, QStringLiteral("The current does not change sign: the scan does not pass the corrosion potential."),
                           QStringLiteral("Scan from −30 mV to +30 mV vs Eoc after the potential has settled."));
        return done();
    }
    // Rp is the tangent dE/dj at j = 0 (ASTM G59 eq 1). The potential is set and the current is measured, so the noise is
    // in j: a polynomial j(η) over the window, Rp = 1/(dj/dη) where j = 0. (E fitted against a noisy j comes out too flat.)
    // The square and cubic terms, which Butler–Volmer curves have, only when the data show them: with noise they bias it.
    struct Tangent {
        int n = 0;
        double e0 = kNaN, e0Err = 0, rp = kNaN, rpErr = 0;   // rp with the cell resistance
    };
    auto tangent = [&](double centre, double w) {
        QVector<double> x, y;
        for (int k = 0; k < m; ++k)
            if (std::abs(d.e[k] - centre) <= w * (1 + 1e-9)) x << d.e[k] - centre, y << d.j[k];
        Tangent t;
        t.n = int(x.size());
        Poly p = polyFit(x, y, 1);
        if (!p.ok) return t;
        for (int deg : {2, 3}) {
            const Poly q = t.n >= 3 * deg ? polyFit(x, y, deg) : Poly{};
            if (q.ok && std::abs(q.c[deg]) > (deg == 2 ? 2.5 : 4) * std::sqrt(q.cov[deg][deg] * q.s2)) p = q;
        }
        double z = 0;
        for (int it = 0; it < 30; ++it) z = std::clamp(z - p.at(z) / p.at(z, 1), -w, w);
        const double g = p.at(z, 1);
        if (!(std::abs(p.at(z)) < 1e-6 * std::abs(g) * w)) return t;   // the current does not pass zero here
        t.e0 = centre + z;
        t.e0Err = p.err(z) / std::abs(g);
        t.rp = 1 / g;
        t.rpErr = p.err(z, 1) / (g * g);
        return t;
    };
    double lo = INFINITY, hi = -INFINITY;
    for (double e : d.e) lo = std::min(lo, e - d.ecorr), hi = std::max(hi, e - d.ecorr);
    const double w = in.windowV > 0 ? in.windowV : 0.01;
    if (-lo < 0.8 * w || hi < 0.8 * w)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The scan reaches %1 below and %2 above Ecorr: less than the ±%3 used for the slope.")
                               .arg(mv(-lo)).arg(mv(hi)).arg(mv(w)),
                           QStringLiteral("Scan from −30 mV to +30 mV vs Eoc."));
    Tangent t = tangent(d.ecorr, w);
    if (std::isfinite(t.e0)) t = tangent(t.e0, w);   // the window about the fitted zero
    d.points = t.n;
    const double ruA = in.ruOhm * d.area;
    d.rp = t.rp - ruA;
    if (d.points < 5 || !std::isfinite(d.rp)) {
        r.findings << make(Finding::Stop, QStringLiteral("Only %1 points within ±%2 of Ecorr.").arg(d.points).arg(mv(w)),
                           QStringLiteral("Use a step of ≤ 1 mV."));
        return done();
    }
    d.ecorr = t.e0;
    // at least a tenth of a step: the potential itself is not known better
    d.ecorrErr = std::hypot(t.e0Err, 0.1 * (hi - lo) / (m - 1));
    d.slope = t.rp;
    d.intercept = t.e0;
    d.rpErr = t.rpErr;
    d.rpNarrow = tangent(d.ecorr, w / 2).rp - ruA;
    if (hi >= 1.8 * w && -lo >= 1.8 * w) d.rpWide = tangent(d.ecorr, 2 * w).rp - ruA;
    if (!(d.rp > 0)) {
        r.findings << make(Finding::Stop, QStringLiteral("The slope dE/di near Ecorr is not positive (less the cell resistance)."),
                           QStringLiteral("Check the cell resistance entered and the connections."));
        return done();
    }
    const bool noisy = d.rpErr > 0.25 * d.rp;
    if (noisy)
        r.findings << make(Finding::Warning,
                           QStringLiteral("Rp is uncertain by %1 %: the current is noisy against its change over ±%2.")
                               .arg(100 * d.rpErr / d.rp, 0, 'f', 0).arg(mv(w)),
                           QStringLiteral("Scan slowly with more points, from −30 mV to +30 mV; use a larger area or a shielded cell."));
    if (std::isfinite(d.rpWide) && std::abs(d.rpWide - d.rp) > 0.2 * d.rp && !noisy)
        r.findings << make(Finding::Note,
                           QStringLiteral("Over ±%1 the slope gives %2 Ω·cm², over ±%3 %4 Ω·cm²: the curve bends away from Ecorr, "
                                          "as Butler–Volmer kinetics do. The value at ±%3 is used.")
                               .arg(mv(2 * w)).arg(d.rpWide, 0, 'g', 3).arg(mv(w)).arg(d.rp, 0, 'g', 3));
    if (std::isfinite(d.rpNarrow) && std::abs(d.rpNarrow - d.rp) > 0.25 * d.rp && !noisy)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The slope over ±%1 (%2 Ω·cm²) differs from that over ±%3: noise or a drifting potential.")
                               .arg(mv(w / 2)).arg(d.rpNarrow, 0, 'g', 3).arg(mv(w)),
                           QStringLiteral("Let the potential settle (≤ 0.1 mV/min) and scan slowly."));
    if (in.ruOhm <= 0)
        r.findings << make(Finding::Note, QStringLiteral("The cell resistance is not subtracted: Rp includes it."),
                           QStringLiteral("Enter it (high-frequency intercept of a spectrum) when it is not small against Rp."));
    else if (in.ruOhm * d.area > 0.1 * (d.rp + in.ruOhm * d.area))
        r.findings << make(Finding::Warning,
                           QStringLiteral("The cell resistance is %1 % of the measured slope: Rp depends strongly on it.")
                               .arg(in.ruOhm * d.area / (d.rp + in.ruOhm * d.area) * 100, 0, 'f', 0),
                           QStringLiteral("Use a better-conducting electrolyte or a reference electrode closer to the sample."));
    // Stern–Geary B
    if (in.ba > 0) d.b = sternGeary(in.ba, in.bc);
    else if (in.bV > 0) d.b = in.bV;
    r.values << Quantity{QStringLiteral("Polarisation resistance Rp"), QStringLiteral("Ω·cm²"), d.rp, d.rpErr};
    r.values << Quantity{QStringLiteral("Corrosion potential Ecorr"), QStringLiteral("V"), d.ecorr, d.ecorrErr};
    if (std::isfinite(d.b)) {
        d.icorr = d.b / d.rp;
        d.icorrErr = d.icorr * d.rpErr / d.rp;
        r.values << scaled(QStringLiteral("Corrosion current icorr"), d.icorr, d.icorrErr, QStringLiteral("A/cm²"));
        r.values << Quantity{QStringLiteral("Stern–Geary B"), QStringLiteral("mV"), d.b * 1e3, 0};
        d.rate = corrosionRate(d.icorr, in.ew, in.density);
        d.rateErr = std::isfinite(d.rate) ? d.rate * d.rpErr / d.rp : 0;
        if (std::isfinite(d.rate)) r.values << Quantity{QStringLiteral("Corrosion rate"), QStringLiteral("mm/year"), d.rate, d.rateErr};
        r.findings << make(Finding::Note,
                           QStringLiteral("icorr = B/Rp is as good as B: Tafel slopes from another measurement (or literature) "
                                          "usually leave a factor of up to 2."));
    } else {
        r.findings << make(Finding::Note, QStringLiteral("No icorr: enter the Tafel slopes or the Stern–Geary constant B."),
                           QStringLiteral("Take the slopes from a Tafel scan of a twin sample (Rp first: the Tafel scan changes the surface)."));
    }
    return done();
}

// ------------------------------------------------------------------ cyclic polarisation

Result cyclicPolarisation(const CycPolInput &in, CycPolDetail *detail) {
    Result r;
    CycPolDetail d;
    const Curve &c = in.curve;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    r.findings << checkCurve(c);
    const int n = int(c.i.size());
    if (n < 20 || c.v.size() != n) {
        r.findings << make(Finding::Stop, QStringLiteral("Too few points (%1) for a cyclic polarisation.").arg(n));
        return done();
    }
    d.area = areaOf(in.areaCm2, c.meta, &r.findings);
    d.apex = firstSweepEnd(c.v, 0.005);
    const bool turned = cathodicPositive(c.v, c.i, 0, d.apex, true);
    for (int k = 0; k < n; ++k) d.e << c.v[k], d.j << (turned ? -c.i[k] : c.i[k]) / d.area;
    if (!(d.e[d.apex] > d.e[0] + 0.01) ||
        !std::all_of(d.e.cbegin(), d.e.cend(), [](double value) { return std::isfinite(value); })) {
        r.findings << make(Finding::Stop, QStringLiteral("The scan goes down first: a cyclic polarisation scans up (anodic) and back."),
                           QStringLiteral("Start near Eoc and scan in the positive direction."));
        return done();
    }
    if (turned) r.findings << turnedRound();
    d.apexE = d.e[d.apex];
    d.apexJ = d.j[d.apex];
    const bool reverse = d.apex < n - 6;
    const double rate = sweepRate(c, 0, d.apex);
    if (rate > 1.05e-3) r.findings << scanRateFinding(rate, QStringLiteral("a cyclic polarisation"));
    int at = -1;
    d.ecorr = signChange(d.e, d.j, 0, d.apex, &at);
    const int f0 = at > 0 ? at : 0;
    // breakdown: the last upward crossing of the threshold before the apex (an active peak falls back below it)
    const double thr = in.thresholdAcm2 > 0 ? in.thresholdAcm2 : 1e-4;
    if (d.j.first() >= thr) {
        r.findings << make(Finding::Stop, QStringLiteral("The forward scan starts at or above the breakdown threshold."));
        return done();
    }
    int bk = -1;
    for (int k = f0 + 1; k <= d.apex; ++k)
        if (d.j[k - 1] < thr && d.j[k] >= thr) bk = k;
    if (bk > 0 && d.j[d.apex] >= thr) {
        const double l0 = std::log10(std::max(d.j[bk - 1], 1e-30)), l1 = std::log10(d.j[bk]);
        d.ebreak = d.e[bk - 1] + (d.e[bk] - d.e[bk - 1]) * (std::log10(thr) - l0) / (l1 - l0);
    }
    // the passive region: from 30 mV above Ecorr (or the start) to 20 mV below the breakdown (or the apex)
    {
        const double from = (std::isfinite(d.ecorr) ? d.ecorr : d.e[0]) + 0.03, to = (std::isfinite(d.ebreak) ? d.ebreak : d.apexE) - 0.02;
        // past an active peak: start where the current has fallen from its largest value before 'to'
        QVector<int> idx;
        for (int k = f0; k <= d.apex; ++k)
            if (d.e[k] >= from && d.e[k] <= to && d.j[k] > 0) idx << k;
        if (idx.size() >= 5) {
            // the stretch whose current stays within a factor of 3 of its median, longest in potential
            QVector<double> js;
            for (int k : idx) js << d.j[k];
            const double med = median(js);
            int bestA = -1, bestB = -1, a = -1;
            for (int q = 0; q < idx.size(); ++q) {
                const bool flat = d.j[idx[q]] < 3 * med && d.j[idx[q]] > med / 3;
                if (flat && a < 0) a = q;
                if ((!flat || q == idx.size() - 1) && a >= 0) {
                    const int b = flat ? q : q - 1;
                    if (bestA < 0 || d.e[idx[b]] - d.e[idx[a]] > d.e[idx[bestB]] - d.e[idx[bestA]]) bestA = a, bestB = b;
                    a = -1;
                }
            }
            if (bestA >= 0 && d.e[idx[bestB]] - d.e[idx[bestA]] >= 0.1 && med < 0.3 * thr) {
                d.passive = true;
                d.passiveFrom = d.e[idx[bestA]];
                d.passiveTo = d.e[idx[bestB]];
                QVector<double> pj;
                for (int q = bestA; q <= bestB; ++q) pj << d.j[idx[q]];
                d.ipass = median(pj);
                double s = 0;
                for (double x : pj) s += std::pow(std::log10(x / d.ipass), 2);
                d.ipassErr = d.ipass * kLn10 * std::sqrt(s / pj.size());   // the spread over the region
            }
        }
    }
    // The first reverse leg against the first forward leg, on a logarithmic scale: the loop is where the reverse current stays
    // clearly above the forward one over a range of potential. (The area on a linear scale is that of the last 50 mV.)
    double cover = 0, binErr = 0;   // V below the breakdown (or the vertex) that the reverse scan reaches; scatter of a bin
    if (reverse) {
        QVector<double> eb, lb, diff;   // the reverse points: potential, log ratio, difference of the currents
        double floor = 1e-12;           // below it the scale is linear: the noise of the smallest currents, a share of ipass
        {
            QVector<QPair<double, double>> q;
            for (int k = 1; k + 1 < n; ++k)
                if (k != d.apex) q << qMakePair(std::abs(d.j[k]), std::abs(d.j[k] - 0.5 * (d.j[k - 1] + d.j[k + 1])) / 1.22);
            std::sort(q.begin(), q.end());
            QVector<double> low;
            for (int k = 0; k < std::max(5, int(q.size()) / 10) && k < q.size(); ++k) low << q[k].second;
            floor = std::max({floor, 3 * 1.48 * median(low), d.passive ? 0.05 * d.ipass : 0.0});
        }
        auto slog = [&](double j) { return std::asinh(j / (2 * floor)) / kLn10; };
        double minE = d.apexE;
        for (int k = d.apex + 1; k < n; ++k) {
            if (d.e[k] > minE + 0.005) break;
            if (d.e[k] >= minE) continue;
            minE = d.e[k];
            double lf = kNaN, jf = kNaN;
            for (int m = 1; m <= d.apex; ++m)
                if ((d.e[k] - d.e[m - 1]) * (d.e[k] - d.e[m]) <= 0 && d.e[m] != d.e[m - 1]) {
                    const double w = (d.e[k] - d.e[m - 1]) / (d.e[m] - d.e[m - 1]);
                    lf = slog(d.j[m - 1]) * (1 - w) + slog(d.j[m]) * w;
                    jf = d.j[m - 1] * (1 - w) + d.j[m] * w;
                    break;
                }
            if (!std::isfinite(lf)) continue;
            eb << d.e[k], lb << slog(d.j[k]) - lf, diff << d.j[k] - jf;
        }
        const int m = int(eb.size());
        cover = (std::isfinite(d.ebreak) ? d.ebreak : d.apexE) - minE;
        const double stepE = m > 1 ? (eb.first() - eb.last()) / (m - 1) : 0.001;
        QVector<double> sd;
        for (int k = 1; k + 1 < m; ++k) sd << std::abs(lb[k] - 0.5 * (lb[k - 1] + lb[k + 1])) / 1.22;
        const double scatter = sd.isEmpty() ? 0 : 1.48 * median(sd);
        double width = std::max(0.010, 3 * stepE);
        if (scatter / std::sqrt(width / stepE) > 0.05) width = std::max(width, 0.030);
        binErr = 1.25 * scatter / std::sqrt(std::max(1.0, width / stepE));
        const double tol = std::max(0.08, 2.5 * binErr);
        // the run of bins with the reverse current above, over Ecorr, that has the largest area: a pitting loop, not a wide
        // stretch lower down where the passive current is a little higher than before
        const double bottom = (std::isfinite(d.ecorr) ? d.ecorr + 0.02 : -INFINITY);
        struct Bin { int a, b; double l; };
        QVector<Bin> bins;
        for (int a = 0; a < m;) {
            int b = a;
            while (b < m && eb[a] - eb[b] < width) ++b;
            if (b - a >= 2 && eb[b - 1] >= bottom) bins << Bin{a, b - 1, median(lb.mid(a, b - a))};
            a = b;
        }
        auto topOf = [&](int a, int b) {   // two bins agree: not one outlying bin
            double top = -INFINITY;
            for (int k = a; k <= b; ++k) top = std::max(top, a == b ? bins[k].l : std::min(bins[k].l, bins[k < b ? k + 1 : k - 1].l));
            return top;
        };
        auto running = [&](int q) { const int h = int(std::lround(width / stepE / 4)); return median(lb.mid(std::max(0, q - h), std::min(m - 1, q + h) - std::max(0, q - h) + 1)); };
        auto endOf = [&](int b) {   // down to where the running median meets the forward scan
            int k = bins[b].a;
            while (k < m && running(k) > 0.5 * tol) ++k;
            return k;
        };
        // a run that passes the whole pitting verdict below (factor above 2, wide enough, reaching 30 mV below Eb) is
        // preferred to a larger one that does not: a loop at high currents near the vertex must not hide one below it
        const bool brokeAt = std::isfinite(d.ebreak);
        int bestA = -1, bestB = -2;
        double most = 0;
        bool bestPit = false;
        for (int k = 0, from = -1; k <= bins.size(); ++k) {
            const bool above = k < bins.size() && bins[k].l > tol;
            if (above && from < 0) from = k;
            if (!above && from >= 0) {
                double size = 0;
                for (int q = from; q < k; ++q) size += median(diff.mid(bins[q].a, bins[q].b - bins[q].a + 1));
                const double topL = topOf(from, k - 1), endE = eb[std::min(endOf(k - 1), m - 1)], wideE = eb[bins[from].a] - endE;
                const bool pit = topL > std::log10(2.0) && wideE >= (brokeAt ? 0.05 : 0.1) && (!brokeAt || endE < d.ebreak - 0.03) &&
                                 (d.passive || (topL > 1 && wideE >= 0.1));
                if ((pit && !bestPit) || (pit == bestPit && size > most)) most = size, bestA = from, bestB = k - 1, bestPit = pit;
                from = -1;
            }
        }
        if (bestA >= 0) {
            const double top = topOf(bestA, bestB);
            d.loopFactor = std::pow(10, top);
            d.loopTop = eb[bins[bestA].a];
            const int k = endOf(bestB);
            d.loopBottom = eb[std::min(k, m - 1)];
            d.positiveHysteresis = d.loopFactor > 1.5;
            if (k < m - 1 && d.positiveHysteresis && d.loopFactor > 2 && (!std::isfinite(d.ebreak) || eb[k] < d.ebreak)) {
                // the straight line through the last stretch of the loop, extended to equal currents
                double sx = 0, sy = 0, sxx = 0, sxy = 0;
                int c0 = 0;
                for (int q = k; q >= 0 && eb[q] <= eb[k] + std::max(0.006, 3 * stepE); --q)
                    sx += eb[q], sy += running(q), sxx += eb[q] * eb[q], sxy += eb[q] * running(q), ++c0;
                const double den = c0 * sxx - sx * sx, slope = den > 0 ? (c0 * sxy - sx * sy) / den : 0;
                double e0 = eb[k];
                if (slope > 0) e0 = std::clamp(sx / c0 - sy / c0 / slope, eb[k] - 0.02, eb[k]);
                d.erp = e0;
                d.erpErr = std::sqrt(std::pow(stepE, 2) + std::pow(width / 4, 2) + std::pow(eb[k] - e0, 2) + (slope > 0 ? std::pow(std::min(0.05, binErr / slope), 2) : 0));
            }
            d.loopArea = 0;
            for (int q = bins[bestA].a + 1; q <= std::min(k, m - 1); ++q) d.loopArea += 0.5 * (diff[q] + diff[q - 1]) * (eb[q - 1] - eb[q]);
        } else {
            d.loopArea = 0;
            for (int q = 1; q < m && eb[q] >= bottom; ++q) d.loopArea += 0.5 * (diff[q] + diff[q - 1]) * (eb[q - 1] - eb[q]);
        }
    } else {
        r.findings << make(Finding::Warning, QStringLiteral("No reverse scan: the repassivation potential and the hysteresis need one."),
                           QStringLiteral("Reverse the scan when the current reaches 5 mA (ASTM G61) or at the apex potential, and scan "
                                          "back to Ecorr."));
    }
    if (!d.passive)
        r.findings << make(Finding::Note,
                           QStringLiteral("No passive region (a current that stays flat over ≥ 100 mV): the metal dissolves actively. A "
                                          "breakdown potential means little then."),
                           QStringLiteral("For pitting of a passive alloy scan from Ecorr in a solution in which it passivates."));
    int ebreakAt = -1;
    if (!std::isfinite(d.ebreak) && bk >= 0) {
        r.findings << make(Finding::Warning, QStringLiteral("Current crossed the threshold and fell below it before reversal."));
    } else if (!std::isfinite(d.ebreak)) {
        r.findings << make(Finding::Note,
                           QStringLiteral("No breakdown up to %1: the current stays below %2 (the threshold).")
                               .arg(volts(d.apexE)).arg(withUnit(thr, QStringLiteral("A/cm²"))),
                           QStringLiteral("Scan higher (until 5 mA or oxygen evolution) to find Eb."));
        r.values << Quantity{QStringLiteral("Highest potential, no breakdown"), QStringLiteral("V"), d.apexE, 0};
    } else {
        ebreakAt = int(r.values.size());
        r.values << Quantity{QStringLiteral("Breakdown potential Eb"), QStringLiteral("V"), d.ebreak,
                             std::abs(d.e[std::min(bk, n - 1)] - d.e[std::max(bk - 1, 0)])};
    }
    // the verdict
    const bool broke = std::isfinite(d.ebreak);
    if (reverse) {
        const double wide = std::isfinite(d.loopTop) ? d.loopTop - d.loopBottom : 0;
        const bool below = !broke || d.loopBottom < d.ebreak - 0.03;   // also where the forward scan was still passive
        const QString range = std::isfinite(d.loopTop) ? QStringLiteral("from %1 down to %2 the reverse current is above the forward one, by up to a factor of %3")
                                                             .arg(volts(d.loopTop), volts(d.loopBottom))
                                                             .arg(d.loopFactor < 10 ? QString::number(d.loopFactor, 'g', 2) : QString::number(10 * std::round(d.loopFactor / 10), 'f', 0))
                                                       : QString();
        const QString open = std::isfinite(d.erp) || !(wide > 0) ? QString() : QStringLiteral(" and does not come back to it");
        if (d.loopFactor > 2 && wide >= (broke ? 0.05 : 0.1) && below && (d.passive || (d.loopFactor > 10 && wide >= 0.1))) {
            d.pitting = Pitting::Likely;
            r.findings << make(Finding::Note,
                               QStringLiteral("Pitting (or crevice corrosion) likely: %1%2. Pits that started above Eb kept growing.").arg(range, open),
                               QStringLiteral("Look at the surface: the curve alone does not tell pits from a crevice at the seal."));
            if (broke) r.values[ebreakAt].name = QStringLiteral("Breakdown (pitting) potential Eb");
        } else if (d.loopFactor > 1.5 && !d.passive) {
            r.findings << make(Finding::Note,
                               QStringLiteral("Pitting not decided: %1%2, but the curve shows no passive region. A surface roughened by "
                                              "general dissolution does the same.").arg(range, open),
                               QStringLiteral("Look at the surface."));
        } else if (d.loopFactor > 1.5) {
            r.findings << make(Finding::Note, QStringLiteral("Pitting not decided: the loop is small; %1%2.").arg(range, open),
                               cover < 0.1 ? QStringLiteral("Scan back further, down to the corrosion potential.")
                                           : QStringLiteral("Look at the surface, or reverse at a higher current."));
        } else if (2.5 * binErr > 0.3) {
            r.findings << make(Finding::Warning,
                               QStringLiteral("Pitting not decided: the current is too noisy to tell the two scan directions apart."),
                               QStringLiteral("Use a shielded cell and a larger area."));
        } else if (cover < (broke ? 0.05 : 0.1)) {
            r.findings << make(Finding::Warning,
                               QStringLiteral("Pitting not decided: the reverse scan ends %1. Near the vertex the cell "
                                              "resistance makes both directions alike.")
                                   .arg(!broke ? QStringLiteral("%1 below the vertex").arg(mv(cover))
                                        : cover > 0 ? QStringLiteral("%1 below Eb").arg(mv(cover)) : QStringLiteral("above Eb")),
                               QStringLiteral("Scan back further, down to the corrosion potential."));
        } else {
            d.pitting = Pitting::NotSeen;
            if (broke && d.passive)
                r.findings << make(Finding::Note,
                                   QStringLiteral("Pitting not seen: below the vertex the reverse current is not above the forward one. The rise "
                                                  "at Eb is transpassive dissolution or oxygen evolution."),
                                   QStringLiteral("Look at the surface: without pits the breakdown is not pitting."));
            else
                r.findings << make(Finding::Note, broke ? QStringLiteral("Pitting not seen: the reverse current is not above the forward one.")
                                                        : QStringLiteral("Pitting not seen up to %1: the reverse current is not above the forward one.").arg(volts(d.apexE)));
        }
    }
    if (reverse && d.pitting == Pitting::Likely && !std::isfinite(d.erp))
        r.findings << make(Finding::Warning, QStringLiteral("The reverse scan does not meet the forward scan: the loop stays open, no Erp."),
                           QStringLiteral("Scan back further, down to the corrosion potential."));
    if (std::isfinite(d.erp)) {
        r.values << Quantity{QStringLiteral("Repassivation potential Erp"), QStringLiteral("V"), d.erp, d.erpErr};
        if (broke) r.values << Quantity{QStringLiteral("Eb − Erp"), QStringLiteral("mV"), (d.ebreak - d.erp) * 1e3, std::hypot(d.erpErr, r.values[ebreakAt].error) * 1e3};
        if (std::isfinite(d.ecorr) && d.erp < d.ecorr + 0.02 && d.pitting == Pitting::Likely)
            r.findings << make(Finding::Warning,
                               QStringLiteral("Pits repassivate only at or below the corrosion potential: once started they keep growing "
                                              "at the free potential."),
                               QStringLiteral("Not safe in this solution: consider a more resistant alloy or a lower chloride content."));
    }
    if (d.passive) r.values << scaled(QStringLiteral("Passive current density"), d.ipass, d.ipassErr, QStringLiteral("A/cm²"));
    if (std::isfinite(d.ecorr)) r.values << Quantity{QStringLiteral("Corrosion potential Ecorr"), QStringLiteral("V"), d.ecorr, 0};
    if (std::isfinite(d.loopArea) && reverse) r.values << scaled(QStringLiteral("Hysteresis loop area"), d.loopArea, 0, QStringLiteral("A·V/cm²"));
    return done();
}

// ------------------------------------------------------------------ open circuit

Result openCircuit(const Curve &c0, OcpDetail *detail) {
    Result r;
    OcpDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    for (const QString &a : c0.meta.assumptions) r.findings << make(Finding::Note, a);
    if (c0.meta.aborted)
        r.findings << make(Finding::Warning, QStringLiteral("The record was stopped before its end: the last value is where it stopped."));
    QVector<double> t, v;
    for (int k = 0; k < c0.t.size() && k < c0.v.size(); ++k)
        if (std::isfinite(c0.t[k]) && std::isfinite(c0.v[k]) && (t.isEmpty() || c0.t[k] > t.last())) t << c0.t[k], v << c0.v[k];
    const int n = int(t.size());
    if (n < 10) {
        r.findings << make(Finding::Stop, QStringLiteral("Too few points (%1) for an open-circuit record.").arg(n),
                           QStringLiteral("Record at least 10 minutes with a point every 1–10 s."));
        return done();
    }
    d.span = t.last() - t.first();
    // the tail: the last tenth (≥ 10 points), its drift over the last fifth
    const int tail = std::max(10, n / 10), win = std::max(10, n / 5);
    {
        double s = 0, s2 = 0;
        for (int k = n - tail; k < n; ++k) s += v[k], s2 += v[k] * v[k];
        d.eFinal = s / tail;
        const double sd = std::sqrt(std::max(0.0, s2 / tail - d.eFinal * d.eFinal));
        QVector<double> tt, vv;
        for (int k = n - win; k < n; ++k) tt << t[k], vv << v[k];
        const Line l = fitLine(tt, vv);
        d.drift = l.slope;
        d.driftErr = l.slopeErr;
        d.noise = l.sd;
        const double tailSpan = t[n - 1] - t[n - tail];
        d.eFinalErr = std::max(sd / std::sqrt(double(tail)), std::abs(d.drift) * tailSpan / 2);
    }
    // metastable transients: a drop of more than 5× the point-to-point scatter (and ≥ 1 mV) that recovers
    {
        QVector<double> dv;
        for (int k = 1; k < n; ++k) dv << std::abs(v[k] - v[k - 1]);
        const double mad = median(dv);
        for (int k = 1; k < n - 1; ++k) {
            const double drop = v[k - 1] - v[k];
            if (drop > std::max(1e-3, 5 * mad)) {
                for (int q = k + 1; q < std::min(n, k + 30); ++q)
                    if (v[q] > v[k] + 0.5 * drop) {
                        ++d.transients;
                        k = q;
                        break;
                    }
            }
        }
    }
    // the approach: E = E∞ + A·exp(−(t−t0)/τ) (grid in τ, then least squares)
    {
        const double t0 = t.first();
        double bestS = INFINITY, bestTau = kNaN;
        for (int g = 0; g <= 120; ++g) {
            const double tau = d.span / 50 * std::pow(500.0, g / 120.0);
            QVector<double> x;
            for (int k = 0; k < n; ++k) x << std::exp(-(t[k] - t0) / tau);
            const Line l = fitLine(x, v);
            if (!std::isfinite(l.slope)) continue;
            double s = 0;
            for (int k = 0; k < n; ++k) s += std::pow(v[k] - l.intercept - l.slope * x[k], 2);
            if (s < bestS) bestS = s, bestTau = tau;
        }
        if (std::isfinite(bestTau)) {
            QVector<double> x;
            for (int k = 0; k < n; ++k) x << t[k] - t0;
            QVector<double> xe;
            for (int k = 0; k < n; ++k) xe << std::exp(-x[k] / bestTau);
            const Line l0 = fitLine(xe, v);
            const LsqResult f = lsqFit([](const QVector<double> &p, double x) { return p[0] + p[1] * std::exp(-x / p[2]); }, x, v,
                                       {l0.intercept, l0.slope, bestTau}, {-INFINITY, -INFINITY, d.span / 100}, {INFINITY, INFINITY, d.span * 20});
            if (f.ok && std::isfinite(f.err[0]) && f.p[2] > d.span / 99 && f.p[2] < d.span * 19.9 &&
                std::abs(f.p[1]) > 3 * d.noise) {
                d.einf = f.p[0];
                d.einfErr = f.err[0];
                d.tau = f.p[2];
                d.tauErr = f.err[2];
            }
        }
    }
    const double perMin = std::abs(d.drift) * 60e3;   // mV/min
    d.steady = perMin <= 0.1;
    if (d.steady)
        r.findings << make(Finding::Note, QStringLiteral("Steady: the drift over the last fifth is %1 mV/min (≤ 0.1 mV/min).").arg(d.drift * 60e3, 0, 'f', 3));
    else if (perMin <= 1)
        r.findings << make(Finding::Warning, QStringLiteral("Still drifting by %1 mV/min at the end.").arg(d.drift * 60e3, 0, 'f', 2),
                           QStringLiteral("Wait until the drift is below 0.1 mV/min before a polarisation measurement."));
    else
        r.findings << make(Finding::Warning,
                           QStringLiteral("The potential still drifts by %1 mV/min: far from steady.").arg(d.drift * 60e3, 0, 'f', 1),
                           QStringLiteral("Wait longer (an hour is common, ASTM G59 records 5 and 55 min); check the reference electrode "
                                          "and that the sample is fully wetted."));
    if (std::isfinite(d.tau) && d.tau > d.span / 3)
        r.findings << make(Finding::Note,
                           QStringLiteral("The potential settles with a time constant of %1, longer than a third of the record: the "
                                          "extrapolated final value is uncertain.").arg(d.tau >= 120 ? QStringLiteral("%1 min").arg(d.tau / 60, 0, 'f', 0)
                                                                                                        : QStringLiteral("%1 s").arg(d.tau, 0, 'f', 0)));
    if (d.transients > 0)
        r.findings << make(Finding::Note,
                           QStringLiteral("%1 sudden drops that recovered: metastable pitting (or a disturbance of the reference).").arg(d.transients),
                           QStringLiteral("A cyclic polarisation tells whether pits can grow."));
    if (d.span < 600)
        r.findings << make(Finding::Note, QStringLiteral("A short record (%1 s).").arg(d.span, 0, 'f', 0),
                           QStringLiteral("Record at least 10 minutes; ASTM G59 takes the potential after 55 minutes."));
    if (d.noise > 2e-3)
        r.findings << make(Finding::Warning, QStringLiteral("The potential scatters by %1 about its trend.").arg(mv(d.noise)),
                           QStringLiteral("Check the reference electrode (air bubble, blocked frit) and shield the cell."));
    r.values << Quantity{QStringLiteral("Open-circuit potential (end)"), QStringLiteral("V"), d.eFinal, d.eFinalErr};
    r.values << Quantity{QStringLiteral("Potential drift at the end"), QStringLiteral("mV/min"), d.drift * 60e3, d.driftErr * 60e3};
    if (std::isfinite(d.einf)) {
        r.values << Quantity{QStringLiteral("Extrapolated final potential E∞"), QStringLiteral("V"), d.einf, d.einfErr};
        r.values << Quantity{QStringLiteral("Settling time constant τ"), QStringLiteral("min"), d.tau / 60, d.tauErr / 60};
    }
    r.values << Quantity{QStringLiteral("Length of the open-circuit record"), QStringLiteral("min"), d.span / 60, 0};
    return done();
}

// ------------------------------------------------------------------ rotating disc

double rotationOf(const Curve &c) {
    for (auto it = c.meta.settings.cbegin(); it != c.meta.settings.cend(); ++it) {
        const QString k = it.key().toUpper();
        if (k == QLatin1String("ROTATION") || k == QLatin1String("RPM") || k.contains(QLatin1String("ROTAT")) || k.contains(QLatin1String("RDESPEED"))) {
            const double x = c.meta.setting(it.key());
            if (x > 0) return x;
        }
    }
    const QRegularExpression re(QStringLiteral("(\\d+(?:\\.\\d+)?)\\s*rpm"), QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(QFileInfo(c.meta.path).completeBaseName());
    if (m.hasMatch()) return m.captured(1).toDouble();
    return kNaN;
}

Result rotatingDisc(const RdeInput &in, RdeDetail *detail) {
    Result r;
    RdeDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        r.findings = joinRepeated(r.findings);
        return r;
    };
    struct Row {
        int idx;
        double rpm;
        QVector<double> e, i;
    };
    QVector<Row> rows;
    double area = in.areaCm2;
    for (int k = 0; k < in.curves.size(); ++k) {
        const Curve &c = in.curves[k].curve;
        const QString name = QFileInfo(c.meta.path).fileName();
        for (const Finding &f : checkCurve(c))
            if (f.level != Finding::Note) r.findings << Finding{f.level, name + QStringLiteral(": ") + f.text, f.advice};
        const double rpm = in.curves[k].rpm > 0 ? in.curves[k].rpm : rotationOf(c);
        if (!(rpm > 0)) {
            r.findings << make(Finding::Stop, QStringLiteral("%1: the rotation rate is not known.").arg(name),
                               QStringLiteral("Enter it in the table (rpm), or put it in the file name, e.g. \"LSV 1600rpm\"."));
            continue;
        }
        if (!(area > 0) && c.meta.areaCm2 > 0) area = c.meta.areaCm2;
        const int end = firstSweepEnd(c.v, 0.005);
        Row row{k, rpm, {}, {}};
        for (int q = 0; q <= end; ++q) row.e << c.v[q], row.i << c.i[q];
        if (row.e.size() < 10) {
            r.findings << make(Finding::Stop, QStringLiteral("%1: too few points.").arg(name));
            continue;
        }
        const double rate = sweepRate(c, 0, end);
        if (rate > 0.0205)
            r.findings << make(Finding::Warning, QStringLiteral("%1: scanned at %2 mV/s; the current is then not at steady state.").arg(name).arg(rate * 1e3, 0, 'g', 3),
                               QStringLiteral("Scan at 5–10 mV/s for rotating-disc work."));
        rows << row;
    }
    if (blocks(r.findings)) return done();
    if (!(area > 0)) {
        area = 1;
        r.findings << make(Finding::Note, QStringLiteral("No electrode area given: 1 cm² used."), QStringLiteral("Enter the disc's area."));
    }
    d.area = area;
    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.rpm < b.rpm; });
    QVector<double> distinct;
    for (const Row &w : rows)
        if (distinct.isEmpty() || std::abs(w.rpm - distinct.last()) > 1) distinct << w.rpm;
    if (distinct.size() < 2) {
        r.findings << make(Finding::Stop, QStringLiteral("%1 rotation rate(s): Levich and Koutecký–Levich need several.").arg(distinct.size()),
                           QStringLiteral("Record the same sweep at 4–6 rates, e.g. 400, 900, 1600, 2500 and 3600 rpm."));
        return done();
    }
    if (distinct.size() < 4)
        r.findings << make(Finding::Warning, QStringLiteral("Only %1 rotation rates: the straight lines are poorly checked.").arg(distinct.size()),
                           QStringLiteral("Use 4–6 rates spanning a factor of 9 or more (400–3600 rpm)."));
    if (distinct.first() < 100 || distinct.last() > 10000)
        r.findings << make(Finding::Warning, QStringLiteral("Rates below 100 or above 10 000 rpm: the flow is not the ideal laminar one."),
                           QStringLiteral("Keep to about 100–4000 rpm."));
    const Row &top = rows.last();
    // the sign of the current where it is largest: reduction (negative) or oxidation
    {
        double imax = 0;
        for (double x : top.i)
            if (std::abs(x) > std::abs(imax)) imax = x;
        d.cathodic = imax < 0;
    }
    const double sg = d.cathodic ? -1 : 1;
    auto at = [](const Row &w, double e) { return interp(w.e, w.i, 0, int(w.e.size()) - 1, e); };
    // the limiting current's potential: where the top curve is flattest among points above 80 % of its largest current
    double eLim = in.potential;
    {
        const int m = int(top.e.size());
        double big = 0;
        for (double x : top.i) big = std::max(big, x * sg);
        double bestSlope = INFINITY;
        for (int k = 0; k < m; ++k) {
            if (top.i[k] * sg < 0.8 * big) continue;
            QVector<double> x, y;
            for (int q = 0; q < m; ++q)
                if (std::abs(top.e[q] - top.e[k]) <= 0.025) x << top.e[q], y << top.i[q] * sg;
            const Line l = fitLine(x, y);
            if (!std::isfinite(l.slope) || x.size() < 3) continue;
            const double rel = std::abs(l.slope) * 0.1 / std::max(big, 1e-30);
            if (!std::isfinite(in.potential) && rel < bestSlope) bestSlope = rel, eLim = top.e[k];
            if (std::isfinite(in.potential) && std::abs(top.e[k] - in.potential) < 0.003) bestSlope = rel;
        }
        d.plateauSlope = bestSlope;
    }
    d.potential = eLim;
    if (!std::isfinite(eLim)) {
        r.findings << make(Finding::Stop, QStringLiteral("No potential for the limiting current."), QStringLiteral("Enter it."));
        return done();
    }
    if (std::isfinite(d.plateauSlope) && d.plateauSlope > 0.05)
        r.findings << make(Finding::Warning,
                           QStringLiteral("No clear plateau: at %1 the current still changes by %2 % per 100 mV.").arg(volts(eLim)).arg(d.plateauSlope * 100, 0, 'f', 0),
                           QStringLiteral("Scan further past the wave, or choose the potential where the curves are flat."));
    // Koutecký–Levich potential: where the top curve reaches half its limiting current
    double eKl = in.klPotential;
    if (!std::isfinite(eKl)) {
        const double half = 0.5 * at(top, eLim) * sg;
        for (int k = 1; k < top.e.size(); ++k)
            if ((top.i[k - 1] * sg - half) * (top.i[k] * sg - half) <= 0 && top.i[k] != top.i[k - 1]) {
                eKl = top.e[k - 1] + (top.e[k] - top.e[k - 1]) * (half - top.i[k - 1] * sg) / ((top.i[k] - top.i[k - 1]) * sg);
                break;
            }
    }
    d.klPotential = eKl;
    for (const Row &w : rows) {
        const double il = at(w, eLim) * sg, ik = std::isfinite(eKl) ? at(w, eKl) * sg : kNaN;
        if (!std::isfinite(il)) {
            r.findings << make(Finding::Stop, QStringLiteral("The sweep at %1 rpm does not reach %2.").arg(w.rpm).arg(volts(eLim)),
                               QStringLiteral("Record all rates over the same potential range."));
            return done();
        }
        d.order << w.idx;
        d.rpm << w.rpm;
        d.omegaHalf << std::sqrt(2 * kPiC * w.rpm / 60);
        d.iLim << il;
        d.iKl << ik;
    }
    // Levich: iL against ω^½; the line with an intercept checks that it passes the origin
    const Line lev = fitLine(d.omegaHalf, d.iLim);
    d.levIntercept = lev.intercept;
    d.levInterceptErr = lev.interceptErr;
    d.levR2 = lev.r2;
    {
        double sxy = 0, sxx = 0;
        for (int k = 0; k < d.iLim.size(); ++k) sxy += d.omegaHalf[k] * d.iLim[k], sxx += d.omegaHalf[k] * d.omegaHalf[k];
        d.levSlope = sxy / sxx;
        double ss = 0;
        for (int k = 0; k < d.iLim.size(); ++k) ss += std::pow(d.iLim[k] - d.levSlope * d.omegaHalf[k], 2);
        d.levSlopeErr = d.iLim.size() > 1 ? std::sqrt(ss / (d.iLim.size() - 1) / sxx) : 0;
    }
    double ilMax = 0;
    for (double x : d.iLim) ilMax = std::max(ilMax, x);
    if (d.iLim.size() >= 3 && lev.r2 < 0.99)
        r.findings << make(Finding::Warning, QStringLiteral("The limiting currents do not lie on a straight line against ω^½ (r² = %1).").arg(lev.r2, 0, 'f', 3),
                           QStringLiteral("Check the rotation rates and that each sweep reached steady state."));
    const bool interceptMatters = d.iLim.size() >= 3 && std::abs(lev.intercept) > 2 * lev.interceptErr && std::abs(lev.intercept) > 0.05 * ilMax;
    if (interceptMatters)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The Levich line misses the origin (intercept %1 of the largest current): the current is not purely "
                                          "mass-transport limited at %2.").arg(std::abs(lev.intercept) / ilMax, 0, 'f', 2).arg(volts(eLim)),
                           QStringLiteral("Use the Koutecký–Levich result, or a potential further along the plateau."));
    // Koutecký–Levich: 1/i against ω^-½
    {
        QVector<double> x, y;
        for (int k = 0; k < d.iKl.size(); ++k)
            if (d.iKl[k] > 0) x << 1 / d.omegaHalf[k], y << 1 / d.iKl[k];
        if (x.size() >= 2) {
            const Line kl = fitLine(x, y);
            d.klSlope = kl.slope;
            d.klSlopeErr = kl.slopeErr;
            d.klIntercept = kl.intercept;
            d.klInterceptErr = kl.interceptErr;
            d.klR2 = kl.r2;
            if (kl.intercept > 0 && (x.size() < 3 || kl.intercept > 2 * kl.interceptErr)) {
                d.ik = 1 / kl.intercept;
                d.ikErr = d.ik * d.ik * kl.interceptErr;
            } else {
                r.findings << make(Finding::Note,
                                   QStringLiteral("At %1 the Koutecký–Levich line passes through the origin: no kinetic limitation there.").arg(volts(eKl)),
                                   QStringLiteral("For the kinetic current choose a potential at the foot of the wave."));
            }
            if (x.size() >= 3 && kl.r2 < 0.99)
                r.findings << make(Finding::Warning, QStringLiteral("The Koutecký–Levich plot is not straight (r² = %1).").arg(kl.r2, 0, 'f', 3),
                                   QStringLiteral("Curved K–L lines point to a film, a porous layer or a reaction mechanism that changes with rate."));
        }
    }
    const double c = in.concMolL > 0 ? in.concMolL * 1e-3 : kNaN;   // mol/cm³
    const double nuTerm = std::pow(in.nuCm2s > 0 ? in.nuCm2s : 0.01, -1.0 / 6);
    const double kLev = 0.620 * kFaradayC * area * nuTerm;            // × n · D^(2/3) · C
    const bool levich = d.levSlope > 0 && lev.slope > 0 && std::isfinite(lev.r2) && lev.r2 >= 0.99 &&
                        std::isfinite(d.plateauSlope) && d.plateauSlope <= 0.05 && !interceptMatters;
    if (!levich) {
        d.levSlope = d.levSlopeErr = kNaN;
        r.findings << make(Finding::Warning, QStringLiteral("No supported Levich slope."));
    }
    if (levich && in.electrons > 0 && std::isfinite(c)) {
        d.d = std::pow(d.levSlope / (kLev * in.electrons * c), 1.5);
        d.dErr = 1.5 * d.d * d.levSlopeErr / d.levSlope;
    }
    if (in.diffCm2s > 0 && std::isfinite(c)) {
        const double dd = std::pow(in.diffCm2s, 2.0 / 3);
        if (levich) {
            d.nLev = d.levSlope / (kLev * dd * c);
            d.nLevErr = d.nLev * d.levSlopeErr / d.levSlope;
        }
        if (d.klSlope > 0) {
            d.nKl = 1 / (d.klSlope * kLev * dd * c);
            d.nKlErr = d.nKl * d.klSlopeErr / d.klSlope;
        }
    }
    if (std::isfinite(d.d)) {
        r.values << Quantity{QStringLiteral("Diffusion coefficient D (Levich)"), QStringLiteral("cm²/s"), d.d, d.dErr};
        if (d.d < 1e-7 || d.d > 1e-4)
            r.findings << make(Finding::Warning, QStringLiteral("D = %1 cm²/s is far from the usual 10⁻⁶–10⁻⁵ cm²/s of small species in water.").arg(d.d, 0, 'g', 2),
                               QStringLiteral("Check n, the concentration, the area and the viscosity."));
    } else if (std::isfinite(d.nLev)) {
        r.values << Quantity{QStringLiteral("Electrons n (Levich)"), QString(), d.nLev, d.nLevErr};
    } else if (levich) {
        r.values << Quantity{QStringLiteral("Levich slope"), QStringLiteral("µA·s^½"), d.levSlope * 1e6, d.levSlopeErr * 1e6};
        r.findings << make(Finding::Note, QStringLiteral("Enter n and the concentration for D, or D and the concentration for n."));
    }
    if (std::isfinite(d.ik)) r.values << scaled(QStringLiteral("Kinetic current ik"), d.ik, d.ikErr, QStringLiteral("A"));
    if (!levich && !std::isfinite(d.ik) && !std::isfinite(d.nKl)) {
        r.findings << make(Finding::Stop, QStringLiteral("No supported rotating-disc fit."));
        return done();
    }
    if (std::isfinite(d.nKl)) r.values << Quantity{QStringLiteral("Electrons n (Koutecký–Levich)"), QString(), d.nKl, d.nKlErr};
    r.values << Quantity{QStringLiteral("Limiting current read at potential"), QStringLiteral("V"), eLim, 0};
    if (std::isfinite(d.ik)) r.values << Quantity{QStringLiteral("Kinetic current ik read at potential"), QStringLiteral("V"), eKl, 0};
    if (std::isfinite(d.nLev) && std::isfinite(d.d)) r.values << Quantity{QStringLiteral("Electrons n (Levich)"), QString(), d.nLev, d.nLevErr};
    return done();
}

// ------------------------------------------------------------------ Mott–Schottky

Result mottSchottky(const MsInput &in, MsDetail *detail) {
    Result r;
    MsDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    struct P {
        double e, f;
        cplx z;
    };
    QVector<P> pts;
    double area = in.areaCm2;
    for (const EisData &e : in.files) {
        if (!(area > 0) && e.meta.areaCm2 > 0) area = e.meta.areaCm2;
        for (const QString &a : e.meta.assumptions) r.findings << make(Finding::Note, a);
        if (e.meta.aborted) r.findings << make(Finding::Stop, QStringLiteral("%1 was stopped before its end.").arg(QFileInfo(e.meta.path).fileName()));
        // the DC potential per point, else the file's setting (vs the open circuit when so marked)
        double setV = e.meta.setting(QStringLiteral("VDC"));
        if (std::isfinite(setV) && e.meta.settings.value(QStringLiteral("VDC")).contains(QLatin1String(" T"))) {
            const double eoc = e.meta.setting(QStringLiteral("EOC"));
            setV = std::isfinite(eoc) ? setV + eoc : kNaN;
        }
        for (int k = 0; k < std::min(e.s.freq.size(), e.s.z.size()); ++k) {
            const double v = k < e.vdc.size() && std::isfinite(e.vdc[k]) ? e.vdc[k] : setV;
            if (std::isfinite(v) && std::isfinite(e.s.freq[k]) && e.s.freq[k] > 0 &&
                std::isfinite(e.s.z[k].real()) && std::isfinite(e.s.z[k].imag())) pts << P{v, e.s.freq[k], e.s.z[k]};
        }
    }
    if (blocks(r.findings)) return done();
    if (pts.isEmpty()) {
        r.findings << make(Finding::Stop, QStringLiteral("No impedance points with a known DC potential."),
                           QStringLiteral("Open a Mott–Schottky file, or spectra each measured at one DC potential."));
        return done();
    }
    if (!(area > 0)) {
        area = 1;
        r.findings << make(Finding::Note, QStringLiteral("No electrode area given: 1 cm² used."), QStringLiteral("Enter the electrode's area."));
    }
    d.area = area;
    // frequencies: points within 2 % share one
    QVector<double> freqs;
    for (const P &p : pts) {
        bool found = false;
        for (double f : freqs) found |= std::abs(p.f / f - 1) < 0.02;
        if (!found) freqs << p.f;
    }
    std::sort(freqs.begin(), freqs.end(), std::greater<double>());
    const double kT = kRgas * (in.tempC + 273.15) / kFaradayC;
    for (double f : freqs) {
        MsSeries s;
        s.f = f;
        QVector<P> mine;
        for (const P &p : pts)
            if (std::abs(p.f / f - 1) < 0.02) mine << p;
        std::sort(mine.begin(), mine.end(), [](const P &a, const P &b) { return a.e < b.e; });
        for (const P &p : mine) {
            if (!(p.z.imag() < 0)) continue;   // not capacitive
            const double cap = -1 / (2 * kPiC * p.f * p.z.imag()) / area;   // F/cm², series RC
            const double invC2 = 1 / (cap * cap);
            if (!(invC2 > 0) || !std::isfinite(invC2)) continue;
            s.e << p.e;
            s.invC2 << invC2;
            s.phase << -std::atan2(p.z.imag(), p.z.real()) * 180 / kPiC;
        }
        const int m = int(s.e.size());
        if (m < 5) {
            d.series << s;
            continue;
        }
        // the straight stretch: contiguous, ≥ 5 points (or ≥ 30 %), r² ≥ 0.99, widest in potential
        double bestW = -1;
        const int minPts = std::max(5, int(0.3 * m));
        // For dense sweeps, limit the number of candidate starts while
        // evaluating every possible end for each start.
        const int stride = std::max(1, m / 160);
        for (int a = 0; a <= m - minPts; a += stride) {
            if (s.e.last() - s.e[a] + 1e-6 <= bestW) break;
            long double mx = 0, my = 0, xx = 0, yy = 0, xy = 0;
            for (int b = a; b < m; ++b) {
                const int n = b - a + 1;
                const long double dx = s.e[b] - mx, dy = s.invC2[b] - my;
                mx += dx / n;
                my += dy / n;
                xx += dx * (s.e[b] - mx);
                yy += dy * (s.invC2[b] - my);
                xy += dx * (s.invC2[b] - my);
                if (n < minPts || !(xx > 0 && yy > 0)) continue;
                const double r2 = double(xy * xy / (xx * yy));
                if (!(r2 >= 0.99)) continue;
                const double w = s.e[b] - s.e[a] + 1e-6 * r2;
                if (w > bestW) bestW = w, s.first = a, s.last = b;
            }
        }
        if (s.first >= 0) {
            const Line l = fitLine(s.e.mid(s.first, s.last - s.first + 1), s.invC2.mid(s.first, s.last - s.first + 1));
            s.slope = l.slope;
            s.slopeErr = l.slopeErr;
            s.intercept = l.intercept;
            s.interceptErr = l.interceptErr;
            s.r2 = l.r2;
            double e0err = 0;
            s.e0 = xIntercept(l, &e0err);
            s.nType = l.slope > 0;
            s.efb = s.nType ? s.e0 - kT : s.e0 + kT;
            s.efbErr = e0err;
            if (in.permittivity > 0) {
                s.n = 2 / (kE * in.permittivity * kEps0 * std::abs(l.slope));
                s.nErr = s.n * l.slopeErr / std::abs(l.slope);
            }
        }
        d.series << s;
    }
    // the frequency reported: of those with a straight stretch, the most capacitive (phase nearest 90°)
    double bestPh = INFINITY;
    QVector<double> efbs, ns;
    for (int k = 0; k < d.series.size(); ++k) {
        const MsSeries &s = d.series[k];
        if (s.first < 0 || !std::isfinite(s.efb) || !std::isfinite(s.efbErr)) continue;
        efbs << s.efb;
        if (std::isfinite(s.n)) ns << s.n;
        QVector<double> ph = s.phase.mid(s.first, s.last - s.first + 1);
        const double dev = std::abs(90 - median(ph));
        if (dev < bestPh) bestPh = dev, d.main = k;
    }
    if (d.main < 0) {
        r.findings << make(Finding::Stop, QStringLiteral("No straight stretch of 1/C² against E (≥ 5 points, r² ≥ 0.99) at any frequency."),
                           QStringLiteral("Measure over the depletion region in steps of 25–50 mV; check that the electrode is a semiconductor."));
        return done();
    }
    const MsSeries &s = d.series[d.main];
    if (efbs.size() > 1) {
        d.efbSpread = *std::max_element(efbs.begin(), efbs.end()) - *std::min_element(efbs.begin(), efbs.end());
        if (d.efbSpread > 0.05)
            r.findings << make(Finding::Warning,
                               QStringLiteral("The flat-band potential moves by %1 between the frequencies: frequency dispersion (surface "
                                              "states, a rough or porous electrode).").arg(mv(d.efbSpread)),
                               QStringLiteral("Report Efb with this spread; a smoother electrode or a higher frequency reduces it."));
    } else {
        r.findings << make(Finding::Note, QStringLiteral("One frequency: frequency dispersion cannot be checked."),
                           QStringLiteral("Measure at two or three frequencies (e.g. 0.5, 1 and 5 kHz)."));
    }
    if (ns.size() > 1) {
        const double lo = *std::min_element(ns.begin(), ns.end()), hi = *std::max_element(ns.begin(), ns.end());
        d.nSpread = (hi - lo) / s.n;
        if (d.nSpread > 0.2)
            r.findings << make(Finding::Warning, QStringLiteral("The carrier density changes by %1 % between the frequencies.").arg(d.nSpread * 100, 0, 'f', 0),
                               QStringLiteral("The space charge is not an ideal capacitor; treat N as an estimate."));
    }
    if (bestPh > 10)
        r.findings << make(Finding::Warning,
                           QStringLiteral("The phase at %1 Hz is %2° (an ideal capacitance gives 90°): the series-RC capacitance holds "
                                          "other contributions.").arg(s.f, 0, 'g', 3).arg(90 - bestPh, 0, 'f', 0),
                           QStringLiteral("Choose a frequency where the phase is near 90°, or fit spectra at each potential."));
    if (s.last - s.first + 1 < s.e.size() / 2)
        r.findings << make(Finding::Note,
                           QStringLiteral("The straight stretch covers %1 of %2 potentials (%3 to %4).")
                               .arg(s.last - s.first + 1).arg(s.e.size()).arg(volts(s.e[s.first])).arg(volts(s.e[s.last])));
    r.findings << make(Finding::Note, s.nType ? QStringLiteral("Positive slope: an n-type semiconductor (donors).")
                                              : QStringLiteral("Negative slope: a p-type semiconductor (acceptors)."));
    double efbErr = s.efbErr;
    if (std::isfinite(d.efbSpread)) efbErr = std::sqrt(efbErr * efbErr + std::pow(d.efbSpread / 2, 2));
    r.values << Quantity{QStringLiteral("Flat-band potential Efb"), QStringLiteral("V"), s.efb, efbErr};
    if (std::isfinite(s.n))
        r.values << Quantity{s.nType ? QStringLiteral("Donor density ND") : QStringLiteral("Acceptor density NA"), QStringLiteral("cm⁻³"), s.n, s.nErr};
    else
        r.findings << make(Finding::Note, QStringLiteral("No carrier density: the relative permittivity is not given."),
                           QStringLiteral("Enter it (e.g. TiO₂ anatase ≈ 30–55, ZnO ≈ 8.5, α-Fe₂O₃ ≈ 30–80: take your material's)."));
    r.values << Quantity{QStringLiteral("Capacitance taken at frequency"), QStringLiteral("Hz"), s.f, 0};
    if (std::isfinite(d.efbSpread)) r.values << Quantity{QStringLiteral("Efb spread over frequencies"), QStringLiteral("mV"), d.efbSpread * 1e3, 0};
    return done();
}

// ------------------------------------------------------------------ charge transfer

Result chargeTransfer(const KineticsInput &in, KineticsDetail *detail) {
    Result r;
    KineticsDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        return r;
    };
    const EisData &e = in.data;
    d.kk = linKK(e.s);
    r.findings << checkSpectrum(e, d.kk);
    d.area = in.areaCm2 > 0 ? in.areaCm2 : e.meta.areaCm2 > 0 ? e.meta.areaCm2 : kNaN;
    if (!(d.area > 0)) {
        d.area = 1;
        r.findings << make(Finding::Note, QStringLiteral("No electrode area given: 1 cm² used."), QStringLiteral("Enter the electrode's area."));
    }
    std::unique_ptr<Circuit> circ;
    try {
        circ = std::make_unique<Circuit>(in.circuit);
    } catch (const CircuitError &x) {
        r.findings << make(Finding::Stop, x.message(), QStringLiteral("Write the circuit as e.g. R0-p(R1,Q1)."));
        return done();
    }
    QVector<Parameter> start = circ->parameters();
    int kr = -1, k0 = -1;
    for (int k = 0; k < start.size(); ++k) {
        if (start[k].name == QLatin1String("R1")) kr = k;
        if (start[k].name == QLatin1String("R0")) k0 = k;
    }
    if (kr < 0) {
        r.findings << make(Finding::Stop, QStringLiteral("The circuit has no R1 (the charge-transfer resistance)."),
                           QStringLiteral("Use R0-p(R1,Q1) or R0-p(R1-W1,Q1)."));
        return done();
    }
    autoFitRange(e.s, d.kk, &d.fmin, &d.fmax);
    const QVector<double> g = initialGuess(*circ, e.s);
    for (int k = 0; k < start.size(); ++k) start[k].value = g[k];
    d.fit = fit(*circ, e.s, start, d.fmin, d.fmax);
    r.findings << checkFit(*circ, d.fit);
    if (!d.fit.ok) {
        r.findings << make(Finding::Stop, QStringLiteral("The fit failed: %1").arg(d.fit.message));
        return done();
    }
    d.rct = d.fit.params[kr].value;
    d.rctErr = d.fit.params[kr].error;
    if (k0 >= 0) d.ru = d.fit.params[k0].value;
    if (d.fit.params[kr].atLimit || !(d.rctErr > 0) || d.rctErr > 0.5 * d.rct) {
        r.findings << make(Finding::Stop, QStringLiteral("R1 is not determined by the spectrum."),
                           QStringLiteral("Measure to lower frequencies so that the arc closes, or choose a simpler circuit."));
        return done();
    }
    // at equilibrium? a DC potential away from the open circuit gives a polarised Rct
    {
        const QString vdc = e.meta.settings.value(QStringLiteral("VDC"));
        const double v = e.meta.setting(QStringLiteral("VDC")), eoc = e.meta.setting(QStringLiteral("EOC"));
        double off = kNaN;
        if (std::isfinite(v)) off = vdc.contains(QLatin1String(" T")) ? v : (std::isfinite(eoc) ? v - eoc : kNaN);
        if (std::isfinite(off) && std::abs(off) > 0.005)
            r.findings << make(Finding::Stop,
                               QStringLiteral("The spectrum was measured %1 away from the open circuit: R1 is then not the equilibrium "
                                              "charge-transfer resistance.").arg(mv(off)),
                               QStringLiteral("Measure at the open-circuit (equilibrium or corrosion) potential."));
    }
    if (blocks(r.findings)) return done();
    if (e.vacRms > 0.0105)
        r.findings << make(Finding::Note, QStringLiteral("AC amplitude %1 rms: above ~10 mV the response is no longer linear and R1 comes out low.").arg(mv(e.vacRms)),
                           QStringLiteral("Use 5–10 mV rms."));
    const double tK = in.tempC + 273.15, rel = d.rctErr / d.rct;
    if (in.corroding) {
        r.values << Quantity{QStringLiteral("Polarisation resistance Rp"), QStringLiteral("Ω·cm²"), d.rct * d.area, d.rctErr * d.area};
        if (in.bV > 0) {
            const double ic = in.bV / (d.rct * d.area);
            r.values.insert(0, scaled(QStringLiteral("Corrosion current icorr"), ic, ic * rel, QStringLiteral("A/cm²")));
            const double cr = corrosionRate(ic, in.ew, in.density);
            if (std::isfinite(cr)) r.values << Quantity{QStringLiteral("Corrosion rate"), QStringLiteral("mm/year"), cr, cr * rel};
            r.values << Quantity{QStringLiteral("Stern–Geary B"), QStringLiteral("mV"), in.bV * 1e3, 0};
        } else {
            r.findings << make(Finding::Note, QStringLiteral("No icorr: enter the Stern–Geary constant B (or measure Tafel slopes)."));
        }
        r.findings << make(Finding::Note,
                           QStringLiteral("At the corrosion potential the arc gives the polarisation resistance of the mixed anodic and "
                                          "cathodic reactions, not an exchange current."));
    } else {
        const double i0 = kRgas * tK / (in.electrons * kFaradayC * d.rct);
        r.values << scaled(QStringLiteral("Exchange current density j₀"), i0 / d.area, i0 / d.area * rel, QStringLiteral("A/cm²"));
        r.values << Quantity{QStringLiteral("Charge-transfer resistance"), QStringLiteral("Ω·cm²"), d.rct * d.area, d.rctErr * d.area};
        if (in.concMolL > 0) {
            const double c = in.concMolL * 1e-3;   // mol/cm³
            const double k0 = kRgas * tK / (std::pow(in.electrons * kFaradayC, 2) * d.area * d.rct * c);
            r.values << Quantity{QStringLiteral("Standard rate constant k⁰"), QStringLiteral("cm/s"), k0, k0 * rel};
            r.findings << make(Finding::Note, QStringLiteral("k⁰ assumes equal concentrations of the oxidised and reduced forms at the "
                                                             "equilibrium potential."));
        }
        r.findings << make(Finding::Note,
                           QStringLiteral("j₀ = RT/(nF·Rct) holds at the equilibrium potential of one redox couple; on a corroding metal use "
                                          "the corroding mode."));
    }
    if (std::isfinite(d.ru)) r.values << Quantity{QStringLiteral("Cell resistance R0"), QStringLiteral("Ω"), d.ru, d.fit.params[k0].error};
    return done();
}

}  // namespace echem
