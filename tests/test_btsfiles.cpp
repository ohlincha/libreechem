// BTS's own files as LibreCycler finds them on the BTS PC: reading with full sharing, finding the BTS folder, .ndc
// files matched to the tests heard by content or by identity, temporary .raw files, files being written, formats not
// known. All on synthetic files written here in a fake BTSServer80 tree.
#include "core/btsfiles.h"
#include "core/btslive.h"
#include "core/inflate.h"
#include "core/neware.h"
#include "core/pcapfile.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <atomic>
#include <cstring>
#include <thread>
#include <mutex>

using namespace echem;

namespace {
template <typename T>
void put(QByteArray &b, int at, T v) {
    v = qToLittleEndian(v);
    std::memcpy(b.data() + at, &v, sizeof(T));
}
// a record of test `test` on sub-unit 1, channel ch: each channel has its own voltages
BtsRecord rec(int ch, quint32 test, quint32 seq) {
    BtsRecord r;
    r.unit = 1;
    r.channel = ch;
    r.testId = test;
    r.seq = seq;
    r.cycle = 1 + int(seq / 20);
    r.step = 2;
    r.stepCode = 7;
    r.testTime = 60.0 * seq;
    r.stepTime = r.testTime;
    r.v = 3.0 + 0.1 * ch + seq * 5e-4;
    r.i = 0.0013 + 1e-5 * ch;
    r.qCharge = 1e-4 * seq;
    r.eCharge = 3.7e-4 * seq;
    r.at = QDateTime(QDate(2026, 12, 17), QTime(10, 0, 0)).addSecs(qint64(r.testTime));
    return r;
}
QByteArray recordsFrame(const QVector<BtsRecord> &recs) {
    QByteArray p(6, '\0');
    p[1] = char(recs.size());
    put<quint32>(p, 2, 0x1000);
    for (const BtsRecord &r : recs) p += encodeRecordA(r);
    return makeBtsFrame(0x25, 0xfe, BtsRecordsA, p);
}
// heard on the network: the unit at ip sends these records
void hear(BtsListener &l, const QVector<BtsRecord> &recs, quint32 ip = 0xC0A80125, quint16 port = 50002) {
    static QMap<quint32, quint32> nextSeq;
    QByteArray bytes;
    for (const BtsRecord &r : recs) bytes += recordsFrame({r});
    TcpSegment s;
    s.srcIp = ip, s.dstIp = 0xC0A801FA, s.srcPort = port, s.dstPort = 8001;
    s.seq = nextSeq.value(ip ^ port, 1000);
    s.flags = TcpAck;
    s.payload = bytes;
    nextSeq[ip ^ port] = s.seq + quint32(bytes.size());
    l.add(s);
}
QVector<BtsRecord> range(int ch, quint32 test, quint32 from, quint32 to) {
    QVector<BtsRecord> v;
    for (quint32 s = from; s <= to; ++s) v << rec(ch, test, s);
    return v;
}
// a data .ndc of version 5 as BTS 8 writes it: 4096-byte pages, 87-byte slots from 125 (the record's marker at 7)
QByteArray ndc5(const QVector<BtsRecord> &recs) {
    QByteArray d(4096, '\0');
    d[0] = 1, d[2] = 5;
    int k = 0;
    while (k < recs.size()) {
        QByteArray page(4096, '\0');
        for (int o = 125; o + 87 <= 4096 - 56 && k < recs.size(); o += 87, ++k) {
            QByteArray r = encodeRecordA(recs[k]).left(87);
            for (int j = 0; j < 7; ++j) r[j] = 0;
            r[7] = char(0x55);
            page.replace(o, 87, r);
        }
        d += page;
    }
    return d;
}
// version 2: a 517-byte header, then the 94-byte records with their identity
QByteArray ndc2(const QVector<BtsRecord> &recs) {
    QByteArray d(517, '\0');
    d[0] = 1, d[2] = 2;
    for (const BtsRecord &r : recs) d += encodeRecordA(r);
    return d;
}
void write(const QString &path, const QByteArray &b, bool append = false) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(append ? QIODevice::Append : QIODevice::WriteOnly));
    f.write(b);
    QVERIFY(f.flush());
    QVERIFY(f.setFileTime(QDateTime::currentDateTime().addSecs(-120), QFileDevice::FileModificationTime));
}
void touch(const QString &path, const QDateTime &t) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::ReadWrite));
    QVERIFY(f.setFileTime(t, QFileDevice::FileModificationTime));
}
int openFds() {
#ifdef __linux__
    return int(QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).size());
