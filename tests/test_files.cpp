// Reading and writing files: encodings, line ends, cut-off files, several tables, own files read back (round trip).
// Synthetic data only.
#include "core/acquire.h"
#include "core/export.h"
#include "core/corrosion.h"
#include "core/measure.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

using namespace echem;

static QByteArray utf16(const QString &t, bool bigEndian, bool bom) {
    QByteArray raw;
    if (bom) raw = bigEndian ? QByteArray("\xfe\xff") : QByteArray("\xff\xfe");
    for (QChar c : t) {
        const char lo = char(c.unicode() & 0xFF), hi = char(c.unicode() >> 8);
        if (bigEndian) raw.append(hi).append(lo);
        else raw.append(lo).append(hi);
    }
    return raw;
}

static bool close(double a, double b, double rel = 1e-6) { return std::abs(a - b) <= rel * std::max(std::abs(a), std::abs(b)); }

static const char *kDta =
    "EXPLAIN\r\nTAG\tCHRONOA\r\nTITLE\tLABEL\tsynthetic 25 \xc2\xb5m\tTest &Identifier\r\n"
    "CURVE\tTABLE\r\n\tPt\tT\tVf\tIm\tVu\tSig\tAch\tIERange\tOver\r\n\t#\ts\tV vs. Ref.\tA\tV\tV\tV\t#\tbits\r\n"
    "\t0\t0.5\t0.5\t-1.23456E-004\t0\t0.5\t0\t7\t...........\r\n"
    "\t1\t1.0\t0.5\t-1.13456E-004\t0\t0.5\t0\t7\t...........\r\n"
    "\t2\t1.5\t0.5\t-1.03456E-004\t0\t0.5\t0\t7\t...........\r\n";

class TestFiles : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    QString write(const QString &name, const QByteArray &content) {
        const QString p = dir_.filePath(name);
        QFile f(p);
        f.open(QIODevice::WriteOnly);
        f.write(content);
        return p;
    }
