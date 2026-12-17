// Corrosion and electrode kinetics on synthetic data with known parameters, our own Gamry-style files, and runs of the
// simulator's kinetics cells through the analyses.
#include "core/corrosion.h"
#include "core/sequence.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <cmath>
#include <random>

using namespace echem;

static double value(const Result &r, const QString &name) {
    for (const Quantity &q : r.values)
        if (q.name.startsWith(name)) return q.value;
    return kNaN;
}
static QString dump(const Result &r) {
    QString s;
    for (const Finding &f : r.findings) s += levelName(f.level) + ": " + f.text + "\n";
    for (const Quantity &q : r.values) s += QStringLiteral("%1 = %2 ± %3 %4\n").arg(q.name).arg(q.value).arg(q.error).arg(q.unit);
    return s;
}
static constexpr double kPi = 3.14159265358979323846;

// Butler–Volmer corroding electrode behind Ru: the applied potential for each electrode potential
static Curve bvSweep(double from, double to, double step, double ecorr, double icorr, double ba, double bc, double ru, double rate,
                     unsigned seed = 1) {
    std::mt19937 rng(seed);
    std::normal_distribution<double> noise(0, 1);
    Curve c;
    const int n = int(std::round((to - from) / step));
    for (int k = 0; k <= n; ++k) {
        const double e = from + (to - from) * k / n, eta = e - ecorr;
        const double i = icorr * (std::pow(10, eta / ba) - std::pow(10, -eta / bc)) * (1 + 0.003 * noise(rng));
        c.t << k * step / rate;
        c.v << e + i * ru;
        c.i << i;
    }
    c.scanRate = rate;
    c.meta.areaCm2 = 1;
    return c;
}

// runs a sequence's steps on the simulator as the runner does (vs-OCP potentials against the last rest), writing each
// analysed step's file; returns the paths
// area > 0: every step gets the cell's area, as the GUI runner does
static QStringList runSequence(Sequence seq, const QString &dir, double area = 0) {
    if (area > 0)
        for (SequenceStep &q : seq.steps) q.step.areaCm2 = area;
    SimInstrument sim(seq.simCell, 1e12);
    std::atomic_bool stop{false};
    double ocp = sim.ocpNow();
    QStringList out;
    for (int k = 0; k < seq.steps.size(); ++k) {
        const SequenceStep &q = seq.steps[k];
        QVector<Point> pts;
        QString err;
        if (!sim.run(q.step, ocp, [&](const Point &p) { pts << p; }, stop, &err)) return {};
        if (q.step.kind == Technique::Ocp && !pts.isEmpty()) ocp = pts.last().v;
        if (!q.analysed) continue;
        const QString path = dir + "/" + stepFileName(k, q);
        if (!writeDta(path, q.step, pts, q.step.name, ocp, QString(), sim.name(), &err)) return {};
        out << path;
    }
    return out;
}

class TestCorrosion : public QObject {
    Q_OBJECT
private slots:
    void rateFormula() {
        // ASTM G102: 1 µA/cm² of iron (EW 27.92, 7.87 g/cm³) is 11.6 µm/year
        QVERIFY(std::abs(corrosionRate(1e-6, 27.92, 7.87) - 3.27e-3 * 27.92 / 7.87) < 1e-12);
        QVERIFY(std::abs(corrosionRate(1e-6, 27.92, 7.87) - 0.0116) < 0.0002);
        QVERIFY(std::abs(sternGeary(0.12, 0.12) - 0.12 / (2 * std::log(10.0))) < 1e-12);
        QVERIFY(std::abs(sternGeary(0.06, INFINITY) - 0.06 / std::log(10.0)) < 1e-12);
    }

