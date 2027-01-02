#include "core/measure.h"

#include "core/arrhenius.h"

#include "core/dta.h"
#include "core/xytext.h"

#include <QFile>
#include <QRegularExpression>
#include <algorithm>

namespace echem {

TemperatureMean temperatureMean(const QVector<double> &celsius) {
    TemperatureMean r;
    double sum = 0;
    int n = 0;
    for (double v : celsius) {
        if (!std::isfinite(v)) continue;
        v = std::round(v * 100) / 100;
        sum += v, ++n;
        r.lowest = n == 1 ? v : std::min(r.lowest, v);
        r.highest = n == 1 ? v : std::max(r.highest, v);
    }
    if (n) r.mean = std::round(sum / n * 1000) / 1000;   // (the same number again after writing and reading)
    return r;
}
QString temperatureText(const TemperatureMean &m) {
    return QStringLiteral("%1 (%2 to %3)").arg(temperatureText(m.mean)).arg(m.lowest, 0, 'f', 1).arg(m.highest, 0, 'f', 1);
}
QString coverageText(qsizetype with, qsizetype of, const QString &what) {
    return with * 10 >= of * 9 ? QString() : QStringLiteral(", readings at %1 of %2 %3").arg(with).arg(of).arg(what);
}
QString temperatureText(double celsius) { return QStringLiteral("%1 °C").arg(celsius, 0, 'f', 1); }


double Meta::setting(const QString &name) const {
    const QString t = settings.value(name).trimmed();
    if (t.isEmpty()) return kNaN;
    const Value v = number(t.section(' ', 0, 0));
    return v.isNum ? v.num : kNaN;
}

bool Curve::rangeSwitchAt(int k) const {
    const int n = int(range.size());
    if (k < 0 || k >= n || range[k] < 0) return false;
    return (k > 0 && range[k - 1] >= 0 && range[k - 1] != range[k]) || (k + 1 < n && range[k + 1] >= 0 && range[k + 1] != range[k]);
}

bool Curve::overloadedAt(int k) const {
    if (k < 0 || k >= over.size()) return false;
    const QString &o = over[k];
    return o.size() > 8 && (o[4] != '.' || o[5] != '.' || o[8] != '.');   // I/E, history I, ADC current
}

int Curve::overloaded() const {
    int n = 0;
    for (int k = 0; k < over.size(); ++k) n += overloadedAt(k);
    return n;
}

// ------------------------------------------------------------------ Gamry

namespace {
DtaFile readDta(const QString &path) {
    try {
        return read(path);
    } catch (const DtaError &e) {
        throw LoadError(e.message());
    }
}

}  // namespace
Meta metaOf(const DtaFile &d) {
    Meta m;
    m.path = d.path;
    m.title = d.title();
    m.date = d.date();
    m.time = d.time();
    m.experiment = d.experiment;
    m.gamry = true;
    m.aborted = d.aborted;
    if (d.cutShort)
        m.assumptions << QStringLiteral("The file is cut short: it ends in the middle of a line, which was left out.");
    for (const Setting &s : d.settings) m.settings.insert(s.name, s.text());
    // our header's numbers are made again from the column the plot shows
    for (const TemperatureCurve &c : temperatureCurves(d))
        if (!c.place.isEmpty()) {
            m.settings.insert(c.key + QStringLiteral("MEAN"), QString::number(c.mean, 'g', 12));
            m.settings.insert(c.key + QStringLiteral("COVERAGE"), QStringLiteral("%1/%2").arg(c.points.size()).arg(c.total));
            m.settings.insert(c.key + QStringLiteral("MIN"), QString::number(c.lowest, 'g', 12));
            m.settings.insert(c.key + QStringLiteral("MAX"), QString::number(c.highest, 'g', 12));
        }
    const double a = m.setting(QStringLiteral("AREA"));
    if (a > 0) m.areaCm2 = a;
    return m;
}
namespace {

int col(const Table &t, const QString &name) { return int(t.columns.indexOf(name)); }
double num(const Row &r, int k) { return k >= 0 && k < r.size() && r[k].isNum ? r[k].num : kNaN; }
QString txt(const Row &r, int k) { return k >= 0 && k < r.size() ? (r[k].isNum ? r[k].toString() : r[k].text) : QString(); }
}  // namespace

// ------------------------------------------------------------------ CSV

namespace {
struct Csv {
    QStringList header;            // as written
    QVector<QVector<double>> rows;
    QStringList notes;             // how it was read where the file was incomplete or held more than one table
};

QStringList splitLine(const QString &line, QChar sep) {
    QStringList out;
    QString cur;
    bool quoted = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar c = line[i];
        if (c == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
                cur += '"';
                ++i;
            } else {
                quoted = !quoted;
            }
        } else if (c == sep && !quoted) {
            out << cur.trimmed();
            cur.clear();
        } else {
            cur += c;
        }
    }
    out << cur.trimmed();
    return out;
}

