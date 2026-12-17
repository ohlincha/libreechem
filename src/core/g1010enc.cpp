#include "core/g1010enc.h"

#include "core/g1010.h"

#include <QSet>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace echem::g1010 {

namespace {

// round half to even, as the instrument's software does
double rintEven(double x) { return std::nearbyint(x); }

QByteArray fields(int n) { return QByteArray(n, '\0'); }

void putU16(QByteArray &b, int at, uint16_t v) {
    if (at < 0 || at + 2 > b.size()) return;
    b[at] = char(v >> 8);
    b[at + 1] = char(v & 0xff);
}

void putDouble(QByteArray &b, int at, double v) {
    if (at < 0 || at + 8 > b.size()) return;
    uint64_t u;
    std::memcpy(&u, &v, 8);
    for (int k = 0; k < 8; ++k) b[at + k] = char(u >> (56 - 8 * k));
}

// a count from a float ratio: rounded half to even, 0 for none, saturated at 32 bits
uint32_t countOf(float ratio) {
    const double r = rintEven(double(ratio));
    if (!(r > 0)) return 0;
    if (r >= 4294967296.0) return 0xffffffffu;
    return uint32_t(r);
}

// the potential limits by model (V)
bool withinLimits(uint16_t model, float lo, float hi, QString *error) {
    float lim = 12.0f;
    if (model == 0x31 || model == 0x41) lim = 11.0f;
    else if (model == 0x35 || model == 0x36) lim = 6.5f;
    if (lo < -lim || hi > lim) {
        if (error) *error = QStringLiteral("The potential is outside ±%1 V.").arg(double(lim));
        return false;
    }
    return true;
}

bool sampleOk(float period, const Calibration &c, Timebase *tb, QString *error) {
    if (!timebase(period, c.duty, tb) || !(tb->period > 3.3e-6f)) {
        if (error) *error = QStringLiteral("The sample period is too short.");
        return false;
    }
    return true;
}

// the fields every signal's settings end with
void putTimebase(QByteArray &f, int at, const Timebase &tb) {
    putInt(f, at, tb.mode);
    putFloat(f, at + 4, tb.tick);
    putFloat(f, at + 8, tb.duty);
    putFloat(f, at + 12, tb.period);
}

}  // namespace

bool calibrationFromAnswer(const QByteArray &a, Calibration *c) {
    if (a.size() < 0x20) return false;
    c->fine[2] = getFloat(a, 0x10);
    c->fine[1] = getFloat(a, 0x14);
    c->fine[0] = getFloat(a, 0x18);
    c->coarse = getFloat(a, 0x1c);
    return true;
}

bool timebase(float period, float duty, Timebase *t) {
    Timebase r;
    r.duty = duty;
    if (period < 1.0e-4f) {
        r.mode = 0;
        r.tick = 3.3333333e-6f;
    } else {
        r.mode = 1;
        r.tick = 1.6666667e-5f;
    }
    const float q = period / r.tick;
    r.counts = countOf(q);
    r.period = float(double(r.tick) * double(r.counts));
    *t = r;
    return r.counts > 0;
}

int32_t scanRange(const Calibration &c, float a, float b) {
    const float hi = std::max(a, b), lo = std::min(a, b);
    auto beyond = [&](float step) { return hi > step * 32767.5f || lo < step * -32767.5f; };
    if (beyond(c.fine[2])) return -2;
    if (beyond(c.fine[1])) return 2;
    if (!beyond(c.fine[0])) return 0;
    return 1;
}

Split splitQuantised(const Calibration &c, float mid) {
    const float lo = c.coarse * -32000.0f, hi = c.coarse * 32000.0f;
    const float m = std::clamp(mid, lo, hi);
    double n = rintEven(double(m / c.coarse));
    n = std::clamp(n, -32767.0, 32767.0);
    Split s;
    s.coarse = float(int(n)) * c.coarse;
    return s;
}

QByteArray order(uint8_t tag, uint16_t code, const QByteArray &f) { return encode(tag, code, QByteArray(2, '\0') + f); }

QByteArray request(uint8_t tag, uint16_t code, const QByteArray &f) { return encode(tag, code, QByteArray(6, '\0') + f); }

