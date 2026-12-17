#include "usblink.h"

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
#include <cstring>
#endif

namespace echem {

namespace {
struct Found {
    QString node, where;
};

QString readSys(const QString &dir, const char *name) {
    QFile f(dir + QLatin1Char('/') + QLatin1String(name));
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString();
}

#ifdef Q_OS_WIN
// Windows: the instrument's own kernel driver (the one its maker installs) holds the device; we talk to that driver
// with the standard requests it documents for every program (open, bind a pipe, read, write). No vendor code runs.
const GUID kDriverInterface = {0x018212bd, 0x1b38, 0x4937, {0xa8, 0x29, 0x66, 0x4d, 0xd6, 0x7d, 0x50, 0x73}};
QList<Found> scan(uint16_t vid, uint16_t pid) {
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
        if (!SetupDiGetDeviceInterfaceDetailA(set, &itf, d, need, nullptr, nullptr)) continue;
        const QString path = QString::fromLatin1(d->DevicePath);
        if (path.toLower().contains(want)) out << Found{path, QStringLiteral("USB device %1").arg(out.size() + 1)};
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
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

bool UsbLink::open(uint16_t vid, uint16_t pid, QString *error, int index) {
    close();
    const QList<Found> found = scan(vid, pid);
    if (index >= found.size()) {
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
        ioctl(fd, USBDEVFS_SETCONFIGURATION, &cfg);
        lseek(fd, 0, SEEK_SET);
        n = ::read(fd, d, sizeof d);
    }
    if (n < 18) {
        ::close(fd);
        *error = QStringLiteral("The instrument's USB descriptors could not be read.");
        return false;
    }
    bcdDevice_ = uint16_t(d[12] | d[13] << 8);
    int iface = -1;
    in_ = out_ = 0;
    for (ssize_t i = 18; i + 2 <= n && d[i] >= 2;) {
        const int len = d[i], type = d[i + 1];
        if (type == 4 && i + 2 < n && iface < 0) iface = d[i + 2];   // the first interface
        if (type == 5 && i + 3 < n && (d[i + 3] & 3) == 2) {          // a bulk endpoint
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
    if (ioctl(fd, USBDEVFS_CLAIMINTERFACE, &ifn) < 0) {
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
    ioctl(fd_, USBDEVFS_RELEASEINTERFACE, &ifn);
    ::close(fd_);
    fd_ = -1;
}

bool UsbLink::write(const QByteArray &bytes, int timeoutMs, QString *error) {
    if (fd_ < 0) {
        *error = QStringLiteral("The instrument is not connected.");
        return false;
    }
    usbdevfs_bulktransfer t{};
    t.ep = out_;
    t.len = unsigned(bytes.size());
    t.timeout = unsigned(timeoutMs);
    t.data = const_cast<char *>(bytes.constData());
    const int r = ioctl(fd_, USBDEVFS_BULK, &t);
    if (r != bytes.size()) {
        *error = r < 0 && errno == ETIMEDOUT ? QStringLiteral("The instrument did not take the command in time.")
                                             : QStringLiteral("Sending to the instrument failed: %1.").arg(QString::fromLocal8Bit(strerror(errno)));
        return false;
    }
    return true;
}

QByteArray UsbLink::read(int max, int timeoutMs, QString *error) {
    if (fd_ < 0) {
        *error = QStringLiteral("The instrument is not connected.");
        return {};
    }
    QByteArray b(max, '\0');
    usbdevfs_bulktransfer t{};
    t.ep = in_;
    t.len = unsigned(max);
    t.timeout = unsigned(timeoutMs);
    t.data = b.data();
    const int r = ioctl(fd_, USBDEVFS_BULK, &t);
    if (r < 0) {
        if (errno != ETIMEDOUT) *error = QStringLiteral("Reading from the instrument failed: %1.").arg(QString::fromLocal8Bit(strerror(errno)));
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

bool ioctl(HANDLE h, DWORD code, const void *in, DWORD inLen) {
    OVERLAPPED ov{};
    ov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, code, const_cast<void *>(in), inLen, nullptr, 0, &got, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) ok = GetOverlappedResult(h, &ov, &got, TRUE);
    CloseHandle(ov.hEvent);
    return ok;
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
        CloseHandle(h);
        return nullptr;
    }
    return h;
}

QString lastError() {
    char msg[256] = {0};
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, GetLastError(), 0, msg, sizeof msg, nullptr);
    return QString::fromLocal8Bit(msg).trimmed();
}

bool transfer(HANDLE h, bool out, void *buf, DWORD len, DWORD *done, int timeoutMs) {
    OVERLAPPED ov{};
    ov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    BOOL ok = out ? WriteFile(h, buf, len, done, &ov) : ReadFile(h, buf, len, done, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(ov.hEvent, DWORD(timeoutMs)) == WAIT_OBJECT_0) ok = GetOverlappedResult(h, &ov, done, FALSE);
        else {
            CancelIo(h);
            GetOverlappedResult(h, &ov, done, TRUE);
            *done = 0;
            SetLastError(ERROR_TIMEOUT);
            ok = FALSE;
        }
    }
    CloseHandle(ov.hEvent);
    return ok;
}
}  // namespace

bool UsbLink::open(uint16_t vid, uint16_t pid, QString *error, int index) {
    close();
    const QList<Found> found = scan(vid, pid);
    if (index >= found.size()) {
        *error = QStringLiteral("No instrument found on USB (its driver must be installed).");
        return false;
    }
    path_ = found[index].node;
    where_ = found[index].where;
    // the instrument's pipes: data in on 0x86, commands out on 0x02 (Interface 1010 family)
    in_ = 0x86;
    out_ = 0x02;
    HANDLE dev = openPath(path_);
    if (dev == INVALID_HANDLE_VALUE) {
        *error = QStringLiteral("The instrument is in use by another program (%1).").arg(lastError());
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
    hOut_ = openPipe(path_, out_);
    if (!hIn_ || !hOut_) {
        *error = QStringLiteral("The instrument's data pipes could not be opened (%1).").arg(lastError());
        close();
        return false;
    }
    fd_ = 1;
    return true;
}

void UsbLink::close() {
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
    if (!hOut_) {
        *error = QStringLiteral("The instrument is not connected.");
        return false;
    }
    QByteArray b = bytes;
    DWORD done = 0;
    if (!transfer(HANDLE(hOut_), true, b.data(), DWORD(b.size()), &done, timeoutMs) || done != DWORD(b.size())) {
        *error = QStringLiteral("Sending to the instrument failed (%1).").arg(lastError());
        return false;
    }
    return true;
}

QByteArray UsbLink::read(int max, int timeoutMs, QString *error) {
    if (!hIn_) {
        *error = QStringLiteral("The instrument is not connected.");
        return {};
    }
    QByteArray b(max, '\0');
    DWORD done = 0;
    if (!transfer(HANDLE(hIn_), false, b.data(), DWORD(max), &done, timeoutMs)) {
        if (GetLastError() == ERROR_TIMEOUT) return {};
        *error = QStringLiteral("Reading from the instrument failed (%1).").arg(lastError());
        return {};
    }
    b.truncate(int(done));
    return b;
}

#else

bool UsbLink::open(uint16_t, uint16_t, QString *error, int) {
    *error = QStringLiteral("Direct USB control is available on Linux and Windows so far.");
    return false;
}
void UsbLink::close() {}
bool UsbLink::write(const QByteArray &, int, QString *error) {
    *error = QStringLiteral("The instrument is not connected.");
    return false;
}
QByteArray UsbLink::read(int, int, QString *error) {
    *error = QStringLiteral("The instrument is not connected.");
    return {};
}

#endif

}  // namespace echem
