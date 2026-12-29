// The 1010E's stand-in: the messages of the recorded traffic, no device
#pragma once
#include "core/g1010dev.h"
#include "core/g1010enc.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>

namespace {
// the base of a test's own folder: in memory where the system has such a folder (every write otherwise waits for the
// disk), else short: the sockets in it must fit macOS's 104 bytes (its own temporary folder is 50 of them already)
inline QString testBase() {
    if (QFileInfo(QStringLiteral("/dev/shm")).isWritable()) return QStringLiteral("/dev/shm");
#ifdef Q_OS_UNIX
    if (QFileInfo(QStringLiteral("/tmp")).isWritable()) return QStringLiteral("/tmp");
#endif
    return QDir::tempPath();
}
// the test's settings in memory where the system has such a folder
struct SettingsInMemory {
    QTemporaryDir dir{testBase() + QStringLiteral("/libreechem-test-XXXXXX")};
    SettingsInMemory() {   // in files on every system; without an organisation's name Windows keeps nothing, and says nothing
        QSettings::setDefaultFormat(QSettings::IniFormat);
        for (auto f : {QSettings::NativeFormat, QSettings::IniFormat}) QSettings::setPath(f, QSettings::UserScope, dir.path());
        QCoreApplication::setOrganizationName(QStringLiteral("libreechem-test"));
        // the run locks (libreechem-g1010-SERIAL.lock) and the remote socket in this test's own folder: tests run at
        // the same time use the same stand-in serial, and one's run must not look like another's live run
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(dir.path()));   // (made with mode 0700, as Qt wants it)
        qputenv("TMPDIR", QFile::encodeName(dir.path()));
        qputenv("TMP", QFile::encodeName(dir.path()));    // Windows
        qputenv("TEMP", QFile::encodeName(dir.path()));
    }
};
using namespace echem::g1010;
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
    uint8_t streaming = 0, points = 0;
    int index = 0;
    std::atomic_int cell{-1};   // the last cell order taken (CellOff, CellOn, CellMonitor); -1 none yet
    int cycles = 0, acquisitions = 0;
    int overloadAcquisitions = 0;   // the first N acquisitions report an AC current overload (status bits 0-1)
    // a slow instrument: every answer comes this late; the answer to message number `lost` never comes; onWrite sees every
    // message (its number) as it arrives; cellOns counts the orders to switch the cell on
    std::atomic_int answerMs{0}, written{0}, cellOns{0};
    int lost = -1;
    std::function<void(int)> onWrite;
    std::atomic_bool offUnanswered{false};   // the question after a cell-off (0x049c) is never answered
    int flood = 0;   // data of a run left behind: so many packets with every message, until the cell is ordered off
    QElapsedTimer lastWrite;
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
        const int number = written++;
        const QByteArray before = pending;
        Fake::write(b, ms, e);
        if (number == lost || (offUnanswered && getShort(b, 4) == 0x049c)) pending = before;
        for (int i = 0; i < flood && cell != CellOff; ++i) queue(frame(9, 0x0d01, 26));
        lastWrite.start();
        if (onWrite) onWrite(number);
        if (qEnvironmentVariableIsSet("FAKE_TRACE")) fprintf(stderr, "> %s\n", b.toHex().constData());
        const uint16_t c = getShort(b, 4);
        const uint8_t tag = uint8_t(b[2]);
        if ((c == 0x0319 || c == 0x0325 || c == 0x0335 || c == MakeChrono) && tag == 1) {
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
                for (int i = 0; i < 12; ++i) {
                    QByteArray p = frame(tag, 0x1201, 0x30);
                    putInt(p, 0x08, i);
                    putFloat(p, 0x10, 0.25f * i);
                    putFloat(p, 0x1c, 2e-6f);
                    queue(p);
                }
                queue(frame(tag, 0x050a, 8));
            } else if (k == 0x0335) {
                streaming = tag;
                cycles = 0;
                ++acquisitions;
            } else {   // a hold or a sweep: points until the host stops it
                points = tag;
                index = 0;
            }
        }
        if (c == 0x0504 && tag == points) points = 0;
        for (int v : {CellOff, CellOn, CellMonitor})
            if (b.mid(2) == pstatInt(Cell, v).mid(2)) cell = v, cellOns += v == CellOn;
        if (c == 0x0504 && tag == streaming && !ignoreStop) {
            streaming = 0;
            queue(frame(tag, 0x050a, 8));
        }
        return true;
    }
    QByteArray read(int ms, QString *e) override {
        if (const qint64 left = answerMs - (lastWrite.isValid() ? lastWrite.elapsed() : 0); left > 0) {
            QThread::msleep(ulong(std::min<qint64>(left, ms)));
            if (left > ms) return {};
        }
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
        if (points) {
            QByteArray p = frame(points, 0x0901, 0x34);
            putInt(p, 0x08, index++);
            putFloat(p, 0x10, 0.1f * index);
            putFloat(p, 0x18, 1e-5f);
            putFloat(p, 0x1c, 0.1f);
            p[0x28] = 0x1f, p[0x29] = char(0xff);
            queue(p);
            QThread::msleep(5);
        }
        return Fake::read(ms, e);
    }
};
}  // namespace
