// echemcheck: the checks LibreEchem runs, on files from the command line.
//   echemcheck FILE...            findings per file (spectra and curves)
//   echemcheck --summary FILE...  one line per file: counts of notes, warnings and stops
//   echemcheck --bv --symmetric-cell [--lithium] BEFORE CURVE AFTER   Bruce-Vincent; --symmetric-cell confirms
//                                 Na|..|Na (or Li|..|Li with --lithium)
//   echemcheck --cv FILE...       cyclic voltammetry over the files (one per scan rate)
//   echemcheck --window FILE      stability window from a linear sweep (threshold and tangent onset)
//   echemcheck --ca [--electrons N --conc MM] FILE     chronoamperometry (Cottrell D with n and concentration in mM)
//   echemcheck --cp [--resistor | --lithium] FILE      galvanostatic steps: symmetric Na (Li) cell, or a resistor
//   echemcheck --gcd [--mass MG] FILE                  charge-discharge / self-discharge of a capacitor or battery
//   echemcheck --conductivity --thickness UM --area CM2 FILE...   conductivity of an electrolyte layer (blocking
//                                 electrodes); --cell-constant PER_CM instead of thickness and area; --bulk-arc for a
//                                 solid or polymer electrolyte (R read at the end of its arc)
//   echemcheck --macmullin --thickness UM --area CM2 --sigma0 MS_CM [--temp C] [--porosity PCT] FILE...
//                                 MacMullin number; the files are stacks of 1, 2, 3 ... layers in that order
//   echemcheck --cell-constant --standard MS_CM --temp C FILE      cell constant from a KCl standard (its value at 25 °C)
//   echemcheck --instrument --ohm R [--tolerance PCT] FILE...      instrument check on a resistor (sweep or spectrum)
//   echemcheck --impedance FILE...  the impedance fit as LibreEchem starts it (circuit chosen, checks; same as --fit)
//   echemcheck --corrosion [--ru OHM] [--ba MV --bc MV | --b MV] FILE...   Tafel, polarisation resistance, cyclic
//                                 polarisation or corrosion potential (by the file's TAG or shape)
//   echemcheck --rde [--electrons N --conc MM | --d CM2S --conc MM] FILE...   Levich and Koutecký–Levich
//   echemcheck --mott-schottky [--eps E] FILE...       flat-band potential, carrier density
//   echemcheck --kinetics [--corroding --b MV] FILE    exchange current (or icorr) from the charge-transfer resistance
//   echemcheck --simulate KEY DIR   the simulator's run of a Set up sequence, written to DIR: tafel, lpr, cycpol, corpot,
//                                 rde, mottschottky, kinetics, or an analysis page's help topic (drt, cdl, pulse, gitt, ...)
//   echemcheck --thermometers     every interface of a USB thermometer (USB 0c45:7401 to 7403), and three readings
//   --drt, --cdl, --electron-transfer, --anson, --pulse, --gitt, --arrhenius: see checkextra.cpp
//   Exit status: 0 done; 1 a file could not be read; 2 usage; 3 a result is not reportable (its values are withheld)
#include "core/xytext.h"
#include "core/clinumber.h"
#include "core/checks.h"
#include "core/corrosion.h"
#include "core/sequence.h"
#include "core/cv.h"
#include "core/measure.h"
#include "core/methods.h"
#include "core/thermometer.h"
#include "core/transients.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QDir>
#include <QTextStream>
#include <QThread>

#include <cmath>

using namespace echem;

// the modes of the analyses in extrapages (checkextra.cpp): returns the exit status, or −1 when args name none of them
int extraModes(QStringList args, QTextStream &out);

