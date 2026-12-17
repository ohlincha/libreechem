#pragma once

#include "core/cycling.h"
#include "core/cycpeaks.h"
#include <QWidget>

class Plot;
class CycleRuler;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTabBar;
class QTableWidget;
class QTextBrowser;
class QTreeWidget;
class QTreeWidgetItem;

class RunView : public QWidget {
    Q_OBJECT
public:
    explicit RunView(const QString &name, QWidget *parent = nullptr);
    void setData(echem::CyclerData data, const QStringList &files, bool unfinished = false,
                 const QVector<echem::Finding> &liveFindings = {});
    void showView(int view);
    void exportExcel();

signals:
    void message(const QString &text);

private:
    void analyse();
    void redraw();
    void updateTree(const QVector<echem::CycleSteps> &rows);
    void addRecords(QTreeWidgetItem *item);
    void copyResult();
    void updateCycleRange(int first, int last);
    bool inRange(int cycle) const;

    QString name_;
    echem::CyclerData data_;
    QStringList files_;
    QVector<echem::Finding> liveFindings_;
    echem::CyclingDetail det_;
    QVector<echem::PeakTrack> tracks_;
    echem::Result result_;
    bool unfinished_ = false, massEdited_ = false, initialCycleExpanded_ = false;
    CycleRuler *ruler_ = nullptr;
    QCheckBox *follow_ = nullptr;
    QTabBar *views_ = nullptr;
    Plot *plot_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    QDoubleSpinBox *mass_ = nullptr, *dqBin_ = nullptr;
    QSpinBox *first_ = nullptr, *last_ = nullptr, *refCycle_ = nullptr, *dqCycle_ = nullptr;
    QWidget *dqSettings_ = nullptr, *refSettings_ = nullptr;
    QLabel *verdict_ = nullptr;
    QTableWidget *values_ = nullptr;
    QTextBrowser *findings_ = nullptr;
    QPushButton *copy_ = nullptr, *export_ = nullptr;
};
