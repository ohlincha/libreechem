// Neware .nda/.ndax reader: inflate and zip reading (self-contained), and the public sample files checked against
// NewareNDA's reference outputs when they are available:
//   NEWARE_SAMPLES=<dir with .nda/.ndax, searched recursively>  NEWARE_REFS=<dir with <basename>.csv>  test_neware
// The reference CSVs are NewareNDA's tests/reference/*.ftr converted to CSV (units mA, mAh, mWh, s).
#include "core/cycler.h"
#include "core/btslive.h"
#include "core/inflate.h"
#include "core/measure.h"
#include "core/neware.h"
#include "core/zipwriter.h"

#include <QBuffer>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <functional>
#include <QTest>
#include <cmath>

using namespace echem;

namespace {

QByteArray rawDeflate(const QByteArray &data, int level) {
    const QByteArray z = qCompress(data, level);   // 4-byte length, zlib header (2), deflate, adler32 (4)
    return z.mid(6, z.size() - 6 - 4);
}

QByteArray sampleText() {
    QByteArray t;
    for (int k = 0; k < 2000; ++k)
        t += "Index,Cycle,Step," + QByteArray::number(k) + "," + QByteArray::number(std::sin(k) * 4.2, 'g', 8) + "\n";
    return t;
}

struct Ref {
    QStringList cols;
    QVector<QStringList> rows;
    int col(const QString &n) const { return int(cols.indexOf(n)); }
};

bool readCsv(const QString &path, Ref *ref) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    auto split = [](const QByteArray &line) {
        QStringList l;
        for (const QByteArray &p : line.trimmed().split(',')) {
            QString s = QString::fromUtf8(p);
            if (s.startsWith('"') && s.endsWith('"') && s.size() >= 2) s = s.mid(1, s.size() - 2);
            l << s;
        }
        return l;
    };
    ref->cols = split(f.readLine());
    while (!f.atEnd()) {
        const QByteArray line = f.readLine();
        if (!line.trimmed().isEmpty()) ref->rows << split(line);
    }
    return true;
}

CycStep stepFromName(const QString &s) {
    static const QHash<QString, CycStep> m = {
        {"CC_Chg", CycStep::CcCharge},      {"CC_DChg", CycStep::CcDischarge},     {"CV_Chg", CycStep::CvCharge},
        {"Rest", CycStep::Rest},            {"CCCV_Chg", CycStep::CccvCharge},     {"CP_DChg", CycStep::CpDischarge},
        {"CP_Chg", CycStep::CpCharge},      {"CR_DChg", CycStep::CrDischarge},     {"Pause", CycStep::Pause},
        {"Pulse", CycStep::Pulse},          {"CV_DChg", CycStep::CvDischarge},     {"CCCV_DChg", CycStep::CccvDischarge},
        {"OCV", CycStep::Ocv},              {"CPCV_DChg", CycStep::CpDischarge},   {"CPCV_Chg", CycStep::CpCharge}};
    return m.value(s, CycStep::Other);
}

}  // namespace

class TestNeware : public QObject {
    Q_OBJECT
private slots:
    void inflateRoundTrip();
    void inflateRejectsGarbage();
    void zipReader();
    void stepVoltageLimits();
    void schedule();
    void stepNames();
    void samples();
};

// a file with this Step.xml and one record
static void readSteps(const QByteArray &steps, CyclerData *run) {
    QByteArray data(517, '\0');
    data[0] = 1;
    data[2] = 2;
    BtsRecord record;
    record.seq = 1;
    record.step = 1;
    record.stepCode = 7;
    record.v = 3.6;
    data += encodeRecordA(record);
    QTemporaryFile file(QDir::tempPath() + QStringLiteral("/XXXXXX.ndax"));
    QVERIFY(file.open());
    {
        ZipWriter zip(&file);
        QVERIFY(zip.add(QStringLiteral("Step.xml"), steps));
        QVERIFY(zip.add(QStringLiteral("data.ndc"), data));
        QVERIFY(zip.finish());
    }
    QVERIFY(file.flush());
    QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-120), QFileDevice::FileModificationTime));
    file.close();
    QString error;
    QVERIFY2(readNeware(file.fileName(), run, &error), qPrintable(error));
}

