#include "core/btsfiles.h"

#include "core/neware.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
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
#endif

namespace echem {

// =====================================================================================================================
// reading without disturbing BTS

bool readFileShared(const QString &path, QByteArray *out, QString *error, qint64 maxBytes) {
    out->clear();
    auto fail = [&](const QString &e) {
        if (error) *error = e;
        out->clear();
        return false;
    };
#ifdef Q_OS_WIN
    // GENERIC_READ only, and every kind of sharing: BTS can go on writing, renaming and deleting the file while it is
    // open here (FILE_SHARE_DELETE matters: BTSServer deletes its temporary files)
    const std::wstring w = QDir::toNativeSeparators(path).toStdWString();
    HANDLE h = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail(QStringLiteral("cannot open (Windows error %1)").arg(GetLastError()));
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size)) {
        const DWORD e = GetLastError();
        CloseHandle(h);
        return fail(QStringLiteral("cannot read its size (Windows error %1)").arg(e));
    }
    const qint64 want = std::min<qint64>(size.QuadPart, maxBytes);
    out->resize(want);
    qint64 got = 0;
    bool ok = true;
    while (got < want) {
        DWORD n = 0;
        const DWORD chunk = DWORD(std::min<qint64>(want - got, 1 << 24));
        if (!ReadFile(h, out->data() + got, chunk, &n, nullptr)) {
            ok = false;
            break;
        }
        if (n == 0) break;   // shorter than when it was opened
        got += n;
    }
    const DWORD e = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (!ok) return fail(QStringLiteral("read failed (Windows error %1)").arg(e));
    out->resize(got);
    return true;
#else
    const QByteArray native = QFile::encodeName(path);
    const int fd = ::open(native.constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail(QStringLiteral("cannot open: %1").arg(QString::fromLocal8Bit(std::strerror(errno))));
    QByteArray buf;
    qint64 got = 0;
    for (;;) {
        if (got >= maxBytes) break;
        const qint64 chunk = std::min<qint64>(maxBytes - got, 1 << 20);
        if (buf.size() < got + chunk) buf.resize(got + chunk);
        const ssize_t n = ::read(fd, buf.data() + got, size_t(chunk));
        if (n < 0) {
            if (errno == EINTR) continue;
            const int e = errno;
            ::close(fd);
            return fail(QStringLiteral("read failed: %1").arg(QString::fromLocal8Bit(std::strerror(e))));
        }
        if (n == 0) break;
        got += n;
    }
    ::close(fd);
    buf.resize(got);
    *out = buf;
    return true;
#endif
}

// =====================================================================================================================
// where BTS is

