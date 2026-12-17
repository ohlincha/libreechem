#include "cycler/livesession.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTextStream>
#include <chrono>

using namespace echem;

LiveSession::LiveSession(const Options &o) : o_(o), listener_(o.port) {}

LiveSession::~LiveSession() { stop(); }

bool LiveSession::start(QString *error) {
    stop_ = false;
    if (o_.source == Network) {
        if (!cap_.open(o_.iface, o_.port, error)) return false;
    } else if (o_.source == Replay) {
        if (!reader_.open(o_.path, error)) return false;
    }
    running_ = true;
    worker_ = std::make_unique<std::thread>([this] { run(); });
    if (!o_.btsDir.isEmpty()) {
        BtsFileHistory::Options fo;
        if (o_.btsAllFiles) fo.recentHours = 0;
        files_ = std::make_unique<BtsFileHistory>(o_.btsDir, fo);
        filesWorker_ = std::make_unique<std::thread>([this] { runFiles(); });
    }
    return true;
}

// BTS's own files, looked at every 30 s (LIBRECYCLER_BTSPOLL=seconds for tests); reads happen outside the listener's
// lock, which is taken only to match and merge
void LiveSession::runFiles() {
    const int every = qEnvironmentVariableIsSet("LIBRECYCLER_BTSPOLL") ? std::max(1, qEnvironmentVariableIntValue("LIBRECYCLER_BTSPOLL")) : 30;
    int wait = std::min(every, 3);   // the first look soon after the first records
    while (!stop_) {
        {
            std::unique_lock<std::mutex> g(filesMx_);
            filesWake_.wait_for(g, std::chrono::seconds(wait), [this] { return bool(stop_); });
        }
        if (stop_) break;
        files_->poll(listener_, mx_);
        wait = files_->polls() == 0 ? std::min(every, 3) : every;
    }
}

void LiveSession::stop() {
    {
        std::lock_guard<std::mutex> g(filesMx_);
        stop_ = true;
    }
    filesWake_.notify_all();
    if (filesWorker_ && filesWorker_->joinable()) filesWorker_->join();
    filesWorker_.reset();
    if (worker_ && worker_->joinable()) worker_->join();
    worker_.reset();
    cap_.close();
}

QString LiveSession::error() const {
    std::lock_guard<std::mutex> g(mx_);
    return error_;
}

void LiveSession::run() {
    auto fail = [this](const QString &e) {
        std::lock_guard<std::mutex> g(mx_);
        error_ = e;
    };
    if (o_.source == Network) {
        CaptureRing ring(o_.recordDir);
        bool ringOk = true;
        QElapsedTimer sinceUnknown;
        sinceUnknown.start();
        while (!stop_) {
            CapturedPacket p;
            const int r = cap_.next(&p);
            if (r < 0) {
                fail(cap_.error());
                break;
            }
            if (r == 1) {
                if (ringOk) {
                    QString err;
                    if (!ring.write(p, &err)) {
                        ringOk = false;
                        fail(QStringLiteral("Recording stopped: %1").arg(err));
                    } else {
                        std::lock_guard<std::mutex> g(mx_);
                        recording_ = ring.currentFile();
                    }
                }
                std::lock_guard<std::mutex> g(mx_);
                listener_.add(p);
            }
            if (sinceUnknown.elapsed() > 5000) {
                sinceUnknown.restart();
                dropped_ = cap_.dropped();
                writeUnknown();
            }
        }
        ring.close();
        writeUnknown();
        cap_.close();
        running_ = false;
        return;
    }
    // replay of a file, or of the simulated cycler's capture made here
    if (o_.source == Simulated) {
        BtsSimOptions so = o_.sim;
        QString err;
        StepVoltageLimits limits;
        if (!reader_.openData(simulatedBtsCapture(so, &limits), &err)) {
            fail(err);
            running_ = false;
            return;
        }
        std::lock_guard<std::mutex> g(mx_);
        for (int c = 1; c <= so.channels; ++c) listener_.setVoltageLimits(so.testKey(c), limits);
    }
    const qint64 total = std::max<qint64>(1, reader_.size());
    QElapsedTimer wall;
    wall.start();
    double t0 = -1;
    CapturedPacket p;
    int n = 0;
    while (!stop_ && reader_.next(&p)) {
        if (t0 < 0) t0 = p.time;
        if (o_.speed > 0) {
            const double due = (p.time - t0) / o_.speed;   // s after the start
            for (;;) {
                const double elapsed = wall.elapsed() / 1000.0;
                const double left = due - elapsed;
                if (left <= 0 || stop_) break;
                {
                    std::lock_guard<std::mutex> g(mx_);
                    replayTime_ = std::max(replayTime_, t0 + elapsed * o_.speed);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(qint64(std::min(0.1, left) * 1000) + 1));
            }
        }
        if (stop_) break;
        {
            std::lock_guard<std::mutex> g(mx_);
            listener_.add(p);
            replayTime_ = std::max(replayTime_, p.time);
        }
        if (++n % 64 == 0) progress_ = double(reader_.position()) / double(total);
        if (o_.speed <= 0 && n % 2000 == 0) std::this_thread::yield();
    }
    if (!reader_.error().isEmpty()) fail(reader_.error());
    if (!stop_) progress_ = 1;
    running_ = false;
}

