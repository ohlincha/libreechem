// LibreEchem: the window.
//   LibreEchem [--method N] [FILE...]       files into the method's inputs (in its order)
//   LIBREECHEM_SHOT=out.png,SECONDS[,TAB]   save a screenshot (of plot tab TAB) and quit
//   LIBREECHEM_REPORT=out.pdf               also write the report (pdf or txt) before quitting
//   LIBREECHEM_HELP=topic                   open that help page; the screenshot is of the help
//   LIBREECHEM_MAXIMISE=1                   fill the screen
//   LIBREECHEM_OPEN=FILE|FILE               open as File > Open does
//   LIBREECHEM_CALIBRATE=idle|run|none      open the current-range calibration (screenshot of it)
#include "circuitview.h"
#include "app/helpwindow.h"
#include "app/mainwindow.h"
#include "app/theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QIcon>
#include <QScreen>
#include <QTimer>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("LibreEchem"));
    QApplication::setApplicationName(QStringLiteral("LibreEchem"));
    QApplication::setApplicationVersion(QStringLiteral(LIBREECHEM_VERSION));
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.ohlincha.libreechem"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icon.png")));
    Theme::apply(&app, qEnvironmentVariable("LIBREECHEM_THEME", QStringLiteral("dark")));
    MainWindow w;
    // on a small screen (a laptop at 1536 × 864) the window opens maximised
    const QSize avail = w.screen() ? w.screen()->availableSize() : QSize(1536, 864);
    if (avail.width() <= 1600 || avail.height() <= 1000) w.showMaximized();
    else w.show();
    // LIBREECHEM_MAXIMISE=1: the window fills the screen (screenshots at 1536×864 without a window manager)
    if (qEnvironmentVariableIsSet("LIBREECHEM_MAXIMISE")) w.setGeometry(w.screen()->availableGeometry());
    QStringList args = app.arguments().mid(1);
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
    const QString shot = qEnvironmentVariable("LIBREECHEM_SHOT");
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
