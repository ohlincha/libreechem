// cyclecheck: LibreCycler's cycling analysis on cycler files from the command line.
//   cyclecheck [--cycles] [--records] [--mass G] FILE...
//     per file: points, cycles, start/end, verdict, values, findings; --cycles adds the per-cycle table (TSV,
//     SI units: Ah, Wh, V, A, s; ce and retention as fractions); --records adds every record (TSV, lines start
//     with R); --mass sets the active mass in g (else the file's)
//   Exit status: 0 done; 1 a file could not be read; 2 usage
#include "core/cycfile.h"
#include "core/checks.h"
#include "core/cycling.h"
#include "core/neware.h"

#include <QCoreApplication>
#include <QTextStream>

#include <cmath>

using namespace echem;

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList args = app.arguments().mid(1);
    const bool cycles = args.removeAll(QStringLiteral("--cycles")) > 0;
    const bool records = args.removeAll(QStringLiteral("--records")) > 0;
    double mass = 0;
    const int mi = int(args.indexOf(QStringLiteral("--mass")));
    if (mi >= 0 && mi + 1 < args.size()) {
        mass = args[mi + 1].toDouble();
        args.remove(mi, 2);
    }
    QTextStream out(stdout);
    if (args.isEmpty()) {
        out << "usage: cyclecheck [--cycles] [--records] [--mass G] FILE...\n";
        return 2;
    }
    auto num = [](double x) { return std::isfinite(x) ? QString::number(x, 'g', 10) : QStringLiteral("nan"); };
    int status = 0;
    for (const QString &path : args) {
        out << "== " << path << "\n";
        CyclingInput in;
        QString err;
        if (!(isCyclerFile(path) ? readCyclerFile(path, &in.data, &err) : readNeware(path, &in.data, &err))) {
            out << "  ERROR: " << err << "\n";
            status = 1;
            continue;
        }
        in.massG = mass;
        const CyclerData &d = in.data;
        CyclingDetail det;
        const Result r = cycling(in, &det);
        const int nCyc = d.cycle.isEmpty() ? 0 : d.cycle.last();
        out << "  instrument: " << d.instrument << " | channel: " << d.channel << " | barcode: " << d.barcode << "\n";
        if (!d.remarks.isEmpty()) out << "  remarks: " << d.remarks << "\n";
        out << "  active mass (file): " << d.activeMassG << " g | nominal: " << d.nominalAh << " Ah | mass used: " << det.massG
            << " g\n";
        out << "  points: " << d.size() << " | cycles (record max): " << nCyc << " | cycle rows: " << det.rows.size() << "\n";
        const double tEnd = d.t.isEmpty() ? 0 : d.t.last();
        out << "  start: " << (d.started.isValid() ? d.started.toString(Qt::ISODate) : QStringLiteral("unknown"))
            << " | end: "
            << (d.started.isValid() ? d.started.addMSecs(qint64(tEnd * 1000)).toString(Qt::ISODate) : QStringLiteral("unknown"))
            << " | duration: " << tEnd / 3600 << " h\n";
        for (const QString &a : d.assumptions) out << "  assumption: " << a << "\n";
        out << "  " << (r.reportable() ? "REPORTABLE" : "NOT REPORTABLE") << "\n";
        for (const Quantity &q : r.values)
            out << "  " << q.name << " = " << num(q.value) << " ± " << num(q.error) << " " << q.unit << "\n";
        out << "  reference cycle " << det.referenceCycle << " | fade/cycle " << num(det.fadePerCycle) << " ± " << num(det.fadeErr)
            << " | cycles to 80 %: " << det.cyclesTo80 << " (extrapolated " << det.cyclesTo80Extrapolated << ")\n";
        for (const FadeModel &m : det.models)
            out << "  model " << m.name << ": dAIC " << num(m.dAic) << ", to 80 % " << num(m.cyclesTo80) << " ± " << num(m.cyclesTo80Err)
                << "\n";
        if (!det.rateBreaks.isEmpty()) {
            out << "  rate breaks:";
            for (int c : det.rateBreaks) out << " " << c;
            out << "\n";
        }
        for (const auto &g : det.gaps) out << "  gap: " << g.length << " s at " << g.at << " s (cycle " << g.cycle << ")\n";
        for (const Finding &x : r.findings) {
            out << "  " << levelName(x.level) << ": " << x.text << "\n";
            if (!x.advice.isEmpty()) out << "      -> " << x.advice << "\n";
        }
        if (cycles) {
            out << "cycle\tqCharge\tqDischarge\teCharge\teDischarge\tce\tvCharge\tvDischarge\tiCharge\tiDischarge\tretention\ttStart\ttEnd\n";
            for (const CycleRow &c : det.rows)
                out << c.cycle << "\t" << num(c.qCharge) << "\t" << num(c.qDischarge) << "\t" << num(c.eCharge) << "\t"
                    << num(c.eDischarge) << "\t" << num(c.ce) << "\t" << num(c.vCharge) << "\t" << num(c.vDischarge) << "\t"
                    << num(c.iCharge) << "\t" << num(c.iDischarge) << "\t" << num(c.retention) << "\t" << num(c.tStart) << "\t"
                    << num(c.tEnd) << "\n";
        }
        if (records) {
            out << "record\tt\tcycle\tstep\tstepCount\tkind\tv\ti\tqCharge\tqDischarge\teCharge\teDischarge\n";
            for (int k = 0; k < d.size(); ++k)
                out << "R" << k + 1 << "\t" << num(d.t[k]) << "\t" << d.cycle[k] << "\t" << d.step[k] << "\t" << d.stepCount[k] << "\t"
                    << stepName(d.kind[k]) << "\t" << num(d.v[k]) << "\t" << num(d.i[k]) << "\t" << num(d.qCharge[k]) << "\t"
                    << num(d.qDischarge[k]) << "\t" << num(d.eCharge[k]) << "\t" << num(d.eDischarge[k]) << "\n";
        }
        out.flush();
    }
    return status;
}
