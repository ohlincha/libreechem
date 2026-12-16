// A minimal zip writer for Office files: deflated entries (Qt's own zlib through qCompress), written in order.
// Up to 4 GB in all (no Zip64): far beyond any workbook this program writes.
#pragma once

#include <QByteArray>
#include <QIODevice>
#include <QString>
#include <QVector>

namespace echem {

quint32 crc32(const QByteArray &data, quint32 crc = 0);

class ZipWriter {
public:
    explicit ZipWriter(QIODevice *out);
    static inline bool deflate = true;                       // false: entries stored (for the tests)
    bool add(const QString &name, const QByteArray &data);   // false: write error or too large
    bool finish();                                          // the central directory
    QString error() const { return error_; }

private:
    struct Entry { QByteArray name; quint32 crc, compressed, size, offset; bool deflated; };
    QIODevice *out_;
    QVector<Entry> entries_;
    quint64 offset_ = 0;
    QString error_;
    quint32 time_ = 0, date_ = 0;   // one time for every entry, in both headers
    bool write(const QByteArray &b);
};

}  // namespace echem
