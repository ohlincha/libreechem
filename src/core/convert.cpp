#include "core/convert.h"

#include <QDir>
#include <QFileInfo>

namespace echem {

static QString key(const QString &path) {   // file names compare as the system does
    const QString p = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    return p.toLower();
#else
    return p;
#endif
}

// the name the results get: without .DTA; a renamed Gamry file ("NAME.DTA 0.5 mV") keeps its whole name
static QString stemOf(const QFileInfo &fi) {
    return fi.suffix().compare(QLatin1String("dta"), Qt::CaseInsensitive) == 0 ? fi.completeBaseName() : fi.fileName();
}

static void walk(const QString &dir, QStringList &out) {
    QDir d(dir);
    const QStringList files = d.entryList(QDir::Files, QDir::Name);   // (not hidden: no macOS "._" copies, no .git)
    for (const QString &f : files)
        if (!f.startsWith(QLatin1String("._")) && isDta(d.filePath(f))) out << d.filePath(f);
    const QStringList dirs = d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name);
    for (const QString &s : dirs) walk(d.filePath(s), out);
}

QStringList expand(const QStringList &paths) {
    QStringList found;
    for (const QString &p : paths) {
        if (QFileInfo(p).isDir()) walk(p, found);
        else found << p;
    }
    QSet<QString> seen;
    QStringList unique;
    for (const QString &p : found)
        if (!seen.contains(key(p))) {
            seen.insert(key(p));
            unique << p;
        }
    return unique;
}

QHash<QString, Target> plan(const QStringList &files, const QString &outDir) {
    QHash<QString, Target> out;
    QSet<QString> used;
    for (const QString &p : files) {
        const QFileInfo fi(p);
        const QString folder = outDir.isEmpty() ? fi.absolutePath() : outDir;
        const QString stem = stemOf(fi);
        QString base = stem;
        auto k = [&folder](const QString &b) { return key(QDir(folder).filePath(b)); };
        if (used.contains(k(base))) {
            const QString parent = QFileInfo(fi.absolutePath()).fileName();
            base = parent.isEmpty() ? stem : parent + '_' + stem;
            for (int n = 2; used.contains(k(base)); ++n)
                base = parent.isEmpty() ? QStringLiteral("%1_%2").arg(stem).arg(n) : QStringLiteral("%1_%2_%3").arg(parent, stem).arg(n);
        }
        used.insert(k(base));
        out.insert(p, {folder, base});
    }
    return out;
}

Result convertFile(const QString &path, const QString &folder, const QString &base, const Options &o) {
    Result r;
    r.source = path;
    DtaFile d;
    try {
        d = read(path);
    } catch (const DtaError &e) {
        r.error = e.message();
        return r;
    }
    r.experiment = d.experiment;
    r.points = d.points();
    if (d.tables.isEmpty()) {
        r.error = QStringLiteral("no data in the file");
        return r;
    }
    try {
        if (!QDir().mkpath(folder)) throw WriteError(QStringLiteral("cannot make the folder %1").arg(folder));
        if (o.xlsx) {
            const QString p = xlsxPath(folder, base);
            if (QFileInfo::exists(p) && !o.overwrite) r.skipped << p;
            else r.written << writeXlsx(d, p);
        }
        if (o.csv) {
            QSet<QString> keep;
            if (!o.overwrite)
                for (const QString &p : csvPaths(tableFileNames(d), folder, base))
                    if (QFileInfo::exists(p)) {
                        keep.insert(p);
                        r.skipped << p;
                    }
            r.written += writeCsv(d, folder, base, o.style, keep);
        }
    } catch (const WriteError &e) {
        r.error = QStringLiteral("could not write: %1").arg(e.message());
    } catch (const std::bad_alloc &) {
        r.error = QStringLiteral("not enough memory");
    }
    return r;
}

Result convertFile(const QString &path, const QString &outDir, const Options &o) {
    const QFileInfo fi(path);
    return convertFile(path, outDir.isEmpty() ? fi.absolutePath() : outDir, stemOf(fi), o);
}

}  // namespace echem
