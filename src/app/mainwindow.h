#pragma once
// LibreEchem's window: methods on the left (with the selected method's steps), plots, the result and its findings
// in the centre.
#include <QMainWindow>
#include <QVector>

class Page;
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
    void instructions();
    void methods();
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
};
