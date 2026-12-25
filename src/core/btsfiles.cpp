#include "core/btsfiles.h"

#include "core/neware.h"

#include <QDateTime>
#include <QDir>
#include <QRegularExpression>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QSettings>
#include <algorithm>
#include <cmath>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef Q_OS_LINUX
#include <sys/vfs.h>
#else
#include <sys/mount.h>
#endif
#endif

namespace echem {

// =====================================================================================================================
// reading without disturbing BTS

#ifdef Q_OS_LINUX
static bool localMount(const QString &path) {
    QFile mounts(QStringLiteral("/proc/self/mountinfo"));
    if (!mounts.open(QIODevice::ReadOnly)) return false;
    const auto candidate = QFile::encodeName(path);
    for (;;) {
        const auto line = mounts.readLine(65536);
        if (line.isEmpty()) break;
        const auto fields = line.split(' ');
        const int separator = fields.indexOf("-");
        if (fields.size() < 7 || separator < 0 || separator + 1 >= fields.size()) continue;
        QByteArray point = fields[4];
        point.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\");
        if (point != "/" && candidate != point && !candidate.startsWith(point + '/')) continue;
        const QByteArray type = fields[separator + 1];
        const QList<QByteArray> local{"ext2", "ext3", "ext4", "btrfs", "xfs", "tmpfs", "overlay", "zfs",
                                      "f2fs", "vfat", "exfat", "ntfs3", "ramfs"};
        if (!local.contains(type)) return false;
    }
    return true;
}
#endif

bool localBtsPath(const QString &path) {
    if (path.isEmpty() || path.contains(QChar::Null) ||
        QDir::fromNativeSeparators(path).split(QLatin1Char('/')).contains(QStringLiteral(".."))) return false;
    const QString absolute = QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
#ifdef Q_OS_WIN
    if (absolute.size() < 3 || absolute.mid(1, 2) != QStringLiteral(":/") ||
        absolute.indexOf(QLatin1Char(':'), 2) >= 0) return false;
    const QString root = absolute.left(3);
    if (GetDriveTypeW(QDir::toNativeSeparators(root).toStdWString().c_str()) != DRIVE_FIXED) return false;
    QString current = root;
    for (const QString &part : absolute.mid(3).split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part.endsWith(QLatin1Char('.')) || part.endsWith(QLatin1Char(' '))) return false;
        current = QDir(current).filePath(part);
        const DWORD attr = GetFileAttributesW(QDir::toNativeSeparators(current).toStdWString().c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND;
        if (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) return false;
    }
#else
#ifdef Q_OS_LINUX
    if (!localMount(absolute)) return false;
#endif
    QString current;
    for (const QString &part : absolute.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        current += QLatin1Char('/') + part;
        const QByteArray native = QFile::encodeName(current);
        struct stat st{};
        // Check the mount before accessing the file. On Linux an automount
        // is not a local filesystem.
        struct statfs fs{};
        if (::lstat(native.constData(), &st) != 0) return errno == ENOENT;
        if (S_ISLNK(st.st_mode) || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) return false;
        if (::statfs(native.constData(), &fs) != 0) return false;
#ifdef Q_OS_LINUX
        switch (quint32(fs.f_type)) {
        case 0xef53:       // ext2/3/4
        case 0x9123683e:   // btrfs
        case 0x58465342:   // xfs
        case 0x01021994:   // tmpfs
        case 0x794c7630:   // overlayfs
        case 0x2fc12fc1:   // ZFS
        case 0xf2f52010:   // f2fs
        case 0x4d44:       // FAT
        case 0x2011bab0:   // exFAT
        case 0x5346544e:   // NTFS
            break;
        default: return false;
        }
#else
        if (!(fs.f_flags & MNT_LOCAL)) return false;
#endif
    }
#endif
    return true;
}

bool readFileShared(const QString &path, QByteArray *out, QString *error, qint64 prefixBytes, bool btsFile) {
    out->clear();
    auto fail = [&](const QString &e) {
        if (error) *error = e;
        out->clear();
        return false;
    };
    constexpr qint64 limit = 256 * 1024 * 1024;   // a long test's .ndc: tens of MB
    if (btsFile && !localBtsPath(path)) return fail(QStringLiteral("Select a local file."));
    const QFileInfo before(path);
    const qint64 size = before.size();
    const auto modified = before.lastModified();
    if (!before.isFile() || !modified.isValid()) return fail(QStringLiteral("File is missing."));
    // BTS writes its files every few minutes: one changed in the last minute may be being written
    if (btsFile && modified.msecsTo(QDateTime::currentDateTime()) < 60000)
        return fail(QStringLiteral("File was modified in the last minute."));
    const qint64 want = prefixBytes < 0 ? size : std::min(size, prefixBytes);
    if (want > limit) return fail(QStringLiteral("File exceeds the 256 MiB snapshot limit."));
    try {
        out->resize(want);
    } catch (const std::bad_alloc &) {
        return fail(QStringLiteral("File snapshot could not be allocated."));
    }
#ifdef Q_OS_WIN
    const auto w = QDir::toNativeSeparators(path).toStdWString();
    HANDLE h = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, (btsFile ? FILE_FLAG_OPEN_REPARSE_POINT : 0) | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail(QStringLiteral("Cannot open file (Windows error %1).").arg(GetLastError()));
    BY_HANDLE_FILE_INFORMATION first{}, last{};
    DWORD got = 0;
    const quint64 modifiedTicks = quint64(modified.toMSecsSinceEpoch() + 11644473600000LL) * 10000;
    const bool ok = GetFileInformationByHandle(h, &first) &&
                    !(first.dwFileAttributes & ((btsFile ? FILE_ATTRIBUTE_REPARSE_POINT : 0) | FILE_ATTRIBUTE_DIRECTORY)) &&
                    ((quint64(first.nFileSizeHigh) << 32) | first.nFileSizeLow) == quint64(size) &&
                    (((quint64(first.ftLastWriteTime.dwHighDateTime) << 32) | first.ftLastWriteTime.dwLowDateTime)
                        / 10000 == modifiedTicks / 10000) &&
                    ReadFile(h, out->data(), DWORD(want), &got, nullptr) &&
                    GetFileInformationByHandle(h, &last) &&
                    CompareFileTime(&first.ftLastWriteTime, &last.ftLastWriteTime) == 0 &&
                    first.nFileSizeHigh == last.nFileSizeHigh && first.nFileSizeLow == last.nFileSizeLow;
    CloseHandle(h);
#else
    const QByteArray native = QFile::encodeName(path);
    const int fd = ::open(native.constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | (btsFile ? O_NOFOLLOW : 0));
    if (fd < 0) return fail(QStringLiteral("Cannot open file."));
    struct stat first{}, last{};
    ssize_t got = -1;
    bool ok = ::fstat(fd, &first) == 0 && S_ISREG(first.st_mode) && first.st_size == size &&
              (!btsFile || first.st_mtime <= QDateTime::currentSecsSinceEpoch() - 60);
    if (ok) {
        do { got = ::pread(fd, out->data(), size_t(want), 0); } while (got < 0 && errno == EINTR);
        ok = ::fstat(fd, &last) == 0 && first.st_size == last.st_size &&
             first.st_mtime == last.st_mtime && first.st_ctime == last.st_ctime;
    }
    ::close(fd);
#endif
    if (!ok || qint64(got) != want) return fail(QStringLiteral("Could not read a stable file snapshot."));
    const QFileInfo after(path);
    if (after.size() != size || after.lastModified() != modified)
        return fail(QStringLiteral("File changed during the read."));
    return true;
}

bool insideBtsFolder(const QString &path) {
    const QStringList parts = QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()).split(QLatin1Char('/'));
    for (const QString &p : parts)
        if (p.startsWith(QLatin1String("BTSServer"), Qt::CaseInsensitive) || !p.compare(QLatin1String("NdcFile"), Qt::CaseInsensitive) ||
            !p.compare(QLatin1String("TmpFile"), Qt::CaseInsensitive))
            return true;
    return false;
}

