#include "core/g1010dev.h"
#include "core/traffic.h"

#include <QElapsedTimer>
#include <QThread>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QtEndian>
#include <cmath>
#include <complex>
#include <deque>

namespace echem {

using namespace g1010;

namespace {

// Measuring on the 1010E: on, after the 12-18 recording of the vendor software on the instrument
// matched our encoder (CA, open circuit, EIS, CV, constant current identical message for message). Only the message
// types seen from the vendor software are ever sent (confirmedCodes); linear sweeps and pulses stay refused.
constexpr bool MeasuringConfirmed = true;

// messages the vendor software was seen to send: the connect sequence, and the experiment messages once confirmed
const QSet<uint16_t> &connectCodes() {
    static const QSet<uint16_t> s = {0x036d, 0x0305, 0x0303, 0x039b, 0x03a1, 0x03ad, 0x0309, 0x0401, 0x049c, 0x0491,
                                     0x0450, 0x0452, 0x0481, 0x0485, 0x047b, 0x047d, 0x047f, 0x04dd};
    return s;
}

QString text(const QByteArray &b, int at, int n) {
    if (at >= b.size()) return {};
    QByteArray t = b.mid(at, n);
    const int z = int(t.indexOf('\0'));
    if (z >= 0) t.truncate(z);
    return QString::fromLatin1(t).trimmed();
}

class UsbTransport : public G1010Link::Transport {
public:
    bool open(QString *error) { return link_.open(0x0bd8, 0x0030, error); }
    bool write(const QByteArray &b, int timeoutMs, QString *error) override { return link_.write(b, timeoutMs, error); }
    QByteArray read(int timeoutMs, QString *error) override { return link_.read(4096, timeoutMs, error); }

private:
    UsbLink link_;
};

}  // namespace

G1010Link::G1010Link(std::unique_ptr<Transport> t) : t_(std::move(t)) {
    const QString path = qEnvironmentVariable("LIBREECHEM_1010E_LOG");
    if (!path.isEmpty()) {
        log_ = std::make_unique<QFile>(path);
        if (!log_->open(QIODevice::Append | QIODevice::Text)) log_.reset();
        logClock_.start();
    }
}

void G1010Link::logBytes(char dir, const QByteArray &b) {
    if (b.isEmpty()) return;
    traffic(dir, QStringLiteral("%1 bytes: %2").arg(b.size()).arg(QString::fromLatin1(b.left(48).toHex(' ')) +
                                                                 (b.size() > 48 ? QStringLiteral(" …") : QString())));
    if (!log_) return;
    log_->write(QStringLiteral("%1 %2 %3\n").arg(logClock_.elapsed() / 1000.0, 0, 'f', 3).arg(QLatin1Char(dir))
                    .arg(QString::fromLatin1(b.toHex())).toLatin1());
    log_->flush();
}

bool G1010Link::allowed(uint16_t code) {
    return connectCodes().contains(code) ||
           (G1010Instrument::experimentsEnabled() && G1010Instrument::confirmedCodes().contains(code));
}

const QVector<QByteArray> &G1010Link::connectSequence() {
    static const QVector<QByteArray> s = [] {
        QVector<QByteArray> v;
        // Framework's connect on the real instrument (12-18 recording), byte for byte
        for (const char *hex : {"0c000101036d000000000000",
                                "10000101030500000100000000000000",
                                "10000101030500000200000000000001",
                                "0c0001010303000003000000",
                                "10000101039b00000400000000000004",
                                "0c0001010303000005000000",
                                "10000101039b00000600000000000004",
                                "0c00010103a1000007000000",
                                "10000101030500000800000000000002",
                                "10000101039b00000900000000000001",
                                "2400010103ad00000a0000004155544841555448535550504f5254000000000000000000",
                                "2400010103ad00000b000000415554484946433130313045000000000000000000000000",
                                "0d000101030900000c00000002",
                                "0c0002020401000000000000",
                                "0c000202049c000001000000",
                                "0c000202049c000002000000",
                                "2400010103ad00000d000000415554484946433130303054000000000000000000000000",
                                "2400010103ad00000e000000415554484946433130313054000000000000000000000000",
                                "0c0002020491000003000000",
                                "0c0002020450000000000000",
                                "0a000202045200000001",
                                "0c0002020450000000000000",
                                "0c0002020481000004000000",
                                "20000202048500000500000049525550544d494e000000000000000000000000",
                                "20000202048500000600000049454f4653540000000000000000000000000000",
                                "200002020485000007000000454c4f4653540000000000000000000000000000",
                                "2000020204850000080000005343414e4f465354000000000000000000000000",
                                "2000020204850000090000004444534f46535400000000000000000000000000",
                                "20000202048500000a000000424941534f465354000000000000000000000000",
                                "20000202048500000b0000005643484f46535400000000000000000000000000",
                                "20000202048500000c0000004943484f46535400000000000000000000000000",
                                "20000202048500000d0000005643484f46465345544f46535400000000000000",
                                "20000202048500000e0000004943484f46465345544f46535400000000000000",
                                "20000202048500000f0000004341424c45434150000000000000000000000000",
                                "2000020204850000100000004341424c45434150000000000000000000000001",
                                "2000020204850000110000004341424c45434150000000000000000000000002",
                                "2000020204850000120000004341424c45434150000000000000000000000003",
                                "2000020204850000130000004341424c45434150000000000000000000000004",
                                "2000020204850000140000004341424c45434150000000000000000000000005",
                                "2000020204850000150000004341424c45434150000000000000000000000006",
                                "2000020204850000160000004341424c45434150000000000000000000000007",
                                "2000020204850000170000004341424c45434150000000000000000000000008",
                                "2000020204850000180000004341424c45434150000000000000000000000009",
                                "2000020204850000190000004341424c4543415000000000000000000000000a",
                                "20000202048500001a0000004341424c4543415000000000000000000000000b",
                                "20000202048500001b0000004341424c4543415000000000000000000000000c",
                                "20000202048500001c0000004341424c4543415000000000000000000000000d",
                                "20000202048500001d0000004341424c4543415000000000000000000000000e",
                                "20000202048500001e0000004341424c4543415000000000000000000000000f",
                                "20000202048500001f0000004d55584341424c45434150000000000000000000",
                                "2000020204850000200000004d55584341424c45434150000000000000000000",
                                "2000020204850000210000004d55584341424c45434150000000000000000001",
                                "2000020204850000220000004d55584341424c45434150000000000000000002",
                                "2000020204850000230000004d55584341424c45434150000000000000000003",
                                "2000020204850000240000004d55584341424c45434150000000000000000004",
                                "2000020204850000250000004d55584341424c45434150000000000000000005",
                                "2000020204850000260000004d55584341424c45434150000000000000000006",
                                "2000020204850000270000004943484745525200000000000000000000000000",
                                "2000020204850000280000005643484745525200000000000000000000000000",
                                "200002020485000029000000494552414e474552455300000000000000000000",
                                "20000202048500002a0000004943484f46465345544745525200000000000000",
                                "20000202048500002b0000005643484f46465345544745525200000000000000",
                                "20000202048500002c0000005254444745525200000000000000000000000000",
                                "20000202048500002d0000005254444f46535400000000000000000000000000",
                                "20000202048500002e0000005343414e47455252000000000000000000000000",
                                "20000202048500002f0000004249415347455252000000000000000000000000",
                                "200002020485000030000000454c42415345414343414c000000000000000000",
                                "20000202048500003100000049434846494c54414343414c0000000000000000",
                                "20000202048500003200000049434846494c54414343414c0000000000000001",
                                "20000202048500003300000049434846494c54414343414c0000000000000002",
                                "20000202048500003400000049434846494c54414343414c0000000000000003",
                                "20000202048500003500000049434846494c54414343414c0000000000000004",
                                "20000202048500003600000056434846494c54414343414c0000000000000000",
                                "20000202048500003700000056434846494c54414343414c0000000000000001",
                                "20000202048500003800000056434846494c54414343414c0000000000000002",
                                "20000202048500003900000056434846494c54414343414c0000000000000003",
                                "20000202048500003a00000056434846494c54414343414c0000000000000004",
                                "20000202048500003b00000049434852414e4745414343414c00000000000000",
                                "20000202048500003c00000049434852414e4745414343414c00000000000001",
                                "20000202048500003d00000049434852414e4745414343414c00000000000002",
                                "20000202048500003e00000056434852414e4745414343414c00000000000000",
                                "20000202048500003f00000056434852414e4745414343414c00000000000001",
                                "20000202048500004000000056434852414e4745414343414c00000000000002",
                                "20000202048500004100000056434852414e4745414343414c00000000000003",
                                "0a000202045200000001",
                                "0c0002020450000000000000",
                                "0c000202047d000000000000",
                                "14000202047f0000000000000000000000000000",
                                "0c000202047b000000000000",
                                "2400010103ad00000f0000004155544841555448535550504f5254000000000000000000",
                                "2400010103ad000010000000415554484946433130313045000000000000000000000000",
                                "1000020204dd00000000000000000000"})
            v << QByteArray::fromHex(hex);
        return v;
    }();
    return s;
}

bool G1010Link::request(uint8_t tag, uint16_t code, const QByteArray &params, Message *answer, int timeoutMs, QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    const uint32_t id = nextId_.value(tag, 0);
    QByteArray frame = g1010::request(tag, code, params);
    setRequestId(frame, id);
    return exchange(frame, tag, code, id, true, answer, timeoutMs, error);
}

bool G1010Link::send(QByteArray frame, Message *answer, int timeoutMs, QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    if (frame.size() < 8) {
        *error = QStringLiteral("Message too short.");
        return false;
    }
    const uint8_t tag = uint8_t(frame[2]);
    const uint16_t code = getShort(frame, 4);
    const bool wait = isRequest(frame);
    uint32_t id = 0;
    if (wait) {
        // a new object's id count starts at 0 (the create request itself counts on tag 1)
        id = nextId_.value(tag, 0);
        setRequestId(frame, id);
    }
    if (stop_ && *stop_) return false;   // a stop wins: nothing more is set up
    // before its answer: a stop may leave without it, and the object is still released with the right ids
    if (wait && tag == g1010::TagSystem && frame.size() >= 13 && (code & 0xff00) == 0x0300 && code >= 0x0311)
        nextId_[uint8_t(frame[12])] = 0;
    return exchange(frame, tag, code, id, wait, answer, timeoutMs, error);
}

bool G1010Link::exchange(const QByteArray &frame, uint8_t tag, uint16_t code, uint32_t id, bool wait, Message *answer,
                         int timeoutMs, QString *error) {
    const QString refused = QStringLiteral("Message %1 is not sent to the instrument.").arg(code, 4, 16, QLatin1Char('0'));
    if (!allowed(code)) {
        *error = refused;
        return false;
    }
    if (frame.isEmpty()) {
        *error = QStringLiteral("Message %1 is too long to send.").arg(code, 4, 16, QLatin1Char('0'));
        return false;
    }
    if (!G1010Instrument::experimentsEnabled()) {
        const QVector<QByteArray> &seq = connectSequence();
        if (step_ >= seq.size() || frame != seq[step_]) {
            *error = refused;
            return false;
        }
    }
    logBytes('>', frame);
    if (!t_->write(frame, timeoutMs, error)) return false;
    if (wait) nextId_[tag] = id + 1;
    ++step_;
    if (!wait) return true;
    // the answer, if it is already buffered; everything else goes to the unsolicited messages
    auto drain = [&]() {
        Message m;
        while (reader_.next(&m)) {
            if (m.tag == tag && m.code == code + 1 && m.bytes.size() >= 12 &&
                qFromLittleEndian<uint32_t>(m.bytes.constData() + 8) == id) {
                if (m.bytes.size() < 16 || getUInt(m.bytes, 12) != 0) {
                    *error = QStringLiteral("Instrument rejected command %1.").arg(code, 4, 16, QLatin1Char('0'));
                    return true;
                }
                if (answer) *answer = m;
                return true;
            }
            if (discard_) continue;   // switching the cell off: the data still streaming in is not wanted
            if (unsolicited_.size() >= 8192) {
                *error = QStringLiteral("Too many pending instrument messages.");
                return true;
            }
            unsolicited_ << m;
        }
        return false;
    };
    QElapsedTimer clock;
    clock.start();
    if (drain()) return error->isEmpty();
    qint64 stopSeen = -1;
    while (clock.elapsed() < timeoutMs) {
        if (stop_ && *stop_) {
            if (stopSeen < 0) stopSeen = clock.elapsed();
            if (clock.elapsed() - stopSeen > kStopGraceMs) return false;
        }
        const QByteArray b = t_->read(50, error);
        if (!error->isEmpty()) return false;
        logBytes('<', b);
        reader_.feed(b);
        if (drain()) return error->isEmpty();   // before the clock is checked: an answer on the last read still counts
    }
    *error = QStringLiteral("The instrument did not answer.");
    return false;
}

bool G1010Link::poll(int timeoutMs, QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    const QByteArray b = t_->read(timeoutMs, error);
    if (!error->isEmpty()) return false;
    logBytes('<', b);
    reader_.feed(b);
    Message m;
    while (reader_.next(&m)) {
        if (unsolicited_.size() >= 8192) {
            *error = QStringLiteral("Too many pending instrument messages.");
            return false;
        }
        unsolicited_ << m;
    }
    return true;
}

QVector<Message> G1010Link::takeUnsolicited() {
    QVector<Message> m;
    m.swap(unsolicited_);
    return m;
}

bool G1010Instrument::connectUsb(QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    auto t = std::make_unique<UsbTransport>();
    if (!t->open(error)) return false;
    return connectOver(std::move(t), error);
}

bool G1010Instrument::connectOver(std::unique_ptr<G1010Link::Transport> t, QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    link_ = std::make_unique<G1010Link>(std::move(t));
    id_ = {};
    link_->setDiscardUnsolicited(true);   // a run left behind may still be sending data: not wanted, and never in the way of the cell-off below
    const bool known = handshake(error);
    link_->setDiscardUnsolicited(false);
    if (!known) return false;
    loadIeTable();
    // after a run whose cell-off was not confirmed (also in an earlier session, or before the program was closed):
    // switch it off again; runs stay blocked until that is confirmed
    cellOffUnconfirmed_ |= QSettings().value(cellStateKey(), false).toBool();
    if (cellOffUnconfirmed_ && experimentsEnabled()) {
        QString why;
        cellOffUnconfirmed_ = !switchCellOff(&why);
        rememberCellState(cellOffUnconfirmed_);
    }
    return true;
}

namespace {
QString runLock(const QString &serial) {
    // in memory on Linux (a lock on a busy disk would hold up every step); gone after a restart, as the program is
    QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty() || !QFileInfo(dir).isWritable()) dir = QDir::tempPath();
    return QDir(dir).filePath(QStringLiteral("libreechem-g1010-%1.lock").arg(serial));
}
}  // namespace

