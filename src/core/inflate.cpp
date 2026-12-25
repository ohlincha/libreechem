#include "inflate.h"

#include "zipwriter.h"   // crc32

#include <algorithm>
#include <QFile>
#include <cstring>

namespace echem {

namespace {

constexpr qint64 kEntryLimit = 128 * 1024 * 1024;
constexpr qint64 kChunk = 4 * 1024 * 1024;   // streamed output is handed on in pieces of about this size
constexpr qint64 kArchiveLimit = 256 * 1024 * 1024;
constexpr quint64 kEntryCount = 4096;
constexpr qint64 kStreamLimit = 2048LL * 1024 * 1024;   // one streamed entry: more than Excel's million rows need
constexpr qint64 kStreamedArchive = 1024LL * 1024 * 1024;   // the packed file, when its entries are streamed

// ---- bit reader (deflate packs bits least-significant first) ----
struct Bits {
    const uchar *p;
    qint64 n;
    qint64 pos = 0;      // next byte
    quint32 buf = 0;     // bit buffer
    int cnt = 0;         // bits in buf
    bool overrun = false;

    bool need(int k) {
        while (cnt < k) {
            if (pos >= n) { overrun = true; return false; }
            buf |= quint32(p[pos++]) << cnt;
            cnt += 8;
        }
        return true;
    }
    int get(int k) {   // k <= 24
        if (k == 0) return 0;
        if (!need(k)) return -1;
        const int v = int(buf & ((1u << k) - 1));
        buf >>= k;
        cnt -= k;
        return v;
    }
    void alignByte() { pos -= cnt / 8; buf = 0; cnt = 0; }
};

// ---- canonical Huffman code: a fast table for codes up to kFast bits, bit-by-bit decoding beyond ----
constexpr int kMaxBits = 15;
constexpr int kFast = 9;

struct Huffman {
    short count[kMaxBits + 1] = {};
    QVector<short> symbol;
    // fast table: entry = (length << 9) | symbol, 0 = not in the table
    QVector<quint16> fast;

    // returns false for an over-subscribed code (an incomplete code is allowed: deflate permits one-code trees)
    bool build(const quint8 *lengths, int n) {
        std::memset(count, 0, sizeof(count));
        for (int s = 0; s < n; ++s) count[lengths[s]]++;
        count[0] = 0;
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        short offs[kMaxBits + 2];
        offs[1] = 0;
        for (int len = 1; len <= kMaxBits; ++len) offs[len + 1] = short(offs[len] + count[len]);
        symbol.fill(0, n);
        for (int s = 0; s < n; ++s)
            if (lengths[s]) symbol[offs[lengths[s]]++] = short(s);
        // fast table: walk the canonical codes of length <= kFast
        fast.fill(0, 1 << kFast);
        int code = 0, index = 0;
        for (int len = 1; len <= kFast; ++len) {
            for (int k = 0; k < count[len]; ++k) {
                const int c = code + k;                 // canonical code, MSB-first
                int rev = 0;                            // bit-reversed for LSB-first lookup
                for (int b = 0; b < len; ++b) rev |= ((c >> b) & 1) << (len - 1 - b);
                const quint16 e = quint16((len << 9) | symbol[index + k]);
                for (int fill = rev; fill < (1 << kFast); fill += 1 << len) fast[fill] = e;
            }
            index += count[len];
            code = (code + count[len]) << 1;
        }
        return true;
    }

