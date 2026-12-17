// Convert Gamry data files to Excel and/or CSV, one by one or a whole folder.
#pragma once

#include "core/export.h"

#include <QHash>

namespace echem {

struct Result {
    QString source;
    QStringList written;
    QStringList skipped;   // existing files left alone
    QString error;
    QString experiment;
    qsizetype points = 0;
};

struct Target { QString folder, base; };

// Files as given; folders: every Gamry file in them (.DTA, or a renamed one found by its content) and their subfolders (sorted). Each file once.
QStringList expand(const QStringList &paths);
// Where each file's results go. Into one folder, files of the same name (from different folders) get their folder's
// name in front (day1/EIS, day2/EIS -> EIS, day2_EIS), and a number if that is not enough.
QHash<QString, Target> plan(const QStringList &files, const QString &outDir = QString());

struct Options {
    bool xlsx = true;
    bool csv = false;
    CsvStyle style = CsvStyle::Standard;
    bool overwrite = false;
};

Result convertFile(const QString &path, const QString &folder, const QString &base, const Options &o);
Result convertFile(const QString &path, const QString &outDir = QString(), const Options &o = {});

}  // namespace echem
