// Listening to a Neware cycler: frames, records, status, TCP reassembly, pcap/pcapng files, the listener and the
// simulated cycler, all on synthetic data made here. BTS_CAPTURE=path runs a real capture (private; skipped if unset).
#include "core/btslive.h"
#include "core/cycling.h"
#include "core/neware.h"
#include "core/pcapfile.h"
#include "core/pcaplive.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <cstring>
#include <thread>
#ifdef __linux__
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace echem;

namespace {
template <typename T>
void put(QByteArray &b, int at, T v) {
    v = qToLittleEndian(v);
    std::memcpy(b.data() + at, &v, sizeof(T));
}
QByteArray recordsPayload(quint32 id, const QVector<QByteArray> &recs) {
    QByteArray p(6, '\0');
    p[1] = char(recs.size());
    put<quint32>(p, 2, id);
    for (const QByteArray &r : recs) p += r;
    return p;
}
BtsRecord rec(int ch, quint32 test, quint32 seq, double t) {
    BtsRecord r;
    r.unit = 1;
    r.channel = ch;
    r.testId = test;
    r.seq = seq;
    r.cycle = 3;
    r.step = 2;
    r.stepCode = 7;
    r.stepTime = t - 1000;
    r.testTime = t;
    r.v = 3.7 + seq * 1e-4;
    r.i = 0.0013;
    r.qCharge = 1e-4 * seq;
    r.eCharge = 3.7e-4 * seq;
    r.at = QDateTime(QDate(2026, 12, 17), QTime(14, 0, 0)).addSecs(qint64(t));
    return r;
}
// a listener fed one direction's bytes as TCP segments of the given size, in order
void feed(BtsListener &l, const QByteArray &bytes, int segSize, quint32 seq0 = 1000, bool fromPc = false, double time = 0) {
    for (int o = 0; o < bytes.size(); o += segSize) {
        TcpSegment s;
        s.srcIp = fromPc ? 0xC0A801FA : 0xC0A80125;
        s.dstIp = fromPc ? 0xC0A80125 : 0xC0A801FA;
        s.srcPort = fromPc ? 8001 : 50002;
        s.dstPort = fromPc ? 50002 : 8001;
        s.seq = seq0 + quint32(o);
        s.flags = TcpAck;
        s.time = time;
        s.payload = bytes.mid(o, segSize);
        l.add(s);
    }
}
}  // namespace

class TestBtsLive : public QObject {
    Q_OBJECT
private slots:
    // the simulated cycler, begun in the middle of its tests, no schedule: each estimate of the running step against its true end
    void stepLeftAgainstTheSimulator() {
        BtsSimOptions o;
        o.channels = 8, o.cycles = 20, o.sameTestChannel = 3, o.start = 1.8e9;
        PcapReader rd;
        QString error;
        QVERIFY2(rd.openData(simulatedBtsCapture(o), &error), qPrintable(error));
        BtsListener l;
        struct Said { BtsTestKey key; double start, low, high, gone; };
        QVector<Said> said;
        int silent = 0, polls = 0;
        double next = 0;
        CapturedPacket p;
        while (rd.next(&p)) {
            l.add(p);
            if (p.time < next) continue;
            next = p.time + 900;
            for (const BtsChannelInfo &c : l.channels()) {
                const BtsStatus *s = btsReading(c);
                if (!s || btsTile(c) == BtsTile::Stopped || btsTile(c) == BtsTile::Finished || !s->step) continue;
                ++polls;
                if (!c.stepLeft.known) { ++silent; continue; }
                said << Said{{c.key, c.testId}, s->testTime - s->stepTime, c.stepLeft.low, c.stepLeft.high, s->stepTime};
            }
        }
        QVERIFY(said.size() > 500);
        int near = 0, all = 0;
        std::map<BtsTestKey, CyclerData> full;
        for (const auto &k : l.tests()) full.emplace(k, l.data(k));
        for (const Said &x : said) {
            const CyclerData &d = full.at(x.key);
            double end = -1;
            for (int k = 0; k < d.size(); ++k)
                if (std::abs(d.t[k] - d.stepT[k] - x.start) < 5) end = d.stepT[k];
            if (end < 0) continue;
            ++all;
            const double left = end - x.gone, mid = (x.low + x.high) / 2;
            near += std::abs(mid - left) <= std::max(300.0, 0.05 * end);
        }
        qInfo("%d of %d estimates within 5 %% of the step (or 5 min); none given at %d of %d looks", near, all, silent, polls);
        QVERIFY(all > 500 && near > 0.95 * all);
    }

    void frames() {
        const QByteArray pl = QByteArray::fromHex("000101010100");
        const QByteArray f = makeBtsFrame(0x25, 0xfe, 0x7F41, pl);
        QCOMPARE(f.size(), 22);
        QCOMPARE(f.left(8), QByteArray(8, char(0xff)));
        QCOMPARE(uchar(f[8]), uchar(0x25));
        QCOMPARE(qFromLittleEndian<quint16>(f.constData() + 10), quint16(22));
        QCOMPARE(uchar(f[12]), uchar(0x7f));
        QCOMPARE(uchar(f.back()), uchar(0x5a));
        quint8 s = 0;
        for (int k = 8; k < f.size() - 2; ++k) s = quint8(s + uchar(f[k]));
        QCOMPARE(uchar(f[f.size() - 2]), s);

        // junk before, two frames merged, a frame with a bad sum between, fed one byte at a time
        QByteArray bad = makeBtsFrame(0x25, 1, 0x7F27, QByteArray(25, 'x'));
        bad[20] = char(bad[20] ^ 0x01);
        const QByteArray f2 = makeBtsFrame(0x18, 0, 0xFF00, QByteArray::fromHex("4b80bcfbae92"));
        const QByteArray stream = QByteArray("\x01\x02\xff\xff", 4) + f + bad + f2;
        BtsFramer fr;
        QVector<BtsFrame> got;
        for (char c : stream) {
            fr.feed(QByteArray(1, c));
            BtsFrame x;
            while (fr.next(&x)) got << x;
        }
        QCOMPARE(got.size(), 2);
        QCOMPARE(got[0].type, quint16(0x7F41));
        QCOMPARE(got[0].payload, pl);
        QCOMPARE(got[1].version, quint8(0x18));
        QCOMPARE(got[1].type, quint16(0xFF00));
        QVERIFY(fr.badFrames() >= 1);
    }