#else
    return 0;
#endif
}
}  // namespace

class TestBtsFiles : public QObject {
    Q_OBJECT
private slots:
    void stableSharedSnapshot() {
        QTemporaryDir tmp;
        const QString path = tmp.filePath(QStringLiteral("test.raw"));
        write(path, QByteArray(4096, 'a'));
        QByteArray data;
        QString error;
        touch(path, QDateTime::currentDateTime());
        QVERIFY(!readFileShared(path, &data, &error));
        QVERIFY(data.isEmpty());
        // a file the user opens (not BTS's own): read at once, the same way
        QVERIFY2(readFileShared(path, &data, &error, -1, false), qPrintable(error));
        QCOMPARE(data.size(), 4096);
        QVERIFY(insideBtsFolder(QStringLiteral("C:/NEWARE/BTSServer80/NdcFile/20250321/a.ndc")));
        QVERIFY(insideBtsFolder(QStringLiteral("/x/TmpFile/b.raw")));
        QVERIFY(!insideBtsFolder(QStringLiteral("/home/u/data/test.ndax")));
        touch(path, QDateTime::currentDateTime().addSecs(-120));
        const int fds = openFds();
        QVERIFY2(readFileShared(path, &data, &error), qPrintable(error));
        QCOMPARE(data, QByteArray(4096, 'a'));
        QVERIFY(readFileShared(path, &data, nullptr, 4));
        QCOMPARE(data, QByteArray("aaaa"));
#ifndef Q_OS_WIN
        const QString link = tmp.filePath(QStringLiteral("link.raw"));
        QVERIFY(QFile::link(path, link));
        QVERIFY(!readFileShared(link, &data, &error));
#endif
        QVERIFY(QFile::remove(path));
        QVERIFY(!readFileShared(path, &data, &error));
        QCOMPARE(openFds(), fds);
    }

    void locate() {
        QTemporaryDir tmp;
        const QString root = tmp.filePath(QStringLiteral("NEWARE/BTSServer80"));
        QVERIFY(QDir().mkpath(root + QStringLiteral("/bin")));
        QVERIFY(QDir().mkpath(root + QStringLiteral("/NdcFile/20261217")));
        QVERIFY(QDir().mkpath(root + QStringLiteral("/TmpFile/240037")));
        QVERIFY(QDir().mkpath(tmp.filePath(QStringLiteral("NEWARE/BTSClient80"))));
        const QString want = QDir(root).absolutePath();
        QCOMPARE(btsRootOf(root + QStringLiteral("/bin")), want);              // the service's program folder
        QCOMPARE(btsRootOf(tmp.filePath(QStringLiteral("NEWARE"))), want);       // the install folder
        QCOMPARE(btsRootOf(root + QStringLiteral("/NdcFile/20261217")), want);
        QVERIFY(btsRootOf(tmp.path()).isEmpty());
        QCOMPARE(btsDataFolders(want), (QStringList{want + QStringLiteral("/NdcFile"), want + QStringLiteral("/TmpFile")}));
        qputenv("LIBRECYCLER_BTSDIR", tmp.filePath(QStringLiteral("NEWARE")).toLocal8Bit());
        QString how;
        QCOMPARE(locateBtsFolder(&how), want);
        QCOMPARE(how, QStringLiteral("LIBRECYCLER_BTSDIR"));
        qunsetenv("LIBRECYCLER_BTSDIR");
    }

