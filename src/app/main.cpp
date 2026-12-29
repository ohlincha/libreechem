// LibreEchem: the window.
//   LibreEchem [--method N] [FILE...]   files into the method's inputs (in its order); --help, --version print and quit.
//                                       The window takes commands from outside from the start (app/remote.h); --remote
//                                       alone is accepted and does nothing more.
//   LibreEchem --remote COMMAND [arguments]   drives the window that is open (on Windows: libreechem-cli, with a console)
//   LIBREECHEM_SHOT=out.png,SECONDS[,TAB]   save a screenshot (of plot tab TAB) and quit
//   LIBREECHEM_REPORT=out.pdf               also write the report (pdf or txt) before quitting
//   LIBREECHEM_HELP=topic                   open that help page; the screenshot is of the help
//   LIBREECHEM_MAXIMISE=1                   fill the screen
//   LIBREECHEM_OPEN=FILE|FILE               open as File > Open does
//   LIBREECHEM_CALIBRATE=idle|run|none      open the current-range calibration (screenshot of it)
//   LIBREECHEM_SETTINGS=FOLDER              the settings in files in FOLDER (tests: not the user's)
#include "circuitview.h"
#include "app/helpwindow.h"
#include "app/mainwindow.h"
#include "app/remote.h"
#include "app/remoteclient.h"
#include "app/theme.h"
#include "app/windowcommands.h"

#include <QSessionManager>
#include <QSocketNotifier>
#include <QGuiApplication>
#include <QApplication>
#include <QCheckBox>
#include <QFileInfo>
#include <QIcon>
#include <QScreen>
#include <QSettings>
#include <QStatusBar>
#include <QTimer>

#include <cstdio>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#ifdef Q_OS_UNIX
#include <csignal>
#include <unistd.h>
#endif

namespace {
// a windowed program on Windows has no console: print into the one it was started from, if any
void print(const QString &text, FILE *to = stdout) {
#ifdef Q_OS_WIN
    // a stream already going somewhere (a pipe of the program that started us, a file) stays there
    auto valid = [](DWORD which) {
        const HANDLE h = GetStdHandle(which);
        return h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
    };
    static const bool out = valid(STD_OUTPUT_HANDLE), err = valid(STD_ERROR_HANDLE);
    static bool attached = false;
    if (!attached && (!out || !err) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        attached = true;
        if (!out) freopen("CONOUT$", "w", stdout);
        if (!err) freopen("CONOUT$", "w", stderr);
    }
#endif
    std::fputs(text.toLocal8Bit().constData(), to);
    std::fflush(to);
}

const char *kUsage =
    "Usage: LibreEchem [--method N] [FILE...]\n"
    "       LibreEchem --remote COMMAND [arguments]\n"
    "\n"
    "Opens the window; FILEs go into method N's inputs, or are opened as File > Open does. The window takes\n"
    "commands from other programs of yours on this computer while you watch (one window at a time).\n"
    "\n"
    "  --method N   the analysis method to put the files into (its place in the list, from 0)\n"
    "  --remote COMMAND [arguments]\n"
    "               drives the open window instead of opening one; answers in JSON (libreechem-cli --help\n"
    "               lists the commands; on Windows use libreechem-cli)\n"
    "  --help       this text\n"
    "  --version    the version\n";
}  // namespace

#ifdef Q_OS_UNIX
static int endPipe[2] = {-1, -1};   // a signal handler may only write: the window reads it
#endif

