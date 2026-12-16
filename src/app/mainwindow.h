#pragma once
// LibreEchem's window: methods on the left (with the selected method's steps), plots, the result and its findings
// in the centre.
#include <QMainWindow>
#include <QVector>
#include <memory>

class MeasureView;
class Page;
class QComboBox;
class QFrame;
class Runner;
class SetupView;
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
    MainWindow();
    void openFiles(int method, const QStringList &files);   // command line: files into the method's inputs
    bool saveReportTo(const QString &path);                 // pdf or txt by the extension
    void showTab(int i);
    void showView(int v);              // 0 Set up, 1 Measure, 2 Results
    void connectSimulator();           // for screenshots and the menu
    void startRun();
    void showResultsWhenDone() { resultsWhenDone_ = true; }

protected:
    void closeEvent(QCloseEvent *e) override;

private:
    void showPage(int i);
    void refresh();
    Page *page() const;
    QString report() const;
    bool writePdf(const QString &path) const;
    QVector<View> allViews() const;   // the page's views and, for analyses, the comparison of samples
    void saveReport();
    void addToComparison();
    void samplesDialog();
    void copyResult();
    void about();

    QListWidget *list_;
    QStackedWidget *stack_;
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
    void updateHeader();
    void runFinished(bool completed, const QString &error);
    QString dataRoot() const;
    QStackedWidget *views_;
    QVector<QPushButton *> seg_;
    SetupView *setup_;
    MeasureView *measure_;
    QComboBox *instrumentBox_;
    QPushButton *connect_;
    QLabel *pill_, *sim_, *commLeft_, *commRight_;
    std::shared_ptr<echem::Instrument> inst_;
    Runner *runner_ = nullptr;
    double speed_ = 100;
    bool resultsWhenDone_ = false;
};