QString G1010Instrument::cellStateKey() const {
    return QStringLiteral("g1010/%1/cellOffUnconfirmed").arg(id_.serial.isEmpty() ? QStringLiteral("unknown") : id_.serial);
}

bool G1010Instrument::cellLeftOn() {
    QSettings st;
    st.beginGroup(QStringLiteral("g1010"));
    for (const QString &serial : st.childGroups())
        if (st.value(serial + QStringLiteral("/cellOffUnconfirmed"), false).toBool()) {
            QLockFile run(runLock(serial));
            run.setStaleLockTime(0);   // stale only when its program is gone, however long the run
            if (run.tryLock(0) || run.error() != QLockFile::LockFailedError) return true;   // (released again here)
        }
    return false;
}

void G1010Instrument::rememberCellState(bool unknown) {
    QSettings st;
    if (unknown) st.setValue(cellStateKey(), true);
    else st.remove(cellStateKey());
    st.sync();
}

// the connect sequence, message for message as Framework sends it on finding the instrument (12-18 recording)
bool G1010Instrument::handshake(QString *error) {
    // the identification record (0x0305's answer) as far as its last field, the instrument's name
    constexpr int IdRecordSize = 0x3e;
    G1010Identity id;
    QStringList versions;
    Calibration cal;
    AcCalibration ac;
    bool haveCal = false;
    for (const QByteArray &f : connectFrames()) {
        Message a;
        if (!link_->send(f, &a, 5000, error)) return false;
        if (!isRequest(f)) continue;
        const uint16_t code = getShort(f, 4);
        if (code == 0x0305) {
            if (a.bytes.size() < IdRecordSize) {
                *error = QStringLiteral("The instrument's identification was incomplete.");
                return false;
            }
            const int32_t section = getInt(f, 12);
            if (section == 1) {
                id.model = getShort(a.bytes, 0x10);
                id.serial = text(a.bytes, 0x1c, 10);
                id.name = text(a.bytes, 0x2e, 16);
            }
            if (section < 2) versions << text(a.bytes, 0x27, 6);
        } else if (code == 0x0303) {
            const QString v = text(a.bytes, 0x10, 6);
            if (!versions.contains(v)) versions << v;
        } else if (code == 0x0491) {
            haveCal = calibrationFromAnswer(a.bytes, &cal) && cal.valid();
            if (!haveCal) {
                *error = QStringLiteral("Invalid instrument calibration.");
                return false;
            }
        } else if (code == 0x0485)
            keepCalibKey(f, a.bytes, &ac);
    }
    cal.model = id.model;
    versions.removeAll(QString());
    id.versions = versions.join(QStringLiteral(" · "));
    if (!id.valid() || !haveCal) {
        *error = QStringLiteral("The instrument did not identify itself.");
        return false;
    }
    id_ = id;   // published only once the whole sequence has gone through
    cal_ = cal;
    ac_ = ac;
    ctrlMode_ = -1;   // a new connection: the control mode is sent with the first run
    return true;
}