void TestNeware::schedule() {
    const auto steps = [](const QByteArray &loop, const QByteArray &head = "1") {
        return QByteArray(R"(<root><config><Head_Info><Start_Step Value=")") + head + R"(" Hide_Ctrl_Step="0"/></Head_Info><Step_Info Num="5">
            <Step1 Step_ID="1" Step_Type="4"><Record><Main><Time Value="30000"/></Main></Record>
                <Limit><Main><Time Value="60000"/></Main></Limit></Step1>
            <Step2 Step_ID="2" Step_Type="7"><Limit><Main><Curr Value="0.5"/><Volt Value="42000"/><Stop_Curr Value="0.05"/></Main></Limit></Step2>
            <Step3 Step_ID="3" Step_Type="2"><Limit><Main><Curr Value="0.5"/><Stop_Volt Value="30000"/></Main></Limit></Step3>
            <Step4 Step_ID="4" Step_Type="5"><Limit><Other>)" + loop + R"(</Other></Limit></Step4>
            <Step5 Step_ID="5" Step_Type="6"/></Step_Info></config></root>)";
    };
    CyclerData run;
    readSteps(steps(R"(<Start_Step Value="2"/><Cycle_Count Value="250"/>)"), &run);
    QCOMPARE(run.plan.size(), 5);
    QCOMPARE(run.plan[0].kind, CycStep::Rest);
    QCOMPARE(run.plan[0].seconds, 60.0);   // the limit, not the recording interval
    QCOMPARE(run.plan[1].kind, CycStep::CccvCharge);
    QCOMPARE(run.plan[1].current, 0.5);
    QVERIFY(run.plan[3].loop && run.plan[3].startStep == 2 && run.plan[3].count == 250);
    QVERIFY(run.plan[4].end);
    // no schedule rather than a wrong one: no number of times, a jump forwards, a jump not known, another first step
    for (const QByteArray &x : {steps(R"(<Start_Step Value="2"/>)"), steps(R"(<Start_Step Value="5"/><Cycle_Count Value="2"/>)"),
                                steps(R"(<Start_Step Value="2"/><Cycle_Count Value="2"/><Goto_Step Value="5"/>)"),
                                steps(R"(<Start_Step Value="2"/><Cycle_Count Value="3.9"/>)"), steps(R"(<Start_Step Value="1e99"/><Cycle_Count Value="2"/>)"),
                                steps(R"(<Start_Step Value="2"/><Cycle_Count Value="2"/>)").replace("Step_Type=\"7\"", "Step_Type=\"21\""),
                                steps(R"(<Start_Step Value="2"/><Cycle_Count Value="2"/>)").replace("Step_Type=\"7\"", ""),
                                steps(R"(<Start_Step Value="2"/><Cycle_Count Value="2"/>)", "3")}) {
        readSteps(x, &run);
        QVERIFY(run.plan.isEmpty());
    }
}

void TestNeware::stepVoltageLimits() {
    const QByteArray steps = R"(<root><config><Step_Info>
        <Step1 Step_ID="1" Step_Type="7">
            <Record><Main><Volt Value="100"/></Main></Record>
            <Limit><Main><Volt Value="42000"/></Main></Limit>
            <Protect><Main><Volt><Lower Value="25000"/><Upper Value="45000"/></Volt></Main></Protect>
        </Step1>
        <Step2 Step_ID="2" Step_Type="2">
            <Limit><Main><Stop_Volt Value="30000"/></Main></Limit>
            <Protect><Main><Volt><Lower Value="25000"/><Upper Value="45000"/></Volt></Main></Protect>
        </Step2>
        <Step3 Step_ID="3" Step_Type="1">
            <Limit><Main><Stop_Volt Value="42000"/></Main></Limit>
        </Step3>
    </Step_Info></config></root>)";
    CyclerData run;
    readSteps(steps, &run);
    QVERIFY(run.plan.isEmpty());   // no end
    QCOMPARE(run.voltageLimits.size(), 2);
    QCOMPARE(run.voltageLimits[1].lower, 2.5);
    QCOMPARE(run.voltageLimits[1].upper, 4.2);
    QCOMPARE(run.voltageLimits[2].lower, 3.0);
    QCOMPARE(run.voltageLimits[2].upper, 4.5);
}

