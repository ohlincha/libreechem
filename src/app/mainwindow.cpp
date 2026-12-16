#include "app/mainwindow.h"

#include "app/pages.h"
#include "app/plot.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabWidget>
#include <QTextBrowser>
#include <QVBoxLayout>

using namespace echem;

namespace {
QString esc(const QString &s) { return s.toHtmlEscaped(); }
QColor levelColor(Finding::Level l) {
    switch (l) {
    case Finding::Stop: return QColor(190, 30, 30);
    case Finding::Warning: return QColor(180, 110, 0);
    case Finding::Note: return QColor(100, 100, 100);
    }
    return {};
}
}  // namespace

MainWindow::MainWindow() {
    setWindowTitle(QStringLiteral("LibreEchem"));
    // left: methods and the selected method's steps
    auto *left = new QWidget(this);
    auto *lv = new QVBoxLayout(left);
    list_ = new QListWidget(left);
    pages_ = makePages(this);
    auto header = [this](const QString &t) {
        auto *it = new QListWidgetItem(t, list_);
        QFont f = it->font();
        f.setBold(true);
        it->setFont(f);
        it->setFlags(Qt::NoItemFlags);
        rowToPage_ << -1;
    };
    header(QStringLiteral("Analysis"));
    for (int i = 0; i < pages_.size(); ++i) {
        if (i == 5) header(QStringLiteral("Calibration"));
        QString t = pages_[i]->title();
        t.remove(QStringLiteral("Calibration: "));
        new QListWidgetItem(t.left(1).toUpper() + t.mid(1), list_);
        rowToPage_ << i;
    }
    list_->setFixedHeight(list_->sizeHintForRow(0) * list_->count() + 2 * list_->frameWidth() + 4);
    lv->addWidget(list_);
    stack_ = new QStackedWidget(left);
    for (Page *p : pages_) {
        stack_->addWidget(p);
        connect(p, &Page::updated, this, [this, p] {
            if (p == page()) refresh();
        });
    }
    auto *scroll = new QScrollArea(left);
    scroll->setWidget(stack_);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    lv->addWidget(scroll, 1);
    left->setMinimumWidth(400);

    // centre: plots, result, findings
    auto *centre = new QWidget(this);
    auto *cv = new QVBoxLayout(centre);
    tabs_ = new QTabWidget(centre);
    cv->addWidget(tabs_, 3);
    auto *res = new QWidget(centre);
    auto *rv = new QVBoxLayout(res);
    rv->setContentsMargins(0, 0, 0, 0);
    auto *top = new QHBoxLayout;
    headline_ = new QLabel(res);
    QFont hf = headline_->font();
    hf.setPointSizeF(hf.pointSizeF() * 1.5);
    hf.setBold(true);
    headline_->setFont(hf);
    headline_->setTextFormat(Qt::RichText);
    headline_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    top->addWidget(headline_, 1);
    copy_ = new QPushButton(QStringLiteral("Copy result"), res);
    save_ = new QPushButton(QStringLiteral("Save report…"), res);
    clear_ = new QPushButton(QStringLiteral("Clear"), res);
    top->addWidget(copy_);
    top->addWidget(save_);
    top->addWidget(clear_);
    rv->addLayout(top);
    values_ = new QLabel(res);
    values_->setWordWrap(true);
    values_->setTextFormat(Qt::RichText);
    values_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    rv->addWidget(values_);
    findings_ = new QTextBrowser(res);
    findings_->setOpenExternalLinks(false);
    rv->addWidget(findings_, 1);
    cv->addWidget(res, 2);

    auto *split = new QSplitter(this);
    split->addWidget(left);
    split->addWidget(centre);
    split->setStretchFactor(1, 1);
    split->setChildrenCollapsible(false);
    setCentralWidget(split);

    connect(copy_, &QPushButton::clicked, this, &MainWindow::copyResult);
    connect(save_, &QPushButton::clicked, this, &MainWindow::saveReport);
    connect(clear_, &QPushButton::clicked, this, [this] { page()->clearData(); });
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < rowToPage_.size() && rowToPage_[row] >= 0) showPage(rowToPage_[row]);
    });

    auto *file = menuBar()->addMenu(QStringLiteral("&File"));
    QAction *rep = file->addAction(QStringLiteral("Save report…"), this, &MainWindow::saveReport);
    rep->setShortcut(QKeySequence::Save);
    file->addSeparator();
    file->addAction(QStringLiteral("Quit"), QKeySequence::Quit, qApp, &QApplication::quit);
    auto *help = menuBar()->addMenu(QStringLiteral("&Help"));
    help->addAction(QStringLiteral("Instructions"), this, &MainWindow::instructions);
    help->addAction(QStringLiteral("Methods and references"), this, &MainWindow::methods);
    help->addSeparator();
    help->addAction(QStringLiteral("About LibreEchem"), this, &MainWindow::about);

    for (Page *p : pages_) p->recompute();
    const int start = QSettings().value("method", 0).toInt();
    for (int r = 0; r < rowToPage_.size(); ++r)
        if (rowToPage_[r] == std::clamp(start, 0, int(pages_.size()) - 1)) list_->setCurrentRow(r);
    resize(1500, 860);
}

