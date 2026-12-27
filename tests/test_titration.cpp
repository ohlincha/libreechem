// Transients whose truth is known: GITT and PITT curves from a numerical solution of the diffusion equation in a sheet
// and in a sphere (diffusion_fd.h), chronocoulometry with adsorption, a pre-step and a residual current, and
// charge-discharge curves integrated from a cell of known capacitance and resistance.
#include "core/coulometry.h"
#include "core/gitt.h"
#include "core/transients.h"
#include "diffusion_fd.h"

#include <QTest>
#include <random>
#include "core/samerandom.h"

using namespace echem;
static constexpr double PI = 3.14159265358979323846, F = 96485.33212;

static QString dump(const Result &r) {
    QString s;
    for (const Quantity &q : r.values) s += QStringLiteral("%1 = %2 ± %3 %4\n").arg(q.name).arg(q.value).arg(q.error).arg(q.unit);
    for (const Finding &f : r.findings) s += levelName(f.level) + QStringLiteral(": ") + f.text + QLatin1Char('\n');
    return s;
}
static bool near(double a, double b, double rel) { return std::isfinite(a) && std::abs(a / b - 1) < rel; }
static bool has(const Result &r, const QString &part) {
    for (const Finding &x : r.findings)
        if (x.text.contains(part)) return true;
    return false;
}
static const Quantity *value(const Result &r, const QString &name) {
    for (const Quantity &q : r.values)
        if (q.name.startsWith(name)) return &q;
    return nullptr;
}

// pulses of a current into a sheet or sphere of length L (cm): E = 3.8 V + the surface concentration
static Curve gittCurve(bool sphere, double D, double L, double tau, double rest, double dtPulse, double dtRest, double lastRestEarly = 0,
                       double noise = 0, double ir = 0.01) {
    const DiffusionTable u = diffusionTable(sphere, true);
    const double k = D / (L * L), dEs = 0.005, scale = dEs / ((sphere ? 3 : 1) * tau * k);
    std::mt19937 rng(3);
    echem::Normal nz(0, 1);
    Curve c;
    c.meta.areaCm2 = 1;
    auto add = [&](double t, bool on) {
        double v = 3.8 + (on ? ir : 0);
        for (int p = 0; p < 6; ++p) {
            const double s = p * (tau + rest);
            v += scale * (u.at((t - s) * k) - u.at((t - s - tau) * k));
        }
        c.t << t, c.v << v + noise * nz(rng), c.i << (on ? 1e-4 : 0);
    };
    add(0, false);
    for (int p = 0; p < 6; ++p) {
        const double s = p * (tau + rest);
        for (double x = dtPulse; x <= tau + 1e-6; x += dtPulse) add(s + x, true);
        for (double x = dtRest; x <= rest - lastRestEarly + 1e-6; x += dtRest) add(s + tau + x, false);
    }
    return c;
}

class TestTitration : public QObject {
    Q_OBJECT
private slots:
    // the numerical solution itself against the textbook series (Crank): a constant flux into a sheet and a sphere,
    // and the uptake at a constant surface concentration
    void solver() {
        const DiffusionTable a = diffusionTable(false, true), s = diffusionTable(true, true), m = diffusionTable(true, false);
        for (double th : {1e-4, 1e-2, 0.1, 1.0}) {
            double sheet = th + 1 / 3.0, uptake = 1;
            for (int n = 1; n < 400; ++n) {
                sheet -= 2 / (PI * PI) * std::exp(-n * n * PI * PI * th) / (n * n);
                uptake -= 6 / (PI * PI) * std::exp(-n * n * PI * PI * th) / (n * n);
            }
            if (th > 1e-3) QVERIFY2(near(a.at(th), sheet, 1e-3), qPrintable(QString::number(a.at(th) / sheet)));
            if (th > 1e-3) QVERIFY2(near(3 * m.at(th), uptake, 2e-3), qPrintable(QString::number(3 * m.at(th) / uptake)));
        }
        QVERIFY(near(s.at(1e-6), 2 * std::sqrt(1e-6 / PI), 5e-3));   // semi-infinite at first
        QVERIFY(near(s.at(1), 3 + 0.2, 1e-3));                        // 3θ + 1/5 at the end
    }

