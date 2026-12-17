// Windows headers first (winsock2 before windows.h)
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#endif

#include "pcaplive.h"

#include <QElapsedTimer>
#include <QHash>
#include <algorithm>
#include <chrono>
#include <climits>
#include <mutex>
#include <thread>
#include <string>
#include <type_traits>

#ifndef _WIN32
#include <dlfcn.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#endif

namespace echem {

namespace {

// the parts of libpcap's public structures that are read here (layouts fixed by its API)
struct PcapAddr {
    PcapAddr *next;
    sockaddr *addr, *netmask, *broadaddr, *dstaddr;
};
struct PcapIf {
    PcapIf *next;
    char *name;
    char *description;
    PcapAddr *addresses;
    unsigned int flags;
};
struct PcapPkthdr {
    timeval ts;
    unsigned int caplen;
    unsigned int len;
};
struct BpfProgram {
    unsigned int bf_len;
    void *bf_insns;
};
struct PcapStat {
    unsigned int recv, drop, ifdrop, more[5];   // room for platform extensions
};
constexpr unsigned kIfLoopback = 0x1;
constexpr int kErrbuf = 256;

struct Lib {
    bool ok = false;
    QString why, version;
    int (*findalldevs)(PcapIf **, char *) = nullptr;
    void (*freealldevs)(PcapIf *) = nullptr;
    void *(*openLive)(const char *, int, int, int, char *) = nullptr;
    int (*compile)(void *, BpfProgram *, const char *, int, unsigned int) = nullptr;
    int (*setfilter)(void *, BpfProgram *) = nullptr;
    void (*freecode)(BpfProgram *) = nullptr;
    int (*nextEx)(void *, PcapPkthdr **, const unsigned char **) = nullptr;
    int (*datalink)(void *) = nullptr;
    void (*closeH)(void *) = nullptr;
    char *(*geterr)(void *) = nullptr;
    int (*stats)(void *, PcapStat *) = nullptr;
    const char *(*libVersion)() = nullptr;
    int (*setnonblock)(void *, int, char *) = nullptr;
    // pcap_create .. pcap_activate (libpcap 1.0+, Npcap): opens with immediate delivery (optional)
    void *(*create)(const char *, char *) = nullptr;
    int (*setSnaplen)(void *, int) = nullptr;
    int (*setPromisc)(void *, int) = nullptr;
    int (*setTimeout)(void *, int) = nullptr;
    int (*setImmediate)(void *, int) = nullptr;
    int (*setBufferSize)(void *, int) = nullptr;
    int (*activate)(void *) = nullptr;
    const char *(*statustostr)(int) = nullptr;
};

Lib &lib() {
    static Lib l;
    static std::once_flag once;
    std::call_once(once, [] {
        void *h = nullptr;
#ifdef _WIN32
        wchar_t sys[MAX_PATH];
        const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            const std::wstring dir(sys, n);
            for (const wchar_t *suffix : {L"\\Npcap\\wpcap.dll", L"\\wpcap.dll"}) {
                const auto path = dir + suffix;
                h = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (h) break;
            }
        }
        auto sym = [&](const char *s) { return reinterpret_cast<void *>(GetProcAddress(HMODULE(h), s)); };
        if (!h) l.why = QStringLiteral("Npcap is not installed (npcap.com; Wireshark installs it too).");
#else
#ifdef __APPLE__
        const char *names[] = {"libpcap.A.dylib", "/usr/lib/libpcap.A.dylib", "libpcap.dylib"};
#else
        const char *names[] = {"libpcap.so.1", "libpcap.so.0.8", "libpcap.so"};
#endif
        for (const char *nm : names)
            if ((h = dlopen(nm, RTLD_NOW | RTLD_LOCAL))) break;
        auto sym = [&](const char *s) { return dlsym(h, s); };
        if (!h) l.why = QStringLiteral("libpcap is not installed (package libpcap0.8 or libpcap).");
#endif
        if (!h) return;
        bool all = true;
        auto get = [&](auto &fn, const char *s) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(sym(s));
            all &= fn != nullptr;
        };
        get(l.findalldevs, "pcap_findalldevs");
        get(l.freealldevs, "pcap_freealldevs");
        get(l.openLive, "pcap_open_live");
        get(l.compile, "pcap_compile");
        get(l.setfilter, "pcap_setfilter");
        get(l.freecode, "pcap_freecode");
        get(l.nextEx, "pcap_next_ex");
        get(l.datalink, "pcap_datalink");
        get(l.closeH, "pcap_close");
        get(l.geterr, "pcap_geterr");
        get(l.stats, "pcap_stats");
        get(l.libVersion, "pcap_lib_version");
        get(l.setnonblock, "pcap_setnonblock");
        // optional
        auto opt = [&](auto &fn, const char *s) { fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(sym(s)); };
        opt(l.create, "pcap_create");
        opt(l.setSnaplen, "pcap_set_snaplen");
        opt(l.setPromisc, "pcap_set_promisc");
        opt(l.setTimeout, "pcap_set_timeout");
        opt(l.setImmediate, "pcap_set_immediate_mode");
        opt(l.setBufferSize, "pcap_set_buffer_size");
        opt(l.activate, "pcap_activate");
        opt(l.statustostr, "pcap_statustostr");
        if (!all) {
            l.why = QStringLiteral("the packet capture library is too old (functions missing).");
            return;
        }
        l.version = QString::fromLocal8Bit(l.libVersion());
        l.ok = true;
    });
    return l;
}

