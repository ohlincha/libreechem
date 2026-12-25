// File layout as worked out by the NewareNDA project (BSD-3-Clause, © SES AI, Daniel Cogswell).
// Our own C++ reader; record layouts, status codes, current-range multipliers and the cycle counting follow it so that
// results match its reference outputs.
#include "neware.h"
#include "cycleplan.h"

#include "inflate.h"

#include "btsfiles.h"

#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QTimeZone>
#include <QXmlStreamReader>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

namespace echem {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// ---- little-endian field access ----
template <typename T>
T le(const char *p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return qFromLittleEndian(v);
}
float lef(const char *p) {
    quint32 u = le<quint32>(p);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

// One record in NewareNDA's units (mA, mAh, mWh, s); converted to SI at the end.
struct Rec {
    quint32 index = 0;
    quint32 stepRaw = 0;     // the value whose changes count steps
    int stepIndex = 0;       // step number in the schedule
    int status = 0;
    int stepCount = 0;
    bool hasTime = true;     // false: no runInfo record (ndax 11/14/17), filled by interpolation
    double time = 0;         // s (step time or test time, see Layout::timeIsStep)
    double dt = kNaN;        // recording interval (ndax runInfo)
    double v = 0, iMa = 0, qc = 0, qd = 0, ec = 0, ed = 0;
    qint64 tsMs = std::numeric_limits<qint64>::min();   // ms since epoch (UTC), min = unknown
    bool tsLocal = false;    // timestamp is a local wall-clock time (nda 29, ndc 2/5)
    double temp = kNaN;
};

struct Aux {
    quint32 index;
    int ch;
    double t;
};

bool fail(QString *error, const QString &msg) {
    if (error) *error = msg;
    return false;
}

// ---- status codes ----
enum Status {
    CC_Chg = 1, CC_DChg = 2, CV_Chg = 3, Rest = 4, CycleSt = 5, CCCV_Chg = 7, CP_DChg = 8, CP_Chg = 9, CR_DChg = 10,
    PauseSt = 13, PulseSt = 16, SIM = 17, CV_DChg = 19, CCCV_DChg = 20, Control = 21, OCV = 22, CPCV_DChg = 26,
    CPCV_Chg = 27
};

bool knownStatus(int s) {
    switch (s) {
    case 1: case 2: case 3: case 4: case 5: case 7: case 8: case 9: case 10: case 13: case 16: case 17: case 19:
    case 20: case 21: case 22: case 26: case 27: return true;
    default: return false;
    }
}

CycStep stepOf(int s) {
    switch (s) {
    case CC_Chg: return CycStep::CcCharge;
    case CC_DChg: return CycStep::CcDischarge;
    case CV_Chg: return CycStep::CvCharge;
    case Rest: return CycStep::Rest;
    case CCCV_Chg: return CycStep::CccvCharge;
    case CP_DChg: return CycStep::CpDischarge;
    case CP_Chg: return CycStep::CpCharge;
    case CR_DChg: return CycStep::CrDischarge;
    case PauseSt: return CycStep::Pause;
    case PulseSt: return CycStep::Pulse;
    case CV_DChg: return CycStep::CvDischarge;
    case CCCV_DChg: return CycStep::CccvDischarge;
    case OCV: return CycStep::Ocv;
    case CPCV_DChg: return CycStep::CpDischarge;
    case CPCV_Chg: return CycStep::CpCharge;
    default: return CycStep::Other;   // Cycle, SIM, Control, unknown
    }
}

// Current-range setting -> multiplier from raw integers to mA (nda 29, ndc 2/5)
std::optional<double> rangeMultiplier(qint32 r) {
    switch (r) {
    case -100000000: return 10;
    case -200000: case -100000: case -60000: case -50000: case -40000: case -30000: case -20000: case -12000:
    case -10000: case -6000: case -5000: case -3000: case -2000: case -1000: return 1e-2;
    case -500: case -100: return 1e-3;
    case -50: case -25: case -20: case -10: return 1e-4;
    case -5: case -2: case -1: return 1e-5;
    case 0: return 0;
    case 1: case 2: case 5: return 1e-4;
    case 10: case 20: case 25: case 50: return 1e-3;
    case 100: case 200: case 250: case 500: return 1e-2;
    case 1000: case 6000: case 10000: case 12000: case 20000: case 30000: case 40000: case 50000: case 60000:
    case 100000: case 200000: return 1e-1;
    default: return std::nullopt;
    }
}

qint64 localMs(int y, int mo, int d, int h, int mi, int s) {
    const QDateTime dt(QDate(y, mo, d), QTime(h, mi, s));
    return dt.isValid() ? dt.toMSecsSinceEpoch() : std::numeric_limits<qint64>::min();
}

// count value changes: 1 for the first record, +1 at every change (NewareNDA's _count_changes)
void countChanges(QVector<Rec> &r) {
    int c = 0;
    for (int k = 0; k < r.size(); ++k) {
        if (k == 0 || r[k].stepRaw != r[k - 1].stepRaw) ++c;
        r[k].stepCount = c;
    }
}

// NewareNDA's default ('chg') cycle counting: a new cycle at the first record of a CC/CCCV/CP charge that follows a
// discharge (or a SIM step)
QVector<int> cycleNumbers(const QVector<Rec> &r) {
    QVector<int> out(r.size());
    auto isInc = [](int s) { return s == CCCV_Chg || s == CC_Chg || s == CP_Chg; };
    auto isOff = [](int s) {
        return s == CC_DChg || s == CP_DChg || s == CR_DChg || s == CV_DChg || s == CCCV_DChg || s == CPCV_DChg;
    };
    auto hasUnderscore = [&](int s) { return isInc(s) || isOff(s) || s == CV_Chg || s == CPCV_Chg; };
    int cyc = 1;
    bool flag = false;
    for (int n = 0; n < r.size(); ++n) {
        const int s = r[n].status;
        const bool inc = n == 0 || (isInc(s) && !isInc(r[n - 1].status));
        if (!hasUnderscore(s)) {
            if (s == SIM) flag = true;
        } else if (inc && flag) {
            ++cyc;
            flag = false;
        } else if (isOff(s)) {
            flag = true;
        }
        out[n] = cyc;
    }
    return out;
}

// =====================================================================================================================
// .nda

struct NdaResult {
    QVector<Rec> recs;
    QVector<Aux> aux;
    bool timeIsStep = true;
};

// nda 29 / ndc 2/5 style record (the 'ndc' variant is shifted: offsets given by the caller)
bool parseNda29Record(const char *b, Rec *r, QString *error) {
    const quint32 index = le<quint32>(b + 2);
    const int status = uchar(b[12]);
    if (index == 0 || status == 0) return false;
    r->index = index;
    r->stepIndex = le<quint16>(b + 10);
    r->status = status;
    r->stepRaw = le<quint32>(b + 10);
    r->time = double(le<quint64>(b + 14)) / 1000;
    r->v = double(le<qint32>(b + 22)) / 10000;
    const qint32 range = le<qint32>(b + 78);
    const auto m = rangeMultiplier(range);
    if (!m) {
        fail(error, QStringLiteral("current range %1 is not known").arg(range));
        return false;
    }
    r->iMa = le<qint32>(b + 26) * *m;
    r->qc = le<qint64>(b + 38) * *m / 3600;
    r->qd = le<qint64>(b + 46) * *m / 3600;
    r->ec = le<qint64>(b + 54) * *m / 3600;
    r->ed = le<qint64>(b + 62) * *m / 3600;
    r->tsMs = localMs(le<quint16>(b + 70), uchar(b[72]), uchar(b[73]), uchar(b[74]), uchar(b[75]), uchar(b[76]));
    r->tsLocal = true;
    return true;
}

Aux parseAux(const char *b) {   // aux record 0x65 (nda 29, nda 130 shifted by 4)
    return Aux{le<quint32>(b + 2), uchar(b[1]), le<qint16>(b + 34) / 10.0};
}

bool readNda29(const QByteArray &d, NdaResult *res, QString *error) {
    const qint64 n = d.size();
    const int len = 86;
    const QByteArray ident("\x00\x00\x00\x00\x55\x00", 6);
    qint64 header = d.indexOf(ident);
    if (header < 0) return fail(error, QStringLiteral("the file holds no records"));
    while (header + 4 + len < n && (uchar(d[header + 4 + len]) != 0x55 || uchar(d[header + 4 + 12]) == 0)) {
        header = d.indexOf(ident, header + 4);
        if (header < 0) return fail(error, QStringLiteral("the file holds no valid records"));
    }
    QString why;
    for (qint64 o = header + 4; o + len <= n; o += len) {
        const char *b = d.constData() + o;
        const bool tailZero = le<quint32>(b + 82) == 0;
        if (uchar(b[0]) == 0x55 && uchar(b[1]) == 0 && tailZero) {
            Rec r;
            if (parseNda29Record(b, &r, &why)) res->recs << r;
            else if (!why.isEmpty()) return fail(error, why);
        } else if (uchar(b[0]) == 0x65 && tailZero) {
            res->aux << parseAux(b);
        }
    }
    res->timeIsStep = true;
    return true;
}

bool readNda130(const QByteArray &d, NdaResult *res, QString *error, QStringList *notes) {
    const qint64 n = d.size();
    if (n < 1030) return fail(error, QStringLiteral("the file holds no records"));
    int len = 88;
    const QByteArray ident = d.mid(1024, 6);
    const bool bts91 = uchar(d[1024]) == 0x55;
    if (bts91) {
        const qint64 next = d.indexOf(d.mid(1024, 2), 1026);
        if (next < 0) return fail(error, QStringLiteral("cannot find the record length (BTS 9.1 layout)"));
        len = int(next - 1024);
        if (len < 52) return fail(error, QStringLiteral("BTS 9.1 record length %1 not supported").arg(len));
    }
    bool bts90 = false;
    for (qint64 o = 1024; o + len <= n; o += len) {
        const char *b = d.constData() + o;
        if (uchar(b[0]) == 0x55) {   // BTS 9.1
            Rec r;
            r.stepIndex = uchar(b[2]);
            r.status = uchar(b[3]);
            r.stepRaw = quint32(r.stepIndex);
            r.index = le<quint32>(b + 8);
            r.time = le<quint32>(b + 12) + 1e-9 * le<quint32>(b + 16);
            r.iMa = lef(b + 20);
            r.v = lef(b + 24);
            const double cap = lef(b + 28), en = lef(b + 32);
            r.qc = (cap < 0 ? 0 : cap) / 3600;
            r.qd = (cap > 0 ? 0 : std::fabs(cap)) / 3600;
            r.ec = (en < 0 ? 0 : en) / 3600;
            r.ed = (en > 0 ? 0 : std::fabs(en)) / 3600;
            const double secs = le<quint32>(b + 44) + 1e-9 * le<quint32>(b + 48);
            r.tsMs = qint64(std::llround(secs * 1000));
            res->recs << r;
            if (len == 56) res->aux << Aux{r.index, 1, double(lef(b + 52))};
        } else if (std::memcmp(b, ident.constData(), 6) == 0) {   // BTS 9.0
            const char *s = b + 4;
            Rec r;
            r.stepIndex = uchar(s[5]);
            r.status = uchar(s[6]);
            r.stepRaw = quint32(r.stepIndex);
            r.index = le<quint32>(s + 12);
            r.time = double(le<quint64>(s + 24)) / 1e6;
            r.v = lef(s + 32);
            r.iMa = lef(s + 36);
            r.qc = double(lef(s + 48)) / 3600;
            r.ec = double(lef(s + 52)) / 3600;
            r.qd = double(lef(s + 56)) / 3600;
            r.ed = double(lef(s + 60)) / 3600;
            r.tsMs = qint64(le<quint64>(s + 64) / 1000);
            res->recs << r;
            bts90 = true;
        } else if (le<quint32>(b) == 0 && uchar(b[4]) == 0x65) {
            res->aux << parseAux(b + 4);
        } else if (uchar(b[0]) == 0x81) {
            break;
        }
    }
    res->timeIsStep = !bts91;
    // BTS 9.0 stores discharge capacity and energy with a negative sign: made positive below
    (void)notes;
    (void)bts90;
    return true;
}

QString cString(const QByteArray &d, qint64 at, int maxLen) {
    QByteArray s = d.mid(at, maxLen);
    const int z = s.indexOf('\0');
    if (z >= 0) s.truncate(z);
    return QString::fromUtf8(s).trimmed();
}

QString asciiField(const QByteArray &d, qint64 from, qint64 to) {
    QByteArray s = d.mid(from, to - from);
    QByteArray o;
    for (char c : s)
        if (c != 0 && uchar(c) < 0x80) o.append(c);
    return QString::fromLatin1(o).trimmed();
}

bool readNda(const QByteArray &d, CyclerData *out, NdaResult *res, QString *error) {
    if (!d.startsWith("NEWARE")) return fail(error, QStringLiteral("not a Neware .nda file"));
    if (d.size() < 15) return fail(error, QStringLiteral("the file is cut short"));
    const int version = uchar(d[14]);

    QString server, client;
    const qint64 vloc = d.indexOf("BTSServer");
    if (vloc >= 0) {
        server = cString(d, vloc, 50);
        client = cString(d, vloc + 100, 50);
    } else {
        const qint64 x = d.left(1024).indexOf("BTS_XWJ");
        if (x >= 0) server = cString(d, x, 1024 - int(x));
    }

    if (version == 29) {
        if (!readNda29(d, res, error)) return false;
        if (d.size() > 156) {
            const quint32 mass = le<quint32>(d.constData() + 152);   // µg
            out->activeMassG = mass / 1e6;
        }
        out->remarks = asciiField(d, 2317, 2417);
    } else if (version == 130) {
        if (!readNda130(d, res, error, &out->assumptions)) return false;
        const int sub = uchar(d[1024]);
        if (sub == 0x55 || sub == 18) {
            const QByteArray want = sub == 0x55 ? QByteArray("9.1.") : QByteArray("9.0.");
            const qint64 at = d.indexOf(want);
            const QString bts = at >= 0 ? cString(d, at, 64) : QString::fromLatin1(want.left(3));
            if (server.isEmpty() && client.isEmpty()) server = QStringLiteral("BTS ") + bts;
        }
        static const QByteArray foot("\x06\x00\xf0\x1d\x81\x00\x03\x00\x61\x90\x71\x90\x02\x7f\xff\x00", 16);
        const qint64 ft = d.lastIndexOf(foot);
        if (ft >= 1024 && ft + 16 + 499 <= d.size()) {
            const char *buf = d.constData() + ft + 16;
            double massMg;
            quint64 u = le<quint64>(buf + 491);
            std::memcpy(&massMg, &u, 8);
            if (std::isfinite(massMg) && massMg > 0) out->activeMassG = massMg / 1000;
            out->remarks = asciiField(d, ft + 16 + 363, ft + 16 + 491);
        }
    } else {
        return fail(error, QStringLiteral(".nda version %1 is not supported (versions 29 and 130 are)").arg(version));
    }
    const QString ver = !client.isEmpty() ? client : server;
    out->instrument = ver.isEmpty() ? QStringLiteral("Neware BTS") : QStringLiteral("Neware ") + ver;

    // NewareNDA: drop duplicate indices (first kept), sort by index, count steps
    QVector<Rec> &r = res->recs;
    {
        QSet<quint32> seen;
        QVector<Rec> u;
        u.reserve(r.size());
        for (const Rec &x : r)
            if (!seen.contains(x.index)) {
                seen.insert(x.index);
                u << x;
            }
        r.swap(u);
    }
    if (!std::is_sorted(r.begin(), r.end(), [](const Rec &a, const Rec &b) { return a.index < b.index; }))
        std::stable_sort(r.begin(), r.end(), [](const Rec &a, const Rec &b) { return a.index < b.index; });
    countChanges(r);

    // temperature: the lowest-numbered auxiliary channel
    if (!res->aux.isEmpty()) {
        int ch = res->aux.first().ch;
        for (const Aux &a : res->aux) ch = std::min(ch, a.ch);
        QHash<quint32, double> t;
        for (const Aux &a : res->aux)
            if (a.ch == ch && !t.contains(a.index)) t.insert(a.index, a.t);
        for (Rec &x : r) x.temp = t.value(x.index, kNaN);
    }
    return true;
}

// =====================================================================================================================
// .ndax

struct Ndc {
    int filetype = 0;
    int version = 0;
};

// iterate the fixed-size records of the 4096-byte pages of ndc 11/14/16/17 files
template <typename F>
void pages(const QByteArray &d, int head, int tail, int len, F fn) {
    for (qint64 p = 4096; p + 4096 <= d.size(); p += 4096) {
        const char *page = d.constData() + p;
        for (int o = head; o + len <= 4096 - tail; o += len) fn(page + o);
    }
}

// data.ndc of ndc 11/14/16/17: voltage and current only, the index is the position
bool readNdcVI(const QByteArray &d, int version, QVector<Rec> *out) {
    quint32 idx = 0;
    pages(d, 132, 4, 8, [&](const char *b) {
        ++idx;
        const float fv = lef(b), fi = lef(b + 4);
        Rec r;
        r.index = idx;
        if (version == 14 || version == 17) {
            r.v = fv;
            r.iMa = 1000 * double(fi);
        } else {
            r.v = 1e-4 * double(fv);
            r.iMa = fi;
        }
        if (r.v != 0) *out << r;
    });
    return true;
}

// ndc 2/5 complete record (data.ndc holds everything)
bool parseNdcFull(const char *b, Rec *r, QString *error) {
    r->index = le<quint32>(b + 8);
    r->stepIndex = uchar(b[16]);
    r->status = uchar(b[17]);
    r->stepRaw = quint32(r->stepIndex);
    r->time = double(le<quint64>(b + 23)) / 1000;
    r->v = double(le<qint32>(b + 31)) / 10000;
    const qint32 range = le<qint32>(b + 82);
    const auto m = rangeMultiplier(range);
    if (!m) return fail(error, QStringLiteral("current range %1 is not known").arg(range));
    r->iMa = le<qint32>(b + 35) * *m;
    r->qc = le<qint64>(b + 43) * *m / 3600;
    r->qd = le<qint64>(b + 51) * *m / 3600;
    r->ec = le<qint64>(b + 59) * *m / 3600;
    r->ed = le<qint64>(b + 67) * *m / 3600;
    r->tsMs = localMs(le<quint16>(b + 75), uchar(b[77]), uchar(b[78]), uchar(b[79]), uchar(b[80]), uchar(b[81]));
    r->tsLocal = true;
    return true;
}

bool readNdcFull(const QByteArray &d, int version, QVector<Rec> *out, QString *error, bool lenient = false) {
    QString why;
    if (version == 2) {
        if (d.size() < 525) return fail(error, QStringLiteral("data.ndc is cut short"));
        const QByteArray ident = d.mid(517, 8);
        qint64 h = d.indexOf(ident);
        while (h >= 0 && h + 94 <= d.size()) {
            const char *b = d.constData() + h;
            if (uchar(b[0]) == 0x55) {
                Rec r;
                if (!parseNdcFull(b, &r, error)) {
                    if (!lenient) return false;
                    break;
                }
                *out << r;
            }
            h = d.indexOf(ident, h + 94);
        }
    } else {   // 5
        for (qint64 p = 4096; p + 4096 <= d.size(); p += 4096) {
            const char *page = d.constData() + p;
            for (int o = 125; o + 87 <= 4096 - 56; o += 87) {
                const char *b = page + o;
                if (uchar(b[7]) == 0x55 && le<quint32>(b + 8) != 0) {
                    Rec r;
                    if (!parseNdcFull(b, &r, error)) {
                        if (!lenient) return false;
                        p = d.size();
                        break;
                    }
                    *out << r;
                }
            }
        }
    }
    countChanges(*out);
    return true;
}

struct RunInfo {
    double time, dt, qc, qd, ec, ed;
    qint64 tsMs;
    quint32 step;
    quint32 index;
    int stepCount;
};

bool readRunInfo(const QByteArray &d, int version, QVector<RunInfo> *out) {
    int tail = 0, len = 0;
    switch (version) {
    case 11: tail = 16; len = 47; break;
    case 14: tail = 4; len = 55; break;
    case 16: case 17: tail = 64; len = 100; break;
    default: return false;
    }
    pages(d, 132, tail, len, [&](const char *b) {
        const quint32 index = quint32(le<qint32>(b + 41));
        if (index == 0) return;
        RunInfo r;
        r.time = double(le<qint32>(b)) / 1000;
        const double c1 = lef(b + 5), c2 = lef(b + 9), e1 = lef(b + 13), e2 = lef(b + 17);
        if (version == 14 || version == 17) {
            r.qc = c1 * 1000; r.qd = c2 * 1000; r.ec = e1 * 1000; r.ed = e2 * 1000;
        } else {
            r.qc = c1 / 3600; r.qd = c2 / 3600; r.ec = e1 / 3600; r.ed = e2 / 3600;
        }
        r.dt = double(le<qint32>(b + 29)) / 1000;
        r.tsMs = qint64(le<qint32>(b + 33)) * 1000 + le<qint16>(b + 45);
        r.step = quint32(le<qint32>(b + 37));
        r.index = index;
        *out << r;
    });
    int c = 0;
    for (int k = 0; k < out->size(); ++k) {
        if (k == 0 || (*out)[k].step != (*out)[k - 1].step) ++c;
        (*out)[k].stepCount = c;
    }
    return true;
}

struct StepRow {
    int cycle, stepIndex, status;
};

bool readStepFile(const QByteArray &d, int version, QVector<StepRow> *out) {
    if (version == 11 || version == 14) {
        pages(d, 132, 5, 37, [&](const char *b) {
            const qint32 si = le<qint32>(b + 4);
            if (si != 0) *out << StepRow{le<qint32>(b) + 1, si, int(qint8(b[24]))};
        });
    } else if (version == 16 || version == 17) {
        pages(d, 132, 64, 100, [&](const char *b) {
            if (le<qint32>(b + 33) != 0) *out << StepRow{le<qint32>(b) + 1, le<qint32>(b + 4), int(qint8(b[24]))};
        });
    } else {
        return false;
    }
    return true;
}

// auxiliary ndc: index -> temperature (°C); false if the file has no temperature column
bool readAuxTemp(const QByteArray &d, const Ndc &h, const QString &chlType, QHash<quint32, double> *out) {
    auto put = [&](quint32 idx, double t) {
        if (!out->contains(idx)) out->insert(idx, t);
    };
    const int v = h.version;
    if (v == 14 || v == 17) {
        if (chlType != QLatin1String("103")) return false;   // 335 / 345: not a temperature channel
        quint32 idx = 0;
        pages(d, 132, 4, 4, [&](const char *b) { put(++idx, lef(b)); });
        return true;
    }
    if (v == 16) {
        quint32 idx = 0;
        pages(d, 132, 2, 7, [&](const char *b) { put(++idx, le<qint16>(b + 5) / 10.0); });
        return true;
    }
    if (v == 11) {
        if (d.size() < 4096 + 133) return false;
        const int kind = uchar(d[4096 + 132]);
        if (kind == 0x65) {
            quint32 idx = 0;
            pages(d, 132, 2, 7, [&](const char *b) {
                if (uchar(b[0]) == 0x65) put(++idx, le<qint16>(b + 5) / 10.0);
            });
            return true;
        }
        if (kind == 0x74) {
            pages(d, 132, 4, 88, [&](const char *b) {
                if (uchar(b[0]) == 0x74) put(le<quint32>(b + 1), le<qint16>(b + 35) / 10.0);
            });
            return true;
        }
        return false;
    }
    if (v == 2 || v == 5) {
        auto rec = [&](const char *b) {
            const int k = uchar(b[0]);
            if (k == 0x65 || k == 0x74) put(le<quint32>(b + 8), le<qint16>(b + 41) / 10.0);
        };
        if (v == 2) {
            if (d.size() < 525) return false;
            const QByteArray ident = d.mid(517, 8);
            for (qint64 hh = d.indexOf(ident); hh >= 0 && hh + 94 <= d.size(); hh = d.indexOf(ident, hh + 94))
                rec(d.constData() + hh);
        } else {
            for (qint64 p = 4096; p + 4096 <= d.size(); p += 4096)
                for (int o = 125; o + 87 <= 4096 - 56; o += 87) {
                    const char *b = d.constData() + p + o;
                    if (uchar(b[7]) == 0x65 || uchar(b[7]) == 0x74) rec(b + 7);
                }
        }
        return true;
    }
    return false;
}

// ---- XML (GB2312 declared; mostly ASCII) ----
QString decodeXml(const QByteArray &raw) {
    QStringDecoder gb("GB18030");
    QString s;
    if (gb.isValid()) {
        s = gb.decode(raw);
        if (gb.hasError()) s.clear();
    }
    if (s.isEmpty()) s = QString::fromUtf8(raw);
    if (s.contains(QChar::ReplacementCharacter)) s = QString::fromLatin1(raw);
    // the declaration names GB2312; the text is decoded already
    if (s.startsWith(QLatin1String("<?xml"))) {
        const int e = s.indexOf(QLatin1String("?>"));
        if (e > 0) s.remove(0, e + 2);
    }
    return s;
}

struct XmlInfo {
    QHash<QString, QXmlStreamAttributes> first;   // first element of each name
    QVector<QXmlStreamAttributes> aux;            // TestInfo children named Aux...
    QString headRemark;                           // Step.xml Head_Info/Remark
};

void scanXml(const QByteArray &raw, XmlInfo *info) {
    QXmlStreamReader x(decodeXml(raw));
    QStringList path;
    while (!x.atEnd()) {
        x.readNext();
        if (x.isStartElement()) {
            const QString name = x.name().toString();
            if (!info->first.contains(name)) info->first.insert(name, x.attributes());
            if (!path.isEmpty() && path.last() == QLatin1String("TestInfo") && name.contains(QLatin1String("Aux")))
                info->aux << x.attributes();
            if (!path.isEmpty() && path.last() == QLatin1String("Head_Info") && name == QLatin1String("Remark"))
                info->headRemark = x.attributes().value(QLatin1String("Value")).toString();
            path << name;
        } else if (x.isEndElement()) {
            if (!path.isEmpty()) path.removeLast();
        }
    }
}

StepVoltageLimits readStepVoltageLimits(const QByteArray &raw) {
    QXmlStreamReader x(decodeXml(raw));
    StepVoltageLimits limits;
    QStringList path;
    int step = 0, depth = 0;
    CycStep kind = CycStep::Other;
    VoltageRange protection;
    double cutoff = kNaN;
    while (!x.atEnd()) {
        x.readNext();
        if (x.isStartElement()) {
            const auto name = x.name();
            const auto attrs = x.attributes();
            if (!path.isEmpty() && path.last() == QLatin1String("Step_Info")) {
                step = attrs.value(QLatin1String("Step_ID")).toInt();
                kind = stepOf(attrs.value(QLatin1String("Step_Type")).toInt());
                depth = path.size() + 1;
                protection = {};
                cutoff = kNaN;
            } else if (step > 0) {
                bool ok = false;
                const double volts = attrs.value(QLatin1String("Value")).toDouble(&ok) / 1e4;
                if (ok && std::isfinite(volts)) {
                    if (path.size() == depth + 2 && path[depth] == QLatin1String("Limit") &&
                        path.last() == QLatin1String("Main")) {
                        if (name == QLatin1String("Stop_Volt") ||
                            (name == QLatin1String("Volt") && !std::isfinite(cutoff))) cutoff = volts;
                    }
                    if (path.size() == depth + 3 && path[depth] == QLatin1String("Protect") &&
                        path[depth + 1] == QLatin1String("Main") && path.last() == QLatin1String("Volt")) {
                        if (name == QLatin1String("Lower")) protection.lower = volts;
                        if (name == QLatin1String("Upper")) protection.upper = volts;
                    }
                }
            }
            path << name.toString();
        } else if (x.isEndElement() && !path.isEmpty()) {
            if (step > 0 && path.size() == depth) {
                if (std::isfinite(cutoff)) {
                    if (isCharge(kind)) protection.upper = cutoff;
                    if (isDischarge(kind)) protection.lower = cutoff;
                }
                if (protection.lower < protection.upper) limits.insert(step, protection);
                step = 0;
            }
            path.removeLast();
        }
    }
    return x.hasError() ? StepVoltageLimits{} : limits;
}

// The schedule: step types, loops (Start_Step, Cycle_Count: how many times the loop's steps run in all; checked on
// finished blocks of recorded files) and time limits in ms. Anything that is not a plain list of steps from 1 with
// loops back (a jump on a condition, another first step) gives no schedule rather than a wrong one.
CyclePlan readStepPlan(const QByteArray &raw) {
    QXmlStreamReader x(decodeXml(raw));
    CyclePlan plan;
    QStringList path;
    qsizetype depth = 0;   // of the step's element (0: outside)
    while (!x.atEnd()) {
        x.readNext();
        if (x.isStartElement()) {
            const QString name = x.name().toString();
            const auto attrs = x.attributes();
            bool ok = false;
            const double value = attrs.value(QLatin1String("Value")).toDouble(&ok);
            if (!path.isEmpty() && path.last() == QLatin1String("Step_Info")) {
                if (attrs.value(QLatin1String("Step_ID")).toInt() != plan.size() + 1) return {};
                bool known = false;
                const int type = attrs.value(QLatin1String("Step_Type")).toInt(&known);
                // a type not known, or one that runs other steps (simulation, control): no schedule
                if (!known || (type != CycleSt && type != 6 && stepOf(type) == CycStep::Other)) return {};
                PlanStep s;
                s.kind = stepOf(type);
                s.loop = type == CycleSt;
                s.end = type == 6;
                plan << s;
                depth = path.size() + 1;
            } else if (depth > 0) {
                PlanStep &s = plan.last();
                const bool limit = path.size() == depth + 2 && path[depth] == QLatin1String("Limit");
                const bool main = limit && path.last() == QLatin1String("Main");
                const auto jumps = [](QStringView n) {
                    return n.contains(QLatin1String("Step")) || n.contains(QLatin1String("Goto"), Qt::CaseInsensitive) ||
                           n.contains(QLatin1String("Jump"), Qt::CaseInsensitive);
                };
                if (std::any_of(attrs.cbegin(), attrs.cend(), [&](const auto &a) { return jumps(a.name()); })) return {};
                if (limit && s.loop && (name == QLatin1String("Start_Step") || name == QLatin1String("Cycle_Count"))) {
                    bool whole = false;
                    const int n = attrs.value(QLatin1String("Value")).toInt(&whole);
                    if (!whole) return {};
                    (name == QLatin1String("Start_Step") ? s.startStep : s.count) = n;
                }
                else if (jumps(name)) return {};
                else if (main && name == QLatin1String("Curr") && ok && std::isfinite(value)) s.current = std::abs(value);
                else if (main && name == QLatin1String("Time") && ok && value > 0 && value < 1e13) s.seconds = value / 1000;
            } else if (name == QLatin1String("Start_Step") && depth == 0 && (!ok || value != 1)) {
                return {};
            }
            path << name;
        } else if (x.isEndElement() && !path.isEmpty()) {
            if (path.size() == depth) depth = 0;
            path.removeLast();
        }
    }
    return x.hasError() || !usablePlan(plan) ? CyclePlan{} : plan;
}

bool ndcHeader(const QByteArray &d, Ndc *h) {
    if (d.size() < 3) return false;
    h->filetype = uchar(d[0]);
    h->version = uchar(d[2]);
    return true;
}

bool ndcNeedsParts(int version) { return version == 11 || version == 14 || version == 16 || version == 17; }

// the records of a data.ndc (file type 1), with its runInfo and step parts for versions 11 to 17. lenient: a record
// that does not parse ends the data (a file still being written) instead of failing it
bool readNdcRecords(const QByteArray &data, const QByteArray *runInfo, const QByteArray *step, QVector<Rec> *recsOut,
                    QStringList *assumptions, QString *error, bool lenient) {
    Ndc dh;
    if (!ndcHeader(data, &dh)) return fail(error, QStringLiteral("data.ndc is empty"));
    QVector<Rec> &recs = *recsOut;
    if (dh.version == 2 || dh.version == 5) {
        if (!readNdcFull(data, dh.version, &recs, error, lenient)) return false;
    } else if (dh.version == 11 || dh.version == 14 || dh.version == 16 || dh.version == 17) {
        readNdcVI(data, dh.version, &recs);
        if (!runInfo || !step)
            return fail(error, QStringLiteral("ndc version %1 needs its runInfo and step parts").arg(dh.version));
        const QByteArray &rb = *runInfo, &sb = *step;
        Ndc rh, sh;
        ndcHeader(rb, &rh);
        ndcHeader(sb, &sh);
        QVector<RunInfo> run;
        QVector<StepRow> steps;
        if (rh.filetype != 18 || !readRunInfo(rb, rh.version, &run))
            return fail(error, QStringLiteral("ndc version %1 file type %2 (runInfo) is not supported")
                                   .arg(rh.version).arg(rh.filetype));
        if (sh.filetype != 7 || !readStepFile(sb, sh.version, &steps))
            return fail(error, QStringLiteral("ndc version %1 file type %2 (step) is not supported")
                                   .arg(sh.version).arg(sh.filetype));
        // runInfo by index; versions 11, 14 and 17 keep the first of duplicate indices, 16 keeps all
        const bool dedupe = rh.version != 16;
        QHash<quint32, QVector<int>> byIndex;
        for (int k = 0; k < run.size(); ++k) {
            QVector<int> &v = byIndex[run[k].index];
            if (!dedupe || v.isEmpty()) v << k;
        }
        QVector<Rec> merged;
        merged.reserve(recs.size());
        int lastStep = 0;   // forward fill of the step counter
        for (const Rec &r0 : std::as_const(recs)) {
            const auto it = byIndex.constFind(r0.index);
            if (it == byIndex.constEnd()) {
                Rec r = r0;
                r.hasTime = false;
                r.stepCount = lastStep;
                merged << r;
            } else {
                for (int k : *it) {
                    const RunInfo &ri = run[k];
                    Rec r = r0;
                    r.time = ri.time;
                    r.dt = ri.dt;
                    r.qc = ri.qc; r.qd = ri.qd; r.ec = ri.ec; r.ed = ri.ed;
                    r.tsMs = ri.tsMs;
                    r.stepCount = ri.stepCount;
                    lastStep = ri.stepCount;
                    merged << r;
                }
            }
        }
        recs.swap(merged);
        // leading records before the first runInfo record take the first step
        int firstStep = 0;
        for (const Rec &r : std::as_const(recs))
            if (r.stepCount > 0) { firstStep = r.stepCount; break; }
        bool missingStep = false;
        for (Rec &r : recs) {
            if (r.stepCount == 0) r.stepCount = firstStep;
            if (r.stepCount >= 1 && r.stepCount <= steps.size()) {
                const StepRow &s = steps[r.stepCount - 1];
                r.stepIndex = s.stepIndex;
                r.status = s.status;
            } else {
                missingStep = true;
            }
            r.stepRaw = quint32(r.stepCount);
        }
        if (missingStep) assumptions->append( QStringLiteral("Some records have no step information."));

        // records without runInfo (sparse recording): interpolate time, capacity and energy as NewareNDA does
        bool anyMissing = false;
        for (const Rec &r : std::as_const(recs))
            if (!r.hasTime) { anyMissing = true; break; }
        if (anyMissing) {
            // records between the stored step points: time, capacity and energy filled in from the interval and current
            double lastT = kNaN, lastQc = kNaN, lastQd = kNaN, lastEc = kNaN, lastEd = kNaN, dt = kNaN;
            qint64 lastTs = std::numeric_limits<qint64>::min();
            double tInc = 0, qInc = 0, eInc = 0;
            for (Rec &r : recs) {
                if (!std::isnan(r.dt)) dt = r.dt;
                if (r.hasTime) {
                    lastT = r.time; lastQc = r.qc; lastQd = r.qd; lastEc = r.ec; lastEd = r.ed; lastTs = r.tsMs;
                    tInc = qInc = eInc = 0;
                    r.qc = std::fabs(r.qc); r.qd = std::fabs(r.qd); r.ec = std::fabs(r.ec); r.ed = std::fabs(r.ed);
                } else {
                    const double cap = dt * r.iMa / 3600;
                    tInc += dt;
                    qInc += cap;
                    eInc += cap * r.v;
                    r.time = lastT + tInc;
                    if (lastTs != std::numeric_limits<qint64>::min()) r.tsMs = lastTs + qint64(std::llround(tInc * 1000));
                    r.qc = std::fabs(lastQc) + std::fabs(std::max(qInc, 0.0));
                    r.qd = std::fabs(lastQd) + std::fabs(std::min(qInc, 0.0));
                    r.ec = std::fabs(lastEc) + std::fabs(std::max(eInc, 0.0));
                    r.ed = std::fabs(lastEd) + std::fabs(std::min(eInc, 0.0));
                    if (std::isnan(r.time)) {   // before any stored point
                        r.time = 0; r.qc = r.qd = r.ec = r.ed = 0;
                    }
                }
            }
        }
    } else {
        return fail(error, QStringLiteral("ndc version %1 is not supported (versions 2, 5, 11, 14, 16 and 17 are)")
                               .arg(dh.version));
    }
    return true;
}

bool readNdax(const QByteArray &bytes, CyclerData *out, QVector<Rec> *recsOut, QString *error) {
    ZipReader zip;
    QString why;
    if (!zip.setData(bytes, &why))
        return fail(error, QStringLiteral("cannot read the .ndax archive: %1").arg(why));
    auto get = [&](const QString &name, QByteArray *b) -> bool {
        if (!zip.read(name, b, &why)) return fail(error, why);
        return true;
    };

    // metadata
    XmlInfo info;
    for (const QString &n : {QStringLiteral("VersionInfo.xml"), QStringLiteral("TestInfo.xml"),
                            QStringLiteral("Step.xml"), QStringLiteral("NdaxConfig.xml")}) {
        QByteArray b;
        if (zip.contains(n) && zip.read(n, &b, &why)) {
            scanXml(b, &info);
            if (n == QLatin1String("Step.xml")) {
                out->voltageLimits = readStepVoltageLimits(b);
                out->plan = readStepPlan(b);
            }
        }
    }
    const QXmlStreamAttributes ti = info.first.value(QStringLiteral("TestInfo"));
    const QXmlStreamAttributes zv = info.first.value(QStringLiteral("ZwjVersion"));
    auto attr = [](const QXmlStreamAttributes &a, const char *k) { return a.value(QLatin1String(k)).toString(); };
    const QString client = attr(zv, "CurrClientVer"), server = attr(zv, "SvrVer");
    out->instrument = QStringLiteral("Neware ") + (!client.isEmpty() ? client : !server.isEmpty() ? server
                                                                                                   : QStringLiteral("BTS"));
    out->barcode = attr(ti, "Barcode");
    out->remarks = attr(ti, "Remark");
    if (out->remarks.isEmpty()) out->remarks = info.headRemark;
    const QString dev = attr(ti, "DevID"), unit = attr(ti, "UnitID"), chl = attr(ti, "ChlID");
    out->testId = attr(ti, "TestID").toLongLong();
    if (!dev.isEmpty() && !chl.isEmpty())
        out->channel = unit.isEmpty() || unit == QLatin1String("0")
                           ? QStringLiteral("Unit %1 · channel %2").arg(dev, chl)
                           : QStringLiteral("Unit %1 · channel %2-%3").arg(dev, unit, chl);
    // NdaxConfig.xml: <config BatteryMass="6E-06" .../> inside the outer <config> (taken as kg)
    {
        QByteArray b;
        if (zip.contains(QStringLiteral("NdaxConfig.xml")) && zip.read(QStringLiteral("NdaxConfig.xml"), &b, &why)) {
            QXmlStreamReader x(decodeXml(b));
            while (!x.atEnd()) {
                x.readNext();
                if (x.isStartElement() && x.attributes().hasAttribute(QLatin1String("BatteryMass"))) {
                    bool ok = false;
                    const double kg = x.attributes().value(QLatin1String("BatteryMass")).toDouble(&ok);
                    if (ok && kg > 0 && std::isfinite(kg * 1e6)) {
                        out->activeMassG = kg * 1000;
                        out->assumptions << QStringLiteral("Active mass %1 mg, as entered for the test.").arg(kg * 1e6, 0, 'g', 4);
                    }
                    break;
                }
            }
        }
    }
    // BTS 8.x has no NdaxConfig.xml: the active mass is Step.xml <Head_Info><SCQ Value="1500"/> in µg (1500 = 1.5 mg;
    // equal to the "Active material" of BTS's own export in every lab file checked, 2026-12-17)
    if (out->activeMassG <= 0 && info.first.contains(QStringLiteral("SCQ"))) {
        bool ok = false;
        const double ug = attr(info.first.value(QStringLiteral("SCQ")), "Value").toDouble(&ok);
        if (ok && ug > 0 && std::isfinite(ug)) {
            out->activeMassG = ug / 1e6;
            out->assumptions << QStringLiteral("Active mass %1 mg, as entered for the test.").arg(ug / 1e3, 0, 'g', 4);
        }
    }
    const QDateTime startXml = QDateTime::fromString(attr(ti, "StartTime"), QStringLiteral("yyyy-MM-dd HH:mm:ss"));

    // data
    if (!zip.contains(QStringLiteral("data.ndc")))
        return fail(error, QStringLiteral("this .ndax layout is not supported (no data.ndc)"));
    QByteArray data;
    if (!get(QStringLiteral("data.ndc"), &data)) return false;
    Ndc dh;
    if (!ndcHeader(data, &dh)) return fail(error, QStringLiteral("data.ndc is empty"));
    if (dh.filetype != 1)
        return fail(error, QStringLiteral("data.ndc file type %1 is not supported").arg(dh.filetype));

    const bool needsParts = ndcNeedsParts(dh.version);
    QByteArray rb, sb;
    if (needsParts) {
        if (!zip.contains(QStringLiteral("data_runInfo.ndc")) || !zip.contains(QStringLiteral("data_step.ndc")))
            return fail(error, QStringLiteral("ndc version %1 needs data_runInfo.ndc and data_step.ndc").arg(dh.version));
        if (!get(QStringLiteral("data_runInfo.ndc"), &rb) || !get(QStringLiteral("data_step.ndc"), &sb)) return false;
    }
    if (!readNdcRecords(data, needsParts ? &rb : nullptr, needsParts ? &sb : nullptr, recsOut, &out->assumptions,
                        error, false))
        return false;
    QVector<Rec> &recs = *recsOut;

    // auxiliary channels: data_AUX_a_b_c.ndc or data_N.ndc, sorted by their numbers, matched in order to TestInfo
    struct AuxFile {
        QString name;
        int k[3];
    };
    QVector<AuxFile> auxFiles;
    static const QRegularExpression reAux(QStringLiteral("data_AUX_(\\d+)_(\\d+)_(\\d+)\\.ndc"));
    static const QRegularExpression reNum(QStringLiteral(".*_(\\d+)\\.ndc"));
    for (const QString &n : zip.names()) {
        QRegularExpressionMatch m = reAux.match(n);
        if (m.hasMatch()) {
            auxFiles << AuxFile{n, {m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt()}};
        } else if ((m = reNum.match(n)).hasMatch()) {
            auxFiles << AuxFile{n, {m.captured(1).toInt(), 0, 0}};
        }
    }
    std::stable_sort(auxFiles.begin(), auxFiles.end(), [](const AuxFile &a, const AuxFile &b) {
        return std::lexicographical_compare(a.k, a.k + 3, b.k, b.k + 3);
    });
    const bool auxMatched = info.aux.size() == auxFiles.size();
    for (int k = 0; k < auxFiles.size(); ++k) {
        QByteArray b;
        if (!zip.read(auxFiles[k].name, &b, &why)) continue;
        Ndc h;
        if (!ndcHeader(b, &h) || h.filetype != 5) continue;
        const QString chlType = auxMatched ? info.aux[k].value(QLatin1String("ChlType")).toString() : QString();
        QHash<quint32, double> t;
        if (readAuxTemp(b, h, chlType, &t)) {
            for (Rec &r : recs) r.temp = t.value(r.index, kNaN);
            break;
        }
    }

    // TestInfo's StartTime is the wall-clock time the vendor software shows; the record time stamps are seconds
    // since 1970 but some files hold local time in them and some UTC, so StartTime is preferred
    if (startXml.isValid()) out->started = startXml;
    return true;
}

// =====================================================================================================================

void fill(QVector<Rec> &r, bool timeIsStep, CyclerData *out) {
    const QVector<int> cyc = cycleNumbers(r);
    const int n = r.size();
    out->cycle = cyc;
    out->seq.resize(n);
    out->step.resize(n);
    out->stepCount.resize(n);
    out->kind.resize(n);
    out->t.resize(n);
    out->stepT.resize(n);
    out->v.resize(n);
    out->i.resize(n);
    out->qCharge.resize(n);
    out->qDischarge.resize(n);
    out->eCharge.resize(n);
    out->eDischarge.resize(n);
    bool anyTemp = false;
    for (const Rec &x : r)
        if (!std::isnan(x.temp)) { anyTemp = true; break; }
    if (anyTemp) out->temp.resize(n);
    constexpr qint64 noTime = std::numeric_limits<qint64>::min();
    if (std::any_of(r.begin(), r.end(), [](const Rec &x) { return x.tsMs != noTime; })) out->atMs.resize(n);
    QSet<int> unknown;
    double stepStart = 0, offset = 0;
    for (int k = 0; k < n; ++k) {
        const Rec &x = r[k];
        const bool newStep = k > 0 && x.stepCount != r[k - 1].stepCount;
        out->seq[k] = x.index;
        out->step[k] = x.stepIndex;
        out->stepCount[k] = x.stepCount;
        out->kind[k] = stepOf(x.status);
        if (!knownStatus(x.status)) unknown.insert(x.status);
        if (timeIsStep) {
            if (newStep) offset = out->t[k - 1];
            out->stepT[k] = x.time;
            out->t[k] = offset + x.time;
        } else {
            if (newStep) stepStart = out->t[k - 1];
            out->t[k] = x.time;
            out->stepT[k] = x.time - stepStart;
        }
        out->v[k] = x.v;
        out->i[k] = x.iMa / 1000;
        out->qCharge[k] = std::fabs(x.qc) / 1000;
        out->qDischarge[k] = std::fabs(x.qd) / 1000;
        out->eCharge[k] = std::fabs(x.ec) / 1000;
        out->eDischarge[k] = std::fabs(x.ed) / 1000;
        if (anyTemp) out->temp[k] = x.temp;
        // (tsLocal or not: tsMs is ms since 1970 either way; see started below)
        if (!out->atMs.isEmpty()) out->atMs[k] = x.tsMs != noTime ? x.tsMs : 0;
    }
    out->checkTemperatures();
    // timeIsStep: the file stores time within each step; the test time adds the steps up
    for (int s : std::as_const(unknown))
        out->assumptions << QStringLiteral("Unknown step status code %1 (shown as Other).").arg(s);
    if (n > 0 && !out->started.isValid() && r.first().tsMs != std::numeric_limits<qint64>::min()) {
        out->started = r.first().tsLocal ? QDateTime::fromMSecsSinceEpoch(r.first().tsMs)
                                         : QDateTime::fromMSecsSinceEpoch(r.first().tsMs, QTimeZone::utc()).toLocalTime();
    }
}

}  // namespace

CycStep newareStep(int code) { return stepOf(code); }
bool newareKnownStep(int code) { return knownStatus(code); }
int newareCode(CycStep kind) {
    switch (kind) {
    case CycStep::CcCharge: return CC_Chg;
    case CycStep::CcDischarge: return CC_DChg;
    case CycStep::CvCharge: return CV_Chg;
    case CycStep::Rest: return Rest;
    case CycStep::CccvCharge: return CCCV_Chg;
    case CycStep::CpDischarge: return CP_DChg;
    case CycStep::CpCharge: return CP_Chg;
    case CycStep::CrDischarge: return CR_DChg;
    case CycStep::Pause: return PauseSt;
    case CycStep::Pulse: return PulseSt;
    case CycStep::CvDischarge: return CV_DChg;
    case CycStep::CccvDischarge: return CCCV_DChg;
    case CycStep::Ocv: return OCV;
    default: return 0;
    }
}
double newareRangeMa(qint32 range) {
    const auto m = rangeMultiplier(range);
    return m ? *m : kNaN;
}

bool ndcFileInfo(const QByteArray &d, int *fileType, int *version) {
    Ndc h;
    if (d.size() < 4 || !ndcHeader(d, &h)) return false;
    if (fileType) *fileType = h.filetype;
    if (version) *version = h.version;
    return true;
}

bool newareNdcNeedsParts(int version) { return ndcNeedsParts(version); }

bool readNdcData(const QByteArray &data, const QByteArray *runInfo, const QByteArray *step, CyclerData *out,
                 QString *error, NdcIdentity *id) {
    *out = CyclerData();
    Ndc h;
    if (!ndcHeader(data, &h)) return fail(error, QStringLiteral("the file is empty"));
    if (h.filetype != 1) return fail(error, QStringLiteral("ndc file type %1 holds no records").arg(h.filetype));
    if (h.version != 2 && h.version != 5 && !ndcNeedsParts(h.version))
        return fail(error, QStringLiteral("ndc version %1 is not supported (versions 2, 5, 11, 14, 16 and 17 are)")
                               .arg(h.version));
    QVector<Rec> recs;
    if (!readNdcRecords(data, runInfo, step, &recs, &out->assumptions, error, true)) return false;
    if (recs.isEmpty()) return fail(error, QStringLiteral("the file holds no records yet"));
    if (id) {
        *id = NdcIdentity();
        if (h.version == 2 && data.size() >= 525 && uchar(data[517]) == 0x55) {
            id->unit = uchar(data[518]);
            id->channel = le<quint16>(data.constData() + 519);
            id->testId = le<quint32>(data.constData() + 521);
        }
    }
    fill(recs, true, out);
    return true;
}

bool readNdaxData(const QString &path, const QByteArray &bytes, CyclerData *out, QString *error) {
    *out = CyclerData();
    out->path = path;
    QVector<Rec> recs;
    if (!readNdax(bytes, out, &recs, error)) return false;
    if (recs.isEmpty()) return fail(error, QStringLiteral("the file holds no records"));
    fill(recs, true, out);
    return true;
}

bool readNeware(const QString &path, CyclerData *out, QString *error) {
    *out = CyclerData();
    out->path = path;
    QByteArray bytes;
    // the same snapshot reader as Listen's history: never a QFile on BTS's files
    if (!readFileShared(path, &bytes, error, -1, insideBtsFolder(path))) return false;
    if (bytes.startsWith("PK\x03\x04")) return readNdaxData(path, bytes, out, error);
    if (!bytes.startsWith("NEWARE"))
        return fail(error, QStringLiteral("not a Neware file (unknown header)"));
    NdaResult res;
    if (!readNda(bytes, out, &res, error)) return false;
    auto &recs = res.recs;
    const bool timeIsStep = res.timeIsStep;
    if (recs.isEmpty()) return fail(error, QStringLiteral("the file holds no records"));
    fill(recs, timeIsStep, out);
    return true;
}

}  // namespace echem