    void recordLayout() {
        // built byte by byte from the documented offsets (not with the encoder)
        QByteArray b(94, '\0');
        b[0] = char(0x55);
        b[1] = 1;
        put<quint16>(b, 2, 8);
        put<quint32>(b, 4, 220);
        put<quint32>(b, 8, 63339);
        put<quint32>(b, 12, 18);
        b[16] = 4;
        b[17] = 7;
        put<quint64>(b, 23, 9090000);
        put<qint32>(b, 31, 4943);
        put<qint32>(b, 35, 13000);
        put<qint64>(b, 43, 118168088);
        put<qint64>(b, 59, 32431318);
        put<quint16>(b, 75, 2026);
        b[77] = 12, b[78] = 17, b[79] = 14, b[80] = 32, b[81] = 13;
        put<qint32>(b, 82, -1);
        put<quint64>(b, 86, 1897948300);
        BtsRecord r;
        QVERIFY(decodeRecordA(b.constData(), 94, &r));
        QCOMPARE(r.channel, 8);
        QCOMPARE(r.testId, 220u);
        QCOMPARE(r.seq, 63339u);
        QCOMPARE(r.cycle, 19);
        QCOMPARE(r.step, 4);
        QCOMPARE(newareStep(r.stepCode), CycStep::CccvCharge);
        QCOMPARE(r.stepTime, 9090.0);
        QCOMPARE(r.v, 0.4943);
        QVERIFY(qAbs(r.i - 0.13e-3) < 1e-12);
        QVERIFY(qAbs(r.qCharge - 0.000328245) < 1e-8);   // 0.00033 Ah on the BTS screen
        QVERIFY(qAbs(r.eCharge - 0.0000900870) < 1e-9);  // 0.00009 Wh
        QCOMPARE(r.at, QDateTime(QDate(2026, 12, 17), QTime(14, 32, 13)));
        QCOMPARE(r.testTime, 1897948.3);
        // discharge: negative current, the capacity in the second field
        put<qint32>(b, 35, -5236);
        put<qint64>(b, 43, 0);
        put<qint64>(b, 51, 5236LL * 3600);
        b[17] = 2;
        QVERIFY(decodeRecordA(b.constData(), 94, &r));
        QVERIFY(r.i < 0);
        QCOMPARE(newareStep(r.stepCode), CycStep::CcDischarge);
        QCOMPARE(r.qCharge, 0.0);
        QVERIFY(qAbs(r.qDischarge - 5.236e-5) < 1e-12);
        // round trip through the encoder
        BtsRecord r2;
        QVERIFY(decodeRecordA(encodeRecordA(r).constData(), 94, &r2));
        QCOMPARE(r2.seq, r.seq);
        QCOMPARE(r2.v, r.v);
        QVERIFY(qAbs(r2.i - r.i) < 1e-12);
        QVERIFY(qAbs(r2.qDischarge - r.qDischarge) < 1e-12);
        QCOMPARE(r2.at, r.at);
        b[0] = 0x54;
        QVERIFY(!decodeRecordA(b.constData(), 94, &r));
    }

    void recordLayoutB() {
        QByteArray b(113, '\0');
        b[0] = char(0x55);
        b[1] = 2;
        put<quint16>(b, 2, 8);
        put<quint32>(b, 4, 293);
        put<quint32>(b, 8, 179690);
        put<quint32>(b, 12, 86);
        put<quint16>(b, 16, 2);
        b[18] = 1;
        put<quint64>(b, 24, 22619000);
        float v = 33962.48f, i = 0.0300148f;
        std::memcpy(b.data() + 32, &v, 4);
        std::memcpy(b.data() + 36, &i, 4);
        double q = 678.94, e = 2297.92;
        std::memcpy(b.data() + 44, &q, 8);
        std::memcpy(b.data() + 60, &e, 8);
        put<quint16>(b, 76, 2026);
        b[78] = 12, b[79] = 17, b[80] = 15, b[81] = 39, b[82] = 30;
        put<quint64>(b, 87, 5378561264ULL);
        BtsRecord r;
        QVERIFY(decodeRecordB(b.constData(), 113, &r));
        QCOMPARE(r.unit, 2);
        QCOMPARE(r.channel, 8);
        QCOMPARE(r.testId, 293u);
        QCOMPARE(r.cycle, 87);
        QCOMPARE(newareStep(r.stepCode), CycStep::CcCharge);
        QVERIFY(qAbs(r.v - 3.396248) < 1e-5);
        QVERIFY(qAbs(r.i - 3.00148e-5) < 1e-10);
        QVERIFY(qAbs(r.qCharge - 678.94 / 3.6e6) < 1e-12);
        QCOMPARE(r.at, QDateTime(QDate(2026, 12, 17), QTime(15, 39, 30)));
    }

    void statusLayout() {
        BtsStatus s;
        s.channel = 8;
        s.testId = 220;
        s.state = BtsRunning;
        s.cycle = 19;
        s.step = 4;
        s.stepCode = 7;
        s.stepTime = 9088;
        s.testTime = 1897946.3;
        s.v = 0.4942;
        s.i = 0.13e-3;
        s.qCharge = 0.000328;
        const QByteArray b = encodeStatusA(s);
        QCOMPARE(b.size(), 100);
        // the documented offsets
        QCOMPARE(uchar(b[1]), uchar(8));
        QCOMPARE(qFromLittleEndian<quint32>(b.constData() + 3), 18u);
        QCOMPARE(uchar(b[9]), uchar(16));
        QCOMPARE(qFromLittleEndian<qint32>(b.constData() + 21), 4942);
        QCOMPARE(qFromLittleEndian<qint32>(b.constData() + 25), 13000);
        QCOMPARE(qFromLittleEndian<quint32>(b.constData() + 89), 220u);
        BtsStatus d;
        QVERIFY(decodeStatusA(b.constData(), 100, &d));
        QCOMPARE(d.testId, 220u);
        QCOMPARE(d.cycle, 19);
        QCOMPARE(d.state, int(BtsRunning));
        QCOMPARE(d.v, 0.4942);
        QVERIFY(qAbs(d.qCharge - 0.000328) < 1e-9);
        QCOMPARE(d.testTime, 1897946.3);
        QCOMPARE(btsStateName(32), QStringLiteral("Stopped"));
    }

    void tcpReassembly() {
        const QByteArray data = "0123456789abcdefghijklmnopqrstuvwxyz";
        // out of order, a retransmission overlapping, a duplicate; across the 2^32 wrap
        const quint32 s0 = 0xfffffff0;
        TcpStream t;
        QByteArray got;
        bool hole = false;
        got += t.add(s0 - 1, TcpSyn, {}, &hole);
        got += t.add(s0, TcpAck, data.mid(0, 10), &hole);
        got += t.add(s0 + 20, TcpAck, data.mid(20, 10), &hole);   // early
        QCOMPARE(got, data.left(10));
        got += t.add(s0 + 5, TcpAck, data.mid(5, 10), &hole);     // overlaps: 10..14 new
        got += t.add(s0 + 15, TcpAck, data.mid(15, 5), &hole);    // fills the hole, releases 20..29
        got += t.add(s0 + 15, TcpAck, data.mid(15, 5), &hole);    // duplicate
        got += t.add(s0 + 30, TcpAck, data.mid(30), &hole);
        QCOMPARE(got, data);
        QCOMPARE(t.lostBytes(), 0);
        QVERIFY(!hole);

        // a segment never captured: given up once enough waits behind it
        TcpStream u;
        QByteArray out;
        out += u.add(100, TcpAck, QByteArray(1000, 'a'), &hole);
        const QByteArray big(1400, 'b');
        bool sawHole = false;
        for (int k = 1; k < 400 && !sawHole; ++k) {   // 1000..2399 missing
            out += u.add(100 + 1000 + 1400 * quint32(k), TcpAck, big, &hole);
            sawHole |= hole;
        }
        QVERIFY(sawHole);
        QCOMPARE(u.lostBytes(), 1400);
        QCOMPARE(u.holes(), 1);
        QVERIFY(out.startsWith(QByteArray(1000, 'a') + big));
    }

