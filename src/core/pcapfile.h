#pragma once
// Packet captures written by hand: reading pcap and pcapng files (for replay and tests), writing pcapng (the
// recording kept while listening, and the simulated cycler's capture), and the Ethernet / IPv4 / TCP headers.
// No capture library: the live capture in pcaplive.* only delivers packets, which come here to be parsed.
#include <QByteArray>
#include <QFile>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <memory>

namespace echem {

// link-layer types (the pcap DLT_/LINKTYPE_ numbers)
enum LinkType { LinkNull = 0, LinkEthernet = 1, LinkRaw = 101, LinkLinuxSll = 113, LinkIpv4 = 228, LinkLinuxSll2 = 276 };

struct CapturedPacket {
    double time = 0;     // s since 1970 (UTC)
    int linkType = LinkEthernet;
    QByteArray data;     // the frame as captured (may be cut short at the snapshot length)
    int origLen = 0;     // length on the wire
};

// one TCP segment from a captured packet
struct TcpSegment {
    double time = 0;
    quint32 srcIp = 0, dstIp = 0;   // host order (192.168.1.37 = 0xC0A80125)
    quint16 srcPort = 0, dstPort = 0;
    quint32 seq = 0, ack = 0;
    quint8 flags = 0;               // FIN 0x01, SYN 0x02, RST 0x04, PSH 0x08, ACK 0x10
    QByteArray payload;
};
enum TcpFlag { TcpFin = 0x01, TcpSyn = 0x02, TcpRst = 0x04, TcpPsh = 0x08, TcpAck = 0x10 };

// IPv4 + TCP from a captured frame of the given link type; false if it is something else (or cut short)
bool parseTcp(const CapturedPacket &p, TcpSegment *out);
QString ipText(quint32 ip);

// reads pcap (microsecond or nanosecond, either byte order) and pcapng (SHB, IDB, EPB, SPB; several interfaces and
// sections) files one packet at a time
class PcapReader {
public:
    bool open(const QString &path, QString *error);
    bool openData(const QByteArray &bytes, QString *error);   // a capture held in memory
    bool next(CapturedPacket *out);   // false at the end (or on a damaged block: see error())
    QString error() const { return error_; }
    qint64 position() const;          // bytes read so far
    qint64 size() const;

private:
    bool start(QString *error);
    bool readBytes(char *dst, qint64 n);
    QFile file_;
    QByteArray mem_;
    qint64 memPos_ = 0;
    bool useMem_ = false;
    bool ng_ = false, swap_ = false, nano_ = false;
    int classicLink_ = LinkEthernet;
    struct Iface { int link; double tsUnit; };
    QVector<Iface> ifaces_;
    QString error_;
};

// writes a pcapng file: one section, one interface; packets as given
class PcapngWriter {
public:
    bool open(const QString &path, int linkType, QString *error, bool newOnly = false);
    void openMemory(int linkType);                 // into a byte array (see bytes())
    bool write(const CapturedPacket &p);
    void close();
    bool isOpen() const { return open_; }
    qint64 size() const { return size_; }
    QByteArray bytes() const { return mem_; }

private:
    bool put(const QByteArray &b);
    QFile file_;
    QByteArray mem_;
    bool toMem_ = false, open_ = false;
    qint64 size_ = 0;
};

// the recording kept while listening: pcapng files of at most maxBytes each in one folder, the oldest removed when
// there are more than keep of them (only files this program named: "bts-*.pcapng")
class CaptureRing {
public:
    CaptureRing(const QString &dir, qint64 maxBytes = 100LL * 1024 * 1024, int keep = 50);
    bool write(const CapturedPacket &p, QString *error);   // opens the first file on the first packet
    void close();
    QString currentFile() const { return current_; }
    QString dir() const { return dir_; }

private:
    bool rotate(int linkType, QString *error);
    QString dir_, current_;
    qint64 maxBytes_;
    int keep_;
    int link_ = -1;
    int count_ = 0;
    PcapngWriter w_;
};

// builds an Ethernet + IPv4 + TCP frame (for the simulated cycler's capture and for tests)
QByteArray makeTcpFrame(quint32 srcIp, quint16 srcPort, quint32 dstIp, quint16 dstPort, quint32 seq, quint32 ack,
                        quint8 flags, const QByteArray &payload);

}  // namespace echem
