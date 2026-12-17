#pragma once
// Live packet capture, receive only: libpcap (Linux, macOS) or Npcap (Windows) loaded at run time, so the program
// needs neither at build time and starts without them. Only the functions that list interfaces, open one for
// capture, set a filter and read packets are looked up; nothing that sends (pcap_sendpacket, pcap_inject) is.
// Interfaces are opened without promiscuous mode (on the BTS PC the traffic is its own; some network drivers reset
// the link when the mode changes, which would drop the cycler's connection).
#include "core/pcapfile.h"

#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>

namespace echem {

struct CaptureInterface {
    QString name;            // as the capture library names it (e.g. \Device\NPF_{GUID}, eth0)
    QString label;           // for people: "Ethernet — 192.168.1.250"
    QStringList addresses;   // IPv4
    bool loopback = false;
};

class LiveCapture {
public:
    LiveCapture() = default;
    ~LiveCapture() { close(); }
    LiveCapture(const LiveCapture &) = delete;
    LiveCapture &operator=(const LiveCapture &) = delete;

    static bool available(QString *why);   // the library is installed and loads
    static QString libraryVersion();
    static QVector<CaptureInterface> interfaces(QString *error);
    // the interface (name) on which traffic on the port is seen within ms milliseconds; empty if none. *opened: how
    // many interfaces could be opened for capture (0: no permission, or none)
    static QString probe(const QVector<CaptureInterface> &ifs, quint16 port, int ms, const std::atomic_bool &stop,
                         int *opened = nullptr);

    bool open(const QString &name, quint16 port, QString *error, bool probing = false);   // filter: tcp port <port>
    int next(CapturedPacket *out, int waitMs = 200);   // 1 a packet, 0 none within the timeout (0.2 s), -1 an error (see error())
    void close();
    bool isOpen() const { return handle_ != nullptr; }
    QString error() const { return error_; }
    qint64 dropped() const;          // packets the capture library dropped (it could not keep up)

private:
    void *handle_ = nullptr;
    int link_ = LinkEthernet;
    QString error_;
};

// what to tell the user when opening a capture fails (permission on Linux, Npcap on Windows)
QString captureHelp();

}  // namespace echem
