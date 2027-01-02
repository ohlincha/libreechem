#include "core/export.h"
#include "core/zipwriter.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

#ifndef LIBREECHEM_VERSION
#define LIBREECHEM_VERSION "0"
#endif

namespace echem {

static bool flag(const Value &v) { return v.toString().trimmed().toUpper() == QLatin1String("T"); }

Described describe(const Setting &s) {
    const Row &v = s.values;
    if (s.kind == QLatin1String("POTEN") && v.size() >= 2)   // value, T = vs. open circuit / F = vs. reference
        return {v[0], QStringLiteral("%1, vs. %2").arg(s.label, flag(v[1]) ? QStringLiteral("Eoc") : QStringLiteral("Eref"))};
    if (s.kind == QLatin1String("TOGGLE") && !v.isEmpty())
        return {Value(flag(v[0]) ? QStringLiteral("on") : QStringLiteral("off")), s.label};
    if (s.kind == QLatin1String("TWOPARAM") && v.size() >= 6) {   // on/off, value 1, value 2, label, label 1, label 2
        if (!flag(v[0])) return {Value(QStringLiteral("off")), s.label};
        return {Value(QStringLiteral("%1 = %2; %3 = %4")
                          .arg(v[4].toString().remove('&'), v[1].toString(), v[5].toString().remove('&'), v[2].toString())),
                s.label};
    }
    if (s.kind == QLatin1String("VARIABLEANDUNITS") && v.size() >= 4)   // value, unit, as entered, unit as entered
        return {Value(QStringLiteral("%1 %2 (%3 %4)").arg(v[0].toString(), v[1].toString(), v[2].toString(), v[3].toString())),
                s.label};
    if (s.kind == QLatin1String("MULTIPARAM") && v.size() >= 5) {   // choice, value, label, the choice in words, unit
        if (v[3].toString().trimmed().toLower() == QLatin1String("none")) return {Value(QStringLiteral("none")), s.label};
        return {Value(QStringLiteral("%1: %2 %3").arg(v[3].toString(), v[1].toString(), v[4].toString()).trimmed()), s.label};
    }
    if (v.size() == 1) return {v[0], s.label};
    QStringList parts;
    for (const Value &x : v) parts << x.toString();
    return {Value(parts.join(' ')), s.label};
}

QVector<Row> settingsRows(const DtaFile &d) {
    QVector<Row> rows{{"Experiment", d.experiment, ""}, {"Title", d.title(), ""}, {"Date", d.date(), ""},
                      {"Time", d.time(), ""}};
    if (!d.notes.isEmpty()) rows.append({"Notes", d.notes, ""});
    if (d.aborted) rows.append({"Aborted", "yes", "the experiment was stopped before the end"});
    if (d.cutShort) rows.append({"Cut short", "yes", "the file ends in the middle of a line, which was left out"});
    rows.append({"File", QFileInfo(d.path).fileName(), ""});
    rows.append(Row());
    rows.append({"Setting", "Value", "Description"});
    bool mainNotes = true;
    for (const Setting &s : d.settings) {
        if (s.name == QLatin1String("TITLE") || s.name == QLatin1String("DATE") || s.name == QLatin1String("TIME")) continue;
        if (s.kind == QLatin1String("NOTES") && mainNotes && !s.values.isEmpty() && s.values[0] == Value(d.notes)) {
            mainNotes = false;   // (shown above)
            continue;
        }
        const Described x = describe(s);
        rows.append({Value(s.name), x.value, Value(x.label)});
    }
    return rows;
}

// ------------------------------------------------------------------ names

static QString safe(const QString &name) {
    QString out;
    bool run = false;
    for (QChar c : name) {
        if (c.isLetterOrNumber() || c == '_' || c == '.' || c == '-') {
            out += c;
            run = false;
        } else if (!run) {
            out += '_';
            run = true;
        }
    }
    qsizetype a = 0, b = out.size();
    while (a < b && out[a] == '_') ++a;
    while (b > a && out[b - 1] == '_') --b;
    out = out.mid(a, b - a);
    return out.isEmpty() ? QStringLiteral("table") : out;
}

QVector<FileTable> tableFiles(const DtaFile &d) {
    QSet<QString> used{QStringLiteral("settings")};
    QVector<FileTable> out;
    for (const NamedTable &g : d.tableGroups()) {
        const QString base = safe(g.name);
        QString s = base;
        for (int k = 2; used.contains(s.toLower()); ++k) s = QStringLiteral("%1_%2").arg(base).arg(k);
        used.insert(s.toLower());
        out.append({s, g.table});
    }
    return out;
}

QStringList tableFileNames(const DtaFile &d) {
    QStringList out;
    for (const FileTable &t : tableFiles(d)) out << t.name;
    return out;
}

QStringList csvPaths(const QStringList &tableNames, const QString &dir, const QString &base) {
    QStringList out;
    for (const QString &n : tableNames) out << QDir(dir).filePath(QStringLiteral("%1_%2.csv").arg(base, n));
    out << QDir(dir).filePath(base + QStringLiteral("_settings.csv"));
    return out;
}

QString xlsxPath(const QString &dir, const QString &base) { return QDir(dir).filePath(base + QStringLiteral(".xlsx")); }

// ------------------------------------------------------------------ CSV

static QString csvValue(const Value &v, CsvStyle style) {
    QString t = v.toString();
    if (style == CsvStyle::ExcelComma && v.isFraction()) t.replace('.', ',');
    return t;
}

QString csvLine(const Row &r, CsvStyle style) {
    const QChar delim = style == CsvStyle::ExcelComma ? QChar(';') : QChar(',');
    if (r.size() == 1 && r[0].isEmptyText()) return QStringLiteral("\"\"\r\n");
    QStringList cells;
    for (const Value &v : r) {
        QString t = csvValue(v, style);
        if (t.contains(delim) || t.contains('"') || t.contains('\r') || t.contains('\n'))
            t = '"' + QString(t).replace(QStringLiteral("\""), QStringLiteral("\"\"")) + '"';
        cells << t;
    }
    return cells.join(delim) + QStringLiteral("\r\n");
}

static void saveCsv(const QString &path, const QVector<Row> &rows, CsvStyle style) {
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) throw WriteError(f.errorString());
    QByteArray buf("\xef\xbb\xbf");
    auto flush = [&f, &buf] {
        if (f.write(buf) != buf.size()) {   // nothing half-written replaces a file
            const QString e = f.errorString();
            f.cancelWriting();
            throw WriteError(e);
        }
        buf.clear();
    };
    for (const Row &r : rows) {
        buf += csvLine(r, style).toUtf8();
        if (buf.size() > (1 << 20)) flush();
    }
    flush();
    if (!f.commit()) throw WriteError(f.errorString());
}

