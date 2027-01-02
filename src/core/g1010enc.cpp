#include "core/g1010enc.h"

#include "core/g1010.h"

#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>
#include <cstring>

namespace echem::g1010 {

namespace {
QVector<QByteArray> closeRun(uint8_t signalTag);
}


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
    if (r > INT32_MAX) return UINT32_MAX;
    return uint32_t(r);
}

// the potential limits by model (V)
bool withinLimits(uint16_t model, float lo, float hi, QString *error) {
    float lim = 12.0f;
    if (model == 0x31 || model == 0x41) lim = 11.0f;
    else if (model == 0x35 || model == 0x36) lim = 6.5f;
    if (!std::isfinite(lo) || !std::isfinite(hi) || lo < -lim || hi > lim) {
        if (error) *error = QStringLiteral("The potential is outside ±%1 V.").arg(double(lim));
        return false;
    }
    return true;
}

bool sampleOk(float period, const Calibration &c, Timebase *tb, QString *error) {
    if (!c.valid()) {
        if (error) *error = QStringLiteral("Invalid calibration.");
        return false;
    }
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
    if (!(period > 0 && period <= 600 && duty > 0 && duty <= 1)) return false;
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

QByteArray calibKey(const char *name, int32_t index) {
    QByteArray f(20, '\0');
    const QByteArray n(name);
    for (int i = 0; i < n.size() && i < 16; ++i) f[i] = n[i];
    putInt(f, 16, index);
    return request(TagPstat, 0x0485, f);
}

namespace {
struct KeyRun { const char *name; int count; };
const KeyRun kCalibKeys[] = {
    {"IRUPTMIN", 1}, {"IEOFST", 1}, {"ELOFST", 1}, {"SCANOFST", 1}, {"DDSOFST", 1}, {"BIASOFST", 1}, {"VCHOFST", 1},
    {"ICHOFST", 1}, {"VCHOFFSETOFST", 1}, {"ICHOFFSETOFST", 1}, {"CABLECAP", 16}, {"MUXCABLECAP", 8}, {"ICHGERR", 1},
    {"VCHGERR", 1}, {"IERANGERES", 1}, {"ICHOFFSETGERR", 1}, {"VCHOFFSETGERR", 1}, {"RTDGERR", 1}, {"RTDOFST", 1},
    {"SCANGERR", 1}, {"BIASGERR", 1}, {"ELBASEACCAL", 1}, {"ICHFILTACCAL", 5}, {"VCHFILTACCAL", 5},
    {"ICHRANGEACCAL", 3}, {"VCHRANGEACCAL", 4}};

QByteArray sysWord(uint16_t code, int32_t v) {
    QByteArray f(4, '\0');
    putInt(f, 0, v);
    return request(TagSystem, code, f);
}
QByteArray auth(const char *what) {
    QByteArray f(24, '\0');
    const QByteArray n = QByteArray("AUTH") + what;
    for (int i = 0; i < n.size() && i < 24; ++i) f[i] = n[i];
    return request(TagSystem, 0x03ad, f);
}
}   // namespace

QVector<QByteArray> connectFrames() {
    QVector<QByteArray> v;
    v << request(TagSystem, 0x036d) << sysWord(0x0305, 0) << sysWord(0x0305, 1) << request(TagSystem, 0x0303)
      << sysWord(0x039b, 4) << request(TagSystem, 0x0303) << sysWord(0x039b, 4) << request(TagSystem, 0x03a1)
      << sysWord(0x0305, 2) << sysWord(0x039b, 1) << auth("AUTHSUPPORT") << auth("IFC1010E")
      << request(TagSystem, 0x0309, QByteArray(1, '\x02')) << request(TagPstat, 0x0401) << request(TagPstat, 0x049c)
      << request(TagPstat, 0x049c) << auth("IFC1000T") << auth("IFC1010T") << request(TagPstat, 0x0491)
      << pstatInt(0x0450, 0) << order(TagPstat, 0x0452, QByteArray("\x00\x01", 2)) << pstatInt(0x0450, 0)
      << request(TagPstat, 0x0481);
    for (const KeyRun &k : kCalibKeys)
        for (int i = 0; i < k.count; ++i)   // Framework reads MUXCABLECAP 0 twice and stops at 6
            v << calibKey(k.name, std::strcmp(k.name, "MUXCABLECAP") == 0 ? std::max(0, i - 1) : i);
    v << order(TagPstat, 0x0452, QByteArray("\x00\x01", 2)) << pstatInt(0x0450, 0) << pstatInt(0x047d, 0)
      << order(TagPstat, 0x047f, QByteArray(12, '\0')) << pstatInt(0x047b, 0) << auth("AUTHSUPPORT") << auth("IFC1010E")
      << order(TagPstat, 0x04dd, QByteArray(8, '\0'));
    return v;
}

void keepCalibKey(const QByteArray &q, const QByteArray &a, AcCalibration *ac) {
    if (q.size() < 32 || getShort(q, 4) != 0x0485 || a.size() < 0x24 + 28) return;
    const QByteArray name = q.mid(12, 16).split('\0').value(0);
    const int32_t i = getInt(q, 28);
    float *e = nullptr;
    int slot = -1;
    if (name == "IERANGERES" && i == 0) {
        bool ok = true;
        for (int r = 0; r < 16; ++r) {
            ac->ieRes[r] = getFloat(a, 0x24 + 4 * r);
            if (!(ac->ieRes[r] > 0.9f && ac->ieRes[r] < 1.1f)) ok = false;
        }
        ac->ieResRead = ok;
        return;
    }
    if (name == "ELBASEACCAL" && i == 0) e = ac->elBase, slot = 0;
    else if (name == "ICHFILTACCAL" && i >= 0 && i < 5) e = ac->ichFilter[i], slot = 1 + i;
    else if (name == "ICHRANGEACCAL" && i >= 0 && i < 3) e = ac->ichRange[i], slot = 6 + i;
    else if (name == "VCHRANGEACCAL" && i >= 0 && i < 4) e = ac->vchRange[i], slot = 9 + i;
    if (!e) return;
    bool ok = true;
    for (int k = 0; k < 7; ++k) {
        e[k] = getFloat(a, 0x24 + 4 * k);
        if (k >= 2 && k != 4 && !(std::isfinite(e[k]) && std::abs(e[k]) < 10)) ok = false;
    }
    ac->read[slot] = ok;
}

bool fitIeRange(const std::vector<double> &f, const std::vector<std::complex<double>> &z, double r, IeTable *t,
                int range, double parallelF) {
    // the cell's true impedance: r with parallelF across it
    auto truth = [&](double fr) {
        return r / std::complex<double>(1, 2 * 3.14159265358979323846 * fr * r * parallelF);
    };
    // the measured response H = Z/R must be undone: 1/H = (1 - d2 w^2 + j d1 w)/(1 - c2 w^2 + j c1 w); with only the
    // first and second order terms that matter, write the correction K = R/Z ≈ (1 - c2 w^2 + j c1 w)/(1 - d2 w^2 + j d1 w)
    // and fit K's real and imaginary parts linearly: K (1 - d2 w^2 + j d1 w) = 1 - c2 w^2 + j c1 w
    if (range < 0 || range >= 16 || f.size() != z.size() || f.size() < 3 || !(r > 0)) return false;
    // the points must span the band: at least five distinct frequencies over a factor 20 (the calibration's sweep
    // gives eight to sixteen over 1.5 to 3 decades); repeats of one frequency say nothing about the response's shape
    {
        std::vector<double> fs(f);
        std::sort(fs.begin(), fs.end());
        int distinct = 0;
        for (size_t i = 0; i < fs.size(); ++i)
            if (i == 0 || fs[i] > fs[i - 1] * 1.01) ++distinct;
        if (distinct < 5 || !(fs.front() > 0) || fs.back() / fs.front() < 20) return false;
    }
    // unknowns x = (c1, c2, d1, d2): per frequency two equations
    //   Re: Kr - d2 w^2 Kr - d1 w Ki = 1 - c2 w^2   ->  c2 w^2 - d2 w^2 Kr - d1 w Ki = 1 - Kr
    //   Im: Ki - d2 w^2 Ki + d1 w Kr = c1 w        ->  -c1 w - d2 w^2 Ki + d1 w Kr = -Ki
    double A[4][4] = {}, B[4] = {};
    std::vector<double> ws(f.size());
    // solved in w / wmax (the unknowns then of order one; the pivot test below means something), scaled back after
    const double wmax = 2 * 3.14159265358979323846 * *std::max_element(f.begin(), f.end());
    for (size_t i = 0; i < f.size(); ++i) {
        if (!(f[i] > 0) || !(std::abs(z[i]) > 0)) return false;
        const double w = 2 * 3.14159265358979323846 * f[i] / wmax;
        const std::complex<double> K = truth(f[i]) / z[i];
        const double rows[2][5] = {{0, w * w, -w * K.imag(), -w * w * K.real(), 1 - K.real()},
                                   {-w, 0, w * K.real(), -w * w * K.imag(), -K.imag()}};
        // scale each equation so that all frequencies weigh alike
        for (const auto &row : rows)
            for (int a = 0; a < 4; ++a) {
                for (int b = 0; b < 4; ++b) A[a][b] += row[a] * row[b];
                B[a] += row[a] * row[4];
            }
    }
    // the second-order terms are only kept when the frequencies reach high enough to show them
    double x[4] = {};
    for (int i = 0; i < 4; ++i) A[i][i] *= 1 + 1e-12;
    int idx[4] = {0, 1, 2, 3};
    bool full = true;
    for (int c = 0; c < 4; ++c) {   // Gauss-Jordan with pivoting
        int p = c;
        for (int k = c + 1; k < 4; ++k)
            if (std::abs(A[k][c]) > std::abs(A[p][c])) p = k;
        if (!(std::abs(A[p][c]) > 1e-12 * std::abs(A[c][c] == 0 ? 1.0 : A[c][c]))) {
            full = false;
            break;
        }
        std::swap(A[p], A[c]);
        std::swap(B[p], B[c]);
        for (int k = 0; k < 4; ++k) {
            if (k == c) continue;
            const double m = A[k][c] / A[c][c];
            for (int j = 0; j < 4; ++j) A[k][j] -= m * A[c][j];
            B[k] -= m * B[c];
        }
    }
    (void)idx;
    if (full) {
        for (int c = 0; c < 4; ++c) x[c] = B[c] / A[c][c];
        x[0] /= wmax, x[1] /= wmax * wmax, x[2] /= wmax, x[3] /= wmax * wmax;
    }
    auto reproduces = [&](const double *y) {
        for (size_t i = 0; i < f.size(); ++i) {
            const double w = 2 * 3.14159265358979323846 * f[i];
            const std::complex<double> k = std::complex<double>(1 - y[1] * w * w, y[0] * w) /
                                           std::complex<double>(1 - y[3] * w * w, y[2] * w);
            if (!std::isfinite(std::abs(k)) || std::abs(z[i] * k / truth(f[i]) - 1.0) > 1e-3) return false;
        }
        return true;
    };
    if (!full || !reproduces(x)) {
        // a range that barely departs from ideal leaves the full model undetermined (any c = d fits): the numerator
        // alone, K = 1 - c2 w^2 + j c1 w, least squares
        double sw2 = 0, sw4 = 0, s1 = 0, s2 = 0;
        for (size_t i = 0; i < f.size(); ++i) {
            const double w = 2 * 3.14159265358979323846 * f[i];
            const std::complex<double> K = truth(f[i]) / z[i];
            sw2 += w * w, sw4 += w * w * w * w, s1 += w * K.imag(), s2 += w * w * (1 - K.real());
        }
        x[0] = s1 / sw2, x[1] = s2 / sw4, x[2] = x[3] = 0;
        if (!reproduces(x)) return false;
    }
    // the correction must stay modest and smooth over the whole band, not only at the points measured: no pole (a
    // denominator near zero) between them, and nowhere more than a factor two
    {
        const double lo = std::log10(*std::min_element(f.begin(), f.end())), hi = std::log10(*std::max_element(f.begin(), f.end()));
        for (int i = 0; i <= 200; ++i) {
            const double w = 2 * 3.14159265358979323846 * std::pow(10.0, lo + (hi - lo) * i / 200);
            const std::complex<double> num(1 - x[1] * w * w, x[0] * w), den(1 - x[3] * w * w, x[2] * w);
            const double k = std::abs(num / den);
            if (!(std::abs(den) > 0.2) || !(std::abs(num) > 0.2) || !(k > 0.5 && k < 2)) return false;
        }
    }
    IeTable u = *t;
    u.c1[range] = x[0], u.c2[range] = x[1], u.d1[range] = x[2], u.d2[range] = x[3];
    u.measured[range] = true;
    *t = u;
    return true;
}

std::complex<double> eisCorrection(const AcCalibration &ac, const IeTable &ie, const EisSettings &s, double f,
                                   bool *known) {
    using C = std::complex<double>;
    // a response N/D with N = 1 - a2 x^2 + j a1 x, D = 1 - b2 x^2 + j b1 x (entry: fmax, scale, a1, a2, scale', b1, b2)
    auto num = [](const float *e, double x) { return C(1 - double(e[3]) * x * x, double(e[2]) * x); };
    auto den = [](const float *e, double x) { return C(1 - double(e[6]) * x * x, double(e[5]) * x); };
    const double w = double(float(2 * 3.14159265358979323846 * f));   // as Framework: in single precision
    C c(1, 0);
    bool ok = true;
    if (s.filter >= 0 && s.filter < 5 && ac.read[1 + s.filter])
        c *= num(ac.ichFilter[s.filter], f) / den(ac.ichFilter[s.filter], f);
    else
        ok = false;
    if (ac.read[0])
        c *= num(ac.elBase, w) / den(ac.elBase, w);
    else
        ok = false;
    if (s.ichRange >= 0 && s.ichRange < 3 && s.vchRange >= 0 && s.vchRange < 4 && ac.read[6 + s.ichRange] &&
        ac.read[9 + s.vchRange])
        c *= num(ac.vchRange[s.vchRange], f) / num(ac.ichRange[s.ichRange], f);
    else
        ok = false;
    if (s.ieRange >= 0 && s.ieRange < 16 && ie.measured[s.ieRange]) {
        const int k = s.ieRange;
        c *= C(1 - ie.c2[k] * w * w, ie.c1[k] * w) / C(1 - ie.d2[k] * w * w, ie.d1[k] * w);
    } else
        ok = false;
    if (known) *known = ok;
    return c;
}

double ieNominalOhm(int32_t r) { return r >= 4 && r <= 12 ? 3e8 / std::pow(10.0, r - 4) : 0; }

float ieFullScale(int32_t r) {
    if (r < 4 || r > 12) return 0;
    return float(r == 12 ? 30720 : 26624) * 1e-4f * float(1.0 / ieNominalOhm(r));
}

int32_t ieRangeForCurrent(double amps) {
    for (int32_t r = 4; r <= 12; ++r)
        if (double(ieFullScale(r)) >= std::abs(amps)) return r;
    return 12;
}

double ieCalibrationAmplitude(double ohms, int32_t range) {
    if (!(ohms > 0) || range < 4 || range > 12) return 0;
    const double fs = double(ieFullScale(range));
    const double a = std::min(0.125, 0.5 * fs * ohms / 1.414);   // under kEisMaxAmplitude after mV rounding
    return a >= 0.005 && 1.414 * a / ohms >= 0.05 * fs ? a : 0;
}

EisRangeLimits defaultEisRangeLimits() {
    EisRangeLimits l;
    // just below each range's own bandwidth on the 1010E (the instrument's tables are not copied here): between this and
    // the true limit the next, faster range is chosen, never a slower one
    for (int r = 4; r < 16; ++r) l.fmax[r] = r <= 8 ? 28.0 * std::pow(10.0, r - 4) : 2e6;
    return l;
}

namespace {
int32_t gainRange(double x, bool vch) {
    x = std::abs(x);
    return x <= 0.03 ? 0 : x <= 0.3 ? 1 : x <= 3.0 ? 2 : (vch && x <= 12.0) ? 3 : (vch ? 3 : 2);
}
}   // namespace

EisChoice eisChoose(const EisState &st, double f, double vacRms, const EisRangeLimits &lim, const AcCalibration &ac,
                    int32_t forceRange) {
    EisChoice c;
    const double gain = st.gain > 0 ? st.gain : 1;
    c.amplitude = std::min(float(vacRms / gain), kEisMaxAmplitude);   // Framework: 2.82 V; we use DDS range 0 only
    const double applied = double(c.amplitude) * gain;
    const double iac = applied / std::max(st.zmod, 1e-6);
    // the lowest range fast enough for f, then the first from there whose full scale holds the AC peak and the DC
    int32_t r = 4;
    while (r < 12 && !(lim.fmax[r] * 1.001 >= f)) ++r;
    const float need = float(std::abs(iac)) * 1.414f + float(std::abs(st.idc));
    while (r < 12 && !(ieFullScale(r) >= need)) ++r;
    if (forceRange >= 4 && forceRange <= 12) r = forceRange;
    c.ieRange = r;
    // the range's resistor as Framework works it out, in single precision: (factor × 3e8) / 10^(r-4) (EIS-2's offset to
    // the bit; the nominal value times the factor is one ulp off)
    const double R = ac.ieResRead ? double(float(ac.ieRes[r] * 3e8f) / float(std::pow(10.0, r - 4))) : ieNominalOhm(r);
    c.ichOffset = float(st.idc * R);
    c.ichRange = gainRange(1.414 * iac * R, false);
    c.vchOffset = float(st.vdc);
    // the voltage range holds the AC peak and what the offset converter cannot take off the DC: it steps by 0.1 mV and
    // ends at -32714 / +32715 steps (±3.27 V), so a cell above that leaves the rest on the channel (READZ-LOGIC §0, §2)
    const double vStep = 1e-4;
    const double vQuant = std::clamp(std::nearbyint(st.vdc / vStep), -32714.0, 32715.0) * vStep;
    c.vchRange = gainRange(std::abs(1.414 * applied + (st.vdc - vQuant)), true);
    c.ichFilter = ichFilterIndex(f);
    c.vchFilter = vchFilterIndex(f);
    // cycle limits (Normal speed): requested frequency, strictly greater
    const std::pair<int, int> lims = f > 30000 ? std::make_pair(10, 50) : f > 1000 ? std::make_pair(8, 12)
                                   : f > 30 ? std::make_pair(4, 8) : f > 1 ? std::make_pair(3, 6) : std::make_pair(2, 3);
    c.cycMin = lims.first;
    c.cycMax = lims.second;
    return c;
}

QVector<QByteArray> eisAcquire(const EisChoice &c, double f, uint8_t tag, uint8_t previous) {
    QVector<QByteArray> v = {pstatInt(IERange, c.ieRange), pstatFloat(0x0427, c.ichOffset), pstatInt(IchRange, c.ichRange),
                             pstatFloat(0x0433, c.vchOffset), pstatInt(VchRange, c.vchRange),
                             eisCreate(tag, f, c.amplitude)};
    if (previous) v << order(TagPstat, 0x0471) << detachDtaq(previous) << destroy(MakeEis, previous);
    QByteArray one = fields(4);
    putInt(one, 0, 1);
    QByteArray lim = fields(4);
    putInt(lim, 0, c.cycMax);
    v << order(tag, 0x0d04, lim) << order(tag, 0x0d02, one) << pstatInt(VchFilter, c.vchFilter)
      << pstatInt(IchFilter, c.ichFilter) << pstatInt(DDSRange, std::abs(c.amplitude) <= 0.1266f ? 0 : 1);
    return v + startDtaq(tag);
}

bool eisOpenCircuitPhase(const Calibration &c, uint8_t a, uint8_t b, float seconds, float stability, double lineHz,
                         EisPhases *out, QString *error) {
    EisPhases p;
    QByteArray sig;
    if (!constSignal(c, a, 0.0f, seconds, 0.25f, &sig, error)) return false;
    Timebase tb;
    timebase(0.25f, c.duty, &tb);
    p.setup = preRunReads("EIS300");
    QByteArray d1 = fields(8);
    putInt(d1, 4, 1);
    p.setup << request(TagPstat, 0x048b, d1) << create(MakeConst, a) << sig;
    PstatBlock blk;
    blk.stability = 1;
    blk.ieRange = 11;
    blk.ieAuto = 0;
    blk.filter = ichFilterIndex(1.0 / double(tb.period));
    blk.lowerLimit = false;
    p.setup += pstatBlock(blk);
    p.setup << attachSignal(a) << initSignal() << withDuty(sig, lineDuty(tb.duty, tb.period, lineHz))
            << pstatInt(Cell, CellMonitor);
    QByteArray mode = fields(4);
    putInt(mode, 0, 2);
    p.check = {create(MakeReadz, b), request(b, 0x0802, mode)};
    p.check += startDtaq(b);
    p.checkDone = {order(TagPstat, 0x0471), detachDtaq(b), destroy(MakeReadz, b), create(MakeOcv, b)};
    QByteArray f = fields(20);
    putInt(f, 12, 1);
    putInt(f, 16, 1);
    p.checkDone << order(b, 0x1202, f);
    putInt(f, 0, 0x1000);
    putFloat(f, 4, stability);
    p.checkDone << order(b, 0x1202, f);
    putInt(f, 0, 0x3000);
    putFloat(f, 8, 1.0f);
    p.checkDone << order(b, 0x1202, f);
    p.checkDone += startDtaq(b);
    p.eocEnd = {pstatInt(Cell, CellOff), detachSignal(a), destroy(MakeConst, a)};
    *out = p;
    return true;
}

QVector<QByteArray> eisMainBlock(float vdc, double zGuess) {
    // Framework's EIS block: its order differs from the other techniques' (the offsets enabled, after VchRangeMode)
    QByteArray pos = fields(20);
    putFloat(pos, 8, 1e-4f);
    putFloat(pos, 16, 1.0f);
    QVector<QByteArray> v = {pstatInt(Cell, CellOff), pstatInt(0x0499, 1), pstatInt(ThermoSelect, 1),
                             pstatInt(Stability, 0), pstatInt(CASpeed, 3), pstatInt(IConvention, 1), pstatInt(Ground, 0),
                             pstatInt(IchRange, 2), pstatInt(IchRangeMode, 0), pstatInt(IchFilter, 4),
                             pstatInt(VchRange, 2), pstatInt(VchRangeMode, 0), pstatInt(IchOffsetEnable, 1),
                             pstatInt(VchOffsetEnable, 1), pstatInt(VchFilter, 4), pstatInt(AchRange, 2),
                             pstatInt(IERangeLowerLimit, 4), pstatInt(IERange, 11), pstatInt(IERangeMode, 0),
                             pstatInt(AnalogOut, 0), pstatFloat(0x044a, 0.0f), pstatFloat(0x0456, 0.0f),
                             pstatFloat(0x045a, vdc), order(TagPstat, 0x045e), order(TagPstat, 0x0448, pos),
                             pstatInt(IERange, ieRangeForCurrent(std::abs(double(vdc)) / std::max(zGuess, 1e-6)))};
    v += objectReads();
    v << pstatInt(Cell, CellOn);
    return v;
}

QVector<QByteArray> eisMeasureI(uint8_t a, uint8_t releasePrevious) {
    QByteArray mode = fields(4);
    putInt(mode, 0, 5);
    QVector<QByteArray> v = {create(MakeReadz, a), request(a, 0x0802, mode)};
    if (releasePrevious) v << detachDtaq(releasePrevious);
    return v + startDtaq(a);
}

QVector<QByteArray> eisMeasureIDone(uint8_t a) { return {order(TagPstat, 0x0471), detachDtaq(a), destroy(MakeReadz, a)}; }

bool parseReadzPoint(const QByteArray &b, double *amps, double *volts) {
    if (b.size() < 0x20 || getShort(b, 4) != 0x0801) return false;
    *amps = getFloat(b, 0x18);
    *volts = getFloat(b, 0x1c);
    return std::isfinite(*amps) && std::isfinite(*volts);
}

namespace {
// the fundamental (S complex) and the energies of one channel's averaged waveform
void fundamental(const std::vector<double> &x, const EisTiming &e, std::complex<double> *S, double *sxx, double *s0) {
    const int n = e.perCycle;
    *S = {};
    *sxx = *s0 = 0;
    for (int j = 0; j < n && j < int(x.size()); ++j) {
        const double ph = 2 * 3.14159265358979323846 * double((int64_t(j) * e.stride) % n) / n;
        *S += x[j] * std::complex<double>(std::cos(ph), -std::sin(ph));
        *sxx += x[j] * x[j];
        *s0 += x[j];
    }
}
}   // namespace

bool eisPrecise(const std::vector<double> &vm, const std::vector<double> &im, const EisTiming &e, double precision) {
    for (const auto *x : {&vm, &im}) {
        std::complex<double> S;
        double sxx, s0;
        fundamental(*x, e, &S, &sxx, &s0);
        const double n = e.perCycle;
        const double P = std::norm(S) * 2 / n, res = sxx - P - s0 * s0 / n;
        if (!(res + P > 0) || !(res / (res + P) < precision)) return false;
    }
    return true;
}

double eisRms(const std::vector<double> &m, const EisTiming &e) {
    std::complex<double> S;
    double sxx, s0;
    fundamental(m, e, &S, &sxx, &s0);
    return e.perCycle > 0 ? std::abs(S) * std::sqrt(2.0) / e.perCycle : 0;
}

bool potentialsWithin(uint16_t model, float lo, float hi, QString *error) { return withinLimits(model, lo, hi, error); }

QVector<QByteArray> eisEnd(uint8_t current, uint8_t ocvTag) {
    QVector<QByteArray> v = closeRun(0);
    if (current) v << detachDtaq(current) << destroy(MakeEis, current);
    if (ocvTag) v << destroy(MakeOcv, ocvTag);
    return v;
}

bool isRequest(const QByteArray &frame) {
    if (frame.size() < 12) return false;
    const uint16_t code = getShort(frame, 4);
    static const QSet<uint16_t> req = {0x036d, 0x0305, 0x0303, 0x0309, 0x039b, 0x03a1, 0x0481, 0x0485, 0x0401, 0x049c, 0x0491, 0x0511, 0x03ad, 0x048b, 0x050c, 0x0802, MakeReadz, MakeReadz + 2,
                                       MakeOcv, MakeOcv + 2, MakeChrono, MakeChrono + 2, MakeCpiv, MakeCpiv + 2,
                                       MakeEis, MakeEis + 2, MakeConst, MakeConst + 2, MakeRamp, MakeRamp + 2,
                                       MakeUpdn, MakeUpdn + 2, MakeDstep, MakeDstep + 2};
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
    // in this order (vendor software, every SetVoltage seen)
    return {pstatFloat(0x045a, volts), pstatFloat(0x0456, 0.0f), pstatFloat(0x044a, 0.0f), order(TagPstat, 0x045e)};
}

QByteArray create(Create kind, uint8_t tag, int32_t chronoType) {
    const bool small = kind == MakeConst || kind == MakeRamp || kind == MakeUpdn || kind == MakeDstep || kind == MakeRupdn;
    static const auto codes = planCodes();
    if (!codes.contains(kind) || tag < 3) return {};
    QByteArray f = fields(small ? 2 : 8);
    f[0] = char(tag);
    f[1] = char(TagPstat);
    if (kind == MakeChrono) putInt(f, 4, chronoType);
    return request(TagSystem, kind, f);
}

QByteArray destroy(Create kind, uint8_t tag) {
    static const auto codes = planCodes();
    if (!codes.contains(kind) || tag < 3) return {};
    return request(TagSystem, uint16_t(kind + 2), QByteArray(1, char(tag)));
}

bool constSignal(const Calibration &c, uint8_t tag, float volts, float seconds, float period, QByteArray *out,
                 QString *error) {
    Timebase tb;
    if (!sampleOk(period, c, &tb, error) || !withinLimits(c.model, volts, volts, error)) return false;
    uint32_t points = countOf(seconds / tb.period);
    if (!std::isfinite(seconds) || seconds < 0 || points > INT32_MAX) {
        if (error) *error = QStringLiteral("Invalid signal duration.");
        return false;
    }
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
    *out = order(tag, 0x1801, f);
    return true;
}

bool dstepSignal(const Calibration &c, uint8_t tag, const float v[3], const float t[3], float period, QByteArray *out,
                 QString *error, int32_t gstatRange) {
    Timebase tb;
    if (!sampleOk(period, c, &tb, error)) return false;
    uint32_t n[3];
    for (int k = 0; k < 3; ++k) {
        if (!std::isfinite(v[k]) || !std::isfinite(t[k]) || t[k] < 0) {
            if (error) *error = QStringLiteral("Invalid step value or duration.");
            return false;
        }
        n[k] = countOf(t[k] / tb.period);
    }
    const uint64_t total = uint64_t(n[0]) + n[1] + n[2];
    if (total == 0 || total > INT32_MAX) {
        if (error) *error = QStringLiteral("Invalid signal sample count.");
        return false;
    }
    const float lo = std::min({v[0], v[1], v[2]}), hi = std::max({v[0], v[1], v[2]});
    if (!withinLimits(c.model, lo, hi, error)) return false;
    // the middle of the levels, not rounded to whole bias steps (VM: 0 / 0.1 / 0.05 V gives 0.05 V)
    const float mid = std::clamp(0.5f * (lo + hi), c.coarse * -32000.0f, c.coarse * 32000.0f);
    float fine[3];
    for (int k = 0; k < 3; ++k) fine[k] = v[k] - mid;
    const int32_t r = scanRange(c, lo - mid, hi - mid);
    if (r < 0) {
        if (error) *error = QStringLiteral("The potentials are too far apart.");
        return false;
    }
    QByteArray f = fields(56);
    for (int k = 0; k < 3; ++k) putFloat(f, 4 * k, fine[k]);
    putInt(f, 0x0c, int32_t(total));
    for (int k = 0; k < 3; ++k) putInt(f, 0x10 + 4 * k, int32_t(n[k]));
    putFloat(f, 0x1c, mid);
    putInt(f, 0x20, r);   // assumed next to the middle as in the other signals (0 in every VM run; CA-3/CA-5 tell)
    if (gstatRange >= 0) putInt(f, 0x24, gstatRange);   // the current range (galvanostatic only; CP-1/CP-2)
    putTimebase(f, 0x28, tb);
    *out = order(tag, 0x1901, f);
    return true;
}

bool rampSignal(const Calibration &c, uint8_t tag, float vInit, float vFinal, float rate, float period, QByteArray *out,
                QString *error) {
    Timebase tb;
    if (!sampleOk(period, c, &tb, error)) return false;
    if (!std::isfinite(rate) || rate == 0 || !std::isfinite(vInit) || !std::isfinite(vFinal)) {
        if (error) *error = QStringLiteral("Invalid sweep settings.");
        return false;
    }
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
    const uint32_t intervals = countOf((ff - fi) / step);
    if (!std::isfinite(step) || std::fabs(step) < c.fine[range] || intervals >= INT32_MAX || intervals == 0) {
        if (error) *error = QStringLiteral("Invalid sweep sample count or potential step.");
        return false;
    }
    const uint32_t n = intervals + 1;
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

bool updnSignal(const Calibration &c, uint8_t tag, float vInit, float vApex, float vFinal, float rateUp, float rateDown,
                float period, QByteArray *out, QString *error) {
    Timebase tb;
    if (!sampleOk(period, c, &tb, error)) return false;
    if (!std::isfinite(vInit) || !std::isfinite(vApex) || !std::isfinite(vFinal) ||
        !std::isfinite(rateUp) || !std::isfinite(rateDown)) {
        if (error) *error = QStringLiteral("Invalid sweep settings.");
        return false;
    }
    const float vmax = std::max({vInit, vApex, vFinal}), vmin = std::min({vInit, vApex, vFinal});
    if (!withinLimits(c.model, vmin, vmax, error)) return false;
    if (vApex == vInit || vApex == vFinal) {
        if (error) *error = QStringLiteral("The sweep's vertices do not make a cycle.");
        return false;
    }
    const Split s = splitQuantised(c, 0.5f * (vmin + vmax));
    const int32_t range = scanRange(c, vmax - s.coarse, vmin - s.coarse);
    if (range < 0) {
        if (error) *error = QStringLiteral("The sweep's potentials are too far apart.");
        return false;
    }
    float up = float(std::fabs(double(rateUp))) * tb.period, down = float(std::fabs(double(rateDown))) * tb.period;
    if (vApex < vInit) up = -up;
    if (vFinal < vApex) down = -down;
    if (!std::isfinite(up) || !std::isfinite(down) || c.fine[range] > std::fabs(up) || c.fine[range] > std::fabs(down)) {
        if (error) *error = QStringLiteral("The potential step per point is smaller than the instrument can set.");
        return false;
    }
    const float hu = 0.5f * float(std::fabs(double(up))), hd = 0.5f * float(std::fabs(double(down)));
    QByteArray f = fields(92);
    putFloat(f, 0x00, vInit - s.coarse);
    putFloat(f, 0x04, vApex - s.coarse);
    putFloat(f, 0x08, vFinal - s.coarse);
    for (int k = 0; k < 3; ++k) putInt(f, 0x0c + 4 * k, 1);   // holds of 0 s: one point
    putFloat(f, 0x18, up);
    putFloat(f, 0x1c, down);
    putFloat(f, 0x20, vApex + hu - s.coarse);
    putFloat(f, 0x24, vApex - hu - s.coarse);
    putFloat(f, 0x28, vFinal + hd - s.coarse);
    putFloat(f, 0x2c, vFinal - hd - s.coarse);
    putFloat(f, 0x34, vInit - s.coarse);
    // 0x38..0x43: 0 in every VM run; coarse and scan range assumed just before the timer as in the other signals
    putFloat(f, 0x44, s.coarse);
    putInt(f, 0x48, range);
    putTimebase(f, 0x4c, tb);
    *out = order(tag, 0x1d01, f);
    return true;
}

// galvanostatic control (CP-1, CP-2 of the 12-18 recording): the range's resistor R = cal × (1e7 / 10^(r-4)) × 30
// in single precision, the signal's volts I / (1 / R)
namespace {
float gstatOhms(int32_t r, const float *ieRes) {
    const float cal = ieRes ? ieRes[r] : 1.0f;
    return float(cal * float(1e7 / std::pow(10.0, r - 4))) * 30.0f;
}
}  // namespace

int32_t gstatRange(float amps, const float *ieRes) {
    if (!std::isfinite(amps)) return -1;
    for (int32_t r = 4; r <= 12; ++r) {
        const float g = 1.0f / gstatOhms(r, ieRes);
        if (std::fabs(amps) <= std::fabs(g) * float(r == 12 ? 30720u : 26624u) * 1e-4f) return r;
    }
    return -1;
}

float gstatVolts(float amps, int32_t range, const float *ieRes) {
    const float ratio = 1.0f / gstatOhms(range, ieRes);
    return amps / ratio;
}

bool rupdnSignal(const Calibration &c, uint8_t tag, const float vtx[4], const float rates[3], float period, int32_t cycles,
                 QByteArray *out, QString *error) {
    Timebase tb;
    if (!sampleOk(period, c, &tb, error)) return false;
    for (int k = 0; k < 4; ++k)
        if (!std::isfinite(vtx[k])) {
            if (error) *error = QStringLiteral("Invalid sweep settings.");
            return false;
        }
    for (int k = 0; k < 3; ++k)
        if (!std::isfinite(rates[k]) || rates[k] == 0) {
            if (error) *error = QStringLiteral("Invalid sweep settings.");
            return false;
        }
    if (cycles < 1 || cycles > 100000) {
        if (error) *error = QStringLiteral("Invalid number of cycles.");
        return false;
    }
    float L[4] = {vtx[0], vtx[1], vtx[2], vtx[3]};
    float vmax = L[0], vmin = L[0];
    for (int k = 1; k < 4; ++k) vmax = std::max(vmax, L[k]), vmin = std::min(vmin, L[k]);
    if (!withinLimits(c.model, vmin, vmax, error)) return false;
    const Split sp = splitQuantised(c, 0.5f * (vmin + vmax));
    const int32_t range = scanRange(c, vmax - sp.coarse, vmin - sp.coarse);
    if (range < 0) {
        if (error) *error = QStringLiteral("The sweep's potentials are too far apart.");
        return false;
    }
    // the three segments L[i] -> L[i+1]; the vendor's DLL swaps the two apexes once if the first two segments are not
    // one up and one down
    int32_t active[3];
    float rate[3], step[3] = {0, 0, 0}, hi[3], lo[3];
    auto segments = [&]() {
        for (int i = 0; i < 3; ++i) {
            if (L[i] == L[i + 1]) {
                active[i] = 0, rate[i] = 0;
            } else {
                active[i] = 1;
                rate[i] = float(std::fabs(double(rates[i])));
                if (L[i + 1] - L[i] < 0) rate[i] = -rate[i];
                step[i] = tb.period * rate[i];
            }
            const float a = float(std::fabs(double(step[i])));
            hi[i] = a * 0.55f + L[i + 1];
            lo[i] = L[i + 1] - a * 0.55f;
        }
        return active[0] && active[1] && !((rate[0] > 0 && rate[1] > 0) || (rate[0] < 0 && rate[1] < 0));
    };
    if (!segments()) {
        std::swap(L[1], L[2]);
        if (!segments()) {
            if (error) *error = QStringLiteral("The sweep's vertices do not make a cycle.");
            return false;
        }
    }
    for (int i = 0; i < 3; ++i)
        if (active[i] && (!std::isfinite(step[i]) || double(c.fine[range]) > std::fabs(double(step[i])))) {
            if (error) *error = QStringLiteral("The potential step per point is smaller than the instrument can set.");
            return false;
        }
    QByteArray f = fields(124);
    for (int k = 0; k < 4; ++k) putFloat(f, 4 * k, L[k] - sp.coarse);
    for (int i = 0; i < 3; ++i) {
        putInt(f, 0x10 + 4 * i, 1);   // points held at the vertex: trunc(0 s / T) + 1
        putInt(f, 0x1c + 4 * i, 1);   // hold flags
        putInt(f, 0x28 + 4 * i, active[i]);
        putFloat(f, 0x34 + 4 * i, step[i]);
        putFloat(f, 0x40 + 8 * i, hi[i] - sp.coarse);
        putFloat(f, 0x44 + 8 * i, lo[i] - sp.coarse);
    }
    putFloat(f, 0x58, L[0] - sp.coarse);
    putInt(f, 0x5c, cycles);
    // 0x60: current range (galvanostatic only)
    putFloat(f, 0x64, sp.coarse);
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
    if (!(f >= 1e-5 && f <= 1e6)) return e;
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
    if (e.perCycle == 0 || !(amplitude > 0 && amplitude <= kEisMaxAmplitude)) return {};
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

QByteArray attachSignal(uint8_t t) { return order(t, 0x0601); }
QByteArray detachSignal(uint8_t t) { return order(t, 0x0602); }
QByteArray initSignal() { return order(TagPstat, 0x0477); }
QByteArray attachDtaq(uint8_t t) { return order(t, 0x0501); }
QByteArray detachDtaq(uint8_t t) { return order(t, 0x0502); }

QByteArray dtaqArm(uint8_t t, int32_t mode) {
    QByteArray f = fields(4);
    putInt(f, 0, mode);
    return request(t, 0x0511, f);
}

QByteArray dtaqRun(uint8_t t) {
    QByteArray f = fields(4);
    putInt(f, 0, 1);
    return order(t, 0x0503, f);
}

QByteArray dtaqStop(uint8_t t) { return order(t, 0x0504); }

QVector<QByteArray> startDtaq(uint8_t t) { return {attachDtaq(t), dtaqArm(t, 0), dtaqRun(t)}; }

QVector<QByteArray> stopDtaq(uint8_t t, bool running) {
    if (!running) return {pstatInt(Cell, CellOff)};
    return {dtaqStop(t), pstatInt(Cell, CellOff)};
}

QVector<QByteArray> closePstat(uint8_t signalTag) {
    QVector<QByteArray> v = {order(TagPstat, 0x0469), pstatInt(0x0454, 15), pstatFloat(AnalogOut, 0.0f),
                             pstatInt(0x04c2, 0), pstatInt(IERangeLowerLimit, 6)};
    if (signalTag) v << detachSignal(signalTag);
    v << order(TagPstat, 0x0471);
    return v;
}

QVector<QByteArray> releaseDtaq(Create kind, uint8_t t, bool running) {
    if (!running) return {detachDtaq(t), destroy(kind, t)};
    return {dtaqStop(t), dtaqStop(t), dtaqStop(t), detachDtaq(t), destroy(kind, t)};
}

QVector<QByteArray> eisStart(uint8_t t, double frequency, float amplitude) {
    QVector<QByteArray> v = {eisCreate(t, frequency, amplitude), pstatInt(DDSRange, 0)};
    return v + startDtaq(t);
}

QVector<QByteArray> eisNext(uint8_t t) { return {dtaqStop(t), detachDtaq(t), destroy(MakeEis, t)}; }

bool parseDataPoint(const QByteArray &b, DataPoint *p) {
    if (b.size() >= 0x30 && getShort(b, 4) == 0x1201) {
        // an open-circuit point (12-18: T, Vf, Vm, Ach against the .DTA; +0x18 not in the file)
        *p = DataPoint();
        p->index = getUInt(b, 0x08);
        p->ieRange = uint8_t(b[0x0c]);
        p->t = getFloat(b, 0x10);
        p->vf = getFloat(b, 0x1c);
        p->vu = getFloat(b, 0x20);
        p->ach = getFloat(b, 0x24);
        p->overload = uint16_t(~getShort(b, 0x28) & 0x1fff);   // active low: 0x1fff on clean points (12-18)
        p->stopTest = getShort(b, 0x2a);
        p->temp = getFloat(b, 0x2c);
        return true;
    }
    const bool cv = getShort(b, 4) == 0x1301;   // CV points: the chrono layout, the curve at 0x30 (12-18 CV-1/CV-2)
    if (b.size() < 0x30 || (getShort(b, 4) != PointCode && !cv)) return false;
    *p = DataPoint();
    p->index = getUInt(b, 0x08);
    p->ieRange = uint8_t(b[0x0c]);
    p->t = getFloat(b, 0x10);
    p->vsig = getFloat(b, 0x14);
    p->im = getFloat(b, 0x18);
    p->vf = getFloat(b, 0x1c);
    p->vu = getFloat(b, 0x20);
    p->ach = getFloat(b, 0x24);
    p->overload = uint16_t(~getShort(b, 0x28) & 0x1fff);   // active low (12-18: 0x1fff on clean points)
    p->stopTest = getShort(b, 0x2a);
    p->temp = getFloat(b, 0x2c);
    if (cv) p->segment = b.size() >= 0x34 ? int32_t(getUInt(b, 0x30)) : 0;
    else p->q = b.size() >= 0x34 ? getFloat(b, 0x30) : 0.0f;
    return true;
}

std::complex<double> eisImpedance(const std::vector<double> &vs, const std::vector<double> &is, const EisTiming &e) {
    const int n = e.perCycle;
    std::complex<double> sv, si;
    if (n <= 0 || int(vs.size()) < n || int(is.size()) < n) return {};
    for (int j = 0; j < n; ++j) {
        const double ph = 2 * 3.14159265358979323846 * double((int64_t(j) * e.stride) % n) / n;
        const std::complex<double> w(std::cos(ph), -std::sin(ph));
        sv += vs[j] * w;
        si += is[j] * w;
    }
    return std::abs(si) > 0 ? sv / si : std::complex<double>();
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

// the potentiostat's settings before a run: those the vendor software sent in every VM experiment (potentiostat
// mode, stability 0, automatic current, potential and current-channel ranges). Values it skips when unchanged are
// sent anyway (a fresh connection does not know them).
void pstatSetup(QVector<QByteArray> *v) {
    *v << pstatInt(CtrlMode, 1) << pstatInt(Stability, 0) << pstatInt(IERangeMode, 1) << pstatInt(VchRangeMode, 1)
       << pstatInt(IchRangeMode, 1);
}

}  // namespace

// ---- the vendor software's run sequence (12-18 recording) ----

float lineDuty(float duty, float period, double lineHz) {
    if (!(lineHz > 0) || !(period > 0) || !(duty > 0)) return duty;
    const double cycles = std::floor(double(duty) * double(period) * lineHz + 1e-6);
    if (cycles < 1) return duty;
    return float(cycles / (lineHz * double(period)));
}

QByteArray withDuty(const QByteArray &signal, float duty) {
    QByteArray s = signal;
    if (s.size() >= 24) putFloat(s, s.size() - 8, duty);
    return s;
}

// ENCODING.md: FUN_10046320 (current channel, >) and FUN_10045ce0 (voltage channel, >=)
int32_t ichFilterIndex(double hz) { return hz > 101000 ? 0 : hz > 5050 ? 1 : hz > 505 ? 2 : hz > 2.525 ? 3 : 4; }
int32_t vchFilterIndex(double hz) { return hz >= 101000 ? 0 : hz >= 5050 ? 1 : hz >= 505 ? 2 : hz >= 2.525 ? 3 : 4; }
// FUN_10046500 compares the single-precision value with double limits: 0.3f is above 0.3 (CA-2 got range 2)
int32_t vchRangeIndex(float v) {
    const double a = std::fabs(double(v));
    return a <= 0.03 ? 0 : a <= 0.3 ? 1 : a <= 3 ? 2 : 3;
}

QVector<QByteArray> preRunReads(const char *licence) {
    QByteArray f = fields(24);
    const QByteArray name = QByteArray("AUTH") + licence;
    for (int k = 0; k < name.size() && k < 24; ++k) f[k] = name[k];
    QByteArray date = fields(8);
    return {request(TagSystem, 0x03ad, f), request(TagPstat, 0x049c), request(TagPstat, 0x049c),
            request(TagPstat, 0x048b, date)};
}

QVector<QByteArray> objectReads() {
    QByteArray d0 = fields(8), d1 = fields(8);
    putInt(d1, 4, 1);
    return {request(TagPstat, 0x049c), request(TagPstat, 0x049c), request(TagPstat, 0x049c),
            request(TagPstat, 0x048b, d0), request(TagPstat, 0x048b, d1)};
}

QVector<QByteArray> pstatBlock(const PstatBlock &b) {
    QVector<QByteArray> v = {pstatInt(Cell, CellOff), pstatInt(0x0499, 1), pstatInt(ThermoSelect, 1),
                             pstatInt(Stability, b.stability), pstatInt(CASpeed, b.caSpeed), pstatInt(IConvention, 1),
                             pstatInt(Ground, 0), pstatInt(IchRange, 2), pstatInt(IchRangeMode, b.ichRangeMode),
                             pstatInt(IchOffsetEnable, 0), pstatInt(IchFilter, b.filter), pstatInt(VchRange, 3),
                             pstatInt(VchRangeMode, 1), pstatInt(VchOffsetEnable, 0), pstatInt(VchFilter, b.filter),
                             pstatInt(AchRange, 2)};
    if (b.lowerLimit) v << pstatInt(IERangeLowerLimit, 4);
    QByteArray pos = fields(20);   // 0x0448: the same in every run (0, 0, 1e-4, 0, 1.0)
    putFloat(pos, 8, 1e-4f);
    putFloat(pos, 16, 1.0f);
    v << pstatInt(IERange, b.ieRange) << pstatInt(IERangeMode, b.ieAuto) << pstatInt(AnalogOut, 0)
      << pstatFloat(0x044a, 0.0f) << pstatFloat(0x0456, 0.0f) << pstatFloat(0x045a, b.volts) << order(TagPstat, 0x045e)
      << order(TagPstat, 0x0448, pos);
    return v;
}

namespace {

// the chronoamperometry acquisition's settings as Framework sends them: cleared, the configuration request, then
// its stop tests one by one (the values are the same in every CA of the recording, whatever the current range)
QVector<QByteArray> caDtaqSettings(uint8_t tag, float lower, float upper) {
    QByteArray cfg = fields(12);
    putInt(cfg, 0, 1);
    putInt(cfg, 8, 1);
    QVector<QByteArray> v = {chronoSettings(tag), request(tag, 0x050c, cfg)};
    QByteArray f = fields(60);
    v << order(tag, 0x0902, f);
    putInt(f, 52, 50);
    v << order(tag, 0x0902, f);
    putInt(f, 56, 50);
    v << order(tag, 0x0902, f);
    putInt(f, 4, 1);
    putFloat(f, 32, lower);   // CA: current, CP: potential (CP-1: -1, +1 V)
    v << order(tag, 0x0902, f);
    putInt(f, 4, 3);
    putFloat(f, 36, upper);
    v << order(tag, 0x0902, f);
    return v;
}

// closing after a run, as Framework does (the lower current limit back to 4)
QVector<QByteArray> closeRun(uint8_t signalTag) {
    QVector<QByteArray> v = {order(TagPstat, 0x0469), pstatInt(0x0454, 15), pstatFloat(AnalogOut, 0.0f),
                             pstatInt(0x04c2, 0), pstatInt(IERangeLowerLimit, 4)};
    if (signalTag) v << detachSignal(signalTag);
    v << order(TagPstat, 0x0471);
    return v;
}

}  // namespace

// Framework's close after a run (public for the driver's shutdown)
QVector<QByteArray> releaseRun(uint8_t signalTag) { return closeRun(signalTag); }

bool caPlan(const Calibration &c, const float v[3], const float t[3], float period, const PlanOptions &o, Plan *out,
            QString *error) {
    Plan p;
    p.signalTag = o.firstTag;
    p.dtaqTag = uint8_t(o.firstTag + 1);
    p.signalKind = MakeDstep;
    p.dtaqKind = MakeChrono;
    QByteArray sig;
    if (!dstepSignal(c, p.signalTag, v, t, period, &sig, error)) return false;
    Timebase tb;
    timebase(period, c.duty, &tb);
    const double hz = 1.0 / double(tb.period);
    PstatBlock b;
    b.filter = ichFilterIndex(hz);
    if (o.ieRange >= 0) {
        if (o.ieRange > 15) {
            if (error) *error = QStringLiteral("Invalid current range.");
            return false;
        }
        b.ieRange = o.ieRange;
        b.ieAuto = 0;
    }
    if (b.filter != vchFilterIndex(hz)) {   // the two tables differ only at their limits; Framework sends one value
        if (error) *error = QStringLiteral("This sample period sits on a filter limit; choose another.");
        return false;
    }
    float vmax = 0;
    for (int k = 0; k < 3; ++k) vmax = std::max(vmax, std::fabs(v[k]));
    QVector<QByteArray> &s = p.setup;
    s += preRunReads("PHE200");
    s += pstatBlock(b);
    s << pstatInt(VchRangeMode, 0) << pstatInt(VchRange, vchRangeIndex(vmax));
    s += objectReads();
    s << create(MakeDstep, p.signalTag) << sig << attachSignal(p.signalTag);
    s << create(MakeChrono, p.dtaqTag, ChronoAmp);
    s += caDtaqSettings(p.dtaqTag, -o.caCurrentLimit, o.caCurrentLimit);
    s << initSignal() << withDuty(sig, lineDuty(tb.duty, tb.period, o.lineHz)) << pstatInt(Cell, CellOn);
    p.start = startDtaq(p.dtaqTag);
    p.period = tb.period;
    p.expectedPoints = uint32_t(getInt(sig, 0x14));
    // stopped by the user (CA-1-abort): 0504 twice, 0471, 0504 twice, detach, release the acquisition, detach and
    // release the signal, then the close. Framework sends no cell-off here; ours goes right after the first 0504
    // (our rule: the cell off first, confirmed).
    p.stop = {dtaqStop(p.dtaqTag), pstatInt(Cell, CellOff), dtaqStop(p.dtaqTag)};
    p.teardown = {order(TagPstat, 0x0471), dtaqStop(p.dtaqTag), dtaqStop(p.dtaqTag), detachDtaq(p.dtaqTag),
                  destroy(MakeChrono, p.dtaqTag), detachSignal(p.signalTag), destroy(MakeDstep, p.signalTag)};
    p.teardown += closeRun(0);
    // ended by the instrument (0x050a): the cell off, the close; then our own release of the objects (types the
    // vendor software sends; Framework keeps them until its experiment window closes)
    p.stopDone = stopDtaq(p.dtaqTag, false);
    p.teardownDone = closeRun(p.signalTag);
    p.teardownDone << destroy(MakeDstep, p.signalTag);
    p.teardownDone += releaseDtaq(MakeChrono, p.dtaqTag, false);
    applyCtrlMode(&p.setup, p.ctrlMode, o.ctrlModeNow);
    *out = p;
    return true;
}

bool ocpPlan(const Calibration &c, float seconds, float period, const PlanOptions &o, Plan *out, QString *error) {
    Plan p;
    const float run = period + 0.01f;   // Framework: 0.5 s ran as 0.51 s, 0.1 s as 0.11 s (and the .DTA's times)
    QByteArray sig;
    if (!constSignal(c, o.firstTag, 0.0f, seconds, run, &sig, error)) return false;
    Timebase tb;
    timebase(run, c.duty, &tb);
    const double hz = 1.0 / double(tb.period);
    PstatBlock b;
    b.stability = 1;
    b.ieRange = 11;
    b.filter = ichFilterIndex(hz);
    if (b.filter != vchFilterIndex(hz)) {
        if (error) *error = QStringLiteral("This sample period sits on a filter limit; choose another.");
        return false;
    }
    p.signalTag = o.firstTag;
    p.dtaqTag = uint8_t(o.firstTag + 1);
    p.preTag = uint8_t(o.firstTag + 2);
    p.signalKind = MakeConst;
    p.dtaqKind = MakeOcv;
    QVector<QByteArray> &s = p.setup;
    s += preRunReads("DC105");
    s += pstatBlock(b);
    s += objectReads();
    s << create(MakeConst, p.signalTag) << sig << attachSignal(p.signalTag) << initSignal()
      << withDuty(sig, lineDuty(tb.duty, tb.period, o.lineHz));
    s << create(MakeOcv, p.dtaqTag) << ocvSettings(p.dtaqTag) << ocvSettings(p.dtaqTag);
    QByteArray f = fields(20);
    putInt(f, 0, 0x2000);
    putFloat(f, 8, 1.0f);
    putInt(f, 12, 1);
    putInt(f, 16, 1);
    s << order(p.dtaqTag, 0x1202, f);
    QByteArray mode = fields(4);
    putInt(mode, 0, 2);
    p.preStart = {create(MakeReadz, p.preTag), request(p.preTag, 0x0802, mode)};
    p.preStart += startDtaq(p.preTag);
    p.preAfter = {order(TagPstat, 0x0471), detachDtaq(p.preTag), destroy(MakeReadz, p.preTag), pstatInt(Cell, CellMonitor)};
    p.start = startDtaq(p.dtaqTag);
    p.period = tb.period;
    p.expectedPoints = uint32_t(getInt(sig, 0x0c));
    // the instrument ends it: the cell off; Framework's close and release come with its next experiment
    p.stopDone = stopDtaq(p.dtaqTag, false);
    p.teardownDone = {detachSignal(p.signalTag), destroy(MakeConst, p.signalTag)};
    p.teardownDone += closeRun(0);
    p.teardownDone << detachDtaq(p.dtaqTag) << destroy(MakeOcv, p.dtaqTag);
    p.stop = {dtaqStop(p.dtaqTag), pstatInt(Cell, CellOff), dtaqStop(p.dtaqTag)};
    p.teardown = {order(TagPstat, 0x0471), dtaqStop(p.dtaqTag), dtaqStop(p.dtaqTag), detachDtaq(p.dtaqTag),
                  destroy(MakeOcv, p.dtaqTag), detachSignal(p.signalTag), destroy(MakeConst, p.signalTag)};
    p.teardown += closeRun(0);
    applyCtrlMode(&p.setup, p.ctrlMode, o.ctrlModeNow);
    *out = p;
    return true;
}

void applyCtrlMode(QVector<QByteArray> *setup, int32_t want, int32_t now) {
    if (want == now) return;
    int at = 0;
    for (int k = 0; k < setup->size(); ++k)
        if (setup->at(k).size() >= 6 && uint8_t(setup->at(k)[2]) == TagPstat && getShort(setup->at(k), 4) == ThermoSelect) {
            at = k + 1;
            break;
        }
    setup->insert(at, pstatInt(CtrlMode, want));
}

bool cpPlan(const Calibration &c, const float amps[3], const float t[3], float period, const PlanOptions &o, Plan *out,
            QString *error) {
    Plan p;
    p.signalTag = o.firstTag;
    p.dtaqTag = uint8_t(o.firstTag + 1);
    p.signalKind = MakeDstep;
    p.dtaqKind = MakeChrono;
    p.ctrlMode = 0;
    float imax = 0;
    for (int k = 0; k < 3; ++k) {
        if (!std::isfinite(amps[k])) {
            if (error) *error = QStringLiteral("Invalid current.");
            return false;
        }
        imax = std::max(imax, std::fabs(amps[k]));
    }
    const int32_t range = gstatRange(imax, o.ieRes);
    if (range < 0) {
        if (error) *error = QStringLiteral("The current is above the instrument's largest range.");
        return false;
    }
    float v[3];
    for (int k = 0; k < 3; ++k) v[k] = gstatVolts(amps[k], range, o.ieRes);
    QByteArray sig;
    if (!dstepSignal(c, p.signalTag, v, t, period, &sig, error, range)) return false;
    if (!(o.cpVoltLimit > 0 && o.cpVoltLimit <= 12)) {
        if (error) *error = QStringLiteral("Invalid potential limit.");
        return false;
    }
    Timebase tb;
    timebase(period, c.duty, &tb);
    const double hz = 1.0 / double(tb.period);
    PstatBlock b;
    b.filter = ichFilterIndex(hz);
    b.ieRange = 11;   // Framework's CP sets 11 whatever the current (CP-1, CP-2); the signal carries its own range
    b.ieAuto = 0;
    if (b.filter != vchFilterIndex(hz)) {
        if (error) *error = QStringLiteral("This sample period sits on a filter limit; choose another.");
        return false;
    }
    QVector<QByteArray> &s = p.setup;
    s += preRunReads("PHE200");
    s += pstatBlock(b);
    s << create(MakeDstep, p.signalTag) << sig << attachSignal(p.signalTag);
    s << create(MakeChrono, p.dtaqTag, ChronoPot);
    s += caDtaqSettings(p.dtaqTag, -o.cpVoltLimit, o.cpVoltLimit);
    s << initSignal() << withDuty(sig, lineDuty(tb.duty, tb.period, o.lineHz));
    s += objectReads();
    s << pstatInt(Cell, CellOn);
    p.start = startDtaq(p.dtaqTag);
    p.period = tb.period;
    p.expectedPoints = uint32_t(getInt(sig, 0x14));
    // stopped by the user or ended by the instrument: as chronoamperometry (the same objects)
    p.stop = {dtaqStop(p.dtaqTag), pstatInt(Cell, CellOff), dtaqStop(p.dtaqTag)};
    p.teardown = {order(TagPstat, 0x0471), dtaqStop(p.dtaqTag), dtaqStop(p.dtaqTag), detachDtaq(p.dtaqTag),
                  destroy(MakeChrono, p.dtaqTag), detachSignal(p.signalTag), destroy(MakeDstep, p.signalTag)};
    p.teardown += closeRun(0);
    p.stopDone = stopDtaq(p.dtaqTag, false);
    p.teardownDone = closeRun(p.signalTag);
    p.teardownDone << destroy(MakeDstep, p.signalTag);
    p.teardownDone += releaseDtaq(MakeChrono, p.dtaqTag, false);
    applyCtrlMode(&p.setup, p.ctrlMode, o.ctrlModeNow);
    *out = p;
    return true;
}

bool cvPlan(const Calibration &c, const float v[4], float rate, float period, int32_t cycles, const PlanOptions &o,
            Plan *out, QString *error) {
    Plan p;
    p.signalTag = o.firstTag;
    p.dtaqTag = uint8_t(o.firstTag + 1);
    p.signalKind = MakeRupdn;
    p.dtaqKind = MakeCvDtaq;
    const float rates[3] = {rate, rate, rate};
    QByteArray sig;
    if (!rupdnSignal(c, p.signalTag, v, rates, period, cycles, &sig, error)) return false;
    Timebase tb;
    timebase(period, c.duty, &tb);
    const double hz = 1.0 / double(tb.period);
    PstatBlock b;
    b.stability = 1;
    b.ichRangeMode = 0;
    b.filter = ichFilterIndex(hz);
    b.ieAuto = 0;
    if (o.ieRange >= 0) {
        if (o.ieRange > 15) {
            if (error) *error = QStringLiteral("Invalid current range.");
            return false;
        }
        b.ieRange = o.ieRange;   // Framework: the range for its "Max current" (CV-1: 1 mA -> 10), fixed
    } else {
        b.ieRange = 10;          // no stated current: 3 mA, fixed, as Framework ran CV-1/CV-2 (autorange in a CV
    }                            // was never recorded on the instrument)
    if (b.filter != vchFilterIndex(hz)) {
        if (error) *error = QStringLiteral("This sample period sits on a filter limit; choose another.");
        return false;
    }
    float vmax = 0;
    for (int k = 0; k < 4; ++k) vmax = std::max(vmax, std::fabs(v[k]));
    QVector<QByteArray> &s = p.setup;
    // Framework's CV: no licence request; the sweep is made before the potentiostat block
    s += preRunReads("PHE200").mid(1);
    s << create(MakeRupdn, p.signalTag) << sig;
    s += pstatBlock(b);
    s << pstatInt(VchRangeMode, 0) << pstatInt(VchRange, vchRangeIndex(vmax));
    s += objectReads();
    QByteArray cfg = fields(12);
    putInt(cfg, 0, 1);
    putInt(cfg, 8, 1);
    s << create(MakeCvDtaq, p.dtaqTag) << order(p.dtaqTag, 0x1302, fields(80)) << request(p.dtaqTag, 0x050c, cfg);
    s << attachSignal(p.signalTag) << initSignal() << withDuty(sig, lineDuty(tb.duty, tb.period, o.lineHz))
      << pstatInt(Cell, CellOn);
    p.start = startDtaq(p.dtaqTag);
    p.period = tb.period;
    p.stop = {dtaqStop(p.dtaqTag), pstatInt(Cell, CellOff), dtaqStop(p.dtaqTag)};
    p.teardown = {order(TagPstat, 0x0471), dtaqStop(p.dtaqTag), dtaqStop(p.dtaqTag), detachDtaq(p.dtaqTag),
                  destroy(MakeCvDtaq, p.dtaqTag), detachSignal(p.signalTag), destroy(MakeRupdn, p.signalTag)};
    p.teardown += closeRun(0);
    // ended by the instrument: the cell off and Framework's close (CV-1); then our release of both objects (the
    // messages Framework sends when its window closes: 0502 + 0323, 0353)
    p.stopDone = stopDtaq(p.dtaqTag, false);
    p.teardownDone = closeRun(p.signalTag);
    p.teardownDone << destroy(MakeRupdn, p.signalTag);
    p.teardownDone += releaseDtaq(MakeCvDtaq, p.dtaqTag, false);
    applyCtrlMode(&p.setup, p.ctrlMode, o.ctrlModeNow);
    *out = p;
    return true;
}

bool stepLimits(const Step &s, QString *error) {
    if (s.kind != Technique::Eis && s.kind != Technique::Sweep && !(s.interval > 0 && s.interval <= 600)) {
        if (error) *error = QStringLiteral("The sample period must be above 0 and at most 600 s.");   // the vendor's limit
        return false;
    }
    if (s.kind == Technique::Sweep) {   // planStep's own sweep limits; the period goes to the instrument as a 32-bit float
        const float period = float(s.vStep / s.rate);
        if (!(s.rate > 0 && s.vStep > 0 && std::isfinite(s.rate) && std::isfinite(s.vStep)) || !std::isnormal(float(s.rate)) ||
            !std::isnormal(float(s.vStep)) || !std::isnormal(period)) {
            if (error) *error = QStringLiteral("Invalid sweep settings: the rate and the step (rate × sample period) must be above 0 and in range.");
            return false;
        }
    }
    if (s.kind != Technique::Eis) return true;
    const double vac = double(float(s.vacMv) * 0.001f);   // as Framework rounds it
    if (!(vac > 0) || vac > double(kEisMaxAmplitude)) {
        if (error) *error = QStringLiteral("The AC amplitude must be above 0 and at most 126 mV rms.");
        return false;
    }
    if (s.fStart > kEisMaxFrequency * 1.000001 || s.fEnd > kEisMaxFrequency * 1.000001) {
        if (error) *error = QStringLiteral("The highest frequency on this instrument is 100 kHz.");
        return false;
    }
    if (eisTiming(s.fStart).perCycle == 0 || eisTiming(s.fEnd).perCycle == 0 || !(s.perDecade >= 1 && s.perDecade <= 100)) {
        if (error) *error = QStringLiteral("Invalid frequency range or point density.");
        return false;
    }
    const int n = int(std::lround(std::fabs(std::log10(s.fStart / s.fEnd)) * s.perDecade)) + 1;
    const double dir = s.fEnd < s.fStart ? -1.0 : 1.0;
    for (int k = 0; k < n; ++k)
        if (std::pow(10.0, std::log10(s.fStart) + k * dir / s.perDecade) > kEisMaxFrequency * 1.000001) {   // rounded point count
            if (error) *error = QStringLiteral("The highest frequency on this instrument is 100 kHz.");
            return false;
        }
    return true;
}

bool planStep(const Step &s, double ocp, const Calibration &c, const PlanOptions &o, Plan *p, QString *error) {
    if (o.firstTag < 3 || o.firstTag > 254 || (s.vsOcp && s.kind != Technique::Current && !std::isfinite(ocp))) {
        if (error) *error = QStringLiteral("Invalid acquisition settings.");
        return false;
    }
    Plan plan;
    if (!c.valid()) {
        if (error) *error = QStringLiteral("The instrument's converter steps are not known (connect first).");
        return false;
    }
    if (!stepLimits(s, error)) return false;
    if (((s.kind == Technique::Ocp || s.kind == Technique::Hold || (s.kind == Technique::Current && s.reverseS <= 0)) &&
         !(s.duration > 0 && std::isfinite(s.duration))) ||
        (s.kind == Technique::Sweep && !(s.rate > 0 && s.vStep > 0 && std::isfinite(s.rate) && std::isfinite(s.vStep)))) {
        if (error) *error = QStringLiteral("Invalid duration or sweep settings.");
        return false;
    }
    // levels vs Eoc: the vendor software rounds the open circuit to 2^-18 V (CA-4 of the 12-18 recording)
    const float off = s.vsOcp && s.kind != Technique::Current ? float(std::nearbyint(ocp * 262144.0) / 262144.0) : 0.0f;
    plan.signalTag = o.firstTag;
    plan.dtaqTag = uint8_t(o.firstTag + 1);
    QVector<QByteArray> &v = plan.setup;
    pstatSetup(&v);
    QByteArray sig;
    int32_t cell = CellOn;
    Timebase tb;
    switch (s.kind) {
    case Technique::Ocp:   // Framework's Corrosion Potential sequence
        return ocpPlan(c, float(s.duration), float(s.interval), o, p, error);
    case Technique::Hold: {
        // the vendor's chronoamperometry signal (three levels); a hold is the same level throughout: one point,
        // the rest, one point
        const float level = float(s.value) + off;
        if (!sampleOk(float(s.interval), c, &tb, error)) return false;
        const uint32_t n = countOf(float(s.duration) / tb.period);
        if (n < 3 || n > INT32_MAX) {
            if (error) *error = QStringLiteral("The hold is shorter than three sample periods.");
            return false;
        }
        const float lv[3] = {level, level, level};
        const float tt[3] = {tb.period, float(double(n - 2) * double(tb.period)), tb.period};
        return caPlan(c, lv, tt, float(s.interval), o, p, error);   // Framework's chronoamperometry sequence
    }
    case Technique::Sweep: {
        const float rate = float(s.rate), period = float(s.vStep / s.rate);
        if (s.pulse != Step::NoPulse || s.apexI > 0) {
            if (error) *error = QStringLiteral("Pulse voltammetry and reversing at a current are not available on the Interface 1010E yet.");
            return false;
        }
        if (!s.lsv) {   // Framework's cyclic voltammetry (a cyclic sweep even for one cycle)
            const float v[4] = {float(s.vInit) + off, float(s.v1) + off, float(s.v2) + off, float(s.vFinal) + off};
            return cvPlan(c, v, rate, period, s.cycles, o, p, error);
        }
        if (!rampSignal(c, plan.signalTag, float(s.vInit) + off, float(s.v1) + off, rate, period, &sig, error)) return false;
        plan.signalKind = MakeRamp;
        plan.dtaqKind = MakeCpiv;
        timebase(period, c.duty, &tb);
        break;
    }
    case Technique::Eis: {
        // as Framework's Potentiostatic EIS: open circuit (10 s, ending at 0.1 mV/s), then one acquisition per
        // frequency, the ranges, offsets and amplitude chosen from the last point (eisChoose)
        plan.eis = true;
        plan.dtaqKind = MakeEis;
        plan.signalTag = o.firstTag;
        plan.preTag = uint8_t(o.firstTag + 1);
        plan.eisTags[0] = o.firstTag;
        plan.eisTags[1] = uint8_t(o.firstTag + 2);
        plan.dtaqTag = o.firstTag;
        plan.vac = double(float(s.vacMv) * 0.001f);   // as Framework rounds it
        plan.amplitude = float(plan.vac);
        if (!(plan.vac > 0) || plan.vac > double(kEisMaxAmplitude)) {
            if (error) *error = QStringLiteral("The AC amplitude must be above 0 and at most 126 mV rms.");
            return false;
        }
        plan.vdc = s.vdc;
        plan.vsOcp = s.vsOcp;
        plan.zGuess = std::isfinite(s.zGuess) && s.zGuess > 0 ? s.zGuess : 100;
        if (!withinLimits(c.model, float(s.vdc - 1.414 * plan.vac), float(s.vdc + 1.414 * plan.vac), error))
            return false;
        if (s.fStart > kEisMaxFrequency * 1.000001 || s.fEnd > kEisMaxFrequency * 1.000001) {
            if (error) *error = QStringLiteral("The highest frequency on this instrument is 100 kHz.");
            return false;
        }
        if (eisTiming(s.fStart).perCycle == 0 || eisTiming(s.fEnd).perCycle == 0 ||
            !(s.perDecade >= 1 && s.perDecade <= 100)) {
            if (error) *error = QStringLiteral("Invalid frequency range or point density.");
            return false;
        }
        // Framework's frequencies: 10^(log10(start) ± i/perDecade), the first measured twice (a check, discarded)
        const int n = int(std::lround(std::fabs(std::log10(s.fStart / s.fEnd)) * s.perDecade)) + 1;
        const double dir = s.fEnd < s.fStart ? -1.0 : 1.0;
        for (int k = 0; k < n; ++k) plan.frequencies << std::pow(10.0, std::log10(s.fStart) + k * dir / s.perDecade);
        for (double fk : plan.frequencies)
            if (fk > kEisMaxFrequency * 1.000001) {   // a point past the end of the range (rounded point count)
                if (error) *error = QStringLiteral("The highest frequency on this instrument is 100 kHz.");
                return false;
            }
        plan.frequencies.prepend(plan.frequencies.first());
        EisPhases ph;
        if (!eisOpenCircuitPhase(c, plan.signalTag, plan.preTag, 10.0f, 1e-4f, o.lineHz, &ph, error)) return false;
        plan.setup = ph.setup;
        applyCtrlMode(&plan.setup, 1, o.ctrlModeNow);
        plan.preStart = ph.check;
        plan.preAfter = ph.checkDone;
        plan.eocEnd = ph.eocEnd;
        // until the first acquisition: the open circuit's stop
        plan.stop = plan.stopDone = {dtaqStop(plan.preTag)};
        plan.teardown = plan.teardownDone = closeRun(plan.signalTag);
        *p = plan;
        return true;
    }
    case Technique::Current: {
        // Framework's Chronopotentiometry (three currents in turn): a steady current is one point, the rest, one point;
        // one reversal is +I then -I
        if (s.pulses > 0 || (s.reverseS > 0 && s.cycles > 1)) {
            if (error) *error = QStringLiteral("Repeated current pulses or reversals are not available on the Interface 1010E yet.");
            return false;
        }
        if (!sampleOk(float(s.interval), c, &tb, error)) return false;
        const float i = float(s.value), T = tb.period;
        const double whole = s.reverseS > 0 ? s.reverseS : s.duration;
        if (!(whole > 0 && std::isfinite(whole))) {
            if (error) *error = QStringLiteral("Invalid duration.");
            return false;
        }
        const uint32_t n = countOf(float(whole) / T);
        if (n < (s.reverseS > 0 ? 2u : 3u) || n > INT32_MAX / 2) {
            if (error) *error = QStringLiteral("The step is shorter than three sample periods.");
            return false;
        }
        if (s.reverseS > 0) {
            const float lv[3] = {i, i, -i};
            const float tt[3] = {T, float(double(n - 1) * double(T)), float(double(n) * double(T))};
            return cpPlan(c, lv, tt, float(s.interval), o, p, error);
        }
        const float lv[3] = {i, i, i};
        const float tt[3] = {T, float(double(n - 2) * double(T)), T};
        return cpPlan(c, lv, tt, float(s.interval), o, p, error);
    }
    }
    plan.period = tb.period;
    // the vendor's order: make the signal, set it up, attach, InitSignal (the settings again), make the acquisition
    // and its settings, the cell
    v << create(plan.signalKind, plan.signalTag) << sig << attachSignal(plan.signalTag) << initSignal() << sig;
    v << create(plan.dtaqKind, plan.dtaqTag, plan.dtaqKind == MakeChrono ? ChronoAmp : 0);
    v << (plan.dtaqKind == MakeOcv ? ocvSettings(plan.dtaqTag)
                                   : plan.dtaqKind == MakeCpiv ? cpivSettings(plan.dtaqTag) : chronoSettings(plan.dtaqTag));
    v << pstatInt(Cell, cell);
    plan.start = startDtaq(plan.dtaqTag);
    plan.stop = stopDtaq(plan.dtaqTag);
    plan.teardown = closePstat(plan.signalTag);
    plan.teardown << destroy(plan.signalKind, plan.signalTag);
    plan.teardownDone = plan.teardown;
    plan.teardown += releaseDtaq(plan.dtaqKind, plan.dtaqTag);
    plan.teardownDone += releaseDtaq(plan.dtaqKind, plan.dtaqTag, false);
    plan.stopDone = stopDtaq(plan.dtaqTag, false);
    *p = plan;
    return true;
}

QVector<uint16_t> planCodes() {
    QVector<uint16_t> c = {0x03ad, 0x049c, 0x048b, 0x050c, 0x0448, 0x0499, 0x0802, 0x1202, ThermoSelect, CASpeed, IConvention, Ground,
                           IchRange, IchOffsetEnable, IchFilter, VchRange, VchOffsetEnable, VchFilter, AchRange, IERange,
                           CtrlMode, Cell, Stability, IERangeMode, VchRangeMode, IchRangeMode, IERangeLowerLimit, AnalogOut,
                           DDSRange, 0x044a, 0x0456, 0x045a, 0x045e, 0x0454, 0x0469, 0x0471, 0x04c2, 0x0477, 0x0501, 0x0502,
                           0x0503, 0x0504, 0x0511, 0x0601, 0x0602, 0x0902, 0x1202, 0x0b02, 0x0427, 0x0433, 0x0d02, 0x0d04, 0x1801, 0x1901, 0x1b01, 0x1d01,
                           0x1302, 0x1e01};
    for (Create k : {MakeOcv, MakeChrono, MakeCpiv, MakeEis, MakeConst, MakeRamp, MakeUpdn, MakeDstep, MakeReadz, MakeRupdn,
                     MakeCvDtaq})
        c << uint16_t(k) << uint16_t(k + 2);
    return c;
}

}  // namespace echem::g1010