    void readers() {
        // version 5: no identity; a page cut short (being written) gives the complete pages only
        const QByteArray five = ndc5(range(3, 301, 1, 100));
        CyclerData d;
        NdcIdentity id;
        QString err;
        QVERIFY2(readNdcData(five, nullptr, nullptr, &d, &err, &id), qPrintable(err));
        QCOMPARE(d.size(), 100);
        QCOMPARE(d.seq.first(), 1);
        QCOMPARE(d.seq.last(), 100);
        QCOMPARE(id.testId, 0u);
        QVERIFY(qAbs(d.v[9] - rec(3, 301, 10).v) < 1e-9);
        QVERIFY(qAbs(d.i[9] - rec(3, 301, 10).i) < 1e-9);
        QVERIFY(readNdcData(five.left(4096 * 3 + 1000), nullptr, nullptr, &d, &err));
        QCOMPARE(d.size(), 90);   // two full pages of 45
        // version 2: identity; a cut record and a record that does not parse end the data
        QByteArray two = ndc2(range(4, 302, 1, 30));
        QVERIFY(readNdcData(two + encodeRecordA(rec(4, 302, 31)).left(50), nullptr, nullptr, &d, &err, &id));
        QCOMPARE(d.size(), 30);
        QCOMPARE(id.unit, 1);
        QCOMPARE(id.channel, 4);
        QCOMPARE(id.testId, 302u);
        QByteArray bad = encodeRecordA(rec(4, 302, 31));
        put<qint32>(bad, 82, 777);   // a current range that does not exist: garbage
        QVERIFY(readNdcData(two + bad + encodeRecordA(rec(4, 302, 32)), nullptr, nullptr, &d, &err));
        QCOMPARE(d.size(), 30);
        // not data, or a version not known
        QByteArray log(8192, '\0');
        log[0] = 9, log[2] = 5;
        QVERIFY(!readNdcData(log, nullptr, nullptr, &d, &err));
        QByteArray v99 = five;
        v99[2] = 99;
        QVERIFY(!readNdcData(v99, nullptr, nullptr, &d, &err));
        QVERIFY(err.contains(QLatin1String("99")));
        QByteArray v11 = five;
        v11[2] = 11;
        QVERIFY(!readNdcData(v11, nullptr, nullptr, &d, &err));   // needs its parts
        // .raw: the records back to back, found among other bytes; nothing from junk
        QByteArray raw = QByteArray(13, '\x55');
        for (const BtsRecord &r : range(3, 301, 56, 59)) raw += encodeRecordA(r);
        raw += QByteArray(100, '\0');
        const QVector<BtsRecord> got = decodeBtsRaw(raw);
        QCOMPARE(got.size(), 4);
        QCOMPARE(got.first().seq, 56u);
        QCOMPARE(got.last().testId, 301u);
        QVERIFY(decodeBtsRaw(QByteArray(5000, '\x55')).isEmpty());
        const CyclerData rd = btsRecordsToData(got + got);
        QCOMPARE(rd.size(), 4);
        QCOMPARE(rd.testId, 301);
    }

    void matching() {
        BtsListener l;
        hear(l, range(3, 301, 50, 56) + range(3, 301, 59, 60));   // 57-58 missed
        hear(l, range(4, 302, 40, 60));
        const BtsTestKey k3{{0xC0A80125, 1, 3}, 301}, k4{{0xC0A80125, 1, 4}, 302};
        QCOMPARE(l.tests().size(), 2);
        // by content: the records both hold agree
        CyclerData d;
        QVERIFY(readNdcData(ndc5(range(3, 301, 1, 55)), nullptr, nullptr, &d, nullptr));
        int agree = 0;
        QVERIFY(l.matchByContent(d, &agree) == k3);
        QCOMPARE(agree, 6);
        // none in common yet, or values that differ: no match
        QVERIFY(readNdcData(ndc5(range(4, 302, 1, 35)), nullptr, nullptr, &d, nullptr));
        QVERIFY(!l.matchByContent(d));
        QVERIFY(readNdcData(ndc5(range(5, 302, 1, 50)), nullptr, nullptr, &d, nullptr));   // same numbers, other cell
        QVERIFY(!l.matchByContent(d));
        // by identity; the same test number on a second unit makes it ambiguous
        QVERIFY(l.matchById(1, 4, 302) == k4);
        QVERIFY(!l.matchById(1, 4, 999));
        hear(l, range(4, 302, 10, 12), 0xC0A80118, 50003);
        QVERIFY(!l.matchById(1, 4, 302));
    }

