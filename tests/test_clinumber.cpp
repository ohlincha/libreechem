// Numbers on the command line (echemcheck, g1010run): a point or one comma as the decimal sign; anything else
// stops the command with a message naming the option. Synthetic values; the public sample file of tests/data.
#include "core/clinumber.h"

#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

class TestCliNumber : public QObject {
    Q_OBJECT
    struct Run {
        int code;
        QString out, err;
    };
    Run run(const QString &program, const QStringList &a) {
        QProcess p;
        p.start(program, a);
        p.waitForFinished(60000);
        return {p.exitCode(), QString::fromUtf8(p.readAllStandardOutput()), QString::fromUtf8(p.readAllStandardError())};
    }
private slots:
    void parse_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<bool>("ok");
        QTest::addColumn<double>("value");
        QTest::newRow("point") << "0.05" << true << 0.05;
        QTest::newRow("comma") << "0,05" << true << 0.05;
        QTest::newRow("negative comma") << "-1,5" << true << -1.5;
        QTest::newRow("spaces") << " 2,5 " << true << 2.5;
        QTest::newRow("exponent") << "1e-3" << true << 1e-3;
        QTest::newRow("whole") << "7" << true << 7.0;
        QTest::newRow("empty") << "" << false << 0.0;
        QTest::newRow("both signs") << "1,234.5" << false << 0.0;
        QTest::newRow("two commas") << "1,2,3" << false << 0.0;
        QTest::newRow("comma first") << ",5" << false << 0.0;
        QTest::newRow("comma last") << "5," << false << 0.0;
        QTest::newRow("comma exponent") << "1,5e3" << false << 0.0;
        QTest::newRow("word") << "abc" << false << 0.0;
        QTest::newRow("unit") << "0.1g" << false << 0.0;
        QTest::newRow("nan") << "nan" << false << 0.0;
        QTest::newRow("inf") << "inf" << false << 0.0;
    }
    void parse() {
        QFETCH(QString, text);
        QFETCH(bool, ok);
        QFETCH(double, value);
        double v = -99;
        QCOMPARE(clinum::parseNumber(text, &v), ok);
        if (ok) QCOMPARE(v, value);
        else QCOMPARE(v, -99.0);
    }
    void ranges() {
        double v = 0;
        int n = 0;
        QString why;
        QVERIFY(clinum::number("--bet", "0,3", &v, &why, 0, 1));
        QCOMPARE(v, 0.3);
        QVERIFY(!clinum::number("--bet", "1,3", &v, &why, 0, 1));
        QVERIFY2(why.contains("--bet") && why.contains("1,3"), qPrintable(why));
        QVERIFY(!clinum::positive("--mass", "0", &v, &why));
        QVERIFY2(why.contains("--mass"), qPrintable(why));
        QVERIFY(!clinum::positive("--mass", "0.1.2", &v, &why));
        QVERIFY(clinum::integer("--station", "6", &n, &why, 1, 6));
        QCOMPARE(n, 6);
        QVERIFY(!clinum::integer("--station", "7", &n, &why, 1, 6));
        QVERIFY(!clinum::integer("--station", "1,5", &n, &why, 1, 6));
        QVERIFY2(why.contains("--station") && why.contains("1,5"), qPrintable(why));
    }
    void echemcheckMass() {   // the same result with a decimal comma; a value that is not a number stops it
        const QString f = QStringLiteral(TEST_DATA "/ccd_data.dta");
        const Run point = run(ECHEMCHECK, {"--gcd", "--mass", "0.5", f});
        const Run comma = run(ECHEMCHECK, {"--gcd", "--mass", "0,5", f});
        QCOMPARE(comma.code, point.code);
        QCOMPARE(comma.out, point.out);
        QVERIFY(!point.out.isEmpty());
        const Run bad = run(ECHEMCHECK, {"--gcd", "--mass", "0.5,1", f});
        QCOMPARE(bad.code, 2);
        QVERIFY2(bad.err.contains("--mass") && bad.err.contains("0.5,1"), qPrintable(bad.err));
        QVERIFY(bad.out.isEmpty());
        const Run rate = run(ECHEMCHECK, {"--scan-rate", "1,2,3", f});
        QCOMPARE(rate.code, 2);
        QVERIFY2(rate.err.contains("--scan-rate"), qPrintable(rate.err));
    }
    void echemcheckList() {   // --concs: commas between numbers, or semicolons with decimal commas
        const QString f = QStringLiteral(TEST_DATA "/cv_data.dta");
        QVERIFY(run(ECHEMCHECK, {"--pulse", "--concs", "0.5,1.5", f}).code != 2);
        QVERIFY(run(ECHEMCHECK, {"--pulse", "--concs", "0,5;1,5", f}).code != 2);
        const Run bad = run(ECHEMCHECK, {"--pulse", "--concs", "0,5;x", f});
        QCOMPARE(bad.code, 2);
        QVERIFY2(bad.err.contains("--concs") && bad.err.contains("\"x\""), qPrintable(bad.err));
    }
    void g1010runStopsBeforeConnecting() {   // nothing is connected, nothing applied, nothing written
        QTemporaryDir dir;
        const QString out = dir.filePath("x.DTA");
        for (const QStringList &a : {QStringList{"ocp", "1,2,3", "0,5", out}, QStringList{"hold", "0,1", "10", "1.0,5", out},
                                     QStringList{"cv", "0", "1", "-1", "0", "0,05", "1,5", out}, QStringList{"eis", "1e5", "0.1", "10", "10", out, "--vdc", "x"}}) {
            const Run r = run(G1010RUN, a);
            QCOMPARE(r.code, 2);
            QVERIFY2(!r.err.contains("connect") && !r.out.contains("connected"), qPrintable(r.err + r.out));
            QVERIFY2(!r.err.trimmed().isEmpty() && !r.err.startsWith("usage"), qPrintable(a.join(' ') + ": " + r.err));
        }
        QVERIFY(!QFile::exists(out));
        // the encoder's limits, checked before connecting, the value named
        const QVector<QPair<QString, QStringList>> limits{
            {"PERDECADE", {"eis", "100000", "1", "101", "10", out}},
            {"FSTART", {"eis", "200000", "1", "10", "10", out}},
            {"FEND", {"eis", "1000", "1e7", "10", "10", out}},
            {"VACMV", {"eis", "100000", "1", "10", "200", out}},
            {"eis:", {"eis", "20", "99000", "1", "10", out}},   // rounded point count: the last point past 100 kHz
            {"INTERVAL", {"hold", "0.1", "3600", "601", out}},
            {"INTERVAL", {"ocp", "3600", "601", out}},
            {"INTERVAL", {"current", "0.001", "3600", "601", out}},
            {"--reverse", {"current", "0.001", "10", "1", out, "--reverse", "5", "--reverse", "6"}},
            {"--reverse", {"current", "0.001", "10", "1", out, "--reverse"}},
            {"--zguess", {"eis", "1000", "1", "10", "10", out, "--zguess", "--vdc", "0"}},
            // --interval above 0, and the sweep step it gives within the encoder's limits
            {"--interval", {"cv", "0", "1", "-1", "0", "0.05", "1", out, "--interval", "0"}},
            {"--interval", {"cv", "0", "1", "-1", "0", "1e200", "1", out, "--interval", "1e200"}},
            {"RATE", {"cv", "0", "1", "-1", "0", "1e200", "1", out}},
            // an option of another subcommand, an unknown one, twice, or without its value: named
            {"--reverse: not an option", {"ocp", "10", "1", out, "--reverse", "5"}},
            {"--interval: not an option", {"hold", "0.1", "10", "1", out, "--interval", "1"}},
            {"--foo: not an option", {"hold", "0.1", "10", "1", out, "--foo"}},
            {"--reverse: given twice", {"current", "0.001", "10", "1", out, "--reverse", "5", "--reverse", "6"}},
            {"--vs-ocp: given twice", {"hold", "0.1", "10", "1", out, "--vs-ocp", "--vs-ocp"}},
            {"--vdc: the value is missing", {"eis", "1000", "1", "10", "10", out, "--vdc", "--zguess", "100"}},
            {"--vdc: the value is empty", {"eis", "1000", "1", "10", "10", out, "--vdc", ""}},
            // negative numbers are values: after an option and as a set value
            {"--zguess", {"eis", "1000", "1", "10", "10", out, "--vdc", "-1", "--zguess", "0"}},
            {"--interval", {"cv", "-1", "1", "-1", "-0,5", "0,05", "1", out, "--interval", "0"}},
            {"values expected", {"ocp", "10", out}}};
        for (const auto &c : limits) {
            const Run r = run(G1010RUN, c.second);
            QVERIFY2(r.code == 2 && r.err.contains(c.first) && !r.out.contains("connected"), qPrintable(c.second.join(' ') + ": " + r.err + r.out));
        }
        QVERIFY(!QFile::exists(out));
    }
    void g1010probeValueMissing() {   // no device is looked for
        for (const QStringList &a : {QStringList{"--listen"}, QStringList{"--listen", "--connect"}, QStringList{"--listen", "1", "--listen", "2"},
                                     QStringList{"--encode"}, QStringList{"--listn", "5"}, QStringList{"--listen", ""},
                                     QStringList{"stray"}}) {
            const Run r = run(G1010PROBE, a);
            QVERIFY2(r.code == 2 && r.err.contains(a[0]) && !r.out.contains("USB"), qPrintable(a.join(' ') + ": " + r.err + r.out));
        }
        // --listen is checked before any mode runs
        const Run r = run(G1010PROBE, {"--eisz", "--listen", "abc"});
        QVERIFY2(r.code == 2 && r.err.contains("--listen") && r.out.isEmpty(), qPrintable(r.err + r.out));
    }
    void echemcheckOptionsFirst() {   // every option checked before a file is read or a folder made
        QTemporaryDir dir;
        const QString sim = dir.filePath("sim"), gcd = QStringLiteral(TEST_DATA "/ccd_data.dta"), ca = QStringLiteral(TEST_DATA "/chronoa_data.dta");
        const QVector<QPair<QString, QStringList>> refused{
            {"--scan-rate", {"--scan-rate", "", "--simulate", "tafel", sim}},
            {"--set-current", {"--set-current", "", "--simulate", "tafel", sim}},
            {"--dv", {"--dv", "", "--simulate", "tafel", sim}},
            {"--scan-rate", {"--scan-rate", "1e-321", gcd}},
            {"--electrons", {"--ca", "--electrons", "1,5", "--conc", "1", ca}},
            {"--electrons", {"--ca", "--electrons", "1e300", "--conc", "1", ca}},
            {"--mass", {"--gcd", "--mass", "-1", gcd}},
            {"--mass", {"--gcd", "--mass", "0,5", "--mass", "0,6", gcd}},
            {"--mass", {"--gcd", gcd, "--mass"}},
            {"--mass", {"--gcd", "--mass", "--summary", gcd}},
            {"--export-curve", {"--export-curve", "xy", gcd}},
            {"--concs", {"--pulse", "--concs", "0.5,1e-321", gcd}},
            // unknown, of another mode, twice, empty lists: named, before the file is read
            {"--mas: not an option", {"--gcd", gcd, "--mas", "0.5"}},
            {"--eps: not an option of echemcheck --gcd", {"--gcd", "--eps", "3", gcd}},
            {"--listen: not an option", {"--listen", gcd}},
            {"--summary: given twice", {"--summary", "--summary", gcd}},
            {"--concs: the value is empty", {"--pulse", "--concs", "", gcd}},
            {"--concs", {"--pulse", "--concs", ",", gcd}},
            {"--concs", {"--pulse", "--concs", "0,5;", gcd}}};
        for (const auto &c : refused) {
            const Run r = run(ECHEMCHECK, c.second);
            QVERIFY2(r.code == 2 && r.out.isEmpty() && r.err.contains(c.first), qPrintable(c.second.join(' ') + ": " + r.err + r.out));
        }
        QVERIFY(!QFileInfo::exists(sim));
        // --cell-constant is still the mode when it comes first, and an option of --conductivity
        QVERIFY(!run(ECHEMCHECK, {"--cell-constant", "--standard", "1,413", "--temp", "25", QStringLiteral(TEST_DATA "/eispot_data.dta")}).err.contains("--cell-constant"));
        QVERIFY(!run(ECHEMCHECK, {"--conductivity", "--cell-constant", "1,2", QStringLiteral(TEST_DATA "/eispot_data.dta")}).err.contains("--cell-constant"));
    }
};

QTEST_GUILESS_MAIN(TestCliNumber)
#include "test_clinumber.moc"