// =====================================================================================================================
// where BTS is

namespace {

bool holdsData(const QDir &d) {
    for (const char *sub : {"NdcFile", "Data", "TmpFile"})
        if (localBtsPath(d.filePath(QLatin1String(sub))) && QFileInfo(d.filePath(QLatin1String(sub))).isDir()) return true;
    return false;
}

#ifdef Q_OS_WIN
QString dirOfCommand(QString s) {
    s = s.trimmed();
    if (s.startsWith(QLatin1Char('"'))) {
        const int e = s.indexOf(QLatin1Char('"'), 1);
        s = e > 0 ? s.mid(1, e - 1) : s.mid(1);
    } else {
        const int exe = s.indexOf(QLatin1String(".exe"), 0, Qt::CaseInsensitive);
        if (exe > 0) s = s.left(exe + 4);
        const int comma = s.indexOf(QLatin1Char(','));   // DisplayIcon "path,0"
        if (comma > 0) s = s.left(comma);
    }
    if (!localBtsPath(s)) return {};
    const QFileInfo fi(QDir::fromNativeSeparators(s));
    return fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath();
}

bool looksBts(const QString &s) {
    return s.contains(QLatin1String("neware"), Qt::CaseInsensitive) || s.contains(QLatin1String("bts"), Qt::CaseInsensitive);
}

void registryCandidates(QStringList *out) {
    for (const char *base : {"HKEY_LOCAL_MACHINE\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                             "HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall"}) {
        QSettings reg(QString::fromLatin1(base), QSettings::NativeFormat);
        for (const QString &g : reg.childGroups()) {
            reg.beginGroup(g);
            const QString name = reg.value(QStringLiteral("DisplayName")).toString();
            const QString pub = reg.value(QStringLiteral("Publisher")).toString();
            if (looksBts(name) || pub.contains(QLatin1String("neware"), Qt::CaseInsensitive)) {
                const QString loc = reg.value(QStringLiteral("InstallLocation")).toString();
                if (!loc.isEmpty()) *out << QDir::fromNativeSeparators(loc);
                for (const char *k : {"DisplayIcon", "UninstallString"}) {
                    const QString v = reg.value(QLatin1String(k)).toString();
                    if (!v.isEmpty()) *out << dirOfCommand(v);
                }
            }
            reg.endGroup();
        }
    }
    for (const char *base : {"HKEY_LOCAL_MACHINE\\SOFTWARE\\WOW6432Node\\NEWARE", "HKEY_LOCAL_MACHINE\\SOFTWARE\\NEWARE",
                             "HKEY_CURRENT_USER\\SOFTWARE\\NEWARE"}) {
        QSettings reg(QString::fromLatin1(base), QSettings::NativeFormat);
        const QStringList keys = reg.allKeys();
        for (int k = 0; k < keys.size() && k < 2000; ++k) {
            const QString v = reg.value(keys[k]).toString();
            if (v.size() > 3 && v.size() < 400 && v[1] == QLatin1Char(':')) *out << dirOfCommand(v);
        }
    }
}

// the program paths of the BTS services (queried read-only; nothing is started, stopped or changed)
void serviceCandidates(QStringList *out) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return;
    DWORD need = 0, count = 0, resume = 0;
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, nullptr, 0, &need, &count,
                          &resume, nullptr);
    QByteArray buf(int(need) + 4096, '\0');
    resume = 0;
    if (EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                              reinterpret_cast<LPBYTE>(buf.data()), DWORD(buf.size()), &need, &count, &resume, nullptr)) {
        const auto *s = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW *>(buf.constData());
        for (DWORD k = 0; k < count; ++k) {
            const QString name = QString::fromWCharArray(s[k].lpServiceName);
            const QString shown = QString::fromWCharArray(s[k].lpDisplayName);
            if (!looksBts(name) && !looksBts(shown)) continue;
            SC_HANDLE svc = OpenServiceW(scm, s[k].lpServiceName, SERVICE_QUERY_CONFIG);
            if (!svc) continue;
            DWORD n = 0;
            QueryServiceConfigW(svc, nullptr, 0, &n);
            QByteArray cfg(int(n) + 64, '\0');
            if (QueryServiceConfigW(svc, reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfg.data()), DWORD(cfg.size()), &n)) {
                const auto *c = reinterpret_cast<const QUERY_SERVICE_CONFIGW *>(cfg.constData());
                if (c->lpBinaryPathName) *out << dirOfCommand(QString::fromWCharArray(c->lpBinaryPathName));
            }
            CloseServiceHandle(svc);
        }
    }
    CloseServiceHandle(scm);
}
#endif

}  // namespace