    void historyFromFolder() {
        QTemporaryDir tmp;
        const QString root = tmp.filePath(QStringLiteral("BTSServer80"));
        const QString day = root + QStringLiteral("/NdcFile/20261217/");
        QDir().mkpath(root + QStringLiteral("/bin"));
        QDir().mkpath(root + QStringLiteral("/Data"));
        write(day + QStringLiteral("20261210_101500_240037_1_3_301.ndc"), ndc5(range(3, 301, 1, 55)));
        QByteArray log(8192, '\0');
        log[0] = 9, log[2] = 5;
        write(day + QStringLiteral("20261210_101500_240037_1_3_301_log.ndc"), log);
        const QString b = day + QStringLiteral("x.ndc");   // its name says nothing
        write(b, ndc5(range(4, 302, 1, 35)));
        QByteArray v99(8192, '\0');
        v99[0] = 1, v99[2] = 99;
        write(day + QStringLiteral("other.ndc"), v99);
        QByteArray raw;
        for (const BtsRecord &r : range(3, 301, 56, 59)) raw += encodeRecordA(r);
        write(root + QStringLiteral("/TmpFile/240037/20261217100000_00000000000000001000_00000000000000001376.raw"), raw);
        write(root + QStringLiteral("/TmpFile/240037/junk.raw"), QByteArray(3000, '\x11'));
        write(root + QStringLiteral("/NdcFile/20261201/old.ndc"), ndc5(range(6, 290, 1, 5)));

        BtsListener l;
        std::mutex mx;
        BtsFileHistory h(root);
        h.poll(l, mx);   // nothing heard yet: nothing to do
        QCOMPARE(h.polls(), 0);
        hear(l, range(3, 301, 50, 56) + range(3, 301, 59, 60));
        hear(l, range(4, 302, 40, 60));
        const BtsTestKey k3{{0xC0A80125, 1, 3}, 301}, k4{{0xC0A80125, 1, 4}, 302};
        QVERIFY(!l.gaps(k3).isEmpty());

        h.poll(l, mx);
        // test 301: records 1-55 from the .ndc, 57-58 from the temporary file: complete
        QCOMPARE(l.data(k3).size(), 60);
        QVERIFY(l.gaps(k3).isEmpty());
        QCOMPARE(l.mergedFiles(k3).size(), 1);
        const QStringList n3 = h.notes(k3);
        QVERIFY2(n3.contains(QStringLiteral("History from BTS's file 20261210_101500_240037_1_3_301.ndc: records 1–55.")),
                 qPrintable(n3.join(QLatin1Char('|'))));
        QVERIFY(n3.contains(QStringLiteral("Recent records from BTS's temporary files: records 56–59.")));
        // test 302: its file has no record in common with the network yet
        QCOMPARE(l.data(k4).size(), 21);
        QVERIFY(h.notes(k4).isEmpty());
        // the format not known is reported plainly; the log part and junk say nothing
        const QStringList p = h.problems();
        QCOMPARE(p.size(), 1);
        QVERIFY(p.first().contains(QLatin1String("other.ndc")));
        QVERIFY(p.first().contains(QLatin1String("ndc version 99")));

        // BTS adds its next records to the file: now they overlap, and the history comes in
        write(b, ndc5(range(4, 302, 1, 45)));
        touch(b, QDateTime::currentDateTime().addSecs(-110));
        h.poll(l, mx);
        QCOMPARE(l.data(k4).size(), 60);
        QVERIFY(l.gaps(k4).isEmpty());
        QCOMPARE(h.notes(k4), QStringList{QStringLiteral("History from BTS's file x.ndc: records 1–45.")});

        // a file being written (cut in the middle of a page) reads up to its last complete page; unchanged files are
        // not read again; a removed temporary file is forgotten
        QVERIFY(QFile::remove(root + QStringLiteral("/TmpFile/240037/20261217100000_00000000000000001000_00000000000000001376.raw")));
        const quint64 v3 = l.version(k3);
        h.poll(l, mx);
        QCOMPARE(l.version(k3), v3);
    }

