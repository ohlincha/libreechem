// the 1010E message layer: framing, numbers, splitting a byte stream, points
#include "core/g1010.h"
#include "core/g1010dev.h"

#include <QtTest>

using namespace echem::g1010;

class TestG1010 : public QObject {
    Q_OBJECT
private slots:
    // the connect sequence, byte for byte as the vendor software sends it (logged against a stand-in instrument)
    void handshake() {
        struct Fake : echem::G1010Link::Transport {
            QList<QByteArray> sent;
            QByteArray pending;
            bool write(const QByteArray &b, QString *) override {
                sent << b;
                QByteArray a = b.left(12);          // answer: code + 1, same tag and id
                a[5] = char(uint8_t(a[5]) + 1);
                if (b.mid(4, 2) == QByteArray::fromHex("0305")) {
                    a = b.left(12) + QByteArray(0x3e - 12, '\0');
                    a[5] = 0x06;
                    a[0x11] = 0x30;
                    a.replace(0x1c, 5, "12345");
                    a.replace(0x27, 4, "4.50");
                    a.replace(0x2e, 14, "Interface1010E");
                }
                a[0] = char(a.size());
                a[1] = char(checksum(a));
                pending += a;
                return true;
            }
            QByteArray read(int, QString *) override { QByteArray b; b.swap(pending); return b; }
        };
        auto fake = std::make_unique<Fake>();
        Fake *f = fake.get();
        echem::G1010Instrument inst;
        QString error;
        QVERIFY2(inst.connectOver(std::move(fake), &error), qPrintable(error));
        const QStringList vendor = {"0c000101036d000000000000", "10000101030500000100000000000000",
                                    "10000101030500000200000000000001", "0c0001010303000003000000",
                                    "0c0001010303000004000000", "0c0001010303000005000000",
                                    "0d000101030900000600000002", "0c0002020401000000000000",
                                    "0c000202049c000001000000", "0c000202049c000002000000",
                                    "0c0002020491000003000000"};
        QCOMPARE(f->sent.size(), vendor.size());
        for (int k = 0; k < vendor.size(); ++k) QCOMPARE(f->sent[k].toHex(), vendor[k].toLatin1());
        QCOMPARE(inst.identity().model, uint16_t(0x30));
        QCOMPARE(inst.identity().serial, QStringLiteral("12345"));
        QCOMPARE(inst.identity().name, QStringLiteral("Interface1010E"));
        QCOMPARE(inst.name(), QStringLiteral("Interface 1010E #12345"));
        QVERIFY(!echem::G1010Link::allowed(0x0483));   // never: the calibration write
        QVERIFY(!echem::G1010Instrument::experimentsEnabled());
    }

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
