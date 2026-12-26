// libreechem-cli --remote COMMAND [arguments]: the open LibreEchem window, driven from the command line.
// The answer is one JSON object. Exit code: 0 done, 1 refused (the reason in "error"), 2 no window, or a wrong call.
#include "app/remotename.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>

#include <cstdio>

namespace {
const char *kUsage =
    "Usage: libreechem-cli --remote COMMAND [arguments]\n"
    "Drives the LibreEchem window that is open on this computer. In that window, Settings > Remote control must be on.\n\n"
    "  commands [TEXT]        every command there is now, or those with TEXT in the name\n"
    "  state                  instrument, view, run, open dialog\n"
    "  texts                  the numbers and texts on the screen\n"
    "  page [NAME]            the pages, or go to one\n"
    "  open FILE...           measurement files\n"
    "  practice on|off        practice run with a simulated instrument\n"
    "  connect, disconnect    the instrument chosen\n"
    "  start, stop            the measurement; stop also with a dialog open, and switches the cell off\n"
    "  answer [BUTTON|FILE]   the open dialog: what it asks, or the answer\n"
    "  picture FILE.png [WIDTHxHEIGHT]\n"
    "  quit\n"
    "  PAGE.CONTROL [VALUE]   a control or menu entry: press it, set it, or without VALUE read it\n"
    "                         a table: ROW COLUMN VALUE, from 1\n\n"
    "Answers in JSON. Exit code: 0 done, 1 refused with the reason, 2 no window or wrong call.\n";

int say(const QJsonObject &o, int code) {
    const QByteArray b = QJsonDocument(o).toJson(QJsonDocument::Indented);
    std::fwrite(b.constData(), 1, size_t(b.size()), stdout);
    return code;
}
int fail(const QString &e) { return say({{QStringLiteral("ok"), false}, {QStringLiteral("error"), e}}, 2); }
}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList args = app.arguments().mid(1);
    if (args.contains(QStringLiteral("--version"))) {
        std::printf("libreechem-cli %s\n", LIBREECHEM_VERSION);
        return 0;
    }
    if (args.isEmpty() || args.first() == QLatin1String("--help") || args.first() == QLatin1String("-h")) {
        std::fputs(kUsage, args.isEmpty() ? stderr : stdout);
        return args.isEmpty() ? 2 : 0;
    }
    if (args.takeFirst() != QLatin1String("--remote") || args.isEmpty()) {
        std::fputs(kUsage, stderr);
        return 2;
    }
    QLocalSocket s;
    s.connectToServer(remoteSocketName(QStringLiteral("LibreEchem")));
    if (!s.waitForConnected(3000))
        return fail(QStringLiteral("No LibreEchem window with remote control. In LibreEchem: Settings > Remote control."));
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