private slots:
    // ------------------------------------------------------------ encodings and line ends
    void dtaUtf16WithoutBom() {
        for (bool be : {false, true}) {
            const QString p = write(be ? "be.DTA" : "le.DTA", utf16(QString::fromUtf8(kDta), be, false));
            const Curve c = loadCurve(p);
            QCOMPARE(c.t.size(), 3);
            QCOMPARE(c.i[0], -1.23456e-4);
            QCOMPARE(c.meta.title, QStringLiteral("synthetic 25 µm"));
        }
    }
    void dtaUtf16BigEndianBom() {
        const Curve c = loadCurve(write("bebom.DTA", utf16(QString::fromUtf8(kDta), true, true)));
        QCOMPARE(c.t.size(), 3);
        QCOMPARE(c.meta.title, QStringLiteral("synthetic 25 µm"));
    }
    void dtaRenamedUtf16WithoutBomFound() {
        QVERIFY(isDta(write("renamed 1 mV", utf16(QString::fromUtf8(kDta), false, false))));
    }
    void csvUtf16WithoutBom() {
        const Curve c = loadCurve(write("u16.csv", utf16("Time (s),E (V),I (mA)\r\n0,0.1,1.5\r\n1,0.2,1.6\r\n", false, false)));
        QCOMPARE(c.t.size(), 2);
        QCOMPARE(c.i[1], 1.6e-3);
    }
    void lineEndsAndBlankLines() {   // CR only, LF, CRLF and trailing blank lines give the same data
        const QString crlf = QString::fromUtf8(kDta);
        for (const QString &t : {QString(crlf).replace("\r\n", "\r"), QString(crlf).replace("\r\n", "\n"), crlf + "\r\n\r\n\r\n"}) {
            const Curve c = loadCurve(write("le.DTA", t.toUtf8()));
            QCOMPARE(c.t, (QVector<double>{0.5, 1.0, 1.5}));
        }
        const Curve c = loadCurve(write("cr.csv", "Time (s);E (V);I (\xb5""A)\r0;0,1;1,5\r1;0,2;1,6\r\r"));   // Windows-1252
        QCOMPARE(c.i, (QVector<double>{1.5e-6, 1.6e-6}));
    }
    // ------------------------------------------------------------ cut-off files
    void dtaCutInTheLastLine() {
        // the file ends in the middle of a line: "-1.03456E-004" cut to "-1.0"
        QByteArray raw(kDta);
        raw.chop(int(strlen("3456E-004\t0\t0.5\t0\t7\t...........\r\n")));
        const Curve c = loadCurve(write("cut.DTA", raw));
        QCOMPARE(c.t.size(), 2);
        QVERIFY(c.meta.assumptions.join(' ').contains(QStringLiteral("cut short")));
        QVERIFY(read(write("cut.DTA", raw)).cutShort);
        // a complete file, also without a final line break, reads as before
        QByteArray whole(kDta);
        whole.chop(2);
        const Curve w = loadCurve(write("whole.DTA", whole));
        QCOMPARE(w.t.size(), 3);
        QVERIFY(w.meta.assumptions.isEmpty());
    }
    void csvCutInTheLastLine() {
        const Curve c = loadCurve(write("cut.csv", "Time (s),E (V),I (mA),Q (C)\n0,0.1,1.5,0\n1,0.2,1.6,0.1\n2,0.3,1.7"));
        QCOMPARE(c.t.size(), 2);
        QVERIFY(c.meta.assumptions.join(' ').contains(QStringLiteral("cut short")));
        const Curve w = loadCurve(write("whole.csv", "Time (s),E (V),I (mA),Q (C)\n0,0.1,1.5,0\n1,0.2,1.6,0.1\n2,0.3,1.7,0.2"));
        QCOMPARE(w.t.size(), 3);
        QVERIFY(w.meta.assumptions.isEmpty());
    }
    void xyExportCutInTheLastLine() {   // the text export of Gamry's analysis program, cut inside the last number
        QString t = QStringLiteral("XY\r\n\tCURVE (made.dta)\r\n");
        for (int k = 0; k < 50; ++k)
            t += QStringLiteral("%1\t%2\r\n").arg(QString::number(0.1 * k, 'e', 3), QString::number(-1.5e-4 - 1e-6 * k, 'e', 3));
        t.chop(6);   // "-1.990e-04\r\n" -> "-1.990"
        const Curve c = loadCurve(write("cut_xy.txt", t.toUtf8()));
        QCOMPARE(c.t.size(), 49);
        QVERIFY(c.i.last() < 0 && c.i.last() > -1e-3);
        QVERIFY(c.meta.assumptions.join(' ').contains(QStringLiteral("cut short")));
    }
    // ------------------------------------------------------------ several tables, missing cells
    void csvSecondTableWithOtherColumns() {
        // a second table with the columns in another order: its rows were read with the first table's names
        const Curve c = loadCurve(write("two.csv", "Time (s),E (V),I (A)\n0,0.1,0.001\n1,0.2,0.002\n\n"
                                                   "Time (s),I (A),E (V)\n2,0.003,0.3\n3,0.004,0.4\n"));
        QCOMPARE(c.t.size(), 2);
        QCOMPARE(c.v, (QVector<double>{0.1, 0.2}));
        QVERIFY(c.meta.assumptions.join(' ').contains(QStringLiteral("first table")));
        // the same header again (files put one after the other): one table, as before
        const Curve s = loadCurve(write("same.csv", "Time (s),E (V),I (A)\n0,0.1,0.001\n\nTime (s),E (V),I (A)\n1,0.2,0.002\n"));
        QCOMPARE(s.t.size(), 2);
        QVERIFY(s.meta.assumptions.isEmpty());
    }
    void csvCycleCellMissing() {
        const Curve c = loadCurve(write("cyc.csv", "Time (s),E (V),I (A),Cycle\n0,0.1,0.001,1\n1,0.2,0.002\n2,0.3,0.003,\n3,0.4,0.004,2\n"));
        QCOMPARE(c.t.size(), 4);
        QCOMPARE(c.cycle, (QVector<int>{1, 1, 1, 2}));
        QVERIFY(c.meta.assumptions.join(' ').contains(QStringLiteral("cycle")));
    }
    void csvPotentialColumnNotFound() {
        const Curve c = loadCurve(write("nov.csv", "Time (s),Ewe vs ref (V),I (A)\n0,0.1,0.001\n1,0.2,0.002\n"));
        QVERIFY(c.meta.assumptions.join(' ').contains(QStringLiteral("potential")));
    }
    // ------------------------------------------------------------ open-circuit records (time and potential only)
    void timePotentialUnits() {
        const Curve ms = loadPolarisation(write("ocp_ms.csv", "Time (ms),E (V)\n0,0.5\n500,0.51\n1000,0.52\n"));
        QCOMPARE(ms.t, (QVector<double>{0, 0.5, 1.0}));
        const Curve temp = loadPolarisation(write("ocp_temp.csv", "Temperature (C),Time (s),E (V)\n25,0,0.5\n25,10,0.51\n"));
        QCOMPARE(temp.t, (QVector<double>{0, 10}));
        const Curve tab = loadPolarisation(write("ocp_tab.txt", "Time (s)\tE (V)\n0\t0,512\n10\t0,514\n"));
        QCOMPARE(tab.v, (QVector<double>{0.512, 0.514}));
        QVERIFY_THROWS_EXCEPTION(LoadError, loadPolarisation(write("ocp_days.csv", "Time (fortnights),E (V)\n0,0.5\n1,0.51\n")));
        const Curve h = loadPolarisation(write("ocp_h.csv", "Time (h),E (mV)\n0,500\n1,510\n"));   // as before
        QCOMPARE(h.t, (QVector<double>{0, 3600}));
        QCOMPARE(h.v, (QVector<double>{0.5, 0.51}));
    }
    void codexCases() {   // review 01-02
        const Curve two = loadPolarisation(write("ocp_two.csv", "Time (s),E (V)\n0,0.5\nE (V),Time (s)\n0.6,10\n"));
        QCOMPARE(two.t.size(), 1);
        QVERIFY(two.meta.assumptions.join(' ').contains(QStringLiteral("first table")));
        const Curve q = loadPolarisation(write("ocp_q.csv", "\"Elapsed Time (min)\",E (V)\n0,0.5\n2,0.6\n"));
        QCOMPARE(q.t, (QVector<double>{0, 120}));
        QVERIFY_THROWS_EXCEPTION(LoadError, loadPolarisation(write("ocp_t.csv", "Temperature (C),E (V)\n25,0.5\n26,0.6\n")));
        const Curve r = loadPolarisation(write("ocp_r.csv", "Time (s),Reading (mV)\n0,500\n1,510\n"));
        QCOMPARE(r.v, (QVector<double>{0.5, 0.51}));
        QVERIFY(r.meta.assumptions.join(' ').contains(QStringLiteral("potential")));
        const Curve u = loadCurve(write("units.csv", "Time (s),I (A)\n0,1\nTime (s),I (A)\ns,A\n1,2\n"));   // names again, then a units row
        QCOMPARE(u.t.size(), 2);
        const Curve e = loadCurve(write("exp.csv", "Time (s),I (A)\n0,0.001\n1,-1.23E-"));   // cut in the exponent
        QCOMPARE(e.t.size(), 1);
        QVERIFY(e.meta.assumptions.join(' ').contains(QStringLiteral("cut short")));
        // agy 01-02
        const Curve m = loadCurve(write("merge.csv", "t (s),E (V),I (A)\n0,0.1,0.001\nt (s),E (V),I (A)\n1,0.2,0.002\nFreq (Hz),Z' (Ohm),Z'' (Ohm)\n1000,10,-5\n"));
        QCOMPARE(m.t.size(), 2);
        QVERIFY_THROWS_EXCEPTION(LoadError, loadPolarisation(write("ocp_et.csv", "E (V),Temp (C)\n0.12,25.0\n0.15,25.1\n")));
        const Curve tc = loadPolarisation(write("ocp_tc.csv", "T (C),Time (s),E (V)\n25,0,0.1\n25,10,0.2\n"));
        QCOMPARE(tc.t, (QVector<double>{0, 10}));
        const Curve el = loadPolarisation(write("ocp_el.csv", "Time (elapsed),E (V)\n1,0.1\n2,0.2\n"));
        QCOMPARE(el.t, (QVector<double>{1, 2}));
        const Curve mn = loadPolarisation(write("ocp_mn.csv", "Time (min.),E (V)\n1,0.1\n2,0.2\n"));
        QCOMPARE(mn.t, (QVector<double>{60, 120}));
        const Curve na = loadPolarisation(write("ocp_na.csv", "Time (s),E (V)\n0,0.1\n1,N/A\n2,0.2\n"));
        QCOMPARE(na.t, (QVector<double>{0, 2}));
        const Curve ce = loadPolarisation(write("ocp_cut.csv", "Time (s),E (V)\n0,0.1\n1,-1.23E-"));
        QVERIFY(ce.meta.assumptions.join(' ').contains(QStringLiteral("cut short")));
    }
    // ------------------------------------------------------------ own files read back
    void ownCvRoundTrip() {
        Step s;
        s.kind = Technique::Sweep;
        s.vInit = 0, s.v1 = 0.8, s.v2 = -0.2, s.vFinal = 0, s.rate = 0.05, s.cycles = 2, s.areaCm2 = 0.0707;
        s.started = QDateTime(QDate(2027, 1, 2), QTime(10, 5, 7));
        QVector<Point> pts;
        for (int k = 0; k < 40; ++k) {
            Point p;
            p.t = 0.123456789 * k + 1e-3;
            p.v = -0.2 + 0.0123456789 * k;
            p.i = 1.23456789e-5 * std::sin(k * 0.3);
            p.cycle = k < 20 ? 1 : 2;
            p.range = 6;
            p.overload = k == 7;
            pts << p;
        }
        const QString p = dir_.filePath("own_cv.DTA");
        QString err;
        QVERIFY2(writeDta(p, s, pts, QStringLiteral("cell · 25 µm, \"A\"; 1,5 mm"), 0.312, QStringLiteral("line one\nline två"), "Simulator", &err, true),
                 qPrintable(err));
        const Curve c = loadCurve(p);
        QCOMPARE(c.t.size(), pts.size());
        for (int k = 0; k < pts.size(); ++k) {
            QVERIFY(close(c.t[k], pts[k].t));
            QVERIFY(close(c.v[k], pts[k].v) || std::abs(c.v[k] - pts[k].v) < 1e-12);
            QVERIFY(close(c.i[k], pts[k].i) || std::abs(c.i[k]) < 1e-18);
            QCOMPARE(c.cycle[k], pts[k].cycle);
            QCOMPARE(c.range[k], 6);
            QCOMPARE(c.overloadedAt(k), k == 7);
        }
        QCOMPARE(c.meta.title, QStringLiteral("cell · 25 µm, \"A\"; 1,5 mm"));
        QCOMPARE(c.meta.date, QStringLiteral("2027-01-02"));
        QCOMPARE(c.meta.time, QStringLiteral("10:05:07"));
        QVERIFY(c.meta.aborted);
        QCOMPARE(c.scanRate, 0.05);
        QVERIFY(close(c.meta.areaCm2, 0.0707));
        QVERIFY(close(c.meta.setting("EOC"), 0.312));
        QCOMPARE(read(p).notes, QStringLiteral("LibreEchem\nline one\nline två"));
        QVERIFY(c.meta.assumptions.isEmpty());
    }
    void ownEisRoundTrip() {
        Step s;
        s.kind = Technique::Eis;
        s.fStart = 1e5, s.fEnd = 0.1, s.vacMv = 10;
        QVector<Point> pts;
        for (int k = 0; k < 31; ++k) {
            Point p;
            p.f = 1e5 * std::pow(10.0, -k / 5.0);
            p.z = {12.3456789 + 100 / (1 + k), -55.5555555 / (1 + 0.1 * k)};
            p.t = k * 1.5;
            p.i = 1e-9 * k, p.v = 0.01, p.range = 5;
            pts << p;
        }
        const QString p = dir_.filePath("own_eis.DTA");
        QString err;
        QVERIFY2(writeDta(p, s, pts, QStringLiteral("eis"), kNaN, QString(), "Simulator", &err), qPrintable(err));
        const EisData e = loadImpedance(p);
        QCOMPARE(e.s.freq.size(), pts.size());
        for (int k = 0; k < pts.size(); ++k) {
            QVERIFY(close(e.s.freq[k], pts[k].f));
            QVERIFY(close(e.s.z[k].real(), pts[k].z.real()));
            QVERIFY(close(e.s.z[k].imag(), pts[k].z.imag()));
        }
        QVERIFY(close(e.vacRms, 0.01));
    }
    void converterCsvReadsBack() {   // DTA Converter's CSV (both styles) opens with the same values
        const QString src = write("conv.DTA", QByteArray(kDta));
        for (CsvStyle st : {CsvStyle::Standard, CsvStyle::ExcelComma}) {
            QTemporaryDir out;
            const QStringList w = writeCsv(read(src), out.path(), "conv", st);
            const Curve c = loadCurve(w.first());
            QCOMPARE(c.t, (QVector<double>{0.5, 1.0, 1.5}));
            QCOMPARE(c.i, (QVector<double>{-1.23456e-4, -1.13456e-4, -1.03456e-4}));
            QCOMPARE(c.v, (QVector<double>{0.5, 0.5, 0.5}));
        }
    }
};

QTEST_GUILESS_MAIN(TestFiles)
#include "test_files.moc"
