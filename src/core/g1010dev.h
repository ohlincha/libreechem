#pragma once
// The Interface 1010E as an Instrument: our own driver over UsbLink (no vendor software or library).
//
// What it sends is limited to the messages the vendor software was seen to send (allowList()); the connect sequence
// is the one it sends when it finds the instrument. Measuring stays switched off (experimentsEnabled()) until the
// experiment messages have been checked byte for byte against the vendor software and a short recording on the
// instrument; connecting, identifying and reading the identification are available now.
#include "core/acquire.h"
#include "core/g1010.h"
#include "core/usblink.h"

#include <QHash>
#include <QMutex>
#include <QSet>
#include <memory>

namespace echem {

struct G1010Identity {
    uint16_t model = 0;          // 0x30, 0x35, 0x36, 0x40-0x42: the PC6 family (Interface 1010 and relatives)
    QString serial;
    QString name;                // e.g. "Interface1010E"
    QString versions;            // firmware versions as the instrument reports them, "comms 4.15 · pstat 3.1 ..."
    bool valid() const { return model != 0; }
};

// the connection: request/answer exchange on the instrument's bulk pipes
class G1010Link {
public:
    // the link a session talks through; a test passes a loopback instead of USB
    struct Transport {
        virtual ~Transport() = default;
        virtual bool write(const QByteArray &b, QString *error) = 0;
        virtual QByteArray read(int timeoutMs, QString *error) = 0;
    };
    explicit G1010Link(std::unique_ptr<Transport> t);

    // the message types we may send (tag kind, code): those seen from the vendor software
    static bool allowed(uint16_t code);
    // the connect sequence exactly as the vendor software sends it, message by message
    static const QVector<QByteArray> &connectSequence();
    // sends one request (tag, code, the bytes after the request id) and waits for its answer (code + 1, same tag
    // and id); false with *error on a fault, a timeout, or a code not on the list. While experiments are switched
    // off, the message must be the next one of connectSequence(), byte for byte; anything else is refused unsent.
    // *error is cleared on entry; error and answer may be null.
    bool request(uint8_t tag, uint16_t code, const QByteArray &params, g1010::Message *answer, int timeoutMs, QString *error);
    // messages that came without being asked for (points, status), oldest first
    QVector<g1010::Message> takeUnsolicited();

private:
    std::unique_ptr<Transport> t_;
    g1010::Reader reader_;
    QHash<uint8_t, uint32_t> nextId_;
    int step_ = 0;   // messages of connectSequence() sent
    QVector<g1010::Message> unsolicited_;
};

class G1010Instrument : public Instrument {
public:
    G1010Instrument() = default;
    // opens the first 1010E on USB and runs the connect sequence; false with *error
    bool connectUsb(QString *error);
    // the same over any transport (tests, the VM bridge)
    bool connectOver(std::unique_ptr<G1010Link::Transport> t, QString *error);
    const G1010Identity &identity() const { return id_; }

    QString name() const override;
    bool simulated() const override { return false; }
    bool run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
             QString *error) override;
    static bool experimentsEnabled();   // false until the experiment messages are confirmed

private:
    bool handshake(QString *error);
    std::unique_ptr<G1010Link> link_;
    G1010Identity id_;
};

}  // namespace echem