    int decode(Bits &b) const {
        b.need(kFast);   // may run short at the end of the data: bits beyond cnt are zero, checked below
        const quint16 e = fast[int(b.buf & ((1u << kFast) - 1))];
        if (e && (e >> 9) <= b.cnt) {
            const int len = e >> 9;
            b.buf >>= len;
            b.cnt -= len;
            return e & 0x1ff;
        }
        b.overrun = false;
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            const int bit = b.get(1);
            if (bit < 0) return -1;
            code |= bit;
            const int c = count[len];
            if (code - c < first) return symbol[index + (code - first)];
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return -2;   // invalid code
    }
};

const short kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                            35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const short kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const short kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                             257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const short kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

bool fail(QString *error, const QString &msg) {
    if (error) *error = msg;
    return false;
}

// a full chunk goes to the sink; the last 32 KB, the furthest a match reaches back, stay
bool handOn(QByteArray &out, qint64 &given, const InflateSink &sink, QString *error) {
    if (out.size() < kChunk) return true;
    if (!sink(out.constData() + given, out.size() - given)) return fail(error, QStringLiteral("stopped"));
    out.remove(0, out.size() - 32768);
    given = out.size();
    return true;
}

bool inflateCodes(Bits &b, QByteArray &out, const Huffman &lit, const Huffman &dist, qint64 limit, QString *error,
                  const InflateSink *sink = nullptr, qint64 *given = nullptr) {
    for (;;) {
        if (sink && !handOn(out, *given, *sink, error)) return false;
        const int sym = lit.decode(b);
        if (sym < 0) return fail(error, sym == -1 ? QStringLiteral("deflate data ends early")
                                                  : QStringLiteral("invalid deflate code"));
        if (sym < 256) {
            if (out.size() >= limit) return fail(error, QStringLiteral("deflate output exceeds its limit"));
            out.append(char(sym));
        } else if (sym == 256) {
            return true;
        } else {
            const int li = sym - 257;
            if (li >= 29) return fail(error, QStringLiteral("invalid deflate length code"));
            const int le = b.get(kLenExtra[li]);
            if (le < 0) return fail(error, QStringLiteral("deflate data ends early"));
            const int len = kLenBase[li] + le;
            const int ds = dist.decode(b);
            if (ds < 0 || ds >= 30) return fail(error, QStringLiteral("invalid deflate distance code"));
            const int de = b.get(kDistExtra[ds]);
            if (de < 0) return fail(error, QStringLiteral("deflate data ends early"));
            const qint64 d = kDistBase[ds] + de;
            const qint64 have = out.size();
            if (d > have) return fail(error, QStringLiteral("deflate distance too far back"));
            if (len > limit - have) return fail(error, QStringLiteral("deflate output exceeds its limit"));
            out.resize(have + len);
            char *o = out.data();
            for (qint64 k = 0; k < len; ++k) o[have + k] = o[have - d + k];   // may overlap: byte by byte
        }
    }
}

}  // namespace

static bool inflateTo(const QByteArray &in, QByteArray *out, QString *error, qint64 sizeHint, const InflateSink *sink) {
    out->clear();
    qint64 given = 0;
    if (!sink && sizeHint > kEntryLimit) return fail(error, QStringLiteral("deflate output exceeds its limit"));
    const qint64 limit = sink ? 2 * kChunk : sizeHint < 0 ? kEntryLimit : sizeHint;
    Bits b{reinterpret_cast<const uchar *>(in.constData()), in.size()};
    struct Fixed {
        Huffman lit, dist;
        Fixed() {
            quint8 l[288];
            for (int s = 0; s < 144; ++s) l[s] = 8;
            for (int s = 144; s < 256; ++s) l[s] = 9;
            for (int s = 256; s < 280; ++s) l[s] = 7;
            for (int s = 280; s < 288; ++s) l[s] = 8;
            lit.build(l, 288);
            quint8 d[30];
            for (quint8 &x : d) x = 5;
            dist.build(d, 30);
        }
    };
    static const Fixed fixed;   // thread-safe initialisation
    const Huffman &fixedLit = fixed.lit, &fixedDist = fixed.dist;
    int last = 0;
    do {
        if (sink && !handOn(*out, given, *sink, error)) return false;
        last = b.get(1);
        const int type = b.get(2);
        if (last < 0 || type < 0) return fail(error, QStringLiteral("deflate data ends early"));
        if (type == 0) {   // stored
            b.alignByte();
            if (b.pos + 4 > b.n) return fail(error, QStringLiteral("deflate data ends early"));
            const int len = b.p[b.pos] | (b.p[b.pos + 1] << 8);
            const int nlen = b.p[b.pos + 2] | (b.p[b.pos + 3] << 8);
            b.pos += 4;
            if (len != (~nlen & 0xffff)) return fail(error, QStringLiteral("corrupt stored deflate block"));
            if (b.pos + len > b.n) return fail(error, QStringLiteral("deflate data ends early"));
            if (len > limit - out->size()) return fail(error, QStringLiteral("deflate output exceeds its limit"));
            out->append(reinterpret_cast<const char *>(b.p + b.pos), len);
            b.pos += len;
        } else if (type == 1) {
            if (!inflateCodes(b, *out, fixedLit, fixedDist, limit, error, sink, &given)) return false;
        } else if (type == 2) {
            const int hlit = b.get(5), hdist = b.get(5), hclen = b.get(4);
            if (hlit < 0 || hdist < 0 || hclen < 0) return fail(error, QStringLiteral("deflate data ends early"));
            const int nlen = hlit + 257, ndist = hdist + 1, ncode = hclen + 4;
            if (nlen > 286 || ndist > 30) return fail(error, QStringLiteral("bad deflate code counts"));
            static const quint8 order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            quint8 lengths[320] = {};
            for (int k = 0; k < ncode; ++k) {
                const int v = b.get(3);
                if (v < 0) return fail(error, QStringLiteral("deflate data ends early"));
                lengths[order[k]] = quint8(v);
            }
            Huffman lencode;
            if (!lencode.build(lengths, 19)) return fail(error, QStringLiteral("bad deflate code lengths"));
            std::memset(lengths, 0, sizeof(lengths));
            int idx = 0;
            while (idx < nlen + ndist) {
                int sym = lencode.decode(b);
                if (sym < 0) return fail(error, QStringLiteral("bad deflate code lengths"));
                if (sym < 16) {
                    lengths[idx++] = quint8(sym);
                } else {
                    int rep = 0;
                    quint8 val = 0;
                    if (sym == 16) {
                        if (idx == 0) return fail(error, QStringLiteral("bad deflate code lengths"));
                        val = lengths[idx - 1];
                        rep = 3 + b.get(2);
                    } else if (sym == 17) {
                        rep = 3 + b.get(3);
                    } else {
                        rep = 11 + b.get(7);
                    }
                    if (b.overrun) return fail(error, QStringLiteral("deflate data ends early"));
                    if (idx + rep > nlen + ndist) return fail(error, QStringLiteral("bad deflate code lengths"));
                    while (rep--) lengths[idx++] = val;
                }
            }
            if (lengths[256] == 0) return fail(error, QStringLiteral("deflate block has no end code"));
            Huffman lit, dist;
            if (!lit.build(lengths, nlen) || !dist.build(lengths + nlen, ndist))
                return fail(error, QStringLiteral("bad deflate code lengths"));
            if (!inflateCodes(b, *out, lit, dist, limit, error, sink, &given)) return false;
        } else {
            return fail(error, QStringLiteral("invalid deflate block type"));
        }
    } while (!last);
    if (sink && out->size() > given && !(*sink)(out->constData() + given, out->size() - given)) return fail(error, QStringLiteral("stopped"));
    return true;
}

bool inflateRaw(const QByteArray &in, QByteArray *out, QString *error, qint64 sizeHint) {
    return inflateTo(in, out, error, sizeHint, nullptr);
}

bool inflateStream(const QByteArray &in, const InflateSink &sink, QString *error) {
    QByteArray window;   // what is not handed on yet, after the 32 KB a match can reach back
    return inflateTo(in, &window, error, -1, &sink);
}

// ---- zip ----

namespace {
quint16 u16(const QByteArray &d, qint64 o) {
    return quint16(uchar(d[o]) | (uchar(d[o + 1]) << 8));
}
quint32 u32(const QByteArray &d, qint64 o) {
    return quint32(uchar(d[o])) | (quint32(uchar(d[o + 1])) << 8) | (quint32(uchar(d[o + 2])) << 16) |
           (quint32(uchar(d[o + 3])) << 24);
}
quint64 u64(const QByteArray &d, qint64 o) {
    return quint64(u32(d, o)) | (quint64(u32(d, o + 4)) << 32);
}
}  // namespace

bool ZipReader::open(const QString &path, QString *error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return fail(error, QStringLiteral("cannot open %1").arg(path));
    const qint64 limit = streamed_ ? kStreamedArchive : kArchiveLimit;
    if (f.size() > limit) return fail(error, QStringLiteral("zip archive exceeds its size limit"));
    return setData(f.read(limit + 1), error);
}

bool ZipReader::setData(const QByteArray &data, QString *error) {
    data_ = data;
    entries_.clear();
    const qint64 n = data_.size();
    if (n > (streamed_ ? kStreamedArchive : kArchiveLimit)) return fail(error, QStringLiteral("zip archive exceeds its size limit"));
    // end of central directory: 22 bytes + comment of up to 65535
    qint64 eocd = -1;
    for (qint64 o = n - 22; o >= 0 && o >= n - 22 - 65535; --o) {
        if (u32(data_, o) == 0x06054b50u) { eocd = o; break; }
    }
    if (eocd < 0) return fail(error, QStringLiteral("not a zip archive (no end of central directory)"));
    quint64 count = u16(data_, eocd + 10);
    quint64 cdSize = u32(data_, eocd + 12);
    quint64 cdOffset = u32(data_, eocd + 16);
    if (count == 0xffff || cdSize == 0xffffffffu || cdOffset == 0xffffffffu) {   // Zip64 end of central directory
        const qint64 loc = eocd - 20;
        if (loc < 0 || u32(data_, loc) != 0x07064b50u) return fail(error, QStringLiteral("corrupt Zip64 archive"));
        const quint64 e64 = u64(data_, loc + 8);
        if (loc < 56 || e64 > quint64(loc - 56) || u32(data_, qint64(e64)) != 0x06064b50u)
            return fail(error, QStringLiteral("corrupt Zip64 archive"));
        count = u64(data_, qint64(e64) + 32);
        cdSize = u64(data_, qint64(e64) + 40);
        cdOffset = u64(data_, qint64(e64) + 48);
    }
    if (cdOffset > quint64(eocd) || cdSize > quint64(eocd) - cdOffset)
        return fail(error, QStringLiteral("zip central directory outside the file"));
    if (count > kEntryCount || count > cdSize / 46)
        return fail(error, QStringLiteral("invalid zip entry count"));
    const qint64 endCd = qint64(cdOffset + cdSize);
    qint64 o = qint64(cdOffset);
    qint64 totalSize = 0;
    QVector<Entry> entries;
    for (quint64 k = 0; k < count; ++k) {
        if (endCd - o < 46 || u32(data_, o) != 0x02014b50u) return fail(error, QStringLiteral("corrupt zip central directory"));
        Entry e;
        e.flags = u16(data_, o + 8);
        e.method = u16(data_, o + 10);
        e.crc = u32(data_, o + 16);
        e.compressedSize = u32(data_, o + 20);
        e.size = u32(data_, o + 24);
        const int nameLen = u16(data_, o + 28), extraLen = u16(data_, o + 30), commentLen = u16(data_, o + 32);
        e.localOffset = u32(data_, o + 42);
        if (o + 46 + nameLen + extraLen + commentLen > endCd) return fail(error, QStringLiteral("corrupt zip central directory"));
        const QByteArray name = data_.mid(o + 46, nameLen);
        e.name = (e.flags & 0x800) ? QString::fromUtf8(name) : QString::fromLatin1(name);
        // Zip64 extra field (id 1): 8-byte values for those fields that hold 0xffffffff, in this order
        const bool bigSize = e.size == 0xffffffffu, bigComp = e.compressedSize == 0xffffffffu,
                   bigOff = e.localOffset == 0xffffffffu;
        if (bigSize || bigComp || bigOff) {
            bool found = false;
            for (qint64 x = o + 46 + nameLen; x + 4 <= o + 46 + nameLen + extraLen;) {
                const int id = u16(data_, x), len = u16(data_, x + 2);
                if (x + 4 + len > o + 46 + nameLen + extraLen) break;
                if (id == 1) {
                    qint64 p = x + 4;
                    const qint64 end = p + len;
                    auto take = [&](qint64 *v) {
                        if (p + 8 > end) return false;
                        const quint64 value = u64(data_, p);
                        if (value > quint64(kArchiveLimit)) return false;
                        *v = qint64(value);
                        p += 8;
                        return true;
                    };
                    found = (!bigSize || take(&e.size)) && (!bigComp || take(&e.compressedSize)) &&
                            (!bigOff || take(&e.localOffset));
                    break;
                }
                x += 4 + len;
            }
            if (!found) return fail(error, QStringLiteral("corrupt Zip64 entry %1").arg(e.name));
        }
        // the size of what is read into memory; a stream needs only its chunk (read() refuses a large entry)
        if (!streamed_ && (e.size > kEntryLimit || e.size > kArchiveLimit - totalSize))
            return fail(error, QStringLiteral("zip output exceeds its size limit"));
        if (!streamed_) totalSize += e.size;
        entries << e;
        o += 46 + nameLen + extraLen + commentLen;
    }
    entries_ = std::move(entries);
    return true;
}

QStringList ZipReader::names() const {
    QStringList l;
    for (const Entry &e : entries_) l << e.name;
    return l;
}

int ZipReader::find(const QString &name) const {
    for (int k = 0; k < entries_.size(); ++k)
        if (entries_[k].name == name) return k;
    return -1;
}

// an entry's packed bytes (not copied)
bool ZipReader::raw(const QString &name, QByteArray *data, const Entry **entry, QString *error) const {
    const int k = find(name);
    if (k < 0) return fail(error, QStringLiteral("%1 not in the archive").arg(name));
    const Entry &e = entries_[k];
    const qint64 lo = e.localOffset;
    if (lo < 0 || lo > data_.size() - 30 || u32(data_, lo) != 0x04034b50u)
        return fail(error, QStringLiteral("corrupt zip entry %1").arg(name));
    if (e.flags & 1) return fail(error, QStringLiteral("%1 is encrypted").arg(name));
    const qint64 start = lo + 30 + u16(data_, lo + 26) + u16(data_, lo + 28);
    if (start > data_.size() || e.compressedSize > data_.size() - start) return fail(error, QStringLiteral("zip entry %1 is cut short").arg(name));
    if (e.method != 0 && e.method != 8) return fail(error, QStringLiteral("%1: zip compression method %2 not supported").arg(name).arg(e.method));
    if (e.method == 0 && e.compressedSize != e.size) return fail(error, QStringLiteral("%1: wrong stored size").arg(name));
    *data = QByteArray::fromRawData(data_.constData() + start, e.compressedSize);
    *entry = &e;
    return true;
}

bool ZipReader::read(const QString &name, QByteArray *out, QString *error) const {
    QByteArray packed;
    const Entry *e = nullptr;
    if (!raw(name, &packed, &e, error)) return false;
    QString why;
    if (e->method == 0) *out = QByteArray(packed.constData(), packed.size());
    else if (!inflateRaw(packed, out, &why, e->size)) return fail(error, QStringLiteral("%1: %2").arg(name, why));
    if (out->size() != e->size) return fail(error, QStringLiteral("%1: wrong unpacked size").arg(name));
    if (crc32(*out) != e->crc) return fail(error, QStringLiteral("%1: CRC check failed").arg(name));
    return true;
}

qint64 ZipReader::streamTotal(qint64 packed) { return std::max(2 * kStreamLimit, 100 * packed); }

bool ZipReader::stream(const QString &name, const InflateSink &sink, QString *error) const {
    QByteArray packed;
    const Entry *e = nullptr;
    if (!raw(name, &packed, &e, error)) return false;
    if (e->size > kStreamLimit) return fail(error, QStringLiteral("%1 exceeds the size limit of 2 GB").arg(name));
    qint64 total = 0;
    bool over = false;
    quint32 crc = 0;
    const qint64 most = streamTotal(data_.size());   // also when an entry is read again
    const InflateSink counted = [&](const char *d, qint64 n) {
        total += n;
        handed_ += n;
        if ((over = handed_ > most)) return false;
        if (total > e->size) return false;   // more than the archive says
        crc = crc32(QByteArray::fromRawData(d, n), crc);
        return sink(d, n);
    };
    QString why;
    if (e->method == 0) {
        if (!counted(packed.constData(), packed.size()) && !over) return fail(error, QStringLiteral("%1: stopped").arg(name));
    } else if (!inflateStream(packed, counted, &why) && !over) {
        return fail(error, QStringLiteral("%1: %2").arg(name, why));
    }
    if (over) return fail(error, QStringLiteral("the archive exceeds the size limit of %1 GB unpacked").arg(most >> 30));
    if (total != e->size) return fail(error, QStringLiteral("%1: wrong unpacked size").arg(name));
    if (crc != e->crc) return fail(error, QStringLiteral("%1: CRC check failed").arg(name));
    return true;
}

}  // namespace echem