void setRequestId(QByteArray &frame, uint32_t id) {
    if (frame.size() < 12) return;
    for (int k = 0; k < 4; ++k) frame[8 + k] = char(id >> (8 * k));
}

bool isRequest(const QByteArray &frame) {
    if (frame.size() < 12) return false;
    const uint16_t code = getShort(frame, 4);
    static const QSet<uint16_t> req = {0x036d, 0x0305, 0x0303, 0x0309, 0x0401, 0x049c, 0x0491, 0x050f, 0x0511,
                                       MakeOcv, MakeOcv + 2, MakeChrono, MakeChrono + 2, MakeCpiv, MakeCpiv + 2,
                                       MakeEis, MakeEis + 2, MakeConst, MakeConst + 2, MakeRamp, MakeRamp + 2,
                                       MakeRupdn, MakeRupdn + 2, MakeStep, MakeStep + 2};
    return req.contains(code);
}

QByteArray pstatInt(uint16_t code, int32_t v) {
    QByteArray f = fields(4);
    putInt(f, 0, v);
    return order(TagPstat, code, f);
}

QByteArray pstatFloat(uint16_t code, float v) {
    QByteArray f = fields(4);
    putFloat(f, 0, v);
    return order(TagPstat, code, f);
}

QVector<QByteArray> setVoltage(float volts) {
    return {pstatFloat(0x044a, 0.0f), pstatFloat(0x0456, 0.0f), pstatFloat(0x045a, volts), order(TagPstat, 0x045e)};
}

QByteArray create(Create kind, uint8_t tag, int32_t chronoType) {
    const bool small = kind == MakeConst || kind == MakeRamp || kind == MakeRupdn || kind == MakeStep;
    QByteArray f = fields(small ? 2 : 8);
    f[0] = char(tag);
    f[1] = char(TagPstat);
    if (kind == MakeChrono) putInt(f, 4, chronoType);
    return request(TagSystem, kind, f);
}

QByteArray destroy(Create kind, uint8_t tag) { return request(TagSystem, uint16_t(kind + 2), QByteArray(1, char(tag))); }

bool constSignal(const Calibration &c, uint8_t tag, float volts, float seconds, float period, QByteArray *out,
                 QString *error, bool tweak) {
    Timebase tb;
    if (!sampleOk(period, c, &tb, error) || !withinLimits(c.model, volts, volts, error)) return false;
    uint32_t points = countOf(seconds / tb.period);
    if (points == 0) points = 1;
    const Split s = splitQuantised(c, volts);
    const float fine = volts - s.coarse;
    const int32_t r = scanRange(c, fine, fine);
    if (r < 0) {
        if (error) *error = QStringLiteral("The potential cannot be set this finely.");
        return false;
    }
    QByteArray f = fields(40);
    putFloat(f, 0x00, fine);
    putInt(f, 0x04, int32_t(points));
    // 0x08: 0; 0x0c: current range (galvanostatic only)
    putFloat(f, 0x10, s.coarse);
    putInt(f, 0x14, r);
    putTimebase(f, 0x18, tb);
    *out = order(tag, tweak ? 0x1802 : 0x1801, f);
    return true;
}

bool stepSignal(const Calibration &c, uint8_t tag, float v1, float t1, float v2, float t2, float period, QByteArray *out,
                QString *error) {
    Timebase tb;
    if (!sampleOk(period, c, &tb, error)) return false;
    const uint32_t n1 = countOf(t1 / tb.period), n2 = countOf(t2 / tb.period);
    const float lo = std::min(v1, v2), hi = std::max(v1, v2);
    if (!withinLimits(c.model, lo, hi, error)) return false;
    // the step's coarse part is the clamped midpoint itself, not rounded to whole bias steps (as the vendor's)
    const float coarse = std::clamp(0.5f * (v2 + v1), c.coarse * -32000.0f, c.coarse * 32000.0f);
    const float fa = v1 - coarse, fb = v2 - coarse;
    const int32_t r = scanRange(c, fa, fb);
    if (r < 0) {
        if (error) *error = QStringLiteral("The two potentials are too far apart.");
        return false;
    }
    QByteArray f = fields(48);
    putFloat(f, 0x00, fa);
    putFloat(f, 0x04, fb);
    putInt(f, 0x08, int32_t(n1 + n2));
    putInt(f, 0x0c, int32_t(n1));
    putInt(f, 0x10, int32_t(n2));
    putFloat(f, 0x14, coarse);
    putInt(f, 0x18, r);
    // 0x1c: current range (galvanostatic only)
    putTimebase(f, 0x20, tb);
    *out = order(tag, 0x1c01, f);
    return true;
}

