// Write a read data file as an Excel workbook (.xlsx) or as CSV files.
//
// Excel: one workbook per data file: a sheet "Settings" (experiment, title, date, notes, every setting) and one sheet
// per data table (EIS: OCVCURVE, ZCURVE; CV: CURVE with a Cycle column), column titles with units, numbers as
// numbers. A table longer than Excel's 1 048 576 rows continues on further sheets.
//
// CSV: one file per table (<name>_<TABLE>.csv) and <name>_settings.csv, UTF-8 with a byte-order mark (so that Excel
// shows units such as ° correctly). Two styles: Standard (comma between values, decimal point; the default) and
// ExcelComma (semicolon between values, decimal comma: what Excel set to Swedish opens directly).
//
// Files are written under a temporary name and renamed when complete, so a failed write leaves no half file.
#pragma once

#include "core/dta.h"

#include <QSet>

namespace echem {

constexpr qsizetype kMaxRows = 1048576;   // Excel's rows per sheet
constexpr qsizetype kMaxText = 32767;     // Excel's characters per cell

enum class CsvStyle { Standard, ExcelComma };

struct Described { Value value; QString label; };
Described describe(const Setting &s);   // potentials say vs. Eoc or vs. Eref, switches on/off
QVector<Row> settingsRows(const DtaFile &d);

struct FileTable { QString name; Table table; };
QVector<FileTable> tableFiles(const DtaFile &d);   // names unique (case-insensitively), never "settings"
QStringList tableFileNames(const DtaFile &d);
QStringList csvPaths(const QStringList &tableNames, const QString &dir, const QString &base);
QString xlsxPath(const QString &dir, const QString &base);

// Writes <base>_<TABLE>.csv per table and <base>_settings.csv, except the paths in skip; returns the paths written.
// Throws WriteError.
QStringList writeCsv(const DtaFile &d, const QString &dir, const QString &base, CsvStyle style,
                     const QSet<QString> &skip = {});
QString writeXlsx(const DtaFile &d, const QString &path);   // throws WriteError

class WriteError : public std::runtime_error {
public:
    explicit WriteError(const QString &msg) : std::runtime_error(msg.toStdString()) {}
    QString message() const { return QString::fromStdString(what()); }
};

// (for the tests)
QString sheetName(const QString &name, QSet<QString> &used);
QString xmlText(const QString &text);
QString csvLine(const Row &r, CsvStyle style);

}  // namespace echem
