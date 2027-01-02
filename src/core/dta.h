// Gamry data files (.DTA): read the settings and the data tables.
//
// A .DTA file is tab-separated text (Windows-1252, UTF-8 or UTF-16; CRLF or LF):
//
//     EXPLAIN                                 (first line; some files start with the experiment name instead)
//     TAG     EISPOT                          the experiment
//     VDC     POTEN   1.3E+000  F  DC &Voltage (V)          name, type, value(s), label
//     NOTES   NOTES   2         &Notes...     then 2 lines, each starting with a tab
//     ZCURVE  TABLE   [rows]                  a data table: column names, units, then rows
//             Pt  Time  Freq  Zreal ...       (every table line starts with a tab)
//             #   s     Hz    ohm   ...
//             0   1     10000 224.6 ...
//
// Several tables may follow one another (CV: CURVE1, CURVE2, ... one per cycle; EIS: OCVCURVE then ZCURVE).
// Values are read as numbers where they are numbers; anything else (the overload flags "....a......") stays text.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <stdexcept>

namespace echem {

// A number or a text. Whole numbers below 1e15 count (and print) as integers.
struct Value {
    bool isNum = false;
    double num = 0;
    QString text;

    Value() = default;
    Value(double v) : isNum(true), num(v) {}               // NOLINT (implicit on purpose)
    Value(const QString &t) : text(t) {}                   // NOLINT
    Value(const char *t) : text(QString::fromUtf8(t)) {}   // NOLINT

    bool isWhole() const;          // a number that prints as an integer
    bool isFraction() const { return isNum && !isWhole(); }
    bool isEmptyText() const { return !isNum && text.isEmpty(); }
    QString toString() const;      // as Python's str(): 5, 0.5, 7.80498e-09, nan, inf
    bool operator==(const Value &o) const;
};

using Row = QVector<Value>;

struct Setting {
    QString name;     // e.g. VDC
    QString kind;     // e.g. POTEN, QUANT, LABEL, TOGGLE, TWOPARAM
    Row values;       // the fields between the type and the label
    QString label;    // e.g. "DC Voltage (V)" (Gamry's "&" accelerator removed)
    QString text() const;
};

struct Table {
    QString name;          // e.g. ZCURVE, CURVE3
    QStringList columns;   // e.g. Pt, Time, Freq, ...
    QStringList units;     // e.g. #, s, Hz, ... (may be shorter or empty)
    QVector<Row> rows;
    QStringList header() const;   // "Freq (Hz)"; "#" and empty units left out
};

struct NamedTable {
    QString name;
    Table table;
};

struct DtaFile {
    QString path;
    QString experiment;          // the TAG, e.g. EISPOT, CV
    QVector<Setting> settings;   // in file order
    QString notes;
    QVector<Table> tables;       // in file order
    bool aborted = false;
    bool cutShort = false;       // the file ends in the middle of a line (copied or saved incompletely): that line left out

    const Setting *setting(const QString &name) const;
    QString title() const;
    QString date() const;
    QString time() const;
    // Tables as they are best exported: consecutive tables CURVE1, CURVE2, ... (one per cycle) with the same columns
    // and units become one table "CURVE" with a first column "Cycle"; others stay as they are.
    QVector<NamedTable> tableGroups() const;
    qsizetype points() const;
};

class DtaError : public std::runtime_error {
public:
    explicit DtaError(const QString &msg) : std::runtime_error(msg.toStdString()) {}
    QString message() const { return QString::fromStdString(what()); }
};

QString decode(const QByteArray &data);
Value number(const QString &s);             // a number where it is one (decimal comma too), else the text
DtaFile parse(const QString &text, const QString &path = QString());
DtaFile read(const QString &path);          // throws DtaError
bool isDta(const QString &path);   // by suffix (.DTA) or content (EXPLAIN, TAG)

}  // namespace echem
