#include "app/exportquestion.h"
#include "app/windowcommands.h"
#include "app/sispinbox.h"
#include "core/xytext.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QScrollArea>
#include <QVBoxLayout>

using namespace echem;

namespace {
struct RowWidgets {
    QString path;
    XyQuestion q;
    QComboBox *what = nullptr;       // 0 current–potential, 1 current–time, 2 potential–time (data: x*10 + y)
    QDoubleSpinBox *rate = nullptr, *current = nullptr;
};
}  // namespace

void askAboutExports(QWidget *parent, const QStringList &files) {
    QVector<RowWidgets> rows;
    for (const QString &p : files) {
        if (!isXyText(p) || hasXyAnswer(p)) continue;
        try {
            const XyQuestion q = xyQuestion(p);
            if (q.open()) rows << RowWidgets{p, q};
        } catch (const LoadError &) {   // said when it is loaded
        }
    }
    if (rows.isEmpty()) return;
    QDialog d(parent);
    d.setObjectName(QStringLiteral("exportQuestion"));
    d.setWindowTitle(QStringLiteral("Text export"));
    auto *v = new QVBoxLayout(&d);
    auto *head = new QLabel(QStringLiteral("Not stated in the file:"), &d);
    v->addWidget(head);
    auto *box = new QWidget(&d);
    auto *g = new QGridLayout(box);
    g->setContentsMargins(0, 0, 0, 0);
    g->setHorizontalSpacing(12);
    int line = 0;
    for (RowWidgets &r : rows) {
        auto *name = new QLabel(box);
        name->setText(name->fontMetrics().elidedText(QFileInfo(r.path).fileName(), Qt::ElideMiddle, 300));
        name->setToolTip(r.path);
        g->addWidget(name, line, 0);
        r.what = new QComboBox(box);
        r.what->setObjectName(QStringLiteral("exportWhat"));
        auto add = [&r](const QString &t, XyAnswer::X x, XyAnswer::Y y) {
            const bool xOk = r.q.askX || x == r.q.x;
            const bool yOk = x == XyAnswer::XPotential || r.q.askY || r.q.askX || y == r.q.y;
            if (!xOk || !yOk) return;
            r.what->addItem(t, int(x) * 10 + int(y));
            if (x == r.q.x && y == r.q.y) r.what->setCurrentIndex(r.what->count() - 1);
        };
        add(QStringLiteral("Current against potential"), XyAnswer::XPotential, XyAnswer::YCurrent);
        add(QStringLiteral("Current against time"), XyAnswer::XTime, XyAnswer::YCurrent);
        add(QStringLiteral("Potential against time"), XyAnswer::XTime, XyAnswer::YPotential);
        r.what->setEnabled(r.what->count() > 1);
        g->addWidget(r.what, line, 1);
        // named by what they hold; from the second file on with the file's place in the list
        const QString of = line ? QStringLiteral("-file%1").arg(line + 1) : QString();
        nameCommand(r.what, qPrintable(QStringLiteral("axes") + of));
        r.rate = new SiSpinBox(box);
        r.rate->setObjectName(QStringLiteral("exportRate"));
        nameCommand(r.rate, qPrintable(QStringLiteral("scan-rate") + of));
        r.rate->setRange(0, 1000000);
        r.rate->setDecimals(3);
        r.rate->setSuffix(QStringLiteral(" mV/s"));
        r.rate->setSpecialValueText(QStringLiteral("Scan rate unknown"));
        if (r.q.suggestedRate > 0) {
            r.rate->setValue(r.q.suggestedRate * 1e3);
            r.rate->setToolTip(QStringLiteral("Suggested by %1").arg(r.q.suggestedFrom));
        }
        g->addWidget(r.rate, line, 2);
        r.current = new SiSpinBox(box);
        r.current->setObjectName(QStringLiteral("exportCurrent"));
        nameCommand(r.current, qPrintable(QStringLiteral("set-current") + of));
        r.current->setRange(-100000, 100000);
        r.current->setDecimals(5);
        r.current->setSuffix(QStringLiteral(" mA"));
        r.current->setValue(0);
        r.current->setToolTip(QStringLiteral("Set current. 0: unknown."));
        g->addWidget(r.current, line, 2);
        auto *hint = new QLabel(box);
        hint->setProperty("role", "muted");
        g->addWidget(hint, line, 3);
        auto show = [r, hint] {
            const int k = r.what->currentData().toInt();
            r.rate->setVisible(k / 10 == int(XyAnswer::XPotential));
            r.current->setVisible(k % 10 == int(XyAnswer::YPotential));
            hint->setText(k / 10 == int(XyAnswer::XPotential) && r.q.suggestedRate > 0 ? QStringLiteral("from %1: check").arg(r.q.suggestedFrom)
                          : k % 10 == int(XyAnswer::YPotential)                        ? QStringLiteral("set current, 0: unknown")
                                                                                       : QString());
        };
        QObject::connect(r.what, &QComboBox::currentIndexChanged, &d, show);
        show();
        ++line;
    }
    g->setColumnStretch(1, 1);
    if (rows.size() > 12) {   // a whole folder
        auto *s = new QScrollArea(&d);
        s->setWidget(box);
        s->setWidgetResizable(true);
        s->setMinimumSize(box->sizeHint().width() + 30, 420);
        v->addWidget(s, 1);
    } else {
        v->addWidget(box);
    }
    auto *b = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    v->addWidget(b);
    QObject::connect(b, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    QObject::connect(b, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    const bool ok = d.exec() == QDialog::Accepted;
    for (const RowWidgets &r : rows) {
        XyAnswer a;   // cancelled: nothing answered, and not asked again
        if (ok) {
            const int k = r.what->currentData().toInt();
            a.x = XyAnswer::X(k / 10), a.y = XyAnswer::Y(k % 10);
            if (a.x == XyAnswer::XPotential && r.rate->value() > 0) a.scanRate = r.rate->value() * 1e-3;
            if (a.y == XyAnswer::YPotential && r.current->value() != 0) a.current = r.current->value() * 1e-3;
        }
        setXyAnswer(r.path, a);
    }
}
