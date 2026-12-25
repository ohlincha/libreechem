#pragma once
// The client of --remote, for LibreCycler and librecycler-cli: one command to the open window, its answer as JSON.
// 0 done, 1 refused, 2 no window. Needs a QCoreApplication.
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <cstdio>

inline QString cyclerSocketName() {
    const QString user = qEnvironmentVariable("USER", qEnvironmentVariable("USERNAME", QStringLiteral("user")));
    return qEnvironmentVariable("LIBRECYCLER_REMOTE", QStringLiteral("librecycler-") + user);
}
inline int cyclerRemote(const QStringList &args) {
    QLocalSocket s;
    s.connectToServer(cyclerSocketName());
    if (!s.waitForConnected(3000)) { std::fprintf(stderr, "No LibreCycler window is open.\n"); return 2; }
    const QJsonObject q{{QStringLiteral("cmd"), args.value(0, QStringLiteral("help"))}, {QStringLiteral("args"), QJsonArray::fromStringList(args.mid(1))},
                        {QStringLiteral("cwd"), QDir::currentPath()}};
    s.write(QJsonDocument(q).toJson(QJsonDocument::Compact) + '\n');
    QElapsedTimer t;
    t.start();
    while (!s.canReadLine() && t.elapsed() < 300000 && s.state() == QLocalSocket::ConnectedState) s.waitForReadyRead(1000);
    const QJsonObject a = QJsonDocument::fromJson(s.readLine()).object();
    if (a.isEmpty()) { std::fprintf(stderr, "The window gave no answer.\n"); return 2; }
    std::fputs(QJsonDocument(a).toJson().constData(), stdout);
    return a[QStringLiteral("ok")].toBool() ? 0 : 1;
}
