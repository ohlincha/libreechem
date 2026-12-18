// g1010run: run one measurement on the Interface 1010E from the command line, with the same code as LibreEchem
// (connect, the open circuit first, then the step; saved as a .DTA file as the program saves it).
//   g1010run calibrate OHMS                      current ranges on a resistor (e.g. the 2 kOhm calibration cell);
//                                                stored on this computer only, nothing is written to the instrument
//   g1010run ocp SECONDS INTERVAL FILE.DTA
//   g1010run hold VOLTS SECONDS INTERVAL FILE.DTA        (absolute potential; add --vs-ocp for vs open circuit)
//   g1010run current AMPS SECONDS INTERVAL FILE.DTA [--reverse S]
//   g1010run eis FSTART FEND PERDECADE VACMV FILE.DTA [--vdc V] [--zguess OHMS]
//   g1010run cv VINIT V1 V2 VFINAL RATE CYCLES FILE.DTA [--interval S] [--vs-ocp]
// Every point is printed as it arrives. Ctrl-C stops the run and switches the cell off; the points so far are saved.
#include "core/acquire.h"
#include "core/g1010dev.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QStringList>

#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdio>

using namespace echem;

namespace {

std::atomic_bool stopFlag{false};
void onSignal(int) { stopFlag = true; }

int usage() {
    std::fprintf(stderr,
                 "usage: g1010run calibrate OHMS\n"
                 "       g1010run ocp SECONDS INTERVAL FILE.DTA\n"
                 "       g1010run hold VOLTS SECONDS INTERVAL FILE.DTA [--vs-ocp]\n"
                 "       g1010run current AMPS SECONDS INTERVAL FILE.DTA [--reverse S]\n"
                 "       g1010run eis FSTART FEND PERDECADE VACMV FILE.DTA [--vdc V] [--zguess OHMS]\n"
                 "       g1010run cv VINIT V1 V2 VFINAL RATE CYCLES FILE.DTA [--interval S] [--vs-ocp]\n");
    return 2;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("LibreEchem"));   // the calibration is kept where the program
    QCoreApplication::setApplicationName(QStringLiteral("LibreEchem"));    // keeps it
    QStringList a = app.arguments().mid(1);
    if (a.isEmpty()) return usage();
    auto option = [&](const char *name, double def) {
        const int i = int(a.indexOf(QString::fromLatin1(name)));
        if (i < 0 || i + 1 >= a.size()) return def;
        const double v = a[i + 1].toDouble();
        a.remove(i, 2);
        return v;
    };
    auto flag = [&](const char *name) { return a.removeAll(QString::fromLatin1(name)) > 0; };
    const bool vsOcp = flag("--vs-ocp");
    const double reverse = option("--reverse", 0), vdc = option("--vdc", 0), zguess = option("--zguess", 100),
                 cvInterval = option("--interval", 0);
    const QString what = a[0];
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    G1010Instrument inst;
    QString error;
    if (!inst.connectUsb(&error)) {
        std::fprintf(stderr, "connect: %s\n", qPrintable(error));
        return 1;
    }
    std::printf("connected: %s\n", qPrintable(inst.name()));
    QStringList cal;
    for (int r : inst.calibratedRanges()) cal << QString::number(r);
    std::printf("calibrated current ranges: %s\n", cal.isEmpty() ? "none" : qPrintable(cal.join(QLatin1Char(' '))));
    std::fflush(stdout);

    if (what == QLatin1String("calibrate")) {
        if (a.size() != 2) return usage();
        QVector<int> done;
        const bool ok = inst.calibrateCurrentRanges(
            a[1].toDouble(), 2.5e-12,
            [](int range, double f) {
                std::printf("range %d  %g Hz\n", range, f);
                std::fflush(stdout);
            },
            stopFlag, &done, &error);
        QStringList d;
        for (int r : done) d << QString::number(r);
        std::printf("calibrated: %s\n", d.isEmpty() ? "none" : qPrintable(d.join(QLatin1Char(' '))));
        if (!ok) std::fprintf(stderr, "calibrate: %s\n", qPrintable(error));
        return ok ? 0 : 1;
    }

