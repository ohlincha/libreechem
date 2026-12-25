#include "core/acquire.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTextStream>
#include <chrono>
#include <cmath>
#include <thread>

namespace echem {

QString techniqueName(Technique t) {
    switch (t) {
    case Technique::Ocp: return QStringLiteral("Open circuit");
    case Technique::Eis: return QStringLiteral("Impedance spectrum");
    case Technique::Hold: return QStringLiteral("Constant potential");
    case Technique::Current: return QStringLiteral("Constant current");
    case Technique::Sweep: return QStringLiteral("Sweep");
    }
    return {};
}

QVector<double> sweepRates(const Step &s) {
    QVector<double> r;
    for (double x : s.rates)
        if (x > 0) r << x;
    if (r.isEmpty() || s.lsv) r = {s.rate};
    return r;
}

bool runSweepRates(Instrument &inst, const Step &s, double ocp, const std::function<void(const Point &)> &onPoint,
                   const std::atomic_bool &stop, RateRun *out, QString *error,
                   const std::function<void(bool, int)> &onRateEnd) {
    double tOff = 0, skipFrom = INFINITY;
    int cOff = 0;
    for (double r : sweepRates(s)) {
        if (stop) break;
        if (r >= skipFrom) {
            out->skipped << r;
            continue;
        }
        Step one = s;
        one.rates.clear();
        one.rate = r;
        QVector<Point> part;
        // the instrument's own halt: set by an overload, and by the user's Stop at once (also between points)
        std::atomic_bool halt{false}, running{true};
        std::thread watch([&] {
            while (running) {
                if (stop) halt = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
        int run = 0;
        bool over = false;
        QString err;
        const bool ok = inst.run(
            one, ocp,
            [&](const Point &p0) {
                if (over) return;
                Point p = p0;
                p.t += tOff;
                p.cycle += cOff;
                part << p;
                onPoint(p);
                run = p.overload ? run + 1 : 0;
                if (run >= 3) over = true, halt = true;   // not a flag while the range switches: a real overload
            },
            halt, &err);
        running = false;
        watch.join();
        if (over) {
            out->overloads << RateRun::Overload{r, part};
            skipFrom = std::min(skipFrom, r);
            if (onRateEnd) onRateEnd(true, int(part.size()));
            continue;
        }
        out->pts += part;   // kept also when stopped or failed part-way
        if (!part.isEmpty()) out->done << r;
        if (onRateEnd) onRateEnd(false, int(part.size()));
        if (!ok && !err.isEmpty()) {
            out->cutShort = true;
            if (error) *error = err;
            return false;
        }
        if (stop) {
            out->cutShort = true;
            break;
        }
        if (!part.isEmpty()) {
            tOff = part.last().t + s.vStep / r;
            cOff = part.last().cycle;
        }
    }
    return true;
}

bool WithTemperature::run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
                          QString *error) {
    return in_.run(
        s, ocp,
        [&](const Point &p0) {
            Point p = p0;
            for (const TempSensor &q : now_()) {
                if (!std::isfinite(q.celsius)) continue;
                int k = 0;
                while (k < seen_.size() && seen_[k].key != q.key) ++k;
                if (k == seen_.size()) seen_ << q;
                seen_[k] = q;   // (a corrected place or name counts for the whole step)
                while (p.temps.size() <= k) p.temps << kNaN;
                p.temps[k] = q.celsius;
                if (std::isfinite(q.humidity)) {
                    while (p.humidity.size() <= k) p.humidity << kNaN;
                    p.humidity[k] = q.humidity;
                }
                if (q.probes.isEmpty()) continue;
                if (p.probes.size() <= k) p.probes.resize(k + 1);
                p.probes[k] = q.probes;
            }
            onPoint(p);
        },
        stop, error);
}

EisData toSpectrum(const QVector<Point> &pts, const Meta &meta) {
    EisData e;
    e.meta = meta;
    for (const Point &p : pts) {
        if (!(p.f > 0)) continue;
        e.s.freq << p.f;
        e.s.z << p.z;
        e.time << p.t;
        e.idc << p.i;
        e.vdc << p.v;
        e.range << p.range;
    }
    return e;
}

Curve toCurve(const Step &s, const QVector<Point> &pts, const Meta &meta) {
    Curve c;
    c.meta = meta;
    for (const Point &p : pts) {
        c.t << p.t;
        c.v << p.v;
        c.i << p.i;
        c.cycle << p.cycle;
        c.range << p.range;
        c.over << (p.overload ? QStringLiteral("....I......") : QStringLiteral("..........."));
    }
    if (s.kind == Technique::Sweep && sweepRates(s).size() == 1) c.scanRate = s.rate;   // several: read from the data
    return c;
}

namespace {
QString num(double v) { return QString::number(v, 'E', 5); }
QString g(double v) { return QString::number(v, 'g', 7); }
}  // namespace

bool writeDta(const QString &path, const Step &s, const QVector<Point> &pts, const QString &title, double ocp,
              const QString &notes, const QString &instrument, QString *error, bool aborted) {
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Cannot write %1: %2").arg(path, f.errorString());
        return false;
    }
    QTextStream o(&f);
    // the file's date and time are when the measurement started (as in the vendor's files), not when it was written
    const QDateTime now = s.started.isValid() || pts.isEmpty()
                              ? (s.started.isValid() ? s.started : QDateTime::currentDateTime())
                              : QDateTime::currentDateTime().addMSecs(-qint64(1000 * (pts.last().t - pts.first().t)));
    const bool pulsed = s.kind == Technique::Sweep && s.pulse != Step::NoPulse;
    const bool coul = s.kind == Technique::Hold && s.coulometry && s.steps <= 0;
    const char *tag = s.kind == Technique::Eis                         ? "EISPOT"
                      : s.kind == Technique::Ocp                       ? "CORPOT"
                      : coul                                           ? "CHRONOC"
                      : s.kind == Technique::Hold && s.steps > 0       ? "PITT"
                      : s.kind == Technique::Hold                      ? "CHRONOA"
                      : s.kind == Technique::Current && s.pulses > 0   ? "GITT"
                      : s.kind == Technique::Current                   ? "CHRONOP"
                      : pulsed                                         ? (s.pulse == Step::Dpv ? "DPV" : "SWV")
                      : s.lsv                                          ? "LSV"
                                                                       : "CV";
    o << "EXPLAIN\r\nTAG\t" << (s.tag.isEmpty() ? QString::fromLatin1(tag) : s.tag) << "\r\n";
    o << "TITLE\tLABEL\t" << title << "\tTest &Identifier\r\n";
    o << "DATE\tLABEL\t" << now.toString(QStringLiteral("yyyy-MM-dd")) << "\tDate\r\n";
    o << "TIME\tLABEL\t" << now.toString(QStringLiteral("H:mm:ss")) << "\tTime\r\n";
    o << "PSTAT\tPSTAT\t" << instrument << "\tPotentiostat\r\n";
    o << "AREA\tQUANT\t" << num(s.areaCm2) << "\t&Area (cm^2)\r\n";
    if (aborted) o << "EXPERIMENTABORTED\tTOGGLE\tT\tExperiment Aborted\r\n";   // the run was stopped: incomplete
    if (std::isfinite(ocp)) o << "EOC\tQUANT\t" << g(ocp) << "\tOpen Circuit (V)\r\n";
    if (std::isfinite(s.tempC)) o << "TEMP\tQUANT\t" << num(s.tempC) << "\tTemperature (°C)\r\n";
    // thermometers: last columns of the tables (Temp as in the vendor's files, Temp2, ...; the one at the cell first), and
    // for each its place, name, mean and range here. TEMP above is what was set, never what was measured.
    QVector<int> tCol;
    for (int rank = 0; rank < 3; ++rank)   // at the cell, in the room, inside a reader's box
        for (int k = 0; k < s.sensors.size(); ++k)
            if ((s.sensors[k].internal ? 2 : s.sensors[k].atCell ? 0 : 1) == rank &&
                std::any_of(pts.begin(), pts.end(), [k](const Point &p) { return std::isfinite(p.temps.value(k, kNaN)); }))
                tCol << k;
    QString tName, tUnit;
    for (int c = 0; c < tCol.size(); ++c) {
        const TempSensor &q = s.sensors[tCol[c]];
        QVector<double> all;
        for (const Point &p : pts) all << p.temps.value(tCol[c], kNaN);
        const TemperatureMean t = temperatureMean(all);
        const QString no = c ? QString::number(c + 1) : QString();
        o << "TEMP" << no << "PLACE\tLABEL\t" << (q.internal ? "reader" : q.atCell ? "cell" : "room") << "\tThermometer Place\r\n";
        o << "TEMP" << no << "SENSOR\tLABEL\t" << QString(q.name).simplified() << "\tThermometer\r\n";
        o << "TEMP" << no << "MEAN\tQUANT\t" << num(t.mean) << "\tMean Temperature (°C)\r\n";
        o << "TEMP" << no << "MIN\tQUANT\t" << num(t.lowest) << "\tLowest Temperature (°C)\r\n";
        o << "TEMP" << no << "MAX\tQUANT\t" << num(t.highest) << "\tHighest Temperature (°C)\r\n";
        tName += QStringLiteral("\tTemp") + no;
        tUnit += QStringLiteral("\tdeg C");
    }
    // a thermocouple reader's probe inputs, as sent: columns Probe1, Probe2 (unit #), beside the probes' temperatures
    // above. They are no temperatures: nothing here reads them as such
    QVector<QPair<int, int>> pCol;   // sensor, input
    for (int k : std::as_const(tCol))
        for (int n = 0; n < 2; ++n)
            if (std::any_of(pts.begin(), pts.end(), [&](const Point &p) { return p.probes.value(k).size() > n; })) {
                pCol << qMakePair(k, n);
                tName += QStringLiteral("\tProbe%1").arg(pCol.size());
                tUnit += QStringLiteral("\t#");
            }
    // relative humidity, of the thermometers that have it: the last columns, with the place and name of each
    QVector<int> hCol;
    for (int k : std::as_const(tCol)) {
        QVector<double> all;
        for (const Point &p : pts)
            if (const double v = p.humidity.value(k, kNaN); std::isfinite(v)) all << v;
        if (all.isEmpty()) continue;
        hCol << k;
        const QString no = hCol.size() > 1 ? QString::number(hCol.size()) : QString();
        const auto [lo, hi] = std::minmax_element(all.cbegin(), all.cend());
        o << "HUMIDITY" << no << "PLACE\tLABEL\t" << (s.sensors[k].atCell ? "cell" : "room") << "\tHumidity Sensor Place\r\n";
        o << "HUMIDITY" << no << "SENSOR\tLABEL\t" << QString(s.sensors[k].name).simplified() << "\tHumidity Sensor\r\n";
        o << "HUMIDITY" << no << "MIN\tQUANT\t" << num(*lo) << "\tLowest Humidity (%RH)\r\n";
        o << "HUMIDITY" << no << "MAX\tQUANT\t" << num(*hi) << "\tHighest Humidity (%RH)\r\n";
        tName += QStringLiteral("\tHumidity") + no;
        tUnit += QStringLiteral("\t%RH");
    }
    tName += QStringLiteral("\r\n"), tUnit += QStringLiteral("\r\n");
    auto tEnd = [&](const Point &p) {
        QString l;
        for (int k : tCol) {
            const double v = p.temps.value(k, kNaN);
            l += QLatin1Char('\t') + QString::number(std::isfinite(v) ? v : kNoTemp, 'f', 2);
        }
        for (const auto &[k, n] : pCol) {
            const QVector<int> v = p.probes.value(k);
            l += QLatin1Char('\t') + QString::number(v.size() > n ? v[n] : kNoProbe);
        }
        for (int k : std::as_const(hCol)) {
            const double v = p.humidity.value(k, kNaN);
            l += QLatin1Char('\t') + QString::number(std::isfinite(v) ? v : kNoHumidity, 'f', 1);
        }
        return l + QStringLiteral("\r\n");
    };
    if (std::isfinite(s.conc)) o << "CONC\tQUANT\t" << num(s.conc) << "\tConcentration (" << s.concUnit << ")\r\n";
    switch (s.kind) {
    case Technique::Eis:
        o << "VDC\tPOTEN\t" << num(s.vdc) << "\t" << (s.vsOcp ? "T" : "F") << "\tDC &Voltage (V)\r\n";
        o << "FREQINIT\tQUANT\t" << num(s.fStart) << "\tInitial Fre&q. (Hz)\r\n";
        o << "FREQFINAL\tQUANT\t" << num(s.fEnd) << "\tFinal Fre&q. (Hz)\r\n";
        o << "PTSPERDEC\tQUANT\t" << num(s.perDecade) << "\tPoints/&decade\r\n";
        o << "VAC\tQUANT\t" << num(s.vacMv) << "\tAC &Voltage (mV rms)\r\n";
        if (s.t0 > 0) o << "TPOL\tQUANT\t" << num(s.t0) << "\tPolarisation time (s)\r\n";   // a spectrum during a hold
        if (std::isfinite(s.msTo)) {   // a Mott-Schottky series: the DC potential steps (the Vdc column per point)
            o << "VFINAL\tPOTEN\t" << num(s.msTo) << "\t" << (s.vsOcp ? "T" : "F") << "\tFinal DC Voltage (V)\r\n";
            o << "VSTEP\tQUANT\t" << num(s.msStep) << "\tVoltage Step (V)\r\n";
        }
        break;
    case Technique::Hold:
        if (s.steps > 0) {
            o << "VSTEP\tQUANT\t" << num(s.stepV) << "\tPotential step (V)\r\n";
            o << "STEPS\tIQUANT\t" << s.steps << "\tSteps (#)\r\n";
        }
        if (coul && s.step2S > 0) {
            o << "VSTEP2\tPOTEN\t" << num(s.step2V) << "\t" << (s.vsOcp ? "T" : "F") << "\tStep 2 V (V)\r\n";
            o << "TSTEP2\tQUANT\t" << num(s.step2S) << "\tStep 2 Time (s)\r\n";
        }
        o << "VSTEP1\tPOTEN\t" << num(s.value) << "\t" << (s.vsOcp ? "T" : "F") << "\tStep 1 V (V)\r\n";
        o << "TSTEP1\tQUANT\t" << num(s.t0 + s.duration) << "\tStep 1 Time (s)\r\n";   // a hold in parts: its whole time so far
        o << "SAMPLETIME\tQUANT\t" << num(s.interval) << "\tSample &Period (s)\r\n";
        break;
    case Technique::Current:
        o << "ISTEP1\tQUANT\t" << num(s.value) << "\tStep 1 Current (A)\r\n";
        if (s.pulses > 0) {
            o << "TREST\tQUANT\t" << num(s.restS) << "\tRest after each pulse (s)\r\n";
            o << "PULSES\tIQUANT\t" << s.pulses << "\tPulses (#)\r\n";
        }
        if (s.reverseS > 0) {
            o << "TREV\tQUANT\t" << num(s.reverseS) << "\tReverse every (s)\r\n";
            o << "CYCLES\tIQUANT\t" << s.cycles << "\tC&ycles (#)\r\n";
        }
        o << "TSTEP1\tQUANT\t" << num(s.duration) << "\tStep 1 Time (s)\r\n";
        o << "SAMPLETIME\tQUANT\t" << num(s.interval) << "\tSample &Period (s)\r\n";
        break;
    case Technique::Ocp:
        o << "TOTALTIME\tQUANT\t" << num(s.duration) << "\tTotal &Time (s)\r\n";
        o << "SAMPLETIME\tQUANT\t" << num(s.interval) << "\tSample &Period (s)\r\n";
        break;
    case Technique::Sweep:
        if (pulsed) {
            o << "VINIT\tPOTEN\t" << num(s.vInit) << "\t" << (s.vsOcp ? "T" : "F") << "\tInitial &E (V)\r\n";
            o << "VFINAL\tPOTEN\t" << num(s.v1) << "\t" << (s.vsOcp ? "T" : "F") << "\t&Final E (V)\r\n";
            o << "STEPSIZE\tQUANT\t" << num(s.vStep * 1e3) << "\tStep &Size (mV)\r\n";
            o << "PULSESIZE\tQUANT\t" << num(s.pulseMv) << "\tPulse Size (mV)\r\n";
            if (s.pulse == Step::Dpv) {
                o << "PULSETIME\tQUANT\t" << num(s.pulseS) << "\tPulse Time (s)\r\n";
                o << "SAMPLETIME\tQUANT\t" << num(s.periodS) << "\tSample &Period (s)\r\n";
            } else {
                o << "FREQUENCY\tQUANT\t" << num(1 / (2 * s.pulseS)) << "\tFrequency (Hz)\r\n";
            }
            break;
        }
        o << "VINIT\tPOTEN\t" << num(s.vInit) << "\t" << (s.vsOcp ? "T" : "F") << "\tInitial &E (V)\r\n";
        o << "VLIMIT1\tPOTEN\t" << num(s.v1) << "\t" << (s.vsOcp ? "T" : "F") << "\tScan Limit &1 (V)\r\n";
        if (!s.lsv) {
            o << "VLIMIT2\tPOTEN\t" << num(s.v2) << "\t" << (s.vsOcp ? "T" : "F") << "\tScan Limit &2 (V)\r\n";
            o << "VFINAL\tPOTEN\t" << num(s.vFinal) << "\t" << (s.vsOcp ? "T" : "F") << "\t&Final E (V)\r\n";
            o << "CYCLES\tIQUANT\t" << s.cycles << "\tC&ycles (#)\r\n";
        }
        {
            const QVector<double> rs = sweepRates(s);
            o << "SCANRATE\tQUANT\t" << num(rs.first() * 1e3) << "\tScan Ra&te (mV/s)\r\n";
            if (rs.size() > 1) {   // several rates in turn, each for all cycles; cycles are numbered on across rates
                QStringList l;
                for (double r : rs) l << g(r * 1e3);
                o << "SCANRATES\tLABEL\t" << l.join(QLatin1Char(' ')) << "\tScan rates in turn (mV/s)\r\n";
            }
        }
        o << "STEPSIZE\tQUANT\t" << num(s.vStep * 1e3) << "\tStep &Size (mV)\r\n";
        if (s.rpm > 0) o << "ROTATION\tQUANT\t" << num(s.rpm) << "\tRotation Speed (rpm)\r\n";
        if (s.apexI > 0) o << "APEXI\tQUANT\t" << num(s.apexI * 1e3) << "\tApex I (mA)\r\n";
        break;
    }
    // notes: what wrote the file and the cell, as Gamry keeps free text
    const QStringList lines = (QStringLiteral("LibreEchem\n") + notes).split('\n');
    o << "NOTES\tNOTES\t" << lines.size() << "\t&Notes...\r\n";
    for (const QString &l : lines) o << "\t" << l << "\r\n";
    if (s.kind == Technique::Eis) {
        o << "ZCURVE\tTABLE\r\n";
        o << "\tPt\tTime\tFreq\tZreal\tZimag\tZsig\tZmod\tZphz\tIdc\tVdc\tIERange" << tName;
        o << "\t#\ts\tHz\tohm\tohm\tV\tohm\t°\tA\tV\t#" << tUnit;
        int k = 0;
        for (const Point &p : pts) {
            const double mod = std::abs(p.z), ph = std::arg(p.z) * 180 / 3.14159265358979323846;
            o << "\t" << k++ << "\t" << g(p.t) << "\t" << g(p.f) << "\t" << g(p.z.real()) << "\t" << g(p.z.imag()) << "\t1\t" << g(mod)
              << "\t" << g(ph) << "\t" << g(p.i) << "\t" << g(p.v) << "\t" << p.range << tEnd(p);
        }
    } else if (pulsed) {
        o << "CURVE\tTABLE\r\n";
        o << "\tPt\tT\tVfwd\tVrev\tVstep\tIfwd\tIrev\tIdif\tSig\tAch\tIERange\tOver" << tName;
        o << "\t#\ts\tV vs. Ref.\tV vs. Ref.\tV vs. Ref.\tA\tA\tA\tV\tV\t#\tbits" << tUnit;
        int k = 0;
        for (const Point &p : pts)
            o << "\t" << k++ << "\t" << g(p.t) << "\t" << g(p.vf) << "\t" << g(p.vr) << "\t" << g(p.v) << "\t" << g(p.iF) << "\t"
              << g(p.iR) << "\t" << g(p.i) << "\t0\t0\t" << p.range << "\t" << (p.overload ? "....I......" : "...........") << tEnd(p);
    } else if (coul) {
        o << "CURVE\tTABLE\r\n";
        o << "\tPt\tT\tQ\tVf\tIm\tVu\tSig\tAch\tIERange\tOver" << tName;
        o << "\t#\ts\tC\tV vs. Ref.\tA\tV\tV\tV\t#\tbits" << tUnit;
        int k = 0;
        for (const Point &p : pts)
            o << "\t" << k++ << "\t" << g(p.t) << "\t" << g(p.q) << "\t" << g(p.v) << "\t" << g(p.i) << "\t0\t" << g(p.v) << "\t0\t"
              << p.range << "\t" << (p.overload ? "....I......" : "...........") << tEnd(p);
    } else {
        // Gamry writes one CURVEn table per cycle for sweeps; one CURVE otherwise
        int cycle = -1, k = 0;
        auto head = [&](int c) {
            o << (s.kind == Technique::Sweep ? QStringLiteral("CURVE%1").arg(c) : QStringLiteral("CURVE")) << "\tTABLE\r\n";
            o << "\tPt\tT\tVf\tIm\tVu\tSig\tAch\tIERange\tOver" << tName;
            o << "\t#\ts\tV vs. Ref.\tA\tV\tV\tV\t#\tbits" << tUnit;
        };
        for (const Point &p : pts) {
            if (p.cycle != cycle && (s.kind == Technique::Sweep || cycle < 0)) {
                cycle = p.cycle;
                head(cycle);
                k = 0;
            }
            o << "\t" << k++ << "\t" << g(p.t) << "\t" << g(p.v) << "\t" << g(p.i) << "\t0\t" << g(p.v) << "\t0\t" << p.range << "\t"
              << (p.overload ? "....I......" : "...........") << tEnd(p);
        }
        if (pts.isEmpty()) head(1);
    }
    o.flush();
    if (!f.commit()) {
        if (error) *error = QStringLiteral("Cannot write %1: %2").arg(path, f.errorString());
        return false;
    }
    return true;
}

SettleState settleState(const QVector<Point> &pts, double limitMvPerMin) {
    SettleState st;
    st.limit = limitMvPerMin;
    if (pts.isEmpty()) return st;
    const Point &last = pts.last();
    st.elapsed = std::isfinite(last.t) ? last.t - (std::isfinite(pts.first().t) ? std::min(0.0, pts.first().t) : 0) : 0;
    st.potential = last.v;
    st.minimumMet = last.t >= 60;
    // the last minute: from the latest point at least 55 s back (the instrument's window), else all
    int from = -1;
    for (int k = int(pts.size()) - 1; k >= 0; --k)
        if (std::isfinite(pts[k].t) && last.t - pts[k].t >= 55) {
            from = k;
            break;
        }
    double lo = INFINITY, hi = -INFINITY;
    for (int k = std::max(0, from); k < pts.size(); ++k)
        if (std::isfinite(pts[k].v) && (from < 0 || last.t - pts[k].t <= 60)) lo = std::min(lo, pts[k].v), hi = std::max(hi, pts[k].v);
    if (hi >= lo) st.spread = (hi - lo) * 1e3;
    st.reference = from >= 0 ? pts[from].v : pts.first().v;
    if (from >= 0) {
        const double dt = last.t - pts[from].t;
        st.drift = std::abs(last.v - pts[from].v) * 1e3 / (dt / 60);
    }
    st.stable = st.minimumMet && std::isfinite(st.drift) && st.drift < limitMvPerMin;
    return st;
}

}  // namespace echem
