#pragma once
// Runs a sequence on an instrument in a worker thread: each step's points come to the window as they are measured,
// and are saved as .DTA in the run's folder while the step runs (every few seconds) and when it ends, so that a crash
// loses at most a few seconds. The run's record (cell.json in the run folder) is written at the start and the end.
#include "core/sequence.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QThread>
#include <atomic>
#include <memory>

struct CellRecord {
    QString name, electrodes, electrolyte, separator;
    double areaCm2 = 1;
    QJsonObject toJson() const;
    QString notes() const;   // for the files' NOTES
};

class Runner : public QObject {
    Q_OBJECT
public:
    // folder: where the files go (made if needed)
    Runner(std::shared_ptr<echem::Instrument> inst, const echem::Sequence &seq, const CellRecord &cell, const QString &folder,
           QObject *parent = nullptr);
    ~Runner() override;
    void start();
    // before start(): the thermometers' readings at this moment; called from the instrument's thread, must not wait
    void setThermometers(std::function<QVector<echem::TempSensor>()> now) {
        if (now) thermo_ = std::make_unique<echem::WithTemperature>(*inst_, std::move(now));
    }
    void stop();         // ends the run (the files so far stay)
    void releaseInstrument() { thermo_.reset(); inst_.reset(); }   // after the run (wait()): a disconnect then frees the device
    void finishStep();   // ends the current step and goes on with the next
    bool running() const { return thread_ && thread_->isRunning(); }
    void wait() { if (thread_) thread_->wait(); }              // after finished(): the worker has returned
    const echem::Sequence &sequence() const { return seq_; }   // what this run measured (Set up may change meanwhile)
    const CellRecord &cell() const { return cell_; }
    QString folder() const { return folder_; }
    QStringList analysedFiles() const { return analysed_; }   // in the order of the analysed steps
    double ocp() const { return ocp_; }

signals:
    void stepStarted(int step, const QString &title);      // title: "Spectrum during (1 h)" for an interleaved one
    void sensorsSeen(const QVector<echem::TempSensor> &sensors);   // before the first point with a new one, or one with another place or name: those of Point::temps
    // the points since the last ones, in order: never more often than the window takes them, so a Stop always gets through
    void points(int step, const QVector<echem::Point> &p);
    void stepDone(int step, const QString &file);
    void logLine(const QString &text);
    void finished(bool completed, const QString &error);   // completed: every step ran to its end (or was finished early)

private:
    void work();
    void log(const QString &line);
    bool runStep(int k, echem::Step s, const QString &file, const QString &title, QVector<echem::Point> *pts);
    bool runRates(int k, echem::Step s, const QString &file, QVector<echem::Point> *pts);
    void writeRecord(const QString &status) const;
    echem::Step firstSpectrum() const;   // the sequence's first spectrum's settings (for spectra between steps)
    echem::Instrument &instrument() const { return thermo_ ? *thermo_ : *inst_; }
    QVector<echem::TempSensor> sensors() const { return thermo_ ? thermo_->sensors() : QVector<echem::TempSensor>{}; }
    std::shared_ptr<echem::Instrument> inst_;
    void flush();                              // the points gathered so far (worker thread; before any other signal)
    QVector<echem::Point> gathered_;
    int gatheredStep_ = -1;
    std::atomic_bool windowReady_{true};       // the window has shown the last points and gone through its other events
    void pass(int k, const echem::Point &p);   // to the window (from the worker thread)
    QVector<echem::TempSensor> told_;          // sensors the window knows
    std::unique_ptr<echem::WithTemperature> thermo_;
    echem::Sequence seq_;
    CellRecord cell_;
    QString folder_;
    QThread *thread_ = nullptr;
    std::atomic_bool halt_{false}, stopAll_{false};
    double ocp_ = 0;
    std::pair<double, double> before_{echem::kNaN, echem::kNaN};   // the latest rest spectrum: R at its highest, lowest f
    QStringList analysed_, files_, during_;
    QString started_, error_;   // error_: the first step's error (written by the worker only)
};
