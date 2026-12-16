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
class QTextBrowser;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow();
    void openFiles(int method, const QStringList &files);   // command line: files into the method's inputs

private:
    void showPage(int i);
    void refresh();
    Page *page() const;
    QString report() const;
    void saveReport();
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
    QLabel *headline_, *values_;
    QTextBrowser *findings_;
    QPushButton *copy_, *save_, *clear_;
};
