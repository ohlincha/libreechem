#pragma once
// The local socket the window listens on: $LIBREECHEM_REMOTE, or <program>-<user>. Shared with libreechem-cli.
#include <QRegularExpression>
#include <QString>

inline QString remoteSocketName(const QString &program) {
    const QString env = qEnvironmentVariable(QStringLiteral("%1_REMOTE").arg(program.toUpper()).toLatin1().constData());
    if (!env.isEmpty()) return env;
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty()) user = qEnvironmentVariable("USERNAME");
    user.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]")), QStringLiteral("_"));
    return program.toLower() + QLatin1Char('-') + (user.isEmpty() ? QStringLiteral("user") : user);
}
