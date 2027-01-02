// g1010probe: is the Interface 1010E there, and what does it say? Sends nothing to the instrument.
//   g1010probe            list the instrument(s) on USB, open the first, show its pipes, listen 5 s
//   g1010probe --listen S listen S seconds
//   g1010probe --connect  run the connect sequence (the vendor software's, message for message) and show the identity
//   g1010probe --encode JSON   print the messages our encoder makes for one experiment (nothing is sent; no
//                         instrument needed), one per line as hex, e.g.
//                         {"technique":"hold","value":0.1,"duration":10,"interval":0.1,"answers":{"0491":"<hex>"}}
//                         techniques: hold, ocp, cv, lsv, eis (whole plans, as LibreEchem runs them);
//                         const, dstep, ramp, updn (one signal; with "dtaq":"chrono|ocv|cpiv" the whole run as the
//                         vendor's scripts send it); eisd (one frequency);
//                         answers: the instrument's answers by request (0491: converter steps; 0305/00000001: model);
//                         tags: {"signal":3,"dtaq":4}; ids: request ids are numbered from 0 per tag
#include "core/clinumber.h"
#include "core/g1010.h"
#include "core/g1010dev.h"
#include "core/g1010enc.h"
#include "core/usblink.h"

#include <QCoreApplication>
#include <cstring>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QHash>
#include <QSet>
#include <QElapsedTimer>
#include <cmath>
#include <cstdio>

using namespace echem;