namespace {

bool holdsData(const QDir &d) {
    for (const char *sub : {"NdcFile", "Data", "TmpFile"})
        if (d.exists(QLatin1String(sub)) && QFileInfo(d.filePath(QLatin1String(sub))).isDir()) return true;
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
    if (path.isEmpty()) return {};
    QDir d(path);
    if (!d.exists()) return {};
    // the folder or one above it (…/BTSServer80/bin, …/BTSServer80/NdcFile)
    for (int up = 0; up < 3; ++up) {
        if (holdsData(d)) return d.absolutePath();
        if (!d.cdUp()) break;
    }
    // a folder below it (…/NEWARE → BTSServer80), BTSServer first
    QDir base(path);
    QStringList subs = base.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    std::stable_partition(subs.begin(), subs.end(),
                          [](const QString &s) { return s.startsWith(QLatin1String("BTSServer"), Qt::CaseInsensitive); });
    for (const QString &s : subs) {
        const QDir c(base.filePath(s));
        if (holdsData(c)) return c.absolutePath();
    }
    return {};
}

QString locateBtsFolder(QString *how) {
    auto said = [&](const QString &h) {
        if (how) *how = h;
    };
    const QString env = qEnvironmentVariable("LIBRECYCLER_BTSDIR");
    if (!env.isEmpty()) {
        const QString r = btsRootOf(env);
        said(QStringLiteral("LIBRECYCLER_BTSDIR"));
        return r.isEmpty() ? QDir(env).absolutePath() : r;
    }
#ifdef Q_OS_WIN
    QStringList reg, svc, defaults;
    registryCandidates(&reg);
    serviceCandidates(&svc);
    for (const QFileInfo &drive : QDir::drives()) {
        const QString d = drive.absolutePath();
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
    const QDir d(root);
    for (const char *sub : {"NdcFile", "Data", "TmpFile"})
        if (QFileInfo(d.filePath(QLatin1String(sub))).isDir()) out << d.filePath(QLatin1String(sub));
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
    problems_.insert(path, text);
}

void BtsFileHistory::note(const BtsTestKey &k, const QString &source, const QString &text) {
    std::lock_guard<std::mutex> g(notesMx_);
    notes_[k].insert(source, text);
    problems_.remove(source);
}

void BtsFileHistory::poll(BtsListener &listener, std::mutex &mx, qint64 nowMs) {
    if (nowMs <= 0) nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool first = polls_++ == 0;
    qint64 heard = 0;
    {
        std::lock_guard<std::mutex> g(mx);
        heard = listener.stats().records;
        if (listener.tests().isEmpty()) {   // nothing to fill yet: look again next time
            polls_ = first ? 0 : polls_;
            return;
        }
    }
    QSet<QString> present;
    int listed = 0;
    for (const QString &folder : btsDataFolders(root_)) {
        QDirIterator it(folder, {QStringLiteral("*.ndc"), QStringLiteral("*.ndax"), QStringLiteral("*.raw")},
                        QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
        while (it.hasNext() && listed < 50000) {
            const QString path = it.next();
            ++listed;
            const QFileInfo fi = it.fileInfo();
            present.insert(path);
            const qint64 size = fi.size(), mtime = fi.lastModified().toMSecsSinceEpoch();
            auto found = seen_.find(path);
            const bool isNew = found == seen_.end();
            Seen &s = seen_[path];
            const bool changed = isNew || s.size != size || s.mtime != mtime;
            if (isNew && first && o_.recentHours > 0 && nowMs - mtime > qint64(o_.recentHours) * 3600000) {
                s.size = size, s.mtime = mtime, s.ignore = true;   // old: a test that is not running
                continue;
            }
            bool due = changed;
            if (!changed && !s.ignore) {
                if (s.failures > 0 && s.failures < 5) due = true;   // was being written: try again
                if (s.pending && heard > s.recordsAtTry && nowMs - s.lastTry >= qint64(o_.retrySeconds) * 1000) due = true;
            }
            if (changed) s.ignore = false, s.failures = 0;
            s.size = size;
            s.mtime = mtime;
            if (!due || s.ignore) continue;
            s.lastTry = nowMs;
            s.recordsAtTry = heard;
            const QString ext = fi.suffix().toLower();
            if (ext == QLatin1String("ndc")) handleNdc(path, s, listener, mx);
            else if (ext == QLatin1String("ndax")) handleNdax(path, s, listener, mx);
            else handleRaw(path, s, listener, mx);
        }
    }
    for (auto it = seen_.begin(); it != seen_.end();)   // deleted (BTS removes its temporary files)
        it = present.contains(it->first) ? std::next(it) : seen_.erase(it);
}

bool BtsFileHistory::mergeMatched(const QString &path, Seen &s, const CyclerData &d, const NdcIdentity &id,
                                  BtsListener &l, std::mutex &mx) {
    std::lock_guard<std::mutex> g(mx);
    std::optional<BtsTestKey> key = s.key;
    if (!key && id.testId) key = l.matchById(id.unit, id.channel, id.testId);
    if (!key) key = l.matchByContent(d);
    if (!key) {
        s.pending = true;
        return false;
    }
    CyclerData copy = d;
    copy.path = path;
    if (!l.mergeInto(*key, copy)) {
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
                !o.completeBaseName().startsWith(stem, Qt::CaseInsensitive)) continue;
            QByteArray h;
            int t = 0;
            if (!readFileShared(o.absoluteFilePath(), &h, &why, 4) || !ndcFileInfo(h, &t, nullptr)) continue;
            if (t == 18 && runPath.isEmpty()) runPath = o.absoluteFilePath();
            if (t == 7 && stepPath.isEmpty()) stepPath = o.absoluteFilePath();
        }
        if (runPath.isEmpty() || stepPath.isEmpty()) {
            s.ignore = true;
            problem(path, QStringLiteral("BTS's file %1 (ndc version %2) has no step and runInfo parts beside it, "
                                         "a layout LibreCycler does not read yet; its history is not used. Listening "
                                         "goes on.").arg(name).arg(version));
            return;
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
        const CyclerData d = btsRecordsToData(it.value());
        std::optional<BtsTestKey> key = l.matchById(unit, channel, testId);
        if (!key) key = l.matchByContent(d);
        if (!key || key->ch.unit != unit || key->ch.channel != channel || key->testId != testId) continue;
        if (!l.mergeInto(*key, d)) continue;   // no path: the temporary files are not listed as the test's files
        any = true;
        std::lock_guard<std::mutex> n(notesMx_);
        RawRange &r = raw_[*key];
        const quint32 from = quint32(d.seq.first()), to = quint32(d.seq.last());
        r.from = r.from ? std::min(r.from, from) : from;
        r.to = std::max(r.to, to);
    }
    s.pending = !any;
}

}  // namespace echem
