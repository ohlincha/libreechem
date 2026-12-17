// The analyses of extrapages on synthetic data with known parameters: DRT, double-layer capacitance, electron transfer
// (Nicholson, Laviron), pulse voltammetry with calibration, chronocoulometry (Anson), GITT/PITT, conductivity against
// temperature. Gamry-style .DTA files are written by LibreEchem's own writer and read back; and each method's
// simulated measurement is run through its analysis.
#include "core/acquire.h"
#include "core/arrhenius.h"
#include "core/coulometry.h"
#include "core/cv.h"
#include "core/drt.h"
#include "core/gitt.h"
#include "core/sequence.h"
#include "core/simcell.h"
#include "core/voltammetry.h"

#include <QDir>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <random>

using namespace echem;

static constexpr double F = 96485.33212, R = 8.314462618, PI = 3.14159265358979323846;

static bool has(const Findings &f, Finding::Level l, const QString &part) {
    for (const Finding &x : f)
        if (x.level == l && x.text.contains(part)) return true;
    return false;
}
static QString dump(const Result &r) {
    QString s;
    for (const Quantity &q : r.values) s += QStringLiteral("%1 = %2 ± %3 %4\n").arg(q.name).arg(q.value).arg(q.error).arg(q.unit);
    for (const Finding &f : r.findings) s += levelName(f.level) + QStringLiteral(": ") + f.text + QLatin1Char('\n');
    return s;
}
static bool near(double a, double b, double rel) { return std::isfinite(a) && std::abs(a / b - 1) < rel; }

// a spectrum written as a Gamry file and read back
static EisData spectrumFile(const QString &path, const std::function<cplx(double)> &z, double f0, double f1, int perDecade,
                            double tempC = kNaN, double noise = 0.001, unsigned seed = 1) {
    std::mt19937 rng(seed);
    std::normal_distribution<double> nz(0, 1);
    Step s;
    s.kind = Technique::Eis;
    s.fStart = f0, s.fEnd = f1, s.perDecade = perDecade;
    s.tempC = tempC;
    QVector<Point> pts;
    const int n = int(std::round(std::log10(f0 / f1) * perDecade)) + 1;
    for (int k = 0; k < n; ++k) {
        Point p;
        p.f = f0 * std::pow(f1 / f0, double(k) / (n - 1));
        const cplx v = z(p.f);
        p.z = cplx(v.real() * (1 + noise * nz(rng)), v.imag() * (1 + noise * nz(rng)) + noise * 0.5 * std::abs(v) * nz(rng));
        p.t = k, p.v = 0, p.i = 0, p.range = 6;
        pts << p;
    }
    QString err;
    if (!writeDta(path, s, pts, QStringLiteral("test"), 0, {}, QStringLiteral("test"), &err)) qWarning() << err;
    return loadImpedance(path);
}

// a quasi-reversible CV (Butler–Volmer, planar diffusion, equal D): only R present at the start
static Curve bvCv(double rate, double k0, double D, double alpha, double e0, double c, double area) {
    const double f = F / (R * 298.15), lo = e0 - 0.35, hi = e0 + 0.35, dE = 0.0005;
    const double dt = dE / rate, lam = 0.4, dx = std::sqrt(D * dt / lam);
    const double total = 2 * (hi - lo) / rate;
    const int n = int(6 * std::sqrt(D * total) / dx) + 10;
    std::vector<double> cr(n, c), co(n, 0.0), nr(n), no(n);
    Curve cv;
    cv.scanRate = rate;
    cv.meta.areaCm2 = area;
    const int steps = int(std::round((hi - lo) / dE));
    double t = 0;
    for (int dir = 0; dir < 2; ++dir)
        for (int k = 0; k <= steps; ++k) {
            if (dir == 1 && k == 0) continue;
            const double e = dir == 0 ? lo + k * dE : hi - k * dE;
            const double kf = k0 * std::exp((1 - alpha) * f * (e - e0)), kb = k0 * std::exp(-alpha * f * (e - e0));
            for (int j = 1; j < n - 1; ++j) {
                nr[j] = cr[j] + lam * (cr[j + 1] - 2 * cr[j] + cr[j - 1]);
                no[j] = co[j] + lam * (co[j + 1] - 2 * co[j] + co[j - 1]);
            }
            // the surface half-cell, flux implicit: R → O at j = kf·cR − kb·cO (mol/cm²/s)
            const double a = 2 * dt / dx;
            const double br = cr[0] + 2 * lam * (cr[1] - cr[0]), bo = co[0] + 2 * lam * (co[1] - co[0]);
            // cR' = br − a·(kf cR' − kb cO'), cO' = bo + a·(kf cR' − kb cO')
            const double A11 = 1 + a * kf, A12 = -a * kb, A21 = -a * kf, A22 = 1 + a * kb;
            const double det = A11 * A22 - A12 * A21;
            nr[0] = (br * A22 - A12 * bo) / det;
            no[0] = (A11 * bo - A21 * br) / det;
            nr[n - 1] = c, no[n - 1] = 0;
            const double j = kf * nr[0] - kb * no[0];
            std::swap(cr, nr);
            std::swap(co, no);
            t += dt;
            cv.t << t, cv.v << e, cv.i << F * area * j, cv.cycle << 1;
        }
    return cv;
}