    void listenerRecordsAndGaps() {
        BtsListener l;
        // test 220 on channel 1-8: records 5..20 with 10..12 missing; two records per frame for some
        QByteArray unit;
        quint32 id = 0x6cc2dd46;
        for (quint32 s = 5; s <= 20; ++s) {
            if (s >= 10 && s <= 12) continue;
            QVector<QByteArray> recs{encodeRecordA(rec(8, 220, s, 1000 + 30.0 * s))};
            if (s == 7) {
                ++s;
                recs << encodeRecordA(rec(8, 220, s, 1000 + 30.0 * s));
            }
            unit += makeBtsFrame(0x25, 0xfe, BtsRecordsA, recordsPayload(id, recs));
            id += 94 * quint32(recs.size());
        }
        unit += makeBtsFrame(0x25, 0xfe, BtsRecordsA, recordsPayload(id, {encodeRecordA(rec(8, 220, 6, 1180))}));   // resent
        BtsStatus st;
        st.channel = 8, st.testId = 220, st.state = BtsRunning, st.cycle = 3, st.v = 3.71;
        st.step = 2, st.stepCode = 7;
        QByteArray stp(6, '\0');
        stp[1] = 1, stp[5] = 1;
        stp += encodeStatusA(st);
        unit += makeBtsFrame(0x25, 1, BtsStatusA, stp);
        unit += makeBtsFrame(0x25, 0xfe, 0x7F99, QByteArray(10, '\0'));   // a type not known
        feed(l, unit, 37);   // segments cut across frames
        feed(l, makeBtsFrame(0x25, 0, BtsAck, QByteArray::fromHex("158046ddc26c")), 100, 5000, true);

        const QVector<BtsChannelInfo> ch = l.channels();
        QCOMPARE(ch.size(), 1);
        QCOMPARE(btsChannelName(ch[0].key), QStringLiteral("37-1-8"));
        QCOMPARE(ch[0].testId, 220u);
        QCOMPARE(ch[0].records, 13);
        QVERIFY(ch[0].hasStatus);
        QCOMPARE(ch[0].status.v, 3.71);
        const BtsTestKey k{ch[0].key, 220};
        const CyclerData d = l.data(k);
        QCOMPARE(d.size(), 13);
        QCOMPARE(d.seq.first(), 5);
        QCOMPARE(d.seq.last(), 20);
        QCOMPARE(d.channel, QStringLiteral("Unit 37 · channel 1-8"));
        QCOMPARE(d.cycle.first(), 3);
        QCOMPARE(d.kind.first(), CycStep::CccvCharge);
        QCOMPARE(d.t.first(), 1150.0);
        QVERIFY(qAbs(d.i.first() - 0.0013) < 1e-9);
        QCOMPARE(d.started, QDateTime(QDate(2026, 12, 17), QTime(14, 0, 0)));
        const QVector<BtsGap> g = l.gaps(k);
        QCOMPARE(g.size(), 2);
        QVERIFY(g[0].beforeListening);
        QCOMPARE(g[0].from, 1u);
        QCOMPARE(g[0].to, 4u);
        QCOMPARE(g[1].from, 10u);
        QCOMPARE(g[1].to, 12u);
        const BtsStats s = l.stats();
        QCOMPARE(s.duplicates, 1);
        QCOMPARE(s.badFrames, 0);
        QCOMPARE(s.unknown.size(), 1);
        QCOMPARE(s.unknown[0].type, quint16(0x7F99));

        // the test's file fills the gaps by record number
        CyclerData f;
        f.path = QStringLiteral("/x/cell.ndax");
        f.testId = 220;
        f.channel = QStringLiteral("Unit 37 · channel 1-8");
        for (int q = 1; q <= 15; ++q) {
            const BtsRecord r = rec(8, 220, quint32(q), 1000 + 30.0 * q);
            f.seq << q, f.cycle << 3, f.step << 2, f.stepCount << 1, f.kind << CycStep::CccvCharge, f.t << r.testTime;
            f.stepT << r.stepTime, f.v << r.v, f.i << r.i, f.qCharge << r.qCharge, f.qDischarge << 0, f.eCharge << r.eCharge, f.eDischarge << 0;
        }
        const quint64 v0 = l.version(k);
        BtsTestKey m;
        QVERIFY(l.merge(f, &m));
        QVERIFY(m == k);
        QVERIFY(l.version(k) > v0);
        QCOMPARE(l.data(k).size(), 20);
        QVERIFY(l.gaps(k).isEmpty());
        QCOMPARE(l.mergedFiles(k), QStringList{f.path});
        CyclerData duplicate = f;
        duplicate.seq[2] = duplicate.seq[1];
        QVERIFY(!l.merge(duplicate));
        f.voltageLimits.insert(2, {3.0, 4.4});
        QVERIFY(l.merge(f));
        const auto level = btsVoltageLevel(*l.channel(k.ch));
        QVERIFY(level.has_value());
        QCOMPARE(*level, (st.v - 3.0) / (4.4 - 3.0));
        f.testId = 221;
        QVERIFY(!l.merge(f));
    }

    void tileStates_data() {
        QTest::addColumn<bool>("hasStatus");
        QTest::addColumn<int>("state");
        QTest::addColumn<int>("step");
        QTest::addColumn<BtsTile>("tile");
        QTest::newRow("no status") << false << 0 << 0 << BtsTile::NoData;
        QTest::newRow("idle") << true << 0 << 0 << BtsTile::Idle;
        QTest::newRow("not started") << true << int(BtsRunning) << 0 << BtsTile::NoData;
        QTest::newRow("unknown active") << true << int(BtsRunning) << 42 << BtsTile::Rest;
        QTest::newRow("unknown inactive") << true << 64 << 0 << BtsTile::Stopped;
        QTest::newRow("charge") << true << int(BtsRunning) << 1 << BtsTile::Charge;
        QTest::newRow("combined charge") << true << int(BtsRunning) << 7 << BtsTile::Charge;
        QTest::newRow("discharge") << true << int(BtsRunning) << 2 << BtsTile::Discharge;
        QTest::newRow("CV charge") << true << int(BtsRunning) << 3 << BtsTile::Cv;
        QTest::newRow("CV discharge") << true << int(BtsRunning) << 19 << BtsTile::Discharge;
        QTest::newRow("rest") << true << int(BtsRunning) << 4 << BtsTile::Rest;
        QTest::newRow("pause") << true << int(BtsRunning) << 13 << BtsTile::Rest;
        QTest::newRow("open circuit") << true << int(BtsRunning) << 22 << BtsTile::Rest;
        QTest::newRow("finished") << true << 0 << kNewareEndStep << BtsTile::Finished;
        QTest::newRow("stopped") << true << int(BtsUserStop) << 1 << BtsTile::Stopped;
        QTest::newRow("stopped at end") << true << int(BtsUserStop) << kNewareEndStep << BtsTile::Stopped;
        QTest::newRow("at end") << true << int(BtsRunning) << kNewareEndStep << BtsTile::Rest;
        QTest::newRow("protected") << true << int(BtsProtection) << kNewareEndStep << BtsTile::Protected;
    }

    void tileStates() {
        QFETCH(bool, hasStatus);
        QFETCH(int, state);
        QFETCH(int, step);
        QFETCH(BtsTile, tile);
        BtsChannelInfo channel;
        channel.hasStatus = hasStatus;
        channel.status.state = state;
        channel.status.stepCode = step;
        QCOMPARE(btsTile(channel), tile);
        QVERIFY(!btsTileName(tile).isEmpty());
    }

