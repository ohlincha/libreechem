// LibreCycler: battery cycling data (Neware .nda/.ndax, its own records) and a simulated cycler channel.
//   LibreCycler [FILE...]                    opens each file in its own tab
//   LibreCycler --remote COMMAND [arguments]  drives the window that is open (on Windows: librecycler-cli, with a console)
//   LIBRECYCLER_SHOT=out.png,SECONDS[,VIEW]  save a screenshot (of view VIEW) and quit
//   LIBRECYCLER_RUN=1                        start the simulated cell (LIBRECYCLER_SIM_SPEED: × real time, 3600)
//   LIBRECYCLER_REPLAY=path[,speed]          replay a capture in Listen mode ("sim" or "sim24": simulated cycler); speed
//                                            × real time, 0 (default) as fast as possible; LIBRECYCLER_CHANNEL=37-1-8
//   LIBRECYCLER_LISTEN=interface[,port]       listen at once (Listen mode; recording in the folder last chosen)
//   LIBRECYCLER_SHOT_DIALOG=out.png[,SECONDS] save a screenshot of the live-session dialog and quit
#include "app/theme.h"
#include "cycler/cyclerwindow.h"
#include "cycler/livedialog.h"
#include "cycler/remote.h"
#include "cycler/remoteclient.h"

#include <QApplication>
#include <QIcon>
#include <QLabel>
#include <QScreen>
#include <QStatusBar>
#include <QTimer>

int main(int argc, char **argv) {
    if (argc > 1 && !qstrcmp(argv[1], "--remote")) {
        QCoreApplication client(argc, argv);
        return cyclerRemote(client.arguments().mid(2));
    }
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("LibreCycler"));
    QApplication::setApplicationName(QStringLiteral("LibreCycler"));
    QApplication::setApplicationVersion(QStringLiteral(LIBREECHEM_VERSION));
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.ohlincha.librecycler"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icon.png")));
    Theme::apply(&app, Theme::saved("LIBRECYCLER_THEME"));
    CyclerWindow w;
    const QString shot = qEnvironmentVariable("LIBRECYCLER_SHOT");
    if (!shot.isEmpty()) {
        w.resize(1536, 864);
    } else if (const auto *screen = w.screen()) {
        // the title bar and frame are not known before the window shows: room for them, and maximized on a small screen
        const QSize room = screen->availableGeometry().size() - QSize(16, 40);
        if (w.width() > room.width() || w.height() > room.height()) {
            w.resize(w.size().boundedTo(room));
            w.setWindowState(Qt::WindowMaximized);
        }
    }
    w.show();
    if (QString why; shot.isEmpty() && !w.remote()->listen(&why)) w.statusBar()->addPermanentWidget(new QLabel(why, &w));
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
        o.recordDir = LiveDialog::savedCaptureDir();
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
            // Documentation images use the window's logical dimensions at any display scale.
            QApplication::exit(w.grab().scaled(w.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation).save(path) ? 0 : 1);
        });
    }
    return app.exec();
}