#ifdef _WIN32
// adapter GUID -> the name Windows shows ("Ethernet", "Wi-Fi")
QHash<QString, QString> friendlyNames() {
    QHash<QString, QString> out;
    ULONG size = 32 * 1024;
    for (int attempt = 0; attempt < 3; ++attempt) {
        QByteArray buf(int(size), '\0');
        auto *a = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data());
        const ULONG r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                             nullptr, a, &size);
        if (r == ERROR_BUFFER_OVERFLOW) continue;
        if (r != NO_ERROR) break;
        for (; a; a = a->Next)
            out.insert(QString::fromLocal8Bit(a->AdapterName).toUpper(), QString::fromWCharArray(a->FriendlyName));
        break;
    }
    return out;
}
#endif

bool localAdapter(const QString &name) {
#ifdef _WIN32
    return name.startsWith(QStringLiteral("\\Device\\NPF_"), Qt::CaseInsensitive) &&
           friendlyNames().contains(name.mid(12).toUpper());
#else
    const QByteArray dev = name.toLocal8Bit();
    return !dev.contains('\0') && if_nametoindex(dev.constData()) != 0;
#endif
}

}  // namespace

bool LiveCapture::available(QString *why) {
    Lib &l = lib();
    if (!l.ok && why) *why = l.why;
    return l.ok;
}

QString LiveCapture::libraryVersion() { return lib().version; }

QVector<CaptureInterface> LiveCapture::interfaces(QString *error) {
    QVector<CaptureInterface> out;
    Lib &l = lib();
    if (!l.ok) {
        if (error) *error = l.why;
        return out;
    }
    char err[kErrbuf] = {0};
    PcapIf *all = nullptr;
    if (l.findalldevs(&all, err) != 0) {
        if (error) *error = QString::fromLocal8Bit(err);
        return out;
    }
#ifdef _WIN32
    const QHash<QString, QString> friendly = friendlyNames();
#endif
    for (PcapIf *d = all; d; d = d->next) {
        CaptureInterface c;
        c.name = QString::fromLocal8Bit(d->name);
        if (!localAdapter(c.name)) continue;
        c.loopback = (d->flags & kIfLoopback) != 0;
        for (PcapAddr *a = d->addresses; a; a = a->next) {
            if (!a->addr || a->addr->sa_family != AF_INET) continue;
            const unsigned char *b = reinterpret_cast<const unsigned char *>(&reinterpret_cast<const sockaddr_in *>(a->addr)->sin_addr);
            c.addresses << QStringLiteral("%1.%2.%3.%4").arg(b[0]).arg(b[1]).arg(b[2]).arg(b[3]);
        }
        QString nice;
#ifdef _WIN32
        const int brace = int(c.name.indexOf(QLatin1Char('{')));
        if (brace >= 0) nice = friendly.value(c.name.mid(brace).toUpper());
#endif
        if (nice.isEmpty() && d->description && *d->description) nice = QString::fromLocal8Bit(d->description);
        if (nice.isEmpty()) nice = c.name;
        c.label = c.addresses.isEmpty() ? nice : QStringLiteral("%1 — %2").arg(nice, c.addresses.join(QStringLiteral(", ")));
        out << c;
    }
    l.freealldevs(all);
    // interfaces with an address first, loopback last
    std::stable_sort(out.begin(), out.end(), [](const CaptureInterface &a, const CaptureInterface &b) {
        const int ra = a.loopback ? 2 : a.addresses.isEmpty() ? 1 : 0, rb = b.loopback ? 2 : b.addresses.isEmpty() ? 1 : 0;
        return ra < rb;
    });
    return out;
}

