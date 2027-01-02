// echemcheck modes for the analyses in extrapages:
//   echemcheck --drt [--one-line] FILE...                    distribution of relaxation times per spectrum
//   echemcheck --cdl [--cs UF_CM2] [--area CM2] FILE...      double-layer capacitance / ECSA (files at several rates)
//   echemcheck --electron-transfer [--electrons N] [--D CM2_S | --conc MM --area CM2] [--ru OHM] [--surface | --diffusion] FILE...
//                                                            electron-transfer rate (Nicholson / Laviron)
//   echemcheck --anson [--electrons N --conc MM] [--area CM2] [--qdl UC] [--blank FILE] FILE...   chronocoulometry
//   echemcheck --pulse [--concs C1,C2,...] FILE...           DPV/SWV peaks; calibration with concentrations (files' own
//                                                            CONC otherwise)
//   echemcheck --gitt --geometry slab|sphere --mass MG --molar-mass G_MOL --molar-volume CM3_MOL [--area CM2 | --length CM]  (LENGTH: a film thickness or a sphere radius) FILE...
//   echemcheck --arrhenius --thickness UM --area CM2 | --cell-constant CM_INV [--temps T1,T2,...] [--bulk-arc] FILE...
//   Numbers: a point or one comma as the decimal sign. Lists: commas between the numbers, or semicolons when the
//   numbers have decimal commas (--concs "0,5;1,5"). A value that is not a number stops the command (exit 2).
#include "core/arrhenius.h"
#include "core/clinumber.h"
#include "core/coulometry.h"
#include "core/cv.h"
#include "core/drt.h"
#include "core/gitt.h"
#include "core/transients.h"
#include "core/voltammetry.h"

#include <QFileInfo>
#include <QStringList>
#include <QTextStream>

using namespace echem;

