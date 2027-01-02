#include "core/xytext.h"
#include "core/dta.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QRegularExpression>
#include <algorithm>

namespace echem {

namespace {

struct Pair {
    QString name, source;   // "CURVE1", "name.dta"
    bool second = false;    // on the plot's second axis ("Y2 - ")
    QVector<double> x, y;
};
struct Panel {
    QVector<Pair> pairs;
};
struct XyFile {
    QVector<Panel> panels;
    int unreadable = 0;     // rows with something else than numbers
    bool cutShort = false;  // the file ends inside a row of numbers (not after the line that ends a panel): row left out
};

XyFile readXy(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw LoadError(QStringLiteral("cannot open %1").arg(path));
    static const QRegularExpression eol(QStringLiteral("\r\n|\n|\r"));
    static const QRegularExpression title(QStringLiteral("^(Y2\\s*-\\s*)?(\\S+)\\s*(?:\\((.*)\\))?$"));
    if (f.size() > 512LL * 1024 * 1024) throw LoadError(QStringLiteral("%1 is larger than 512 MB.").arg(QFileInfo(path).fileName()));
    const QString text = decode(f.readAll());
    const bool ended = text.endsWith('\n') || text.endsWith('\r');   // the last line is complete
    const QStringList lines = text.split(eol);
    XyFile out;
    bool titles = false, in = false;
    for (qsizetype li = 0; li < lines.size(); ++li) {
        const QString &line = lines[li];
        if (line.trimmed() == QLatin1String("XY")) {
            out.panels << Panel{};
            titles = in = true;
            continue;
        }
        if (!in || line.trimmed().isEmpty()) continue;
        const QStringList cells = line.split('\t');
        Panel &p = out.panels.last();
        if (titles) {
            titles = false;
            for (int k = 1; k < cells.size(); k += 2) {   // each pair's title stands over its second column
                Pair c;
                const auto m = title.match(cells[k].trimmed());
                if (m.hasMatch()) c.second = !m.captured(1).isEmpty(), c.name = m.captured(2).toUpper(), c.source = m.captured(3).trimmed();
                p.pairs << c;
            }
            continue;
        }
        if (li == lines.size() - 1 && !ended) {   // its last number may be cut ("-1.9e-0" of -1.9e-004)
            out.cutShort = true;
            continue;
        }
        bool bad = false;
        for (int k = 0; k < p.pairs.size(); ++k) {
            const QString a = cells.value(2 * k).trimmed(), b = cells.value(2 * k + 1).trimmed();
            if (a.isEmpty() && b.isEmpty()) continue;   // the shorter of two curves
            const Value x = number(a), y = number(b);
            if (!x.isNum || !y.isNum || !std::isfinite(x.num) || !std::isfinite(y.num)) {
                bad = true;
                continue;
            }
            p.pairs[k].x << x.num;
            p.pairs[k].y << y.num;
        }
        if (bad) ++out.unreadable;
    }
    return out;
}

bool isCurve(const Pair &p) {
    static const QRegularExpression re(QStringLiteral("^CURVE\\d*$"));
    return !p.second && !p.x.isEmpty() && re.match(p.name).hasMatch();
}
int curveNumber(const QString &name) { return name.mid(5).toInt(); }   // 0: not numbered

struct Curves {
    QVector<Pair> parts;      // CURVE, or CURVE1, CURVE2, ... of one measurement
    QStringList sources;      // the measurements in the file
    bool cottrell = false;    // a current against t^-½ is there, too
    bool wave = false;        // a potential against (τ/t)^½ - 1 is there, too (a constant-current record)
    int unreadable = 0;
    bool cutShort = false;
};
Curves curvesOf(const XyFile &f) {
    Curves c;
    c.unreadable = f.unreadable;
    c.cutShort = f.cutShort;
    for (const Panel &p : f.panels)
        for (const Pair &q : p.pairs) {
            if (!isCurve(q)) continue;
            if (!c.sources.contains(q.source)) c.sources << q.source;
            if (q.source != c.sources.first()) continue;
            const bool there = std::any_of(c.parts.cbegin(), c.parts.cend(), [&q](const Pair &o) { return o.name == q.name; });
            if (!there) c.parts << q;   // the same plot may be exported twice
        }
    for (const Panel &p : f.panels)
        for (const Pair &q : p.pairs)
            if (!q.x.isEmpty() && !c.sources.isEmpty() && q.source == c.sources.first()) {
                if (q.name.startsWith(QLatin1String("T^-"))) c.cottrell = true;
                if (q.name.startsWith(QLatin1String("TFL"))) c.wave = true;
            }
    std::stable_sort(c.parts.begin(), c.parts.end(), [](const Pair &a, const Pair &b) { return curveNumber(a.name) < curveNumber(b.name); });
    return c;
}

XyQuestion questionOf(const Curves &c, const QString &path) {
    XyQuestion q;
    if (c.parts.isEmpty()) return q;
    q.curve = true;
    // the x column. No potentiostat here goes beyond 32 V; time never turns back
    double xmax = 0;
    bool falls = false;
    for (const Pair &p : c.parts)
        for (int k = 0; k < p.x.size(); ++k) {
            xmax = std::max(xmax, std::abs(p.x[k]));
            if (k > 0 && p.x[k] < p.x[k - 1]) falls = true;
        }
    const Pair &a = c.parts.first();
    const double step = a.x.size() > 1 ? std::abs(a.x.last() - a.x.first()) / double(a.x.size() - 1) : 0;
    if (c.cottrell || c.wave || (xmax > 32 && !falls)) {
        q.x = XyAnswer::XTime;
    } else if (falls && xmax <= 32) {
        q.x = XyAnswer::XPotential;
    } else if (!falls && step > 0 && a.x.first() > 10 * step) {
        q.x = XyAnswer::XPotential;   // a time starts at zero or one sample period
    } else {
        q.askX = true;   // and then y with it
        q.x = xmax <= 10 && step <= 0.01 && a.x.size() > 100 ? XyAnswer::XPotential : XyAnswer::XTime;
    }
    // the y column: against potential it is the current; against time a mean potential below 1 mV is none
    if (q.x == XyAnswer::XPotential || c.cottrell) {
        q.y = XyAnswer::YCurrent;
    } else if (c.wave) {
        q.y = XyAnswer::YPotential;
    } else {
        QVector<double> y;
        for (const Pair &p : c.parts)
            for (double v : p.y) y << std::abs(v);
        std::nth_element(y.begin(), y.begin() + y.size() / 2, y.end());
        const double mid = y[y.size() / 2];
        q.askY = mid > 1e-3;
        q.y = mid > 0.05 ? XyAnswer::YPotential : XyAnswer::YCurrent;
    }
    if (const double v = scanRateIn(QFileInfo(path).completeBaseName()); v > 0) {
        q.suggestedRate = v;
        q.suggestedFrom = QStringLiteral("the file's name");
    } else if (const double w = scanRateIn(a.source); w > 0) {
        q.suggestedRate = w;
        q.suggestedFrom = QStringLiteral("the curve's title");
    }
    return q;
}

QMutex answersLock;
QHash<QString, XyAnswer> &answers() {
    static QHash<QString, XyAnswer> a;
    return a;
}
QString keyOf(const QString &path) {
    const QFileInfo f(path);
    const QString c = f.canonicalFilePath();
    return c.isEmpty() ? f.absoluteFilePath() : c;
}

// Times with four digits stand still at long times (4001, 4001, 4002). An even sampling is restored where it explains
// every time within its rounding; else equal times are spread evenly up to the next one. Returns true if it changed any.
bool restoreTimes(QVector<double> *t) {
    const int n = int(t->size());
    if (n < 3) return false;
    bool still = false;
    for (int k = 1; k < n; ++k) still = still || (*t)[k] == (*t)[k - 1];
    if (!still) return false;
    const double t0 = t->first();
    auto fits = [&](double dt) {
        for (int k = 0; k < n; ++k) {
            const double x = (*t)[k], unit = x == 0 ? 0 : std::pow(10.0, std::floor(std::log10(std::abs(x))) - 3);
            if (std::abs(t0 + k * dt - x) > 0.51 * unit + 0.02 * dt) return false;
        }
        return true;
    };
    for (double dt : {(*t)[1] - t0, (t->last() - t0) / (n - 1)})
        if (dt > 0 && fits(dt)) {
            for (int k = 0; k < n; ++k) (*t)[k] = t0 + k * dt;
            return true;
        }
    double last = (*t)[n - 1] - (*t)[n - 2];
    for (int k = 0; k < n;) {
        int e = k;
        while (e + 1 < n && (*t)[e + 1] == (*t)[k]) ++e;
        const double v = (*t)[k], next = e + 1 < n ? (*t)[e + 1] : v + (last > 0 ? last : (e > k ? 1e-3 * std::abs(v) : 0));
        for (int j = k + 1; j <= e; ++j) (*t)[j] = v + (next - v) * (j - k) / (e - k + 1);
        if (next > v) last = next - v;
        k = e + 1;
    }
    return true;
}

QString mvs(double v) { return QString::number(v * 1e3, 'g', 4); }

}  // namespace

bool looksLikeFrequencies(const QVector<double> &x) {
    if (x.size() < 8) return false;
    double lo = INFINITY, hi = -INFINITY;
    for (int k = 1; k < x.size(); ++k) {
        if (!(x[k] > 0) || !(x[k - 1] > 0)) return false;
        const double s = std::log10(x[k] / x[k - 1]);
        lo = std::min(lo, s), hi = std::max(hi, s);
    }
    return lo * hi > 0 && std::abs(std::log10(x.last() / x.first())) > 1 && std::abs(hi - lo) < 0.5 * std::abs(hi + lo) / 2;
}

double scanRateIn(const QString &name) {
    static const QRegularExpression re(QStringLiteral("(?<![\\d.,])(\\d+(?:[.,]\\d+)?)[\\s_]*(m|µ|μ|u)?V(?![a-rt-z])"),
                                       QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    const auto m = re.match(name);
    if (!m.hasMatch()) return kNaN;
    const QString prefix = m.captured(2);
    if (prefix.isEmpty()) return kNaN;   // "3.8 V" is a potential
    return QString(m.captured(1)).replace(',', '.').toDouble() * (prefix.compare(QLatin1String("m"), Qt::CaseInsensitive) == 0 ? 1e-3 : 1e-6);
}

bool isXyText(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QStringList lines = decode(f.read(4096)).split(QRegularExpression(QStringLiteral("[\r\n]+")), Qt::SkipEmptyParts);
    return lines.size() > 1 && lines[0].trimmed() == QLatin1String("XY") && lines[1].contains('\t');
}

Kind xyKind(const QString &path) {
    try {
        const XyFile f = readXy(path);
        for (const Panel &p : f.panels)
            for (const Pair &q : p.pairs)
                if (q.name == QLatin1String("ZCURVE") && !q.x.isEmpty()) return Kind::Impedance;
        return curvesOf(f).parts.isEmpty() ? Kind::Unknown : Kind::Curve;
    } catch (const LoadError &) {
        return Kind::Unknown;
    }
}

XyQuestion xyQuestion(const QString &path) { return questionOf(curvesOf(readXy(path)), path); }

void setXyAnswer(const QString &path, const XyAnswer &a) {
    const QMutexLocker l(&answersLock);
    answers().insert(keyOf(path), a);
}
bool hasXyAnswer(const QString &path) {
    const QMutexLocker l(&answersLock);
    return answers().contains(keyOf(path));
}
XyAnswer xyAnswer(const QString &path) {
    const QMutexLocker l(&answersLock);
    return answers().value(keyOf(path));
}

// How far the phase (degrees) is from the one that the slope of |Z| asks for, 90 degrees times d ln|Z| / d ln f, on
// average. A cell's spectrum fits within some degrees; other quantities on the two axes do not.
double phaseMisfit(const QVector<double> &hz, const QVector<double> &mod, const QVector<double> &phase) {
    double sum = 0;
    int used = 0;
    for (int k = 0; k < hz.size(); ++k) {
        double n = 0, x = 0, y = 0, xx = 0, xy = 0;
        for (int j = 0; j < hz.size(); ++j) {   // the points within a third of a decade
            const double u = std::log(hz[j] / hz[k]), v = std::log(mod[j]);
            if (std::abs(u) > 0.8) continue;
            ++n, x += u, y += v, xx += u * u, xy += u * v;
        }
        const double d = n * xx - x * x;
        if (n < 3 || !(d > 1e-9)) continue;
        sum += std::abs(90 * (n * xy - x * y) / d - phase[k]);
        ++used;
    }
    return used >= 5 ? sum / used : kNaN;
}

EisData loadXyImpedance(const QString &path) {
    const XyFile f = readXy(path);
    const QString name = QFileInfo(path).fileName();
    Pair nyquist, mod, phase;
    QStringList sources;
    bool lone = false;
    for (const Panel &p : f.panels) {
        QVector<const Pair *> z, y2;
        for (const Pair &q : p.pairs)
            if (q.name == QLatin1String("ZCURVE") && !q.x.isEmpty()) {
                if (!sources.contains(q.source)) sources << q.source;
                if (q.source == sources.first()) (q.second ? y2 : z) << &q;
            }
        if (!z.isEmpty() && !y2.isEmpty()) {
            if (mod.x.isEmpty() && z[0]->x.size() == y2[0]->x.size()) mod = *z[0], phase = *y2[0];
        } else if (!z.isEmpty()) {
            if (looksLikeFrequencies(z[0]->x)) lone = true;   // |Z| or the phase alone against frequency
            else if (nyquist.x.isEmpty()) nyquist = *z[0];
        }
    }
    EisData e;
    e.meta.path = path;
    e.meta.experiment = QStringLiteral("EIS");
    e.meta.title = sources.value(0);
    if (sources.size() > 1)
        e.meta.assumptions << QStringLiteral("%1 spectra in the export. Only the first read. Export one per file.").arg(sources.size());
    if (f.unreadable) e.meta.assumptions << QStringLiteral("%1 unreadable lines left out.").arg(f.unreadable);
    if (f.cutShort) e.meta.assumptions << QStringLiteral("The file is cut short: it ends in the middle of a line, which was left out.");
    // Bode panel: every point with its frequency
    QVector<double> hz;
    QVector<cplx> bode;
    // the two axes can also have been set to Z' and Z'': the Nyquist panel shows it, or a phase that is none
    double axes = 0;   // 1: Z' and Z'', -1: Z' and -Z''
    for (double sign : {1.0, -1.0})
        for (bool turn : {false, true}) {
            const int m = int(mod.x.size());
            bool same = m > 2 && nyquist.x.size() == m;
            for (int k = 0; k < m && same; ++k) {
                const int j = turn ? m - 1 - k : k;
                const cplx a(mod.y[k], sign * phase.y[k]), b(nyquist.x[j], -nyquist.y[j]);
                same = std::abs(a - b) <= 0.01 * std::abs(b);
            }
            if (same) axes = sign;
        }
    int left = 0;
    QVector<double> y1, y2;
    for (int k = 0; k < mod.x.size(); ++k) {
        if (!axes && (!(mod.y[k] > 0) || std::abs(phase.y[k]) > 181))
            throw LoadError(QStringLiteral("%1: not |Z| and phase in degrees, point %2. Export these or open the .DTA file.").arg(name).arg(k + 1));
        if (!(mod.x[k] > 0) || std::abs(phase.x[k] - mod.x[k]) > 1e-3 * mod.x[k]) {
            ++left;
            continue;
        }
        hz << mod.x[k];
        y1 << mod.y[k];
        y2 << phase.y[k];
        bode << (axes ? cplx(mod.y[k], axes * phase.y[k]) : std::polar(mod.y[k], phase.y[k] * 3.14159265358979323846 / 180));
    }
    if (left) e.meta.assumptions << QStringLiteral("%1 points without common frequency left out.").arg(left);
    if (!hz.isEmpty()) {
        e.s.freq = hz;
        e.s.z = bode;
        // the Nyquist panel's Z' and Z'' are the better numbers near the axes; taken where the two agree point by point
        // (four digits each: 0.1 %; 1 % allowed), in the same order, else in the opposite one
        const int n = int(hz.size());
        bool sure = axes != 0;   // what the two axes are
        if (nyquist.x.size() == n) {
            QVector<cplx> z(n);
            for (int k = 0; k < n; ++k) z[k] = cplx(nyquist.x[k], -nyquist.y[k]);
            for (int turn = 0; turn < 2; ++turn) {
                bool agree = true;
                for (int k = 0; k < n && agree; ++k) agree = std::abs(z[k] - bode[k]) <= 0.01 * std::abs(bode[k]);
                if (agree) {
                    e.s.z = z;
                    sure = true;
                    break;
                }
                if (turn == 1) e.meta.assumptions << QStringLiteral("The two plots disagree. Bode plot used.");
                else std::reverse(z.begin(), z.end());
            }
        } else if (!nyquist.x.isEmpty()) {
            e.meta.assumptions << QStringLiteral("The two plots differ in points. Bode plot used.");
        }
        if (!sure) {   // small Z' and Z'' look like |Z| and a phase, but do not go together like these
            QVector<double> size, angle, back;
            for (int k = 0; k < n; ++k) {
                size << std::hypot(y1[k], y2[k]);
                angle << std::atan2(y2[k], y1[k]) * 180 / 3.14159265358979323846;
                back << -angle.last();
            }
            const double asBode = phaseMisfit(hz, y1, y2), asParts = std::min(phaseMisfit(hz, size, angle), phaseMisfit(hz, size, back));
            if (asBode > 1.5 && asBode > 2 * asParts)
                throw LoadError(QStringLiteral("%1: Z' and Z\" instead of |Z| and phase. Export |Z| and phase or open the .DTA file.").arg(name));
            if (asBode > 0.2 && asBode > 1.3 * asParts)
                e.meta.assumptions << QStringLiteral("Read as |Z| and phase, Z' and Z\" fit better. Check the axes of the export.");
        }
    } else if (!nyquist.x.isEmpty()) {
        e.noFrequency = true;
        const int n = int(nyquist.x.size());
        // a cell is capacitive: with most points below the axis the plot is Z'' and not -Z'', or nothing tells which
        if (2 * std::count_if(nyquist.y.cbegin(), nyquist.y.cend(), [](double y) { return y < 0; }) > n)
            throw LoadError(QStringLiteral("%1: Nyquist plot below the axis. Export with -Z\" upward or open the .DTA file.").arg(name));
        for (int k = 0; k < n; ++k) e.s.z << cplx(nyquist.x[k], -nyquist.y[k]);
        // from the highest frequency down: a passive cell's |Z| grows on the way
        if (std::abs(e.s.z.first()) > std::abs(e.s.z.last())) std::reverse(e.s.z.begin(), e.s.z.end());
        for (int k = 0; k < n; ++k) e.s.freq << n - k;
    } else if (lone || !mod.x.isEmpty()) {
        throw LoadError(QStringLiteral("%1: half a spectrum. Export the Nyquist or whole Bode plot or open the .DTA file.").arg(name));
    } else {
        throw LoadError(QStringLiteral("%1: no impedance spectrum.").arg(name));
    }
    for (int k = 0; k < e.s.freq.size(); ++k) {
        e.time << kNaN;
        e.idc << kNaN;
        e.vdc << kNaN;
        e.range << -1;
    }
    return e;
}

Curve loadXyCurve(const QString &path) {
    const Curves in = curvesOf(readXy(path));
    const QString name = QFileInfo(path).fileName();
    if (in.parts.isEmpty()) throw LoadError(QStringLiteral("%1: no readable curve.").arg(name));
    const XyQuestion q = questionOf(in, path);
    const XyAnswer a = xyAnswer(path);
    const bool potentialX = (q.askX && a.x != XyAnswer::XOpen ? a.x : q.x) == XyAnswer::XPotential;
    // a changed x changes what y is likely to be: against potential always the current
    const bool potentialY = !potentialX && ((q.askY || q.askX) && a.y != XyAnswer::YOpen ? a.y : q.y) == XyAnswer::YPotential;
    Curve c;
    c.meta.path = path;
    c.meta.title = in.sources.value(0);
    QStringList &notes = c.meta.assumptions;
    if (in.sources.size() > 1)
        notes << QStringLiteral("%1 measurements in the export. Only the first read. Export one per file.").arg(in.sources.size());
    if (in.unreadable) notes << QStringLiteral("%1 unreadable lines left out.").arg(in.unreadable);
    if (in.cutShort) notes << QStringLiteral("The file is cut short: it ends in the middle of a line, which was left out.");
    const bool numbered = in.parts.size() > 1;
    bool turns = false, restored = false;
    double offset = 0;
    for (const Pair &p : in.parts) {
        QVector<double> x = p.x;
        if (!potentialX) {
            restored = restoreTimes(&x) || restored;
            if (!c.t.isEmpty() && x.first() + offset <= c.t.last()) offset = c.t.last() - x.first() + (x.size() > 1 ? x[1] - x[0] : 0);
        }
        int up = 0, down = 0;
        for (int k = 1; k < x.size(); ++k) (x[k] > x[k - 1] ? up : down) += x[k] != x[k - 1];
        turns = turns || (up > 2 && down > 2);
        for (int k = 0; k < x.size(); ++k) {
            c.t << (potentialX ? kNaN : x[k] + offset);
            c.v << (potentialX ? x[k] : potentialY ? p.y[k] : kNaN);
            c.i << (potentialY ? a.current : p.y[k]);
            if (numbered) c.cycle << std::max(1, curveNumber(p.name));
        }
    }
    if (potentialX) {
        c.meta.experiment = turns || numbered ? QStringLiteral("CV") : QStringLiteral("LSV");
        if (q.askX && a.x == XyAnswer::XOpen) notes << QStringLiteral("Read as current against potential. Check.");
        if (a.scanRate > 0) {
            c.scanRate = a.scanRate;
            notes << QStringLiteral("Scan rate %1 mV/s, as entered.").arg(mvs(a.scanRate));
            double t = 0;
            for (int k = 0; k < c.v.size(); ++k) {
                if (k > 0) t += std::abs(c.v[k] - c.v[k - 1]) / a.scanRate;
                c.t[k] = t;
            }
        } else {
            notes << QStringLiteral("No scan rate in the export%1. Enter it.")
                         .arg(q.suggestedRate > 0 ? QStringLiteral(" (%1 suggests %2 mV/s)").arg(q.suggestedFrom, mvs(q.suggestedRate)) : QString());
        }
    } else {
        c.meta.experiment = potentialY ? QStringLiteral("CHRONOP") : QStringLiteral("CHRONOA");
        if ((q.askX && a.x == XyAnswer::XOpen) || ((q.askY || q.askX) && a.y == XyAnswer::YOpen))
            notes << (potentialY ? QStringLiteral("Read as potential against time. Check.")
                                 : QStringLiteral("Read as current against time. Check."));
        if (potentialY)
            notes << (std::isfinite(a.current) ? QStringLiteral("Current %1 mA, as entered.").arg(a.current * 1e3, 0, 'g', 4)
                                               : QStringLiteral("No current in the export. Enter it."));
        if (restored) notes << QStringLiteral("Long times rounded in the export. Spaced evenly.");
    }
    return c;
}

}  // namespace echem
