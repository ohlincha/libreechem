#pragma once
// LibreCycler's window. Left: the views (capacity, efficiency, voltage profiles, dQ/dV, time, cycles table) and the
// analysis settings; centre: the plot, the verdict, the values and the findings; right: the cell, Measure / Clear /
// Stop and the source: the simulated cell (with its schedule) or a live session (Listen: the cycler's traffic to BTS
// overheard; a channel table above the plot, the selected channel's test in the views). Files (Neware .nda/.ndax, our
// CSV) open from the File menu; several files of one cell join; a .ndax of a test being listened to fills its gaps.
#include "core/btslive.h"
#include "core/cycler.h"
#include "core/cycling.h"
#include "core/cycpeaks.h"
#include "cycler/livesession.h"

#include <QMainWindow>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

class Plot;
class QAction;
class QDoubleSpinBox;
class QRadioButton;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTableWidget;
class QTextBrowser;
class QTimer;

class CyclerWindow : public QMainWindow {
    Q_OBJECT
public:
    CyclerWindow();
    ~CyclerWindow() override;
    void openFiles(const QStringList &paths);
    void startSimulation();
    void showView(int v);
    bool running() const { return running_; }
    void startLive();                                    // asks Listen / Drive and where, then listens
    void startReplay(const QString &path, double speed); // a capture file ("sim": the simulated cycler)
    void selectChannel(const QString &name);             // e.g. "37-1-8"
    void startSession(const LiveSession::Options &o);

protected:
    void closeEvent(QCloseEvent *e) override;

private:
    void buildMenus();
    QWidget *buildLeft();
    QWidget *buildCentre();
    QWidget *buildRight();
    void setData(const echem::CyclerData &d, const QStringList &files);
    void analyse();
    void redraw();
    void stopRun();
    void clearAll();
    void pollRun();
    void updateButtons();
    void exportExcel();
    void copyResult();
    void showHelp(const QString &page);
    // live session
    bool measuring() const;      // the data shown is still being measured (the last cycle unfinished)
    bool liveRunning() const { return session_ && session_->running(); }
    void pollLive();
    void updateChannelTable(const QVector<echem::BtsChannelInfo> &ch);
    void showLiveTest(bool force);
    void liveFindings();
    void sourceChanged();

    // data
    echem::CyclerData data_;
    QStringList files_;
    echem::CyclingDetail det_;
    QVector<echem::PeakTrack> tracks_;
    echem::Result result_;
    // the simulated run
    std::unique_ptr<std::thread> worker_;
    std::mutex mx_;
    echem::CyclerData live_;
    int liveCount_ = 0;
    std::atomic_bool stop_{false}, running_{false}, finished_{false};
    QString runPath_;
    int savedCount_ = 0;
    QTimer *poll_ = nullptr;
    // the live session
    std::unique_ptr<LiveSession> session_;
    QTimer *liveTimer_ = nullptr;
    bool liveWasRunning_ = false, haveLiveKey_ = false;
    echem::BtsChannelKey liveKey_;
    quint32 liveTest_ = 0;
    quint64 liveVersion_ = 0;
    int liveState_ = 0;
    QVector<echem::BtsChannelKey> rowKeys_;
    QString pendingChannel_;

    // widgets
    QListWidget *views_ = nullptr;
    QStackedWidget *viewSettings_ = nullptr;
    QDoubleSpinBox *mass_ = nullptr;
    QSpinBox *refCycle_ = nullptr;
    QLineEdit *profileCycles_ = nullptr;
    QSpinBox *dqCycle_ = nullptr;
    QDoubleSpinBox *dqBin_ = nullptr;
    QStackedWidget *centreStack_ = nullptr;
    Plot *plot_ = nullptr;
    QTableWidget *cycles_ = nullptr;
    QLabel *verdict_ = nullptr;
    QTableWidget *values_ = nullptr;
    QTextBrowser *findings_ = nullptr;
    QPushButton *copy_ = nullptr, *export_ = nullptr;
    QLineEdit *cell_ = nullptr;
    QPushButton *measure_ = nullptr, *clear_ = nullptr, *stop_btn_ = nullptr;
    QDoubleSpinBox *capMah_ = nullptr, *cRate_ = nullptr, *vHigh_ = nullptr, *vLow_ = nullptr, *restMin_ = nullptr;
    QSpinBox *nCycles_ = nullptr;
    QListWidget *fileList_ = nullptr;
    QLabel *simBanner_ = nullptr, *statusLeft_ = nullptr, *statusRight_ = nullptr, *finish_ = nullptr;
    QList<QWidget *> scheduleWidgets_;
    QRadioButton *srcSim_ = nullptr, *srcLive_ = nullptr;
    QWidget *scheduleBox_ = nullptr, *liveBox_ = nullptr;
    QLabel *liveMode_ = nullptr, *liveSource_ = nullptr, *liveRec_ = nullptr, *liveUnknown_ = nullptr;
    QTableWidget *channels_ = nullptr;
    QAction *replayAct_ = nullptr;
};
