// Reading Gamry .DTA files and writing Excel/CSV. Public samples in tests/data (see its README); the lab's own files
// when LIBREECHEM_DTA_DIR points at them (private, never in the repository).
#include "core/convert.h"
#include "core/zipwriter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

using namespace echem;

static QString data(const QString &f) { return QStringLiteral(TEST_DATA "/") + f; }

static QStringList names(const DtaFile &d) {
    QStringList out;
    for (const NamedTable &t : d.tableGroups()) out << t.name;
    return out;
}

static QString text(const QString &path) {
    QFile f(path);
    f.open(QIODevice::ReadOnly);
    return QString::fromUtf8(f.readAll());
}

static QHash<QString, Row> settingsByName(const DtaFile &d) {
    QHash<QString, Row> out;
    for (const Row &r : settingsRows(d))
        if (!r.isEmpty()) out.insert(r[0].toString(), r);
    return out;
}

// The entries of a zip file written by ZipWriter, checked against its central directory: stored entries with their
// content (size and CRC checked), deflated ones as "(deflated)".
static QHash<QString, QByteArray> unzip(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray z = f.readAll();
    auto u16 = [&z](qsizetype i) { return quint32(quint8(z[i])) | quint32(quint8(z[i + 1])) << 8; };
    auto u32 = [&](qsizetype i) { return u16(i) | u16(i + 2) << 16; };
    QHash<QString, QByteArray> out;
    const qsizetype eocd = z.lastIndexOf(QByteArray("PK\x05\x06", 4));
    if (eocd < 0) return {};
    const quint32 n = u16(eocd + 10), dirSize = u32(eocd + 12), dirStart = u32(eocd + 16);
    if (dirStart + dirSize != quint32(eocd)) return {};
    qsizetype p = dirStart;
    for (quint32 k = 0; k < n; ++k) {
        if (u32(p) != 0x02014b50) return {};
        const quint32 method = u16(p + 10), crc = u32(p + 16), csize = u32(p + 20), size = u32(p + 24);
        const quint32 nlen = u16(p + 28), xlen = u16(p + 30), clen = u16(p + 32), off = u32(p + 42);
        const QString name = QString::fromUtf8(z.mid(p + 46, nlen));
        p += 46 + nlen + xlen + clen;
        if (u32(off) != 0x04034b50) return {};
        const qsizetype body = off + 30 + u16(off + 26) + u16(off + 28);
        QByteArray content = z.mid(body, csize);
        if (method == 8) {   // deflated: only the sizes are checked here (unzip -t and zipfile check the rest)
            out.insert(name, QByteArray("(deflated)"));
            continue;
        }
        if (quint32(content.size()) != size || crc32(content) != crc) return {};
        out.insert(name, content);
    }
    return out;
}