Csv readCsv(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw LoadError(QStringLiteral("cannot open %1").arg(path));
    const QByteArray raw = f.read(512LL * 1024 * 1024);
    const QString text = decode(raw);
    const bool ended = text.endsWith('\n') || text.endsWith('\r');   // the last line is complete
    const QStringList lines = text.split(QRegularExpression(QStringLiteral("\r\n|\n|\r")));
    // the separator: the one that splits the most lines (outside quotes) into the most common field count (> 1);
    // ties go to tab, then semicolon, then comma (a comma may be a decimal comma)
    QChar sep = ',';
    int bestScore = -1;
    for (QChar c : {QChar('\t'), QChar(';'), QChar(',')}) {
        QHash<int, int> counts;
        for (int i = 0; i < std::min<int>(int(lines.size()), 400); ++i) {
            if (lines[i].trimmed().isEmpty()) continue;
            const int k = int(splitLine(lines[i], c).size());
            if (k > 1) counts[k]++;
        }
        int score = 0;
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) score = std::max(score, it.value());
        if (score > bestScore) {
            bestScore = score;
            sep = c;
        }
    }
    Csv csv;
    QStringList lastText;
    QStringList other;   // a line of column names after the first table's rows, not the first table's
    qsizetype lastFields = 0;
    bool repeated = false;   // the line before was the first table's names again
    for (qsizetype li = 0; li < lines.size(); ++li) {
        const QString &line = lines[li];
        if (line.trimmed().isEmpty()) continue;
        const QStringList fields = splitLine(line, sep);
        // a data row: at least two numbers and most fields numeric (text columns such as a time stamp or an
        // overload flag are kept as NaN; only the columns used must be numbers)
        QVector<double> vals;
        int nums = 0, texts = 0;
        for (const QString &x : fields) {
            if (x.isEmpty()) {
                vals << kNaN;
                continue;
            }
            const Value v = number(x);
            if (v.isNum) ++nums;
            else ++texts;
            vals << (v.isNum ? v.num : kNaN);
        }
        const bool allNum = nums >= 2 && nums >= texts;
        static const QRegularExpression cutEnd(QStringLiteral("[eE+\\-.]$"));   // "-1.23E-": a number cut in its exponent
        if (li == lines.size() - 1 && !ended && !csv.rows.isEmpty() && other.isEmpty() &&
            (fields.size() < lastFields || fields.last().trimmed().contains(cutEnd) || (!allNum && nums >= 1))) {
            // the file stops inside this row: its last number may be cut ("1.2" of 1.2345e-3)
            csv.notes << QStringLiteral("The file is cut short: it ends in the middle of a line, which was left out.");
            break;
        }
        if (allNum && fields.size() >= 2) {
            if (!other.isEmpty()) {   // a second table: its columns may be others, or in another order
                csv.notes << QStringLiteral("The file holds more than one table; the first table was read (columns: %1).")
                                 .arg(csv.header.join(", "));
                break;
            }
            if (csv.rows.isEmpty()) csv.header = lastText;
            csv.rows << vals;
            repeated = false;
            lastFields = fields.size();
        } else if (csv.rows.isEmpty()) {
            lastText = fields;
        } else if (nums == 0 && texts >= 2) {   // column names again: the same as the first (files put together) or others
            if (repeated) repeated = false;   // the units row under the repeated names
            else {
                repeated = fields == csv.header;
                other = repeated ? QStringList() : fields;
            }
        }
    }
    if (csv.rows.isEmpty()) throw LoadError(QStringLiteral("no rows of numbers in %1").arg(path));
    return csv;
}

