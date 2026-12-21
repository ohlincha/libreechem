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
class QComboBox;
class QTabBar;
class QTableWidget;
class QTextBrowser;
class QTreeWidget;
class QTreeWidgetItem;

class RunView : public QWidget {
    Q_OBJECT
public:
    explicit RunView(const QString &name, bool live = false, QWidget *parent = nullptr);
    void setData(echem::CyclerData data, const QStringList &files, bool unfinished = false,
                 const QVector<echem::Finding> &liveFindings = {});
    void showView(int view);
    void renderFindings();
    QString summaryHtml() const { return summary_; }   // for the Summary box at the right
    void saveNative();
    void exportForAi();
    QString aiSummary() const;
    void exportExcel();

signals:
    void message(const QString &text);
    void summaryChanged();

private:
    void analyse();
    void redraw();
    void updateTree(const QVector<echem::CycleSteps> &rows);
    void updateRecords(QTreeWidgetItem *item, int previousFirst);
    void addRecords(QTreeWidgetItem *item);
    void copyResult();
    void updateCycleRange(int first, int last);
    void updateCycleControls();
    void updateCycleRange();
    bool inRange(int cycle) const;

    QString name_;
    echem::CyclerData data_;
    echem::CyclerData treeData_;
    double treeMassG_ = 0;
    QStringList files_;
    QVector<echem::Finding> liveFindings_;
    echem::CyclingDetail det_;
    QVector<echem::PeakTrack> tracks_;
    echem::Result result_;
    QString summary_;
    class QStackedWidget *tabSettings_ = nullptr;
    bool unfinished_ = false, massEdited_ = false, initialCycleExpanded_ = false;
    bool manualRange_ = false, dqCycleEdited_ = false;
    int firstCycle_ = 0, lastCycle_ = 0, manualFirst_ = 0, manualLast_ = 0;
    bool hasCycles_ = false;
    CycleRuler *ruler_ = nullptr;
    QCheckBox *follow_ = nullptr;
    QTabBar *views_ = nullptr;
    Plot *plot_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    QDoubleSpinBox *mass_ = nullptr, *dqBin_ = nullptr;
    QSpinBox *first_ = nullptr, *last_ = nullptr, *dqCycle_ = nullptr;
    QComboBox *refCycle_ = nullptr;   // After formation (resolved cycle shown) / First cycle / a typed cycle number
    bool refSync_ = false;   // the next analysis sets the box even while it has the focus
    int refValue() const, refValueFirst() const;
    int refMode_ = 0;   // 0 after formation, -1 first cycle, >0 the cycle typed
    QWidget *dqSettings_ = nullptr, *refSettings_ = nullptr;
    QLabel *verdict_ = nullptr;
    QTableWidget *values_ = nullptr;
    QTextBrowser *findings_ = nullptr;
    QPushButton *copy_ = nullptr, *export_ = nullptr;
};
