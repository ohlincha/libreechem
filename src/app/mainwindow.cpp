#include "app/mainwindow.h"

#include "app/pages.h"
#include "app/plot.h"
#include "app/samples.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFileDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHeaderView>
#include <QPageLayout>
#include <QPainter>
#include <QPdfWriter>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableWidget>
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
    compare_ = new QPushButton(QStringLiteral("Add to comparison"), res);
    compare_->setToolTip(QStringLiteral("Keep this result to compare samples (File → Samples…)"));
    copy_ = new QPushButton(QStringLiteral("Copy result"), res);
    save_ = new QPushButton(QStringLiteral("Save report…"), res);
    clear_ = new QPushButton(QStringLiteral("Clear"), res);
    top->addWidget(compare_);
    top->addWidget(copy_);
    top->addWidget(save_);
    top->addWidget(clear_);
    rv->addLayout(top);
    auto *row = new QHBoxLayout;
    results_ = new QTableWidget(0, 2, res);
    results_->setHorizontalHeaderLabels({QStringLiteral("Quantity"), QStringLiteral("Value")});
    results_->verticalHeader()->hide();
    results_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    results_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    results_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    results_->setSelectionMode(QAbstractItemView::ContiguousSelection);
    results_->setFocusPolicy(Qt::NoFocus);
    row->addWidget(results_, 1);
    findings_ = new QTextBrowser(res);
    findings_->setOpenExternalLinks(false);
    row->addWidget(findings_, 1);
    rv->addLayout(row, 1);
    cv->addWidget(res, 2);

    auto *split = new QSplitter(this);
    split->addWidget(left);
    split->addWidget(centre);
    split->setStretchFactor(1, 1);
    split->setChildrenCollapsible(false);
    setCentralWidget(split);

    connect(compare_, &QPushButton::clicked, this, &MainWindow::addToComparison);
    connect(copy_, &QPushButton::clicked, this, &MainWindow::copyResult);
    connect(save_, &QPushButton::clicked, this, &MainWindow::saveReport);
    connect(clear_, &QPushButton::clicked, this, [this] { page()->clearData(); });
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < rowToPage_.size() && rowToPage_[row] >= 0) showPage(rowToPage_[row]);
    });

    auto *file = menuBar()->addMenu(QStringLiteral("&File"));
    QAction *rep = file->addAction(QStringLiteral("Save report…"), this, &MainWindow::saveReport);
    rep->setShortcut(QKeySequence::Save);
    file->addAction(QStringLiteral("Samples…"), this, &MainWindow::samplesDialog);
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
    // plots and tables: reuse the widgets, one tab per view
    const QVector<View> views = allViews();
    const int current = tabs_->currentIndex();
    tabs_->blockSignals(true);
    while (tabs_->count() > 0) tabs_->removeTab(0);
    int np = 0, nt = 0;
    for (const View &v : views) {
        if (!v.tableHeaders.isEmpty()) {
            if (nt == tables_.size()) {
                auto *t = new QTableWidget(tabs_);
                t->verticalHeader()->hide();
                t->setEditTriggers(QAbstractItemView::NoEditTriggers);
                t->setSelectionMode(QAbstractItemView::ContiguousSelection);
                tables_ << t;
            }
            QTableWidget *t = tables_[nt++];
            t->clear();
            t->setColumnCount(int(v.tableHeaders.size()));
            t->setHorizontalHeaderLabels(v.tableHeaders);
            t->setRowCount(int(v.tableRows.size()));
            for (int i = 0; i < v.tableRows.size(); ++i)
                for (int j = 0; j < v.tableRows[i].size() && j < v.tableHeaders.size(); ++j)
                    t->setItem(i, j, new QTableWidgetItem(v.tableRows[i][j]));
            t->resizeColumnsToContents();
            t->horizontalHeader()->setStretchLastSection(true);
            tabs_->addTab(t, v.title);
            continue;
        }
        if (np == plots_.size()) plots_ << new Plot(tabs_);
        Plot *pl = plots_[np++];
        pl->setSeries(v.series);
        pl->setLabels(v.xLabel, v.yLabel);
        pl->setLog(v.logX, v.logY);
        pl->setEqualScale(v.equal);
        pl->setXMax(v.xMax);
        pl->setXCategories(v.xCategories);
        pl->setPlaceholder(v.placeholder);
        tabs_->addTab(pl, v.title);
    }
    tabs_->setCurrentIndex(std::clamp(current, 0, int(tabs_->count()) - 1));
    tabs_->blockSignals(false);

    const Result r = p->result();
    const bool has = p->hasData();
    results_->setRowCount(0);
    if (!has) {
        headline_->setText(QString());
    } else if (r.values.isEmpty()) {
        headline_->setText(QStringLiteral("Incomplete"));
    } else if (!r.reportable()) {
        headline_->setText(QStringLiteral("<span style='color:#be1e1e'>Not reportable</span> "
                                          "<span style='font-weight:normal;font-size:small'>— the reasons are listed</span>"));
    } else {
        const Quantity &q = r.values.first();
        const QString who = p->sample().isEmpty() ? QString() : QStringLiteral(" <span style='font-weight:normal'>(%1)</span>").arg(esc(p->sample()));
        headline_->setText(esc(QStringLiteral("%1 = %2").arg(q.name, formatQuantity(q))) + who);
        results_->setRowCount(int(r.values.size()));
        for (int k = 0; k < r.values.size(); ++k) {
            results_->setItem(k, 0, new QTableWidgetItem(r.values[k].name));
            auto *it = new QTableWidgetItem(formatQuantity(r.values[k]));
            it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            results_->setItem(k, 1, it);
        }
        results_->resizeColumnToContents(1);
    }
    results_->setVisible(has && r.reportable());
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
    compare_->setVisible(p->comparable());
    compare_->setEnabled(has && r.reportable());
    save_->setEnabled(has);
    clear_->setEnabled(has);
    statusBar()->showMessage(has ? p->title() : QStringLiteral("%1: no data").arg(p->title()));
}

