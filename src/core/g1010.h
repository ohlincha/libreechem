#pragma once
// Interface 1010E messages: framing, numbers and measured points. Our own code; the layout was worked out from the
// instrument's traffic. Nothing here talks to the instrument (see usblink.h for that).
//
// A message, in both directions:  [length][sum][tag][tag][code hi][code lo][payload ...]
//   length  the whole message in bytes (so at most 255)
//   sum     the other bytes added up, modulo 256 (the computer sends 0)
//   tag     which object in the instrument the message is for (the potentiostat, a signal, a data acquisition),
//           given twice
//   code    what the message does; an answer carries the request's code + 1
//   numbers big-endian: 32-bit integers and IEEE single-precision floats
#include <QByteArray>
#include <QVector>
#include <cstdint>

namespace echem::g1010 {

struct Message {
    uint8_t tag = 0;
    uint16_t code = 0;
    QByteArray bytes;   // the whole message as sent or received
    QByteArray payload() const { return bytes.mid(6); }
};

uint8_t checksum(const QByteArray &msg);   // over every byte but the sum itself
bool checksumOk(const QByteArray &msg);    // true also when the sum is 0 (not filled in)

constexpr int MaxPayload = 255 - 6;   // the length byte counts the whole message
// a message: header + payload (the sum left 0, as the computer sends it); empty when the payload is too long
QByteArray encode(uint8_t tag, uint16_t code, const QByteArray &payload);
// the common 12-byte setting: two zero bytes, then a 32-bit value
QByteArray setInt(uint8_t tag, uint16_t code, int32_t value);
QByteArray setFloat(uint8_t tag, uint16_t code, float value);

// numbers at a byte offset; a read that would run past the end gives 0, such a write does nothing
void putInt(QByteArray &b, int at, int32_t v);
void putFloat(QByteArray &b, int at, float v);
int32_t getInt(const QByteArray &b, int at);
uint32_t getUInt(const QByteArray &b, int at);
uint16_t getShort(const QByteArray &b, int at);
float getFloat(const QByteArray &b, int at);

// splits the byte stream from the instrument into messages; bytes that cannot start one, and messages whose sum is
// wrong, are skipped (one byte at a time, so a message inside the bad bytes is still found) and counted
class Reader {
public:
    void feed(const QByteArray &bytes) { buf_ += bytes; }
    bool next(Message *m);
    int skipped() const { return skipped_; }
    int pending() const { return int(buf_.size()); }

private:
    QByteArray buf_;
    int skipped_ = 0;
};

// one measured point (code 0x0901 on a data acquisition's tag): the point number, four status bytes and the
// eight values, in the order they come; which value is time, potential or current is set by the acquisition
struct RawPoint {
    uint32_t index = 0;
    uint8_t status[4] = {0, 0, 0, 0};
    float value[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    uint16_t word[2] = {0, 0};
};
constexpr uint16_t PointCode = 0x0901;
bool parsePoint(const Message &m, RawPoint *p);

}  // namespace echem::g1010
