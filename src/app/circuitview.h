#pragma once
// The equivalent circuit drawn as a schematic (CircuitDiagram) and built by clicking (CircuitBuilder).
// Both work on the circuit code the fit uses, e.g. "R0-p(R1,Q1)-Q2": '-' joins in series, p(a,b) in parallel.
#include <QDialog>
#include <QRectF>
#include <QVector>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;

// the circuit as a tree, for drawing and editing
struct CircuitPart {
    enum Type { Series, Parallel, Element } type = Element;
    QString kind;                 // the element: R, C, L, Q, W, Ws, Wo, G, T, Tb, H
    QString name;                 // as in the code, e.g. "R1"
    QVector<CircuitPart> kids;    // the members of a series or parallel group
};

// parse a circuit code (false if it isn't one); the tree is flattened (a series in a series is one series)
bool parseCircuitParts(const QString &code, CircuitPart *out);
// the code for a tree; renumber: R from 0, the other elements from 1, in reading order
QString circuitCode(const CircuitPart &root, bool renumber);

class CircuitDiagram : public QWidget {
    Q_OBJECT
public:
    explicit CircuitDiagram(QWidget *parent = nullptr, bool selectable = false);
    void setCircuit(const QString &code);   // an invalid code shows a note instead
    void setTree(const CircuitPart &root);  // an empty series shows "empty"
    QVector<int> selected() const { return sel_; }   // the path from the root; empty: the whole circuit
    void select(const QVector<int> &path);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void selectionChanged();

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;

private:
    struct Hit { QRectF r; QVector<int> path; };
    CircuitPart root_;
    bool valid_ = false;
    bool selectable_;
    QVector<int> sel_;
    QVector<Hit> hits_;
    double scale_ = 1;
};

// a dialog that builds a circuit by adding elements in series or in parallel with the part clicked
class CircuitBuilder : public QDialog {
    Q_OBJECT
public:
    explicit CircuitBuilder(const QString &code, QWidget *parent = nullptr);
    QString code() const;
    static bool edit(QWidget *parent, QString *code);   // true: accepted, *code changed

private:
    void add(bool parallel);
    void remove();
    void undo();
    void changed();
    CircuitPart root_;
    QVector<CircuitPart> history_;
    CircuitDiagram *diagram_;
    QComboBox *kind_;
    QLabel *code_;
    QPushButton *ok_, *remove_, *undo_;
};

// the row under a circuit field: the drawing and a "Build…" button that opens the builder; keeps both in step
// with the combo box. A built circuit goes into the combo as if picked or typed there (the page refits).
QWidget *circuitTools(QComboBox *combo, QWidget *parent, CircuitDiagram **diagram = nullptr);
