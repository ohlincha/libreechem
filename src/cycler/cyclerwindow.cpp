#include "app/instrumentmenu.h"
#include "app/theme.h"
#include "cycler/cyclerwindow.h"
#include "cycler/remote.h"

#include "cycler/channeloverview.h"
#include "cycler/runview.h"
#include "cycler/teststore.h"
#include "core/cycfile.h"
#include "core/cyclesim.h"
#include "cycler/livedialog.h"

#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QDesktopServices>
#include <QTabWidget>
#include <QTabBar>
#include "app/sispinbox.h"
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include "app/thermo.h"

#include <QSettings>
#include <QSpinBox>
#include <QPainter>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTextBrowser>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>

using namespace echem;

namespace {
const QString kBts = QStringLiteral("neware-bts");   // its entry in the instrument menu
// one line, never wrapped or cut at the bottom: too long a text is shortened in the middle, the whole text in the
// tooltip (wrapped labels in the form lost their second line on the BTS PC)
class OneLineLabel : public QLabel {
public:
    using QLabel::QLabel;
    QSize minimumSizeHint() const override { return {fontMetrics().averageCharWidth() * 6, QLabel::minimumSizeHint().height()}; }
    QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(text()) + 4, QLabel::sizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const QRect r = contentsRect();
        const QString shown = fontMetrics().elidedText(text(), elide_, r.width());
        setToolTip(shown == text() ? fullTip_ : (fullTip_.isEmpty() ? text() : fullTip_));
        p.setPen(palette().color(foregroundRole()));
        p.drawText(r, Qt::AlignLeft | Qt::AlignVCenter, shown);
    }

public:
    void setTip(const QString &t) { fullTip_ = t; }
    void setElide(Qt::TextElideMode m) { elide_ = m; }

private:
    QString fullTip_;
    Qt::TextElideMode elide_ = Qt::ElideMiddle;
};

QLabel *section(const QString &t, QWidget *p) {
    auto *l = new QLabel(t.toUpper(), p);
    l->setProperty("role", "section");
    return l;
}
// SI fields (reads "2,5", "500 µAh", "4.2"; writes "2 mAh") except the C-rate, where "C" is not coulomb
QDoubleSpinBox *dspin(QWidget *p, double lo, double hi, double v, int dec, const QString &suffix, double step = 1) {
    QDoubleSpinBox *s;
    if (suffix == QLatin1String(" C")) {
        s = new QDoubleSpinBox(p);
        s->setDecimals(dec);
        s->setSuffix(suffix);
    } else {
        auto *si = new SiSpinBox(p);
        si->setSuffix(suffix);
        s = si;
    }
    s->setRange(lo, hi);
    s->setValue(v);
    s->setSingleStep(step);
    s->setKeyboardTracking(false);
    return s;
}
void showFormRow(QFormLayout *layout, QWidget *field, bool visible) {
    field->setVisible(visible);
    if (auto *label = layout->labelForField(field)) label->setVisible(visible);
}
}  // namespace

CyclerWindow::CyclerWindow() {
    setWindowTitle(QStringLiteral("LibreCycler %1").arg(QApplication::applicationVersion()));
    resize(1536, 864);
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
    instrument_ = new InstrumentMenu({{kBts, QStringLiteral("Neware BTS cycler")}}, bar);
    instrument_->chosen = [this](const QString &, const QString &) {
        if (running_ || liveRunning()) return false;
        sourceChanged();
        return true;
    };
    instrument_->remember = [](const QString& key) { QSettings().setValue(QStringLiteral("gui/instrument_menu"), key); };
    instrument_->restore(QSettings().value(QStringLiteral("gui/instrument_menu")).toString());
    instrument_->setDetected(locateBtsFolder().isEmpty() ? QString() : kBts);   // the PC with BTS and its files
    simBanner_ = new QLabel(QStringLiteral("SIMULATOR"), bar);
    simBanner_->setObjectName(QStringLiteral("simBanner"));
    simBanner_->hide();
    hl->addWidget(logo);
    hl->addWidget(brand);
    hl->addSpacing(10);
    hl->addWidget(instrument_);
    hl->addWidget(simBanner_);
    hl->addStretch(1);
    rl->addWidget(bar);

    tabs_ = new QTabWidget(root);
    tabs_->setObjectName(QStringLiteral("runTabs"));
    tabs_->setDocumentMode(true);
    tabs_->tabBar()->setObjectName(QStringLiteral("runSelector"));
    tabs_->tabBar()->setDrawBase(false);
    tabs_->setTabsClosable(true);
    tabs_->setElideMode(Qt::ElideMiddle);
    auto *body = new QHBoxLayout;
    body->setContentsMargins(8, 0, 8, 0);
    body->addWidget(tabs_, 1);
    body->addWidget(buildRight());
    overview_ = new ChannelOverview(tabs_);
    tabs_->addTab(overview_, QStringLiteral("Overview"));
    tabs_->tabBar()->setTabButton(0, QTabBar::RightSide, nullptr);
    tabs_->tabBar()->setTabButton(0, QTabBar::LeftSide, nullptr);
    rl->addLayout(body, 1);
    connect(overview_, &ChannelOverview::runRequested, this, &CyclerWindow::openLiveRun);
    connect(overview_, &ChannelOverview::nameRequested, this, [this](const BtsTestKey &key, const QString &barcode) {
        nameCell(TestStore::id(key), QStringLiteral("%1, test %2").arg(btsChannelName(key.ch)).arg(key.testId), barcode);
    });
    connect(overview_, &ChannelOverview::cyclesRequested, this, [this](const BtsTestKey &key) {
        if (TestStore::askCycles(this, TestStore::id(key), QStringLiteral("%1, test %2").arg(btsChannelName(key.ch)).arg(key.testId))) pollLive();
    });
    tabs_->tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tabs_->tabBar(), &QWidget::customContextMenuRequested, this, [this](const QPoint &p) {
        auto *view = qobject_cast<RunView *>(tabs_->widget(tabs_->tabBar()->tabAt(p)));
        const QString id = view ? view->property("testStore").toString() : QString();
        if (id.isEmpty()) return;
        const QString where = view->property("where").toString(), barcode = view->data().barcode;
        auto *menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->addAction(QStringLiteral("Name cell…"), this, [this, id, where, barcode] { nameCell(id, where, barcode); })->setProperty("commands", "name");
        menu->popup(tabs_->tabBar()->mapToGlobal(p));
    });
    connect(tabs_, &QTabWidget::tabCloseRequested, this, &CyclerWindow::closeRun);
    connect(tabs_, &QTabWidget::currentChanged, this, [this] {
        updateBanner();
        updateSummary();
        if (!session_) return;
        bool live = false;
        for (auto &[key, tab] : liveTabs_)
            if (tab.view && tab.view == tabs_->currentWidget()) refreshLiveRun(key, tab), live = true;
        if (live) labelRuns();
    });
    setCentralWidget(root);

    statusLeft_ = new QLabel(this);
    statusRight_ = new QLabel(this);
    statusBar()->addWidget(statusLeft_, 1);
    statusBar()->addPermanentWidget(thermo_ = new ThermoLabel(this));
    statusBar()->addPermanentWidget(statusRight_);
    statusBar()->setSizeGripEnabled(false);
    statusRight_->setMaximumWidth(360);
    statusRight_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    statusLeft_->setText(QStringLiteral("Idle"));

    buildMenus();
    poll_ = new QTimer(this);
    poll_->setInterval(500);
    connect(poll_, &QTimer::timeout, this, &CyclerWindow::pollRun);
    liveTimer_ = new QTimer(this);
    liveTimer_->setInterval(1000);
    connect(liveTimer_, &QTimer::timeout, this, &CyclerWindow::pollLive);
    updateButtons();
    updateSummary();   // nothing open: no Summary heading
    remote_ = new CyclerRemote(this);
}