    void gittSphere_data() {
        QTest::addColumn<double>("tau");
        QTest::newRow("short") << 100.0;
        QTest::newRow("longer") << 1000.0;
    }
    void gittSphere() {   // radius 5 µm: the length in the formula is volume/area = radius/3
        QFETCH(double, tau);
        const double D = 1e-11, R = 5e-4;   // R²/D = 25000 s
        GittInput in;
        in.curve = gittCurve(true, D, R, tau, 20000, tau / 100, 50, 0, 2e-6);
        in.lengthCm = R;
        in.geometry = PittGeometry::Sphere;
        GittDetail d;
        const Result r = titration(in, &d);
        QVERIFY2(near(d.dMedian, D, 0.03), qPrintable(dump(r)));
        QVERIFY2(near(d.dSqrtMedian, D, 0.03), qPrintable(dump(r)));
        QVERIFY(std::abs(d.dMedian - D) < 2.5 * d.dMedianErr);
    }
    void gittSheet() {
        const double D = 1e-11, L = 5e-4;
        GittInput in;
        in.curve = gittCurve(false, D, L, 500, 60000, 5, 50, 0, 2e-6);
        in.lengthCm = L;
        in.geometry = PittGeometry::Slab;
        GittDetail d;
        const Result r = titration(in, &d);
        QVERIFY2(near(d.dMedian, D, 0.03), qPrintable(dump(r)));
        // a length whose meaning is not given: no number
        in.geometry = PittGeometry::Unspecified;
        QVERIFY(!titration(in).reportable());
    }
    void gittCoarseRest() {   // the last point of each rest lies 30 s before the pulse
        const double D = 1e-11, L = 5e-4;
        GittInput in;
        in.curve = gittCurve(false, D, L, 600, 60030, 1, 60, 30, 1e-6);
        in.lengthCm = L;
        in.geometry = PittGeometry::Slab;
        GittDetail d;
        const Result r = titration(in, &d);
        QVERIFY2(near(d.dSqrtMedian, D, 0.04) && near(d.dMedian, D, 0.04), qPrintable(dump(r)));
        QVERIFY2(near(d.pulses[2].tau, 600, 0.003), qPrintable(QString::number(d.pulses[2].tau)));
    }
    void pittResidual_data() {
        QTest::addColumn<bool>("sphere");
        QTest::addColumn<double>("residual");
        for (double x : {0.0, 0.05, -0.05}) {
            QTest::addRow("sheet %g", x) << false << x;
            QTest::addRow("sphere %g", x) << true << x;
        }
    }
    void pittResidual() {
        QFETCH(bool, sphere);
        QFETCH(double, residual);
        const double D = 2e-10, L = 5e-4, hold = (sphere ? 0.8 : 3) * L * L / D, k = D / (L * L);
        const DiffusionTable m = diffusionTable(sphere, false);
        const double i0 = 1e-4;
        std::mt19937 rng(4);
        echem::Normal nz(0, 1e-8);
        Curve c;
        c.meta.areaCm2 = 1;
        c.t << 0, c.v << 3.8, c.i << 0;
        for (int p = 0; p < 4; ++p)
            for (int j = 1; j <= 400; ++j) {
                const double t = hold * j / 400, h = 1e-3 * t;
                const double flux = (m.at((t + h) * k) - m.at((t - h) * k)) / (2 * h * k);
                c.t << p * hold + t, c.v << 3.81 + 0.01 * p, c.i << i0 * (0.5 * flux + residual) + nz(rng);
            }
        GittInput in;
        in.curve = c;
        in.lengthCm = L;
        in.geometry = sphere ? PittGeometry::Sphere : PittGeometry::Slab;
        GittDetail d;
        const Result r = titration(in, &d);
        QVERIFY2(d.pitt && near(d.dMedian, D, 0.04), qPrintable(dump(r)));
        QVERIFY2(std::abs(d.dMedian - D) < 3 * d.dMedianErr, qPrintable(dump(r)));
    }