QString G1010Instrument::name() const {
    QString n = QStringLiteral("Interface 1010E");
    if (!id_.serial.isEmpty()) n += QStringLiteral(" #") + id_.serial;
    return n;
}

bool G1010Instrument::experimentsEnabled() {
    return MeasuringConfirmed || qEnvironmentVariable("LIBREECHEM_1010E_TRIAL") == QLatin1String("1");
}

bool G1010Instrument::planConfirmed(const Plan &p) {
    const QSet<uint16_t> &ok = confirmedCodes();
    for (const auto *v : {&p.setup, &p.start, &p.stop, &p.teardown, &p.stopDone, &p.teardownDone, &p.preStart, &p.preAfter,
                          &p.eocEnd})
        for (const QByteArray &f : *v)
            if (f.size() < 6 || !ok.contains(getShort(f, 4))) return false;
    return true;
}

const QSet<uint16_t> &G1010Instrument::confirmedCodes() {
    // the experiment messages Framework sent to the real instrument (12-18 recording: CA, open circuit, EIS, CP, CV);
    // the linear-sweep messages (0x0311/13, 0x0345/47, 0x034d/4f, 0x0b02, 0x1b01, 0x1d01) were not among them
    static const QSet<uint16_t> s = {
        0x0319, 0x031b, 0x0325, 0x0327, 0x032d, 0x032f, 0x0335, 0x0337, 0x0349, 0x034b, 0x0359, 0x035b, 0x03ad, 0x040d,
        0x0411, 0x0415, 0x0419, 0x041b, 0x041d, 0x0421, 0x0423, 0x0425, 0x0427, 0x042b, 0x042d, 0x042f, 0x0431, 0x0433,
        0x0437, 0x043b, 0x0442, 0x0444, 0x0446, 0x0448, 0x044a, 0x0450, 0x0454, 0x0456, 0x045a, 0x045e, 0x0469, 0x0471,
        0x0477, 0x048b, 0x0499, 0x049c, 0x04a0, 0x04c2, 0x04c6, 0x0501, 0x0502, 0x0503, 0x0504, 0x050c, 0x0511, 0x0601,
        0x0602, 0x0802, 0x0902, 0x0d02, 0x0d04, 0x1202, 0x1801, 0x1901,
        0x0321, 0x0323, 0x0351, 0x0353, 0x1302, 0x1e01};
    return s;
}