void CyclerWindow::warn(const QString &title, const QString &text) {
    if (said_) *said_ = text;
    else QMessageBox::warning(this, title, text);
}

CyclerWindow::~CyclerWindow() {
    stop_ = true;
    if (worker_ && worker_->joinable()) worker_->join();
    session_.reset();
}

void CyclerWindow::buildMenus() {
    QMenu *file = menuBar()->addMenu(QStringLiteral("&File"));
    const auto chooseFiles = [this](bool join) {
        const QStringList f = QFileDialog::getOpenFileNames(
            this, QStringLiteral("Open cycling data"), QSettings().value(QStringLiteral("lastDir")).toString(),
            QStringLiteral("Cycling data (*.ndax *.nda *.xlsx *.ndc *.csv);;All files (*)"));
        if (f.isEmpty()) return;
        QSettings().setValue(QStringLiteral("lastDir"), QFileInfo(f.first()).absolutePath());
        openFiles(f, join);
    };
    file->addAction(QStringLiteral("Open…"), QKeySequence::Open, this, [chooseFiles] { chooseFiles(false); });
    file->addAction(QStringLiteral("Open and join…"), this, [chooseFiles] { chooseFiles(true); });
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
    file->addAction(QStringLiteral("Open capture folder…"), this, [this] {
        const QString dir = session_ && !session_->options().recordDir.isEmpty()
                            ? session_->options().recordDir : LiveDialog::savedCaptureDir();
        if (!QDir().mkpath(dir) || !QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(dir).absolutePath())))
            QMessageBox::warning(this, QStringLiteral("Capture folder"),
                                 QStringLiteral("Could not open %1.").arg(QDir::toNativeSeparators(dir)));
    });
    file->addSeparator();
    file->addAction(QStringLiteral("USB thermometer…"), this, [this] { thermo_->edit(); });
    file->addAction(QStringLiteral("Quit"), QKeySequence::Quit, this, &QWidget::close);
    Theme::addAppearanceMenu(menuBar(), this);
    QMenu *help = menuBar()->addMenu(QStringLiteral("&Help"));
    help->addAction(QStringLiteral("Instructions"), this, [this] { showHelp(QStringLiteral("index")); });
    help->addAction(QStringLiteral("Methods"), this, [this] { showHelp(QStringLiteral("methods")); });
    help->addAction(QStringLiteral("References"), this, [this] { showHelp(QStringLiteral("references")); });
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

