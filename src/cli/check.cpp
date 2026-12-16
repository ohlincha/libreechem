// echemcheck: the checks LibreEchem runs, on files from the command line.
//   echemcheck FILE...            findings per file (spectra and curves)
//   echemcheck --summary FILE...  one line per file: counts of notes, warnings and stops
#include "core/checks.h"
#include "core/measure.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QTextStream>

using namespace echem;

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList args = app.arguments().mid(1);
    const bool summary = args.removeAll(QStringLiteral("--summary")) > 0;
    QTextStream out(stdout);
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
