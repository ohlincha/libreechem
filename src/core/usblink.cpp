#include "usblink.h"
#include <algorithm>

#include <QDir>
#include <QFile>

#ifdef Q_OS_LINUX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#include <setupapi.h>
#include <cstdio>
#include <cstring>
#include <string>
#endif

namespace echem {

namespace {
struct Found {
    QString node, where;
    bool winusb = false;   // Windows: the device runs under Windows' WinUSB driver, not the instrument's own
    QString instance;      // Windows: the device's instance ID (one device can show under several interfaces)
    QStringList paths;     // Windows: every interface path of this device (tried in turn when opening)
};

QString readSys(const QString &dir, const char *name) {
    QFile f(dir + QLatin1Char('/') + QLatin1String(name));
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString();
}

#ifdef Q_OS_WIN
// Windows: the instrument's own kernel driver (the one its maker installs) holds the device; we talk to that driver
// with the standard requests it documents for every program (open, bind a pipe, read, write). No vendor code runs.
// the interfaces its driver's .inf names (potentiostat, instrument family, Gamry general): the device is looked for
// under each, and matched by its hardware ID
const GUID kDriverInterfaces[] = {
    {0x018212bd, 0x1b38, 0x4937, {0xa8, 0x29, 0x66, 0x4d, 0xd6, 0x7d, 0x50, 0x73}},
    {0xcd5027de, 0x8d86, 0x4efd, {0xb8, 0xa6, 0xf9, 0xb2, 0xd0, 0xb4, 0xf5, 0xa5}},
    {0x1b4f47f0, 0x9871, 0x42bf, {0xb8, 0xe6, 0xf5, 0x72, 0x84, 0x89, 0xe7, 0x18}},
};
QList<Found> scanOne(const GUID &kDriverInterface, uint16_t vid, uint16_t pid) {
    QList<Found> out;
    HDEVINFO set = SetupDiGetClassDevsA(&kDriverInterface, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return out;
    const QString want = QStringLiteral("vid_%1&pid_%2").arg(vid, 4, 16, QLatin1Char('0')).arg(pid, 4, 16, QLatin1Char('0'));
    SP_DEVICE_INTERFACE_DATA itf{};
    itf.cbSize = sizeof itf;
    for (DWORD k = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &kDriverInterface, k, &itf); ++k) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &itf, nullptr, 0, &need, nullptr);
        if (!need) continue;
        QByteArray buf(int(need), '\0');
        auto *d = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_A *>(buf.data());
        d->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        SP_DEVINFO_DATA dev{};
        dev.cbSize = sizeof dev;
        if (!SetupDiGetDeviceInterfaceDetailA(set, &itf, d, need, nullptr, &dev)) continue;
        const QString path = QString::fromLatin1(d->DevicePath);
        // the device's hardware IDs ("USB\VID_0BD8&PID_0030..."): the same whether the instrument is on a USB port of
        // this PC or reached through a USB-over-network bus (e.g. VirtualHere), whose interface paths name their own bus
        QString ids;
        {
            char hw[2048] = {0};
            DWORD type = 0, got = 0;
            if (SetupDiGetDeviceRegistryPropertyA(set, &dev, SPDRP_HARDWAREID, &type, reinterpret_cast<PBYTE>(hw), sizeof hw - 2, &got))
                for (DWORD i = 0; i < got; ++i) ids += hw[i] ? QChar::fromLatin1(hw[i]) : QChar(' ');
        }
        if (path.toLower().contains(want) || ids.toLower().contains(want)) {
            Found f{path, QStringLiteral("USB device %1").arg(out.size() + 1)};
            char inst[512] = {0};
            if (SetupDiGetDeviceInstanceIdA(set, &dev, inst, sizeof inst - 1, nullptr)) f.instance = QString::fromLatin1(inst);
            // a usable interface path begins \\?\ or \\.\ (12-21, Gamry driver 7.1.0.0: one came back as "\", which
            // Windows cannot open); then the path built from the instance ID and the interface's GUID, the form Windows
            // gives device interfaces (\\?\usb#vid_0bd8&pid_0030#<serial>#{guid})
            if (path.startsWith(QLatin1String("\\\\?\\")) || path.startsWith(QLatin1String("\\\\.\\"))) f.paths << path;
            if (!f.instance.isEmpty())   // under the interface GUID this device was found by
                for (const GUID &gi : {kDriverInterface}) {
                    char g[64];
                    std::snprintf(g, sizeof g, "{%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}", static_cast<unsigned long>(gi.Data1),
                                  gi.Data2, gi.Data3, gi.Data4[0], gi.Data4[1], gi.Data4[2], gi.Data4[3], gi.Data4[4], gi.Data4[5],
                                  gi.Data4[6], gi.Data4[7]);
                    const QString built = QStringLiteral("\\\\?\\") + QString(f.instance).replace(QLatin1Char('\\'), QLatin1Char('#')).toLower() +
                                          QLatin1Char('#') + QLatin1String(g);
                    if (!f.paths.contains(built, Qt::CaseInsensitive)) f.paths << built;
                }
            if (f.paths.isEmpty()) continue;   // nothing Windows could open
            f.node = f.paths.first();
            out << f;
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}
// for the message when nothing is found: the devices with this ID that Windows lists (a driver without a usable
// interface, or none)
QString present(uint16_t vid, uint16_t pid) {
    const QString want = QStringLiteral("vid_%1&pid_%2").arg(vid, 4, 16, QLatin1Char('0')).arg(pid, 4, 16, QLatin1Char('0'));
    QStringList ids;
    HDEVINFO set = SetupDiGetClassDevsA(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return {};
    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof dev;
    for (DWORD k = 0; SetupDiEnumDeviceInfo(set, k, &dev); ++k) {
        char id[512] = {0};
        if (SetupDiGetDeviceInstanceIdA(set, &dev, id, sizeof id - 1, nullptr) && QString::fromLatin1(id).toLower().contains(want))
            ids << QString::fromLatin1(id);
    }
    SetupDiDestroyDeviceInfoList(set);
    return ids.join(QStringLiteral(", "));
}
// devices with this ID that Windows has set up before but that are not there now (switched off or unplugged): the
// list Gamry's own software shows its instruments from, on or off
QStringList installedButAbsent(uint16_t vid, uint16_t pid) {
    const QString want = QStringLiteral("vid_%1&pid_%2").arg(vid, 4, 16, QLatin1Char('0')).arg(pid, 4, 16, QLatin1Char('0'));
    QStringList now, all;
    for (const DWORD flags : {DWORD(DIGCF_ALLCLASSES | DIGCF_PRESENT), DWORD(DIGCF_ALLCLASSES)}) {
        HDEVINFO set = SetupDiGetClassDevsA(nullptr, "USB", nullptr, flags);   // USB devices only
        if (set == INVALID_HANDLE_VALUE) return {};   // without both lists nothing can be said
        SP_DEVINFO_DATA dev{};
        dev.cbSize = sizeof dev;
        for (DWORD k = 0; SetupDiEnumDeviceInfo(set, k, &dev); ++k) {
            char id[512] = {0};
            if (SetupDiGetDeviceInstanceIdA(set, &dev, id, sizeof id - 1, nullptr) && QString::fromLatin1(id).toLower().contains(want))
                (flags & DIGCF_PRESENT ? now : all) << QString::fromLatin1(id).toUpper();
        }
        SetupDiDestroyDeviceInfoList(set);
    }
    QStringList absent;
    for (const QString &id : all)
        if (!now.contains(id) && !absent.contains(id.section(QLatin1Char('\\'), -1))) absent << id.section(QLatin1Char('\\'), -1);   // the serial part: IFC1010-30173
    return absent;
}
// devices with this ID whose driver is Windows' WinUSB (set up with Zadig or our installer's option): found through the
// interface every USB device has (GUID_DEVINTERFACE_USB_DEVICE)
QList<Found> scanWinUsb(uint16_t vid, uint16_t pid) {
    static const GUID usbDevice = {0xa5dcbf10, 0x6530, 0x11d2, {0x90, 0x1f, 0x00, 0xc0, 0x4f, 0xb9, 0x51, 0xed}};
    QList<Found> out;
    HDEVINFO set = SetupDiGetClassDevsA(&usbDevice, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return out;
    const QString want = QStringLiteral("vid_%1&pid_%2").arg(vid, 4, 16, QLatin1Char('0')).arg(pid, 4, 16, QLatin1Char('0'));
    SP_DEVICE_INTERFACE_DATA itf{};
    itf.cbSize = sizeof itf;
    for (DWORD k = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &usbDevice, k, &itf); ++k) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &itf, nullptr, 0, &need, nullptr);
        if (!need) continue;
        QByteArray buf(int(need), '\0');
        auto *d = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_A *>(buf.data());
        d->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        SP_DEVINFO_DATA dev{};
        dev.cbSize = sizeof dev;
        if (!SetupDiGetDeviceInterfaceDetailA(set, &itf, d, need, nullptr, &dev)) continue;
        const QString path = QString::fromLatin1(d->DevicePath);
        if (!path.toLower().contains(want)) continue;
        char svc[256] = {0};
        DWORD type = 0;
        if (!SetupDiGetDeviceRegistryPropertyA(set, &dev, SPDRP_SERVICE, &type, reinterpret_cast<PBYTE>(svc), sizeof svc - 1, nullptr))
            continue;
        if (QString::fromLatin1(svc).compare(QLatin1String("WinUSB"), Qt::CaseInsensitive) != 0) continue;
        Found f{path, QStringLiteral("USB device %1 (WinUSB)").arg(out.size() + 1)};
        f.winusb = true;
        out << f;
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}
// every interface of the driver's classes, one entry per device, its paths in the order found (12-20: the first path
// of the real 1010E could not be opened, error 3, so each is tried)
QList<Found> scan(uint16_t vid, uint16_t pid) {
    QList<Found> out;
    for (const GUID &g : kDriverInterfaces)
        for (const Found &f : scanOne(g, vid, pid)) {
            auto same = std::find_if(out.begin(), out.end(), [&](const Found &o) {
                return (!f.instance.isEmpty() && o.instance.compare(f.instance, Qt::CaseInsensitive) == 0) || o.paths.contains(f.node, Qt::CaseInsensitive);
            });
            if (same == out.end()) {
                out << f;
                out.last().where = QStringLiteral("USB device %1").arg(out.size());
            } else {
                for (const QString &p : f.paths)
                    if (!same->paths.contains(p, Qt::CaseInsensitive)) same->paths << p;
            }
        }
    if (!out.isEmpty()) return out;
    return scanWinUsb(vid, pid);
}
#else
QList<Found> scan(uint16_t vid, uint16_t pid) {
    QList<Found> out;
    const QString root = QStringLiteral("/sys/bus/usb/devices");
    for (const QString &d : QDir(root).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const QString dir = root + QLatin1Char('/') + d;
        bool ok1 = false, ok2 = false;
        if (readSys(dir, "idVendor").toUShort(&ok1, 16) != vid || !ok1) continue;
        if (readSys(dir, "idProduct").toUShort(&ok2, 16) != pid || !ok2) continue;
        const int bus = readSys(dir, "busnum").toInt(), dev = readSys(dir, "devnum").toInt();
        out << Found{QStringLiteral("/dev/bus/usb/%1/%2").arg(bus, 3, 10, QLatin1Char('0')).arg(dev, 3, 10, QLatin1Char('0')),
                     QStringLiteral("bus %1, device %2").arg(bus).arg(dev)};
    }
    return out;
}
#endif
}  // namespace

QStringList UsbLink::find(uint16_t vid, uint16_t pid) {
    QStringList s;
    for (const Found &f : scan(vid, pid)) s << f.where;
    return s;
}

UsbLink::~UsbLink() { close(); }

#ifdef Q_OS_LINUX

namespace {
// a usbfs request, repeated when a signal interrupts it before it started
int xioctl(int fd, unsigned long request, void *arg) {
    int r;
    do r = ioctl(fd, request, arg);
    while (r < 0 && errno == EINTR);
    return r;
}
}  // namespace

bool UsbLink::open(uint16_t vid, uint16_t pid, QString *error, int index) {
    QString local;
    if (!error) error = &local;
    error->clear();
    close();
    const QList<Found> found = index < 0 ? QList<Found>() : scan(vid, pid);
    if (index < 0 || index >= found.size()) {
        *error = QStringLiteral("The instrument was not found on USB. Check that it is switched on and plugged in.");
        return false;
    }
    const Found &f = found[index];
    const int fd = ::open(f.node.toLocal8Bit().constData(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        *error = errno == EACCES ? QStringLiteral("No permission to use the instrument's USB port (%1). Install the program's "
                                                  "package (it adds the permission) or ask the administrator.")
                                       .arg(f.node)
                                 : QStringLiteral("Cannot open %1: %2.").arg(f.node, QString::fromLocal8Bit(strerror(errno)));
        return false;
    }
    // usbfs gives the device descriptor and the active configuration's descriptors on read
    unsigned char d[4096];
    ssize_t n = ::read(fd, d, sizeof d);
    if (n == 18) {   // not configured yet: choose configuration 1 (a standard USB request), then read again
        unsigned int cfg = 1;
        xioctl(fd, USBDEVFS_SETCONFIGURATION, &cfg);
        lseek(fd, 0, SEEK_SET);
        n = ::read(fd, d, sizeof d);
    }
    if (n < 18) {
        ::close(fd);
        *error = QStringLiteral("The instrument's USB descriptors could not be read.");
        return false;
    }
    bcdDevice_ = uint16_t(d[12] | d[13] << 8);
    // walk the configuration's descriptors (each starts with its length and type); both bulk endpoints must belong to
    // the first interface, alternate setting 0. A descriptor shorter than 2 bytes or running past the end ends the walk.
    int iface = -1;
    bool inIface = false;
    int configs = 0;
    in_ = out_ = 0;
    for (ssize_t i = 18; i + 2 <= n;) {
        const int len = d[i], type = d[i + 1];
        if (len < 2 || i + len > n) break;
        if (type == 2 && ++configs > 1) break;   // only the first configuration
        if (type == 4 && len >= 9) {             // an interface
            const int number = d[i + 2], alt = d[i + 3];
            if (iface < 0 && alt == 0) iface = number;
            inIface = iface >= 0 && number == iface && alt == 0;
        }
        if (type == 5 && len >= 7 && inIface && (d[i + 3] & 3) == 2) {   // a bulk endpoint of that interface
            const uint8_t ep = d[i + 2];
            if ((ep & 0x80) && !in_) in_ = ep;
            if (!(ep & 0x80) && !out_) out_ = ep;
        }
        i += len;
    }
    if (iface < 0 || !in_ || !out_) {
        ::close(fd);
        *error = QStringLiteral("The USB device has no bulk pipes: it is not the expected instrument.");
        return false;
    }
    unsigned int ifn = unsigned(iface);
    if (xioctl(fd, USBDEVFS_CLAIMINTERFACE, &ifn) < 0) {
        const int e = errno;
        ::close(fd);
        *error = e == EBUSY ? QStringLiteral("The instrument is in use by another program.")
                            : QStringLiteral("The instrument's USB interface could not be claimed: %1.").arg(QString::fromLocal8Bit(strerror(e)));
        return false;
    }
    fd_ = fd;
    iface_ = iface;
    where_ = f.where;
    return true;
}

void UsbLink::close() {
    if (fd_ < 0) return;
    unsigned int ifn = unsigned(iface_);
    xioctl(fd_, USBDEVFS_RELEASEINTERFACE, &ifn);
    ::close(fd_);
    fd_ = -1;
}

bool UsbLink::write(const QByteArray &bytes, int timeoutMs, QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    if (fd_ < 0) {
        *error = QStringLiteral("The instrument is not connected.");
        return false;
    }
    usbdevfs_bulktransfer t{};
    t.ep = out_;
    t.len = unsigned(bytes.size());
    t.timeout = unsigned(std::max(1, timeoutMs));
    t.data = const_cast<char *>(bytes.constData());
    const int r = xioctl(fd_, USBDEVFS_BULK, &t);
    if (r < 0) {
        const int e = errno;
        *error = e == ETIMEDOUT ? QStringLiteral("The instrument did not take the command in time.")
                                : QStringLiteral("Sending to the instrument failed: %1.").arg(QString::fromLocal8Bit(strerror(e)));
        return false;
    }
    if (r != bytes.size()) {
        *error = QStringLiteral("Sending to the instrument failed: short write (%1 of %2 bytes).").arg(r).arg(bytes.size());
        return false;
    }
    return true;
}

QByteArray UsbLink::read(int max, int timeoutMs, QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    if (fd_ < 0) {
        *error = QStringLiteral("The instrument is not connected.");
        return {};
    }
    if (max <= 0) {
        *error = QStringLiteral("Reading from the instrument failed: no room for the data.");
        return {};
    }
    QByteArray b(max, '\0');
    usbdevfs_bulktransfer t{};
    t.ep = in_;
    t.len = unsigned(max);
    t.timeout = unsigned(std::max(1, timeoutMs));
    t.data = b.data();
    const int r = xioctl(fd_, USBDEVFS_BULK, &t);
    if (r < 0) {
        const int e = errno;
        if (e != ETIMEDOUT) *error = QStringLiteral("Reading from the instrument failed: %1.").arg(QString::fromLocal8Bit(strerror(e)));
        return {};
    }
    b.truncate(r);
    return b;
}

#elif defined(Q_OS_WIN)

namespace {
// the driver's requests (its programming interface, the same for every device it serves)
constexpr DWORD kSetConfiguration = 0x80942024, kBindPipe = 0x80942078, kResetPipe = 0x80942080,
                kPipeParameters = 0x80942090, kAbortPipe = 0x80942084;

constexpr DWORD kIoctlTimeoutMs = 5000;   // set-up, pipe reset and abort; a driver that holds one longer is stuck

// one overlapped request with its own event and data, on the heap: if the driver never lets go of it, it is kept
// (leaked on purpose) so the driver never writes into freed memory
struct Op {
    OVERLAPPED ov{};
    QByteArray buf;
    ~Op() {
        if (ov.hEvent) CloseHandle(ov.hEvent);
    }
};
enum class Io { Ok, Failed, Stuck };

Op *newOp() {
    auto *op = new Op;
    op->ov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (!op->ov.hEvent) {
        const DWORD e = GetLastError();
        delete op;
        SetLastError(e);
        return nullptr;
    }
    return op;
}

// waits up to timeoutMs for a request started on h; on a timeout cancels it and waits (bounded) until the driver has
// finished with it (Ok after all if it had moved data by then). Failed and Stuck after a timeout leave ERROR_TIMEOUT
// as the last error.
Io finish(HANDLE h, Op *op, BOOL started, DWORD *done, DWORD timeoutMs) {
    if (started) return Io::Ok;
    if (GetLastError() != ERROR_IO_PENDING) return Io::Failed;
    if (WaitForSingleObject(op->ov.hEvent, timeoutMs) == WAIT_OBJECT_0)
        return GetOverlappedResult(h, &op->ov, done, FALSE) ? Io::Ok : Io::Failed;
    CancelIoEx(h, &op->ov);
    const bool ended = WaitForSingleObject(op->ov.hEvent, kIoctlTimeoutMs) == WAIT_OBJECT_0;
    // the request may have completed with data just before the cancel took: keep it
    if (ended && GetOverlappedResult(h, &op->ov, done, FALSE) && *done > 0) return Io::Ok;
    *done = 0;
    SetLastError(ERROR_TIMEOUT);
    return ended ? Io::Failed : Io::Stuck;
}

void release(Op *op, Io r) {
    const DWORD e = GetLastError();
    if (r != Io::Stuck) delete op;
    SetLastError(e);
}

// WinUSB (winusb.dll, part of Windows since Vista), loaded when first needed
struct WinUsbApi {
    using Init = BOOL(WINAPI *)(HANDLE, void **);
    using Free = BOOL(WINAPI *)(void *);
    using Pipe = BOOL(WINAPI *)(void *, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
    using Policy = BOOL(WINAPI *)(void *, UCHAR, ULONG, ULONG, PVOID);
    using Abort = BOOL(WINAPI *)(void *, UCHAR);
    Init initialize = nullptr;
    Free free = nullptr;
    Pipe readPipe = nullptr, writePipe = nullptr;
    Policy setPipePolicy = nullptr;
    Abort abortPipe = nullptr, resetPipe = nullptr;
    bool ok = false;
};
const WinUsbApi &winUsb() {
    static WinUsbApi api = [] {
        WinUsbApi a;
        HMODULE m = nullptr;
        char sys[MAX_PATH] = {0};
        const UINT n = GetSystemDirectoryA(sys, MAX_PATH - 16);   // System32 only (works on Windows 7 without updates)
        if (n > 0 && n < MAX_PATH - 16) m = LoadLibraryA((std::string(sys) + "\\winusb.dll").c_str());
        if (!m) return a;
        a.initialize = reinterpret_cast<WinUsbApi::Init>(reinterpret_cast<void *>(GetProcAddress(m, "WinUsb_Initialize")));
        a.free = reinterpret_cast<WinUsbApi::Free>(reinterpret_cast<void *>(GetProcAddress(m, "WinUsb_Free")));
        a.readPipe = reinterpret_cast<WinUsbApi::Pipe>(reinterpret_cast<void *>(GetProcAddress(m, "WinUsb_ReadPipe")));
        a.writePipe = reinterpret_cast<WinUsbApi::Pipe>(reinterpret_cast<void *>(GetProcAddress(m, "WinUsb_WritePipe")));
        a.setPipePolicy = reinterpret_cast<WinUsbApi::Policy>(reinterpret_cast<void *>(GetProcAddress(m, "WinUsb_SetPipePolicy")));
        a.abortPipe = reinterpret_cast<WinUsbApi::Abort>(reinterpret_cast<void *>(GetProcAddress(m, "WinUsb_AbortPipe")));
        a.resetPipe = reinterpret_cast<WinUsbApi::Abort>(reinterpret_cast<void *>(GetProcAddress(m, "WinUsb_ResetPipe")));
        a.ok = a.initialize && a.free && a.readPipe && a.writePipe && a.setPipePolicy && a.abortPipe && a.resetPipe;
        return a;
    }();
    return api;
}
constexpr ULONG kPipeTransferTimeout = 0x03;   // PIPE_TRANSFER_TIMEOUT (ms)

// one WinUSB transfer with its own timeout (synchronous; the policy is set per call)
bool wuTransfer(void *wu, uint8_t ep, bool out, QByteArray *data, ULONG len, ULONG *done, int timeoutMs) {
    const WinUsbApi &w = winUsb();
    *done = 0;
    ULONG ms = ULONG(std::max(1, timeoutMs));
    if (!w.setPipePolicy(wu, ep, kPipeTransferTimeout, sizeof ms, &ms)) return false;
    if (out) return w.writePipe(wu, ep, reinterpret_cast<PUCHAR>(data->data()), len, done, nullptr) != 0;
    QByteArray b(int(len), '\0');
    if (!w.readPipe(wu, ep, reinterpret_cast<PUCHAR>(b.data()), len, done, nullptr)) return false;
    *data = b.left(int(*done));
    return true;
}
bool isTimeout(DWORD e) { return e == ERROR_SEM_TIMEOUT || e == ERROR_TIMEOUT; }

bool ioctl(HANDLE h, DWORD code, const void *in, DWORD inLen) {
    Op *op = newOp();
    if (!op) return false;
    if (inLen) op->buf = QByteArray(static_cast<const char *>(in), int(inLen));
    DWORD got = 0;
    const BOOL started = DeviceIoControl(h, code, inLen ? op->buf.data() : nullptr, inLen, nullptr, 0, &got, &op->ov);
    const Io r = finish(h, op, started, &got, kIoctlTimeoutMs);
    release(op, r);
    return r == Io::Ok;
}

HANDLE openPath(const QString &path) {
    return CreateFileA(path.toLatin1().constData(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                       OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
}

// one pipe = its own handle on the device, bound to an endpoint
HANDLE openPipe(const QString &path, uint8_t ep) {
    HANDLE h = openPath(path);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    const uint32_t shortOk = 0x10000;   // a short packet ends a read
    if (!ioctl(h, kBindPipe, &ep, 1) || !ioctl(h, kResetPipe, nullptr, 0) || !ioctl(h, kPipeParameters, &shortOk, 4)) {
        const DWORD e = GetLastError();
        CloseHandle(h);
        SetLastError(e);
        return nullptr;
    }
    return h;
}

QString lastError() {
    char msg[256] = {0};
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, GetLastError(), 0, msg, sizeof msg, nullptr);
    return QString::fromLocal8Bit(msg).trimmed();
}

// one bulk transfer: out sends *data, in reads up to len bytes into *data
bool transfer(HANDLE h, bool out, QByteArray *data, DWORD len, DWORD *done, int timeoutMs) {
    *done = 0;
    Op *op = newOp();
    if (!op) return false;
    op->buf = out ? *data : QByteArray(int(len), '\0');
    const BOOL started = out ? WriteFile(h, op->buf.data(), len, done, &op->ov) : ReadFile(h, op->buf.data(), len, done, &op->ov);
    const Io r = finish(h, op, started, done, DWORD(std::max(1, timeoutMs)));
    if (r == Io::Ok && !out) *data = op->buf.left(int(*done));
    release(op, r);
    return r == Io::Ok;
}
}  // namespace

bool UsbLink::open(uint16_t vid, uint16_t pid, QString *error, int index) {
    QString local;
    if (!error) error = &local;
    error->clear();
    close();
    const QList<Found> found = index < 0 ? QList<Found>() : scan(vid, pid);
    if (index < 0 || index >= found.size()) {
        *error = QStringLiteral("No instrument found on USB (its driver, or WinUSB, must be installed).");
#ifdef Q_OS_WIN
        const QString seen = present(vid, pid);
        const QStringList off = installedButAbsent(vid, pid);
        if (!seen.isEmpty()) *error += QStringLiteral(" Windows lists %1, but its driver offers no connection to it.").arg(seen);
        else if (!off.isEmpty())
            *error = QStringLiteral("The instrument %1 is set up on this PC but is off or not connected. Switch it on, check the "
                                    "USB cable, wait a few seconds and connect again.").arg(off.join(QStringLiteral(", ")));
#endif
        return false;
    }
    path_ = found[index].node;
    where_ = found[index].where;
    // the instrument's pipes: data in on 0x86, commands out on 0x02 (Interface 1010 family)
    in_ = 0x86;
    out_ = 0x02;
    if (found[index].winusb) {   // Windows' WinUSB driver: it configures the device itself
        const WinUsbApi &w = winUsb();
        if (!w.ok) {
            *error = QStringLiteral("Windows' WinUSB driver could not be loaded.");
            return false;
        }
        HANDLE dev = openPath(path_);
        if (dev == INVALID_HANDLE_VALUE) {
            const DWORD code = GetLastError();
            *error = (code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION
                          ? QStringLiteral("The instrument is in use by another program ")
                          : QStringLiteral("The instrument could not be opened ")) +
                     QStringLiteral("(%1: Windows error %2, %3).").arg(path_).arg(code).arg(lastError());
            return false;
        }
        void *wu = nullptr;
        if (!w.initialize(dev, &wu)) {
            *error = QStringLiteral("The instrument could not be set up (%1).").arg(lastError());
            CloseHandle(dev);
            return false;
        }
        dev_ = dev;
        wu_ = wu;
        w.resetPipe(wu, in_);
        w.resetPipe(wu, out_);
        fd_ = 1;
        return true;
    }
    HANDLE dev = INVALID_HANDLE_VALUE;
    QStringList tried;
    DWORD code = 0;
    bool busy = false;   // any path refused as in use: that is the message, whatever the others said
    const QStringList paths = found[index].paths.isEmpty() ? QStringList{path_} : found[index].paths;
    for (const QString &p : paths) {
        dev = openPath(p);
        if (dev != INVALID_HANDLE_VALUE) {
            path_ = p;
            break;
        }
        code = GetLastError();
        busy |= code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION;
        tried << QStringLiteral("%1: Windows error %2 (%3)").arg(p).arg(code).arg(lastError());
    }
    if (dev == INVALID_HANDLE_VALUE) {
        *error = (busy ? QStringLiteral("The instrument is in use by another program. ")
                       : QStringLiteral("Windows lists the instrument but it could not be opened. ")) +
                 tried.join(QStringLiteral("; "));
        return false;
    }
    // configuration 0, one interface, 4 KiB transfers (as the instrument is always set up)
    uint8_t cfg[0x104] = {0};
    cfg[2] = 1;
    const uint32_t maxTransfer = 0x1000;
    std::memcpy(cfg + 8, &maxTransfer, 4);
    const bool configured = ioctl(dev, kSetConfiguration, cfg, sizeof cfg);
    dev_ = dev;
    if (!configured) {
        *error = QStringLiteral("The instrument could not be set up (%1).").arg(lastError());
        close();
        return false;
    }
    hIn_ = openPipe(path_, in_);
    if (hIn_) hOut_ = openPipe(path_, out_);   // not after a failure: it would replace the reason
    if (!hIn_ || !hOut_) {
        *error = QStringLiteral("The instrument's data pipes could not be opened (%1).").arg(lastError());
        close();
        return false;
    }
    fd_ = 1;
    return true;
}

void UsbLink::close() {
    if (wu_) {
        const WinUsbApi &w = winUsb();
        w.abortPipe(wu_, in_);
        w.abortPipe(wu_, out_);
        w.free(wu_);
        wu_ = nullptr;
    }
    for (void **h : {&hIn_, &hOut_, &dev_}) {
        if (*h) {
            if (*h != dev_) ioctl(HANDLE(*h), kAbortPipe, nullptr, 0);
            CloseHandle(HANDLE(*h));
            *h = nullptr;
        }
    }
    fd_ = -1;
}

bool UsbLink::write(const QByteArray &bytes, int timeoutMs, QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    if (wu_) {
        QByteArray b = bytes;
        ULONG done = 0;
        if (!wuTransfer(wu_, out_, true, &b, ULONG(b.size()), &done, timeoutMs)) {
            *error = isTimeout(GetLastError()) ? QStringLiteral("The instrument did not take the command in time.")
                                               : QStringLiteral("Sending to the instrument failed (%1).").arg(lastError());
            return false;
        }
        if (done != ULONG(b.size())) {
            *error = QStringLiteral("Sending to the instrument failed: short write (%1 of %2 bytes).").arg(done).arg(b.size());
            return false;
        }
        return true;
    }
    if (!hOut_) {
        *error = QStringLiteral("The instrument is not connected.");
        return false;
    }
    QByteArray b = bytes;
    DWORD done = 0;
    if (!transfer(HANDLE(hOut_), true, &b, DWORD(b.size()), &done, timeoutMs)) {
        *error = GetLastError() == ERROR_TIMEOUT ? QStringLiteral("The instrument did not take the command in time.")
                                                 : QStringLiteral("Sending to the instrument failed (%1).").arg(lastError());
        return false;
    }
    if (done != DWORD(b.size())) {
        *error = QStringLiteral("Sending to the instrument failed: short write (%1 of %2 bytes).").arg(done).arg(b.size());
        return false;
    }
    return true;
}

QByteArray UsbLink::read(int max, int timeoutMs, QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    if (!hIn_ && !wu_) {
        *error = QStringLiteral("The instrument is not connected.");
        return {};
    }
    if (max <= 0) {
        *error = QStringLiteral("Reading from the instrument failed: no room for the data.");
        return {};
    }
    if (wu_) {
        QByteArray b;
        ULONG done = 0;
        if (!wuTransfer(wu_, in_, false, &b, ULONG(max), &done, timeoutMs)) {
            if (isTimeout(GetLastError())) return {};
            *error = QStringLiteral("Reading from the instrument failed (%1).").arg(lastError());
            return {};
        }
        return b;
    }
    QByteArray b;
    DWORD done = 0;
    if (!transfer(HANDLE(hIn_), false, &b, DWORD(max), &done, timeoutMs)) {
        if (GetLastError() == ERROR_TIMEOUT) return {};
        *error = QStringLiteral("Reading from the instrument failed (%1).").arg(lastError());
        return {};
    }
    return b;
}

#else

bool UsbLink::open(uint16_t, uint16_t, QString *error, int) {
    if (error) *error = QStringLiteral("Direct USB control is available on Linux and Windows so far.");
    return false;
}
void UsbLink::close() {}
bool UsbLink::write(const QByteArray &, int, QString *error) {
    if (error) *error = QStringLiteral("The instrument is not connected.");
    return false;
}
QByteArray UsbLink::read(int, int, QString *error) {
    if (error) *error = QStringLiteral("The instrument is not connected.");
    return {};
}

#endif

}  // namespace echem