// "Freq (Hz)" -> name "freq", unit "Hz"; "-Im(Z)/Ohm" -> "-im(z)", "Ohm"
void splitHeader(const QString &h, QString *name, QString *unit) {
    QString n = h.trimmed(), u;
    n.replace(QChar(0x2212), QLatin1Char('-'));   // Unicode minus
    static const QRegularExpression bracket(QStringLiteral("^(.*?)\\s*[\\(\\[]([^\\)\\]]*)[\\)\\]]\\s*$"));
    const auto m = bracket.match(n);
    // "Im(Z)", "Re(Z)": the bracket is the quantity, not a unit; "Z_re (kOhm)" has a unit
    if (m.hasMatch() && m.captured(2).trimmed().compare(QStringLiteral("Z"), Qt::CaseInsensitive) != 0) {
        n = m.captured(1);
        u = m.captured(2);
    } else if (n.contains('/')) {
        u = n.section('/', -1);
        n = n.section('/', 0, -2);
    }
    *name = n.toLower().remove(' ').remove('<').remove('>').remove('_').remove('"');
    u = u.trimmed();
    const int vs = u.indexOf(QStringLiteral(" vs"), 0, Qt::CaseInsensitive);   // "mV vs. Ref." -> "mV"
    if (vs > 0) u = u.left(vs).trimmed();
    *unit = u;
}

// the factor to SI; unit case matters for m/M
double unitFactor(const QString &u) {
    if (u.isEmpty()) return 1;
    static const QHash<QString, double> f = {
        {"A", 1},      {"mA", 1e-3},   {"µA", 1e-6},  {"uA", 1e-6},   {"μA", 1e-6}, {"nA", 1e-9}, {"pA", 1e-12},
        {"V", 1},      {"mV", 1e-3},   {"Ohm", 1},    {"ohm", 1},     {"Ω", 1},     {"kOhm", 1e3}, {"kohm", 1e3},
        {"kΩ", 1e3},   {"MOhm", 1e6},  {"Mohm", 1e6}, {"MΩ", 1e6},    {"mOhm", 1e-3}, {"mΩ", 1e-3},
        {"Hz", 1},     {"kHz", 1e3},   {"MHz", 1e6},  {"mHz", 1e-3},  {"s", 1},     {"ms", 1e-3}, {"min", 60},
        {"h", 3600},   {"KHz", 1e3},   {"Ohm", 1},    {"Ohms", 1},    {"ohms", 1},  {"sec", 1}, {"hr", 3600}};
    return f.value(u, kNaN);   // unknown (or per area): NaN, refused by the loaders
}

// the factor for column k, or a LoadError naming the column
double factorOf(const QStringList &units, const QStringList &header, int k, const QString &path) {
    const QString u = units.value(k);
    const double f = unitFactor(u);
    if (std::isfinite(f)) return f;
    if (u.contains(QStringLiteral("cm"))) throw LoadError(QStringLiteral("%1: column \"%2\" is per area (%3); LibreEchem needs Ω, A and V, "
                                                                     "not normalised values").arg(path, header.value(k), u));
    throw LoadError(QStringLiteral("%1: the unit \"%2\" of column \"%3\" is not understood").arg(path, u, header.value(k)));
}

int find(const QStringList &names, const QStringList &want) {
    for (const QString &w : want)
        for (int i = 0; i < names.size(); ++i)
            if (names[i] == w) return i;
    return -1;
}
}  // namespace

// ------------------------------------------------------------------ loading