QString MainWindow::report() const {
    const Page *p = page();
    const Result r = p->result();
    QStringList l;
    l << QStringLiteral("LibreEchem %1 — %2").arg(QApplication::applicationVersion(), p->title())
      << QStringLiteral("Date: %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    if (p->analysis() && !p->sample().isEmpty()) l << QStringLiteral("Sample: %1").arg(p->sample());
    l << QString() << QStringLiteral("Inputs");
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
    QString name = page()->sample();
    name.replace(QRegularExpression(QStringLiteral("[^\\w\\-. ]")), QStringLiteral("_"));
    if (name.isEmpty()) name = QStringLiteral("report");
    QString filter;
    const QString p = QFileDialog::getSaveFileName(this, QStringLiteral("Save report"),
                                                   s.value("reportDir").toString() + QLatin1Char('/') + name + QStringLiteral(".pdf"),
                                                   QStringLiteral("PDF with the plots (*.pdf);;Text (*.txt)"), &filter);
    if (p.isEmpty()) return;
    s.setValue("reportDir", QFileInfo(p).absolutePath());
    QString target = p;
    const bool txt = p.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive) || filter.startsWith(QLatin1String("Text"));
    if (!txt && !p.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) target += QStringLiteral(".pdf");
    if (txt && !p.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive)) target += QStringLiteral(".txt");
    const bool ok = saveReportTo(target);
    if (!ok) QMessageBox::warning(this, QStringLiteral("Save report"), QStringLiteral("Could not write %1.").arg(p));
    else statusBar()->showMessage(QStringLiteral("Report saved: %1").arg(p), 5000);
}