QWidget *CyclerWindow::buildRight() {
    auto *w = new QWidget(this);
    w->setObjectName(QStringLiteral("sidePanel"));
    w->setProperty("side", "right");
    w->setFixedWidth(272);
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(12, 8, 12, 8);   // all of it fits a screen 768 pixels high
    l->addWidget(section(QStringLiteral("Cell"), w));
    cell_ = new QLineEdit(w);
    cell_->setObjectName(QStringLiteral("sampleName"));
    cell_->setPlaceholderText(QStringLiteral("Cell name"));
    l->addWidget(cell_);
    l->addSpacing(2);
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

    l->addSpacing(4);
    simBox_ = new QWidget(w);
    simBox_->setProperty("compact", true);
    auto *sf = new QFormLayout(simBox_);
    sf->setContentsMargins(0, 0, 0, 6);
    sf->setVerticalSpacing(4);
    sf->addRow(section(QStringLiteral("Simulator"), simBox_));
    simKind_ = new QComboBox(simBox_);
    simKind_->setObjectName(QStringLiteral("simKind"));
    simKind_->addItem(QStringLiteral("One cell"), 0);   // 0: a cell with the schedule below, else the unit's channels
    simKind_->addItem(QStringLiteral("8 channels"), 8);
    simKind_->addItem(QStringLiteral("24 channels"), 24);
    simSpeed_ = new QComboBox(simBox_);
    simSpeed_->setObjectName(QStringLiteral("simSpeed"));
    for (const auto &[name, v] : {std::pair{"× 60", 60.0}, {"× 600", 600.0}, {"× 3600", 3600.0}, {"As fast as possible", 0.0}})
        simSpeed_->addItem(QString::fromUtf8(name), v);
    simSpeed_->setCurrentIndex(1);
    sf->addRow(QStringLiteral("Simulate"), simKind_);
    sf->addRow(QStringLiteral("Speed"), simSpeed_);
    l->addWidget(simBox_);
    connect(simKind_, &QComboBox::currentIndexChanged, this, &CyclerWindow::sourceChanged);

    scheduleBox_ = new QWidget(w);
    scheduleBox_->setProperty("compact", true);
    auto *sb = new QVBoxLayout(scheduleBox_);
    sb->setContentsMargins(0, 0, 0, 0);
    sb->addWidget(section(QStringLiteral("Schedule"), scheduleBox_));
    auto *f = new QFormLayout;
    f->setContentsMargins(0, 0, 0, 0);
    f->setVerticalSpacing(4);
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
    liveDetails_ = new QFormLayout;
    liveDetails_->setContentsMargins(0, 4, 0, 0);
    liveDetails_->setRowWrapPolicy(QFormLayout::DontWrapRows);
    liveDetails_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    auto *mode = new QLabel(QStringLiteral("Listen"), liveBox_);
    liveSource_ = new OneLineLabel(QStringLiteral("—"), liveBox_);
    liveRec_ = new OneLineLabel(QStringLiteral("—"), liveBox_);
    liveUnknown_ = new OneLineLabel(QStringLiteral("—"), liveBox_);
    liveBts_ = new OneLineLabel(QStringLiteral("—"), liveBox_);
    static_cast<OneLineLabel *>(liveRec_)->setElide(Qt::ElideLeft);   // a recording's time and number are at its end
    for (QLabel *x : {liveSource_, liveRec_, liveUnknown_, liveBts_}) x->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    liveDetails_->addRow(mode);
    liveDetails_->addRow(QStringLiteral("Source"), liveSource_);
    liveDetails_->addRow(QStringLiteral("Recording"), liveRec_);
    liveDetails_->addRow(QStringLiteral("Unknown types"), liveUnknown_);
    liveDetails_->addRow(QStringLiteral("BTS files"), liveBts_);
    lb->addLayout(liveDetails_);
    l->addWidget(liveBox_);

    summaryBox_ = new QWidget(w);
    auto *sl = new QVBoxLayout(summaryBox_);
    sl->setContentsMargins(0, 2, 0, 0);
    sl->addWidget(section(QStringLiteral("Summary"), summaryBox_));
    // in a box of its own that scrolls when the space left over is short: the panel's other fields keep their height
    // (a wrapped label asked for its full height and squeezed the schedule's fields over each other), no text is cut
    auto *sumScroll = new QScrollArea(summaryBox_);
    sumScroll->setObjectName(QStringLiteral("summaryScroll"));
    sumScroll->setWidgetResizable(true);
    sumScroll->setFrameShape(QFrame::NoFrame);
    sumScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sumScroll->setMinimumHeight(48);
    summary_ = new QLabel(sumScroll);
    summary_->setTextFormat(Qt::RichText);
    summary_->setWordWrap(true);
    summary_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    sumScroll->setWidget(summary_);
    sl->addWidget(sumScroll, 1);
    l->addWidget(summaryBox_, 1);
    connect(measure_, &QPushButton::clicked, this, [this] {
        if (simulatedCell()) startSimulation();
        else if (instrument_->simulator()) startSimulatedCycler(simKind_->currentData().toInt(), simSpeed_->currentData().toDouble());
        else if (instrument_->key() == kBts) startLive();
    });
    sourceChanged();
    connect(stop_btn_, &QPushButton::clicked, this, &CyclerWindow::stopRun);
    connect(clear_, &QPushButton::clicked, this, &CyclerWindow::clearOverview);
    connect(cell_, &QLineEdit::textChanged, this, &CyclerWindow::updateButtons);
    return w;
}

RunView *CyclerWindow::addRun(const QString &title, RunSource source) {
    auto *view = new RunView(title, source != RunSource::File, tabs_);
    view->setProperty("runSource", int(source));
    const int i = tabs_->addTab(view, title);
    tabs_->setTabToolTip(i, title);
    tabs_->setCurrentIndex(i);
    if (requestedView_ >= 0) view->showView(requestedView_);
    connect(view, &RunView::message, statusBar(), [this](const QString &text) { statusBar()->showMessage(text, 5000); });
    connect(view, &RunView::summaryChanged, this, [this, view] {
        if (tabs_->currentWidget() == view) updateSummary();
    });
    return view;
}

void CyclerWindow::closeRun(int index) {
    auto *view = qobject_cast<RunView *>(tabs_->widget(index));
    if (!view) return;
    if (view == simulation_) simulation_ = nullptr;
    for (auto it = liveTabs_.begin(); it != liveTabs_.end(); ++it)
        if (it->second.view == view) {
            liveTabs_.erase(it);
            break;
        }
    tabs_->removeTab(index);
    view->deleteLater();
}

