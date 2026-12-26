#include "app/runner.h"
#include "core/traffic.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTimer>
#include <algorithm>
#include <cmath>

using namespace echem;

QJsonObject CellRecord::toJson() const {
    return {{"name", name}, {"electrodes", electrodes}, {"electrolyte", electrolyte}, {"separator", separator}, {"area_cm2", areaCm2}};
}

QString CellRecord::notes() const {
    return QStringLiteral("Cell: %1\nElectrodes: %2\nElectrolyte: %3\nSeparator: %4\nArea: %5 cm2")
        .arg(name, electrodes, electrolyte, separator)
        .arg(areaCm2);
}

Runner::Runner(std::shared_ptr<Instrument> inst, const Sequence &seq, const CellRecord &cell, const QString &folder, QObject *parent)
    : QObject(parent), inst_(std::make_shared<echem::TrafficInstrument>(std::move(inst))), seq_(seq), cell_(cell), folder_(folder) {
    qRegisterMetaType<QVector<echem::Point>>("QVector<echem::Point>");
    // a timer, not at once: it fires only after the window has gone round its loop (clicks, commands from outside)
    connect(this, &Runner::points, this, [this] { QTimer::singleShot(40, this, [this] { windowReady_ = true; }); });
    seq_.steps.detach();   // the run's own copy: later edits in Set up never reach it
}

Runner::~Runner() {
    disconnect(this, nullptr, nullptr, nullptr);   // nothing more reaches the window from a run being deleted
    stop();
    if (thread_) thread_->wait();
}

void Runner::start() {
    if (running()) return;
    QDir().mkpath(folder_);
    started_ = QDateTime::currentDateTime().toString(Qt::ISODate);
    halt_ = false;
    stopAll_ = false;
    thread_ = QThread::create([this] { work(); });
    thread_->setParent(this);
    thread_->start();
}

void Runner::stop() {
    stopAll_ = true;
    halt_ = true;
}

void Runner::finishStep() { halt_ = true; }