QStringList writeCsv(const DtaFile &d, const QString &dir, const QString &base, CsvStyle style,
                     const QSet<QString> &skip) {
    const QVector<FileTable> tables = tableFiles(d);
    QStringList names;
    for (const FileTable &t : tables) names << t.name;
    const QStringList paths = csvPaths(names, dir, base);
    QStringList written;
    for (qsizetype i = 0; i < tables.size(); ++i) {
        if (skip.contains(paths[i])) continue;
        QVector<Row> rows;
        rows.reserve(tables[i].table.rows.size() + 1);
        Row head;
        for (const QString &h : tables[i].table.header()) head << Value(h);
        rows << head << tables[i].table.rows;
        saveCsv(paths[i], rows, style);
        written << paths[i];
    }
    if (!skip.contains(paths.last())) {
        saveCsv(paths.last(), settingsRows(d), style);
        written << paths.last();
    }
    return written;
}

// ------------------------------------------------------------------ Excel

QString sheetName(const QString &name, QSet<QString> &used) {
    static const QRegularExpression bad(QStringLiteral("[\\[\\]:*?/\\\\\\x00-\\x1f\\x{fffe}\\x{ffff}]"));
    QString s = QString(name).replace(bad, QStringLiteral("_"));
    s = s.left(s.size() > 31 && s[30].isHighSurrogate() ? 30 : 31);   // (31 characters, no half character)
    qsizetype a = 0, b = s.size();
    while (a < b && s[a] == '\'') ++a;
    while (b > a && s[b - 1] == '\'') --b;
    s = s.mid(a, b - a);
    if (s.isEmpty()) s = QStringLiteral("Data");
    if (s.toLower() == QLatin1String("history")) s += '_';   // reserved by Excel
    const QString base = s;
    for (int k = 2; used.contains(s.toLower()); ++k) {
        const QString suffix = QStringLiteral(" (%1)").arg(k);
        s = base.left(31 - suffix.size()) + suffix;
    }
    used.insert(s.toLower());
    return s;
}