void TestNeware::inflateRoundTrip() {
    QByteArray random(70000, '\0');
    auto *g = QRandomGenerator::global();
    for (char &c : random) c = char(g->bounded(256));
    QByteArray skewed(50000, '\0');   // few symbols: long codes
    for (char &c : skewed) c = char(g->bounded(100) < 90 ? 'a' : 'a' + g->bounded(40));
    const QList<QByteArray> inputs = {QByteArray("a"), QByteArray("hello hello hello hello"),
                                      sampleText(), random, skewed, QByteArray(100000, 'x')};
    for (const QByteArray &in : inputs) {
        for (int level : {0, 1, 6, 9}) {
            QByteArray out;
            QString err;
            QVERIFY2(inflateRaw(rawDeflate(in, level), &out, &err),
                     qPrintable(QStringLiteral("size %1 level %2: %3").arg(in.size()).arg(level).arg(err)));
            QCOMPARE(out.size(), in.size());
            QVERIFY(out == in);
        }
    }
}

void TestNeware::inflateRejectsGarbage() {
    QByteArray out;
    QString err;
    QVERIFY(!inflateRaw(rawDeflate(QByteArray(8192, 'x'), 6), &out, &err, 32));
    QVERIFY(!inflateRaw(QByteArray("\x07", 1), &out, &err));   // block type 3
    QVERIFY(!err.isEmpty());
    const QByteArray d = rawDeflate(sampleText(), 9);
    QVERIFY(!inflateRaw(d.left(d.size() / 2), &out, &err));   // cut short
}

void TestNeware::zipReader() {
    const QByteArray a = "Step.xml content <root/>", b = sampleText();
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    {
        ZipWriter w(&buf);
        ZipWriter::deflate = false;
        QVERIFY(w.add(QStringLiteral("stored.txt"), a));
        ZipWriter::deflate = true;
        QVERIFY(w.add(QStringLiteral("dir/deflated.csv"), b));
        QVERIFY(w.add(QStringLiteral("empty"), QByteArray()));
        QVERIFY(w.finish());
    }
    const QByteArray zip = buf.data();
    ZipReader z;
    QString err;
    QVERIFY2(z.setData(zip, &err), qPrintable(err));
    QCOMPARE(z.names(), QStringList({"stored.txt", "dir/deflated.csv", "empty"}));
    QCOMPARE(z.entries()[0].method, quint16(0));
    QCOMPARE(z.entries()[1].method, quint16(8));
    QByteArray out;
    QVERIFY2(z.read(QStringLiteral("stored.txt"), &out, &err), qPrintable(err));
    QCOMPARE(out, a);
    QVERIFY2(z.read(QStringLiteral("dir/deflated.csv"), &out, &err), qPrintable(err));
    QCOMPARE(out, b);
    QVERIFY2(z.read(QStringLiteral("empty"), &out, &err), qPrintable(err));
    QVERIFY(out.isEmpty());
    QVERIFY(!z.read(QStringLiteral("missing"), &out, &err));

    // a flipped byte in the stored data fails the CRC check
    QByteArray bad = zip;
    bad[bad.indexOf("Step.xml content")] = 'X';
    QVERIFY(z.setData(bad, &err));
    QVERIFY(!z.read(QStringLiteral("stored.txt"), &out, &err));
    QVERIFY(err.contains(QLatin1String("CRC")));
    QVERIFY(!z.setData(QByteArray("not a zip at all, not at all, not at all"), &err));

    // a .ndax without data.ndc is refused with a clear message
    QTemporaryFile tf(QDir::tempPath() + QStringLiteral("/XXXXXX.ndax"));
    QVERIFY(tf.open());
    tf.write(zip);
    QVERIFY(tf.flush());
    QVERIFY(tf.setFileTime(QDateTime::currentDateTime().addSecs(-120), QFileDevice::FileModificationTime));
    tf.close();
    CyclerData cd;
    QVERIFY(!readNeware(tf.fileName(), &cd, &err));
    QVERIFY2(err.contains(QLatin1String("data.ndc")), qPrintable(err));
}