// Asks nothing of a device that is not a known sensor. (Plain ASCII: a Windows console's code page)
static int thermometers(QTextStream &out) {
    const auto usb = usbThermometers();
    const std::atomic_bool stop{false};
    const QVector<ThermoInfo> all = usb->list();
    int read = 0;
    for (const ThermoInfo &s : all) {
        out << (s.product.isEmpty() ? QStringLiteral("(no name)") : s.product) << "   0c45:" << QString::number(s.pid, 16) << ", key "
            << s.key << ", " << s.about << "\n";
        if (!isThermometer(s)) {
            out << (s.command ? "    not used: not a known thermometer's name\n" : "    not used: not the command interface\n");
            continue;
        }
        QString error;
        const auto port = usb->open(s, &error);
        if (!port) {
            out << "    " << (error.isEmpty() ? QStringLiteral("cannot be opened") : error) << "\n";
            continue;
        }
        double correction = 0;
        if (s.internal()) {
            const QByteArray r = port->askCorrection(stop);
            correction = probeCorrection(s.pid, r);
            out << "    probe correction " << correction << " deg C   (" << (r.isEmpty() ? QStringLiteral("no reply") : QString::fromLatin1(r.toHex(' '))) << ")\n";
        }
        for (int k = 0; k < 3; ++k) {
            if (k) QThread::msleep(1000);
            const QByteArray r = port->ask(stop);
            const double c = decodeThermometer(s.pid, r);
            out << "    " << (std::isfinite(c) ? QString::number(c, 'f', 2) + (s.internal() ? QStringLiteral(" deg C, the box itself") : QStringLiteral(" deg C")) : QStringLiteral("no reading")) << "   ("
                << (r.isEmpty() ? QStringLiteral("no reply") : QString::fromLatin1(r.toHex(' '))) << ")\n";
            const QVector<int> probes = probeValues(s.pid, r);
            for (int n = 0; n < probes.size(); ++n) {
                const double t = probeCelsius(n, probes[n], correction);
                out << "        probe " << n + 1 << ": " << probes[n] << " as sent"
                    << (std::isfinite(t) ? QStringLiteral(", %1 deg C").arg(t, 0, 'f', 2) : QStringLiteral(", no temperature")) << "\n";
            }
            out.flush();
            read += std::isfinite(c);
        }
    }
    if (all.isEmpty()) out << "No USB thermometer (USB 0c45:7401, 7402, 7403) found.\n";
    return read ? 0 : 1;
}