class TestDta : public QObject {
    Q_OBJECT
private slots:
    // ------------------------------------------------------------ reading
    void eis() {
        const DtaFile d = read(data("eispot_data.dta"));
        QCOMPARE(d.experiment, QStringLiteral("EISPOT"));
        QCOMPARE(d.title(), QStringLiteral("Potentiostatic EIS"));
        QCOMPARE(names(d), QStringList{"ZCURVE"});
        const Table &t = d.tables[0];
        QCOMPARE(t.header().mid(2, 3), (QStringList{"Freq (Hz)", "Zreal (ohm)", "Zimag (ohm)"}));
        QCOMPARE(t.header()[7], QStringLiteral("Zphz (°)"));
        QCOMPARE(t.rows.size(), 10);
        QCOMPARE(t.rows[0][3].num, 224.6075);
        QCOMPARE(d.setting("VAC")->values, (Row{10.0}));
        QVERIFY(!d.aborted);
    }
    void aborted() {
        const DtaFile d = read(data("eispot_data_curveaborted.dta"));
        QVERIFY(d.aborted);
        QCOMPARE(d.tables[0].rows.size(), 5);
    }
    void cvCyclesJoined() {
        const DtaFile d = read(data("cv_data.dta"));
        QCOMPARE(d.tables.size(), 5);
        const auto g = d.tableGroups();
        QCOMPARE(g.size(), 1);
        QCOMPARE(g[0].name, QStringLiteral("CURVE"));
        QCOMPARE(g[0].table.columns[0], QStringLiteral("Cycle"));
        QCOMPARE(g[0].table.rows.size(), 50);
        QSet<QString> cycles;
        for (const Row &r : g[0].table.rows) cycles.insert(r[0].toString());
        QCOMPARE(cycles, (QSet<QString>{"1", "2", "3", "4", "5"}));
        QCOMPARE(d.notes, QStringLiteral("test-notes-data"));
    }
    void singleNumberedTableKeepsItsName() {
        QCOMPARE(names(read(data("ocvcurve_data.dta"))), (QStringList{"OCVCURVE", "CURVE1"}));
    }
    void noExplainLineAndCrlf() {
        const DtaFile d = read(data("vfp600_data.dta"));
        QCOMPARE(d.experiment, QStringLiteral("VFP600"));
        QCOMPARE(d.tables[0].header(), (QStringList{"Voltage (V)", "Current (A)"}));
    }
    void incompleteFile() { QVERIFY(read(data("cv_data_incompleteheader.dta")).tables.isEmpty()); }
    void emptyAndForeign() {
        QVERIFY_THROWS_EXCEPTION(DtaError, parse(QString()));
        QVERIFY_THROWS_EXCEPTION(DtaError, parse(QStringLiteral("a\tb\tc\n1\t2\t3\n")));
    }
    void decimalCommaAndCp1252() {
        const QByteArray raw("EXPLAIN\r\nTAG\tCV\r\nCURVE\tTABLE\r\n\tPt\tVf\tZphz\r\n\t#\tV\t\xb0\r\n\t0\t0,5\t-1,25E-003\r\n");
        const DtaFile d = parse(decode(raw));
        QCOMPARE(d.tables[0].rows[0], (Row{0.0, 0.5, -0.00125}));
        QCOMPARE(d.tables[0].header()[2], QStringLiteral("Zphz (°)"));
    }
    void settingsInWords() {
        const auto rows = settingsByName(read(data("cv_data.dta")));
        QCOMPARE(rows["VLIMIT1"].mid(1), (Row{0.1, "Scan Limit 1 (V), vs. Eref"}));
        QCOMPARE(rows["CHECKTOGGLE"][1].toString(), QStringLiteral("off"));
        QCOMPARE(rows["CHECK2PARAM"][1].toString(), QStringLiteral("Time(s) = 300; E(V) = 0.5"));
        QCOMPARE(rows["CONDIT"][1].toString(), QStringLiteral("off"));
    }
    void labelTextKept() {
        const DtaFile d = read(data("chronoa_de_data.dta"));
        QCOMPARE(d.setting("PSTATSERIALNO")->values, (Row{"00000"}));
        QCOMPARE(d.setting("INSTRUMENTVERSION")->values, (Row{"0,00"}));
    }
    void multiFieldsInWords() {
        const auto rows = settingsByName(read(data("ccd_data.dta")));
        QCOMPARE(rows["MAXCHARGETIME"].mid(1), (Row{"7200 s (2 hour(s))", "Max Charge Time"}));
        QCOMPARE(rows["CHARGESTOPAT1"].mid(1), (Row{"Voltage > Limit: 1.3 V", "Stop At 1"}));
        QCOMPARE(rows["CHARGESTOPAT2"][1].toString(), QStringLiteral("none"));
    }
    void unitsMustMatchToJoin() {
        const QString t = "EXPLAIN\nTAG\tCV\nCURVE1\tTABLE\n\tPt\tVf\n\t#\tV\n\t0\t1\nCURVE2\tTABLE\n\tPt\tVf\n\t#\tmV\n\t1\t1000\n";
        QCOMPARE(names(parse(t)), (QStringList{"CURVE1", "CURVE2"}));
    }
    void noUnitsLineKeepsFirstRow() {
        const Table t = parse("EXPLAIN\nTAG\tCV\nCURVE\tTABLE\n\tPt\tVf\tOver\n\t0\t0.5\t....a\n\t1\t0.6\t.....\n").tables[0];
        QVERIFY(t.units.isEmpty());
        QCOMPARE(t.rows.size(), 2);
    }
    void blankLineInsideTable() {
        QCOMPARE(parse("EXPLAIN\nTAG\tCV\nCURVE\tTABLE\n\tPt\tVf\n\t#\tV\n\t0\t1\n\n\t1\t2\n").tables[0].rows.size(), 2);
    }
    void badNotesCount() {
        QCOMPARE(parse("EXPLAIN\nTAG\tCV\nNOTES\tNOTES\t-3\tNotes\nCURVE\tTABLE\n\tPt\n\t#\n\t0\n").tables[0].rows.size(), 1);
    }
    void utf16() {
        const QString t = "EXPLAIN\r\nTAG\tCV\r\nCURVE\tTABLE\r\n\tPt\tZphz\r\n\t#\t°\r\n\t0\t-1.5\r\n";
        QByteArray raw("\xff\xfe");
        for (QChar c : t) raw.append(char(c.unicode() & 0xFF)).append(char(c.unicode() >> 8));
        QCOMPARE(parse(decode(raw)).tables[0].rows, (QVector<Row>{{0.0, -1.5}}));
    }
    void numbersPrintAsPythonDid() {
        QCOMPARE(Value(5.0).toString(), QStringLiteral("5"));
        QCOMPARE(Value(0.5).toString(), QStringLiteral("0.5"));
        QCOMPARE(Value(7.80498e-09).toString(), QStringLiteral("7.80498e-09"));
        QCOMPARE(Value(-0.0).toString(), QStringLiteral("0"));
        QCOMPARE(Value(0.0002).toString(), QStringLiteral("0.0002"));
        QCOMPARE(Value(-2.5e-05).toString(), QStringLiteral("-2.5e-05"));
        QCOMPARE(Value(1234567.5).toString(), QStringLiteral("1234567.5"));
        QCOMPARE(Value(1e15).toString(), QStringLiteral("1000000000000000.0"));
        QCOMPARE(Value(1.5e16).toString(), QStringLiteral("1.5e+16"));
        QCOMPARE(Value(-1.25e-300).toString(), QStringLiteral("-1.25e-300"));
        QCOMPARE(number("1.3E+000").toString(), QStringLiteral("1.3"));
        QCOMPARE(number("....a").toString(), QStringLiteral("....a"));
        QCOMPARE(number("0,001").num, 0.001);       // a decimal comma, never a group separator
        QCOMPARE(number("1,234").num, 1.234);
        QCOMPARE(number("-1,25E-003").num, -0.00125);
        QVERIFY(!number("1,234,5").isNum);
    }