Kind kindOf(const QString &path) {
    if (isDta(path)) {
        try {
            const DtaFile d = read(path);
            for (const Table &t : d.tables)
                if (t.name == QLatin1String("ZCURVE")) return Kind::Impedance;
            for (const Table &t : d.tables)
                if (t.columns.contains(QStringLiteral("Im")) && t.columns.contains(QStringLiteral("T"))) return Kind::Curve;
        } catch (const DtaError &) {
        }
        return Kind::Unknown;
    }
    if (isXyText(path)) return xyKind(path);
    try {
        const Csv c = readCsv(path);
        QStringList names;
        for (const QString &h : c.header) {
            QString n, u;
            splitHeader(h, &n, &u);
            names << n;
        }
        for (const QString &n : names)
            if (n.startsWith(QStringLiteral("freq")) || n == QLatin1String("f")) return Kind::Impedance;
        // three columns without names, the first falling evenly on a log scale: frequency, Z', Z''
        if (names.isEmpty() && c.rows.size() >= 8 && c.rows[0].size() == 3) {
            QVector<double> f;
            for (const QVector<double> &r : c.rows) f << r[0];
            if (looksLikeFrequencies(f)) return Kind::Impedance;
        }
        return Kind::Curve;
    } catch (const LoadError &) {
        return Kind::Unknown;
    }
}