int main(int argc, char **argv) {
    // --remote COMMAND: the client of the window that is open, no window of its own
    if (argc > 2 && !qstrcmp(argv[1], "--remote") && qstrncmp(argv[2], "--", 2)) {
        QCoreApplication client(argc, argv);
        print(QString());   // Windows: the console it was started from, if any
        // older calls opened files this way: a file is not sent to the window as a command (a command's name is)
        if (const QString c = client.arguments().at(2); !WindowCommands::generalNames().contains(c) && QFileInfo::exists(c)) {
            print(QStringLiteral("LibreEchem: --remote takes a command; to open files: LibreEchem FILE\n"), stderr);
            return 2;
        }
        return echemRemote(client.arguments().mid(2));
    }
    // before the window: --help and --version print and quit, an unknown option is refused (not opened as a file)
    for (int k = 1; k < argc; ++k) {
        const QString a = QString::fromLocal8Bit(argv[k]);
        if (a == QLatin1String("--help") || a == QLatin1String("-h") || a == QLatin1String("/?")) {
            print(QString::fromLatin1(kUsage));
            return 0;
        }
        if (a == QLatin1String("--version")) {
            print(QStringLiteral("LibreEchem %1\n").arg(QStringLiteral(LIBREECHEM_VERSION)));
            return 0;
        }
        if (a == QLatin1String("--method")) {
            ++k;
            continue;
        }
        if (a.startsWith(QLatin1String("--")) && a != QLatin1String("--remote")) {
            print(QStringLiteral("LibreEchem: unknown option %1\n\n").arg(a) + QString::fromLatin1(kUsage), stderr);
            return 2;
        }
    }
    // LIBREECHEM_SETTINGS=FOLDER: the settings in files there, not the user's (tests)
    if (const QString st = qEnvironmentVariable("LIBREECHEM_SETTINGS"); !st.isEmpty()) {
        QSettings::setDefaultFormat(QSettings::IniFormat);
        for (auto f : {QSettings::NativeFormat, QSettings::IniFormat}) QSettings::setPath(f, QSettings::UserScope, st);
    }
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("LibreEchem"));
    QApplication::setApplicationName(QStringLiteral("LibreEchem"));
    QApplication::setApplicationVersion(QStringLiteral(LIBREECHEM_VERSION));
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.ohlincha.libreechem"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icon.png")));
    Theme::apply(&app, Theme::saved("LIBREECHEM_THEME"));
    MainWindow w;
    // on a small screen (a laptop at 1536 × 864) the window opens maximised
    const QSize avail = w.screen() ? w.screen()->availableSize() : QSize(1536, 864);
    if (const QString scr = qEnvironmentVariable("LIBRE_SCREEN"); !scr.isEmpty())   // demonstrations: on this screen
        for (QScreen* sc : QGuiApplication::screens())
            if (sc->name() == scr) w.move(sc->availableGeometry().topLeft() + QPoint(40, 40));
    if (qEnvironmentVariableIsSet("LIBRE_MAXIMIZED"))   // demonstrations: the whole screen (again once mapped:
        QTimer::singleShot(400, &w, [&w] { w.setWindowState(w.windowState() | Qt::WindowMaximized); });   // some WMs drop the first)
    if (avail.width() <= 1600 || avail.height() <= 1000 || qEnvironmentVariableIsSet("LIBRE_MAXIMIZED")) w.showMaximized();   // (demonstrations: always)
    else w.show();
    // LIBREECHEM_MAXIMISE=1: the window fills the screen (screenshots at 1536×864 without a window manager)
    if (qEnvironmentVariableIsSet("LIBREECHEM_MAXIMISE")) w.setGeometry(w.screen()->availableGeometry());
    // the program told to end (logging out, shutting down, kill, Ctrl+C): the cell off first
    QObject::connect(&app, &QGuiApplication::commitDataRequest, &w, [&w] { w.stopAndWait(); }, Qt::DirectConnection);
#ifdef Q_OS_UNIX
    if (::pipe(endPipe) == 0) {
        auto *n = new QSocketNotifier(endPipe[0], QSocketNotifier::Read, &w);
        QObject::connect(n, &QSocketNotifier::activated, &w, [&w, n] {
            n->setEnabled(false);
            w.stopAndWait();
            QCoreApplication::exit(0);
        });
        for (int s : {SIGTERM, SIGINT, SIGHUP}) std::signal(s, [](int) { [[maybe_unused]] const auto r = ::write(endPipe[1], "x", 1); });
    }
