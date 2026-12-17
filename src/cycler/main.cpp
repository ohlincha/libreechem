// LibreCycler: battery cycling data (Neware .nda/.ndax, its own records) and a simulated cycler channel.
//   LibreCycler [FILE...]                    several files of one cell are joined
//   LIBRECYCLER_SHOT=out.png,SECONDS[,VIEW]  save a screenshot (of view VIEW) and quit
//   LIBRECYCLER_RUN=1                        start the simulated cell (LIBRECYCLER_SIM_SPEED: × real time, 3600)
#include "app/theme.h"
#include "cycler/cyclerwindow.h"

#include <QApplication>
#include <QIcon>
#include <QScreen>
#include <QTimer>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("LibreCycler"));
    QApplication::setApplicationName(QStringLiteral("LibreCycler"));
    QApplication::setApplicationVersion(QStringLiteral(LIBREECHEM_VERSION));
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.ohlincha.librecycler"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icon.png")));
    Theme::apply(&app, qEnvironmentVariable("LIBRECYCLER_THEME", QStringLiteral("dark")));
    CyclerWindow w;
    w.show();
    const QStringList files = app.arguments().mid(1);
    if (!files.isEmpty()) w.openFiles(files);
    if (qEnvironmentVariableIsSet("LIBRECYCLER_RUN")) w.startSimulation();
    const QString shot = qEnvironmentVariable("LIBRECYCLER_SHOT");
    if (!shot.isEmpty()) {
        const QString path = shot.section(',', 0, 0);
        const double secs = shot.section(',', 1, 1).isEmpty() ? 2 : shot.section(',', 1, 1).toDouble();
        if (!shot.section(',', 2, 2).isEmpty()) w.showView(shot.section(',', 2, 2).toInt());
        QTimer::singleShot(int(secs * 1000), &w, [&w, path] {
            w.grab().save(path);
            QApplication::exit(0);
        });
    }
    return app.exec();
}