bool G1010Instrument::run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint,
                          const std::atomic_bool &stop, QString *error) {
    QString local;
    if (!error) error = &local;
    error->clear();
    if (cellOffUnconfirmed_) {
        *error = QStringLiteral("The cell was not confirmed off after the last run: reconnect the instrument.");
        return false;
    }
    if (!experimentsEnabled()) {
        *error = QStringLiteral("Measurements on the Interface 1010E are not available in this version.");
        return false;
    }
    if (!link_ || !id_.valid()) {
        *error = QStringLiteral("The instrument is not connected.");
        return false;
    }
    Plan p;
    PlanOptions po;
    po.ctrlModeNow = ctrlMode_;   // 0x040d only when the mode changes (always on the first run after connecting)
    if (ac_.ieResRead) po.ieRes = ac_.ieRes;
    if (!planStep(s, ocp, cal_, po, &p, error)) return false;
    p.eisForceRange = calibratingRange_;
    if (!planConfirmed(p)) {
        *error = QStringLiteral("This technique is not yet available on the Interface 1010E.");
        return false;
    }
    if (stop) return false;
    // from here on every path ends with the cell off: the setup (which may switch the cell on) is inside the guard
    cellOffUnconfirmed_ = true;
    running_ = std::make_unique<QLockFile>(runLock(id_.serial.isEmpty() ? QStringLiteral("unknown") : id_.serial));
    running_->setStaleLockTime(0);
    running_->tryLock(0);
    rememberCellState(true);
    bool ok = true, done = false;
    link_->setStop(&stop);
    try {
        ctrlMode_ = -1;
        for (const QByteArray &f : p.setup)
            if (stop || !(ok = link_->send(f, nullptr, 5000, error))) break;
        if (ok && !stop) ctrlMode_ = p.ctrlMode;
        if (ok && !stop) ok = p.eis ? runEis(&p, s, onPoint, stop, error) : runDtaq(p, s, onPoint, stop, &done, error);
    } catch (...) {   // whatever happened while measuring, the cell is switched off below
        ok = false;
        *error = QStringLiteral("The run failed.");
    }
    link_->setStop(nullptr);
    // the cell off first, on every path (also after a fault or a lost USB link), and confirmed; then the vendor's stop
    // and teardown without their own cell-off. An unconfirmed cell-off blocks every further run until reconnected
    QString offError;
    bool off = false;
    try {
        off = switchCellOff(&offError);
    } catch (...) {
        offError = QStringLiteral("no answer");
    }
    cellOffUnconfirmed_ = !off;
    rememberCellState(!off);
    running_.reset();
    // every stop and release is tried (one refused, e.g. an object never created, does not keep the others from
    // being released); two failures in a row mean the link is gone
    QString e2;
    int failures = 0;
    for (const QByteArray &f : (done ? p.stopDone : p.stop) + (done ? p.teardownDone : p.teardown)) {
        if (getShort(f, 4) == Cell) continue;
        if (link_->send(f, nullptr, 1000, &e2) || e2.startsWith(QLatin1String("Instrument rejected"))) failures = 0;
        else if (++failures >= 2) break;
    }
    if (!off) {
        *error = (error->isEmpty() ? QString() : *error + QLatin1Char(' ')) +
                 QStringLiteral("The cell could not be confirmed off (%1): switch it off at the instrument and reconnect.").arg(offError);
        return false;
    }
    if (ok && stop) error->clear();
    return ok && !stop;
}

// The cell-off order has no answer of its own. A request sent after it on the same pipe is answered only once the
// order before it has been taken (the instrument handles its messages in turn), so that answer confirms the cell-off.
// (Untested on the instrument: measuring stays locked until a recording confirms the messages.)
bool G1010Instrument::switchCellOff(QString *why) {
    why->clear();
    if (!link_) {
        *why = QStringLiteral("not connected");
        return false;
    }
    Message a;
    // data still streaming in (a fast acquisition not yet stopped) is dropped while waiting, so it cannot fill the
    // queue and make a confirmed cell-off look unconfirmed
    link_->takeUnsolicited();
    link_->setDiscardUnsolicited(true);
    bool ok = false;
    for (int k = 0; k < 2 && !ok; ++k)   // one lost message must not leave the cell on: ordered again
        ok = link_->send(pstatInt(Cell, CellOff), nullptr, 1000, why) && link_->request(TagPstat, 0x049c, {}, &a, 2000, why);
    link_->setDiscardUnsolicited(false);
    return ok;
}

