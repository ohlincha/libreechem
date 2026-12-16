#include "app/runner.h"

#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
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
    : QObject(parent), inst_(std::move(inst)), seq_(seq), cell_(cell), folder_(folder) {
    qRegisterMetaType<echem::Point>("echem::Point");
}

Runner::~Runner() {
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

namespace {
QJsonObject stepJson(const SequenceStep &q) {
    const Step &s = q.step;
    return {{"name", s.name},          {"technique", techniqueTag(s)}, {"summary", stepSummary(q)}, {"duration_s", s.duration},
            {"interval_s", s.interval}, {"value", s.value},             {"vs_ocp", s.vsOcp},         {"f_start_hz", s.fStart},
            {"f_end_hz", s.fEnd},       {"points_per_decade", s.perDecade}, {"vac_mv", s.vacMv},     {"vdc_v", s.vdc},
            {"v_init", s.vInit},        {"v1", s.v1},                   {"v2", s.v2},                {"v_final", s.vFinal},
            {"rate_v_s", s.rate},       {"step_v", s.vStep},            {"cycles", s.cycles},        {"settle_mv_min", s.settleMvPerMin},
            {"spectrum_every_s", q.eisEveryS}};
}
}  // namespace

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
    QSaveFile f(QDir(folder_).filePath(QStringLiteral("cell.json")));
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(o).toJson());
        f.commit();
    }
}

bool Runner::runStep(int k, Step s, const QString &file, const QString &title, QVector<Point> *pts) {
    emit stepStarted(k, title);
    const QString path = QDir(folder_).filePath(file);
    QElapsedTimer saved;
    saved.start();
    QString err;
    s.areaCm2 = cell_.areaCm2;
    auto save = [&] {
        QString e;
        if (!writeDta(path, s, *pts, cell_.name + QStringLiteral(" · ") + title, ocp_, cell_.notes(), inst_->name(), &e)) emit logLine(e);
    };
    const bool ok = inst_->run(
        s, ocp_,
        [&](const Point &p) {
            // a hold continued after a spectrum starts where it stopped: no point twice
            if (s.kind != Technique::Eis && s.kind != Technique::Sweep && !pts->isEmpty() && !(p.t > pts->last().t)) return;
            *pts << p;
            emit point(k, p);
            if (saved.elapsed() > 3000) {
                save();
                saved.restart();
            }
        },
        halt_, &err);
    save();
    if (!files_.contains(file)) files_ << file;
    emit stepDone(k, path);
    if (!ok && !err.isEmpty()) {
        emit logLine(QStringLiteral("%1: %2").arg(title, err));
        stopAll_ = true;
        return false;
    }
    return true;
}

void Runner::work() {
    writeRecord(QStringLiteral("running"));
    QString error;
    // the open circuit before anything is applied: the reference for every potential set "vs OCP"
    {
        Step probe;
        probe.kind = Technique::Ocp;
        probe.duration = 0;
        std::atomic_bool no{false};
        inst_->run(probe, 0, [this](const Point &p) { ocp_ = p.v; }, no, &error);
    }
    emit logLine(QStringLiteral("Open circuit %1 mV").arg(ocp_ * 1e3, 0, 'f', 2));
    for (int k = 0; k < seq_.steps.size() && !stopAll_; ++k) {
        const SequenceStep &q = seq_.steps[k];
        halt_ = false;
        QVector<Point> pts;
        const QString file = stepFileName(k, q);
        if (q.step.kind == Technique::Hold && q.eisEveryS > 0 && q.eisEveryS < q.step.duration) {
            // the hold in parts, with a spectrum at the same potential between them; the hold's file runs on
            Step part = q.step;
            int n = 0;
            for (double t0 = 0; t0 < q.step.duration && !halt_ && !stopAll_; t0 += q.eisEveryS) {
                part.t0 = t0;
                part.duration = std::min(q.eisEveryS, q.step.duration - t0);
                if (!runStep(k, part, file, q.step.name, &pts)) break;
                if (halt_ || t0 + q.eisEveryS >= q.step.duration) break;
                // the spectrum: as the sequence's first spectrum, at the hold's potential
                Step e;
                e.kind = Technique::Eis;
                for (const SequenceStep &o : seq_.steps)
                    if (o.step.kind == Technique::Eis) {
                        e = o.step;
                        break;
                    }
                e.vdc = q.step.value;
                e.t0 = t0 + q.eisEveryS;   // how long the cell had been polarised (written to the file)
                e.vsOcp = q.step.vsOcp;
                ++n;
                e.name = QStringLiteral("%1 spectrum %2").arg(q.step.name).arg(n);
                QVector<Point> spts;
                const QString title = QStringLiteral("Spectrum during (%1)").arg(duration(t0 + q.eisEveryS));
                const QString sfile = QStringLiteral("%1 %2 spectrum %3.DTA").arg(k + 1, 2, 10, QChar('0')).arg(q.step.name).arg(n);
                if (!runStep(k, e, sfile, title, &spts)) break;
                during_ << QDir(folder_).filePath(sfile);
                emit stepStarted(k, q.step.name);
            }
        } else {
            runStep(k, q.step, file, q.step.name, &pts);
        }
        if (q.step.kind == Technique::Ocp && !pts.isEmpty()) ocp_ = pts.last().v;   // the settled open circuit
        if (q.analysed) analysed_ << QDir(folder_).filePath(file);
    }
    analysed_ << during_;   // after the analysed steps' files: the spectra taken during a polarisation
    const bool completed = !stopAll_;
    writeRecord(completed ? QStringLiteral("finished") : QStringLiteral("stopped"));
    emit finished(completed, error);
}
