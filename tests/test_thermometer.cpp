// USB thermometers: decoding, sensors that hang or go, the files with and without temperatures, which temperature is the cell's
#include "core/acquire.h"
#include "core/arrhenius.h"
#include "core/btslive.h"
#include "core/cycfile.h"
#include "core/dta.h"
#include "core/thermometer.h"
#include "core/simcell.h"

#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QtTest>
#include <thread>

using namespace echem;

namespace {
struct Fake : ThermoBackend {
    std::mutex mx;
    QVector<ThermoInfo> sensors;
    std::atomic_bool hang{false}, fail{false};
    std::atomic_int asked{0}, opened{0}, corrections{0};
    QByteArray reader = "800219000fff0fff", correction;   // a thermocouple reader's replies
    void answer(const QByteArray &reply) { std::lock_guard<std::mutex> g(mx); reader = reply; }
    QVector<ThermoInfo> list() override { std::lock_guard<std::mutex> g(mx); return sensors; }
    void set(const QVector<ThermoInfo> &s) { std::lock_guard<std::mutex> g(mx); sensors = s; }
    struct Port : ThermoPort {
        Fake *f; int pid;
        QByteArray ask(const std::atomic_bool &stop) override {
            ++f->asked;
            while (f->hang && !stop) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (f->fail) return {};
            std::lock_guard<std::mutex> g(f->mx);
            if (pid == 0x7403) return QByteArray::fromHex(f->reader);
            return QByteArray::fromHex(pid == 0x7402 ? "800409f202d7a0a4" : "8002190009 2a9a40");
        }
        QByteArray askCorrection(const std::atomic_bool &) override {
            ++f->corrections;
            std::lock_guard<std::mutex> g(f->mx);
            return QByteArray::fromHex(f->correction);
        }
    };
    std::unique_ptr<ThermoPort> open(const ThermoInfo &s, QString *) override {
        ++opened;
        auto p = std::make_unique<Port>();
        p->f = this, p->pid = s.pid;
        return p;
    }
};
ThermoInfo info(int pid, const QString &key, const QString &product) { ThermoInfo i; i.pid = pid; i.key = i.path = key; i.product = product; return i; }

QByteArray fileOf(const QString &p) { QFile f(p); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }
Step eis() { Step s; s.kind = Technique::Eis; s.started = QDateTime(QDate(2026, 1, 2), QTime(3, 4, 5)); return s; }
QVector<Point> spectrum(const QVector<double> &temps) {
    QVector<Point> v;
    for (int k = 0; k < 3; ++k) {
        Point p; p.t = k; p.f = 1000 / (k + 1); p.z = {100, -5}; p.i = 0; p.v = 0;
        if (!temps.isEmpty()) p.temps = {temps[k]};
        v << p;
    }
    return v;
}
}  // namespace