int extraModes(QStringList args, QTextStream &out) {
    static const QStringList modes{"--drt", "--cdl", "--electron-transfer", "--anson", "--pulse", "--gitt", "--arrhenius"};
    if (args.isEmpty() || !modes.contains(args.first())) return -1;
    const QString mode = args.takeFirst();
    bool invalid = false;
    auto option = [&args, &invalid](const QString &name) {
        const int k = int(args.indexOf(name));
        if (k < 0 || k + 1 >= args.size()) return kNaN;
        double v = kNaN;
        QString why;
        if (!args[k + 1].startsWith(QStringLiteral("--")) && !clinum::number(name, args[k + 1], &v, &why)) {
            if (!invalid) QTextStream(stderr) << why << "\n";
            v = kNaN;
            invalid = true;
        }
        invalid |= args[k + 1].startsWith(QStringLiteral("--"));
        args.remove(k, 2);
        return v;
    };
    auto list = [&args, &invalid](const QString &name) {
        QVector<double> v;
        const int k = int(args.indexOf(name));
        if (k < 0 || k + 1 >= args.size()) return v;
        // commas between the numbers, or semicolons when the numbers have decimal commas ("0,5;1,5")
        const QChar sep = args[k + 1].contains(QLatin1Char(';')) ? QLatin1Char(';') : QLatin1Char(',');
        for (const QString &t : args[k + 1].split(sep)) {
            double value = kNaN;
            QString why;
            if (!clinum::number(name, t, &value, &why)) {
                if (!invalid) QTextStream(stderr) << why << "\n";
                value = kNaN;
                invalid = true;
            }
            v << value;
        }
        args.remove(k, 2);
        return v;
    };
    auto text = [&args](const QString &name) {
        const int k = int(args.indexOf(name));
        if (k < 0 || k + 1 >= args.size()) return QString();
        const QString v = args[k + 1];
        args.remove(k, 2);
        return v;
    };
    const bool oneLine = args.removeAll(QStringLiteral("--one-line")) > 0;
    const bool gcv = args.removeAll(QStringLiteral("--gcv")) > 0;   // DRT: λ by cross-validation instead of the L-curve
    const bool surface = args.removeAll(QStringLiteral("--surface")) > 0, diffusion = args.removeAll(QStringLiteral("--diffusion")) > 0;
    const bool bulkArc = args.removeAll(QStringLiteral("--bulk-arc")) > 0;
    const double area = option(QStringLiteral("--area")), cs = option(QStringLiteral("--cs")), n = option(QStringLiteral("--electrons")),
                 conc = option(QStringLiteral("--conc")), dcoef = option(QStringLiteral("--D")), ru = option(QStringLiteral("--ru")),
                 qdl = option(QStringLiteral("--qdl")), mass = option(QStringLiteral("--mass")), mm = option(QStringLiteral("--molar-mass")),
                 vm = option(QStringLiteral("--molar-volume")), length = option(QStringLiteral("--length")),
                 thick = option(QStringLiteral("--thickness")),
                 cellConstant = option(QStringLiteral("--cell-constant"));
    const QVector<double> concs = list(QStringLiteral("--concs")), temps = list(QStringLiteral("--temps"));
    const QString blank = text(QStringLiteral("--blank"));
    const QString geometry = text(QStringLiteral("--geometry"));
    invalid |= (!geometry.isEmpty() && geometry != QLatin1String("slab") && geometry != QLatin1String("sphere"));
    invalid |= std::isfinite(n) && (n < 0 || n > 100 || n != std::trunc(n));
    for (const auto &arg : args) invalid |= arg.startsWith(QStringLiteral("--"));
    auto print = [&](const Result &r, const QString &name) {
        out << name << ": " << (r.reportable() ? "REPORTABLE" : "NOT REPORTABLE") << "\n";
        if (r.reportable())
            for (const Quantity &q : r.values) out << "  " << q.name << " = " << q.value << " ± " << q.error << " " << q.unit << "\n";
        for (const Finding &x : r.findings) {
            out << "  " << levelName(x.level) << ": " << x.text << "\n";
            if (!x.advice.isEmpty()) out << "      → " << x.advice << "\n";
        }
        return r.reportable() ? 0 : 3;
    };
    if (args.isEmpty() || invalid) {
        out << "usage: see the head of checkextra.cpp\n";
        return 2;
    }
    try {
        if (mode == QLatin1String("--drt")) {
            int worst = 0;
            for (const QString &p : args) {
                DrtInput in;
                if (gcv) in.choice = DrtInput::Gcv;
                try {
                    in.data = loadImpedance(p);
                } catch (const LoadError &e) {
                    out << QFileInfo(p).fileName() << "\tunreadable\t" << e.message() << "\n";
                    worst = std::max(worst, 1);
                    continue;
                }
                DrtDetail d;
                const Result r = distributionOfRelaxationTimes(in, &d);
                if (oneLine) {
                    int w = 0, s = 0;
                    for (const Finding &f : r.findings) w += f.level == Finding::Warning, s += f.level == Finding::Stop;
                    QStringList pk;
                    if (!r.reportable()) {
                        worst = std::max(worst, 3);
                        out << QFileInfo(p).fileName() << "\tstop\t-\twarn " << w << "\tstop " << s << "\n";
                        continue;
                    }
                    for (const DrtPeak &x : d.peaks)
                        pk << QStringLiteral("%1Hz/%2ohm%3").arg(x.f, 0, 'g', 3).arg(x.r, 0, 'g', 3).arg(x.nearEdge ? "*" : "");
                    out << QFileInfo(p).fileName() << "\t" << (r.reportable() ? "ok" : "stop") << "\tpts/dec " << d.perDecade << "\tlambda "
                        << d.lambda << " (" << d.lambdaSelector << ")\terr% " << d.meanError * 100 << "\tRpol " << d.rPol << "\twarn " << w << "\tstop " << s << "\t"
                        << pk.join(' ') << "\n";
                } else {
                    worst = std::max(worst, print(r, QFileInfo(p).fileName()));
                }
            }
            return worst;
        }
        if (mode == QLatin1String("--cdl") || mode == QLatin1String("--electron-transfer")) {
            QVector<Curve> curves;
            for (const QString &p : args) curves << splitByRate(loadCurve(p));
            if (mode == QLatin1String("--cdl")) {
                CdlInput in;
                in.curves = curves;
                in.specificCapUFcm2 = cs;
                in.areaCm2 = area;
                return print(doubleLayerCapacitance(in), QStringLiteral("%1 voltammograms").arg(curves.size()));
            }
            EtInput in;
            in.curves = curves;
            in.electrons = std::isfinite(n) ? int(n) : 1;
            in.dCm2s = dcoef;
            in.concMolL = conc * 1e-3;
            in.areaCm2 = area;
            in.ruOhm = ru;
            in.regime = surface ? EtRegime::Surface : diffusion ? EtRegime::Diffusion : EtRegime::Auto;
            EtDetail d;
            const Result r = electronTransfer(in, &d);
            for (int k = 0; k < d.rate.size(); ++k)
                out << "  " << d.rate[k] * 1e3 << " mV/s: dEp " << d.dEp[k] * 1e3 << " mV\n";
            return print(r, QStringLiteral("%1 voltammograms").arg(curves.size()));
        }
        if (mode == QLatin1String("--anson")) {
            int worst = 0;
            for (const QString &p : args) {
                AnsonInput in;
                in.data = loadCoulometry(p);
                in.areaCm2 = area;
                in.electrons = std::isfinite(n) ? int(n) : 0;
                in.concMolL = conc * 1e-3;
                in.qdl = qdl * 1e-6;
                if (!blank.isEmpty()) in.blank = loadCoulometry(blank);
                worst = std::max(worst, print(chronocoulometry(in), QFileInfo(p).fileName()));
            }
            return worst;
        }
        if (mode == QLatin1String("--pulse")) {
            PulseInput in;
            for (int k = 0; k < args.size(); ++k) {
                const PulseData p = loadPulse(args[k]);
                in.files << p;
                if (k == 0 && !p.concUnit.isEmpty()) in.concUnit = p.concUnit;
                const double c = k < concs.size() ? concs[k] : pulseConcentration(p, in.concUnit);
                if (std::isfinite(p.concFromFile) && !std::isfinite(c)) {
                    out << "Incompatible concentration units. Enter concentrations in a common unit.\n";
                    return 2;
                }
                in.conc << c;
            }
            return print(pulseVoltammetry(in), QStringLiteral("%1 file(s)").arg(in.files.size()));
        }
        if (mode == QLatin1String("--gitt")) {
            int worst = 0;
            for (const QString &p : args) {
                GittInput in;
                in.curve = loadTransient(p);
                if (geometry == QLatin1String("slab")) in.geometry = PittGeometry::Slab;
                if (geometry == QLatin1String("sphere")) in.geometry = PittGeometry::Sphere;
                in.massMg = mass, in.molarMassGmol = mm, in.molarVolumeCm3 = vm, in.areaCm2 = area, in.lengthCm = length;
                worst = std::max(worst, print(titration(in), QFileInfo(p).fileName()));
            }
            return worst;
        }
        // --arrhenius
        ArrheniusInput in;
        for (const QString &p : args) in.spectra << loadImpedance(p);
        in.tempC = temps;
        in.cellConstantPerCm = cellConstant;
        in.thicknessCm = thick * 1e-4, in.areaCm2 = area, in.bulkArc = bulkArc;
        return print(conductivityTemperature(in), QStringLiteral("%1 spectra").arg(in.spectra.size()));
    } catch (const LoadError &e) {
        out << e.message() << "\n";
        return 1;
    }
}
