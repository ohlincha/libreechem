#include "cycler/cyclerwindow.h"

#include "app/format.h"
#include "app/plot.h"
#include "app/theme.h"
#include "core/cycfile.h"
#include "core/cyclesim.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>

using namespace echem;

namespace {
enum View { VCapacity, VEfficiency, VFade, VResistance, VProfiles, VDqdv, VPeaks, VTime, VCycles };
const char *kViewNames[] = {"Capacity", "Efficiency", "Fade fit", "Resistance", "Voltage profiles", "dQ/dV", "dQ/dV peaks", "Voltage and current", "Cycles table"};

QLabel *section(const QString &t, QWidget *p) {
    auto *l = new QLabel(t.toUpper(), p);
    l->setProperty("role", "section");
    return l;
}
QDoubleSpinBox *dspin(QWidget *p, double lo, double hi, double v, int dec, const QString &suffix, double step = 1) {
    auto *s = new QDoubleSpinBox(p);
    s->setRange(lo, hi);
    s->setDecimals(dec);
    s->setValue(v);
    s->setSuffix(suffix);
    s->setSingleStep(step);
    s->setKeyboardTracking(false);
    return s;
}
QString esc(const QString &s) { return s.toHtmlEscaped(); }
// "1, 2, 10" or "1-5" or "every 10": the cycles asked for, among those present
QVector<int> parseCycles(const QString &text, const QVector<int> &present) {
    QVector<int> out;
    const QString t = text.trimmed().toLower();
    const QRegularExpressionMatch every = QRegularExpression(QStringLiteral("^every\\s+(\\d+)$")).match(t);
    if (every.hasMatch()) {
        const int n = std::max(1, every.captured(1).toInt());
        for (int c : present)
            if (c == present.first() || (c % n) == 0) out << c;
        return out;
    }
    for (const QString &part : t.split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts)) {
        const QStringList ab = part.split(QLatin1Char('-'));
        const int a = ab[0].toInt(), b = ab.size() > 1 ? ab[1].toInt() : a;
        for (int c : present)
            if (c >= a && c <= b && !out.contains(c)) out << c;
    }
    return out;
}
}  // namespace