QString btsRootOf(const QString &path) {
    if (!localBtsPath(path)) return {};
    QDir d(path);
    if (!d.exists()) return {};
    // the folder or one above it (…/BTSServer80/bin, …/BTSServer80/NdcFile)
    for (int up = 0; up < 3; ++up) {
        if (holdsData(d)) return d.absolutePath();
        if (!d.cdUp()) break;
    }
    // a folder below it (…/NEWARE → BTSServer80), BTSServer first
    QDir base(path);
    QStringList subs = base.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    std::stable_partition(subs.begin(), subs.end(),
                          [](const QString &s) { return s.startsWith(QLatin1String("BTSServer"), Qt::CaseInsensitive); });
    for (const QString &s : subs) {
        const QDir c(base.filePath(s));
        if (localBtsPath(c.absolutePath()) && holdsData(c)) return c.absolutePath();
    }
    return {};
}

QString locateBtsFolder(QString *how) {
    auto said = [&](const QString &h) {
        if (how) *how = h;
    };
    const QString env = qEnvironmentVariable("LIBRECYCLER_BTSDIR");
    if (!env.isEmpty()) {
        if (!localBtsPath(env)) return {};
        const QString r = btsRootOf(env);
        said(QStringLiteral("LIBRECYCLER_BTSDIR"));
        return r.isEmpty() ? QDir(env).absolutePath() : r;
    }
#ifdef Q_OS_WIN
    QStringList reg, svc, defaults;
    registryCandidates(&reg);
    serviceCandidates(&svc);
    const DWORD drives = GetLogicalDrives();
    for (int k = 0; k < 26; ++k) {
        if (!(drives & (1u << k))) continue;
        const QString d = QString(QChar('A' + k)) + QStringLiteral(":/");
        if (!localBtsPath(d)) continue;
        for (const char *p : {"Program Files (x86)/NEWARE", "Program Files/NEWARE", "NEWARE"})
            defaults << d + QLatin1String(p);
    }
    for (const auto &[list, where] : {std::pair{&svc, "the BTS service"}, {&reg, "the registry"}, {&defaults, "the usual install folder"}}) {
        for (const QString &c : *list) {
            const QString r = btsRootOf(c);
            if (!r.isEmpty()) {
                said(QStringLiteral("found automatically (%1)").arg(QLatin1String(where)));
                return r;
            }
        }
    }
#endif
    said(QString());
    return {};
}

