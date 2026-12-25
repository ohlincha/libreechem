#include "cycler/livesession.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QSaveFile>
#include <QTextStream>
#include <chrono>
#include <deque>

using namespace echem;

namespace {
double arrivalTime() {
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    static const double epoch = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    return epoch + duration<double>(steady_clock::now() - start).count();
}
}


LiveSession::LiveSession(const Options &o) : o_(o), listener_(o.port) {}

LiveSession::~LiveSession() { stop(); }

bool LiveSession::start(QString *error) {
    stop_ = false;
    listener_.setTemperatures(o_.temperatures);
    if (o_.source == Network) {
        if (!cap_.open(o_.iface, o_.port, error)) return false;
    } else if (o_.source == Replay) {
        if (!reader_.open(o_.path, error)) return false;
    }
    running_ = true;
    worker_ = std::make_unique<std::thread>([this] {
        run();
        {
            std::lock_guard<std::mutex> g(filesMx_);
            stop_ = true;
        }
        filesWake_.notify_all();
    });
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
        files_->poll(listener_, mx_, 0, &stop_);
        // while a test heard still lacks its history, look again soon (the files are found within seconds, not
        // minutes); once every test has it, every 30 s
        bool missing;
        {
            std::lock_guard<std::mutex> g(mx_);
            missing = listener_.historyMissing();
        }
        // (for the first 10 minutes: a test whose file is not on this PC must not keep the disk busy)
        wait = (files_->polls() == 0 || (missing && files_->polls() < 120)) ? std::min(every, 5) : every;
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
    std::lock_guard<std::mutex> g(statusMx_);
    return error_;
}

void LiveSession::run() {
    auto fail = [this](const QString &e) {
        std::lock_guard<std::mutex> g(statusMx_);
        error_ = e;
    };
    if (o_.source == Network) {
        CaptureRing ring(o_.recordDir);
        bool ringOk = true;
        std::mutex queueMutex;
        std::condition_variable queueReady;
        std::deque<CapturedPacket> queue;
        qint64 queuedBytes = 0, queueDrops = 0;
        bool drain = false;
        // Keep capture and recording moving even while a UI snapshot or a
        // history merge holds the decoder mutex.
        std::thread decoder([&] {
            for (;;) {
                CapturedPacket packet;
                bool have = false;
                {
                    std::unique_lock<std::mutex> lock(queueMutex);
                    queueReady.wait_for(lock, std::chrono::milliseconds(200), [&] { return drain || !queue.empty(); });
                    if (queue.empty() && drain) break;
                    if (!queue.empty()) {
                        packet = std::move(queue.front());
                        queue.pop_front();
                        queuedBytes -= packet.data.size();
                        have = true;
                    }
                }
                std::lock_guard<std::mutex> lock(mx_);
                if (have) listener_.add(packet);
                else listener_.tick(arrivalTime());
            }
        });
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
                        std::lock_guard<std::mutex> g(statusMx_);
                        recording_ = ring.currentFile();
                    }
                }
                p.time = arrivalTime();
                {
                    std::lock_guard<std::mutex> lock(queueMutex);
                    if (queue.size() < 65536 && queuedBytes + p.data.size() <= 64 * 1024 * 1024) {   // bounded: a burst after BTS was away
                        queuedBytes += p.data.size();
                        queue.push_back(std::move(p));
                    } else {
                        ++queueDrops;
                    }
                }
                queueReady.notify_one();
            }
            if (sinceUnknown.elapsed() > 5000) {
                sinceUnknown.restart();
                dropped_ = cap_.dropped() + queueDrops;
                writeUnknown();
            }
        }
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            drain = true;
        }
        queueReady.notify_all();
        decoder.join();
        dropped_ = cap_.dropped() + queueDrops;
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
        CyclePlan plan;
        if (!reader_.openData(simulatedBtsCapture(so, &limits, &plan), &err)) {
            fail(err);
            running_ = false;
            return;
        }
        std::lock_guard<std::mutex> g(mx_);
        for (int c = 1; c <= so.channels; ++c) {
            listener_.setVoltageLimits(so.testKey(c), limits);
            listener_.setPlan(so.testKey(c), plan);
        }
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
            if (o_.source == Simulated && o_.temperatures)   // the simulated room: 23 °C, a degree up and down in a day
                o_.temperatures->add(qint64(p.time * 1000), 23 + std::sin(p.time * 6.283185307 / 86400));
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
        std::unique_lock<std::mutex> g(mx_, std::try_to_lock);
        if (!g || !listener_.unknownChanged()) return;
        s = listener_.stats();
    }
    if (!localBtsPath(o_.recordDir) || !QDir().mkpath(o_.recordDir) || !localBtsPath(unknownFile())) return;
    QSaveFile f(unknownFile());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return;
    QTextStream t(&f);
    t << "first seen,frame version,type,length (bytes),direction,count\n";
    for (const BtsUnknown &u : s.unknown)
        t << QDateTime::fromMSecsSinceEpoch(qint64(u.firstTime * 1000)).toString(Qt::ISODate) << ','
          << QStringLiteral("0x") + QString::number(u.version, 16).toUpper().rightJustified(2, QLatin1Char('0')) << ','
          << QStringLiteral("0x") + QString::number(u.type, 16).toUpper().rightJustified(4, QLatin1Char('0')) << ','
          << u.length << ',' << (u.fromPc ? "PC to cycler" : "cycler to PC") << ',' << u.count << '\n';
    t.flush();
    f.commit();
}

