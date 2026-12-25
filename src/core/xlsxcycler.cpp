#include "core/xlsxcycler.h"

#include "core/inflate.h"

#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

namespace echem {
namespace {
constexpr double kNo = std::numeric_limits<double>::quiet_NaN();
constexpr qint64 kMaxStrings = 1024LL * 1024 * 1024;   // text of the shared strings
constexpr qsizetype kMaxText = 1024 * 1024;            // one cell or tag
constexpr int kMaxColumns = 16384;                     // Excel's own limit
constexpr int kUsedColumns = 1024;                     // cells further to the right are passed over

bool fail(QString *error, const QString &m) {
    if (error) *error = m;
    return false;
}

QByteArray plain(QByteArray s) {   // XML entities
    if (!s.contains('&')) return s;
    static const QRegularExpression num(QStringLiteral("&#(x?)([0-9A-Fa-f]{1,6});"));
    QString t = QString::fromUtf8(s);
    for (auto m = num.match(t); m.hasMatch(); m = num.match(t, m.capturedStart() + 1)) {
        const char32_t c = m.captured(2).toUInt(nullptr, m.captured(1).isEmpty() ? 10 : 16);
        t.replace(m.capturedStart(), m.capturedLength(), QString::fromUcs4(&c, 1));
    }
    t.replace(QLatin1String("&lt;"), QLatin1String("<")).replace(QLatin1String("&gt;"), QLatin1String(">"));
    t.replace(QLatin1String("&quot;"), QLatin1String("\"")).replace(QLatin1String("&apos;"), QLatin1String("'"));
    return t.replace(QLatin1String("&amp;"), QLatin1String("&")).toUtf8();
}

// Tags and the text between them, from pieces of any size. tag: the name without its prefix, "/" first when closing.
class Tags {
public:
    std::function<bool(const QByteArray &tag, const QByteArray &attrs, bool selfClosed, const QByteArray &textBefore)> on;
    bool feed(const char *d, qint64 n) {
        const char *e = d + n;
        while (d < e) {
            const char stop = inTag_ ? '>' : '<';
            const char *q = static_cast<const char *>(memchr(d, stop, size_t(e - d)));
            QByteArray &to = inTag_ ? tag_ : text_;
            to.append(d, (q ? q : e) - d);
            if (to.size() > kMaxText) return false;
            if (!q) return true;
            d = q + 1;
            inTag_ = !inTag_;
            if (inTag_) continue;
            bool self = tag_.endsWith('/');
            if (self) tag_.chop(1);
            qsizetype k = 0;
            while (k < tag_.size() && !isspace(static_cast<unsigned char>(tag_[k]))) ++k;
            QByteArray name = QByteArray::fromRawData(tag_.constData(), k);   // (views: a big sheet has 50 million tags)
            const qsizetype colon = name.indexOf(':');
            if (colon >= 0) name = (name.startsWith('/') ? QByteArray("/") : QByteArray()) + name.mid(colon + 1);
            const bool ok = on(name, QByteArray::fromRawData(tag_.constData() + k, tag_.size() - k), self, text_);
            tag_.resize(0);   // (clear() would give the memory back every time)
            text_.resize(0);
            if (!ok) return false;
        }
        return true;
    }

private:
    bool inTag_ = false;
    QByteArray tag_, text_;
};

QByteArray attr(const QByteArray &attrs, const char *name) {
    const qsizetype len = qsizetype(strlen(name));
    qsizetype k = 0;   // " name=" at k
    for (;; ++k) {
        k = attrs.indexOf(' ', k);
        if (k < 0 || k + len + 1 >= attrs.size()) return {};
        if (memcmp(attrs.constData() + k + 1, name, size_t(len)) == 0 && attrs[k + 1 + len] == '=') break;
    }
    k += len + 2;
    if (k >= attrs.size()) return {};
    const qsizetype e = attrs.indexOf(attrs[k], k + 1);
    return e < 0 ? QByteArray() : QByteArray(attrs.constData() + k + 1, e - k - 1);
}

struct Strings {   // one block of text and where each string ends
    QByteArray text;
    QVector<qint64> end;
    QByteArray at(int k) const {
        if (k < 0 || k >= end.size()) return {};
        const qint64 a = k ? end[k - 1] : 0;
        return text.mid(a, end[k] - a);
    }
};

struct Cells : QVector<QByteArray> {
    int row = 0;   // the sheet's own number
};

// "h:mm:ss", "[h]:mm:ss;@", "mm:ss.0"; not a date
bool timeFormat(QString f) {
    static const QRegularExpression other(QStringLiteral("\"[^\"]*\"|\\\\.|\\[(?![hms]+\\])[^\\]]*\\]")), time(QStringLiteral("h|s"));
    f = f.toLower().remove(other).remove(QStringLiteral("general"));
    return f.contains(time) && !f.contains('y') && !f.contains('d');
}

// Every row of a sheet; stops when row returns false (*stopped). A number whose cell style shows it as a time (times: by
// style) is Excel's count of days: "0.5" is handed on as "0.5d".
bool sheetRows(const ZipReader &z, const QString &part, const Strings &ss, const QVector<bool> &times, const std::function<bool(const Cells &)> &row, QString *error,
               bool *stopped = nullptr) {
    Cells cells;
    int col = -1;
    QByteArray type, value;
    bool stop = false, bad = false, closed = false, days = false;
    const bool anyTime = times.contains(true);
    Tags tags;
    tags.on = [&](const QByteArray &t, const QByteArray &a, bool self, const QByteArray &before) {
        if (t == "row") {
            cells.resize(0);
            col = -1;
            bool ok = false;
            const int r = attr(a, "r").toInt(&ok);
            cells.row = ok ? r : cells.row + 1;
        } else if (t == "c") {
            const QByteArray r = attr(a, "r");
            int c = 0;
            for (char ch : r) {
                if (ch < 'A' || ch > 'Z' || c > kMaxColumns) break;
                c = c * 26 + (ch - 'A' + 1);
            }
            col = c ? c - 1 : col + 1;
            if (col >= kMaxColumns) return !(bad = true);
            type = attr(a, "t");
            days = anyTime && (type.isEmpty() || type == "n") && times.value(attr(a, "s").toInt());
            value.resize(0);
            Q_UNUSED(self)
        } else if (t == "/v" || t == "/t") {
            value += before;
        } else if (t == "/c") {
            if (col < 0) return !(bad = true);
            if (col >= kUsedColumns || value.isEmpty()) return true;
            if (cells.size() <= col) cells.resize(col + 1);
            if (type == "s") {
                bool ok = false;
                const int k = value.toInt(&ok);
                if (!ok || k < 0 || k >= ss.end.size()) return !(bad = true);
                cells[col] = ss.at(k);
            } else {
                cells[col] = days ? value + 'd' : plain(value);
            }
        } else if (t == "/row") {
            if (!row(cells)) return !(stop = true);
        } else if (t == "/sheetData") {
            closed = true;
        } else if (t == "sheetData") {
            closed = self;   // an empty sheet
        }
        return true;
    };
    QString why;
    const bool ok = z.stream(part, [&](const char *d, qint64 n) { return tags.feed(d, n); }, &why);
    if (stopped) *stopped = stop;
    if (stop) return true;
    if (bad || (ok && !closed)) {
        return fail(error, QStringLiteral("the workbook is damaged (%1)").arg(part));
    }
    return ok ? true : fail(error, QStringLiteral("the workbook is damaged (%1)").arg(why));
}

struct Head {
    QByteArray name;       // lower case, without the unit
    double factor = kNo;   // to A, V, Ah, Wh, s, mAh/g, mWh/g; NaN: no unit, or none for this quantity
};

Head headOf(const QByteArray &cell) {
    using Units = QHash<QByteArray, double>;
    static const Units perGram{{"mAh/g", 1}, {"Ah/kg", 1}, {"Ah/g", 1e3}}, energyPerGram{{"mWh/g", 1}, {"Wh/kg", 1}, {"Wh/g", 1e3}};
    static const Units time{{"s", 1}, {"sec", 1}, {"min", 60}, {"h", 3600}, {"ms", 1e-3}};
    static const QHash<QByteArray, Units> of{{"current", {{"A", 1}, {"mA", 1e-3}, {"uA", 1e-6}, {"\xc2\xb5" "A", 1e-6}, {"\xce\xbc" "A", 1e-6}}},
        {"voltage", {{"V", 1}, {"mV", 1e-3}}}, {"capacity", {{"Ah", 1}, {"mAh", 1e-3}}}, {"energy", {{"Wh", 1}, {"mWh", 1e-3}}},
        {"spec. cap.", perGram}, {"spec. energy", energyPerGram}, {"time", time}, {"total time", time}};
    Head h;
    const QByteArray c = cell.trimmed();
    const qsizetype a = c.lastIndexOf('('), b = c.endsWith(')') ? c.size() - 1 : -1;
    h.name = (a > 0 && b > a ? c.left(a) : c).trimmed().toLower();
    if (a <= 0 || b <= a) return h;
    const QByteArray u = c.mid(a + 1, b - a - 1).trimmed();
    if (h.name == "capacity" && perGram.contains(u)) h.name = "spec. cap.";
    if (h.name == "energy" && energyPerGram.contains(u)) h.name = "spec. energy";
    h.factor = of.value(h.name).value(u, kNo);
    return h;
}

// A column of the records and what its cells were so far. A number with a decimal comma is read only if the whole column
// is like that, and one of them, or of another column, cannot be a number with a comma for the thousands (1,250).
struct Column {
    int k = -1;
    QByteArray title;
    double factor = kNo;
    bool dot = false, comma = false, certain = false;
    bool clock = false, bare = false;   // times with a known unit; numbers without one
    bool doubtful() const { return comma && !certain; }
};
enum class Got { Number, Nothing, Unreadable };

Got numberIn(Column *c, const QByteArray &cell, double *v) {
    QByteArray t = cell.trimmed();
    *v = kNo;
    if (t.isEmpty() || t == "-" || t == "--") return Got::Nothing;
    bool ok = false;
    double x = t.toDouble(&ok);
    if (ok) {
        c->dot = c->dot || t.contains('.');
    } else if (const qsizetype k = t.indexOf(','); k > 0) {
        const qsizetype lead = t[0] == '-' || t[0] == '+';
        c->comma = true;
        c->certain = c->certain || t[lead] == '0' || k - lead > 3 || t.size() - k - 1 != 3;
        x = t.replace(k, 1, ".").toDouble(&ok);
    }
    if (!ok || !std::isfinite(x) || (c->dot && c->comma)) return Got::Unreadable;
    *v = x;
    return Got::Number;
}

double numberOf(const QByteArray &s) {
    bool ok = false;
    const double v = s.trimmed().toDouble(&ok);
    return ok && std::isfinite(v) ? v : kNo;
}

// "03:35:04", "122:05:56.500", "1 03:35:04" -> s; Excel's own times ("0.5d") and numbers with the heading's unit, too. A
// number without a unit is kept as it is (bare).
Got timeIn(Column *c, const QByteArray &cell, double *v) {
    QByteArray s = cell.trimmed();
    if (s.endsWith('d')) {
        *v = std::round(numberOf(s.chopped(1)) * 86400e3) / 1e3;
        c->clock = true;
    } else if (s.contains(':')) {
        double days = 0, t = 0;
        if (const qsizetype k = s.indexOf(' '); k > 0) days = numberOf(s.left(k)), s = s.mid(k + 1);
        const QList<QByteArray> p = s.replace(',', '.').split(':');
        for (const QByteArray &x : p) t = t * 60 + numberOf(x);
        *v = p.size() == 3 ? t + days * 86400 : kNo;   // 12:30 can be hours or minutes
        c->clock = true;
    } else {
        const Got g = numberIn(c, s, v);
        if (g != Got::Number) return g;
        if (std::isfinite(c->factor)) *v *= c->factor, c->clock = true;
        else c->bare = true;
    }
    return std::isfinite(*v) && !(c->clock && c->bare) ? Got::Number : Got::Unreadable;
}

// "2026-01-31 13:44:47" (also with / or T), local time; the hour is kept, as Qt's conversion is slow for a million records
QDateTime dateOf(const QByteArray &cell) {
    const QByteArray s = cell.trimmed();
    if (s.size() < 19) return {};
    int p[6] = {};
    static const int at[6] = {0, 5, 8, 11, 14, 17}, len[6] = {4, 2, 2, 2, 2, 2};
    for (int k = 0; k < 6; ++k)
        for (int j = at[k]; j < at[k] + len[k]; ++j) {
            if (s[j] < '0' || s[j] > '9') return {};
            p[k] = p[k] * 10 + (s[j] - '0');
        }
    if (p[4] > 59 || p[5] > 59) return {};
    thread_local QByteArray hour;
    thread_local QDateTime start;
    if (s.left(13) != hour) {
        hour = s.left(13);
        start = QDateTime(QDate(p[0], p[1], p[2]), QTime(p[3], 0));
    }
    return start.isValid() ? QDateTime::fromMSecsSinceEpoch(start.toMSecsSinceEpoch() + (p[4] * 60 + p[5]) * 1000) : QDateTime();
}

CycStep stepOf(QByteArray s) {
    s = s.trimmed().toLower().replace("_", " ").replace("-", "").replace("  ", " ");
    s.replace("discharge", "dchg").replace("charge", "chg").replace("dis chg", "dchg");
    static const QHash<QByteArray, CycStep> k{{"rest", CycStep::Rest}, {"cc chg", CycStep::CcCharge}, {"cc dchg", CycStep::CcDischarge},
        {"cv chg", CycStep::CvCharge}, {"cv dchg", CycStep::CvDischarge}, {"cccv chg", CycStep::CccvCharge}, {"cccv dchg", CycStep::CccvDischarge},
        {"cp chg", CycStep::CpCharge}, {"cp dchg", CycStep::CpDischarge}, {"cr dchg", CycStep::CrDischarge}, {"pause", CycStep::Pause},
        {"pulse", CycStep::Pulse}, {"ocv", CycStep::Ocv}};
    return k.value(s, CycStep::Other);
}

// "11.23mg", "0.5 g" -> g; "1.5mAh" -> Ah; anything else 0
double withUnit(const QByteArray &s, const QHash<QByteArray, double> &units) {
    static const QRegularExpression re(QStringLiteral("^\\s*([0-9.]+(?:[eE][-+]?[0-9]+)?)\\s*([A-Za-z]+)\\s*$"));
    const auto m = re.match(QString::fromUtf8(s));
    if (!m.hasMatch()) return 0;
    const double v = m.captured(1).toDouble() * units.value(m.captured(2).toLatin1(), 0);
    return std::isfinite(v) && v > 0 ? v : 0;
}
}  // namespace

bool readCyclerXlsx(const QString &path, CyclerData *out, QString *error) {
    *out = CyclerData();
    out->path = path;
    const QString file = QFileInfo(path).fileName();
    const QString other = QStringLiteral("%1: no record sheet. Export again from BTS "
                                         "with the record sheet, or as .ndax.").arg(file);
    ZipReader z;
    z.setStreamed(true);
    QString why;
    if (!z.open(path, &why)) return fail(error, QStringLiteral("%1 cannot be opened as an Excel file: %2.").arg(file, why));
    if (!z.contains(QStringLiteral("xl/workbook.xml"))) return fail(error, other);

    // the sheets in the workbook's order: name and part
    QHash<QString, QString> target;
    QVector<QPair<QString, QString>> sheets;
    {
        Tags rel, book;
        rel.on = [&](const QByteArray &t, const QByteArray &a, bool, const QByteArray &) {
            if (t == "Relationship") {
                QString p = QString::fromUtf8(plain(attr(a, "Target")));
                p = p.startsWith('/') ? p.mid(1) : QStringLiteral("xl/") + p;
                target.insert(QString::fromUtf8(attr(a, "Id")), p);
            }
            return true;
        };
        book.on = [&](const QByteArray &t, const QByteArray &a, bool, const QByteArray &) {
            if (t == "sheet") sheets.append({QString::fromUtf8(plain(attr(a, "name"))), target.value(QString::fromUtf8(attr(a, "r:id")))});
            return true;
        };
        if (!z.stream(QStringLiteral("xl/_rels/workbook.xml.rels"), [&](const char *d, qint64 n) { return rel.feed(d, n); }, &why) ||
            !z.stream(QStringLiteral("xl/workbook.xml"), [&](const char *d, qint64 n) { return book.feed(d, n); }, &why))
            return fail(error, QStringLiteral("%1: workbook damaged (%2). Export again.").arg(file, why));
    }
    Strings ss;
    if (z.contains(QStringLiteral("xl/sharedStrings.xml"))) {
        Tags t;
        bool phonetic = false;
        t.on = [&](const QByteArray &tag, const QByteArray &, bool self, const QByteArray &before) {
            if (tag == "rPh") phonetic = !self;
            else if (tag == "/rPh") phonetic = false;
            else if (tag == "/t" && !phonetic) ss.text += plain(before);
            else if (tag == "/si" || (tag == "si" && self)) ss.end << ss.text.size();
            return ss.text.size() < kMaxStrings;
        };
        if (!z.stream(QStringLiteral("xl/sharedStrings.xml"), [&](const char *d, qint64 n) { return t.feed(d, n); }, &why))
            return fail(error, QStringLiteral("%1: workbook damaged (%2). Export again.").arg(file, why));
    }

    QVector<bool> times;   // the cell styles that show a time
    if (z.contains(QStringLiteral("xl/styles.xml"))) {
        QHash<int, bool> formats{{18, true}, {19, true}, {20, true}, {21, true}, {45, true}, {46, true}, {47, true}};   // Excel's own
        bool in = false;
        Tags t;
        t.on = [&](const QByteArray &tag, const QByteArray &a, bool, const QByteArray &) {
            if (tag == "cellXfs") in = true;
            else if (tag == "/cellXfs") in = false;
            else if (tag == "numFmt") formats[attr(a, "numFmtId").toInt()] = timeFormat(QString::fromUtf8(plain(attr(a, "formatCode"))));
            else if (tag == "xf" && in) times << formats.value(attr(a, "numFmtId").toInt());
            return true;
        };
        if (!z.stream(QStringLiteral("xl/styles.xml"), [&](const char *d, qint64 n) { return t.feed(d, n); }, &why))
            return fail(error, QStringLiteral("%1: workbook damaged (%2). Export again.").arg(file, why));
    }

    // the test's own data: pairs of name and value
    QHash<QByteArray, QByteArray> about;
    auto text = [&](const char *k) {
        const QByteArray v = about.value(k).trimmed();
        return v == "-" ? QString() : QString::fromUtf8(v);
    };
    for (const auto &s : sheets) {
        const QString n = s.first.toLower();
        if (n != QLatin1String("unit") && n != QLatin1String("test")) continue;
        const bool unit = n == QLatin1String("unit");
        bool stopped = false;
        if (!sheetRows(z, s.second, ss, times, [&](const Cells &c) {
                const QByteArray first = c.value(0).trimmed().toLower();
                if (first == "step plan" || first == "step index") return false;
                if (unit && first == "device") about.insert("device", c.mid(1).join('-'));
                else {   // a name, then its value; names and values stand in merged cells with empty ones between
                    static const QList<QByteArray> names{"active material", "nominal capacity", "barcode", "remarks", "start time", "end time", "p/n", "builder"};
                    for (int k = 0; k < c.size(); ++k) {
                        const QByteArray key = c[k].trimmed().toLower();
                        if (!names.contains(key)) continue;
                        int m = k + 1;
                        while (m < c.size() && c[m].trimmed().isEmpty()) ++m;
                        if (m < c.size() && !names.contains(c[m].trimmed().toLower())) about.insert(key, c[m]);
                    }
                }
                return true;
            }, &why, &stopped))
            return fail(error, QStringLiteral("%1: %2.").arg(file, why));
    }
    out->instrument = QStringLiteral("Neware BTS (Excel export)");
    if (const QList<QByteArray> d = about.value("device").split('-'); d.size() >= 3)
        out->channel = QStringLiteral("Unit %1 · channel %2-%3").arg(QString::fromUtf8(d[0]), QString::fromUtf8(d[1]), QString::fromUtf8(d[2]));
    out->barcode = text("barcode");
    out->remarks = text("remarks");
    out->activeMassG = withUnit(about.value("active material"), {{"mg", 1e-3}, {"g", 1}, {"ug", 1e-6}, {"kg", 1e3}});
    out->nominalAh = withUnit(about.value("nominal capacity"), {{"mAh", 1e-3}, {"Ah", 1}});

    // the records, from every sheet that has them (a long test continues on a further sheet)
    enum { Cycle, Step, Type, Time, Total, Current, Voltage, Capacity, Energy, Spec, SpecEnergy, Date, Point, Columns };
    static const char *const names[Columns] = {"cycle index", "step index", "step type", "time", "total time", "current", "voltage",
                                               "capacity", "energy", "spec. cap.", "spec. energy", "date", "datapoint"};
    Column cols[Columns];
    QVector<double> spec, specE, qAh, eWh, given;   // given: the total time as it stands in the file
    QVector<int> rowOf;
    QSet<int> sheetStart;   // the first record of each sheet: a total time can start again there, also within a step
    double minI = INFINITY;   // the smallest step of the current column
    int skipped = 0, prevCycle = -1, prevStep = -1, count = 0, noCycle = 0, noDate = 0;
    double prevT = 0;
    QString problem, recordSheet;
    static const QRegularExpression further(QStringLiteral("^[ _(]*[0-9]+\\)?$"));   // "record", then "record_1"
    for (const auto &s : sheets) {
        if (s.second.isEmpty()) continue;
        bool first = true, stopped = false;
        sheetStart << out->size();
        auto refuse = [&](int col, const Cells &c, const char *what) {
            problem = QStringLiteral("row %1 of the sheet \"%2\" has %3 in the column \"%4\" (%5)")
                          .arg(c.row).arg(s.first, QLatin1String(what), QString::fromUtf8(cols[col].title), QString::fromUtf8(c.value(cols[col].k).left(30)));
            return false;
        };
        const char *const unreadable = "no number that can be read for certain";
        const bool ok = sheetRows(z, s.second, ss, times, [&](const Cells &c) {
            if (first) {
                first = false;
                for (int q = 0; q < Columns; ++q) cols[q].k = -1;
                for (int k = 0; k < c.size(); ++k) {
                    const Head h = headOf(c[k]);
                    for (int q = 0; q < Columns; ++q)
                        if (h.name == names[q] && (cols[q].k < 0 || (std::isnan(cols[q].factor) && std::isfinite(h.factor))))
                            cols[q].k = k, cols[q].title = c[k].trimmed(), cols[q].factor = h.factor;
                }
                for (int need : {Type, Time, Current, Voltage})
                    if (cols[need].k < 0) return false;
                for (int q : {Current, Voltage, Capacity, Energy})
                    if (cols[q].k >= 0 && std::isnan(cols[q].factor)) {
                        problem = QStringLiteral("the unit of the column \"%1\" is not known").arg(QString::fromUtf8(cols[q].title));
                        return false;
                    }
                if (recordSheet.isEmpty()) recordSheet = s.first;
                return true;
            }
            auto cell = [&](int q) { return cols[q].k < 0 ? QByteArray() : c.value(cols[q].k); };
            double x[Columns];
            for (int q : {Current, Voltage, Capacity, Energy, Spec, SpecEnergy}) {
                if (numberIn(&cols[q], cell(q), &x[q]) == Got::Unreadable) return refuse(q, c, unreadable);
                x[q] *= cols[q].factor;
            }
            for (int q : {Time, Total})
                if (timeIn(&cols[q], cell(q), &x[q]) == Got::Unreadable) return refuse(q, c, "no time that can be read for certain");
            for (int q : {Cycle, Step})
                if (numberIn(&cols[q], cell(q), &x[q]) == Got::Unreadable || (std::isfinite(x[q]) && !(x[q] >= 0 && x[q] < 1e9 && x[q] == std::floor(x[q]))))
                    return refuse(q, c, "no whole number");
            const double v = x[Voltage], i = x[Current], st = x[Time];
            const CycStep kind = stepOf(cell(Type));
            const bool runs = isCharge(kind) || isDischarge(kind);
            if (!std::isfinite(v) || !std::isfinite(i) || !std::isfinite(st) ||
                (runs && cols[Capacity].k >= 0 && std::isnan(x[Capacity]) && std::isnan(x[Spec]))) {
                ++skipped;
                return true;
            }
            if (i != 0 && cell(Type).trimmed().isEmpty()) return refuse(Type, c, "no step type");
            if (cols[Cycle].k >= 0 && std::isnan(x[Cycle])) return refuse(Cycle, c, "no cycle number");
            noCycle += cols[Cycle].k < 0;
            const int cyc = std::isnan(x[Cycle]) ? 1 : std::max(1, int(x[Cycle])), step = std::isnan(x[Step]) ? 0 : int(x[Step]);
            // a new run of a step: another number or cycle, or its time starts again
            if (out->v.isEmpty() || step != prevStep || cyc != prevCycle || st < prevT || kind != out->kind.last()) ++count;
            prevStep = step, prevCycle = cyc, prevT = st;
            given << x[Total];
            rowOf << c.row;
            out->cycle << cyc;
            out->step << step;
            out->stepCount << count;
            out->kind << kind;
            out->stepT << st;
            out->v << v;
            out->i << i;
            qAh << std::abs(x[Capacity]);
            eWh << std::abs(x[Energy]);
            spec << std::abs(x[Spec]);
            specE << std::abs(x[SpecEnergy]);
            const QByteArray date = cell(Date).trimmed();
            const QDateTime when = dateOf(date);
            noDate += !date.isEmpty() && !when.isValid();
            out->atMs << (when.isValid() ? when.toMSecsSinceEpoch() : 0);
            out->seq << cell(Point).toLongLong();
            const QByteArray ci = cell(Current).trimmed().replace(',', '.');
            if (!ci.contains('e') && !ci.contains('E')) {
                const qsizetype dot = ci.indexOf('.');
                minI = std::min(minI, std::pow(10.0, dot < 0 ? 0 : -double(ci.size() - dot - 1)) * cols[Current].factor);
            }
            return true;
        }, &why, &stopped);
        if (!problem.isEmpty()) return fail(error, QStringLiteral("%1: %2.").arg(file, problem));
        if (!ok) return fail(error, QStringLiteral("%1: %2.").arg(file, why));
        if (stopped && !recordSheet.isEmpty() && s.first.startsWith(recordSheet) && further.match(s.first.mid(recordSheet.size())).hasMatch())
            return fail(error, QStringLiteral("%1: sheet \"%2\" has no headings. Export again.").arg(file, s.first));
    }
    const int n = out->size();
    if (!n) return fail(error, other);
    // one decision for the whole sheet: 0,50 in one column makes 3,600 in another certain, if no number has a decimal point
    const bool certain = std::any_of(std::begin(cols), std::end(cols), [](const Column &c) { return c.certain; }) &&
                         std::none_of(std::begin(cols), std::end(cols), [](const Column &c) { return c.dot; });
    bool commas = false;
    for (const Column &c : cols) {
        commas = commas || c.comma;
        if (c.doubtful() && !certain) return fail(error, QStringLiteral("%1: comma unclear in column \"%2\". Export with decimal points.").arg(file, QString::fromUtf8(c.title)));
    }
    if (commas) out->assumptions << QStringLiteral("Decimal comma read.");

    // a time without a unit: from the other time column, over all the steps, or not at all
    if (cols[Time].bare || cols[Total].bare) {
        const int q = cols[Time].bare ? Time : Total;
        QVector<double> &bare = q == Time ? out->stepT : given;
        const QVector<double> &known = q == Time ? given : out->stepT;
        double a = 0, b = 0;
        for (int k = 1; k < n; ++k)
            if (out->stepCount[k] == out->stepCount[k - 1] && !sheetStart.contains(k) && std::isfinite(given[k]) && std::isfinite(given[k - 1])) a += known[k] - known[k - 1], b += bare[k] - bare[k - 1];
        double f = kNo;
        if (!(cols[Time].bare && cols[Total].bare) && a >= 100 && b > 0)
            for (double u : {1e-3, 1.0, 60.0, 3600.0, 86400.0})
                if (std::abs(a / b / u - 1) < 0.01) f = u;
        const QString title = QString::fromUtf8(cols[q].title);
        if (f == 86400 && std::any_of(bare.cbegin(), bare.cend(), [](double t) { return t > 10000; }))   // 27 years: Excel's days since 1900
            return fail(error, QStringLiteral("%1: dates in column \"%2\". Export the time as h:mm:ss.").arg(file, title));
        if (std::isnan(f))
            return fail(error, QStringLiteral("%1: no unit in column \"%2\". Use h:mm:ss or the heading \"%2(s)\".").arg(file, title));
        for (double &t : bare) t *= f;
        out->assumptions << QStringLiteral("Column \"%1\" without unit: read as %2, from column \"%3\".")
                                .arg(title, f < 1 ? "ms" : f < 2 ? "s" : f < 61 ? "min" : f < 3601 ? "h" : "days", QString::fromUtf8(cols[q == Time ? Total : Time].title));
    }
    // the total time: the file's, going on where it starts again or is not there
    {
        double total = 0, shift = 0;
        int without = 0, again = 0;
        for (int k = 0; k < n; ++k) {
            const bool fresh = k == 0 || out->stepCount[k] != out->stepCount[k - 1];
            const double on = total + (fresh ? out->stepT[k] : out->stepT[k] - out->stepT[k - 1]);
            double t = given[k] + shift;
            if (std::isnan(t)) {
                ++without;
                t = on;
            } else if (t < total - 1) {
                if (!fresh && !sheetStart.contains(k))
                    return fail(error, QStringLiteral("%1: time goes back in column \"%2\", row %3. Export again.").arg(file, QString::fromUtf8(cols[Total].title)).arg(rowOf[k]));
                ++again;
                shift = on - given[k];
                t = on;
            }
            total = std::max(total, t);
            out->t << total;
        }
        if (without == n) out->assumptions << QStringLiteral("No total time. Step times added up.");
        else if (without) out->assumptions << QStringLiteral("%1 records without total time. Step time used.").arg(without);
        if (again) out->assumptions << QStringLiteral("Total time restarts %1 times. Carried on with step times.").arg(again);
    }
    // the sign of the current: charging is positive here
    double charging = 0, discharging = 0;
    for (int k = 0; k < n; ++k) {
        if (isCharge(out->kind[k])) charging += out->i[k];
        if (isDischarge(out->kind[k])) discharging += out->i[k];
    }
    if (charging < 0) {
        const bool all = discharging >= 0;
        for (int k = 0; k < n; ++k)
            if (all || isCharge(out->kind[k])) out->i[k] = -out->i[k];
        out->assumptions << (all ? QStringLiteral("Charging current negative. Sign reversed.")
                                 : QStringLiteral("Current always negative. Sign taken from the step type."));
    }
    const bool noSign = charging != 0 && discharging != 0 && (charging > 0) == (discharging > 0);

    // capacity: the finer column (the export rounds Ah; mAh/g × the active mass is up to hundreds of times finer)
    const double mass = out->activeMassG;
    double top = 0, topSpec = 0;
    for (int k = 0; k < n; ++k) {
        if (std::isfinite(qAh[k])) top = std::max(top, qAh[k]);
        if (std::isfinite(spec[k])) topSpec = std::max(topSpec, spec[k]);
    }
    const double fromSpec = topSpec * mass * 1e-3;   // Ah
    const bool useSpec = mass > 0 && fromSpec > 0 && 0.01 * mass * 1e-3 < 1e-4 && (top <= 0 || std::abs(fromSpec - top) <= std::max(2e-4, 0.05 * top));
    if (mass > 0 && fromSpec > 0 && top > 0 && !useSpec)
        out->assumptions << QStringLiteral("Specific capacity and active mass disagree. Capacity in Ah used. Check the mass.");
    if (useSpec) out->assumptions << QStringLiteral("Capacity and energy from specific values and active mass.");
    if (useSpec) {   // many short steps (a titration): each one's charge is rounded, and so is their sum
        double sum = 0;
        int steps = 0;
        for (int k = 0; k < n; ++k)
            if (std::isfinite(spec[k]) && spec[k] > 0 && (k + 1 == n || out->stepCount[k + 1] != out->stepCount[k])) sum += spec[k], ++steps;
        const double off = sum > 0 ? 0.005 * steps / sum : 0;
        if (off > 0.003)
            out->assumptions << QStringLiteral("Each step's capacity is rounded to 0.01 mAh/g: sums over the %1 short steps are uncertain by up to %2 %.")
                                    .arg(steps).arg(off * 100, 0, 'f', 1);
    }
    int unknown = 0, noEnergy = 0;
    for (int k = 0; k < n; ++k) {
        double q = useSpec && std::isfinite(spec[k]) ? spec[k] * mass * 1e-3 : qAh[k];
        if (std::isnan(q)) {
            if (isCharge(out->kind[k]) || isDischarge(out->kind[k]) || (out->kind[k] == CycStep::Other && out->i[k] != 0))
                return fail(error, QStringLiteral("%1: no capacity in Ah or mAh, row %2. Export capacity or active mass.").arg(file).arg(rowOf[k]));
            q = 0;
        }
        if (noSign && out->kind[k] == CycStep::Other && out->i[k] != 0)
            return fail(error, QStringLiteral("%1: unknown step type, row %2. Export as .ndax.").arg(file).arg(rowOf[k]));
        const double e = useSpec && std::isfinite(specE[k]) ? specE[k] * mass * 1e-3 : std::isfinite(eWh[k]) ? eWh[k] : 0;
        const bool chg = isCharge(out->kind[k]) || (!isDischarge(out->kind[k]) && out->i[k] > 0);
        const bool dis = isDischarge(out->kind[k]) || (!isCharge(out->kind[k]) && out->i[k] < 0);
        out->qCharge << (chg ? q : 0);
        out->qDischarge << (dis ? q : 0);
        noEnergy += (chg || dis) && !(useSpec && std::isfinite(specE[k])) && !std::isfinite(eWh[k]);
        out->eCharge << (chg ? e : 0);
        out->eDischarge << (dis ? e : 0);
        if (dis) out->i[k] = -std::abs(out->i[k]);   // some exports write the size only
        unknown += out->kind[k] == CycStep::Other;
    }
    // the current of a constant-current step from its own charge and time where the column is too coarse
    int made = 0;
    for (int a = 0, b; a < n; a = b) {
        b = a;
        while (b < n && out->stepCount[b] == out->stepCount[a]) ++b;
        const CycStep kd = out->kind[a];
        if (kd != CycStep::CcCharge && kd != CycStep::CcDischarge) continue;
        const double dt = out->stepT[b - 1] - out->stepT[a];
        const double q = std::abs(out->qCharge[b - 1] + out->qDischarge[b - 1] - out->qCharge[a] - out->qDischarge[a]);
        const double mean = dt > 0 ? q * 3600 / dt : 0;
        const double fine = useSpec ? 0.01 * mass * 1e-3 : 1e-4;   // Ah, the capacity column's own step
        if (!(mean > 0) || !std::isfinite(minI) || minI < 0.02 * mean || q < 50 * fine || dt < 60) continue;
        if (std::abs(std::abs(out->i[b - 1]) - mean) > minI) continue;   // not the same current: leave it
        for (int k = a; k < b; ++k) out->i[k] = kd == CycStep::CcCharge ? mean : -mean;
        ++made;
    }
    if (made)
        out->assumptions << QStringLiteral("The file's current is rounded to %1 mA: in %2 constant-current steps it is made from the step's charge and time.")
                                .arg(minI * 1e3, 0, 'g', 2).arg(made);
    if (skipped) out->assumptions << QStringLiteral("%1 incomplete rows left out.").arg(skipped);
    if (noEnergy) out->assumptions << QStringLiteral("%1 records without energy. Counted as 0.").arg(noEnergy);
    if (noCycle) out->assumptions << QStringLiteral("No cycle numbers. All records in cycle 1.");
    if (noDate) out->assumptions << QStringLiteral("%1 dates not read. Use 2026-01-31 13:44:47.").arg(noDate);
    if (cols[Spec].k >= 0 && std::isnan(cols[Spec].factor)) out->assumptions << QStringLiteral("Column \"%1\" not used: unknown unit.").arg(QString::fromUtf8(cols[Spec].title));
    if (unknown) out->assumptions << QStringLiteral("%1 records with unknown step type. Sorted by the sign of the current.").arg(unknown);
    if (std::all_of(out->atMs.cbegin(), out->atMs.cend(), [](qint64 x) { return x == 0; })) out->atMs.clear();
    // the record's own clock first: the unit sheet's start can stand in another time zone
    out->started = !out->atMs.isEmpty() && out->atMs[0] ? QDateTime::fromMSecsSinceEpoch(out->atMs[0]) : dateOf(about.value("start time"));
    // in summer the export shifts its clocks by whole hours, each sheet differently
    const QDateTime stated = dateOf(about.value("start time"));
    const qint64 off = stated.isValid() && out->started.isValid() ? std::abs(out->started.secsTo(stated)) : 0;
    if (const qint64 h = (off + 60) / 3600; h > 0 && h < 24 && std::abs(off - h * 3600) <= 60)
        out->assumptions << QStringLiteral("Two start times, %1 h apart. Record times used.").arg(h);
    return true;
}

}  // namespace echem
