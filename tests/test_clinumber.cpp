// Numbers on the command line (echemcheck, g1010run): a point or one comma as the decimal sign; anything else
// stops the command with a message naming the option. Synthetic values; the public sample file of tests/data.
#include "core/clinumber.h"

#include <QProcess>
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
    }
};

QTEST_GUILESS_MAIN(TestCliNumber)
#include "test_clinumber.moc"