void LiveSession::writeUnknown() {
    BtsStats s;
    {
        std::lock_guard<std::mutex> g(mx_);
        if (!listener_.unknownChanged()) return;
        s = listener_.stats();
    }
    QDir().mkpath(o_.recordDir);
    QFile f(unknownFile());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return;
    QTextStream t(&f);
    t << "first seen,frame version,type,length (bytes),direction,count\n";
    for (const BtsUnknown &u : s.unknown)
        t << QDateTime::fromMSecsSinceEpoch(qint64(u.firstTime * 1000)).toString(Qt::ISODate) << ','
          << QStringLiteral("0x") + QString::number(u.version, 16).toUpper().rightJustified(2, QLatin1Char('0')) << ','
          << QStringLiteral("0x") + QString::number(u.type, 16).toUpper().rightJustified(4, QLatin1Char('0')) << ','
          << u.length << ',' << (u.fromPc ? "PC to cycler" : "cycler to PC") << ',' << u.count << '\n';
}

QString LiveSession::unknownFile() const { return QDir(o_.recordDir).filePath(QStringLiteral("unknown-messages.csv")); }

QString LiveSession::recordingFile() const {
    std::lock_guard<std::mutex> g(mx_);
    return recording_;
}

LiveSession::OverviewSnapshot LiveSession::overviewSnapshot() const {
    std::lock_guard<std::mutex> g(mx_);
    const double now = o_.source == Network ? QDateTime::currentMSecsSinceEpoch() / 1000.0 : replayTime_;
    return {listener_.channels(), now, running_, listener_.stats()};
}
BtsStats LiveSession::stats() const {
    std::lock_guard<std::mutex> g(mx_);
    return listener_.stats();
}
std::optional<LiveSession::TestSnapshot> LiveSession::testSnapshot(
    const BtsTestKey &k, const std::optional<TestState> &previous) const {
    std::lock_guard<std::mutex> g(mx_);
    const auto *channel = listener_.channel(k.ch);
    const auto *reading = channel && channel->testId == k.testId ? btsReading(*channel) : nullptr;
    const BtsStats stats = listener_.stats();
    const TestState state{listener_.version(k), running_ && reading && reading->state == BtsRunning,
                          stats.holes, stats.lostBytes};
    if (previous && state.version == previous->version && state.unfinished == previous->unfinished &&
        state.holes == previous->holes && state.lostBytes == previous->lostBytes) return std::nullopt;
    TestSnapshot snap{state, listener_.data(k), listener_.mergedFiles(k), listener_.gaps(k), {}, {}};
    if (files_) {
        snap.history = files_->notes(k);
        snap.fileProblems = files_->problems();
    }
    return snap;
}
bool LiveSession::merge(const CyclerData &file, BtsTestKey *matched) {
    std::lock_guard<std::mutex> g(mx_);
    return listener_.merge(file, matched);
}