bool rampSignal(const Calibration &c, uint8_t tag, float vInit, float vFinal, float rate, float period, QByteArray *out,
                QString *error) {
    Timebase tb;
    if (!sampleOk(period, c, &tb, error)) return false;
    float r = float(std::fabs(double(rate)));
    if (vFinal - vInit < 0) r = -r;
    const float step = r * tb.period;
    if (!withinLimits(c.model, std::min(vInit, vFinal), std::max(vInit, vFinal), error)) return false;
    const Split s = splitQuantised(c, 0.5f * (vInit + vFinal));
    const float fi = vInit - s.coarse, ff = vFinal - s.coarse;
    const int32_t range = scanRange(c, fi, ff);
    if (range < 0 || c.fine[range] > float(std::fabs(double(fi - ff)))) {
        if (error) *error = QStringLiteral("The sweep's potentials cannot be used.");
        return false;
    }
    const uint32_t n = countOf((ff - fi) / step) + 1;
    QByteArray f = fields(44);
    putFloat(f, 0x00, fi);
    putFloat(f, 0x04, step);
    putInt(f, 0x08, int32_t(n));
    // 0x0c: 0; 0x10: current range (galvanostatic only)
    putFloat(f, 0x14, s.coarse);
    putInt(f, 0x18, range);
    putTimebase(f, 0x1c, tb);
    *out = order(tag, 0x1b01, f);
    return true;
}

bool cycleSignal(const Calibration &c, uint8_t tag, const float v[4], const float rate[3], const float hold[3],
                 float period, int32_t cycles, QByteArray *out, QString *error) {
    Timebase tb;
    if (!sampleOk(period, c, &tb, error)) return false;
    float L[4] = {v[0], v[1], v[2], v[3]};
    float vmax = L[0], vmin = L[0];
    for (int k = 1; k < 4; ++k) {
        vmax = std::max(vmax, L[k]);
        vmin = std::min(vmin, L[k]);
    }
    if (!withinLimits(c.model, vmin, vmax, error)) return false;
    const Split s = splitQuantised(c, 0.5f * (vmin + vmax));
    const int32_t range = scanRange(c, vmax - s.coarse, vmin - s.coarse);
    if (range < 0) {
        if (error) *error = QStringLiteral("The sweep's potentials are too far apart.");
        return false;
    }
    const float fstep = c.fine[range];
    int32_t active[3];
    float r[3], step[3] = {0, 0, 0}, hi[3], lo[3];
    auto segments = [&]() {
        bool tooFine = false;
        for (int i = 0; i < 3; ++i) {
            r[i] = rate[i];
            if (L[i] == L[i + 1]) {
                active[i] = 0;
                r[i] = 0;
            } else {
                active[i] = 1;
                r[i] = float(std::fabs(double(r[i])));
                if (L[i + 1] - L[i] < 0) r[i] = -r[i];
                step[i] = tb.period * r[i];
                if (double(fstep) > std::fabs(double(step[i]))) tooFine = true;
            }
            const float a = float(std::fabs(double(step[i])));
            hi[i] = a * 0.55f + L[i + 1];
            lo[i] = L[i + 1] - a * 0.55f;
        }
        const bool ok = active[0] && active[1] && !((r[0] > 0 && r[1] > 0) || (r[0] < 0 && r[1] < 0));
        return std::make_pair(ok, tooFine);
    };
    auto [ok, tooFine] = segments();
    if (!ok) {   // the vendor's software swaps the two vertices once
        std::swap(L[1], L[2]);
        std::tie(ok, tooFine) = segments();
    }
    if (!ok || tooFine) {
        if (error) *error = ok ? QStringLiteral("The potential step per point is smaller than the instrument can set.")
                               : QStringLiteral("The sweep's vertices do not make a cycle.");
        return false;
    }
    QByteArray f = fields(124);
    for (int k = 0; k < 4; ++k) putFloat(f, 0x00 + 4 * k, L[k] - s.coarse);
    for (int i = 0; i < 3; ++i) {
        putInt(f, 0x10 + 4 * i, int32_t(hold[i] / tb.period) + 1);   // truncated
        putInt(f, 0x1c + 4 * i, 1);
        putInt(f, 0x28 + 4 * i, active[i]);
        putFloat(f, 0x34 + 4 * i, step[i]);
        putFloat(f, 0x40 + 8 * i, hi[i] - s.coarse);
        putFloat(f, 0x44 + 8 * i, lo[i] - s.coarse);
    }
    putFloat(f, 0x58, L[0] - s.coarse);
    putInt(f, 0x5c, cycles);
    // 0x60: current range (galvanostatic only)
    putFloat(f, 0x64, s.coarse);
    putInt(f, 0x68, range);
    putTimebase(f, 0x6c, tb);
    *out = order(tag, 0x1e01, f);
    return true;
}