    void tafelRecovers() {
        const Curve c = bvSweep(-0.70, -0.20, 0.001, -0.45, 5e-6, 0.070, 0.120, 2.0, 1.667e-4);
        TafelDetail d;
        const Result r = tafel({c, 1.0, 2.0, 55.845 / 2, 7.86}, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(std::abs(d.icorr / 5e-6 - 1) < 0.05, qPrintable(dump(r)));
        QVERIFY2(std::abs(d.ba - 0.070) < 0.004 && std::abs(d.bc - 0.120) < 0.006, qPrintable(dump(r)));
        QVERIFY(std::abs(d.ecorr + 0.45) < 0.002);
        QVERIFY2(d.anodic.ok && d.cathodic.ok && d.anodic.decades >= 1, qPrintable(dump(r)));
        QVERIFY2(std::abs(d.icorrT / 5e-6 - 1) < 0.25, qPrintable(dump(r)));
        QVERIFY(std::abs(value(r, "Corrosion rate") - corrosionRate(d.icorr, 55.845 / 2, 7.86)) < 1e-9);
        // without the iR correction the slopes come out larger: a note says so
        const Result r2 = tafel({c, 1.0, 0, kNaN, kNaN});
        bool noted = false;
        for (const Finding &f : r2.findings) noted |= f.text.startsWith(QStringLiteral("No ohmic correction"));
        QVERIFY(noted);
        // a fast scan is warned about
        Curve fast = c;
        fast.scanRate = 0.01;
        bool warned = false;
        for (const Finding &f : tafel({fast, 1.0, 2.0}).findings) warned |= f.level == Finding::Warning && f.text.contains("scan rate");
        QVERIFY(warned);
        // a scan that never passes Ecorr stops
        const Curve anodic = bvSweep(-0.40, -0.20, 0.001, -0.45, 5e-6, 0.070, 0.120, 0, 1.667e-4);
        QVERIFY(!tafel({anodic, 1.0}).reportable());
    }

    void lprRecovers() {
        const Curve c = bvSweep(-0.48, -0.42, 0.0005, -0.45, 5e-6, 0.070, 0.120, 2.0, 1.667e-4);
        LprInput in;
        in.curve = c;
        in.areaCm2 = 1;
        in.ruOhm = 2;
        in.ba = 0.070;
        in.bc = 0.120;
        LprDetail d;
        const Result r = polarisationResistance(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        const double b = sternGeary(0.070, 0.120);
        QVERIFY2(std::abs(d.rp / (b / 5e-6) - 1) < 0.03, qPrintable(dump(r)));
        QVERIFY2(std::abs(d.icorr / 5e-6 - 1) < 0.03, qPrintable(dump(r)));
        // without B: Rp only, no icorr
        in.ba = kNaN;
        const Result r2 = polarisationResistance(in);
        QVERIFY(r2.reportable() && !std::isfinite(value(r2, "Corrosion current")));
    }

    void cyclicFromSimulator() {
        QTemporaryDir dir;
        const QStringList files = runSequence(kineticsSequence(QStringLiteral("cycpol")), dir.path());
        QCOMPARE(files.size(), 1);
        const Curve c = loadPolarisation(files[0]);
        QCOMPARE(polKindOf(c), PolKind::Cyclic);
        CycPolDetail d;
        const Result r = cyclicPolarisation({c, kNaN, 1e-4}, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(std::abs(d.ebreak - 0.35) < 0.03, qPrintable(dump(r)));
        QVERIFY2(std::abs(d.erp - 0.05) < 0.03, qPrintable(dump(r)));
        QVERIFY2(d.passive && d.ipass > 3e-7 && d.ipass < 3e-6, qPrintable(dump(r)));
        QVERIFY(d.positiveHysteresis && d.loopArea > 0);
    }

    void openCircuitSettles() {
        Curve c;
        std::mt19937 rng(5);
        std::normal_distribution<double> noise(0, 2e-5);
        for (int k = 0; k <= 720; ++k) {
            const double t = 5.0 * k;
            c.t << t, c.v << -0.45 + 0.03 * std::exp(-t / 900) + noise(rng), c.i << 0;
        }
        OcpDetail d;
        const Result r = openCircuit(c, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(std::abs(d.einf + 0.45) < 0.001 && std::abs(d.tau / 900 - 1) < 0.05, qPrintable(dump(r)));
        QVERIFY(std::abs(d.eFinal - (-0.45 + 0.03 * std::exp(-3420.0 / 900))) < 0.002);
        // a short, still-drifting record is warned about
        Curve s;
        for (int k = 0; k < 60; ++k) s.t << k * 5.0, s.v << -0.45 + 0.03 * std::exp(-k * 5.0 / 900), s.i << 0;
        bool warned = false;
        for (const Finding &f : openCircuit(s).findings) warned |= f.level == Finding::Warning && f.text.contains("drift");
        QVERIFY(warned);
    }

    void levichAndKouteckyLevich() {
        // a quasi-reversible oxidation: 1 mM, D 7e-6 cm²/s, ν 0.01 cm²/s, k0 0.002 cm/s, E0 0.25 V, 0.196 cm²
        const double F = 96485.33212, f = F / (8.314462618 * 298.15), A = 0.196, C = 1e-6, D = 7e-6, nu = 0.01, k0 = 0.002, e0 = 0.25;
        RdeInput in;
        for (double rpm : {400.0, 900.0, 1600.0, 2500.0, 3600.0}) {
            const double m = 0.620 * std::pow(D, 2.0 / 3) * std::sqrt(2 * kPi * rpm / 60) * std::pow(nu, -1.0 / 6);
            Curve c;
            for (int k = 0; k <= 350; ++k) {
                const double e = 0.002 * k, kf = k0 * std::exp(0.5 * f * (e - e0)), kb = k0 * std::exp(-0.5 * f * (e - e0));
                c.t << k * 0.2, c.v << e, c.i << F * A * C * kf / (1 + kf / m + kb / m);
            }
            in.curves << RdeCurve{c, rpm};
        }
        in.areaCm2 = A;
        in.electrons = 1;
        in.concMolL = 1e-3;
        in.nuCm2s = nu;
        RdeDetail d;
        const Result r = rotatingDisc(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(std::abs(d.d / D - 1) < 0.03, qPrintable(dump(r)));
        // with D known, n from Koutecký–Levich
        in.diffCm2s = D;
        const Result r2 = rotatingDisc(in, &d);
        QVERIFY2(std::abs(d.nKl - 1) < 0.1 && std::isfinite(d.ik), qPrintable(dump(r2)));
        // the kinetic current at the K–L potential: 1/ik = (1 + kb/kf)/(nFAC·kf) here (the intercept of the K–L line)
        const double kf = k0 * std::exp(0.5 * f * (d.klPotential - e0));
        QVERIFY2(std::abs(d.ik / (F * A * C * kf) - 1) < 0.15, qPrintable(dump(r2)));
        // one rate only stops
        RdeInput one = in;
        one.curves.resize(1);
        QVERIFY(!rotatingDisc(one).reportable());
    }

    void mottSchottkyRecovers() {
        // n-type, Efb −0.5 V, ND 1e19 cm⁻³, ε 30, 1 cm², at 1 kHz with 20 Ω in series
        const double q = 1.602176634e-19, eps0 = 8.8541878128e-14, kT = 8.314462618 * 298.15 / 96485.33212;
        EisData e;
        e.meta.areaCm2 = 1;
        for (int k = 0; k <= 28; ++k) {
            const double v = -0.4 + 0.05 * k;
            const double csc = std::sqrt(q * 30 * eps0 * 1e19 / (2 * (v + 0.5 - kT)));
            e.s.freq << 1000;
            e.s.z << cplx(20, -1 / (2 * kPi * 1000 * csc));
            e.vdc << v;
        }
        MsInput in;
        in.files << e;
        in.permittivity = 30;
        MsDetail d;
        const Result r = mottSchottky(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(std::abs(value(r, "Flat-band") + 0.5) < 0.005, qPrintable(dump(r)));
        QVERIFY2(std::abs(value(r, "Donor density") / 1e19 - 1) < 0.02, qPrintable(dump(r)));
        // p-type: negative slope
        EisData p = e;
        for (int k = 0; k < p.vdc.size(); ++k) p.vdc[k] = -p.vdc[k];
        in.files = {p};
        const Result rp = mottSchottky(in, &d);
        QVERIFY(rp.reportable() && !d.series[d.main].nType && std::abs(value(rp, "Flat-band") - 0.5) < 0.005);
    }

    void flatMottSchottkyAndHighInitialCurrent() {
        MsInput input;
        EisData eis;
        for (int k = 0; k < 15; ++k) {
            eis.vdc << k * 0.04;
            eis.s.freq << 1000;
            eis.s.z << cplx(10, -400);
        }
        input.files << eis;
        QVERIFY(!mottSchottky(input).reportable());
        input.files[0].s.freq.fill(0);
        QVERIFY(!mottSchottky(input).reportable());
        CycPolInput cyclic;
        cyclic.areaCm2 = 1;
        for (int k = 0; k <= 60; ++k) {
            cyclic.curve.t << k;
            cyclic.curve.v << 0.001 * std::min(k, 60 - k);
            cyclic.curve.i << 0.01;
        }
        QVERIFY(!cyclicPolarisation(cyclic).reportable());
        QVERIFY(std::isnan(sternGeary(0.1, kNaN)));
    }

    void exchangeCurrent() {
        // Randles: R0 10 Ω, Rct 100 Ω, Q 1e-5, n 0.9 on 0.5 cm²
        const Circuit c(QStringLiteral("R0-p(R1,Q1)"));
        EisData e;
        std::mt19937 rng(2);
        std::normal_distribution<double> noise(0, 0.002);
        for (int k = 0; k <= 60; ++k) {
            const double fr = 1e5 * std::pow(10, -k / 10.0);
            const cplx z = c.impedance(fr, {10, 100, 1e-5, 0.9});
            e.s.freq << fr, e.s.z << cplx(z.real() * (1 + noise(rng)), z.imag() * (1 + noise(rng)));
        }
        e.vacRms = 0.01;
        KineticsInput in;
        in.data = e;
        in.areaCm2 = 0.5;
        KineticsDetail d;
        const Result r = chargeTransfer(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        const double j0 = 8.314462618 * 298.15 / (96485.33212 * 100) / 0.5;
        QVERIFY2(std::abs(value(r, "Exchange current") / (j0 * 1e6) - 1) < 0.02, qPrintable(dump(r)));   // µA/cm²
        // corroding: icorr = B/Rp
        in.corroding = true;
        in.bV = 0.026;
        const Result rc = chargeTransfer(in);
        QVERIFY(std::abs(value(rc, "Corrosion current") / (0.026 / 50 * 1e6) - 1) < 0.02);
    }

    void ownFiles() {
        QTemporaryDir dir;
        // a CORPOT file without a current column (as Gamry writes it)
        const QString corpot = dir.path() + "/corpot.DTA";
        {
            QFile f(corpot);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QTextStream o(&f);
            o << "EXPLAIN\r\nTAG\tCORPOT\r\nTITLE\tLABEL\tOpen Circuit Potential\tTest &Identifier\r\n";
            o << "CURVE\tTABLE\r\n\tPt\tT\tVf\tVm\tAch\tOver\r\n\t#\ts\tV vs. Ref.\tV\tV\tbits\r\n";
            for (int k = 0; k < 200; ++k) o << "\t" << k << "\t" << k * 5 << "\t" << -0.45 + 0.03 * std::exp(-k * 5 / 300.0) << "\t0\t0\t...........\r\n";
        }
        const Curve oc = loadPolarisation(corpot);
        QCOMPARE(polKindOf(oc), PolKind::Ocp);
        QCOMPARE(oc.t.size(), 200);
        QVERIFY(openCircuit(oc).reportable());
        // a time-potential CSV
        const QString csv = dir.path() + "/ocp.csv";
        {
            QFile f(csv);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QTextStream o(&f);
            o << "Time (s),E (V)\n";
            for (int k = 0; k < 100; ++k) o << k * 10 << "," << -0.3 + 0.001 * std::exp(-k / 20.0) << "\n";
        }
        QCOMPARE(loadPolarisation(csv).t.size(), 100);
        // our Tafel file: TAG and the rotation of an RDE sweep come back
        Step st;
        st.kind = Technique::Sweep;
        st.lsv = true;
        st.tag = QStringLiteral("TAFEL");
        st.rpm = 1600;
        QVector<Point> pts;
        const Curve c = bvSweep(-0.70, -0.20, 0.002, -0.45, 5e-6, 0.070, 0.120, 0, 1.667e-4);
        for (int k = 0; k < c.t.size(); ++k) {
            Point p;
            p.t = c.t[k], p.v = c.v[k], p.i = c.i[k], p.range = 6;
            pts << p;
        }
        const QString tf = dir.path() + "/tafel 1600rpm.DTA";
        QString err;
        QVERIFY(writeDta(tf, st, pts, QStringLiteral("t"), -0.45, QString(), QStringLiteral("test"), &err));
        const Curve back = loadPolarisation(tf);
        QCOMPARE(back.meta.experiment, QStringLiteral("TAFEL"));
        QCOMPARE(polKindOf(back), PolKind::Tafel);
        QCOMPARE(rotationOf(back), 1600.0);
        QVERIFY(tafel({back, 1.0}).reportable());
    }

    // the simulator's runs land in the analyses with the cell's own parameters
    void simulatorRuns() {
        QTemporaryDir dir;
        {   // Tafel: icorr 5 µA/cm², βa 70, βc 120 mV/decade, Ru 2 Ω; on a cell of 1.131 cm² as in the GUI
            const QStringList f = runSequence(kineticsSequence(QStringLiteral("tafel")), dir.path(), 1.131);
            QCOMPARE(f.size(), 1);
            const Curve c = loadPolarisation(f[0]);
            QCOMPARE(polKindOf(c), PolKind::Tafel);
            TafelDetail d;
            const Result r = tafel({c, kNaN, 2.0}, &d);
            QVERIFY2(r.reportable() && std::abs(d.icorr / 5e-6 - 1) < 0.05 && std::abs(d.ba - 0.07) < 0.01 && std::abs(d.bc - 0.12) < 0.015,
                     qPrintable(dump(r)));
        }
        {   // polarisation resistance: Rp = B/icorr
            const QStringList f = runSequence(kineticsSequence(QStringLiteral("lpr")), dir.path());
            const Curve c = loadPolarisation(f.value(0));
            QCOMPARE(polKindOf(c), PolKind::Lpr);
            LprInput in;
            in.curve = c;
            in.ruOhm = 2;
            in.ba = 0.07;
            in.bc = 0.12;
            LprDetail d;
            const Result r = polarisationResistance(in, &d);
            QVERIFY2(r.reportable() && std::abs(d.icorr / 5e-6 - 1) < 0.15, qPrintable(dump(r)));
        }
        {   // corrosion potential
            const QStringList f = runSequence(kineticsSequence(QStringLiteral("corpot")), dir.path());
            const Curve c = loadPolarisation(f.value(0));
            QCOMPARE(polKindOf(c), PolKind::Ocp);
            OcpDetail d;
            const Result r = openCircuit(c, &d);
            QVERIFY2(r.reportable() && std::abs(d.eFinal + 0.45) < 0.005, qPrintable(dump(r)));
        }
        {   // rotating disc: five files with their rotation rates
            const QStringList f = runSequence(kineticsSequence(QStringLiteral("rde")), dir.path(), 1.131);
            QCOMPARE(f.size(), 5);
            RdeInput in;
            for (const QString &p : f) in.curves << RdeCurve{loadCurve(p), kNaN};
            in.electrons = 1;
            in.concMolL = 1e-3;
            RdeDetail d;
            const Result r = rotatingDisc(in, &d);
            QVERIFY2(r.reportable() && std::abs(d.d / 7e-6 - 1) < 0.08, qPrintable(dump(r)));
        }
        {   // Mott–Schottky: one file, three frequencies
            const QStringList f = runSequence(kineticsSequence(QStringLiteral("mottschottky")), dir.path(), 1.131);
            QCOMPARE(f.size(), 1);
            MsInput in;
            in.files << loadImpedance(f[0]);
            in.permittivity = 30;
            MsDetail d;
            const Result r = mottSchottky(in, &d);
            QVERIFY2(r.reportable() && std::abs(value(r, "Flat-band") + 0.5) < 0.04 && std::abs(value(r, "Donor") / 1e19 - 1) < 0.15,
                     qPrintable(dump(r)));
            QVERIFY(d.series.size() == 3);
        }
        {   // charge transfer at Ecorr: Rp = B/icorr, so icorr comes back with B
            const QStringList f = runSequence(kineticsSequence(QStringLiteral("kinetics")), dir.path(), 1.131);
            KineticsInput in;
            in.data = loadImpedance(f.value(0));
            in.corroding = true;
            in.bV = sternGeary(0.07, 0.12);
            const Result r = chargeTransfer(in);
            QVERIFY2(r.reportable() && std::abs(value(r, "Corrosion current") / 5 - 1) < 0.1, qPrintable(dump(r)));
        }
    }
};

QTEST_GUILESS_MAIN(TestCorrosion)
#include "test_corrosion.moc"
