#pragma once
// The local socket the window listens on. Shared with libreechem-cli, LibreEchem --remote and tools/libreremote.py.
//   Unix: <folder>/remote, the folder being $XDG_RUNTIME_DIR (or the temporary folder) /<program>-<uid>, made with
//         mode 0700 and only used when it is this user's and nobody else's: other users cannot reach the socket (also on
//         macOS, where Qt's socket permissions have no effect). $<PROGRAM>_REMOTE=NAME: <folder>/NAME instead; an absolute
//         path is taken as it is when its folder is private in the same way, else refused.
//   Windows: the named pipe $<PROGRAM>_REMOTE or <program>-<user> (the pipe's access list: this user only). Not
//         covered (a limit of Qt's QLocalServer): another user who creates that pipe name first, with an open access
//         list, before this user's window starts.
// The lock (remoteLockPath) is held by the one window that listens.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QString>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

inline QString remoteEnvName(const QString &program) {
    return qEnvironmentVariable(QStringLiteral("%1_REMOTE").arg(program.toUpper()).toLatin1().constData());
}

#ifdef Q_OS_UNIX
// a folder that is this user's and nobody else's
inline bool remotePrivateDir(const QString &dir) {
    struct stat st;
    return ::lstat(QFile::encodeName(dir).constData(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::getuid() && !(st.st_mode & 077);
}

// this user's private folder for the sockets; empty (and why) if it is missing or not private
inline QString remoteDir(const QString &program, bool create, QString *error = nullptr) {
    QString base = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (base.isEmpty() || !base.startsWith(QLatin1Char('/')) || !QFileInfo(base).isDir()) base = QDir::tempPath();   // a relative one would put the socket elsewhere
    const QString dir = QDir::cleanPath(base) + QLatin1Char('/') + program.toLower() + QLatin1Char('-') + QString::number(::getuid());
    const QByteArray d = QFile::encodeName(dir);
    if (create) ::mkdir(d.constData(), 0700);   // (fails when it is there: checked below)
    struct stat st;
    if (::lstat(d.constData(), &st) != 0) {
        if (error) *error = QStringLiteral("no folder %1").arg(dir);
        return {};
    }
    if (!S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 077)) {
        if (error) *error = QStringLiteral("%1 is not a private folder of this user").arg(dir);
        return {};
    }
    return dir;
}
#endif

// the full server name; empty (and why) if there is no private place for it. create: make the folder (the window)
inline QString remoteSocketName(const QString &program, QString *error = nullptr, bool create = false) {
    const QString env = remoteEnvName(program);
#ifdef Q_OS_UNIX
    if (env.startsWith(QLatin1Char('/'))) {   // a full path: only in a private folder of this user
        const QString dir = QFileInfo(env).absolutePath();
        if (remotePrivateDir(dir)) return env;
        if (error) *error = QStringLiteral("%1 is not a private folder of this user").arg(dir);
        return {};
    }
    const QString dir = remoteDir(program, create, error);
    if (dir.isEmpty()) return {};
    return dir + QLatin1Char('/') + (env.isEmpty() ? QStringLiteral("remote") : QString(env).replace(QLatin1Char('/'), QLatin1Char('_')));
#else
    Q_UNUSED(error);
    Q_UNUSED(create);
    if (!env.isEmpty()) return env;
    QString user = qEnvironmentVariable("USERNAME");   // (set by Windows itself; USER only in Unix-like shells)
    if (user.isEmpty()) user = qEnvironmentVariable("USER");
    user.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]")), QStringLiteral("_"));
    return program.toLower() + QLatin1Char('-') + (user.isEmpty() ? QStringLiteral("user") : user);
#endif
}

// the lock of the one window that listens on that name
inline QString remoteLockPath(const QString &socketName) {
#ifdef Q_OS_UNIX
    return socketName + QStringLiteral(".lock");
#else
    // a fixed folder of this user (%LOCALAPPDATA%), whatever TMP and TEMP say; the name without \\ / :
    QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (dir.isEmpty()) dir = QDir::tempPath();
    QDir().mkpath(dir);
    QString file = socketName;
    if (file.startsWith(QLatin1String("\\\\.\\pipe\\"), Qt::CaseInsensitive)) file = file.mid(9);   // the same pipe, the same lock
    file.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    return dir + QLatin1Char('/') + file + QStringLiteral(".lock");
#endif
}