    void recordFallbackAndStale() {
        BtsChannelInfo channel;
        QVERIFY(!btsStale(channel, 300));
        channel.hasStatus = true;
        channel.status.testId = 12;
        channel.status.state = BtsUserStop;
        channel.statusTime = 500;
        channel.testId = 13;
        channel.records = 1;
        channel.recordReading.testId = 13;
        channel.recordReading.state = BtsRunning;
        channel.recordReading.stepCode = 2;
        channel.lastRecordTime = 600;
        QCOMPARE(btsTile(channel), BtsTile::Discharge);
        QVERIFY(!btsStale(channel, 780));
        QVERIFY(btsStale(channel, 780.01));
        channel.status.testId = 13;
        channel.status.state = BtsRunning;
        channel.status.stepCode = 16;
        channel.status.i = 0.001;
        QCOMPARE(btsTile(channel), BtsTile::Discharge);
        channel.statusTime = 800;
        QCOMPARE(btsTile(channel), BtsTile::Charge);
        channel.status.i = -0.001;
        QCOMPARE(btsTile(channel), BtsTile::Discharge);
        QVERIFY(!btsStale(channel, 810));
    }

    void tileVoltageLevel() {
        BtsChannelInfo channel;
        QVERIFY(!btsVoltageLevel(channel));
        channel.hasStatus = true;
        channel.status.state = BtsRunning;
        channel.status.step = 2;
        channel.status.stepCode = 1;
        channel.status.v = 3.5;
        channel.observedVoltage = {3.5, 3.5};
        QVERIFY(!btsVoltageLevel(channel));
        channel.observedVoltage = {3.0, 4.0};
        QVERIFY(!btsVoltageLevel(channel));   // just what was heard so far: a charge would always look full
        channel.chargeEnd = true;
        QVERIFY(!btsVoltageLevel(channel));
        channel.dischargeEnd = true;
        QCOMPARE(btsVoltageLevel(channel), std::optional<double>(0.5));

        channel.voltageLimits.insert(1, {3.0, 5.0});
        channel.voltageLimits.insert(2, {3.0, 4.25});
        QCOMPARE(btsVoltageLevel(channel), std::optional<double>(0.4));
        channel.status.v = 4.5;
        QCOMPARE(btsVoltageLevel(channel), std::optional<double>(1.0));
        channel.status.stepCode = 2;
        channel.status.v = 4.0;
        QCOMPARE(btsVoltageLevel(channel), std::optional<double>(0.8));
        channel.status.v = 3.5;
        QCOMPARE(btsVoltageLevel(channel), std::optional<double>(0.4));
        channel.status.v = 2.9;
        QCOMPARE(btsVoltageLevel(channel), std::optional<double>(0.0));

        channel.status.v = 3.5;
        channel.voltageLimits[2] = {4.0, 3.0};
        QCOMPARE(btsVoltageLevel(channel), std::optional<double>(0.5));
        channel.voltageLimits[2] = {3.25};
        QCOMPARE(btsVoltageLevel(channel), std::optional<double>(0.5));
        channel.status.v = std::numeric_limits<double>::quiet_NaN();
        QVERIFY(!btsVoltageLevel(channel));
    }

    void channelFollowsCurrentTest() {
        BtsListener listener;
        quint32 tcpSeq = 1000, frameId = 2000;
        double time = 1800000000;
        const auto send = [&](const QByteArray &frame) {
            feed(listener, frame, 1400, tcpSeq, false, ++time);
            tcpSeq += frame.size();
        };
        const auto record = [&](quint32 test, quint32 seq) {
            const auto payload = recordsPayload(frameId, {encodeRecordA(rec(8, test, seq, 1000 + seq * 30))});
            frameId += 94;
            send(makeBtsFrame(0x25, 0xfe, BtsRecordsA, payload));
        };
        const auto status = [&](quint32 test, int state, int stepCode) {
            BtsStatus s;
            s.unit = 1, s.channel = 8, s.testId = test, s.state = state, s.step = 2, s.stepCode = stepCode;
            QByteArray payload(6, '\0');
            payload[1] = payload[5] = 1;
            send(makeBtsFrame(0x25, 1, BtsStatusA, payload + encodeStatusA(s)));
        };
        const auto channel = [&]() { return listener.channels().first(); };

        record(220, 5);
        record(220, 3);
        QCOMPARE(channel().lastRecordSeq, 5u);
        QCOMPARE(channel().observedVoltage.lower, 3.7003);
        QCOMPARE(channel().observedVoltage.upper, 3.7005);
        status(220, BtsRunning, 2);
        QCOMPARE(btsTile(channel()), BtsTile::Discharge);
        record(220, 6);
        QCOMPARE(btsTile(channel()), BtsTile::Charge);
        status(220, BtsUserStop, kNewareEndStep);
        record(220, 5);
        record(220, 7);
        QCOMPARE(btsTile(channel()), BtsTile::Stopped);

        status(221, BtsUserStop, 7);
        QCOMPARE(channel().testId, 221u);
        QVERIFY(!btsVoltageLevel(channel()));
        QVERIFY(!channel().lastRecord.isValid());
        record(220, 8);
        status(220, BtsRunning, 7);
        QCOMPARE(channel().testId, 221u);
        QVERIFY(!btsVoltageLevel(channel()));
        QVERIFY(listener.tests().contains({channel().key, 221}));
        CyclerData file = listener.data({channel().key, 220});
        file.testId = 221;
        QVERIFY(!listener.merge(file));   // no overlapping records for test 221

        status(0, 0, 0);
        QCOMPARE(channel().testId, 0u);
        QCOMPARE(btsTile(channel()), BtsTile::Idle);
        status(221, BtsRunning, 7);
        record(221, 12);
        QCOMPARE(channel().testId, 221u);
        QVERIFY(channel().lastRecord.isValid());
    }

    void simulatedSubUnits() {
        BtsSimOptions o;
        o.channels = 24;
        o.recordEvery = o.statusEvery = 600;
        o.start = 1.8e9;
        PcapReader reader;
        QString error;
        QVERIFY2(reader.openData(simulatedBtsCapture(o), &error), qPrintable(error));
        BtsListener listener;
        CapturedPacket packet;
        while (reader.next(&packet)) listener.add(packet);
        const auto channels = listener.channels();
        QCOMPARE(channels.size(), 24);
        for (int i = 0; i < channels.size(); ++i) {
            const auto &c = channels[i];
            QCOMPARE(c.key.unit, i / 8 + 1);
            QCOMPARE(c.key.channel, i % 8 + 1);
            QCOMPARE(c.testId, quint32(201 + i));
            QCOMPARE(btsTile(c), i == 0 ? BtsTile::Stopped : BtsTile::Finished);
            if (i > 0) QVERIFY(c.records > 0);
        }
    }