bool LiveCapture::open(const QString &name, quint16 port, QString *error, bool probing) {
    close();
    Lib &l = lib();
    if (!l.ok) {
        error_ = l.why;
        if (error) *error = error_;
        return false;
    }
    if (!localAdapter(name)) {
        error_ = QStringLiteral("Select a local network adapter.");
        if (error) *error = error_;
        return false;
    }
    char err[kErrbuf] = {0};
    // snapshot 65535, not promiscuous, 200 ms read timeout; each packet delivered at once where the library can
    // (otherwise the cycler's few packets a second may wait in a half-full buffer)
    void *h = nullptr;
    const QByteArray dev = name.toLocal8Bit();
    if (l.create && l.setSnaplen && l.setPromisc && l.setTimeout && l.setImmediate && l.activate) {
        h = l.create(dev.constData(), err);
        if (h) {
            if (l.setSnaplen(h, 65535) != 0 || l.setPromisc(h, 0) != 0 ||
                l.setTimeout(h, 200) != 0 || l.setImmediate(h, 1) != 0) {
                error_ = QStringLiteral("Cannot configure passive capture.");
                l.closeH(h);
                if (error) *error = error_;
                return false;
            }
            // room for bursts (the unit sends its backlog quickly after BTS was away): 32 MB
            if (l.setBufferSize) l.setBufferSize(h, probing ? 256 * 1024 : 32 * 1024 * 1024);   // probing: small, many at once
            const int r = l.activate(h);
            if (r < 0) {
                const QString e = QString::fromLocal8Bit(l.geterr(h));
                error_ = !e.isEmpty() ? e : l.statustostr ? QString::fromLocal8Bit(l.statustostr(r)) : QStringLiteral("cannot open %1").arg(name);
                l.closeH(h);
                if (error) *error = error_;
                return false;
            }
        }
    } else {
        h = l.openLive(dev.constData(), 65535, 0, 200, err);
    }
    if (!h) {
        error_ = QString::fromLocal8Bit(err);
        if (error) *error = error_;
        return false;
    }
    if (l.setnonblock(h, 1, err) != 0) {
        error_ = QString::fromLocal8Bit(err);
        l.closeH(h);
        if (error) *error = error_;
        return false;
    }
    BpfProgram prog{0, nullptr};
    const QByteArray plain = QStringLiteral("tcp port %1").arg(port).toLatin1();
    const QByteArray vlan = plain + " or (vlan and " + plain + ")";   // also tagged frames (parseTcp skips the tags)
    int compiled = -1;
    if (l.datalink(h) == LinkEthernet) compiled = l.compile(h, &prog, vlan.constData(), 1, 0xffffffff);
    if (compiled != 0) compiled = l.compile(h, &prog, plain.constData(), 1, 0xffffffff);
    if (compiled != 0 || l.setfilter(h, &prog) != 0) {
        error_ = QString::fromLocal8Bit(l.geterr(h));
        if (prog.bf_insns) l.freecode(&prog);
        l.closeH(h);
        if (error) *error = error_;
        return false;
    }
    l.freecode(&prog);
    handle_ = h;
    link_ = l.datalink(h);
    return true;
}

int LiveCapture::next(CapturedPacket *out, int waitMs) {
    if (!handle_) return -1;
    Lib &l = lib();
    QElapsedTimer t;
    t.start();
    int r = 0;
    for (;;) {
        PcapPkthdr *hdr = nullptr;
        const unsigned char *data = nullptr;
        r = l.nextEx(handle_, &hdr, &data);
        if (r == 1 && hdr && data && hdr->caplen <= 65535 && hdr->len <= unsigned(INT_MAX)) {
            out->time = double(hdr->ts.tv_sec) + double(hdr->ts.tv_usec) * 1e-6;
            out->linkType = link_;
            out->data = QByteArray(reinterpret_cast<const char *>(data), int(hdr->caplen));
            out->origLen = int(hdr->len);
            return 1;
        }
        if (r != 0) break;
        if (t.elapsed() >= waitMs) return 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    error_ = r == -2 ? QStringLiteral("the capture ended") : QString::fromLocal8Bit(l.geterr(handle_));
    return -1;
}

void LiveCapture::close() {
    if (handle_) lib().closeH(handle_);
    handle_ = nullptr;
}

qint64 LiveCapture::dropped() const {
    if (!handle_) return 0;
    PcapStat s{};
    if (lib().stats(handle_, &s) != 0) return 0;
    return qint64(s.drop) + qint64(s.ifdrop);
}

QString LiveCapture::probe(const QVector<CaptureInterface> &ifs, quint16 port, int ms, const std::atomic_bool &stop,
                           int *opened) {
    QVector<LiveCapture *> caps;
    QStringList names;
    for (const CaptureInterface &c : ifs) {
        if (stop) break;
        if (c.loopback || caps.size() >= 16) continue;
        auto *lc = new LiveCapture;
        if (lc->open(c.name, port, nullptr, true)) {
            caps << lc;
            names << c.name;
        } else {
            delete lc;
        }
    }
    if (opened) *opened = int(caps.size());
    QString found;
    QElapsedTimer t;
    t.start();
    while (found.isEmpty() && !caps.isEmpty() && t.elapsed() < ms && !stop) {
        for (int k = 0; k < caps.size() && found.isEmpty() && !stop; ++k) {
            CapturedPacket p;
            if (caps[k]->next(&p, 0) == 1) found = names[k];
        }
        if (found.isEmpty() && !stop) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    qDeleteAll(caps);
    return found;
}

QString captureHelp() {
#ifdef _WIN32
    return QStringLiteral("Listening needs Npcap (npcap.com; Wireshark installs it). With Npcap's option \"Restrict "
                          "driver access to Administrators\", run LibreCycler as administrator.");
#elif defined(__APPLE__)
    return QStringLiteral("Listening needs read access to /dev/bpf*: run with sudo, or install Wireshark's "
                          "ChmodBPF helper.");
#else
    return QStringLiteral("Listening needs the capture permission: sudo setcap cap_net_raw,cap_net_admin=eip "
                          "/usr/bin/LibreCycler (once, after each update), and libpcap (package libpcap0.8).");
#endif
}

}  // namespace echem
