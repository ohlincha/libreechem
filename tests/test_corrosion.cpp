// Corrosion and electrode kinetics on synthetic data with known parameters, our own Gamry-style files, and runs of the
// simulator's kinetics cells through the analyses.
#include "core/corrosion.h"
#include "core/sequence.h"
#include "cycpolsim.h"
#include "polcurves.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <cmath>
#include <random>
#include "core/samerandom.h"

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
    echem::Normal noise(0, 1);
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

    // ---- calculated curves of known answers (steel in NaCl or H2SO4) where the plain equation does not hold everywhere
    static Quantity quantity(const Result &r, const QString &name) {
        for (const Quantity &q : r.values)
            if (q.name.startsWith(name)) return q;
        return Quantity{name, QString(), kNaN, 0};
    }
    static bool says(const Result &r, const QString &text) {
        for (const Finding &f : r.findings)
            if (f.text.contains(text)) return true;
        return false;
    }
    void cathodicPositiveIsTurnedRound() {
        PolModel m;
        m.ea = 0, m.ba = m.bc = 0.120, m.us = true;
        for (bool down : {false, true}) {
            m.down = down;
            TafelDetail d;
            const Result r = tafel({m.curve(), 1.0}, &d);
            QVERIFY2(r.reportable() && std::abs(d.icorr / 10e-6 - 1) < 0.02 && std::abs(d.ba - 0.12) < 0.002, qPrintable(dump(r)));
            QVERIFY2(says(r, "cathodic current as positive"), qPrintable(dump(r)));
            QVERIFY(d.j[down ? 0 : d.j.size() - 1] > 0);
        }
        // with a cell resistance the correction has the right sign, too
        m.ru = 20;
        const Result r = tafel({m.curve(), 1.0, 20.0});
        QVERIFY2(std::abs(quantity(r, "Anodic").value - 120) < 2, qPrintable(dump(r)));
        // the polarisation resistance of the same metal
        m.from = -0.02, m.to = 0.02;
        LprInput in{m.curve(), 1.0, 20.0};
        in.bV = 0.026;
        LprDetail d;
        const Result l = polarisationResistance(in, &d);
        QVERIFY2(l.reportable() && std::abs(d.rp / m.rp() - 1) < 0.01 && says(l, "cathodic current as positive"), qPrintable(dump(l)));
        // the usual convention: not a word
        m.us = false;
        QVERIFY(!says(tafel({m.curve(), 1.0, 20.0}), "cathodic current as positive"));
    }
    void passivatingAnode() {
        PolModel m;
        m.ba = 0.060, m.epass = m.ea + 0.070, m.ipass = 5e-6, m.wpass = 0.005, m.noise = 0.003;
        TafelDetail d;
        const Result r = tafel({m.curve(), 1.0}, &d);
        QVERIFY2(r.reportable() && says(r, "passivates"), qPrintable(dump(r)));
        QVERIFY2(std::abs(d.icorr / m.icorr() - 1) < 0.05 && std::abs(d.ecorr - m.ecorr()) < 0.001, qPrintable(dump(r)));
        QVERIFY2(std::abs(d.ba - 0.060) < 0.006 && std::abs(d.bc - 0.120) < 0.005, qPrintable(dump(r)));
        // passive from the start: icorr is the passive current, no anodic slope is given
        m.epass = m.ea - 0.2;
        const Result p = tafel({m.curve(), 1.0}, &d);
        QVERIFY2(p.reportable() && std::abs(d.icorr / m.icorr() - 1) < 0.05 && std::abs(d.bc - 0.120) < 0.005, qPrintable(dump(p)));
        QVERIFY2(!std::isfinite(quantity(p, "Anodic").value) && says(p, "passive"), qPrintable(dump(p)));
        QVERIFY2(std::abs(quantity(p, "Rp").value / m.rp() - 1) < 0.05, qPrintable(dump(p)));
    }
    // active, passive, then transpassive above the active peak: the fall in between is still a passivation
    void transpassiveKeepsThePassivation() {
        for (double noise : {0.0, 0.01, 0.05})
            for (double last : {0.7, 1.4}) {   // ends in the passive range, or beyond the active peak
                PolModel m;
                m.ea = -0.5, m.i0 = 1e-4, m.ba = 0.060, m.bc = 0.120, m.epass = m.ea + 0.12, m.ipass = 1e-5;
                m.from = -0.25, m.to = last, m.step = 0.002, m.noise = noise;
                Curve c = m.curve();
                for (int k = 0; k < c.v.size(); ++k) c.i[k] += 1e-5 * std::pow(10, (c.v[k] - (m.ea + 0.9)) / 0.1);
                TafelDetail d;
                const Result r = tafel({c, 1.0, 0, 27.92, 7.87}, &d);
                bool passive = false, rises = false;
                for (const Finding &f : r.findings) passive |= f.text.contains("passivates"), rises |= f.text.contains("rises again");
                QVERIFY2(passive && !rises, qPrintable(QString("%1 %2").arg(noise).arg(last)));
                QVERIFY2(d.fitAbove < 0.12, qPrintable(QString::number(d.fitAbove)));
                QVERIFY2(std::abs(d.icorr / m.icorr() - 1) < 0.08, qPrintable(QString::number(d.icorr / m.icorr())));
            }
    }
    // one low point on an active branch is no passivation
    void oneLowPointIsNotPassive() {
        PolModel m;
        m.step = 0.005;
        Curve c = m.curve();
        c.i[80] *= 0.3;
        for (const Finding &f : tafel({c, 1.0, 0, 27.92, 7.87}).findings) QVERIFY(!f.text.contains("passivates"));
    }
    // the cell resistance is not entered: the ± covers what it does to the values; without a resistance it stays small
    void unknownResistanceIsInTheUncertainty() {
        for (double ru : {0.0, 60.0}) {
            PolModel m;
            m.i0 = 1e-5, m.ru = ru, m.noise = 0.01, m.from = -0.15, m.to = 0.15;
            TafelDetail d;
            tafel({m.curve(), 1.0, 0, 27.92, 7.87}, &d);
            QVERIFY(d.bvOk);
            QVERIFY2(std::abs(d.ba - m.ba) < 2.5 * d.baErr, qPrintable(QString("%1 ± %2").arg(d.ba).arg(d.baErr)));
            QVERIFY2(std::abs(d.icorr - m.icorr()) < 2.5 * d.icorrErr, qPrintable(QString("%1 ± %2").arg(d.icorr).arg(d.icorrErr)));
            if (!ru) QVERIFY2(d.baErr < 0.08 * d.ba, qPrintable(QString::number(d.baErr / d.ba)));
        }
    }
    // files with the cathodic current positive: the cyclic polarisation, also one that starts at Ecorr, and a long scan
    void usSignOfLongAndCyclicScans() {
        PolModel m;
        m.epass = m.ea - 0.1, m.ipass = 1e-6, m.bc = 0.1, m.step = 0.002, m.to = 0.9;
        for (double from : {-0.1, 0.0, 0.01}) {
            m.from = from;
            Curve up = m.curve(), c = up;
            const double pit = m.ecorr() + 0.6;
            for (int k = 0; k < c.v.size(); ++k) c.i[k] += c.v[k] > pit ? 1e-6 * std::pow(10, (c.v[k] - pit) / 0.05) : 0;
            const int n = int(c.v.size());
            for (int k = n - 2; k > 0; --k) c.v << c.v[k], c.i << c.i[k] * (c.v[k] > pit - 0.2 ? 1.5 : 0.9), c.t << c.t.last() + 1;
            Curve us = c;
            for (double &i : us.i) i = -i;
            CycPolInput a, b;
            a.curve = c, b.curve = us, a.areaCm2 = b.areaCm2 = 1;
            CycPolDetail da, db;
            const Result ra = cyclicPolarisation(a, &da), rb = cyclicPolarisation(b, &db);
            bool ta = false, tb = false;
            for (const Finding &f : ra.findings) ta |= f.text.contains("turned round");
            for (const Finding &f : rb.findings) tb |= f.text.contains("turned round");
            QVERIFY2(!ta && tb, qPrintable(QString::number(from)));
            QVERIFY(std::isfinite(da.ebreak) && da.passive && db.passive);
            QCOMPARE(db.ebreak, da.ebreak); QCOMPARE(db.ipass, da.ipass); QCOMPARE(db.erp, da.erp);
        }
        for (double past : {0.03, 0.05}) {   // started above Ecorr and reversed soon after the breakdown
            Curve c;
            for (int k = 0, n = int(std::lround((0.74 + past) / 0.001)); k <= 2 * n; ++k) {
                const double e = -0.19 + 0.001 * std::min(k, 2 * n - k), top = 0.55 + past;
                double j = 2e-6 * (1 - std::pow(10, -(e + 0.2) / 0.1));
                if (k <= n ? e > 0.55 : e > 0.1) j += 5e-3 * (k <= n ? (e - 0.55) / past : (e - 0.1) / (top - 0.1));
                c.t << k, c.v << e, c.i << -j;
            }
            CycPolInput in;
            in.curve = c, in.areaCm2 = 1;
            CycPolDetail d;
            cyclicPolarisation(in, &d);
            QVERIFY(std::abs(d.ebreak - 0.55) < 0.01 && std::abs(d.ipass - 2e-6) < 2e-7);
        }
        PolModel t;
        t.from = -0.1, t.to = 0.9, t.epass = t.ea + 0.12, t.ipass = 1e-5, t.us = true;
        TafelDetail d;
        tafel({t.curve(), 1.0, 0, 27.92, 7.87}, &d);
        QVERIFY(std::isfinite(d.ecorr0) && std::abs(d.ecorr0 - t.ecorr()) < 0.003);
        for (double e : {-0.35, -0.02}) {   // a scan of the cathodic side alone in the usual convention stays as it is
            PolModel k;
            k.from = e, k.to = e + 0.3 > 0 ? -0.001 : -0.05, k.jlim = 1e-4, k.step = 0.0005;
            CycPolInput in;
            in.curve = k.curve();
            for (const Finding &f : cyclicPolarisation(in).findings) QVERIFY(!f.text.contains("turned round"));
        }
    }
    void diffusionLimitedCathode() {
        PolModel m;   // oxygen reduction limited by diffusion, then hydrogen evolution
        m.i0 = 30e-6, m.jlim = 30e-6, m.eher = m.ea - 0.21, m.iher = 60e-6, m.noise = 0.003;
        TafelDetail d;
        const Result r = tafel({m.curve(), 1.0}, &d);
        QVERIFY2(r.reportable() && says(r, "diffusion") && says(r, "hydrogen"), qPrintable(dump(r)));
        QVERIFY2(std::abs(d.icorr / m.icorr() - 1) < 0.08 && std::abs(d.ba - 0.070) < 0.004, qPrintable(dump(r)));
        QVERIFY2(std::abs(quantity(r, "Rp").value / m.rp() - 1) < 0.05, qPrintable(dump(r)));
        QVERIFY2(std::isinf(d.bc) || (d.bc > 0.08 && d.bc < 0.18), qPrintable(dump(r)));
        // coarse steps, Ecorr between them
        m.iher = 0, m.step = 0.025, m.noise = 0, m.i0 = 60e-6;
        m.from = -0.262, m.to = 0.238;
        const Result c = tafel({m.curve(), 1.0}, &d);
        QVERIFY2(c.reportable() && says(c, "diffusion") && std::abs(d.icorr / m.icorr() - 1) < 0.08, qPrintable(dump(c)));
    }
    void lprFromNoisyCurrent() {
        // Rp 100 kΩ·cm², ±10 mV, noise of half the current's spread: the mean of many scans is the true value
        PolModel m;
        m.ba = m.bc = 0.120, m.i0 = 0.26e-6, m.from = -0.0302, m.to = 0.0298;
        double sum = 0;
        int in1 = 0, in2 = 0;
        const int N = 200;
        for (int k = 0; k < N; ++k) {
            m.seed = 100 + k, m.noise = 0;
            Curve c = m.curve();
            std::mt19937 g(k);
            echem::Normal n(0, 30e-9);
            for (double &i : c.i) i += n(g);
            LprDetail d;
            polarisationResistance({c, 1.0}, &d);
            sum += 1 / d.rp;
            in1 += std::abs(d.rp - m.rp()) < d.rpErr;
            in2 += std::abs(d.rp - m.rp()) < 2 * d.rpErr;
        }
        QVERIFY2(std::abs(sum / N * m.rp() - 1) < 0.04, qPrintable(QString::number(sum / N * m.rp())));
        QVERIFY2(in1 > 0.58 * N && in2 > 0.88 * N, qPrintable(QStringLiteral("%1 %2").arg(in1).arg(in2)));
    }
    void ecorrFromNoisyCrossing() {
        PolModel m;
        m.ea = 0, m.ba = m.bc = 0.120, m.from = -0.020, m.to = 0.020;
        // the last point zero, or a spike of the wrong sign
        for (double last : {0.0, -5e-6}) {
            Curve c = m.curve();
            c.i.last() = last;
            LprDetail d;
            polarisationResistance({c, 1.0}, &d);
            QVERIFY2(std::abs(d.ecorr) < 0.0005, qPrintable(QString::number(d.ecorr)));
        }
        // noise around the crossing: no bias towards the start of the scan, and an uncertainty that covers the error
        double sum = 0;
        int in2 = 0;
        const int N = 200;
        for (int k = 0; k < N; ++k) {
            m.noise = 0.1, m.seed = 500 + k, m.down = k % 2;
            LprDetail d;
            const Result r = polarisationResistance({m.curve(), 1.0}, &d);
            const Quantity e = quantity(r, "Corrosion potential");
            QVERIFY(e.error > 0);
            sum += e.value * (m.down ? -1 : 1);
            in2 += std::abs(e.value) < 2 * e.error;
        }
        QVERIFY2(std::abs(sum / N) < 0.0002 && in2 > 0.88 * N, qPrintable(QStringLiteral("%1 %2").arg(sum / N).arg(in2)));
    }
    void tafelLinesStartPastTheReverseReaction() {
        PolModel m;
        m.ba = m.bc = 0.120;
        for (double s : {0.25, 0.15}) {
            m.from = -s, m.to = s;
            TafelDetail d;
            const Result r = tafel({m.curve(), 1.0}, &d);
            QVERIFY2(!d.anodic.ok || std::abs(d.anodic.slope - 0.120) < 0.004, qPrintable(dump(r)));
            QVERIFY2(!std::isfinite(d.icorrT) || std::abs(d.icorrT / 10e-6 - 1) < 0.05, qPrintable(dump(r)));
            QVERIFY2(std::abs(d.icorr / 10e-6 - 1) < 0.01 && quantity(r, "Corrosion current").error / d.icorr / 1e6 < 0.03, qPrintable(dump(r)));
            QVERIFY(s < 0.2 || std::isfinite(d.icorrT));
        }
    }

    void uncertaintiesOfTheTafelLines() {
        // passivation: 0.8.1 fell back to the lines and gave ± 0 for icorr, Ecorr and the corrosion rate
        PolModel m;
        m.ba = 0.112, m.bc = 0.143, m.i0 = 5e-7, m.epass = m.ea + 0.120, m.ipass = 5e-7, m.noise = 0.01, m.step = 0.0005;
        const Result r = tafel({m.curve(), 1.0, 0, 27.92, 7.87});
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        for (const char *n : {"Corrosion current", "Corrosion potential", "Corrosion rate", "Rp"}) QVERIFY2(quantity(r, n).error > 0, n);
        QVERIFY2(std::abs(quantity(r, "Corrosion potential").value - m.ecorr()) < 3 * quantity(r, "Corrosion potential").error, qPrintable(dump(r)));
        // slopes steeper than the fit allows: the lines alone, with their own uncertainties
        int in1 = 0, in2 = 0;
        const int N = 60;
        for (int k = 0; k < N; ++k) {
            PolModel s;
            s.ba = s.bc = 0.0097, s.from = -0.12, s.to = 0.12, s.noise = 0.05, s.step = 0.0005, s.seed = 40 + k;
            TafelDetail d;
            const Result l = tafel({s.curve(), 1.0, 0, 27.92, 7.87}, &d);
            QVERIFY2(!d.bvOk && l.reportable() && says(l, "Tafel lines alone"), qPrintable(dump(l)));
            const Quantity i = quantity(l, "Corrosion current"), rp = quantity(l, "Rp"), cr = quantity(l, "Corrosion rate");
            QVERIFY(std::abs(cr.error / cr.value - i.error / i.value) < 1e-9 && rp.error / rp.value >= 0.99 * i.error / i.value);
            in1 += std::abs(d.icorrT - 10e-6) < d.icorrTErr;
            in2 += std::abs(d.icorrT - 10e-6) < 2 * d.icorrTErr;
        }
        QVERIFY2(in1 > 0.5 * N && in2 > 0.85 * N, qPrintable(QStringLiteral("%1 %2").arg(in1).arg(in2)));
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

    // the current 50 mV below the vertex says nothing: the loop is judged over the whole reverse scan
    void cyclicVerdicts() {
        using M = CycPolModel;
        const struct { M::Kind kind; double film, ru, top, bottom; Pitting want; } cases[] = {
            {M::Pit, 0, 0, 0.25, -0.3, Pitting::Likely},          {M::Pit, 0.5, 100, 0.25, -0.3, Pitting::Likely},
            {M::PitOpen, 0, 0, 0.25, -0.3, Pitting::Likely},      {M::Crevice, 0, 0, 0.25, -0.3, Pitting::Likely},
            {M::Passive, 0.5, 0, 0.25, -0.3, Pitting::NotSeen},   {M::Transpassive, 0, 0, 0.25, -0.3, Pitting::NotSeen},
            {M::Transpassive, 0.5, 100, 0.25, -0.3, Pitting::NotSeen}, {M::Rough, 0, 0, 0.25, -0.3, Pitting::NotSeen},
            {M::Active, 0, 0, 0.02, -0.3, Pitting::NotSeen},      {M::Active, 0.5, 0, 0.02, -0.3, Pitting::NotDecided},
            {M::Pit, 0, 0, 0.25, 0.23, Pitting::NotDecided},      {M::Pit, 0, 0, 0.25, 0.12, Pitting::NotDecided}};
        for (const auto &c : cases)
            for (unsigned seed = 1; seed <= 4; ++seed) {
                M m;
                m.kind = c.kind, m.film = c.film, m.ru = c.ru, m.top = c.top, m.bottom = c.bottom, m.seed = seed;
                CycPolDetail d;
                const Result r = cyclicPolarisation({m.curve(), 1.0, 1e-4}, &d);
                QVERIFY2(d.pitting == c.want, qPrintable(QStringLiteral("%1: ").arg(int(c.kind)) + dump(r)));
                QCOMPARE(dump(r).count("Pitting"), 1);   // one verdict, not two
                if (c.kind == M::Pit && c.want == Pitting::Likely)
                    QVERIFY2(std::abs(d.erp - m.erp) < 3 * d.erpErr && d.erpErr < 0.01, qPrintable(dump(r)));
                else
                    QVERIFY2(!std::isfinite(d.erp), qPrintable(dump(r)));
            }
        // a short loop, and over a wider range below it a reverse current a little above the forward one
        for (double tail : {1.1, 1.3, 1.6, 2.0, 3.0}) {
            M m;
            m.erp = 0.05, m.top = 0.17, m.tail = tail, m.tailTop = 0.02;
            CycPolDetail d;
            const Result r = cyclicPolarisation({m.curve(), 1.0, 1e-4}, &d);
            QVERIFY2(d.pitting == Pitting::Likely && d.loopFactor > 10 && std::abs(d.erp - m.erp) < 0.01, qPrintable(QString::number(tail) + dump(r)));
        }
    }

    // a weak wide loop high up (factor 1.3, large currents) and a strong pitting loop below it (factor 20): the pitting
    // loop decides, not the one with the larger current difference
    void cyclicPittingLoopBelowWeakLoop() {
        auto at = [](double e, bool back) {
            double j = 2e-6 * (1 - std::pow(10, -(e + 0.22) / 0.12));
            double p = 1e-4 * std::pow(10, (e - 0.5) / 0.03);
            p /= 1 + p / 2e-3;
            if (back && e >= 0.6) p *= 1.3;
            if (back && e >= 0.2 && e < 0.45) j *= 20;
            return j + p;
        };
        std::mt19937 rng(3);
        Normal g(0, 1);
        Curve c;
        const double step = 0.001;
        const int up = 1000, down = 1000;
        for (int k = 0; k <= up + down; ++k) {
            const bool back = k > up;
            const double e = back ? 0.7 - (k - up) * step : -0.3 + k * step;
            const double a = g(rng);
            c.t << k * step / 5e-4;
            c.v << e;
            c.i << at(e, back) * (1 + 0.02 * a);
        }
        c.scanRate = 5e-4;
        c.meta.areaCm2 = 1;
        CycPolDetail d;
        const Result r = cyclicPolarisation({c, 1.0, 1e-4}, &d);
        QVERIFY2(d.pitting == Pitting::Likely && d.loopFactor > 10 && d.loopTop < 0.5 && d.loopBottom < 0.25, qPrintable(dump(r)));
    }

    // two loops that both pass the selection (factor above 2 over 50 mV): the upper one (1 -> 3 mA/cm², 0.60-0.75 V) has the
    // larger current difference but ends above Eb - 30 mV; the lower one (5 -> 50 µA/cm², 0.25-0.45 V) meets the whole
    // verdict and must be the one chosen
    void cyclicFullVerdictLoopChosen() {
        auto at = [](double e, bool back) {
            double j = 5e-6 * (1 - std::pow(10, -(e + 0.22) / 0.12));
            double p = 1e-4 * std::pow(10, (e - 0.5) / 0.03);
            p /= 1 + p / 1e-3;
            if (back && e >= 0.6 && e <= 0.75) p *= 3;
            if (back && e >= 0.25 && e <= 0.45) j *= 10;
            return j + p;
        };
        std::mt19937 rng(11);
        Normal g(0, 1);
        Curve c;
        const double step = 0.001;
        const int up = 1100, down = 1100;
        for (int k = 0; k <= up + down; ++k) {
            const bool back = k > up;
            const double e = back ? 0.8 - (k - up) * step : -0.3 + k * step;
            const double a = g(rng);
            c.t << k * step / 5e-4;
            c.v << e;
            c.i << at(e, back) * (1 + 0.01 * a);
        }
        c.scanRate = 5e-4;
        c.meta.areaCm2 = 1;
        CycPolDetail d;
        const Result r = cyclicPolarisation({c, 1.0, 1e-4}, &d);
        QVERIFY2(d.pitting == Pitting::Likely && d.loopTop < 0.5 && d.loopBottom < 0.3,
                 qPrintable(QString("top %1 bottom %2 factor %3 ").arg(d.loopTop).arg(d.loopBottom).arg(d.loopFactor) + dump(r)));
    }

    void openCircuitSettles() {
        Curve c;
        std::mt19937 rng(5);
        echem::Normal noise(0, 2e-5);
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
        echem::Normal noise(0, 0.002);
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
