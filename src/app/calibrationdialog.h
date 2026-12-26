#pragma once
// Instrument ▸ Calibrate current ranges: a guided run on a known resistor (the 2 kΩ calibration cell) that measures
// each current range's response, kept per instrument; with the simulator it runs the same steps and keeps nothing.
#include <QDialog>

#include <atomic>
#include <memory>
#include <thread>

class QDoubleSpinBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QTableWidget;
class QTimer;

namespace echem {
class Instrument;
}

class CalibrationDialog : public QDialog {
    Q_OBJECT
public:
    bool running() const { return running_; }
    void stopAndWait();   // returns with the cell off
    CalibrationDialog(std::shared_ptr<echem::Instrument> inst, QWidget *parent = nullptr);
    ~CalibrationDialog() override;

protected:
    void reject() override;

private:
    void refresh();
    void start();
    void progress(int range, double f);
    void finished(bool ok, const QString &error, const QVector<int> &done);
    int pointsFor(double ohms) const;

    std::shared_ptr<echem::Instrument> inst_;
    QDoubleSpinBox *ohms_ = nullptr, *farads_ = nullptr;
    QTableWidget *ranges_ = nullptr;
    QPushButton *calibrate_ = nullptr, *stop_ = nullptr, *close_ = nullptr;
    QProgressBar *bar_ = nullptr;
    QLabel *status_ = nullptr;
    std::thread worker_;
    std::atomic_bool stopFlag_{false};
    bool running_ = false;
    int total_ = 0, count_ = 0;
    QVector<int> simulated_;   // ranges the simulator ran (kept nowhere)
    QTimer *simTimer_ = nullptr;
};