    void pittLogSampled() {   // too few points at the end of a step are named as the reason
        const double D = 6e-11, R = 5e-4, k = D / (R * R);
        const DiffusionTable m = diffusionTable(true, false);
        for (const double ratio : {1.05, 1.13, 1.6}) {
            std::mt19937 rng(4);
            echem::Normal nz(0, 1e-8);
            Curve c;
            c.meta.areaCm2 = 1;
            c.t << 0, c.v << 3.8, c.i << 0;
            for (int p = 0; p < 4; ++p)
                for (double t = 1; t < 3600; t *= ratio) {
                    const double h = 1e-3 * t, flux = (m.at((t + h) * k) - m.at((t - h) * k)) / (2 * h * k);
                    c.t << p * 3600 + t, c.v << 3.81 + 0.01 * p, c.i << 1e-4 * (0.5 * flux + 0.01) + nz(rng);
                }
            GittInput in;
            in.curve = c, in.lengthCm = R, in.geometry = PittGeometry::Sphere;
            GittDetail d;
            const Result r = titration(in, &d);
            if (ratio < 1.2) QVERIFY2(near(d.dMedian, D, 0.06) && std::abs(d.dMedian - D) < 3 * d.dMedianErr, qPrintable(dump(r)));
            else QVERIFY2(!r.reportable() && dump(r).contains("fewer than six points"), qPrintable(dump(r)));
        }
    }