// a line for the window's log, kept in the run's folder too (run.log)
void Runner::log(const QString &line) {
    QFile f(QDir(folder_).filePath(QStringLiteral("run.log")));
    if (f.open(QIODevice::Append | QIODevice::Text))
        f.write((QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss  ")) + line + '\n').toUtf8());
    emit logLine(line);
}

namespace {
QJsonObject stepJson(const SequenceStep &q) {
    const Step &s = q.step;
    return {{"name", s.name},          {"technique", techniqueTag(s)}, {"summary", stepSummary(q)}, {"duration_s", s.duration},
            {"interval_s", s.interval}, {"value", s.value},             {"vs_ocp", s.vsOcp},         {"f_start_hz", s.fStart},
            {"f_end_hz", s.fEnd},       {"points_per_decade", s.perDecade}, {"vac_mv", s.vacMv},     {"vdc_v", s.vdc},
            {"v_init", s.vInit},        {"v1", s.v1},                   {"v2", s.v2},                {"v_final", s.vFinal},
            {"rate_v_s", s.rate},       {"step_v", s.vStep},            {"cycles", s.cycles},        {"settle_mv_min", s.settleMvPerMin},
            {"spectrum_every_s", q.eisEveryS}, {"until_t_plus_steady", q.untilSteady}, {"reverse_every_s", s.reverseS},
            {"stable_if_pct", q.stableIfPct}, {"max_rounds", q.maxRounds}};
}

// a spectrum's real part at its highest frequency (the electrolyte) and at the foot of the arc, where −Z'' is smallest
// below the arc's top (electrolyte + interface, before the diffusion tail): enough to follow the cell between rounds
// and during a polarisation (the analysis fits the circuit)
bool ends(const QVector<Point> &pts, double *rHigh, double *rLow) {
    QVector<const Point *> v;
    for (const Point &p : pts)
        if (std::isfinite(p.f) && !p.overload) v << &p;
    std::sort(v.begin(), v.end(), [](const Point *a, const Point *b) { return a->f > b->f; });   // high f first
    if (v.size() < 5) return false;
    // the first arc's top: the first local maximum of −Z'' from the high-frequency end (a diffusion tail may rise higher
    // later); its foot: the first local minimum after it, or the last point if −Z'' only falls
    auto mz = [&](int k) { return -v[k]->z.imag(); };
    int top = -1;
    for (int k = 1; k + 1 < v.size() && top < 0; ++k)
        if (mz(k) > 0 && mz(k) >= mz(k - 1) && mz(k) > mz(k + 1)) top = k;
    if (top < 0) return false;
    int foot = int(v.size()) - 1;
    for (int k = top + 1; k + 1 < v.size(); ++k)
        if (mz(k) <= mz(k - 1) && mz(k) < mz(k + 1)) {
            foot = k;
            break;
        }
    *rHigh = v.first()->z.real();
    *rLow = v[foot]->z.real();
    return foot > top && std::isfinite(*rHigh) && std::isfinite(*rLow) && *rLow > *rHigh;
}
// the mean current over the last 60 s of a hold
double lastMinuteCurrent(const QVector<Point> &pts) {
    if (pts.isEmpty()) return kNaN;
    double sum = 0;
    int n = 0;
    for (int k = pts.size() - 1; k >= 0 && pts[k].t >= pts.last().t - 60; --k) {
        sum += pts[k].i;
        ++n;
    }
    return n ? sum / n : kNaN;
}
}  // namespace

Step Runner::firstSpectrum() const {
    for (const SequenceStep &o : seq_.steps)
        if (o.step.kind == Technique::Eis) return o.step;
    Step e;
    e.kind = Technique::Eis;
    return e;
}

void Runner::writeRecord(const QString &status) const {
    QJsonArray steps;
    for (const SequenceStep &q : seq_.steps) steps << stepJson(q);
    QJsonObject o{{"program", "LibreEchem"},
                  {"cell", cell_.toJson()},
                  {"method", seq_.name},
                  {"instrument", inst_->name()},
                  {"started", started_},
                  {"status", status},
                  {"open_circuit_v", ocp_},
                  {"steps", steps},
                  {"files", QJsonArray::fromStringList(files_)}};
    // for File > Open: the analysis page and the files it takes, in order
    QStringList analysed;
    for (const QString &p : analysed_) analysed << QFileInfo(p).fileName();
    o.insert(QStringLiteral("page"), seq_.page);
    // the page by its help topic: page numbers change as pages are added (0.6 had 11, in another order)
    o.insert(QStringLiteral("topic"), seq_.topic.isEmpty() ? pageTopic(seq_.page) : seq_.topic);
    o.insert(QStringLiteral("analysed"), QJsonArray::fromStringList(analysed));
    QSaveFile f(QDir(folder_).filePath(QStringLiteral("cell.json")));
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(o).toJson());
        f.commit();
    }
}

void Runner::pass(int k, const Point &p) {
    const auto s = sensors();
    if (!std::equal(s.begin(), s.end(), told_.begin(), told_.end(), [](const TempSensor &a, const TempSensor &b) {
            return a.key == b.key && a.atCell == b.atCell && a.name == b.name;
        })) {
        told_ = s;
        flush();
        emit sensorsSeen(s);
    }
    if (k != gatheredStep_) flush();
    gatheredStep_ = k;
    gathered_ << p;
    if (windowReady_) flush();
}

void Runner::flush() {
    if (gathered_.isEmpty()) return;
    windowReady_ = false;
    emit points(gatheredStep_, gathered_);
    gathered_.clear();
}