QVector<View> MainWindow::allViews() const {
    const Page *p = page();
    QVector<View> v = p->views();
    if (!p->comparable()) return v;
    const QVector<SavedResult> saved = SampleStore::instance().forMethod(p->title());
    if (saved.isEmpty()) return v;
    const SavedResult &f = saved.first();
    View c{QStringLiteral("Samples (%1)").arg(saved.size()), {}, QString(),
           f.unit.isEmpty() ? f.quantity : QStringLiteral("%1 (%2)").arg(f.quantity, f.unit), false, false, false, {}};
    Plot::Series pts{{}, QColor(31, 102, 180), false, true, QStringLiteral("Saved (± standard uncertainty)"), {}, {}};
    pts.size = 5;
    for (int k = 0; k < saved.size(); ++k) {
        pts.pts << QPointF(k, saved[k].value);
        pts.yErr << saved[k].error;
        c.xCategories << saved[k].sample;
    }
    c.series << pts;
    bool positive = true;
    for (const SavedResult &x : saved) positive &= x.value > 0;
    if (positive) c.series << Plot::Series{{QPointF(0, 0)}, QColor(), false, false, QString(), {}, {}};   // from 0
    // this measurement, if it is not saved yet
    const Result r = p->result();
    bool in = false;
    for (const SavedResult &x : saved) in |= x.sample == p->sample();
    if (p->hasData() && r.reportable() && !in && r.values.first().name == f.quantity) {
        Plot::Series now{{QPointF(saved.size(), r.values.first().value)}, QColor(220, 110, 20), false, true,
                         QStringLiteral("This measurement (not added)"), {}, {}};
        now.ring = true;
        now.size = 6;
        now.yErr = {r.values.first().error};
        c.series << now;
        c.xCategories << (p->sample().isEmpty() ? QStringLiteral("this") : p->sample());
    }
    v << c;
    return v;
}

bool MainWindow::saveReportTo(const QString &path) {
    if (path.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive)) {
        QSaveFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(report().toUtf8()) >= 0 && f.commit();
    }
    return writePdf(path);
}

void MainWindow::showTab(int i) { tabs_->setCurrentIndex(i); }

void MainWindow::addToComparison() {
    Page *p = page();
    const Result r = p->result();
    if (!r.reportable()) return;
    SavedResult s;
    s.method = p->title();
    s.sample = p->sample().isEmpty() ? QStringLiteral("Sample %1").arg(SampleStore::instance().forMethod(s.method).size() + 1) : p->sample();
    s.quantity = r.values.first().name;
    s.unit = r.values.first().unit;
    s.value = r.values.first().value;
    s.error = r.values.first().error;
    s.date = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    s.files = p->inputs();
    SampleStore::instance().add(s);
    statusBar()->showMessage(QStringLiteral("Added to the comparison: %1").arg(s.sample), 4000);
    refresh();
    for (int k = 0; k < tabs_->count(); ++k)
        if (tabs_->tabText(k).startsWith(QLatin1String("Samples"))) tabs_->setCurrentIndex(k);
}

