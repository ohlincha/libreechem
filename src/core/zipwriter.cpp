#include "core/zipwriter.h"

#include <QDateTime>
#include <algorithm>

namespace echem {

quint32 crc32(const QByteArray &data, quint32 crc) {
    static quint32 table[256];
    static const bool ready = [] {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        return true;
    }();
    (void)ready;
    crc = ~crc;
    for (char ch : data) crc = table[(crc ^ static_cast<unsigned char>(ch)) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static void put16(QByteArray &b, quint32 v) { b.append(char(v & 0xFF)).append(char((v >> 8) & 0xFF)); }
static void put32(QByteArray &b, quint32 v) { put16(b, v & 0xFFFF); put16(b, v >> 16); }

static void dosTime(quint32 *time, quint32 *date) {
    const QDateTime now = QDateTime::currentDateTime();
    const QDate d = now.date();
    const QTime t = now.time();
    *time = quint32((t.hour() << 11) | (t.minute() << 5) | (t.second() / 2));
    *date = quint32(((std::max(d.year(), 1980) - 1980) << 9) | (d.month() << 5) | d.day());
}

ZipWriter::ZipWriter(QIODevice *out) : out_(out) { dosTime(&time_, &date_); }

bool ZipWriter::write(const QByteArray &b) {
    if (out_->write(b) != b.size()) {
        error_ = out_->errorString();
        return false;
    }
    offset_ += quint64(b.size());
    return true;
}

bool ZipWriter::add(const QString &name, const QByteArray &data) {
    // qCompress: 4-byte length, then a zlib stream (2-byte header, raw deflate, 4-byte Adler-32)
    if (data.size() >= 0x7FFFFFFF) {   // (qCompress and the zip format's 32-bit sizes)
        error_ = QStringLiteral("too large for one workbook");
        return false;
    }
    const QByteArray z = deflate ? qCompress(data, 6) : QByteArray();
    QByteArray body;
    bool deflated = deflate && z.size() >= 10 && !data.isEmpty();
    if (deflated) body = z.mid(6, z.size() - 10);
    if (!deflated || body.size() >= data.size()) { body = data; deflated = false; }
    if (quint64(data.size()) >= 0xFFFFFFFFull || offset_ + quint64(body.size()) + 1024 >= 0xFFFFFFFFull) {
        error_ = QStringLiteral("too large for one workbook");
        return false;
    }
    Entry e{name.toUtf8(), crc32(data), quint32(body.size()), quint32(data.size()), quint32(offset_), deflated};
    const quint32 t = time_, d = date_;
    QByteArray h;
    put32(h, 0x04034b50);
    put16(h, 20);                       // version needed
    put16(h, 0x0800);                   // UTF-8 names
    put16(h, deflated ? 8 : 0);
    put16(h, t);
    put16(h, d);
    put32(h, e.crc);
    put32(h, e.compressed);
    put32(h, e.size);
    put16(h, quint32(e.name.size()));
    put16(h, 0);
    h += e.name;
    if (!write(h) || !write(body)) return false;
    entries_.append(e);
    return true;
}

bool ZipWriter::finish() {
    const quint32 t = time_, d = date_;
    const quint64 start = offset_;
    QByteArray dir;
    for (const Entry &e : entries_) {
        put32(dir, 0x02014b50);
        put16(dir, 20);                 // made by
        put16(dir, 20);                 // needed
        put16(dir, 0x0800);
        put16(dir, e.deflated ? 8 : 0);
        put16(dir, t);
        put16(dir, d);
        put32(dir, e.crc);
        put32(dir, e.compressed);
        put32(dir, e.size);
        put16(dir, quint32(e.name.size()));
        put16(dir, 0);                  // extra
        put16(dir, 0);                  // comment
        put16(dir, 0);                  // disk
        put16(dir, 0);                  // internal attributes
        put32(dir, 0);                  // external attributes
        put32(dir, e.offset);
        dir += e.name;
    }
    if (start + quint64(dir.size()) >= 0xFFFFFFFFull || entries_.size() >= 0xFFFF) {
        error_ = QStringLiteral("too large for one workbook");
        return false;
    }
    const quint32 dirSize = quint32(dir.size());
    put32(dir, 0x06054b50);
    put16(dir, 0);
    put16(dir, 0);
    put16(dir, quint32(entries_.size()));
    put16(dir, quint32(entries_.size()));
    put32(dir, dirSize);
    put32(dir, quint32(start));
    put16(dir, 0);
    return write(dir);
}

}  // namespace echem