void CyclerWindow::closeLiveTabs() {
    for (const auto &entry : liveTabs_) {
        auto *view = entry.second.view;
        tabs_->removeTab(tabs_->indexOf(view));
        view->deleteLater();
    }
    liveTabs_.clear();
}

CyclerWindow::RunSource CyclerWindow::sessionSource() const {
    if (!session_) return RunSource::File;
    switch (session_->options().source) {
    case LiveSession::Network: return RunSource::Live;
    case LiveSession::Replay: return RunSource::Replay;
    case LiveSession::Simulated: return RunSource::Simulator;
    }
    return RunSource::File;
}

void CyclerWindow::updateSummary() {
    const auto *view = qobject_cast<RunView *>(tabs_->currentWidget());
    const QString html = view ? view->summaryHtml() : QString();
    summary_->setText(html);
    // an empty box keeps its place (it holds the panel's free space); its heading only with something under it
    for (QObject *c : summaryBox_->children())
        if (auto *h = qobject_cast<QLabel *>(c)) h->setVisible(!html.isEmpty());
}

void CyclerWindow::updateBanner() {
    const auto *view = qobject_cast<RunView *>(tabs_->currentWidget());
    const auto source = view ? RunSource(view->property("runSource").toInt()) : sessionSource();
    switch (source) {
    case RunSource::Simulator: simBanner_->setText(QStringLiteral("SIMULATOR")); break;
    case RunSource::Live: simBanner_->setText(QStringLiteral("LISTENING")); break;
    case RunSource::Replay: simBanner_->setText(QStringLiteral("REPLAY")); break;
    case RunSource::File: break;
    }
    // LISTENING only while it does; simulated and replayed data keep their label as long as they are shown
    simBanner_->setVisible(source != RunSource::File && (source != RunSource::Live || liveRunning()));
}

void CyclerWindow::openFiles(const QStringList &paths, bool join) {
    QVector<CyclerData> parts;
    QStringList errors, used;
    for (const QString &p : paths) {
        CyclerData d;
        QString error;
        if (!readCyclerFile(p, &d, &error)) {
            errors << error;
            continue;
        }
        BtsTestKey key;
        if (!join && d.testId > 0) {   // the time left of this test, also in a later session
            TestStore::setPlan(TestStore::id(d), d.plan);
        }
        // any export of a test heard tells its schedule, also one made before listening began
        if (!join && session_ && session_->options().source != LiveSession::Simulated && !d.plan.isEmpty())
            for (const auto &c : session_->overviewSnapshot().channels)
                if (const BtsTestKey k{c.key, c.testId}; c.testId && TestStore::id(k) == TestStore::id(d)) session_->setPlan(k, d.plan, true);
        if (!join && session_ && session_->merge(d, &key)) {
            TestStore::setPlan(TestStore::id(key), d.plan);   // (a file without the sub-unit's number)
            if (!liveTimer_->isActive()) pollLive();
            openLiveRun(key);
        } else if (join) {
            parts << d;
            used << p;
        } else {
            auto *view = addRun(QFileInfo(p).completeBaseName());
            view->setProperty("testStore", TestStore::id(d));
            view->setProperty("where", QFileInfo(p).fileName());
            view->setProperty("title", QFileInfo(p).completeBaseName());
            view->setData(d, {p});
            labelRuns();
        }
    }
    if (!join && session_ && !liveTimer_->isActive()) pollLive();   // a schedule read, or none: said on the overview at once
    if (!parts.isEmpty()) {
        const CyclerData joined = joinRuns(parts);
        auto *view = addRun(QFileInfo(used.first()).completeBaseName());
        view->setProperty("testStore", TestStore::id(joined));
        view->setProperty("where", QFileInfo(used.first()).fileName());
        view->setProperty("title", QFileInfo(used.first()).completeBaseName());
        view->setData(joined, used);
        labelRuns();
    }
    if (!errors.isEmpty()) warn(QStringLiteral("Open"), errors.join(QLatin1Char('\n')));
}

