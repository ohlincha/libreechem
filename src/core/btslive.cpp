#include "btslive.h"

#include "core/cyclesim.h"
#include "core/neware.h"

#include <QtEndian>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <QSet>
#include <cstring>

namespace echem {

namespace {

template <typename T>
T le(const char *p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return qFromLittleEndian(v);
}
float lef(const char *p) {
    const quint32 u = le<quint32>(p);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}
double led(const char *p) {
    const quint64 u = le<quint64>(p);
    double d;
    std::memcpy(&d, &u, 8);
    return d;
}
template <typename T>
void put(QByteArray &b, int at, T v) {
    v = qToLittleEndian(v);
    std::memcpy(b.data() + at, &v, sizeof(T));
}

constexpr qsizetype kFlowLimit = 256;      // TCP connections followed at once (idle ones expire)
constexpr qsizetype kChannelLimit = 1024;   // channels kept (idle ones go first)
constexpr qsizetype kTestLimit = 2048;     // tests kept (ones not running go first)
constexpr double kMaxTestSeconds = 100.0 * 366 * 86400;

// records: the test time bounds the step time. Status messages: their "test time" field is not that (values near
// 1e16 in the downstairs capture), so it is not checked there
template <class Reading>
bool validReading(const Reading &r, bool times = true) {
    return r.channel >= 1 && r.channel <= 256 && (!times || (r.testTime <= kMaxTestSeconds && r.stepTime <= r.testTime + 1)) &&
           std::isfinite(r.stepTime) && r.stepTime >= 0 &&
           std::isfinite(r.v) && std::abs(r.v) < 100 && std::isfinite(r.i) &&
           std::isfinite(r.qCharge) && std::isfinite(r.qDischarge) &&
           std::isfinite(r.eCharge) && std::isfinite(r.eDischarge);
}

const QByteArray kMagic(8, char(0xff));

// the unit's clock: Y u16, M, D, h, m, s (local wall time)
QDateTime clockAt(const char *p) {
    const uchar *u = reinterpret_cast<const uchar *>(p);
    const QDate d{int(le<quint16>(p)), int{u[2]}, int{u[3]}};
    const QTime t{int{u[4]}, int{u[5]}, int{u[6]}};
    return d.isValid() && t.isValid() ? QDateTime(d, t) : QDateTime();
}
void putClock(QByteArray &b, int at, const QDateTime &dt) {
    const QDate d = dt.date();
    const QTime t = dt.time();
    put<quint16>(b, at, quint16(d.year()));
    b[at + 2] = char(d.month()), b[at + 3] = char(d.day());
    b[at + 4] = char(t.hour()), b[at + 5] = char(t.minute()), b[at + 6] = char(t.second());
}

}  // namespace

// =====================================================================================================================
// TCP

QByteArray TcpStream::add(quint32 seq, quint8 flags, const QByteArray &payload, bool *hole, double now) {
    if (flags & TcpSyn) {
        started_ = true;
        nextSeq_ = ++seq;
        nextPos_ = 0;
        pending_.clear();
        pendingBytes_ = 0;
    }
    if (!started_ && !payload.isEmpty()) {
        started_ = true;
        nextSeq_ = seq;
        nextPos_ = 0;
    }
    if (!payload.isEmpty()) {
        const qint64 p = unwrap(seq);
        if (p + payload.size() > nextPos_) {
            if (pending_.empty()) pendingSince_ = now;
            auto it = pending_.find(p);
            if (it == pending_.end() || it->second.size() < payload.size()) {
                if (it != pending_.end()) pendingBytes_ -= it->second.size();
                pending_[p] = payload;
                pendingBytes_ += payload.size();
            }
        }
    }
    return flush(now, (flags & (TcpFin | TcpRst)) || pendingBytes_ > 256 * 1024 || pending_.size() > 200, hole);
}

bool TcpStream::gapAcknowledged(quint32 ack) const {
    return !pending_.empty() && pending_.begin()->first > nextPos_ && unwrap(ack) > pending_.begin()->first;
}

QByteArray TcpStream::flush(double now, bool force, bool *hole) {
    if (hole) *hole = false;
    QByteArray out;
    while (!pending_.empty()) {
        auto it = pending_.begin();
        if (it->first > nextPos_) {
            if (!out.isEmpty() || (!force && now - pendingSince_ < 2)) break;
            const qint64 missing = it->first - nextPos_;
            lost_ += missing;
            ++holes_;
            if (hole) *hole = true;
            nextSeq_ += quint32(missing);
            nextPos_ = it->first;
        }
        const qint64 end = it->first + it->second.size();
        if (end > nextPos_) {
            const QByteArray piece = it->second.mid(nextPos_ - it->first);
            out += piece;
            nextSeq_ += quint32(piece.size());
            nextPos_ = end;
        }
        pendingBytes_ -= it->second.size();
        pending_.erase(it);
    }
    return out;
}

// =====================================================================================================================
// frames

QByteArray makeBtsFrame(quint8 version, quint8 addr, quint16 type, const QByteArray &payload) {
    QByteArray f = kMagic;
    const int n = 8 + 1 + 1 + 2 + 2 + int(payload.size()) + 2;
    f.append(char(version));
    f.append(char(addr));
    f.append(char(n & 0xff));
    f.append(char(n >> 8));
    f.append(char(type >> 8));
    f.append(char(type & 0xff));
    f += payload;
    quint8 s = 0;
    for (int k = 8; k < f.size(); ++k) s = quint8(s + uchar(f[k]));
    f.append(char(s));
    f.append(char(0x5a));
    return f;
}

void BtsFramer::feed(const QByteArray &bytes) { buf_ += bytes; }

void BtsFramer::reset() {
    skipped_ += buf_.size();
    buf_.clear();
}

bool BtsFramer::next(BtsFrame *out, bool resync) {
    qsizetype cursor = 0;
    for (;;) {
        const qsizetype i = buf_.indexOf(kMagic, cursor);
        if (i < 0) {
            qsizetype keep = 0;
            while (keep < 7 && keep < buf_.size() && uchar(buf_[buf_.size() - 1 - keep]) == 0xff) ++keep;
            skipped_ += buf_.size() - keep;
            buf_ = buf_.right(keep);
            return false;
        }
        const char *b = buf_.constData() + i;
        if (buf_.size() - i < 12) {
            skipped_ += i;
            buf_.remove(0, i);
            return false;
        }
        const int n = le<quint16>(b + 10);
        if (uchar(b[8]) == 0xff || n < 15) {
            if (uchar(b[8]) != 0xff) ++bad_;
            cursor = i + 1;
            continue;
        }
        if (buf_.size() - i < n) {
            if (resync) {
                ++bad_;
                cursor = i + 1;
                continue;
            }
            skipped_ += i;
            buf_.remove(0, i);
            return false;
        }
        quint8 sum = 0;
        if (uchar(b[n - 1]) == 0x5a)
            for (int k = 8; k < n - 2; ++k) sum = quint8(sum + uchar(b[k]));
        if (uchar(b[n - 1]) != 0x5a || sum != uchar(b[n - 2])) {
            ++bad_;
            cursor = i + 1;
            continue;
        }
        out->version = uchar(b[8]);
        out->addr = uchar(b[9]);
        out->type = quint16(uchar(b[12]) << 8 | (n >= 16 ? uchar(b[13]) : 0));
        out->payload = n > 16 ? QByteArray(b + 14, n - 16) : QByteArray();
        skipped_ += i;
        buf_.remove(0, i + n);
        return true;
    }
}

// =====================================================================================================================
// records and status

QString btsStateName(int state) {
    switch (state) {
    case BtsRunning: return QStringLiteral("Running");
    case BtsUserStop: return QStringLiteral("Stopped");
    case BtsProtection: return QStringLiteral("Protection stop");
    case 0: return QStringLiteral("Idle");
    default: return QStringLiteral("State %1").arg(state);
    }
}

bool decodeRecordA(const char *b, int len, BtsRecord *r) {
    if (len < 94 || uchar(b[0]) != 0x55) return false;
    const double m = newareRangeMa(le<qint32>(b + 82));   // mA per raw unit (the range field: -1 = 10 nA)
    if (!std::isfinite(m)) return false;
    r->unit = uchar(b[1]);
    r->channel = le<quint16>(b + 2);
    r->testId = le<quint32>(b + 4);
    r->seq = le<quint32>(b + 8);
    const quint32 cycle = le<quint32>(b + 12);
    if (cycle >= 10000000) return false;
    r->cycle = int(cycle) + 1;
    r->step = uchar(b[16]);
    r->stepCode = uchar(b[17]);
    r->stepTime = double(le<quint64>(b + 23)) / 1000;
    r->v = le<qint32>(b + 31) / 1e4;
    r->i = le<qint32>(b + 35) * m / 1000;
    // capacity and energy: raw × m in mA·s (mW·s) -> Ah (Wh)
    r->qCharge = std::fabs(double(le<qint64>(b + 43))) * m / 3.6e6;
    r->qDischarge = std::fabs(double(le<qint64>(b + 51))) * m / 3.6e6;
    r->eCharge = std::fabs(double(le<qint64>(b + 59))) * m / 3.6e6;
    r->eDischarge = std::fabs(double(le<qint64>(b + 67))) * m / 3.6e6;
    r->at = clockAt(b + 75);
    r->testTime = double(le<quint64>(b + 86)) / 1000;
    return validReading(*r) && r->unit >= 1 && r->unit <= 64 && r->testId && r->seq;
}

QByteArray encodeRecordA(const BtsRecord &r) {
    QByteArray b(94, '\0');
    b[0] = char(0x55);
    b[1] = char(r.unit);
    put<quint16>(b, 2, quint16(r.channel));
    put<quint32>(b, 4, r.testId);
    put<quint32>(b, 8, r.seq);
    put<quint32>(b, 12, quint32(std::max(0, r.cycle - 1)));
    b[16] = char(r.step);
    b[17] = char(r.stepCode);
    put<quint64>(b, 23, quint64(std::llround(r.stepTime * 1000)));
    put<qint32>(b, 31, qint32(std::lround(r.v * 1e4)));
    put<qint32>(b, 35, qint32(std::lround(r.i * 1e8)));   // 10 nA
    put<qint64>(b, 43, qint64(std::llround(r.qCharge * 3.6e11)));
    put<qint64>(b, 51, qint64(std::llround(r.qDischarge * 3.6e11)));
    put<qint64>(b, 59, qint64(std::llround(r.eCharge * 3.6e11)));
    put<qint64>(b, 67, qint64(std::llround(r.eDischarge * 3.6e11)));
    putClock(b, 75, r.at);
    put<qint32>(b, 82, -1);
    put<quint64>(b, 86, quint64(std::llround(r.testTime * 1000)));
    return b;
}

bool decodeRecordB(const char *b, int len, BtsRecord *r) {
    if (len < 95 || uchar(b[0]) != 0x55) return false;
    r->unit = uchar(b[1]);
    r->channel = le<quint16>(b + 2);
    r->testId = le<quint32>(b + 4);
    r->seq = le<quint32>(b + 8);
    const quint32 cycle = le<quint32>(b + 12);
    if (cycle >= 10000000) return false;
    r->cycle = int(cycle) + 1;
    r->step = le<quint16>(b + 16);
    r->stepCode = uchar(b[18]);
    r->stepTime = double(le<quint64>(b + 24)) / 1000;
    r->v = double(lef(b + 32)) / 1e4;
    r->i = double(lef(b + 36)) / 1000;
    // mA·s and mW·s as doubles
    r->qCharge = std::fabs(led(b + 44)) / 3.6e6;
    r->qDischarge = std::fabs(led(b + 52)) / 3.6e6;
    r->eCharge = std::fabs(led(b + 60)) / 3.6e6;
    r->eDischarge = std::fabs(led(b + 68)) / 3.6e6;
    r->at = clockAt(b + 76);
    r->testTime = double(le<quint64>(b + 87)) / 1000;
    return validReading(*r) && r->unit >= 1 && r->unit <= 64 && r->testId && r->seq;
}

bool decodeStatusA(const char *b, int len, BtsStatus *s) {
    if (len < 93 || uchar(b[0]) != 0x55) return false;
    double m = newareRangeMa(le<qint32>(b + 65));
    if (!std::isfinite(m)) return false;
    s->channel = uchar(b[1]);
    const quint32 cycle = le<quint32>(b + 3);
    if (cycle >= 10000000) return false;
    s->cycle = int(cycle) + 1;
    s->step = uchar(b[7]);
    s->stepCode = uchar(b[8]);
    s->state = uchar(b[9]);
    s->stepTime = double(le<quint64>(b + 13)) / 1000;
    s->v = le<qint32>(b + 21) / 1e4;
    s->i = le<qint32>(b + 25) * m / 1000;
    s->qCharge = std::fabs(double(le<qint64>(b + 33))) * m / 3.6e6;
    s->qDischarge = std::fabs(double(le<qint64>(b + 41))) * m / 3.6e6;
    s->eCharge = std::fabs(double(le<qint64>(b + 49))) * m / 3.6e6;
    s->eDischarge = std::fabs(double(le<qint64>(b + 57))) * m / 3.6e6;
    s->testTime = double(le<quint64>(b + 73)) / 1000;
    s->testId = le<quint32>(b + 89);
    return validReading(*s, false);
}

QByteArray encodeStatusA(const BtsStatus &s) {
    QByteArray b(100, '\0');
    b[0] = char(0x55);
    b[1] = char(s.channel);
    put<quint32>(b, 3, quint32(std::max(0, s.cycle - 1)));
    b[7] = char(s.step);
    b[8] = char(s.stepCode);
    b[9] = char(s.state);
    put<quint64>(b, 13, quint64(std::llround(s.stepTime * 1000)));
    put<qint32>(b, 21, qint32(std::lround(s.v * 1e4)));
    put<qint32>(b, 25, qint32(std::lround(s.i * 1e8)));
    b[31] = char(s.step);
    put<qint64>(b, 33, qint64(std::llround(s.qCharge * 3.6e11)));
    put<qint64>(b, 41, qint64(std::llround(s.qDischarge * 3.6e11)));
    put<qint64>(b, 49, qint64(std::llround(s.eCharge * 3.6e11)));
    put<qint64>(b, 57, qint64(std::llround(s.eDischarge * 3.6e11)));
    put<qint32>(b, 65, -1);
    put<quint64>(b, 73, quint64(std::llround(s.testTime * 1000)));
    put<quint32>(b, 89, s.testId);
    for (int k = 93; k < 99; ++k) b[k] = char(0xff);
    return b;
}

bool decodeStatusB(const char *b, int len, BtsStatus *s) {
    if (len < 94 || uchar(b[0]) != 0x55) return false;
    s->channel = uchar(b[1]);
    const quint32 cycle = le<quint32>(b + 3);
    if (cycle >= 10000000) return false;
    s->cycle = int(cycle) + 1;
    s->step = le<quint16>(b + 7);
    s->stepCode = uchar(b[9]);
    s->state = uchar(b[10]);
    s->stepTime = double(le<quint64>(b + 14)) / 1000;
    s->v = double(lef(b + 22)) / 1e4;
    s->i = double(lef(b + 26)) / 1000;
    s->qCharge = std::fabs(led(b + 34)) / 3.6e6;
    s->qDischarge = std::fabs(led(b + 42)) / 3.6e6;
    s->eCharge = std::fabs(led(b + 50)) / 3.6e6;
    s->eDischarge = std::fabs(led(b + 58)) / 3.6e6;
    s->testTime = double(le<quint64>(b + 70)) / 1000;
    s->testId = le<quint32>(b + 90);
    return validReading(*s, false);
}

CyclePlan decodeBtsPlan(const QByteArray &p, QByteArray *id) {
    // 00 | identifier 16 | ? 01 01 | ? u32 | bytes of all steps u32 | steps u16 | ? 3 bytes | the steps
    constexpr int kHead = 1 + 16 + 2 + 4 + 4 + 2 + 3;
    if (p.size() < kHead || p[0] != 0 || p[17] != 1 || p[18] != 1) return {};
    const char *b = p.constData();
    if (id) *id = p.mid(1, 16);
    const int count = le<quint16>(b + 27);
    if (qint64(le<quint32>(b + 23)) != p.size() - kHead || count < 2) return {};
    CyclePlan plan;
    qsizetype at = kHead;
    for (int k = 1; k <= count; ++k) {
        // length u16 | number u16, twice | type u8 | ? 3 bytes | flags u32 | 00 | settings | ... 12 bytes at the end
        if (at + 27 > p.size()) return {};
        const char *s = b + at;
        const int len = le<quint16>(s), type = uchar(s[6]);
        if (len < 27 || at + len > p.size() || le<quint16>(s + 2) != k || le<quint16>(s + 4) != k) return {};
        // the settings between the head and the tail; the tail starts with a fixed mark
        const quint32 flags = le<quint32>(s + 10);
        const int settings = len - 15 - (flags == 0x81 ? 21 : 12);
        if ((flags != 0x80 && flags != 0x81) || s[14] != 0 || settings < 0 ||
            QByteArrayView(s + 15 + settings, 8) != QByteArray::fromHex("4200000067000000")) return {};
        PlanStep step;
        step.kind = newareStep(type);
        step.end = type == kNewareEndStep;
        if (type == 5) {   // 01 <first step u32> 01 <times u32>
            if (settings != 10 || s[15] != 1 || s[20] != 1) return {};
            const quint32 start = le<quint32>(s + 16), times = le<quint32>(s + 21);
            if (start >= quint32(k) || times > 10000000) return {};
            step.loop = true;
            step.startStep = int(start);
            step.count = int(times);
        } else if (step.end) {
            if (settings != 0) return {};
        } else if (!newareKnownStep(type) || step.kind == CycStep::Other) {
            return {};   // a kind of step not known: it may jump
        } else if (type == 4) {   // 04 <time u64, ms>
            const quint64 ms = settings == 9 ? le<quint64>(s + 16) : 0;
            if (settings != 9 || s[15] != 4 || !ms || ms > quint64(kMaxTestSeconds * 1000)) return {};
            step.seconds = double(ms) / 1000;
        } else if (settings % 5 || settings < 5 || settings > 25) {   // one to five of <kind u8> <value>: more may be a jump
            return {};
        } else if (settings == 10 && ((type == 1 && s[15] == 6 && s[20] == 4) || (type == 2 && s[15] == 4 && s[20] == 6))) {   // <current f32, mA>, <voltage f32>
            const float i = std::abs(lef(s + 16));
            if (std::isfinite(i)) step.current = double(i);
        }
        plan << step;
        at += len;
    }
    return at == p.size() && usablePlan(plan) ? plan : CyclePlan{};
}

bool decodeBtsStart(const QByteArray &p, BtsStartInfo *s) {
    // 00 | identifier 16 | 01 00 | sub-unit u8 | channel u8 | test ID u32
    if (p.size() != 25 || p[0] != 0 || p[17] != 1 || p[18] != 0) return false;
    s->id = p.mid(1, 16);
    s->unit = uchar(p[19]);
    s->channel = uchar(p[20]);
    s->testId = le<quint32>(p.constData() + 21);
    return s->unit >= 1 && s->unit <= 64 && s->channel >= 1 && s->testId;
}

const BtsStatus *btsReading(const BtsChannelInfo &c) {
    const bool record = c.records > 0 && c.recordReading.testId == c.testId;
    if (c.hasStatus && !c.status.testId &&
        (c.status.state == BtsProtection || c.status.state == BtsUserStop || c.status.stepCode == kNewareEndStep) &&
        (!record || c.statusTime >= c.lastRecordTime)) return &c.status;
    if (c.hasStatus && c.status.testId == c.testId &&
        (!record || c.status.state != BtsRunning || c.statusTime >= c.lastRecordTime ||
         c.status.testTime > c.recordReading.testTime)) return &c.status;
    if (record) return &c.recordReading;
    return nullptr;
}

double btsTestSeconds(const BtsChannelInfo &c) {
    const auto sure = [](const BtsStatus &s) { return s.testTime > 0 && s.testTime <= kMaxTestSeconds && s.stepTime <= s.testTime + 1; };
    if (!c.testId) return NAN;
    if (c.records > 0 && c.recordReading.testId == c.testId && sure(c.recordReading)) return c.recordReading.testTime;
    return c.hasStatus && c.status.testId == c.testId && sure(c.status) ? c.status.testTime : NAN;
}

QString elapsedText(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) return {};
    const auto min = qint64(seconds / 60), h = min / 60;
    if (h >= 24) return QStringLiteral("%1 d %2 h").arg(h / 24).arg(h % 24);
    if (h) return QStringLiteral("%1 h %2 min").arg(h).arg(min % 60);
    return min ? QStringLiteral("%1 min").arg(min) : QStringLiteral("< 1 min");
}