CyclerWindow::CyclerWindow() {
    setWindowTitle(QStringLiteral("LibreCycler"));
    resize(1536, 820);
    auto *root = new QWidget(this);
    root->setObjectName(QStringLiteral("root"));
    auto *rl = new QVBoxLayout(root);
    rl->setContentsMargins(0, 0, 0, 0);
    rl->setSpacing(0);

    auto *bar = new QFrame(root);
    bar->setObjectName(QStringLiteral("header"));
    auto *hl = new QHBoxLayout(bar);
    hl->setContentsMargins(16, 8, 16, 8);
    hl->setSpacing(10);
    auto *logo = new QLabel(bar);
    logo->setPixmap(QPixmap(QStringLiteral(":/icon.png")).scaled(28, 28, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    auto *brand = new QLabel(QStringLiteral("LibreCycler"), bar);
    brand->setProperty("role", "brand");
    simBanner_ = new QLabel(QStringLiteral("SIMULATOR"), bar);
    simBanner_->setObjectName(QStringLiteral("simBanner"));
    simBanner_->hide();
    hl->addWidget(logo);
    hl->addWidget(brand);
    hl->addSpacing(10);
    hl->addWidget(simBanner_);
    hl->addStretch(1);
    rl->addWidget(bar);

    auto *split = new QSplitter(root);
    split->addWidget(buildLeft());
    split->addWidget(buildCentre());
    split->addWidget(buildRight());
    split->setStretchFactor(1, 1);
    split->setChildrenCollapsible(false);
    auto *body = new QWidget(root);
    auto *bl = new QVBoxLayout(body);
    bl->setContentsMargins(8, 8, 8, 0);
    bl->addWidget(split);
    rl->addWidget(body, 1);
    setCentralWidget(root);

    statusLeft_ = new QLabel(this);
    statusRight_ = new QLabel(this);
    statusBar()->addWidget(statusLeft_, 1);
    statusBar()->addPermanentWidget(statusRight_);
    statusBar()->setSizeGripEnabled(false);
    statusLeft_->setText(QStringLiteral("Idle"));

    buildMenus();
    poll_ = new QTimer(this);
    poll_->setInterval(500);
    connect(poll_, &QTimer::timeout, this, &CyclerWindow::pollRun);
    views_->setCurrentRow(QSettings().value(QStringLiteral("view"), 0).toInt());
    analyse();
    updateButtons();
}

CyclerWindow::~CyclerWindow() {
    stop_ = true;
    if (worker_ && worker_->joinable()) worker_->join();
}

void CyclerWindow::buildMenus() {
    QMenu *file = menuBar()->addMenu(QStringLiteral("&File"));
    file->addAction(QStringLiteral("Open…"), QKeySequence::Open, this, [this] {
        const QStringList f = QFileDialog::getOpenFileNames(
            this, QStringLiteral("Open cycling data"), QSettings().value(QStringLiteral("lastDir")).toString(),
            QStringLiteral("Cycling data (*.ndax *.nda *.csv);;All files (*)"));
        if (f.isEmpty()) return;
        QSettings().setValue(QStringLiteral("lastDir"), QFileInfo(f.first()).absolutePath());
        openFiles(f);
    });
    file->addAction(QStringLiteral("Export to Excel…"), this, &CyclerWindow::exportExcel);
    file->addSeparator();
    file->addAction(QStringLiteral("Quit"), QKeySequence::Quit, this, &QWidget::close);
    QMenu *help = menuBar()->addMenu(QStringLiteral("&Help"));
    help->addAction(QStringLiteral("Instructions"), this, [this] { showHelp(QStringLiteral("index")); });
    help->addAction(QStringLiteral("Methods and references"), this, [this] { showHelp(QStringLiteral("methods")); });
    help->addSeparator();
    help->addAction(QStringLiteral("About LibreCycler"), this, [this] {
        QMessageBox::about(this, QStringLiteral("About LibreCycler"),
                           QStringLiteral("<b>LibreCycler %1</b><p>Battery cycling: capacity, efficiency, fade, voltage "
                                          "profiles and dQ/dV, from Neware files and its own.</p><p>C. André Ohlin, Umeå "
                                          "University</p><p>Tested with: Neware BTS 8 sample files (.nda, .ndax); the "
                                          "cycler itself is not yet controlled.</p><p>Neware file layout as worked out by "
                                          "the NewareNDA project (BSD-3-Clause).</p>")
                               .arg(QApplication::applicationVersion()));
    });
}

QWidget *CyclerWindow::buildLeft() {
    auto *w = new QWidget(this);
    w->setObjectName(QStringLiteral("sidePanel"));
    w->setMinimumWidth(280);
    w->setMaximumWidth(360);
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(12, 12, 12, 12);
    l->addWidget(section(QStringLiteral("View"), w));
    views_ = new QListWidget(w);
    views_->setObjectName(QStringLiteral("methodList"));
    for (const char *n : kViewNames) views_->addItem(QString::fromUtf8(n));
    views_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    views_->setFixedHeight((views_->sizeHintForRow(0) + 8) * views_->count() + 2 * views_->frameWidth() + 8);
    l->addWidget(views_);

    // the selected view's own settings
    viewSettings_ = new QStackedWidget(w);
    auto page = [&](QWidget *content) {
        viewSettings_->addWidget(content ? content : new QWidget(viewSettings_));
    };
    page(nullptr);   // capacity
    page(nullptr);   // efficiency
    page(nullptr);   // fade fit
    page(nullptr);   // resistance
    {
        auto *p = new QWidget(viewSettings_);
        auto *f = new QFormLayout(p);
        f->setContentsMargins(0, 8, 0, 0);
        profileCycles_ = new QLineEdit(QStringLiteral("every 10"), p);
        profileCycles_->setToolTip(QStringLiteral("e.g. 1, 2, 50  or  1-5  or  every 10"));
        f->addRow(QStringLiteral("Cycles"), profileCycles_);
        connect(profileCycles_, &QLineEdit::editingFinished, this, &CyclerWindow::redraw);
        page(p);
    }
    {
        auto *p = new QWidget(viewSettings_);
        auto *f = new QFormLayout(p);
        f->setContentsMargins(0, 8, 0, 0);
        dqCycle_ = new QSpinBox(p);
        dqCycle_->setRange(1, 100000);
        dqCycle_->setValue(2);
        dqCycle_->setKeyboardTracking(false);
        dqBin_ = dspin(p, 1, 50, 5, 0, QStringLiteral(" mV"));
        f->addRow(QStringLiteral("Cycle"), dqCycle_);
        f->addRow(QStringLiteral("Voltage step"), dqBin_);
        connect(dqCycle_, &QSpinBox::valueChanged, this, &CyclerWindow::redraw);
        connect(dqBin_, &QDoubleSpinBox::valueChanged, this, &CyclerWindow::redraw);
        page(p);
    }
    page(nullptr);   // peaks
    page(nullptr);   // time
    page(nullptr);   // table
    l->addWidget(viewSettings_);

    l->addSpacing(12);
    l->addWidget(section(QStringLiteral("Analysis"), w));
    auto *f = new QFormLayout;
    f->setContentsMargins(0, 4, 0, 0);
    mass_ = dspin(w, 0, 100000, 0, 2, QStringLiteral(" mg"), 0.1);
    mass_->setSpecialValueText(QStringLiteral("not given"));
    mass_->setToolTip(QStringLiteral("Mass of active material: capacities in mAh/g"));
    refCycle_ = new QSpinBox(w);
    refCycle_->setRange(0, 100000);
    refCycle_->setSpecialValueText(QStringLiteral("after formation"));
    refCycle_->setKeyboardTracking(false);
    f->addRow(QStringLiteral("Active mass"), mass_);
    f->addRow(QStringLiteral("Retention vs cycle"), refCycle_);
    l->addLayout(f);
    l->addStretch(1);
    connect(mass_, &QDoubleSpinBox::valueChanged, this, &CyclerWindow::analyse);
    connect(refCycle_, &QSpinBox::valueChanged, this, &CyclerWindow::analyse);
    connect(views_, &QListWidget::currentRowChanged, this, [this](int r) {
        if (r < 0) return;
        viewSettings_->setCurrentIndex(r);
        centreStack_->setCurrentIndex(r == VCycles ? 1 : 0);
        QSettings().setValue(QStringLiteral("view"), r);
        redraw();
    });
    return w;
}

QWidget *CyclerWindow::buildCentre() {
    auto *w = new QWidget(this);
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(8, 0, 8, 0);
    centreStack_ = new QStackedWidget(w);
    plot_ = new Plot(centreStack_);
    plot_->setPlaceholder(QStringLiteral("Open a cycling file (File ▸ Open) or press Measure for a simulated cell."));
    cycles_ = new QTableWidget(centreStack_);
    cycles_->verticalHeader()->hide();
    cycles_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    cycles_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    centreStack_->addWidget(plot_);
    centreStack_->addWidget(cycles_);
    l->addWidget(centreStack_, 3);

    auto *vr = new QHBoxLayout;
    verdict_ = new QLabel(w);
    verdict_->setTextFormat(Qt::RichText);
    verdict_->setWordWrap(true);
    copy_ = new QPushButton(QStringLiteral("Copy result"), w);
    export_ = new QPushButton(QStringLiteral("Export to Excel…"), w);
    vr->addWidget(verdict_, 1);
    vr->addWidget(copy_);
    vr->addWidget(export_);
    l->addLayout(vr);
    auto *row = new QHBoxLayout;
    values_ = new QTableWidget(0, 2, w);
    values_->setHorizontalHeaderLabels({QStringLiteral("Quantity"), QStringLiteral("Value")});
    values_->verticalHeader()->hide();
    values_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    values_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    values_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    values_->setSelectionMode(QAbstractItemView::NoSelection);
    findings_ = new QTextBrowser(w);
    row->addWidget(values_, 1);
    row->addWidget(findings_, 1);
    l->addLayout(row, 2);
    connect(copy_, &QPushButton::clicked, this, &CyclerWindow::copyResult);
    connect(export_, &QPushButton::clicked, this, &CyclerWindow::exportExcel);
    return w;
}

QWidget *CyclerWindow::buildRight() {
    auto *w = new QWidget(this);
    w->setObjectName(QStringLiteral("sidePanel"));
    w->setProperty("side", "right");
    w->setMinimumWidth(300);
    w->setMaximumWidth(360);
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(12, 12, 12, 12);
    l->addWidget(section(QStringLiteral("Cell"), w));
    cell_ = new QLineEdit(w);
    cell_->setObjectName(QStringLiteral("sampleName"));
    cell_->setPlaceholderText(QStringLiteral("Cell name"));
    l->addWidget(cell_);
    l->addSpacing(8);
    measure_ = new QPushButton(QStringLiteral("Measure"), w);
    measure_->setObjectName(QStringLiteral("measure"));
    auto *row = new QHBoxLayout;
    clear_ = new QPushButton(QStringLiteral("Clear"), w);
    clear_->setObjectName(QStringLiteral("clear"));
    stop_btn_ = new QPushButton(QStringLiteral("Stop"), w);
    stop_btn_->setObjectName(QStringLiteral("stop"));
    row->addWidget(clear_);
    row->addWidget(stop_btn_);
    l->addWidget(measure_);
    l->addLayout(row);
    finish_ = new QLabel(w);
    finish_->setProperty("role", "muted");
    l->addWidget(finish_);

    l->addSpacing(12);
    l->addWidget(section(QStringLiteral("Schedule (simulated cell)"), w));
    auto *f = new QFormLayout;
    f->setContentsMargins(0, 4, 0, 0);
    capMah_ = dspin(w, 0.1, 100000, 2, 2, QStringLiteral(" mAh"), 0.5);
    cRate_ = dspin(w, 0.01, 10, 0.5, 2, QStringLiteral(" C"), 0.1);
    nCycles_ = new QSpinBox(w);
    nCycles_->setRange(1, 10000);
    nCycles_->setValue(50);
    vHigh_ = dspin(w, 3.5, 4.4, 4.2, 2, QStringLiteral(" V"), 0.05);
    vLow_ = dspin(w, 2.5, 3.5, 3.0, 2, QStringLiteral(" V"), 0.05);
    restMin_ = dspin(w, 0, 600, 10, 0, QStringLiteral(" min"));
    f->addRow(QStringLiteral("Capacity"), capMah_);
    f->addRow(QStringLiteral("Rate"), cRate_);
    f->addRow(QStringLiteral("Cycles"), nCycles_);
    f->addRow(QStringLiteral("Charge to (CCCV)"), vHigh_);
    f->addRow(QStringLiteral("Discharge to"), vLow_);
    f->addRow(QStringLiteral("Rest"), restMin_);
    l->addLayout(f);
    scheduleWidgets_ = {capMah_, cRate_, nCycles_, vHigh_, vLow_, restMin_};

    l->addSpacing(12);
    l->addWidget(section(QStringLiteral("Files"), w));
    fileList_ = new QListWidget(w);
    fileList_->setTextElideMode(Qt::ElideMiddle);
    fileList_->setMaximumHeight(140);
    l->addWidget(fileList_);
    l->addStretch(1);
    connect(measure_, &QPushButton::clicked, this, &CyclerWindow::startSimulation);
    connect(stop_btn_, &QPushButton::clicked, this, &CyclerWindow::stopRun);
    connect(clear_, &QPushButton::clicked, this, &CyclerWindow::clearAll);
    connect(cell_, &QLineEdit::editingFinished, this, [this] { data_.barcode = cell_->text().trimmed(); });
    return w;
}

void CyclerWindow::openFiles(const QStringList &paths) {
    if (running_) return;
    QVector<CyclerData> parts;
    QStringList errors, used;
    for (const QString &p : paths) {
        CyclerData d;
        QString err;
        if (readCyclerFile(p, &d, &err)) {
            parts << d;
            used << p;
        } else {
            errors << err;
        }
    }
    if (!errors.isEmpty()) QMessageBox::warning(this, QStringLiteral("Open"), errors.join(QStringLiteral("\n")));
    if (parts.isEmpty()) return;
    simBanner_->hide();
    setData(parts.size() == 1 ? parts.first() : joinRuns(parts), used);
}

void CyclerWindow::setData(const CyclerData &d, const QStringList &files) {
    data_ = d;
    files_ = files;
    fileList_->clear();
    for (const QString &f : files) {
        auto *it = new QListWidgetItem(QFileInfo(f).fileName(), fileList_);
        it->setToolTip(f);
    }
    cell_->setText(d.barcode.isEmpty() && !files.isEmpty() ? QFileInfo(files.first()).completeBaseName() : d.barcode);
    {
        const QSignalBlocker b(mass_);
        mass_->setValue(d.activeMassG * 1e3);
        mass_->setToolTip(d.activeMassG > 0 ? QStringLiteral("Mass of active material: %1 mg from the file; change it to override")
                                                  .arg(d.activeMassG * 1e3, 0, 'g', 4)
                                            : QStringLiteral("Mass of active material: capacities in mAh/g"));
    }
    statusRight_->setText(files.isEmpty() ? QString() : files.first());
    analyse();
}

void CyclerWindow::analyse() {
    CyclingInput in;
    in.data = data_;
    in.massG = mass_->value() / 1e3;
    in.referenceCycle = refCycle_->value();
    in.running = running_ && !finished_;
    det_ = {};
    if (data_.isEmpty()) {
        result_ = {};
        verdict_->setText(QString());
        values_->setRowCount(0);
        findings_->clear();
        redraw();
        updateButtons();
        return;
    }
    result_ = cycling(in, &det_);
    // dQ/dV peaks followed over the cycles (at most 60 cycles, evenly spread); after the run, as it takes a moment
    tracks_.clear();
    if (!in.running) {
        QVector<int> cyc;
        for (const CycleRow &r : det_.rows)
            if (r.qCharge > 0 && r.qDischarge > 0) cyc << r.cycle;
        if (cyc.size() > 60) {
            QVector<int> sub;
            for (int k = 0; k < 60; ++k) sub << cyc[int(std::lround(k * (cyc.size() - 1) / 59.0))];
            cyc = sub;
        }
        if (cyc.size() >= 2) {
            tracks_ = trackPeaks(data_, cyc);
            for (const Finding &f : readTracks(tracks_)) result_.findings << f;
        }
    }
    const bool stop = blocks(result_.findings);
    bool warn = false;
    for (const Finding &f : result_.findings) warn |= f.level == Finding::Warning;
    const Theme &t = Theme::current();
    const QString state = stop ? QStringLiteral("<span style='color:%1'>Not usable</span> — the reasons are listed").arg(t.bad.name())
                          : warn ? QStringLiteral("<span style='color:%1'>Usable, with care</span> — report the warnings with the values").arg(t.warn.name())
                                 : QStringLiteral("<span style='color:%1'>Usable</span>").arg(t.green.name());
    verdict_->setText(QStringLiteral("<span style='font-size:17px; font-weight:600'>%1</span>").arg(state));
    values_->setRowCount(stop ? 0 : int(result_.values.size()));
    if (!stop)
        for (int k = 0; k < result_.values.size(); ++k) {
            values_->setItem(k, 0, new QTableWidgetItem(result_.values[k].name));
            values_->setItem(k, 1, new QTableWidgetItem(formatQuantity(result_.values[k])));
        }
    QString html;
    for (const Finding::Level lv : {Finding::Stop, Finding::Warning, Finding::Note})
        for (const Finding &f : result_.findings) {
            if (f.level != lv) continue;
            const QColor c = lv == Finding::Stop ? t.bad : lv == Finding::Warning ? t.warn : t.muted;
            html += QStringLiteral("<p><b style='color:%1'>%2</b> %3").arg(c.name(), levelName(lv), esc(f.text));
            if (!f.advice.isEmpty()) html += QStringLiteral("<br><span style='color:%1'>What to do:</span> %2").arg(t.accent.name(), esc(f.advice));
            html += QStringLiteral("</p>");
        }
    findings_->setHtml(html);
    // the cycle choosers follow the data
    if (!det_.rows.isEmpty()) {
        const int last = det_.rows.last().cycle;
        dqCycle_->setMaximum(std::max(1, last));
        refCycle_->setMaximum(std::max(1, last));
    }
    redraw();
    updateButtons();
}

void CyclerWindow::redraw() {
    const int v = views_->currentRow();
    const Theme &t = Theme::current();
    const bool mass = det_.massG > 0;
    const double qs = mass ? 1e3 / det_.massG : 1e3;
    const QString qUnit = mass ? QStringLiteral("mAh/g") : QStringLiteral("mAh");
    QVector<Plot::Series> s;
    plot_->setLog(false, false);
    if (data_.isEmpty()) {
        plot_->clear();
        cycles_->setRowCount(0);
        return;
    }
    if (v == VCapacity) {
        Plot::Series ch{{}, t.series(1), false, true, QStringLiteral("Charge")}, dis{{}, t.series(0), false, true, QStringLiteral("Discharge")};
        for (const CycleRow &r : det_.rows) {
            if (r.qDischarge > 0) dis.flagged << r.flagged;
            if (r.qCharge > 0) ch.flagged << false;
            // the cycle being measured, or a last cycle that stopped part-way: not a cycle's capacity
            if (&r == &det_.rows.last() && (!r.complete || (running_ && !finished_))) break;
            if (r.qCharge > 0) ch.pts << QPointF(r.cycle, r.qCharge * qs);
            if (r.qDischarge > 0) dis.pts << QPointF(r.cycle, r.qDischarge * qs);
        }
        ch.flagged.resize(ch.pts.size());
        dis.flagged.resize(dis.pts.size());
        s << ch << dis;
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("Capacity (%1)").arg(qUnit));
    } else if (v == VFade) {
        // retention at the reference current, the fitted models (the best drawn strongest) and where they head
        Plot::Series pts{{}, t.series(0), false, true, QStringLiteral("Retention")};
        for (int k = 0; k < det_.fitCycles.size(); ++k) {
            pts.pts << QPointF(det_.fitCycles[k], det_.fitRetention[k] * 100);
            pts.flagged << det_.outliers.contains(int(det_.fitCycles[k]));
        }
        s << pts;
        if (!det_.fitCycles.isEmpty()) {
            const double a = det_.fitCycles.first(), b = det_.fitCycles.last();
            const double end = b + (b - a);   // drawn as far again as measured
            for (int m = int(det_.models.size()) - 1; m >= 0; --m) {   // the best drawn last, on top
                const FadeModel &fm = det_.models[m];
                Plot::Series c{{}, m == 0 ? t.series(1) : t.faint, true, false,
                               m == 0 ? QStringLiteral("%1 (best)").arg(fm.name) : (fm.dAic < 2 ? fm.name : QString())};
                for (int j = 0; j <= 200; ++j) {
                    const double n = a + (end - a) * j / 200;
                    c.pts << QPointF(n, fm.eval(n) * 100);
                }
                s << c;
            }
            Plot::Series line80{{QPointF(a, 80), QPointF(end, 80)}, t.bad, true, false, QStringLiteral("80 %")};
            s << line80;
        }
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("Retention (%)"));
        if (det_.fitCycles.isEmpty()) plot_->setPlaceholder(QStringLiteral("A fade fit needs eight or more cycles at one current."));
    } else if (v == VResistance) {
        Plot::Series rc{{}, t.series(1), false, true, QStringLiteral("At the start of charge")}, rd{{}, t.series(0), false, true, QStringLiteral("At the start of discharge")};
        for (const CycleRow &r : det_.rows) {
            if (std::isfinite(r.rCharge)) rc.pts << QPointF(r.cycle, r.rCharge);
            if (std::isfinite(r.rDischarge)) rd.pts << QPointF(r.cycle, r.rDischarge);
        }
        s << rc << rd;
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("DC resistance (Ω)"));
        if (rc.pts.isEmpty() && rd.pts.isEmpty()) plot_->setPlaceholder(QStringLiteral("No rest before a charge or discharge: no resistance step."));
    } else if (v == VEfficiency) {
        Plot::Series ce{{}, t.series(0), false, true, QStringLiteral("Coulombic")}, ee{{}, t.series(1), false, true, QStringLiteral("Energy")};
        for (const CycleRow &r : det_.rows) {
            if (std::isfinite(r.ce)) ce.pts << QPointF(r.cycle, r.ce * 100);
            if (std::isfinite(r.ee)) ee.pts << QPointF(r.cycle, r.ee * 100);
        }
        s << ce << ee;
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("Efficiency (%)"));
    } else if (v == VProfiles) {
        QVector<int> present;
        for (const CycleRow &r : det_.rows) present << r.cycle;
        const QVector<int> want = parseCycles(profileCycles_->text(), present);
        int k = 0;
        for (int c : want.mid(0, 12)) {
            for (const Profile &p : voltageProfile(data_, c)) {
                Plot::Series x{{}, t.series(k), true, false, p.charge ? QStringLiteral("Cycle %1").arg(c) : QString()};
                for (int j = 0; j < p.q.size(); ++j) x.pts << QPointF(p.q[j] * qs, p.v[j]);
                s << x;
            }
            ++k;
        }
        plot_->setLabels(QStringLiteral("Capacity (%1)").arg(qUnit), QStringLiteral("Voltage (V)"));
    } else if (v == VDqdv) {
        const double unit = mass ? 1e3 / det_.massG : 1e3;
        for (const Dqdv &d : dqdv(data_, dqCycle_->value(), dqBin_->value() / 1e3)) {
            Plot::Series x{{}, d.charge ? t.series(1) : t.series(0), true, false, d.charge ? QStringLiteral("Charge") : QStringLiteral("Discharge")};
            for (int j = 0; j < d.v.size(); ++j) x.pts << QPointF(d.v[j], d.dqdv[j] * unit);
            s << x;
            const PeakFit pf = fitDqdvPeaks(d);   // the fitted peaks, drawn faint over the data
            if (pf.ok) {
                Plot::Series f{{}, t.faint, true, false, d.charge ? QStringLiteral("Peak fit") : QString()};
                for (int j = 0; j < pf.v.size(); ++j) f.pts << QPointF(pf.v[j], pf.fit[j] * unit);
                s << f;
            }
        }
        plot_->setLabels(QStringLiteral("Voltage (V)"), QStringLiteral("dQ/dV (%1/V)").arg(qUnit));
        if (s.isEmpty()) plot_->setPlaceholder(QStringLiteral("Cycle %1 has no constant-current part.").arg(dqCycle_->value()));
    } else if (v == VPeaks) {
        // peak position against cycle, one series per tracked peak (charge blue-amber as elsewhere)
        int nc = 0, nd = 0;
        for (const PeakTrack &tr : tracks_) {
            const int idx = tr.charge ? nc++ : nd++;
            Plot::Series x{{}, tr.charge ? t.series(1) : t.series(0), true, true,
                           idx == 0 ? (tr.charge ? QStringLiteral("Charge peaks") : QStringLiteral("Discharge peaks")) : QString()};
            for (int k = 0; k < tr.cycles.size(); ++k) x.pts << QPointF(tr.cycles[k], tr.v[k]);
            s << x;
        }
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("Peak position (V)"));
        if (s.isEmpty())
            plot_->setPlaceholder(running_ && !finished_ ? QStringLiteral("Peaks are followed when the run ends.")
                                                         : QStringLiteral("No dQ/dV peak followed over two or more cycles."));
    } else if (v == VTime) {
        Plot::Series vv{{}, t.series(0), true, false, QStringLiteral("Voltage (V)")};
        Plot::Series ii{{}, t.series(1), true, false, QStringLiteral("Current (mA ÷ 10)")};
        // thinned to about 20 000 points for drawing
        const int step = std::max(1, data_.size() / 20000);
        for (int k = 0; k < data_.size(); k += step) {
            vv.pts << QPointF(data_.t[k] / 3600, data_.v[k]);
            ii.pts << QPointF(data_.t[k] / 3600, data_.i[k] * 1e2);
        }
        s << vv << ii;
        plot_->setLabels(QStringLiteral("Time (h)"), QStringLiteral("Voltage (V) · current (mA ÷ 10)"));
    } else if (v == VCycles) {
        const QStringList head{QStringLiteral("Cycle"), QStringLiteral("Charge (%1)").arg(qUnit), QStringLiteral("Discharge (%1)").arg(qUnit),
                               QStringLiteral("CE (%)"), QStringLiteral("EE (%)"), QStringLiteral("Retention (%)"),
                               QStringLiteral("Mean V charge"), QStringLiteral("Mean V discharge"), QStringLiteral("I charge (mA)"),
                               QStringLiteral("I discharge (mA)"), QStringLiteral("CV share (%)")};
        cycles_->setColumnCount(int(head.size()));
        cycles_->setHorizontalHeaderLabels(head);
        cycles_->setRowCount(int(det_.rows.size()));
        auto cell = [](double x, int dec) { return std::isfinite(x) ? QString::number(x, 'f', dec) : QStringLiteral("—"); };
        for (int r = 0; r < det_.rows.size(); ++r) {
            const CycleRow &c = det_.rows[r];
            const QStringList vals{QString::number(c.cycle), cell(c.qCharge * qs, 2), cell(c.qDischarge * qs, 2), cell(c.ce * 100, 2),
                                   cell(c.ee * 100, 2), cell(c.retention * 100, 1), cell(c.vCharge, 3), cell(c.vDischarge, 3),
                                   cell(c.iCharge * 1e3, 3), cell(c.iDischarge * 1e3, 3), cell(c.cvShare * 100, 1)};
            for (int k = 0; k < vals.size(); ++k) {
                auto *it = new QTableWidgetItem(vals[k]);
                it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
                cycles_->setItem(r, k, it);
            }
        }
        return;
    }
    plot_->setSeries(s);
}