    void pcapFiles() {
        // the simulated cycler's capture, read back through the pcapng reader into the listener
        BtsSimOptions o;
        o.channels = 4;
        o.cycles = 4;
        o.start = 1.8e9;
        const QByteArray cap = simulatedBtsCapture(o);
        PcapReader rd;
        QString err;
        QVERIFY2(rd.openData(cap, &err), qPrintable(err));
        BtsListener l;
        CapturedPacket p;
        int n = 0;
        double t0 = 0;
        while (rd.next(&p)) {
            if (n++ == 0) t0 = p.time;
            l.add(p);
        }
        QVERIFY(rd.error().isEmpty());
        QCOMPARE(t0, 1.8e9);
        const BtsStats s = l.stats();
        QCOMPARE(s.badFrames, 0);
        QCOMPARE(s.holes, 0);
        QVERIFY(s.unknown.isEmpty());
        const QVector<BtsChannelInfo> ch = l.channels();
        QCOMPARE(ch.size(), 4);
        QCOMPARE(ch[0].status.state, int(BtsUserStop));   // channel 1 stopped
        QCOMPARE(ch[0].records, 0);
        // channel 2 began 2.5 h before the capture: its first records are missing, the rest analyses as usual
        const BtsTestKey k{ch[1].key, 202};
        const CyclerData d = l.data(k);
        QVERIFY(d.size() > 100);
        const QVector<BtsGap> g = l.gaps(k);
        QCOMPARE(g.size(), 1);
        QVERIFY(g[0].beforeListening);
        CyclingInput in;
        in.data = d;
        CyclingDetail det;
        cycling(in, &det);
        QVERIFY(det.rows.size() >= 3);
        // channel 3: charge and discharge records with the right signs
        const CyclerData d3 = l.data(BtsTestKey{ch[2].key, 203});
        bool chg = false, dis = false;
        for (int k2 = 0; k2 < d3.size(); ++k2) {
            if (d3.kind[k2] == CycStep::CcDischarge) dis |= d3.i[k2] < 0 && d3.qDischarge[k2] >= 0;
            if (d3.kind[k2] == CycStep::CccvCharge) chg |= d3.i[k2] > 0;
        }
        QVERIFY(chg && dis);

        // pcapng written and read back from a file; classic pcap read
        QTemporaryDir dir;
        PcapngWriter w;
        QVERIFY(w.open(dir.filePath(QStringLiteral("a.pcapng")), LinkEthernet, &err));
        CapturedPacket q;
        q.time = 1797518368.25;
        q.data = makeTcpFrame(0xC0A80125, 50002, 0xC0A801FA, 8001, 7, 9, TcpAck | TcpPsh,
                              makeBtsFrame(0x25, 0xfe, BtsHeartbeat, QByteArray::fromHex("000101010100")));
        QVERIFY(w.write(q));
        w.close();
        PcapReader r2;
        QVERIFY(r2.open(dir.filePath(QStringLiteral("a.pcapng")), &err));
        CapturedPacket q2;
        QVERIFY(r2.next(&q2));
        QCOMPARE(q2.data, q.data);
        QVERIFY(qAbs(q2.time - q.time) < 1e-6);
        QVERIFY(!r2.next(&q2));
        TcpSegment seg;
        QVERIFY(parseTcp(q2, &seg));
        QCOMPARE(seg.srcPort, quint16(50002));
        QCOMPARE(seg.seq, 7u);
        QCOMPARE(ipText(seg.dstIp), QStringLiteral("192.168.1.250"));

        QByteArray classic(24, '\0');
        put<quint32>(classic, 0, 0xa1b2c3d4);
        put<quint16>(classic, 4, 2);
        put<quint16>(classic, 6, 4);
        put<quint32>(classic, 16, 65535);
        put<quint32>(classic, 20, 1);
        QByteArray rh(16, '\0');
        put<quint32>(rh, 0, 1797518368);
        put<quint32>(rh, 4, 250000);
        put<quint32>(rh, 8, quint32(q.data.size()));
        put<quint32>(rh, 12, quint32(q.data.size()));
        classic += rh + q.data;
        PcapReader r3;
        QVERIFY(r3.openData(classic, &err));
        QVERIFY(r3.next(&q2));
        QCOMPARE(q2.data, q.data);
        QCOMPARE(q2.time, 1797518368.25);
        QVERIFY(!r3.openData(QByteArray("hello world, not a capture"), &err));
    }

    void captureBounds() {
        PcapngWriter writer;
        writer.openMemory(LinkEthernet);
        CapturedPacket packet;
        packet.data = QByteArray("sample");
        QVERIFY(writer.write(packet));
        QByteArray bytes = writer.bytes();
        qsizetype offset = 0;
        while (qFromLittleEndian<quint32>(bytes.constData() + offset) != 6)
            offset += qFromLittleEndian<quint32>(bytes.constData() + offset + 4);
        put<quint32>(bytes, offset + 8, UINT32_MAX);
        PcapReader reader;
        QVERIFY(reader.openData(bytes, nullptr));
        QVERIFY(!reader.next(&packet));
    }

    // a status message's "test time" field holds no test time (about 1e16 s in a real capture): still decoded
    void statusTimeField() {
        BtsStatus s;
        s.channel = 3, s.cycle = 5, s.step = 2, s.stepCode = 7, s.state = BtsRunning, s.testId = 297;
        s.v = 3.35, s.i = -6.6e-5, s.stepTime = 9924.3, s.testTime = 1.37e16;
        BtsStatus d;
        const QByteArray b = encodeStatusA(s);
        QVERIFY(decodeStatusA(b.constData(), int(b.size()), &d));
        QCOMPARE(d.channel, 3);
    }

    void quietTcpGap() {
        TcpStream tcp;
        bool hole = false;
        QCOMPARE(tcp.add(100, 0, QByteArray("a"), &hole, 1), QByteArray("a"));
        QVERIFY(tcp.add(103, 0, QByteArray("b"), &hole, 2).isEmpty());
        QVERIFY(tcp.flush(3, false, &hole).isEmpty());
        QCOMPARE(tcp.flush(4, false, &hole), QByteArray("b"));
        QVERIFY(hole);
        QCOMPARE(tcp.lostBytes(), qint64(2));
    }

    void captureRing() {
        QTemporaryDir dir;
        CaptureRing ring(dir.path(), 4000, 3);
        CapturedPacket p;
        p.data = QByteArray(900, 'z');
        QString err;
        for (int k = 0; k < 40; ++k) {
            p.time = 1.8e9 + k;
            QVERIFY(ring.write(p, &err));
        }
        ring.close();
        const QStringList files = QDir(dir.path()).entryList({QStringLiteral("bts-*.pcapng")}, QDir::Files);
        QVERIFY(files.size() <= 3);
        QVERIFY(!files.isEmpty());
        PcapReader r;
        QVERIFY(r.open(ring.currentFile(), &err));
        CapturedPacket q;
        int n = 0;
        while (r.next(&q)) ++n;
        QVERIFY(n >= 1);
    }

