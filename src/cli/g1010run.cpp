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
#include "core/clinumber.h"
#include "core/g1010dev.h"
#include "core/g1010enc.h"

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
                 "       g1010run cv VINIT V1 V2 VFINAL RATE CYCLES FILE.DTA [--interval S] [--vs-ocp]\n"
                 "Numbers: a point or one comma as the decimal sign (0.05 or 0,05); anything else stops before the\n"
                 "instrument is connected.\n");
    return 2;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("LibreEchem"));   // the calibration is kept where the program
    QCoreApplication::setApplicationName(QStringLiteral("LibreEchem"));    // keeps it
    QStringList a = app.arguments().mid(1);
    if (a.isEmpty()) return usage();
    // every number is read before the instrument is connected: one that is not a number stops here, nothing applied
    QString bad;
    const double inf = std::numeric_limits<double>::infinity();
    auto number = [&](const char *name, const QString &text, double lo = -std::numeric_limits<double>::infinity(),
                      double hi = std::numeric_limits<double>::infinity()) {
        double v = 0;
        if (bad.isEmpty() && !clinum::number(QString::fromLatin1(name), text, &v, &bad, lo, hi)) return 0.0;
        return v;
    };
    auto positive = [&](const char *name, const QString &text) {
        double v = 0;
        if (bad.isEmpty() && !clinum::positive(QString::fromLatin1(name), text, &v, &bad)) return 0.0;
        return v;
    };
    auto option = [&](const char *name, double def, double lo, double hi) {
        const int i = int(a.indexOf(QString::fromLatin1(name)));
        if (i < 0) return def;
        if (a.count(QString::fromLatin1(name)) > 1 && bad.isEmpty()) bad = QStringLiteral("%1: given twice").arg(QString::fromLatin1(name));
        if (i + 1 >= a.size()) {
            if (bad.isEmpty()) bad = QStringLiteral("%1: the value is missing").arg(QString::fromLatin1(name));
            a.remove(i, 1);
            return def;
        }
        const double v = number(name, a[i + 1], lo, hi);
        a.remove(i, 2);
        return v;
    };
    // the sample period: above 0, at most 600 s (the vendor's limit, g1010::stepLimits)
    auto interval = [&](const QString &text) {
        const double v = positive("INTERVAL", text);
        if (bad.isEmpty() && v > 600) bad = QStringLiteral("INTERVAL: %1 is above 600 s (the longest sample period)").arg(text);
        return v;
    };
    // an EIS frequency the instrument runs (g1010::eisTiming; at most 100 kHz)
    auto frequency = [&](const char *name, const QString &text) {
        const double f = positive(name, text);
        if (bad.isEmpty() && (f > g1010::kEisMaxFrequency * 1.000001 || g1010::eisTiming(f).perCycle == 0))
            bad = QStringLiteral("%1: %2 Hz is not a frequency the instrument runs (at most 100 kHz)").arg(QString::fromLatin1(name), text);
        return f;
    };
    auto flag = [&](const char *name) { return a.removeAll(QString::fromLatin1(name)) > 0; };
    const bool vsOcp = flag("--vs-ocp");
    const double reverse = option("--reverse", 0, 0, inf), vdc = option("--vdc", 0, -inf, inf),
                 zguess = option("--zguess", 100, 1e-6, inf), cvInterval = option("--interval", 0, 0, inf);
    if (a.isEmpty()) return usage();
    const QString what = a[0];

    double ohms = 0;
    Step s;
    QString file;
    if (what == QLatin1String("calibrate")) {
        if (a.size() != 2) return usage();
        ohms = positive("OHMS", a[1]);
    } else if (what == QLatin1String("ocp") && a.size() == 4) {
        s.kind = Technique::Ocp;
        s.duration = positive("SECONDS", a[1]), s.interval = interval(a[2]), file = a[3];
    } else if (what == QLatin1String("hold") && a.size() == 5) {
        s.kind = Technique::Hold;
        s.value = number("VOLTS", a[1]), s.duration = positive("SECONDS", a[2]), s.interval = interval(a[3]), file = a[4];
        s.vsOcp = vsOcp;
    } else if (what == QLatin1String("current") && a.size() == 5) {
        s.kind = Technique::Current;
        s.value = number("AMPS", a[1]), s.duration = positive("SECONDS", a[2]), s.interval = interval(a[3]), file = a[4];
        s.reverseS = reverse;
    } else if (what == QLatin1String("eis") && a.size() == 6) {
        s.kind = Technique::Eis;
        s.fStart = frequency("FSTART", a[1]), s.fEnd = frequency("FEND", a[2]), s.perDecade = number("PERDECADE", a[3], 1, 100),
        s.vacMv = positive("VACMV", a[4]);
        if (bad.isEmpty() && double(float(s.vacMv) * 0.001f) > double(g1010::kEisMaxAmplitude))   // as planStep rounds it
            bad = QStringLiteral("VACMV: %1 is above %2 mV rms").arg(a[4]).arg(double(g1010::kEisMaxAmplitude) * 1e3);
        file = a[5];
        s.vdc = vdc, s.zGuess = zguess, s.vsOcp = false;
    } else if (what == QLatin1String("cv") && a.size() == 8) {
        s.kind = Technique::Sweep;
        s.vInit = number("VINIT", a[1]), s.v1 = number("V1", a[2]), s.v2 = number("V2", a[3]), s.vFinal = number("VFINAL", a[4]);
        s.rate = positive("RATE", a[5]), file = a[7];
        if (bad.isEmpty() && !clinum::integer(QStringLiteral("CYCLES"), a[6], &s.cycles, &bad, 1, 100000)) s.cycles = 0;
        if (cvInterval > 0) s.vStep = s.rate * cvInterval;
        s.vsOcp = vsOcp;
    } else {
        return usage();
    }
    // the rest of what the encoder refuses without an instrument (e.g. a point past 100 kHz after rounding): here, before connecting
    if (bad.isEmpty() && what != QLatin1String("calibrate") && !g1010::stepLimits(s, &bad)) bad = what + QStringLiteral(": ") + bad;
    if (!bad.isEmpty()) {
        std::fprintf(stderr, "%s\n", qPrintable(bad));
        return 2;
    }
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
        QVector<int> done;
        const bool ok = inst.calibrateCurrentRanges(
            ohms, 2.5e-12,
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