BtsTile btsTile(const BtsChannelInfo &c) {
    const BtsStatus *s = btsReading(c);
    if (!s) return BtsTile::NoData;
    if (s->state == BtsProtection) return BtsTile::Protected;
    if (s->state == BtsUserStop) return BtsTile::Stopped;
    if (s->state != BtsRunning) {
        if (s->stepCode == kNewareEndStep) return BtsTile::Finished;
        return s->state == 0 ? BtsTile::Idle : BtsTile::Stopped;
    }
    if (s->step == 0 && s->stepCode == 0) return BtsTile::NoData;
    const CycStep k = newareStep(s->stepCode);
    if (k == CycStep::CvCharge) return BtsTile::Cv;
    if (isCharge(k)) return BtsTile::Charge;
    if (isDischarge(k)) return BtsTile::Discharge;
    if (k == CycStep::Rest || k == CycStep::Ocv || k == CycStep::Pause) return BtsTile::Rest;
    return s->i > 0 ? BtsTile::Charge : s->i < 0 ? BtsTile::Discharge : BtsTile::Rest;
}

QString btsTileName(BtsTile t) {
    switch (t) {
    case BtsTile::Charge: return QStringLiteral("Charge");
    case BtsTile::Discharge: return QStringLiteral("Discharge");
    case BtsTile::Cv: return QStringLiteral("CV");
    case BtsTile::Rest: return QStringLiteral("Rest");
    case BtsTile::Stopped: return QStringLiteral("Stopped");
    case BtsTile::Finished: return QStringLiteral("Finished");
    case BtsTile::Protected: return QStringLiteral("Protection");
    case BtsTile::Idle: return QStringLiteral("Idle");
    case BtsTile::NoData: return QStringLiteral("No data");
    }
    return {};
}

