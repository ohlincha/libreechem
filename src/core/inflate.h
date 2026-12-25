#pragma once
// Raw deflate (RFC 1951) decoder and a minimal zip archive reader: enough to open Neware .ndax files without a
// dependency (Qt has no public unzip). Stored, fixed-Huffman and dynamic-Huffman blocks; Zip64 sizes (Neware writes them); no encryption.
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

namespace echem {

// Inflate raw deflate data (no zlib/gzip header). sizeHint pre-allocates the output (-1: unknown).
bool inflateRaw(const QByteArray &in, QByteArray *out, QString *error, qint64 sizeHint = -1);

// The same with bounded memory: the output is handed to sink in pieces (false from it: stop). It is not kept.
using InflateSink = std::function<bool(const char *data, qint64 size)>;
bool inflateStream(const QByteArray &in, const InflateSink &sink, QString *error);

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

    void setStreamed(bool on) { streamed_ = on; }   // before open: a file of up to 1 GB, entries of up to 2 GB, for stream()
    // what stream() unpacks at most from a file of this size, all entries together: a workbook grows some 10 to 30 times
    static qint64 streamTotal(qint64 packed);
    bool open(const QString &path, QString *error);   // reads the whole file
    bool setData(const QByteArray &data, QString *error);
    const QVector<Entry> &entries() const { return entries_; }
    QStringList names() const;
    bool contains(const QString &name) const { return find(name) >= 0; }
    bool read(const QString &name, QByteArray *out, QString *error) const;   // checks the CRC
    // hands the entry to sink in pieces of a few MB; checks size and CRC at the end
    bool stream(const QString &name, const InflateSink &sink, QString *error) const;

private:
    int find(const QString &name) const;
    bool raw(const QString &name, QByteArray *data, const Entry **entry, QString *error) const;
    bool streamed_ = false;
    mutable qint64 handed_ = 0;   // unpacked by stream() so far
    QByteArray data_;
    QVector<Entry> entries_;
};

}  // namespace echem
