// The cycler's Excel export (.xlsx): made-up workbooks, whole and damaged.
#include "core/cycling.h"
#include "core/inflate.h"
#include "core/xlsxcycler.h"
#include "core/zipwriter.h"

#include <QTemporaryDir>
#include <functional>
#include <QtTest>

using namespace echem;

class TestXlsxCycler : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    using Rows = QVector<QStringList>;
    static QByteArray sheetXml(const Rows &rows) {
        QString s = QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?><worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>");
        for (int r = 0; r < rows.size(); ++r) {
            s += QStringLiteral("<row r=\"%1\">").arg(r + 1);
            for (int c = 0; c < rows[r].size(); ++c) {
                const QString ref = (c < 26 ? QString(QChar('A' + c)) : QStringLiteral("A") + QChar('A' + c - 26)) + QString::number(r + 1);
                bool ok = false;
                rows[r][c].toDouble(&ok);
                if (rows[r][c].isEmpty()) continue;
                if (rows[r][c].startsWith("days:") || rows[r][c].startsWith("shared:")) {   // a number shown as h:mm:ss; a shared string
                    s += QStringLiteral("<c r=\"%1\" %2><v>%3</v></c>").arg(ref, rows[r][c][0] == 'd' ? "s=\"1\"" : "t=\"s\"", rows[r][c].section(':', 1));
                    continue;
                }
                s += ok ? QStringLiteral("<c r=\"%1\"><v>%2</v></c>").arg(ref, rows[r][c])
                        : QStringLiteral("<c r=\"%1\" t=\"inlineStr\"><is><t>%2</t></is></c>").arg(ref, rows[r][c].toHtmlEscaped());
            }
            s += QStringLiteral("</row>");
        }
        return (s + QStringLiteral("</sheetData></worksheet>")).toUtf8();
    }
    QString book(const QString &name, const QVector<QPair<QString, Rows>> &sheets, qsizetype cutLast = 0) {
        const QString path = dir_.filePath(name);
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return {};
        ZipWriter z(&f);
        QString wb = QStringLiteral("<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"><sheets>"),
                rel = QStringLiteral("<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">");
        for (int k = 0; k < sheets.size(); ++k) {
            wb += QStringLiteral("<sheet name=\"%1\" sheetId=\"%2\" r:id=\"rId%2\"/>").arg(sheets[k].first).arg(k + 1);
            rel += QStringLiteral("<Relationship Id=\"rId%1\" Type=\"worksheet\" Target=\"worksheets/sheet%1.xml\"/>").arg(k + 1);
        }
        z.add("xl/workbook.xml", (wb + "</sheets></workbook>").toUtf8());
        z.add("xl/sharedStrings.xml", "<sst><si><t>CC Chg</t></si><si><t>CC DChg</t></si></sst>");
        z.add("xl/styles.xml", "<styleSheet><cellStyleXfs><xf numFmtId=\"9\"/></cellStyleXfs><cellXfs><xf numFmtId=\"0\"/><xf numFmtId=\"21\"/></cellXfs></styleSheet>");
        z.add("xl/_rels/workbook.xml.rels", (rel + "</Relationships>").toUtf8());
        for (int k = 0; k < sheets.size(); ++k) {
            QByteArray x = sheetXml(sheets[k].second);
            if (k + 1 == sheets.size() && cutLast) x.chop(cutLast);
            z.add(QStringLiteral("xl/worksheets/sheet%1.xml").arg(k + 1), x);
        }
        z.finish();
        return path;
    }
    static QString clock(int s) { return QStringLiteral("%1:%2:%3").arg(s / 3600, 2, 10, QChar('0')).arg(s / 60 % 60, 2, 10, QChar('0')).arg(s % 60, 2, 10, QChar('0')); }
    // cycles of one hour charge and one hour discharge at 1 mA; the discharge gives 95 % in each
    static Rows records(int cycles, bool milli = false, int firstCycle = 1, int points = 60) {
        const QString a = milli ? "mA" : "A";
        Rows r{{"DataPoint", "Cycle Index", "Step Index", "Step Type", "Time", "Total Time", QString("Current(%1)").arg(a), "Voltage(V)", QString("Capacity(%1h)").arg(a), "Energy(Wh)", "Date"}};
        const double f = milli ? 1e3 : 1;
        int n = (firstCycle - 1) * 2 * (points + 1);
        const QDateTime start(QDate(2020, 1, 1), QTime(8, 0));
        for (int c = firstCycle; c < firstCycle + cycles; ++c)
            for (int half = 0; half < 2; ++half)
                for (int k = 0; k <= points; ++k) {
                    const int t = (half ? 3420 : 3600) * k / points, total = (c - 1) * 7020 + half * 3600 + t;
                    const double q = 1e-3 * t / 3600;
                    r << QStringList{QString::number(++n), QString::number(c), QString::number(2 * (c - firstCycle) + half + 1), half ? "CC DChg" : "CC Chg", clock(t), clock(total),
                                     QString::number((half ? -1e-3 : 1e-3) * f), QString::number(half ? 3.6 - 1e-4 * k : 3.4 + 1e-4 * k, 'f', 4),
                                     QString::number(q * f, 'g', 10), QString::number(q * 3.5, 'g', 10), start.addSecs(total).toString("yyyy-MM-dd HH:mm:ss")};
                }
        return r;
    }
    static Rows unit(const QString &mass = QStringLiteral("10.00mg")) { return {{"made"}, {"device", "1", "2", "3"}, {"Start time", "2020-01-01 08:00:00"}, {"Active material", mass}}; }
    static void check(const CyclerData &d, int cycles) {
        CyclingInput in;
        in.data = d;
        CyclingDetail det;
        cycling(in, &det);
        QCOMPARE(det.rows.size(), cycles);
        for (const auto &c : det.rows) {
            QVERIFY(std::abs(c.qCharge - 1e-3) < 2e-6);
            QVERIFY(std::abs(c.qDischarge - 0.95e-3) < 2e-6);
        }
        QVERIFY(std::abs(det.rows[0].ce - 0.95) < 2e-3);
    }

private slots:
    void whole() {
        CyclerData d;
        QString e;
        QVERIFY2(readCyclerXlsx(book("good.xlsx", {{"unit", unit()}, {"record", records(4)}}), &d, &e), qPrintable(e));
        QCOMPARE(d.size(), 4 * 122);
        QVERIFY(std::abs(d.activeMassG - 0.01) < 1e-9);
        QCOMPARE(d.started.toString("yyyy-MM-dd HH:mm"), QString("2020-01-01 08:00"));
        check(d, 4);
    }
    void unitsMassAndTwoSheets() {
        CyclerData d;
        QString e;
        QVERIFY2(readCyclerXlsx(book("milli.xlsx", {{"unit", unit("-")}, {"record", records(3, true)}}), &d, &e), qPrintable(e));
        QCOMPARE(d.activeMassG, 0.0);
        check(d, 3);
        QVERIFY2(readCyclerXlsx(book("two.xlsx", {{"record", records(2)}, {"record_1", records(2, false, 3)}}), &d, &e), qPrintable(e));
        check(d, 4);
    }
    void storedAndLarge() {   // more than one block of the stream; stored without compression, too
        const Rows r = records(20, false, 1, 900);
        for (bool deflate : {true, false}) {
            ZipWriter::deflate = deflate;
            const QString p = book("large.xlsx", {{"unit", unit()}, {"record", r}});
            ZipWriter::deflate = true;
            if (!deflate) QVERIFY(QFileInfo(p).size() > 8 * 1024 * 1024);
            CyclerData d;
            QString e;
            QVERIFY2(readCyclerXlsx(p, &d, &e), qPrintable(e));
            QCOMPARE(d.size(), 20 * 2 * 901);
            check(d, 20);
        }
    }
    void clocksAndShortSteps() {
        CyclerData d;
        QString e;
        Rows u = unit();
        u[2][1] = "2020-01-01 09:00:01";   // an hour beside the records
        Rows r = records(40);
        r[0] << "Spec. Cap.(mAh/g)";
        for (int k = 1; k < r.size(); ++k) r[k] << QString::number(r[k][8].toDouble() * 1e3, 'f', 2);   // 1 mAh/g in a step
        u[3][1] = "1000mg";
        QVERIFY2(readCyclerXlsx(book("clocks.xlsx", {{"unit", u}, {"record", r}}), &d, &e), qPrintable(e));
        QCOMPARE(d.started.toString("HH:mm"), QString("08:00"));
        QVERIFY(d.assumptions.join(' ').contains("1 h apart"));
        QVERIFY(d.assumptions.join(' ').contains("80 short steps"));
    }
    // ---- what cannot be read for certain is refused, and nothing is changed without a word
    void columns_data() {
        QTest::addColumn<Rows>("rows");
        QTest::addColumn<QString>("says");   // the error; empty: read right
        QTest::addColumn<QString>("note");
        auto with = [](const char *name, const char *says, const char *note, const std::function<void(Rows &)> &change) {
            Rows r = records(2);
            change(r);
            QTest::newRow(name) << r << says << note;
        };
        const QStringList spans{"s", "min", "h", "ms"};
        auto secs = [](const QString &t) { return t.section(':', 0, 0).toInt() * 3600 + t.section(':', 1, 1).toInt() * 60 + t.section(':', 2, 2).toInt(); };
        auto time = [&](Rows &r, int c, const QString &unit) {   // the clock column as a number
            const double f = unit == "min" ? 60 : unit == "h" ? 3600 : unit == "ms" ? 1e-3 : unit.startsWith("days") ? 86400 : 1;
            for (int k = 1; k < r.size(); ++k) r[k][c] = (unit.startsWith("days") ? "days:" : "") + QString::number(secs(r[k][c]) / f, 'g', 12);
            if (!unit.isEmpty() && !unit.startsWith("days")) r[0][c] += "(" + unit + ")";
        };
        auto drop = [](Rows &r, int c) { for (QStringList &x : r) x[c].clear(); };
        for (const QString &u : spans)
            with(qPrintable("time in " + u), "", "", [&](Rows &r) { time(r, 4, u), time(r, 5, u); });
        with("Excel times", "", "", [&](Rows &r) { time(r, 4, "days"), time(r, 5, "days"); });
        with("time without a unit", "Time", "", [&](Rows &r) { time(r, 4, ""), time(r, 5, ""); });
        with("time without a unit beside a clock", "", "Time", [&](Rows &r) { time(r, 4, ""); });
        with("total time without a unit beside a clock", "", "Total Time", [&](Rows &r) { time(r, 5, ""); for (int k = 1; k < r.size(); ++k) r[k][5] = QString::number(r[k][5].toDouble() / 60, 'g', 12); });
        with("times that do not fit together", "Total Time", "", [&](Rows &r) { time(r, 5, ""); for (int k = 1; k < r.size(); ++k) r[k][5] = QString::number(r[k][5].toDouble() / 7, 'g', 12); });
        with("no total time", "", "total time", [&](Rows &r) { drop(r, 5); });
        with("total time starts again in each step", "", "Total time", [](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][5] = r[k][4]; });
        with("total time goes back", "row 41", "", [](Rows &r) { r[40][5] = "00:01:00"; });
        with("capacity in mAh/g", "capacity", "", [](Rows &r) { r[0][8] = "Capacity(mAh/g)"; });
        with("capacity in Wh", "Capacity(Wh)", "", [](Rows &r) { r[0][8] = "Capacity(Wh)"; });
        with("current without a unit", "Current", "", [](Rows &r) { r[0][6] = "Current"; });
        with("current with the other sign", "", "Sign", [](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][6] = QString::number(-r[k][6].toDouble()); });
        with("current without a sign", "", "", [](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][6] = "0.001"; });
        with("current negative throughout", "", "Sign", [](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][6] = "-0.001"; });
        with("shared strings", "", "", [](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][3] = r[k][3] == "CC Chg" ? "shared:0" : "shared:1"; });
        with("shared string, empty", "row 71", "", [](Rows &r) { r[70][3] = "shared:"; });
        with("shared string, damaged", "damaged", "", [](Rows &r) { r[70][3] = "shared:abc"; });
        with("shared string, out of range", "damaged", "", [](Rows &r) { r[70][3] = "shared:999999"; });
        with("decimal commas", "", "Decimal comma", [](Rows &r) { for (int k = 1; k < r.size(); ++k) for (int c : {6, 7, 8, 9}) r[k][c].replace('.', ','); });
        with("decimal commas, volts with three digits", "", "Decimal comma", [](Rows &r) {
            for (int k = 1; k < r.size(); ++k) {
                r[k][7] = QString::number(r[k][7].toDouble(), 'f', 3);
                for (int c : {6, 7, 8, 9}) r[k][c].replace('.', ',');
            }
        });
        with("volts with a comma among decimal points", "Voltage", "", [](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][7] = QString::number(r[k][7].toDouble(), 'f', 3).replace('.', ','); });
        with("total time as dates", "Total Time", "", [&](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][5] = QString::number(43831 + secs(r[k][5]) / 86400.0, 'g', 15); });
        with("total time in days", "", "days", [&](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][5] = QString::number(secs(r[k][5]) / 86400.0, 'g', 15); });
        with("one decimal comma", "row 11", "", [](Rows &r) { r[10][7].replace('.', ','); });
        with("thousands or decimals", "Capacity", "", [](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][8] = "1,250"; });
        with("voltage that is text", "row 11", "", [](Rows &r) { r[10][7] = "3.4x"; });
        with("no capacity in one row", "", "1 incomplete rows", [](Rows &r) { r[10][8].clear(); });
        with("no capacity at all", "capacity", "", [&](Rows &r) { drop(r, 8); });
        with("dates of another form", "", "dates", [](Rows &r) { for (int k = 1; k < r.size(); ++k) r[k][10] = "31.1.2020 8:00"; });
    }
    void columns() {
        QFETCH(Rows, rows);
        QFETCH(QString, says);
        QFETCH(QString, note);
        CyclerData d;
        QString e;
        const bool ok = readCyclerXlsx(book("col.xlsx", {{"record", rows}}), &d, &e);
        if (!says.isEmpty()) {
            QVERIFY(!ok);
            QVERIFY2(e.contains(says), qPrintable(e));
            return;
        }
        QVERIFY2(ok, qPrintable(e));
        QVERIFY(d.size() >= 243);
        QVERIFY2(std::abs(d.t.last() - 14040) <= 0.1, qPrintable(QString::number(d.t.last())));
        QVERIFY(std::abs(d.stepT.last() - 3420) < 1e-3);
        QVERIFY(std::abs(d.i.first() - 1e-3) < 1e-9 && std::abs(d.i.last() + 1e-3) < 1e-9);
        QVERIFY(std::is_sorted(d.t.cbegin(), d.t.cend()));
        QCOMPARE(d.stepCount.last(), 4);
        QVERIFY2(d.assumptions.join(' ').contains(note), qPrintable(d.assumptions.join('\n')));
        check(d, 2);
    }
    void furtherSheetWithoutHeadings() {
        CyclerData d;
        QString e;
        Rows more = records(2, false, 3);
        more.removeFirst();
        QVERIFY(!readCyclerXlsx(book("more.xlsx", {{"record", records(2)}, {"record_1", more}}), &d, &e));
        QVERIFY2(e.contains("record_1"), qPrintable(e));
        QVERIFY2(readCyclerXlsx(book("others.xlsx", {{"record", records(2)}, {"recordAux", more}}), &d, &e), qPrintable(e));
    }
    void totalTimeStartsAgainOnAFurtherSheet_data() {
        QTest::addColumn<bool>("bare");
        QTest::newRow("clock") << false;
        QTest::newRow("numbers without a unit") << true;
    }
    void totalTimeStartsAgainOnAFurtherSheet() {   // in the middle of a step
        QFETCH(bool, bare);
        const Rows all = records(2);
        const auto secs = [](const QString &t) { return t.section(':', 0, 0).toInt() * 3600 + t.section(':', 1, 1).toInt() * 60 + t.section(':', 2, 2).toInt(); };
        Rows a = all.mid(0, 151), b = Rows{all[0]} + all.mid(151);
        const int zero = secs(b[1][5]);
        for (int k = 1; k < b.size(); ++k) b[k][5] = clock(secs(b[k][5]) - zero);
        if (bare)
            for (Rows *r : {&a, &b})
                for (int k = 1; k < r->size(); ++k) (*r)[k][5] = QString::number(secs((*r)[k][5]));
        CyclerData d;
        QString e;
        QVERIFY2(readCyclerXlsx(book("again.xlsx", {{"record", a}, {"record_1", b}}), &d, &e), qPrintable(e));
        QCOMPARE(d.size(), 244);
        QCOMPARE(d.stepCount.last(), 4);
        for (int k = 0; k < d.size(); ++k) QVERIFY2(std::abs(d.t[k] - secs(all[k + 1][5])) < 0.1, qPrintable(QString::number(k)));
        QVERIFY2(d.assumptions.join(' ').contains("restarts"), qPrintable(d.assumptions.join('\n')));
        check(d, 2);
    }
    void limitGrowsWithTheFile() {   // ten full sheets are some 6 GB from a file of 400 MB; a small file has its 4 GB
        const qint64 mb = 1 << 20;
        QCOMPARE(ZipReader::streamTotal(mb), 4096 * mb);
        QVERIFY(ZipReader::streamTotal(400 * mb) >= 8192 * mb);
        QVERIFY(ZipReader::streamTotal(400 * mb) <= 100 * 400 * mb);
    }
    void moreThanAnyWorkbook() {   // a small file that says it holds 3.9 GB: refused before it is unpacked
        QFile f(book("bomb.xlsx", {{"record", records(1)}}));
        QVERIFY(f.open(QIODevice::ReadWrite));
        QByteArray all = f.readAll();
        const qsizetype dir = all.lastIndexOf("xl/worksheets/sheet1.xml") - 46;
        QVERIFY(all.mid(dir, 4) == QByteArray("PK\x01\x02", 4));
        all.replace(dir + 24, 4, QByteArray("\x00\x00\x00\xE8", 4));
        f.seek(0);
        f.write(all);
        f.close();
        CyclerData d;
        QString e;
        QVERIFY(!readCyclerXlsx(f.fileName(), &d, &e));
        QVERIFY2(e.contains("limit"), qPrintable(e));
    }
    void somethingElse() {
        CyclerData d;
        QString e;
        QVERIFY(!readCyclerXlsx(book("other.xlsx", {{"Sheet1", {{"Name", "Price"}, {"a", "1"}}}}), &d, &e));
        QVERIFY2(e.contains("no record sheet"), qPrintable(e));
        QFile f(dir_.filePath("text.xlsx"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("no workbook at all");
        f.close();
        QVERIFY(!readCyclerXlsx(f.fileName(), &d, &e));
        QVERIFY(e.contains("cannot be opened"));
        QVERIFY(!readCyclerXlsx(dir_.filePath("absent.xlsx"), &d, &e));
        Rows odd = records(1);
        odd[0][6] = "Current(furlong)";
        QVERIFY(!readCyclerXlsx(book("unit.xlsx", {{"record", odd}}), &d, &e));
        QVERIFY(e.contains("unit"));
    }
    void damaged() {
        CyclerData d;
        QString e;
        // the file cut off
        QFile f(book("cut.xlsx", {{"unit", unit()}, {"record", records(3)}}));
        QVERIFY(f.open(QIODevice::ReadWrite));
        const QByteArray all = f.readAll();
        QVERIFY(f.resize(all.size() / 2));
        f.close();
        QVERIFY(!readCyclerXlsx(f.fileName(), &d, &e));
        QVERIFY(!e.isEmpty());
        // bytes changed in the middle of the records
        QByteArray bad = all;
        for (int k = 0; k < 60; ++k) bad[bad.size() / 2 + k] = char(0x5a);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(bad);
        f.close();
        QVERIFY(!readCyclerXlsx(f.fileName(), &d, &e));
        QVERIFY(!e.isEmpty());
        // the sheet's text ends in the middle: refused, or the rows before it
        e.clear();
        if (readCyclerXlsx(book("sheet.xlsx", {{"record", records(3)}}, 5000), &d, &e)) QVERIFY(d.size() > 300 && d.size() < 366);
        else QVERIFY(!e.isEmpty());
        // empty cells in a row
        Rows r = records(3);
        r[70][7].clear();
        QVERIFY2(readCyclerXlsx(book("gap.xlsx", {{"record", r}}), &d, &e), qPrintable(e));
        QCOMPARE(d.size(), 365);
        QVERIFY(d.assumptions.join(' ').contains("1 incomplete rows"));
    }
};

QTEST_GUILESS_MAIN(TestXlsxCycler)
#include "test_xlsxcycler.moc"