    // ------------------------------------------------------------ writing
    void everySample() {
        QTemporaryDir out;
        Options o;
        o.csv = true;
        for (const QString &f : QDir(TEST_DATA).entryList({"*.dta"}, QDir::Files, QDir::Name)) {
            const Result r = convertFile(data(f), out.path(), o);
            if (f == QLatin1String("cv_data_incompleteheader.dta")) {
                QVERIFY(!r.error.isEmpty());
                continue;
            }
            QVERIFY2(r.error.isEmpty(), qPrintable(f + ": " + r.error));
            for (const QString &p : r.written) QVERIFY2(QFileInfo(p).size() > 0, qPrintable(p));
            const auto z = unzip(out.filePath(QFileInfo(f).completeBaseName() + ".xlsx"));
            QVERIFY2(z.contains("xl/worksheets/sheet2.xml"), qPrintable(f));
            QVERIFY(!z.value("xl/workbook.xml").isEmpty());
        }
    }
    void xlsxContent() {
        QTemporaryDir out;
        ZipWriter::deflate = false;   // (stored, so that the test can read it)
        const Result r = convertFile(data("cv_data.dta"), out.path());
        ZipWriter::deflate = true;
        QVERIFY(r.error.isEmpty());
        const auto z = unzip(out.filePath("cv_data.xlsx"));
        QVERIFY(z.value("xl/workbook.xml").contains("<sheet name=\"Settings\" sheetId=\"1\" r:id=\"rId1\"/>"
                                                    "<sheet name=\"CURVE\" sheetId=\"2\" r:id=\"rId2\"/>"));
        const QByteArray s = z.value("xl/worksheets/sheet2.xml");
        QVERIFY(s.contains("<c r=\"A1\" t=\"inlineStr\" s=\"1\"><is><t>Cycle</t></is></c>"));
        QVERIFY(s.contains("<c r=\"E2\"><v>7.80498e-09</v></c>"));
        QVERIFY(s.contains("<row r=\"51\">"));
        QVERIFY(!s.contains("<row r=\"52\">"));
        QCOMPARE(QDir(out.path()).entryList(QDir::Files), QStringList{"cv_data.xlsx"});   // no temporary files left
    }
    void csvValues() {
        QTemporaryDir out;
        Options o;
        o.xlsx = false;
        o.csv = true;
        convertFile(data("eispot_data.dta"), out.path(), o);
        const QStringList lines = text(out.filePath("eispot_data_ZCURVE.csv")).split("\r\n", Qt::SkipEmptyParts);
        QFile f(out.filePath("eispot_data_ZCURVE.csv"));
        QVERIFY(f.open(QIODevice::ReadOnly) && f.read(3) == "\xef\xbb\xbf");
        QCOMPARE(lines[0].split(',')[2], QStringLiteral("Freq (Hz)"));
        QCOMPARE(lines[1].split(',')[3], QStringLiteral("224.6075"));
        QCOMPARE(lines.size(), 11);
    }
    void csvSwedishExcel() {
        QTemporaryDir out;
        Options o;
        o.xlsx = false;
        o.csv = true;
        o.style = CsvStyle::ExcelComma;
        convertFile(data("eispot_data.dta"), out.path(), o);
        const QStringList lines = text(out.filePath("eispot_data_ZCURVE.csv")).split("\r\n");
        QCOMPARE(lines[1].split(';')[3], QStringLiteral("224,6075"));
        QCOMPARE(lines[0].split(';')[2], QStringLiteral("Freq (Hz)"));
    }
    void csvQuoting() {
        QCOMPARE(csvLine(Row{"a,b", "say \"x\"", 1.5}, CsvStyle::Standard), QStringLiteral("\"a,b\",\"say \"\"x\"\"\",1.5\r\n"));
        QCOMPARE(csvLine(Row{"a,b", 1.5}, CsvStyle::ExcelComma), QStringLiteral("a,b;1,5\r\n"));
        QCOMPARE(csvLine(Row{}, CsvStyle::Standard), QStringLiteral("\r\n"));
    }
    void existingFilesKept() {
        QTemporaryDir out;
        const QString src = data("eispot_data.dta");
        QVERIFY(!convertFile(src, out.path()).written.isEmpty());
        const Result r = convertFile(src, out.path());
        QVERIFY(r.written.isEmpty());
        QCOMPARE(r.skipped.size(), 1);
        Options o;
        o.overwrite = true;
        QVERIFY(!convertFile(src, out.path(), o).written.isEmpty());
    }
    void csvKeptOneByOne() {
        QTemporaryDir out;
        Options o;
        o.xlsx = false;
        o.csv = true;
        const QString src = data("eispot_data.dta");
        convertFile(src, out.path(), o);
        QFile::remove(out.filePath("eispot_data_ZCURVE.csv"));
        const Result r = convertFile(src, out.path(), o);
        QCOMPARE(r.written, QStringList{out.filePath("eispot_data_ZCURVE.csv")});
        QCOMPARE(r.skipped, QStringList{out.filePath("eispot_data_settings.csv")});
    }
    void sameNamesFromTwoFolders() {
        QTemporaryDir src, out;
        for (const char *day : {"day1", "day2"}) {
            QDir(src.path()).mkdir(day);
            QVERIFY(QFile::copy(data("eispot_data.dta"), src.filePath(QStringLiteral("%1/EIS.DTA").arg(day))));
        }
        const QStringList files = expand({src.path()});
        QCOMPARE(files.size(), 2);
        const auto where = plan(files, out.path());
        QStringList bases;
        for (const Target &t : where) bases << t.base;
        bases.sort();
        QCOMPARE(bases, (QStringList{"EIS", "day2_EIS"}));
        for (const QString &f : files) {
            const Target t = where.value(f);
            QVERIFY(!convertFile(f, t.folder, t.base, Options{}).written.isEmpty());
        }
        QCOMPARE(QDir(out.path()).entryList(QDir::Files, QDir::Name), (QStringList{"EIS.xlsx", "day2_EIS.xlsx"}));
        for (const Target &t : plan(files)) QCOMPARE(t.base, QStringLiteral("EIS"));   // beside each file: same name
    }
    void renamedGamryFiles() {
        // Gamry files renamed by users ("NAME.DTA 0.5 mV") are found by their content in a folder and keep their whole
        // name in the results; other files there are left alone
        QTemporaryDir dir;
        QVERIFY(QFile::copy(data("cv_data.dta"), dir.filePath("cv.DTA 0.5 mV")));
        QFile t(dir.filePath("notes.txt"));
        QVERIFY(t.open(QIODevice::WriteOnly));
        t.write("EXPLAIN is a word\nnothing else\n");
        t.close();
        QFile c(dir.filePath("data.csv"));
        QVERIFY(c.open(QIODevice::WriteOnly));
        c.write("Time (s),E (V),I (mA)\n0,0.1,0.2\n");
        c.close();
        QVERIFY(isDta(dir.filePath("cv.DTA 0.5 mV")));
        QVERIFY(!isDta(dir.filePath("notes.txt")));
        QVERIFY(!isDta(dir.filePath("data.csv")));
        QCOMPARE(expand({dir.path()}), QStringList{dir.filePath("cv.DTA 0.5 mV")});
        const auto p = plan({dir.filePath("cv.DTA 0.5 mV")});
        QCOMPARE(p.value(dir.filePath("cv.DTA 0.5 mV")).base, QStringLiteral("cv.DTA 0.5 mV"));
        const Result r = convertFile(dir.filePath("cv.DTA 0.5 mV"), dir.path());
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QVERIFY(QFileInfo::exists(dir.filePath("cv.DTA 0.5 mV.xlsx")));
    }
    void sheetAndCellNames() {
        QSet<QString> used{"settings"};
        QCOMPARE(sheetName("History", used), QStringLiteral("History_"));
        QCOMPARE(sheetName("'x'", used), QStringLiteral("x"));
        QCOMPARE(sheetName("x", used), QStringLiteral("x (2)"));
        QCOMPARE(sheetName(QString(30, 'a') + "'b", used), QString(30, 'a'));   // cut, then no apostrophe at the end
        QCOMPARE(sheetName("a\x01" "b", used), QStringLiteral("a_b"));
        QCOMPARE(xmlText(QStringLiteral("a_x0041_b\x01<")), QStringLiteral("a_x005F_x0041_b_x0001_&lt;"));
    }

    // ------------------------------------------------------------ the lab's own files (private)
    void labFiles() {
        const QString dir = qEnvironmentVariable("LIBREECHEM_DTA_DIR");
        if (dir.isEmpty()) QSKIP("LIBREECHEM_DTA_DIR not set (the lab's own files)");
        const QStringList files = expand({dir});
        QVERIFY(!files.isEmpty());
        QTemporaryDir out;
        Options o;
        o.csv = true;
        o.overwrite = true;
        QStringList failed;
        for (const QString &f : files) {
            if (QFileInfo(f).size() == 0) continue;
            const Result r = convertFile(f, out.path(), o);
            if (!r.error.isEmpty()) failed << QFileInfo(f).fileName() + ": " + r.error;
        }
        QVERIFY2(failed.isEmpty(), qPrintable(failed.join('\n')));
    }
};

QTEST_GUILESS_MAIN(TestDta)
#include "test_dta.moc"
