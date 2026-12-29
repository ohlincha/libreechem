#pragma once
// The local socket the window listens on. Shared with libreechem-cli, LibreEchem --remote and tools/libreremote.py.
//   Unix: <folder>/remote, the folder being $XDG_RUNTIME_DIR (or the temporary folder) /<program>-<uid>, made with
//         mode 0700 and only used when it is this user's and nobody else's: other users cannot reach the socket (also on
//         macOS, where Qt's socket permissions have no effect). $<PROGRAM>_REMOTE=NAME: <folder>/NAME instead; an absolute
//         path is taken as it is.
//   Windows: the named pipe $<PROGRAM>_REMOTE or <program>-<user> (the pipe's access list: this user only).
// The lock beside it (remoteLockPath) is held by the one window that listens.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

inline QString remoteEnvName(const QString &program) {
    return qEnvironmentVariable(QStringLiteral("%1_REMOTE").arg(program.toUpper()).toLatin1().constData());
}

#ifdef Q_OS_UNIX
// this user's private folder for the sockets; empty (and why) if it is missing or not private
inline QString remoteDir(const QString &program, bool create, QString *error = nullptr) {
    QString base = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (base.isEmpty() || !QFileInfo(base).isDir()) base = QDir::tempPath();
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
    if (env.startsWith(QLatin1Char('/'))) return env;
    const QString dir = remoteDir(program, create, error);
    if (dir.isEmpty()) return {};
    return dir + QLatin1Char('/') + (env.isEmpty() ? QStringLiteral("remote") : QString(env).replace(QLatin1Char('/'), QLatin1Char('_')));
#else
    Q_UNUSED(error);
    Q_UNUSED(create);
    if (!env.isEmpty()) return env;
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty()) user = qEnvironmentVariable("USERNAME");
    user.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]")), QStringLiteral("_"));
    return program.toLower() + QLatin1Char('-') + (user.isEmpty() ? QStringLiteral("user") : user);
#endif
}

// the lock of the one window that listens on that name
inline QString remoteLockPath(const QString &socketName) {
#ifdef Q_OS_UNIX
    return socketName + QStringLiteral(".lock");
#else
    return QDir::tempPath() + QLatin1Char('/') + socketName + QStringLiteral(".lock");   // (a temporary folder of this user)
#endif
}
