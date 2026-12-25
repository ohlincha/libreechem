#pragma once

#include "cycler/livesession.h"
#include "core/checks.h"

#include <QMainWindow>
#include <QSet>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

class QAction;
class ChannelOverview;
class QLabel;
class QDoubleSpinBox;
class QFormLayout;
class QLineEdit;
class QPushButton;
class QComboBox;
class InstrumentMenu;
class QSpinBox;
class QTabWidget;
class QTimer;
class RunView;
class CyclerRemote;

class CyclerWindow : public QMainWindow {
    Q_OBJECT
public:
    CyclerWindow();
    ~CyclerWindow() override;
    void openFiles(const QStringList &paths, bool join = false);
    void startSimulation();
    void showView(int view);
    void startLive();
    void startSimulatedCycler(int channels, double speed);
    void startReplay(const QString &path, double speed);
    void startSession(const LiveSession::Options &options);
    CyclerRemote *remote() const { return remote_; }   // LibreCycler --remote

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    friend class CyclerRemote;
    CyclerRemote *remote_ = nullptr;
    QString *said_ = nullptr;   // a command runs: warnings are its answer, not a dialog
    bool quitYes_ = false;      // "quit --yes": no question
    void warn(const QString &title, const QString &text);
    class ThermoLabel *thermo_ = nullptr;
    enum class RunSource { File, Live, Replay, Simulator };
    struct LiveTab {
        RunView *view = nullptr;
        std::optional<LiveSession::TestState> state;
    };

    void buildMenus();
    QWidget *buildRight();
    void stopRun();
    void clearOverview();
    void pollRun();
    void updateButtons();
    class QTextBrowser *showHelp(const QString &page);
    void pollLive();
    bool liveRunning() const { return session_ && session_->running(); }
    void openLiveRun(const echem::BtsTestKey &key);
    void labelRuns();                    // tab titles, cell names and time left
    void nameCell(const QString &id, const QString &where, const QString &barcode);
    void refreshLiveRun(const echem::BtsTestKey &key, LiveTab &tab);
    QVector<echem::Finding> liveFindings(const LiveSession::TestSnapshot &snapshot) const;
    void sourceChanged();
    bool simulatedCell() const;
    RunSource sessionSource() const;
    void updateBanner();
    RunView *addRun(const QString &title, RunSource source = RunSource::File);
    void closeRun(int index);
    void closeLiveTabs();

    std::unique_ptr<std::thread> worker_;
    std::mutex mx_;
    echem::CyclerData live_;
    QSet<QString> plansSeen_, plansKept_;   // tests whose kept schedule was looked up, whose schedule was kept
    std::atomic_bool stop_{false}, running_{false}, finished_{false};
    QString runPath_;
    int savedCount_ = 0;
    QTimer *poll_ = nullptr;
    RunView *simulation_ = nullptr;
    std::unique_ptr<LiveSession> session_;
    std::map<echem::BtsTestKey, LiveTab> liveTabs_;
    QTimer *liveTimer_ = nullptr;
    QString pendingChannel_, sessionEmpty_;
    int requestedView_ = -1;

    QTabWidget *tabs_ = nullptr;
    ChannelOverview *overview_ = nullptr;
    QLineEdit *cell_ = nullptr;
    QPushButton *measure_ = nullptr, *clear_ = nullptr, *stop_btn_ = nullptr;
    QDoubleSpinBox *capMah_ = nullptr, *cRate_ = nullptr, *vHigh_ = nullptr, *vLow_ = nullptr, *restMin_ = nullptr;
    QSpinBox *nCycles_ = nullptr;
    QLabel *simBanner_ = nullptr, *statusLeft_ = nullptr, *statusRight_ = nullptr, *finish_ = nullptr;
    QList<QWidget *> scheduleWidgets_;
    InstrumentMenu *instrument_ = nullptr;
    QComboBox *simKind_ = nullptr, *simSpeed_ = nullptr;   // what the simulator plays
    QWidget *simBox_ = nullptr, *scheduleBox_ = nullptr, *liveBox_ = nullptr, *summaryBox_ = nullptr;
    class QLabel *summary_ = nullptr;   // the open test as a whole: verdict, key numbers, its warnings
    void updateSummary();
    QFormLayout *liveDetails_ = nullptr;
    QLabel *liveSource_ = nullptr, *liveRec_ = nullptr, *liveUnknown_ = nullptr, *liveBts_ = nullptr;
    QAction *replayAct_ = nullptr;
};
