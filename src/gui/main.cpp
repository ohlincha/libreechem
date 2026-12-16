// DTA Converter: the window. Files or folders given on the command line go into the list.
#include "gui/mainwindow.h"

#include <QApplication>
#include <QIcon>
#include <QTimer>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("LibreEchem"));
    QApplication::setApplicationName(QStringLiteral("DTA Converter"));
    QApplication::setApplicationVersion(QStringLiteral(LIBREECHEM_VERSION));
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.ohlincha.dtaconverter"));   // (Wayland: its icon)
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icon.png")));
    MainWindow w;
    w.show();
    const QStringList files = app.arguments().mid(1);
    if (!files.isEmpty()) w.addPaths(files);
    // screenshots: DTACONVERTER_SHOT=out.png,SECONDS
    const QString shot = qEnvironmentVariable("DTACONVERTER_SHOT");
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