// a surface-bound couple (Laviron): dθ/dt = ks[(1−θ)e^{(1−α)fη} − θ e^{−αfη}], plus a small double-layer current
static Curve surfaceCv(double rate, double ks, double alpha, double e0, double gamma, double area) {
    const double f = F / (R * 298.15), lo = e0 - 0.6, hi = e0 + 0.6, dE = 0.0002, dt = dE / rate;
    Curve cv;
    cv.scanRate = rate;
    cv.meta.areaCm2 = area;
    double th = 0, t = 0;
    const int steps = int(std::round((hi - lo) / dE));
    for (int dir = 0; dir < 2; ++dir)
        for (int k = 0; k <= steps; ++k) {
            if (dir == 1 && k == 0) continue;
            const double e = dir == 0 ? lo + k * dE : hi - k * dE;
            const double ka = ks * std::exp((1 - alpha) * f * (e - e0)), kc = ks * std::exp(-alpha * f * (e - e0));
            const double nt = (th + dt * ka) / (1 + dt * (ka + kc));
            const double i = F * area * gamma * (nt - th) / dt + 2e-5 * area * rate * (dir == 0 ? 1 : -1);
            th = nt;
            t += dt;
            cv.t << t, cv.v << e, cv.i << i, cv.cycle << 1;
        }
    return cv;
}

// runs one step of a built-in sequence on the simulator and saves it as LibreEchem does
static QString simulate(SimInstrument &sim, const SequenceStep &q, const QString &path) {
    QVector<Point> pts;
    std::atomic_bool stop{false};
    QString err;
    if (q.step.kind == Technique::Sweep && q.step.pulse == Step::NoPulse && sweepRates(q.step).size() > 1) {
        RateRun rr;
        runSweepRates(sim, q.step, sim.ocpNow(), [](const Point &) {}, stop, &rr, &err);
        pts = rr.pts;
    } else {
        sim.run(q.step, sim.ocpNow(), [&](const Point &p) { pts << p; }, stop, &err);
    }
    writeDta(path, q.step, pts, q.step.name, sim.ocpNow(), {}, sim.name(), &err);
    return path;
}

