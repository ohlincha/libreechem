#include "app/helpwindow.h"

#include <QFile>
#include <QHBoxLayout>
#include <QListWidget>
#include <QPointer>
#include <QTextBrowser>

namespace {
struct Topic {
    const char *id, *title;
};
const Topic topics[] = {{"index", "Getting started"},
                        {"impedance", "Impedance fit"},
                        {"drt", "Relaxation times (DRT)"},
                        {"conductivity", "Conductivity"},
                        {"arrhenius", "Conductivity vs temperature"},
                        {"macmullin", "MacMullin number"},
                        {"transference", "Transference number"},
                        {"window", "Stability window"},
                        {"cv", "Cyclic voltammetry"},
                        {"cdl", "Double-layer capacitance"},
                        {"electrontransfer", "Electron transfer rate"},
                        {"pulse", "Pulse voltammetry"},
                        {"chronoamperometry", "Chronoamperometry"},
                        {"chronocoulometry", "Chronocoulometry"},
                        {"galvanostatic", "Galvanostatic cycling"},
                        {"chargedischarge", "Charge–discharge"},
                        {"gitt", "GITT / PITT"},
                        {"corrosion", "Corrosion"},
                        {"rde", "Rotating disc"},
                        {"mottschottky", "Mott–Schottky"},
                        {"kinetics", "Charge transfer"},
                        {"cellconstant", "Cell constant"},
                        {"instrument", "Instrument check"},
                        {"references", "All references"}};
}  // namespace

HelpWindow::HelpWindow(QWidget *parent) : QWidget(parent, Qt::Window) {
    setWindowTitle(QStringLiteral("LibreEchem help"));
    auto *l = new QHBoxLayout(this);
    list_ = new QListWidget(this);
    for (const Topic &t : topics) {
        list_->addItem(QString::fromUtf8(t.title));
        ids_ << QString::fromLatin1(t.id);
    }
    list_->setFixedWidth(list_->sizeHintForColumn(0) + 2 * list_->frameWidth() + 24);
    text_ = new QTextBrowser(this);
    text_->setOpenExternalLinks(true);
    l->addWidget(list_);
    l->addWidget(text_, 1);
    connect(list_, &QListWidget::currentRowChanged, this, [this](int r) {
        if (r < 0) return;
        QFile f(QStringLiteral(":/help/%1.html").arg(ids_[r]));
        f.open(QIODevice::ReadOnly);
        text_->setHtml(QString::fromUtf8(f.readAll()));
    });
    resize(900, 700);
}

void HelpWindow::open(const QString &topic) {
    const int i = int(ids_.indexOf(topic.isEmpty() ? QStringLiteral("index") : topic));
    list_->setCurrentRow(i < 0 ? 0 : i);
}

void HelpWindow::show(const QString &topic, QWidget *parent) {
    static QPointer<HelpWindow> w;
    if (!w) w = new HelpWindow(parent);
    w->open(topic);
    w->QWidget::show();
    w->raise();
    w->activateWindow();
}
