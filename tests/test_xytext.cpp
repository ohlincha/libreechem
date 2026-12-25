// The text export of Gamry's analysis program: made-up curves and spectra written as the export writes them.
#include "core/cv.h"
#include "core/methods.h"
#include "core/transients.h"
#include "core/xytext.h"

#include <QTemporaryDir>
#include <QtTest>

using namespace echem;

class TestXyText : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    using Column = QVector<QPair<double, double>>;
    static QString number4(double v) {   // 1.234e+000
        QString s = QString::number(v, 'e', 3);
        const int k = int(s.indexOf('e'));
        return s.left(k + 2) + s.mid(k + 2).rightJustified(3, '0');
    }
    static QString panel(const QStringList &titles, const QVector<Column> &cols) {
        QString s = QStringLiteral("XY\r\n");
        for (int k = 0; k < titles.size(); ++k) s += (k ? "\t\t" : "\t") + titles[k];
        s += "\r\n";
        qsizetype n = 0;
        for (const Column &c : cols) n = std::max(n, c.size());
        for (qsizetype r = 0; r < n; ++r) {
            QStringList cells;
            for (const Column &c : cols) {
                if (r < c.size()) cells << number4(c[r].first) << number4(c[r].second);
                else cells << QString() << QString();
            }
            s += cells.join('\t') + "\r\n";
        }
        return s + QString(2 * titles.size() - 1, '\t') + "\r\n";
    }
    QString write(const QString &name, const QString &text) {
        const QString p = dir_.filePath(name);
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly)) return {};
        f.write(text.toUtf8());
        return p;
    }
    static Spectrum cell(double r0, double r1, double q, double n) {
        const Circuit c(QStringLiteral("R0-p(R1,Q1)"));
        Spectrum s;
        for (int k = 0; k <= 60; ++k) s.freq << 1e5 * std::pow(10, -k / 10.0);
        s.z = c.impedance(s.freq, {r0, r1, q, n});
        return s;
    }
    static QString nyquist(const Spectrum &s) {
        Column c;
        for (const cplx &z : s.z) c << qMakePair(z.real(), -z.imag());
        return panel({"ZCURVE (made.dta)"}, {c});
    }
    static QString bode(const Spectrum &s) {
        Column m, p;
        for (int k = 0; k < s.z.size(); ++k) {
            m << qMakePair(s.freq[k], std::abs(s.z[k]));
            p << qMakePair(s.freq[k], std::arg(s.z[k]) * 180 / M_PI);
        }
        return panel({"ZCURVE (made.dta)", "Y2 - ZCURVE (made.dta)"}, {m, p});
    }
    static Column sweep(double from, double to, double step) {
        Column c;
        const int n = int(std::lround(std::abs(to - from) / step));
        for (int k = 0; k <= n; ++k) {
            const double e = from + (to - from) * k / n;
            c << qMakePair(e, (to > from ? 1 : -1) * (1e-5 + 1e-4 * std::exp(-std::pow((e - 0.2) / 0.05, 2))));
        }
        return c;
    }

