#pragma once
// A USB device's bulk pipes, without any vendor driver or library. Linux: usbfs (/dev/bus/usb; a udev rule gives
// the user access). Windows: through the instrument's own installed kernel driver, with its standard requests (no
// vendor library), or through Windows' own WinUSB driver when the device is set up for it (e.g. with Zadig).
// macOS: not yet (open() says so).
//
// The link only moves bytes. What may be sent to an instrument is decided by its driver.
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <cstdint>

namespace echem {

class UsbLink {
public:
    UsbLink() = default;
    ~UsbLink();
    UsbLink(const UsbLink &) = delete;
    UsbLink &operator=(const UsbLink &) = delete;

    // devices with this vendor and product id plugged in now ("bus 1, device 7")
    static QStringList find(uint16_t vid, uint16_t pid);
    // every call clears *error on entry (error may be null)
    // opens the first (or the index-th, from 0) such device and claims its first interface; *error says why not
    bool open(uint16_t vid, uint16_t pid, QString *error, int index = 0);
    void close();
    bool isOpen() const { return fd_ >= 0; }
    QString where() const { return where_; }
    uint8_t inEndpoint() const { return in_; }
    uint8_t outEndpoint() const { return out_; }
    uint16_t release() const { return bcdDevice_; }   // the device's own version number (bcdDevice)

    // a whole bulk transfer out; false with *error on a fault or timeout
    bool write(const QByteArray &bytes, int timeoutMs, QString *error);
    // one bulk transfer in (up to max bytes, max > 0); empty on a timeout (then *error is empty) or a fault
    QByteArray read(int max, int timeoutMs, QString *error);

private:
    int fd_ = -1;
    int iface_ = 0;
    uint8_t in_ = 0, out_ = 0;
    uint16_t bcdDevice_ = 0;
    QString where_;
    // Windows: the device and its two pipes (each its own handle)
    QString path_;
    void *dev_ = nullptr, *hIn_ = nullptr, *hOut_ = nullptr;
    void *wu_ = nullptr;   // WinUSB: the interface handle (dev_ is then the device's file handle)
};

}  // namespace echem
