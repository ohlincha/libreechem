#include "g1010.h"

#include <cstring>

namespace echem::g1010 {

uint8_t checksum(const QByteArray &msg) {
    unsigned s = 0;
    for (int i = 0; i < msg.size(); ++i)
        if (i != 1) s += uint8_t(msg[i]);
    return uint8_t(s);
}

bool checksumOk(const QByteArray &msg) {
    return msg.size() >= 2 && (msg[1] == 0 || uint8_t(msg[1]) == checksum(msg));
}

QByteArray encode(uint8_t tag, uint16_t code, const QByteArray &payload) {
    if (payload.size() > MaxPayload) return {};
    QByteArray b(6, '\0');
    b[0] = char(6 + payload.size());
    b[2] = char(tag);
    b[3] = char(tag);
    b[4] = char(code >> 8);
    b[5] = char(code & 0xff);
    return b + payload;
}

void putInt(QByteArray &b, int at, int32_t v) {
    if (at < 0 || at + 4 > b.size()) return;
    const uint32_t u = uint32_t(v);
    b[at] = char(u >> 24);
    b[at + 1] = char(u >> 16);
    b[at + 2] = char(u >> 8);
    b[at + 3] = char(u);
}

void putFloat(QByteArray &b, int at, float v) {
    uint32_t u;
    std::memcpy(&u, &v, 4);
    putInt(b, at, int32_t(u));
}

uint32_t getUInt(const QByteArray &b, int at) {
    if (at < 0 || at + 4 > b.size()) return 0;
    return uint32_t(uint8_t(b[at])) << 24 | uint32_t(uint8_t(b[at + 1])) << 16 | uint32_t(uint8_t(b[at + 2])) << 8 |
           uint32_t(uint8_t(b[at + 3]));
}

int32_t getInt(const QByteArray &b, int at) { return int32_t(getUInt(b, at)); }

uint16_t getShort(const QByteArray &b, int at) {
    if (at < 0 || at + 2 > b.size()) return 0;
    return uint16_t(uint8_t(b[at]) << 8 | uint8_t(b[at + 1]));
}

float getFloat(const QByteArray &b, int at) {
    const uint32_t u = getUInt(b, at);
    float v;
    std::memcpy(&v, &u, 4);
    return v;
}

QByteArray setInt(uint8_t tag, uint16_t code, int32_t value) {
    QByteArray p(6, '\0');
    putInt(p, 2, value);
    return encode(tag, code, p);
}

QByteArray setFloat(uint8_t tag, uint16_t code, float value) {
    QByteArray p(6, '\0');
    putFloat(p, 2, value);
    return encode(tag, code, p);
}

bool Reader::next(Message *m) {
    // a message starts with a length of at least 6, the tag twice and a code whose high byte is a known group, and
    // its sum must match once it is all here
    int i = 0;
    while (i + 6 <= buf_.size()) {
        const int n = uint8_t(buf_[i]);
        const uint8_t hi = uint8_t(buf_[i + 4]);
        if (n >= 6 && buf_[i + 2] == buf_[i + 3] && hi >= 1 && hi <= 0x2f) {
            if (i + n > buf_.size()) break;   // the rest comes with the next transfer
            const QByteArray frame = buf_.mid(i, n);
            if (!checksumOk(frame)) {   // corrupted, or stray bytes that only looked like a start: scan on
                ++i;
                continue;
            }
            m->bytes = frame;
            m->tag = uint8_t(buf_[i + 2]);
            m->code = getShort(buf_, i + 4);
            skipped_ += i;
            buf_.remove(0, i + n);
            return true;
        }
        ++i;
    }
    skipped_ += i;
    buf_.remove(0, i);
    return false;
}

bool parsePoint(const Message &m, RawPoint *p) {
    const QByteArray &b = m.bytes;
    if (m.code != PointCode || b.size() < 0x34) return false;
    p->index = getUInt(b, 8);
    for (int k = 0; k < 4; ++k) p->status[k] = uint8_t(b[12 + k]);
    static const int at[8] = {0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x2c, 0x30};
    for (int k = 0; k < 8; ++k) p->value[k] = getFloat(b, at[k]);
    p->word[0] = getShort(b, 0x28);
    p->word[1] = getShort(b, 0x2a);
    return true;
}

}  // namespace echem::g1010