Page *MainWindow::page() const { return pages_.value(stack_->currentIndex()); }

void MainWindow::showPage(int i) {
    stack_->setCurrentIndex(i);
    QSettings().setValue("method", i);
    refresh();
}

void MainWindow::openFiles(int method, const QStringList &files) {
    if (method < 0 || method >= pages_.size()) return;
    for (int r = 0; r < rowToPage_.size(); ++r)
        if (rowToPage_[r] == method) list_->setCurrentRow(r);
    pages_[method]->openFiles(files);
}

void MainWindow::refresh() {
    Page *p = page();
    if (!p) return;
    // plots: reuse the widgets, one tab per view
    const QVector<View> views = p->views();
    const int current = tabs_->currentIndex();
    while (plots_.size() < views.size()) plots_ << new Plot(tabs_);
    tabs_->blockSignals(true);
    while (tabs_->count() > 0) tabs_->removeTab(0);
    for (int k = 0; k < views.size(); ++k) {
        Plot *pl = plots_[k];
        const View &v = views[k];
        pl->setSeries(v.series);
        pl->setLabels(v.xLabel, v.yLabel);
        pl->setLog(v.logX, v.logY);
        pl->setEqualScale(v.equal);
        pl->setXMax(v.xMax);
        pl->setPlaceholder(v.placeholder);
        tabs_->addTab(pl, v.title);
    }
    tabs_->setCurrentIndex(std::clamp(current, 0, int(tabs_->count()) - 1));
    tabs_->blockSignals(false);

    const Result r = p->result();
    const bool has = p->hasData();
    if (!has) {
        headline_->setText(QString());
        values_->setText(QString());
    } else if (r.values.isEmpty()) {
        headline_->setText(QStringLiteral("Incomplete"));
        values_->setText(QString());
    } else if (!r.reportable()) {
        headline_->setText(QStringLiteral("<span style='color:#be1e1e'>Not reportable</span>"));
        values_->setText(QStringLiteral("See the reasons below."));
    } else {
        const Quantity &q = r.values.first();
        headline_->setText(esc(QStringLiteral("%1 = %2").arg(q.name, formatQuantity(q))));
        QStringList rest;
        for (int k = 1; k < r.values.size(); ++k) rest << esc(QStringLiteral("%1 = %2").arg(r.values[k].name, formatQuantity(r.values[k])));
        values_->setText(rest.join(QStringLiteral(" &nbsp;·&nbsp; ")));
    }
    QString html;
    for (Finding::Level l : {Finding::Stop, Finding::Warning, Finding::Note})
        for (const Finding &f : r.findings) {
            if (f.level != l) continue;
            html += QStringLiteral("<p style='margin:0 0 6px 0'><b style='color:%1'>%2</b> %3")
                        .arg(levelColor(l).name(), esc(levelName(l)), esc(f.text));
            if (!f.advice.isEmpty()) html += QStringLiteral("<br>&nbsp;&nbsp;→ %1").arg(esc(f.advice));
            html += QStringLiteral("</p>");
        }
    if (html.isEmpty() && !has) html = QStringLiteral("<p style='color:gray'>Follow the steps on the left.</p>");
    findings_->setHtml(html);
    copy_->setEnabled(has && r.reportable());
    save_->setEnabled(has);
    clear_->setEnabled(has);
    statusBar()->showMessage(has ? p->title() : QStringLiteral("%1: no data").arg(p->title()));
}

