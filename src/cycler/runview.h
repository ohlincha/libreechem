#pragma once

#include "core/cycling.h"
#include "core/cycpeaks.h"
#include <QWidget>
#include <optional>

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
    // the cell's name: typed, else the barcode; used in every copy and export
    void setCellName(const QString &name) { cellName_ = name; }
    QString cell() const { return cellName_.value_or(data_.barcode); }
    const echem::CyclerData &data() const { return data_; }
    echem::CyclerData exportData() const;   // the data with the cell's name
    void setCyclesInTotal(bool shown, int cycles);   // for a running test whose schedule is not known; 0: unknown
    void setTimeLeft(const QString &text, const QString &tip);
    void renderFindings();
    QString summaryHtml() const { return summary_; }   // for the Summary box at the right
    enum FileKind { Record, Workbook, Summary };   // .csv, .xlsx, .md
    bool writeTo(const QString &path, QString *error, FileKind kind) const;
    void saveNative();
    void exportForAi();
    QString aiSummary() const;
    void exportExcel();

    friend class CyclerRemote;

signals:
    void cyclesInTotalTyped(int cycles);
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

    QString exportName() const;             // for a file without a path of its own
    QString name_;
    std::optional<QString> cellName_;
    QLabel *timeLeft_ = nullptr, *totalLabel_ = nullptr;
    class QLineEdit *total_ = nullptr;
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
    QComboBox *tempAgainst_ = nullptr;
    QWidget *tempSettings_ = nullptr;   // Temperature: against time or per cycle
    QWidget *dqSettings_ = nullptr, *refSettings_ = nullptr;
    QLabel *verdict_ = nullptr;
    QTableWidget *values_ = nullptr;
    QTextBrowser *findings_ = nullptr;
    QPushButton *copy_ = nullptr, *export_ = nullptr;
};
