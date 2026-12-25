#pragma once
// A live session of LibreCycler in Listen mode: packets from the network (receive only), a capture file replayed, or
// the simulated cycler, fed to the BTS decoder in a worker thread. While listening on the network everything heard on
// the port is also kept in pcapng files (a ring in the recording folder), and message types the decoder does not know
// are listed in unknown-messages.csv there. Nothing is ever sent.
#include "core/btsfiles.h"
#include "core/btslive.h"
#include "core/pcaplive.h"

#include <QString>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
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
        std::shared_ptr<echem::TemperatureLog> temperatures;   // readings beside the cells, by the capture's clock
        QString btsDir;              // BTS's folder on this PC: its files fill in each test's history (empty: none)
        bool btsAllFiles = false;    // look at every file there, not only those changed in the last hours (tests)
    };
    explicit LiveSession(const Options &o);
    ~LiveSession();
    bool start(QString *error);   // the capture is opened here, so a failure shows at once
    void stop();
    bool running() const { return running_; }
    const Options &options() const { return o_; }
    QString error() const;

    struct OverviewSnapshot {
        QVector<echem::BtsChannelInfo> channels;
        double captureTime;
        bool running;
        echem::BtsStats stats;
    };
    struct TestState {
        quint64 version;
        bool unfinished;
        qint64 holes;
        qint64 lostBytes;
        quint64 fileRevision;
    };
    struct TestSnapshot {
        TestState state;
        echem::CyclerData data;
        QStringList files;
        QVector<echem::BtsGap> gaps;
        QStringList history;     // from BTS's files: "History from BTS's file …: records 1–N"
        QStringList fileProblems;   // BTS's files that could not be used
    };
    OverviewSnapshot overviewSnapshot() const;
    std::optional<TestSnapshot> testSnapshot(const echem::BtsTestKey &k, const std::optional<TestState> &previous) const;
    echem::BtsStats stats() const;
    bool merge(const echem::CyclerData &file, echem::BtsTestKey *matched);
    // a test's schedule: set (one kept from an earlier session gives way to one heard or read here), and the one in use
    void setCyclesInTotal(const echem::BtsTestKey &k, int cycles);
    void setPlan(const echem::BtsTestKey &k, const echem::CyclePlan &plan, bool replace = false);
    echem::CyclePlan plan(const echem::BtsTestKey &k) const;
    double progress() const { return progress_; }   // replay: fraction of the file done
    QString recordingFile() const;
    qint64 dropped() const { return dropped_; }
    QString unknownFile() const;
    QString btsFolder() const { return o_.btsDir; }

private:
    void run();
    void runFiles();
    void writeUnknown();
    Options o_;
    mutable std::mutex mx_, statusMx_;
    echem::BtsListener listener_;
    std::unique_ptr<std::thread> worker_;
    std::atomic_bool stop_{false}, running_{false};
    std::atomic<double> progress_{0};
    double replayTime_ = 0;
    std::atomic<qint64> dropped_{0};
    QString error_, recording_;
    echem::LiveCapture cap_;
    echem::PcapReader reader_;
    std::unique_ptr<echem::BtsFileHistory> files_;
    std::unique_ptr<std::thread> filesWorker_;
    std::mutex filesMx_;
    std::condition_variable filesWake_;
};
