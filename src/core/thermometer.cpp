#include "core/thermometer.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <map>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
// windows.h first
#include <windows.h>
#include <setupapi.h>
#elif defined(Q_OS_LINUX)
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#elif defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDLib.h>
#endif

namespace echem {

namespace {
constexpr int kVendor = 0x0C45;
constexpr int kReplyMs = 1500;
constexpr qint64 kStaleMs = 30000;
const char kAsk[8] = {0x01, char(0x80), 0x33, 0x01, 0, 0, 0, 0};
const char kAskCorrection[8] = {0x01, char(0x82), 0x77, 0x01, 0, 0, 0, 0};
bool ours(int pid) { return pid >= 0x7401 && pid <= 0x7403; }
ThermoInfo infoOf(int pid, const QString &port, const QString &path, const QString &product) {
    ThermoInfo s;
    s.pid = pid;
    s.key = QStringLiteral("%1@%2").arg(pid, 4, 16, QLatin1Char('0')).arg(port);
    s.path = path;
    s.product = product;
    return s;
}
}  // namespace

ThermoInfo ThermoInfo::probe(int n) const {
    ThermoInfo s = *this;
    s.input = n;
    s.key += QStringLiteral("#%1").arg(n);
    return s;
}
QString ThermoInfo::model() const {
    return input == 1 ? QStringLiteral("Thermocouple")
         : input > 1 ? QStringLiteral("Thermocouple, input %1").arg(input)
         : pid == 0x7402 ? QStringLiteral("USB thermometer with humidity")
         : pid == 0x7403 ? QStringLiteral("Thermocouple reader, internal temperature")
                         : QStringLiteral("USB thermometer");
}

double decodeThermometer(int pid, const QByteArray &r) {
    if (r.size() < 4 || !ours(pid)) return NAN;
    if (pid == 0x7403 && r[0] == kAskCorrection[1]) return NAN;   // a late reply with the correction
    const double raw = qint16((quint8(r[2]) << 8) | quint8(r[3]));
    const double c = raw / (pid == 0x7402 ? 100.0 : 256.0);
    return c >= -40 && c <= 125 ? c : NAN;
}

double decodeHumidity(int pid, const QByteArray &r) {   // as a Sensirion SHT1x: 12-bit ticks, corrected for temperature
    const double t = decodeThermometer(pid, r);
    if (pid != 0x7402 || r.size() < 6 || !std::isfinite(t)) return NAN;
    const double raw = (quint8(r[4]) << 8) | quint8(r[5]);
    return std::clamp((t - 25) * (0.01 + 0.00008 * raw) - 2.0468 + 0.0367 * raw - 1.5955e-6 * raw * raw, 0.0, 100.0);
}

QVector<int> probeValues(int pid, const QByteArray &r) {
    if (pid != 0x7403 || r.size() < 8) return {};
    return {(quint8(r[4]) << 8) | quint8(r[5]), (quint8(r[6]) << 8) | quint8(r[7])};
}
double probeCelsius(int input, int value, double correction) {
    static const double scale[2] = {0.25, 0.25};   // °C per count; the second input's is an assumption
    if (input < 0 || input > 1 || value == 0x0FFF) return NAN;   // (no probe connected)
    const double raw = value * scale[input], c = raw + correction;
    return raw > 0 && raw < 1023 && c > 0 && c < 1023 ? c : NAN;
}
double probeCorrection(int pid, const QByteArray &r) {
    // byte 2: the internal sensor's; byte 3: the probe's
    return pid == 0x7403 && r.size() == 8 && r[0] == kAskCorrection[1] ? qint8(r[3]) / 4.0 : 0;
}
bool isThermometer(int pid, const QString &product) {
    // (the maker's name may stand before it)
    static const QRegularExpression known(QStringLiteral("(^|[^a-z])(temper|th1000iso)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression other(QStringLiteral("foot|pedal|switch"), QRegularExpression::CaseInsensitiveOption);
    return ours(pid) && known.match(product).hasMatch() && !other.match(product).hasMatch();
}

// ------------------------------------------------------------------ the systems' HID interfaces
namespace {
#ifdef Q_OS_WIN
// hid.dll by hand: its header is not in every toolchain
struct HidAttributes { ULONG size; USHORT vid, pid, version; };
struct HidApi {
    void(WINAPI *guid)(GUID *) = nullptr;
    BOOLEAN(WINAPI *attributes)(HANDLE, HidAttributes *) = nullptr;
    BOOLEAN(WINAPI *product)(HANDLE, PVOID, ULONG) = nullptr;
    BOOLEAN(WINAPI *preparsed)(HANDLE, PVOID *) = nullptr;
    BOOLEAN(WINAPI *freePreparsed)(PVOID) = nullptr;
    BOOLEAN(WINAPI *flush)(HANDLE) = nullptr;
    LONG(WINAPI *caps)(PVOID, USHORT *) = nullptr;
    bool ok = false;
    HidApi() {
        const HMODULE m = LoadLibraryExW(L"hid.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return;
        auto get = [m](auto &f, const char *name) {
            f = reinterpret_cast<std::decay_t<decltype(f)>>(reinterpret_cast<void *>(GetProcAddress(m, name)));
            return f != nullptr;
        };
        ok = get(guid, "HidD_GetHidGuid") && get(attributes, "HidD_GetAttributes") && get(product, "HidD_GetProductString") &&
             get(preparsed, "HidD_GetPreparsedData") && get(freePreparsed, "HidD_FreePreparsedData") && get(flush, "HidD_FlushQueue") &&
             get(caps, "HidP_GetCaps");
    }
};
const HidApi &hid() { static const HidApi a; return a; }

class Handle {
public:
    explicit Handle(HANDLE h) : h_(h) {}
    ~Handle() { if (*this) CloseHandle(h_); }
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    explicit operator bool() const { return h_ && h_ != INVALID_HANDLE_VALUE; }
    operator HANDLE() const { return h_; }
private:
    HANDLE h_;
};

// What an open interface says of itself. The keyboard's report lengths and usage differ from the command interface's:
// that one takes and gives 8 bytes, 9 with the report number (always 0) that Windows wants in front
struct HidFacts {
    int pid = 0, usagePage = 0, usage = 0, in = 0, out = 0;
    QString product;
    bool command() const { return in >= 9 && out >= 9 && !(usagePage == 1 && (usage == 6 || usage == 2)); }
};
bool factsOf(HANDLE h, HidFacts *f) {
    HidAttributes a = {sizeof(HidAttributes), 0, 0, 0};
    if (!hid().attributes(h, &a) || a.vid != kVendor || !ours(a.pid)) return false;
    f->pid = a.pid;
    PVOID pp = nullptr;
    if (!hid().preparsed(h, &pp)) return false;
    USHORT c[64] = {};   // HIDP_CAPS (32 numbers): usage, usage page, input length, output length, ...
    const bool ok = hid().caps(pp, c) >= 0;
    hid().freePreparsed(pp);
    if (!ok) return false;
    f->usage = c[0], f->usagePage = c[1], f->in = c[2], f->out = c[3];
    wchar_t name[127] = {};   // (the longest USB string and its end)
    if (hid().product(h, name, sizeof name - sizeof(wchar_t))) f->product = QString::fromWCharArray(name);
    return true;
}

class UsbPort : public ThermoPort {
public:
    UsbPort(HANDLE h, int in, int out) : h_(h), in_(in), out_(out) {}
    QByteArray ask(const std::atomic_bool &stop) override { return ask(kAsk, stop); }
    QByteArray askCorrection(const std::atomic_bool &stop) override { return ask(kAskCorrection, stop); }
private:
    QByteArray ask(const char *command, const std::atomic_bool &stop) {
        hid().flush(h_);                  // late replies: Windows keeps up to 32 of them
        QByteArray o(out_, '\0');         // report number 0, then the command; always the full length
        std::copy(command, command + 8, o.data() + 1);
        if (io(true, o, stop) != out_) return {};
        QByteArray b(in_, '\0');
        const int n = io(false, b, stop);
        return n > 1 ? b.mid(1, n - 1) : QByteArray();   // without the report number
    }
    // bytes moved; -1: failed (pulled out: at once), or not ended in time and cancelled
    int io(bool write, QByteArray &b, const std::atomic_bool &stop) {
        const Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event) return -1;
        OVERLAPPED ov = {};
        ov.hEvent = event;
        const DWORD len = DWORD(b.size());
        const BOOL now = write ? WriteFile(h_, b.data(), len, nullptr, &ov) : ReadFile(h_, b.data(), len, nullptr, &ov);
        if (!now && GetLastError() != ERROR_IO_PENDING) return -1;
        DWORD w = WAIT_TIMEOUT;
        for (int ms = 0; ms < kReplyMs && !stop && w == WAIT_TIMEOUT; ms += 50) w = WaitForSingleObject(event, 50);
        if (w != WAIT_OBJECT_0) CancelIoEx(h_, &ov);
        // Waits for the end of a cancelled transfer: Windows writes to ov and b until then. One that ended just before
        // the cancelling counts
        DWORD done = 0;
        return GetOverlappedResult(h_, &ov, &done, TRUE) ? int(done) : -1;
    }
    Handle h_;
    int in_, out_;
};

class UsbBackend : public ThermoBackend {
public:
    QVector<ThermoInfo> list() override {
        QVector<ThermoInfo> out;
        if (!hid().ok) return out;
        GUID g;
        hid().guid(&g);
        const HDEVINFO set = SetupDiGetClassDevsW(&g, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (set == INVALID_HANDLE_VALUE) return out;
        SP_DEVICE_INTERFACE_DATA d = {};
        d.cbSize = sizeof d;
        for (DWORD k = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &g, k, &d); ++k) {
            DWORD need = 0;
            SetupDiGetDeviceInterfaceDetailW(set, &d, nullptr, 0, &need, nullptr);
            if (need < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
            std::vector<quint64> buf(need / 8 + 1);
            auto *det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(buf.data());
            det->cbSize = sizeof *det;
            if (!SetupDiGetDeviceInterfaceDetailW(set, &d, det, need, nullptr, nullptr)) continue;
            const QString path = QString::fromWCharArray(det->DevicePath), low = path.toLower();
            if (!low.contains(QLatin1String("vid_0c45"))) continue;   // no other maker's device is opened
            if (known_.contains(path)) {   // asked once: not again every few seconds beside the readings
                out << known_[path];
                continue;
            }
            // without the right to read or write: Windows allows this for the keyboard, too
            const Handle h(CreateFileW(det->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
            HidFacts f;
            if (!h || !factsOf(h, &f)) continue;
            // the instance part of the path ("...&mi_01#7&abc&0&0000#...") belongs to the USB port
            ThermoInfo s = infoOf(f.pid, path.section('#', 2, 2), path, f.product);
            s.command = f.command();
            const QString mi = low.contains(QLatin1String("mi_")) ? low.section(QLatin1String("mi_"), 1).left(2) : QStringLiteral("?");
            s.about = QStringLiteral("interface %1, usage %2:%3, reports in %4, out %5 bytes")
                              .arg(mi).arg(f.usagePage, 4, 16, QLatin1Char('0')).arg(f.usage, 4, 16, QLatin1Char('0')).arg(f.in).arg(f.out);
            if (!f.product.isEmpty()) known_[path] = s;
            out << s;
        }
        SetupDiDestroyDeviceInfoList(set);
        for (const QString &p : known_.keys())   // pulled out
            if (std::none_of(out.begin(), out.end(), [&p](const ThermoInfo &s) { return s.path == p; })) known_.remove(p);
        return out;
    }
    std::unique_ptr<ThermoPort> open(const ThermoInfo &s, QString *error) override {
        if (!isThermometer(s)) return nullptr;
        const HANDLE h = CreateFileW(reinterpret_cast<const wchar_t *>(s.path.utf16()), GENERIC_READ | GENERIC_WRITE,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            *error = e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION ? QStringLiteral("in use by another program")
                                                                              : QStringLiteral("not opened, error %1").arg(e);
            return nullptr;
        }
        // asked again: another device may have come to this port since it was listed
        HidFacts f;
        const bool ok = factsOf(h, &f) && f.command() && isThermometer(f.pid, f.product);
        auto port = std::make_unique<UsbPort>(h, f.in, f.out);   // (closes h)
        if (ok) return port;
        known_.remove(s.path);
        *error = QStringLiteral("no answer");
        return nullptr;
    }
private:
    QHash<QString, ThermoInfo> known_;   // by path
};
#elif defined(Q_OS_LINUX)
class UsbPort : public ThermoPort {
public:
    explicit UsbPort(int fd) : fd_(fd) {}
    ~UsbPort() override { ::close(fd_); }
    QByteArray ask(const std::atomic_bool &stop) override { return ask(kAsk, stop); }
    QByteArray askCorrection(const std::atomic_bool &stop) override { return ask(kAskCorrection, stop); }
private:
    QByteArray ask(const char *command, const std::atomic_bool &stop) {
        char b[64];
        while (::read(fd_, b, sizeof b) > 0) {}   // late replies
        char o[9] = {};                           // report number 0, then the command
        std::copy(command, command + 8, o + 1);
        if (::write(fd_, o, sizeof o) != ssize_t(sizeof o)) return {};
        for (int ms = 0; ms < kReplyMs && !stop; ms += 50) {
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, 50) <= 0) continue;
            const ssize_t n = ::read(fd_, b, sizeof b);
            return n > 0 ? QByteArray(b, int(n)) : QByteArray();
        }
        return {};
    }
    int fd_;
};

class UsbBackend : public ThermoBackend {
public:
    QVector<ThermoInfo> list() override {
        QVector<ThermoInfo> out;
        const QDir base(QStringLiteral("/sys/class/hidraw"));
        for (const QString &n : base.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            const QString dev = base.filePath(n + QStringLiteral("/device"));
            QFile f(dev + QStringLiteral("/uevent"));
            if (!f.open(QIODevice::ReadOnly)) continue;
            QString id, name;
            for (const QString &l : QString::fromUtf8(f.readAll()).split('\n')) {
                if (l.startsWith(QLatin1String("HID_ID="))) id = l.mid(7);
                if (l.startsWith(QLatin1String("HID_NAME="))) name = l.mid(9);
            }
            const int pid = id.section(':', 2, 2).toInt(nullptr, 16);
            if (id.section(':', 1, 1).toInt(nullptr, 16) != kVendor || !ours(pid)) continue;
            // .../1-7.2:1.1/0003:0C45:7402.002B: port 1-7.2, interface 1 (0 is the keyboard)
            const QString usb = QFileInfo(QFileInfo(dev).canonicalFilePath()).dir().dirName();
            if (!usb.contains(':')) continue;
            ThermoInfo s = infoOf(pid, usb.section(':', 0, 0), QStringLiteral("/dev/") + n, name);
            s.command = usb.section('.', -1) == QLatin1String("1");
            s.about = QStringLiteral("interface ") + usb.section('.', -1);
            out << s;
        }
        return out;
    }
    std::unique_ptr<ThermoPort> open(const ThermoInfo &s, QString *error) override {
        if (!isThermometer(s)) return nullptr;
        const int fd = ::open(s.path.toLocal8Bit().constData(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) return std::make_unique<UsbPort>(fd);
        *error = errno == EACCES ? QStringLiteral("no permission: install the udev rule") : QStringLiteral("cannot be opened");
        return nullptr;
    }
};
#elif defined(Q_OS_MACOS)
int intOf(IOHIDDeviceRef d, CFStringRef key) {
    const CFTypeRef r = IOHIDDeviceGetProperty(d, key);
    int v = 0;
    if (r && CFGetTypeID(r) == CFNumberGetTypeID()) CFNumberGetValue(CFNumberRef(r), kCFNumberIntType, &v);
    return v;
}
class UsbPort : public ThermoPort {   // made, used and ended in the thermometer's thread (its run loop)
public:
    UsbPort(IOHIDManagerRef m, IOHIDDeviceRef d) : m_(m), d_(d) {
        IOHIDDeviceRegisterInputReportCallback(d_, buf_, sizeof buf_, &UsbPort::report, this);
        IOHIDDeviceScheduleWithRunLoop(d_, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    }
    ~UsbPort() override {
        IOHIDDeviceRegisterInputReportCallback(d_, buf_, sizeof buf_, nullptr, nullptr);
        IOHIDDeviceUnscheduleFromRunLoop(d_, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
        IOHIDDeviceClose(d_, kIOHIDOptionsTypeNone);
        CFRelease(d_);
        CFRelease(m_);
    }
    QByteArray ask(const std::atomic_bool &stop) override { return ask(kAsk, stop); }
    QByteArray askCorrection(const std::atomic_bool &stop) override { return ask(kAskCorrection, stop); }
private:
    QByteArray ask(const char *command, const std::atomic_bool &stop) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, false);   // late replies
        got_.clear();
        if (IOHIDDeviceSetReport(d_, kIOHIDReportTypeOutput, 0, reinterpret_cast<const uint8_t *>(command), 8) != kIOReturnSuccess) return {};
        for (int ms = 0; ms < kReplyMs && !stop && got_.isEmpty(); ms += 50) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
        return got_;
    }
    static void report(void *self, IOReturn, void *, IOHIDReportType, uint32_t, uint8_t *b, CFIndex n) {
        auto *p = static_cast<UsbPort *>(self);
        if (p->got_.isEmpty()) p->got_ = QByteArray(reinterpret_cast<const char *>(b), int(n));
    }
    IOHIDManagerRef m_;
    IOHIDDeviceRef d_;
    uint8_t buf_[64] = {};
    QByteArray got_;
};

class UsbBackend : public ThermoBackend {
public:
    QVector<ThermoInfo> list() override {
        QVector<ThermoInfo> out;
        CFRelease(each([&out](IOHIDDeviceRef, const ThermoInfo &s) { out << s; }));
        return out;
    }
    std::unique_ptr<ThermoPort> open(const ThermoInfo &want, QString *error) override {
        IOHIDDeviceRef dev = nullptr;
        const IOHIDManagerRef m = each([&](IOHIDDeviceRef d, const ThermoInfo &s) {
            if (!dev && s.key == want.key && isThermometer(s)) dev = IOHIDDeviceRef(const_cast<void *>(CFRetain(d)));
        });
        if (dev && IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone) == kIOReturnSuccess) return std::make_unique<UsbPort>(m, dev);
        *error = QStringLiteral("not opened: allow it under Privacy & Security, Input Monitoring");
        if (dev) CFRelease(dev);
        CFRelease(m);
        return nullptr;
    }
private:
    template <class F> IOHIDManagerRef each(F f) {
        const IOHIDManagerRef m = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
        IOHIDManagerSetDeviceMatching(m, nullptr);
        const CFSetRef set = IOHIDManagerCopyDevices(m);
        if (!set) return m;
        std::vector<const void *> v(size_t(CFSetGetCount(set)));
        CFSetGetValues(set, v.data());
        for (const void *p : v) {
            const IOHIDDeviceRef d = IOHIDDeviceRef(const_cast<void *>(p));
            const int pid = intOf(d, CFSTR(kIOHIDProductIDKey));
            if (intOf(d, CFSTR(kIOHIDVendorIDKey)) != kVendor || !ours(pid)) continue;
            const int page = intOf(d, CFSTR(kIOHIDPrimaryUsagePageKey)), usage = intOf(d, CFSTR(kIOHIDPrimaryUsageKey));
            const CFTypeRef n = IOHIDDeviceGetProperty(d, CFSTR(kIOHIDProductKey));
            const QString name = n && CFGetTypeID(n) == CFStringGetTypeID() ? QString::fromCFString(CFStringRef(n)) : QString();
            const QString port = QString::number(quint32(intOf(d, CFSTR(kIOHIDLocationIDKey))), 16);
            ThermoInfo s = infoOf(pid, port, port, name);
            s.command = !(page == 1 && usage == 6);   // (the keyboard)
            s.about = QStringLiteral("usage %1:%2").arg(page, 4, 16, QLatin1Char('0')).arg(usage, 4, 16, QLatin1Char('0'));
            f(d, s);
        }
        CFRelease(set);
        return m;
    }
};
#else
class UsbBackend : public ThermoBackend {
public:
    QVector<ThermoInfo> list() override { return {}; }
    std::unique_ptr<ThermoPort> open(const ThermoInfo &, QString *) override { return nullptr; }
};
#endif

class SimPort : public ThermoPort {
public:
    QByteArray ask(const std::atomic_bool &) override {
        const double c = 23.4 + 0.3 * std::sin(double(QDateTime::currentMSecsSinceEpoch() % 600000) / 600000 * 6.283185307);
        const int raw = int(std::lround(c * 100));
        const char b[8] = {char(0x80), 2, char(raw >> 8), char(raw & 0xFF), 0x04, char(0xE4), 0, 0};
        return QByteArray(b, 8);
    }
};
class SimBackend : public ThermoBackend {
public:
    QVector<ThermoInfo> list() override { return {infoOf(0x7402, QStringLiteral("simulated"), {}, QStringLiteral("TEMPerHUM (simulated)"))}; }
    std::unique_ptr<ThermoPort> open(const ThermoInfo &, QString *) override { return std::make_unique<SimPort>(); }
};
}  // namespace

std::shared_ptr<ThermoBackend> usbThermometers() { return std::make_shared<UsbBackend>(); }
std::shared_ptr<ThermoBackend> simulatedThermometer() { return std::make_shared<SimBackend>(); }

// ------------------------------------------------------------------ the reading thread
struct Thermometer::Shared {
    std::shared_ptr<ThermoBackend> backend;
    int interval = 5000;
    std::atomic_bool stop{false};
    std::mutex mx, call;               // call: held while onValue runs, so that none comes after the end
    std::condition_variable wake;
    QHash<QString, ThermoConfig> config;
    std::function<void(qint64, const ThermoReading &)> onValue;
    struct Raw {
        ThermoInfo info;
        double celsius = NAN;          // without the offset
        double humidity = NAN;
        QVector<int> probes;           // as sent
        double probe[2] = {NAN, NAN};  // °C, corrected, without the offset
        bool seen[2] = {false, false}; // a probe has been there: a sensor, also when pulled out
        qint64 atMs = 0;
        std::chrono::steady_clock::time_point read;
        QString error;
    };
    QVector<Raw> sensors;
    // the device's own reading and those of its probes (mx held)
    QVector<ThermoReading> shown(const Raw &r) const {
        QVector<ThermoReading> v{shown(r, 0)};
        for (int n = 1; n <= 2; ++n)
            if (r.seen[n - 1]) v << shown(r, n);
        return v;
    }
    ThermoReading shown(const Raw &r, int input) const {
        ThermoReading o;
        o.info = input ? r.info.probe(input) : r.info;
        ThermoConfig byDefault;
        byDefault.atCell = input > 0;
        const ThermoConfig c = config.value(o.info.key, byDefault);
        o.name = c.name.isEmpty() ? o.info.model() : c.name;
        o.atCell = c.atCell && !o.info.internal();
        if (o.info.internal() && !c.name.isEmpty()) o.name = c.name + QStringLiteral(", internal temperature");
        o.used = c.used;
        o.celsius = (input ? r.probe[input - 1] : r.celsius) + c.offset;
        if (!input) o.probes = r.probes, o.humidity = r.humidity;
        o.atMs = r.atMs;
        o.error = r.error;
        // by both clocks: the steady one stands still while the computer sleeps, the other can be set
        if (std::abs(QDateTime::currentMSecsSinceEpoch() - r.atMs) > kStaleMs ||
            std::chrono::steady_clock::now() - r.read > std::chrono::milliseconds(kStaleMs)) o.celsius = o.humidity = NAN, o.probes.clear();
        return o;
    }
};

namespace {
void work(std::shared_ptr<Thermometer::Shared> s) {   // the thread owns its data: it may outlive the Thermometer
    struct Open {
        std::unique_ptr<ThermoPort> port;
        bool asked = false;      // for the correction: once after opening, so that it does not change during a run
        double correction = 0;   // °C, for the probes
    };
    std::map<QString, Open> ports;   // by key
    while (!s->stop) {
        QVector<ThermoInfo> found;
        for (const ThermoInfo &i : s->backend->list())
            if (isThermometer(i)) found << i;
        {
            std::lock_guard<std::mutex> g(s->mx);
            QVector<Thermometer::Shared::Raw> now;
            for (const ThermoInfo &i : found) {
                Thermometer::Shared::Raw r;
                for (const auto &o : s->sensors)
                    if (o.info.key == i.key) r = o;
                r.info = i;
                now << r;
            }
            s->sensors = now;
        }
        for (auto it = ports.begin(); it != ports.end();)
            it = std::any_of(found.begin(), found.end(), [&](const ThermoInfo &i) { return i.key == it->first; }) ? std::next(it) : ports.erase(it);
        for (const ThermoInfo &i : found) {
            if (s->stop) break;
            QString e;
            Open &open = ports[i.key];
            auto &port = open.port;
            if (!port) open.asked = false, port = s->backend->open(i, &e);
            const QByteArray reply = port ? port->ask(s->stop) : QByteArray();
            const double c = decodeThermometer(i.pid, reply);
            if (!std::isfinite(c)) port.reset();   // plugged in again at the same port: the old handle stays dead
            const qint64 ms = QDateTime::currentMSecsSinceEpoch();
            const auto read = std::chrono::steady_clock::now();
            if (port && i.pid == 0x7403 && !open.asked) {
                QByteArray r;
                for (int k = 0; k < 2 && r.isEmpty() && !s->stop; ++k) r = port->askCorrection(s->stop);
                open.asked = true, open.correction = probeCorrection(i.pid, r);
            }
            QVector<ThermoReading> out;
            {
                std::lock_guard<std::mutex> g(s->mx);
                for (auto &r : s->sensors) {
                    if (r.info.key != i.key) continue;
                    r.error = e;
                    if (std::isfinite(c)) r.celsius = c, r.humidity = decodeHumidity(i.pid, reply), r.probes = probeValues(i.pid, reply), r.atMs = ms, r.read = read;
                    else r.celsius = r.humidity = NAN, r.probes.clear();   // none, not the old one again
                    for (int n = 0; n < 2; ++n) {
                        r.probe[n] = n < r.probes.size() ? probeCelsius(n, r.probes[n], open.correction) : NAN;
                        r.seen[n] |= std::isfinite(r.probe[n]);
                    }
                    out = s->shown(r);
                }
            }
            if (!std::isfinite(c)) continue;
            std::lock_guard<std::mutex> g(s->call);
            for (const ThermoReading &r : out)
                if (r.used && std::isfinite(r.celsius) && !s->stop && s->onValue) s->onValue(ms, r);
        }
        std::unique_lock<std::mutex> g(s->mx);
        s->wake.wait_for(g, std::chrono::milliseconds(s->interval), [&] { return bool(s->stop); });
    }
}
}  // namespace

Thermometer::Thermometer(std::shared_ptr<ThermoBackend> backend, int intervalMs) : s_(std::make_shared<Shared>()) {
    s_->backend = std::move(backend);
    s_->interval = intervalMs;
}
void Thermometer::start(std::function<void(qint64, const ThermoReading &)> onValue) {
    s_->onValue = std::move(onValue);
    std::thread(work, s_).detach();
}
Thermometer::~Thermometer() {
    s_->stop = true;
    { std::lock_guard<std::mutex> g(s_->mx); }
    s_->wake.notify_all();
    std::lock_guard<std::mutex> g(s_->call);
    s_->onValue = {};
}
void Thermometer::configure(const QHash<QString, ThermoConfig> &c) {
    std::lock_guard<std::mutex> g(s_->mx);
    s_->config = c;
}
QVector<ThermoReading> Thermometer::readings() const {
    std::lock_guard<std::mutex> g(s_->mx);
    QVector<ThermoReading> v;
    for (const auto &r : s_->sensors) v += s_->shown(r);
    std::stable_sort(v.begin(), v.end(), [](const ThermoReading &a, const ThermoReading &b) {
        if (a.used != b.used) return a.used;
        if (a.atCell != b.atCell) return a.atCell;
        return !a.info.internal() && b.info.internal();
    });
    return v;
}

// ------------------------------------------------------------------ readings by time
// lines: time, °C, room or cell, the sensor's name, its key, the probes' values as sent (a thermocouple reader),
// %RH (only in a file with a sensor that has it)
static const char kLogHead[] = "Time (UTC),Temperature (\xC2\xB0""C),Place,Sensor,Key,Probe 1 as sent,Probe 2 as sent";
static const char kLogHumidity[] = ",Humidity (%RH)";
TemperatureLog::TemperatureLog(const QString &path) : path_(path) {
    QFile f(path);
    if (path.isEmpty() || !f.open(QIODevice::ReadOnly)) return;
    humidityColumn_ = f.readLine().trimmed().endsWith(kLogHumidity);
    f.seek(0);
    if (f.size() > 16 * 1024 * 1024) f.seek(f.size() - 16 * 1024 * 1024);   // some months
    while (!f.atEnd()) {
        const QList<QByteArray> p = f.readLine().trimmed().split(',');
        bool ok = false;
        const double c = p.size() >= 3 ? p[1].toDouble(&ok) : NAN;
        const QDateTime t = ok ? QDateTime::fromString(QString::fromLatin1(p[0]), Qt::ISODate) : QDateTime();
        if (!t.isValid() || !std::isfinite(c)) continue;
        const QString name = QString::fromUtf8(p.value(3)), key = QString::fromUtf8(p.value(4));
        Sensor &s = sensors_[key.isEmpty() ? name : key];
        s.name = name;
        s.came(t.toMSecsSinceEpoch());
        const double rh = p.value(7).toDouble(&ok);
        s.v << Reading{t.toMSecsSinceEpoch(), c, p[2] == "cell", ok ? rh : NAN};
    }
    for (Sensor &s : sensors_) std::stable_sort(s.v.begin(), s.v.end(), [](const Reading &a, const Reading &b) { return a.ms < b.ms; });
}
void TemperatureLog::add(qint64 ms, double c, const QString &sensor, bool atCell, const QString &label, const QVector<int> &probes,
                         double humidity) {
    if (!std::isfinite(c)) return;
    const auto plain = [](QString s) { return s.replace(',', ' ').simplified(); };   // as the file keeps it
    const QString key = plain(sensor), name = plain(label);
    std::lock_guard<std::mutex> g(mx_);
    Sensor &s = sensors_[key];
    s.came(ms);
    const auto at = std::upper_bound(s.v.begin(), s.v.end(), ms, [](qint64 t, const Reading &r) { return t < r.ms; });
    // four a minute are enough; one from the other place, or with another name, counts at once
    if (at != s.v.begin() && ms - (at - 1)->ms < 15000 && (at - 1)->atCell == atCell && s.name == name) return;
    s.name = name;
    s.v.insert(at, Reading{ms, c, atCell, humidity});
    if (path_.isEmpty()) return;
    QDir().mkpath(QFileInfo(path_).absolutePath());
    if (std::isfinite(humidity) && !humidityColumn_) humidityColumn_ = addHumidityColumn();
    QFile f(path_);
    if (!f.open(QIODevice::Append)) return;
    if (f.size() == 0) f.write(QByteArray(kLogHead) + (humidityColumn_ ? kLogHumidity : "") + '\n');
    f.write(QDateTime::fromMSecsSinceEpoch(ms).toUTC().toString(Qt::ISODate).toLatin1() + ',' + QByteArray::number(c, 'f', 2) +
            (atCell ? ",cell," : ",room,") + name.toUtf8() + ',' + key.toUtf8() + ',' +
            (probes.size() > 0 ? QByteArray::number(probes[0]) : QByteArray()) + ',' +
            (probes.size() > 1 ? QByteArray::number(probes[1]) : QByteArray()) +
            (!humidityColumn_ ? QByteArray() : std::isfinite(humidity) ? ',' + QByteArray::number(humidity, 'f', 1) : QByteArray(",")) + '\n');
}
// a log begun without the column (by an older version, or before the sensor was there) gets it: its lines stay, with an
// empty last field. False: not possible now (open in another program); the log goes on without
bool TemperatureLog::addHumidityColumn() {
    QFile in(path_);
    if (!in.exists() || in.size() == 0) return true;
    if (!in.open(QIODevice::ReadOnly)) return false;
    QSaveFile out(path_);
    if (!out.open(QIODevice::WriteOnly)) return false;
    bool head = true;
    while (!in.atEnd()) {
        QByteArray l = in.readLine();
        while (l.endsWith('\n') || l.endsWith('\r')) l.chop(1);
        out.write(l + (head ? kLogHumidity : ",") + '\n');
        head = false;
    }
    in.close();
    return out.commit();
}
TemperatureLog::Series TemperatureLog::best(const QVector<double> &times, qint64 within) const { return pick(times, within, &Reading::c); }
TemperatureLog::Series TemperatureLog::humidity(const QVector<double> &times, qint64 within) const { return pick(times, within, &Reading::rh); }
TemperatureLog::Series TemperatureLog::pick(const QVector<double> &times, qint64 within, double Reading::*value) const {
    std::lock_guard<std::mutex> g(mx_);
    Series best;
    for (auto s = sensors_.cbegin(); s != sensors_.cend(); ++s) {
        const QVector<Reading> &v = s->v;
        Series one;
        one.key = s.key(), one.name = s->name;
        one.celsius.reserve(times.size());
        qint64 end = std::numeric_limits<qint64>::min();
        for (const double time : times) {
            const Reading *r = nullptr;
            if (std::isfinite(time) && std::none_of(s->twice.begin(), s->twice.end(), [&](const auto &x) { return time >= x.first - within && time <= x.second + within; })) {
                const qint64 ms = qint64(time);
                const auto it = std::lower_bound(v.begin(), v.end(), ms, [](const Reading &a, qint64 t) { return a.ms < t; });
                if (it != v.end() && it->ms - ms <= within) r = &*it;
                if (it != v.begin() && ms - (it - 1)->ms <= within && (!r || ms - (it - 1)->ms <= r->ms - ms)) r = &*(it - 1);
            }
            one.celsius << (r ? r->*value : NAN);
            if (std::isfinite(one.celsius.last())) ++one.found, end = std::max(end, qint64(time));
        }
        for (auto it = v.end(); one.found && it != v.begin();)
            if ((--it)->ms <= end + within) {
                one.atCell = it->atCell;
                break;
            }
        if (one.found && (!best.found || (one.atCell != best.atCell ? one.atCell : one.found > best.found))) best = one;
    }
    return best;
}
bool TemperatureLog::isEmpty() const {
    std::lock_guard<std::mutex> g(mx_);
    return sensors_.isEmpty();
}

}  // namespace echem
