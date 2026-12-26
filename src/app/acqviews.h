#pragma once
class QTimer;
#include <QJsonObject>
// Set up (a method as a sequence of steps, the cell, the selected step's settings, Start) and Measure (the run: live
// plot, log, the steps with their progress, Finish step now / Stop).
#include "app/runner.h"
#include "core/sequence.h"

#include <QWidget>

class Plot;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QFrame;
class QBoxLayout;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QVBoxLayout;

// the method list's entries: the analyses' sequences, then the single techniques
struct MethodEntry {
    QString title;
    int page = -1;              // analysis page; -1: a single technique
    echem::Technique technique = echem::Technique::Eis;
    QString key;                // not empty: a corrosion / kinetics sequence (echem::kineticsSequence)
    QString group;              // the heading it is listed under
};
QVector<MethodEntry> methodEntries();

class SetupView : public QWidget {
    Q_OBJECT
public:
    explicit SetupView(QWidget *parent = nullptr);
    echem::Sequence sequence() const { return seq_; }
    CellRecord cell() const;
    void selectMethod(int entry);
    int method() const { return entry_; }
    void setCanStart(bool can, const QString &why);   // why: shown under Start when it can't
    void setTemperatureNow(std::function<QString()> now) { temperatureNow_ = std::move(now); }   // shown beside a spectrum's Temperature
    void setRunning(bool running);   // Finish step now and Stop act on the run from this view too
signals:
    void startRequested();
    void stopRequested();
    void finishStepRequested();

protected:
    bool eventFilter(QObject *o, QEvent *e) override;   // Down in the method search moves into the list

private:
    std::function<QString()> temperatureNow_;
    QPushButton *setupFinish_ = nullptr, *setupStop_ = nullptr;
    void rebuildSteps();
    void arrangeSequence();
    void rebuildSettings();
    void updateChecks();
    int current() const;
    QListWidget *methods_, *steps_;
    QLineEdit *methodSearch_ = nullptr;
    QFrame *seqCard_ = nullptr;
    QBoxLayout *seqTop_ = nullptr;
    QLabel *seqTitle_, *seqInfo_, *checks_, *stepTitle_, *startWhy_;
    QWidget *settings_;
    void resizeEvent(QResizeEvent *e) override;
    QFormLayout *form_ = nullptr, *cellForm_ = nullptr;
    QLineEdit *cellName_, *electrolyte_, *separator_;
    QComboBox *electrodes_;
    QDoubleSpinBox *area_;
    QPushButton *start_, *remove_, *up_, *down_;
    echem::Sequence seq_;
    int entry_ = -1;
};

class MeasureView : public QWidget {
    Q_OBJECT
public:
    explicit MeasureView(QWidget *parent = nullptr);
    void begin(const echem::Sequence &seq, const CellRecord &cell, const QString &instrument, double speed);
    void attach(Runner *r);
    void end(bool completed, const QString &error);
    QString readings() const { return readings_; }   // "E 10.00 mV · I 30.81 µA" for the status bar
    QJsonObject waitState() const;   // a rest until stable: how it stands (empty otherwise); for remote status
    void setCanStart(bool can);   // Start here starts Set up's method again
signals:
    void startRequested();
    void stopRequested();
    void finishStepRequested();
    void showResults();
    void readingsChanged();

private:
    QPushButton *measureStart_ = nullptr;
    void onStep(int k, const QString &title);
    void onPoints(int k, const QVector<echem::Point> &v);
    void log(const QString &t);
    void redraw();
    bool eventFilter(QObject *o, QEvent *e) override;   // the steps' heights at the list's width
    void markSteps();
    void showSettle();
    echem::Sequence seq_;
    QWidget *settleBox_ = nullptr;
    QTimer *drawLater_ = nullptr;   // the last points of a burst drawn too (the redraw is throttled)
    bool running_ = false;
    QPushButton *nyquistBtn_ = nullptr, *bodeBtn_ = nullptr;
    QPushButton *signalBtn_ = nullptr, *tempBtn_ = nullptr;   // the step's plot or its temperatures, once there are any
    bool tempView_ = false;
    QVector<echem::TempSensor> sensors_;   // of Point::temps
    void drawTemperatures();
    int eisView_ = 0;          // 0: automatic (Bode when the Nyquist points sit on one spot), 1: Nyquist, 2: Bode
    int stoppedAt_ = -1;      // the step a stop or refusal ended the run in (-1: none)
    QString stopReason_;
    int totalPoints_ = 0;     // over the whole run: no results offered for a run that measured nothing
    QLabel *settle_ = nullptr;
    QLabel *runTitle_, *runStep_, *plotTitle_, *plotInfo_, *cellTitle_, *cellInfo_, *instrument_;
    QProgressBar *runBar_;
    QListWidget *stepList_;
    Plot *plot_;
    QPlainTextEdit *log_;
    QPushButton *finish_, *stop_, *results_;
    int step_ = -1;
    QString stepTitle_;
    QVector<echem::Point> pts_, holdPts_;
    echem::Technique kind_ = echem::Technique::Ocp;
    double expected_ = 0, speed_ = 1, simT_ = 0, prevT_ = 0;
    qint64 startedMs_ = 0;
    double ocp_ = 0;
    QString readings_;
    qint64 lastDraw_ = 0;
};
