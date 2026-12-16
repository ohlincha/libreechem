// The window: a list of Gamry data files, where to put the converted files, Excel and/or CSV, Convert.
#pragma once

#include "core/convert.h"

#include <QMainWindow>
#include <atomic>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QThread;
class QTreeWidget;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow();
    ~MainWindow() override;
    void addPaths(const QStringList &paths);

protected:
    void closeEvent(QCloseEvent *e) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dropEvent(QDropEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    struct Item {
        QString path;
        QStringList tables;   // its CSV table names
        bool convertible = false;
    };
    QVector<Item> items_;
    bool busy_ = false;
    bool closing_ = false;
    std::atomic<bool> stop_{false};
    QThread *worker_ = nullptr;
    QString lastOut_;
    int done_ = 0, written_ = 0, skipped_ = 0, failed_ = 0;

    QTreeWidget *tree_;
    QLabel *empty_;
    QAction *addFilesAct_, *addFolderAct_;
    QPushButton *addFiles_, *addFolder_, *clear_, *choose_, *convert_, *open_;
    QRadioButton *beside_, *inFolder_;
    QLineEdit *folder_;
    QCheckBox *xlsx_, *csv_;
    QComboBox *style_;
    QProgressBar *progress_;
    QLabel *status_;

    void addFiles();
    void addFolder();
    void chooseFolder();
    void removeSelected();
    void clearList();
    void relabel();
    void updateState();
    void start();
    void rowDone(int i, const echem::Result &r, const QString &folder);
    void allDone();
    void about();
    void saveSettings();
    QString lastDir() const;
};
