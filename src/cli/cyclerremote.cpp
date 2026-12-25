// librecycler-cli COMMAND [arguments]: drives the open LibreCycler window (help lists the commands). "--remote" before it may be left out.
#include "cycler/remoteclient.h"

#include <QCoreApplication>

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList a = app.arguments().mid(1);
    if (a.value(0) == QLatin1String("--remote")) a.removeFirst();
    return cyclerRemote(a);
}
