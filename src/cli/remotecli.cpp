// libreechem-cli --remote COMMAND [arguments]: the open LibreEchem window, driven from the command line.
// The answer is one JSON object. Exit code: 0 done, 1 refused (the reason in "error"), 2 no window, or a wrong call.
#include "app/remoteclient.h"

#include <QCoreApplication>

#include <cstdio>

namespace {
const char *kUsage =
    "Usage: libreechem-cli --remote COMMAND [arguments]\n"
    "Drives the LibreEchem window that is open on this computer (LibreEchem --remote COMMAND does the same).\n\n"
    "  commands [TEXT]        every command there is now, or those with TEXT in the name\n"
    "  state                  instrument, view, run, open dialog\n"
    "  texts                  the numbers and texts on the screen\n"
    "  page [NAME]            the pages, or go to one\n"
    "  open FILE...           measurement files\n"
    "  simulator on|off       instrument menu: Simulator (on) or Gamry 1010E (off)\n"
    "  connect, disconnect    the instrument chosen\n"
    "  start, stop            the measurement; stop also with a dialog open, and switches the cell off\n"
    "  answer [BUTTON|FILE]   the open dialog: what it asks, or the answer\n"
    "  picture FILE.png [WIDTHxHEIGHT]\n"
    "  quit\n"
    "  PAGE.CONTROL [VALUE]   a control or menu entry: press it, set it, or without VALUE read it\n"
    "                         a table: ROW COLUMN VALUE, from 1\n\n"
    "Answers in JSON. Exit code: 0 done, 1 refused with the reason, 2 no window or wrong call.\n";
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
    return echemRemote(args);
}