static QString escapeXml(const QString &t, bool quotes = false) {
    QString out;
    out.reserve(t.size() + 8);
    for (QChar c : t) {
        if (c == '&') out += QStringLiteral("&amp;");
        else if (c == '<') out += QStringLiteral("&lt;");
        else if (c == '>') out += QStringLiteral("&gt;");
        else if (quotes && c == '"') out += QStringLiteral("&quot;");
        else out += c;
    }
    return out;
}

// Cell text for OOXML: literal _xHHHH_ protected, characters XML cannot hold written as _xHHHH_.
QString xmlText(const QString &text) {
    static const QRegularExpression literal(QStringLiteral("_(x[0-9A-Fa-f]{4}_)"));
    QString t = QString(text).replace(literal, QStringLiteral("_x005F_\\1"));
    QString out;
    out.reserve(t.size());
    for (QChar c : t) {
        const ushort u = c.unicode();
        if ((u < 0x20 && u != 0x09 && u != 0x0A && u != 0x0D) || u == 0xFFFE || u == 0xFFFF)
            out += QStringLiteral("_x%1_").arg(QString::number(u, 16).rightJustified(4, '0').toUpper());
        else
            out += c;
    }
    return escapeXml(out);
}

static QString col(qsizetype i) {
    QString s;
    ++i;
    while (i) {
        const qsizetype r = (i - 1) % 26;
        i = (i - 1) / 26;
        s.prepend(QChar(char16_t('A' + r)));
    }
    return s;
}

static void cell(QString &out, const QString &ref, const Value &v, bool bold) {
    const QString style = bold ? QStringLiteral(" s=\"1\"") : QString();
    if (v.isNum) {
        if (!std::isfinite(v.num)) {   // NaN, inf: as text
            out += QStringLiteral("<c r=\"%1\" t=\"inlineStr\"%2><is><t>%3</t></is></c>").arg(ref, style, v.toString());
            return;
        }
        out += QStringLiteral("<c r=\"%1\"%2><v>%3</v></c>").arg(ref, style, v.toString());
        return;
    }
    QString text = v.text;
    if (text.isEmpty()) return;
    if (text.size() > kMaxText) {
        qsizetype n = kMaxText - 20;
        if (text[n - 1].isHighSurrogate()) --n;   // no half character
        text = text.left(n) + QStringLiteral(" … (cut: too long)");
    }
    const bool keep = text != text.trimmed() || text.contains('\n');
    out += QStringLiteral("<c r=\"%1\" t=\"inlineStr\"%2><is><t%3>%4</t></is></c>")
               .arg(ref, style, keep ? QStringLiteral(" xml:space=\"preserve\"") : QString(), xmlText(text));
}

struct Sheet {
    QString name;
    Row header;
    const QVector<Row> *rows;   // the rows [from, to) of this, after the header (if any)
    qsizetype from, to;
    bool headerBold;
};

static QByteArray sheetXml(const Sheet &sh) {
    auto rowAt = [&sh](qsizetype i) -> const Row & {   // i counts the header as row 0 when there is one
        if (!sh.header.isEmpty()) return i == 0 ? sh.header : (*sh.rows)[sh.from + i - 1];
        return (*sh.rows)[sh.from + i];
    };
    const qsizetype count = (sh.header.isEmpty() ? 0 : 1) + (sh.to - sh.from);
    QByteArray out("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                   "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">");
    if (sh.headerBold && count)   // keep the column titles in view
        out += "<sheetViews><sheetView workbookViewId=\"0\"><pane ySplit=\"1\" topLeftCell=\"A2\" activePane=\"bottomLeft\" "
               "state=\"frozen\"/></sheetView></sheetViews>";
    QVector<int> widths;
    for (qsizetype i = 0; i < std::min<qsizetype>(count, 200); ++i) {
        const Row &r = rowAt(i);
        for (qsizetype j = 0; j < r.size(); ++j) {
            if (widths.size() <= j) widths.resize(j + 1, -1);
            const int w = r[j].isFraction() || (r[j].isNum && !std::isfinite(r[j].num))
                              ? 12 : int(std::min<qsizetype>(60, r[j].toString().size()));
            widths[j] = std::max(widths[j], w);
        }
    }
    if (!widths.isEmpty()) {
        QString c = QStringLiteral("<cols>");
        for (qsizetype j = 0; j < widths.size(); ++j)
            c += QStringLiteral("<col min=\"%1\" max=\"%1\" width=\"%2\" customWidth=\"1\"/>").arg(j + 1).arg(std::max(8, widths[j] + 2));
        out += (c + QStringLiteral("</cols>")).toUtf8();
    }
    out += "<sheetData>";
    QString buf;
    for (qsizetype i = 0; i < count; ++i) {
        const Row &r = rowAt(i);
        const bool boldRow = (sh.headerBold && i == 0) ||
                             (!sh.headerBold && !r.isEmpty() && r[0] == Value(QStringLiteral("Setting")));
        buf += QStringLiteral("<row r=\"%1\">").arg(i + 1);
        for (qsizetype j = 0; j < r.size(); ++j)
            cell(buf, col(j) + QString::number(i + 1), r[j],
                 boldRow || (!sh.headerBold && j == 0 && !r[j].isEmptyText()));
        buf += QStringLiteral("</row>");
        if (buf.size() > (1 << 20)) {
            out += buf.toUtf8();
            buf.clear();
        }
    }
    out += buf.toUtf8();
    out += "</sheetData></worksheet>";
    return out;
}