std::optional<double> btsVoltageLevel(const BtsChannelInfo &c) {
    const auto *reading = btsReading(c);
    if (!reading || !std::isfinite(reading->v)) return std::nullopt;
    const auto valid = [](VoltageRange range) {
        return std::isfinite(range.lower) && std::isfinite(range.upper) && range.lower < range.upper;
    };
    auto range = c.voltageLimits.value(reading->step);
    if (!valid(range) && c.chargeEnd && c.dischargeEnd) range = c.observedVoltage;
    if (!valid(range)) return std::nullopt;
    return (std::clamp(reading->v, range.lower, range.upper) - range.lower) / (range.upper - range.lower);
}

bool btsSeveralUnits(const QVector<BtsChannelInfo> &channels) {
    return std::any_of(channels.cbegin(), channels.cend(), [&](const auto &c) { return c.key.ip != channels.first().key.ip; });
}

double btsLastHeard(const BtsChannelInfo &c) {
    return std::max({c.lastHeardTime, c.statusTime, c.lastRecordTime});
}

bool btsStale(const BtsChannelInfo &c, double now, double after) {
    const double last = btsLastHeard(c);
    return last > 0 && now - last > after;
}

QString btsChannelName(const BtsChannelKey &k) {
    return QStringLiteral("%1-%2-%3").arg(k.ip & 0xff).arg(k.unit).arg(k.channel);
}
QString btsShortName(const BtsChannelKey &k, bool withUnit) {
    return withUnit ? btsChannelName(k) : QStringLiteral("%1-%2").arg(k.unit).arg(k.channel);
}
QString btsChannelLabel(const BtsChannelKey &k) {
    return QStringLiteral("Unit %1 · channel %2-%3").arg(k.ip & 0xff).arg(k.unit).arg(k.channel);
}

// =====================================================================================================================
// the listener

static void observeVoltage(VoltageRange &range, double v) {
    if (!std::isfinite(v)) return;
    range.lower = std::fmin(range.lower, v);
    range.upper = std::fmax(range.upper, v);
}
// before: the direction of the value before this one
static void observeStep(BtsChannelInfo &c, int &before, CycStep kind, double v) {
    if (kind != CycStep::Pause) {
        const int now = isCharge(kind) ? 1 : isDischarge(kind) ? -1 : 0;
        if (before == 1 && now != 1) c.chargeEnd = true;
        if (before == -1 && now != -1) c.dischargeEnd = true;
        before = now;
    }
    observeVoltage(c.observedVoltage, v);
}

void BtsListener::add(const CapturedPacket &p) {
    ++stats_.packets;
    TcpSegment s;
    if (parseTcp(p, &s)) add(s);
}

void BtsListener::add(const TcpSegment &s) {
    if ((s.srcPort != port_ && s.dstPort != port_) || !std::isfinite(s.time) || s.payload.size() > 65535) return;
    tick(s.time);
    const auto key = std::make_tuple(s.srcIp, s.srcPort, s.dstIp, s.dstPort);
    const auto peer = std::make_tuple(s.dstIp, s.dstPort, s.srcIp, s.srcPort);
    if (s.flags & TcpAck) {
        const auto other = conns_.find(peer);
        if (other != conns_.end() && other->second.tcp.gapAcknowledged(s.ack)) {
            Conn &c = other->second;
            bool hole = false;
            const auto before = c.tcp.lostBytes();
            const auto bytes = c.tcp.flush(s.time, true, &hole);
            stats_.lostBytes += c.tcp.lostBytes() - before;
            streamBytes(c, bytes, hole, c.last);
        }
    }
    auto it = conns_.find(key);
    if (it == conns_.end()) {
        if (s.payload.isEmpty() && !(s.flags & TcpSyn)) return;
        if (conns_.size() >= kFlowLimit) return;
        it = conns_.emplace(key, Conn{}).first;
        it->second.fromPc = s.srcPort == port_;
        it->second.unitIp = it->second.fromPc ? s.dstIp : s.srcIp;
        if (!it->second.fromPc) ++stats_.connections;
    }
    Conn &c = it->second;
    if (s.flags & TcpSyn) {
        if (c.syn == s.seq) return;
        c.syn = s.seq;
        c.framer.reset();
        c.partialSince = -1;
        if (!(s.flags & TcpAck) && peer != key) conns_.erase(peer);
    }
    c.last = std::max(c.last, s.time);
    bool hole = false;
    const auto before = c.tcp.lostBytes();
    const QByteArray bytes = c.tcp.add(s.seq, s.flags, s.payload, &hole, s.time);
    stats_.lostBytes += c.tcp.lostBytes() - before;
    streamBytes(c, bytes, hole, s.time, s.flags & (TcpFin | TcpRst));
    if (s.flags & (TcpFin | TcpRst)) conns_.erase(it);
    if (s.flags & TcpRst) conns_.erase(peer);
}