void CyclerWindow::startSimulation() {
    if (running_) return;
    // the schedule from the panel
    const double cap = capMah_->value() / 1e3;
    CycleSchedule sch = CycleSchedule::standard(cap, cRate_->value(), nCycles_->value());
    sch.steps[0].vLimit = vHigh_->value();
    sch.steps[2].vLimit = vLow_->value();
    sch.steps[1].duration = sch.steps[3].duration = restMin_->value() * 60;
    if (restMin_->value() == 0) sch.steps.remove(3), sch.steps.remove(1);
    // where it is saved
    QString name = cell_->text().trimmed();
    if (name.isEmpty()) name = QStringLiteral("Simulated cell");
    cell_->setText(name);
    const QString dir = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath(QStringLiteral("LibreCycler/") + name);
    QDir().mkpath(dir);
    runPath_ = QDir(dir).filePath(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HHmmss")) + QStringLiteral(".csv"));
    savedCount_ = 0;
    data_ = {};
    files_.clear();
    fileList_->clear();
    simBanner_->show();
    {
        std::lock_guard<std::mutex> g(mx_);
        live_ = {};
        liveCount_ = 0;
    }
    stop_ = false;
    finished_ = false;
    running_ = true;
    const double speed = qEnvironmentVariableIsSet("LIBRECYCLER_SIM_SPEED") ? qEnvironmentVariable("LIBRECYCLER_SIM_SPEED").toDouble() : 3600;
    if (worker_ && worker_->joinable()) worker_->join();
    worker_ = std::make_unique<std::thread>([this, sch, cap, speed, name] {
        SimCycler sim(cap, speed);
        CyclerData d;
        std::atomic_bool *stop = &stop_;
        sim.run(sch, &d, *stop, [&](int k) {
            if (k % 20 != 0) return;
            std::lock_guard<std::mutex> g(mx_);
            live_ = d;
            live_.barcode = name;
            liveCount_ = k;
        });
        std::lock_guard<std::mutex> g(mx_);
        live_ = d;
        live_.barcode = name;
        finished_ = true;
    });
    statusLeft_->setText(QStringLiteral("Simulator: starting"));
    poll_->start();
    updateButtons();
}

void CyclerWindow::pollRun() {
    CyclerData snap;
    {
        std::lock_guard<std::mutex> g(mx_);
        snap = live_;
    }
    const bool done = finished_;
    if (!snap.isEmpty()) {
        const int k = snap.size() - 1;
        statusLeft_->setText(QStringLiteral("Simulator: cycle %1 · %2 · %3 V · %4 mA")
                                 .arg(snap.cycle[k]).arg(stepName(snap.kind[k])).arg(snap.v[k], 0, 'f', 3).arg(snap.i[k] * 1e3, 0, 'f', 3));
        // estimated finish, from the time per cycle so far
        if (snap.cycle[k] > 1 && !done) {
            const double perCycle = snap.t[k] / (snap.cycle[k] - 1 + 0.5);
            const double speed = qEnvironmentVariableIsSet("LIBRECYCLER_SIM_SPEED") ? qEnvironmentVariable("LIBRECYCLER_SIM_SPEED").toDouble() : 3600;
            const double left = std::max(0.0, perCycle * nCycles_->value() - snap.t[k]) / speed;
            finish_->setText(QStringLiteral("Estimated finish: %1").arg(QDateTime::currentDateTime().addSecs(qint64(left)).toString(QStringLiteral("HH:mm"))));
        }
        // saved as it comes in (every few hundred records) and at the end
        if (done || snap.size() - savedCount_ > 500) {
            QString err;
            if (writeCyclerCsv(runPath_, snap, &err)) savedCount_ = snap.size();
            else statusLeft_->setText(err);
        }
        snap.path = runPath_;
        data_ = snap;
        files_ = {runPath_};
        if (fileList_->count() == 0) {
            auto *it = new QListWidgetItem(QFileInfo(runPath_).fileName(), fileList_);
            it->setToolTip(runPath_);
        }
        statusRight_->setText(runPath_);
        analyse();
    }
    if (done) {
        poll_->stop();
        if (worker_ && worker_->joinable()) worker_->join();
        running_ = false;
        finish_->clear();
        statusLeft_->setText(stop_ ? QStringLiteral("Stopped") : QStringLiteral("Finished"));
        updateButtons();
    }
}

void CyclerWindow::stopRun() {
    if (!running_) return;
    stop_ = true;
    statusLeft_->setText(QStringLiteral("Stopping"));
}

void CyclerWindow::clearAll() {
    if (running_) return;
    data_ = {};
    files_.clear();
    fileList_->clear();
    cell_->clear();
    simBanner_->hide();
    statusRight_->clear();
    statusLeft_->setText(QStringLiteral("Idle"));
    plot_->setPlaceholder(QStringLiteral("Open a cycling file (File ▸ Open) or press Measure for a simulated cell."));
    analyse();
}

void CyclerWindow::updateButtons() {
    const bool run = running_;
    measure_->setEnabled(!run);
    stop_btn_->setEnabled(run);
    clear_->setEnabled(!run && !data_.isEmpty());
    for (QWidget *w : scheduleWidgets_) w->setEnabled(!run);
    cell_->setReadOnly(run);
    const bool ok = !data_.isEmpty() && result_.reportable();
    copy_->setEnabled(ok);
    export_->setEnabled(!data_.isEmpty() && !det_.rows.isEmpty());
}

void CyclerWindow::copyResult() {
    if (!result_.reportable()) return;
    QStringList l;
    l << (cell_->text().isEmpty() ? QStringLiteral("Cell") : cell_->text());
    for (const Quantity &q : result_.values) l << QStringLiteral("%1 = %2").arg(q.name, formatQuantity(q));
    for (const Finding &f : result_.findings)
        if (f.level == Finding::Warning) l << QStringLiteral("Warning: %1").arg(f.text);
    QApplication::clipboard()->setText(l.join(QLatin1Char('\n')));
    statusLeft_->setText(QStringLiteral("Result copied"));
}

void CyclerWindow::exportExcel() {
    if (data_.isEmpty() || det_.rows.isEmpty()) return;
    const QString base = files_.isEmpty() ? cell_->text() : QFileInfo(files_.first()).completeBaseName();
    const QString dir = files_.isEmpty() ? QSettings().value(QStringLiteral("lastDir")).toString() : QFileInfo(files_.first()).absolutePath();
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Export to Excel"), QDir(dir).filePath(base + QStringLiteral(".xlsx")),
                                                      QStringLiteral("Excel workbook (*.xlsx)"));
    if (path.isEmpty()) return;
    CyclerData d = data_;
    d.barcode = cell_->text();
    QString err;
    if (writeCyclerXlsx(path, d, det_, &err)) statusLeft_->setText(QStringLiteral("Exported: %1").arg(path));
    else QMessageBox::warning(this, QStringLiteral("Export"), err);
}

void CyclerWindow::showView(int v) { views_->setCurrentRow(v); }

void CyclerWindow::showHelp(const QString &page) {
    auto *b = new QTextBrowser;
    b->setAttribute(Qt::WA_DeleteOnClose);
    b->setWindowTitle(QStringLiteral("LibreCycler help"));
    b->setOpenExternalLinks(true);
    b->setSource(QUrl(QStringLiteral("qrc:/help/%1.html").arg(page)));
    b->resize(760, 680);
    b->show();
}

void CyclerWindow::closeEvent(QCloseEvent *e) {
    if (running_) {
        if (QMessageBox::question(this, QStringLiteral("Quit"), QStringLiteral("Stop the run and quit?")) != QMessageBox::Yes) {
            e->ignore();
            return;
        }
        stop_ = true;
        if (worker_ && worker_->joinable()) worker_->join();
        pollRun();
    }
    e->accept();
}
