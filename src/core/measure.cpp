#include "core/measure.h"

#include "core/dta.h"

#include <QFile>
#include <QRegularExpression>
#include <algorithm>

namespace echem {

double Meta::setting(const QString &name) const {
    const QString t = settings.value(name).trimmed();
    if (t.isEmpty()) return kNaN;
    const Value v = number(t.section(' ', 0, 0));
    return v.isNum ? v.num : kNaN;
}

int Curve::overloaded() const {
    int n = 0;
    for (const QString &o : over)
        if (o.size() > 8 && (o[4] != '.' || o[5] != '.' || o[8] != '.')) ++n;   // I/E, history I, ADC current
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

Meta metaOf(const DtaFile &d) {
    Meta m;
    m.path = d.path;
    m.title = d.title();
    m.date = d.date();
    m.time = d.time();
    m.experiment = d.experiment;
    m.gamry = true;
    for (const Setting &s : d.settings) m.settings.insert(s.name, s.text());
    const double a = m.setting(QStringLiteral("AREA"));
    if (a > 0) m.areaCm2 = a;
    return m;
}

int col(const Table &t, const QString &name) { return int(t.columns.indexOf(name)); }
double num(const Row &r, int k) { return k >= 0 && k < r.size() && r[k].isNum ? r[k].num : kNaN; }
QString txt(const Row &r, int k) { return k >= 0 && k < r.size() ? (r[k].isNum ? r[k].toString() : r[k].text) : QString(); }
}  // namespace

// ------------------------------------------------------------------ CSV

namespace {
struct Csv {
    QStringList header;            // as written
    QVector<QVector<double>> rows;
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
    const QStringList lines = decode(raw).split(QRegularExpression(QStringLiteral("\r\n|\n|\r")));
    // the separator: the one splitting the most lines into the same number (> 1) of fields
    QChar sep = ',';
    int bestScore = -1;
    for (QChar c : {QChar('\t'), QChar(';'), QChar(',')}) {
        int score = 0, fields = -1;
        for (int i = 0; i < std::min<int>(int(lines.size()), 50); ++i) {
            const int k = int(lines[i].count(c));
            if (k == 0) continue;
            if (fields < 0) fields = k;
            if (k == fields) ++score;
        }
        if (score > bestScore) {
            bestScore = score;
            sep = c;
        }
    }
    Csv csv;
    QStringList lastText;
    for (const QString &line : lines) {
        if (line.trimmed().isEmpty()) continue;
        const QStringList fields = splitLine(line, sep);
        QVector<double> vals;
        bool allNum = true;
        for (const QString &x : fields) {
            if (x.isEmpty()) {
                vals << kNaN;
                continue;
            }
            const Value v = number(x);
            if (!v.isNum) {
                allNum = false;
                break;
            }
            vals << v.num;
        }
        if (allNum && fields.size() >= 2) {
            if (csv.rows.isEmpty()) csv.header = lastText;
            csv.rows << vals;
        } else if (csv.rows.isEmpty()) {
            lastText = fields;
        }
    }
    if (csv.rows.isEmpty()) throw LoadError(QStringLiteral("no rows of numbers in %1").arg(path));
    return csv;
}

// "Freq (Hz)" -> name "freq", unit "Hz"; "-Im(Z)/Ohm" -> "-im(z)", "Ohm"
void splitHeader(const QString &h, QString *name, QString *unit) {
    QString n = h.trimmed(), u;
    static const QRegularExpression bracket(QStringLiteral("^(.*?)\\s*[\\(\\[]([^\\)\\]]*)[\\)\\]]\\s*$"));
    const auto m = bracket.match(n);
    if (m.hasMatch() && !m.captured(1).endsWith(QStringLiteral("im")) && !m.captured(1).endsWith(QStringLiteral("re"))
        && !m.captured(1).endsWith(QStringLiteral("Im")) && !m.captured(1).endsWith(QStringLiteral("Re"))) {
        n = m.captured(1);
        u = m.captured(2);
    } else if (n.contains('/')) {
        u = n.section('/', -1);
        n = n.section('/', 0, -2);
    }
    *name = n.toLower().remove(' ').remove('<').remove('>').remove('_').remove('"');
    *unit = u.trimmed();
}

// the factor to SI; unit case matters for m/M
double unitFactor(const QString &u) {
    if (u.isEmpty()) return 1;
    static const QHash<QString, double> f = {
        {"A", 1},      {"mA", 1e-3},   {"µA", 1e-6},  {"uA", 1e-6},   {"μA", 1e-6}, {"nA", 1e-9}, {"pA", 1e-12},
        {"V", 1},      {"mV", 1e-3},   {"Ohm", 1},    {"ohm", 1},     {"Ω", 1},     {"kOhm", 1e3}, {"kohm", 1e3},
        {"kΩ", 1e3},   {"MOhm", 1e6},  {"Mohm", 1e6}, {"MΩ", 1e6},    {"mOhm", 1e-3}, {"mΩ", 1e-3},
        {"Hz", 1},     {"kHz", 1e3},   {"MHz", 1e6},  {"mHz", 1e-3},  {"s", 1},     {"ms", 1e-3}, {"min", 60},
        {"h", 3600},   {"Ohm.cm2", 1}, {"Ω·cm²", 1}};
    return f.value(u, 1);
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
        return Kind::Curve;
    } catch (const LoadError &) {
        return Kind::Unknown;
    }
}

EisData loadImpedance(const QString &path) {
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
    const Csv c = readCsv(path);
    e.meta.path = path;
    e.meta.experiment = QStringLiteral("CSV");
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
    const double ff = kf < units.size() ? unitFactor(units[kf]) : 1, fr = kr < units.size() ? unitFactor(units[kr]) : 1,
                 fi = ki < units.size() ? unitFactor(units[ki]) : 1;
    int positive = 0;
    for (const QVector<double> &r : c.rows) {
        if (std::max({kf, kr, ki}) >= r.size()) continue;
        const double f = r[kf] * ff, re = r[kr] * fr, im = r[ki] * fi * (negIm ? -1 : 1);
        if (!std::isfinite(f) || !std::isfinite(re) || !std::isfinite(im)) continue;
        e.s.freq << f;
        e.s.z << cplx(re, im);
        if (im > 0) ++positive;
    }
    if (!negIm && positive > 0.8 * e.s.z.size()) {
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
        const double ir = c.meta.setting("IRANGE");     // "Max current", mA
        if (ir > 0) c.maxCurrent = ir * 1e-3;
        if (c.t.isEmpty()) throw LoadError(QStringLiteral("%1: no points").arg(path));
        return c;
    }
    const Csv csv = readCsv(path);
    c.meta.path = path;
    c.meta.experiment = QStringLiteral("CSV");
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
    const double ft = unitFactor(units.value(kt)), fv = kv >= 0 ? unitFactor(units.value(kv)) : 1, fi = unitFactor(units.value(ki));
    if (units.value(ki).isEmpty()) c.meta.assumptions << QStringLiteral("The current column has no unit: read as A.");
    for (const QVector<double> &r : csv.rows) {
        if (std::max({kt, ki, kv}) >= r.size()) continue;
        c.t << r[kt] * ft;
        c.v << (kv >= 0 ? r[kv] * fv : kNaN);
        c.i << r[ki] * fi;
        if (kc >= 0 && kc < r.size()) c.cycle << int(r[kc]);
    }
    if (c.t.isEmpty()) throw LoadError(QStringLiteral("%1: no points").arg(path));
    return c;
}

}  // namespace echem
