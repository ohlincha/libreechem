#include "core/g1010dev.h"

#include <QElapsedTimer>
#include <QThread>
#include <QtEndian>
#include <cmath>
#include <complex>
#include <deque>

namespace echem {

using namespace g1010;

namespace {

// Measuring on the 1010E. Switched on once a recording of the vendor software on the instrument matches our encoder
// (tests/test_g1010.cpp: confirmed codes and the recorded test vectors).
constexpr bool MeasuringConfirmed = false;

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

G1010Link::G1010Link(std::unique_ptr<Transport> t) : t_(std::move(t)) {}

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
    if (!exchange(frame, tag, code, id, wait, answer, timeoutMs, error)) return false;
    if (wait && tag == g1010::TagSystem && frame.size() >= 13 && (code & 0xff00) == 0x0300 && code >= 0x0311)
        nextId_[uint8_t(frame[12])] = 0;
    return true;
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
    while (clock.elapsed() < timeoutMs) {
        const QByteArray b = t_->read(50, error);
        if (!error->isEmpty()) return false;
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
    if (!handshake(error)) return false;
    // after a run whose cell-off was not confirmed: switch it off again; runs stay blocked until that is confirmed
    if (cellOffUnconfirmed_ && experimentsEnabled()) {
        QString why;
        cellOffUnconfirmed_ = !switchCellOff(&why);
    }
    return true;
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
    return true;
}

QString G1010Instrument::name() const {
    QString n = QStringLiteral("Interface 1010E");
    if (!id_.serial.isEmpty()) n += QStringLiteral(" #") + id_.serial;
    return n;
}

bool G1010Instrument::experimentsEnabled() { return MeasuringConfirmed; }

const QSet<uint16_t> &G1010Instrument::confirmedCodes() {
    // filled from the recording on the instrument: only these experiment messages are ever sent
    static const QSet<uint16_t> s = {};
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
    if (!planStep(s, ocp, cal_, PlanOptions(), &p, error)) return false;
    bool ok = true;
    for (const QByteArray &f : p.setup)
        if (!(ok = link_->send(f, nullptr, 5000, error))) break;
    bool done = false;
    try {
        if (ok) ok = p.eis ? runEis(p, s, onPoint, stop, error) : runDtaq(p, s, onPoint, stop, &done, error);
    } catch (...) {   // whatever happened while measuring, the cell is switched off below
        ok = false;
        *error = QStringLiteral("The run failed.");
    }
    // the cell off first, on every path (also after a fault or a lost USB link), and confirmed; then the vendor's stop
    // and teardown without their own cell-off. An unconfirmed cell-off blocks every further run until reconnected
    QString offError;
    const bool off = switchCellOff(&offError);
    cellOffUnconfirmed_ = !off;
    QString e2;
    for (const QByteArray &f : done ? p.stopDone : p.stop)
        if (getShort(f, 4) != Cell && !link_->send(f, nullptr, 1000, &e2)) break;
    if (e2.isEmpty())
        for (const QByteArray &f : done ? p.teardownDone : p.teardown)
            if (!link_->send(f, nullptr, 1000, &e2)) break;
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
    return link_->send(pstatInt(Cell, CellOff), nullptr, 1000, why) && link_->request(TagPstat, 0x049c, {}, &a, 2000, why);
}

bool G1010Instrument::runDtaq(const Plan &p, const Step &s, const std::function<void(const Point &)> &onPoint,
                              const std::atomic_bool &stop, bool *done, QString *error) {
    *done = false;
    link_->takeUnsolicited();
    if (!p.preStart.isEmpty()) {
        // Framework's autorange acquisition first (ten points), ended by the instrument; then its release and the
        // cell for the main acquisition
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

bool G1010Instrument::runEis(const Plan &p, const Step &s, const std::function<void(const Point &)> &onPoint,
                             const std::atomic_bool &stop, QString *error) {
    (void)s;
    const float amplitude = p.amplitude;
    for (int fi = 0; fi < p.frequencies.size(); ++fi) {
        const double f = p.frequencies[fi];
        if (stop) return true;
        const EisTiming e = eisTiming(f);
        const int cycles = std::max(2, std::min(e.cycleMax, f > 1000 ? 12 : (f > 30 ? 8 : (f > 1 ? 6 : 3))));
        if (fi > 0) {   // the previous frequency's acquisition released
            for (const QByteArray &m : eisNext(p.dtaqTag))
                if (!link_->send(m, nullptr, 1000, error)) return false;
        }
        link_->takeUnsolicited();
        bool ok = true;
        for (const QByteArray &m : eisStart(p.dtaqTag, f, amplitude))
            if (!(ok = link_->send(m, nullptr, 5000, error))) break;
        // one-bin Fourier transform of current and potential over the whole cycles after the first (settling)
        int done = 0;
        const int n = e.perCycle;
        QElapsedTimer clock, quiet;
        clock.start();
        quiet.start();
        const double cycleS = 1.0 / e.frequency;
        std::vector<double> iv(n), vv(n), vSum(n), iSum(n);
        int filled = 0;
        while (ok && !stop && done < cycles) {
            if (!link_->poll(50, error)) {
                ok = false;
                break;
            }
            for (const Message &m : link_->takeUnsolicited()) {
                EisSample x;
                if (m.tag != p.dtaqTag || !parseEisSample(m.bytes, &x) || x.index >= n || x.index != filled ||
                    !std::isfinite(x.i) || !std::isfinite(x.v)) continue;
                quiet.restart();
                iv[x.index] = x.i;
                vv[x.index] = x.v;
                ++filled;
                if (x.index + 1 == n && filled == n) {
                    if (done >= 1)   // the first cycle settles
                        for (int j = 0; j < n; ++j) vSum[j] += vv[j], iSum[j] += iv[j];
                    filled = 0;
                    if (++done == cycles) break;
                }
            }
            if (done < cycles && (quiet.elapsed() / 1e3 > 5 + 3 * cycleS ||
                                  clock.elapsed() / 1e3 > 10 + (cycles + 3) * cycleS)) {
                *error = QStringLiteral("The instrument stopped sending at %1 Hz.").arg(f, 0, 'g', 4);
                ok = false;
            }
        }
        if (!ok) return false;   // the plan's stop and teardown release the last one
        if (stop) return true;
        const std::complex<double> z = eisImpedance(vSum, iSum, e);
        if (!(std::abs(z) > 0)) {
            *error = QStringLiteral("No measurable AC current.");
            return false;
        }
        {
            Point pt;
            pt.f = e.frequency;
            pt.z = z;
            pt.t = clock.elapsed() / 1e3;
            onPoint(pt);
        }
    }
    return true;
}

}  // namespace echem