QByteArray chronoSettings(uint8_t tag) { return order(tag, 0x0902, fields(60)); }

QByteArray ocvSettings(uint8_t tag) {
    QByteArray f = fields(20);
    putInt(f, 0x0c, 1);
    putInt(f, 0x10, 1);
    return order(tag, 0x1202, f);
}

QByteArray cpivSettings(uint8_t tag) {
    QByteArray f = fields(80);
    for (int at = 0x40; at <= 0x4c; at += 4) putInt(f, at, 1);
    return order(tag, 0x0b02, f);
}

EisTiming eisTiming(double f) {
    constexpr double tmin = 6.666666666666667e-05, tick = 4.166666666666667e-08, hfLimit = 100.0;
    EisTiming e;
    e.high = f >= hfLimit;
    const double T = 1.0 / f;
    unsigned n = 128;
    double dt = T * 0.0078125;
    if (!e.high && dt <= tmin) {
        do {
            n >>= 1;
            dt = T / n;
        } while (dt <= tmin && n > 1);
    }
    int64_t S = 1, D = 1;
    bool common = false;
    if (e.high) {
        S = 2 * int64_t(std::trunc(std::ceil((tmin / dt + 1.0) * 0.5))) - 1;
        if (S > 1) common = true;
    }
    if (!common) {
        const double y = std::floor(dt / tmin);
        D = y > 65530 ? 0xfffa : (y < 1.0 ? 1 : int64_t(std::trunc(y)));
    }
    double x = double(S) * dt / double(D);
    x = std::min(x, 178.956970625);
    x = std::max(x, 1.6666666666666667e-06);
    const double k = (x * 600000 <= 0) ? 0 : rintEven(x * 600000) * 40;
    const double dts = k * tick;
    const double tpt = double(D) * dts / double(S);
    const double tact = n * tpt;
    e.frequency = 1.0 / tact;
    e.samplePeriod = dts;
    e.pointTime = tpt;
    e.perCycle = uint16_t(n);
    e.decimation = int32_t(D);
    e.stride = int32_t(S);
    e.cycleMax = int32_t(std::min<double>(std::max<double>(std::trunc(e.frequency * 10.0), 3), 1000));
    double R = 1;
    if (n * tmin > tact) R = rintEven(n * tmin / (n * dts * double(D)));
    e.repeat = R == 0 ? 1 : int32_t(R);
    return e;
}

QByteArray eisCreate(uint8_t tag, double frequency, float amplitude, int32_t cyclesDelay, int32_t continuous) {
    const EisTiming e = eisTiming(frequency);
    QByteArray f = fields(48);   // from byte 12
    f[0] = char(tag);
    f[1] = char(TagPstat);
    putU16(f, 2, e.perCycle);
    putDouble(f, 4, e.frequency);
    putDouble(f, 12, e.samplePeriod);
    putInt(f, 20, e.decimation);
    putFloat(f, 24, amplitude);
    putInt(f, 28, e.repeat);
    putInt(f, 32, cyclesDelay);
    putInt(f, 36, continuous);
    putInt(f, 40, e.high ? 1 : 0);
    return request(TagSystem, MakeEis, f);
}

QByteArray eisCycleMax(uint8_t tag, int32_t cycles) {
    QByteArray f = fields(4);
    putInt(f, 0, cycles);
    return order(tag, 0x0d04, f);
}