class TestExtra : public QObject {
    Q_OBJECT
private slots:
    void drtTwoArcs() {
        QTemporaryDir dir;
        // R0 + R1‖C1 (τ 1e-4 s) + R2‖C2 (τ 0.1 s)
        const double r0 = 10, r1 = 20, r2 = 50, t1 = 1e-4, t2 = 0.1;
        auto z = [&](double f) {
            const cplx jw(0, 2 * PI * f);
            return cplx(r0) + r1 / (1.0 + jw * t1) + r2 / (1.0 + jw * t2);
        };
        DrtInput in;
        in.data = spectrumFile(dir.filePath("drt.DTA"), z, 1e6, 0.01, 10);
        DrtDetail d;
        const Result r = distributionOfRelaxationTimes(in, &d);
        QCOMPARE(d.lambdaSelector, QStringLiteral("L-curve"));
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QCOMPARE(d.peaks.size(), 2);
        QVERIFY2(near(d.peaks[0].tau, t1, 0.25) && near(d.peaks[1].tau, t2, 0.25), qPrintable(dump(r)));
        QVERIFY2(near(d.peaks[0].r, r1, 0.12) && near(d.peaks[1].r, r2, 0.12), qPrintable(dump(r)));
        QVERIFY(near(d.rPol, r1 + r2, 0.05));
        QVERIFY(near(d.rInf, r0, 0.05));
        QVERIFY(d.meanError < 0.03);
        QVERIFY(d.peaks[0].last <= d.peaks[1].first);
        QVERIFY(near(d.peaks[0].r + d.peaks[1].r, d.rPol, 0.01));   // the peaks share the area, none counted twice
        QVERIFY2(d.lambda < 0.1, qPrintable(QString::number(d.lambda)));   // the corner, not the bend at large λ
        in.lambda = 0.001;
        QVERIFY(distributionOfRelaxationTimes(in, &d).reportable());
        QCOMPARE(d.lambdaSelector, QStringLiteral("Fixed"));
        QVERIFY(d.meanError < 0.01);
        in.lambda = 0;
        QVERIFY(!d.peaks[0].nearEdge && !d.peaks[1].nearEdge);
        // too few points per decade: stopped
        in.data = spectrumFile(dir.filePath("drt3.DTA"), z, 1e6, 0.01, 3);
        QVERIFY(has(distributionOfRelaxationTimes(in).findings, Finding::Stop, QStringLiteral("points per decade")));
        // a process at the range's end is flagged
        in.data = spectrumFile(dir.filePath("edge.DTA"), [&](double f) { return cplx(r0) + r2 / (1.0 + cplx(0, 2 * PI * f) * 5.0); }, 1e6, 0.05, 10);
        const Result e = distributionOfRelaxationTimes(in, &d);
        QVERIFY2(has(e.findings, Finding::Warning, QStringLiteral("half a decade")), qPrintable(dump(e)));
    }