void MainWindow::samplesDialog() {
    QDialog d(this);
    d.setWindowTitle(QStringLiteral("Samples"));
    d.resize(820, 420);
    auto *v = new QVBoxLayout(&d);
    auto *t = new QTableWidget(&d);
    t->setColumnCount(5);
    t->setHorizontalHeaderLabels({QStringLiteral("Method"), QStringLiteral("Sample"), QStringLiteral("Quantity"),
                                  QStringLiteral("Value"), QStringLiteral("Date")});
    t->verticalHeader()->hide();
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    auto fill = [t] {
        const auto &all = SampleStore::instance().all();
        t->setRowCount(int(all.size()));
        for (int k = 0; k < all.size(); ++k) {
            const SavedResult &r = all[k];
            const QStringList c{r.method, r.sample, r.quantity, formatQuantity(Quantity{r.quantity, r.unit, r.value, r.error}), r.date};
            for (int j = 0; j < c.size(); ++j) {
                auto *it = new QTableWidgetItem(c[j]);
                it->setToolTip(r.files.join(QLatin1Char('\n')));
                t->setItem(k, j, it);
            }
        }
        t->resizeColumnsToContents();
        t->horizontalHeader()->setStretchLastSection(true);
    };
    fill();
    v->addWidget(t, 1);
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Close, &d);
    QPushButton *rm = bb->addButton(QStringLiteral("Remove"), QDialogButtonBox::ActionRole);
    QPushButton *ex = bb->addButton(QStringLiteral("Export CSV…"), QDialogButtonBox::ActionRole);
    rm->setEnabled(false);
    connect(t, &QTableWidget::itemSelectionChanged, &d, [t, rm] { rm->setEnabled(!t->selectedItems().isEmpty()); });
    connect(rm, &QPushButton::clicked, &d, [t, fill] {
        QList<int> rows;
        for (const QModelIndex &i : t->selectionModel()->selectedRows()) rows << i.row();
        std::sort(rows.begin(), rows.end(), std::greater<int>());
        for (int r : rows) SampleStore::instance().remove(r);
        fill();
    });
    connect(ex, &QPushButton::clicked, &d, [&d] {
        QSettings s;
        const QString p = QFileDialog::getSaveFileName(&d, QStringLiteral("Export CSV"), s.value("reportDir").toString() + QStringLiteral("/samples.csv"),
                                                       QStringLiteral("CSV (*.csv)"));
        if (p.isEmpty()) return;
        if (!SampleStore::instance().exportCsv(p)) QMessageBox::warning(&d, QStringLiteral("Export CSV"), QStringLiteral("Could not write %1.").arg(p));
    });
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    v->addWidget(bb);
    d.exec();
    refresh();
}