void BtsListener::tick(double now) {
    if (now - lastTick_ < 1) return;
    lastTick_ = now;
    for (auto it = conns_.begin(); it != conns_.end();) {
        Conn &c = it->second;
        if (now - c.last > 600) {
            it = conns_.erase(it);
            continue;
        }
        bool hole = false;
        const auto before = c.tcp.lostBytes();
        const QByteArray bytes = c.tcp.flush(now, false, &hole);
        stats_.lostBytes += c.tcp.lostBytes() - before;
        streamBytes(c, bytes, hole, c.last, c.partialSince >= 0 && now - c.partialSince >= 5);
        ++it;
    }
}

void BtsListener::streamBytes(Conn &c, const QByteArray &bytes, bool hole, double now, bool resync) {
    if (hole) {
        c.framer.reset();
        c.partialSince = -1;
        ++stats_.holes;
    }
    if (bytes.isEmpty() && !resync) return;
    c.framer.feed(bytes);
    BtsFrame f;
    const auto badBefore = c.framer.badFrames();
    while (c.framer.next(&f, resync)) {
        c.partialSince = -1;
        ++stats_.frames;
        stats_.lastTime = std::max(stats_.lastTime, now);
        frame(f, c, now);
    }
    if (!c.framer.partial()) c.partialSince = -1;
    else if (c.partialSince < 0) c.partialSince = now;
    stats_.badFrames += c.framer.badFrames() - badBefore;
}

void BtsListener::frame(const BtsFrame &f, const Conn &c, double time) {
    const QByteArray &p = f.payload;
    if (c.fromPc) {
        if (f.type == BtsPlan) {
            QByteArray id;
            const CyclePlan plan = decodeBtsPlan(p, &id);
            if (!plan.isEmpty()) {
                if (sentPlans_.size() >= 64) sentPlans_.clear();   // starts that never came
                sentPlans_[{c.unitIp, id}] = plan;
                return;
            }
        } else if (f.type == BtsStart) {
            BtsStartInfo s;
            if (decodeBtsStart(p, &s)) {
                const auto sent = sentPlans_.find({c.unitIp, s.id});
                if (sent != sentPlans_.end()) {
                    setPlan({{c.unitIp, s.unit, s.channel}, s.testId}, sent->second);
                    sentPlans_.erase(sent);
                    return;
                }
            }
        }
        // the BTS PC's clock setting every 6 h (12-19 captures): 7F24, 031A <month day hour min s>, 7433
        if (f.type != BtsAck && f.type != 0x7F24 && f.type != 0x031A && f.type != 0x7433) unknown(f, true, time);
        return;
    }
    switch (f.type) {
    case BtsRecordsA:
    case BtsRecordsB: {
        if (p.size() < 6) break;
        const int n = uchar(p[1]);
        const int recLen = f.type == BtsRecordsA ? 94 : 113;
        if (n == 0 || (p.size() - 6) % n) break;
        const int stride = int(p.size() - 6) / n;
        if (stride < recLen) break;
        for (int k = 0; k < n; ++k) {
            const char *b = p.constData() + 6 + k * stride + (stride - recLen);
            BtsRecord r;
            if (f.type == BtsRecordsA ? decodeRecordA(b, recLen, &r) : decodeRecordB(b, recLen, &r)) record(r, c.unitIp, time);
        }
        return;
    }
    case BtsStatusA:
    case BtsStatusB: {
        if (p.size() < 6) break;
        const int n = uchar(p[5]);
        if (n == 0 || (p.size() - 6) % n) break;
        const int stride = int(p.size() - 6) / n;
        for (int k = 0; k < n; ++k) {
            const char *b = p.constData() + 6 + k * stride;
            BtsStatus s;
            if (f.type == BtsStatusA ? decodeStatusA(b, stride, &s) : decodeStatusB(b, stride, &s)) {
                if (f.addr < 1 || f.addr > 64) continue;
                s.unit = f.addr;
                status(s, c.unitIp, time);
            }
        }
        return;
    }
    case BtsHeartbeat:
    case BtsClock:
    case BtsPing30:
    case 0x8300:   // the unit's answers to the clock setting (12-19 captures)
    case 0xF400:
    case BtsAck: return;
    default: break;
    }
    unknown(f, false, time);
}

void BtsListener::unknown(const BtsFrame &f, bool fromPc, double time) {
    const QString key = QStringLiteral("%1-%2-%3").arg(f.version).arg(f.type).arg(fromPc);
    auto it = unknown_.find(key);
    if (it == unknown_.end()) {
        if (unknown_.size() >= 256) return;
        BtsUnknown u;
        u.version = f.version;
        u.type = f.type;
        u.length = int(f.payload.size()) + 16;
        u.fromPc = fromPc;
        u.firstTime = time;
        it = unknown_.insert(key, u);
    }
    ++it->count;
    unknownChanged_ = true;
}

bool BtsListener::admit(const BtsTestKey &key, double now) {
    if (!channels_.count(key.ch) && channels_.size() >= kChannelLimit) {
        const auto oldest = std::min_element(channels_.begin(), channels_.end(), [](const auto &a, const auto &b) {
            return a.second.lastHeardTime < b.second.lastHeardTime;
        });
        if (now - oldest->second.lastHeardTime < 600) return false;
        channels_.erase(oldest);
    }
    if (!key.testId || tests_.count(key) || tests_.size() < kTestLimit) return true;
    auto oldest = tests_.end();
    for (auto it = tests_.begin(); it != tests_.end(); ++it) {
        const auto c = channels_.find(it->first.ch);
        if (c != channels_.end() && c->second.testId == it->first.testId && now - c->second.lastHeardTime < 600)
            continue;
        if (oldest == tests_.end() || it->second.last < oldest->second.last) oldest = it;
    }
    if (oldest == tests_.end()) return false;
    plans_.erase(oldest->first);
    tests_.erase(oldest);
    return true;
}

void BtsListener::record(const BtsRecord &r, quint32 ip, double time) {
    ++stats_.records;
    const BtsChannelKey ck{ip, r.unit, r.channel};
    const BtsTestKey tk{ck, r.testId};
    if (!admit(tk, time)) return;
    Test &t = tests_[tk];
    t.last = std::max(t.last, time);
    Row row;
    row.cycle = r.cycle;
    row.step = r.step;
    row.kind = newareStep(r.stepCode);
    row.t = r.testTime;
    row.stepT = r.stepTime;
    row.v = r.v;
    row.i = r.i;
    row.qc = r.qCharge;
    row.qd = r.qDischarge;
    row.ec = r.eCharge;
    row.ed = r.eDischarge;
    row.atMs = r.at.isValid() ? r.at.toMSecsSinceEpoch() : 0;
    row.heard = time;
    if (row.atMs) {
        const qint64 d = qint64(time * 1000) - row.atMs, hour = qint64(time / 3600);
        auto &c = clocks_[ip];
        const auto old = c.constFind(hour);
        if (old == c.constEnd() || d < *old) c[hour] = d;
    }
    const auto it = t.rows.find(r.seq);
    if (it != t.rows.end()) row.temp = it->second.temp;   // the file's temperature stays
    const bool duplicate = it != t.rows.end() && !it->second.fromFile;
    if (duplicate) {
        ++stats_.duplicates;   // the unit sends a record again until the PC acknowledges it
    } else {
        if (t.fileCycles) {
            if (r.seq > t.chgLast) chgNext(t, r.seq, row);
            else t.rows[r.seq] = row, renumberCycles(t), row = t.rows[r.seq];
        }
        t.rows[r.seq] = row;   // a record heard replaces the file's copy
        addRun(t, r.seq, row);
        ++t.heard;
        ++t.version;
        if (t.rows.size() > RowLimit) {
            t.rows.erase(t.rows.begin());
            t.windowed = true;
        }
    }
    if (t.firstHeard == 0 || r.seq < t.firstHeard) t.firstHeard = r.seq;
    BtsChannelInfo &c = channels_[ck];
    c.key = ck;
    if (r.testId != c.testId) {
        if (!r.testId || duplicate || t.superseded ||
            (r.at.isValid() && c.lastRecord.isValid() && r.at < c.lastRecord)) return;
        selectTest(c, r.testId);
    }
    c.lastHeardTime = std::max(c.lastHeardTime, time);
    c.records = t.heard;
    if (!duplicate && r.seq > c.lastRecordSeq) observeStep(c, c.direction, newareStep(r.stepCode), r.v);
    else if (!duplicate) observeVoltage(c.observedVoltage, r.v);
    if (duplicate || r.seq < c.lastRecordSeq) return;
    c.lastRecord = r.at;
    c.lastRecordSeq = r.seq;
    c.lastRecordTime = time;
    c.recordReading = {r.unit, r.channel, r.testId, BtsRunning, r.cycle, r.step, r.stepCode,
                       r.stepTime, r.testTime, r.v, r.i, r.qCharge, r.qDischarge, r.eCharge, r.eDischarge};
}

