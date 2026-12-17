#pragma once
// Raw deflate (RFC 1951) decoder and a minimal zip archive reader: enough to open Neware .ndax files without a
// dependency (Qt has no public unzip). Stored, fixed-Huffman and dynamic-Huffman blocks; Zip64 sizes (Neware writes them); no encryption.
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace echem {

// Inflate raw deflate data (no zlib/gzip header). sizeHint pre-allocates the output (-1: unknown).
bool inflateRaw(const QByteArray &in, QByteArray *out, QString *error, qint64 sizeHint = -1);

class ZipReader {
public:
    struct Entry {
        QString name;
        quint16 method = 0;   // 0 stored, 8 deflate
        quint16 flags = 0;
        quint32 crc = 0;
        qint64 compressedSize = 0;
        qint64 size = 0;
        qint64 localOffset = 0;
    };

    bool open(const QString &path, QString *error);   // reads the whole file
    bool setData(const QByteArray &data, QString *error);
    const QVector<Entry> &entries() const { return entries_; }
    QStringList names() const;
    bool contains(const QString &name) const { return find(name) >= 0; }
    bool read(const QString &name, QByteArray *out, QString *error) const;   // checks the CRC

private:
    int find(const QString &name) const;
    QByteArray data_;
    QVector<Entry> entries_;
};

}  // namespace echem
