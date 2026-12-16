// the 1010E message layer: framing, numbers, splitting a byte stream, points
#include "core/g1010.h"

#include <QtTest>

using namespace echem::g1010;

class TestG1010 : public QObject {
    Q_OBJECT
private slots:
    void setters() {
        // a 12-byte setting: length, sum 0, tag twice, code big-endian, two zero bytes, the value big-endian
        QCOMPARE(setInt(5, 0x040d, 2).toHex(), QByteArray("0c000505040d000000000002"));
        QCOMPARE(setFloat(5, 0x045a, 0.25f).toHex(), QByteArray("0c000505045a00003e800000"));
        QCOMPARE(setInt(1, 0x0503, -1).toHex(), QByteArray("0c0001010503" "0000ffffffff"));
    }
    void sums() {
        QByteArray m = setInt(5, 0x040d, 2);
        QVERIFY(checksumOk(m));   // 0 = not filled in
        m[1] = char(checksum(m));
        QCOMPARE(uint8_t(m[1]), uint8_t((0x0c + 5 + 5 + 4 + 0x0d + 2) & 0xff));
        QVERIFY(checksumOk(m));
        m[11] = 3;
        QVERIFY(!checksumOk(m));
    }
    void numbers() {
        QByteArray b(8, '\0');
        putFloat(b, 0, -1.5f);
        putInt(b, 4, 123456789);
        QCOMPARE(getFloat(b, 0), -1.5f);
        QCOMPARE(getInt(b, 4), 123456789);
        QCOMPARE(getShort(QByteArray::fromHex("0901"), 0), uint16_t(0x0901));
    }
    void reader() {
        // two messages split over three transfers, with stray bytes in front
        const QByteArray a = setInt(5, 0x040e, 0), c = setFloat(7, 0x045b, 1.0f);
        const QByteArray all = QByteArray::fromHex("00ff") + a + c;
        Reader r;
        r.feed(all.left(5));
        Message m;
        QVERIFY(!r.next(&m));
        r.feed(all.mid(5, 10));
        QVERIFY(r.next(&m));
        QCOMPARE(m.code, uint16_t(0x040e));
        QCOMPARE(m.tag, uint8_t(5));
        QCOMPARE(m.bytes, a);
        QVERIFY(!r.next(&m));
        r.feed(all.mid(15));
        QVERIFY(r.next(&m));
        QCOMPARE(m.code, uint16_t(0x045b));
        QCOMPARE(getFloat(m.bytes, 8), 1.0f);
        QCOMPARE(r.skipped(), 2);
        QCOMPARE(r.pending(), 0);
    }
    void point() {
        QByteArray p(0x34, '\0');
        p[0] = 0x34;
        p[2] = p[3] = 9;
        p[4] = 0x09;
        p[5] = 0x01;
        putInt(p, 8, 42);
        p[12] = 3;
        const int at[8] = {0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x2c, 0x30};
        for (int k = 0; k < 8; ++k) putFloat(p, at[k], float(k) + 0.5f);
        p[0x28] = 0x01;
        p[0x29] = 0x02;
        Reader r;
        r.feed(p);
        Message m;
        QVERIFY(r.next(&m));
        RawPoint pt;
        QVERIFY(parsePoint(m, &pt));
        QCOMPARE(pt.index, 42u);
        QCOMPARE(pt.status[0], uint8_t(3));
        QCOMPARE(pt.value[6], 6.5f);
        QCOMPARE(pt.word[0], uint16_t(0x0102));
    }
};

QTEST_APPLESS_MAIN(TestG1010)
#include "test_g1010.moc"
