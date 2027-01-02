#include "core/dta.h"

#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QRegularExpression>
#include <QStringDecoder>
#include <algorithm>
#include <cmath>

namespace echem {

bool Value::isWhole() const {
    return isNum && std::isfinite(num) && num == std::floor(num) && std::fabs(num) < 1e15;
}

QString Value::toString() const {
    if (!isNum) return text;
    if (std::isnan(num)) return QStringLiteral("nan");
    if (std::isinf(num)) return num > 0 ? QStringLiteral("inf") : QStringLiteral("-inf");
    if (isWhole()) return QString::number(static_cast<qlonglong>(num));
    // the shortest digits that read back the same, laid out as Python's repr: plain from 1e-4 to 1e16, else 1.5e-05
    const QString e = QString::number(num, 'e', QLocale::FloatingPointShortest);   // e.g. -2.5e-04
    const qsizetype k = e.indexOf('e');
    const bool neg = e.startsWith('-');
    const QString digits = e.mid(neg ? 1 : 0, k - (neg ? 1 : 0)).remove('.');
    const int exp = e.mid(k + 1).toInt();
    QString out;
    if (exp >= -4 && exp < 16) {
        if (exp < 0) {
            out = QStringLiteral("0.") + QString(-exp - 1, '0') + digits;
        } else if (digits.size() > exp + 1) {
            out = digits.left(exp + 1) + '.' + digits.mid(exp + 1);
        } else {
            out = digits + QString(exp + 1 - digits.size(), '0') + QStringLiteral(".0");
        }
    } else {
        out = digits.left(1) + (digits.size() > 1 ? '.' + digits.mid(1) : QString()) + 'e' + (exp < 0 ? '-' : '+') +
              QString::number(std::abs(exp)).rightJustified(2, '0');
    }
    return neg ? '-' + out : out;
}

bool Value::operator==(const Value &o) const {
    if (isNum != o.isNum) return false;
    return isNum ? (num == o.num || (std::isnan(num) && std::isnan(o.num))) : text == o.text;
}

QString Setting::text() const {
    QStringList parts;
    for (const Value &v : values) parts << v.toString();
    return parts.join(' ');
}

QStringList Table::header() const {
    QStringList out;
    for (qsizetype i = 0; i < columns.size(); ++i) {
        const QString u = i < units.size() ? units[i] : QString();
        out << (!u.isEmpty() && u != QLatin1String("#") ? QStringLiteral("%1 (%2)").arg(columns[i], u) : columns[i]);
    }
    return out;
}

const Setting *DtaFile::setting(const QString &name) const {
    for (const Setting &s : settings)
        if (s.name == name) return &s;
    return nullptr;
}

QString DtaFile::title() const { const Setting *s = setting("TITLE"); return s ? s->text() : QString(); }
QString DtaFile::date() const { const Setting *s = setting("DATE"); return s ? s->text() : QString(); }
QString DtaFile::time() const { const Setting *s = setting("TIME"); return s ? s->text() : QString(); }

// "CURVE12" -> ("CURVE", 12): a name ending in digits after at least one other character
static bool numbered(const QString &name, QString *base, qlonglong *n) {
    qsizetype k = name.size();
    while (k > 0 && name[k - 1].isDigit()) --k;
    if (k == 0 || k == name.size()) return false;
    bool ok = false;
    const qlonglong v = name.mid(k).toLongLong(&ok);
    if (!ok) return false;
    *base = name.left(k);
    *n = v;
    return true;
}

QVector<NamedTable> DtaFile::tableGroups() const {
    struct Group { bool numbered; QString base; QVector<qlonglong> nums; QVector<const Table *> tables; };
    QVector<Group> groups;
    for (const Table &t : tables) {
        QString base;
        qlonglong n = 0;
        const bool m = numbered(t.name, &base, &n);
        if (m && !groups.isEmpty() && groups.last().numbered && groups.last().base == base &&
            groups.last().tables.first()->columns == t.columns && groups.last().tables.first()->units == t.units) {
            groups.last().nums << n;
            groups.last().tables << &t;
        } else if (m) {
            groups.append({true, base, {n}, {&t}});
        } else {
            groups.append({false, QString(), {}, {&t}});
        }
    }
    QVector<NamedTable> out;
    for (const Group &g : groups) {
        if (!g.numbered || g.tables.size() == 1) {
            out.append({g.tables.first()->name, *g.tables.first()});
            continue;
        }
        const Table *first = g.tables.first();
        Table joined;
        joined.name = g.base;
        joined.columns = QStringList{QStringLiteral("Cycle")} + first->columns;
        joined.units = QStringList{QStringLiteral("#")} + first->units;
        qsizetype total = 0;
        for (const Table *t : g.tables) total += t->rows.size();
        joined.rows.reserve(total);
        for (qsizetype i = 0; i < g.tables.size(); ++i) {
            for (const Row &r : g.tables[i]->rows) {
                Row row;
                row.reserve(r.size() + 1);
                row << Value(static_cast<double>(g.nums[i]));
                row << r;
                joined.rows.append(std::move(row));
            }
        }
        out.append({g.base, std::move(joined)});
    }
    return out;
}

qsizetype DtaFile::points() const {
    qsizetype n = 0;
    for (const Table &t : tables) n += t.rows.size();
    return n;
}

// ------------------------------------------------------------------ decoding

static const char16_t kCp1252[32] = {   // 0x80..0x9F; undefined bytes keep their Latin-1 code point
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D,
    0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A,
    0x0153, 0x009D, 0x017E, 0x0178};

QString decode(const QByteArray &data) {
    if (data.startsWith("\xff\xfe") || data.startsWith("\xfe\xff")) {
        QStringDecoder dec(QStringConverter::Utf16);   // the byte-order mark says which
        return dec.decode(data);
    }
    {   // UTF-16 without a byte-order mark: text as UTF-8 or Latin-1 has no zero bytes; UTF-16 has one in nearly every
        // other byte (the high byte of Latin letters, digits and tabs)
        const qsizetype n = std::min<qsizetype>(data.size() & ~qsizetype(1), 4096);
        qsizetype zeroEven = 0, zeroOdd = 0;
        for (qsizetype k = 0; k < n; k += 2) {
            zeroEven += data[k] == 0;
            zeroOdd += data[k + 1] == 0;
        }
        const qsizetype half = n / 2;
        if (half >= 2 && (zeroEven + zeroOdd) * 5 >= half * 2 && std::min(zeroEven, zeroOdd) * 20 <= half) {
            QStringDecoder dec(zeroOdd > zeroEven ? QStringConverter::Utf16LE : QStringConverter::Utf16BE);
            return dec.decode(data);
        }
    }
    {
        QStringDecoder dec(QStringConverter::Utf8, QStringConverter::Flag::Stateless);
        QString s = dec.decode(data);
        if (!dec.hasError()) {
            if (s.startsWith(QChar(0xFEFF))) s.remove(0, 1);
            return s;
        }
    }
    QString s;
    s.resize(data.size());
    for (qsizetype i = 0; i < data.size(); ++i) {
        const auto b = static_cast<unsigned char>(data[i]);
        s[i] = (b >= 0x80 && b < 0xA0) ? QChar(kCp1252[b - 0x80]) : QChar(b);
    }
    return s;
}

// ------------------------------------------------------------------ parsing

static QString label(const QString &s) { return QString(s).remove('&').trimmed(); }

Value number(const QString &raw) {
    const QString s = raw.trimmed();
    if (s.isEmpty()) return Value(QString());
    static const QLocale c = [] {   // "0,001" is not 1 (a group separator): it is a decimal comma, below
        QLocale l = QLocale::c();
        l.setNumberOptions(QLocale::RejectGroupSeparator);
        return l;
    }();
    bool ok = false;
    const double v = c.toDouble(s, &ok);
    if (ok) return Value(v);
    static const QRegularExpression comma(QStringLiteral("^[+-]?(?:\\d+,\\d*|\\d*,\\d+)(?:[eE][-+]?\\d+)?$"));
    if (comma.match(s).hasMatch()) {   // a decimal comma (a Windows locale)
        const double w = c.toDouble(QString(s).replace(',', '.'), &ok);
        if (ok) return Value(w);
    }
    return Value(s);
}

static bool numericKind(const QString &kind) {
    static const QStringList kinds{"QUANT", "IQUANT", "POTEN", "SELECTOR", "TWOPARAM", "VARIABLEANDUNITS",
                                   "MULTIPARAM", "TOGGLE"};
    return kinds.contains(kind);
}

// name, type, then the type's fields; the label is the last field except where noted. Text types (LABEL, PSTAT,
// ...) keep their text as it is (serial 00000 stays 00000).
static Setting makeSetting(const QString &name, const QString &kind, const QStringList &fields) {
    Setting s{name, kind, {}, {}};
    if (fields.isEmpty()) return s;
    const bool numeric = numericKind(kind);
    auto num = [numeric](const QString &v) { return numeric ? number(v) : Value(v); };
    if (kind == QLatin1String("TWOPARAM")) {   // on/off, value 1, value 2, label, label of value 1, label of value 2
        for (qsizetype j = 0; j < fields.size(); ++j) s.values << (j < 3 ? num(fields[j]) : Value(fields[j]));
        if (fields.size() > 3) s.label = label(fields[3]);
        return s;
    }
    if (kind == QLatin1String("MULTIPARAM")) {   // choice, value, label, the choice in words, unit
        for (qsizetype j = 0; j < fields.size(); ++j) s.values << (j < 2 ? num(fields[j]) : Value(label(fields[j])));
        if (fields.size() > 2) s.label = label(fields[2]);
        return s;
    }
    if (fields.size() == 1) {
        s.values << num(fields[0]);
        return s;
    }
    for (qsizetype j = 0; j + 1 < fields.size(); ++j) s.values << num(fields[j]);
    s.label = label(fields.last());
    return s;
}

static QStringList splitLines(const QString &text) {
    static const QRegularExpression eol(QStringLiteral("\r\n|\r|\n"));
    QStringList lines = text.split(eol);
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();   // (a final line break ends no line)
    return lines;
}

static bool blank(const QString &s) { return s.trimmed().isEmpty(); }

DtaFile parse(const QString &text, const QString &path) {
    QStringList lines = splitLines(text);
    const bool ended = text.endsWith('\n') || text.endsWith('\r');   // the last line is complete
    qsizetype i = 0;
    while (i < lines.size() && blank(lines[i])) ++i;
    if (i == lines.size()) throw DtaError(QStringLiteral("the file is empty"));
    lines = lines.mid(i);
    DtaFile out;
    out.path = path;
    const QStringList first = lines[0].split('\t');
    if (first[0].trimmed() != QLatin1String("EXPLAIN") && first.size() > 1)
        throw DtaError(QStringLiteral("not a Gamry data file"));
    const qsizetype n = lines.size();
    i = 1;
    while (i < n) {
        const QString &line = lines[i];
        if (blank(line)) { ++i; continue; }
        const QStringList parts = line.split('\t');
        if (parts[0].isEmpty()) { ++i; continue; }   // a stray data line outside a table: skip it
        const QString name = parts[0].trimmed();
        const QString kind = parts.size() > 1 ? parts[1].trimmed() : QString();
        if (name == QLatin1String("TAG")) {
            out.experiment = kind;
            ++i;
            continue;
        }
        if (kind == QLatin1String("NOTES")) {
            const Value c = parts.size() > 2 ? number(parts[2]) : Value(0.0);
            qsizetype count = 0;
            if (c.isNum && std::isfinite(c.num) && c.num > 0) count = static_cast<qsizetype>(std::min(c.num, 1e9));
            qsizetype k = i + 1;
            QStringList notes;
            while (k < n && notes.size() < count && lines[k].startsWith('\t')) notes << lines[k++].mid(1);
            const QString t = notes.join('\n').trimmed();
            if (name == QLatin1String("NOTES") || out.notes.isEmpty()) out.notes = t;
            out.settings.append({name, kind, {Value(t)}, parts.size() > 3 ? label(parts[3]) : QStringLiteral("Notes")});
            i = k;
            continue;
        }
        if (kind == QLatin1String("TABLE")) {
            ++i;
            Table t;
            t.name = name;
            if (i < n && lines[i].startsWith('\t')) {
                for (const QString &c : lines[i].split('\t').mid(1)) t.columns << c.trimmed();
                ++i;
            }
            if (i < n && lines[i].startsWith('\t')) {
                // the units line: text only (#, s, Hz, V vs. Ref., °); a data row always holds numbers
                const QStringList cand = lines[i].split('\t').mid(1);
                bool filled = false, nums = false;
                for (const QString &c : cand) {
                    if (blank(c)) continue;
                    filled = true;
                    if (number(c).isNum) nums = true;
                }
                if (filled && !nums) {
                    for (const QString &u : cand) t.units << u.trimmed();
                    ++i;
                }
            }
            while (i < n) {
                if (lines[i].startsWith('\t')) {
                    const QStringList cells = lines[i].split('\t');
                    static const QRegularExpression cutEnd(QStringLiteral("[eE+\\-.]$"));
                    const bool lastWasNumber = !t.rows.isEmpty() && !t.rows.last().isEmpty() && t.rows.last().last().isNum;
                    const QString lastCell = cells.last().trimmed();   // the last column of numbers cut ("-1.23E-")
                    const bool lastCut = lastWasNumber && (lastCell.contains(cutEnd) || !number(lastCell).isNum);
                    if (i == n - 1 && !ended && (cells.size() - 1 < t.columns.size() || lastCut)) {
                        out.cutShort = true;   // the file stops inside this row: its last number may be cut ("-1.2" of -1.23E-004)
                        ++i;
                        break;
                    }
                    Row r;
                    r.reserve(cells.size() - 1);
                    for (qsizetype j = 1; j < cells.size(); ++j) r << number(cells[j]);
                    t.rows.append(std::move(r));
                    ++i;
                } else if (blank(lines[i]) && i + 1 < n && lines[i + 1].startsWith('\t')) {
                    ++i;   // a blank line inside the table
                } else {
                    break;
                }
            }
            out.tables.append(std::move(t));
            continue;
        }
        if (name == QLatin1String("EXPERIMENTABORTED"))
            out.aborted = parts.size() > 2 && parts[2].trimmed().toUpper() == QLatin1String("T");
        QStringList fields;
        for (qsizetype j = 2; j < parts.size(); ++j) fields << parts[j].trimmed();
        out.settings.append(makeSetting(name, kind, fields));
        ++i;
    }
    if (out.experiment.isEmpty() && first[0].trimmed() != QLatin1String("EXPLAIN")) out.experiment = first[0].trimmed();
    return out;
}

DtaFile read(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw DtaError(QStringLiteral("cannot open: %1").arg(f.errorString()));
    const QByteArray data = f.readAll();
    if (f.error() != QFileDevice::NoError) throw DtaError(QStringLiteral("cannot read: %1").arg(f.errorString()));
    return parse(decode(data), path);
}

bool isDta(const QString &path) {
    const QFileInfo fi(path);
    if (fi.suffix().compare(QLatin1String("dta"), Qt::CaseInsensitive) == 0) return true;
    // by content: users rename Gamry files ("NAME.DTA 0.5 mV", "GFA.DTA  1mV"); the file starts with EXPLAIN and
    // names its experiment on a TAG line
    if (!fi.isFile()) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QString head = decode(f.read(4096)).trimmed();
    return head.startsWith(QLatin1String("EXPLAIN")) && (head.contains(QLatin1String("\nTAG\t")) || head.contains(QLatin1String("\rTAG\t")));
}

}  // namespace echem
