// the 1010E message layer: framing, numbers, splitting a byte stream, points
#include "core/g1010.h"
#include "core/g1010dev.h"

#include <QtTest>

using namespace echem::g1010;

namespace {
// a stand-in instrument: answers every request with code + 1, same tag and id; the identification record (0x0305)
// is idLength bytes long
struct Fake : echem::G1010Link::Transport {
    QList<QByteArray> sent;
    QByteArray pending;
    int idLength = 0x3e;
    bool write(const QByteArray &b, QString *) override {
        sent << b;
        QByteArray a = b.left(12);   // answer: code + 1, same tag and id
        a[5] = char(uint8_t(a[5]) + 1);
        if (b.mid(4, 2) == QByteArray::fromHex("0305")) {
            a = b.left(12) + QByteArray(0x3e - 12, '\0');
            a[5] = 0x06;
            a[0x11] = 0x30;
            a.replace(0x1c, 5, "12345");
            a.replace(0x27, 4, "4.50");
            a.replace(0x2e, 14, "Interface1010E");
            a.truncate(idLength);
        }
        a[0] = char(a.size());
        a[1] = char(checksum(a));
        pending += a;
        return true;
    }
    QByteArray read(int, QString *) override {
        QByteArray b;
        b.swap(pending);
        return b;
    }
};
}  // namespace

class TestG1010 : public QObject {
    Q_OBJECT
private slots:
    // the connect sequence, byte for byte as the vendor software sends it (logged against a stand-in instrument)
    void handshake() {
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

    // while experiments are off, only the connect sequence goes out, message by message; anything else is refused
    // before a byte is written
    void sendGuard() {
        auto fake = std::make_unique<Fake>();
        Fake *f = fake.get();
        echem::G1010Link link(std::move(fake));
        Message a;
        QString error;
        auto refused = [&](uint8_t tag, uint16_t code, const QByteArray &params) {
            error.clear();
            return !link.request(tag, code, params, &a, 200, &error) && !error.isEmpty();
        };
        QVERIFY(refused(1, 0x0483, {}));                          // not on the list
        QVERIFY(refused(2, 0x036d, {}));                          // allowed code, wrong tag
        QVERIFY(refused(1, 0x036d, QByteArray(1, '\x01')));       // allowed code, extra bytes
        QVERIFY(refused(1, 0x0305, QByteArray(4, '\0')));         // allowed, but out of order
        QVERIFY(refused(1, 0x036d, QByteArray(300, '\0')));       // longer than the length byte can say
        QVERIFY(f->sent.isEmpty());
        // the refusals did not use up a request id or a step: the first message still goes out as the vendor's
        error.clear();
        QVERIFY2(link.request(1, 0x036d, {}, &a, 200, &error), qPrintable(error));
        QCOMPARE(f->sent.size(), 1);
        QCOMPARE(f->sent[0].toHex(), QByteArray("0c000101036d000000000000"));
        QVERIFY(refused(1, 0x036d, {}));                          // repeated: no longer the next one
        QCOMPARE(f->sent.size(), 1);
        QVERIFY(encode(1, 0x036d, QByteArray(MaxPayload + 1, '\0')).isEmpty());
        QCOMPARE(encode(1, 0x036d, QByteArray(MaxPayload, '\0')).size(), 255);
    }

    // a short identification record is refused without reading past its end, and no identity is published
    void shortReplies() {
        for (int n : {12, 0x11, 0x12, 0x30, 0x3d}) {
            auto fake = std::make_unique<Fake>();
            fake->idLength = n;
            Fake *f = fake.get();
            echem::G1010Instrument inst;
            QString error;
            QVERIFY(!inst.connectOver(std::move(fake), &error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(f->sent.size(), 2);   // stopped at the first identification answer
            QVERIFY(!inst.identity().valid());
            QVERIFY(inst.identity().serial.isEmpty());
        }
        const QByteArray one(1, '\x7f');
        QCOMPARE(getShort(one, 0), uint16_t(0));
        QCOMPARE(getUInt(one, 0), 0u);
        QCOMPARE(getShort(QByteArray::fromHex("0102"), 1), uint16_t(0));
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
    // a message with a wrong sum is dropped and the stream resynchronised: a stray start pattern in garbage, or a
    // corrupted message, must not swallow the valid messages after it
    void readerChecksum() {
        auto filled = [](QByteArray m) {
            m[1] = char(checksum(m));
            return m;
        };
        const QByteArray good1 = filled(setInt(5, 0x040e, 7)), good2 = filled(setFloat(7, 0x045b, 2.0f));
        QByteArray bad = good1;
        bad[11] = char(uint8_t(bad[11]) ^ 0x40);   // one bit flipped in transit
        // garbage that looks like the start of a 0x20-byte message (length, sum, tag twice, a known group)
        const QByteArray stray = QByteArray::fromHex("20990303");
        Reader r;
        r.feed(stray + QByteArray::fromHex("0401") + bad + good1 + good2);
        Message m;
        QVERIFY(r.next(&m));
        QCOMPARE(m.bytes, good1);
        QVERIFY(r.next(&m));
        QCOMPARE(m.bytes, good2);
        QVERIFY(!r.next(&m));
        QCOMPARE(r.skipped(), 6 + bad.size());
        QCOMPARE(r.pending(), 0);

        // a corrupted message alone, then a good one in a later transfer
        Reader r2;
        r2.feed(bad);
        QVERIFY(!r2.next(&m));
        r2.feed(good2);
        QVERIFY(r2.next(&m));
        QCOMPARE(m.bytes, good2);
    }

    // error may be null, a reused non-empty error does not fail the request, and an answer that arrives on the last
    // read before the time is up still counts
    void requestErrors() {
        {
            echem::G1010Link link(std::make_unique<Fake>());
            Message a;
            QVERIFY(link.request(1, 0x036d, {}, &a, 200, nullptr));
            QCOMPARE(a.code, uint16_t(0x036e));
            QVERIFY(!link.request(1, 0x0483, {}, &a, 200, nullptr));   // refused, no crash
        }
        {
            echem::G1010Link link(std::make_unique<Fake>());
            Message a;
            QString error = QStringLiteral("left over from before");
            QVERIFY2(link.request(1, 0x036d, {}, &a, 200, &error), qPrintable(error));
            QVERIFY(error.isEmpty());
        }
        {
            // the answer comes only with a read that ends after the time is up
            struct Slow : Fake {
                QByteArray read(int, QString *e) override {
                    QThread::msleep(150);
                    return Fake::read(0, e);
                }
            };
            echem::G1010Link link(std::make_unique<Slow>());
            Message a;
            QString error;
            QVERIFY2(link.request(1, 0x036d, {}, &a, 100, &error), qPrintable(error));
            QCOMPARE(a.code, uint16_t(0x036e));
        }
        {
            echem::G1010Instrument inst;
            QVERIFY(inst.connectOver(std::make_unique<Fake>(), nullptr));
            QString error = QStringLiteral("stale");
            echem::G1010Instrument inst2;
            QVERIFY(inst2.connectOver(std::make_unique<Fake>(), &error));
            QVERIFY(error.isEmpty());
        }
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