bool G1010Instrument::runDtaq(Plan &p, const Step &s, const std::function<void(const Point &)> &onPoint,
                              const std::atomic_bool &stop, bool *done, QString *error) {
    *done = false;
    link_->takeUnsolicited();
    if (!p.preStart.isEmpty()) {
        // Framework's autorange acquisition first (ten points), ended by the instrument; then its release and the
        // cell for the main acquisition
        // while the range check runs, a stop or fault also stops and releases it (after the cell-off, in run())
        const QVector<QByteArray> stopWas = p.stop, teardownWas = p.teardown;
        p.stop = QVector<QByteArray>{dtaqStop(p.preTag)} + stopWas;
        p.teardown = QVector<QByteArray>{order(TagPstat, 0x0471), detachDtaq(p.preTag), destroy(MakeReadz, p.preTag)} + teardownWas;
        for (const QByteArray &f : p.preStart)
            if (!link_->send(f, nullptr, 2000, error)) return false;
        QElapsedTimer pre;
        pre.start();
        bool ended = false;
        while (!ended && !stop) {
            if (!link_->poll(50, error)) return false;
            for (const Message &m : link_->takeUnsolicited())
                if (m.tag == p.preTag && m.code == 0x050a) ended = true;
            if (!ended && pre.elapsed() > 30000) {
                *error = QStringLiteral("The instrument did not finish its range check.");
                return false;
            }
        }
        if (stop) return true;
        for (const QByteArray &f : p.preAfter)
            if (!link_->send(f, nullptr, 2000, error)) return false;
        p.stop = stopWas, p.teardown = teardownWas;   // released: the main acquisition's own stop from here on
    }
    for (const QByteArray &f : p.start)
        if (!link_->send(f, nullptr, 2000, error)) return false;
    // the step ends with its last point (counted, or by its length in time), or when stopped
    double expectedS = 0;
    if (p.expectedPoints) expectedS = p.expectedPoints * double(p.period);
    else if (s.kind == Technique::Sweep) {
        double path = std::fabs(s.v1 - s.vInit);
        if (!s.lsv) path = (std::fabs(s.v1 - s.vInit) + std::fabs(s.v2 - s.v1) + std::fabs(s.vFinal - s.v2)) +
                           (s.cycles - 1) * 2 * std::fabs(s.v2 - s.v1);
        expectedS = path / s.rate;
    }
    const double quietS = std::max(3.0, 5.0 * p.period);
    QElapsedTimer clock, quiet;
    clock.start();
    quiet.start();
    uint32_t got = 0, lastIndex = 0;
    double lastTime = -1;
    bool result = true, settled = false;
    std::deque<std::pair<double, double>> recent;   // open circuit: (t, V) over the last minute
    while (!stop) {
        if (!link_->poll(50, error)) {
            result = false;
            break;
        }
        for (const Message &m : link_->takeUnsolicited()) {
            if (m.tag == p.dtaqTag && m.code == 0x050a) *done = true;   // the instrument ended the acquisition
            DataPoint d;
            if (m.tag != p.dtaqTag || !parseDataPoint(m.bytes, &d)) continue;
            if (!std::isfinite(d.t) || !std::isfinite(d.vf) || !std::isfinite(d.im) ||
                d.t < 0 || (got && (d.index <= lastIndex || d.t <= lastTime))) continue;
            lastIndex = d.index;
            lastTime = d.t;
            Point pt;
            pt.t = s.t0 + d.t;   // a hold continued after a spectrum runs on from t0 (the instrument counts from 0)
            pt.v = d.vf;
            pt.i = d.im;
            pt.range = d.ieRange;
            pt.overload = d.overload != 0;
            if (s.kind == Technique::Sweep) pt.cycle = d.segment + 1;   // the instrument's curve, as the .DTA's CURVEn
            onPoint(pt);
            ++got;
            quiet.restart();
            if (s.kind == Technique::Ocp && s.settleMvPerMin > 0) {   // ends once the drift over a minute is small
                recent.push_back({pt.t, pt.v});
                while (recent.size() > 2 && recent.front().first < pt.t - 60) recent.pop_front();
                if (pt.t >= 60 && recent.back().first - recent.front().first >= 55 &&
                    std::fabs(recent.back().second - recent.front().second) * 1e3 /
                            ((recent.back().first - recent.front().first) / 60.0) < s.settleMvPerMin)
                    settled = true;
            }
        }
        if (*done || settled) break;
        // all points in: a moment for the instrument's own end (then the stop is the vendor's shorter one)
        if (p.expectedPoints && got >= p.expectedPoints && quiet.elapsed() > 2000) break;
        // a hard end (the step's length and a margin) and a progress one (no new point for a while)
        if (expectedS > 0 && clock.elapsed() / 1e3 > 1.02 * expectedS + quietS + 10) break;
        if (got > 0 && quiet.elapsed() / 1e3 > quietS) break;
        if (got == 0 && clock.elapsed() / 1e3 > 10 + 2 * double(p.period)) {
            *error = QStringLiteral("The instrument sent no points.");
            result = false;
            break;
        }
    }
    if (result && !stop && !settled && (!got || (p.expectedPoints ? got < p.expectedPoints : !*done))) {
        *error = QStringLiteral("Incomplete acquisition.");
        return false;
    }
    return result;
}