QStringList btsDataFolders(const QString &root) {
    QStringList out;
    if (!localBtsPath(root)) return out;
    const QDir d(root);
    for (const char *sub : {"NdcFile", "Data", "TmpFile"})
        if (localBtsPath(d.filePath(QLatin1String(sub))) && QFileInfo(d.filePath(QLatin1String(sub))).isDir()) out << d.filePath(QLatin1String(sub));
    if (out.isEmpty() && d.exists()) out << d.absolutePath();
    return out;
}

// =====================================================================================================================
// temporary .raw files

namespace {
bool plausible(const BtsRecord &r) {
    return r.unit >= 1 && r.unit <= 64 && r.channel >= 1 && r.channel <= 256 && r.testId > 0 && r.seq > 0 &&
           r.cycle >= 1 && r.cycle < 10000000 && r.at.isValid() && r.at.date().year() >= 2000 &&
           r.at.date().year() <= 2100 && newareKnownStep(r.stepCode) && std::isfinite(r.v) && std::fabs(r.v) < 100 &&
           r.testTime >= 0 && r.stepTime >= 0 && r.stepTime <= r.testTime + 1;
}
}  // namespace

QVector<BtsRecord> decodeBtsRaw(const QByteArray &bytes) {
    QVector<BtsRecord> out;
    const char *b = bytes.constData();
    const qint64 n = bytes.size();
    qint64 p = 0;
    while (p + 94 <= n) {
        if (uchar(b[p]) == 0x55) {
            BtsRecord r;
            if (decodeRecordA(b + p, 94, &r) && plausible(r)) {
                out << r;
                p += 94;
                continue;
            }
        }
        ++p;
    }
    return out;
}

