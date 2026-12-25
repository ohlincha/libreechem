#pragma once
// Listening to a Neware cycler and its BTS software on the network: the cycler unit pushes its channels' status and
// data records over TCP (the unit connects to the BTS PC, port 8001). This decoder only reads what was captured; it
// never sends anything. The frame format and the record layouts are described in protocols/neware-bts.md.
//
// Feed it TCP segments (both directions, any order; retransmissions and lost packets are handled) and read back the
// channels' state and, per test, a growing CyclerData in the same form the file readers give.
#include "core/thermometer.h"
#include "core/cycleplan.h"
#include "core/cycler.h"
#include "core/pcapfile.h"

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QMap>
#include <QString>
#include <QVector>
#include <map>
#include <optional>
#include <tuple>

namespace echem {

// ---- TCP reassembly (one direction of one connection) ----
class TcpStream {
public:
    // a segment as captured; returns the bytes now in order (empty if none). *hole is set when bytes were given up
    // as lost before these (the caller resynchronises its framing)
    QByteArray add(quint32 seq, quint8 flags, const QByteArray &payload, bool *hole, double now = 0);
    QByteArray flush(double now, bool force, bool *hole);
    bool gapAcknowledged(quint32 ack) const;
    qint64 lostBytes() const { return lost_; }
    int holes() const { return holes_; }
    qint64 pendingBytes() const { return pendingBytes_; }

private:
    qint64 unwrap(quint32 seq) const { return nextPos_ + qint32(seq - nextSeq_); }
    bool started_ = false;
    double pendingSince_ = 0;
    quint32 nextSeq_ = 0;   // sequence number of the next byte expected
    qint64 nextPos_ = 0;    // its position in the stream
    std::map<qint64, QByteArray> pending_;   // out of order, by stream position
    qint64 pendingBytes_ = 0, lost_ = 0;
    int holes_ = 0;
};

// ---- frames: FF×8 | version | address | length u16 LE (whole frame) | type (2 bytes, big end first) | payload |
//      sum8 of the bytes from the version to the end of the payload | 0x5A ----
struct BtsFrame {
    quint8 version = 0;    // 0x25 and 0x18 seen (two firmware generations)
    quint8 addr = 0;       // sub-unit for status frames, 0xFE from the unit, 0 from the PC
    quint16 type = 0;      // e.g. 0x7F15; a one-byte type (15-byte frame) as 0xNN00
    QByteArray payload;
};
QByteArray makeBtsFrame(quint8 version, quint8 addr, quint16 type, const QByteArray &payload);

class BtsFramer {
public:
    void feed(const QByteArray &bytes);
    bool next(BtsFrame *out, bool resync = false);
    bool partial() const { return buf_.size() >= 12; }
    void reset();          // after lost bytes: drop the partial frame
    qint64 badFrames() const { return bad_; }
    qint64 skippedBytes() const { return skipped_; }

private:
    QByteArray buf_;
    qint64 bad_ = 0;
    qint64 skipped_ = 0;
};

// ---- the messages ----
enum BtsType : quint16 {
    BtsStatusA = 0x7F39,   // status of a sub-unit's channels (integer layout, 100-byte blocks)
    BtsRecordsA = 0x7F15,  // data records (integer layout, 94 bytes each)
    BtsStatusB = 0x7F4C,   // status (float layout, 101-byte blocks)
    BtsRecordsB = 0x7F4B,  // data records (float layout, 113 bytes after a 16-byte prefix)
    BtsHeartbeat = 0x7F41,
    BtsClock = 0x7F27,     // once a minute, a counter
    BtsPing30 = 0x3000,    // a 15-byte frame: one type byte (0x30), no payload; every 17 s
    BtsPlan = 0x7F4A,      // from the PC when a test starts: its schedule, under a one-time identifier
    BtsStart = 0x7F3A,     // from the PC right after: that identifier's channel and test ID
    BtsAck = 0xFF00        // from the PC: <type low byte> 80 <id u32>
};

// a channel's state as the status messages give it (Neware's work-state codes)
enum BtsState { BtsRunning = 16, BtsUserStop = 32, BtsProtection = 255 };
QString btsStateName(int state);

// one data record, in SI units (current positive = charge)
struct BtsRecord {
    int unit = 0, channel = 0;   // sub-unit (from 1) and channel within it (from 1)
    quint32 testId = 0, seq = 0; // the test and the record's sequence number in it (from 1)
    int cycle = 0;               // from 1
    int step = 0;                // step number in the schedule
    int stepCode = 0;            // Neware's step-type code (1 CC charge, 2 CC discharge, 4 rest, 7 CCCV charge, ...)
    double stepTime = 0, testTime = 0;   // s
    double v = 0, i = 0;                 // V, A
    double qCharge = 0, qDischarge = 0;  // Ah within the step
    double eCharge = 0, eDischarge = 0;  // Wh within the step
    QDateTime at;                        // the unit's clock (local time)
};
bool decodeRecordA(const char *b, int len, BtsRecord *r);   // 94 bytes
bool decodeRecordB(const char *b, int len, BtsRecord *r);   // 113 bytes
QByteArray encodeRecordA(const BtsRecord &r);               // for the simulated cycler and tests

// The schedule sent when a test is started (BtsPlan). Seen once (12-18, a six-step schedule), so every length, number
// and type is checked and anything else gives no schedule. *id: the 16 bytes BtsStart names again
CyclePlan decodeBtsPlan(const QByteArray &payload, QByteArray *id);
struct BtsStartInfo {
    QByteArray id;
    int unit = 0, channel = 0;
    quint32 testId = 0;
};
bool decodeBtsStart(const QByteArray &payload, BtsStartInfo *s);

// one channel's live status
struct BtsStatus {
    int unit = 0, channel = 0;
    quint32 testId = 0;
    int state = 0;
    int cycle = 0, step = 0, stepCode = 0;
    double stepTime = 0, testTime = 0, v = 0, i = 0;
    double qCharge = 0, qDischarge = 0, eCharge = 0, eDischarge = 0;
};
bool decodeStatusA(const char *b, int len, BtsStatus *s);   // 100 bytes
bool decodeStatusB(const char *b, int len, BtsStatus *s);   // 101 bytes
QByteArray encodeStatusA(const BtsStatus &s);

// ---- the listener: everything heard, per channel and per test ----
struct BtsChannelKey {
    quint32 ip = 0;              // the cycler unit's address
    int unit = 0, channel = 0;
    bool operator==(const BtsChannelKey &o) const { return ip == o.ip && unit == o.unit && channel == o.channel; }
    bool operator<(const BtsChannelKey &o) const {
        return ip != o.ip ? ip < o.ip : unit != o.unit ? unit < o.unit : channel < o.channel;
    }
};
struct BtsTestKey {
    BtsChannelKey ch;
    quint32 testId = 0;
    bool operator==(const BtsTestKey &o) const { return ch == o.ch && testId == o.testId; }
    bool operator<(const BtsTestKey &o) const { return ch == o.ch ? testId < o.testId : ch < o.ch; }
};
QString btsChannelName(const BtsChannelKey &k);   // "37-1-8": the unit's address (last number), sub-unit, channel
QString btsShortName(const BtsChannelKey &k, bool withUnit);   // as BTS shows it: "1-8"; "37-1-8" with several units
QString btsChannelLabel(const BtsChannelKey &k);  // "Unit 37 · channel 1-8", as the .ndax files name it

struct BtsChannelInfo {
    BtsChannelKey key;
    bool hasStatus = false;
    BtsStatus status;            // the latest status message
    double statusTime = 0;       // capture time of that message (s since 1970)
    quint32 testId = 0;          // the latest test seen (status or record)
    quint64 records = 0;             // records heard for that test
    QDateTime lastRecord;        // the unit's clock at the last record
    BtsStatus recordReading;    // latest record for the current test
    quint32 lastRecordSeq = 0;
    double lastRecordTime = 0;   // capture time of the last record
    double lastHeardTime = 0;    // includes retransmissions
    VoltageRange observedVoltage;
    // The end of a charge and of a discharge have been seen: only then is observedVoltage the range of the test, and not just what
    // came since the program began to listen
    bool chargeEnd = false, dischargeEnd = false;
    int direction = 0;   // of the last value: 1 charge, -1 discharge, 0 neither
    StepVoltageLimits voltageLimits;
    QString barcode;             // of the current test, from its file
    bool hasPlan = false;        // its schedule is known
    TimeLeft left;               // of the current test
    StepLeft stepLeft;           // of the running step
    int cyclesInTotal = 0;       // typed by the user (0: not known)
    double leftFrom = 0;         // capture time the estimate counts from
};

bool btsSeveralUnits(const QVector<BtsChannelInfo> &channels);   // more than one cycler unit among them

// what an overview tile shows for a channel: its state, grouped for colour
enum class BtsTile { Charge, Discharge, Cv, Rest, Stopped, Finished, Protected, Idle, NoData };
const BtsStatus *btsReading(const BtsChannelInfo &c);
BtsTile btsTile(const BtsChannelInfo &c);
QString btsTileName(BtsTile t);
// Fraction of the voltage span above its lower limit, or empty before a span is known.
std::optional<double> btsVoltageLevel(const BtsChannelInfo &c);
// no status or record heard for longer than `after` seconds, by the capture clock `now` (s since 1970)
bool btsStale(const BtsChannelInfo &c, double now, double after = 180);
double btsLastHeard(const BtsChannelInfo &c);
// How long the current test has run (s): the time in its latest record, else that of the status message, whose field is not sure
// (some units send no time there); NaN: not known
double btsTestSeconds(const BtsChannelInfo &c);
QString elapsedText(double seconds);   // "12 d 4 h", "5 h 20 min"; empty if not known
constexpr int kNewareEndStep = 6;   // step type "End": the schedule has finished

// records missing from a test: seq from..to (inclusive)
struct BtsGap {
    quint32 from = 0, to = 0;
    bool outsideWindow = false;
    bool beforeListening = false;   // before the first record heard (the test began earlier)
    double tBefore = 0, tAfter = 0; // test time (s) of the records either side (0: none)
};

struct BtsUnknown {
    quint8 version = 0;
    quint16 type = 0;
    int length = 0;
    bool fromPc = false;
    qint64 count = 0;
    double firstTime = 0;
};

struct BtsStats {
    qint64 packets = 0, frames = 0, records = 0, duplicates = 0;
    qint64 badFrames = 0, holes = 0, connections = 0;
    qint64 lostBytes = 0;
    double lastTime = 0;           // capture time of the last frame
    QVector<BtsUnknown> unknown;   // message types not decoded
};

class BtsListener {
public:
    explicit BtsListener(quint16 port = 8001) : port_(port) {}
    void add(const TcpSegment &s);           // any TCP segment; others than the port's are ignored
    void add(const CapturedPacket &p);
    void tick(double now);
    bool unfinished(const BtsTestKey &key) const;       // parses and adds
    QVector<BtsChannelInfo> channels() const;
    const BtsChannelInfo *channel(const BtsChannelKey &k) const;
    QVector<BtsTestKey> tests() const;
    // the test's records so far, sorted by sequence number; version() changes whenever they do
    // readings of a thermometer beside the cells, put to the records by time in data()
    void setTemperatures(std::shared_ptr<const TemperatureLog> log) { temperatures_ = std::move(log); }
    CyclerData data(const BtsTestKey &k) const;
    quint64 version(const BtsTestKey &k) const;
    QVector<BtsGap> gaps(const BtsTestKey &k) const;
    // a file of one of the tests heard (a Neware .ndax with the same test ID and channel): its records fill the gaps,
    // matched by sequence number. Returns false if the file belongs to no test heard.
    bool merge(const CyclerData &file, BtsTestKey *matched = nullptr);
    // the same for a file whose test is known (matched by the two functions below). byName: the test was named by
    // the file's own name (device_sub-unit_channel_test ID); then the file may end before the first record heard (BTS
    // adds records every 5 minutes), provided it ends before it in number and time
    bool mergeInto(const BtsTestKey &k, const CyclerData &file, bool byName = false);
    void forgetFile(const BtsTestKey &key, const QString &path);
    // the test heard with this sub-unit, channel and test ID (none if no test or more than one fits)
    std::optional<BtsTestKey> matchById(int unit, int channel, quint32 testId) const;
    // the one test whose records heard agree with the file's of the same number (voltage and current; at least three
    // agree, at most one in ten differs); none if no test or more than one fits
    std::optional<BtsTestKey> matchByContent(const CyclerData &file, int *agreeing = nullptr) const;
    void setVoltageLimits(const BtsTestKey &key, const StepVoltageLimits &limits);
    // the test's schedule: from its file, the message that started it, or set here (kept from an earlier session)
    void setPlan(const BtsTestKey &key, const CyclePlan &plan);
    CyclePlan plan(const BtsTestKey &key) const;
    void setCyclesInTotal(const BtsTestKey &key, int cycles);   // 0: not known
    QStringList mergedFiles(const BtsTestKey &k) const;
    BtsStats stats() const;
    // a test heard whose first records (from before listening began) are still missing
    bool historyMissing() const { return historyMissingFrom() >= 0; }
    // the earliest start (the unit's clock, ms since 1970 as local wall time; 0: not known) of the tests lacking their
    // first records; -1: none lacks them
    qint64 historyMissingFrom() const;
    bool unknownChanged() { const bool c = unknownChanged_; unknownChanged_ = false; return c; }

private:
    struct Row {
        int cycle = 0, step = 0;
        CycStep kind = CycStep::Other;
        double t = 0, stepT = 0, v = 0, i = 0, qc = 0, qd = 0, ec = 0, ed = 0;
        qint64 atMs = 0;   // the unit's clock, ms since 1970 (0: unknown); a file's record: moved to that clock
        double temp = std::nan("");   // °C, the file's own
        double heard = 0;     // capture time (0: from a file)
        QString source;
        bool fromFile = false;
    };
    struct Test {
        std::map<quint32, Row> rows;
        quint64 version = 0;
        QStringList files;
        QString metadataSource;
        quint32 firstHeard = 0;   // the first sequence number heard on the network
        // once BTS's own file is merged: cycles counted as in the file (a new cycle at a charge after a discharge),
        // not the unit's loop counter, for every row; the counting state at the last row for records heard after it
        bool fileCycles = false;
        int chgCycle = 1;
        bool chgFlag = false, chgPrevInc = false;
        quint32 chgLast = 0;
        quint64 heard = 0;            // records heard on the network (not from a file)
        bool finished = false, windowed = false;
        double last = 0;
        bool superseded = false;  // late records still belong to this test, but cannot select it again
        QString instrument;
        double activeMassG = 0;
        QString barcode;
        QDateTime fileStarted;
        StepVoltageLimits voltageLimits;
        // the steps run so far, kept up with the records (rebuilt after a merge or a late record)
        mutable QVector<StepRun> runs;
        mutable quint32 runsLast = 0;      // the last record in them
        mutable double runsStepT = 0;
        mutable bool runsStale = false;
        struct LeftAt {   // what the estimate below was made for
            int cycle, step, code;
            qint64 minute;
            quint64 runs;
            bool operator==(const LeftAt &o) const {
                return cycle == o.cycle && step == o.step && code == o.code && minute == o.minute && runs == o.runs;
            }
        };
        mutable std::optional<LeftAt> leftAt;
        mutable TimeLeft left;
        mutable StepLeft stepLeft;
        mutable quint64 runsVersion = 0;   // goes up with each new run and each rebuild
    };
    static void addRun(const Test &t, quint32 seq, const Row &row);
    static const QVector<StepRun> &runsOf(const Test &t);
    void fillTimeLeft(BtsChannelInfo &c) const;
    static void renumberCycles(Test &t);
    static void chgNext(Test &t, quint32 seq, Row &row);
    struct Conn {
        TcpStream tcp;
        BtsFramer framer;
        bool fromPc = false;
        std::optional<quint32> syn;
        double last = 0;
        double partialSince = -1;
        quint32 unitIp = 0;
    };
    void streamBytes(Conn &c, const QByteArray &bytes, bool hole, double now, bool resync = false);
    bool admit(const BtsTestKey &key, double now);
    void frame(const BtsFrame &f, const Conn &c, double time);
    void record(const BtsRecord &r, quint32 ip, double time);
    void status(const BtsStatus &s, quint32 ip, double time);
    void selectTest(BtsChannelInfo &channel, quint32 testId);
    void unknown(const BtsFrame &f, bool fromPc, double time);