QByteArray attachSignal(uint8_t t) { return order(t, 0x0601); }
QByteArray detachSignal(uint8_t t) { return order(t, 0x0602); }
QByteArray initSignal() { return order(TagPstat, 0x0477); }
QByteArray attachDtaq(uint8_t t) { return order(t, 0x0501); }
QByteArray dtaqFlags(uint8_t t) { return request(t, 0x050f); }

QByteArray dtaqArm(uint8_t t, int32_t mode) {
    QByteArray f = fields(4);
    putInt(f, 0, mode);
    return request(t, 0x0511, f);
}

int32_t armMode(uint16_t flags) {
    switch (flags & 0x1800) {
    case 0: return 1;
    case 0x800:
    case 0x1000: return 0;
    default: return -1;
    }
}

QByteArray dtaqRun(uint8_t t) {
    QByteArray f = fields(4);
    putInt(f, 0, 1);
    return order(t, 0x0503, f);
}

QByteArray dtaqStop(uint8_t t) { return order(t, 0x0504); }

bool parseDataPoint(const QByteArray &b, DataPoint *p) {
    if (b.size() < 0x30 || getShort(b, 4) != PointCode) return false;
    p->index = getUInt(b, 0x08);
    p->ieRange = uint8_t(b[0x0c]);
    p->t = getFloat(b, 0x10);
    p->vsig = getFloat(b, 0x14);
    p->im = getFloat(b, 0x18);
    p->vf = getFloat(b, 0x1c);
    p->vu = getFloat(b, 0x20);
    p->ach = getFloat(b, 0x24);
    p->overload = getShort(b, 0x28);
    p->stopTest = getShort(b, 0x2a);
    p->temp = getFloat(b, 0x2c);
    p->q = b.size() >= 0x34 ? getFloat(b, 0x30) : 0.0f;
    return true;
}

bool parseEisSample(const QByteArray &b, EisSample *s) {
    if (b.size() < 26 || getShort(b, 4) != 0x0d01) return false;
    s->index = getShort(b, 8);
    s->status = getShort(b, 10);
    s->i = getFloat(b, 12);
    s->v = getFloat(b, 16);
    s->third = getFloat(b, 20);
    s->flags = getShort(b, 24);
    return true;
}

// ---- plans ----

namespace {

// the potentiostat's settings before a run (the vendor's defaults for a fresh experiment)
void pstatSetup(const PlanOptions &o, QVector<QByteArray> *v) {
    *v << pstatInt(Cell, CellOff) << pstatInt(Stability, 1) << pstatInt(CASpeed, o.caSpeed) << pstatInt(SenseSpeed, 1)
       << pstatInt(IConvention, 1) << pstatInt(Ground, 0) << pstatInt(IchRange, 2) << pstatInt(IchRangeMode, 1)
       << pstatInt(IchOffsetEnable, 0) << pstatInt(IchFilter, 3) << pstatInt(VchRange, 3) << pstatInt(VchRangeMode, 1)
       << pstatInt(VchOffsetEnable, 0) << pstatInt(VchFilter, 3) << pstatInt(AchRange, 2)
       << pstatInt(IERangeLowerLimit, o.ieLowerLimit) << pstatInt(IERange, o.ieRange) << pstatInt(IERangeMode, 1);
    *v += setVoltage(0.0f);
    *v << pstatInt(ThermoSelect, 1);
}

}  // namespace

