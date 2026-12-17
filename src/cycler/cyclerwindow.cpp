#include "cycler/cyclerwindow.h"

#include "app/format.h"
#include "app/plot.h"
#include "app/theme.h"
#include "core/cycfile.h"
#include "core/cyclesim.h"
#include "core/neware.h"
#include "cycler/livedialog.h"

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
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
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
    liveTimer_ = new QTimer(this);
    liveTimer_->setInterval(1000);
    connect(liveTimer_, &QTimer::timeout, this, &CyclerWindow::pollLive);
    views_->setCurrentRow(QSettings().value(QStringLiteral("view"), 0).toInt());
    analyse();
    updateButtons();
}

CyclerWindow::~CyclerWindow() {
    stop_ = true;
    if (worker_ && worker_->joinable()) worker_->join();
    session_.reset();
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
    replayAct_ = file->addAction(QStringLiteral("Replay a capture…"), this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Replay a capture"),
                                                       QSettings().value(QStringLiteral("captureDir")).toString(),
                                                       QStringLiteral("Packet captures (*.pcapng *.pcap);;All files (*)"));
        if (f.isEmpty()) return;
        QSettings().setValue(QStringLiteral("captureDir"), QFileInfo(f).absolutePath());
        const QStringList speeds{QStringLiteral("Real time"), QStringLiteral("× 10"), QStringLiteral("× 60"),
                                 QStringLiteral("× 600"), QStringLiteral("As fast as possible")};
        const double values[] = {1, 10, 60, 600, 0};
        bool ok = false;
        const QString pick = QInputDialog::getItem(this, QStringLiteral("Replay a capture"), QStringLiteral("Speed"), speeds, 2, false, &ok);
        if (!ok) return;
        startReplay(f, values[speeds.indexOf(pick)]);
    });
    file->addAction(QStringLiteral("Export to Excel…"), this, &CyclerWindow::exportExcel);
    file->addSeparator();
    file->addAction(QStringLiteral("Quit"), QKeySequence::Quit, this, &QWidget::close);
    QMenu *help = menuBar()->addMenu(QStringLiteral("&Help"));
    help->addAction(QStringLiteral("Instructions"), this, [this] { showHelp(QStringLiteral("index")); });
    help->addAction(QStringLiteral("Methods and references"), this, [this] { showHelp(QStringLiteral("methods")); });
    help->addAction(QStringLiteral("Listening to the cycler"), this, [this] { showHelp(QStringLiteral("listen")); });
    help->addSeparator();
    help->addAction(QStringLiteral("About LibreCycler"), this, [this] {
        QMessageBox::about(this, QStringLiteral("About LibreCycler"),
                           QStringLiteral("<b>LibreCycler %1</b><p>Battery cycling: capacity, efficiency, fade, voltage "
                                          "profiles and dQ/dV, from Neware files, its own, and live from the cycler's "
                                          "network traffic to BTS (Listen: nothing is sent).</p><p>C. André Ohlin, Umeå "
                                          "University</p><p>Tested with: Neware BTS 8 sample files (.nda, .ndax); "
                                          "Listen with captures of two Neware units; the cycler itself is not "
                                          "controlled.</p><p>Neware file layout as worked out by "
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
    channels_ = new QTableWidget(0, 8, w);
    channels_->setHorizontalHeaderLabels({QStringLiteral("Channel"), QStringLiteral("Test"), QStringLiteral("State"),
                                          QStringLiteral("Step"), QStringLiteral("Cycle"), QStringLiteral("Voltage (V)"),
                                          QStringLiteral("Current (mA)"), QStringLiteral("Last record")});
    channels_->verticalHeader()->hide();
    channels_->verticalHeader()->setDefaultSectionSize(24);
    channels_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    channels_->setSelectionBehavior(QAbstractItemView::SelectRows);
    channels_->setSelectionMode(QAbstractItemView::SingleSelection);
    channels_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    channels_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    channels_->hide();
    l->addWidget(channels_);
    connect(channels_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int r = channels_->currentRow();
        if (r < 0 || r >= rowKeys_.size()) return;
        if (haveLiveKey_ && liveKey_ == rowKeys_[r]) return;
        haveLiveKey_ = true;
        liveKey_ = rowKeys_[r];
        liveTest_ = 0;
        showLiveTest(true);
    });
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
    l->addWidget(section(QStringLiteral("Source"), w));
    srcSim_ = new QRadioButton(QStringLiteral("Simulated cell"), w);
    srcLive_ = new QRadioButton(QStringLiteral("Cycler on the network"), w);
    (QSettings().value(QStringLiteral("source")).toString() == QLatin1String("live") ? srcLive_ : srcSim_)->setChecked(true);
    l->addWidget(srcSim_);
    l->addWidget(srcLive_);
    connect(srcSim_, &QRadioButton::toggled, this, &CyclerWindow::sourceChanged);

    l->addSpacing(12);
    scheduleBox_ = new QWidget(w);
    auto *sb = new QVBoxLayout(scheduleBox_);
    sb->setContentsMargins(0, 0, 0, 0);
    sb->addWidget(section(QStringLiteral("Schedule"), scheduleBox_));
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
    sb->addLayout(f);
    l->addWidget(scheduleBox_);
    scheduleWidgets_ = {capMah_, cRate_, nCycles_, vHigh_, vLow_, restMin_};

    // the live session: what it does (set when it starts)
    liveBox_ = new QWidget(w);
    auto *lb = new QVBoxLayout(liveBox_);
    lb->setContentsMargins(0, 0, 0, 0);
    lb->addWidget(section(QStringLiteral("Live session"), liveBox_));
    auto *lf = new QFormLayout;
    lf->setContentsMargins(0, 4, 0, 0);
    liveMode_ = new QLabel(QStringLiteral("Listen: nothing is sent"), liveBox_);
    liveSource_ = new QLabel(QStringLiteral("—"), liveBox_);
    liveRec_ = new QLabel(QStringLiteral("—"), liveBox_);
    liveUnknown_ = new QLabel(QStringLiteral("—"), liveBox_);
    for (QLabel *x : {liveSource_, liveRec_}) {
        x->setWordWrap(true);
        x->setTextInteractionFlags(Qt::TextSelectableByMouse);
    }
    lf->addRow(QStringLiteral("Mode"), liveMode_);
    lf->addRow(QStringLiteral("Source"), liveSource_);
    lf->addRow(QStringLiteral("Recording"), liveRec_);
    lf->addRow(QStringLiteral("Unknown messages"), liveUnknown_);
    lb->addLayout(lf);
    l->addWidget(liveBox_);

    l->addSpacing(12);
    l->addWidget(section(QStringLiteral("Files"), w));
    fileList_ = new QListWidget(w);
    fileList_->setTextElideMode(Qt::ElideMiddle);
    fileList_->setMaximumHeight(140);
    l->addWidget(fileList_);
    l->addStretch(1);
    connect(measure_, &QPushButton::clicked, this, [this] {
        if (srcLive_->isChecked()) startLive();
        else startSimulation();
    });
    sourceChanged();
    connect(stop_btn_, &QPushButton::clicked, this, &CyclerWindow::stopRun);
    connect(clear_, &QPushButton::clicked, this, &CyclerWindow::clearAll);
    connect(cell_, &QLineEdit::editingFinished, this, [this] { data_.barcode = cell_->text().trimmed(); });
    return w;
}

void CyclerWindow::openFiles(const QStringList &paths) {
    if (running_) return;
    if (session_) {
        // a file of a test heard: its records fill the gaps
        QStringList other, errors;
        for (const QString &p : paths) {
            CyclerData d;
            QString err;
            if (!readCyclerFile(p, &d, &err)) {
                errors << err;
                continue;
            }
            BtsTestKey k;
            if (session_->merge(d, &k)) {
                selectChannel(btsChannelName(k.ch));
                showLiveTest(true);
            } else {
                other << QFileInfo(p).fileName();
            }
        }
        if (!other.isEmpty())
            errors << QStringLiteral("%1: not a test of this live session. Clear the session to open it on its own.")
                          .arg(other.join(QStringLiteral(", ")));
        if (!errors.isEmpty()) QMessageBox::information(this, QStringLiteral("Open"), errors.join(QStringLiteral("\n")));
        return;
    }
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
    in.running = measuring();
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
    liveFindings();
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
            if (&r == &det_.rows.last() && (!r.complete || measuring())) break;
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
            plot_->setPlaceholder(measuring() ? QStringLiteral("Peaks are followed when the run ends.")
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
    if (liveRunning()) {
        session_->stop();
        pollLive();
        return;
    }
    if (!running_) return;
    stop_ = true;
    statusLeft_->setText(QStringLiteral("Stopping"));
}

void CyclerWindow::clearAll() {
    if (running_ || liveRunning()) return;
    session_.reset();
    liveTimer_->stop();
    haveLiveKey_ = false;
    pendingChannel_.clear();
    liveTest_ = 0;
    liveState_ = 0;
    rowKeys_.clear();
    channels_->setRowCount(0);
    channels_->hide();
    cell_->setReadOnly(false);
    for (QLabel *x : {liveSource_, liveRec_, liveUnknown_}) x->setText(QStringLiteral("—"));
    data_ = {};
    files_.clear();
    fileList_->clear();
    cell_->clear();
    simBanner_->hide();
    statusRight_->clear();
    statusLeft_->setText(QStringLiteral("Idle"));
    sourceChanged();   // the empty view's hint
    analyse();
}

void CyclerWindow::updateButtons() {
    const bool run = running_, live = liveRunning();
    measure_->setEnabled(!run && !live);
    stop_btn_->setEnabled(run || live);
    clear_->setEnabled(!run && !live && (!data_.isEmpty() || session_));
    for (QWidget *w : scheduleWidgets_) w->setEnabled(!run);
    srcSim_->setEnabled(!run && !live);
    srcLive_->setEnabled(!run && !live);
    if (replayAct_) replayAct_->setEnabled(!run && !live);
    cell_->setReadOnly(run || session_);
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


// =====================================================================================================================
// live session

bool CyclerWindow::measuring() const {
    if (running_ && !finished_) return true;
    return liveRunning() && haveLiveKey_ && liveState_ == BtsRunning;
}

void CyclerWindow::sourceChanged() {
    const bool live = srcLive_->isChecked();
    QSettings().setValue(QStringLiteral("source"), live ? QStringLiteral("live") : QStringLiteral("sim"));
    measure_->setText(live ? QStringLiteral("Start live session…") : QStringLiteral("Measure"));
    scheduleBox_->setVisible(!live);
    liveBox_->setVisible(live);
    if (data_.isEmpty() && !session_)
        plot_->setPlaceholder(live ? QStringLiteral("Open a cycling file (File ▸ Open) or start a live session.")
                                   : QStringLiteral("Open a cycling file (File ▸ Open) or press Measure for a simulated cell."));
}

void CyclerWindow::startLive() {
    if (running_ || liveRunning()) return;
    LiveDialog d(this);
    if (d.exec() != QDialog::Accepted) return;
    LiveSession::Options o;
    if (d.simulated()) {
        o.source = LiveSession::Simulated;
        o.speed = d.simSpeed();
        o.sim.cycles = 30;
    } else {
        o.source = LiveSession::Network;
        o.iface = d.iface();
        o.ifaceLabel = d.ifaceLabel();
        o.port = d.port();
        o.recordDir = d.recordDir();
    }
    startSession(o);
}

void CyclerWindow::startReplay(const QString &path, double speed) {
    LiveSession::Options o;
    if (path == QLatin1String("sim")) {
        o.source = LiveSession::Simulated;
        o.sim.cycles = 30;
    } else {
        o.source = LiveSession::Replay;
        o.path = path;
    }
    o.speed = speed;
    startSession(o);
}

void CyclerWindow::startSession(const LiveSession::Options &o) {
    if (running_ || liveRunning()) return;
    session_.reset();
    auto session = std::make_unique<LiveSession>(o);
    QString err;
    if (!session->start(&err)) {
        QMessageBox::warning(this, QStringLiteral("Live session"),
                             o.source == LiveSession::Network ? QStringLiteral("%1\n\n%2").arg(err, captureHelp()) : err);
        return;
    }
    session_ = std::move(session);
    srcLive_->setChecked(true);
    haveLiveKey_ = false;
    if (qEnvironmentVariableIsSet("LIBRECYCLER_CHANNEL")) pendingChannel_ = qEnvironmentVariable("LIBRECYCLER_CHANNEL");
    liveTest_ = 0;
    liveVersion_ = 0;
    liveState_ = 0;
    liveWasRunning_ = true;
    rowKeys_.clear();
    channels_->setRowCount(0);
    channels_->show();
    data_ = {};
    files_.clear();
    fileList_->clear();
    cell_->clear();
    const QString speed = o.speed > 0 ? QStringLiteral("× %1").arg(o.speed) : QStringLiteral("as fast as possible");
    if (o.source == LiveSession::Network) {
        simBanner_->setText(QStringLiteral("LISTENING"));
        liveSource_->setText(QStringLiteral("%1, port %2").arg(o.ifaceLabel).arg(o.port));
        liveRec_->setText(QDir::toNativeSeparators(o.recordDir));
    } else if (o.source == LiveSession::Replay) {
        simBanner_->setText(QStringLiteral("REPLAY"));
        liveSource_->setText(QStringLiteral("%1 (%2)").arg(QFileInfo(o.path).fileName(), speed));
        liveRec_->setText(QStringLiteral("—"));
    } else {
        simBanner_->setText(QStringLiteral("SIMULATOR"));
        liveSource_->setText(QStringLiteral("Simulated cycler, %1 channels (%2)").arg(o.sim.channels).arg(speed));
        liveRec_->setText(QStringLiteral("—"));
    }
    liveMode_->setText(QStringLiteral("Listen: nothing is sent"));
    liveUnknown_->setText(QStringLiteral("none"));
    simBanner_->show();
    plot_->setPlaceholder(QStringLiteral("Select a channel above."));
    statusLeft_->setText(QStringLiteral("Listening: waiting for the cycler"));
    statusRight_->clear();
    analyse();
    liveTimer_->start();
    updateButtons();
}

void CyclerWindow::selectChannel(const QString &name) {
    for (int r = 0; r < rowKeys_.size(); ++r)
        if (btsChannelName(rowKeys_[r]) == name) {
            channels_->selectRow(r);
            return;
        }
    pendingChannel_ = name;   // not in the table yet: selected when it appears
}

void CyclerWindow::updateChannelTable(const QVector<BtsChannelInfo> &ch) {
    const QSignalBlocker b(channels_);
    rowKeys_.clear();
    channels_->setRowCount(int(ch.size()));
    const QDate today = QDate::currentDate();
    int sel = -1;
    for (int r = 0; r < ch.size(); ++r) {
        const BtsChannelInfo &c = ch[r];
        rowKeys_ << c.key;
        if ((haveLiveKey_ && c.key == liveKey_) || (!pendingChannel_.isEmpty() && btsChannelName(c.key) == pendingChannel_)) sel = r;
        const BtsStatus &s = c.status;
        const bool st = c.hasStatus;
        QString last = QStringLiteral("—");
        if (c.records > 0 && c.lastRecord.isValid())
            last = c.lastRecord.date() == today ? c.lastRecord.toString(QStringLiteral("HH:mm:ss"))
                                                : c.lastRecord.toString(QStringLiteral("MM-dd HH:mm"));
        const QStringList vals{btsChannelName(c.key),
                               c.testId ? QString::number(c.testId) : QStringLiteral("—"),
                               st ? btsStateName(s.state) : QStringLiteral("—"),
                               st && s.step ? QStringLiteral("%1 · %2").arg(s.step).arg(stepName(newareStep(s.stepCode))) : QStringLiteral("—"),
                               st && s.step ? QString::number(s.cycle) : QStringLiteral("—"),
                               st ? QString::number(s.v, 'f', 4) : QStringLiteral("—"),
                               st ? QString::number(s.i * 1e3, 'f', 4) : QStringLiteral("—"),
                               last};
        for (int k = 0; k < vals.size(); ++k) {
            auto *it = new QTableWidgetItem(vals[k]);
            it->setTextAlignment(k >= 4 && k <= 6 ? (Qt::AlignRight | Qt::AlignVCenter) : (Qt::AlignLeft | Qt::AlignVCenter));
            if (st && s.state != BtsRunning) it->setForeground(Theme::current().muted);
            channels_->setItem(r, k, it);
        }
    }
    // up to eight rows shown; more scroll inside the table
    const int rows = std::clamp(int(ch.size()), 4, 8);
    channels_->setFixedHeight(channels_->horizontalHeader()->height() + rows * channels_->verticalHeader()->defaultSectionSize() +
                              2 * channels_->frameWidth() + 2);
    if (sel >= 0 && !(haveLiveKey_ && liveKey_ == rowKeys_[sel])) {
        // a channel asked for by name: shown now
        pendingChannel_.clear();
        haveLiveKey_ = true;
        liveKey_ = rowKeys_[sel];
        liveTest_ = 0;
    }
    if (sel >= 0) channels_->selectRow(sel);
}

void CyclerWindow::showLiveTest(bool force) {
    if (!session_ || !haveLiveKey_) return;
    quint32 test = 0;
    int state = 0;
    for (const BtsChannelInfo &c : session_->channels())
        if (c.key == liveKey_) {
            test = c.testId;
            state = c.hasStatus ? c.status.state : BtsRunning;
        }
    if (!test) return;
    const BtsTestKey k{liveKey_, test};
    const quint64 v = session_->version(k);
    const bool newTest = test != liveTest_;
    const bool stateChanged = state != liveState_;
    liveState_ = state;
    if (!force && !newTest && !stateChanged && v == liveVersion_) return;
    liveVersion_ = v;
    liveTest_ = test;
    CyclerData d = session_->data(k);
    data_ = d;
    files_ = session_->mergedFiles(k);
    fileList_->clear();
    for (const QString &f : files_) {
        auto *it = new QListWidgetItem(QFileInfo(f).fileName(), fileList_);
        it->setToolTip(f);
    }
    if (newTest || force) {
        cell_->setText(d.barcode.isEmpty() ? QStringLiteral("%1 · test %2").arg(btsChannelName(liveKey_)).arg(test) : d.barcode);
        const QSignalBlocker b(mass_);
        mass_->setValue(d.activeMassG * 1e3);
    }
    if (data_.isEmpty()) plot_->setPlaceholder(QStringLiteral("No records of test %1 heard yet.").arg(test));
    analyse();
}

void CyclerWindow::liveFindings() {
    if (!session_ || !haveLiveKey_ || !liveTest_) return;
    const BtsTestKey k{liveKey_, liveTest_};
    auto hm = [](double s) { return QStringLiteral("%1 h").arg(s / 3600, 0, 'f', 1); };
    const QString advice = QStringLiteral("Open the test's .ndax file (File ▸ Open) to fill them in.");
    int missed = 0;
    QString missedText;
    for (const BtsGap &g : session_->gaps(k)) {
        if (g.beforeListening) {
            result_.findings << Finding{Finding::Warning,
                                        QStringLiteral("Records 1–%1 (test time 0–%2) were made before listening began: "
                                                       "retention and fade are relative to the first cycle heard.")
                                            .arg(g.to).arg(hm(g.tAfter)),
                                        advice};
        } else {
            missed += int(g.to - g.from + 1);
            if (missedText.size() < 120)
                missedText += QStringLiteral("%1%2–%3 (%4)").arg(missedText.isEmpty() ? QString() : QStringLiteral(", "))
                                  .arg(g.from).arg(g.to).arg(hm(g.tBefore));
        }
    }
    if (missed > 0)
        result_.findings << Finding{Finding::Warning, QStringLiteral("%1 records missed while listening: %2.").arg(missed).arg(missedText), advice};
    const BtsStats st = session_->stats();
    if (st.holes > 0)
        result_.findings << Finding{Finding::Note,
                                    QStringLiteral("The capture missed %1 bytes in %2 places (shown as missed records).")
                                        .arg(st.lostBytes).arg(st.holes),
                                    QString()};
}

void CyclerWindow::pollLive() {
    if (!session_) return;
    const bool run = session_->running();
    const QVector<BtsChannelInfo> ch = session_->channels();
    updateChannelTable(ch);
    if (ch.isEmpty()) plot_->setPlaceholder(QStringLiteral("Waiting for the cycler's messages on port %1.").arg(session_->options().port));
    // nothing selected yet: the first channel with records of a running test
    bool pendingSeen = false;
    for (const BtsChannelInfo &c : ch) pendingSeen |= btsChannelName(c.key) == pendingChannel_;
    if (!haveLiveKey_ && (pendingChannel_.isEmpty() || (!pendingSeen && !ch.isEmpty()))) {
        int pick = -1;
        for (int r = 0; r < ch.size() && pick < 0; ++r)
            if (ch[r].records > 0 && (!ch[r].hasStatus || ch[r].status.state == BtsRunning)) pick = r;
        for (int r = 0; r < ch.size() && pick < 0; ++r)
            if (ch[r].records > 0) pick = r;
        if (pick >= 0) channels_->selectRow(pick);   // shows it (selection signal)
    }
    showLiveTest(false);
    const BtsStats st = session_->stats();
    const LiveSession::Options &o = session_->options();
    liveUnknown_->setText(st.unknown.isEmpty() ? QStringLiteral("none")
                                               : QStringLiteral("%1 types (%2)").arg(st.unknown.size()).arg(QFileInfo(session_->unknownFile()).fileName()));
    if (o.source == LiveSession::Network) {
        const QString rec = session_->recordingFile();
        if (!rec.isEmpty()) {
            liveRec_->setText(QFileInfo(rec).fileName());
            liveRec_->setToolTip(QDir::toNativeSeparators(rec));
            statusRight_->setText(QDir::toNativeSeparators(rec));
        }
    }
    QString state;
    const QString last = st.lastTime > 0 ? QDateTime::fromMSecsSinceEpoch(qint64(st.lastTime * 1000)).toString(QStringLiteral("HH:mm:ss")) : QString();
    if (run) {
        if (o.source == LiveSession::Network) {
            state = st.frames == 0 ? QStringLiteral("Listening: waiting for the cycler")
                                   : QStringLiteral("Listening · %1 channels · last message %2").arg(ch.size()).arg(last);
            const double quiet = double(QDateTime::currentMSecsSinceEpoch()) / 1000 - st.lastTime;
            if (st.frames > 0 && quiet > 30) state += QStringLiteral(" · nothing heard for %1 s").arg(qint64(quiet));
        }
        else
            state = QStringLiteral("%1 · %2 % · %3 channels")
                        .arg(o.source == LiveSession::Replay ? QStringLiteral("Replay") : QStringLiteral("Simulated cycler"))
                        .arg(int(session_->progress() * 100)).arg(ch.size());
        if (session_->dropped() > 0) state += QStringLiteral(" · %1 packets dropped by the capture").arg(session_->dropped());
        const QString e = session_->error();
        if (!e.isEmpty()) state += QStringLiteral(" · ") + e;
        statusLeft_->setText(state);
    }
    if (liveWasRunning_ && !run) {
        liveWasRunning_ = false;
        liveTimer_->stop();
        const QString e = session_->error();
        statusLeft_->setText(!e.isEmpty() ? QStringLiteral("Stopped: %1").arg(e)
                             : o.source == LiveSession::Network ? QStringLiteral("Listening stopped")
                                                                : QStringLiteral("Replay finished"));
        showLiveTest(true);   // analysed as finished: peaks followed
        updateButtons();
    }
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
    if (liveRunning()) {
        if (QMessageBox::question(this, QStringLiteral("Quit"), QStringLiteral("Stop listening and quit?")) != QMessageBox::Yes) {
            e->ignore();
            return;
        }
        session_->stop();
    }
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