void TestNeware::stepNames() {
    QCOMPARE(stepName(CycStep::CccvDischarge), QStringLiteral("CCCV discharge"));
    QCOMPARE(stepName(CycStep::Rest), QStringLiteral("Rest"));
    QVERIFY(isCharge(CycStep::CpCharge) && !isDischarge(CycStep::CpCharge));
    QVERIFY(isDischarge(CycStep::CrDischarge) && !isCharge(CycStep::Rest) && !isDischarge(CycStep::Rest));
}

void TestNeware::samples() {
    const QString sdir = qEnvironmentVariable("NEWARE_SAMPLES"), rdir = qEnvironmentVariable("NEWARE_REFS");
    if (sdir.isEmpty() || rdir.isEmpty()) QSKIP("set NEWARE_SAMPLES and NEWARE_REFS to check the sample files");
    QDirIterator it(sdir, {"*.nda", "*.ndax"}, QDir::Files, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) files << it.next();
    files.sort();
    QVERIFY(!files.isEmpty());
    int failed = 0;
    for (const QString &path : files) {
        const QString base = QFileInfo(path).completeBaseName();
        Ref ref;
        if (!readCsv(rdir + '/' + base + ".csv", &ref)) {
            qWarning("%s: no reference CSV", qPrintable(base));
            ++failed;
            continue;
        }
        CyclerData d;
        QString err;
        if (!readNeware(path, &d, &err)) {
            qWarning("%s: FAIL to read: %s", qPrintable(base), qPrintable(err));
            ++failed;
            continue;
        }
        qInfo("%s: %s | %s | barcode %s | %s | %.6g g | %s | %s | %d notes", qPrintable(base), qPrintable(d.instrument),
              qPrintable(d.channel), qPrintable(d.barcode), qPrintable(d.remarks), d.activeMassG,
              qPrintable(d.started.toString(Qt::ISODate)), d.temp.isEmpty() ? "no temp" : "temp", int(d.assumptions.size()));
        QStringList problems;
        if (d.size() != ref.rows.size())
            problems << QStringLiteral("%1 records, reference %2").arg(d.size()).arg(ref.rows.size());
        if (d.atMs.size() != d.size()) problems << QStringLiteral("records without their times");
        else if (d.started.isValid() && std::llabs(d.atMs.first() - d.started.toMSecsSinceEpoch()) > 600000) problems << QStringLiteral("first record's time is not the start");
        const int n = std::min(d.size(), int(ref.rows.size()));

        // the reference's Time is step time where it ever goes back, test time otherwise
        const int cT = ref.col("Time");
        bool stepTime = false;
        for (int k = 1; k < ref.rows.size(); ++k)
            if (ref.rows[k][cT].toDouble() < ref.rows[k - 1][cT].toDouble()) { stepTime = true; break; }
        // temperature: the first T column (T1, T2, ...)
        int cTemp = -1;
        for (int k = 0; k < ref.cols.size(); ++k)
            if (QRegularExpression(QStringLiteral("^T\\d+$")).match(ref.cols[k]).hasMatch()) {
                if (cTemp < 0 || ref.cols[k] < ref.cols[cTemp]) cTemp = k;
            }

        struct Num {
            const char *name;
            int col;
            std::function<double(int)> mine;
            bool absRef;
            int exact = 0, close = 0, bad = 0;
            double worst = 0;
            int firstBad = -1;
        };
        QVector<Num> nums = {
            {"Time", cT, [&](int k) { return stepTime ? d.stepT[k] : d.t[k]; }, false},
            {"Voltage", ref.col("Voltage"), [&](int k) { return d.v[k]; }, false},
            {"Current(mA)", ref.col("Current(mA)"), [&](int k) { return d.i[k] * 1000; }, false},
            {"Charge_Capacity(mAh)", ref.col("Charge_Capacity(mAh)"), [&](int k) { return d.qCharge[k] * 1000; }, true},
            {"Discharge_Capacity(mAh)", ref.col("Discharge_Capacity(mAh)"), [&](int k) { return d.qDischarge[k] * 1000; }, true},
            {"Charge_Energy(mWh)", ref.col("Charge_Energy(mWh)"), [&](int k) { return d.eCharge[k] * 1000; }, true},
            {"Discharge_Energy(mWh)", ref.col("Discharge_Energy(mWh)"), [&](int k) { return d.eDischarge[k] * 1000; }, true},
        };
        if (cTemp >= 0) {
            const bool sensor = std::any_of(ref.rows.begin(), ref.rows.end(), [&](const QStringList &row) {
                const double t = row[cTemp].toDouble();
                return isTemperature(t) && std::abs(t) >= 0.05;
            });
            if (d.temp.isEmpty() && !sensor) qInfo("  a column, but no sensor");
            else if (d.temp.size() != d.size()) problems << QStringLiteral("no temperature read");
            else nums.append({"Temperature", cTemp, [&](int k) { return d.temp[k]; }, false});
        }
        int badInt[4] = {0, 0, 0, 0}, firstInt[4] = {-1, -1, -1, -1};
        const int cCyc = ref.col("Cycle"), cStep = ref.col("Step"), cIdx = ref.col("Step_Index"), cSt = ref.col("Status");
        for (int k = 0; k < n; ++k) {
            const QStringList &row = ref.rows[k];
            const bool bi[4] = {row[cCyc].toInt() != d.cycle[k], row[cStep].toInt() != d.stepCount[k],
                                row[cIdx].toInt() != d.step[k], stepFromName(row[cSt]) != d.kind[k]};
            for (int q = 0; q < 4; ++q)
                if (bi[q]) { ++badInt[q]; if (firstInt[q] < 0) firstInt[q] = k; }
            for (Num &m : nums) {
                const QString &s = row[m.col];
                double r = s.isEmpty() ? std::nan("") : s.toDouble();
                if (m.absRef) r = std::fabs(r);
                const double v = m.mine(k);
                if (std::isnan(r) && std::isnan(v)) { ++m.exact; continue; }
                if (float(v) == float(r)) { ++m.exact; continue; }
                const double diff = std::fabs(v - r), scale = std::max(std::fabs(v), std::fabs(r));
                const double rel = scale > 0 ? diff / scale : diff;
                m.worst = std::max(m.worst, rel);
                if (diff <= 2e-6 * scale + 1e-12) ++m.close;
                else { ++m.bad; if (m.firstBad < 0) m.firstBad = k; }
            }
        }
        static const char *intNames[4] = {"Cycle", "Step", "Step_Index", "Status"};
        for (int q = 0; q < 4; ++q)
            if (badInt[q])
                problems << QStringLiteral("%1 differs in %2 records (first at row %3)").arg(intNames[q]).arg(badInt[q])
                                .arg(firstInt[q]);
        QStringList closeCols;
        for (const Num &m : nums) {
            if (m.bad)
                problems << QStringLiteral("%1 differs in %2 records (first at row %3: %4 vs %5)")
                                .arg(m.name).arg(m.bad).arg(m.firstBad).arg(m.mine(m.firstBad), 0, 'g', 9)
                                .arg(ref.rows[m.firstBad][m.col]);
            else if (m.close)
                closeCols << QStringLiteral("%1 (%2 within float32 tolerance, worst %3)")
                                 .arg(m.name).arg(m.close).arg(m.worst, 0, 'g', 2);
        }
        if (!problems.isEmpty()) {
            ++failed;
            qWarning("%s: FAIL: %s", qPrintable(base), qPrintable(problems.join("; ")));
        } else if (closeCols.isEmpty()) {
            qInfo("%s: %d records match exactly (as float32)", qPrintable(base), n);
        } else {
            qInfo("%s: %d records match; %s", qPrintable(base), n, qPrintable(closeCols.join(", ")));
        }
    }
    QCOMPARE(failed, 0);
}

QTEST_GUILESS_MAIN(TestNeware)
#include "test_neware.moc"
