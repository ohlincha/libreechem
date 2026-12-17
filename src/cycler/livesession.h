#pragma once
// A live session of LibreCycler in Listen mode: packets from the network (receive only), a capture file replayed, or
// the simulated cycler, fed to the BTS decoder in a worker thread. While listening on the network everything heard on
// the port is also kept in pcapng files (a ring in the recording folder), and message types the decoder does not know
// are listed in unknown-messages.csv there. Nothing is ever sent.
#include "core/btslive.h"
#include "core/pcaplive.h"

#include <QString>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

class LiveSession {
public:
    enum Source { Network, Replay, Simulated };
    struct Options {
        Source source = Network;
        QString iface, ifaceLabel;   // Network
        quint16 port = 8001;
        QString path;                // Replay: the capture file
        double speed = 60;           // Replay, Simulated: × real time (0: as fast as possible)
        QString recordDir;           // Network: where the recording goes
        echem::BtsSimOptions sim;    // Simulated
    };
    explicit LiveSession(const Options &o);
    ~LiveSession();
    bool start(QString *error);   // the capture is opened here, so a failure shows at once
    void stop();
    bool running() const { return running_; }
    const Options &options() const { return o_; }
    QString error() const;

    QVector<echem::BtsChannelInfo> channels() const;
    echem::BtsStats stats() const;
    quint64 version(const echem::BtsTestKey &k) const;
    echem::CyclerData data(const echem::BtsTestKey &k) const;
    QVector<echem::BtsGap> gaps(const echem::BtsTestKey &k) const;
    QStringList mergedFiles(const echem::BtsTestKey &k) const;
    bool merge(const echem::CyclerData &file, echem::BtsTestKey *matched);
    double captureTime() const;
    double progress() const { return progress_; }   // replay: fraction of the file done
    QString recordingFile() const;
    qint64 dropped() const { return dropped_; }
    QString unknownFile() const;

private:
    void run();
    void writeUnknown();
    Options o_;
    mutable std::mutex mx_;
    echem::BtsListener listener_;
    std::unique_ptr<std::thread> worker_;
    std::atomic_bool stop_{false}, running_{false};
    std::atomic<double> progress_{0}, replayTime_{0};
    std::atomic<qint64> dropped_{0};
    QString error_, recording_;
    echem::LiveCapture cap_;
    echem::PcapReader reader_;
};