bool Runner::runStep(int k, Step s, const QString &file, const QString &title, QVector<Point> *pts) {
    emit stepStarted(k, title);
    const QString path = QDir(folder_).filePath(file);
    QElapsedTimer saved;
    saved.start();
    qint64 saving = 0;   // ms the last checkpoint took: a long file is written less often, never once a stop has come
    QString err;
    s.areaCm2 = cell_.areaCm2;
    if (!s.started.isValid()) s.started = QDateTime::currentDateTime();
    // no file for a step stopped before its first point; a step cut short by Stop is marked as aborted in its file
    auto save = [&] {
        if (pts->isEmpty()) return true;
        s.sensors = sensors();
        QString e;
        if (writeDta(path, s, *pts, cell_.name + QStringLiteral(" · ") + title, ocp_, cell_.notes(), inst_->name(), &e,
                     stopAll_ && !pts->isEmpty()))
            return true;
        log(e);
        if (error_.isEmpty()) error_ = e;
        return false;
    };
    const Step run = s;
    const bool ok = instrument().run(
        run, ocp_,
        [&](const Point &p) {
            // a hold continued after a spectrum starts where it stopped: no point twice
            if (s.kind != Technique::Eis && s.kind != Technique::Sweep && !pts->isEmpty() && !(p.t > pts->last().t)) return;
            *pts << p;
            pass(k, p);
            if (!halt_ && saved.elapsed() > 3000 + 10 * saving) {
                saved.restart();
                save();
                saving = saved.restart();
            }
        },
        halt_, &err);
    const bool saved_ok = save();
    if (!pts->isEmpty() && saved_ok && !files_.contains(file)) files_ << file;
    flush();
    emit stepDone(k, path);
    if (!ok && !err.isEmpty()) {   // before the file's error: it may say that the cell is not confirmed off
        log(QStringLiteral("%1: %2").arg(title, err));
        const QString line = QStringLiteral("%1: %2").arg(title, err);
        error_ = error_.isEmpty() ? line : line + QLatin1Char('\n') + error_;
        stopAll_ = true;
        return false;
    }
    if (!saved_ok) {   // the data cannot be kept: no point measuring on
        stopAll_ = true;
        return false;
    }
    return true;
}

