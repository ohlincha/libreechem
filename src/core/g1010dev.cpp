#include "core/g1010dev.h"

#include <QElapsedTimer>

namespace echem {

using namespace g1010;

namespace {

constexpr uint8_t TagSystem = 1, TagPstat = 2;

// messages the vendor software was seen to send (connect sequence); experiment messages join the list once confirmed
const QSet<uint16_t> &allowList() {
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

bool G1010Link::allowed(uint16_t code) { return allowList().contains(code); }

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
    const QString refused = QStringLiteral("Message %1 is not sent to the instrument.").arg(code, 4, 16, QLatin1Char('0'));
    if (!allowed(code)) {
        *error = refused;
        return false;
    }
    const uint32_t id = nextId_.value(tag, 0);
    QByteArray p(6, '\0');   // two zero bytes, the request id (one byte), three zero bytes
    p[2] = char(id & 0xff);
    p += params;
    const QByteArray frame = encode(tag, code, p);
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
    nextId_[tag] = id + 1;
    ++step_;
    if (!t_->write(frame, error)) return false;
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
    versions.removeAll(QString());
    id.versions = versions.join(QStringLiteral(" · "));
    if (!id.valid()) {
        *error = QStringLiteral("The instrument did not identify itself.");
        return false;
    }
    id_ = id;   // published only once the whole sequence has gone through
    return true;
}

QString G1010Instrument::name() const {
    QString n = QStringLiteral("Interface 1010E");
    if (!id_.serial.isEmpty()) n += QStringLiteral(" #") + id_.serial;
    return n;
}

bool G1010Instrument::experimentsEnabled() { return false; }

bool G1010Instrument::run(const Step &, double, const std::function<void(const Point &)> &, const std::atomic_bool &, QString *error) {
    if (error) *error = QStringLiteral("Measurements on the Interface 1010E are not available in this version.");
    return false;
}

}  // namespace echem
