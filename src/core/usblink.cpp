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

namespace echem {

namespace {
struct Found {
    QString node, where;
};

QString readSys(const QString &dir, const char *name) {
    QFile f(dir + QLatin1Char('/') + QLatin1String(name));
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString();
}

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

#else

bool UsbLink::open(uint16_t, uint16_t, QString *error, int) {
    *error = QStringLiteral("Direct USB control is available on Linux so far.");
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