    void doubleLayer() {
        // a box of 10 µF with a 1 ms charging time, rates 10-200 mV/s, window −0.1…0.1 V, two cycles
        const double cdl = 10e-6, rc = 1e-3;
        std::mt19937 rng(5);
        std::normal_distribution<double> nz(0, 1e-9);
        auto make = [&](double rate, double peak) {
            Curve c;
            c.scanRate = rate;
            double t = 0;
            for (int cyc = 1; cyc <= 2; ++cyc)
                for (int dir = 0; dir < 2; ++dir) {
                    double ts = 0;
                    for (int k = 0; k <= 200; ++k) {
                        const double e = dir == 0 ? -0.1 + k * 0.001 : 0.1 - k * 0.001;
                        const double sgn = dir == 0 ? 1 : -1;
                        double i = sgn * cdl * rate * (1 - 2 * std::exp(-ts / rc));
                        i += peak * std::exp(-std::pow((e - 0.05) / 0.01, 2)) * (dir == 0 ? 1 : -0.5);
                        c.t << t, c.v << e, c.i << i + nz(rng), c.cycle << cyc;
                        t += 0.001 / rate, ts += 0.001 / rate;
                    }
                }
            return c;
        };
        CdlInput in;
        for (double v : {0.01, 0.02, 0.05, 0.1, 0.2}) in.curves << make(v, 0);
        in.specificCapUFcm2 = 40;
        in.areaCm2 = 0.1;
        CdlDetail d;
        Result r = doubleLayerCapacitance(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(near(d.cdl, cdl, 0.02), qPrintable(dump(r)));
        QVERIFY(near(d.ecsa, cdl / 40e-6, 0.02));
        QVERIFY(near(d.roughness, cdl / 40e-6 / 0.1, 0.02));
        QVERIFY(!d.faradaic);
        // a reaction in the window
        in.curves.clear();
        for (double v : {0.01, 0.02, 0.05, 0.1, 0.2}) in.curves << make(v, 1.5e-6);
        r = doubleLayerCapacitance(in, &d);
        QVERIFY2(has(r.findings, Finding::Warning, QStringLiteral("flat box")), qPrintable(dump(r)));
        // two rates: stopped
        in.curves.resize(2);
        QVERIFY(!doubleLayerCapacitance(in).reportable());
    }

    void nicholson() {
        const double k0 = 0.01, D = 1e-5, A = 0.0707, c = 1e-6;
        EtInput in;
        for (double v : {0.05, 0.1, 0.2, 0.5, 1.0, 2.0}) in.curves << bvCv(v, k0, D, 0.5, 0.4, c, A);
        in.dCm2s = D;
        in.areaCm2 = A;
        in.electrons = 1;
        EtDetail d;
        const Result r = electronTransfer(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QCOMPARE(int(d.regime), int(EtRegime::Diffusion));
        QVERIFY2(near(d.k0Mean, k0, 0.25), qPrintable(dump(r)));
        QVERIFY(has(r.findings, Finding::Warning, QStringLiteral("No cell resistance")));
        // a fast couple: only a lower bound
        in.curves.clear();
        for (double v : {0.05, 0.1, 0.2}) in.curves << bvCv(v, 10, D, 0.5, 0.4, c, A);
        const Result f = electronTransfer(in, &d);
        QVERIFY2(std::isfinite(d.k0Lower) && !std::isfinite(d.k0Mean), qPrintable(dump(f)));
    }

    void laviron() {
        // the working curve against Laviron's equation for large separations (α = 0.5)
        const double f = F / (R * 298.15);
        for (double m : {0.01, 0.003}) {
            const double sep = lavironSeparation(m, 0.5) / f;   // V
            // log ks = α log(1−α) + (1−α) log α − log(RT/nFv) − α(1−α)nFΔEp/(2.3RT), with m = ks RT/(nFv)
            const double logm = 0.5 * std::log10(0.5) + 0.5 * std::log10(0.5) - 0.25 * f * sep / std::log(10.0);
            QVERIFY2(std::abs(logm - std::log10(m)) < 0.05, qPrintable(QStringLiteral("m %1 sep %2 mV logm %3").arg(m).arg(sep * 1e3).arg(logm)));
        }
        const double ks = 10, A = 0.0707, G = 1e-10;
        EtInput in;
        for (double v : {0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0}) in.curves << surfaceCv(v, ks, 0.5, 0.2, G, A);
        in.areaCm2 = A;
        in.ruOhm = 0.001;
        EtDetail d;
        const Result r = electronTransfer(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QCOMPARE(int(d.regime), int(EtRegime::Surface));
        QVERIFY2(near(d.ks, ks, 0.15), qPrintable(dump(r)));
        QVERIFY2(std::abs(d.alpha - 0.5) < 0.08, qPrintable(dump(r)));
    }

    void pulseCalibration() {
        QTemporaryDir dir;
        const double sens = 0.04e-6;   // A per µM
        std::mt19937 rng(9);
        std::normal_distribution<double> nz(0, 1e-9);
        PulseInput in;
        for (double c : {0.0, 2.0, 4.0, 6.0, 8.0, 10.0}) {
            Step s;
            s.kind = Technique::Sweep;
            s.pulse = Step::Dpv;
            s.vInit = 0.2, s.v1 = 0.6, s.vStep = 0.005;
            s.conc = c;
            QVector<Point> pts;
            for (int k = 0; k <= 80; ++k) {
                Point p;
                p.v = 0.2 + 0.005 * k;
                const double x = (p.v - 0.4) / 0.045;
                p.i = c * sens / std::pow(std::cosh(x), 2) + 1e-8 + 2e-8 * (p.v - 0.2) + nz(rng);
                p.iF = p.i, p.iR = 0, p.vf = p.v + 0.05, p.vr = p.v, p.t = k * 0.5;
                pts << p;
            }
            const QString path = dir.filePath(QStringLiteral("dpv%1.DTA").arg(c));
            QString err;
            QVERIFY(writeDta(path, s, pts, QStringLiteral("dpv"), 0, {}, QStringLiteral("test"), &err));
            const PulseData pd = loadPulse(path);
            QCOMPARE(pd.mode, QStringLiteral("DPV"));
            QCOMPARE(pd.concFromFile, c);
            in.files << pd;
            in.conc << pd.concFromFile;
        }
        PulseDetail d;
        const Result r = pulseVoltammetry(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(near(d.slope, sens, 0.03), qPrintable(dump(r)));
        QVERIFY(d.blanks == 1);
        QVERIFY2(d.lod > 0 && d.lod < 0.5, qPrintable(dump(r)));
        QVERIFY(std::abs(d.peaks[3].ep - 0.4) < 0.005);
        // one file alone: its peak
        in.files = {in.files[5]};
        in.conc = {kNaN};
        const Result one = pulseVoltammetry(in, &d);
        QVERIFY(one.reportable());
        QVERIFY2(one.values[0].unit == QStringLiteral("nA") && near(one.values[0].value * 1e-9, 10 * sens, 0.03), qPrintable(dump(one)));
    }

    void anson() {
        QTemporaryDir dir;
        const double n = 1, A = 0.0707, C = 1e-6, D = 1e-5, qdl = 1.0e-6, G = 2e-11, tau = 1, dt = 0.002;
        const double K = 2 * n * F * A * C * std::sqrt(D / PI), qads = n * F * A * G;
        Step s;
        s.kind = Technique::Hold;
        s.coulometry = true;
        s.value = 0.7, s.duration = tau, s.step2V = 0, s.step2S = tau;
        s.areaCm2 = A;
        QVector<Point> pts;
        for (int k = 1; k <= 1000; ++k) {
            Point p;
            p.t = k * dt;
            p.v = p.t <= tau + 1e-12 ? 0.7 : 0;
            p.q = K * std::sqrt(p.t) + qdl + qads;
            if (p.t > tau) p.q += -K * std::sqrt(p.t - tau) - qdl;
            p.i = p.t <= tau ? K / (2 * std::sqrt(p.t)) : K / 2 * (1 / std::sqrt(p.t) - 1 / std::sqrt(p.t - tau));
            pts << p;
        }
        QString err;
        const QString path = dir.filePath("cc.DTA");
        QVERIFY(writeDta(path, s, pts, QStringLiteral("cc"), 0, {}, QStringLiteral("test"), &err));
        AnsonInput in;
        in.data = loadCoulometry(path);
        QCOMPARE(in.data.q.size(), in.data.curve.t.size());
        in.electrons = 1;
        in.concMolL = 1e-3;
        AnsonDetail d;
        const Result r = chronocoulometry(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(near(d.d, D, 0.03), qPrintable(dump(r)));
        QVERIFY2(near(d.qdl, qdl, 0.05), qPrintable(dump(r)));
        QVERIFY2(near(d.gamma, G, 0.15), qPrintable(dump(r)));
        QVERIFY(d.rev >= 0);
        // a chronoamperometry file (no charge column): integrated; D still right, the intercept flagged
        Step ca;
        ca.kind = Technique::Hold;
        ca.value = 0.7;
        QVector<Point> cpts;
        for (int k = 1; k <= 500; ++k) {
            Point p;
            p.t = k * 0.004;
            p.v = 0.7;
            p.i = K / (2 * std::sqrt(p.t));
            cpts << p;
        }
        QVERIFY(writeDta(dir.filePath("ca.DTA"), ca, cpts, QStringLiteral("ca"), 0, {}, QStringLiteral("test"), &err));
        in.data = loadCoulometry(dir.filePath("ca.DTA"));
        QVERIFY(in.data.q.isEmpty());
        in.areaCm2 = A;
        const Result r2 = chronocoulometry(in, &d);
        QVERIFY2(d.integrated && near(d.d, D, 0.05), qPrintable(dump(r2)));
        QVERIFY(has(r2.findings, Finding::Warning, QStringLiteral("integrated current")));
    }

    void gitt() {
        // ten pulses: E straight in √t during the pulse, a relaxed step ΔEs after a 30 min rest
        const double mass = 5, M = 97.87, Vm = 20.6, S = 1, D = 1e-10, tau = 600, I = 68e-6, Rs = 20;
        const double L = mass * 1e-3 * Vm / (M * S);
        Curve c;
        c.meta.areaCm2 = S;
        double e0 = 3.80, t = 0;
        std::mt19937 rng(2);
        std::normal_distribution<double> nz(0, 2e-5);
        c.t << 0, c.v << e0, c.i << 0;
        for (int k = 0; k < 10; ++k) {
            const double dEs = 0.004 + 0.0005 * k, dEt = dEs * 2 * L / std::sqrt(PI * tau * D);
            for (int j = 1; j <= 60; ++j) {
                t += 10;
                c.t << t, c.v << e0 + I * Rs + dEt * std::sqrt(j * 10 / tau) + nz(rng), c.i << I;
            }
            const double eEnd = e0 + dEt;
            for (int j = 1; j <= 180; ++j) {
                t += 10;
                const double target = e0 + dEs;
                c.t << t, c.v << target + (eEnd - target) * std::exp(-j * 10 / 150.0) + nz(rng), c.i << 0;
            }
            e0 += dEs;
        }
        GittInput in;
        in.curve = c;
        in.massMg = mass, in.molarMassGmol = M, in.molarVolumeCm3 = Vm;
        GittDetail d;
        const Result r = titration(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY(!d.pitt);
        QCOMPARE(d.pulses.size(), 10);
        QVERIFY2(near(d.dMedian, D, 0.06), qPrintable(dump(r)));
        QVERIFY2(near(d.dSqrtMedian, D, 0.06), qPrintable(dump(r)));
        QVERIFY(near(d.pulses[3].ir, I * Rs, 0.2));
        // rests cut short: flagged, pulses left out
        Curve cut;
        for (int k = 0; k < c.t.size(); ++k) {
            const int inCycle = (k - 1) % 240;
            if (k > 0 && inCycle >= 60 + 12) continue;   // only 2 min of each rest
            cut.t << c.t[k], cut.v << c.v[k], cut.i << c.i[k];
        }
        in.curve = cut;
        const Result rc = titration(in, &d);
        QVERIFY2(has(rc.findings, Finding::Warning, QStringLiteral("not relaxed")) || has(rc.findings, Finding::Stop, QStringLiteral("No pulse")),
                 qPrintable(dump(rc)));
    }

    void simulatorSampleLimit() {
        Step step;
        step.kind = Technique::Current;
        step.pulses = 10000;
        step.duration = 600000;
        step.restS = 6000000;
        step.interval = 0.01;
        QVERIFY(!SimInstrument::validSampleCount(step));
        step.kind = Technique::Hold;
        step.steps = 10000;
        QVERIFY(!SimInstrument::validSampleCount(step));
    }

    void pulseInvalidTrace() {
        PulseInput input;
        input.files << PulseData{};
        QVERIFY(!pulseVoltammetry(input).reportable());
        input.files.first().concFromFile = 0.01;
        input.files.first().concUnit = QStringLiteral("mM");
        QCOMPARE(pulseConcentration(input.files.first(), QStringLiteral("µM")), 10.0);
    }

    void pitt_data() {
        QTest::addColumn<bool>("sphere");
        QTest::newRow("slab") << false;
        QTest::newRow("sphere") << true;
    }

    void pitt() {
        QFETCH(bool, sphere);
        const double D = 2e-10, L = 1e-3;
        Curve c;
        c.meta.areaCm2 = 1;
        double t = 0;
        c.t << 0, c.v << 3.8, c.i << 0;
        for (int k = 0; k < 4; ++k) {
            for (int j = 1; j <= 500; ++j) {
                t += 20;
                const double tt = j * 20;
                double i = 0;
                for (int m = 0; m < 8; ++m) {
                    const double mode = sphere ? m + 1 : (2 * m + 1) / 2.0;
                    i += std::exp(-mode * mode * PI * PI * D * tt / (L * L));
                }
                c.t << t, c.v << 3.81 + 0.01 * k, c.i << 1e-4 * i;
            }
        }
        GittInput in;
        in.curve = c;
        in.lengthCm = L;
        QVERIFY(!titration(in).reportable());
        in.geometry = sphere ? PittGeometry::Sphere : PittGeometry::Slab;
        GittDetail d;
        const Result r = titration(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY(d.pitt);
        QVERIFY2(near(d.dMedian, D, 0.05), qPrintable(dump(r)));
    }

    void arrhenius() {
        QTemporaryDir dir;
        const double ea = 35e3, thick = 0.01;
        ArrheniusInput in;
        in.thicknessCm = thick, in.areaCm2 = 1;
        for (double tc : {20.0, 30.0, 40.0, 50.0, 60.0, 70.0}) {
            const double T = tc + 273.15, sigma = 1e-3 * std::exp(-ea / R * (1 / T - 1 / 298.15));
            const double rb = thick / sigma;
            auto z = [&](double f) { return cplx(rb) + 1.0 / (1e-5 * std::pow(cplx(0, 2 * PI * f), 0.9)); };
            in.spectra << spectrumFile(dir.filePath(QStringLiteral("a%1.DTA").arg(tc)), z, 1e6, 10, 10, tc, 0.001, unsigned(tc));
        }
        QCOMPARE(temperatureOf(in.spectra[2].meta), 40.0);
        in.tempC.fill(25.0, in.spectra.size());
        QVERIFY(!conductivityTemperature(in).reportable());
        in.tempC[0] = -273.15;
        QVERIFY(has(conductivityTemperature(in).findings, Finding::Stop, QStringLiteral("above 0 K")));
        in.tempC.clear();
        ArrheniusDetail d;
        Result r = conductivityTemperature(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(near(d.ea, ea / 1e3, 0.03), qPrintable(dump(r)));
        QVERIFY(!d.vtfBetter);
        // VTF data: curved, VTF preferred, T0 found
        in.spectra.clear();
        for (double tc : {0.0, 10.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0, 80.0, 90.0}) {
            const double T = tc + 273.15, sigma = 0.5 / std::sqrt(T) * std::exp(-1000 / (T - 200));
            const double rb = thick / sigma;
            auto z = [&](double f) { return cplx(rb) + 1.0 / (1e-5 * std::pow(cplx(0, 2 * PI * f), 0.9)); };
            in.spectra << spectrumFile(dir.filePath(QStringLiteral("v%1C.DTA").arg(tc)), z, 1e6, 10, 10, kNaN, 0.0005, unsigned(tc + 7));
        }
        QCOMPARE(temperatureOf(in.spectra[3].meta), 30.0);   // from the file name
        r = conductivityTemperature(in, &d);
        QVERIFY2(r.reportable(), qPrintable(dump(r)));
        QVERIFY2(d.vtfBetter && std::abs(d.vT0 - 200) < 30, qPrintable(dump(r)));
        QVERIFY(has(r.findings, Finding::Warning, QStringLiteral("curved")));
    }

    // the simulator's runs of each method land in its analysis with sensible results
    void simulatedRuns() {
        QTemporaryDir tmp;
        // LIBREECHEM_SIM_DIR=DIR keeps the simulated files there (for screenshots and by-hand checks)
        const QString keep = qEnvironmentVariable("LIBREECHEM_SIM_DIR");
        if (!keep.isEmpty()) QDir().mkpath(keep);
        const QDir dir(keep.isEmpty() ? tmp.path() : keep);
        {   // pulse voltammetry: blank and five standards
            SimInstrument sim(SimInstrument::RedoxCell, 1e12);
            const Sequence seq = defaultSequence(PagePulse);
            PulseInput in;
            for (int k = 0; k < seq.steps.size(); ++k)
                if (seq.steps[k].analysed) {
                    const PulseData p = loadPulse(simulate(sim, seq.steps[k], dir.filePath(QStringLiteral("p%1.DTA").arg(k))));
                    in.files << p;
                    in.conc << p.concFromFile;
                }
            PulseDetail d;
            const Result r = pulseVoltammetry(in, &d);
            QVERIFY2(r.reportable(), qPrintable(dump(r)));
            QVERIFY2(std::abs(d.peaks[3].ep - 0.375) < 0.02, qPrintable(dump(r)));   // E° less half the pulse
            QVERIFY(d.r2 > 0.999);
        }
        {   // chronocoulometry: D of the redox cell (2.4e-5) and its adsorbed 2e-11 mol/cm²
            SimInstrument sim(SimInstrument::RedoxCell, 1e12);
            const Sequence seq = defaultSequence(PageChronocoulometry);
            simulate(sim, seq.steps[1], dir.filePath("pre.DTA"));
            AnsonInput in;
            in.data = loadCoulometry(simulate(sim, seq.steps[2], dir.filePath("cc.DTA")));
            in.electrons = 1;
            in.concMolL = 1e-3;
            AnsonDetail d;
            const Result r = chronocoulometry(in, &d);
            QVERIFY2(r.reportable() && near(d.d, 2.4e-5, 0.05), qPrintable(dump(r)));
            QVERIFY2(near(d.gamma, 2e-11, 0.3), qPrintable(dump(r)));
        }
        {   // double-layer capacitance: 20 µF/cm² on 0.0707 cm²
            SimInstrument sim(SimInstrument::RedoxCell, 1e12);
            const Sequence seq = defaultSequence(PageCdl);
            CdlInput in;
            in.curves = splitByRate(loadCurve(simulate(sim, seq.steps[1], dir.filePath("cdl.DTA"))));
            QCOMPARE(in.curves.size(), 5);
            CdlDetail d;
            const Result r = doubleLayerCapacitance(in, &d);
            QVERIFY2(r.reportable() && near(d.cdl, 20e-6 * 0.0707, 0.05), qPrintable(dump(r)));
        }
        {   // GITT on the insertion film: D within the model's range (1e-9 · 10^(−1.2(x−0.6)))
            SimInstrument sim(SimInstrument::IntercalationCell, 1e12);
            const Sequence seq = defaultSequence(PageGitt);
            GittInput in;
            in.curve = loadCurve(simulate(sim, seq.steps[1], dir.filePath("gitt.DTA")));
            in.massMg = 5, in.molarMassGmol = 97.87, in.molarVolumeCm3 = 20.6;
            GittDetail d;
            const Result r = titration(in, &d);
            QVERIFY2(r.reportable(), qPrintable(dump(r)));
            QVERIFY2(d.dMedian > 2e-10 && d.dMedian < 1.5e-9, qPrintable(dump(r)));
        }
        {   // conductivity against temperature: the blocking cell follows VTF
            SimInstrument sim(SimInstrument::BlockingCell, 1e12);
            const Sequence seq = defaultSequence(PageArrhenius);
            ArrheniusInput in;
            in.thicknessCm = 0.0025, in.areaCm2 = 2;
            for (int k = 0; k < seq.steps.size(); ++k)
                if (seq.steps[k].analysed) in.spectra << loadImpedance(simulate(sim, seq.steps[k], dir.filePath(QStringLiteral("t%1.DTA").arg(k))));
            QCOMPARE(in.spectra.size(), 6);
            ArrheniusDetail d;
            const Result r = conductivityTemperature(in, &d);
            QVERIFY2(r.reportable() && d.vtfBetter && std::abs(d.vT0 - 200) < 30, qPrintable(dump(r)));
        }
        {   // electron transfer: the redox cell's CVs at 0.02-1 V/s give a rate constant (or a lower bound)
            SimInstrument sim(SimInstrument::RedoxCell, 1e12);
            const Sequence seq = defaultSequence(PageElectronTransfer);
            EtInput in;
            for (int k = 0; k < seq.steps.size(); ++k)
                if (seq.steps[k].analysed)
                    in.curves << splitByRate(loadCurve(simulate(sim, seq.steps[k], dir.filePath(QStringLiteral("et%1.DTA").arg(k)))));
            in.dCm2s = 2.4e-5;
            EtDetail d;
            const Result r = electronTransfer(in, &d);
            QVERIFY2(r.reportable(), qPrintable(dump(r)));
            qInfo().noquote() << dump(r);
            // with the cell's 50 Ω entered the separation no longer grows: the couple is reversible, k0 only a bound
            in.ruOhm = 50;
            EtDetail d2;
            electronTransfer(in, &d2);
            QVERIFY2(std::isnan(d2.k0Mean) && d2.k0Lower > 0.05, qPrintable(dump(electronTransfer(in))));
        }
        {   // DRT of the sodium cell's spectrum: a peak for the interface
            SimInstrument sim(SimInstrument::SodiumCell, 1e12);
            DrtInput in;
            in.data = loadImpedance(simulate(sim, defaultSequence(PageDrt).steps[1], dir.filePath("drt.DTA")));
            DrtDetail d;
            const Result r = distributionOfRelaxationTimes(in, &d);
            QVERIFY2(r.reportable() && !d.peaks.isEmpty(), qPrintable(dump(r)));
        }
    }
};

QTEST_GUILESS_MAIN(TestExtra)
#include "test_extra.moc"
