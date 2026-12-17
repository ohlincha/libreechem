// echemcheck: the checks LibreEchem runs, on files from the command line.
//   echemcheck FILE...            findings per file (spectra and curves)
//   echemcheck --summary FILE...  one line per file: counts of notes, warnings and stops
//   echemcheck --bv --symmetric-cell [--lithium] BEFORE CURVE AFTER   Bruce-Vincent; --symmetric-cell confirms
//                                 Na|..|Na (or Li|..|Li with --lithium)
//   echemcheck --cv FILE...       cyclic voltammetry over the files (one per scan rate)
//   Exit status: 0 done; 1 a file could not be read; 2 usage; 3 a result is not reportable (its values are withheld)
#include "core/checks.h"
#include "core/cv.h"
#include "core/measure.h"
#include "core/methods.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>

using namespace echem;

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList args = app.arguments().mid(1);
    const bool summary = args.removeAll(QStringLiteral("--summary")) > 0;
    const bool fitEach = args.removeAll(QStringLiteral("--fit")) > 0;   // suggest a circuit and fit it
    const bool symmetric = args.removeAll(QStringLiteral("--symmetric-cell")) > 0;
    const bool metalLi = args.removeAll(QStringLiteral("--lithium")) > 0;   // default: sodium
    const bool intercept = args.removeAll(QStringLiteral("--intercept")) > 0;   // the resistance reading for blocking cells
    QString exportDir;   // --fit-export DIR: the fitted points and the fit, for comparison with other programs
    const int ex = int(args.indexOf(QStringLiteral("--fit-export")));
    if (ex >= 0 && ex + 1 < args.size()) {
        exportDir = args[ex + 1];
        args.remove(ex, 2);
    }
    const bool doFit = fitEach || !exportDir.isEmpty();
    int status = 0;
    QTextStream out(stdout);
    auto print = [&out](const Findings &f) {
        for (const Finding &x : f) {
            out << "  " << levelName(x.level) << ": " << x.text << "\n";
            if (!x.advice.isEmpty()) out << "      → " << x.advice << "\n";
        }
    };
    if (args.size() == 4 && args[0] == QLatin1String("--bv")) {
        try {
            BruceVincentInput in;
            in.before = loadImpedance(args[1]);
            in.polarisation = loadCurve(args[2]);
            in.after = loadImpedance(args[3]);
            in.symmetricMetalCell = symmetric;
            in.metal = metalLi ? QStringLiteral("Li") : QStringLiteral("Na");
            BruceVincentDetail d;
            const Result r = bruceVincent(in, &d);
            out << (r.reportable() ? "REPORTABLE" : "NOT REPORTABLE") << "\n";
            if (r.reportable()) {
                for (const Quantity &q : r.values) out << "  " << q.name << " = " << q.value << " ± " << q.error << " " << q.unit << "\n";
                out << "  fit before " << d.fminBefore << "-" << d.fmaxBefore << " Hz, after " << d.fminAfter << "-" << d.fmaxAfter
                    << " Hz, I0 measured " << d.i0measured << "\n";
            }
            print(r.findings);
            return r.reportable() ? 0 : 3;
        } catch (const LoadError &e) {
            out << e.message() << "\n";
            return 1;
        }
    }
    if (args.size() >= 2 && args[0] == QLatin1String("--cv")) {
        CvInput in;
        try {
            for (const QString &p : args.mid(1)) in.curves << splitByRate(loadCurve(p));
        } catch (const LoadError &e) {
            out << e.message() << "\n";
            return 1;
        }
        CvDetail d;
        const Result r = cyclicVoltammetry(in, &d);
        out << (r.reportable() ? "REPORTABLE" : "NOT REPORTABLE") << "\n";
        for (int f = 0; f < d.curves.size(); ++f) {
            const CvCurveDetail &c = d.curves[f];
            out << "  " << QFileInfo(in.curves[f].meta.path).fileName() << (in.curves[f].part.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(in.curves[f].part)) << ": " << c.rate * 1e3 << " mV/s, cycles " << c.cycles << ", used " << c.cycle
                << ", Epa " << c.anodic.ep << " ipa " << c.anodic.ip << ", Epc " << c.cathodic.ep << " ipc " << c.cathodic.ip << "\n";
        }
        if (r.reportable())
            for (const Quantity &q : r.values) out << "  " << q.name << " = " << q.value << " ± " << q.error << " " << q.unit << "\n";
        print(r.findings);
        return r.reportable() ? 0 : 3;
    }
    if (args.isEmpty()) {
        out << "usage: echemcheck [--summary | --fit] FILE...\n       echemcheck --bv --symmetric-cell [--lithium] BEFORE CURVE AFTER\n       echemcheck --cv FILE...\n       echemcheck --fit-export DIR FILE...\n";
        return 2;
    }
    for (const QString &path : args) {
        Findings f;
        QString what;
        try {
            switch (kindOf(path)) {
            case Kind::Impedance: {
                const EisData e = loadImpedance(path);
                f = checkSpectrum(e, linKK(e.s));
                what = QStringLiteral("impedance, %1 points").arg(e.s.freq.size());
                if (intercept) {
                    const Intercept x = readIntercept(e.s);
                    const Findings b = checkBlockingCell(e, x);
                    out << "INTERCEPT\t" << QFileInfo(path).fileName() << "\t" << x.r << "\t" << (x.arc ? "arc" : "-") << "\t"
                        << (x.arcOpen ? "open" : "-") << "\t" << (blocks(b) ? "stop" : "ok") << "\n";
                    continue;
                }
                if (doFit) {
                    const KkResult kk = linKK(e.s);
                    double fmin = 0, fmax = 0;
                    autoFitRange(e.s, kk, &fmin, &fmax);
                    const Choice ch = chooseCircuit(e.s, fmin, fmax);
                    Findings all = f;
                    if (ch.fit.ok) all << checkFit(Circuit(ch.circuit), ch.fit);
                    const bool ok = ch.fit.ok && !blocks(all);
                    if (!ok) status = 3;
                    out << "FIT\t" << QFileInfo(path).fileName() << "\t" << ch.circuit << "\t"
                        << (!ch.fit.ok ? QStringLiteral("failed")
                                       : ok ? QString::number(ch.fit.meanError * 100, 'f', 1) : QStringLiteral("not reportable"))
                        << "\n";
                    if (!exportDir.isEmpty() && ch.fit.ok) {
                        static int serial = 0;
                        const QString base = QStringLiteral("%1/%2").arg(exportDir).arg(++serial, 3, 10, QLatin1Char('0'));
                        QFile pts(base + QStringLiteral(".csv"));
                        if (pts.open(QIODevice::WriteOnly)) {
                            QTextStream t(&pts);
                            t.setRealNumberPrecision(12);
                            for (int i = 0; i < e.s.freq.size(); ++i)
                                if (e.s.freq[i] >= fmin && e.s.freq[i] <= fmax)
                                    t << e.s.freq[i] << "," << e.s.z[i].real() << "," << e.s.z[i].imag() << "\n";
                        }
                        QFile fit(base + QStringLiteral(".fit"));
                        if (fit.open(QIODevice::WriteOnly)) {
                            QTextStream t(&fit);
                            t.setRealNumberPrecision(12);
                            t << "file\t" << QFileInfo(path).fileName() << "\ncircuit\t" << ch.circuit << "\nreportable\t" << (ok ? 1 : 0)
                              << "\nmean_error\t" << ch.fit.meanError << "\n";
                            for (const Parameter &p : ch.fit.params) t << p.name << "\t" << p.value << "\t" << p.error << "\n";
                        }
                    }
                    if (!summary && exportDir.isEmpty()) print(all);
                    continue;
                }
                break;
            }
            case Kind::Curve: {
                const Curve c = loadCurve(path);
                f = checkCurve(c);
                what = QStringLiteral("%1, %2 points").arg(c.meta.experiment).arg(c.t.size());
                break;
            }
            case Kind::Unknown: what = QStringLiteral("not recognised"); break;
            }
        } catch (const LoadError &e) {
            what = e.message();
        }
        const QString name = QFileInfo(path).fileName();
        if (summary) {
            int n[3] = {0, 0, 0};
            for (const Finding &x : f) ++n[x.level];
            out << name << "\t" << what << "\tnotes " << n[0] << "\twarnings " << n[1] << "\tstops " << n[2] << "\n";
            continue;
        }
        out << name << " (" << what << ")\n";
        for (const Finding &x : f) {
            out << "  " << levelName(x.level) << ": " << x.text << "\n";
            if (!x.advice.isEmpty()) out << "      → " << x.advice << "\n";
        }
    }
    return status;
}