    void historyByIdentityAndAllFiles() {
        // Identity alone does not establish time alignment. Old files are read when requested.
        QTemporaryDir tmp;
        const QString root = tmp.filePath(QStringLiteral("BTSServer80"));
        write(root + QStringLiteral("/NdcFile/20250321/a.ndc"), ndc2(range(2, 101, 1, 20)));
        touch(root + QStringLiteral("/NdcFile/20250321/a.ndc"), QDateTime::currentDateTime().addDays(-30));
        BtsListener l;
        std::mutex mx;
        hear(l, range(2, 101, 30, 32));
        const BtsTestKey k{{0xC0A80125, 1, 2}, 101};
        BtsFileHistory recent(root);
        recent.poll(l, mx);
        QCOMPARE(l.data(k).size(), 3);   // older than 6 h: a test not running, not read
        BtsFileHistory::Options o;
        o.recentHours = 0;
        BtsFileHistory all(root, o);
        all.poll(l, mx);
        QCOMPARE(l.data(k).size(), 3);
        QVERIFY(all.notes(k).isEmpty());
        hear(l, range(2, 101, 18, 19));
        all.poll(l, mx, QDateTime::currentMSecsSinceEpoch() + 121000);
        QCOMPARE(l.data(k).size(), 23);
        QCOMPARE(all.notes(k), QStringList{QStringLiteral("History from BTS's file a.ndc: records 1–20.")});
    }

    void oldFileOfLongStep() {
        // a test in one long step: BTS leaves its file untouched for hours; it is read at the next look, since the
        // test heard lacks its start
        QTemporaryDir tmp;
        const QString root = tmp.filePath(QStringLiteral("BTSServer80"));
        write(root + QStringLiteral("/NdcFile/20250321/a.ndc"), ndc2(range(2, 101, 1, 19)));
        touch(root + QStringLiteral("/NdcFile/20250321/a.ndc"), QDateTime::currentDateTime().addSecs(-8 * 3600));
        BtsListener l;
        std::mutex mx;
        hear(l, range(2, 101, 12, 19));
        const BtsTestKey k{{0xC0A80125, 1, 2}, 101};
        QVERIFY(l.historyMissing());
        BtsFileHistory h(root);
        h.poll(l, mx);
        QCOMPARE(l.data(k).size(), 8);   // the first look leaves old files aside
        h.poll(l, mx);
        QCOMPARE(l.data(k).size(), 19);
        QVERIFY(!l.historyMissing());
        QCOMPARE(h.notes(k), QStringList{QStringLiteral("History from BTS's file a.ndc: records 1–19.")});
    }