namespace {

// --eisz: hex 0x0d01 frames of one acquisition on stdin (after a line "f <Hz>"); prints |Z| and the phase as runEis
// computes them (the first cycle skipped, whole cycles summed)
// stdin: "ieRes r0..r15" once, then "f vacMv zmod idc gain vdc" per acquisition; prints eisChoose's settings
int eisChooseLines() {
    using namespace echem::g1010;
    AcCalibration ac;
    char line[1024];
    while (std::fgets(line, sizeof line, stdin)) {
        const QStringList w = QString::fromLatin1(line).simplified().split(QLatin1Char(' '));
        if (w.size() == 17 && w[0] == QLatin1String("ieRes")) {
            for (int r = 0; r < 16; ++r) ac.ieRes[r] = w[r + 1].toFloat();
            ac.ieResRead = true;
            continue;
        }
        if (w.size() < 6) continue;
        EisState st;
        st.zmod = w[2].toDouble(), st.idc = w[3].toDouble(), st.gain = w[4].toDouble(), st.vdc = w[5].toDouble();
        const EisChoice c = eisChoose(st, w[0].toDouble(), double(w[1].toFloat() * 0.001f), defaultEisRangeLimits(), ac);
        auto hx = [](float x) { uint32_t u; std::memcpy(&u, &x, 4); return u; };
        std::printf("%d %08x %d %08x %d %d %d %08x %d\n", c.ieRange, hx(c.ichOffset), c.ichRange, hx(c.vchOffset), c.vchRange,
                    c.vchFilter, c.ichFilter, hx(c.amplitude), c.cycMax);
    }
    return 0;
}

int eisZ() {
    using namespace g1010;
    char line[512];
    double f = 0;
    std::vector<double> vs, is, vc, ic;
    EisTiming e;
    int filled = 0, cycles = 0;
    while (std::fgets(line, sizeof line, stdin)) {
        if (line[0] == 'f') {   // "f <Hz> [stride]": the stride as the instrument was set, if known
            char *end = nullptr;
            f = std::strtod(line + 1, &end);
            e = eisTiming(f);
            const long st = std::strtol(end, nullptr, 10);
            if (st > 0) e.stride = int32_t(st);
            vs.assign(e.perCycle, 0);
            is.assign(e.perCycle, 0);
            vc.assign(e.perCycle, 0);
            ic.assign(e.perCycle, 0);
            continue;
        }
        EisSample x;
        if (!e.perCycle || !parseEisSample(QByteArray::fromHex(QByteArray(line).trimmed()), &x) || x.index != filled) continue;
        vc[x.index] = x.v;
        ic[x.index] = x.i;
        if (++filled == e.perCycle) {
            if (cycles++ >= 1)
                for (int j = 0; j < e.perCycle; ++j) vs[j] += vc[j], is[j] += ic[j];
            filled = 0;
        }
    }
    const auto z = eisImpedance(vs, is, e);
    std::printf("%.6g %.6g %d %.9g\n", std::abs(z), std::arg(z) * 180 / 3.14159265358979323846, cycles, e.frequency);
    return 0;
}

int encodeOnly(const QString &json) {
    using namespace g1010;
    const QJsonObject o = QJsonDocument::fromJson(json.toUtf8()).object();
    if (o.isEmpty()) {
        std::fprintf(stderr, "not a JSON object\n");
        return 1;
    }
    const QJsonObject ans = o.value(QStringLiteral("answers")).toObject();
    Calibration c;
    calibrationFromAnswer(QByteArray::fromHex(ans.value(QStringLiteral("0491")).toString().toLatin1()), &c);
    const QByteArray id = QByteArray::fromHex(ans.value(QStringLiteral("0305/00000001")).toString().toLatin1());
    c.model = id.size() >= 0x12 ? getShort(id, 0x10) : uint16_t(o.value(QStringLiteral("model")).toInt(0x40));
    if (o.contains(QStringLiteral("coarse"))) {   // steps given directly (tests without a recording)
        c.coarse = float(o.value(QStringLiteral("coarse")).toDouble());
        for (int k = 0; k < 3; ++k) c.fine[k] = float(o.value(QStringLiteral("fine%1").arg(k)).toDouble());
    }
    if (o.contains(QStringLiteral("duty"))) c.duty = float(o.value(QStringLiteral("duty")).toDouble());
    const QJsonObject tags = o.value(QStringLiteral("tags")).toObject();
    const uint8_t sigTag = uint8_t(tags.value(QStringLiteral("signal")).toInt(3));
    const uint8_t dtaqTag = uint8_t(tags.value(QStringLiteral("dtaq")).toInt(sigTag + 1));
    auto num = [&](const char *k, double d) { return o.value(QLatin1String(k)).toDouble(d); };
    const QString t = o.value(QStringLiteral("technique")).toString();
    QVector<QByteArray> out;
    QString error;
    QByteArray f;
    bool ok = true;
    // one signal; with "dtaq" (chrono, ocv, cpiv) the whole run as the vendor's scripts send it, from making the
    // signal to the close ("cell": the cell during the run, 1 by default)
    auto withDtaq = [&](Create kind) {
        const QString d = o.value(QStringLiteral("dtaq")).toString();
        if (d.isEmpty()) {
            out << f;
            return;
        }
        const Create dk = d == QLatin1String("ocv") ? MakeOcv : d == QLatin1String("cpiv") ? MakeCpiv : MakeChrono;
        out << create(kind, sigTag) << f << attachSignal(sigTag) << initSignal() << f
            << create(dk, dtaqTag, dk == MakeChrono ? ChronoAmp : 0)
            << (dk == MakeOcv ? ocvSettings(dtaqTag) : dk == MakeCpiv ? cpivSettings(dtaqTag) : chronoSettings(dtaqTag))
            << pstatInt(Cell, o.value(QStringLiteral("cell")).toInt(1));
        const bool running = !o.value(QStringLiteral("done")).toBool(false);   // done: the instrument ended it
        out += startDtaq(dtaqTag);
        out += stopDtaq(dtaqTag, running);
        out += closePstat(sigTag);
        out << destroy(kind, sigTag);
        out += releaseDtaq(dk, dtaqTag, running);
    };
    if (t == QLatin1String("const")) {
        ok = constSignal(c, sigTag, float(num("value", 0)), float(num("duration", 10)), float(num("interval", 0.1)), &f, &error);
        if (ok) withDtaq(MakeConst);
    } else if (t == QLatin1String("dstep")) {
        const float v[3] = {float(num("v0", 0)), float(num("v1", 0)), float(num("v2", 0))};
        const float tt[3] = {float(num("t0", 1)), float(num("t1", 1)), float(num("t2", 1))};
        ok = dstepSignal(c, sigTag, v, tt, float(num("interval", 0.1)), &f, &error);
        if (ok) withDtaq(MakeDstep);
    } else if (t == QLatin1String("ca")) {   // Framework's chronoamperometry, the whole run (12-18 recording)
        const float v[3] = {float(num("v0", 0)), float(num("v1", 0)), float(num("v2", 0))};
        const float tt[3] = {float(num("t0", 1)), float(num("t1", 1)), float(num("t2", 1))};
        PlanOptions po;
        po.firstTag = sigTag;
        po.lineHz = num("lineHz", 50);
        po.caCurrentLimit = float(num("caLimitA", 1.0));   // the recording: Framework's Limit I × area
        po.ieRange = o.value(QStringLiteral("ieRange")).toInt(-1);
        po.ctrlModeNow = o.value(QStringLiteral("ctrlModeNow")).toInt(1);
        Plan p;
        ok = caPlan(c, v, tt, float(num("interval", 0.1)), po, &p, &error);
        if (ok) {
            const bool done = o.value(QStringLiteral("done")).toBool(true);
            out = p.setup + p.start + (done ? p.stopDone : p.stop) + (done ? p.teardownDone : p.teardown);
        }
    } else if (t == QLatin1String("cpseq") || t == QLatin1String("cvseq")) {   // Framework's CP / CV, whole runs (12-18)
        PlanOptions po;
        po.firstTag = sigTag;
        po.lineHz = num("lineHz", 50);
        po.ctrlModeNow = o.value(QStringLiteral("ctrlModeNow")).toInt(1);
        po.ieRange = o.value(QStringLiteral("ieRange")).toInt(-1);
        po.cpVoltLimit = float(num("vLimit", 10));
        float res[16];
        const QJsonArray ra = o.value(QStringLiteral("ieRes")).toArray();
        for (int r = 0; r < 16; ++r) res[r] = r < ra.size() ? float(ra[r].toDouble()) : 1.0f;
        if (ra.size() == 16) po.ieRes = res;
        Plan p;
        if (t == QLatin1String("cpseq")) {
            const float a[3] = {float(num("i0", 0)), float(num("i1", 0)), float(num("i2", 0))};
            const float tt[3] = {float(num("t0", 1)), float(num("t1", 1)), float(num("t2", 1))};
            ok = cpPlan(c, a, tt, float(num("interval", 0.1)), po, &p, &error);
        } else {
            const float v[4] = {float(num("vInit", 0)), float(num("v1", 0.2)), float(num("v2", -0.2)), float(num("vFinal", 0))};
            ok = cvPlan(c, v, float(num("rate", 0.05)), float(num("interval", 0.04)), o.value(QStringLiteral("cycles")).toInt(1),
                        po, &p, &error);
        }
        if (ok) {
            const bool done = o.value(QStringLiteral("done")).toBool(true);
            out = p.setup + p.start + (done ? p.stopDone : p.stop) + (done ? p.teardownDone : p.teardown);
        }
    } else if (t == QLatin1String("eis")) {   // Framework's EIS opening up to the first acquisition (12-18 recording)
        const uint8_t a = sigTag, b = uint8_t(num("ocvTag", sigTag + 1)), a2 = uint8_t(num("acqTag", sigTag + 2));
        EisPhases ph;
        ok = eisOpenCircuitPhase(c, a, b, float(num("ocSeconds", 10)), float(num("stab", 1e-4)), num("lineHz", 50), &ph, &error);
        if (ok) {
            const float vdc = float(num("vdcAbs", 0));
            out = ph.setup + ph.check + ph.checkDone + ph.eocEnd + eisMainBlock(vdc, num("zGuess", 100)) + eisMeasureI(a, b) +
                  eisMeasureIDone(a);
            EisState st;
            st.zmod = num("zGuess", 100);
            st.idc = num("idc", 0);
            st.vdc = vdc;
            const double f = num("fStart", 1e5);
            AcCalibration ac;   // the instrument's resistors (IERANGERES), as read at connect
            const QJsonArray res = o.value(QStringLiteral("ieRes")).toArray();
            for (int r = 0; r < 16 && r < res.size(); ++r) ac.ieRes[r] = float(res[r].toDouble());
            ac.ieResRead = res.size() == 16;
            const EisChoice ch = eisChoose(st, f, double(float(num("vacMv", 10)) * 0.001f), defaultEisRangeLimits(), ac);
            out += eisAcquire(ch, f, a, 0);   // Framework's first frequency, measured twice
            out << dtaqStop(a);   // the host's stop once the first acquisition is done (its moment depends on the samples)
            out += eisAcquire(ch, f, a2, a);
        }
    } else if (t == QLatin1String("ramp")) {
        ok = rampSignal(c, sigTag, float(num("vInit", 0)), float(num("vFinal", 0)), float(num("rate", 0.05)),
                        float(num("interval", 0.04)), &f, &error);
        if (ok) withDtaq(MakeRamp);
    } else if (t == QLatin1String("updn")) {
        ok = updnSignal(c, sigTag, float(num("vInit", 0)), float(num("vApex", 0.2)), float(num("vFinal", 0)),
                        float(num("rate", 0.05)), float(num("rateDown", num("rate", 0.05))), float(num("interval", 0.04)), &f,
                        &error);
        if (ok) withDtaq(MakeUpdn);
    } else if (t == QLatin1String("eisd")) {   // one frequency at a DC potential (vs reference), as a vendor script
        const float a = float(num("vacV", 0.01));
        out += setVoltage(float(num("vdc", 0)));
        out << pstatInt(Cell, CellOn);
        out += eisStart(sigTag, num("frequency", 1000), a);
        out += stopDtaq(sigTag);
        out += closePstat(0);
        out += releaseDtaq(MakeEis, sigTag);
    } else {
        Step s;
        if (t == QLatin1String("hold")) s.kind = Technique::Hold;
        else if (t == QLatin1String("ocp")) s.kind = Technique::Ocp;
        else if (t == QLatin1String("cv") || t == QLatin1String("lsv")) s.kind = Technique::Sweep;
        else if (t == QLatin1String("current")) s.kind = Technique::Current;
        else if (t == QLatin1String("eis")) s.kind = Technique::Eis;
        else {
            std::fprintf(stderr, "unknown technique %s\n", qPrintable(t));
            return 1;
        }
        s.vsOcp = o.value(QStringLiteral("vsOcp")).toBool(false);
        s.value = num("value", 0);
        s.duration = num("duration", 10);
        s.interval = num("interval", 0.1);
        s.vInit = num("vInit", 0);
        s.v1 = num("v1", 0.2);
        s.v2 = num("v2", -0.2);
        s.vFinal = num("vFinal", 0);
        s.rate = num("rate", 0.05);
        s.vStep = num("vStep", 0.002);
        s.cycles = o.value(QStringLiteral("cycles")).toInt(1);
        s.lsv = t == QLatin1String("lsv");
        s.fStart = num("fStart", 1e5);
        s.fEnd = num("fEnd", 1);
        s.perDecade = num("perDecade", 10);
        s.vacMv = num("vacMv", 10);
        s.vdc = num("vdc", 0);
        PlanOptions po;
        po.firstTag = sigTag;
        po.lineHz = num("lineHz", 50);
        po.caCurrentLimit = float(num("caLimitA", 1.0));   // the recording: Framework's Limit I × area
        Plan p;
        ok = planStep(s, num("ocp", 0), c, po, &p, &error);
        if (ok) {
            out = p.setup + p.preStart + p.preAfter;
            if (p.eis) {
                for (int k = 0; k < p.frequencies.size(); ++k) {
                    if (k) out += eisNext(p.dtaqTag);
                    out += eisStart(p.dtaqTag, p.frequencies[k], p.amplitude);
                }
            } else {
                out += p.start;
            }
            const bool done = o.value(QStringLiteral("done")).toBool(false);
            out += done ? p.stopDone : p.stop;
            out += done ? p.teardownDone : p.teardown;
        }
    }
    if (!ok) {
        std::fprintf(stderr, "refused: %s\n", qPrintable(error));
        return 2;
    }
    const auto allowed = planCodes();
    for (const auto &frame : out) {
        if (frame.isEmpty() || !allowed.contains(getShort(frame, 4))) {
            std::fprintf(stderr, "refused: unsupported command or settings (%04x)\n", frame.isEmpty() ? 0 : getShort(frame, 4));
            return 2;
        }
    }
    QHash<uint8_t, uint32_t> ids;   // numbered as the link does
    for (QByteArray m : out) {
        if (isRequest(m)) {
            const uint8_t tag = uint8_t(m[2]);
            setRequestId(m, ids.value(tag, 0));
            ids[tag] = ids.value(tag, 0) + 1;
            if (tag == TagSystem && m.size() >= 13 && getShort(m, 4) >= 0x0311 && getShort(m, 4) < 0x0400) ids[uint8_t(m[12])] = 0;
        }
        std::printf("%s\n", m.toHex().constData());
    }
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments();
    // every option checked in one pass, before any mode runs or a device is looked for: an option name is "--"
    // followed by a letter; an unknown one, one given twice, or one without its value (or an empty one) stops here
    const QStringList valued{QStringLiteral("--encode"), QStringLiteral("--listen")};
    const QStringList flags{QStringLiteral("--eisz"), QStringLiteral("--eischoose"), QStringLiteral("--codes"),
                            QStringLiteral("--connect-frames"), QStringLiteral("--connect")};
    auto isOpt = [](const QString &w) { return w.size() > 2 && w.startsWith(QLatin1String("--")) && w[2].isLetter(); };
    QHash<QString, QString> val;
    QSet<QString> given;
    QString bad;
    for (int i = 1; i < a.size() && bad.isEmpty(); ++i) {
        const QString &w = a[i];
        if (!isOpt(w)) bad = QStringLiteral("%1: not an option of g1010probe").arg(w);
        else if (!valued.contains(w) && !flags.contains(w)) bad = QStringLiteral("%1: not an option of g1010probe").arg(w);
        else if (given.contains(w)) bad = QStringLiteral("%1: given twice").arg(w);
        else if (flags.contains(w)) given << w;
        else if (i + 1 >= a.size() || isOpt(a[i + 1])) bad = QStringLiteral("%1: the value is missing").arg(w);
        else if (a[i + 1].trimmed().isEmpty()) bad = QStringLiteral("%1: the value is empty").arg(w);
        else given << w, val[w] = a[++i];
    }
    double seconds = 5;
    if (bad.isEmpty() && val.contains(QStringLiteral("--listen"))) clinum::positive(QStringLiteral("--listen"), val[QStringLiteral("--listen")], &seconds, &bad);
    if (!bad.isEmpty()) {
        std::fprintf(stderr, "%s\n", qPrintable(bad));
        return 2;
    }
    if (val.contains(QStringLiteral("--encode"))) return encodeOnly(val[QStringLiteral("--encode")]);
    if (given.contains(QStringLiteral("--eisz"))) return eisZ();
    if (given.contains(QStringLiteral("--eischoose"))) return eisChooseLines();
    if (given.contains(QStringLiteral("--codes"))) {   // every message code a plan can send
        for (uint16_t c : echem::g1010::planCodes()) std::printf("%04x\n", c);
        return 0;
    }
    if (given.contains(QStringLiteral("--connect-frames"))) {   // the connect frames with their ids as the link numbers them
        QMap<int, uint32_t> next;
        for (QByteArray f : g1010::connectFrames()) {
            if (g1010::isRequest(f)) g1010::setRequestId(f, next[uint8_t(f[2])]++);
            std::printf("%s\n", f.toHex().constData());
        }
        return 0;
    }
    const QStringList found = UsbLink::find(0x0bd8, 0x0030);
    std::printf("Interface 1010E (USB 0bd8:0030): %s\n",
                found.isEmpty() ? "none plugged in" : qPrintable(found.join(QStringLiteral("; "))));
    if (found.isEmpty()) return 1;
    if (given.contains(QStringLiteral("--connect"))) {
        G1010Instrument inst;
        QString error;
        if (!inst.connectUsb(&error)) {
            std::printf("%s\n", qPrintable(error));
            return 2;
        }
        const G1010Identity &id = inst.identity();
        std::printf("%s: model %02x, serial %s, firmware %s\n", qPrintable(id.name), id.model, qPrintable(id.serial),
                    qPrintable(id.versions));
        return 0;
    }
    UsbLink link;
    QString error;
    if (!link.open(0x0bd8, 0x0030, &error)) {
        std::printf("%s\n", qPrintable(error));
        return 2;
    }
    std::printf("opened %s: version %04x, in pipe %02x, out pipe %02x\nlistening %.0f s (nothing is sent)\n", qPrintable(link.where()),
                link.release(), link.inEndpoint(), link.outEndpoint(), seconds);
    g1010::Reader r;
    QElapsedTimer t;
    t.start();
    int n = 0;
    while (t.elapsed() < seconds * 1000) {
        const QByteArray b = link.read(4096, 200, &error);
        if (!error.isEmpty()) {
            std::printf("%s\n", qPrintable(error));
            return 3;
        }
        r.feed(b);
        g1010::Message m;
        while (r.next(&m)) {
            ++n;
            std::printf("%8.3f  tag %02x  code %04x  %s\n", t.elapsed() / 1e3, m.tag, m.code, m.bytes.toHex(' ').constData());
        }
    }
    std::printf("%d messages, %d stray bytes\n", n, r.skipped() + r.pending());
    return 0;
}