    // the schedule sent at a test's start, in the documented layout: rest, discharge, charge, 1-3 x 8, end
    static QByteArray planMessage(const QByteArray &id, quint32 times = 8) {
        const auto step = [](int no, int type, const QByteArray &settings, bool recording) {
            QByteArray s(15, '\0');
            put<quint16>(s, 2, quint16(no));
            put<quint16>(s, 4, quint16(no));
            s[6] = char(type);
            put<quint32>(s, 10, recording ? 0x81 : 0x80);
            s += settings + QByteArray::fromHex("4200000067000000");
            if (recording) s += QByteArray::fromHex("043075000000000000");
            s += QByteArray::fromHex("01000000");
            put<quint16>(s, 0, quint16(s.size()));
            return s;
        };
        const auto pair = [](char a, auto x, char b, auto y) {
            QByteArray s(10, '\0');
            s[0] = a, put(s, 1, x), s[5] = b, put(s, 6, y);
            return s;
        };
        const auto bits = [](float f) { quint32 u; std::memcpy(&u, &f, 4); return u; };
        const QByteArray steps = step(1, 4, QByteArray::fromHex("043075000000000000"), true) + step(2, 2, pair(4, bits(0.1f), 6, bits(100)), true) +
                                 step(3, 1, pair(6, bits(0.1f), 4, bits(25000)), true) + step(4, 5, pair(1, quint32(1), 1, times), false) +
                                 step(5, 6, {}, false);
        QByteArray p(32, '\0');
        p.replace(1, 16, id);
        p[17] = p[18] = 1;
        put<quint32>(p, 23, quint32(steps.size()));
        put<quint16>(p, 27, 5);
        return p + steps;
    }
    static QByteArray startMessage(const QByteArray &id, int unit, int channel, quint32 test) {
        QByteArray p(25, '\0');
        p.replace(1, 16, id);
        p[17] = 1, p[19] = char(unit), p[20] = char(channel);
        put<quint32>(p, 21, test);
        return p;
    }

    void scheduleAtTheStart() {
        const QByteArray id = QByteArray::fromHex("000102030405060708090a0b0c0d0e0f"), msg = planMessage(id);
        QByteArray got;
        const CyclePlan p = decodeBtsPlan(msg, &got);
        QCOMPARE(got, id);
        QCOMPARE(planToText(p), QStringLiteral("0:0:30 2:0.100000001:0 1:0.100000001:0 L1x8 E"));
        // cut short, a wrong length, a kind of step not known, an odd loop: no schedule
        for (int n = 0; n < msg.size(); ++n) QVERIFY(decodeBtsPlan(msg.left(n), nullptr).isEmpty());
        QVERIFY(decodeBtsPlan(msg + '\0', nullptr).isEmpty());
        for (auto [at, value] : {std::pair{32 + 6, 21}, {32 + 2, 9}, {32, 200}, {32 + 45 + 46 + 46 + 15, 7}}) {
            QByteArray b = msg;
            b[at] = char(value);
            QVERIFY2(decodeBtsPlan(b, nullptr).isEmpty(), qPrintable(QString::number(at)));
        }
        QVERIFY(decodeBtsPlan(planMessage(id, 0), nullptr).isEmpty());

        // the same with the length of all steps put right, so that each step's own bounds are what refuses it
        for (int n = 33; n < msg.size(); ++n) {
            QByteArray b = msg.left(n);
            put<quint32>(b, 23, quint32(n - 32));
            QVERIFY2(decodeBtsPlan(b, nullptr).isEmpty(), qPrintable(QString::number(n)));
        }
        {
            QByteArray b = msg;   // a rest of 60 days: more than 32 bits of milliseconds
            put<quint64>(b, 32 + 16, 60 * 86400000ull);
            QCOMPARE(decodeBtsPlan(b, nullptr).first().seconds, 60 * 86400.0);
            b = msg, b[32 + 10] = 0x01;   // flags not seen
            QVERIFY(decodeBtsPlan(b, nullptr).isEmpty());
            b = msg, b[17] = 2;
            QVERIFY(decodeBtsPlan(b, nullptr).isEmpty());
        }

        // in the listener: the schedule belongs to the test named by the next message with its identifier
        BtsListener l;
        const auto fromPc = [&](const QByteArray &frames, quint32 at) { feed(l, frames, 1000, at, true); };
        const QByteArray other(16, 'x');
        const QByteArray a = makeBtsFrame(0x18, 1, BtsPlan, msg), wrong = makeBtsFrame(0x18, 1, BtsStart, startMessage(other, 1, 3, 306)),
                         b = makeBtsFrame(0x18, 1, BtsStart, startMessage(id, 1, 3, 307));
        fromPc(a + wrong + b, 5000);
        const BtsChannelKey ch{0xC0A80125, 1, 3};
        QCOMPARE(l.plan({ch, 307}), p);
        QVERIFY(l.plan({ch, 306}).isEmpty());
        QCOMPARE(l.stats().unknown.size(), 1);   // the start without a schedule
        QVERIFY(l.tests().isEmpty());            // no records yet

        // time left as the records come in: the discharge and charge of cycle 1 take an hour each
        quint32 seq = 0, at = 1000;
        double t = 0;
        const auto send = [&](int cycle, int step, int code, double stepT) {
            BtsRecord r = rec(3, 307, ++seq, 0);
            r.cycle = cycle, r.step = step, r.stepCode = code, r.stepTime = stepT, r.testTime = t + stepT;
            const QByteArray f = makeBtsFrame(0x18, 0xfe, BtsRecordsA, recordsPayload(seq, {encodeRecordA(r)}));
            feed(l, f, 4000, at, false, 100 + t + stepT);
            at += quint32(f.size());
        };
        send(1, 1, 4, 0), send(1, 1, 4, 30);
        QCOMPARE(l.channels().first().left.state, TimeLeft::CyclesOnly);
        QCOMPARE(l.channels().first().left.cycles, 8);   // the discharge of the first has not begun
        t += 30;
        for (int step : {2, 3}) {
            for (int k = 0; k <= 60; ++k) send(1, step, step == 2 ? 2 : 1, 60.0 * k);
            t += 3600;
        }
        send(2, 1, 4, 10);
        const BtsChannelInfo c = l.channels().first();
        QCOMPARE(c.left.state, TimeLeft::Estimated);
        QCOMPARE(c.left.cycles, 7);
        QVERIFY2(qAbs(c.left.seconds - (7 * 7230 - 10)) < 1, qPrintable(QString::number(c.left.seconds)));
        QCOMPARE(c.leftFrom, 100 + t + 10);

        // stopped: the cycles stay, no time
        BtsStatus s;
        s.channel = 3, s.testId = 307, s.state = BtsUserStop, s.cycle = 2, s.step = 1, s.stepCode = 4;
        QByteArray pl(6, '\0');
        pl[5] = 1;
        feed(l, makeBtsFrame(0x25, 1, BtsStatusA, pl + encodeStatusA(s)), 4000, at, false, 200 + t);
        QCOMPARE(l.channels().first().left.state, TimeLeft::NotRunning);
        QCOMPARE(l.channels().first().left.cycles, 7);
        QCOMPARE(timeLeftText(l.channels().first().left), QString());

        // continued two hours later, within the same minute of the step: the time counts from now, not from before the stop
        s.state = BtsRunning, s.stepTime = 12, s.testTime = t + 12;
        const quint32 at2 = at + quint32(makeBtsFrame(0x25, 1, BtsStatusA, pl + encodeStatusA(s)).size());
        feed(l, makeBtsFrame(0x25, 1, BtsStatusA, pl + encodeStatusA(s)), 4000, at2, false, 7400 + t);
        QCOMPARE(l.channels().first().left.state, TimeLeft::Estimated);
        QCOMPARE(l.channels().first().leftFrom, 7400 + t);
    }