    // the unit counts its schedule's loops, BTS's file counts a cycle from each charge after a discharge (12-18, test
    // 255: the file's cycle went 206 -> 207 at a charge while the unit stayed at 200): the file still merges, and the
    // whole test, records heard after it included, is counted the file's way
    void cycleCountsDiffer() {
        auto at = [](quint32 seq, int code, int cycle) {
            BtsRecord r = rec(2, 101, seq);
            r.stepCode = code;   // 2 CC discharge, 4 rest, 1 CC charge
            r.step = code;
            r.cycle = cycle;
            r.i = code == 2 ? -0.0013 : code == 4 ? 0 : 0.0013;
            return r;
        };
        // the file's view: discharge 1-6, rest 7, charge 8-10 (cycle 2 from 8)
        QVector<BtsRecord> file;
        for (quint32 q = 1; q <= 10; ++q) file << at(q, q <= 6 ? 2 : q == 7 ? 4 : 1, q <= 7 ? 1 : 2);
        // the unit's view of the same records 5-10: its loop counter 7 throughout
        QVector<BtsRecord> heard;
        for (quint32 q = 5; q <= 10; ++q) heard << at(q, q <= 6 ? 2 : q == 7 ? 4 : 1, 7);
        BtsListener l;
        hear(l, heard);
        const BtsTestKey k{{0xC0A80125, 1, 2}, 101};
        CyclerData d = btsRecordsToData(file);
        d.path = QStringLiteral("a.ndc");
        QVERIFY(l.mergeInto(k, d));
        // heard after the file: discharge 11-12, charge 13 (a new cycle, 3)
        hear(l, {at(11, 2, 7), at(12, 2, 7), at(13, 1, 8)});
        const CyclerData m = l.data(k);
        QCOMPARE(m.size(), 13);
        QCOMPARE(m.cycle[0], 1);
        QCOMPARE(m.cycle[7], 2);    // record 8: the charge after the first discharge
        QCOMPARE(m.cycle[11], 2);   // record 12: a discharge heard, still cycle 2
        QCOMPARE(m.cycle[12], 3);   // record 13: the next charge
    }

    // records heard without their test time (read 0) among others: the time offset is taken from the timed ones only
    // (12-21, upstairs BTS: such rows refused the history of three tests out of six)
    void heardWithoutTime() {
        QVector<BtsRecord> file, heard;
        for (quint32 q = 1; q <= 20; ++q) file << rec(2, 101, q);
        for (quint32 q = 15; q <= 25; ++q) {
            BtsRecord r = rec(2, 101, q);
            if (q % 3 == 0) r.testTime = r.stepTime = 0;
            heard << r;
        }
        BtsListener l;
        hear(l, heard);
        const BtsTestKey k{{0xC0A80125, 1, 2}, 101};
        CyclerData d = btsRecordsToData(file);
        d.path = QStringLiteral("a.ndc");
        QVERIFY(l.mergeInto(k, d));
        const CyclerData m = l.data(k);
        QCOMPARE(m.size(), 25);
        for (int j = 1; j < 20; ++j) QVERIFY(m.t[j] > m.t[j - 1]);   // untimed rows in the file took its times
        QCOMPARE(m.t[14], 900.0);                                          // record 15: heard untimed
        // timed rows that disagree are still refused
        BtsListener l2;
        QVector<BtsRecord> off = heard;
        for (BtsRecord &r : off) if (r.testTime > 0 && r.seq == 16) r.testTime += 500, r.stepTime += 500;
        hear(l2, off);
        QVERIFY(!l2.mergeInto(k, d));
        // none timed: only a file named after the test
        BtsListener l3;
        QVector<BtsRecord> untimed = heard;
        for (BtsRecord &r : untimed) r.testTime = r.stepTime = 0;
        hear(l3, untimed);
        QVERIFY(!l3.mergeInto(k, d));
        QVERIFY(l3.mergeInto(k, d, true));
    }

    // a file named after the test may end before the first record heard (BTS adds records every 5 minutes): merged
    // when named, not by content alone, and not if it reaches past the records heard (12-19, BTS PC)
    void namedFileBeforeHeard() {
        QVector<BtsRecord> file, heard;
        for (quint32 q = 1; q <= 10; ++q) file << rec(2, 101, q);
        for (quint32 q = 11; q <= 15; ++q) heard << rec(2, 101, q);
        BtsListener l;
        hear(l, heard);
        const BtsTestKey k{{0xC0A80125, 1, 2}, 101};
        CyclerData d = btsRecordsToData(file);
        d.path = QStringLiteral("20260529_094529_250024_1_2_101.ndc");
        QVERIFY(!l.mergeInto(k, d));
        QVERIFY(l.mergeInto(k, d, true));
        QCOMPARE(l.data(k).size(), 15);
        BtsListener l2;
        hear(l2, heard);
        QVector<BtsRecord> later;
        for (quint32 q = 16; q <= 20; ++q) later << rec(2, 101, q);
        CyclerData d2 = btsRecordsToData(later);
        QVERIFY(!l2.mergeInto(k, d2, true));
    }

