#pragma once
// USB thermometers (USB 0c45:7401, 7402, 7403), read by a thread of its own: no caller ever waits for a sensor, and one
// that hangs or is pulled out only means that there is no temperature. Several sensors are read in turn.
// Protocol: two HID interfaces, a keyboard (never opened) and a command interface; the output report
// 01 80 33 01 00 00 00 00 is answered by 8 bytes with the temperature big-endian in bytes 2-3 (1/256 °C; 7402: 1/100 °C).
// A thermocouple reader (7403) has its own temperature there, the box's (cold junction): never the cell's. Its two probe
// inputs are in bytes 4-5 and 6-7 (probeCelsius()), a correction for them in the reply to 01 82 77 01 00 00 00 00. Each input
// with a probe is a sensor of its own, at the cell unless set otherwise.
#include <QByteArray>
#include <QHash>
#include <QMap>
#include <QString>
#include <QVector>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <mutex>

namespace echem {

struct ThermoInfo {
    QString key;        // model and USB port, "7401@1-7.2": name and offset are kept by it
    QString path;       // what the system opens
    QString product;    // the product string (may be empty)
    int pid = 0;
    int input = 0;         // 1, 2: a thermocouple reader's probe; 0: the device's own temperature
    bool command = true;   // the command interface; the stick's other one is a keyboard
    QString about;      // what tells the two apart, in words
    QString model() const;
    // its reading is that of the box itself: always in the room, whatever was set
    bool internal() const { return pid == 0x7403 && !input; }
    ThermoInfo probe(int n) const;   // that of its input n, with a key of its own ("7403@1-7.2#1")
    QString port() const { return key.section(QLatin1Char('@'), 1).section(QLatin1Char('#'), 0, 0); }
};

// °C from a reply; NaN: too short, or outside -40 to 125 °C
double decodeThermometer(int pid, const QByteArray &reply);
double decodeHumidity(int pid, const QByteArray &reply);   // %RH (0c45:7402); NaN: a sensor without it
// a thermocouple reader's probe inputs, as sent; empty: the device has none
QVector<int> probeValues(int pid, const QByteArray &reply);
// °C of a probe input (0, 1) from its value as sent and the reader's correction. The ONE place for the scale; for the second
// input it is an assumption. NaN: no probe connected, or outside the range, which begins above 0 °C
double probeCelsius(int input, int value, double correction = 0);
// °C, from the reply to ThermoPort::askCorrection(); 0: none, or not of the usual form
double probeCorrection(int pid, const QByteArray &reply);
// the USB numbers are also those of foot pedals, which take settings by the same first bytes: only a device whose
// product name is a known sensor's (TEMPer..., TEMPerHUM..., TH1000iso...) is ever opened
bool isThermometer(int pid, const QString &product);
inline bool isThermometer(const ThermoInfo &s) { return s.command && isThermometer(s.pid, s.product); }

class ThermoPort {
public:
    virtual ~ThermoPort() = default;
    // the reply to a reading (without a report number); empty: none. Returns soon after stop is set
    virtual QByteArray ask(const std::atomic_bool &stop) = 0;
    // likewise the reply with a thermocouple reader's correction
    virtual QByteArray askCorrection(const std::atomic_bool &) { return {}; }
};
class ThermoBackend {
public:
    virtual ~ThermoBackend() = default;
    virtual QVector<ThermoInfo> list() = 0;   // every interface with one of the USB numbers: isThermometer() chooses
    // refuses what is not isThermometer()
    virtual std::unique_ptr<ThermoPort> open(const ThermoInfo &s, QString *error) = 0;
};
std::shared_ptr<ThermoBackend> usbThermometers();          // hidraw, hid.dll, IOKit
std::shared_ptr<ThermoBackend> simulatedThermometer();     // 23.4 °C, moving by a few tenths

struct ThermoConfig {   // set once by the user, kept by ThermoInfo::key
    QString name;
    double offset = 0;    // °C, added to every reading
    bool atCell = false;  // the place: at the cell (in its chamber), or in the room (without a ThermoConfig a probe is at the cell)
    bool used = true;
};
struct ThermoReading {
    ThermoInfo info;
    QString name;             // the user's, else the model
    bool atCell = false, used = true;
    double celsius = NAN;     // the latest value with the offset; NaN: none, or older than 30 s
    double humidity = NAN;    // %RH, where the sensor has it
    QVector<int> probes;      // probeValues() of the same reply (empty with celsius NaN)
    qint64 atMs = 0;          // when it was read (ms since 1970, UTC)
    QString error;            // why the sensor could not be opened
};

class Thermometer {
public:
    explicit Thermometer(std::shared_ptr<ThermoBackend> backend, int intervalMs = 5000);
    ~Thermometer();           // does not wait for a hanging sensor: its thread ends by itself
    void configure(const QHash<QString, ThermoConfig> &c);   // by key
    // called from the thread with every value: ms since 1970, °C (set before the first reading: start())
    void start(std::function<void(qint64, const ThermoReading &)> onValue = {});
    // the sensors now, a thermocouple reader's probes from their first value on (pulled out: NaN): those at the cell first, then those in the room (a reader's own temperature last), then those not used
    QVector<ThermoReading> readings() const;

    struct Shared;
private:
    std::shared_ptr<Shared> s_;
};

// readings with their times, for putting them to records afterwards; used from several threads
class TemperatureLog {
public:
    // path: also kept in this CSV file (empty: in memory only); its earlier readings are read back
    explicit TemperatureLog(const QString &path = QString());
    // key: the sensor (ThermoInfo::key); name: the user's
    void add(qint64 ms, double c, const QString &key = QString(), bool atCell = false, const QString &name = QString(),
             const QVector<int> &probes = {}, double humidity = NAN);   // humidity: %RH, of a sensor that has it
    struct Series {   // one sensor's
        QString key, name;
        bool atCell = false;
        QVector<double> celsius;   // one per time asked for; NaN: no reading near it (humidity(): %RH here)
        int found = 0;             // how many have one
    };
    // One sensor for a whole test, never two mixed: for these times (ms, NaN: not known) the nearest readings of the one
    // at the cell, else of one in the room; of several the one with most of them. Its place: that of the
    // last reading until then, so that a corrected place counts for all of a running test. found 0: none
    Series best(const QVector<double> &times, qint64 within = 60000) const;
    // the relative humidity (%RH) likewise, whichever sensor has it: not always the one of best()
    Series humidity(const QVector<double> &times, qint64 within = 60000) const;
    bool isEmpty() const;

private:
    struct Reading { qint64 ms = 0; double c = NAN; bool atCell = false; double rh = NAN; };
    struct Sensor {
        QString name;
        QVector<Reading> v;                       // by time
        qint64 last = 0;                          // the latest one added
        QVector<QPair<qint64, qint64>> twice;     // the computer's clock was set back: these times came twice, none counts
        void came(qint64 ms) { if (ms < last - 60000) twice << qMakePair(ms, last); last = ms; }
    };
    mutable std::mutex mx_;
    QMap<QString, Sensor> sensors_;   // by key
    QString path_;
    bool humidityColumn_ = false;     // the file has it (only once a sensor has given one)
    bool addHumidityColumn();
    Series pick(const QVector<double> &times, qint64 within, double Reading::*value) const;
};

}  // namespace echem
