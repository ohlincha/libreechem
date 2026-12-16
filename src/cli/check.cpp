// echemcheck: the checks LibreEchem runs, on files from the command line.
//   echemcheck FILE...            findings per file (spectra and curves)
//   echemcheck --summary FILE...  one line per file: counts of notes, warnings and stops
//   echemcheck --bv BEFORE CURVE AFTER   Bruce-Vincent (symmetric metal cell assumed)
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
            in.symmetricMetalCell = true;
            BruceVincentDetail d;
            const Result r = bruceVincent(in, &d);
            out << (r.reportable() ? "REPORTABLE" : "NOT REPORTABLE") << "\n";
            for (const Quantity &q : r.values) out << "  " << q.name << " = " << q.value << " ± " << q.error << " " << q.unit << "\n";
            out << "  fit before " << d.fminBefore << "-" << d.fmaxBefore << " Hz, after " << d.fminAfter << "-" << d.fmaxAfter
                << " Hz, I0 measured " << d.i0measured << "\n";
            print(r.findings);
        } catch (const LoadError &e) {
            out << e.message() << "\n";
            return 1;
        }
        return 0;
    }
    if (args.isEmpty()) {
        out << "usage: echemcheck [--summary] FILE...\n";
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
                if (fitEach) {
                    const Choice ch = chooseCircuit(e.s);
                    out << "FIT\t" << QFileInfo(path).fileName() << "\t" << ch.circuit << "\t"
                        << (ch.fit.ok ? QString::number(ch.fit.meanError * 100, 'f', 1) : QStringLiteral("failed")) << "\n";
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
    return 0;
}