bool planStep(const Step &s, double ocp, const Calibration &c, const PlanOptions &o, Plan *p, QString *error) {
    Plan plan;
    if (!c.valid()) {
        if (error) *error = QStringLiteral("The instrument's converter steps are not known (connect first).");
        return false;
    }
    const float off = s.vsOcp ? float(ocp) : 0.0f;
    plan.signalTag = o.firstTag;
    plan.dtaqTag = uint8_t(o.firstTag + 1);
    QVector<QByteArray> &v = plan.setup;
    pstatSetup(o, &v);
    QByteArray sig;
    int32_t cellDuring = CellOn;
    switch (s.kind) {
    case Technique::Hold:
    case Technique::Ocp: {
        const bool ocv = s.kind == Technique::Ocp;
        const float level = ocv ? 0.0f : float(s.value) + off;
        if (!constSignal(c, plan.signalTag, level, float(s.duration), float(s.interval), &sig, error)) return false;
        plan.signalKind = MakeConst;
        plan.dtaqKind = ocv ? MakeOcv : MakeChrono;
        v << create(MakeConst, plan.signalTag) << sig;
        v << create(plan.dtaqKind, plan.dtaqTag, ocv ? 0 : ChronoAmp) << (ocv ? ocvSettings(plan.dtaqTag) : chronoSettings(plan.dtaqTag));
        Timebase tb;
        timebase(float(s.interval), c.duty, &tb);
        plan.period = tb.period;
        plan.expectedPoints = std::max<uint32_t>(1, countOf(float(s.duration) / tb.period));
        if (ocv) cellDuring = CellMonitor;
        break;
    }
    case Technique::Sweep: {
        const float rate = float(s.rate), period = float(s.vStep / s.rate);
        if (s.lsv) {
            if (!rampSignal(c, plan.signalTag, float(s.vInit) + off, float(s.v1) + off, rate, period, &sig, error)) return false;
            plan.signalKind = MakeRamp;
        } else {
            const float vv[4] = {float(s.vInit) + off, float(s.v1) + off, float(s.v2) + off, float(s.vFinal) + off};
            const float rr[3] = {rate, rate, rate}, hh[3] = {0, 0, 0};
            if (!cycleSignal(c, plan.signalTag, vv, rr, hh, period, s.cycles, &sig, error)) return false;
            plan.signalKind = MakeRupdn;
        }
        plan.dtaqKind = MakeCpiv;
        v << create(plan.signalKind, plan.signalTag) << sig << create(MakeCpiv, plan.dtaqTag) << cpivSettings(plan.dtaqTag);
        Timebase tb;
        timebase(period, c.duty, &tb);
        plan.period = tb.period;
        break;
    }
    case Technique::Eis: {
        // per frequency: the potential held by a constant signal, one impedance acquisition each (made at run time)
        if (!constSignal(c, plan.signalTag, float(s.vdc) + off, 1.0e5f, 0.01f, &sig, error)) return false;
        plan.signalKind = MakeConst;
        plan.dtaqKind = MakeEis;
        plan.eis = true;
        v << create(MakeConst, plan.signalTag) << sig;
        const int n = std::max(1, int(std::lround(std::fabs(std::log10(s.fStart / s.fEnd)) * s.perDecade)) + 1);
        for (int k = 0; k < n; ++k)
            plan.frequencies << s.fStart * std::pow(s.fEnd / s.fStart, n > 1 ? double(k) / (n - 1) : 0.0);
        break;
    }
    case Technique::Current:
        if (error) *error = QStringLiteral("Constant current is not available on the Interface 1010E yet.");
        return false;
    }
    v << attachSignal(plan.signalTag) << initSignal() << sig << pstatInt(Cell, cellDuring);
    plan.teardown << pstatInt(Cell, CellOff);
    if (!plan.eis) plan.teardown << destroy(plan.dtaqKind, plan.dtaqTag);
    plan.teardown << detachSignal(plan.signalTag) << destroy(plan.signalKind, plan.signalTag);
    *p = plan;
    return true;
}

QVector<uint16_t> planCodes() {
    QVector<uint16_t> c = {Cell, Stability, CASpeed, SenseSpeed, IConvention, Ground, IchRange, IchRangeMode,
                           IchOffsetEnable, IchFilter, VchRange, VchRangeMode, VchOffsetEnable, VchFilter, AchRange,
                           IERangeLowerLimit, IERange, IERangeMode, ThermoSelect, DDSRange, 0x044a, 0x0456, 0x045a,
                           0x045e, 0x0477, 0x0501, 0x0503, 0x0504, 0x050f, 0x0511, 0x0601, 0x0602, 0x0902, 0x1202,
                           0x0b02, 0x1801, 0x1b01, 0x1e01, 0x0d04};
    for (Create k : {MakeOcv, MakeChrono, MakeCpiv, MakeEis, MakeConst, MakeRamp, MakeRupdn})
        c << uint16_t(k) << uint16_t(k + 2);
    return c;
}

}  // namespace echem::g1010