class TestThermometer : public QObject {
    Q_OBJECT
private slots:
    void decoding() {
        auto d = [](int pid, const char *h) { return decodeThermometer(pid, QByteArray::fromHex(h)); };
        QCOMPARE(d(0x7402, "800409f202d7a0a4"), 25.46);
        QCOMPARE(d(0x7401, "80021900092a9a40"), 25.0);
        QCOMPARE(d(0x7401, "8002ff8000000000"), -0.5);
        QVERIFY(std::abs(decodeHumidity(0x7402, QByteArray::fromHex("8004093804e4")) - 41.0) < 1.0);   // 23.60 °C, 1252 ticks
        QVERIFY(std::isnan(decodeHumidity(0x7401, QByteArray::fromHex("8004093804e4"))));
        QVERIFY(std::abs(d(0x7403, "800616500fff0fff") - 22.31) < 0.01);
        QVERIFY(std::isnan(d(0x7401, "80")));
        QVERIFY(std::isnan(d(0x7401, "80027fff")));   // 128 °C
        QVERIFY(std::isnan(d(0x7404, "80021900")));
    }
    void thermocoupleReader() {   // its reading is the box's own temperature: never the cell's, whatever was set
        QCOMPARE(probeValues(0x7403, QByteArray::fromHex("80021900ff380fff")), (QVector<int>{65336, 4095}));
        QVERIFY(probeValues(0x7401, QByteArray::fromHex("80021900ff380fff")).isEmpty());
        auto f = std::make_shared<Fake>();
        f->answer("800219000fff9a40");   // no probe
        f->sensors = {info(0x7403, "t", "TEMPer1F"), info(0x7401, "a", "TEMPer1F")};
        Thermometer t(f, 5);
        t.configure({{QStringLiteral("t"), ThermoConfig{QStringLiteral("chamber"), 0, true, true}}, {QStringLiteral("a"), ThermoConfig{{}, 0, true, true}}});
        t.start();
        QTRY_VERIFY(t.readings().size() == 2 && std::isfinite(t.readings()[0].celsius) && std::isfinite(t.readings()[1].celsius));
        const ThermoReading r = t.readings()[1];   // after the one at the cell
        QCOMPARE(r.info.key, QStringLiteral("t"));
        QVERIFY(!r.atCell);
        QCOMPARE(r.name, QStringLiteral("chamber, internal temperature"));
        QCOMPARE(r.info.model(), QStringLiteral("Thermocouple reader, internal temperature"));
        QCOMPARE(r.probes, (QVector<int>{4095, 39488}));
        QCOMPARE(t.readings().size(), 2);   // a probe that is not connected is no sensor
        t.configure({{QStringLiteral("t"), ThermoConfig{}}, {QStringLiteral("a"), ThermoConfig{}}});
        QCOMPARE(t.readings()[0].info.key, QStringLiteral("a"));   // both in the room: the thermometer is shown first
        // the probe's values are kept with the points and in the log; the set temperature stays the cell's
        SimInstrument cell(SimInstrument::ResistorCell, 1e6);
        WithTemperature inst(cell, [&] { return QVector<TempSensor>{TempSensor{r.info.key, r.name, r.atCell, r.celsius, r.probes}}; });
        Step s = eis();
        s.tempC = 60;
        QVector<Point> pts;
        std::atomic_bool stop{false};
        QString err;
        QVERIFY(inst.run(s, 0, [&](const Point &p) { pts << p; }, stop, &err) && !pts.isEmpty());
        s.sensors = inst.sensors();
        QTemporaryDir dir;
        QVERIFY(writeDta(dir.filePath("a.DTA"), s, pts, "x", 0, {}, "i", &err));
        const Table table = read(dir.filePath("a.DTA")).tables.last();
        QCOMPARE(table.columns.mid(table.columns.size() - 3), (QStringList{"Temp", "Probe1", "Probe2"}));
        QCOMPARE(table.rows.first().last().num, 39488.0);
        QCOMPARE(cellTemperature(loadImpedance(dir.filePath("a.DTA")).meta).celsius, 60.0);
        TemperatureLog(dir.filePath("t.csv")).add(1000000, r.celsius, r.info.key, r.atCell, r.name, r.probes);
        QVERIFY2(fileOf(dir.filePath("t.csv")).trimmed().endsWith(",4095,39488"), fileOf(dir.filePath("t.csv")).constData());
    }
    void probeScale() {
        QVERIFY(std::isnan(probeCelsius(0, 0)));   // 0 °C: below the range
        QCOMPARE(probeCelsius(0, 1), 0.25);
        QCOMPARE(probeCelsius(0, 88), 22.0);
        QCOMPARE(probeCelsius(0, 800), 200.0);
        QCOMPARE(probeCelsius(1, 88), 22.0);
        QCOMPARE(probeCelsius(0, 4091), 1022.75);
        for (int raw : {4092, 4095, 65535, 65336}) QVERIFY(std::isnan(probeCelsius(0, raw)));
        QCOMPARE(probeCelsius(0, 88, 1.5), 23.5);
        QCOMPARE(probeCelsius(0, 88, -2), 20.0);
        QVERIFY(std::isnan(probeCelsius(0, 0, 1.5)) && std::isnan(probeCelsius(0, 4, -2)) && std::isnan(probeCelsius(0, 4095, -2)));
        const auto c = [](const char *hex) { return probeCorrection(0x7403, QByteArray::fromHex(hex)); };
        QCOMPARE(c("8204000600000000"), 1.5);
        QCOMPARE(c("820404f800000000"), -2.0);
        for (const char *no : {"", "820400", "80021606005 80fff", "82040006000000000000"}) QCOMPARE(c(no), 0.0);
        QCOMPARE(probeCorrection(0x7401, QByteArray::fromHex("8204000600000000")), 0.0);
        QVERIFY(std::isnan(decodeThermometer(0x7403, QByteArray::fromHex("8204000600000000"))));   // no temperature
    }
    void probeIsASensor_data() {
        QTest::addColumn<QByteArray>("correction");
        QTest::addColumn<double>("celsius");
        QTest::newRow("+1.5") << QByteArray("8204000600000000") << 23.5;
        QTest::newRow("-2") << QByteArray("820400f800000000") << 20.0;
        QTest::newRow("no reply") << QByteArray() << 22.0;
    }
    void probeIsASensor() {   // at the cell, before a thermometer in the room; pulled out in a run: no value from then on
        QFETCH(QByteArray, correction);
        QFETCH(double, celsius);
        auto f = std::make_shared<Fake>();
        f->sensors = {info(0x7401, "7401@2", "TEMPer1F"), info(0x7403, "7403@1-7.2", "TEMPer1F")};
        f->correction = correction;
        f->answer("8002190000580fff");
        QTemporaryDir dir;
        auto log = std::make_shared<TemperatureLog>(dir.filePath("t.csv"));
        std::atomic<qint64> ms{0};
        Thermometer t(f, 5);
        t.start([&](qint64, const ThermoReading &r) {   // (four a minute are kept: as if one a minute came)
            log->add(ms += 60000, r.celsius, r.info.key, r.atCell, r.name, r.probes);
        });
        QTRY_COMPARE(t.readings().size(), 3);
        const QString key = QStringLiteral("7403@1-7.2#1");
        ThermoReading r = t.readings()[0];
        QCOMPARE(r.info.key, key);
        QCOMPARE(r.info.port(), QStringLiteral("1-7.2"));
        QCOMPARE(r.name, QStringLiteral("Thermocouple"));
        QVERIFY(r.atCell && !r.info.internal() && r.probes.isEmpty());
        QCOMPARE(r.celsius, celsius);
        QVERIFY(t.readings()[2].info.internal() && !t.readings()[2].atCell);
        QCOMPARE(t.readings()[2].celsius, 25.0);
        QCOMPARE(t.readings()[2].probes, (QVector<int>{88, 4095}));
        QCOMPARE(int(f->corrections), correction.isEmpty() ? 2 : 1);   // once per opening

        // a step with it: the first column, the cell's temperature; pulled out half-way
        SimInstrument cell(SimInstrument::ResistorCell, 1e6);
        WithTemperature inst(cell, [&] {
            QVector<TempSensor> v;
            for (const ThermoReading &q : t.readings()) v << TempSensor{q.info.key, q.name, q.atCell, q.celsius, q.probes, q.info.internal()};
            return v;
        });
        Step s = eis();
        s.tempC = 60;
        QVector<Point> pts;
        std::atomic_bool stop{false};
        QString err;
        QVERIFY(inst.run(s, 0, [&](const Point &p) {
            pts << p;
            if (pts.size() != 3) return;
            f->answer("800219000fff0fff");
            QElapsedTimer limit;
            limit.start();
            while (std::isfinite(t.readings()[0].celsius) && limit.elapsed() < 5000) QThread::msleep(2);
        }, stop, &err) && pts.size() > 4);
        s.sensors = inst.sensors();
        QVERIFY(writeDta(dir.filePath("a.DTA"), s, pts, "x", 0, {}, "i", &err));
        const Table table = read(dir.filePath("a.DTA")).tables.last();
        QCOMPARE(table.columns.mid(table.columns.size() - 5), (QStringList{"Temp", "Temp2", "Temp3", "Probe1", "Probe2"}));
        QCOMPARE(table.rows[2][table.columns.indexOf("Temp")].num, celsius);
        QCOMPARE(table.rows[3][table.columns.indexOf("Temp")].num, kNoTemp);
        QCOMPARE(table.rows[3][table.columns.indexOf("Temp3")].num, 25.0);
        const CellTemperature ct = cellTemperature(loadImpedance(dir.filePath("a.DTA")).meta);
        QCOMPARE(ct.source, CellTemperature::Cell);
        QCOMPARE(ct.celsius, celsius);

        r = t.readings()[0];   // still a sensor, without a value
        QCOMPARE(r.info.key, key);
        QVERIFY(std::isnan(r.celsius));
        // the cycler's records take it, too, not the thermometer in the room
        const TemperatureLog::Series kept = log->best({60000.0 * 2, 60000.0 * 3}, 600000);
        QVERIFY(kept.found > 0 && kept.atCell);
        QCOMPARE(kept.key, key);
        // connected again; name, offset, place and use as set
        f->answer("8002190000580320");   // input 2: 200 °C
        t.configure({{key, ThermoConfig{QStringLiteral("chamber"), 0.5, false, true}}});
        QTRY_COMPARE(t.readings().size(), 4);
        QHash<QString, ThermoReading> by;
        for (const auto &q : t.readings()) by[q.name] = q;
        QTRY_COMPARE(t.readings().last().probes, (QVector<int>{88, 800}));
        QVERIFY(by.contains("chamber") && !by["chamber"].atCell);
        QCOMPARE(by["chamber"].celsius, celsius + 0.5);
        QVERIFY(by["Thermocouple, input 2"].atCell);
        QCOMPARE(by["Thermocouple, input 2"].celsius, celsius + 178);
        // in the file of the readings: with its place and key
        QVERIFY(fileOf(dir.filePath("t.csv")).contains(QStringLiteral(",%1,cell,Thermocouple,7403@1-7.2#1,,").arg(celsius, 0, 'f', 2).toUtf8()));
    }
    void onlyKnownNames() {
        for (const char *yes : {"TEMPer1F", "temperhum", "TEMPERHUM_V4.1", "PCsensor TEMPer2", "TH1000isoC", "th1000ISO", "RDing TEMPer1F_V1.3"})
            QVERIFY2(isThermometer(0x7403, QString::fromLatin1(yes)), yes);
        const QStringList no = {"", " ", "FootSwitch", "RDing FootSwitch1F1.", "TEMPer FootSwitch", "Pedal", "USB Keyboard", "HID 0c45:7403", "ATTEMPERED", "TH100"};
        auto f = std::make_shared<Fake>();
        int k = 0;
        for (const QString &n : no)
            for (int pid : {0x7401, 0x7402, 0x7403}) {
                QVERIFY2(!isThermometer(pid, n), qPrintable(n));
                f->sensors << info(pid, QString::number(k++), n);
            }
        QVERIFY(!isThermometer(0x7404, QStringLiteral("TEMPer1F")));
        f->sensors << info(0x7403, "t", "TEMPer1F");
        Thermometer t(f, 5);
        t.start();
        QTRY_VERIFY(f->asked > 3);
        QCOMPARE(t.readings().size(), 1);
        QCOMPARE(t.readings()[0].info.key, QStringLiteral("t"));
        QCOMPARE(int(f->opened), 1);   // the others never opened, so never written to
    }
    void pulledOutAndBack() {
        auto f = std::make_shared<Fake>();
        const auto a = info(0x7401, "a", "TEMPer1F"), b = info(0x7402, "b", "TEMPer1F");
        f->sensors = {a, b};
        Thermometer t(f, 5);
        t.configure({{QStringLiteral("b"), ThermoConfig{QStringLiteral("chamber"), 1.0, true, true}}});
        t.start();
        QTRY_VERIFY(t.readings().size() == 2 && std::isfinite(t.readings()[1].celsius));
        QCOMPARE(t.readings()[0].name, QStringLiteral("chamber"));   // the one at the cell first
        QVERIFY(std::abs(t.readings()[0].celsius - 26.46) < 1e-9);
        QCOMPARE(t.readings()[1].celsius, 25.0);
        f->set({a});
        QTRY_COMPARE(t.readings().size(), 1);
        f->set({a, b});
        QTRY_VERIFY(t.readings().size() == 2 && std::isfinite(t.readings()[0].celsius));
    }
    void failedReadingIsNone() {   // the old one is not repeated; the next good one counts again
        auto f = std::make_shared<Fake>();
        f->sensors = {info(0x7401, "a", "TEMPer1F")};
        Thermometer t(f, 5);
        t.start();
        QTRY_VERIFY(t.readings().size() == 1 && std::isfinite(t.readings()[0].celsius));
        f->fail = true;
        QTRY_VERIFY_WITH_TIMEOUT(std::isnan(t.readings()[0].celsius) && t.readings()[0].probes.isEmpty(), 1000);
        f->fail = false;
        QTRY_COMPARE(t.readings()[0].celsius, 25.0);
        f->set({});
        QTRY_VERIFY_WITH_TIMEOUT(t.readings().isEmpty(), 1000);
    }
    void hangingSensorDelaysNobody() {
        auto f = std::make_shared<Fake>();
        f->hang = true;
        f->sensors = {info(0x7401, "a", "TEMPer1F")};
        QElapsedTimer e;
        {
            Thermometer t(f, 5);
            t.start();
            QTRY_VERIFY(f->asked > 0);
            e.start();
            QCOMPARE(t.readings().size(), 1);
            QVERIFY(std::isnan(t.readings()[0].celsius));
        }
        QVERIFY(e.elapsed() < 200);
        QTest::qWait(50);   // (its thread sees the end)
    }
    void files() {
        QTemporaryDir dir;
        QString err;
        Step s = eis();
        QVERIFY(writeDta(dir.filePath("a.DTA"), s, spectrum({}), "x", 0, {}, "i", &err));
        // a sensor listed, but without a reading: the same file, byte for byte
        s.sensors = {TempSensor{"k", "air", false, kNaN}};
        QVERIFY(writeDta(dir.filePath("b.DTA"), s, spectrum({}), "x", 0, {}, "i", &err));
        QCOMPARE(fileOf(dir.filePath("a.DTA")), fileOf(dir.filePath("b.DTA")));
        QVERIFY(!fileOf(dir.filePath("a.DTA")).contains("Temp"));
        QVERIFY(writeDta(dir.filePath("c.DTA"), s, spectrum({21, kNaN, 23}), "x", 0, {}, "i", &err));
        const DtaFile d = read(dir.filePath("c.DTA"));
        QCOMPARE(d.tables.first().columns.last(), QStringLiteral("Temp"));
        QCOMPARE(d.tables.first().units.last(), QStringLiteral("deg C"));
        QCOMPARE(d.tables.first().rows[2].last().num, 23.0);
        const Meta m = loadImpedance(dir.filePath("c.DTA")).meta;
        QCOMPARE(m.setting("TEMPMEAN"), 22.0);
        QCOMPARE(m.setting("TEMPMIN"), 21.0);
        QCOMPARE(m.setting("TEMPMAX"), 23.0);
        // two sensors: the one at the cell comes first, both with their names
        s.sensors << TempSensor{"q", "chamber", true, kNaN};
        QVector<Point> p = spectrum({21, 21, 21});
        for (Point &x : p) x.temps << 60;
        QVERIFY(writeDta(dir.filePath("d.DTA"), s, p, "x", 0, {}, "i", &err));
        const DtaFile two = read(dir.filePath("d.DTA"));
        QCOMPARE(two.setting("TEMPSENSOR")->values.first().text, QStringLiteral("chamber"));
        QCOMPARE(two.setting("TEMP2SENSOR")->values.first().text, QStringLiteral("air"));
        QCOMPARE(two.tables.first().rows[0].last().num, 21.0);
    }
    void missingReadingsAreNumbers() {   // no "nan" in the file: other readers expect numbers
        QTemporaryDir dir;
        QString err;
        for (const Technique k : {Technique::Eis, Technique::Hold, Technique::Ocp}) {
            Step s = eis();
            s.kind = k;
            s.sensors = {TempSensor{"k", "reader", false, kNaN}};
            QVector<Point> p = spectrum({21, kNaN, 23});
            p[0].probes = {{0, -200}}, p[2].probes = {{7, 4095}};
            const QString path = dir.filePath("m.DTA");
            QVERIFY(writeDta(path, s, p, "x", 0, {}, "i", &err));
            const DtaFile d = read(path);
            const Table &t = d.tables.last();
            const int at = int(t.columns.indexOf(QStringLiteral("Temp")));
            QVERIFY(at > 0 && t.rows.size() == 3);
            for (const Row &row : t.rows)
                for (int c = at; c < at + 3; ++c) QVERIFY2(row[c].isNum && std::isfinite(row[c].num), qPrintable(row[c].text));
            QCOMPARE(t.rows[1][at].num, -328.0);
            QCOMPARE(t.rows[0][at + 1].num, 0.0);        // a value as sent
            QVERIFY(t.rows[1][at + 1].num < -32768 && t.rows[1][at + 2].num < -32768);   // none a reader can send
            const auto c = temperatureCurves(d);
            QCOMPARE(c.size(), 1);
            QCOMPARE(c[0].points.size(), 2);
            QCOMPARE(c[0].total, 3);
            QCOMPARE(c[0].mean, 22.0);
        }
    }
    void curves() {
        for (const char *none : {"ocp_data.dta", "ccd_charge_data.dta", "squarewave_data.dta", "cv_data.dta"})   // no sensor was connected
            QVERIFY2(temperatureCurves(QStringLiteral(TEST_DATA "/") + QString::fromLatin1(none)).isEmpty(), none);
        QTemporaryDir dir;
        QString err;
        Step s = eis();
        s.sensors = {TempSensor{"k", "air", false, kNaN}, TempSensor{"q", "chamber", true, kNaN}};
        QVector<Point> p = spectrum({21, kNaN, 23});
        for (Point &x : p) x.temps << 60;
        QVERIFY(writeDta(dir.filePath("a.DTA"), s, p, "x", 0, {}, "i", &err));
        const auto v = temperatureCurves(dir.filePath("a.DTA"));
        QCOMPARE(v.size(), 2);
        QCOMPARE(v[0].name(), QStringLiteral("chamber, at the cell"));
        QCOMPARE(v[1].name(), QStringLiteral("air, room"));
        QCOMPARE(v[1].points.size(), 2);   // no gap filled in
        QCOMPARE(v[1].numbers(), QStringLiteral("22.0 °C (21.0 to 23.0), readings at 2 of 3 points"));
        QCOMPARE(v[0].numbers(), QStringLiteral("60.0 °C (60.0 to 60.0)"));
        // a vendor file with a sensor: no place, no name
        const QString own = QStringLiteral("EXPLAIN\r\nTAG\tCORPOT\r\nCURVE\tTABLE\r\n\tPt\tT\tVf\tTemp\r\n\t#\ts\tV\tdeg C\r\n\t0\t1\t0.1\t25.0\r\n\t1\t2\t0.1\t26.0\r\n");
        const auto w = temperatureCurves(parse(own, "own.DTA"));
        QCOMPARE(w.size(), 1);
        QVERIFY(w[0].name().isEmpty());
        QCOMPARE(w[0].mean, 25.5);
    }
    void oneNumber() {   // header, plot, findings and the conductivity's temperature: the same digits
        QTemporaryDir dir;
        QString err;
        Step s = eis();
        s.tempC = 60;
        s.sensors = {TempSensor{"q", "chamber", true, kNaN}};
        const QString path = dir.filePath("s.DTA");
        for (const QVector<double> &t : {QVector<double>{54.249, 54.249, 54.249}, {54.2, 54.3, 54.25}, {54.2549, 54.2451, 54.2449}, {-0.04, -0.05, -0.06}}) {
            QVERIFY(writeDta(path, s, spectrum(t), "x", 0, {}, "i", &err));
            const TemperatureCurve c = temperatureCurves(read(path)).first();
            const DtaFile d = read(path);
            QCOMPARE(d.setting("TEMPMEAN")->values.first().num, c.mean);
            const Meta m = loadImpedance(path).meta;
            QCOMPARE(cellTemperature(m).mean, c.mean);
            QCOMPARE(temperatureOf(m), c.mean);
            const QString shown = temperatureText(c.mean);
            QVERIFY2(c.numbers().startsWith(shown + " ("), qPrintable(c.numbers()));
            QCOMPARE(cellTemperature(m).text(), QString("Set 60 °C, measured %1 at the cell.").arg(shown));
            QCOMPARE(cellTemperature(m).text(true), QString("Set 60 °C, measured %1 at the cell. Measured value used.").arg(shown));
        }
        // a header that says something else than its column: the column counts, everywhere
        QByteArray b = fileOf(path);
        b.replace("TEMPMEAN\tQUANT\t-5.00000E-02", "TEMPMEAN\tQUANT\t7.00000E+01");
        QVERIFY(b.contains("7.00000E+01"));
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write(b) == b.size());
        f.close();
        QCOMPARE(temperatureOf(loadImpedance(path).meta), -0.05);
    }
    void cellTemperatureRule_data() {
        QTest::addColumn<QString>("place");   // empty: no sensor
        QTest::addColumn<double>("set");
        QTest::addColumn<double>("want");
        QTest::addColumn<QString>("text");
        QTest::newRow("at the cell, set") << "cell" << 60.0 << 54.2 << "Set 60 °C, measured 54.2 °C at the cell.";
        QTest::newRow("at the cell, close") << "cell" << 55.0 << 54.2 << "measured at the cell";
        QTest::newRow("at the cell, not set") << "cell" << double(kNaN) << 54.2 << "measured at the cell";
        QTest::newRow("room, set") << "room" << 60.0 << 60.0 << "set";
        QTest::newRow("room, not set") << "room" << double(kNaN) << 54.2 << "room";
        QTest::newRow("no sensor, set") << "" << 60.0 << 60.0 << "set";
        QTest::newRow("no sensor, not set") << "" << double(kNaN) << double(kNaN) << "";
    }
    void cellTemperatureRule() {
        QFETCH(QString, place); QFETCH(double, set); QFETCH(double, want); QFETCH(QString, text);
        QTemporaryDir dir;
        Step s = eis();
        s.tempC = set;
        if (!place.isEmpty()) s.sensors = {TempSensor{"k", "t", place == QLatin1String("cell"), kNaN}};
        QString err;
        QVERIFY(writeDta(dir.filePath("s.DTA"), s, spectrum(place.isEmpty() ? QVector<double>{} : QVector<double>{54.2, 54.2, 54.2}), "x", 0, {}, "i", &err));
        const CellTemperature c = cellTemperature(loadImpedance(dir.filePath("s.DTA")).meta);
        QVERIFY(std::isnan(want) ? std::isnan(c.celsius) : std::abs(c.celsius - want) < 1e-6);
        QVERIFY(std::isnan(set) ? std::isnan(c.set) : c.set == set);   // what was set stays
        QCOMPARE(c.text(), text);
    }
    void roomTemperatureIsSaid() {   // the conductivity's temperature, when it is not the cell's
        QTemporaryDir dir;
        QString err;
        const auto said = [&](bool atCell, bool internal, double set, double typed) {
            Step s = eis();
            s.tempC = set;
            s.sensors = {TempSensor{"k", "t", atCell, kNaN, {}, internal}};
            if (!writeDta(dir.filePath("r.DTA"), s, spectrum({21, 21, 21}), "x", 0, {}, "i", &err)) return err;
            ArrheniusInput in;
            in.spectra = {loadImpedance(dir.filePath("r.DTA"))};
            in.tempC = {typed};
            QStringList v;
            ArrheniusDetail d;
            for (const Finding &f : conductivityTemperature(in, &d).findings)
                if (f.text.contains(QLatin1String("emperature")) && !f.text.contains(QLatin1String("three or more"))) v << f.text + QLatin1Char('|') + f.advice;
            return QStringLiteral("%1 %2").arg(d.tK.value(0) - 273.15, 0, 'f', 1).arg(v.join(QLatin1Char(' ')));
        };
        QCOMPARE(said(false, false, kNaN, kNaN), QStringLiteral("21.0 Room temperature used, not the cell's.|Set the cell temperature."));
        QCOMPARE(said(false, false, 60, kNaN), QStringLiteral("60.0 "));
        QCOMPARE(said(false, false, kNaN, 40), QStringLiteral("40.0 "));
        QCOMPARE(said(true, false, kNaN, kNaN), QStringLiteral("21.0 "));
        QCOMPARE(said(false, true, 60, kNaN), QStringLiteral("60.0 "));
        QVERIFY2(said(false, true, kNaN, kNaN).startsWith(QLatin1String("nan ")), qPrintable(said(false, true, kNaN, kNaN)));   // inside the reader's box
    }
    void partlyCovered() {
        QTemporaryDir dir;
        QString err;
        Step s = eis();
        s.sensors = {TempSensor{"q", "chamber", true, kNaN}};
        const auto text = [&](double set, bool cell) {
            s.tempC = set, s.sensors[0].atCell = cell;
            return writeDta(dir.filePath("a.DTA"), s, spectrum({54, kNaN, kNaN}), "x", 0, {}, "i", &err)
                       ? cellTemperature(loadImpedance(dir.filePath("a.DTA")).meta).text() : err;
        };
        QCOMPARE(text(60, true), QStringLiteral("Set 60 °C, measured 54.0 °C at the cell, readings at 1 of 3 points."));
        QCOMPARE(text(54, true), QStringLiteral("measured at the cell, readings at 1 of 3 points"));
        QCOMPARE(text(kNaN, false), QStringLiteral("room, readings at 1 of 3 points"));
        QCOMPARE(text(60, false), QStringLiteral("set"));
        QCOMPARE(coverageText(90, 100), QString());
        QCOMPARE(coverageText(89, 100, "records"), QStringLiteral(", readings at 89 of 100 records"));
    }
    void placeCorrected() {   // while a step runs: one series, at the place set last
        SimInstrument cell(SimInstrument::ResistorCell, 1e6);
        int n = 0;
        WithTemperature inst(cell, [&] { return QVector<TempSensor>{TempSensor{"k", "chamber", ++n > 3, 54}}; });
        std::atomic_bool stop{false};
        QString err;
        QVector<Point> pts;
        QVERIFY(inst.run(eis(), 0, [&](const Point &p) { pts << p; }, stop, &err));
        QVERIFY(n > 4);
        QCOMPARE(inst.sensors().size(), 1);
        QVERIFY(inst.sensors()[0].atCell);
        QCOMPARE(pts.last().temps.size(), 1);
    }
    void readOnce() {   // curves and the cell's temperature of a file come from one reading, until the file changes
        QTemporaryDir dir;
        QString err;
        Step s = eis();
        s.tempC = 60;
        s.sensors = {TempSensor{"q", "chamber", true, kNaN}};
        const QString path = dir.filePath("a.DTA");
        QVERIFY(writeDta(path, s, spectrum({54, 54, 54}), "x", 0, {}, "i", &err));
        const QDateTime at = QFileInfo(path).lastModified();
        QCOMPARE(temperatureCurves(path).size(), 1);
        const auto fill = [&](const QDateTime &t) {   // the same length and, for the first, the same time: not read again
            const qint64 n = QFileInfo(path).size();
            QFile f(path);
            return f.open(QIODevice::ReadWrite) && f.write(QByteArray(int(n), ' ')) == n && f.flush() && f.setFileTime(t, QFileDevice::FileModificationTime);
        };
        QVERIFY(fill(at));
        QCOMPARE(cellTemperature(path).text(), QStringLiteral("Set 60 °C, measured 54.0 °C at the cell."));
        QVERIFY(fill(at.addSecs(5)));
        QVERIFY(cellTemperature(path).source == CellTemperature::None);
    }
    void vendorFile() {   // a vendor file's own Temp column says nothing about a place: no measured mean, as before
        const DtaFile d = read(QStringLiteral(TEST_DATA "/ocp_data.dta"));
        QVERIFY(d.tables.first().columns.contains(QStringLiteral("Temp")));
        QVERIFY(!d.setting("TEMPMEAN"));
    }
    void cyclerRecords() {
        BtsSimOptions o;
        o.channels = 1, o.cycles = 1, o.stopChannel = 0;
        const QByteArray cap = simulatedBtsCapture(o);
        auto run = [&](std::shared_ptr<TemperatureLog> log, bool room, bool cell) {
            BtsListener l;
            l.setTemperatures(log);
            PcapReader r;
            QString err;
            r.openData(cap, &err);
            CapturedPacket p;
            while (r.next(&p)) {
                if (room) log->add(qint64(p.time * 1000), 21, "k1", false, "air");
                if (cell) log->add(qint64(p.time * 1000), 45, "k2", true, "chamber");
                l.add(p);
            }
            return l.data(o.testKey(1));
        };
        const CyclerData none = run(std::make_shared<TemperatureLog>(), false, false);
        QVERIFY(none.size() > 10);
        QVERIFY(none.temp.isEmpty());
        const CyclerData air = run(std::make_shared<TemperatureLog>(), true, false);
        QCOMPARE(air.temp.size(), air.size());
        QCOMPARE(air.temp.last(), 21.0);
        QCOMPARE(air.tempPlace, QStringLiteral("room"));
        const CyclerData both = run(std::make_shared<TemperatureLog>(), true, true);
        QCOMPARE(both.temp.last(), 45.0);
        QCOMPARE(both.tempPlace, QStringLiteral("cell"));
        QTemporaryDir dir;
        QString err;
        CyclerData back;
        QVERIFY(writeCyclerCsv(dir.filePath("c.csv"), both, &err) && readCyclerCsv(dir.filePath("c.csv"), &back, &err));
        QCOMPARE(back.temp, both.temp);
        QCOMPARE(back.tempPlace, QStringLiteral("cell"));
        QCOMPARE(back.tempSensor, QStringLiteral("chamber"));
        QVERIFY(writeCyclerCsv(dir.filePath("n.csv"), none, &err));
        QVERIFY(!fileOf(dir.filePath("n.csv")).toLower().contains("temperature"));
    }
    void endedAndResumed() {   // the program ended in the middle of a test and started again
        BtsSimOptions o;
        o.channels = 1, o.cycles = 1, o.stopChannel = 0;
        const QByteArray cap = simulatedBtsCapture(o);
        QTemporaryDir dir;
        const QString path = dir.filePath("temperature.csv");
        QVector<CapturedPacket> packets;
        PcapReader r;
        QString err;
        r.openData(cap, &err);
        for (CapturedPacket p; r.next(&p);) packets << p;
        BtsListener whole;   // what the cycler's own file will hold
        for (const auto &p : packets) whole.add(p);
        CyclerData file = whole.data(o.testKey(1));
        const int n = file.size();
        QVERIFY(n > 10 && file.atMs.size() == n && file.atMs.first() > 0);
        file.path = QStringLiteral("own.ndax");
        const QDateTime started = file.started;
        const auto listen = [&](BtsListener &l, const std::shared_ptr<TemperatureLog> &log, qsizetype from, qsizetype to, double c) {
            l.setTemperatures(log);
            for (qsizetype k = from; k < to; ++k) log->add(qint64(packets[k].time * 1000), c, "k1", true, "chamber"), l.add(packets[k]);
        };
        const qsizetype half = packets.size() / 2;
        int before = 0;
        {
            BtsListener l;
            listen(l, std::make_shared<TemperatureLog>(path), 0, half, 45);
            before = l.data(o.testKey(1)).size();
            QVERIFY(before > 3 && before < n - 3);
        }
        for (const qint64 shift : {qint64(0), qint64(3600000)}) {   // the file's times an hour off: the records in both tell
            CyclerData f = file;
            for (qint64 &ms : f.atMs) ms += shift;
            const QString resumed = dir.filePath(QStringLiteral("r%1.csv").arg(shift));
            QVERIFY(QFile::copy(path, resumed));
            BtsListener l;
            listen(l, std::make_shared<TemperatureLog>(resumed), half, packets.size(), 50);
            const CyclerData alone = l.data(o.testKey(1));
            QVERIFY(alone.size() < n);
            QVERIFY(l.mergeInto(o.testKey(1), f));
            const CyclerData d = l.data(o.testKey(1));
            QCOMPARE(d.size(), n);
            QCOMPARE(d.temp.size(), n);
            QVERIFY(std::all_of(d.temp.begin(), d.temp.end(), [](double x) { return std::isfinite(x); }));
            QCOMPARE(d.temp.first(), 45.0);
            QCOMPARE(d.temp.last(), 50.0);
            QCOMPARE(d.started, started);   // from the first record, no longer from the first one heard
        }
    }
    void clocksDiffer_data() {
        QTest::addColumn<int>("offMin");      // the computer's clock before the cycler's
        QTest::addColumn<int>("fileMin");     // the file's before the cycler's
        QTest::addColumn<int>("setMin");      // the computer's clock is set by this in the middle
        QTest::addColumn<int>("fileSetMin");  // the file's clock was set by this in its middle
        QTest::addColumn<bool>("overlap");
        QTest::addColumn<int>("want");        // the file's records: 1 all with a temperature, 0 none, 2 none or the right one
        QTest::newRow("file by the cycler's clock") << 37 << 0 << 0 << 0 << false << 1;
        QTest::newRow("file by the computer's clock") << 37 << 37 << 0 << 0 << false << 1;
        QTest::newRow("computer's clock, behind") << -37 << -37 << 0 << 0 << false << 1;
        QTest::newRow("file by neither") << 37 << 60 << 0 << 0 << false << 0;
        QTest::newRow("neither, records in both") << 37 << 60 << 0 << 0 << true << 1;
        QTest::newRow("file's hour set back") << 37 << 0 << 0 << -60 << true << 2;
        QTest::newRow("file's hour set forward") << 37 << 0 << 0 << 60 << false << 2;
        QTest::newRow("computer set forward") << 0 << 0 << 37 << 0 << true << 2;
        QTest::newRow("computer set back") << 0 << 0 << -37 << 0 << true << 2;
    }
    void clocksDiffer() {   // the right temperature, or none
        QFETCH(int, offMin); QFETCH(int, fileMin); QFETCH(int, setMin); QFETCH(int, fileSetMin); QFETCH(bool, overlap); QFETCH(int, want);
        BtsSimOptions o;
        o.channels = 1, o.cycles = 1, o.stopChannel = 0;
        QVector<CapturedPacket> packets;
        PcapReader r;
        QString err;
        r.openData(simulatedBtsCapture(o), &err);
        for (CapturedPacket p; r.next(&p);) packets << p;
        const qsizetype half = packets.size() / 2;
        // steps from 60 to 25, 40 and 55 °C
        const auto celsius = [&](qsizetype k) { return k < half / 2 ? 60.0 : k < half * 5 / 4 ? 25.0 : k < half * 3 / 2 ? 40.0 : 55.0; };
        BtsListener plain;
        auto right = std::make_shared<TemperatureLog>();
        plain.setTemperatures(right);
        for (qsizetype k = 0; k < packets.size(); ++k) right->add(qint64(packets[k].time * 1000), celsius(k), "k1", true, "chamber"), plain.add(packets[k]);
        CyclerData file = plain.data(o.testKey(1));
        const QVector<double> truth = file.temp;
        QCOMPARE(truth.first(), 60.0);
        QCOMPARE(truth.last(), 55.0);
        const int n = file.size();
        file.temp.clear(), file.tempPlace.clear(), file.tempSensor.clear();

        BtsListener l;
        auto log = std::make_shared<TemperatureLog>();
        l.setTemperatures(log);
        for (qsizetype k = 0; k < packets.size(); ++k) {
            CapturedPacket p = packets[k];
            p.time += offMin * 60 + (k >= half * 3 / 2 ? setMin * 60 : 0);
            log->add(qint64(p.time * 1000), celsius(k), "k1", true, "chamber");
            if (k >= half) l.add(p);
        }
        const int from = n - l.data(o.testKey(1)).size(), size = overlap ? n : from;
        QVERIFY(from > 3 && from < n - 3);
        for (int j = 0; j < n; ++j) file.atMs[j] += (fileMin + (j >= from / 2 ? fileSetMin : 0)) * 60000LL;
        const auto cut = [size](auto &v) { v.resize(size); };
        cut(file.seq), cut(file.atMs), cut(file.cycle), cut(file.step), cut(file.stepCount), cut(file.kind), cut(file.t), cut(file.stepT), cut(file.v);
        cut(file.i), cut(file.qCharge), cut(file.qDischarge), cut(file.eCharge), cut(file.eDischarge);
        file.path = QStringLiteral("own.ndax");
        QVERIFY(l.mergeInto(o.testKey(1), file, true));
        const CyclerData d = l.data(o.testKey(1));
        QCOMPARE(d.size(), n);
        QCOMPARE(d.v, plain.data(o.testKey(1)).v);   // the measured points: the same
        QCOMPARE(d.temp.size(), n);
        int found = 0, live = 0;
        for (int j = 0; j < n; ++j) {
            if (std::isnan(d.temp[j])) continue;
            QVERIFY2(d.temp[j] == truth[j], qPrintable(QStringLiteral("record %1 of %2, from %3: %4, right %5").arg(j).arg(n).arg(from).arg(d.temp[j]).arg(truth[j])));
            ++(j < from ? found : live);
        }
        QVERIFY(live > 0);
        if (want == 1) QCOMPARE(found, from);
        if (want == 0) QCOMPARE(found, 0);
        if (!setMin) QCOMPARE(live, n - from);
    }
    void fileTemperaturesStay() {
        BtsSimOptions o;
        o.channels = 1, o.cycles = 1, o.stopChannel = 0;
        auto log = std::make_shared<TemperatureLog>();
        BtsListener l;
        l.setTemperatures(log);
        PcapReader r;
        QString err;
        r.openData(simulatedBtsCapture(o), &err);
        CapturedPacket p;
        while (r.next(&p)) log->add(qint64(p.time * 1000), 21), l.add(p);
        CyclerData f = l.data(o.testKey(1));
        f.path = QStringLiteral("own.ndax");
        f.temp.fill(30);
        QVERIFY(l.mergeInto(o.testKey(1), f));
        QCOMPARE(l.data(o.testKey(1)).temp.first(), 30.0);
        QVERIFY(l.data(o.testKey(1)).tempPlace.isEmpty());
    }
    void cyclerColumn_data() {   // what a file without a sensor holds is no temperature
        QTest::addColumn<QVector<double>>("held");
        QTest::addColumn<QString>("place");
        QTest::addColumn<QVector<double>>("want");
        const double n = kNaN;
        using V = QVector<double>;
        QTest::newRow("sensor") << V{25, 26, 27, 28} << "" << V{25, 26, 27, 28};
        QTest::newRow("-328") << V{-328, -328, -328, -328} << "" << V{};
        QTest::newRow("largest number") << V{3276.7, 3276.7, 3276.7, 3276.7} << "" << V{};
        QTest::newRow("-0.01") << V{-0.01, -0.01, -0.01, -0.01} << "" << V{};
        QTest::newRow("no value") << V{n, n, n, n} << "" << V{};
        QTest::newRow("sensor off at the start") << V{-328, 25, 26, 27} << "" << V{n, 25, 26, 27};
        QTest::newRow("through 0") << V{-0.01, 0, 1, 2} << "" << V{-0.01, 0, 1, 2};
        QTest::newRow("ours at 0") << V{0, 0, 0, 0} << "cell" << V{0, 0, 0, 0};
    }
    void cyclerColumn() {
        QFETCH(QVector<double>, held); QFETCH(QString, place); QFETCH(QVector<double>, want);
        CyclerData d;
        d.t = d.v = d.i = d.stepT = d.qCharge = d.qDischarge = d.eCharge = d.eDischarge = {0, 1, 2, 3};
        d.cycle = d.step = d.stepCount = {1, 1, 2, 2};
        d.kind.fill(CycStep::Rest, 4);
        d.temp = held, d.tempPlace = place;
        QTemporaryDir dir;
        QString err;
        CyclerData back;
        QVERIFY2(writeCyclerCsv(dir.filePath("c.csv"), d, &err) && readCyclerCsv(dir.filePath("c.csv"), &back, &err), qPrintable(err));
        QCOMPARE(back.temp.size(), want.size());
        for (int k = 0; k < want.size(); ++k) QVERIFY(back.temp[k] == want[k] || (std::isnan(back.temp[k]) && std::isnan(want[k])));
        const auto c = cycleTemperatures(back);
        QCOMPARE(c.size(), want.isEmpty() ? 0 : 2);
        if (want.size() && want[3] == 28) {
            QCOMPARE(c[1].cycle, 2);
            QCOMPARE(c[1].t.mean, 27.5);
            QCOMPARE(c[0].t.lowest, 25.0);
            QCOMPARE(c[0].t.highest, 26.0);
        }
    }
    void logByTime() {
        QTemporaryDir dir;
        const QString path = dir.filePath("sub/temperature.csv");
        {
            TemperatureLog l(path);
            l.add(1000000, 20, "k1", false, "air, left");
            l.add(1005000, 99, "k1", false, "air, left");   // too soon after the last
            l.add(1100000, 22, "k1", false, "air, left");
        }
        TemperatureLog l(path);
        const auto s = l.best({1040000, 1060000, 1161000, kNaN});
        QCOMPARE(s.name, QStringLiteral("air left"));
        QCOMPARE(s.key, QStringLiteral("k1"));
        QCOMPARE(s.found, 2);
        QCOMPARE(s.celsius.first(), 20.0);
        QCOMPARE(s.celsius[1], 22.0);
        QVERIFY(std::isnan(s.celsius[2]) && std::isnan(s.celsius[3]));   // more than a minute away; no time
    }
    void humidityInTheLog() {   // the last column, only once a sensor has it; a log of an older version goes on
        QTemporaryDir dir;
        const QString path = dir.filePath("temperature.csv");
        const auto lines = [&] { return fileOf(path).trimmed().split('\n'); };
        TemperatureLog(path).add(1000000, 20, "k1", false, "air");
        QVERIFY(lines()[0].endsWith("Probe 2 as sent") && lines()[1].endsWith("air,k1,,"));
        QCOMPARE(TemperatureLog(path).humidity({1000000}).found, 0);
        TemperatureLog(path).add(1100000, 21, "k2", false, "hum", {}, 43.21);
        TemperatureLog(path).add(1200000, 22, "k1", false, "air");
        QCOMPARE(lines().size(), 4);
        QVERIFY2(lines()[0].endsWith("Probe 2 as sent,Humidity (%RH)"), lines()[0].constData());
        QVERIFY(lines()[1].endsWith("air,k1,,,") && lines()[2].endsWith("hum,k2,,,43.2") && lines()[3].endsWith("air,k1,,,"));
        TemperatureLog l(path);
        const auto h = l.humidity({1000000, 1100000, 1200000});
        QCOMPARE(h.name, QStringLiteral("hum"));
        QCOMPARE(h.found, 1);
        QCOMPARE(h.celsius[1], 43.2);
        QVERIFY(std::isnan(h.celsius[0]));
        QCOMPARE(l.best({1000000, 1200000}).celsius, (QVector<double>{20, 22}));
        const QString fresh = dir.filePath("new.csv");
        TemperatureLog(fresh).add(1000000, 20, "k2", false, "hum", {}, 50);
        QCOMPARE(fileOf(fresh).count("Humidity"), 1);
    }
    void humidityInTheRecords() {   // both programs' files and what is exported; without it no column
        QTemporaryDir dir;
        QString err;
        for (const bool has : {true, false}) {
            SimInstrument cell(SimInstrument::ResistorCell, 1e6);
            int n = 0;
            WithTemperature inst(cell, [&] {   // the sensor at the cell has none; the third reading of the other fails
                TempSensor chamber{"a", "chamber", true, 45}, air{"b", "air", false, 21};
                if (has && ++n != 3) air.humidity = 38.5;
                return QVector<TempSensor>{chamber, air};
            });
            Step s = eis();
            QVector<Point> pts;
            std::atomic_bool stop{false};
            QVERIFY(inst.run(s, 0, [&](const Point &p) { pts << p; }, stop, &err) && pts.size() > 3);
            s.sensors = inst.sensors();
            const QString dta = dir.filePath("a.DTA"), csv = dir.filePath("c.csv"), xlsx = dir.filePath("c.xlsx");
            QVERIFY(writeDta(dta, s, pts, "x", 0, {}, "i", &err));
            const Table t = read(dta).tables.last();
            QCOMPARE(t.header().contains("Humidity (%RH)"), has);
            QCOMPARE(t.columns.contains("Humidity2"), false);
            QCOMPARE(fileOf(dta).contains("HUMIDITYPLACE\tLABEL\troom"), has);
            QCOMPARE(cellTemperature(loadImpedance(dta).meta).celsius, 45.0);
            if (has) {
                QCOMPARE(t.columns.last(), QStringLiteral("Humidity"));
                QCOMPARE(t.rows[0].last().num, 38.5);
                QCOMPARE(t.rows[2].last().num, kNoHumidity);
            }
            CyclerData d, back;
            d.cycle = {1, 1}, d.step = {1, 1}, d.stepCount = {1, 1}, d.kind = {CycStep::CcCharge, CycStep::CcCharge};
            d.t = d.stepT = {0, 10}, d.v = {3, 3.1}, d.i = {1e-3, 1e-3};
            d.qCharge = d.qDischarge = d.eCharge = d.eDischarge = {0, 0};
            d.temp = {45, 45}, d.tempPlace = "cell", d.tempSensor = "chamber";
            if (has) d.humidity = {38.5, kNaN}, d.humidityFrom = "air, room";
            QVERIFY(writeCyclerCsv(csv, d, &err) && readCyclerCsv(csv, &back, &err));
            QCOMPARE(fileOf(csv).contains("Temperature (°C),Humidity (%RH)\n"), has);
            QCOMPARE(fileOf(csv).contains("umidity"), has);
            QCOMPARE(back.temp, d.temp);
            QCOMPARE(back.humidity.size(), d.humidity.size());
            QCOMPARE(back.humidityFrom, d.humidityFrom);
            if (has) QVERIFY(back.humidity[0] == 38.5 && std::isnan(back.humidity[1]));
            QCOMPARE(joinRuns({back, back}).humidity.size(), has ? 4 : 0);
            QVERIFY(writeCyclerXlsx(xlsx, d, {}, &err));
        }
    }
    void oneSensorPerTest() {   // two at the same place, also with the same name: never one series of both
        QTemporaryDir dir;
        const QString path = dir.filePath("temperature.csv");
        QVector<double> times;
        {
            TemperatureLog l(path);
            for (int k = 0; k < 20; ++k) {
                times << 1000000 + k * 60000;
                if (k >= 5) l.add(qint64(times[k]), 30, "k1", true, "chamber");
                l.add(qint64(times[k]) + 1000, 50, "k2", true, "chamber");
                l.add(qint64(times[k]), 21, "k3", false, "air");
            }
        }
        const auto s = TemperatureLog(path).best(times);
        QCOMPARE(s.key, QStringLiteral("k2"));   // covers more; the cell before the room
        QCOMPARE(s.found, 20);
        QCOMPARE(s.celsius, QVector<double>(20, 50));
        QVERIFY(s.atCell);
        // a corrected place counts at once and for the whole test
        TemperatureLog l(path);
        l.add(qint64(times.last()) + 5000, 50, "k2", false, "chamber");
        times << times.last() + 5000;
        QCOMPARE(l.best(times).key, QStringLiteral("k1"));
    }
};
QTEST_GUILESS_MAIN(TestThermometer)
#include "test_thermometer.moc"