// one acquisition: send it, average the samples per index over the counted cycles (the first discarded), stop when
// Framework would (precision met after the minimum, or the maximum, or an over-range), then wait for its end
bool G1010Instrument::eisAcquisition(const QVector<QByteArray> &frames, uint8_t tag, double f, const EisChoice &ch,
                                     const std::atomic_bool &stop, EisResult *r, QString *error) {
    *r = EisResult();
    link_->takeUnsolicited();
    for (const QByteArray &m : frames)
        if (!link_->send(m, nullptr, 5000, error)) return false;
    const EisTiming e = eisTiming(f);
    const int n = e.perCycle;
    if (n <= 0) {
        *error = QStringLiteral("Invalid frequency.");
        return false;
    }
    const int rep = std::max(1, int(e.repeat));
    const int minC = (ch.cycMin + rep - 1) / rep, maxC = (ch.cycMax + rep - 1) / rep;
    std::vector<double> vs(n), is(n), vc(n), ic(n);
    int filled = 0, cycle = 0, counted = 0;
    uint16_t status = 0;
    bool stopping = false, ended = false;
    QElapsedTimer clock, quiet, sinceStop;
    clock.start();
    quiet.start();
    const double cycleS = 1.0 / e.frequency;
    while (!ended) {
        if (!link_->poll(50, error)) return false;
        for (const Message &m : link_->takeUnsolicited()) {
            if (m.tag != tag) continue;
            if (m.code == 0x050a) {
                ended = true;
                continue;
            }
            EisSample x;
            if (stopping || !parseEisSample(m.bytes, &x) || x.index >= n || x.index != filled) continue;
            if (!std::isfinite(x.v) || !std::isfinite(x.i)) {   // a damaged sample: this frequency is not trusted
                *error = QStringLiteral("The instrument sent an invalid sample at %1 Hz.").arg(f, 0, 'g', 4);
                return false;
            }
            quiet.restart();
            status |= getShort(m.bytes, 10);
            vc[x.index] = x.v;
            ic[x.index] = x.i;
            if (++filled < n) continue;
            filled = 0;
            if (cycle++ >= 1) {   // the first cycle settles
                for (int j = 0; j < n; ++j) vs[j] += vc[j], is[j] += ic[j];
                ++counted;
            }
            bool done = (status & 0x20) || (status & 0x0f);
            if (!done && counted >= maxC) done = true;
            if (!done && counted >= minC && counted > 0) {
                std::vector<double> vm(n), im(n);
                for (int j = 0; j < n; ++j) vm[j] = vs[j] / counted, im[j] = is[j] / counted;
                done = eisPrecise(vm, im, e, 0.001);
            }
            if (done && !stopping) {
                stopping = true;
                sinceStop.start();
                if (!link_->send(dtaqStop(tag), nullptr, 1000, error)) {
                    if (!stop || !error->isEmpty()) return false;
                    stopping = false;   // a stop came just now: sent below
                    break;
                }
            }
        }
        if (stop && !stopping) {
            stopping = true;
            link_->setStop(nullptr);   // this one is still sent, in the vendor's order
            sinceStop.start();
            if (!link_->send(dtaqStop(tag), nullptr, 1000, error)) return false;
        }
        // after the stop the instrument ends the acquisition at once; a user's stop never waits long for that (the
        // cell is switched off next), and a missing end is an error, not minutes of waiting at a low frequency
        if (!ended && stopping && sinceStop.elapsed() > 3000) {
            if (stop) {
                r->valid = false;
                return true;
            }
            *error = QStringLiteral("The instrument did not end the acquisition at %1 Hz.").arg(f, 0, 'g', 4);
            return false;
        }
        if (!ended && (quiet.elapsed() / 1e3 > 5 + 3 * cycleS || clock.elapsed() / 1e3 > 30 + (maxC + 3) * rep * cycleS)) {
            *error = QStringLiteral("The instrument stopped sending at %1 Hz.").arg(f, 0, 'g', 4);
            return false;
        }
    }
    // the status of the whole run (the OR of the samples' words): current bits 0-1 (both: AC over range, one: DC),
    // voltage bits 2-3 likewise (Framework's reading, READZ-LOGIC §5); set also when no cycle was counted, so an
    // overload in the settling cycle leads to Framework's retry instead of a failed spectrum
    r->overIac = (status & 0x3) == 0x3;
    r->overIdc = (status & 0x3) == 0x1 || (status & 0x3) == 0x2;
    r->overVac = (status & 0xc) == 0xc;
    r->overVdc = (status & 0xc) == 0x4 || (status & 0xc) == 0x8;
    r->overrun = status & 0x20;
    r->frequency = e.frequency;
    if (stop) {
        r->valid = false;
        return true;
    }
    if (counted == 0) {
        if (cycle == 0) {   // not even the settling cycle complete
            r->valid = false;
            return true;
        }
        for (int j = 0; j < n; ++j) vs[j] = vc[j], is[j] = ic[j];   // the settling cycle, for the retry's estimates
        counted = 1;
        r->settlingOnly = true;
    }
    std::vector<double> vm(n), im(n);
    double idc = 0;
    for (int j = 0; j < n; ++j) {
        vm[j] = vs[j] / counted;
        im[j] = is[j] / counted;
        idc += im[j] / n;
    }
    r->valid = true;
    r->z = eisImpedance(vm, im, e);
    r->vmod = eisRms(vm, e);
    r->idc = idc;
    // no current through the cell (an open lead) or a broken result: not a point, and nothing to choose ranges from
    if (!std::isfinite(std::abs(r->z)) || !(std::abs(r->z) > 0) || !std::isfinite(r->vmod) || !std::isfinite(r->idc))
        r->valid = false;
    return true;
}