    // BTS_DIR=BTSServer80 folder + BTS_CAPTURE=a.pcapng (private): the capture heard, then BTS's own files read as
    // LibreCycler does on the BTS PC; prints what each test got
    void realFolder() {
        const QString dir = qEnvironmentVariable("BTS_DIR"), cap = qEnvironmentVariable("BTS_CAPTURE");
        if (dir.isEmpty() || cap.isEmpty()) QSKIP("BTS_DIR and BTS_CAPTURE not set");
        BtsListener l;
        std::mutex mx;
        for (const QString &path : cap.split(QLatin1Char(','))) {
            PcapReader r;
            QString err;
            QVERIFY2(r.open(path, &err), qPrintable(err));
            CapturedPacket p;
            while (r.next(&p)) l.add(p);
        }
        // each data file on its own: what it holds, and how it compares with the records heard
        QDirIterator di(dir, {QStringLiteral("*.ndc")}, QDir::Files, QDirIterator::Subdirectories);
        while (di.hasNext()) {
            const QString f = di.next();
            QByteArray b, run, step;
            QString err;
            int type = 0, version = 0;
            QVERIFY(readFileShared(f, &b, &err));
            if (!ndcFileInfo(b, &type, &version) || type != 1) continue;
            const QString stem = f.left(f.size() - 4);
            readFileShared(stem + QStringLiteral("_runInfo.ndc"), &run, &err);
            readFileShared(stem + QStringLiteral("_step.ndc"), &step, &err);
            CyclerData d;
            NdcIdentity id;
            const bool ok = readNdcData(b, run.isEmpty() ? nullptr : &run, step.isEmpty() ? nullptr : &step, &d, &err, &id);
            qInfo().noquote() << QFileInfo(f).fileName() << "version" << version << "read" << ok << err << "records" << d.size()
                              << (d.isEmpty() ? QString() : QStringLiteral("seq %1-%2 last %3 V %4 mA t %5").arg(d.seq.first()).arg(d.seq.last())
                                                                    .arg(d.v.last()).arg(d.i.last() * 1e3).arg(d.t.last()));
            if (!d.isEmpty()) {
                const auto byId = id.testId ? l.matchById(id.unit, id.channel, id.testId) : std::optional<BtsTestKey>();
                const auto byContent = l.matchByContent(d);
                qInfo().noquote() << "  identity" << id.unit << id.channel << id.testId << "by id" << bool(byId) << "by content"
                                  << (byContent ? btsChannelName(byContent->ch) : QStringLiteral("none"));
                if (byContent && qEnvironmentVariableIsSet("BTS_TRYMERGE")) {
                    CyclerData copy = d;
                    copy.path = f;
                    qInfo() << "  mergeInto" << l.mergeInto(*byContent, copy);
                }
            }
            for (const BtsChannelInfo &c : l.channels()) {
                const CyclerData h = l.data(BtsTestKey{c.key, c.testId});
                if (h.isEmpty() || d.isEmpty() || c.testId != 255) continue;
                for (int j = 0; j < d.size(); ++j)
                    if (d.seq[j] == h.seq.first()) {
                        qInfo().noquote() << "  heard" << btsChannelName(c.key) << "seq" << h.seq.first() << "V" << h.v.first()
                                          << "I" << h.i.first() << "t" << h.t.first() << "| file V" << d.v[j] << "I" << d.i[j] << "t" << d.t[j];
                        break;
                    }
            }
        }
        BtsFileHistory::Options o;
        o.recentHours = 0;
        BtsFileHistory h(dir, o);
        const qint64 now = QDateTime::currentMSecsSinceEpoch() + 3600000;
        for (int k = 0; k < 3; ++k) h.poll(l, mx, now + k * 200000);
        for (const QString &pr : h.problems()) qInfo().noquote() << "problem:" << pr;
        for (const BtsChannelInfo &c : l.channels()) {
            const BtsTestKey key{c.key, c.testId};
            const CyclerData d = l.data(key);
            qInfo().noquote() << btsChannelName(c.key) << "test" << c.testId << "records" << d.size()
                              << (d.isEmpty() ? QString() : QStringLiteral("seq %1-%2").arg(d.seq.first()).arg(d.seq.last()))
                              << "missing from" << l.historyMissingFrom() << h.notes(key).join(QStringLiteral("; "));
        }
    }

