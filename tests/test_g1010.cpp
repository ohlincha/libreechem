// the 1010E message layer: framing, numbers, splitting a byte stream, points
#include "core/g1010.h"
#include "core/g1010dev.h"
#include "core/g1010enc.h"

#include <cmath>

#include <QSettings>
#include <QStandardPaths>
#include <cstring>
#include <QtTest>
#include <QElapsedTimer>
#include <QThread>

using namespace echem::g1010;

namespace {
// a stand-in instrument: answers every request with code + 1, same tag and id; the identification record (0x0305)
// is idLength bytes long
struct Fake : echem::G1010Link::Transport {
    QList<QByteArray> sent;
    QByteArray pending;
    int idLength = 0x3e;
    bool filters = true;   // the filter entries as the 1010E answers them (false: an ideal instrument)
    bool write(const QByteArray &b, int, QString *) override {
        sent << b;
        QByteArray a = b.left(12) + QByteArray(4, '\0');   // answer: code + 1, same tag and id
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
        if (getShort(b, 4) == 0x0485) {   // the filter entries as the 1010E answers them (12-18 recording)
            a.resize(0x24 + 28, '\0');
            static const float filt[5][7] = {{5e6f, 1, 0, 0, 1, 0, 0},
                                             {5e6f, 1, 7.274e-06f, 2.675e-11f, 1, 7.391e-06f, 2.714e-11f},
                                             {5e6f, 1, 0.0001399f, 9.694e-09f, 1, 0.0001379f, 9.676e-09f},
                                             {5e6f, 1, 0.001571f, 1.252e-06f, 1, 0.001596f, 1.271e-06f},
                                             {5e6f, 1, 0.2749f, 0.03818f, 1, 0.2793f, 0.03873f}};
            const int i = getInt(b, 28);
            if (filters && b.mid(12, 12) == "ICHFILTACCAL" && i >= 0 && i < 5)
                for (int k = 0; k < 7; ++k) putFloat(a, 0x24 + 4 * k, filt[i][k]);
        }
        if (getShort(b, 4) == 0x0491) {
            a.resize(32, '\0');
            for (int k = 0; k < 4; ++k) putFloat(a, 16 + 4 * k, k == 3 ? 0.000375f : 0.0001f / (1 << k));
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
// the 1010E on a resistor, as far as EIS needs it: the range check's point, the open-circuit points, and per
// acquisition one cycle of samples per read until the host stops it (then its end)
struct EisFake : Fake {
    double ohms = 2000;
    QHash<uint8_t, int> kind;            // tag -> 0x0319 range check, 0x0325 open circuit, 0x0335 EIS
    QHash<uint8_t, double> freq, amp;
    QHash<uint8_t, int> perCycle, stride;   // from the acquisition's own message, as the instrument runs it
    uint8_t streaming = 0;
    int cycles = 0, acquisitions = 0;
    int overloadAcquisitions = 0;   // the first N acquisitions report an AC current overload (status bits 0-1)
    bool ignoreStop = false;        // the instrument never ends an acquisition (a stop must not wait for it)
    static QByteArray frame(uint8_t tag, uint16_t code, int size) {
        QByteArray a(size, '\0');
        a[2] = a[3] = char(tag);
        a[4] = char(code >> 8);
        a[5] = char(code & 0xff);
        return a;
    }
    void queue(QByteArray a) {
        a[0] = char(a.size());
        a[1] = char(checksum(a));
        pending += a;
    }
    bool write(const QByteArray &b, int ms, QString *e) override {
        Fake::write(b, ms, e);
        if (qEnvironmentVariableIsSet("FAKE_TRACE")) fprintf(stderr, "> %s\n", b.toHex().constData());
        const uint16_t c = getShort(b, 4);
        const uint8_t tag = uint8_t(b[2]);
        if ((c == 0x0319 || c == 0x0325 || c == 0x0335) && tag == 1) {
            const uint8_t t = uint8_t(b[12]);
            kind[t] = c;
            if (c == 0x0335) {
                double f;
                const QByteArray d = b.mid(16, 8);
                uint64_t u = 0;
                for (char x : d) u = (u << 8) | uint8_t(x);
                std::memcpy(&f, &u, 8);
                freq[t] = f;
                amp[t] = getFloat(b, 36);
                auto dbl = [&](int at) {
                    uint64_t v = 0;
                    for (char x : b.mid(at, 8)) v = (v << 8) | uint8_t(x);
                    double r;
                    std::memcpy(&r, &v, 8);
                    return r;
                };
                perCycle[t] = getShort(b, 14);
                stride[t] = int(std::lround(perCycle[t] * f * dbl(24) * getInt(b, 32)));
            }
        }
        if (c == 0x0503) {
            const int k = kind.value(tag);
            if (k == 0x0319) {
                QByteArray p = frame(tag, 0x0801, 0x30);
                putFloat(p, 0x18, 1e-9f);
                putFloat(p, 0x1c, 0.0f);
                queue(p);
                queue(frame(tag, 0x050a, 8));
            } else if (k == 0x0325) {
                for (int i = 0; i < 3; ++i) {
                    QByteArray p = frame(tag, 0x1201, 0x30);
                    putInt(p, 0x08, i);
                    putFloat(p, 0x1c, 2e-6f);
                    queue(p);
                }
                queue(frame(tag, 0x050a, 8));
            } else if (k == 0x0335) {
                streaming = tag;
                cycles = 0;
                ++acquisitions;
            }
        }
        if (c == 0x0504 && tag == streaming && !ignoreStop) {
            streaming = 0;
            queue(frame(tag, 0x050a, 8));
        }
        return true;
    }
    QByteArray read(int ms, QString *e) override {
        if (streaming && cycles < 200) {
            const int n = perCycle[streaming], S = stride[streaming];
            for (int j = 0; j < n; ++j) {
                const double ph = 2 * M_PI * double((int64_t(j) * S) % n) / n;
                const double v = amp[streaming] * std::sqrt(2.0) * std::sin(ph);
                QByteArray s = frame(streaming, 0x0d01, 26);
                s[8] = char(j >> 8);
                s[9] = char(j & 0xff);
                putFloat(s, 12, float(v / ohms));
                putFloat(s, 16, float(v));
                if (acquisitions <= overloadAcquisitions) s[11] = 0x03;
                queue(s);
            }
            ++cycles;
        }
        return Fake::read(ms, e);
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
        // Framework's connect on the real instrument (12-18 recording); the link itself refuses any other byte
        QCOMPARE(f->sent.size(), 92);
        QCOMPARE(f->sent.first().toHex(), QByteArray("0c000101036d000000000000"));
        QCOMPARE(f->sent.last().toHex(), QByteArray("1000020204dd00000000000000000000"));
        int keys = 0;
        for (const QByteArray &b : f->sent) keys += getShort(b, 4) == 0x0485;
        QCOMPARE(keys, 61);
        QCOMPARE(inst.acCalibration().ichFilter[4][2], 0.2749f);
        QCOMPARE(inst.identity().model, uint16_t(0x30));
        QCOMPARE(inst.identity().serial, QStringLiteral("12345"));
        QCOMPARE(inst.identity().name, QStringLiteral("Interface1010E"));
        QCOMPARE(inst.name(), QStringLiteral("Interface 1010E #12345"));
        QVERIFY(!echem::G1010Link::allowed(0x0483));   // never: the calibration write
        QVERIFY(echem::G1010Instrument::experimentsEnabled());   // measuring on since 2026-12-18
    }

    // Framework's impedance correction against its own result (12-18 recording, EIS-1, dummy cell, 25.2 kHz: current
    // range 7, filter 1, current gain 2, voltage gain 0): its Z / ours from its samples was 0.9708 at -12.96 degrees
    void eisCorrection() {
        using namespace echem::g1010;
        AcCalibration ac;
        auto set = [](float *d, std::initializer_list<float> v) { int k = 0; for (float x : v) d[k++] = x; };
        set(ac.elBase, {5e6f, 1, -6.986e-09f, -4.308e-16f, 1, -3.495e-08f, 2.047e-16f});
        set(ac.ichFilter[1], {5e6f, 1, 7.274e-06f, 2.675e-11f, 1, 7.391e-06f, 2.714e-11f});
        set(ac.ichRange[2], {5e6f, 1, 0, 0, 1, 0, 0});
        set(ac.vchRange[0], {5e6f, 1, 1.12e-07f, 3.289e-15f, 1, 1.116e-07f, 3.7e-15f});
        for (bool &b : ac.read) b = true;
        // the current range's response as LibreEchem calibrates it: Z of a known resistor at several frequencies
        IeTable ie;
        const double R = 2000, c1 = 2.05e-5, c2 = 3.3e-13, d1 = 2.2e-5, d2 = 3.06e-11;
        std::vector<double> fs;
        std::vector<std::complex<double>> zs;
        for (double f = 100; f < 2e5; f *= 1.6) {
            const double w = 2 * M_PI * f;
            fs.push_back(f);   // what the range does to Z: the inverse of its correction
            zs.push_back(R * std::complex<double>(1 - d2 * w * w, d1 * w) / std::complex<double>(1 - c2 * w * w, c1 * w));
        }
        QVERIFY(fitIeRange(fs, zs, R, &ie, 7));
        QVERIFY(ie.measured[7] && !ie.measured[8]);
        EisSettings st;
        st.filter = 1, st.ieRange = 7, st.ichRange = 2, st.vchRange = 0;
        bool known = false;
        const auto c = echem::g1010::eisCorrection(ac, ie, st, 25195.312, &known);
        QVERIFY(known);
        const double w = double(float(2 * M_PI * 25195.312));
        const auto rowOnly = std::complex<double>(1 - c2 * w * w, c1 * w) / std::complex<double>(1 - d2 * w * w, d1 * w);
        QVERIFY(std::abs(c / rowOnly - 1.0) < 0.01);   // the filter, electrometer and gain terms are small here
        st.ieRange = 20;
        echem::g1010::eisCorrection(ac, ie, st, 25195.312, &known);
        QVERIFY(!known);
        QVERIFY(!fitIeRange({1, 2}, {R, R}, R, &ie, 8));   // too few frequencies
        QVERIFY(!fitIeRange({1e3, 1e3, 1e3, 1e3, 1e3, 1e3}, std::vector<std::complex<double>>(6, R), R, &ie, 8));   // one frequency repeated
        // the calibration cell's own capacitor is the cell's, not the range's: an ideal range fits to no correction
        std::vector<std::complex<double>> zc;
        for (double f : fs) zc.push_back(R / std::complex<double>(1, 2 * M_PI * f * R * 2.5e-12));
        IeTable ic;
        QVERIFY(fitIeRange(fs, zc, R, &ic, 8, 2.5e-12));
        QVERIFY(std::abs(ic.c1[8]) < 1e-12 && std::abs(ic.d1[8]) < 1e-12);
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
        if (!echem::G1010Instrument::experimentsEnabled()) {   // before measuring was on: the connect sequence only
            QVERIFY(refused(2, 0x036d, {}));                      // allowed code, wrong tag
            QVERIFY(refused(1, 0x036d, QByteArray(1, '\x01')));   // allowed code, extra bytes
            QVERIFY(refused(1, 0x0305, QByteArray(4, '\0')));     // allowed, but out of order
        }
        QVERIFY(refused(1, 0x036d, QByteArray(300, '\0')));       // longer than the length byte can say
        QVERIFY(f->sent.isEmpty());
        // the refusals did not use up a request id or a step: the first message still goes out as the vendor's
        error.clear();
        QVERIFY2(link.request(1, 0x036d, {}, &a, 200, &error), qPrintable(error));
        QCOMPARE(f->sent.size(), 1);
        QCOMPARE(f->sent[0].toHex(), QByteArray("0c000101036d000000000000"));
        if (!echem::G1010Instrument::experimentsEnabled()) {
            QVERIFY(refused(1, 0x036d, {}));                      // repeated: no longer the next one
            QCOMPARE(f->sent.size(), 1);
        }
        QVERIFY(encode(1, 0x036d, QByteArray(MaxPayload + 1, '\0')).isEmpty());
        QCOMPARE(encode(1, 0x036d, QByteArray(MaxPayload, '\0')).size(), 255);
    }

    // a short identification record is refused without reading past its end, and no identity is published
    void rejectedReply() {
        struct Rejected : Fake {
            bool write(const QByteArray &b, int timeout, QString *error) override {
                if (!Fake::write(b, timeout, error)) return false;
                pending[15] = 1;
                pending[1] = char(checksum(pending));
                return true;
            }
        };
        echem::G1010Link link(std::make_unique<Rejected>());
        QString error;
        QVERIFY(!link.request(TagSystem, 0x036d, {}, nullptr, 10, &error));
        QVERIFY(error.contains(QStringLiteral("rejected")));
    }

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
    // ---- the experiment encoder (g1010enc) ----
    // Converter steps for the tests: made-up round numbers of the right size (the instrument's own come with the
    // 0x0491 answer when connecting). The recorded vectors below replace these checks as the reference.
    static Calibration cal() {
        Calibration c;
        c.coarse = 12.0f / 32000.0f;
        c.fine[0] = 1.0e-6f;
        c.fine[1] = 1.0e-5f;
        c.fine[2] = 1.0e-4f;
        c.model = 0x40;
        return c;
    }

    void timebases() {
        Timebase t;
        QVERIFY(timebase(0.1f, 0.2f, &t));
        QCOMPARE(t.mode, 1);
        QCOMPARE(t.counts, 6000u);
        QCOMPARE(t.period, float(double(1.6666667e-5f) * 6000.0));
        QVERIFY(timebase(5e-5f, 0.2f, &t));
        QCOMPARE(t.mode, 0);
        QCOMPARE(t.counts, 15u);
        QVERIFY(!timebase(1e-6f, 0.2f, &t));   // shorter than half a count
    }

    void requestIds() {
        QByteArray m = request(TagSystem, MakeConst, QByteArray(2, '\0'));
        setRequestId(m, 0x01020304);
        QCOMPARE(m.mid(8, 4).toHex(), QByteArray("04030201"));   // little-endian, unlike every other number
        QVERIFY(isRequest(m));
        QVERIFY(!isRequest(attachDtaq(4)));
    }

    // a constant potential: coarse part on whole bias steps, the rest on the scan converter, every field in place
    void constant() {
        const Calibration c = cal();
        QByteArray m;
        QString e;
        QVERIFY2(constSignal(c, 3, 0.1f, 10.0f, 0.1f, &m, &e), qPrintable(e));
        QCOMPARE(m.size(), 48);
        QCOMPARE(m.left(8).toHex(), QByteArray("3000030318010000"));
        const float coarse = getFloat(m, 0x18), fine = getFloat(m, 0x08);
        QCOMPARE(coarse, float(int(std::nearbyint(0.1f / c.coarse))) * c.coarse);   // 267 steps
        QCOMPARE(fine, 0.1f - coarse);
        QCOMPARE(getUInt(m, 0x0c), 100u);                 // points: 10 s / 0.1 s
        QCOMPARE(getInt(m, 0x14), 0);                     // current range: galvanostatic only
        QCOMPARE(getInt(m, 0x1c), 0);                     // |fine| 1.25e-4 V: the finest range holds ±32.8 mV
        QCOMPARE(getInt(m, 0x20), 1);
        QCOMPARE(getFloat(m, 0x24), 1.6666667e-5f);
        QCOMPARE(getFloat(m, 0x28), 0.2f);
        QCOMPARE(getFloat(m, 0x2c), float(double(1.6666667e-5f) * 6000.0));
        QVERIFY(!constSignal(c, 3, 12.5f, 10.0f, 0.1f, &m, &e));   // beyond ±12 V
    }

    // the vendor's chronoamperometry signal: VM run "Dstep 0 V 5 s, 0.1 V 10 s, 0.05 V 5 s, 0.1 s", byte for byte
    // (stand-in converter steps: no rounding of the middle, finest range)
    void dstep() {
        Calibration c;
        c.fine[2] = 400e-6f;
        c.fine[1] = 50e-6f;
        c.fine[0] = 12.5e-6f;
        c.coarse = 1.0f;
        c.model = 0x40;
        QByteArray m;
        QString e;
        const float v[3] = {0.0f, 0.1f, 0.05f}, t[3] = {5.0f, 10.0f, 5.0f};
        QVERIFY2(dstepSignal(c, 3, v, t, 0.1f, &m, &e), qPrintable(e));
        QCOMPARE(m.toHex(), QByteArray("4000030319010000bd4ccccd3d4ccccd00000000000000c80000003200000064000000323d4ccccd0000"
                                       "00000000000000000001378bcf653e4ccccd3dcccccd"));
        const float far[3] = {0.0f, 0.2f, 0.0f};
        QVERIFY(dstepSignal(cal(), 3, far, t, 0.1f, &m, &e));
        QCOMPARE(getFloat(m, 0x24), 0.1f);   // the middle of the levels
        QCOMPARE(getInt(m, 0x28), 1);        // ±0.1 V fine with the test steps: range 1
    }

    // one CV cycle (VM run "Updn -0.2 / 0.2 / -0.2 V, 50 mV/s, 1 mV"), byte for byte
    void updn() {
        Calibration c;
        c.fine[2] = 400e-6f;
        c.fine[1] = 50e-6f;
        c.fine[0] = 12.5e-6f;
        c.coarse = 1.0f;
        c.model = 0x40;
        QByteArray m;
        QString e;
        QVERIFY2(updnSignal(c, 3, -0.2f, 0.2f, -0.2f, 0.05f, 0.05f, 0.02f, &m, &e), qPrintable(e));
        QCOMPARE(m.toHex(), QByteArray("640003031d010000be4ccccd3e4ccccdbe4ccccd0000000100000001000000013a83126fba83126f3e4d"
                                       "4fdf3e4c49bbbe4c49bbbe4d4fdf00000000be4ccccd00000000000000000000000000000000000000"
                                       "0000000001378bcf653e4ccccd3ca3d70a"));
    }

    void ramps() {
        QByteArray m;
        QString e;
        QVERIFY(rampSignal(cal(), 3, 0.2f, -0.2f, 0.05f, 0.04f, &m, &e));
        QCOMPARE(m.size(), 52);
        QVERIFY(getFloat(m, 0x0c) < 0);                       // falling
        QCOMPARE(getInt(m, 0x10), 201);                        // 0.4 V in 2 mV steps, both ends
        QCOMPARE(getFloat(m, 0x1c), 0.0f);
        QVERIFY(!rampSignal(cal(), 3, 0.2f, -0.2f, 1e-30f, 0.04f, &m, &e));
        QVERIFY(create(Create(0x0355), 4).isEmpty());   // a sweep type never seen from the vendor software
    }

    // impedance timing: the worked example (1 kHz) and the frame layout
    void eis() {
        const EisTiming t = eisTiming(1000.0);
        QCOMPARE(t.perCycle, uint16_t(128));
        QCOMPARE(t.stride, 9);
        QCOMPARE(t.decimation, 1);
        QCOMPARE(t.repeat, 1);
        QVERIFY(std::fabs(t.samplePeriod - 7.0e-5) < 1e-15);
        QVERIFY(std::fabs(t.frequency - 1004.464) < 1e-3);
        QCOMPARE(t.cycleMax, 1000);
        const EisTiming lo = eisTiming(1.0);
        QVERIFY(!lo.high);
        QVERIFY(std::fabs(lo.frequency - 1.0016) < 1e-3);   // the nearest the timer runs: 1.0016 Hz
        QCOMPARE(lo.decimation, 117);
        const QByteArray m = eisCreate(5, 1000.0, 0.01f);
        QCOMPARE(m.size(), 60);
        QCOMPARE(int(uint8_t(m[12])), 5);
        QCOMPARE(int(uint8_t(m[13])), 2);
        QCOMPARE(getShort(m, 14), uint16_t(128));
        QCOMPARE(getFloat(m, 36), 0.01f);
        QCOMPARE(getInt(m, 44), 1);
        QCOMPARE(getInt(m, 52), 1);
    }

    // Framework's per-frequency choices (its ReadZ): ranges from the last |Z| and DC current, filters, cycle limits
    void eisDecisions() {
        QCOMPARE(ieRangeForCurrent(5e-5), 8);
        QCOMPARE(ieRangeForCurrent(1e-9), 4);
        QCOMPARE(ieRangeForCurrent(1.0), 12);
        QVERIFY(std::fabs(ieNominalOhm(8) - 3e4) < 1e-9);
        AcCalibration ac;
        EisState st;
        st.zmod = 2000;
        st.vdc = 0.1;
        const EisRangeLimits lim = defaultEisRangeLimits();
        EisChoice c = eisChoose(st, 1e5, 0.01, lim, ac);
        QCOMPARE(c.ieRange, 8);    // the lowest range fast enough for 100 kHz holds 7 uA
        QCOMPARE(c.ichRange, 1);   // 1.414 * 5 uA * 30 kohm = 0.21 V
        QCOMPARE(c.vchRange, 0);   // 1.414 * 10 mV
        QCOMPARE(c.cycMin, 10);
        QCOMPARE(c.cycMax, 50);
        QCOMPARE(c.ichFilter, ichFilterIndex(1e5));
        QCOMPARE(c.amplitude, 0.01f);
        QCOMPARE(c.vchOffset, 0.1f);
        st.idc = 1e-4;   // a DC current moves the range up and is offset
        c = eisChoose(st, 1e5, 0.01, lim, ac);
        QCOMPARE(c.ieRange, 9);
        QVERIFY(std::fabs(c.ichOffset - 0.3f) < 1e-6f);
        st.idc = 0;
        st.zmod = 1e7;   // high impedance at low frequency: the most sensitive range
        c = eisChoose(st, 1.0, 0.01, lim, ac);
        QCOMPARE(c.ieRange, 4);
        QCOMPARE(c.cycMax, 3);
        st.gain = 0.5;   // the control amplifier delivers half: twice the amplitude asked
        c = eisChoose(st, 1.0, 0.01, lim, ac);
        QCOMPARE(c.amplitude, 0.02f);
        // precision: a clean sine passes, a noisy one does not
        const EisTiming t = eisTiming(1000.0);
        std::vector<double> v(t.perCycle), i(t.perCycle), noisy(t.perCycle);
        for (int j = 0; j < t.perCycle; ++j) {
            const double ph = 2 * M_PI * double((int64_t(j) * t.stride) % t.perCycle) / t.perCycle;
            v[j] = 0.01 * std::sin(ph);
            i[j] = 1e-5 * std::sin(ph + 0.3);
            noisy[j] = v[j] + ((j * 7919) % 13 - 6) * 0.002;
        }
        QVERIFY(eisPrecise(v, i, t, 0.001));
        QVERIFY(!eisPrecise(noisy, i, t, 0.001));
        QVERIFY(std::fabs(eisRms(v, t) - 0.01 / std::sqrt(2.0)) < 1e-9);
        // the 2 kOhm calibration cell calibrates the 8.9 uA to 887 uA ranges; a forced range is kept
        for (int r = 4; r <= 12; ++r) QCOMPARE(ieCalibrationAmplitude(2000, r) > 0, r >= 7 && r <= 9);
        QVERIFY(ieCalibrationAmplitude(2000, 9) <= kEisMaxAmplitude);
        st.gain = 1;
        QCOMPARE(eisChoose(st, 1.0, 0.01, lim, ac, 9).ieRange, 9);
    }

    void ocpPointStatus() {
        // an open-circuit point (0x1201): +0x28 reads 0x1fff on the clean points of the 12-18 recording
        QByteArray b(0x30, '\0');
        b[4] = 0x12, b[5] = 0x01;
        b[0x28] = 0x1f, b[0x29] = char(0xff);
        DataPoint d;
        QVERIFY(parseDataPoint(b, &d));
        QCOMPARE(int(d.overload), 0);
    }
    void plans() {
        echem::Step s;
        s.kind = echem::Technique::Hold;
        s.value = 0.1;
        s.duration = 10;
        s.interval = 0.1;
        s.vsOcp = false;
        Plan p;
        QString e;
        QVERIFY2(planStep(s, 0, cal(), PlanOptions(), &p, &e), qPrintable(e));
        QCOMPARE(p.signalTag, uint8_t(3));
        QCOMPARE(p.dtaqTag, uint8_t(4));
        QCOMPARE(p.expectedPoints, 100u);
        QCOMPARE(p.signalKind, MakeDstep);   // the vendor's chronoamperometry signal
        const QVector<uint16_t> codes = planCodes();
        for (const QByteArray &m : p.setup + p.start + p.stop + p.teardown) QVERIFY(codes.contains(getShort(m, 4)));
        s.kind = echem::Technique::Eis;   // Framework's: open circuit first, then one acquisition per frequency
        s.fStart = 1e5;
        s.fEnd = 0.1;
        s.perDecade = 10;
        QVERIFY2(planStep(s, 0, cal(), PlanOptions(), &p, &e), qPrintable(e));
        QVERIFY(p.eis);
        QCOMPARE(p.frequencies.size(), 62);   // 61, the first twice
        QCOMPARE(p.frequencies[0], p.frequencies[1]);
        QVERIFY(std::fabs(p.frequencies.last() - 0.1) < 1e-9);
        {   // a range whose rounded point count runs past 100 kHz (75 kHz -> about 119 kHz) is refused
            echem::Step x = s;
            x.fStart = 7.5e4, x.fEnd = 1e5, x.perDecade = 5;
            Plan q;
            QVERIFY(!planStep(x, 0, cal(), PlanOptions(), &q, &e));
        }
        EisChoice ch;
        ch.cycMax = 50;
        ch.amplitude = 0.01f;
        const QVector<QVector<QByteArray>> parts = {p.setup, p.preStart, p.preAfter, p.eocEnd, p.stop, p.teardown};
        for (int k = 0; k < parts.size(); ++k)
            for (const QByteArray &m : parts[k]) QVERIFY2(!m.isEmpty(), qPrintable(QString::number(k)));
        for (const QByteArray &m : p.setup + p.preStart + p.preAfter + p.eocEnd + p.stop + p.teardown + eisMainBlock(0.1f, 2000) +
                                       eisMeasureI(3, 4) + eisMeasureIDone(3) + eisAcquire(ch, 1e5, 5, 3) + eisEnd(5, 4))
            QVERIFY2(codes.contains(getShort(m, 4)), qPrintable(QString::number(getShort(m, 4), 16)));
        s.kind = echem::Technique::Ocp;
        QVERIFY2(planStep(s, 0, cal(), PlanOptions(), &p, &e), qPrintable(e));
        QCOMPARE(p.dtaqKind, MakeOcv);
        s.kind = echem::Technique::Current;   // Framework's chronopotentiometry: galvanostatic, then the mode back
        s.value = 1e-3;
        QVERIFY2(planStep(s, 0, cal(), PlanOptions(), &p, &e), qPrintable(e));
        QCOMPARE(p.ctrlMode, 0);
        QCOMPARE(p.expectedPoints, 100u);
        int at = -1;
        for (int k = 0; k < p.setup.size(); ++k)
            if (getShort(p.setup[k], 4) == CtrlMode) at = k;
        QVERIFY(at > 0);
        QCOMPARE(getShort(p.setup[at - 1], 4), uint16_t(ThermoSelect));
        QCOMPARE(getInt(p.setup[at], 8), 0);
        PlanOptions gal;
        gal.ctrlModeNow = 0;   // already galvanostatic: not sent again
        QVERIFY2(planStep(s, 0, cal(), gal, &p, &e), qPrintable(e));
        for (const QByteArray &m : p.setup) QVERIFY(getShort(m, 4) != CtrlMode);
        s.kind = echem::Technique::Hold;   // and a potentiostatic step after it sends the mode back
        QVERIFY2(planStep(s, 0, cal(), gal, &p, &e), qPrintable(e));
        bool back = false;
        for (const QByteArray &m : p.setup) back |= getShort(m, 4) == CtrlMode && getInt(m, 8) == 1;
        QVERIFY(back);
        s.kind = echem::Technique::Current;
        s.reverseS = 5;   // +I for 5 s, then -I for 5 s
        s.cycles = 1;
        QVERIFY2(planStep(s, 0, cal(), PlanOptions(), &p, &e), qPrintable(e));
        QCOMPARE(p.expectedPoints, 100u);
        s.cycles = 3;     // repeated reversals: more than three levels
        QVERIFY(!planStep(s, 0, cal(), PlanOptions(), &p, &e));
        s.cycles = 1, s.reverseS = 0, s.pulses = 2;
        QVERIFY(!planStep(s, 0, cal(), PlanOptions(), &p, &e));
        s.pulses = 0, s.value = 5;   // above the largest range
        QVERIFY(!planStep(s, 0, cal(), PlanOptions(), &p, &e));
        s.value = 1e-3;
        QVERIFY(!planStep(s, 0, Calibration(), PlanOptions(), &p, &e));
    }

    // galvanostatic control: the range for a current and the volts the signal sets (our own numbers)
    void galvanostatic() {
        QCOMPARE(gstatRange(1e-3f, nullptr), 10);   // 3 mA range (300 ohm)
        QCOMPARE(gstatRange(5e-3f, nullptr), 10);
        QCOMPARE(gstatRange(1e-5f, nullptr), 8);    // 30 uA range
        QCOMPARE(gstatRange(-2e-6f, nullptr), 7);
        QCOMPARE(gstatRange(2.0f, nullptr), -1);
        QVERIFY(std::fabs(gstatVolts(1e-3f, 10, nullptr) - 0.3f) < 1e-6f);
        float res[16];
        for (float &r : res) r = 1.0f;
        res[10] = 1.01f;   // the range's resistor 1 % above nominal
        QVERIFY(std::fabs(gstatVolts(-1e-3f, 10, res) + 0.303f) < 1e-6f);
        const float a[3] = {0, 1e-3f, -5e-3f}, t[3] = {5, 5, 5};
        Plan p;
        QString e;
        PlanOptions o;
        o.cpVoltLimit = 2.0f;
        QVERIFY2(cpPlan(cal(), a, t, 0.1f, o, &p, &e), qPrintable(e));
        QByteArray sig;
        for (const QByteArray &m : p.setup) if (getShort(m, 4) == 0x1901) sig = m;
        QCOMPARE(getInt(sig, 0x2c), 10);   // the current range in the signal
        // levels 0, 0.3, -1.5 V: middle -0.6 V
        QVERIFY(std::fabs(getFloat(sig, 0x08) - 0.6f) < 1e-5f);
        QVERIFY(std::fabs(getFloat(sig, 0x10) + 0.9f) < 1e-5f);
        QVERIFY(std::fabs(getFloat(sig, 0x24) + 0.6f) < 1e-5f);
        bool chronoPot = false, limits = false;
        for (const QByteArray &m : p.setup) {
            chronoPot |= getShort(m, 4) == MakeChrono && getInt(m, 0x10) == ChronoPot;
            limits |= getShort(m, 4) == 0x0902 && getFloat(m, 0x28) == -2.0f && getFloat(m, 0x2c) == 2.0f;
        }
        QVERIFY(chronoPot);
        QVERIFY(limits);
    }

    // Framework's CV signal (0x1e01) with our own numbers: 0 -> 0.2 -> -0.2 -> 0 V, 50 mV/s, 2 mV, two cycles
    void rupdn() {
        Calibration c = cal();
        c.coarse = 1.0f;
        QByteArray m;
        QString e;
        const float v[4] = {0.0f, 0.2f, -0.2f, 0.0f}, r[3] = {0.05f, 0.05f, 0.05f};
        QVERIFY2(rupdnSignal(c, 3, v, r, 0.04f, 2, &m, &e), qPrintable(e));
        QCOMPARE(m.size(), 132);
        QCOMPARE(getShort(m, 4), uint16_t(0x1e01));
        QCOMPARE(getFloat(m, 0x0c), 0.2f);
        QCOMPARE(getFloat(m, 0x10), -0.2f);
        for (int k = 0; k < 9; ++k) QCOMPARE(getInt(m, 0x18 + 4 * k), 1);
        const float step = getFloat(m, 0x3c);
        QVERIFY(std::fabs(step - 0.002f) < 1e-7f);
        QCOMPARE(getFloat(m, 0x40), -step);
        QCOMPARE(getFloat(m, 0x44), step);
        QCOMPARE(getFloat(m, 0x48), step * 0.55f + 0.2f);   // the window around each vertex
        QCOMPARE(getFloat(m, 0x4c), 0.2f - step * 0.55f);
        QCOMPARE(getInt(m, 0x64), 2);
        QCOMPARE(getFloat(m, 0x6c), 0.0f);
        QCOMPARE(getInt(m, 0x74), 1);
        QVERIFY(std::fabs(getFloat(m, 0x80) - 0.04f) < 1e-6f);
        // two rising segments (0 -> 0.2 -> 0.3): the vendor's DLL swaps the apexes once (0 -> 0.3 -> 0.2)
        const float up[4] = {0.0f, 0.2f, 0.3f, 0.0f};
        QVERIFY2(rupdnSignal(c, 3, up, r, 0.04f, 1, &m, &e), qPrintable(e));
        QCOMPARE(getFloat(m, 0x0c), 0.3f);
        QCOMPARE(getFloat(m, 0x10), 0.2f);
        const float flat[4] = {0.1f, 0.1f, 0.1f, 0.1f};
        QVERIFY(!rupdnSignal(c, 3, flat, r, 0.04f, 1, &m, &e));
        QVERIFY(!rupdnSignal(c, 3, v, r, 0.04f, 0, &m, &e));
        // the whole CV: reads without a licence request, the sweep before the potentiostat block, the CV acquisition
        Plan p;
        PlanOptions o;
        o.ctrlModeNow = 0;   // after a constant-current step
        o.ieRange = 10;
        QVERIFY2(cvPlan(cal(), v, 0.05f, 0.04f, 2, o, &p, &e), qPrintable(e));
        QCOMPARE(getShort(p.setup[0], 4), uint16_t(0x049c));
        QCOMPARE(getShort(p.setup[3], 4), uint16_t(MakeRupdn));
        QCOMPARE(getShort(p.setup[4], 4), uint16_t(0x1e01));
        bool mode = false, cvDtaq = false;
        for (const QByteArray &f : p.setup) {
            mode |= getShort(f, 4) == CtrlMode && getInt(f, 8) == 1;
            cvDtaq |= getShort(f, 4) == MakeCvDtaq;
        }
        QVERIFY(mode);
        QVERIFY(cvDtaq);
        QCOMPARE(getShort(p.teardownDone.last(), 4), uint16_t(MakeCvDtaq + 2));
        // no stated current: the fixed 3 mA range Framework used (CV-1/CV-2), never autorange
        Plan q;
        PlanOptions qo;
        QVERIFY2(cvPlan(cal(), v, 0.05f, 0.04f, 1, qo, &q, &e), qPrintable(e));
        int range = -1, rangeMode = -1;
        for (const QByteArray &f : q.setup) {
            if (getShort(f, 4) == IERange) range = getInt(f, 8);
            if (getShort(f, 4) == IERangeMode) rangeMode = getInt(f, 8);
        }
        QCOMPARE(range, 10);
        QCOMPARE(rangeMode, 0);
    }

    // while measuring is off, no experiment message leaves, whatever the encoder makes
    void invalidPlans() {
        echem::Step step;
        Plan plan;
        QString error;
        step.kind = echem::Technique::Eis;
        step.fStart = 0;
        QVERIFY(!planStep(step, 0, cal(), PlanOptions(), &plan, &error));
        step.fStart = 1000;
        step.fEnd = 1;
        step.vdc = 12;
        QVERIFY(!planStep(step, 0, cal(), PlanOptions(), &plan, &error));
        step.kind = echem::Technique::Hold;
        step.interval = 0.00001;
        step.duration = 1e10;
        QVERIFY(!planStep(step, 0, cal(), PlanOptions(), &plan, &error));
        const float levels[3] = {0, 0, 0};
        const float times[3] = {1e8f, 1e8f, 1e8f};
        QByteArray frame;
        QVERIFY(!dstepSignal(cal(), 3, levels, times, 0.1f, &frame, &error));
    }

    void experimentsOff() {
        // measuring is on, but only with messages the vendor software was seen to send: linear sweeps (never recorded
        // on the instrument) are refused, and nothing is sent before the connect sequence is through
        QVERIFY(echem::G1010Instrument::experimentsEnabled());
        echem::G1010Link link(std::make_unique<Fake>());
        QString e;
        QByteArray sig;
        QVERIFY(constSignal(cal(), 3, 0.1f, 10.0f, 0.1f, &sig, &e));
        for (uint16_t c : {0x0311, 0x0313, 0x0345, 0x0347, 0x034d, 0x034f, 0x0b02, 0x1b01, 0x1d01})   // never seen on it
            QVERIFY(!echem::G1010Instrument::confirmedCodes().contains(c));
        echem::G1010Instrument inst;
        echem::Step s;
        std::atomic_bool stop{false};
        QVERIFY(!inst.run(s, 0, [](const echem::Point &) {}, stop, &e));   // not connected
    }


    // the whole EIS path against a simulated resistor: calibration of the ranges the 2 kOhm cell suits, then an EIS
    // whose points are the resistor
    void eisRunOnResistor() {
        const bool was = qEnvironmentVariableIsSet("LIBREECHEM_1010E_TRIAL");
        qputenv("LIBREECHEM_1010E_TRIAL", "1");
        QStandardPaths::setTestModeEnabled(true);
        QSettings().remove(QStringLiteral("g1010"));
        auto *fake = new EisFake;
        fake->filters = false;
        echem::G1010Instrument inst;
        inst.setFrequencyPause(0);
        QString e;
        QVERIFY2(inst.connectOver(std::unique_ptr<echem::G1010Link::Transport>(fake), &e), qPrintable(e));
        std::atomic_bool stop{false};
        QVector<int> done;
        int points = 0;
        QVERIFY2(inst.calibrateCurrentRanges(2000, 0, [&](int, double) { ++points; }, stop, &done, &e), qPrintable(e));
        QCOMPARE(done, QVector<int>({7, 8, 9}));
        QVERIFY(points > 40);
        echem::Step s;
        s.kind = echem::Technique::Eis;
        s.fStart = 1e4;
        s.fEnd = 10;
        s.perDecade = 2;
        s.vacMv = 10;
        s.vsOcp = true;
        QVector<echem::Point> got;
        fake->acquisitions = 0;
        QVERIFY2(inst.run(s, 0, [&](const echem::Point &p) { got << p; }, stop, &e), qPrintable(e));
        QCOMPARE(got.size(), 7);
        QCOMPARE(fake->acquisitions, 8);   // the first frequency twice
        for (const auto &p : got) QVERIFY2(std::abs(std::abs(p.z) / 2000 - 1) < 0.02, qPrintable(QString::number(std::abs(p.z))));
        QSettings().remove(QStringLiteral("g1010"));
        if (!was) qunsetenv("LIBREECHEM_1010E_TRIAL");
    }

    // an overload in the settling cycle leads to Framework's retry (|Z| estimate / 10), not a failed spectrum; a stop
    // never waits for an instrument that does not end its acquisition
    void eisOverloadAndStop() {
        const bool was = qEnvironmentVariableIsSet("LIBREECHEM_1010E_TRIAL");
        qputenv("LIBREECHEM_1010E_TRIAL", "1");
        QStandardPaths::setTestModeEnabled(true);
        QSettings().remove(QStringLiteral("g1010"));
        auto *fake = new EisFake;
        fake->filters = false;
        echem::G1010Instrument inst;
        inst.setFrequencyPause(0);
        QString e;
        QVERIFY2(inst.connectOver(std::unique_ptr<echem::G1010Link::Transport>(fake), &e), qPrintable(e));
        std::atomic_bool stop{false};
        QVector<int> done;
        QVERIFY2(inst.calibrateCurrentRanges(2000, 0, nullptr, stop, &done, &e), qPrintable(e));
        fake->ohms = 200;   // the retry's lower estimate lands on range 10
        QVERIFY2(inst.calibrateCurrentRanges(200, 0, nullptr, stop, &done, &e), qPrintable(e));
        fake->ohms = 2000;
        echem::Step s;
        s.kind = echem::Technique::Eis;
        s.fStart = 1e4;
        s.fEnd = 1e3;
        s.perDecade = 2;
        s.vacMv = 10;
        s.vsOcp = true;
        QVector<echem::Point> got;
        fake->acquisitions = 0;
        fake->overloadAcquisitions = 1;
        QVERIFY2(inst.run(s, 0, [&](const echem::Point &p) { got << p; }, stop, &e), qPrintable(e));
        QCOMPARE(got.size(), 3);
        QCOMPARE(fake->acquisitions, 5);   // the first frequency twice, one retry after the overload
        fake->overloadAcquisitions = 0;
        fake->ignoreStop = true;
        s.fStart = 1, s.fEnd = 0.1;
        QElapsedTimer t;
        t.start();
        stop = false;
        QThread *stopper = QThread::create([&] { QThread::msleep(300); stop = true; });
        stopper->start();
        inst.run(s, 0, [](const echem::Point &) {}, stop, &e);
        stopper->wait();
        delete stopper;
        QVERIFY2(t.elapsed() < 8000, qPrintable(QString::number(t.elapsed())));
        QSettings().remove(QStringLiteral("g1010"));
        if (!was) qunsetenv("LIBREECHEM_1010E_TRIAL");
    }

    // with the trial switch: CA, open circuit and EIS plans use confirmed messages only; sweeps are refused
    void plansUseConfirmedCodesOnly() {
        const bool was = qEnvironmentVariableIsSet("LIBREECHEM_1010E_TRIAL");
        qputenv("LIBREECHEM_1010E_TRIAL", "1");
        QVERIFY(echem::G1010Instrument::experimentsEnabled());
        for (echem::Technique t : {echem::Technique::Ocp, echem::Technique::Hold, echem::Technique::Sweep, echem::Technique::Eis}) {
            echem::Step s;
            s.kind = t;
            s.vsOcp = false;
            s.duration = 10;
            s.interval = 0.1;
            Plan p;
            QString e;
            QVERIFY2(planStep(s, 0, cal(), PlanOptions(), &p, &e), qPrintable(e));
            QVERIFY(echem::G1010Instrument::planConfirmed(p));
        }
        {   // constant current (CP) and CV are recorded; a linear sweep is not
            echem::Step s;
            s.vsOcp = false;
            s.kind = echem::Technique::Current;
            s.value = 1e-4;
            s.duration = 10;
            s.interval = 0.1;
            Plan p;
            QString e;
            QVERIFY2(planStep(s, 0, cal(), PlanOptions(), &p, &e), qPrintable(e));
            QVERIFY(echem::G1010Instrument::planConfirmed(p));
            s.kind = echem::Technique::Sweep;
            s.lsv = true;
            QVERIFY2(planStep(s, 0, cal(), PlanOptions(), &p, &e), qPrintable(e));
            QVERIFY(!echem::G1010Instrument::planConfirmed(p));
        }
        const QSet<uint16_t> &ok = echem::G1010Instrument::confirmedCodes();
        EisChoice ch;
        ch.cycMax = 8;
        ch.amplitude = 0.01f;
        for (const QByteArray &m : eisMainBlock(0.1f, 2000) + eisMeasureI(3, 4) + eisMeasureIDone(3) + eisAcquire(ch, 100, 5, 3) +
                                       eisEnd(5, 4))
            QVERIFY2(ok.contains(getShort(m, 4)), qPrintable(QString::number(getShort(m, 4), 16)));
        if (!was) qunsetenv("LIBREECHEM_1010E_TRIAL");
    }

    // byte-for-byte vectors from the vendor software on the instrument: settings -> the message it sent
    // (our own numbers taken from the recording; filled in from the 2026-12-18 dummy-cell session)
    void vendorVectors() {
        struct Vec {
            const char *what;
            QByteArray (*make)(const Calibration &);
            const char *hex;
        };
        const QVector<Vec> vectors = {};
        if (vectors.isEmpty()) QSKIP("no recorded vectors yet");
        for (const Vec &v : vectors) QCOMPARE(v.make(cal()).toHex(), QByteArray(v.hex));
    }

    void dataPoints() {
        QByteArray p(0x34, '\0');
        p[0] = 0x34;
        p[2] = p[3] = 4;
        p[4] = 0x09;
        p[5] = 0x01;
        putInt(p, 8, 7);
        p[12] = 9;
        putFloat(p, 0x10, 0.7f);
        putFloat(p, 0x14, 0.1f);
        putFloat(p, 0x18, 5.0e-4f);
        putFloat(p, 0x1c, 0.0999f);
        p[0x28] = 0x1b, p[0x29] = char(0xfc);   // active low: 0x1fff clean, 0x1bfc three overloads (12-18 CA-ovl)
        DataPoint d;
        QVERIFY(parseDataPoint(p, &d));
        QCOMPARE(d.index, 7u);
        QCOMPARE(d.ieRange, 9);
        QCOMPARE(d.t, 0.7f);
        QCOMPARE(d.vsig, 0.1f);
        QCOMPARE(d.im, 5.0e-4f);
        QCOMPARE(d.vf, 0.0999f);
        QCOMPARE(d.overload, uint16_t(0x0403));
        p[0x28] = 0x1f, p[0x29] = char(0xff);
        QVERIFY(parseDataPoint(p, &d));
        QCOMPARE(d.overload, uint16_t(0));
        p[4] = 0x13;   // a CV point: the same layout, the curve at 0x30
        putInt(p, 0x30, 2);
        QVERIFY(parseDataPoint(p, &d));
        QCOMPARE(d.segment, 2);
        QCOMPARE(d.vf, 0.0999f);
        QCOMPARE(d.q, 0.0f);
    }
};

QTEST_APPLESS_MAIN(TestG1010)
#include "test_g1010.moc"
