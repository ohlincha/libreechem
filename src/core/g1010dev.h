#pragma once
// The Interface 1010E as an Instrument: our own driver over UsbLink (no vendor software or library).
//
// What it sends is limited to the messages the vendor software was seen to send (allowList()); the connect sequence
// is the one it sends when it finds the instrument. Measuring stays switched off (experimentsEnabled()) until the
// experiment messages have been checked byte for byte against the vendor software and a short recording on the
// instrument; connecting, identifying and reading the identification are available now.
#include "core/acquire.h"
#include "core/g1010.h"
#include "core/g1010enc.h"
#include "core/usblink.h"

#include <QHash>
#include <QMutex>
#include <QSet>
#include <QFile>
#include <QLockFile>
#include <QElapsedTimer>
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
        virtual bool write(const QByteArray &b, int timeoutMs, QString *error) = 0;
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
    // sends one message made by the encoder (g1010enc.h): a request gets the next id of its tag (making an object
    // starts its tag's ids again at 0) and waits for its answer; an order is just sent. Same checks as request().
    bool send(QByteArray frame, g1010::Message *answer, int timeoutMs, QString *error);
    // reads what the instrument sends for up to timeoutMs into the unsolicited messages; false on a fault
    bool poll(int timeoutMs, QString *error);
    // messages that came without being asked for (points, status), oldest first
    QVector<g1010::Message> takeUnsolicited();
    // while set: once *stop is true nothing more is sent, and an answer still missing is waited for kStopGraceMs at most;
    // send() then returns false with an empty *error (cleared before the cell-off, which is always sent)
    void setStop(const std::atomic_bool *stop) { stop_ = stop; }
    static constexpr int kStopGraceMs = 500;
    void setDiscardUnsolicited(bool on) { discard_ = on; }

private:
    bool exchange(const QByteArray &frame, uint8_t tag, uint16_t code, uint32_t id, bool wait, g1010::Message *answer,
                  int timeoutMs, QString *error);
    std::unique_ptr<Transport> t_;
    std::unique_ptr<QFile> log_;   // LIBREECHEM_1010E_LOG=path: every byte, sent (>) and received (<), with times
    QElapsedTimer logClock_;
    void logBytes(char dir, const QByteArray &b);
    g1010::Reader reader_;
    QHash<uint8_t, uint32_t> nextId_;
    int step_ = 0;   // messages of connectSequence() sent
    QVector<g1010::Message> unsolicited_;
    bool discard_ = false;
    const std::atomic_bool *stop_ = nullptr;
};

class G1010Instrument : public Instrument {
public:
    G1010Instrument() = default;
    // opens the first 1010E on USB and runs the connect sequence; false with *error
    bool connectUsb(QString *error);
    // the same over any transport (tests, the VM bridge)
    bool connectOver(std::unique_ptr<G1010Link::Transport> t, QString *error);
    // after a run: did the instrument confirm that the cell is off?
    bool cellConfirmedOff() const { return !cellOffUnconfirmed_; }
    // the mark kept on disk from before the cell is switched on until its cell-off is confirmed is still there: the
    // program ended in between (a crash, a power loss), or the cell-off was never confirmed. False while the program that
    // set it is still running (a second window during a run). Sends nothing.
    static bool cellLeftOn();
    const G1010Identity &identity() const { return id_; }
    const g1010::Calibration &calibration() const { return cal_; }
    const g1010::AcCalibration &acCalibration() const { return ac_; }

    QString name() const override;
    bool simulated() const override { return false; }
    // calibrates every current range the resistor (ohm, with farads across it; e.g. the 2 kOhm calibration cell, about
    // 2.5 pF by the vendor software's own corrected EIS of it) suits, by EIS with the range fixed, and keeps the result
    // for this instrument; done: the ranges calibrated
    bool calibrateCurrentRanges(double ohms, double farads, const std::function<void(int range, double f)> &progress,
                                const std::atomic_bool &stop, QVector<int> *done, QString *error);
    QVector<int> calibratedRanges() const;
    void setFrequencyPause(int ms) { pauseMs_ = ms; }   // Framework's 1 s between frequencies (tests: shorter)
    bool run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
             QString *error) override;
    // false until the experiment messages are confirmed on the instrument: then measuring is switched on by the one
    // constant in g1010dev.cpp, with the confirmed codes and the test vectors in tests/test_g1010.cpp
    static bool experimentsEnabled();
    // whether every message the plan sends is one confirmed on the instrument (others: not available yet)
    static bool planConfirmed(const g1010::Plan &p);
    // the experiment message types seen from the vendor software on the real instrument (empty until confirmed)
    static const QSet<uint16_t> &confirmedCodes();

private:
    bool handshake(QString *error);
    struct EisResult {
        bool valid = false, overIac = false, overIdc = false, overVac = false, overVdc = false, overrun = false;
        bool settlingOnly = false;   // stopped by an overload in the first (settling) cycle: its values are an estimate
        std::complex<double> z;
        double vmod = 0, idc = 0, frequency = 0;
    };
    bool eisAcquisition(const QVector<QByteArray> &frames, uint8_t tag, double f, const g1010::EisChoice &ch,
                        const std::atomic_bool &stop, EisResult *r, QString *error);
    bool runEis(g1010::Plan *p, const Step &s, const std::function<void(const Point &)> &onPoint,
                const std::atomic_bool &stop, QString *error);
    // *done: the instrument ended the acquisition itself (0x050a)
    bool runDtaq(g1010::Plan &p, const Step &s, const std::function<void(const Point &)> &onPoint,
                 const std::atomic_bool &stop, bool *done, QString *error);
    g1010::Calibration cal_;
    g1010::AcCalibration ac_;
    void loadIeTable();
    QString cellStateKey() const;
    void rememberCellState(bool unknown);   // kept in the settings: survives a reconnect or a restart
    std::unique_ptr<QLockFile> running_;    // held from before the cell is switched on until the run has ended
    int32_t calibratingRange_ = -1;
    int32_t ctrlMode_ = -1;   // the control mode the instrument was last set to (-1: not known; sent with the next run)
    int pauseMs_ = 1000;
    g1010::IeTable ie_;   // the current ranges as calibrated on this instrument (Calibrate current ranges)
    std::unique_ptr<G1010Link> link_;
    G1010Identity id_;
    bool switchCellOff(QString *why);
    bool cellOffUnconfirmed_ = false;   // a run ended without the cell confirmed off: no further run
};

}  // namespace echem
