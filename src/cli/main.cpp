// dtaconvert: DTA Converter on the command line.
#include "core/convert.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <cstdio>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace echem;

static const char *kUsage =
    "dtaconvert convert [--xlsx] [--csv] [--csv-semicolon] [--out FOLDER] [--overwrite] [--] FILE|FOLDER ...\n"
    "                   Gamry .DTA files to Excel (the default) and/or CSV\n"
    "                   (--csv: commas and decimal points; --csv-semicolon: semicolons and decimal commas)\n"
    "dtaconvert info FILE   what is in a data file\n";

static void out(const QString &s) { std::fputs((s + '\n').toUtf8().constData(), stdout); }
static void err(const QString &s) { std::fputs((s + '\n').toUtf8().constData(), stderr); }

static int usage(const QString &msg = QString()) {
    if (!msg.isEmpty()) err(QStringLiteral("dtaconvert: ") + msg);
    std::fputs(kUsage, stderr);
    return 2;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
#ifdef Q_OS_WIN
    SetConsoleOutputCP(CP_UTF8);   // ° and å, ä, ö in names and units
#endif
    QStringList a = app.arguments().mid(1);
    if (a.isEmpty()) return usage();
    if (a[0] == QLatin1String("-h") || a[0] == QLatin1String("--help")) {
        std::fputs(kUsage, stdout);
        return 0;
    }
    if (a[0] == QLatin1String("-V") || a[0] == QLatin1String("--version")) {
        out(QStringLiteral("DTA Converter " LIBREECHEM_VERSION));
        return 0;
    }
    if (a[0] == QLatin1String("info")) {
        if (a.size() != 2) return usage(QStringLiteral("info takes one file"));
        DtaFile d;
        try {
            d = read(a[1]);
        } catch (const DtaError &e) {
            err(QStringLiteral("%1: %2").arg(a[1], e.message()));
            return 1;
        }
        out(QStringLiteral("%1: %2  %3 %4%5").arg(d.experiment, d.title(), d.date(), d.time(),
                                                  d.aborted ? QStringLiteral("  (aborted)") : QString()));
        for (const Setting &s : d.settings)
            out(QStringLiteral("  %1 %2 %3").arg(s.name, -22).arg(s.text(), -30).arg(s.label));
        for (const NamedTable &t : d.tableGroups())
            out(QStringLiteral("  table %1: %2 rows: %3").arg(t.name).arg(t.table.rows.size()).arg(t.table.header().join(", ")));
        return 0;
    }
    if (a[0] != QLatin1String("convert")) return usage(QStringLiteral("unknown command: ") + a[0]);
    Options o;
    o.xlsx = false;
    QString outDir;
    QStringList files;
    bool options = true;
    for (qsizetype i = 1; i < a.size(); ++i) {
        const QString &x = a[i];
        if (!options || !x.startsWith('-')) {
            files << x;
        } else if (x == QLatin1String("--")) {   // the rest are files, even "-0.5V.DTA"
            options = false;
        } else if (x == QLatin1String("--out")) {
            if (i + 1 >= a.size()) return usage(QStringLiteral("--out needs a folder"));
            outDir = a[++i];
        } else if (x == QLatin1String("--csv")) {
            o.csv = true;
            o.style = CsvStyle::Standard;
        } else if (x == QLatin1String("--csv-semicolon")) {
            o.csv = true;
            o.style = CsvStyle::ExcelComma;
        } else if (x == QLatin1String("--xlsx")) {
            o.xlsx = true;
        } else if (x == QLatin1String("--overwrite")) {
            o.overwrite = true;
        } else {
            return usage(QStringLiteral("unknown option ") + x);
        }
    }
    if (files.isEmpty()) return usage(QStringLiteral("no files given"));
    if (!o.csv) o.xlsx = true;
    int bad = 0;
    const QStringList found = expand(files);
    if (found.isEmpty()) {
        err(QStringLiteral("dtaconvert: no Gamry data files (.DTA) there"));
        return 1;
    }
    const auto where = plan(found, outDir);
    for (const QString &f : found) {
        const Target t = where.value(f);
        const Result r = convertFile(f, t.folder, t.base, o);
        if (!r.error.isEmpty()) {
            ++bad;
            err(QStringLiteral("%1: %2").arg(f, r.error));
            continue;
        }
        for (const QString &p : r.written) out(p);
        for (const QString &p : r.skipped) err(p + QStringLiteral(": exists (--overwrite to replace)"));
    }
    return bad ? 1 : 0;
}