#endif
    QStringList args = app.arguments().mid(1);
    args.removeAll(QStringLiteral("--remote"));   // older calls: the window listens anyway
    // commands from outside from the start (not for screenshots, which quit on their own)
    const QString shot = qEnvironmentVariable("LIBREECHEM_SHOT");
    if (QString e; shot.isEmpty() && !w.remote()->listen(&e)) {
        print(QStringLiteral("LibreEchem: no commands from outside: %1\n").arg(e), stderr);
        w.statusBar()->showMessage(QStringLiteral("No commands from outside: %1").arg(e), 10000);
    }
    int method = 0;
    const int m = int(args.indexOf(QStringLiteral("--method")));
    if (m >= 0 && m + 1 < args.size()) {
        method = args[m + 1].toInt();
        args.remove(m, 2);
    }
    if (m >= 0 || !args.isEmpty()) w.openFiles(method, args);
    // LIBREECHEM_OPEN=FILE[|FILE...]: as File > Open (a run of ours into its method, other files by their kind)
    if (qEnvironmentVariableIsSet("LIBREECHEM_OPEN")) w.openAny(qEnvironmentVariable("LIBREECHEM_OPEN").split('|', Qt::SkipEmptyParts));
    // screenshots of acquisition: LIBREECHEM_VIEW=setup|measure|results, LIBREECHEM_RUN=1 connects the simulator and
    // starts the Set up view's method
    const QString view = qEnvironmentVariable("LIBREECHEM_VIEW");
    // LIBREECHEM_SETUP=N: the Set up view's method N (its list's order: the analyses, then the single techniques)
    if (qEnvironmentVariableIsSet("LIBREECHEM_SETUP")) w.selectSetup(qEnvironmentVariable("LIBREECHEM_SETUP").toInt());
    if (view == QLatin1String("setup")) w.showView(0);
    if (view == QLatin1String("measure")) w.showView(1);
    if (qEnvironmentVariableIsSet("LIBREECHEM_CONNECT") || qEnvironmentVariableIsSet("LIBREECHEM_RUN")) w.connectSimulator();
    if (qEnvironmentVariableIsSet("LIBREECHEM_RUN")) w.startRun();
    if (view == QLatin1String("results-after")) w.showResultsWhenDone();
    // pictures for the README: tick named check boxes (LIBREECHEM_CHECK=symmetricCell,...)
    for (const QString &name : qEnvironmentVariable("LIBREECHEM_CHECK").split(',', Qt::SkipEmptyParts))
        for (QCheckBox *b : w.findChildren<QCheckBox *>(name)) b->setChecked(true);
    if (qEnvironmentVariableIsSet("LIBREECHEM_HELP")) HelpWindow::show(qEnvironmentVariable("LIBREECHEM_HELP"), &w);
    // LIBREECHEM_BUILDER=CODE opens the circuit builder on that circuit (the screenshot is of the builder)
    if (qEnvironmentVariableIsSet("LIBREECHEM_BUILDER")) {
        auto *b = new CircuitBuilder(qEnvironmentVariable("LIBREECHEM_BUILDER"), &w);
        b->setAttribute(Qt::WA_DeleteOnClose);
        b->show();
    }
    // LIBREECHEM_CALIBRATE=idle|run|none opens Instrument > Calibrate current ranges (the screenshot is of it)
    if (qEnvironmentVariableIsSet("LIBREECHEM_CALIBRATE")) w.showCalibration(qEnvironmentVariable("LIBREECHEM_CALIBRATE"));
    if (!shot.isEmpty()) {
        const QString path = shot.section(',', 0, 0);
        const double secs = shot.section(',', 1, 1).isEmpty() ? 2 : shot.section(',', 1, 1).toDouble();
        const int tab = shot.section(',', 2, 2).isEmpty() ? -1 : shot.section(',', 2, 2).toInt();
        if (tab >= 0) QTimer::singleShot(int(secs * 500), &w, [&w, tab] { w.showTab(tab); });
        QTimer::singleShot(int(secs * 1000), &w, [&w, path] {
            const QString rep = qEnvironmentVariable("LIBREECHEM_REPORT");
            if (!rep.isEmpty()) w.saveReportTo(rep);
            QWidget *shotOf = &w;
            for (QWidget *t : QApplication::topLevelWidgets())
                if (t->isVisible() && (t->windowTitle() == QLatin1String("LibreEchem help") || t->windowTitle() == QLatin1String("Build a circuit") ||
                                        t->windowTitle() == QLatin1String("Calibrate current ranges"))) shotOf = t;
            shotOf->grab().save(path);
            QApplication::quit();
        });
    }
    return app.exec();
}