EisData loadImpedance(const QString &path, Frequencies need) {
    EisData e;
    if (isDta(path)) {
        const DtaFile d = readDta(path);
        e.meta = metaOf(d);
        const Table *z = nullptr, *fra = nullptr, *ocv = nullptr;
        for (const Table &t : d.tables) {
            if (t.name == QLatin1String("ZCURVE") && !z) z = &t;
            if (t.name.startsWith(QLatin1String("FRACURVE")) && !fra) fra = &t;
            if (t.name == QLatin1String("OCVCURVE") && !ocv) ocv = &t;
        }
        if (!z) throw LoadError(QStringLiteral("%1 holds no impedance spectrum (no ZCURVE table)").arg(path));
        const int kf = col(*z, "Freq"), kr = col(*z, "Zreal"), ki = col(*z, "Zimag"), kt = col(*z, "Time"),
                  kid = col(*z, "Idc"), kv = col(*z, "Vdc"), kg = col(*z, "IERange");
        if (kf < 0 || kr < 0 || ki < 0) throw LoadError(QStringLiteral("%1: the ZCURVE table lacks Freq, Zreal or Zimag").arg(path));
        for (const Row &r : z->rows) {
            const double f = num(r, kf), re = num(r, kr), im = num(r, ki);
            if (!std::isfinite(f) || !std::isfinite(re) || !std::isfinite(im)) continue;
            e.s.freq << f;
            e.s.z << cplx(re, im);
            e.time << num(r, kt);
            e.idc << num(r, kid);
            e.vdc << num(r, kv);
            const double g = num(r, kg);
            e.range << (std::isfinite(g) ? int(g) : -1);
        }
        const double vac = e.meta.setting("VAC");   // mV rms
        if (vac > 0) e.vacRms = vac * 1e-3;
        e.zGuess = e.meta.setting("ZGUESS");
        const double lo = e.meta.setting("IERANGELOWERLIMIT");
        if (std::isfinite(lo)) e.lowestRange = int(lo);
        if (fra) {
            const int ko = col(*fra, "Overload");
            for (const Row &r : fra->rows) {
                ++e.fraPoints;
                if (QString(txt(r, ko)).remove('.').size() > 0) ++e.fraOverloads;
            }
        }
        if (ocv) {
            const int kt2 = col(*ocv, "T"), kv2 = col(*ocv, "Vf");
            for (const Row &r : ocv->rows) {
                e.ocvT << num(r, kt2);
                e.ocvV << num(r, kv2);
            }
        }
        if (e.s.isEmpty()) throw LoadError(QStringLiteral("%1: the spectrum has no points").arg(path));
        return e;
    }
    if (isXyText(path)) {
        e = loadXyImpedance(path);
        if (e.noFrequency && need == Frequencies::Needed)
            throw LoadError(QStringLiteral("No frequencies in the export. Open the .DTA file or export the Bode panel, too."));
        return e;
    }
    const Csv c = readCsv(path);
    e.meta.path = path;
    e.meta.experiment = QStringLiteral("CSV");
    e.meta.assumptions << c.notes;
    QStringList names, units;
    for (const QString &h : c.header) {
        QString n, u;
        splitHeader(h, &n, &u);
        names << n;
        units << u;
    }
    int kf = -1, kr = -1, ki = -1;
    for (int i = 0; i < names.size(); ++i) {
        const QString &n = names[i];
        if (kf < 0 && (n.startsWith(QStringLiteral("freq")) || n == QLatin1String("f"))) kf = i;
    }
    bool negIm = false;
    for (int i = 0; i < names.size(); ++i) {
        const QString &n = names[i];
        const bool im = n.contains(QStringLiteral("z''")) || n.contains(QStringLiteral("zimag")) || n.contains(QStringLiteral("im(z)"))
                        || n.contains(QStringLiteral("zim")) || n.contains(QStringLiteral("imag")) || n == QLatin1String("z\"");
        if (im && ki < 0) {
            ki = i;
            negIm = n.startsWith('-');
            continue;
        }
        const bool re = n.contains(QStringLiteral("z'")) || n.contains(QStringLiteral("zreal")) || n.contains(QStringLiteral("re(z)"))
                        || n.contains(QStringLiteral("zre")) || n.contains(QStringLiteral("real"));
        if (re && kr < 0) kr = i;
    }
    if (kf < 0 || kr < 0 || ki < 0) {
        if (names.isEmpty() && !c.rows.isEmpty() && c.rows[0].size() >= 3) {
            kf = 0, kr = 1, ki = 2;
            e.meta.assumptions << QStringLiteral("No column names: read as frequency (Hz), Z' and Z'' (ohm).");
        } else {
            throw LoadError(QStringLiteral("%1: no frequency, Z' and Z'' columns found (columns: %2)").arg(path, c.header.join(", ")));
        }
    }
    const double ff = factorOf(units, c.header, kf, path), fr = factorOf(units, c.header, kr, path),
                 fi = factorOf(units, c.header, ki, path);
    int positive = 0;
    for (const QVector<double> &r : c.rows) {
        if (std::max({kf, kr, ki}) >= r.size()) continue;
        const double f = r[kf] * ff, re = r[kr] * fr, im = r[ki] * fi * (negIm ? -1 : 1);
        if (!std::isfinite(f) || !std::isfinite(re) || !std::isfinite(im)) continue;
        e.s.freq << f;
        e.s.z << cplx(re, im);
        if (im > 0) ++positive;
    }
    // a mostly positive Z'' read as −Z'', unless the spectrum is nearly resistive (an inductive resistor stays as it is)
    QVector<double> share;
    for (const cplx &z : e.s.z) share << std::abs(z.imag()) / std::max(std::abs(z), 1e-300);
    std::sort(share.begin(), share.end());
    const bool reactive = !share.isEmpty() && share[share.size() / 2] > 0.05;
    if (!negIm && reactive && positive > 0.8 * e.s.z.size()) {
        for (cplx &z : e.s.z) z = std::conj(z);
        e.meta.assumptions << QStringLiteral("The Z'' column is mostly positive, so it was read as −Z''. "
                                             "Name it −Z'' in the file to make this explicit.");
    }
    if (e.s.isEmpty()) throw LoadError(QStringLiteral("%1: the spectrum has no points").arg(path));
    return e;
}

