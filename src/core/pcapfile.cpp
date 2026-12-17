#include "pcapfile.h"
#include "btsfiles.h"

#include <climits>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace echem {

namespace {

quint16 be16(const uchar *p) { return quint16(p[0] << 8 | p[1]); }
quint32 be32(const uchar *p) { return quint32(p[0]) << 24 | quint32(p[1]) << 16 | quint32(p[2]) << 8 | p[3]; }

constexpr quint32 kShb = 0x0A0D0D0A, kIdb = 1, kPb = 2, kSpb = 3, kEpb = 6;
constexpr qint64 kMaxBlock = 64LL * 1024 * 1024;

void putLe16(QByteArray &b, quint16 v) {
    const char c[2] = {char(v & 0xff), char(v >> 8)};
    b.append(c, 2);
}
void putLe32(QByteArray &b, quint32 v) {
    const char c[4] = {char(v & 0xff), char(v >> 8 & 0xff), char(v >> 16 & 0xff), char(v >> 24)};
    b.append(c, 4);
}
void pad4(QByteArray &b) {
    while (b.size() % 4) b.append('\0');
}
QByteArray block(quint32 type, const QByteArray &body) {
    QByteArray b;
    const quint32 len = quint32(12 + body.size());
    putLe32(b, type);
    putLe32(b, len);
    b += body;
    putLe32(b, len);
    return b;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// headers

QString ipText(quint32 ip) {
    return QStringLiteral("%1.%2.%3.%4").arg(ip >> 24).arg(ip >> 16 & 0xff).arg(ip >> 8 & 0xff).arg(ip & 0xff);
}

bool parseTcp(const CapturedPacket &p, TcpSegment *out) {
    const uchar *d = reinterpret_cast<const uchar *>(p.data.constData());
    const int n = int(p.data.size());
    int ip = -1;
    switch (p.linkType) {
    case LinkEthernet: {
        if (n < 14) return false;
        int o = 12;
        quint16 et = be16(d + o);
        while ((et == 0x8100 || et == 0x88a8) && o + 6 <= n) {   // VLAN tags
            o += 4;
            et = be16(d + o);
        }
        if (et != 0x0800) return false;
        ip = o + 2;
        break;
    }
    case LinkNull: {
        if (n < 4) return false;
        const quint32 fam = qFromLittleEndian<quint32>(d);
        if (fam != 2 && fam != 0x02000000) return false;
        ip = 4;
        break;
    }
    case LinkRaw:
    case LinkIpv4: ip = 0; break;
    case LinkLinuxSll:
        if (n < 16 || be16(d + 14) != 0x0800) return false;
        ip = 16;
        break;
    case LinkLinuxSll2:
        if (n < 20 || be16(d) != 0x0800) return false;
        ip = 20;
        break;
    default: return false;
    }
    if (ip + 20 > n || (d[ip] >> 4) != 4) return false;
    const int ihl = (d[ip] & 15) * 4;
    const int total = be16(d + ip + 2);
    const quint16 frag = be16(d + ip + 6);
    if (ihl < 20 || (total != 0 && (total < ihl + 20 || total > n - ip)) || d[ip + 9] != 6) return false;
    if ((frag & 0x1fff) != 0 || (frag & 0x2000)) return false;   // IP fragments: not used by this traffic
    const int t = ip + ihl;
    if (t + 20 > n) return false;
    const int doff = (d[t + 12] >> 4) * 4;
    if (doff < 20 || t + doff > n) return false;
    const int end = total == 0 ? n : ip + total;
    if (t + doff > end) return false;
    out->time = p.time;
    out->srcIp = be32(d + ip + 12);
    out->dstIp = be32(d + ip + 16);
    out->srcPort = be16(d + t);
    out->dstPort = be16(d + t + 2);
    out->seq = be32(d + t + 4);
    out->ack = be32(d + t + 8);
    out->flags = d[t + 13];
    out->payload = end > t + doff ? p.data.mid(t + doff, end - t - doff) : QByteArray();
    return true;
}

QByteArray makeTcpFrame(quint32 srcIp, quint16 srcPort, quint32 dstIp, quint16 dstPort, quint32 seq, quint32 ack,
                        quint8 flags, const QByteArray &payload) {
    QByteArray f(14 + 20 + 20, '\0');
    uchar *d = reinterpret_cast<uchar *>(f.data());
    const uchar dstMac[6] = {0x02, 0, 0, 0, 0, 0x02}, srcMac[6] = {0x02, 0, 0, 0, 0, 0x01};   // locally administered
    std::memcpy(d, dstMac, 6);
    std::memcpy(d + 6, srcMac, 6);
    d[12] = 0x08, d[13] = 0x00;
    uchar *ip = d + 14;
    const int total = 40 + int(payload.size());
    ip[0] = 0x45;
    ip[2] = uchar(total >> 8), ip[3] = uchar(total);
    ip[6] = 0x40;   // don't fragment
    ip[8] = 128;
    ip[9] = 6;
    qToBigEndian(srcIp, ip + 12);
    qToBigEndian(dstIp, ip + 16);
    auto sum16 = [](const uchar *p, int len, quint32 s) {
        for (int k = 0; k + 1 < len; k += 2) s += quint32(p[k] << 8 | p[k + 1]);
        if (len & 1) s += quint32(p[len - 1] << 8);
        return s;
    };
    auto fold = [](quint32 s) {
        while (s >> 16) s = (s & 0xffff) + (s >> 16);
        return quint16(~s);
    };
    const quint16 ipSum = fold(sum16(ip, 20, 0));
    ip[10] = uchar(ipSum >> 8), ip[11] = uchar(ipSum);
    uchar *t = ip + 20;
    qToBigEndian(srcPort, t);
    qToBigEndian(dstPort, t + 2);
    qToBigEndian(seq, t + 4);
    qToBigEndian(ack, t + 8);
    t[12] = 0x50;
    t[13] = flags;
    t[14] = 0xfa, t[15] = 0xf0;   // window
    f += payload;
    d = reinterpret_cast<uchar *>(f.data());
    t = d + 34;
    // TCP checksum over the pseudo-header, the header and the payload
    quint32 s = sum16(d + 26, 8, 0);   // the two addresses
    s += 6 + quint32(20 + payload.size());
    s = sum16(t, 20 + int(payload.size()), s);
    const quint16 tcpSum = fold(s);
    t[16] = uchar(tcpSum >> 8), t[17] = uchar(tcpSum);
    return f;
}

// ---------------------------------------------------------------------------------------------------------------------
// reading

bool PcapReader::open(const QString &path, QString *error) {
    useMem_ = false;
    file_.close();
    file_.setFileName(path);
    if (!file_.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot open %1").arg(path);
        return false;
    }
    return start(error);
}

bool PcapReader::openData(const QByteArray &bytes, QString *error) {
    file_.close();
    mem_ = bytes;
    memPos_ = 0;
    useMem_ = true;
    return start(error);
}

qint64 PcapReader::position() const { return useMem_ ? memPos_ : file_.pos(); }
qint64 PcapReader::size() const { return useMem_ ? mem_.size() : file_.size(); }

bool PcapReader::readBytes(char *dst, qint64 n) {
    if (useMem_) {
        if (n < 0 || n > mem_.size() - memPos_) return false;
        std::memcpy(dst, mem_.constData() + memPos_, size_t(n));
        memPos_ += n;
        return true;
    }
    return file_.read(dst, n) == n;
}

bool PcapReader::start(QString *error) {
    ifaces_.clear();
    error_.clear();
    uchar h[24];
    if (!readBytes(reinterpret_cast<char *>(h), 4)) {
        if (error) *error = QStringLiteral("the file is empty");
        return false;
    }
    const quint32 m = qFromLittleEndian<quint32>(h);
    if (m == kShb) {
        ng_ = true;
        // rewind: next() reads the section header block like any other
        if (useMem_) memPos_ = 0;
        else file_.seek(0);
        return true;
    }
    ng_ = false;
    if (m == 0xa1b2c3d4 || m == 0xa1b23c4d) swap_ = false;
    else if (m == 0xd4c3b2a1 || m == 0x4d3cb2a1) swap_ = true;
    else {
        if (error) *error = QStringLiteral("not a packet capture (pcap or pcapng)");
        return false;
    }
    nano_ = m == 0xa1b23c4d || m == 0x4d3cb2a1;
    if (!readBytes(reinterpret_cast<char *>(h + 4), 20)) {
        if (error) *error = QStringLiteral("the capture header is cut short");
        return false;
    }
    const quint32 net = swap_ ? qFromBigEndian<quint32>(h + 20) : qFromLittleEndian<quint32>(h + 20);
    classicLink_ = int(net & 0x0fffffff);
    return true;
}

bool PcapReader::next(CapturedPacket *out) {
    if (!ng_) {
        uchar h[16];
        if (!readBytes(reinterpret_cast<char *>(h), 16)) return false;
        auto u32 = [&](int o) { return swap_ ? qFromBigEndian<quint32>(h + o) : qFromLittleEndian<quint32>(h + o); };
        const quint32 incl = u32(8);
        if (incl > kMaxBlock || incl > u32(12) || u32(12) > INT_MAX) {
            error_ = QStringLiteral("damaged packet record");
            return false;
        }
        out->data.resize(int(incl));
        if (!readBytes(out->data.data(), incl)) {
            error_ = QStringLiteral("the last packet is cut short");
            return false;
        }
        out->time = u32(0) + u32(4) * (nano_ ? 1e-9 : 1e-6);
        out->origLen = int(u32(12));
        out->linkType = classicLink_;
        return true;
    }
    for (;;) {
        uchar h[8];
        if (!readBytes(reinterpret_cast<char *>(h), 8)) return false;
        quint32 type = swap_ ? qFromBigEndian<quint32>(h) : qFromLittleEndian<quint32>(h);
        if (qFromLittleEndian<quint32>(h) == kShb) type = kShb;
        // a section header sets the byte order from its own magic
        if (type == kShb) {
            uchar bom[4];
            if (!readBytes(reinterpret_cast<char *>(bom), 4)) return false;
            const quint32 b = qFromLittleEndian<quint32>(bom);
            if (b == 0x1A2B3C4D) swap_ = false;
            else if (b == 0x4D3C2B1A) swap_ = true;
            else {
                error_ = QStringLiteral("damaged section header");
                return false;
            }
            const quint32 len = swap_ ? qFromBigEndian<quint32>(h + 4) : qFromLittleEndian<quint32>(h + 4);
            if (len < 28 || len > kMaxBlock || len % 4) {
                error_ = QStringLiteral("damaged section header");
                return false;
            }
            QByteArray rest(int(len - 12), '\0');
            if (!readBytes(rest.data(), rest.size())) return false;
            const char *footer = rest.constData() + rest.size() - 4;
            if ((swap_ ? qFromBigEndian<quint32>(footer) : qFromLittleEndian<quint32>(footer)) != len) {
                error_ = QStringLiteral("damaged section header");
                return false;
            }
            ifaces_.clear();
            continue;
        }
        const quint32 len = swap_ ? qFromBigEndian<quint32>(h + 4) : qFromLittleEndian<quint32>(h + 4);
        if (len < 12 || len > kMaxBlock || len % 4) {
            error_ = QStringLiteral("damaged block");
            return false;
        }
        QByteArray body(int(len - 8), '\0');
        if (!readBytes(body.data(), body.size())) {
            error_ = QStringLiteral("the last block is cut short");
            return false;
        }
        const uchar *b = reinterpret_cast<const uchar *>(body.constData());
        const int bl = int(body.size()) - 4;   // without the trailing length
        auto u16 = [&](int o) { return swap_ ? qFromBigEndian<quint16>(b + o) : qFromLittleEndian<quint16>(b + o); };
        auto u32 = [&](int o) { return swap_ ? qFromBigEndian<quint32>(b + o) : qFromLittleEndian<quint32>(b + o); };
        if (u32(bl) != len) {
            error_ = QStringLiteral("damaged block length");
            return false;
        }
        if (type == kIdb) {
            if (ifaces_.size() >= 4096) {
                error_ = QStringLiteral("too many capture interfaces");
                return false;
            }
            if (bl < 8) continue;
            Iface f{int(u16(0)), 1e-6};
            for (int o = 8; o + 4 <= bl;) {   // options: if_tsresol (9)
                const int code = u16(o), olen = u16(o + 2);
                if (code == 0) break;
                if (code == 9 && olen >= 1 && o + 4 < bl) {
                    const uchar r = b[o + 4];
                    f.tsUnit = (r & 0x80) ? std::pow(2.0, -double(r & 0x7f)) : std::pow(10.0, -double(r));
                }
                o += 4 + ((olen + 3) & ~3);
            }
            ifaces_ << f;
        } else if (type == kEpb || type == kPb) {
            if (bl < 20) continue;
            const quint32 iface = type == kEpb ? u32(0) : u16(0);
            const quint64 ts = quint64(u32(4)) << 32 | u32(8);
            const quint32 cap = u32(12);
            if (iface >= quint32(ifaces_.size()) || cap > u32(16) || u32(16) > INT_MAX || cap > quint32(bl - 20)) continue;
            out->linkType = ifaces_[iface].link;
            out->time = double(ts) * ifaces_[iface].tsUnit;
            out->origLen = int(u32(16));
            out->data = body.mid(20, int(cap));
            return true;
        } else if (type == kSpb) {
            if (bl < 4 || ifaces_.isEmpty()) continue;
            const quint32 orig = u32(0);
            if (orig > INT_MAX) continue;
            const int cap = int(std::min<qint64>(orig, bl - 4));
            out->linkType = ifaces_[0].link;
            out->time = 0;
            out->origLen = int(orig);
            out->data = body.mid(4, cap);
            return true;
        }
        // other blocks (name resolution, statistics, custom): skipped
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// writing

bool PcapngWriter::put(const QByteArray &b) {
    size_ += b.size();
    if (toMem_) {
        mem_ += b;
        return true;
    }
    return file_.write(b) == b.size();
}

static QByteArray headerBlocks(int linkType) {
    QByteArray shb;
    putLe32(shb, 0x1A2B3C4D);
    putLe16(shb, 1);
    putLe16(shb, 0);
    putLe32(shb, 0xffffffff);   // section length unknown
    putLe32(shb, 0xffffffff);
    // shb_userappl (4)
    const QByteArray app = QByteArrayLiteral("LibreCycler");
    putLe16(shb, 4);
    putLe16(shb, quint16(app.size()));
    shb += app;
    pad4(shb);
    putLe32(shb, 0);   // end of options
    QByteArray idb;
    putLe16(idb, quint16(linkType));
    putLe16(idb, 0);
    putLe32(idb, 262144);
    // if_tsresol = 6 (microseconds, the default; written for clarity)
    putLe16(idb, 9);
    putLe16(idb, 1);
    idb.append(char(6));
    pad4(idb);
    putLe32(idb, 0);
    return block(kShb, shb) + block(kIdb, idb);
}

bool PcapngWriter::open(const QString &path, int linkType, QString *error, bool newOnly) {
    close();
    toMem_ = false;
    file_.setFileName(path);
    if (!file_.open(QIODevice::WriteOnly | (newOnly ? QIODevice::NewOnly : QIODevice::Truncate))) {
        if (error) *error = QStringLiteral("cannot write %1").arg(path);
        return false;
    }
    size_ = 0;
    open_ = true;
    return put(headerBlocks(linkType));
}

void PcapngWriter::openMemory(int linkType) {
    close();
    toMem_ = true;
    mem_.clear();
    size_ = 0;
    open_ = true;
    put(headerBlocks(linkType));
}

bool PcapngWriter::write(const CapturedPacket &p) {
    if (!open_) return false;
    QByteArray epb;
    const quint64 ts = quint64(std::llround(p.time * 1e6));
    putLe32(epb, 0);
    putLe32(epb, quint32(ts >> 32));
    putLe32(epb, quint32(ts & 0xffffffff));
    putLe32(epb, quint32(p.data.size()));
    putLe32(epb, quint32(p.origLen > 0 ? p.origLen : p.data.size()));
    epb += p.data;
    pad4(epb);
    const bool ok = put(block(kEpb, epb));
    if (!toMem_) file_.flush();   // a crash or power cut keeps what was heard
    return ok;
}

void PcapngWriter::close() {
    if (open_ && !toMem_) {
        file_.flush();
        file_.close();
    }
    open_ = false;
}

// ---------------------------------------------------------------------------------------------------------------------
// the ring of recording files

CaptureRing::CaptureRing(const QString &dir, qint64 maxBytes, int keep) : dir_(dir), maxBytes_(maxBytes), keep_(std::max(1, keep)) {}

bool CaptureRing::rotate(int linkType, QString *error) {
    w_.close();
    QDir d(dir_);
    if (!localBtsPath(dir_) || !d.mkpath(QStringLiteral(".")) || !localBtsPath(dir_)) {
        if (error) *error = QStringLiteral("cannot create %1").arg(dir_);
        return false;
    }
    // names sort by time: the date and time, then a number counting the files of this recording
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString name;
    do name = QStringLiteral("bts-%1-%2.pcapng").arg(stamp).arg(++count_, 3, 10, QLatin1Char('0'));
    while (d.exists(name));
    current_ = d.filePath(name);
    link_ = linkType;
    if (!w_.open(current_, linkType, error, true)) return false;
    // keep the newest files only (names sort by time)
    QStringList files = d.entryList({QStringLiteral("bts-*.pcapng")}, QDir::Files, QDir::Name);
    files.removeAll(name);
    while (files.size() >= keep_) d.remove(files.takeFirst());
    return true;
}

bool CaptureRing::write(const CapturedPacket &p, QString *error) {
    if (!w_.isOpen() || p.linkType != link_ || w_.size() >= maxBytes_)
        if (!rotate(p.linkType, error)) return false;
    if (!w_.write(p)) {
        if (error) *error = QStringLiteral("cannot write %1").arg(current_);
        return false;
    }
    return true;
}

void CaptureRing::close() { w_.close(); }

}  // namespace echem