QString writeXlsx(const DtaFile &d, const QString &path) {
    const QVector<Row> settings = settingsRows(d);
    const QVector<NamedTable> groups = d.tableGroups();
    QVector<Sheet> sheets{{QStringLiteral("Settings"), {}, &settings, 0, settings.size(), false}};
    QSet<QString> used{QStringLiteral("settings")};
    for (const NamedTable &g : groups) {
        Row head;
        for (const QString &h : g.table.header()) head << Value(h);
        const qsizetype per = kMaxRows - 1, n = g.table.rows.size();
        for (qsizetype k = 0; k == 0 || k < n; k += per)
            sheets.append({sheetName(g.name, used), head, &g.table.rows, k, std::min(n, k + per), true});
    }
    const qsizetype n = sheets.size();
    QString ct = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
        "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
        "<Override PartName=\"/docProps/app.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.extended-properties+xml\"/>");
    for (qsizetype i = 0; i < n; ++i)
        ct += QStringLiteral("<Override PartName=\"/xl/worksheets/sheet%1.xml\" "
                             "ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>").arg(i + 1);
    ct += QStringLiteral("</Types>");
    const QString rels = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties\" Target=\"docProps/app.xml\"/>"
        "</Relationships>");
    const QString app = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\">"
        "<Application>DTA Converter %1</Application></Properties>").arg(QStringLiteral(LIBREECHEM_VERSION));
    QString wb = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<bookViews><workbookView/></bookViews><sheets>");
    for (qsizetype i = 0; i < n; ++i)
        wb += QStringLiteral("<sheet name=\"%1\" sheetId=\"%2\" r:id=\"rId%2\"/>").arg(escapeXml(sheets[i].name, true)).arg(i + 1);
    wb += QStringLiteral("</sheets></workbook>");
    QString wbrels = QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                                    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">");
    for (qsizetype i = 0; i < n; ++i)
        wbrels += QStringLiteral("<Relationship Id=\"rId%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" "
                                 "Target=\"worksheets/sheet%1.xml\"/>").arg(i + 1);
    wbrels += QStringLiteral("<Relationship Id=\"rId%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" "
                             "Target=\"styles.xml\"/></Relationships>").arg(n + 1);
    const QString styles = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
        "<fonts count=\"2\"><font><sz val=\"11\"/><name val=\"Calibri\"/></font>"
        "<font><b/><sz val=\"11\"/><name val=\"Calibri\"/></font></fonts>"
        "<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
        "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
        "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
        "<cellXfs count=\"2\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
        "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\"/></cellXfs>"
        "<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles>"
        "</styleSheet>");

    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) throw WriteError(f.errorString());
    ZipWriter z(&f);
    bool ok = z.add(QStringLiteral("[Content_Types].xml"), ct.toUtf8()) && z.add(QStringLiteral("_rels/.rels"), rels.toUtf8()) &&
              z.add(QStringLiteral("docProps/app.xml"), app.toUtf8()) && z.add(QStringLiteral("xl/workbook.xml"), wb.toUtf8()) &&
              z.add(QStringLiteral("xl/_rels/workbook.xml.rels"), wbrels.toUtf8()) &&
              z.add(QStringLiteral("xl/styles.xml"), styles.toUtf8());
    for (qsizetype i = 0; ok && i < n; ++i)
        ok = z.add(QStringLiteral("xl/worksheets/sheet%1.xml").arg(i + 1), sheetXml(sheets[i]));
    ok = ok && z.finish();
    if (!ok) {
        f.cancelWriting();
        throw WriteError(z.error());
    }
    if (!f.commit()) throw WriteError(f.errorString());
    return path;
}

}  // namespace echem