void BtsListener::selectTest(BtsChannelInfo &c, quint32 testId) {
    if (c.testId == testId) return;
    if (c.testId && testId) tests_[{c.key, c.testId}].superseded = true;
    c.testId = testId;
    c.records = 0;
    c.lastRecord = {};
    c.lastRecordSeq = 0;
    c.lastRecordTime = 0;
    c.recordReading = {};
    c.observedVoltage = {};
    c.chargeEnd = c.dischargeEnd = false, c.direction = 0;
    c.voltageLimits = testId ? tests_[{c.key, testId}].voltageLimits : StepVoltageLimits{};
}

void BtsListener::status(const BtsStatus &s, quint32 ip, double time) {
    const BtsChannelKey ck{ip, s.unit, s.channel};
    if (!admit({ck, s.testId}, time)) return;
    BtsChannelInfo &c = channels_[ck];
    c.key = ck;
    if (c.hasStatus && time < c.statusTime) return;
    if (s.testId) {
        Test &t = tests_[{ck, s.testId}];
        if (t.superseded) return;
        t.last = std::max(t.last, time);
        t.finished = s.stepCode == kNewareEndStep;
        selectTest(c, s.testId);
        c.records = t.heard;
        if (s.state == BtsRunning && (s.step > 0 || s.stepCode != 0)) observeStep(c, c.direction, newareStep(s.stepCode), s.v);
    } else if (s.stepCode == kNewareEndStep && c.testId) {
        tests_[{ck, c.testId}].finished = true;
    } else if (s.state == 0 && s.stepCode == 0) {
        selectTest(c, 0);
    }
    c.lastHeardTime = std::max(c.lastHeardTime, time);
    c.hasStatus = true;
    c.status = s;
    c.statusTime = time;
}

bool BtsListener::unfinished(const BtsTestKey &key) const {
    const auto it = tests_.find(key);
    return it != tests_.end() && !it->second.finished;
}

QVector<BtsChannelInfo> BtsListener::channels() const {
    QVector<BtsChannelInfo> out;
    for (const auto &kv : channels_) {
        out << kv.second;
        fillTimeLeft(out.last());
    }
    return out;
}

void BtsListener::setPlan(const BtsTestKey &key, const CyclePlan &plan) {
    if (!usablePlan(plan)) return;
    if (plans_.size() >= size_t(kTestLimit) && !plans_.count(key))
        for (auto it = plans_.begin(); it != plans_.end();) it = tests_.count(it->first) ? std::next(it) : plans_.erase(it);
    if (plans_.size() >= size_t(kTestLimit) && !plans_.count(key)) return;
    if (const auto t = tests_.find(key); t != tests_.end()) t->second.leftAt.reset();
    plans_[key] = plan;
}

void BtsListener::setCyclesInTotal(const BtsTestKey &key, int cycles) {
    if (const auto t = tests_.find(key); t != tests_.end()) t->second.leftAt.reset();
    if (cycles > 0) totals_[key] = cycles;
    else totals_.erase(key);
}

CyclePlan BtsListener::plan(const BtsTestKey &key) const {
    const auto it = plans_.find(key);
    return it == plans_.end() ? CyclePlan{} : it->second;
}

// one more record at the end; anything else (a record among earlier ones) has the runs built again when next asked for
void BtsListener::addRun(const Test &t, quint32 seq, const Row &row) {
    if (t.runsStale || seq <= t.runsLast) {
        t.runsStale = true;
        return;
    }
    if (t.runs.isEmpty() || t.runs.last().step != row.step || t.runs.last().kind != row.kind || row.stepT < t.runsStepT) {
        if (!t.runs.isEmpty()) t.runs.last().complete = seq == t.runsLast + 1 && row.kind != CycStep::Pause;   // a pause cuts a step short
        ++t.runsVersion;
        t.runs << StepRun{row.step, row.kind, 0, false, 0};
        if (t.runs.size() > 40000) t.runs.remove(0, 10000);
    }
    t.runs.last().seconds = row.stepT;
    t.runs.last().current = std::max(t.runs.last().current, std::abs(row.i));
    t.runsStepT = row.stepT;
    t.runsLast = seq;
}

const QVector<StepRun> &BtsListener::runsOf(const Test &t) {
    if (t.runsStale) {
        t.runs.clear();
        ++t.runsVersion;
        t.leftAt.reset();
        t.runsLast = 0;
        t.runsStale = false;
        for (const auto &[seq, row] : t.rows) addRun(t, seq, row);
    }
    return t.runs;
}

void BtsListener::fillTimeLeft(BtsChannelInfo &c) const {
    const auto test = tests_.find({c.key, c.testId});
    if (!c.testId || test == tests_.end()) return;
    c.barcode = test->second.barcode;
    const BtsStatus *s = btsReading(c);
    const auto plan = plans_.find({c.key, c.testId});
    c.hasPlan = plan != plans_.end();
    if (const auto n = totals_.find({c.key, c.testId}); n != totals_.end()) c.cyclesInTotal = n->second;
    if (!s) return;
    const BtsTile tile = btsTile(c);
    if (tile == BtsTile::Finished) {
        c.left.state = TimeLeft::Finished;
        return;
    }
    if (tile == BtsTile::Idle || tile == BtsTile::NoData) return;
    // the unit's own cycle counter, not the file's count of cycles
    // (worked out again when a step ends, and once a minute within one: this is asked for every second)
    const Test &t = test->second;
    const QVector<StepRun> &runs = runsOf(t);
    const Test::LeftAt at{s->cycle, s->step, s->stepCode, qint64(s->stepTime / 60), t.runsVersion};
    if (!t.leftAt || !(*t.leftAt == at)) {
        const CycStep kind = newareStep(s->stepCode);
        t.left = c.hasPlan ? timeLeft(plan->second, s->cycle, s->step, kind, s->stepTime, runs) : TimeLeft{};
        // no schedule, or one that was changed since: the last cycles tell
        if (t.left.state == TimeLeft::NoPlan || t.left.state == TimeLeft::NoMatch)
            if (const TimeLeft x = timeLeftFromCycles(c.cyclesInTotal, s->cycle, s->step, kind, s->stepTime, runs); x.state != TimeLeft::NoPlan)
                t.left = x;
        t.stepLeft = stepLeft(s->step, kind, s->stepTime, runs);
        t.leftAt = at;
    }
    c.left = t.left;
    c.stepLeft = t.stepLeft;
    c.leftFrom = s == &c.status ? c.statusTime : c.lastRecordTime;   // of this reading, also after a stop and restart
    if ((tile == BtsTile::Stopped || tile == BtsTile::Protected) && c.left.state != TimeLeft::NoMatch) {
        if (c.left.state != TimeLeft::NoPlan) c.left.state = TimeLeft::NotRunning;
        c.stepLeft = {};
    }
}

const BtsChannelInfo *BtsListener::channel(const BtsChannelKey &k) const {
    const auto it = channels_.find(k);
    return it != channels_.end() ? &it->second : nullptr;
}

QVector<BtsTestKey> BtsListener::tests() const {
    QVector<BtsTestKey> out;
    for (const auto &kv : tests_) out << kv.first;
    return out;
}

quint64 BtsListener::version(const BtsTestKey &k) const {
    const auto it = tests_.find(k);
    return it == tests_.end() ? 0 : it->second.version;
}

QStringList BtsListener::mergedFiles(const BtsTestKey &k) const {
    const auto it = tests_.find(k);
    return it == tests_.end() ? QStringList() : it->second.files;
}

// the smallest delay (arrival minus the unit's time, ms) heard around that hour of the computer's clock
std::optional<qint64> BtsListener::delayAt(quint32 ip, qint64 hour) const {
    const auto c = clocks_.find(ip);
    std::optional<qint64> d;
    if (c == clocks_.end()) return d;
    for (qint64 h = hour - 1; h <= hour + 1; ++h)
        if (const auto x = c->second.constFind(h); x != c->second.constEnd() && (!d || *x < *d)) d = *x;
    return d;
}

// When each record was made, by the computer's clock (its temperature is the nearest reading): the cycler's time plus the
// smallest delay around that hour. NaN where it is not certain: the test time shows where the cycler's or a file's clock was
// set (or the test paused), and only a record heard without delay ties the records around it to the computer's clock.
// A record without the cycler's time counts from its arrival.
QVector<double> BtsListener::madeAt(quint32 ip, const Test &t) const {
    constexpr qint64 kNear = 60000;
    struct Tie { int part = -1; qint64 d = 0; bool late = false; };
    // part: records without a jump between the cycler's time and the test time; late: a delayed record lies between
    const qsizetype n = qsizetype(t.rows.size());
    QVector<double> made(n, std::nan(""));
    QVector<int> part(n, 0);
    QVector<Tie> before(n), after(n);
    QVector<const Row *> rows;
    rows.reserve(n);
    Tie tie;
    double start = std::nan("");
    int now = 0;
    for (const auto &kv : t.rows) {
        const Row &r = kv.second;
        const qsizetype k = rows.size();
        rows << &r;
        if (r.atMs && r.t > 0) {
            const double s = double(r.atMs) - r.t * 1000;
            if (std::abs(s - start) > kNear) ++now;
            start = s;
        }
        part[k] = now;
        if (r.heard > 0 && !r.atMs) made[k] = r.heard * 1000;
        if (r.heard > 0 && r.atMs) {
            tie.late = true;
            if (const auto d = delayAt(ip, qint64(r.heard / 3600)); d && r.heard * 1000 - double(r.atMs + *d) <= kNear) {
                made[k] = std::min(r.heard * 1000, double(r.atMs + *d));
                tie = {now, *d};
            }
        }
        before[k] = tie;
    }
    tie = {};
    for (qsizetype k = n; k-- > 0;) {
        if (std::isfinite(made[k]) && rows[k]->atMs) tie = before[k];
        after[k] = tie;
        if (std::isfinite(made[k]) || !rows[k]->atMs) continue;
        if (rows[k]->heard > 0) tie.late = true;
        const bool b = before[k].part == part[k], a = after[k].part == part[k];
        if (a && b ? std::abs(after[k].d - before[k].d) <= kNear : (a || b) && !(rows[k]->heard > 0) && !(a ? after[k] : before[k]).late)
            made[k] = double(rows[k]->atMs + (a ? after[k].d : before[k].d));
    }
    return made;
}