    // BTS_NDAX=a.ndax,b.ndax (private, beryllium (private)): each .ndax's parts laid out as BTSServer keeps
    // them (X.ndc beside X_runInfo.ndc, X_step.ndc), read on their own; the last records "heard" bring the rest in
    void realNdax() {
        const QStringList files = qEnvironmentVariable("BTS_NDAX").split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (files.isEmpty()) QSKIP("BTS_NDAX not set");
        for (const QString &path : files) {
            CyclerData ref;
            QString err;
            QVERIFY2(readNeware(path, &ref, &err), qPrintable(err));
            ZipReader zip;
            QVERIFY(zip.open(path, &err));
            QTemporaryDir tmp;
            const QString day = tmp.filePath(QStringLiteral("BTSServer80/NdcFile/20250321/"));
            const QString stem = QStringLiteral("20250321_142400_240037_1_1_%1").arg(ref.testId);
            for (const QString &n : zip.names()) {
                if (!n.endsWith(QLatin1String(".ndc"))) continue;
                QByteArray b;
                QVERIFY(zip.read(n, &b, &err));
                write(day + stem + n.mid(4), b);   // data.ndc -> stem.ndc, data_log.ndc -> stem_log.ndc
            }
            int type = 0, version = 0;
            QByteArray data;
            QVERIFY(readFileShared(day + stem + QStringLiteral(".ndc"), &data, &err));
            QVERIFY(ndcFileInfo(data, &type, &version));
            qInfo("%s: ndc version %d, %d records, test %lld", qPrintable(QFileInfo(path).fileName()), version,
                  ref.size(), ref.testId);
            // heard: the last 10 records, as the unit sends them
            QVector<BtsRecord> heard;
            for (int j = ref.size() - 10; j < ref.size(); ++j) {
                BtsRecord r;
                r.unit = 1, r.channel = 1, r.testId = quint32(ref.testId), r.seq = quint32(ref.seq[j]);
                r.cycle = ref.cycle[j], r.step = ref.step[j], r.stepCode = newareCode(ref.kind[j]);
                r.testTime = ref.t[j], r.stepTime = ref.stepT[j], r.v = ref.v[j], r.i = ref.i[j];
                r.at = QDateTime(QDate(2025, 3, 21), QTime(14, 24));
                heard << r;
            }
            BtsListener l;
            std::mutex mx;
            hear(l, heard);
            BtsFileHistory::Options o;
            o.recentHours = 0;
            BtsFileHistory h(tmp.filePath(QStringLiteral("BTSServer80")), o);
            h.poll(l, mx);
            const BtsTestKey k{{0xC0A80125, 1, 1}, quint32(ref.testId)};
            QVERIFY2(h.problems().isEmpty(), qPrintable(h.problems().join(QLatin1Char('|'))));
            const CyclerData got = l.data(k);
            QCOMPARE(got.size(), ref.size());
            for (int j = 0; j < ref.size(); j += 97) {
                QCOMPARE(got.seq[j], ref.seq[j]);
                QVERIFY(qAbs(got.v[j] - ref.v[j]) < 1e-6);
                QVERIFY(qAbs(got.i[j] - ref.i[j]) < 1e-9);
            }
            QCOMPARE(h.notes(k).size(), 1);
            qInfo("%s", qPrintable(h.notes(k).first()));
        }
    }
};

QTEST_GUILESS_MAIN(TestBtsFiles)
#include "test_btsfiles.moc"
