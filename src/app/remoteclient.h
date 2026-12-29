#pragma once
// The client of the window's remote control, for libreechem-cli --remote and LibreEchem --remote COMMAND: one command
// (COMMAND [arguments]) to the open window, its answer as JSON on stdout. Exit code: 0 done, 1 refused (the reason in
// "error"), 2 no window or no answer. Needs a QCoreApplication.
#include "app/remotename.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QStringList>

#include <cstdio>

namespace remoteclient {
inline int say(const QJsonObject &o, int code) {
    const QByteArray b = QJsonDocument(o).toJson(QJsonDocument::Indented);
    std::fwrite(b.constData(), 1, size_t(b.size()), stdout);
    std::fflush(stdout);
    return code;
}
inline int fail(const QString &e) { return say({{QStringLiteral("ok"), false}, {QStringLiteral("error"), e}}, 2); }
}  // namespace remoteclient

inline int echemRemote(const QStringList &args) {
    using namespace remoteclient;
    const QString name = remoteSocketName(QStringLiteral("LibreEchem"));
    if (name.isEmpty()) return fail(QStringLiteral("No LibreEchem window is open."));
    QLocalSocket s;
    s.connectToServer(name);
    if (!s.waitForConnected(3000)) return fail(QStringLiteral("No LibreEchem window is open."));
    const QJsonObject req{{QStringLiteral("cmd"), QStringLiteral("do")}, {QStringLiteral("name"), args.first()},
                          {QStringLiteral("args"), QJsonArray::fromStringList(args.mid(1))},
                          {QStringLiteral("cwd"), QDir::currentPath()}};
    s.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
    s.flush();
    QByteArray in;
    while (!in.contains('\n')) {
        if (!s.waitForReadyRead(60000)) {
            in += s.readAll();
            if (in.contains('\n')) break;
            // the window closed after "quit": that is its answer
            if (args.first() == QLatin1String("quit") && s.state() != QLocalSocket::ConnectedState) return say({{QStringLiteral("ok"), true}}, 0);
            return fail(QStringLiteral("No answer from LibreEchem."));
        }
        in += s.readAll();
    }
    QJsonObject o = QJsonDocument::fromJson(in.left(in.indexOf('\n'))).object();
    const int code = o.take(QStringLiteral("code")).toInt(o.value(QStringLiteral("ok")).toBool() ? 0 : 1);
    return say(o, code);
}