CyclerData BtsListener::data(const BtsTestKey &k) const {
    CyclerData d;
    const auto it = tests_.find(k);
    if (it == tests_.end()) return d;
    const Test &t = it->second;
    d.instrument = t.instrument.isEmpty() ? QStringLiteral("Neware cycler (network)") : t.instrument;
    d.channel = btsChannelLabel(k.ch);
    d.testId = k.testId;
    d.barcode = t.barcode;
    d.activeMassG = t.activeMassG;
    d.voltageLimits = t.voltageLimits;
    const int n = int(t.rows.size());
    for (QVector<int> *v : {&d.cycle, &d.step, &d.stepCount}) v->reserve(n);
    d.kind.reserve(n);
    for (QVector<double> *v : {&d.t, &d.stepT, &d.v, &d.i, &d.qCharge, &d.qDischarge, &d.eCharge, &d.eDischarge}) v->reserve(n);
    d.seq.reserve(n);
    int count = 0, lastCycle = -1, lastStep = -1;
    double lastStepT = 0;
    for (const auto &kv : t.rows) {
        const Row &r = kv.second;
        if (r.cycle != lastCycle || r.step != lastStep || r.stepT < lastStepT) ++count;
        lastCycle = r.cycle, lastStep = r.step, lastStepT = r.stepT;
        d.seq << kv.first;
        d.atMs << r.atMs;
        d.cycle << r.cycle;
        d.step << r.step;
        d.stepCount << count;
        d.kind << r.kind;
        d.t << r.t;
        d.stepT << r.stepT;
        d.v << r.v;
        d.i << r.i;
        d.qCharge << r.qc;
        d.qDischarge << r.qd;
        d.eCharge << r.ec;
        d.eDischarge << r.ed;
    }
    // temperatures: the file's own where it has any, else one thermometer's
    const bool own = std::any_of(t.rows.begin(), t.rows.end(), [](const auto &kv) { return std::isfinite(kv.second.temp); });
    if (own) {
        for (const auto &kv : t.rows) d.temp << kv.second.temp;
    } else if (temperatures_ && !temperatures_->isEmpty()) {
        const TemperatureLog::Series s = temperatures_->best(madeAt(k.ch.ip, t));
        if (s.found) d.temp = s.celsius, d.tempPlace = s.atCell ? QStringLiteral("cell") : QStringLiteral("room"), d.tempSensor = s.name;
    }
    if (temperatures_ && !temperatures_->isEmpty()) {
        const TemperatureLog::Series s = temperatures_->humidity(madeAt(k.ch.ip, t));
        if (s.found) d.humidity = s.celsius, d.humidityFrom = s.name + (s.atCell ? QStringLiteral(", at the cell") : QStringLiteral(", room"));
    }
    if (t.fileStarted.isValid()) {
        d.started = t.fileStarted;
    } else {
        for (const auto &kv : t.rows)
            if (kv.second.atMs) {
                d.started = QDateTime::fromMSecsSinceEpoch(kv.second.atMs - qint64(kv.second.t * 1000));
                break;
            }
    }
    return d;
}

QVector<BtsGap> BtsListener::gaps(const BtsTestKey &k) const {
    QVector<BtsGap> out;
    const auto it = tests_.find(k);
    if (it == tests_.end() || it->second.rows.empty()) return out;
    const auto &rows = it->second.rows;
    const quint32 first = rows.begin()->first;
    if (first > 1) {
        BtsGap g;
        g.from = 1;
        g.to = first - 1;
        g.outsideWindow = it->second.windowed;
        g.beforeListening = !g.outsideWindow;
        g.tAfter = rows.begin()->second.t;
        out << g;
    }
    auto prev = rows.begin();
    for (auto x = std::next(rows.begin()); x != rows.end(); prev = x, ++x)
        if (quint64(x->first) > quint64(prev->first) + 1) {
            BtsGap g;
            g.from = prev->first + 1;
            g.to = x->first - 1;
            g.tBefore = prev->second.t;
            g.tAfter = x->second.t;
            out << g;
        }
    return out;
}

bool BtsListener::merge(const CyclerData &file, BtsTestKey *matched) {
    if (file.testId <= 0 || file.seq.size() != file.size() || file.isEmpty()) return false;
    std::optional<BtsTestKey> candidate;
    bool complete = false;
    for (const auto &kv : tests_) {
        const BtsTestKey &k = kv.first;
        if (qint64(k.testId) != file.testId || !kv.second.heard) continue;
        const QString full = btsChannelLabel(k.ch);
        const QString plain = QStringLiteral("Unit %1 · channel %2").arg(k.ch.ip & 0xff).arg(k.ch.channel);
        if (!file.channel.isEmpty() && file.channel != full && file.channel != plain) continue;
        if (candidate) return false;
        candidate = k;
        complete = file.channel == full;
    }
    if (!candidate) return false;
    if (!complete) {
        const auto content = matchByContent(file);
        if (!content || !(*content == *candidate)) return false;
    }
    if (!mergeInto(*candidate, file)) return false;
    if (matched) *matched = *candidate;
    return true;
}

std::optional<BtsTestKey> BtsListener::matchById(int unit, int channel, quint32 testId) const {
    std::optional<BtsTestKey> found;
    for (const auto &kv : tests_) {
        const BtsTestKey &k = kv.first;
        if (k.testId != testId || k.ch.unit != unit || k.ch.channel != channel || kv.second.heard == 0) continue;
        if (found) return std::nullopt;   // the same test number on two cycler units: not by number alone
        found = k;
    }
    return found;
}

std::optional<BtsTestKey> BtsListener::matchByContent(const CyclerData &file, int *agreeing) const {
    if (agreeing) *agreeing = 0;
    if (file.seq.size() != file.size() || file.isEmpty() || file.i.size() != file.size() ||
        file.v.size() != file.size() || file.step.size() != file.size()) return std::nullopt;
    std::optional<BtsTestKey> found;
    int best = 0;
    for (const auto &kv : tests_) {
        const Test &t = kv.second;
        if (t.heard == 0 || (file.testId > 0 && file.testId != kv.first.testId)) continue;
        int agree = 0;
        const Row *reference = nullptr;
        bool informative = false, consistent = true;
        QSet<quint32> counted;
        const int first = std::max(0, int(file.size()) - int(RowLimit));
        for (int j = int(file.size()) - 1; j >= first && agree < 200; --j) {
            if (file.seq[j] <= 0 || file.seq[j] > UINT32_MAX) continue;
            const quint32 seq = quint32(file.seq[j]);
            if (counted.contains(seq)) continue;
            const auto r = t.rows.find(seq);
            if (r == t.rows.end() || r->second.fromFile) continue;
            const Row &h = r->second;
            if (!(std::fabs(h.v - file.v[j]) <= 2.5e-4 &&
                  std::fabs(h.i - file.i[j]) <= 2e-3 * std::fabs(h.i) + 2e-7 &&
                  h.step == file.step[j] && std::abs(h.stepT - file.stepT.value(j, INFINITY)) <= 2)) {
                consistent = false;
                break;
            }
            counted.insert(seq);
            ++agree;
            if (!reference) reference = &h;
            else informative |= h.step != reference->step || std::abs(h.v - reference->v) > 5e-4 ||
                                std::abs(h.i - reference->i) > 4e-3 * std::abs(reference->i) + 4e-7;
        }
        if (!consistent || agree < 3 || !informative) continue;
        if (found) return std::nullopt;
        found = kv.first;
        best = agree;
    }
    if (agreeing) *agreeing = best;
    return found;
}

void BtsListener::forgetFile(const BtsTestKey &key, const QString &path) {
    if (path.isEmpty()) return;
    const auto it = tests_.find(key);
    if (it == tests_.end()) return;
    Test &t = it->second;
    bool changed = t.files.removeAll(path) > 0;
    for (auto row = t.rows.begin(); row != t.rows.end();) {
        if (row->second.fromFile && row->second.source == path) {
            row = t.rows.erase(row);
            changed = true;
        } else {
            ++row;
        }
    }
    if (t.metadataSource == path) {
        changed = true;
        t.metadataSource.clear();
        t.instrument.clear();
        t.activeMassG = 0;
        t.barcode.clear();
        t.fileStarted = {};
        setVoltageLimits(key, {});
    }
    if (changed) {
        t.runsStale = true;
        ++t.version;
    }
}