CyclerData btsRecordsToData(QVector<BtsRecord> recs) {
    std::sort(recs.begin(), recs.end(), [](const BtsRecord &a, const BtsRecord &b) { return a.seq < b.seq; });
    recs.erase(std::unique(recs.begin(), recs.end(), [](const BtsRecord &a, const BtsRecord &b) { return a.seq == b.seq; }),
               recs.end());
    CyclerData d;
    int count = 0;
    for (int k = 0; k < recs.size(); ++k) {
        const BtsRecord &r = recs[k];
        if (k == 0 || r.step != recs[k - 1].step || r.cycle != recs[k - 1].cycle) ++count;
        d.cycle << r.cycle;
        d.step << r.step;
        d.stepCount << count;
        d.kind << newareStep(r.stepCode);
        d.t << r.testTime;
        d.stepT << r.stepTime;
        d.v << r.v;
        d.i << r.i;
        d.qCharge << r.qCharge;
        d.qDischarge << r.qDischarge;
        d.eCharge << r.eCharge;
        d.eDischarge << r.eDischarge;
        d.seq << r.seq;
        d.atMs << (r.at.isValid() ? r.at.toMSecsSinceEpoch() : 0);
    }
    if (!recs.isEmpty()) d.testId = recs.first().testId;
    return d;
}

// =====================================================================================================================
// the history from BTS's files

BtsFileHistory::BtsFileHistory(const QString &root, const Options &o) : root_(root), o_(o) {}

QStringList BtsFileHistory::notes(const BtsTestKey &k) const {
    std::lock_guard<std::mutex> g(notesMx_);
    QStringList out;
    const auto it = notes_.find(k);
    if (it != notes_.end()) out = it->second.values();
    const auto r = raw_.find(k);
    if (r != raw_.end())
        out << QStringLiteral("Recent records from BTS's temporary files: records %1–%2.").arg(r->second.from).arg(r->second.to);
    return out;
}

QStringList BtsFileHistory::problems() const {
    std::lock_guard<std::mutex> g(notesMx_);
    return problems_.values();
}

void BtsFileHistory::problem(const QString &path, const QString &text) {
    std::lock_guard<std::mutex> g(notesMx_);
    if (problems_.value(path) != text && (problems_.size() < 256 || problems_.contains(path))) {
        problems_.insert(path, text);
        ++revision_;
    }
}

void BtsFileHistory::note(const BtsTestKey &k, const QString &source, const QString &text) {
    std::lock_guard<std::mutex> g(notesMx_);
    auto &sources = notes_[k];
    if (sources.size() < 64 || sources.contains(source)) sources.insert(source, text);
    problems_.remove(source);
    ++revision_;
}