bool G1010Instrument::runEis(Plan *pp, const Step &s, const std::function<void(const Point &)> &onPoint,
                             const std::atomic_bool &stop, QString *error) {
    (void)s;
    Plan &p = *pp;
    // what a stop or fault must stop and release at each phase (run() sends it after switching the cell off): the
    // object running then, and every object created so far
    const uint8_t sig = p.signalTag, oc = p.preTag;
    const auto phase = [&](QVector<QByteArray> stopFrames, QVector<QByteArray> teardown) {
        p.stop = p.stopDone = stopFrames;
        p.teardown = p.teardownDone = teardown;
    };
    // the range check (a ReadZ on oc) with the constant signal attached
    phase({dtaqStop(oc)}, QVector<QByteArray>{order(TagPstat, 0x0471), detachDtaq(oc), destroy(MakeReadz, oc)} +
                              releaseRun(sig) + QVector<QByteArray>{destroy(MakeConst, sig)});
    // 1. open circuit: the range check run to its end, then the open-circuit acquisition run to its end
    link_->takeUnsolicited();
    for (const QByteArray &f : p.preStart)
        if (!link_->send(f, nullptr, 2000, error)) return false;
    auto waitEnd = [&](uint8_t tag, double seconds, const std::function<void(const Message &)> &each) {
        QElapsedTimer t;
        t.start();
        while (!stop) {
            if (!link_->poll(50, error)) return false;
            bool ended = false;
            for (const Message &m : link_->takeUnsolicited()) {
                if (m.tag != tag) continue;
                if (m.code == 0x050a) ended = true;
                else if (each) each(m);
            }
            if (ended) return true;
            if (t.elapsed() / 1e3 > seconds) {
                *error = QStringLiteral("The instrument did not finish the open-circuit measurement.");
                return false;
            }
        }
        return true;
    };
    if (!waitEnd(p.preTag, 30, nullptr)) return false;
    if (stop) return true;
    // the open-circuit acquisition (an Ocv on oc)
    phase({dtaqStop(oc)}, QVector<QByteArray>{order(TagPstat, 0x0471), detachDtaq(oc), destroy(MakeOcv, oc)} +
                              releaseRun(sig) + QVector<QByteArray>{destroy(MakeConst, sig)});
    for (const QByteArray &f : p.preAfter)
        if (!link_->send(f, nullptr, 2000, error)) return false;
    double eoc = qQNaN();
    if (!waitEnd(p.preTag, 40, [&](const Message &m) {
            DataPoint d;
            if (parseDataPoint(m.bytes, &d) && std::isfinite(d.vf)) eoc = d.vf;
        }))
        return false;
    if (stop) return true;
    for (const QByteArray &f : p.eocEnd)
        if (!link_->send(f, nullptr, 2000, error)) return false;
    // the signal released; the ended Ocv still attached
    phase({}, releaseRun(0) + QVector<QByteArray>{detachDtaq(oc), destroy(MakeOcv, oc)});
    if (p.vsOcp && !std::isfinite(eoc)) {
        *error = QStringLiteral("No open-circuit potential was measured.");
        return false;
    }
    // 2. the potentiostat at the DC potential, MeasureI for the DC current
    const float vdc = float(p.vdc + (p.vsOcp ? eoc : 0.0));
    QElapsedTimer spectrumClock;   // Time in the file: s since the spectrum started
    spectrumClock.start();
    if (!potentialsWithin(cal_.model, float(vdc - 1.414 * p.vac), float(vdc + 1.414 * p.vac), error)) return false;
    for (const QByteArray &f : eisMainBlock(vdc, p.zGuess))
        if (!link_->send(f, nullptr, 5000, error)) return false;
    const uint8_t mi = p.eisTags[0];
    // MeasureI (a ReadZ on mi; the Ocv is detached as it starts)
    phase({dtaqStop(mi)}, releaseRun(0) + QVector<QByteArray>{detachDtaq(mi), destroy(MakeReadz, mi), detachDtaq(oc),
                                                            destroy(MakeOcv, oc)});
    for (const QByteArray &f : eisMeasureI(mi, p.preTag))
        if (!link_->send(f, nullptr, 5000, error)) return false;
    double idc = qQNaN(), vdcMeasured = 0;
    if (!waitEnd(mi, 30, [&](const Message &m) { parseReadzPoint(m.bytes, &idc, &vdcMeasured); })) return false;
    if (stop) return true;   // still running: run() stops and releases it
    for (const QByteArray &f : eisMeasureIDone(mi))
        if (!link_->send(f, nullptr, 2000, error)) return false;
    phase({}, eisEnd(0, p.preTag));
    if (!std::isfinite(idc)) {
        *error = QStringLiteral("The instrument did not report the DC current.");
        return false;
    }
    // 3. one acquisition per frequency, Framework's choices carried from point to point
    EisState st;
    st.zmod = p.zGuess;
    st.idc = idc;
    st.gain = 1;
    st.vdc = vdc;
    const EisRangeLimits lim = defaultEisRangeLimits();
    uint8_t previous = 0;
    int which = 0;
    for (int k = 0; k < p.frequencies.size() && !stop; ++k) {
        const double f = p.frequencies[k];
        if (k > 0) QThread::msleep(pauseMs_);   // Framework's pause between frequencies (Normal speed)
        bool good = false;
        int gainIncreases = 0;
        double originalGain = st.gain;
        for (int tries = 0; tries < 10 && !good && !stop; ++tries) {
            const EisChoice ch = eisChoose(st, f, p.vac, lim, ac_, p.eisForceRange);
            const uint8_t tag = p.eisTags[which];
            which ^= 1;
            EisResult r;
            const QVector<QByteArray> frames = eisAcquire(ch, f, tag, previous);
            p.stop = p.stopDone = {dtaqStop(tag)};
            // until the frames are through, the previous acquisition may still exist: release both
            p.teardown = p.teardownDone = eisEnd(tag, p.preTag);
            if (previous) p.teardown = p.teardownDone = p.teardown + QVector<QByteArray>{detachDtaq(previous), destroy(MakeEis, previous)};
            const bool sent = eisAcquisition(frames, tag, f, ch, stop, &r, error);
            previous = tag;
            if (!sent) return false;
            p.stop = p.stopDone = {};   // its stop was sent already (once is what Framework sends)
            p.teardown = p.teardownDone = eisEnd(tag, p.preTag);
            if (stop) break;
            if (r.overrun) continue;
            const bool data = r.valid;   // measured values (perhaps only the settling cycle's)
            const bool overload = r.overIac || r.overIdc || r.overVac || r.overVdc;
            if (!data && !overload) break;
            // Framework's retries (classReadZ): amplitude too small, too large, current over range
            if (data && r.vmod < 0.5 * p.vac) {
                if (gainIncreases < 3) {
                    if (gainIncreases == 0) originalGain = st.gain;
                    st.gain = r.vmod / std::max(double(ch.amplitude), 1e-12);
                    ++gainIncreases;
                    continue;
                }
                // Framework would step the amplifier speed next, which was never recorded: stop trying here
                st.gain = originalGain;
                break;
            }
            if (r.overVac) {
                st.gain = st.gain <= 0.75 ? std::sqrt(st.gain) : st.gain * 1.5;
                continue;
            }
            if (r.overIac) {
                // floored where the largest current range's full scale would be needed (Framework: the compliance)
                st.zmod = std::max(st.zmod / 10, p.vac / double(ieFullScale(12)));
                continue;
            }
            if (r.overIdc) {
                if (data && r.vmod > 1.1 * p.vac) {
                    st.gain = r.vmod / std::max(double(ch.amplitude), 1e-12);
                    continue;
                }
                if (data) st.idc = r.idc;
                st.zmod /= 3;
                continue;
            }
            if (r.overVdc) {   // Framework has no retry for it; a clipped voltage channel gives no impedance
                *error = QStringLiteral("The DC potential is outside the voltage channel's range at %1 Hz.").arg(f, 0, 'g', 4);
                return false;
            }
            if (!data || r.settlingOnly) break;
            good = true;
            EisSettings es;
            es.filter = ch.ichFilter, es.ieRange = ch.ieRange, es.ichRange = ch.ichRange, es.vchRange = ch.vchRange;
            bool known = false;
            IeTable none;   // calibrating a range: everything corrected but the range itself
            if (p.eisForceRange >= 0) none.measured[p.eisForceRange] = true;
            const std::complex<double> z = r.z * eisCorrection(ac_, p.eisForceRange >= 0 ? none : ie_, es, r.frequency, &known);
            if (!known) {
                const double fs = double(ieFullScale(ch.ieRange));
                *error = QStringLiteral("The %1 current range has not been calibrated on this instrument: Instrument ▸ Calibrate "
                                        "current ranges with the 2 kΩ calibration cell (stored on this computer, nothing is "
                                        "written to the instrument).")
                             .arg(fs >= 1e-3 ? QStringLiteral("%1 mA").arg(fs * 1e3, 0, 'g', 2) : fs >= 1e-6 ? QStringLiteral("%1 µA").arg(fs * 1e6, 0, 'g', 3)
                                                                                                   : QStringLiteral("%1 nA").arg(fs * 1e9, 0, 'g', 2));
                return false;
            }
            st.zmod = std::abs(z);
            st.idc = r.idc;
            st.gain = r.vmod / std::max(double(ch.amplitude), 1e-12);
            if (k > 0) {   // the first frequency is Framework's check, measured again
                Point pt;
                pt.f = r.frequency;
                pt.z = z;
                pt.t = spectrumClock.elapsed() / 1000.0;
                pt.i = r.idc;          // the DC current measured with this frequency
                pt.v = double(vdc);    // the DC potential applied (vs reference), as Framework's Vdc column
                pt.range = ch.ieRange;   // the current range this frequency was measured on
                onPoint(pt);
            }
        }
        if (!good && !stop) {
            *error = QStringLiteral("No stable measurement at %1 Hz.").arg(f, 0, 'g', 4);
            return false;
        }
    }
    return true;
}

}  // namespace echem