bool BtsListener::mergeInto(const BtsTestKey &k, const CyclerData &file, bool byName) {
    const auto found = tests_.find(k);
    if (found == tests_.end() || file.isEmpty() || (file.testId > 0 && file.testId != k.testId)) return false;
    const qsizetype n = file.size();
    if (file.seq.size() != n || file.cycle.size() != n || file.step.size() != n || file.kind.size() != n) return false;
    for (const auto *v : {&file.t, &file.stepT, &file.v, &file.i, &file.qCharge, &file.qDischarge, &file.eCharge, &file.eDischarge})
        if (v->size() != n) return false;
    Test &t = found->second;
    std::optional<qint64> cycleOffset;
    QVector<double> timeOffsets;
    const bool dated = file.atMs.size() == n;
    QVector<qint64> clockOffsets;   // the unit's clock minus the file's times, for the records in both
    int overlap = 0;
    qint64 last = 0;
    for (qsizetype j = 0; j < n; ++j) {
        const qint64 seq = file.seq[j];
        // Some archives have multiple run-info rows at one sequence number.
        // Leave those archives as separate runs.
        if (seq <= last || seq > UINT32_MAX || !(file.t[j] >= 0 && file.t[j] <= kMaxTestSeconds)) return false;
        last = seq;
        const auto r = t.rows.find(quint32(seq));
        if (r == t.rows.end() || (r->second.fromFile && !r->second.source.endsWith(QStringLiteral(".raw")))) continue;
        const Row &h = r->second;
        if (!(std::abs(h.v - file.v[j]) <= 2.5e-4 && std::abs(h.i - file.i[j]) <= 2e-3 * std::abs(h.i) + 2e-7 &&
              h.step == file.step[j])) return false;
        // the cycle numbers may differ: the unit counts its schedule's loops, the file counts charge after discharge
        // (the whole test is renumbered the file's way below); the records themselves must agree
        if (!cycleOffset) cycleOffset = qint64(h.cycle) - file.cycle[j];
        ++overlap;
        // a record heard without its test time reads 0 (12-21, upstairs: such rows among the others put the offsets
        // millions of seconds apart and refused every file); only times heard count
        if (h.t > 0) timeOffsets << h.t - file.t[j];
        if (dated && h.atMs && file.atMs[j]) clockOffsets << h.atMs - file.atMs[j];
    }
    // the time check needs times: without any (or with one alone among several records in both) only a file named
    // after this test is taken
    const bool timed = !timeOffsets.isEmpty();
    if (overlap && timeOffsets.size() < std::min(overlap, 3)) {
        if (!byName) return false;
        if (timeOffsets.isEmpty()) timeOffsets << 0.0;
    }
    if (timeOffsets.isEmpty()) {
        // no record in both: only for a file named after this test, ending before the first record heard (in number
        // and in test time, a few seconds' slack); the unit and the file count test time alike (12-18, test 255)
        if (!byName) return false;
        const auto heard = std::find_if(t.rows.cbegin(), t.rows.cend(), [](const auto &kv) { return !kv.second.fromFile; });
        if (heard == t.rows.cend() || file.seq.last() >= qint64(heard->first) || (heard->second.t > 0 && file.t.last() > heard->second.t + 2))
            return false;
        timeOffsets << 0.0;
    }
    std::sort(timeOffsets.begin(), timeOffsets.end());
    if (timeOffsets.last() - timeOffsets.first() > 2.0) return false;
    const double tOff = timeOffsets[timeOffsets.size() / 2];
    std::sort(clockOffsets.begin(), clockOffsets.end());
    qint64 clockOff = clockOffsets.isEmpty() ? 0 : clockOffsets[clockOffsets.size() / 2];
    if (dated && clockOffsets.isEmpty() && file.atMs.last()) {
        // no record in both: the test time tells whether the file has the cycler's clock or the computer's. With neither
        // its records get no temperature (madeAt)
        const auto h = std::find_if(t.rows.cbegin(), t.rows.cend(), [](const auto &kv) { return kv.second.heard > 0 && kv.second.atMs && kv.second.t > 0; });
        if (h != t.rows.cend()) {
            const double off = (double(h->second.atMs) - h->second.t * 1000) - (double(file.atMs.last()) - (file.t.last() + tOff) * 1000);
            const auto d = delayAt(k.ch.ip, qint64(h->second.heard / 3600));
            if (std::abs(off) > 60000 && d && std::abs(off + double(*d)) <= 60000) clockOff = -*d;
        }
    }
    const qsizetype start = std::max<qsizetype>(0, n - RowLimit);
    for (qsizetype j = start; j < n; ++j) {
        const qint64 cycle = file.cycle[j];
        if (cycle < 1 || cycle > 10000000 || file.t[j] + tOff < -1 ||
            (j && file.t[j] < file.t[j - 1])) return false;
        for (const auto *v : {&file.stepT, &file.v, &file.i, &file.qCharge, &file.qDischarge, &file.eCharge, &file.eDischarge})
            if (!std::isfinite((*v)[j])) return false;
    }
    const auto channel = channels_.find(k.ch);
    forgetFile(k, file.path);
    int fileDirection = 0;
    for (qsizetype j = start; j < n; ++j) {
        const quint32 seq = quint32(file.seq[j]);
        if (const auto hr = t.rows.find(seq); hr != t.rows.end()) {
            // a record heard without its test time takes the file's
            // (only with an offset from times heard, so it is the same offset later merges find)
            if (file.temp.size() == file.size()) hr->second.temp = file.temp[j];
            if (dated && !hr->second.atMs && file.atMs[j]) hr->second.atMs = file.atMs[j] + clockOff;
            if (timed && hr->second.t <= 0 && file.t[j] > 0 &&
                (!hr->second.fromFile || hr->second.source.endsWith(QStringLiteral(".raw"))))
                hr->second.t = std::max(0.0, file.t[j] + tOff);
            continue;
        }
        Row r;
        r.cycle = file.cycle[j];
        r.step = file.step[j];
        r.kind = file.kind[j];
        r.t = std::max(0.0, file.t[j] + tOff);
        r.stepT = file.stepT[j];
        r.v = file.v[j];
        r.i = file.i[j];
        r.qc = file.qCharge[j];
        r.qd = file.qDischarge[j];
        r.ec = file.eCharge[j];
        r.ed = file.eDischarge[j];
        if (file.temp.size() == file.size()) r.temp = file.temp[j];
        if (dated && file.atMs[j]) r.atMs = file.atMs[j] + clockOff;
        r.source = file.path;
        r.fromFile = true;
        t.rows[seq] = r;
        if (t.rows.size() > RowLimit) {
            t.rows.erase(t.rows.begin());
            t.windowed = true;
        }
        if (channel != channels_.end() && channel->second.testId == k.testId)
            observeStep(channel->second, fileDirection, r.kind, r.v);
    }
    if (!file.path.isEmpty() && !file.path.endsWith(QStringLiteral(".raw")) && t.files.size() < 64) t.files << file.path;
    if (!file.instrument.isEmpty() || file.activeMassG > 0 || !file.barcode.isEmpty() ||
        file.started.isValid() || !file.voltageLimits.isEmpty()) {
        t.metadataSource = file.path;
        t.instrument = file.instrument;
        t.activeMassG = file.activeMassG;
        t.barcode = file.barcode;
        t.fileStarted = file.started;
        setVoltageLimits(k, file.voltageLimits);
    }
    renumberCycles(t);
    if (!file.plan.isEmpty()) setPlan(k, file.plan);
    t.runsStale = true;
    ++t.version;
    return true;
}

namespace {
bool chgInc(CycStep s) { return s == CycStep::CcCharge || s == CycStep::CccvCharge || s == CycStep::CpCharge; }
bool chgOff(CycStep s) {
    return s == CycStep::CcDischarge || s == CycStep::CpDischarge || s == CycStep::CrDischarge || s == CycStep::CvDischarge ||
           s == CycStep::CccvDischarge;
}
}  // namespace

// the file reader's counting (NewareNDA's 'chg'): a new cycle at the first record of a charge that follows a discharge
void BtsListener::chgNext(Test &t, quint32 seq, Row &row) {
    const bool inc = chgInc(row.kind) && !t.chgPrevInc;
    if (inc && t.chgFlag) {
        ++t.chgCycle;
        t.chgFlag = false;
    } else if (chgOff(row.kind)) {
        t.chgFlag = true;
    }
    t.chgPrevInc = chgInc(row.kind);
    t.chgLast = seq;
    row.cycle = t.chgCycle;
}

void BtsListener::renumberCycles(Test &t) {
    // rows before the earliest one kept (a window) start from that row's own number
    t.fileCycles = true;
    t.chgCycle = t.rows.empty() ? 1 : std::max(1, t.rows.begin()->second.cycle);
    t.chgFlag = false;
    t.chgPrevInc = false;
    t.chgLast = 0;
    bool first = true;
    for (auto &[seq, row] : t.rows) {
        if (first) {
            t.chgPrevInc = chgInc(row.kind);
            t.chgFlag = chgOff(row.kind);
            t.chgLast = seq;
            row.cycle = t.chgCycle;
            first = false;
            continue;
        }
        chgNext(t, seq, row);
    }
}

