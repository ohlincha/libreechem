// LibreEchem: the window.
//   LibreEchem [--method N] [FILE...]       files into the method's inputs (in its order)
//   LIBREECHEM_SHOT=out.png,SECONDS         save a screenshot and quit
#include "app/mainwindow.h"

#include <QApplication>
#include <QIcon>
#include <QTimer>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("LibreEchem"));
    QApplication::setApplicationName(QStringLiteral("LibreEchem"));
    QApplication::setApplicationVersion(QStringLiteral(LIBREECHEM_VERSION));
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.ohlincha.libreechem"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icon.png")));
    MainWindow w;
    w.show();
    QStringList args = app.arguments().mid(1);
    int method = 0;
    const int m = int(args.indexOf(QStringLiteral("--method")));
    if (m >= 0 && m + 1 < args.size()) {
        method = args[m + 1].toInt();
        args.remove(m, 2);
    }
    if (!args.isEmpty()) w.openFiles(method, args);
    const QString shot = qEnvironmentVariable("LIBREECHEM_SHOT");
    if (!shot.isEmpty()) {
        const QString path = shot.section(',', 0, 0);
        const double secs = shot.section(',', 1, 1).isEmpty() ? 2 : shot.section(',', 1, 1).toDouble();
        QTimer::singleShot(int(secs * 1000), &w, [&w, path] {
            w.grab().save(path);
            QApplication::quit();
        });
    }
    return app.exec();
}