    Step s;
    QString file;
    if (what == QLatin1String("ocp") && a.size() == 4) {
        s.kind = Technique::Ocp;
        s.duration = a[1].toDouble(), s.interval = a[2].toDouble(), file = a[3];
    } else if (what == QLatin1String("hold") && a.size() == 5) {
        s.kind = Technique::Hold;
        s.value = a[1].toDouble(), s.duration = a[2].toDouble(), s.interval = a[3].toDouble(), file = a[4];
        s.vsOcp = vsOcp;
    } else if (what == QLatin1String("current") && a.size() == 5) {
        s.kind = Technique::Current;
        s.value = a[1].toDouble(), s.duration = a[2].toDouble(), s.interval = a[3].toDouble(), file = a[4];
        s.reverseS = reverse;
    } else if (what == QLatin1String("eis") && a.size() == 6) {
        s.kind = Technique::Eis;
        s.fStart = a[1].toDouble(), s.fEnd = a[2].toDouble(), s.perDecade = a[3].toDouble(), s.vacMv = a[4].toDouble();
        file = a[5];
        s.vdc = vdc, s.zGuess = zguess, s.vsOcp = false;
    } else if (what == QLatin1String("cv") && a.size() == 8) {
        s.kind = Technique::Sweep;
        s.vInit = a[1].toDouble(), s.v1 = a[2].toDouble(), s.v2 = a[3].toDouble(), s.vFinal = a[4].toDouble();
        s.rate = a[5].toDouble(), s.cycles = a[6].toInt(), file = a[7];
        if (cvInterval > 0) s.vStep = s.rate * cvInterval;
        s.vsOcp = vsOcp;
    } else {
        return usage();
    }
    s.name = what;
    s.started = QDateTime::currentDateTime();

    // the open circuit first, as the program does: the reference for "vs OCP", and nothing is applied without it
    double ocp = std::nan("");
    if (s.kind != Technique::Ocp) {
        Step probe;
        probe.kind = Technique::Ocp;
        probe.duration = 2;
        probe.interval = 0.25;
        if (!inst.run(probe, 0, [&](const Point &p) { ocp = p.v; }, stopFlag, &error) || !std::isfinite(ocp)) {
            std::fprintf(stderr, "open circuit: %s\n",
                         error.isEmpty() ? "not read; nothing was applied to the cell" : qPrintable(error));
            return 1;
        }
        std::printf("open circuit: %.6f V\n", ocp);
    }
    QVector<Point> pts;
    const bool ok = inst.run(
        s, std::isfinite(ocp) ? ocp : 0,
        [&](const Point &p) {
            pts << p;
            if (s.kind == Technique::Eis)
                std::printf("%g Hz  |Z| %.6g ohm  phase %.3f deg  range %d%s\n", p.f, std::abs(p.z),
                            std::arg(p.z) * 180 / M_PI, p.range, p.overload ? "  OVERLOAD" : "");
            else
                std::printf("t %.4f s  V %.6f V  I %.6g A  cycle %d  range %d%s\n", p.t, p.v, p.i, p.cycle, p.range,
                            p.overload ? "  OVERLOAD" : "");
            std::fflush(stdout);
        },
        stopFlag, &error);
    if (!pts.isEmpty()) {
        QString e;
        if (writeDta(file, s, pts, QStringLiteral("g1010run ") + what, std::isfinite(ocp) ? ocp : 0, QString(), inst.name(),
                     &e, bool(stopFlag)))
            std::printf("saved %d points: %s\n", int(pts.size()), qPrintable(file));
        else
            std::fprintf(stderr, "save: %s\n", qPrintable(e));
    }
    if (!ok) {
        std::fprintf(stderr, "run: %s\n", error.isEmpty() ? "stopped" : qPrintable(error));
        return 1;
    }
    return 0;
}
