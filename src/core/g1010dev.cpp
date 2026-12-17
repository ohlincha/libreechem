#include "core/g1010dev.h"

#include <QElapsedTimer>
#include <QThread>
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
    static const QSet<uint16_t> s = {0x036d, 0x0305, 0x0303, 0x0309, 0x0401, 0x049c, 0x0491};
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
    bool write(const QByteArray &b, QString *error) override { return link_.write(b, 1000, error); }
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
        for (const char *hex : {"0c000101036d000000000000", "10000101030500000100000000000000",
                                "10000101030500000200000000000001", "0c0001010303000003000000",
                                "0c0001010303000004000000", "0c0001010303000005000000", "0d000101030900000600000002",
                                "0c0002020401000000000000", "0c000202049c000001000000", "0c000202049c000002000000",
                                "0c0002020491000003000000"})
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
    if (wait) nextId_[tag] = id + 1;
    ++step_;
    if (!t_->write(frame, error)) return false;
    if (!wait) return true;
    // the answer, if it is already buffered; everything else goes to the unsolicited messages
    auto drain = [&]() {
        Message m;
        while (reader_.next(&m)) {
            if (m.tag == tag && m.code == code + 1 && m.bytes.size() >= 12 && uint8_t(m.bytes[8]) == (id & 0xff)) {
                if (answer) *answer = m;
                return true;
            }
            unsolicited_ << m;
        }
        return false;
    };
    QElapsedTimer clock;
    clock.start();
    if (drain()) return true;
    while (clock.elapsed() < timeoutMs) {
        const QByteArray b = t_->read(50, error);
        if (!error->isEmpty()) return false;
        reader_.feed(b);
        if (drain()) return true;   // before the clock is checked: an answer on the last read still counts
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
    while (reader_.next(&m)) unsolicited_ << m;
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
    return handshake(error);
}

// the connect sequence, message for message as the vendor software sends it on finding the instrument
bool G1010Instrument::handshake(QString *error) {
    Message a;
    auto ask = [&](uint8_t tag, uint16_t code, const QByteArray &params = {}) {
        return link_->request(tag, code, params, &a, 5000, error);
    };
    auto word = [](int32_t v) {
        QByteArray b(4, '\0');
        putInt(b, 0, v);
        return b;
    };
    // the identification record (0x0305's answer) as far as its last field, the instrument's name
    constexpr int IdRecordSize = 0x3e;
    G1010Identity id;
    if (!ask(TagSystem, 0x036d)) return false;
    QStringList versions;
    for (int section = 0; section < 2; ++section) {   // 0: the communications board, 1: the potentiostat
        if (!ask(TagSystem, 0x0305, word(section))) return false;
        if (a.bytes.size() < IdRecordSize) {
            *error = QStringLiteral("The instrument's identification was incomplete.");
            return false;
        }
        if (section == 1) {
            id.model = getShort(a.bytes, 0x10);
            id.serial = text(a.bytes, 0x1c, 10);
            id.name = text(a.bytes, 0x2e, 16);
        }
        versions << text(a.bytes, 0x27, 6);
    }
    for (int k = 0; k < 3; ++k)
        if (!ask(TagSystem, 0x0303)) return false;
    versions << text(a.bytes, 0x10, 6);
    if (!ask(TagSystem, 0x0309, QByteArray(1, '\x02'))) return false;
    if (!ask(TagPstat, 0x0401)) return false;
    if (!ask(TagPstat, 0x049c) || !ask(TagPstat, 0x049c)) return false;
    if (!ask(TagPstat, 0x0491)) return false;
    Calibration cal;
    calibrationFromAnswer(a.bytes, &cal);
    cal.model = id.model;
    versions.removeAll(QString());
    id.versions = versions.join(QStringLiteral(" · "));
    if (!id.valid()) {
        *error = QStringLiteral("The instrument did not identify itself.");
        return false;
    }
    id_ = id;   // published only once the whole sequence has gone through
    cal_ = cal;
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
    if (!experimentsEnabled()) {
        *error = QStringLiteral("Measurements on the Interface 1010E are not available in this version.");
        return false;
    }
    if (!link_) {
        *error = QStringLiteral("The instrument is not connected.");
        return false;
    }
    Plan p;
    if (!planStep(s, ocp, cal_, PlanOptions(), &p, error)) return false;
    bool ok = true;
    for (const QByteArray &f : p.setup)
        if (!(ok = link_->send(f, nullptr, 5000, error))) break;
    bool done = false;
    if (ok) ok = p.eis ? runEis(p, s, onPoint, stop, error) : runDtaq(p, s, onPoint, stop, &done, error);
    // always leave the cell off and the objects released (the vendor's stop and close), also after a fault
    QString e2;
    for (const QByteArray &f : done ? p.stopDone + p.teardownDone : p.stop + p.teardown) link_->send(f, nullptr, 1000, &e2);
    if (ok && stop) error->clear();
    return ok && !stop;
}