namespace echem {

void G1010Instrument::loadIeTable() {
    ie_ = g1010::IeTable();
    if (id_.serial.isEmpty()) return;   // a calibration belongs to one instrument
    QSettings st;
    st.beginGroup(QStringLiteral("g1010/%1/currentRanges").arg(id_.serial));
    for (int r = 4; r <= 12; ++r) {
        const QStringList v = st.value(QString::number(r)).toStringList();
        if (v.size() != 4) continue;
        double x[4];
        bool good = true;
        for (int j = 0; j < 4; ++j) {
            bool okj = false;
            x[j] = v[j].toDouble(&okj);
            good &= okj && std::isfinite(x[j]);
        }
        if (!good) continue;   // a damaged entry: the range stays uncalibrated
        ie_.c1[r] = x[0], ie_.c2[r] = x[1], ie_.d1[r] = x[2], ie_.d2[r] = x[3];
        ie_.measured[r] = true;
    }
}

QVector<int> G1010Instrument::calibratedRanges() const {
    QVector<int> v;
    for (int r = 4; r <= 12; ++r)
        if (ie_.measured[r]) v << r;
    return v;
}

bool G1010Instrument::calibrateCurrentRanges(double ohms, double farads, const std::function<void(int range, double f)> &progress,
                                             const std::atomic_bool &stop, QVector<int> *done, QString *error) {
    QString local;
    if (!error) error = &local;
    if (done) done->clear();
    if (id_.serial.isEmpty()) {
        *error = QStringLiteral("The instrument's serial number is not known: a calibration could not be kept for it.");
        return false;
    }
    const g1010::EisRangeLimits lim = g1010::defaultEisRangeLimits();
    bool any = false;
    for (int r = 4; r <= 12 && !stop; ++r) {
        const double a = g1010::ieCalibrationAmplitude(ohms, r);
        if (a <= 0) continue;
        any = true;
        Step s;
        s.kind = Technique::Eis;
        s.fStart = std::min(lim.fmax[r], double(g1010::kEisMaxFrequency));
        s.fEnd = std::max(s.fStart / 1000, 1.0);
        s.perDecade = 5;
        s.vacMv = a * 1000;
        s.vdc = 0;
        s.vsOcp = false;
        s.zGuess = ohms;   // the known load, as an estimate entered in Framework would be
        std::vector<double> fs;
        std::vector<std::complex<double>> zs;
        calibratingRange_ = r;
        struct Reset { int &x; ~Reset() { x = -1; } } reset{calibratingRange_};   // also when an exception passes
        const bool ok = run(s, 0, [&](const Point &p) {
            fs.push_back(p.f);
            zs.push_back(p.z);
            if (progress) progress(r, p.f);
        }, stop, error);
        calibratingRange_ = -1;
        if (!ok && cellOffUnconfirmed_) return false;   // stopped, but the cell may still be on: never told as a clean stop
        if (stop) break;   // the ranges finished before the stop are kept
        if (!ok) return false;
        if (!g1010::fitIeRange(fs, zs, ohms, &ie_, r, farads)) {
            *error = QStringLiteral("Current range %1 could not be calibrated: check the resistor and its value.").arg(r);
            return false;
        }
        QSettings st;
        st.beginGroup(QStringLiteral("g1010/%1/currentRanges").arg(id_.serial));
        st.setValue(QString::number(r), QStringList{QString::number(ie_.c1[r], 'g', 17), QString::number(ie_.c2[r], 'g', 17),
                                                     QString::number(ie_.d1[r], 'g', 17), QString::number(ie_.d2[r], 'g', 17)});
        if (done) *done << r;
    }
    if (!any) {
        *error = QStringLiteral("This resistor suits no current range: use 2 ohm to 2 Mohm.");
        return false;
    }
    return true;
}

}   // namespace echem