QString LiveSession::unknownFile() const { return QDir(o_.recordDir).filePath(QStringLiteral("unknown-messages.csv")); }

QString LiveSession::recordingFile() const {
    std::lock_guard<std::mutex> g(statusMx_);
    return recording_;
}

LiveSession::OverviewSnapshot LiveSession::overviewSnapshot() const {
    std::lock_guard<std::mutex> g(mx_);
    const double now = o_.source == Network ? arrivalTime() : replayTime_;
    return {listener_.channels(), now, running_, listener_.stats()};
}
BtsStats LiveSession::stats() const {
    std::lock_guard<std::mutex> g(mx_);
    return listener_.stats();
}
std::optional<LiveSession::TestSnapshot> LiveSession::testSnapshot(
    const BtsTestKey &k, const std::optional<TestState> &previous) const {
    std::lock_guard<std::mutex> g(mx_);
    const BtsStats stats = listener_.stats();
    const TestState state{listener_.version(k), listener_.unfinished(k),
                          stats.holes, stats.lostBytes, files_ ? files_->revision() : 0};
    if (previous && state.version == previous->version && state.unfinished == previous->unfinished &&
        state.holes == previous->holes && state.lostBytes == previous->lostBytes &&
        state.fileRevision == previous->fileRevision) return std::nullopt;
    TestSnapshot snap{state, listener_.data(k), listener_.mergedFiles(k), listener_.gaps(k), {}, {}};
    if (files_) {
        snap.history = files_->notes(k);
        snap.fileProblems = files_->problems();
    }
    return snap;
}
void LiveSession::setCyclesInTotal(const BtsTestKey &k, int cycles) {
    std::lock_guard<std::mutex> g(mx_);
    listener_.setCyclesInTotal(k, cycles);
}
void LiveSession::setPlan(const BtsTestKey &k, const CyclePlan &plan, bool replace) {
    std::lock_guard<std::mutex> g(mx_);
    if (replace || listener_.plan(k).isEmpty()) listener_.setPlan(k, plan);
}
CyclePlan LiveSession::plan(const BtsTestKey &k) const {
    std::lock_guard<std::mutex> g(mx_);
    return listener_.plan(k);
}
bool LiveSession::merge(const CyclerData &file, BtsTestKey *matched) {
    std::lock_guard<std::mutex> g(mx_);
    return listener_.merge(file, matched);
}