QString MainWindow::report() const {
    const Page *p = page();
    const Result r = p->result();
    QStringList l;
    l << QStringLiteral("LibreEchem %1 — %2").arg(QApplication::applicationVersion(), p->title())
      << QStringLiteral("Date: %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))) << QString()
      << QStringLiteral("Inputs");
    for (const QString &s : p->inputs()) l << QStringLiteral("  ") + s;
    l << QString();
    if (r.reportable()) {
        l << QStringLiteral("Result");
        for (const Quantity &q : r.values) l << QStringLiteral("  %1 = %2").arg(q.name, formatQuantity(q));
    } else {
        l << QStringLiteral("Result: NOT REPORTABLE (see below)");
    }
    l << QString() << QStringLiteral("Findings");
    for (Finding::Level lv : {Finding::Stop, Finding::Warning, Finding::Note})
        for (const Finding &f : r.findings) {
            if (f.level != lv) continue;
            l << QStringLiteral("  [%1] %2").arg(levelName(lv), f.text);
            if (!f.advice.isEmpty()) l << QStringLiteral("      → %1").arg(f.advice);
        }
    return l.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

void MainWindow::saveReport() {
    if (!page()->hasData()) return;
    QSettings s;
    const QString p = QFileDialog::getSaveFileName(this, QStringLiteral("Save report"),
                                                   s.value("reportDir").toString() + QStringLiteral("/report.txt"),
                                                   QStringLiteral("Text (*.txt)"));
    if (p.isEmpty()) return;
    s.setValue("reportDir", QFileInfo(p).absolutePath());
    QSaveFile f(p);
    if (!f.open(QIODevice::WriteOnly) || f.write(report().toUtf8()) < 0 || !f.commit())
        QMessageBox::warning(this, QStringLiteral("Save report"), QStringLiteral("Could not write %1.").arg(p));
}

void MainWindow::copyResult() {
    const Result r = page()->result();
    if (!r.reportable()) return;
    QStringList l;
    for (const Quantity &q : r.values) l << QStringLiteral("%1 = %2").arg(q.name, formatQuantity(q));
    QApplication::clipboard()->setText(l.join(QLatin1Char('\n')));
    statusBar()->showMessage(QStringLiteral("Result copied"), 3000);
}

void MainWindow::instructions() {
    QMessageBox::information(
        this, QStringLiteral("Instructions"),
        QStringLiteral(
            "<p>1. Pick a method on the left.<br>2. Follow its numbered steps: open the files (Gamry .DTA or CSV; a file "
            "can also be dropped on its button) and enter the numbers.<br>3. The result and its checks update at once.</p>"
            "<p><b>Not reportable</b> means a check failed: the reasons and what to do are listed. Warnings do not block the "
            "result but belong in the lab book. Points ringed in red in the plots fail a check.</p>"
            "<p>Save report… writes the inputs, the result and every finding to a text file.</p>"));
}

void MainWindow::methods() {
    auto *b = new QTextBrowser;
    b->setAttribute(Qt::WA_DeleteOnClose);
    b->setWindowTitle(QStringLiteral("Methods and references"));
    b->resize(760, 640);
    b->setOpenExternalLinks(true);
    b->setHtml(QStringLiteral(
        "<h3>Impedance fit</h3><p>Complex non-linear least squares (Levenberg–Marquardt) on Z' and Z'' with modulus "
        "weighting; positive parameters fitted on a log scale; standard errors from the covariance matrix. Elements: R, C, "
        "L, Q (constant-phase element, Z = 1/(Q (jω)<sup>n</sup>)), W (semi-infinite Warburg), Ws and Wo (finite-length "
        "Warburg, transmissive and reflective). See M. E. Orazem, B. Tribollet, <i>Electrochemical Impedance "
        "Spectroscopy</i>, 2nd ed., Wiley, 2017.</p>"
        "<h3>Kramers–Kronig check</h3><p>Lin-KK: the spectrum is fitted with a series R, L, C and M RC elements spread over "
        "the measured frequencies; M grows until over-fitting begins (μ ≤ 0.85). Points with residuals above 2 % are "
        "flagged. M. Schönleitner, A. Weiß, E. Ivers-Tiffée, <i>Electrochim. Acta</i> 227 (2017) 127.</p>"
        "<h3>Cable limits</h3><p>Points where |Z| exceeds a tenth of 1/(2πf·20 pF) are flagged: there the cables' and cell "
        "holder's capacitance carries a large share of the current.</p>"
        "<h3>Conductivity and cell constant</h3><p>The bulk resistance is read where −Z'' crosses zero at high "
        "frequency (or at the point nearest the axis). σ = L/(R·A), or σ = K/R with the cell constant K = σ<sub>std</sub>·R "
        "from a KCl standard. KCl values from ASTM D1125 (G. Jones, B. C. Bradshaw, <i>J. Am. Chem. Soc.</i> 55 (1933) "
        "1780), interpolated in temperature between 0, 18 and 25 °C.</p>"
        "<h3>MacMullin number</h3><p>N<sub>M</sub> = σ<sub>electrolyte</sub>/σ<sub>separator</sub>. With stacks of several "
        "layers the slope of R against the number of layers gives the resistance of one layer without the contacts. R. B. "
        "MacMullin, G. A. Muccini, <i>AIChE J.</i> 2 (1956) 393; F. Lagadec, R. Zahn, V. Wood, <i>Nat. Energy</i> 4 "
        "(2019) 16.</p>"
        "<h3>Transference number (Bruce–Vincent)</h3><p>t<sub>+</sub> = I<sub>ss</sub>(ΔV − I<sub>0</sub>R<sub>0</sub>) / "
        "(I<sub>0</sub>(ΔV − I<sub>ss</sub>R<sub>ss</sub>)), with R<sub>0</sub>, R<sub>ss</sub> the interfacial resistances "
        "before and after polarisation (from fits of the first arc) and I<sub>0</sub> = ΔV/(R<sub>b</sub>+R<sub>0</sub>) by "
        "default. The steady state is judged by fitting I = a + b·e<sup>−t/τ</sup> to the second half of the run. J. Evans, "
        "C. A. Vincent, P. G. Bruce, <i>Polymer</i> 28 (1987) 2324. The value assumes an ideal electrolyte and is "
        "dominated by the interface when R<sub>i</sub> ≫ R<sub>b</sub>: H. K. Bergstrom, K. D. Fong, B. D. McCloskey, "
        "<i>J. Electrochem. Soc.</i> 168 (2021) 060543.</p>"
        "<h3>Stability window</h3><p>The limit is the potential where the current density first exceeds the threshold "
        "(0.01 mA/cm² by default) for three points in a row. Faster scans move it to higher voltages; state the scan rate "
        "and the threshold with the value.</p>"
        "<h3>Instrument check</h3><p>On a resistor measured with a multimeter: the resistance per current range from V/I "
        "(DC), and the frequency up to which |Z| and the phase stay within tolerance (AC).</p>"));
    b->show();
}

void MainWindow::about() {
    QMessageBox::about(this, QStringLiteral("About LibreEchem"),
                       QStringLiteral("<h3>LibreEchem %1</h3><p>Analysis of electrochemical measurements, with checks that "
                                      "say when a result should not be reported.</p>"
                                      "<p>C. André Ohlin, Umeå University</p>"
                                      "<p>MIT licence · <a href=\"https://github.com/ohlincha/libreechem\">github.com/ohlincha/libreechem</a></p>")
                           .arg(QApplication::applicationVersion()));
}