void BtsFileHistory::poll(BtsListener &listener, std::mutex &mx, qint64 nowMs, const std::atomic_bool *stop) {
    if (nowMs <= 0) nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool first = polls_++ == 0;
    qint64 heard = 0;
    {
        std::lock_guard<std::mutex> g(mx);
        heard = listener.stats().records;
        if (heard == 0) {   // nothing to fill yet: look again next time
            polls_ = first ? 0 : polls_;
            return;
        }
    }
    QSet<QString> present;
    int listed = 0;
    QStringList folders = btsDataFolders(root_);
    while (!folders.isEmpty() && listed < 50000) {
        const QString folder = folders.takeLast();
        if (!localBtsPath(folder)) continue;
        QDirIterator it(folder, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        while (it.hasNext() && listed < 50000) {
            if (stop && *stop) return;
            const QString path = it.next();
            ++listed;
            const QFileInfo fi = it.fileInfo();
            // the folder was checked as local; below it only plain files and folders (no links, junctions, shortcuts)
            if (fi.isSymLink() || fi.isJunction() || fi.isShortcut()) continue;
            if (fi.isDir()) {
                folders << path;
                continue;
            }
            const QString ext = fi.suffix().toLower();
            if (ext != QLatin1String("ndc") && ext != QLatin1String("ndax") && ext != QLatin1String("raw")) continue;
            present.insert(path);
            const qint64 size = fi.size(), mtime = fi.lastModified().toMSecsSinceEpoch();
            if (mtime > nowMs - 60000) continue;
            auto found = seen_.find(path);
            const bool isNew = found == seen_.end();
            Seen &s = seen_[path];
            bool changed = isNew || s.size != size || s.mtime != mtime;
            bool partsQuiet = true;
            for (auto part = s.parts.cbegin(); part != s.parts.cend(); ++part) {
                if (!localBtsPath(part.key())) {
                    changed = true;
                    continue;
                }
                const QFileInfo partInfo(part.key());
                const qint64 partTime = partInfo.lastModified().toMSecsSinceEpoch();
                partsQuiet &= partTime <= nowMs - 60000;
                changed |= part.value() != qMakePair(partInfo.size(), partTime);
            }
            if (!partsQuiet) continue;
            if (isNew && first && o_.recentHours > 0 && nowMs - mtime > qint64(o_.recentHours) * 3600000) {
                s.size = size, s.mtime = mtime, s.ignore = true, s.old = true;   // old: probably a test not running
                continue;
            }
            bool due = changed;
            if (!changed && !s.ignore) {
                if (s.failures > 0 && s.failures < 5) due = true;   // was being written: try again
                if (s.pending && heard > s.recordsAtTry && nowMs - s.lastTry >= qint64(o_.retrySeconds) * 1000) due = true;
            }
            if (changed) {
                s.ignore = false;
                s.old = false;
                s.failures = 0;
                if (s.key) {
                    {
                        std::lock_guard<std::mutex> g(mx);
                        listener.forgetFile(*s.key, path);
                    }
                    {
                        std::lock_guard<std::mutex> g(notesMx_);
                        notes_[*s.key].remove(path);
                        problems_.remove(path);
                        ++revision_;
                    }
                    s.key.reset();
                }
            }
            s.size = size;
            s.mtime = mtime;
            if (!due || s.ignore) continue;
            s.lastTry = nowMs;
            s.recordsAtTry = heard;
            if (ext == QLatin1String("ndc")) handleNdc(path, s, listener, mx);
            else if (ext == QLatin1String("ndax")) handleNdax(path, s, listener, mx);
            else handleRaw(path, s, listener, mx);
        }
    }
    // files left aside as old: a test in one long step has a file untouched for hours; read them, newest first, while a
    // test heard still lacks its start
    qint64 from = -1;
    {
        std::lock_guard<std::mutex> g(mx);
        from = listener.historyMissingFrom();
    }
    if (from >= 0 && !first) {
        // only files written since the earliest such test began (a day's slack: the unit's clock is local time, the
        // file times are not); each read once (a miss stays a miss until the file changes); a few, and at most
        // oldBytesPerPoll, per look
        const qint64 since = from > 0 ? from - 24 * 3600000LL : 0;
        std::vector<std::pair<qint64, QString>> old;
        for (const auto &e : seen_)
            if (e.second.old && present.contains(e.first) && e.second.mtime >= since) old.emplace_back(e.second.mtime, e.first);
        std::sort(old.begin(), old.end(), std::greater<>());
        qint64 bytes = 0;
        for (size_t k = 0; k < old.size() && int(k) < o_.oldPerPoll && bytes < o_.oldBytesPerPoll; ++k) {
            if (stop && *stop) return;
            const QString &path = old[k].second;
            Seen &s = seen_[path];
            bytes += s.size;
            s.old = false;
            s.ignore = false;
            s.lastTry = nowMs;
            s.recordsAtTry = heard;
            const QString ext = QFileInfo(path).suffix().toLower();
            if (ext == QLatin1String("ndc")) handleNdc(path, s, listener, mx);
            else if (ext == QLatin1String("ndax")) handleNdax(path, s, listener, mx);
            else handleRaw(path, s, listener, mx);
            if (!s.key && s.failures == 0) {   // no test heard fits: not read again unless it changes
                s.ignore = true;
                s.pending = false;
            }
        }
    }
    for (auto it = seen_.begin(); it != seen_.end();) {
        if (present.contains(it->first)) {
            ++it;
            continue;
        }
        {
            std::lock_guard<std::mutex> g(notesMx_);
            if (problems_.remove(it->first)) ++revision_;
        }
        it = seen_.erase(it);
    }
}

bool BtsFileHistory::mergeMatched(const QString &path, Seen &s, const CyclerData &d, const NdcIdentity &id,
                                  BtsListener &l, std::mutex &mx) {
    std::lock_guard<std::mutex> g(mx);
    std::optional<BtsTestKey> key;
    bool byName = false;
    if (!key && id.testId) key = l.matchById(id.unit, id.channel, id.testId);
    if (!key) {
        // versions 11-17 carry no identity in their records; BTS names the file
        // <yyyymmdd_hhmmss>_<device>_<sub-unit>_<channel>_<test ID>.ndc (12-18: 20260529_094529_250024_2_6_255 is 24-2-6,
        // test 255)
        static const QRegularExpression named(QStringLiteral("^\\d{8}_\\d{6}_\\d+_(\\d+)_(\\d+)_(\\d+)$"));
        const auto m = named.match(QFileInfo(path).completeBaseName());
        if (m.hasMatch()) {
            key = l.matchById(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toUInt());
            byName = bool(key);
        }
    }
    if (!key) key = l.matchByContent(d);
    if (!key) {
        s.pending = true;
        return false;
    }
    CyclerData copy = d;
    copy.path = path;
    if (!l.mergeInto(*key, copy, byName)) {
        const auto duplicate = std::adjacent_find(copy.seq.cbegin(), copy.seq.cend());
        if (duplicate != copy.seq.cend())
            problem(path, QStringLiteral("%1 has duplicate record numbers and was kept separate.").arg(QFileInfo(path).fileName()));
        s.pending = true;
        return false;
    }
    s.key = key;
    s.pending = false;
    note(*key, path, QStringLiteral("History from BTS's file %1: records %2–%3.")
                         .arg(QFileInfo(path).fileName()).arg(d.seq.first()).arg(d.seq.last()));
    return true;
}

void BtsFileHistory::handleNdc(const QString &path, Seen &s, BtsListener &l, std::mutex &mx) {
    const QString name = QFileInfo(path).fileName();
    QByteArray head;
    QString why;
    if (!readFileShared(path, &head, &why, 4)) {
        ++s.failures;
        return;
    }
    int type = 0, version = 0;
    if (!ndcFileInfo(head, &type, &version)) {
        ++s.failures;   // empty: just created
        return;
    }
    if (type != 1) {   // a log, step, runInfo or auxiliary part: read with its data file
        s.ignore = true;
        return;
    }
    if (version != 2 && version != 5 && !newareNdcNeedsParts(version)) {
        s.ignore = true;
        problem(path, QStringLiteral("BTS's file %1 is in a format LibreCycler does not read (ndc version %2); its "
                                     "history is not used. Listening goes on.").arg(name).arg(version));
        return;
    }
    QByteArray runInfo, step;
    if (newareNdcNeedsParts(version)) {
        // its runInfo (type 18) and step (type 7) parts: files beside it whose names begin with its own
        const QFileInfo fi(path);
        const QString stem = fi.completeBaseName();
        QString runPath, stepPath;
        for (const QFileInfo &o : fi.dir().entryInfoList({QStringLiteral("*.ndc")}, QDir::Files, QDir::Name)) {
            if (o.absoluteFilePath() == fi.absoluteFilePath() ||
                !o.completeBaseName().startsWith(stem + QLatin1Char('_'), Qt::CaseInsensitive)) continue;
            QByteArray h;
            int t = 0;
            if (!readFileShared(o.absoluteFilePath(), &h, &why, 4) || !ndcFileInfo(h, &t, nullptr)) continue;
            if (t == 18 && runPath.isEmpty()) runPath = o.absoluteFilePath();
            if (t == 7 && stepPath.isEmpty()) stepPath = o.absoluteFilePath();
        }
        if (runPath.isEmpty() || stepPath.isEmpty()) {
            ++s.failures;
            s.pending = true;
            problem(path, QStringLiteral("BTS's file %1 (ndc version %2) has no step and runInfo parts beside it, "
                                         "a layout LibreCycler does not read yet; its history is not used. Listening "
                                         "goes on.").arg(name).arg(version));
            return;
        }
        s.parts.clear();
        for (const auto &part : {runPath, stepPath}) {
            const QFileInfo info(part);
            s.parts.insert(part, qMakePair(info.size(), info.lastModified().toMSecsSinceEpoch()));
        }
        if (!readFileShared(runPath, &runInfo, &why) || !readFileShared(stepPath, &step, &why)) {
            ++s.failures;
            return;
        }
    }
    QByteArray data;
    if (!readFileShared(path, &data, &why)) {
        ++s.failures;
        return;
    }
    CyclerData d;
    NdcIdentity id;
    if (!readNdcData(data, runInfo.isEmpty() ? nullptr : &runInfo, step.isEmpty() ? nullptr : &step, &d, &why, &id)) {
        ++s.failures;   // being written, or no records yet: next time
        if (s.failures >= 5) problem(path, QStringLiteral("BTS's file %1 could not be read: %2.").arg(name, why));
        return;
    }
    s.failures = 0;
    mergeMatched(path, s, d, id, l, mx);
}

void BtsFileHistory::handleNdax(const QString &path, Seen &s, BtsListener &l, std::mutex &mx) {
    QByteArray bytes;
    QString why;
    if (!readFileShared(path, &bytes, &why)) {
        ++s.failures;
        return;
    }
    CyclerData d;
    if (!readNdaxData(path, bytes, &d, &why)) {
        ++s.failures;
        if (s.failures >= 5)
            problem(path, QStringLiteral("BTS's file %1 could not be read: %2.").arg(QFileInfo(path).fileName(), why));
        return;
    }
    s.failures = 0;
    {
        std::lock_guard<std::mutex> g(mx);
        BtsTestKey k;
        if (!s.key && l.merge(d, &k)) {
            s.key = k;
            s.pending = false;
            note(k, path, QStringLiteral("History from BTS's file %1: records %2–%3.")
                              .arg(QFileInfo(path).fileName()).arg(d.seq.first()).arg(d.seq.last()));
            return;
        }
    }
    mergeMatched(path, s, d, NdcIdentity(), l, mx);
}

void BtsFileHistory::handleRaw(const QString &path, Seen &s, BtsListener &l, std::mutex &mx) {
    QByteArray bytes;
    QString why;
    if (!readFileShared(path, &bytes, &why)) {
        ++s.failures;   // deleted or being written: BTS keeps its temporary files only for minutes
        return;
    }
    const QVector<BtsRecord> recs = decodeBtsRaw(bytes);
    if (recs.isEmpty()) {
        s.ignore = !bytes.isEmpty();   // a layout not known: skipped without a message (see protocols/neware-bts.md)
        return;
    }
    QMap<std::tuple<int, int, quint32>, QVector<BtsRecord>> byTest;
    for (const BtsRecord &r : recs) byTest[{r.unit, r.channel, r.testId}] << r;
    std::lock_guard<std::mutex> g(mx);
    bool any = false;
    for (auto it = byTest.cbegin(); it != byTest.cend(); ++it) {
        const auto [unit, channel, testId] = it.key();
        CyclerData d = btsRecordsToData(it.value());
        d.path = path;
        std::optional<BtsTestKey> key = l.matchById(unit, channel, testId);
        if (!key) key = l.matchByContent(d);
        if (!key || key->ch.unit != unit || key->ch.channel != channel || key->testId != testId) continue;
        if (!l.mergeInto(*key, d)) continue;
        any = true;
        std::lock_guard<std::mutex> n(notesMx_);
        RawRange &r = raw_[*key];
        const quint32 from = quint32(d.seq.first()), to = quint32(d.seq.last());
        r.from = r.from ? std::min(r.from, from) : from;
        r.to = std::max(r.to, to);
        ++revision_;
    }
    s.pending = !any;
}

}  // namespace echem