private slots:
    void spectrumWithFrequencies() {
        const Spectrum s = cell(10, 50, 1e-5, 0.9);
        for (const QString &text : {nyquist(s) + bode(s), bode(s) + nyquist(s), nyquist(s) + nyquist(s) + bode(s), bode(s)}) {
            const QString p = write("both.txt", text);
            QCOMPARE(kindOf(p), Kind::Impedance);
            const EisData e = loadImpedance(p);
            QVERIFY(!e.noFrequency);
            QVERIFY(e.meta.assumptions.isEmpty());
            QCOMPARE(e.s.freq.size(), s.freq.size());
            for (int k = 0; k < s.freq.size(); ++k) {
                QVERIFY(std::abs(e.s.freq[k] / s.freq[k] - 1) < 1e-3);
                QVERIFY(std::abs(e.s.z[k] - s.z[k]) < 2e-3 * std::abs(s.z[k]));
            }
        }
    }
    void panelsThatDoNotAgree() {
        const Spectrum s = cell(10, 50, 1e-5, 0.9), other = cell(20, 90, 1e-5, 0.9);
        const EisData e = loadImpedance(write("differ.txt", nyquist(other) + bode(s)));
        QVERIFY(std::abs(e.s.z[60] - s.z[60]) < 0.1);   // the one with the frequencies
        QCOMPARE(e.meta.assumptions.size(), 1);
        Spectrum up = s;   // the Nyquist panel from low to high frequency: turned round
        std::reverse(up.z.begin(), up.z.end());
        const EisData t = loadImpedance(write("turned.txt", nyquist(up) + bode(s)));
        QVERIFY(std::abs(t.s.z[0] - s.z[0]) < 0.05);
        QVERIFY(t.meta.assumptions.isEmpty());
    }
    void spectrumWithoutFrequencies() {
        const Spectrum s = cell(10, 50, 1e-5, 0.9);
        const QString p = write("nyquist.txt", nyquist(s));
        QCOMPARE(kindOf(p), Kind::Impedance);
        try {
            loadImpedance(p);
            QFAIL("a spectrum without frequencies was taken for a whole one");
        } catch (const LoadError &e) {
            QVERIFY(e.message().contains("No frequencies in the export"));
        }
        const EisData e = loadImpedance(p, Frequencies::Optional);
        QVERIFY(e.noFrequency);
        const ArcCircle a = arcCircle(e.s);
        QVERIFY2(a.ok, qPrintable(a.why));
        QVERIFY(std::abs(a.left - 10) < std::max(0.3, 2 * a.leftErr));
        QVERIFY(std::abs(a.right - 60) < std::max(0.3, 2 * a.rightErr));
        QVERIFY(a.leftErr < 2 && a.rightErr < 2);
        // from low to high frequency: the same
        Spectrum up = s;
        std::reverse(up.z.begin(), up.z.end());
        const ArcCircle b = arcCircle(loadImpedance(write("up.txt", nyquist(up)), Frequencies::Optional).s);
        QVERIFY(std::abs(b.right - a.right) < 1e-6);
        // cut off before the top: no reading
        Spectrum cut = s;
        cut.z.resize(18), cut.freq.resize(18);
        QVERIFY(!arcCircle(cut).ok);
    }
    void axesThatAreSomethingElse() {
        const Spectrum s = cell(10, 5000, 1e-7, 0.9);
        auto refused = [&](const QString &text, const QString &says) {
            try {
                loadImpedance(write("axes.txt", text), Frequencies::Optional);
            } catch (const LoadError &e) {
                return e.message().contains(says);
            }
            return false;
        };
        // Z'' upward instead of -Z''
        Spectrum turned = s;
        for (cplx &z : turned.z) z = std::conj(z);
        QVERIFY(refused(nyquist(turned), "-Z"));
        // Z' and Z'' against the frequency instead of |Z| and the phase
        Column re, im, minus;
        for (int k = 0; k < s.z.size(); ++k) {
            re << qMakePair(s.freq[k], s.z[k].real());
            im << qMakePair(s.freq[k], s.z[k].imag());
            minus << qMakePair(s.freq[k], -s.z[k].imag());
        }
        const QStringList titles{"ZCURVE (made.dta)", "Y2 - ZCURVE (made.dta)"};
        QVERIFY(refused(panel(titles, {re, im}), "phase"));
        QVERIFY(refused(panel(titles, {re, minus}), "phase"));
        // with small values only the Nyquist plot beside it tells
        const Spectrum low = cell(10, 50, 1e-5, 0.9);
        for (double sign : {1.0, -1.0}) {
            Column a, b;
            for (int k = 0; k < low.z.size(); ++k) a << qMakePair(low.freq[k], low.z[k].real()), b << qMakePair(low.freq[k], sign * low.z[k].imag());
            const EisData e = loadImpedance(write("both-axes.txt", nyquist(low) + panel(titles, {a, b})));
            for (int k = 0; k < low.z.size(); ++k) QVERIFY(std::abs(e.s.z[k] - low.z[k]) < 2e-3 * std::abs(low.z[k]));
        }
        // without it: the phase of |Z| has to go with its slope
        for (const Spectrum &w : {cell(10, 50, 1e-5, 0.9), cell(5, 3, 1e-5, 0.8), cell(1, 0.5, 1e-3, 0.9)}) {
            for (double sign : {1.0, -1.0}) {
                Column a, b;
                for (int k = 0; k < w.z.size(); ++k) a << qMakePair(w.freq[k], w.z[k].real()), b << qMakePair(w.freq[k], sign * w.z[k].imag());
                bool said = false;
                try {
                    said = loadImpedance(write("alone.txt", panel(titles, {a, b}))).meta.assumptions.join(' ').contains("Z'");
                } catch (const LoadError &x) {
                    said = x.message().contains("Z'");
                }
                QVERIFY2(said, qPrintable(QString::number(w.z.last().real())));
            }
        }
        for (const Spectrum &w : {cell(10, 50, 1e-5, 0.9), cell(5, 3, 1e-5, 0.8), cell(100, 1, 1e-6, 0.9), cell(100, 1e-4, 1e-6, 0.9), cell(0.05, 1e6, 2, 0.97), cell(10, 5000, 1e-7, 0.9)}) {
            const EisData e = loadImpedance(write("bode.txt", bode(w)));
            QVERIFY2(e.meta.assumptions.isEmpty(), qPrintable(e.meta.assumptions.join(' ')));
            for (int k = 0; k < w.z.size(); ++k) QVERIFY(std::abs(e.s.z[k] - w.z[k]) < 2e-3 * std::abs(w.z[k]));
        }
        // frequencies that differ between the two curves: said
        Column m, p;
        for (int k = 0; k < low.z.size(); ++k)
            m << qMakePair(low.freq[k], std::abs(low.z[k])), p << qMakePair(low.freq[k] * (k == 5 ? 1.1 : 1), std::arg(low.z[k]) * 180 / M_PI);
        const EisData e = loadImpedance(write("shifted.txt", panel(titles, {m, p})));
        QCOMPARE(e.s.freq.size(), low.freq.size() - 1);
        QVERIFY(e.meta.assumptions.join(' ').contains("1 points"));
    }
    void resistanceOfABlockingCell() {
        const Circuit c(QStringLiteral("R0-Q1"));
        Spectrum s;
        for (int k = 0; k <= 50; ++k) s.freq << 1e5 * std::pow(10, -k / 10.0);
        s.z = c.impedance(s.freq, {5, 1e-4, 0.9});
        const Result r = conductivity(loadImpedance(write("block.txt", nyquist(s)), Frequencies::Optional), 0.01, 1.0);
        QVERIFY(r.reportable());
        QVERIFY(std::abs(r.values[1].value - 5) <= std::max(0.02, 2 * r.values[1].error));
        QVERIFY(r.values[1].error > 0);
        for (const Finding &f : r.findings) QVERIFY2(!f.text.contains("Hz"), qPrintable(f.text));   // the rank is no frequency
    }
    void transferenceNumber() {
        // Rb 10, Ri 50 -> 52 ohm, 10 mV, Iss from t+ = 0.4
        const double dv = 0.01, rb = 10, ri = 50, rs = 52, i0 = dv / (rb + ri), t = 0.4;
        const double iss = t * i0 * dv / (dv - i0 * ri + t * i0 * rs);
        Column ca, cottrell;
        for (int k = 0; k <= 500; ++k) ca << qMakePair(10.0 * k, iss + (i0 - iss) * std::exp(-k / 40.0));
        for (int k = 1; k <= 500; ++k) cottrell << qMakePair(1 / std::sqrt(10.0 * k), ca[k].second);
        const QString curve = panel({"CURVE (made.dta)"}, {ca}) + panel({QStringLiteral("T^-½STEP1 (made.dta)")}, {cottrell});
        auto run = [&](const QString &before, const QString &after) {
            BruceVincentInput in;
            in.before = loadImpedance(before, Frequencies::Optional);
            in.after = loadImpedance(after, Frequencies::Optional);
            in.polarisation = loadCurve(write("ca.txt", curve));
            in.symmetricMetalCell = true;
            in.dV = dv;
            return bruceVincent(in);
        };
        const Spectrum b = cell(rb, ri, 1e-5, 0.9), a = cell(rb, rs, 1e-5, 0.9);
        const Result whole = run(write("b.txt", nyquist(b) + bode(b)), write("a.txt", nyquist(a) + bode(a)));
        const Result circles = run(write("bn.txt", nyquist(b)), write("an.txt", nyquist(a)));
        QVERIFY(whole.reportable() && circles.reportable());
        QVERIFY(std::abs(whole.values[0].value - t) < 0.02);
        QVERIFY(std::abs(circles.values[0].value - whole.values[0].value) < std::max(0.02, 2 * circles.values[0].error));
        QVERIFY(circles.values[0].error >= whole.values[0].error);
    }
    void voltammogram() {
        Column one = sweep(0, 0.5, 0.002), two;
        one << sweep(0.5, 0, 0.002).mid(1);
        two = one.mid(1);
        const QString text = panel({"CURVE1 (made 50mV.dta)", "CURVE2 (made 50mV.dta)"}, {one, two});
        const QString p = write("cycles.txt", text);
        QCOMPARE(kindOf(p), Kind::Curve);
        const XyQuestion q = xyQuestion(p);
        QVERIFY(q.open() && !q.askX && !q.askY);
        QCOMPARE(q.x, XyAnswer::XPotential);
        QVERIFY(std::abs(q.suggestedRate - 0.05) < 1e-9);
        Curve c = loadCurve(p);   // not answered: no scan rate is made up
        QCOMPARE(c.meta.experiment, QString("CV"));
        QVERIFY(!(scanRateOf(c) > 0));
        QVERIFY(c.meta.assumptions.join(' ').contains("suggests 50 mV/s"));
        QCOMPARE(splitByRate(c).size(), 1);
        QVERIFY(!hasXyAnswer(p));
        XyAnswer a;
        a.scanRate = 0.02;
        setXyAnswer(p, a);
        c = loadCurve(p);
        QCOMPARE(c.i.size(), one.size() + two.size());
        QCOMPARE(c.cycle.last(), 2);
        QVERIFY(std::abs(scanRateOf(c) - 0.02) < 1e-9);
        QVERIFY(std::abs(c.t.last() - 100) < 0.2);   // 1 V each cycle at 20 mV/s
        CvInput in;
        in.curves = {c};
        CvDetail d;
        cyclicVoltammetry(in, &d);
        QVERIFY(d.curves[0].anodic.found && std::abs(d.curves[0].anodic.ep - 0.2) < 0.01);
    }
    void linearSweep() {
        const QString p = write("sweep.txt", panel({"CURVE (made.dta)"}, {sweep(2, 5, 0.002)}));
        const XyQuestion q = xyQuestion(p);
        QCOMPARE(q.x, XyAnswer::XPotential);
        QVERIFY(!q.askX);
        QVERIFY(!(q.suggestedRate > 0));
        QCOMPARE(loadCurve(p).meta.experiment, QString("LSV"));
    }
    void timeRecord() {
        Column c;   // 0.1 s apart from -10 s: 4 digits stand still after 1000 s
        for (int k = 0; k <= 20000; ++k) c << qMakePair(-10 + 0.1 * k, 1e-5 + 1e-4 * std::exp(-k / 3000.0));
        const QString p = write("time.txt", panel({"CURVE (made.dta)"}, {c}));
        QVERIFY(!xyQuestion(p).open());
        const Curve r = loadTransient(p);
        QCOMPARE(r.meta.experiment, QString("CHRONOA"));
        QCOMPARE(r.t.size(), 20001);
        for (int k = 1; k < r.t.size(); ++k) QVERIFY(r.t[k] > r.t[k - 1]);
        QVERIFY(std::abs(r.t.last() - 1990) < 1);
    }
    void inDoubt() {
        Column c;
        for (int k = 0; k <= 50; ++k) c << qMakePair(0.1 * k, 0.3 + 0.001 * k);
        const QString p = write("short.txt", panel({"CURVE (made.dta)"}, {c}));
        const XyQuestion q = xyQuestion(p);
        QVERIFY(q.askX && q.askY);
        XyAnswer a;
        a.x = XyAnswer::XTime, a.y = XyAnswer::YPotential, a.current = 1e-3;
        setXyAnswer(p, a);
        Curve r = loadCurve(p);
        QCOMPARE(r.meta.experiment, QString("CHRONOP"));
        QCOMPARE(r.i[3], 1e-3);
        QVERIFY(std::abs(r.v[0] - 0.3) < 1e-9);
        a.x = XyAnswer::XPotential, a.y = XyAnswer::YCurrent;
        setXyAnswer(p, a);
        r = loadCurve(p);
        QCOMPARE(r.meta.experiment, QString("LSV"));
        QVERIFY(std::abs(r.i[0] - 0.3) < 1e-9);
        // the potential's own transform beside it: a potential, no question but the current
        Column w;
        for (int k = 1; k <= 50; ++k) w << qMakePair(std::sqrt(50.0 / k) - 1, 0.3);
        const XyQuestion u = xyQuestion(write("wave.txt", panel({"TFLSTEP1 (made.dta)"}, {w}) + panel({"CURVE (made.dta)"}, {c})));
        QVERIFY(!u.askX && !u.askY && u.open());
        QCOMPARE(u.y, XyAnswer::YPotential);
    }
    void severalMeasurements() {
        const Curve c = loadCurve(write("two.txt", panel({"CURVE (one.dta)", "CURVE (two.dta)"}, {sweep(2, 5, 0.01), sweep(2, 4, 0.01)})));
        QCOMPARE(c.i.size(), 301);
        QVERIFY(c.meta.assumptions.join(' ').contains("2 measurements"));
    }
    void damaged() {
        auto refused = [this](const QString &text) {
            const QString p = write("bad.txt", text);
            QCOMPARE(kindOf(p), Kind::Unknown);
            QVERIFY_THROWS_EXCEPTION(LoadError, loadCurve(p));
            QVERIFY_THROWS_EXCEPTION(LoadError, loadImpedance(p, Frequencies::Optional));
        };
        refused("XY\r\n\tCURVE (made.dta)\r\n");                     // no points
        refused("XY\r\n\t\r\n1\t2\r\n");                             // no title
        refused("XY\r\n\tTFLSTEP1 (made.dta)\r\n1\t2\r\n");   // only what is not read
        QString s = panel({"CURVE (made.dta)"}, {sweep(2, 5, 0.01)});
        s.replace("\r\n2.100e+000\t", "\r\n2.1x0e+000\t");
        s.chop(20);   // the last row is cut
        const Curve c = loadCurve(write("cut.txt", s));
        QVERIFY(c.i.size() >= 298 && c.i.size() <= 300);
        QVERIFY(c.meta.assumptions.join(' ').contains("unreadable"));
        // half a Bode plot
        const Spectrum z = cell(10, 50, 1e-5, 0.9);
        Column m;
        for (int k = 0; k < z.z.size(); ++k) m << qMakePair(z.freq[k], std::abs(z.z[k]));
        QVERIFY_THROWS_EXCEPTION(LoadError, loadImpedance(write("half.txt", panel({"ZCURVE (made.dta)"}, {m})), Frequencies::Optional));
    }
    void ratesInNames_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<double>("mvs");
        QTest::newRow("plain") << "cell 0.1mV" << 0.1;
        QTest::newRow("per second") << "cell_50 mV/s" << 50.0;
        QTest::newRow("vs-1") << "20mVs-1 b" << 20.0;
        QTest::newRow("comma") << "0,5mv" << 0.5;
        QTest::newRow("micro") << QStringLiteral("100 µV") << 0.1;
        QTest::newRow("volts") << "cell 3.8V" << 0.0;
        QTest::newRow("none") << "cell 7 mV2x 4 mg" << 7.0;
        QTest::newRow("nothing") << "cell 4 mg" << 0.0;
    }
    void ratesInNames() {
        QFETCH(QString, name);
        QFETCH(double, mvs);
        const double v = scanRateIn(name);
        if (mvs > 0) QVERIFY(std::abs(v * 1e3 - mvs) < 1e-9);
        else QVERIFY(!(v > 0));
    }
    void threeColumnsWithoutNames() {
        const Spectrum s = cell(10, 50, 1e-5, 0.9);
        QString t;
        for (int k = 0; k < s.z.size(); ++k) t += QStringLiteral("%1\t%2\t%3\r\n").arg(s.freq[k]).arg(s.z[k].real()).arg(s.z[k].imag());
        const QString p = write("plain.txt", t);
        QCOMPARE(kindOf(p), Kind::Impedance);
        QCOMPARE(loadImpedance(p).s.z.size(), s.z.size());
    }
};

QTEST_GUILESS_MAIN(TestXyText)
#include "test_xytext.moc"