    // a file's schedule and barcode reach the channel; the runs are counted again after the merge
    void scheduleFromFile() {
        BtsListener l;
        CyclerData file;
        file.testId = 220;
        file.channel = QStringLiteral("Unit 37 · channel 1-8");
        file.barcode = QStringLiteral("CELL-7");
        file.plan = planFromText(QStringLiteral("7:0:0 6:0:0 L1x5 E").replace(QStringLiteral("7:"), QStringLiteral("5:")).replace(QStringLiteral(" 6:"), QStringLiteral(" 2:")));
        QCOMPARE(file.plan.size(), 4);
        quint32 seq = 0;
        double t = 0;
        QVector<BtsRecord> heard;
        for (int cycle = 1; cycle <= 3; ++cycle)
            for (int step : {1, 2}) {
                for (int k = 0; k <= 10; ++k) {
                    ++seq;
                    BtsRecord r = rec(8, 220, seq, 0);
                    r.cycle = cycle, r.step = step, r.stepCode = step == 1 ? 7 : 2, r.stepTime = 360 * k, r.testTime = t + 360 * k;
                    r.v = 3 + 0.001 * k, r.i = step == 1 ? 1e-3 : -1e-3;
                    if (cycle == 3 || (cycle == 2 && step == 2 && k > 5)) heard << r;
                    if (cycle < 3) {
                        file.seq << seq, file.cycle << cycle, file.step << step, file.kind << newareStep(r.stepCode);
                        file.t << r.testTime, file.stepT << r.stepTime, file.v << r.v, file.i << r.i;
                        file.qCharge << r.qCharge, file.qDischarge << r.qDischarge, file.eCharge << r.eCharge, file.eDischarge << r.eDischarge;
                    }
                }
                t += 3600;
            }
        QVector<QByteArray> raw;
        for (const BtsRecord &r : heard) raw << encodeRecordA(r);
        feed(l, makeBtsFrame(0x25, 0xfe, BtsRecordsA, recordsPayload(1, raw)), 1400);
        QCOMPARE(l.channels().first().left.state, TimeLeft::NoPlan);
        BtsTestKey key;
        QVERIFY(l.merge(file, &key));
        const BtsChannelInfo c = l.channels().first();
        QCOMPARE(c.barcode, QStringLiteral("CELL-7"));
        QCOMPARE(c.left.state, TimeLeft::Estimated);   // in the last record of cycle 3's discharge
        QCOMPARE(c.left.cycles, 2);
        QVERIFY(qAbs(c.left.seconds - 4 * 3600) < 1);
        // a schedule that does not fit where the test is
        l.setPlan(key, planFromText(QStringLiteral("5:0:0 2:0:0 L1x2 E")));
        QCOMPARE(l.channels().first().left.state, TimeLeft::NoMatch);
    }

    void names() {
        const BtsChannelKey a{0xC0A80118, 1, 6}, b{0xC0A80125, 1, 6};
        QCOMPARE(btsShortName(a, false), QStringLiteral("1-6"));
        QCOMPARE(btsShortName(a, true), QStringLiteral("24-1-6"));
        BtsChannelInfo x, y;
        x.key = a, y.key = b;
        QVERIFY(!btsSeveralUnits({}));
        QVERIFY(!btsSeveralUnits({x, x}));
        QVERIFY(btsSeveralUnits({x, y}));
    }