bool Runner::runRates(int k, Step s, const QString &file, QVector<Point> *pts) {
    // a CV through several scan rates into one file; an overloaded rate is kept in a file of its own and the faster
    // rates are skipped
    emit stepStarted(k, s.name);
    s.areaCm2 = cell_.areaCm2;
    s.started = QDateTime::currentDateTime();
    const QString path = QDir(folder_).filePath(file);
    QElapsedTimer saved;
    saved.start();
    qint64 saving = 0;   // ms the last checkpoint took: a long file is written less often, never once a stop has come
    auto write = [&](const QString &p, const QVector<Point> &v, const QVector<double> &rates, bool aborted) {
        if (v.isEmpty()) return true;
        Step w = s;
        w.sensors = sensors();
        if (!rates.isEmpty()) w.rate = rates.first();
        w.rates = rates.size() > 1 ? rates : QVector<double>{};
        QString e;
        if (writeDta(p, w, v, cell_.name + QStringLiteral(" · ") + s.name, ocp_, cell_.notes(), inst_->name(), &e, aborted)) return true;
        log(e);
        if (error_.isEmpty()) error_ = e;
        return false;
    };
    // the checkpoint: the rates finished so far plus the one running (an overloaded rate's points leave it at once)
    QVector<Point> kept, current;
    QVector<double> keptRates;
    const QVector<double> all = sweepRates(s);
    int ri = 0, lastPart = 0;
    RateRun rr;
    QString err;
    const bool ok = runSweepRates(
        instrument(), s, ocp_,
        [&](const Point &p) {
            current << p;
            pass(k, p);
            if (!halt_ && saved.elapsed() > 3000 + 10 * saving) {
                QVector<double> rs = keptRates;
                if (ri < all.size()) rs << all[ri];
                saved.restart();
                write(path, kept + current, rs, true);
                saving = saved.restart();
            }
        },
        halt_, &rr, &err,
        [&](bool overloaded, int n) {
            if (!overloaded) lastPart = n;
            if (!overloaded) {
                kept += current;
                if (ri < all.size()) keptRates << all[ri];
            }
            current.clear();
            ++ri;
            while (ri < all.size() && rr.skipped.contains(all[ri])) ++ri;
        });
    // a failed instrument run: the step and the run are marked failed before the files are finalised
    if (!ok && !err.isEmpty()) {
        log(QStringLiteral("%1: %2").arg(s.name, err));
        const QString line = QStringLiteral("%1: %2").arg(s.name, err);   // it may say that the cell is not confirmed off
        error_ = error_.isEmpty() ? line : line + QLatin1Char('\n') + error_;
        stopAll_ = true;
    }
    *pts = rr.pts;
    // "Finish step now" during a rate: the rates finished make the file; the one cut short is dropped (a voltammogram
    // stopped part-way is not one). Stop keeps everything and marks the file incomplete.
    if (rr.cutShort && !stopAll_ && ok && lastPart > 0 && lastPart < pts->size() && rr.done.size() > 1) {
        pts->resize(pts->size() - lastPart);
        rr.done.removeLast();
        rr.cutShort = false;
    }
    const bool aborted = stopAll_ || !ok || rr.cutShort;
    const bool wrote = pts->isEmpty() ? (QFile::remove(path), true) : write(path, *pts, rr.done, aborted);
    if (!pts->isEmpty() && wrote && !files_.contains(file)) files_ << file;
    for (const RateRun::Overload &o : rr.overloads) {
        const QString of = QStringLiteral("%1 %2 overload %3 mVs.DTA").arg(k + 1, 2, 10, QChar('0')).arg(s.name).arg(o.rate * 1e3, 0, 'g', 4);
        if (write(QDir(folder_).filePath(of), o.pts, {o.rate}, true) && (files_.append(of), true))
            log(QStringLiteral("Current overload at %1 mV/s: that rate stopped; its data are in \"%2\".").arg(o.rate * 1e3, 0, 'g', 4).arg(of));
        else
            log(QStringLiteral("Current overload at %1 mV/s: that rate stopped; its data could not be saved.").arg(o.rate * 1e3, 0, 'g', 4));
    }
    if (!rr.skipped.isEmpty()) {
        QStringList sk;
        for (double r : rr.skipped) sk << QString::number(r * 1e3, 'g', 4);
        log(QStringLiteral("Skipped (as fast as an overloaded rate or faster): %1 mV/s.").arg(sk.join(QStringLiteral(", "))));
    }
    flush();
    emit stepDone(k, path);
    if (!wrote) {
        stopAll_ = true;
        return false;
    }
    return ok;
}

