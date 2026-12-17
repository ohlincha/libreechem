// LibreCycler: battery cycling data (Neware .nda/.ndax, its own records) and a simulated cycler channel.
//   LibreCycler [FILE...]                    opens each file in its own tab
//   LIBRECYCLER_SHOT=out.png,SECONDS[,VIEW]  save a screenshot (of view VIEW) and quit
//   LIBRECYCLER_RUN=1                        start the simulated cell (LIBRECYCLER_SIM_SPEED: × real time, 3600)
//   LIBRECYCLER_REPLAY=path[,speed]          replay a capture in Listen mode ("sim" or "sim24": simulated cycler); speed
//                                            × real time, 0 (default) as fast as possible; LIBRECYCLER_CHANNEL=37-1-8
//   LIBRECYCLER_LISTEN=interface[,port]       listen at once (Listen mode; recording in the folder last chosen)
//   LIBRECYCLER_SHOT_DIALOG=out.png[,SECONDS] save a screenshot of the live-session dialog and quit
#include "app/theme.h"
#include "cycler/cyclerwindow.h"
#include "cycler/livedialog.h"

#include <QApplication>
#include <QDir>
#include <QSettings>
#include <QStandardPaths>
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
    const QString shot = qEnvironmentVariable("LIBRECYCLER_SHOT");
    if (!shot.isEmpty()) {
        const double scale = w.devicePixelRatioF();
        w.resize(qRound(1536 / scale), qRound(864 / scale));
    } else if (const auto *screen = w.screen()) {
        w.resize(w.size().boundedTo(screen->availableGeometry().size()));
    }
    w.show();
    const QStringList files = app.arguments().mid(1);
    if (!files.isEmpty()) w.openFiles(files);
    if (qEnvironmentVariableIsSet("LIBRECYCLER_RUN")) w.startSimulation();
    const QString replay = qEnvironmentVariable("LIBRECYCLER_REPLAY");
    if (!replay.isEmpty()) w.startReplay(replay.section(',', 0, 0), replay.section(',', 1, 1).toDouble());
    const QString listen = qEnvironmentVariable("LIBRECYCLER_LISTEN");
    if (!listen.isEmpty()) {
        LiveSession::Options o;
        o.source = LiveSession::Network;
        o.iface = o.ifaceLabel = listen.section(',', 0, 0);
        o.port = quint16(listen.section(',', 1, 1).isEmpty() ? 8001 : listen.section(',', 1, 1).toInt());
        o.recordDir = QSettings().value(QStringLiteral("live/recordDir"),
                                        QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
                                            .filePath(QStringLiteral("LibreCycler/capture"))).toString();
        w.startSession(o);
    }
    const QString dshot = qEnvironmentVariable("LIBRECYCLER_SHOT_DIALOG");
    if (!dshot.isEmpty()) {
        auto *d = new LiveDialog(&w);
        d->show();
        const double secs = dshot.section(',', 1, 1).isEmpty() ? 2 : dshot.section(',', 1, 1).toDouble();
        QTimer::singleShot(int(secs * 1000), d, [d, dshot] {
            d->grab().save(dshot.section(',', 0, 0));
            QApplication::exit(0);
        });
        return app.exec();
    }
    if (!shot.isEmpty()) {
        const QString path = shot.section(',', 0, 0);
        const double secs = shot.section(',', 1, 1).isEmpty() ? 2 : shot.section(',', 1, 1).toDouble();
        if (!shot.section(',', 2, 2).isEmpty()) w.showView(shot.section(',', 2, 2).toInt());
        QTimer::singleShot(int(secs * 1000), &w, [&w, path] {
            QApplication::exit(w.grab().save(path) ? 0 : 1);
        });
    }
    return app.exec();
}