bool MainWindow::writePdf(const QString &path) const {
    const Page *p = page();
    const Result r = p->result();
    QPdfWriter w(path);
    w.setPageSize(QPageSize(QPageSize::A4));
    w.setPageMargins(QMarginsF(16, 14, 16, 14), QPageLayout::Millimeter);
    w.setResolution(300);
    w.setTitle(QStringLiteral("%1 — %2").arg(p->title(), p->sample()));
    w.setCreator(QStringLiteral("LibreEchem %1").arg(QApplication::applicationVersion()));
    QPainter g;
    if (!g.begin(&w)) return false;
    const double W = w.width(), H = w.height(), pt = w.resolution() / 72.0;
    double y = 0;
    auto font = [&](double size, bool bold = false) {
        QFont f(QStringLiteral("Sans Serif"));
        f.setPointSizeF(size);
        f.setBold(bold);
        g.setFont(f);
    };
    auto need = [&](double h) {
        if (y + h > H) {
            w.newPage();
            y = 0;
        }
    };
    auto text = [&](const QString &s, double size, bool bold = false, const QColor &c = Qt::black, double indent = 0) {
        font(size, bold);
        g.setPen(c);
        const QRectF br = g.boundingRect(QRectF(indent, 0, W - indent, 1e6), Qt::TextWordWrap, s);
        need(br.height());
        g.drawText(QRectF(indent, y, W - indent, br.height()), Qt::TextWordWrap, s);
        y += br.height() + 2 * pt;
    };
    text(QStringLiteral("%1%2").arg(p->title(), p->sample().isEmpty() || !p->analysis() ? QString() : QStringLiteral(": ") + p->sample()), 16, true);
    text(QStringLiteral("LibreEchem %1 · %2").arg(QApplication::applicationVersion(),
                                                   QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))),
         9, false, Qt::darkGray);
    y += 6 * pt;
    if (r.reportable()) {
        const Quantity &q = r.values.first();
        text(QStringLiteral("%1 = %2").arg(q.name, formatQuantity(q)), 14, true);
        font(10);
        const double rowH = g.fontMetrics().height() * 1.3;
        for (int k = 1; k < r.values.size(); ++k) {
            need(rowH);
            g.setPen(Qt::black);
            g.drawText(QRectF(0, y, W * 0.55, rowH), Qt::AlignVCenter, r.values[k].name);
            g.drawText(QRectF(W * 0.55, y, W * 0.45, rowH), Qt::AlignVCenter, formatQuantity(r.values[k]));
            y += rowH;
        }
        text(QStringLiteral("± = standard uncertainty (k = 1)."), 8, false, Qt::darkGray);
    } else {
        text(QStringLiteral("NOT REPORTABLE: see the findings."), 14, true, QColor(190, 30, 30));
    }
    y += 6 * pt;
    // plots, two per page width at A4: one per row, 16:9
    QPalette light;
    light.setColor(QPalette::Base, Qt::white);
    light.setColor(QPalette::Text, Qt::black);
    for (const View &v : allViews()) {
        bool any = false;
        for (const auto &s : v.series) any |= !s.pts.isEmpty();
        if (!v.tableHeaders.isEmpty()) {
            if (v.tableRows.isEmpty()) continue;
            font(9);
            const double rowH = g.fontMetrics().height() * 1.3, cw = W / v.tableHeaders.size();
            need(rowH * std::min<qsizetype>(v.tableRows.size() + 1, 4) + 30 * pt);   // title and header with rows
            text(v.title, 11, true);
            auto row = [&](const QStringList &c, bool bold) {
                need(rowH);
                font(9, bold);
                g.setPen(Qt::black);
                for (int j = 0; j < c.size(); ++j)
                    g.drawText(QRectF(j * cw, y, cw - 4 * pt, rowH), Qt::AlignVCenter,
                               g.fontMetrics().elidedText(c[j], Qt::ElideMiddle, int(cw - 4 * pt)));
                y += rowH;
            };
            row(v.tableHeaders, true);
            for (const QStringList &c : v.tableRows) row(c, false);
            y += 6 * pt;
            continue;
        }
        if (!any) continue;
        Plot pl;
        pl.setPalette(light);
        pl.setSeries(v.series);
        pl.setLabels(v.xLabel, v.yLabel);
        pl.setLog(v.logX, v.logY);
        pl.setEqualScale(v.equal);
        pl.setXMax(v.xMax);
        pl.setXCategories(v.xCategories);
        pl.resize(720, 370);
        const double h = W * 370.0 / 720.0;
        need(h + 30 * pt);
        text(v.title, 11, true);
        g.save();
        g.translate(0, y);
        g.scale(W / 720.0, W / 720.0);
        pl.render(&g, QPoint(), QRegion(), QWidget::DrawChildren);
        g.restore();
        y += h + 8 * pt;
    }
    text(QStringLiteral("Findings"), 11, true);
    for (Finding::Level lv : {Finding::Stop, Finding::Warning, Finding::Note})
        for (const Finding &f : r.findings) {
            if (f.level != lv) continue;
            text(QStringLiteral("%1: %2").arg(levelName(lv), f.text), 9, false, lv == Finding::Note ? Qt::black : levelColor(lv));
            if (!f.advice.isEmpty()) text(QStringLiteral("→ %1").arg(f.advice), 9, false, Qt::darkGray, 12 * pt);
        }
    y += 6 * pt;
    text(QStringLiteral("Inputs"), 11, true);
    for (const QString &s : p->inputs()) text(s, 9);
    return g.end();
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
            "<p>± is the standard uncertainty: the scatter of the data together with the uncertainties you enter (thickness, "
            "conductivity); the findings say which part dominates.</p>"
            "<p><b>Add to comparison</b> keeps the result under the sample's name; the Samples tab plots all samples of that "
            "method side by side, and File → Samples… lists, removes and exports them (CSV).</p>"
            "<p>Save report… writes a PDF with the result, the plots, the findings and the inputs (or a text file).</p>"));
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