void Runner::work() {
    writeRecord(QStringLiteral("running"));
    QString error;
    // the open circuit before anything is applied: the reference for every potential set "vs OCP"
    {
        Step probe;
        probe.kind = Technique::Ocp;
        probe.duration = 2;     // a short open circuit (the 1010E takes no zero-length step); its last point is used
        probe.interval = 0.25;  // Framework's open-circuit period
        ocp_ = kNaN;
        const bool read = inst_->run(probe, 0, [this](const Point &p) { ocp_ = p.v; }, stopAll_, &error);
        if (stopAll_ && error.isEmpty()) {
            writeRecord(QStringLiteral("stopped"));
            emit finished(false, {});
            return;
        }
        if (!read || !std::isfinite(ocp_)) {
            // nothing is applied without a known open circuit (every "vs OCP" potential depends on it)
            if (error.isEmpty()) error = QStringLiteral("The open circuit could not be read: nothing was applied to the cell.");
            log(error);
            writeRecord(QStringLiteral("stopped"));
            emit finished(false, error);
            return;
        }
    }
    log(QStringLiteral("Open circuit %1 mV").arg(ocp_ * 1e3, 0, 'f', 2));
    for (int k = 0; k < seq_.steps.size() && !stopAll_; ++k) {
        const SequenceStep &q = seq_.steps[k];
        halt_ = false;
        if (stopAll_) break;   // a Stop between the check above and the reset: not lost
        QVector<Point> pts;
        const QString file = stepFileName(k, q);
        if (q.inRounds()) {
            // conditioning: rounds of cycles, each followed by a spectrum, until the cell's resistance stops changing
            double last = kNaN;
            const int rounds = std::max(1, q.maxRounds);
            for (int r = 1; r <= rounds && !halt_ && !stopAll_; ++r) {
                QVector<Point> cpts;
                const QString cfile = QStringLiteral("%1 %2 %3.DTA").arg(k + 1, 2, 10, QChar('0')).arg(q.step.name).arg(r);
                if (!runStep(k, q.step, cfile, QStringLiteral("%1, round %2").arg(q.step.name).arg(r), &cpts)) break;
                if (halt_) break;
                Step e = firstSpectrum();
                e.name = QStringLiteral("%1 spectrum %2").arg(q.step.name).arg(r);
                e.vdc = 0;
                e.vsOcp = true;
                QVector<Point> spts;
                const QString sfile = QStringLiteral("%1 %2 spectrum %3.DTA").arg(k + 1, 2, 10, QChar('0')).arg(q.step.name).arg(r);
                if (!runStep(k, e, sfile, QStringLiteral("Spectrum after round %1").arg(r), &spts)) break;
                double rh = kNaN, rl = kNaN;
                if (!ends(spts, &rh, &rl)) {
                    log(QStringLiteral("Round %1: the spectrum gives no resistance; next step.").arg(r));
                    break;
                }
                const double change = std::isfinite(last) ? std::abs(rl / last - 1) * 100 : kNaN;
                log(std::isfinite(change)
                                 ? QStringLiteral("Round %1: cell resistance %2 Ω (%3 % change).").arg(r).arg(rl, 0, 'f', 1).arg(change, 0, 'f', 1)
                                 : QStringLiteral("Round %1: cell resistance %2 Ω.").arg(r).arg(rl, 0, 'f', 1));
                if (std::isfinite(change) && change < q.stableIfPct) {
                    log(QStringLiteral("Conditioned: the resistance changed less than %1 %.").arg(q.stableIfPct));
                    break;
                }
                if (r == rounds) log(QStringLiteral("Not yet steady after %1 rounds: going on; the analysis will show it.").arg(rounds));
                last = rl;
            }
            continue;   // the conditioning's files are rounds, not one analysed file
        }
        if (q.step.kind == Technique::Hold && q.eisEveryS > 0 && q.eisEveryS < q.step.duration) {
            // the hold in parts, with a spectrum at the same potential between them; the hold's file runs on
            Step part = q.step;
            part.started = QDateTime::currentDateTime();   // every part writes the one file: it started with the first
            int n = 0;
            QVector<double> estimates;
            // the cell stays polarised during each spectrum (taken at the hold's potential): its time counts, so the
            // hold's file and the spectra share one clock
            for (double t0 = 0; t0 < q.step.duration && !halt_ && !stopAll_;) {
                part.t0 = t0;
                part.duration = std::min(q.eisEveryS, q.step.duration - t0);
                if (!runStep(k, part, file, q.step.name, &pts)) break;
                t0 += part.duration;
                if (halt_ || t0 >= q.step.duration) break;
                // the spectrum: as the sequence's first spectrum, at the hold's potential
                Step e;
                e.kind = Technique::Eis;
                for (const SequenceStep &o : seq_.steps)
                    if (o.step.kind == Technique::Eis) {
                        e = o.step;
                        break;
                    }
                e.vdc = q.step.value;
                e.t0 = t0;   // how long the cell had been polarised (written to the file)
                e.vsOcp = q.step.vsOcp;
                ++n;
                e.name = QStringLiteral("%1 spectrum %2").arg(q.step.name).arg(n);
                QVector<Point> spts;
                const QString title = QStringLiteral("Spectrum during (%1)").arg(duration(t0));
                const QString sfile = QStringLiteral("%1 %2 spectrum %3.DTA").arg(k + 1, 2, 10, QChar('0')).arg(q.step.name).arg(n);
                if (!runStep(k, e, sfile, title, &spts)) break;
                if (spts.isEmpty() || halt_ || stopAll_) break;
                during_ << QDir(folder_).filePath(sfile);
                t0 += spts.last().t;   // the spectrum's own length
                emit stepStarted(k, q.step.name);
                // t₊ estimated now (Bruce–Vincent with the spectrum before and this one); the analysis does it properly.
                // The cell sees the set potential less its open circuit when the hold is set against the reference.
                double rh = kNaN, rl = kNaN;
                const double dv = q.step.vsOcp ? std::abs(q.step.value) : std::abs(q.step.value - ocp_);
                if (q.untilSteady) {
                    double tp = kNaN;
                    if (std::isfinite(dv) && dv > 0 && std::isfinite(before_.first) && ends(spts, &rh, &rl)) {
                        const double ri0 = before_.second - before_.first, ri = rl - rh, i0 = dv / before_.second;
                        const double iss = std::abs(lastMinuteCurrent(pts));
                        tp = iss * (dv - i0 * ri0) / (i0 * (dv - iss * ri));
                    }
                    if (std::isfinite(tp) && tp > 0 && tp < 1) {
                        log(QStringLiteral("t₊ ≈ %1 after %2").arg(tp, 0, 'f', 3).arg(duration(e.t0)));
                        if (!estimates.isEmpty() && std::abs(tp - estimates.last()) < 0.01 && e.t0 >= 2 * 3600) {
                            log(QStringLiteral("t₊ steady: the polarisation ends here."));
                            estimates << tp;
                            break;
                        }
                        estimates << tp;
                    } else {
                        estimates.clear();   // only consecutive estimates are compared: a failed one starts again
                    }
                }
            }
            // stopped during a spectrum: the hold's file was last saved before it and does not say it is incomplete
            if (stopAll_ && !pts.isEmpty()) {
                Step w = part;
                w.areaCm2 = cell_.areaCm2;
                w.sensors = sensors();
                QString werr;
                if (!writeDta(QDir(folder_).filePath(file), w, pts, cell_.name + QStringLiteral(" · ") + q.step.name, ocp_,
                              cell_.notes(), inst_->name(), &werr, true))
                    log(werr);
            }
            // the spectrum after the hold (the next step) at the hold's potential, even when the hold was edited
            if (k + 1 < seq_.steps.size() && seq_.steps[k + 1].step.kind == Technique::Eis) {
                const double v = q.step.value;
                const bool vsOcp = q.step.vsOcp;
                Step &after = seq_.steps[k + 1].step;   // the run's own copy (detached in the constructor)
                after.vdc = v;
                after.vsOcp = vsOcp;
            }
        } else if (q.step.kind == Technique::Sweep && !q.step.lsv && sweepRates(q.step).size() > 1) {
            runRates(k, q.step, file, &pts);
        } else {
            runStep(k, q.step, file, q.step.name, &pts);
        }
        if (q.step.kind == Technique::Ocp && !pts.isEmpty()) ocp_ = pts.last().v;   // the settled open circuit
        if (q.step.kind == Technique::Eis) {   // the latest spectrum at rest: the reference for estimates during a hold
            double rh = kNaN, rl = kNaN;
            if (ends(pts, &rh, &rl)) before_ = {rh, rl};
        }
        if (q.analysed && files_.contains(file)) analysed_ << QDir(folder_).filePath(file);
    }
    analysed_ << during_;   // after the analysed steps' files: the spectra taken during a polarisation
    const bool completed = !stopAll_;
    writeRecord(completed ? QStringLiteral("finished") : QStringLiteral("stopped"));
    emit finished(completed, error.isEmpty() ? error_ : error);
}