    quint16 port_;
    std::map<std::tuple<quint32, quint16, quint32, quint16>, Conn> conns_;
    std::map<BtsChannelKey, BtsChannelInfo> channels_;
    std::map<BtsTestKey, Test> tests_;
    std::map<BtsTestKey, CyclePlan> plans_;
    std::map<BtsTestKey, int> totals_;
    std::map<std::pair<quint32, QByteArray>, CyclePlan> sentPlans_;   // (unit's address, identifier): waiting for their start
    std::shared_ptr<const TemperatureLog> temperatures_;
    // The clocks: a record carries the cycler's time and arrives by the computer's. Per cycler unit and hour of the
    // computer's clock the smallest arrival minus the cycler's time (ms): a record sent late only makes it larger.
    std::map<quint32, QMap<qint64, qint64>> clocks_;
    std::optional<qint64> delayAt(quint32 ip, qint64 hour) const;
    QVector<double> madeAt(quint32 ip, const Test &t) const;   // ms by the computer's clock, one per record; NaN: not certain
    BtsStats stats_;
    QMap<QString, BtsUnknown> unknown_;
    bool unknownChanged_ = false;
    double lastTick_ = 0;
    // records kept per test (about 200 bytes each): 11 days at one record a second, a year at one per 30 s; beyond it
    // the oldest go (marked as outside the window). Disk-backed storage for longer runs: later
    static constexpr size_t RowLimit = 1000000;
};

// ---- the simulated cycler: a capture of a unit with several channels running a simulated cell each, as the network
//      carries it (for working offline and for tests) ----
struct BtsSimOptions {
    int channels = 8;             // up to eight channels per sub-unit
    int cycles = 12;
    double recordEvery = 60;      // s between records
    double statusEvery = 60;      // s between status messages
    quint32 unitIp = 0xC0A80125;  // 192.168.1.37
    quint32 pcIp = 0xC0A801FA;    // 192.168.1.250
    double start = 0;             // capture time of the first packet (0: now minus the simulated span)
    double activeMassG = 0.008;   // mass assigned to each simulated cell for specific-capacity views
    int stopChannel = 1;          // this channel is stopped (0: none)
    int protectionChannel = 0;    // stops on protection after its first hour
    int sameTestChannel = 0;      // has the test number of the channel before it, as BTS gives them
    int silentChannel = 0;        // stops sending after its first hour
    BtsTestKey testKey(int channel) const;
};
QByteArray simulatedBtsCapture(const BtsSimOptions &o, StepVoltageLimits *limits = nullptr, CyclePlan *plan = nullptr);   // pcapng bytes

}  // namespace echem