    void nothingSends() {
        // the live capture never looks up a function that sends
        QFile f(QStringLiteral(TEST_DATA "/../../src/core/pcaplive.cpp"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray src = f.readAll();
        QVERIFY(!src.contains("\"pcap_sendpacket\""));
        QVERIFY(!src.contains("\"pcap_inject\""));
        QVERIFY(!src.contains("sendqueue"));
        QVERIFY(src.contains("\"pcap_open_live\""));
    }

    // LibreCycler is listen-only: none of its sources (comments aside) uses anything that sends, and Drive stays off
    void listenOnly() {
        const QDir root(QStringLiteral(TEST_DATA "/../../src"));
        QStringList files;
        for (const QFileInfo &fi : QDir(root.filePath(QStringLiteral("cycler"))).entryInfoList({QStringLiteral("*.cpp"), QStringLiteral("*.h")}, QDir::Files))
            files << fi.absoluteFilePath();
        for (const QFileInfo &fi : QDir(root.filePath(QStringLiteral("core"))).entryInfoList(
                 {QStringLiteral("btslive.*"), QStringLiteral("btsfiles.*"), QStringLiteral("pcap*.*"), QStringLiteral("cycleplan.*")}, QDir::Files))
            files << fi.absoluteFilePath();
        QVERIFY(files.size() >= 20);
        static const char *banned[] = {"QTcpSocket", "QUdpSocket", "QAbstractSocket", "QNetworkAccessManager",
                                       "connectToHost", "pcap_sendpacket", "pcap_inject", "WSASend", "sendto",
                                       "::send(", "socket("};
        for (const QString &path : files) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QString src = QString::fromUtf8(f.readAll());
            src.remove(QRegularExpression(QStringLiteral("/\\*.*?\\*/"), QRegularExpression::DotMatchesEverythingOption));
            src.remove(QRegularExpression(QStringLiteral("//[^\\n]*")));
            for (const char *b : banned)
                QVERIFY2(!src.contains(QLatin1String(b)), qPrintable(QStringLiteral("%1 uses %2").arg(QFileInfo(path).fileName(), QLatin1String(b))));
            if (path.endsWith(QLatin1String("livedialog.cpp"))) {
                QVERIFY(src.contains(QLatin1String("drive_->setEnabled(false)")));
                QVERIFY(!src.contains(QLatin1String("drive_->setEnabled(true)")));
                QVERIFY(!src.contains(QLatin1String("drive_->setChecked")));
            }
        }
    }

    // live capture on the loopback interface, with a real TCP connection carrying the simulated cycler's frames.
    // Needs the capture permission: run in a user and network namespace, e.g.
    //   BTS_LIVE_LO=1 unshare -rn sh -c 'ip link set lo up; ./test_btslive liveLoopback'
    void liveLoopback() {
#ifdef __linux__
        if (!qEnvironmentVariableIsSet("BTS_LIVE_LO")) QSKIP("BTS_LIVE_LO not set");
        QString err;
        QVERIFY2(LiveCapture::available(&err), qPrintable(err));
        bool haveLo = false;
        for (const CaptureInterface &c : LiveCapture::interfaces(&err)) haveLo |= c.name == QLatin1String("lo");
        QVERIFY(haveLo);
        LiveCapture cap;
        QVERIFY2(cap.open(QStringLiteral("lo"), 8001, &err), qPrintable(err));
        // what the unit sends: the payloads of the simulated capture's unit-to-PC segments
        BtsSimOptions o;
        o.channels = 3;
        o.cycles = 2;
        o.start = 1.8e9;
        PcapReader rd;
        QVERIFY(rd.openData(simulatedBtsCapture(o), &err));
        QByteArray unitBytes;
        int sent = 0;
        CapturedPacket p;
        while (rd.next(&p)) {
            TcpSegment s;
            if (parseTcp(p, &s) && s.dstPort == 8001) unitBytes += s.payload;
        }
        BtsListener ref;
        feed(ref, unitBytes, 1400);
        const qint64 want = ref.stats().records;
        std::thread peer([&] {
            const int srv = socket(AF_INET, SOCK_STREAM, 0);
            int one = 1;
            setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(8001);
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            ::bind(srv, reinterpret_cast<sockaddr *>(&a), sizeof a);
            ::listen(srv, 1);
            const int cli = socket(AF_INET, SOCK_STREAM, 0);
            ::connect(cli, reinterpret_cast<sockaddr *>(&a), sizeof a);
            const int acc = accept(srv, nullptr, nullptr);
            for (int off = 0; off < unitBytes.size(); off += 1000) {   // the unit pushes, the PC reads
                const int n = int(std::min<qsizetype>(1000, unitBytes.size() - off));
                sent += int(::send(cli, unitBytes.constData() + off, size_t(n), 0));
                char buf[4096];
                (void)recv(acc, buf, sizeof buf, MSG_DONTWAIT);
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            ::close(cli);
            ::close(acc);
            ::close(srv);
        });
        BtsListener l;
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 8000 && l.stats().records < want) {
            CapturedPacket q;
            const int r = cap.next(&q);
            QVERIFY2(r >= 0, qPrintable(cap.error()));
            if (r == 1) l.add(q);
        }
        peer.join();
        qInfo() << "records" << l.stats().records << "of" << want << "bytes sent" << sent << "dropped" << cap.dropped();
        QCOMPARE(l.stats().records, want);
        QCOMPARE(l.stats().badFrames, 0);
        QCOMPARE(l.channels().size(), 3);
#else
        QSKIP("Linux only");
#endif
    }

    // the real captures (private): BTS_CAPTURE=a.pcapng[,b.pcapng]
    void realCapture() {
        const QString env = qEnvironmentVariable("BTS_CAPTURE");
        if (env.isEmpty()) QSKIP("BTS_CAPTURE not set");
        for (const QString &path : env.split(QLatin1Char(','))) {
            PcapReader r;
            QString err;
            QVERIFY2(r.open(path, &err), qPrintable(err));
            BtsListener l;
            CapturedPacket p;
            // BTS_TIMELINE=1: every change of a channel's test, state or step, with the capture's time
            const bool timeline = qEnvironmentVariableIsSet("BTS_TIMELINE");
            QHash<QString, QString> last;
            int unknownSeen = 0;
            while (r.next(&p)) {
                l.add(p);
                if (!timeline) continue;
                const QString when = QDateTime::fromMSecsSinceEpoch(qint64(p.time * 1000)).toString(QStringLiteral("HH:mm:ss"));
                for (const BtsChannelInfo &c : l.channels()) {
                    const QString st = QStringLiteral("test %1 %2 cycle %3 step %4").arg(c.testId).arg(btsStateName(c.status.state))
                                           .arg(c.status.cycle).arg(c.status.step);
                    if (last.value(btsChannelName(c.key)) != st) {
                        qInfo().noquote() << when << btsChannelName(c.key) << st;
                        last[btsChannelName(c.key)] = st;
                    }
                }
                const BtsStats u = l.stats();
                int n = 0;
                for (const BtsUnknown &x : u.unknown) n += x.count;
                if (n != unknownSeen) qInfo().noquote() << when << "unknown message";
                unknownSeen = n;
            }
            const BtsStats s = l.stats();
            qInfo().noquote() << path << "packets" << s.packets << "frames" << s.frames << "records" << s.records
                              << "duplicates" << s.duplicates << "bad" << s.badFrames << "holes" << s.holes << "lost" << s.lostBytes;
            for (const BtsUnknown &u : s.unknown)
                qInfo().noquote() << QStringLiteral("  unknown %1 type %2 len %3 fromPc %4 count %5")
                                         .arg(u.version, 2, 16).arg(u.type, 4, 16).arg(u.length).arg(u.fromPc).arg(u.count);
            QCOMPARE(s.badFrames, 0);
            for (const BtsChannelInfo &c : l.channels()) {
                const BtsTestKey k{c.key, c.testId};
                const CyclerData d = l.data(k);
                QString line = QStringLiteral("  %1 test %2 %3 cycle %4 step %5 (%6) %7 V %8 mA records %9")
                                   .arg(btsChannelName(c.key)).arg(c.testId).arg(btsStateName(c.status.state))
                                   .arg(c.status.cycle).arg(c.status.step).arg(stepName(newareStep(c.status.stepCode)))
                                   .arg(c.status.v, 0, 'f', 4).arg(c.status.i * 1e3, 0, 'f', 4).arg(c.records);
                if (!d.isEmpty()) {
                    const int n = d.size() - 1;
                    line += QStringLiteral(" | first seq %1 %2 V %3 mA %4 mAh | last seq %5 %6 V t %7 s started %8 | gaps %9")
                                .arg(d.seq[0]).arg(d.v[0], 0, 'f', 4).arg(d.i[0] * 1e3, 0, 'f', 4)
                                .arg((d.qCharge[0] + d.qDischarge[0]) * 1e3, 0, 'f', 5).arg(d.seq[n]).arg(d.v[n], 0, 'f', 4)
                                .arg(d.t[n], 0, 'f', 1).arg(d.started.toString(Qt::ISODate)).arg(l.gaps(k).size());
                    // the status agrees with the latest record
                    QVERIFY(c.status.testId == 0 || c.status.testId == c.testId);
                    if (c.status.state == BtsRunning) QVERIFY(qAbs(c.status.v - d.v[n]) < 0.5);
                }
                qInfo().noquote() << line;
            }
        }
    }

private slots:
    void elapsed() {
        BtsChannelInfo c;
        const double now = 1.8e9;
        c.testId = 7;
        QVERIFY(elapsedText(btsTestSeconds(c)).isEmpty());
        c.hasStatus = true, c.statusTime = c.lastHeardTime = now;
        c.status.testId = 7, c.status.state = BtsRunning, c.status.stepCode = newareCode(CycStep::CcCharge), c.status.step = 2;
        c.status.stepTime = 600, c.status.testTime = 12 * 86400 + 4 * 3600 + 1800;   // listening began in the middle of the test
        QCOMPARE(elapsedText(btsTestSeconds(c)), QString("12 d 4 h"));
        c.status.testTime = 1e13;   // some units send no time in this field
        QVERIFY(elapsedText(btsTestSeconds(c)).isEmpty());
        c.status.testTime = 100000;
        c.records = 1, c.lastRecordTime = now - 30, c.recordReading = c.status, c.recordReading.testTime = 5 * 3600 + 20 * 60;
        QCOMPARE(elapsedText(btsTestSeconds(c)), QString("5 h 20 min"));   // the record's time counts
        QCOMPARE(elapsedText(btsTestSeconds(c)), QString("5 h 20 min"));   // not heard any more
        for (const int state : {int(BtsUserStop), int(BtsProtection)}) {
            c.status.state = state;
            QCOMPARE(elapsedText(btsTestSeconds(c)), QString("5 h 20 min"));
        }
        c.status.state = 0, c.status.stepCode = kNewareEndStep;   // finished
        QCOMPARE(elapsedText(btsTestSeconds(c)), QString("5 h 20 min"));
        c.testId = 8;   // the next test: nothing of the one before
        QVERIFY(elapsedText(btsTestSeconds(c)).isEmpty());
        QCOMPARE(elapsedText(59), QString("< 1 min"));
        QCOMPARE(elapsedText(86399), QString("23 h 59 min"));
        QCOMPARE(elapsedText(86400), QString("1 d 0 h"));
    }
};

QTEST_GUILESS_MAIN(TestBtsLive)
#include "test_btslive.moc"