void BtsListener::setVoltageLimits(const BtsTestKey &key, const StepVoltageLimits &limits) {
    tests_[key].voltageLimits = limits;
    const auto it = channels_.find(key.ch);
    if (it != channels_.end() && it->second.testId == key.testId) it->second.voltageLimits = limits;
}

qint64 BtsListener::historyMissingFrom() const {
    qint64 from = -1;
    for (const auto &t : tests_) {
        if (t.second.windowed || t.second.rows.empty() || t.second.rows.begin()->first <= 1) continue;
        const Row &r = t.second.rows.begin()->second;
        const qint64 start = r.atMs > 0 && std::isfinite(r.t) ? std::max<qint64>(1, r.atMs - qint64(r.t * 1000)) : 0;
        from = from < 0 ? start : std::min(from, start);
    }
    return from;
}

BtsStats BtsListener::stats() const {
    BtsStats s = stats_;
    s.unknown = unknown_.values().toVector();
    return s;
}

// =====================================================================================================================
// the simulated cycler

BtsTestKey BtsSimOptions::testKey(int channel) const {
    return {{unitIp, (channel - 1) / 8 + 1, (channel - 1) % 8 + 1}, quint32(200 + channel - (channel == sameTestChannel ? 1 : 0))};
}

QByteArray simulatedBtsCapture(const BtsSimOptions &o, StepVoltageLimits *limits, CyclePlan *plan) {
    struct Event {
        double t;     // capture time offset (s)
        int kind;     // 0 record, 1 status
        int ch;
        int idx;
    };
    QVector<CyclerData> runs(o.channels + 1);
    QVector<double> phase(o.channels + 1);
    double span = 0;
    std::atomic_bool stop{false};
    if (limits) limits->clear();
    if (plan) plan->clear();
    for (int c = 1; c <= o.channels; ++c) {
        if (c == o.stopChannel) continue;
        const double cap = 0.0015 + 0.00025 * (c % 5);
        SimCycler sim(cap, 0);
        CycleSchedule s = CycleSchedule::standard(cap, 0.5, o.cycles);
        if (limits && limits->isEmpty()) {
            VoltageRange range;
            for (const auto &step : s.steps) {
                if (isCharge(step.kind)) range.upper = step.vLimit;
                if (isDischarge(step.kind)) range.lower = step.vLimit;
            }
            for (int j = 0; j < s.steps.size(); ++j)
                if (isCharge(s.steps[j].kind) || isDischarge(s.steps[j].kind)) limits->insert(j + 1, range);
        }
        if (plan && plan->isEmpty()) {
            for (const auto &step : s.steps) *plan << PlanStep{step.kind, false, false, 0, 0, step.current, step.kind == CycStep::Rest ? step.duration : 0};
            *plan << PlanStep{CycStep::Other, true, false, 1, s.cycles, 0, 0} << PlanStep{CycStep::Other, false, true, 0, 0, 0, 0};
        }
        s.recordEvery = o.recordEvery;
        sim.run(s, &runs[c], stop);
        if (!runs[c].isEmpty()) {
            // Stagger the tests while leaving useful records even for the last sub-unit.
            phase[c] = std::min((c - 1) * 2.5 * 3600, 0.5 * runs[c].t.last());
            span = std::max(span, runs[c].t.last() - phase[c]);
        }
    }
    const double t0 = o.start > 0 ? o.start : double(QDateTime::currentMSecsSinceEpoch()) / 1000 - span;
    QVector<Event> ev;
    constexpr double exampleDuration = 3600;
    for (int c = 1; c <= o.channels; ++c)
        for (int k = 0; k < runs[c].size(); ++k) {
            const double at = runs[c].t[k] - phase[c];
            if (at >= exampleDuration && (c == o.protectionChannel || c == o.silentChannel)) break;
            if (at >= 0) ev << Event{at, 0, c, k};
        }
    for (double t = 0; t <= span + o.statusEvery; t += o.statusEvery) ev << Event{t + 0.5, 1, 0, 0};
    std::stable_sort(ev.begin(), ev.end(), [](const Event &a, const Event &b) { return a.t < b.t; });

    PcapngWriter w;
    w.openMemory(LinkEthernet);
    const quint16 unitPort = 50002, pcPort = 8001;
    quint32 useq = 1000, pseq = 5000;
    auto send = [&](double t, bool fromUnit, quint8 flags, const QByteArray &payload) {
        CapturedPacket p;
        p.time = t0 + t;
        p.data = fromUnit ? makeTcpFrame(o.unitIp, unitPort, o.pcIp, pcPort, useq, pseq, flags, payload)
                          : makeTcpFrame(o.pcIp, pcPort, o.unitIp, unitPort, pseq, useq, flags, payload);
        p.origLen = int(p.data.size());
        w.write(p);
        quint32 &s = fromUnit ? useq : pseq;
        s += quint32(payload.size()) + ((flags & TcpSyn) ? 1 : 0);
    };
    send(0, true, TcpSyn, {});
    send(0.0002, false, TcpSyn | TcpAck, {});
    send(0.0004, true, TcpAck, {});
    const QDateTime base = QDateTime::fromMSecsSinceEpoch(qint64(t0 * 1000));
    quint32 frameId = 0x1000;
    QVector<int> last(o.channels + 1, -1);   // each channel's latest record so far
    for (const Event &e : ev) {
        if (e.kind == 0) {
            const CyclerData &d = runs[e.ch];
            const int k = e.idx;
            last[e.ch] = k;
            BtsRecord r;
            const auto key = o.testKey(e.ch);
            r.unit = key.ch.unit;
            r.channel = key.ch.channel;
            r.testId = key.testId;
            r.seq = quint32(k + 1);
            r.cycle = d.cycle[k];
            r.step = d.step[k];
            r.stepCode = newareCode(d.kind[k]);
            r.stepTime = d.stepT[k];
            r.testTime = d.t[k];
            r.v = d.v[k];
            r.i = d.i[k];
            r.qCharge = d.qCharge[k];
            r.qDischarge = d.qDischarge[k];
            r.eCharge = d.eCharge[k];
            r.eDischarge = d.eDischarge[k];
            r.at = base.addMSecs(qint64(e.t * 1000));
            QByteArray pl(6, '\0');
            pl[1] = 1;
            put<quint32>(pl, 2, frameId);
            pl += encodeRecordA(r);
            send(e.t, true, TcpAck | TcpPsh, makeBtsFrame(0x25, 0xfe, BtsRecordsA, pl));
            QByteArray ack(6, '\0');
            ack[0] = char(BtsRecordsA & 0xff);
            ack[1] = char(0x80);
            put<quint32>(ack, 2, frameId);
            send(e.t + 0.0003, false, TcpAck | TcpPsh, makeBtsFrame(0x25, 0, BtsAck, ack));
            frameId += 94;
        } else {
            for (int first = 1; first <= o.channels; first += 8) {
                const int unit = (first - 1) / 8 + 1;
                const int count = std::min(8, o.channels - first + 1);
                QByteArray pl(6, '\0');
                pl[1] = 1;
                int reported = 0;
                for (int c = first; c < first + count; ++c) {
                    if (c == o.silentChannel && e.t >= exampleDuration) continue;
                    BtsStatus s;
                    const auto key = o.testKey(c);
                    s.unit = unit;
                    s.channel = key.ch.channel;
                    s.testId = key.testId;
                    const CyclerData &d = runs[c];
                    const int k = last[c];
                    if (c == o.stopChannel || d.isEmpty()) {
                        s.state = BtsUserStop;
                        s.cycle = 2, s.step = 1, s.stepCode = 7;
                        s.v = 3.95;
                    } else if (k < 0) {   // not started yet in this simulated capture: its test is earlier
                        s.state = BtsRunning;
                    } else {
                        const bool finished = k == d.size() - 1;
                        const bool protectedChannel = c == o.protectionChannel && e.t >= exampleDuration;
                        s.state = protectedChannel ? BtsProtection : finished ? 0 : BtsRunning;
                        s.cycle = d.cycle[k], s.step = d.step[k], s.stepCode = finished ? kNewareEndStep : newareCode(d.kind[k]);
                        s.stepTime = d.stepT[k], s.testTime = d.t[k], s.v = d.v[k], s.i = s.state == BtsRunning ? d.i[k] : 0;
                        s.qCharge = d.qCharge[k], s.qDischarge = d.qDischarge[k], s.eCharge = d.eCharge[k], s.eDischarge = d.eDischarge[k];
                    }
                    pl += encodeStatusA(s);
                    ++reported;
                }
                pl[5] = char(reported);
                if (reported) send(e.t, true, TcpAck | TcpPsh, makeBtsFrame(0x25, quint8(unit), BtsStatusA, pl));
            }
            send(e.t + 0.1, true, TcpAck | TcpPsh, makeBtsFrame(0x25, 0xfe, BtsHeartbeat, QByteArray::fromHex("000101010100")));
        }
    }
    return w.bytes();
}

}  // namespace echem
