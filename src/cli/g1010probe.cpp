// g1010probe: is the Interface 1010E there, and what does it say? Sends nothing to the instrument.
//   g1010probe            list the instrument(s) on USB, open the first, show its pipes, listen 5 s
//   g1010probe --listen S listen S seconds
//   g1010probe --connect  run the connect sequence (the vendor software's, message for message) and show the identity
//   g1010probe --encode JSON   print the messages our encoder makes for one experiment (nothing is sent; no
//                         instrument needed), one per line as hex, e.g.
//                         {"technique":"hold","value":0.1,"duration":10,"interval":0.1,"answers":{"0491":"<hex>"}}
//                         techniques: hold, ocp, cv, lsv, eis (whole plans); const, step, ramp, cycle (one signal);
//                         answers: the instrument's answers by request (0491: converter steps; 0305/00000001: model);
//                         tags: {"signal":3,"dtaq":4}; ids: request ids are numbered from 0 per tag
#include "core/g1010.h"
#include "core/g1010dev.h"
#include "core/g1010enc.h"
#include "core/usblink.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QHash>
#include <QElapsedTimer>
#include <cmath>
#include <cstdio>

using namespace echem;

namespace {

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
    if (t == QLatin1String("const")) {
        ok = constSignal(c, sigTag, float(num("value", 0)), float(num("duration", 10)), float(num("interval", 0.1)), &f, &error);
        out << f;
    } else if (t == QLatin1String("step")) {
        ok = stepSignal(c, sigTag, float(num("v1", 0)), float(num("t1", 1)), float(num("v2", 0)), float(num("t2", 1)),
                        float(num("interval", 0.1)), &f, &error);
        out << f;
    } else if (t == QLatin1String("ramp")) {
        ok = rampSignal(c, sigTag, float(num("vInit", 0)), float(num("vFinal", 0)), float(num("rate", 0.05)),
                        float(num("interval", 0.04)), &f, &error);
        out << f;
    } else if (t == QLatin1String("cycle")) {
        const float v[4] = {float(num("vInit", 0)), float(num("v1", 0)), float(num("v2", 0)), float(num("vFinal", 0))};
        const float r[3] = {float(num("rate0", num("rate", 0.05))), float(num("rate1", num("rate", 0.05))),
                            float(num("rate2", num("rate", 0.05)))};
        const float h[3] = {float(num("hold0", 0)), float(num("hold1", 0)), float(num("hold2", 0))};
        ok = cycleSignal(c, sigTag, v, r, h, float(num("interval", 0.04)), int(num("cycles", 1)), &f, &error);
        out << f;
    } else {
        Step s;
        if (t == QLatin1String("hold")) s.kind = Technique::Hold;
        else if (t == QLatin1String("ocp")) s.kind = Technique::Ocp;
        else if (t == QLatin1String("cv") || t == QLatin1String("lsv")) s.kind = Technique::Sweep;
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
        s.cycles = int(num("cycles", 1));
        s.lsv = t == QLatin1String("lsv");
        s.fStart = num("fStart", 1e5);
        s.fEnd = num("fEnd", 1);
        s.perDecade = num("perDecade", 10);
        s.vacMv = num("vacMv", 10);
        s.vdc = num("vdc", 0);
        PlanOptions po;
        po.firstTag = sigTag;
        Plan p;
        ok = planStep(s, num("ocp", 0), c, po, &p, &error);
        if (ok) {
            out = p.setup;
            if (p.eis) {
                const float ampl = float(s.vacMv / 1000.0);
                for (double fr : p.frequencies)
                    out << eisCreate(p.dtaqTag, fr, ampl) << pstatInt(DDSRange, std::fabs(ampl) <= 0.1266f ? 0 : 1)
                        << attachDtaq(p.dtaqTag) << dtaqFlags(p.dtaqTag) << dtaqArm(p.dtaqTag, 1) << dtaqRun(p.dtaqTag)
                        << dtaqStop(p.dtaqTag) << destroy(MakeEis, p.dtaqTag);
            } else {
                out << attachDtaq(p.dtaqTag) << dtaqFlags(p.dtaqTag) << dtaqArm(p.dtaqTag, 1) << dtaqRun(p.dtaqTag)
                    << dtaqStop(p.dtaqTag);
            }
            out += p.teardown;
        }
    }
    if (!ok) {
        std::fprintf(stderr, "refused: %s\n", qPrintable(error));
        return 2;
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
    if (int i = int(a.indexOf(QStringLiteral("--encode"))); i > 0 && i + 1 < a.size()) return encodeOnly(a[i + 1]);
    double seconds = 5;
    if (int i = int(a.indexOf(QStringLiteral("--listen"))); i > 0 && i + 1 < a.size()) seconds = a[i + 1].toDouble();
    const QStringList found = UsbLink::find(0x0bd8, 0x0030);
    std::printf("Interface 1010E (USB 0bd8:0030): %s\n",
                found.isEmpty() ? "none plugged in" : qPrintable(found.join(QStringLiteral("; "))));
    if (found.isEmpty()) return 1;
    if (a.contains(QStringLiteral("--connect"))) {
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