    // chronocoulometry: K t^½ + Qdl + Qads + residual current, after a quiet pre-step
    static CoulometryData cc(double K, double qdl, double qads, double ires, bool pre, bool back, bool charge, double dt = 1e-3, unsigned seed = 5) {
        std::mt19937 rng(seed);
        echem::Normal nz(0, 1);
        CoulometryData x;
        Curve &c = x.curve;
        c.meta.areaCm2 = 0.07;
        const double tau = 1, t0 = pre ? 0.2 : 0;
        double before = 0;
        const int n = int(std::lround((t0 + (back ? 2 : 1) * tau) / dt));
        for (int k = 1; k <= n; ++k) {
            const double t = k * dt, s = t - t0;
            const bool fwd = s > 1e-9 && s <= tau + 1e-9, rev = s > tau + 1e-9;
            double q = 0;
            if (s > 1e-9) q = K * std::sqrt(s) + qdl + qads + ires * std::min(s, tau);
            if (rev) q -= K * std::sqrt(s - tau) + qdl;
            c.t << t, c.v << (fwd ? 0.7 : 0.0), c.i << (q - before) / dt;   // the mean current of the interval
            before = q;
            if (charge) x.q << q + 2e-9 * nz(rng);
        }
        return x;
    }
    void blankAfterPreStep() {
        AnsonInput in;
        in.data = cc(20e-6, 10e-6, 0, 0, true, false, true);
        in.blank = cc(0, 10e-6, 0, 0, true, false, true, 1e-3, 6);
        in.electrons = 1, in.concMolL = 1e-3;
        AnsonDetail d;
        const Result r = chronocoulometry(in, &d);
        QVERIFY2(near(d.qdl, 10e-6, 0.01) && std::abs(d.qAds) < 0.1e-6, qPrintable(dump(r)));
    }
    void blankWithResidualCurrent() {
        AnsonInput in;
        in.data = cc(20e-6, 5e-6, 8e-6, 5e-6, false, false, true);
        in.blank = cc(0, 5e-6, 0, 5e-6, false, false, true, 1e-3, 6);
        in.electrons = 1, in.concMolL = 1e-3;
        AnsonDetail d;
        const Result r = chronocoulometry(in, &d);
        QVERIFY2(near(d.qdl, 5e-6, 0.01) && d.qdlErr > 0, qPrintable(dump(r)));
        QVERIFY2(near(d.qAds, 8e-6, 0.02), qPrintable(dump(r)));
        QVERIFY2(near(d.forward.slope, 20e-6, 0.02), qPrintable(dump(r)));
    }
    // a blank of sampled current every 5 ms misses its double-layer charge (RC = 0.1 ms): its intercept is about 0, and
    // Qdl = 0 would turn the sample's whole 10 µC double layer into an adsorbed layer of 1e-10 mol/cm²
    void blankMissingChargingTransient() {
        AnsonInput in;
        CoulometryData &s = in.data, &bl = in.blank;
        s.curve.meta.areaCm2 = bl.curve.meta.areaCm2 = 1;
        for (int k = 1; k <= 1000; ++k) {
            const double t = 1e-3 * k;
            s.curve.t << t, s.curve.v << 0.7, s.curve.i << 0;
            s.q << 10e-6 + 20e-6 * std::sqrt(t) + 1e-7 * t;
        }
        for (int k = 1; k <= 200; ++k) {
            const double t = 5e-3 * k;
            bl.curve.t << t, bl.curve.v << 0.7, bl.curve.i << 1e-7 + 10e-6 / 1e-4 * std::exp(-t / 1e-4);
        }
        in.electrons = 1, in.concMolL = 1e-3;
        AnsonDetail d;
        const Result r = chronocoulometry(in, &d);
        QVERIFY2(!std::isfinite(d.gamma) || std::abs(d.gamma) < 2 * d.gammaErr, qPrintable(dump(r)));
        QVERIFY2(dump(r).contains("blank"), qPrintable(dump(r)));
    }
    // 10 µF through 10 Ω, a 100 mV step: Qdl = 1 µC, RC = 100 µs. A current-only blank every 1 ms from 1 ms sees only
    // 0.454 µA of it (0.000454 µC); taking its intercept as Qdl turned the sample's whole 1 µC into Γ ≈ 1e-11 mol/cm².
    // The same blank sampled every 50 µs resolves the transient and gives Qdl
    static CoulometryData rcBlank(double dt) {
        CoulometryData bl;
        bl.curve.meta.areaCm2 = 1;
        const int n = int(std::lround(1.0 / dt));
        for (int k = 1; k <= n; ++k) {
            const double t = dt * k;
            bl.curve.t << t, bl.curve.v << 0.1, bl.curve.i << 1e-6 / 1e-4 * std::exp(-t / 1e-4);
        }
        return bl;
    }
    void blankFastDoubleLayer() {
        AnsonInput in;
        CoulometryData &s = in.data;
        s.curve.meta.areaCm2 = 1;
        for (int k = 1; k <= 1000; ++k) {
            const double t = 1e-3 * k;
            s.curve.t << t, s.curve.v << 0.1, s.curve.i << 0;
            s.q << 1e-6 + 20e-6 * std::sqrt(t);
        }
        in.electrons = 1, in.concMolL = 1e-3;
        in.blank = rcBlank(1e-3);
        AnsonDetail d;
        Result r = chronocoulometry(in, &d);
        QVERIFY2(!std::isfinite(d.gamma) || std::abs(d.gamma) < 2 * d.gammaErr, qPrintable(dump(r)));
        QVERIFY2(dump(r).contains("blank"), qPrintable(dump(r)));
        in.blank = rcBlank(5e-5);
        r = chronocoulometry(in, &d);
        QVERIFY2(std::abs(d.qdl - 1e-6) < std::max(0.05e-6, 3 * d.qdlErr) && d.qdlErr < 0.3e-6 && std::abs(d.qAds) < 3 * d.qAdsErr + 1e-9,
                 qPrintable(QString("qdl %1 ± %2 ").arg(d.qdl).arg(d.qdlErr) + dump(r)));
    }
    void integratedStepBack() {
        AnsonInput in;
        in.data = cc(20e-6, 10e-6, 5e-6, 0, false, true, false);
        in.electrons = 1, in.concMolL = 1e-3;
        AnsonDetail d;
        const Result r = chronocoulometry(in, &d);
        QVERIFY2(d.integrated && near(d.qdl, 10e-6, 0.01) && near(d.qAds, 5e-6, 0.01), qPrintable(dump(r)));
    }

