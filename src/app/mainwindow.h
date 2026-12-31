#pragma once
#include <functional>
// LibreEchem's window: methods on the left (with the selected method's steps), plots, the result and its findings
// in the centre.
#include <QMainWindow>
#include <QVector>
#include <memory>

class MeasureView;
class Page;
class QComboBox;
class InstrumentMenu;
class QFrame;
class Runner;
class SetupView;
#include "core/arrhenius.h"
namespace echem { class Instrument; }
class Plot;
class QLabel;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
struct View;
class QTextBrowser;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    // screenshots: the calibration dialog, on the simulator unless mode is none; run: started
    void showCalibration(const QString &mode);
    MainWindow();
    void openFiles(int method, const QStringList &files);   // command line: files into the method's inputs
    // File > Open: a run of ours (its cell.json, or one of the files it analysed) into its method as just measured; other
    // files into the method shown if it takes them, else into the method for their kind
    void openAny(const QStringList &files);
    bool saveReportTo(const QString &path);                 // pdf or txt by the extension
    void showTab(int i);
    void showView(int v);              // 0 Set up, 1 Measure, 2 Results
    void disconnectInstrument();
    void connectSimulator();           // the simulator, chosen and connected
    void useInstrument(std::shared_ptr<echem::Instrument> i);   // connected already (tests: a stand-in)
    void stopAndWait();                // before the program ends in any way: the run and a calibration stopped, cell off
    QString setSimulator(bool on);     // the instrument menu: Simulator (on) or Gamry 1010E (off); the reason when refused
    bool simulator() const;
    void startRun();
    void selectSetup(int entry);       // the Set up view's method (methodEntries() order)
    void showResultsWhenDone() { resultsWhenDone_ = true; }
    class RemoteControl *remote() const { return remote_; }   // commands from outside (listens from the start)

protected:
    void closeEvent(QCloseEvent *e) override;

private:
    class ThermoLabel *thermo_ = nullptr;
    class RemoteControl *remote_ = nullptr;
    QString busy() const;   // why the instrument cannot change now (a run, an open calibration); empty when it can
    void showPage(int i);
    void refresh();
    Page *page() const;
    QString report() const;
    bool writePdf(const QString &path) const;
    QVector<echem::TemperatureCurve> temperatures() const;   // logged in the shown method's files
    QVector<QPair<QString, QString>> temperatureRows() const;   // their numbers beside the result
    QVector<View> methodViews() const;
    // methodViews() and, with temperatures in the files, their plot
    QVector<View> allViews() const;   // the page's views and, for analyses, the comparison of samples
    void saveReport();
    void openDialog();
    bool openRun(const QStringList &files);
    void addToComparison();
    void samplesDialog();
    void copyResult();
    void about();

    QListWidget *list_;
    QStackedWidget *stack_;
    QWidget *stepsBox_ = nullptr;
    QVector<Page *> pages_;
    QVector<int> rowToPage_;
    QTabWidget *tabs_;
    QVector<Plot *> plots_;
    QVector<QTableWidget *> tables_;
    QLabel *headline_;
    QTableWidget *results_;
    QTextBrowser *findings_;
    QPushButton *compare_, *copy_, *save_, *clear_;

    // acquisition
    void resizeEvent(QResizeEvent *e) override;
    void changeEvent(QEvent *e) override;   // the theme changed: the drawn dot of the button
    void updateHeader();
    void runFinished(bool completed, const QString &error);
    QString dataRoot() const;
    QStackedWidget *views_;
    QVector<QPushButton *> seg_;
    SetupView *setup_;
    MeasureView *measure_;
    InstrumentMenu *instrumentBox_;
    bool usbFound_ = false;
    int usbMissing_ = 0;      // connected, but not on USB at this many checks in a row
    std::function<void()> check_;   // looks for the 1010E (sets usbFound_)   // the 1010E plugged in and on (checked every 3 s while not connected)
    QPushButton *connect_ = nullptr;
    QLabel *cellNote_ = nullptr;   // the last session ended without cell off
    QLabel *pill_, *sim_, *commLeft_, *commRight_;
    std::shared_ptr<echem::Instrument> inst_;
    Runner *runner_ = nullptr;
    double speed_ = 100;
    bool resultsWhenDone_ = false;
    class QPlainTextEdit *comms_ = nullptr;   // the comms bar at the bottom
    qint64 commsSeq_ = 0;
};
