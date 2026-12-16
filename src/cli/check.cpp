// echemcheck: the checks LibreEchem runs, on files from the command line.
//   echemcheck FILE...            findings per file (spectra and curves)
//   echemcheck --summary FILE...  one line per file: counts of notes, warnings and stops
//   echemcheck --bv --symmetric-cell BEFORE CURVE AFTER   Bruce-Vincent; --symmetric-cell confirms Li|..|Li (or Na)
//   Exit status: 0 done; 1 a file could not be read; 2 usage; 3 a result is not reportable (its values are withheld)
#include "core/checks.h"
#include "core/measure.h"
#include "core/methods.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QTextStream>

using namespace echem;

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList args = app.arguments().mid(1);
    const bool summary = args.removeAll(QStringLiteral("--summary")) > 0;
    const bool fitEach = args.removeAll(QStringLiteral("--fit")) > 0;   // suggest a circuit and fit it
    const bool symmetric = args.removeAll(QStringLiteral("--symmetric-cell")) > 0;
    const bool intercept = args.removeAll(QStringLiteral("--intercept")) > 0;   // the resistance reading for blocking cells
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
    if (args.isEmpty()) {
        out << "usage: echemcheck [--summary | --fit] FILE...\n       echemcheck --bv --symmetric-cell BEFORE CURVE AFTER\n";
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
                if (fitEach) {
                    const Choice ch = chooseCircuit(e.s);
                    Findings all = f;
                    if (ch.fit.ok) all << checkFit(Circuit(ch.circuit), ch.fit);
                    const bool ok = ch.fit.ok && !blocks(all);
                    if (!ok) status = 3;
                    out << "FIT\t" << QFileInfo(path).fileName() << "\t" << ch.circuit << "\t"
                        << (!ch.fit.ok ? QStringLiteral("failed")
                                       : ok ? QString::number(ch.fit.meanError * 100, 'f', 1) : QStringLiteral("not reportable"))
                        << "\n";
                    if (!summary) print(all);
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
