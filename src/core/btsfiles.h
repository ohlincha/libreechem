#pragma once
// BTS's own data files on the PC where BTS runs: the history of each test heard on the network from before listening
// began. BTSServer keeps every test in .ndc files and the last minutes in temporary .raw files; LibreCycler finds the
// BTS folder, looks at what changed every 30 s, works out by content which test heard a file belongs to and merges
// compatible records by record number. Only stable local files are opened, with full sharing, for a bounded snapshot.
#include "core/btslive.h"
#include "core/neware.h"

#include <QByteArray>
#include <QHash>
#include <QMap>
#include <QString>
#include <QStringList>
#include <map>
#include <atomic>
#include <mutex>
#include <optional>

namespace echem {

// A local path without symlinks or reparse points. The final component may be absent.
bool localBtsPath(const QString &path);
// Reads a whole file (at most 256 MiB) or its first prefixBytes into memory with every kind of sharing (Windows:
// GENERIC_READ, FILE_SHARE_READ | WRITE | DELETE; no QFile), refusing a file that changed during the read; the handle
// is closed before returning. btsFile (BTS's own files): local paths only, no links, and only a file not modified in
// the last 60 s (BTS writes every few minutes). Otherwise (a file the user opens) any path.
bool readFileShared(const QString &path, QByteArray *out, QString *error, qint64 prefixBytes = -1, bool btsFile = true);
// a path inside BTS's data folders (NdcFile, Data, TmpFile below a BTSServer folder): read as BTS's own file
bool insideBtsFolder(const QString &path);

// The folder of BTSServer (the one holding NdcFile, Data or TmpFile): LIBRECYCLER_BTSDIR, else on Windows the
// uninstall entries and NEWARE keys of the registry, the BTS services' program paths (read only) and the usual
// install folders on every drive. Empty if not found; *how says where it came from.
QString locateBtsFolder(QString *how = nullptr);
// the folder itself if it holds data, or the BTS folder above or below it; empty if none
QString btsRootOf(const QString &path);
// the folders to look in under a BTS folder: NdcFile, Data and TmpFile where they exist, else the folder itself
QStringList btsDataFolders(const QString &root);

// BTSServer's temporary .raw files: the 94-byte records the unit sends (layout A), back to back. Records are taken
// only where they pass every check (marker, known current range, clock, step type, numbers in range).
QVector<BtsRecord> decodeBtsRaw(const QByteArray &bytes);
// records of one test -> CyclerData sorted by record number (duplicates dropped)
CyclerData btsRecordsToData(QVector<BtsRecord> records);

class BtsFileHistory {
public:
    struct Options {
        int recentHours = 6;   // at the first look, files changed this recently; older ones later, a few per look,
                               // while a test heard still lacks its start (a long step leaves its file untouched)
        int oldPerPoll = 4;
        qint64 oldBytesPerPoll = 64LL << 20;
        int retrySeconds = 120;   // a file not matched yet is read again after this long if new records were heard
    };
    explicit BtsFileHistory(const QString &root) : BtsFileHistory(root, Options()) {}
    BtsFileHistory(const QString &root, const Options &o);
    // one look: lists the folders, reads the files that are new or changed (or not matched yet), merges what belongs
    // to a test heard. `mx` guards the listener (taken only to match and merge, not while reading files).
    void poll(BtsListener &listener, std::mutex &mx, qint64 nowMs = 0, const std::atomic_bool *stop = nullptr);
    QString root() const { return root_; }
    // per test: "History from BTS's file …: records 1–N"
    QStringList notes(const BtsTestKey &k) const;
    // files that could not be used (format not known): plain messages
    QStringList problems() const;
    int polls() const { return polls_; }
    quint64 revision() const { return revision_; }

private:
    struct Seen {
        qint64 size = -1, mtime = 0;
        qint64 lastTry = 0;
        qint64 recordsAtTry = -1;
        int failures = 0;
        bool ignore = false;     // not a data file (log, step or runInfo part), or a format not read
        bool old = false;        // untouched for longer than recentHours at the first look: read only if a test lacks history
        bool pending = false;    // read, but no test heard fits yet
        std::optional<BtsTestKey> key;
        QMap<QString, QPair<qint64, qint64>> parts;
    };
    void handleNdc(const QString &path, Seen &s, BtsListener &l, std::mutex &mx);
    void handleNdax(const QString &path, Seen &s, BtsListener &l, std::mutex &mx);
    void handleRaw(const QString &path, Seen &s, BtsListener &l, std::mutex &mx);
    bool mergeMatched(const QString &path, Seen &s, const CyclerData &d, const NdcIdentity &id, BtsListener &l,
                      std::mutex &mx);
    void problem(const QString &path, const QString &text);
    void note(const BtsTestKey &k, const QString &source, const QString &text);

    QString root_;
    Options o_;
    std::map<QString, Seen> seen_;
    int polls_ = 0;
    std::atomic<quint64> revision_{0};
    mutable std::mutex notesMx_;
    std::map<BtsTestKey, QMap<QString, QString>> notes_;
    struct RawRange { quint32 from = 0, to = 0; };
    std::map<BtsTestKey, RawRange> raw_;
    QMap<QString, QString> problems_;
};

}  // namespace echem