void CyclerWindow::startSimulation() {
    if (running_ || liveRunning()) return;
    // the schedule from the panel
    const double cap = capMah_->value() / 1e3;
    CycleSchedule sch = CycleSchedule::standard(cap, cRate_->value(), nCycles_->value());
    sch.steps[0].vLimit = vHigh_->value();
    sch.steps[2].vLimit = vLow_->value();
    sch.steps[1].duration = sch.steps[3].duration = restMin_->value() * 60;
    if (restMin_->value() == 0) sch.steps.remove(3), sch.steps.remove(1);
    // a rate test in the simulator (screenshots, tests): LIBRECYCLER_SIM_RATES=0.2,0.5,1,2,5 (factors of the panel's
    // rate), three cycles each
    if (qEnvironmentVariableIsSet("LIBRECYCLER_SIM_RATES")) {
        const QStringList f = qEnvironmentVariable("LIBRECYCLER_SIM_RATES").split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString &x : f) sch.rateBlocks << qMakePair(3, x.toDouble());
        sch.cycles = int(f.size()) * 3;
    }
    // where it is saved
    QString name = cell_->text().trimmed();
    if (name.isEmpty()) name = QStringLiteral("Simulated cell");
    cell_->setText(name);
    const QString dir = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath(QStringLiteral("LibreCycler/") + name);
    QDir().mkpath(dir);
    runPath_ = QDir(dir).filePath(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HHmmss")) + QStringLiteral(".csv"));
    savedCount_ = 0;
    if (session_) clearOverview();
    instrument_->select(InstrumentMenu::simulatorKey());
    simKind_->setCurrentIndex(0);
    sourceChanged();
    cell_->setText(name);
    simulation_ = addRun(name, RunSource::Simulator);
    {
        std::lock_guard<std::mutex> g(mx_);
        live_ = {};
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
    bool done;
    {
        std::lock_guard<std::mutex> g(mx_);
        snap = live_;
        done = finished_;
    }
    if (!snap.isEmpty()) {
        const int k = snap.size() - 1;
        statusLeft_->setText(QStringLiteral("Simulator: cycle %1 · %2 · %3 V · %4 mA")
                                 .arg(snap.cycle[k]).arg(stepName(snap.kind[k])).arg(snap.v[k], 0, 'f', 3).arg(snap.i[k] * 1e3, 0, 'f', 3));
        // estimated finish, from the time per cycle so far
        if (snap.cycle[k] > 1 && !done) {
            const double perCycle = snap.t[k] / (snap.cycle[k] - 1 + 0.5);
            const double speed = qEnvironmentVariableIsSet("LIBRECYCLER_SIM_SPEED") ? qEnvironmentVariable("LIBRECYCLER_SIM_SPEED").toDouble() : 3600;
            if (speed > 0) {
                const double left = std::max(0.0, perCycle * nCycles_->value() - snap.t[k]) / speed;
                finish_->setText(QStringLiteral("Estimated finish: %1").arg(QDateTime::currentDateTime().addSecs(qint64(left)).toString(QStringLiteral("HH:mm"))));
            }
        }
        // saved as it comes in (every few hundred records) and at the end
        if (done || snap.size() - savedCount_ > 500) {
            QString err;
            if (writeCyclerCsv(runPath_, snap, &err)) savedCount_ = snap.size();
            else statusLeft_->setText(err);
        }
        snap.path = runPath_;
        statusRight_->setText(QFileInfo(runPath_).fileName());
        statusRight_->setToolTip(runPath_);
        if (simulation_) simulation_->setData(snap, {runPath_}, !done);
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

void CyclerWindow::clearOverview() {
    if (running_ || liveRunning()) return;
    session_.reset();
    closeLiveTabs();
    sourceChanged();
    liveTimer_->stop();
    pendingChannel_.clear();
    overview_->setChannels({}, 0, QStringLiteral("Open cycling data, or choose the cycler or the simulator at the top left."));
    for (QLabel *label : {liveSource_, liveRec_, liveUnknown_, liveBts_}) label->setText(QStringLiteral("—"));
    cell_->clear();
    updateBanner();
    statusRight_->clear();
    statusRight_->setToolTip({});
    statusLeft_->setText(QStringLiteral("Idle"));
    updateButtons();
}

void CyclerWindow::updateButtons() {
    const bool run = running_, listening = liveRunning();
    const bool files = instrument_->filesOnly();
    measure_->setEnabled(!run && !listening && !files);
    measure_->setToolTip(files ? QStringLiteral("Choose the cycler or the simulator at the top left") : QString());
    stop_btn_->setEnabled(run || listening);
    clear_->setEnabled(!run && !listening && (session_ || !cell_->text().isEmpty()));
    for (QWidget *w : scheduleWidgets_) w->setEnabled(!run);
    for (QWidget *w : {static_cast<QWidget *>(instrument_), static_cast<QWidget *>(simKind_), static_cast<QWidget *>(simSpeed_)})
        w->setEnabled(!run && !listening);
    if (replayAct_) replayAct_->setEnabled(!run && !listening);
    cell_->setReadOnly(run || listening || !simulatedCell());
    cell_->setPlaceholderText(session_ && !simulatedCell() ? QStringLiteral("Multiple channels")
                              : files || simulatedCell() ? QStringLiteral("Cell name") : QStringLiteral("From the cycler"));
}

bool CyclerWindow::simulatedCell() const { return instrument_->simulator() && simKind_->currentData().toInt() == 0; }

void CyclerWindow::sourceChanged() {
    const bool sim = instrument_->simulator(), cell = simulatedCell();
    measure_->setText(instrument_->key() == kBts ? QStringLiteral("Start live session…")
                      : sim && !cell ? QStringLiteral("Start live session") : QStringLiteral("Measure"));
    simBox_->setVisible(sim);
    if (auto *f = qobject_cast<QFormLayout *>(simBox_->layout())) showFormRow(f, simSpeed_, !cell);
    scheduleBox_->setVisible(cell);
    liveBox_->setVisible(instrument_->key() == kBts || (!sim && session_ && session_->options().source != LiveSession::Simulated));   // (the simulator's settings say what it plays)
    showFormRow(liveDetails_, liveSource_, session_ != nullptr);
    showFormRow(liveDetails_, liveRec_, session_ && session_->options().source == LiveSession::Network);
    showFormRow(liveDetails_, liveUnknown_, session_ && !session_->stats().unknown.isEmpty());
    showFormRow(liveDetails_, liveBts_, session_ && (session_->options().source == LiveSession::Network ||
                                                     !session_->btsFolder().isEmpty()));
    if (overview_) updateButtons();
}

void CyclerWindow::startLive() {
    if (running_ || liveRunning()) return;
    LiveDialog d(this);
    if (d.exec() != QDialog::Accepted) return;
    LiveSession::Options o;
    o.source = LiveSession::Network;
    o.iface = d.iface();
    o.ifaceLabel = d.ifaceLabel();
    o.port = d.port();
    o.recordDir = d.recordDir();
    startSession(o);
}

void CyclerWindow::startSimulatedCycler(int channels, double speed) {
    LiveSession::Options o;
    o.source = LiveSession::Simulated;
    o.sim.cycles = 30;
    o.sim.channels = channels;
    if (channels == 24) {
        o.sim.protectionChannel = 5;
        o.sim.silentChannel = 12;
    }
    o.speed = speed;
    startSession(o);
}

void CyclerWindow::startReplay(const QString &path, double speed) {
    if (path == QLatin1String("sim") || path == QLatin1String("sim24"))
        return startSimulatedCycler(path == QLatin1String("sim24") ? 24 : 8, speed);
    LiveSession::Options o;
    o.source = LiveSession::Replay;
    o.path = path;
    o.speed = speed;
    startSession(o);
}

void CyclerWindow::startSession(const LiveSession::Options &options) {
    if (running_ || liveRunning()) return;
    // BTS's own files on this PC fill in the history: found automatically when listening on the network (or the
    // folder set in the live-session dialog); LIBRECYCLER_BTSDIR=folder for replays and tests
    LiveSession::Options o = options;
    if (o.btsDir.isEmpty()) {
        if (o.source == LiveSession::Network) {
            o.btsDir = LiveDialog::btsFolder();
        } else if (qEnvironmentVariableIsSet("LIBRECYCLER_BTSDIR")) {
            o.btsDir = locateBtsFolder();
            o.btsAllFiles = true;
        }
    }
    // the readings beside the cells: kept in the recording folder while listening; a replayed capture takes those beside it
    thermo_->setSimulated(o.source == LiveSession::Simulated);
    o.temperatures = std::make_shared<echem::TemperatureLog>(
        o.source == LiveSession::Network  ? QDir(o.recordDir).filePath(QStringLiteral("temperature.csv"))
        : o.source == LiveSession::Replay ? QFileInfo(o.path).dir().filePath(QStringLiteral("temperature.csv")) : QString());
    auto session = std::make_unique<LiveSession>(o);
    QString err;
    if (!session->start(&err)) {
        warn(QStringLiteral("Live session"),
                             o.source == LiveSession::Network ? QStringLiteral("%1\n\n%2").arg(err, captureHelp()) : err);
        return;
    }
    closeLiveTabs();
    TestStore::setSimulated(o.source == LiveSession::Simulated);
    plansSeen_.clear();
    plansKept_.clear();
    session_ = std::move(session);
    thermo_->setLog(o.source == LiveSession::Network ? o.temperatures : nullptr);   // until the session ends: pollLive()
    tabs_->setCurrentIndex(0);
    // the menu shows what runs, also when started from File or the command line (a replay is a file)
    instrument_->select(o.source == LiveSession::Network     ? kBts
                        : o.source == LiveSession::Simulated ? InstrumentMenu::simulatorKey() : InstrumentMenu::filesKey());
    if (o.source == LiveSession::Simulated) {
        if (simKind_->findData(o.sim.channels) < 0) simKind_->addItem(QStringLiteral("%1 channels").arg(o.sim.channels), o.sim.channels);
        simKind_->setCurrentIndex(simKind_->findData(o.sim.channels));
    }
    sourceChanged();
    pendingChannel_ = qEnvironmentVariable("LIBRECYCLER_CHANNEL");
    sessionEmpty_ = o.source == LiveSession::Network ? QStringLiteral("Waiting for channels on port %1.").arg(o.port)
                                                     : QStringLiteral("Waiting for channels.");
    overview_->setChannels({}, 0, sessionEmpty_);
    cell_->clear();
    const QString speed = o.speed > 0 ? QStringLiteral("× %1").arg(o.speed) : QStringLiteral("as fast as possible");
    if (o.source == LiveSession::Network) {
        // the address and port; the interface's name only in the tooltip ("Ethernet — 192.168.1.250" → 192.168.1.250)
        const QString addr = o.ifaceLabel.section(QStringLiteral(" — "), -1).trimmed();
        liveSource_->setText(QStringLiteral("%1, port %2").arg(addr).arg(o.port));
        static_cast<OneLineLabel *>(liveSource_)->setTip(QStringLiteral("%1, port %2").arg(o.ifaceLabel).arg(o.port));
        liveRec_->setText(QDir::toNativeSeparators(o.recordDir));
    } else if (o.source == LiveSession::Replay) {
        liveSource_->setText(QStringLiteral("%1 (%2)").arg(QFileInfo(o.path).fileName(), speed));
        liveRec_->setText(QStringLiteral("—"));
    } else {
        liveSource_->setText(QStringLiteral("Simulated cycler, %1 channels (%2)").arg(o.sim.channels).arg(speed));
        liveRec_->setText(QStringLiteral("—"));
    }
    liveUnknown_->setText(QStringLiteral("none"));
    // short in the panel (its last folder); the whole path in the tooltip
    liveBts_->setText(o.btsDir.isEmpty() ? QStringLiteral("not found on this PC")
                                         : QStringLiteral("found (%1)").arg(QDir(o.btsDir).dirName()));
    static_cast<OneLineLabel *>(liveBts_)->setTip(QDir::toNativeSeparators(o.btsDir));
    updateBanner();
    statusLeft_->setText(sessionEmpty_);
    statusRight_->clear();
    statusRight_->setToolTip({});
    liveTimer_->start();
    updateButtons();
}

void CyclerWindow::openLiveRun(const BtsTestKey &key) {
    if (!session_) return;
    auto &tab = liveTabs_[key];
    if (!tab.view) {
        tab.view = addRun(QStringLiteral("%1 · %2").arg(btsChannelName(key.ch)).arg(key.testId), sessionSource());
        tab.view->setProperty("testStore", TestStore::id(key));
        connect(tab.view, &RunView::cyclesInTotalTyped, this, [this, id = TestStore::id(key)](int n) {
            TestStore::setCyclesInTotal(id, n);
            pollLive();
            labelRuns();
        });
        tab.view->setProperty("where", QStringLiteral("%1, test %2").arg(btsChannelName(key.ch)).arg(key.testId));
    } else {
        tabs_->setCurrentWidget(tab.view);
    }
    refreshLiveRun(key, tab);
    labelRuns();
}

void CyclerWindow::nameCell(const QString &id, const QString &where, const QString &barcode) {
    if (!TestStore::ask(this, id, where, barcode)) return;
    labelRuns();
    if (session_) {
        const auto s = session_->overviewSnapshot();
        overview_->setChannels(s.channels, s.captureTime, sessionEmpty_);
    }
}

// Names, titles and time left of the open runs. A live run is "1-6 · name", its whole identity in the tooltip; a file
// keeps its file name, with a name typed for it after it.
void CyclerWindow::labelRuns() {
    const auto title = [this](RunView *view, const QString &text, const QString &tip) {
        const int i = tabs_->indexOf(view);
        QString t = text;
        t.replace(QLatin1Char('&'), QLatin1String("&&"));   // no shortcut letter
        if (tabs_->tabText(i) != t) tabs_->setTabText(i, t);
        if (tabs_->tabToolTip(i) != tip) tabs_->setTabToolTip(i, tip);
    };
    LiveSession::OverviewSnapshot s{};
    if (session_) s = session_->overviewSnapshot();
    const bool withUnit = btsSeveralUnits(s.channels);
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *view = qobject_cast<RunView *>(tabs_->widget(i));
        const QString id = view ? view->property("testStore").toString() : QString();
        if (id.isEmpty()) continue;
        const auto live = std::find_if(liveTabs_.cbegin(), liveTabs_.cend(), [view](const auto &t) { return t.second.view == view; });
        const auto c = live == liveTabs_.cend() ? s.channels.cend()
                                                : std::find_if(s.channels.cbegin(), s.channels.cend(), [&](const auto &x) {
                                                      return x.key == live->first.ch && x.testId == live->first.testId;
                                                  });
        const QString name = TestStore::cellName(id, c != s.channels.cend() && !c->barcode.isEmpty() ? c->barcode : view->data().barcode);
        view->setCellName(name);
        if (live == liveTabs_.cend()) {
            const QString typed = TestStore::name(id).value_or(QString()), file = view->property("title").toString();
            title(view, typed.isEmpty() ? file : QStringLiteral("%1 · %2").arg(file, shortened(typed, 24)), plainTip({file, name}));
            continue;
        }
        const BtsTestKey &key = live->first;
        const QString number = btsShortName(key.ch, withUnit);
        title(view, name.isEmpty() ? number : QStringLiteral("%1 · %2").arg(number, shortened(name, 24)),
              plainTip({name, btsChannelLabel(key.ch), QStringLiteral("Test %1").arg(key.testId)}));
        const LeftText left = c == s.channels.cend() ? LeftText() : LeftText(*c, s.captureTime);
        view->setTimeLeft(left.lines().join(QLatin1Char('\n')),
                          left.tip.isEmpty() ? QString() : plainTip({left.tip}));
        view->setCyclesInTotal(c != s.channels.cend() && (!c->hasPlan || c->left.state == TimeLeft::NoMatch || c->left.fromCycles) && left.runs,
                               TestStore::cyclesInTotal(id));
    }
}

void CyclerWindow::refreshLiveRun(const BtsTestKey &key, LiveTab &tab) {
    auto snapshot = session_->testSnapshot(key, tab.state);
    if (!snapshot) return;
    tab.state = snapshot->state;
    auto &data = snapshot->data;
    if (session_->options().source == LiveSession::Simulated) data.instrument = kSimulatedCycler;
    if (data.activeMassG <= 0 && session_->options().source == LiveSession::Simulated) data.activeMassG = session_->options().sim.activeMassG;
    tab.view->setData(std::move(data), snapshot->files, snapshot->state.unfinished, liveFindings(*snapshot));
}

QVector<Finding> CyclerWindow::liveFindings(const LiveSession::TestSnapshot &snapshot) const {
    QVector<Finding> findings;
    auto hm = [](double s) { return QStringLiteral("%1 h").arg(s / 3600, 0, 'f', 1); };
    const bool btsFiles = session_ && !session_->btsFolder().isEmpty();
    const QString advice = btsFiles ? QStringLiteral("BTS's own file for this test fills them in, usually within minutes.")
                                    : QStringLiteral("The test's .ndax file fills them in.");
    bool before = false;
    quint64 missed = 0;
    QString missedText;
    for (const BtsGap &g : snapshot.gaps) {
        if (g.outsideWindow) {
            findings << Finding{Finding::Note,
                                QStringLiteral("The live window starts at record %1. Earlier records are outside this view.").arg(g.to + 1),
                                {}};
        } else if (g.beforeListening) {
            before = true;
            findings << Finding{Finding::Warning,
                                        QStringLiteral("Records 1–%1 (test time 0–%2) were made before listening began: "
                                                       "retention and fade are relative to the first cycle heard.")
                                            .arg(g.to).arg(hm(g.tAfter)),
                                        advice};
        } else {
            missed += quint64(g.to) - g.from + 1;
            if (missedText.size() < 120)
                missedText += QStringLiteral("%1%2–%3 (%4)").arg(missedText.isEmpty() ? QString() : QStringLiteral(", "))
                                  .arg(g.from).arg(g.to).arg(hm(g.tBefore));
        }
    }
    if (missed > 0)
        findings << Finding{Finding::Warning, QStringLiteral("%1 records missed while listening: %2.").arg(missed).arg(missedText), advice};
    for (const QString &h : snapshot.history) findings << Finding{Finding::Note, h, QString()};
    if (before || missed > 0)
        for (const QString &p : snapshot.fileProblems) findings << Finding{Finding::Note, p, QString()};
    const auto &st = snapshot.state;
    if (st.holes > 0)
        findings << Finding{Finding::Note,
                                    QStringLiteral("The capture missed %1 bytes in %2 places (shown as missed records).")
                                        .arg(st.lostBytes).arg(st.holes),
                                    QString()};
    return findings;
}

void CyclerWindow::pollLive() {
    if (!session_) return;
    auto [ch, now, run, st] = session_->overviewSnapshot();
    // each test's schedule is kept with its name: known again after a restart
    bool added = false;
    for (const auto &c : std::as_const(ch)) {
        const QString id = TestStore::id(BtsTestKey{c.key, c.testId});
        if (const int n = TestStore::cyclesInTotal(id); !id.isEmpty() && n != c.cyclesInTotal) session_->setCyclesInTotal({c.key, c.testId}, n), added = true;
        if (id.isEmpty() || session_->options().source == LiveSession::Simulated) continue;
        const bool known = c.hasPlan;
        if (!plansSeen_.contains(id)) {   // once per test
            plansSeen_ << id;
            const CyclePlan kept = known ? CyclePlan{} : TestStore::plan(id);
            if (!kept.isEmpty()) session_->setPlan({c.key, c.testId}, kept), added = true;
        }
        if (known && !plansKept_.contains(id)) {
            plansKept_ << id;
            TestStore::setPlan(id, session_->plan({c.key, c.testId}));
        }
    }
    if (added) ch = session_->overviewSnapshot().channels;
    overview_->setChannels(ch, now, sessionEmpty_);
    if (!pendingChannel_.isEmpty() && overview_->openChannel(pendingChannel_)) pendingChannel_.clear();
    for (auto &[key, tab] : liveTabs_)
        if (tab.view == tabs_->currentWidget()) refreshLiveRun(key, tab);
    labelRuns();
    const LiveSession::Options &o = session_->options();
    showFormRow(liveDetails_, liveUnknown_, !st.unknown.isEmpty());
    liveUnknown_->setText(o.source == LiveSession::Network && !st.unknown.isEmpty()
                          ? QStringLiteral("%1 (unknown-messages.csv)").arg(st.unknown.size())
                          : QString::number(st.unknown.size()));
    if (o.source == LiveSession::Network) {
        const QString rec = session_->recordingFile();
        if (!rec.isEmpty()) {
            liveRec_->setText(QFileInfo(rec).completeBaseName());
            static_cast<OneLineLabel *>(liveRec_)->setTip(QDir::toNativeSeparators(rec));
            statusRight_->setText(QFileInfo(rec).fileName());
            statusRight_->setToolTip(QDir::toNativeSeparators(rec));
        }
    }
    QString state;
    const QString last = st.lastTime > 0 ? QDateTime::fromMSecsSinceEpoch(qint64(st.lastTime * 1000)).toString(QStringLiteral("HH:mm:ss")) : QString();
    if (run) {
        if (o.source == LiveSession::Network) {
            state = st.frames == 0 ? QStringLiteral("Listening: waiting for the cycler")
                                   : QStringLiteral("Listening · %1 channels · last message %2").arg(ch.size()).arg(last);
            const double quiet = now - st.lastTime;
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
    if (!run) {
        liveTimer_->stop();
        thermo_->setLog(nullptr);   // stopped, or ended by itself
        const QString e = session_->error();
        const bool finished = session_->progress() >= 1;
        const QString end = o.source == LiveSession::Network ? QStringLiteral("Listening stopped")
                            : o.source == LiveSession::Simulated
                                ? (finished ? QStringLiteral("Simulation finished") : QStringLiteral("Simulation stopped"))
                                : (finished ? QStringLiteral("Replay finished") : QStringLiteral("Replay stopped"));
        updateBanner();
        statusLeft_->setText(e.isEmpty() ? end : QStringLiteral("Stopped: %1").arg(e));
        if (ch.isEmpty()) {
            sessionEmpty_ = e.isEmpty() ? QStringLiteral("No channels heard.") : e;
            overview_->setChannels(ch, now, sessionEmpty_);
        }
        updateButtons();
    }
}

void CyclerWindow::showView(int view) {
    requestedView_ = view;
    if (auto *run = qobject_cast<RunView *>(tabs_->currentWidget())) run->showView(view);
}

QTextBrowser *CyclerWindow::showHelp(const QString &page) {
    auto *b = new QTextBrowser;
    b->setAttribute(Qt::WA_DeleteOnClose);
    b->setWindowTitle(QStringLiteral("LibreCycler help"));
    b->setOpenExternalLinks(true);
    b->setSource(QUrl(QStringLiteral("qrc:/help/%1.html").arg(page)));
    b->resize(760, 680);
    b->show();
    return b;
}

void CyclerWindow::closeEvent(QCloseEvent *e) {
    if (liveRunning()) {
        if (!quitYes_ && QMessageBox::question(this, QStringLiteral("Quit"), QStringLiteral("Stop listening and quit?")) != QMessageBox::Yes) {
            e->ignore();
            return;
        }
        session_->stop();
    }
    if (running_) {
        if (!quitYes_ && QMessageBox::question(this, QStringLiteral("Quit"), QStringLiteral("Stop the run and quit?")) != QMessageBox::Yes) {
            e->ignore();
            return;
        }
        stop_ = true;
        if (worker_ && worker_->joinable()) worker_->join();
        pollRun();
    }
    e->accept();
}