// Every option of the command line, checked before anything is read, created or opened: an option that takes a value
// and has none (at the end, before another option, or empty), one given twice, a number that is not one, too small
// to survive the unit conversion (mV -> V, um -> cm ...), a whole number that is not whole, or a mass that is not
// above 0 stops the command (exit 2) with the option named. The modes then read their options as before.
static bool checkOptions(const QStringList &args, QString *why) {
    static const QStringList numbers{"--scan-rate", "--set-current", "--dv", "--ru", "--ba", "--bc", "--b", "--electrons", "--conc",
                                     "--d", "--D", "--eps", "--area", "--thickness", "--sigma0", "--temp", "--porosity", "--standard",
                                     "--ohm", "--tolerance", "--mass", "--cs", "--qdl", "--molar-mass", "--molar-volume", "--length",
                                     "--cell-constant"};
    static const QStringList lists{"--concs", "--temps"};   // numbers separated by commas (or semicolons)
    static const QStringList texts{"--fit-export", "--export-curve", "--blank", "--geometry"};
    // read by every mode before its own options (their place does not decide the mode)
    static const QStringList globalFlags{"--summary", "--fit", "--symmetric-cell", "--lithium", "--intercept"};
    static const QStringList globalValues{"--fit-export", "--scan-rate", "--set-current", "--export-curve", "--dv"};
    // the options each mode takes (besides the ones every mode reads); a word that starts with "--" and a letter is an
    // option ("-1" is a value), and one the chosen mode does not take stops the command, named
    static const QStringList corrosion{"--ru", "--ba", "--bc", "--b", "--electrons", "--conc", "--d", "--eps", "--area", "--corroding"};
    static const QStringList steps{"--resistor", "--electrons", "--conc", "--mass"};
    static const QStringList cells{"--bulk-arc", "--thickness", "--area", "--cell-constant", "--sigma0", "--temp", "--porosity",
                                   "--standard", "--ohm", "--tolerance"};
    static const QStringList extra{"--one-line", "--gcv", "--surface", "--diffusion", "--bulk-arc", "--area", "--cs", "--electrons",
                                   "--conc", "--D", "--ru", "--qdl", "--mass", "--molar-mass", "--molar-volume", "--length",
                                   "--thickness", "--cell-constant", "--concs", "--temps", "--blank", "--geometry"};
    static const QHash<QString, QStringList> modes{
        {"--thermometers", {}}, {"--bv", {}}, {"--cv", {}}, {"--simulate", {}}, {"--impedance", {}},
        {"--corrosion", corrosion}, {"--rde", corrosion}, {"--mott-schottky", corrosion}, {"--kinetics", corrosion},
        {"--window", steps}, {"--ca", steps}, {"--cp", steps}, {"--gcd", steps},
        {"--conductivity", cells}, {"--macmullin", cells}, {"--cell-constant", cells}, {"--instrument", cells},
        {"--drt", extra}, {"--cdl", extra}, {"--electron-transfer", extra}, {"--anson", extra}, {"--pulse", extra},
        {"--gitt", extra}, {"--arrhenius", extra}};
    auto isOpt = [](const QString &w) { return w.size() > 2 && w.startsWith(QLatin1String("--")) && w[2].isLetter(); };
    QStringList seen, flagsSeen;
    bool modeSeen = false;
    QString modeName;   // empty: files only
    for (int k = 0; k < args.size(); ++k) {
        const QString &a = args[k];
        // --cell-constant as the first word (after the options every mode reads) is the mode, otherwise an option
        const bool isValue = numbers.contains(a) || lists.contains(a) || texts.contains(a);
        const bool mode = !modeSeen && !globalFlags.contains(a) && !globalValues.contains(a);
        if (mode) {
            modeSeen = true;
            if (isOpt(a) && !modes.contains(a)) return *why = a + QStringLiteral(": not an option of echemcheck"), false;
            if (isOpt(a)) modeName = a;
        } else if (isOpt(a) && !globalFlags.contains(a) && !globalValues.contains(a) && !modes.value(modeName).contains(a)) {
            return *why = modeName.isEmpty() ? a + QStringLiteral(": not an option of echemcheck")
                                             : QStringLiteral("%1: not an option of echemcheck %2").arg(a, modeName), false;
        }
        if (!isValue || (mode && a == QLatin1String("--cell-constant"))) {
            if (isOpt(a) && flagsSeen.contains(a)) return *why = a + QStringLiteral(": given twice"), false;
            if (isOpt(a)) flagsSeen << a;
            continue;
        }
        if (seen.contains(a)) return *why = a + QStringLiteral(": given twice"), false;
        seen << a;
        if (k + 1 >= args.size() || isOpt(args[k + 1])) return *why = a + QStringLiteral(": the value is missing"), false;
        if (args[k + 1].trimmed().isEmpty()) return *why = a + QStringLiteral(": the value is empty"), false;
        const QString v = args[++k];
        QStringList parts{v};
        if (lists.contains(a)) parts = v.split(v.contains(QLatin1Char(';')) ? QLatin1Char(';') : QLatin1Char(','));
        else if (texts.contains(a)) {
            if (a == QLatin1String("--export-curve") && v != QLatin1String("iv") && v != QLatin1String("it") && v != QLatin1String("et"))
                return *why = QStringLiteral("--export-curve takes iv, it or et, not \"%1\"").arg(v), false;
            if (a == QLatin1String("--geometry") && v != QLatin1String("slab") && v != QLatin1String("sphere"))
                return *why = QStringLiteral("--geometry takes slab or sphere, not \"%1\"").arg(v), false;
            continue;
        }
        for (const QString &t : parts) {
            double x = 0;
            if (!clinum::number(a, t, &x, why)) return false;
            if (x != 0 && !std::isnormal(x * 1e-6)) return *why = QStringLiteral("%1: %2 is too small to use").arg(a, t), false;
        }
        double x = 0;
        int whole = 0;
        if (a == QLatin1String("--electrons") && !clinum::integer(a, v, &whole, why, 0, 100)) return false;   // the modes' own limits
        if (a == QLatin1String("--mass") && !clinum::positive(a, v, &x, why)) return false;
    }
    return true;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList args = app.arguments().mid(1);
    if (QString why; !checkOptions(args, &why)) {
        QTextStream(stderr) << why << "\n";
        return 2;
    }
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
    bool doFit = fitEach || !exportDir.isEmpty();
    int status = 0;
    QTextStream out(stdout);
    // text exports: what the file does not say, the same for every file of the command
    XyAnswer said;
    double dvMv = kNaN;
    bool any = false;
    auto take = [&args](const char *name) {
        const int k = int(args.indexOf(QLatin1String(name)));
        if (k < 0 || k + 1 >= args.size()) return QString();
        const QString v = args[k + 1];
        args.remove(k, 2);
        return v;
    };
    QString badNumber;   // the first number option that is not a number: the command stops with it
    auto number = [&badNumber](const char *name, const QString &v) {
        double x = kNaN;
        if (badNumber.isEmpty() && !clinum::number(QLatin1String(name), v, &x, &badNumber)) x = kNaN;
        return x;
    };
    if (const QString v = take("--scan-rate"); !v.isEmpty()) said.scanRate = number("--scan-rate", v) * 1e-3, any = true;
    if (const QString v = take("--set-current"); !v.isEmpty()) said.current = number("--set-current", v) * 1e-3, any = true;
    if (const QString v = take("--export-curve"); !v.isEmpty()) {
        any = true;
        if (v == QLatin1String("iv")) said.x = XyAnswer::XPotential, said.y = XyAnswer::YCurrent;
        else if (v == QLatin1String("it")) said.x = XyAnswer::XTime, said.y = XyAnswer::YCurrent;
        else if (v == QLatin1String("et")) said.x = XyAnswer::XTime, said.y = XyAnswer::YPotential;
        else {
            QTextStream(stderr) << "--export-curve takes iv, it or et\n";
            return 2;
        }
    }
    if (const QString v = take("--dv"); !v.isEmpty()) dvMv = number("--dv", v);
    if (!badNumber.isEmpty()) {
        QTextStream(stderr) << badNumber << "\n";
        return 2;
    }
    if (any)
        for (const QString &p : args)
            if (isXyText(p)) setXyAnswer(p, said);
    if (args == QStringList{QStringLiteral("--thermometers")}) return thermometers(out);
    auto print = [&out](const Findings &f) {
        for (const Finding &x : f) {
            out << "  " << levelName(x.level) << ": " << x.text << "\n";
            if (!x.advice.isEmpty()) out << "      → " << x.advice << "\n";
        }
    };
    if (args.size() == 4 && args[0] == QLatin1String("--bv")) {
        try {
            BruceVincentInput in;
            in.before = loadImpedance(args[1], Frequencies::Optional);
            in.polarisation = loadCurve(args[2]);
            in.after = loadImpedance(args[3], Frequencies::Optional);
            if (dvMv > 0) in.dV = dvMv * 1e-3;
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
    bool invalidOption = false;
    auto option = [&args, &invalidOption](const QString &name) {   // --name VALUE, removed from args; NaN if absent
        const int k = int(args.indexOf(name));
        if (k < 0 || k + 1 >= args.size()) return kNaN;
        double v = kNaN;
        QString why;
        if (!clinum::number(name, args[k + 1], &v, &why)) {   // said once; the command stops (exit 2)
            if (!invalidOption) QTextStream(stderr) << why << "\n";
            invalidOption = true;
            v = kNaN;
        }
        args.remove(k, 2);
        return v;
    };
    auto report = [&](const Result &r, const QString &path) {
        out << QFileInfo(path).fileName() << ": " << (r.reportable() ? "REPORTABLE" : "NOT REPORTABLE") << "\n";
        if (r.reportable())
            for (const Quantity &q : r.values) out << "  " << q.name << " = " << q.value << " ± " << q.error << " " << q.unit << "\n";
        print(r.findings);
        return r.reportable() ? 0 : 3;
    };
    if (const int st = extraModes(args, out); st >= 0) return st;   // --drt, --cdl, --electron-transfer, ... (checkextra.cpp)
    // corrosion and electrode kinetics (core/corrosion.h)
    if (!args.isEmpty() && args[0] == QLatin1String("--simulate") && args.size() == 3) {   // a kinetics sequence on the simulator
        // a corrosion / kinetics key, or the help topic of an analysis page (drt, cdl, electrontransfer, pulse, ...)
        Sequence seq = kineticsSequence(args[1]);
        const int page = pageOfTopic(args[1]);
        if (seq.steps.isEmpty() && page >= 0 && (page < PageCorrosion || page > PageChargeTransfer))
            seq = defaultSequence(page);
        if (seq.steps.isEmpty()) {
            QStringList topics;
            for (int p = 0; p < PageCount; ++p)
                if (p < PageCorrosion || p > PageChargeTransfer) topics << pageTopic(p);
            out << "unknown sequence " << args[1] << " (" << kineticsKeys().join(", ") << ", " << topics.join(", ") << ")\n";
            return 2;
        }
        if (!QDir().mkpath(args[2])) {
            out << "Cannot create simulation directory.\n";
            return 1;
        }
        SimInstrument sim(seq.simCell, 1e12);
        std::atomic_bool stop{false};
        double ocp = sim.ocpNow();
        for (int k = 0; k < seq.steps.size(); ++k) {
            const SequenceStep &q = seq.steps[k];
            QVector<Point> pts;
            QString err;
            Step w = q.step;
            if (q.step.kind == Technique::Sweep && q.step.pulse == Step::NoPulse && sweepRates(q.step).size() > 1) {
                RateRun rr;   // several scan rates, one after the other into one table, as the runner does
                if (!runSweepRates(sim, q.step, ocp, [](const Point &) {}, stop, &rr, &err)) {
                    out << err << "\n";
                    return 1;
                }
                pts = rr.pts;
                if (!rr.done.isEmpty()) w.rate = rr.done.first();
                w.rates = rr.done.size() > 1 ? rr.done : QVector<double>{};
            } else if (!sim.run(q.step, ocp, [&](const Point &p) { pts << p; }, stop, &err)) {
                out << err << "\n";
                return 1;
            }
            if (q.step.kind == Technique::Ocp && !pts.isEmpty()) ocp = pts.last().v;
            if (!q.analysed) continue;
            const QString path = args[2] + QLatin1Char('/') + stepFileName(k, q);
            if (!writeDta(path, w, pts, q.step.name, ocp, QString(), sim.name(), &err)) {
                out << err << "\n";
                return 1;
            }
            out << path << "\n";
        }
        return 0;
    }
    if (!args.isEmpty() && (args[0] == QLatin1String("--corrosion") || args[0] == QLatin1String("--rde") ||
                            args[0] == QLatin1String("--mott-schottky") || args[0] == QLatin1String("--kinetics"))) {
        const QString mode = args.takeFirst();
        const double ru = option(QStringLiteral("--ru")), ba = option(QStringLiteral("--ba")), bc = option(QStringLiteral("--bc")),
                     b = option(QStringLiteral("--b")), electrons = option(QStringLiteral("--electrons")), conc = option(QStringLiteral("--conc")),
                     diff = option(QStringLiteral("--d")), eps = option(QStringLiteral("--eps")), area = option(QStringLiteral("--area"));
        const bool corroding = args.removeAll(QStringLiteral("--corroding")) > 0;
        if (args.isEmpty() || invalidOption || (std::isfinite(electrons) &&
            (electrons < 0 || electrons > 100 || electrons != std::trunc(electrons)))) return 2;
        for (const auto &arg : args) if (arg.startsWith(QStringLiteral("--"))) return 2;
        try {
            if (mode == QLatin1String("--rde")) {
                RdeInput in;
                for (const QString &p : args) in.curves << RdeCurve{loadCurve(p), kNaN};
                in.areaCm2 = area;
                in.electrons = std::isfinite(electrons) ? int(electrons) : 0;
                in.concMolL = conc * 1e-3;
                in.diffCm2s = diff;
                return report(rotatingDisc(in), args.value(0));
            }
            if (mode == QLatin1String("--mott-schottky")) {
                MsInput in;
                for (const QString &p : args) in.files << loadImpedance(p);
                in.areaCm2 = area;
                in.permittivity = eps;
                return report(mottSchottky(in), args.value(0));
            }
            int worst = 0;
            for (const QString &p : args) {
                if (mode == QLatin1String("--kinetics")) {
                    KineticsInput in;
                    in.data = loadImpedance(p);
                    in.areaCm2 = area;
                    in.corroding = corroding;
                    in.bV = b * 1e-3;
                    if (std::isfinite(electrons)) in.electrons = int(electrons);
                    in.concMolL = conc * 1e-3;
                    worst = std::max(worst, report(chargeTransfer(in), p));
                    continue;
                }
                const Curve c = loadPolarisation(p);
                const PolKind k = polKindOf(c);
                out << polKindName(k) << ": ";
                switch (k) {
                case PolKind::Tafel: worst = std::max(worst, report(tafel({c, area, std::isfinite(ru) ? ru : 0}), p)); break;
                case PolKind::Lpr: {
                    LprInput in;
                    in.curve = c;
                    in.areaCm2 = area;
                    in.ruOhm = std::isfinite(ru) ? ru : 0;
                    in.ba = ba * 1e-3;
                    in.bc = std::isfinite(bc) ? bc * 1e-3 : INFINITY;
                    in.bV = b * 1e-3;
                    worst = std::max(worst, report(polarisationResistance(in), p));
                    break;
                }
                case PolKind::Cyclic: worst = std::max(worst, report(cyclicPolarisation({c, area}), p)); break;
                default: worst = std::max(worst, report(openCircuit(c), p)); break;
                }
            }
            return worst;
        } catch (const LoadError &e) {
            out << e.message() << "\n";
            return 1;
        }
    }
    if (!args.isEmpty() && (args[0] == QLatin1String("--window") || args[0] == QLatin1String("--ca") ||
                            args[0] == QLatin1String("--cp") || args[0] == QLatin1String("--gcd"))) {
        const QString mode = args.takeFirst();
        const bool resistor = args.removeAll(QStringLiteral("--resistor")) > 0;
        const double electrons = option(QStringLiteral("--electrons")), conc = option(QStringLiteral("--conc")),
                     mass = option(QStringLiteral("--mass"));
        if (invalidOption) return 2;
        int worst = 0;
        for (const QString &p : args) {
            try {
                int st = 0;
                if (mode == QLatin1String("--window")) {
                    WindowInput in;
                    in.sweep = loadCurve(p);
                    in.metal = metalLi ? QStringLiteral("Li") : QStringLiteral("Na");
                    st = report(stabilityWindow(in), p);
                } else if (mode == QLatin1String("--ca")) {
                    CaInput in;
                    in.curve = loadTransient(p);
                    in.electrons = std::isfinite(electrons) ? int(electrons) : 0;
                    in.concMolL = conc * 1e-3;
                    st = report(chronoamperometry(in), p);
                } else if (mode == QLatin1String("--cp")) {
                    CpInput in;
                    in.curve = loadTransient(p);
                    in.cell = resistor ? CpCell::Resistor : metalLi ? CpCell::LithiumSymmetric : CpCell::SodiumSymmetric;
                    st = report(galvanostatic(in), p);
                } else {
                    GcdInput in;
                    in.curve = loadTransient(p);
                    in.massMg = mass;
                    st = report(chargeDischarge(in), p);
                }
                worst = std::max(worst, st);
            } catch (const LoadError &e) {
                out << QFileInfo(p).fileName() << ": " << e.message() << "\n";
                worst = std::max(worst, 1);
            }
        }
        return worst;
    }
    // the impedance-based methods and the instrument check
    if (!args.isEmpty() && (args[0] == QLatin1String("--conductivity") || args[0] == QLatin1String("--macmullin") ||
                            args[0] == QLatin1String("--cell-constant") || args[0] == QLatin1String("--instrument"))) {
        const QString mode = args.takeFirst();
        const bool bulkArc = args.removeAll(QStringLiteral("--bulk-arc")) > 0;
        const double thickUm = option(QStringLiteral("--thickness")), area = option(QStringLiteral("--area")),
                     k = option(QStringLiteral("--cell-constant")), sigma0 = option(QStringLiteral("--sigma0")),
                     temp = option(QStringLiteral("--temp")), poro = option(QStringLiteral("--porosity")),
                     standard = option(QStringLiteral("--standard")), ohm = option(QStringLiteral("--ohm")),
                     tol = option(QStringLiteral("--tolerance"));
        if (invalidOption) return 2;
        if (args.isEmpty()) {
            out << "no files\n";
            return 2;
        }
        try {
            if (mode == QLatin1String("--macmullin")) {
                MacMullinInput in;
                for (int n = 0; n < args.size(); ++n) in.measurements << Layered{loadImpedance(args[n], Frequencies::Optional), n + 1};
                in.layerThicknessCm = thickUm * 1e-4;
                in.areaCm2 = area;
                in.sigma0 = sigma0 * 1e-3;
                in.sigma0TempC = in.measuredTempC = std::isfinite(temp) ? temp : 25;
                if (std::isfinite(poro)) in.porosity = poro / 100;
                return report(macMullin(in), args.first());
            }
            if (mode == QLatin1String("--cell-constant")) return report(cellConstant(loadImpedance(args.first()), standard * 1e-3, temp), args.first());
            int worst = 0;
            for (const QString &p : args) {
                int st = 0;
                if (mode == QLatin1String("--conductivity")) {
                    st = report(conductivity(loadImpedance(p, Frequencies::Optional), thickUm * 1e-4, area, std::isfinite(k) ? k : 0, bulkArc), p);
                } else {   // instrument check: a sweep (every current range) or a spectrum (bandwidth)
                    const double t = std::isfinite(tol) ? tol / 100 : 0.005;
                    st = report(kindOf(p) == Kind::Impedance ? resistorCheckAc(loadImpedance(p), ohm, t) : resistorCheckDc(loadCurve(p), ohm, t), p);
                }
                worst = std::max(worst, st);
            }
            return worst;
        } catch (const LoadError &e) {
            out << e.message() << "\n";
            return 1;
        }
    }
    if (args.removeAll(QStringLiteral("--impedance")) > 0) doFit = true;
    if (args.isEmpty()) {
        out << "usage: echemcheck [--summary | --fit] FILE...\n       echemcheck --bv --symmetric-cell [--lithium] BEFORE CURVE AFTER\n       echemcheck --cv FILE...\n       echemcheck --fit-export DIR FILE...\n"
               "       echemcheck --window FILE...\n       echemcheck --ca [--electrons N --conc MM] FILE...\n"
               "       echemcheck --cp [--resistor | --lithium] FILE...\n       echemcheck --gcd [--mass MG] FILE...\n"
               "       echemcheck --conductivity (--thickness UM --area CM2 | --cell-constant PER_CM) [--bulk-arc] FILE...\n"
               "       echemcheck --macmullin --thickness UM --area CM2 --sigma0 MS_CM [--temp C] [--porosity PCT] FILE...\n"
               "       echemcheck --cell-constant --standard MS_CM --temp C FILE\n"
               "       echemcheck --instrument --ohm R [--tolerance PCT] FILE...\n       echemcheck --impedance FILE...\n"
               "       echemcheck --corrosion [--ru OHM] [--ba MV --bc MV | --b MV] FILE...\n"
               "       echemcheck --rde [--electrons N --conc MM | --d CM2S --conc MM] FILE...\n"
               "       echemcheck --mott-schottky [--eps E] FILE...\n       echemcheck --kinetics [--corroding --b MV] FILE\n"
               "       text exports (what the file does not say): --scan-rate MV_S, --export-curve iv|it|et (current-potential,\n"
               "         current-time, potential-time), --set-current MA; with --bv: --dv MV\n"
               "       echemcheck --thermometers   (the USB thermometers and three readings of each)\n"
               "       echemcheck --simulate KEY DIR   (tafel, lpr, cycpol, corpot, rde, mottschottky, kinetics, or a page topic)\n"
               "       numbers: a point or one comma as the decimal sign (0.05 or 0,05); lists (--concs, --temps): separated by\n"
               "         commas, or by semicolons when the numbers have decimal commas (0,5;1,5); anything else stops (exit 2)\n";
        return 2;
    }
    for (const QString &path : args) {
        Findings f;
        QString what;
        try {
            switch (kindOf(path)) {
            case Kind::Impedance: {
                const EisData e = loadImpedance(path, Frequencies::Optional);
                if (e.noFrequency) {
                    f << Finding{Finding::Note, QStringLiteral("No frequencies in the export."), QStringLiteral("Open the .DTA file or export the Bode panel, too.")};
                    const ArcCircle a = arcCircle(e.s);
                    const Intercept x = readIntercept(e.s);
                    f << Finding{Finding::Note, a.ok ? QStringLiteral("Resistance %1 ± %2 Ω at the high-frequency end, %3 ± %4 Ω at the arc's end.")
                                                           .arg(a.left, 0, 'g', 4).arg(a.leftErr, 0, 'g', 2).arg(a.right, 0, 'g', 4).arg(a.rightErr, 0, 'g', 2)
                                                     : QStringLiteral("Resistance %1 ± %2 Ω at the high-frequency end; %3.")
                                                           .arg(x.r, 0, 'g', 4).arg(interceptError(e, x), 0, 'g', 2).arg(a.why), {}};
                    what = QStringLiteral("impedance without frequencies, %1 points").arg(e.s.z.size());
                    break;
                }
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