bool G1010Instrument::runDtaq(const Plan &p, const Step &s, const std::function<void(const Point &)> &onPoint,
                              const std::atomic_bool &stop, bool *done, QString *error) {
    *done = false;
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
    uint32_t got = 0;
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
        if (clock.elapsed() / 1e3 > expectedS && quiet.elapsed() / 1e3 > quietS) break;
        if (got == 0 && clock.elapsed() / 1e3 > 10 + 2 * double(p.period)) {
            *error = QStringLiteral("The instrument sent no points.");
            result = false;
            break;
        }
    }
    return result;   // the plan's stop follows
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
            QString e2;
            for (const QByteArray &m : eisNext(p.dtaqTag)) link_->send(m, nullptr, 1000, &e2);
        }
        bool ok = true;
        for (const QByteArray &m : eisStart(p.dtaqTag, f, amplitude))
            if (!(ok = link_->send(m, nullptr, 5000, error))) break;
        // one-bin Fourier transform of current and potential over the whole cycles after the first (settling)
        std::complex<double> sv, si;
        int done = 0;
        const int n = e.perCycle;
        QElapsedTimer clock, quiet;
        clock.start();
        quiet.start();
        const double cycleS = 1.0 / e.frequency;
        std::vector<double> iv(n), vv(n);
        int filled = 0;
        while (ok && !stop && done < cycles) {
            if (!link_->poll(50, error)) {
                ok = false;
                break;
            }
            for (const Message &m : link_->takeUnsolicited()) {
                EisSample x;
                if (m.tag != p.dtaqTag || !parseEisSample(m.bytes, &x) || x.index >= n) continue;
                quiet.restart();
                if (x.index == 0) filled = 0;
                iv[x.index] = x.i;
                vv[x.index] = x.v;
                ++filled;
                if (x.index + 1 == n && filled == n) {
                    if (done >= 1) {   // the first cycle settles
                        for (int j = 0; j < n; ++j) {
                            const double ph = 2 * 3.14159265358979323846 * double((int64_t(j) * e.stride) % n) / n;
                            const std::complex<double> w(std::cos(ph), -std::sin(ph));
                            sv += vv[j] * w;
                            si += iv[j] * w;
                        }
                    }
                    ++done;
                }
            }
            if (quiet.elapsed() / 1e3 > 5 + 3 * cycleS) {
                *error = QStringLiteral("The instrument stopped sending at %1 Hz.").arg(f, 0, 'g', 4);
                ok = false;
            }
        }
        if (!ok) return false;   // the plan's stop and teardown release the last one
        if (done > 1 && std::abs(si) > 0) {
            Point pt;
            pt.f = e.frequency;
            pt.z = sv / si;
            pt.t = clock.elapsed() / 1e3;
            onPoint(pt);
        }
    }
    return true;
}

}  // namespace echem
