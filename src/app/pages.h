#pragma once
// The methods' pages: each holds its inputs (files and numbers, as numbered steps), computes its result on every
// change, and supplies the plots and the report lines.
#include "app/plot.h"
#include "core/methods.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

struct View {
    QString title;
    QVector<Plot::Series> series;
    QString xLabel, yLabel;
    bool logX = false, logY = false, equal = false;
    QString placeholder;
    double xMax = 0;   // > 0: zoom the x axis to 0..xMax
    QStringList xCategories;            // x = 0, 1, 2 ... labelled
    QStringList tableHeaders;           // not empty: this view is a table, not a plot
    QVector<QStringList> tableRows;
};

// One file input: a button that opens a file and shows its name; also accepts a dropped file.
class FileSlot : public QWidget {
    Q_OBJECT
public:
    enum Want { Impedance, Curve, Any };
    FileSlot(Want want, QWidget *parent = nullptr);
    QString path() const { return path_; }
    void setPath(const QString &p);
    void clear();
    Want want() const { return want_; }
signals:
    void changed(const QString &path);

protected:
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dropEvent(QDropEvent *e) override;

private:
    Want want_;
    QString path_;
    QPushButton *button_;
};

class Page : public QWidget {
    Q_OBJECT
public:
    explicit Page(QWidget *parent = nullptr);
    virtual QString title() const = 0;
    virtual QVector<View> views() const = 0;
    virtual QStringList inputs() const = 0;   // for the report
    virtual bool hasData() const = 0;
    virtual void clearData() = 0;
    virtual QVector<FileSlot *> slots_() const = 0;
    virtual void openFiles(const QStringList &files);   // into the inputs, in order
    echem::Result result() const { return result_; }
    QString sample() const;              // the sample's name (typed, else the first file's name)
    void setSample(const QString &name);
    virtual bool analysis() const { return true; }   // false: a calibration (no sample)
    virtual bool comparable() const { return analysis(); }   // its main result can be compared across samples
    virtual QString helpTopic() const = 0;                    // the help page for this method
    virtual void shown() {}                                   // the page comes into view
    QString loadError() const { return error_; }
public slots:
    void recompute();
signals:
    void updated();
    void helpRequested(const QString &topic);

protected:
    virtual void compute() = 0;   // sets result_
    // the form: numbered steps, each a row with a label and a field
    QFormLayout *form_;
    void step(const QString &label, QWidget *field);
    void note(const QString &text);   // a line of small text under the steps
    void sampleStep();                // step: the sample's name (for the report and the comparison)
    virtual QString firstFile() const;
    QDoubleSpinBox *number(const QString &key, double def, double lo, double hi, int decimals, const QString &suffix,
                           const QString &special = QString());
    echem::Result result_;
    QLineEdit *sample_ = nullptr;
    QString error_;
    int steps_ = 0;
};

// shared plot building
QVector<View> spectrumViews(const echem::EisData &e, const echem::KkResult &kk, const echem::Circuit *c,
                            const echem::FitResult *fit, double fmin, double fmax, const QString &tag = QString());
View curveView(const echem::Curve &c, const QString &title = QString());

QVector<Page *> makePages(QWidget *parent);
QString formatQuantity(const echem::Quantity &q);
QString formatValue(const echem::Quantity &q);   // without the unit