    // a capacitor with a series resistance, between two potentials, at constant current
    // (each point the sum of its own steps, not a formula of the analysis)
    static Curve capacitor(double lo, double hi, double esr, double bend) {
        Curve c;
        const double cap = 1, i = 0.01, dt = 0.5;
        double q = (lo + i * esr) * cap, t = 0;
        c.t << 0, c.v << lo, c.i << -i;   // the discharge before
        for (int cyc = 0; cyc < 3; ++cyc)
            for (int dir : {1, -1})
                for (;;) {
                    q += dir * i * dt;
                    t += dt;
                    const double x = q / cap, open = x - bend * (hi - x) * (hi - x);
                    const double v = open + dir * i * esr;
                    c.t << t, c.v << v, c.i << dir * i;
                    if (dir > 0 ? v >= hi - 1e-9 : v <= lo + 1e-9) break;
                }
        return c;
    }
    void residualCurrentUncertainty() {   // the residual current of a noisy blank counts in the slope: 1.2·√τ per ampere
        AnsonInput in;
        in.data = cc(20e-6, 5e-6, 0, 5e-6, false, false, true);
        in.blank = cc(0, 5e-6, 0, 5e-6, false, false, true, 1e-3, 6);
        std::mt19937 rng(9);
        echem::Normal nz(0, 1);
        for (double &q : in.blank.q) q += 3e-7 * nz(rng);
        in.electrons = 1, in.concMolL = 1e-3;
        AnsonDetail d;
        const Result r = chronocoulometry(in, &d);
        QVERIFY2(d.residualErr > 0 && d.forward.slopeErr > 1.1 * d.residualErr && d.forward.slopeErr < 1.5 * d.residualErr + 1e-7, qPrintable(dump(r)));
        QVERIFY(d.forward.interceptErr > 0.25 * d.residualErr);
    }
    // the blank's residual current and its Qdl come from one line: their errors are correlated (the intercept against the
    // slope), and since Qdl is subtracted the correlation adds to the uncertainty of the adsorbed charge (0.8.2: 1/1.33)
    void adsorbedChargeBlankCovariance() {
        AnsonInput in;
        in.data = cc(20e-6, 5e-6, 0, 5e-6, false, false, true);
        in.electrons = 1, in.concMolL = 1e-3;
        const CoulometryData clean = cc(0, 5e-6, 0, 5e-6, false, false, true, 1e-3, 6);
        std::mt19937 rng(11);
        echem::Normal nz(0, 1);
        double s1 = 0, s2 = 0, e2 = 0;
        const int N = 150;
        for (int t = 0; t < N; ++t) {
            in.blank = clean;
            for (double &q : in.blank.q) q += 3e-7 * nz(rng);
            AnsonDetail d;
            chronocoulometry(in, &d);
            s1 += d.qAds, s2 += d.qAds * d.qAds, e2 += d.qAdsErr * d.qAdsErr;
        }
        const double sd = std::sqrt((s2 - s1 * s1 / N) / (N - 1)), ratio = std::sqrt(e2 / N) / sd;
        QVERIFY2(ratio > 0.85 && ratio < 1.3, qPrintable(QStringLiteral("uncertainty/scatter %1 (scatter %2 µC)").arg(ratio).arg(sd * 1e6)));
    }
    void sampledCurrentIntercept() {   // instantaneous samples of S/(2√t): the intercept is 0 within its ±
        for (int first : {1, 0}) {     // and in a file that starts at t = 0
            AnsonInput in;
            Curve &c = in.data.curve;
            for (int k = first; k <= 100; ++k) c.t << 0.01 * k, c.v << 0.7, c.i << 100e-6 / (2 * std::sqrt(0.01 * std::max(k, 1)));
            in.areaCm2 = 0.07, in.electrons = 1, in.concMolL = 1e-3;
            AnsonDetail d;
            const Result r = chronocoulometry(in, &d);
            QVERIFY2(std::abs(d.forward.intercept) < 1.02 * d.forward.interceptErr && d.forward.interceptErr > 7e-6, qPrintable(dump(r)));
        }
    }
    void sphereUncertaintyOfLongPulse() {   // Dτ/R² = 0.09: D goes with the third power of ΔEt/ΔEs, not with the square
        const double D = 1e-11, R = 5e-4;
        GittInput in;
        in.curve = gittCurve(true, D, R, 2250, 40000, 22.5, 50, 0, 5e-5);
        in.lengthCm = R;
        in.geometry = PittGeometry::Sphere;
        GittDetail d;
        const Result r = titration(in, &d);
        QVERIFY(!d.pulses.isEmpty());
        const GittPulse &p = d.pulses[1];
        QVERIFY2(p.dErr / p.d > 1.4 * 2 * p.dEsErr / std::abs(p.dEs), qPrintable(dump(r)));
    }
    // Dτ/R² = 0.04: the slope-derived D of a sphere is iterated, so it changes with ΔEs by about 2.6 times (not 2 as for
    // a plane): its uncertainty from ΔEs must carry that (0.8.2: 24 % too small)
    void sphereSlopeDUncertainty() {
        const double D = 1e-11, R = 5e-4;
        GittInput in;
        in.curve = gittCurve(true, D, R, 1000, 40000, 10, 50, 0, 5e-5);
        in.lengthCm = R;
        in.geometry = PittGeometry::Sphere;
        GittDetail d;
        const Result r = titration(in, &d);
        QVERIFY(d.pulses.size() > 1);
        const GittPulse &p = d.pulses[1];
        QVERIFY2(std::isfinite(p.dSqrt) && p.dSqrtErr > 0, qPrintable(dump(r)));
        const double rel = p.dSqrtErr / p.dSqrt, slopeRel = 2 * p.slopeErr / std::abs(p.slope), esRel = 2 * p.dEsErr / std::abs(p.dEs);
        const double fromEs = std::sqrt(std::max(0.0, rel * rel - slopeRel * slopeRel)) / esRel;
        QVERIFY2(fromEs > 1.2 && fromEs < 1.45, qPrintable(QString::number(fromEs)));
    }
    // sphere, R = 10 µm, 100 s pulse every 1 s, D = 8e-10 cm²/s (Dτ/R² = 0.08): the relaxed rise drifts by 1 % over the
    // rest's last fifth. The endpoint D changes with the rise also through the intercept of the iterated fit; its ± must
    // carry the whole change (0.8.3 before: 2.86 % against 3.23 %)
    void sphereEndpointDUncertainty() {
        const double D = 8e-10, R = 1e-3, tau = 100, rest = 20000;
        auto run = [&](double drift, GittPulse *out) {
            GittInput in;
            in.curve = gittCurve(true, D, R, tau, rest, 1, 50);
            Curve &c = in.curve;
            const double s = tau + rest, from = s + tau + 0.8 * rest;
            for (int k = 0; k < c.t.size(); ++k)
                if (c.t[k] > from && c.t[k] <= s + tau + rest + 1e-6) c.v[k] += drift * (c.t[k] - from) / (0.2 * rest);
            in.lengthCm = R;
            in.geometry = PittGeometry::Sphere;
            GittDetail d;
            const Result r = titration(in, &d);
            if (d.pulses.size() > 1) *out = d.pulses[1];
            return dump(r);
        };
        GittPulse up, down;
        const QString ru = run(5e-5, &up), rd = run(-5e-5, &down);
        QVERIFY2(std::isfinite(up.d) && std::isfinite(down.d) && up.dErr > 0, qPrintable(ru));
        const double esRel = up.dEsErr / std::abs(up.dEs), real = std::abs(std::log(up.d / down.d)) / 2;   // the rises differ by 2·dEsErr
        const double given = up.dErr / up.d;
        QVERIFY2(std::abs(esRel - 0.01) < 0.002, qPrintable(QString::number(esRel)));
        QVERIFY2(given > 0.95 * real && given < 1.2 * real, qPrintable(QStringLiteral("± %1 %, change %2 %").arg(100 * given).arg(100 * real)));
    }
    void slowRestBeforeDischarge() {   // a rest logged every 30 s before a discharge every 1 s
        for (double bend : {0.0, 0.3}) {
            GcdInput in;
            Curve &c = in.curve;
            const double I = 0.05, R = 4, Q = 5;   // 100 s
            for (int k = 0; k <= 50; ++k) c.t << 2 * k, c.v << 0.01 * 2 * k + I * R, c.i << I;
            for (int k = 1; k <= 20; ++k) c.t << 100 + 30 * k, c.v << 1.0, c.i << 0;
            const double t0 = c.t.last() + 29;
            for (int k = 1; k <= 75; ++k) {
                const double x = I * k / Q;
                c.t << t0 + k, c.v << 1 - x - bend * x * (1.5 - x) - I * R, c.i << -I;
            }
            // the file's step table gives the switch: the discharge is 75 s, not the 29 s before it as well (0.8.2: 104 s,
            // 39 % too much charge)
            in.switchTimes << 0 << 100 << t0;
            GcdDetail d;
            Result r = chargeDischarge(in, &d);
            QVERIFY(!d.cycles.isEmpty());
            GcdCycle k = d.cycles.last();
            QVERIFY2(std::abs(k.esr - R) < std::max(0.1, 2 * k.esrErr) && k.esrErr < 0.5, qPrintable(QStringLiteral("%1 ± %2\n").arg(k.esr).arg(k.esrErr) + dump(r)));
            QVERIFY2(std::abs(k.qDischarge - I * 75) < 0.01 * I * 75, qPrintable(QStringLiteral("%1 C\n").arg(k.qDischarge) + dump(r)));
            // without it a late switch and lost readings look alike: both ends are in the ±
            in.switchTimes.clear();
            r = chargeDischarge(in, &d);
            k = d.cycles.last();
            QVERIFY2(std::abs(k.esr - R) <= 1.01 * k.esrErr && std::abs(k.qDischarge - I * 75) <= 1.01 * k.qErr * k.qDischarge &&
                         dump(r).contains("look the same"),
                     qPrintable(QStringLiteral("%1 ± %2 Ω, %3 C\n").arg(k.esr).arg(k.esrErr).arg(k.qDischarge) + dump(r)));
        }
    }
    // 1 F, 5 Ω, resting at 1.000 V (read every 10 s), 10 mA discharge from 100 to 120 s every 1 s, the first four readings
    // lost: from the times alone the switch was at 100 s or at 104 s. 0.8.3 before: taken as 104 s, 160 mC and 9 Ω
    void lostReadingsAfterSlowRest() {
        GcdInput in;
        Curve &c = in.curve;
        const double I = 0.01, R = 5;
        for (int k = 0; k <= 10; ++k) c.t << 10 * k, c.v << 1.0, c.i << 0;
        for (int k = 105; k <= 120; ++k) c.t << k, c.v << 1 - I * (k - 100) - I * R, c.i << -I;
        for (int k = 1; k <= 5; ++k) c.t << 120 + 10 * k, c.v << 0.8, c.i << 0;
        GcdDetail d;
        Result r = chargeDischarge(in, &d);
        QVERIFY(!d.cycles.isEmpty());
        GcdCycle k = d.cycles.last();
        const QString got = QStringLiteral("%1 ± %2 Ω, %3 ± %4 mC\n").arg(k.esr).arg(k.esrErr).arg(k.qDischarge * 1e3).arg(k.qErr * k.qDischarge * 1e3);
        QVERIFY2(std::abs(k.esr - R) <= 1.01 * k.esrErr && k.esrErr < 2.5, qPrintable(got + dump(r)));
        QVERIFY2(std::abs(k.qDischarge - 0.2) <= 1.01 * k.qErr * k.qDischarge && k.qErr * k.qDischarge < 0.025, qPrintable(got + dump(r)));
        QVERIFY2(dump(r).contains("look the same"), qPrintable(dump(r)));
        in.switchTimes << 100;
        r = chargeDischarge(in, &d);
        k = d.cycles.last();
        QVERIFY2(std::abs(k.esr - R) < 0.1 && std::abs(k.qDischarge - 0.2) < 0.002 && !dump(r).contains("look the same"),
                 qPrintable(QStringLiteral("%1 Ω, %2 C\n").arg(k.esr).arg(k.qDischarge) + dump(r)));
    }
    void firstDischargeReadingMissing() {   // 1 F, 0.1 Ω, ±10 mA, every 1 s; the reading 1 s after the switch is lost
        GcdInput in;
        Curve &c = in.curve;
        const double I = 0.01, R = 0.1;
        for (int k = 0; k <= 100; ++k) c.t << k, c.v << I * k + I * R, c.i << I;
        for (int k = 2; k <= 60; ++k) c.t << 100 + k, c.v << 1 - I * k - I * R, c.i << -I;
        GcdDetail d;
        const Result r = chargeDischarge(in, &d);
        QVERIFY(!d.cycles.isEmpty());
        const GcdCycle &k = d.cycles.last();
        QVERIFY2(std::abs(k.esr - R) < std::max(0.02, 2 * k.esrErr), qPrintable(QStringLiteral("%1 ± %2\n").arg(k.esr).arg(k.esrErr) + dump(r)));
        QVERIFY2(std::abs(k.qDischarge - I * 60) < 0.01 * I * 60, qPrintable(QStringLiteral("%1 C\n").arg(k.qDischarge) + dump(r)));
    }
    void selfDischargeSteppedSampling() {   // every second, then every minute: ± is the noise of a reading
        std::mt19937 rng(4);
        echem::Normal nz(0, 1);
        GcdInput in;
        Curve &c = in.curve;
        for (int k = 0; k <= 60; ++k) c.t << 10 * k, c.v << std::min(1.0, 0.02 * k), c.i << (k < 50 ? 1e-2 : 1e-4);
        for (int k = 1; k <= 660; ++k) {
            const double t = k <= 60 ? k : 60 + 60.0 * (k - 60);
            c.t << 600 + t, c.v << 0.9 + 0.1 * std::exp(-t / 200) + 1e-4 * nz(rng), c.i << 0;
        }
        GcdDetail d;
        const Result r = chargeDischarge(in, &d);
        QVERIFY(d.restSeg >= 0);
        QVERIFY2(d.vErr > 0.7e-4 && d.vErr < 2.5e-4, qPrintable(QString::number(d.vErr)));
    }
    void energyWindow() {
        GcdInput in;
        GcdDetail d;
        in.curve = capacitor(-1, 0, 10, 0);
        Result r = chargeDischarge(in, &d);
        QVERIFY2(!value(r, QStringLiteral("Energy")), qPrintable(dump(r)));
        QVERIFY(has(r, QStringLiteral("energy efficiency")));
        QVERIFY2(value(r, QStringLiteral("Coulombic")), qPrintable(dump(r)));
        in.curve = capacitor(0, 1, 10, 0);   // mean 0.4 V out, 0.6 V in
        r = chargeDischarge(in, &d);
        QVERIFY2(value(r, QStringLiteral("Energy")) && std::abs(value(r, QStringLiteral("Energy"))->value - 100 * 0.4 / 0.6) < 1, qPrintable(dump(r)));
    }
    void esrCurved() {
        GcdInput in;
        GcdDetail d;
        for (double bend : {0.0, 0.3, 0.8}) {
            in.curve = capacitor(0, 1, 4, bend);
            const Result r = chargeDischarge(in, &d);
            QVERIFY2(near(d.cycles.last().esr, 4, 0.05), qPrintable(QString::number(bend) + dump(r)));
        }
    }
};

QTEST_GUILESS_MAIN(TestTitration)
#include "test_titration.moc"