Curve loadCurve(const QString &path) {
    Curve c;
    if (isDta(path)) {
        const DtaFile d = readDta(path);
        c.meta = metaOf(d);
        const QVector<NamedTable> groups = d.tableGroups();
        const Table *t = nullptr;
        for (const NamedTable &g : groups)   // the largest table with time and current
            if (g.table.columns.contains("T") && g.table.columns.contains("Im") && (!t || g.table.rows.size() > t->rows.size()))
                t = &g.table;
        if (!t) throw LoadError(QStringLiteral("%1 holds no current-time data").arg(path));
        const int kc = col(*t, "Cycle"), kt = col(*t, "T"), kv = col(*t, "Vf"), ki = col(*t, "Im"), kg = col(*t, "IERange"),
                  ko = col(*t, "Over");
        for (const Row &r : t->rows) {
            const double tt = num(r, kt), ii = num(r, ki);
            if (!std::isfinite(tt) || !std::isfinite(ii)) continue;
            c.t << tt;
            c.v << num(r, kv);
            c.i << ii;
            if (kc >= 0) c.cycle << int(num(r, kc));
            const double g = num(r, kg);
            c.range << (std::isfinite(g) ? int(g) : -1);
            c.over << txt(r, ko);
        }
        const double sr = c.meta.setting("SCANRATE");   // mV/s
        if (sr > 0) c.scanRate = sr * 1e-3;
        // "Max current" (IRANGE, mA) limits the current only on a fixed range; autoranging (IERANGEMODE T) goes past it
        // (files with 0.1 mA reach mA on range 10), so saturation is then read from the Over flags and the range in use
        c.autoRange = c.meta.settings.value(QStringLiteral("IERANGEMODE")).trimmed().toUpper().startsWith('T');
        const double ir = c.meta.setting("IRANGE");
        if (ir > 0 && !c.autoRange) c.maxCurrent = ir * 1e-3;
        if (c.t.isEmpty()) throw LoadError(QStringLiteral("%1: no points").arg(path));
        return c;
    }
    if (isXyText(path)) return loadXyCurve(path);
    const Csv csv = readCsv(path);
    c.meta.path = path;
    c.meta.experiment = QStringLiteral("CSV");
    c.meta.assumptions << csv.notes;
    QStringList names, units;
    for (const QString &h : csv.header) {
        QString n, u;
        splitHeader(h, &n, &u);
        names << n;
        units << u;
    }
    const int kt = find(names, {"time", "t", "time(s)", "elapsedtime", "testtime"});
    const int kv = find(names, {"e", "ewe", "v", "vf", "potential", "voltage", "ecell", "ewe/v", "u"});
    const int ki = find(names, {"i", "im", "current", "i/ma", "current(a)"});
    const int kc = find(names, {"cycle", "cyclenumber", "cycleno", "cycleindex"});
    if (kt < 0 || ki < 0) throw LoadError(QStringLiteral("%1: no time and current columns found (columns: %2)").arg(path, csv.header.join(", ")));
    const double ft = factorOf(units, csv.header, kt, path), fv = kv >= 0 ? factorOf(units, csv.header, kv, path) : 1,
                 fi = factorOf(units, csv.header, ki, path);
    if (units.value(ki).isEmpty()) c.meta.assumptions << QStringLiteral("The current column has no unit: read as A.");
    if (kv < 0) c.meta.assumptions << QStringLiteral("No potential column found (columns: %1): read without potentials.").arg(csv.header.join(", "));
    int noCycle = 0;
    for (const QVector<double> &r : csv.rows) {
        if (std::max({kt, ki, kv}) >= r.size()) continue;
        if (!std::isfinite(r[kt]) || !std::isfinite(r[ki])) continue;
        c.t << r[kt] * ft;
        c.v << (kv >= 0 ? r[kv] * fv : kNaN);
        c.i << r[ki] * fi;
        if (kc >= 0) {   // one cycle number per point; a missing one: the cycle of the point before
            const double n = kc < r.size() ? r[kc] : kNaN;
            if (std::isfinite(n) && std::abs(n) < 1e9) {
                c.cycle << int(n);
            } else {
                c.cycle << (c.cycle.isEmpty() ? 1 : c.cycle.last());
                ++noCycle;
            }
        }
    }
    if (noCycle > 0)
        c.meta.assumptions << QStringLiteral("%1 point(s) without a cycle number: given the cycle of the point before.").arg(noCycle);
    if (c.t.isEmpty()) throw LoadError(QStringLiteral("%1: no points").arg(path));
    return c;
}

}  // namespace echem
