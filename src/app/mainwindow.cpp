#include "calibrationdialog.h"
#include "app/exportquestion.h"
#include "app/mainwindow.h"
#include "core/traffic.h"

#include <QFontDatabase>
#include <QPlainTextEdit>
#include "core/g1010enc.h"
#include "app/remote.h"
#include "app/windowcommands.h"

#include "app/acqviews.h"
#include "core/eis.h"
#include "core/g1010dev.h"
#include "app/helpwindow.h"
#include "app/instrumentmenu.h"
#include "app/runner.h"
#include "app/theme.h"
#include "core/simcell.h"
#include "app/pages.h"
#include "app/plot.h"
#include "app/samples.h"

#include <QApplication>
#include <QTimer>
#include "core/usblink.h"
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QStandardPaths>
#include <QDateTime>
#include <QFileDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QCloseEvent>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QHeaderView>
#include <QPageLayout>
#include <QPainter>
#include <QPdfWriter>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QScreen>
#include <QSet>
#include "app/thermo.h"

#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

using namespace echem;

namespace {
// holds the method pages: as tall as the page shown needs at the width it has (wrapped notes included), so the panel
// scrolls only when that page does not fit, never because another page is taller
class StepsBox : public QWidget {
public:
    StepsBox(QStackedWidget *stack, QWidget *parent) : QWidget(parent), stack_(stack) {
        auto *l = new QVBoxLayout(this);
        l->setContentsMargins(0, 0, 0, 0);
        l->setSizeConstraint(QLayout::SetNoConstraint);   // not the tallest page's minimum
        l->addWidget(stack);
    }
    QSize minimumSizeHint() const override { return {0, need(width())}; }
    QSize sizeHint() const override { return {400, need(width())}; }
    int heightForWidth(int w) const override { return need(w); }

private:
    int need(int w) const {
        QWidget *c = stack_->currentWidget();
        if (!c || !c->layout()) return 0;
        if (w <= 0) w = 400;
        return c->layout()->hasHeightForWidth() ? c->layout()->totalHeightForWidth(w) : c->layout()->totalMinimumSize().height();
    }
    QStackedWidget *stack_;
};

QString esc(const QString &s) { return s.toHtmlEscaped(); }
// the method's references, from its help page ("[1] A. Author, Title, J. 1 (2000) 1.")
QStringList referencesFor(const QString &topic) {
    QFile f(QStringLiteral(":/help/%1.html").arg(topic));
    if (!f.open(QIODevice::ReadOnly)) return {};
    QString html = QString::fromUtf8(f.readAll());
    const int at = int(html.indexOf(QLatin1String("<h3>References</h3>")));
    if (at < 0) return {};
    html = html.mid(at + 19);
    for (const char *end : {"<h3>", "<p class=\"see\">"}) {   // the next section, or the link to the References page
        const int next = int(html.indexOf(QLatin1String(end)));
        if (next >= 0) html.truncate(next);
    }
    static const QRegularExpression tag(QStringLiteral("<[^>]*>")), space(QStringLiteral("\\s+")),
        item(QStringLiteral("\\[\\d+\\]\\s"));
    html.remove(tag);
    html.replace(QLatin1String("&amp;"), QLatin1String("&")).replace(QLatin1String("&lt;"), QLatin1String("<")).replace(QLatin1String("&gt;"), QLatin1String(">"));
    html.replace(space, QStringLiteral(" "));
    QVector<int> starts;   // where each "[n] " begins
    for (auto m = item.globalMatch(html); m.hasNext();) starts << int(m.next().capturedStart());
    QStringList l;
    for (int k = 0; k < starts.size(); ++k) l << html.mid(starts[k], k + 1 < starts.size() ? starts[k + 1] - starts[k] : -1).trimmed();
    return l;
}
QColor levelColor(Finding::Level l) {
    switch (l) {
    case Finding::Stop: return Theme::current().bad;
    case Finding::Warning: return Theme::current().warn;
    case Finding::Note: return Theme::current().muted;
    }
    return {};
}
const QString k1010 = QStringLiteral("gamry-1010e");   // its entry in the instrument menu
const QString kSim = QStringLiteral("simulator");      // and the simulator's: chosen only by hand, never kept for the next start
}  // namespace

// The style sheet's margin beside a cell's text is not in the height Qt works out for a wrapped text: a name that just
// fitted without it got one line and an ellipsis
class WrapDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &o, const QModelIndex &i) const override {
        QStyleOptionViewItem narrow = o;
        if (o.rect.width() > 60) narrow.rect.setWidth(o.rect.width() - 20);
        return QStyledItemDelegate::sizeHint(narrow, i);
    }
};

// Quantity and value: the value takes what it needs; more than 70 % of the table: wrapped at 60 %, whatever the window's size
class ResultTable : public QTableWidget {
public:
    using QTableWidget::QTableWidget;
    void fit() {
        if (fitting_) return;
        fitting_ = true;      // (the rows' heights may bring the scroll bar, and that a new width)
        resizeColumnToContents(1);
        const int all = viewport()->width(), need = columnWidth(1);   // (a unit is not broken for a few pixels)
        if (need > 0.7 * all) setColumnWidth(1, int(0.6 * all));
        resizeRowsToContents();
        fitting_ = false;
    }
protected:
    void resizeEvent(QResizeEvent *e) override { QTableWidget::resizeEvent(e), fit(); }
private:
    bool fitting_ = false;
};

MainWindow::MainWindow() {
    setWindowTitle(QStringLiteral("LibreEchem %1").arg(QApplication::applicationVersion()));
    // left: methods and the selected method's steps
    auto *left = new QWidget(this);
    auto *lv = new QVBoxLayout(left);
    list_ = new QListWidget(left);
    list_->setObjectName(QStringLiteral("methodList"));
    pages_ = makePages(this);
    auto header = [this](const QString &t) {
        auto *it = new QListWidgetItem(t, list_);
        QFont f = it->font();
        f.setBold(true);
        it->setFont(f);
        it->setFlags(Qt::NoItemFlags);
        rowToPage_ << -1;
    };
    for (int i = 0; i < pages_.size(); ++i) {
        if (i == 0 || pageGroup(i) != pageGroup(i - 1)) header(pageGroup(i));
        QString t = pages_[i]->title();
        t.remove(QStringLiteral("Calibration: "));
        new QListWidgetItem(t.left(1).toUpper() + t.mid(1), list_);
        rowToPage_ << i;
    }
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setTextElideMode(Qt::ElideRight);
    left->setProperty("steps", true);
    QTimer::singleShot(0, list_, [this] {
        list_->setFixedHeight(list_->sizeHintForRow(0) * 7 + 2 * list_->frameWidth() + 4);
        list_->scrollToItem(list_->currentItem());
    });
    lv->addWidget(list_);
    stack_ = new QStackedWidget(left);
    for (Page *p : pages_) {
        stack_->addWidget(p);
        connect(p, &Page::updated, this, [this, p] {
            if (p == page()) refresh();
        });
        connect(p, &Page::helpRequested, this, [this](const QString &t) { HelpWindow::show(t, this); });
    }
    auto *scroll = new QScrollArea(left);
    stepsBox_ = new StepsBox(stack_, scroll);
    scroll->setWidget(stepsBox_);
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
    hf.setPixelSize(22);
    hf.setBold(true);
    headline_->setFont(hf);
    headline_->setTextFormat(Qt::RichText);
    headline_->setWordWrap(true);
    headline_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    rv->addWidget(headline_);   // its own row: a long name and value never get cut off
    top->addStretch(1);
    compare_ = new QPushButton(QStringLiteral("Add to comparison"), res);
    compare_->setToolTip(QStringLiteral("Keep this result to compare samples (File → Samples…)"));
    copy_ = new QPushButton(QStringLiteral("Copy result"), res);
    save_ = new QPushButton(QStringLiteral("Save report…"), res);
    clear_ = new QPushButton(QStringLiteral("Clear"), res);
    clear_->setToolTip(QStringLiteral("Empty this analysis (files stay on disk)"));
    top->addWidget(compare_);
    top->addWidget(copy_);
    top->addWidget(save_);
    top->addWidget(clear_);
    rv->addLayout(top);
    auto *row = new QHBoxLayout;
    results_ = new ResultTable(0, 2, res);
    results_->setHorizontalHeaderLabels({QStringLiteral("Quantity"), QStringLiteral("Value")});
    results_->verticalHeader()->hide();
    // a long quantity name wraps onto two lines; so does a value that would take more than 70 % of the table (ResultTable)
    results_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    results_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    results_->setWordWrap(true);
    results_->setItemDelegate(new WrapDelegate(results_));
    results_->setTextElideMode(Qt::ElideNone);
    results_->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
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

    left->setObjectName(QStringLiteral("sidePanel"));
    left->setProperty("steps", true);

    // the header: the program, the instrument, the three views
    auto *root = new QWidget(this);
    root->setObjectName(QStringLiteral("root"));
    auto *rootL = new QVBoxLayout(root);
    rootL->setContentsMargins(0, 0, 0, 0);
    rootL->setSpacing(0);
    auto *bar = new QFrame(root);
    bar->setObjectName(QStringLiteral("header"));
    auto *hl = new QHBoxLayout(bar);
    hl->setContentsMargins(16, 8, 16, 8);
    hl->setSpacing(10);
    auto *logo = new QLabel(bar);
    logo->setPixmap(QPixmap(QStringLiteral(":/icon.png")).scaled(28, 28, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    auto *brand = new QLabel(QStringLiteral("LibreEchem"), bar);
    brand->setProperty("role", "brand");
    brand->setObjectName(QStringLiteral("brand"));
    brand->setMinimumWidth(1);   // hidden on a narrow window (resizeEvent)
    instrumentBox_ = new InstrumentMenu({{k1010, QStringLiteral("Gamry 1010E")}, {kSim, QStringLiteral("Simulator")}}, bar);
    instrumentBox_->chosen = [this](const QString &, const QString &) {   // by hand, `simulator`, or a command from outside
        if (!busy().isEmpty()) return false;
        disconnectInstrument();
        check_();
        updateHeader();
        return true;
    };
    // the simulator is never kept: every start is on the instrument
    instrumentBox_->remember = [](const QString &key) { if (key != kSim) QSettings().setValue(QStringLiteral("gui/instrument_menu"), key); };
    if (const QString kept = QSettings().value(QStringLiteral("gui/instrument_menu")).toString(); kept != kSim) instrumentBox_->restore(kept);
    connect_ = new QPushButton(QStringLiteral("Connect"), bar);
    connect_->setObjectName(QStringLiteral("connectBtn"));
    nameCommand(connect_, "connect");
    nameCommand(instrumentBox_, "instrument");
    pill_ = new QLabel(bar);
    pill_->setObjectName(QStringLiteral("statePill"));
    pill_->setTextFormat(Qt::RichText);
    pill_->setToolTip(QStringLiteral("Whether LibreEchem is connected, and whether the Gamry 1010E is found on USB"));
    sim_ = new QLabel(QStringLiteral("SIMULATOR"), bar);
    sim_->setToolTip(QStringLiteral("Simulated instrument and cell"));
    sim_->setObjectName(QStringLiteral("simBanner"));
    hl->addWidget(logo);
    hl->addWidget(brand);
    // the instrument and Connect at the top left, in view on every page; Connect only for an instrument
    hl->addWidget(instrumentBox_);
    hl->addWidget(connect_);
    {   // is the 1010E there? (looked up only while not connected; listing devices sends nothing to them)
        auto *look = new QTimer(this);
        check_ = [this] {
            if (simulator() || (inst_ && inst_->simulated())) return;
            if (!inst_ && !instrumentBox_->following() && instrumentBox_->key() != k1010) return;   // no instrument
            if (inst_) {   // connected: still there? (12-21: switched off, it stayed "connected"; the lab has one 1010E, and a
                           // replug within one poll is caught by the next command failing)
                if (runner_ && runner_->running()) return;   // a run reports a lost instrument itself
                if (!echem::UsbLink::find(0x0bd8, 0x0030).isEmpty()) { usbMissing_ = 0; return; }
                if (++usbMissing_ < 2) return;   // gone twice in a row (6 s), not a moment's re-enumeration
                usbMissing_ = 0;
                echem::traffic('.', QStringLiteral("%1 switched off or unplugged: disconnected").arg(inst_->name()));
                inst_.reset();
                usbFound_ = false;
                updateHeader();
                statusBar()->showMessage(QStringLiteral("The Gamry 1010E was switched off or unplugged. Switch it on, then Connect."), 15000);
                return;
            }
            const bool f = !echem::UsbLink::find(0x0bd8, 0x0030).isEmpty();
            const bool followed = instrumentBox_->setDetected(f ? k1010 : QString());   // selected, not connected
            if (f != usbFound_ || followed) { usbFound_ = f; updateHeader(); }
        };
        connect(look, &QTimer::timeout, this, [this] { check_(); });
        look->start(3000);
        QTimer::singleShot(0, this, [this] { check_(); });
    }
    pill_->hide();
    hl->addWidget(sim_);
    remote_ = new RemoteControl(this, QStringLiteral("LibreEchem"));
    hl->addWidget(remote_->badge(bar));
    hl->addStretch(1);
    auto *segment = new QFrame(bar);
    segment->setObjectName(QStringLiteral("segment"));
    auto *sl = new QHBoxLayout(segment);
    sl->setContentsMargins(4, 4, 4, 4);
    sl->setSpacing(2);
    // the main steps, numbered as the work runs: set up, measure, look at the results
    for (const QString &t : {QStringLiteral("1  Set up"), QStringLiteral("2  Measure"), QStringLiteral("3  Results")}) {
        auto *b = new QPushButton(t, segment);
        b->setProperty("seg", true);
        b->setCheckable(true);
        b->setMinimumWidth(120);
        const int v = int(seg_.size());
        static const char *const names[] = {"set-up", "measure", "results"};
        nameCommand(b, names[v]);
        connect(b, &QPushButton::clicked, this, [this, v] { showView(v); });
        sl->addWidget(b);
        seg_ << b;
    }
    hl->addWidget(segment);
    rootL->addWidget(bar);
    cellNote_ = new QLabel(QStringLiteral("The last session ended without switching the cell off. Connect switches it off."), root);
    cellNote_->setObjectName(QStringLiteral("cellNote"));
    cellNote_->setWordWrap(true);
    cellNote_->hide();
    rootL->addWidget(cellNote_);

    views_ = new QStackedWidget(root);
    setup_ = new SetupView(views_);
    measure_ = new MeasureView(views_);
    auto *results = new QWidget(views_);
    auto *resL = new QVBoxLayout(results);
    resL->setContentsMargins(6, 8, 6, 0);
    resL->addWidget(split);
    views_->addWidget(setup_);
    views_->addWidget(measure_);
    views_->addWidget(results);
    rootL->addWidget(views_, 1);
    namePage(setup_, QStringLiteral("setup"));
    namePage(measure_, QStringLiteral("measure"));
    namePage(results, QStringLiteral("results"));
    for (Page *p : pages_) namePage(p, p->helpTopic());
    // the comms bar: the last exchanges with the instrument, always in view
    comms_ = new QPlainTextEdit(root);
    comms_->setObjectName(QStringLiteral("commsBar"));
    comms_->setReadOnly(true);
    comms_->setMaximumBlockCount(300);
    comms_->setLineWrapMode(QPlainTextEdit::NoWrap);
    comms_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    comms_->setFocusPolicy(Qt::NoFocus);
    {
        QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        f.setPointSizeF(std::max(8.0, font().pointSizeF() * 0.9));
        comms_->setFont(f);
        comms_->setFixedHeight(QFontMetrics(f).lineSpacing() * 3 + 10);
    }
    comms_->setPlaceholderText(QStringLiteral("No traffic with an instrument yet."));
    rootL->addWidget(comms_);
    auto *commsTimer = new QTimer(this);
    connect(commsTimer, &QTimer::timeout, this, [this] {
        const auto lines = echem::trafficSince(commsSeq_);
        if (lines.isEmpty()) return;
        commsSeq_ = lines.last().seq;
        QStringList t;
        for (qsizetype i = std::max<qsizetype>(0, lines.size() - 300); i < lines.size(); ++i) t << lines[i].text;
        comms_->appendPlainText(t.join(QLatin1Char('\n')));
    });
    commsTimer->start(300);
    setCentralWidget(root);

    commLeft_ = new QLabel(this);
    commRight_ = new QLabel(this);
    statusBar()->addWidget(commLeft_, 1);
    statusBar()->addPermanentWidget(thermo_ = new ThermoLabel(this));
    setup_->setTemperatureNow([this] { return thermo_->now(); });
    statusBar()->addPermanentWidget(commRight_);
    statusBar()->setSizeGripEnabled(false);

    connect(connect_, &QPushButton::clicked, this, [this] {
        if (!busy().isEmpty()) return;   // a run or an open calibration keeps its instrument
        if (inst_) {
            disconnectInstrument();
        } else if (simulator()) {
            connectSimulator();
        } else if (instrumentBox_->key() == k1010) {
            instrumentBox_->select(k1010);   // the user's choice from here on, also if it was preselected
            auto dev = std::make_shared<echem::G1010Instrument>();
            QString error;
            QApplication::setOverrideCursor(Qt::WaitCursor);
            const bool ok = dev->connectUsb(&error);
            QApplication::restoreOverrideCursor();
            if (ok) {
                inst_ = dev;
                echem::traffic('.', QStringLiteral("connected to %1").arg(dev->name()));
            } else {
                echem::traffic('.', QStringLiteral("Interface 1010E: %1").arg(error));
                QMessageBox::warning(this, QStringLiteral("Interface 1010E"), error);
            }
        }
        updateHeader();
    });
    connect(setup_, &SetupView::startRequested, this, &MainWindow::startRun);
    connect(measure_, &MeasureView::startRequested, this, &MainWindow::startRun);
    connect(setup_, &SetupView::stopRequested, this, [this] {
        remote_->commands()->noteStop();
        if (runner_) runner_->stop();
    });
    connect(setup_, &SetupView::finishStepRequested, this, [this] {
        if (runner_) runner_->finishStep();
    });
    connect(measure_, &MeasureView::stopRequested, this, [this] {
        remote_->commands()->noteStop();
        if (runner_) runner_->stop();
    });
    connect(measure_, &MeasureView::finishStepRequested, this, [this] {
        if (runner_) runner_->finishStep();
    });
    connect(measure_, &MeasureView::showResults, this, [this] { showView(2); });
    connect(measure_, &MeasureView::readingsChanged, this, [this] { updateHeader(); });
    speed_ = qEnvironmentVariableIsSet("LIBREECHEM_SIM_SPEED") ? qEnvironmentVariable("LIBREECHEM_SIM_SPEED").toDouble() : 100;

    connect(compare_, &QPushButton::clicked, this, &MainWindow::addToComparison);
    connect(copy_, &QPushButton::clicked, this, &MainWindow::copyResult);
    connect(save_, &QPushButton::clicked, this, &MainWindow::saveReport);
    connect(clear_, &QPushButton::clicked, this, [this] { page()->clearData(); });
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < rowToPage_.size() && rowToPage_[row] >= 0) showPage(rowToPage_[row]);
    });

    auto *file = menuBar()->addMenu(QStringLiteral("&File"));
    file->addAction(QStringLiteral("Open…"), QKeySequence::Open, this, &MainWindow::openDialog);
    QAction *rep = file->addAction(QStringLiteral("Save report…"), this, &MainWindow::saveReport);
    rep->setShortcut(QKeySequence::Save);
    file->addAction(QStringLiteral("Samples…"), this, &MainWindow::samplesDialog);
    file->addSeparator();
    file->addAction(QStringLiteral("Quit"), QKeySequence::Quit, this, &QWidget::close);   // through closeEvent: a run asks first
    auto *instrument = menuBar()->addMenu(QStringLiteral("&Instrument"));
    instrument->addAction(QStringLiteral("USB thermometer…"), this, [this] { thermo_->edit(); });
    // as in the vendor's software: the check on a dummy cell and the calibration under Instrument (12-20)
    instrument->addAction(QStringLiteral("Check on a dummy cell…"), this, [this] {
        if (runner_ && runner_->running()) return;
        // (12-21: it looked for a page title that no page has, so it did nothing) Set up with the Instrument check
        // chosen; its results page (the cell and its values) is selected too, so the run lands there
        const QVector<MethodEntry> entries = methodEntries();
        for (int k = 0; k < entries.size(); ++k)
            if (entries[k].title == QLatin1String("Instrument check")) {
                if (auto *search = setup_->findChild<QLineEdit *>(QStringLiteral("methodSearch"))) search->clear();   // in view
                if (setup_->method() != k) selectSetup(k);   // already chosen: its edited steps stay
                if (auto *list = setup_->findChild<QListWidget *>(QStringLiteral("methodList")))
                    if (list->currentItem()) list->scrollToItem(list->currentItem());
                for (int r = 0; r < rowToPage_.size(); ++r)
                    if (rowToPage_[r] >= 0 && rowToPage_[r] == entries[k].page) list_->setCurrentRow(r);
                break;
            }
        showView(0);
    });
    instrument->addAction(QStringLiteral("Calibrate current ranges…"), this, [this] {
        if (runner_ && runner_->running()) return;
        CalibrationDialog d(inst_, this);
        d.exec();
    });
    Theme::addAppearanceMenu(menuBar(), this);
    remote_->openHook = [this](const QStringList &files) {
        openAny(files);
        return true;
    };
    remote_->stateHook = [this] {
        const char *views[] = {"Set up", "Measure", "Results"};
        const int v = views_ ? views_->currentIndex() : -1;
        return QJsonObject{{QStringLiteral("view"), v >= 0 && v < 3 ? QString::fromLatin1(views[v]) : QString()},
                           {QStringLiteral("instrument"), instrumentBox_->currentText()},
                           {QStringLiteral("simulator"), simulator()},
                           {QStringLiteral("connection"), pill_->text().remove(QRegularExpression(QStringLiteral("<[^>]*>")))
                                                              .replace(QStringLiteral("&nbsp;"), QStringLiteral(" ")).simplified()},
                           {QStringLiteral("running"), bool(runner_ && runner_->running())},
                           {QStringLiteral("rest"), measure_->waitState()}};
    };
    nameCommand(results_, "results-table");
    WindowCommands *wc = remote_->commands();
    wc->real = [this] { return inst_ && !inst_->simulated(); };
    wc->stop = [this] {
        if (runner_) runner_->stop();
        for (QWidget *d : QApplication::topLevelWidgets())   // a calibration in its dialog
            if (auto *b = d->findChild<QPushButton *>(QStringLiteral("calibrationStop")); b && b->isEnabled()) b->click();
    };
    wc->cell = [this]() -> QString {
        if (runner_ && runner_->running()) return {};
        for (QWidget *d : QApplication::topLevelWidgets())
            if (auto *c = qobject_cast<CalibrationDialog *>(d); c && c->running()) return {};
        if (!inst_) return QStringLiteral("not connected");
        if (inst_->simulated()) return QStringLiteral("off (simulator)");
        auto *g = dynamic_cast<echem::G1010Instrument *>(inst_.get());
        return !g || g->cellConfirmedOff() ? QStringLiteral("off") : QStringLiteral("not confirmed off");
    };
    wc->simulator = [this](bool on) { return setSimulator(on); };
    wc->busy = [this] { return busy(); };
    wc->pages = [this] {
        QStringList l{QStringLiteral("setup"), QStringLiteral("measure"), QStringLiteral("results")};
        for (Page *p : pages_) l << p->helpTopic();
        return l;
    };
    wc->goTo = [this, wc](const QString &name) {
        const int v = int(QStringList{QStringLiteral("setup"), QStringLiteral("measure"), QStringLiteral("results")}.indexOf(name));
        if (v >= 0) return showView(v), true;
        for (int k = 0; k < pages_.size(); ++k)
            if (pages_[k]->helpTopic() == name) {
                for (int r = 0; r < rowToPage_.size(); ++r)
                    if (rowToPage_[r] == k) list_->setCurrentRow(r);
                return showView(2), true;
            }
        return false;
    };
    wc->show = [this, wc](QWidget *w) {
        for (int k = 0; k < views_->count(); ++k)
            if (views_->widget(k)->isAncestorOf(w) && views_->currentIndex() != k) showView(k);
        for (Page *p : pages_)
            if (p->isAncestorOf(w) && page() != p) wc->goTo(p->helpTopic());
        for (QWidget *p = w; p; p = p->parentWidget())
            if (auto *t = p->parentWidget() ? qobject_cast<QTabWidget *>(p->parentWidget()->parentWidget()) : nullptr; t && t->indexOf(p) >= 0) t->setCurrentWidget(p);
    };
    auto *help = menuBar()->addMenu(QStringLiteral("&Help"));
    QAction *h = help->addAction(QStringLiteral("Help for this method"), this, [this] { HelpWindow::show(page()->helpTopic(), this); });
    h->setShortcut(QKeySequence::HelpContents);
    help->addAction(QStringLiteral("Getting started"), this, [this] { HelpWindow::show(QStringLiteral("index"), this); });
    help->addAction(QStringLiteral("References"), this, [this] { HelpWindow::show(QStringLiteral("references"), this); });
    help->addSeparator();
    help->addAction(QStringLiteral("About LibreEchem"), this, &MainWindow::about);

    for (Page *p : pages_) p->recompute();
    QSettings settings;
    const int start = settings.contains("method/topic")
        ? pageOfTopic(settings.value("method/topic").toString())
        : legacyPage(settings.value("method", 0).toInt());
    for (int r = 0; r < rowToPage_.size(); ++r)
        if (rowToPage_[r] == std::clamp(start, 0, int(pages_.size()) - 1)) list_->setCurrentRow(r);
    showView(0);   // opens in Set up; opening a file goes to Results
    updateHeader();
    // the window opens as large as the screen allows, up to 1600 × 1000: the steps of every method fit without scrolling
    const QRect avail = screen() ? screen()->availableGeometry() : QRect(0, 0, 1536, 864);
    resize(std::min(1600, avail.width()), std::min(1000, avail.height() - 32));   // 32: the title bar
    split->setSizes({600, std::max(600, width() - 600)});   // the steps' width: no label or field squeezed
}

QString MainWindow::dataRoot() const {
    const QString env = qEnvironmentVariable("LIBREECHEM_DATA");
    if (!env.isEmpty()) return env;
    return QSettings().value("data/root", QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/LibreEchem")).toString();
}

void MainWindow::showView(int v) {
    views_->setCurrentIndex(v);
    for (int k = 0; k < seg_.size(); ++k) seg_[k]->setChecked(k == v);
    updateHeader();
}

void MainWindow::showCalibration(const QString &mode) {
    if (mode != QLatin1String("none")) connectSimulator();
    auto *d = new CalibrationDialog(inst_, this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->show();
    if (mode == QLatin1String("run"))
        for (QPushButton *b : d->findChildren<QPushButton *>())
            if (b->text() == QLatin1String("Calibrate")) b->click();
}

void MainWindow::disconnectInstrument() {
    usbMissing_ = 0;
    if (!inst_) return;
    echem::traffic('.', QStringLiteral("disconnected from %1").arg(inst_->name()));
    inst_.reset();
}

bool MainWindow::simulator() const { return instrumentBox_->key() == kSim; }

QString MainWindow::busy() const {
    if (runner_ && runner_->running()) return QStringLiteral("a measurement is running: stop it first");
    for (QWidget *d : QApplication::topLevelWidgets())   // the calibration keeps the instrument it opened with
        if (auto *c = qobject_cast<CalibrationDialog *>(d); c && c->isVisible()) return QStringLiteral("the calibration is open: close it first");
    return {};
}

QString MainWindow::setSimulator(bool on) {
    if (on != simulator()) {
        if (const QString why = busy(); !why.isEmpty()) return why;
        disconnectInstrument();
        instrumentBox_->select(on ? kSim : k1010);   // as if chosen by hand (the simulator is not kept for the next start)
    }
    updateHeader();
    return {};
}

void MainWindow::useInstrument(std::shared_ptr<echem::Instrument> i) {
    inst_ = std::move(i);
    updateHeader();
}

void MainWindow::stopAndWait() {
    if (runner_) runner_->stop();
    for (QWidget *d : QApplication::topLevelWidgets())
        if (auto *c = qobject_cast<CalibrationDialog *>(d)) c->stopAndWait();
    if (runner_) runner_->wait();
}

void MainWindow::connectSimulator() {
    if (!busy().isEmpty() || !setSimulator(true).isEmpty()) return;   // (setSimulator does not check when already on it)
    // the cell follows the method (set when the run starts)
    inst_ = std::make_shared<echem::SimInstrument>(echem::SimInstrument::TestCell, speed_);
    echem::traffic('.', QStringLiteral("simulator connected (%1× speed)").arg(speed_));
    updateHeader();
}

void MainWindow::resizeEvent(QResizeEvent *e) {
    if (auto *b = findChild<QLabel *>(QStringLiteral("brand"))) b->setVisible(e->size().width() >= 1070);
    QMainWindow::resizeEvent(e);
}

void MainWindow::changeEvent(QEvent *e) {
    if (e->type() == QEvent::PaletteChange && connect_) updateHeader();
    QMainWindow::changeEvent(e);
}

void MainWindow::updateHeader() {
    const bool running = runner_ && runner_->running();
    const Theme &t = Theme::current();
    auto pill = [&](const QColor &dot, const QString &bold, const QString &rest) {
        pill_->setText(QStringLiteral("<span style='color:%1'>●</span>&nbsp; <b>%2</b>&nbsp; <span style='color:%3'>%4</span>")
                           .arg(dot.name(), bold.toHtmlEscaped(), t.muted.name(), rest.toHtmlEscaped()));
    };
    // one control: [Gamry 1010E ▾] [● Connect]; the dot is the state: green connected (the button then
    // offers Disconnect), amber found, grey not found; the pill stays hidden, its text for remote control's status
    QColor dot = t.faint;
    QString state;
    if (running) dot = t.accent, state = QStringLiteral("Measuring");
    else if (inst_) dot = t.green, state = QStringLiteral("Connected");
    else if (simulator()) state = QStringLiteral("Disconnected: simulator");
    else if (instrumentBox_->key() == k1010)
        dot = usbFound_ ? QColor(0xe0, 0xa0, 0x30) : t.faint,
        state = usbFound_ ? QStringLiteral("Disconnected: instrument found") : QStringLiteral("Disconnected: instrument not found (off or unplugged?)");
    else state = QStringLiteral("No instrument");
    pill(dot, state, QString());
    {
        const qreal dpr = devicePixelRatioF();
        QPixmap px(QSize(12, 12) * dpr);
        px.setDevicePixelRatio(dpr);
        px.fill(Qt::transparent);
        QPainter p(&px);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(dot);
        p.drawEllipse(QRectF(1, 1, 10, 10));
        QIcon icon(px);
        icon.addPixmap(px, QIcon::Disabled);   // the dot keeps its colour while Connect is disabled (measuring)
        connect_->setIcon(icon);
        connect_->setIconSize(QSize(12, 12));
        connect_->setToolTip(state);
    }
    sim_->setVisible(simulator());
    cellNote_->setVisible(!inst_ && !simulator() && instrumentBox_->key() == k1010 && echem::G1010Instrument::experimentsEnabled() &&
                          echem::G1010Instrument::cellLeftOn());
    connect_->setText(inst_ ? QStringLiteral("Disconnect") : QStringLiteral("Connect"));
    if (!inst_ && check_) QTimer::singleShot(0, this, [this] { check_(); });   // fresh after a disconnect or a failed connect
    connect_->setProperty("connected", bool(inst_));
    connect_->style()->unpolish(connect_);
    connect_->style()->polish(connect_);
    connect_->setEnabled(!running);
    connect_->setVisible(instrumentBox_->key() == k1010 || simulator());
    instrumentBox_->setEnabled(!running);
    if (!inst_)
        setup_->setCanStart(false, simulator() ? QStringLiteral("Press Connect to measure (simulator).") : QStringLiteral("Connect the Gamry 1010E to measure."));
    else if (!inst_->simulated() && !echem::G1010Instrument::experimentsEnabled())
        setup_->setCanStart(false, QStringLiteral("Measurements on the Interface 1010E are not available in this version."));
    else setup_->setCanStart(!running, running ? QStringLiteral("A run is in progress.") : QString());
    setup_->setRunning(running);
    measure_->setCanStart(inst_ && !running && (inst_->simulated() || echem::G1010Instrument::experimentsEnabled()));
    QStringList left;
    thermo_->setSimulated(simulator());   // leaving the simulator: the real thermometer again
    if (inst_) {
        left << inst_->name();
        if (auto *d = dynamic_cast<echem::G1010Instrument *>(inst_.get()); d && !d->identity().versions.isEmpty())
            left << QStringLiteral("firmware ") + d->identity().versions;
        if (running && !measure_->readings().isEmpty()) left << measure_->readings();
        if (inst_->simulated()) left << QStringLiteral("%1× speed").arg(speed_);
    } else {
        left << (simulator() ? QStringLiteral("Simulator disconnected") : QStringLiteral("Gamry 1010E disconnected"));
    }
    commLeft_->setText(left.join(QStringLiteral(" · ")));
    const QString folder = runner_ ? (QDir::toNativeSeparators(runner_->folder()))
                                : (QDir::toNativeSeparators(dataRoot()));
    commRight_->setText(commRight_->fontMetrics().elidedText(folder, Qt::ElideMiddle, 280));   // whole in the tooltip
    commRight_->setToolTip(folder);
}

void MainWindow::selectSetup(int entry) { setup_->selectMethod(entry); }

void MainWindow::startRun() {
    if (!inst_ || (runner_ && runner_->running())) return;
    const echem::Sequence seq = setup_->sequence();
    const CellRecord cell = setup_->cell();
    // refused before anything runs (not after the rest: 12-19, a 1 MHz spectrum refused after a minute's rest)
    for (const auto &q : seq.steps) {
        const echem::Step &st = q.step;
        const bool eis = st.kind == echem::Technique::Eis || q.eisEveryS > 0;
        if (eis && (st.fStart > echem::g1010::kEisMaxFrequency * 1.000001 || st.fEnd > echem::g1010::kEisMaxFrequency * 1.000001)) {
            QMessageBox::warning(this, QStringLiteral("Start"),
                                 QStringLiteral("%1: the highest frequency is 100 kHz (the highest LibreEchem has checked on "
                                                "the 1010E so far). Set From to 100 kHz or lower.").arg(st.name));
            return;
        }
    }
    if (inst_->simulated()) {
        for (const auto &step : seq.steps) {
            if (!SimInstrument::validSampleCount(step.step)) {
                QMessageBox::information(this, QStringLiteral("Start"),
                                         QStringLiteral("%1: invalid settings or too many simulated samples.").arg(step.step.name));
                return;
            }
        }
        inst_ = std::make_shared<echem::SimInstrument>(seq.simCell, speed_);
    }
    QString cellDir = cell.name;
    cellDir.replace(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]")), QStringLiteral("-"));
    // a folder of its own for every run, never one used before
    const QString base = QDir(dataRoot()).filePath(QStringLiteral("cells/%1/%2 %3")
                                                       .arg(cellDir, QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HHmmss")), seq.name));
    QString folder = base;
    for (int n = 2; QFileInfo::exists(folder); ++n) folder = QStringLiteral("%1 (%2)").arg(base).arg(n);
    delete runner_;
    runner_ = new Runner(inst_, seq, cell, folder, this);
    runner_->setThermometers(thermo_->source());
    measure_->begin(seq, cell, inst_->name(), inst_->simulated() ? speed_ : 1);
    measure_->attach(runner_);
    connect(runner_, &Runner::finished, this, &MainWindow::runFinished);
    runner_->start();
    showView(1);
    updateHeader();
}

void MainWindow::runFinished(bool completed, const QString &error) {
    if (sender() != runner_ || !runner_) return;   // a run already replaced
    runner_->wait();   // the worker has returned: the run's files and lists are final
    runner_->releaseInstrument();
    measure_->end(completed, error);
    // the run's own method and cell (Set up may have changed since Start); a stopped run's files are still opened, and
    // their checks say they are incomplete
    const echem::Sequence &seq = runner_->sequence();
    int page = seq.page;
    for (int i = 0; !seq.topic.isEmpty() && i < pages_.size(); ++i)   // corrosion / kinetics: the page by its topic
        if (pages_[i]->helpTopic() == seq.topic) page = i;
    if (page >= 0 && page < pages_.size() && !runner_->analysedFiles().isEmpty()) {
        // a run's files replace whatever the page held: never mixed with an earlier run or cell
        pages_[page]->clearData();
        pages_[page]->setSample(runner_->cell().name);
        pages_[page]->setElectrodes(runner_->cell().electrodes);
        openFiles(page, runner_->analysedFiles());
        pages_[page]->setRunIncomplete(!completed);
    }
    if (resultsWhenDone_) showView(2);
    updateHeader();
}

void MainWindow::closeEvent(QCloseEvent *e) {
    if (runner_ && runner_->running()) {
        if (!qEnvironmentVariableIsSet("LIBREECHEM_SHOT") &&   // screenshots quit on their own
            QMessageBox::question(this, QStringLiteral("Measurement running"),
                                  inst_ && inst_->simulated()
                                      ? QStringLiteral("The simulator is measuring. Stop it and quit? The data so far are kept.")
                                      : QStringLiteral("A measurement is running. Stop it and quit? The data so far are kept."),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            e->ignore();
            return;
        }
        stopAndWait();
    }
    e->accept();
}

Page *MainWindow::page() const { return pages_.value(stack_->currentIndex()); }

void MainWindow::showPage(int i) {
    // the stack takes the height of the page shown, not of the tallest page (which would make every page scroll)
    for (int k = 0; k < pages_.size(); ++k)
        pages_[k]->setSizePolicy(k == i ? QSizePolicy::Preferred : QSizePolicy::Ignored, k == i ? QSizePolicy::Preferred : QSizePolicy::Ignored);
    stack_->setCurrentIndex(i);
    stepsBox_->updateGeometry();
    QSettings().setValue("method/topic", pageTopic(i));
    pages_[i]->shown();
    refresh();
}

void MainWindow::openFiles(int method, const QStringList &files) {
    if (method < 0 || method >= pages_.size()) return;
    for (int r = 0; r < rowToPage_.size(); ++r)
        if (rowToPage_[r] == method) list_->setCurrentRow(r);
    pages_[method]->setRunIncomplete(false);
    askAboutExports(this, files);
    pages_[method]->openFiles(files);
}

void MainWindow::openDialog() {
    QSettings s;
    const QStringList ps = QFileDialog::getOpenFileNames(this, QStringLiteral("Open"), s.value("lastDir", dataRoot()).toString(),
                                                         QStringLiteral("Measurements (*.DTA *.dta *.csv *.CSV *.txt *.TXT cell.json);;All files (*)"));
    if (ps.isEmpty()) return;
    s.setValue("lastDir", QFileInfo(ps.first()).absolutePath());
    openAny(ps);
}

bool MainWindow::openRun(const QStringList &files) {
    const QDir dir = QFileInfo(files.first()).absoluteDir();
    QFile f(dir.filePath(QStringLiteral("cell.json")));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    // the page by its topic; runs of 0.6.x carry only the page number of that version's order
    int pg = pageOfTopic(o.value(QStringLiteral("topic")).toString());
    if (pg < 0) pg = legacyPage(o.value(QStringLiteral("page")).toInt(-1));
    QStringList analysed;
    for (const QJsonValue &v : o.value(QStringLiteral("analysed")).toArray()) analysed << v.toString();
    if (pg < 0 || pg >= pages_.size() || analysed.isEmpty()) return false;
    bool mine = false;   // the record itself, or a file the run analysed
    for (const QString &p : files)
        mine |= QFileInfo(p).fileName() == QLatin1String("cell.json") || analysed.contains(QFileInfo(p).fileName());
    if (!mine) return false;
    QStringList paths;
    for (const QString &a : analysed)
        if (dir.exists(a)) paths << dir.filePath(a);
    if (paths.isEmpty()) return false;
    pages_[pg]->clearData();
    pages_[pg]->setSample(o.value(QStringLiteral("cell")).toObject().value(QStringLiteral("name")).toString());
    pages_[pg]->setElectrodes(o.value(QStringLiteral("cell")).toObject().value(QStringLiteral("electrodes")).toString());
    openFiles(pg, paths);
    const QString status = o.value(QStringLiteral("status")).toString();
    pages_[pg]->setRunIncomplete((!status.isEmpty() && status != QLatin1String("finished")) ||
                                 paths.size() != analysed.size());
    showView(2);
    return true;
}

void MainWindow::openAny(const QStringList &files) {
    if (files.isEmpty() || openRun(files)) return;
    askAboutExports(this, files);   // before the page is chosen: it depends on the answer
    const FileKind k = fileKind(files.first());
    const int cur = stack_->currentIndex();
    const int target = k.family.isEmpty() || page()->takes().contains(k.family) ? cur : pageForFamily(k.family);
    if (target < 0) {
        QMessageBox::information(this, QStringLiteral("Open"),
                                 QStringLiteral("%1 is %2: it holds no current to analyse.").arg(QFileInfo(files.first()).fileName(), k.what));
        return;
    }
    pages_[target]->clearData();   // as if just measured: nothing left from before
    pages_[target]->setSample(QString());
    openFiles(target, files);
    showView(2);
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
                nameCommand(t, QStringLiteral("results-values-%1").arg(nt + 1).toUtf8().constData());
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
    const bool stopped = !has && blocks(r.findings);   // a file that could not be used (the wrong kind, unreadable)
    results_->setRowCount(0);
    if (!has && !stopped) {
        headline_->setText(QString());
    } else if (r.values.isEmpty() && !blocks(r.findings)) {
        headline_->setText(QStringLiteral("Incomplete"));
    } else if (!r.reportable() && !blocks(r.findings)) {
        headline_->setText(QStringLiteral("<span style='color:#be1e1e'>No result</span>"));
    } else if (!r.reportable()) {
        headline_->setText(QStringLiteral("<span style='color:#be1e1e'>Not reportable</span>"));
    } else {
        const Quantity &q = r.values.first();
        const QString who = p->dataName().isEmpty() ? QString() : QStringLiteral(" <span style='font-weight:normal'>(%1)</span>").arg(esc(p->dataName()));
        headline_->setText(esc(QStringLiteral("%1 = %2").arg(q.name, formatQuantity(q))) + who);
        results_->setRowCount(int(r.values.size()));
        for (int k = 0; k < r.values.size(); ++k) {
            results_->setItem(k, 0, new QTableWidgetItem(subscriptNames(r.values[k].name)));
            auto *it = new QTableWidgetItem(formatQuantity(r.values[k]));
            it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            results_->setItem(k, 1, it);
        }
        for (const auto &[name, value] : temperatureRows()) {
            if (name.isEmpty()) continue;   // (a sentence: among the findings)
            const int k = results_->rowCount();
            results_->insertRow(k);
            results_->setItem(k, 0, new QTableWidgetItem(name));
            auto *it = new QTableWidgetItem(value);
            it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            results_->setItem(k, 1, it);
        }
        static_cast<ResultTable *>(results_)->fit();
    }
    results_->setVisible(has && r.reportable());
    QString html;
    // first the verdict in one line (usable or not), then each finding: what is wrong, then what to do
    if (has || stopped) {
        int stops = 0, warns = 0;
        for (const Finding &f : r.findings) stops += f.level == Finding::Stop, warns += f.level == Finding::Warning;
        const Theme &th = Theme::current();
        if (stops)
            html += QStringLiteral("<p style='margin:0 0 8px 0;font-size:15px'><b style='color:%1'>Not usable.</b></p>").arg(th.bad.name());
        else if (warns && r.reportable())
            html += QStringLiteral("<p style='margin:0 0 8px 0;font-size:15px'><b style='color:%1'>Usable, with care.</b> "
                                   "Report the warnings with the value.</p>").arg(th.warn.name());
        else if (r.reportable())
            html += QStringLiteral("<p style='margin:0 0 8px 0;font-size:15px'><b style='color:%1'>Usable.</b> "
                                   "Every check passed.</p>").arg(th.green.name());
    }
    for (const auto &[name, value] : temperatureRows())
        if (has && name.isEmpty()) html += QStringLiteral("<p style='margin:0 0 8px 0'>%1</p>").arg(esc(value));
    for (Finding::Level l : {Finding::Stop, Finding::Warning, Finding::Note})
        for (const Finding &f : r.findings) {
            if (f.level != l) continue;
            html += QStringLiteral("<p style='margin:0 0 8px 0'><b style='color:%1'>%2</b> %3")
                        .arg(levelColor(l).name(), esc(levelName(l)), esc(subscriptNames(f.text)));
            if (!f.advice.isEmpty())
                html += QStringLiteral("<br><span style='color:%1'>What to do:</span> %2").arg(Theme::current().accentHover.name(), esc(subscriptNames(f.advice)));
            html += QStringLiteral("</p>");
        }
    if (html.isEmpty() && !has) html = QStringLiteral("<p style='color:gray'>Follow the steps on the left.</p>");
    findings_->setHtml(html);
    copy_->setEnabled(has && r.reportable());
    compare_->setVisible(p->comparable());
    compare_->setEnabled(has && r.reportable());
    save_->setEnabled(has);
    clear_->setEnabled(has);
}

QString MainWindow::report() const {
    const Page *p = page();
    const Result r = p->result();
    QStringList l;
    l << QStringLiteral("LibreEchem %1 — %2").arg(QApplication::applicationVersion(), p->title())
      << QStringLiteral("Date: %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    if (p->analysis() && !p->dataName().isEmpty()) l << QStringLiteral("Sample: %1").arg(p->dataName());
    l << QString() << QStringLiteral("Inputs");
    for (const QString &s : p->inputs()) l << QStringLiteral("  ") + s;
    l << QString();
    if (r.reportable()) {
        l << QStringLiteral("Result");
        for (const Quantity &q : r.values) l << QStringLiteral("  %1 = %2").arg(q.name, formatQuantity(q));
        for (const auto &[name, value] : temperatureRows()) l << QStringLiteral("  %1: %2").arg(name.isEmpty() ? QStringLiteral("Temperature") : name, value);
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
    const QStringList refs = referencesFor(p->helpTopic());
    if (!refs.isEmpty()) {
        l << QString() << QStringLiteral("References");
        for (const QString &x : refs) l << QStringLiteral("  ") + x;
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
                                                   s.value("reportDir", QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString() + QLatin1Char('/') + name + QStringLiteral(".pdf"),
                                                   QStringLiteral("PDF with the plots (*.pdf);;Text (*.txt)"), &filter);
    if (p.isEmpty()) return;
    s.setValue("reportDir", QFileInfo(p).absolutePath());
    QString target = p;
    const bool txt = p.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive) || filter.startsWith(QLatin1String("Text"));
    if (!txt && !p.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) target += QStringLiteral(".pdf");
    if (txt && !p.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive)) target += QStringLiteral(".txt");
    // the dialog asked about overwriting p; an added extension makes another file, which may exist too
    if (target != p && QFileInfo::exists(target) &&
        QMessageBox::question(this, QStringLiteral("Save report"), QStringLiteral("%1 exists. Replace it?").arg(QDir::toNativeSeparators(target))) !=
            QMessageBox::Yes)
        return;
    const bool ok = saveReportTo(target);
    if (!ok) QMessageBox::warning(this, QStringLiteral("Save report"), QStringLiteral("Could not write %1.").arg(QDir::toNativeSeparators(target)));
    else statusBar()->showMessage(QStringLiteral("Report saved: %1").arg(QDir::toNativeSeparators(target)), 5000);
}

QVector<TemperatureCurve> MainWindow::temperatures() const {
    QVector<TemperatureCurve> v;
    QStringList seen;
    for (const Page::FileCheck &f : page()->filesToCheck())
        if (!seen.contains(f.path)) seen << f.path, v << temperatureCurves(f.path);
    return v;
}

QVector<QPair<QString, QString>> MainWindow::temperatureRows() const {
    QVector<QPair<QString, QString>> rows;
    const QVector<TemperatureCurve> v = temperatures();
    bool several = false;
    for (const TemperatureCurve &c : v) several |= c.file != v.first().file;
    for (const TemperatureCurve &c : v) {
        QStringList n{QStringLiteral("Mean temperature (range)")};
        if (!c.name().isEmpty()) n << c.name();
        if (several) n << c.file;
        rows << qMakePair(n.join(QStringLiteral(", ")), c.numbers());
    }
    // set and measured differ: said where the temperature stands, with what it means for the result
    QStringList differ;
    int used = 0;
    QString one;
    for (const TemperatureCurve &c : v) {
        const QString path = c.path;
        if (differ.contains(path)) continue;
        const CellTemperature t = cellTemperature(path);
        if (t.source != CellTemperature::Cell || !t.text().startsWith(QLatin1String("Set "))) continue;
        const bool uses = page()->usesTemperatureOf(path);
        differ << path;
        used += uses;
        one = t.text(uses);
    }
    if (!several && !one.isEmpty()) rows << qMakePair(QString(), one);
    else if (used) rows << qMakePair(QString(), QStringLiteral("%1 files: cell more than 2 °C off the set value. Measured values used.").arg(used));
    return rows;
}

QVector<View> MainWindow::allViews() const {
    QVector<View> v = methodViews();
    const QVector<TemperatureCurve> curves = temperatures();
    if (curves.isEmpty()) return v;
    double end = 0;
    bool several = false;
    for (const TemperatureCurve &c : curves) {
        end = std::max(end, c.points.last().x());
        several |= c.file != curves.first().file;
    }
    const bool hours = end > 2 * 3600;
    View t{QStringLiteral("Temperature"), {}, hours ? QStringLiteral("Time (h)") : QStringLiteral("Time (min)"), QStringLiteral("Temperature (°C)"), false, false, false, {}};
    static const QColor colors[] = {{31, 102, 180}, {220, 110, 20}, {40, 140, 70}, {150, 70, 160}, {120, 120, 120}, {180, 40, 50}};
    for (int k = 0; k < curves.size(); ++k) {
        Plot::Series s;
        s.color = colors[k % 6];
        s.line = true, s.markers = false;
        QStringList n;
        if (several) n << curves[k].file;
        if (!curves[k].name().isEmpty()) n << curves[k].name();
        n << curves[k].numbers();
        s.label = n.join(QStringLiteral(", "));
        for (const QPointF &p : curves[k].points) s.pts << QPointF(p.x() / (hours ? 3600 : 60), p.y());
        t.series << s;
    }
    double lo = curves.first().lowest, hi = curves.first().highest;
    for (const TemperatureCurve &c : curves) lo = std::min(lo, c.lowest), hi = std::max(hi, c.highest);
    // room above the curves for the legend: not drawn
    t.series << Plot::Series{{QPointF(t.series.first().pts.first().x(), hi + 0.3 * std::max(hi - lo, 1.0))}, QColor(), false, false, QString(), {}, {}};
    v << t;
    return v;
}

QVector<View> MainWindow::methodViews() const {
    const Page *p = page();
    QVector<View> v = p->views();
    if (blocks(p->result().findings)) {
        // not reportable: the measured data only (the first plot), without fitted lines, derived tables and plots or
        // the samples comparison, on screen and in the report
        const QColor fit(220, 110, 20);
        for (const View &x : v) {
            if (!x.tableHeaders.isEmpty()) continue;
            View raw = x;
            raw.series.erase(std::remove_if(raw.series.begin(), raw.series.end(),
                                            [&](const Plot::Series &s) { return s.color == fit; }),
                             raw.series.end());
            return {raw};
        }
        return {};
    }
    if (!p->comparable()) return v;
    QVector<SavedResult> saved = SampleStore::instance().forMethod(p->title());
    const Result current = p->result();
    if (!saved.isEmpty()) {
        const QString unit = current.reportable() ? current.values.first().unit : saved.first().unit;
        const QString name = current.reportable() ? current.values.first().name : saved.first().quantity;
        saved.erase(std::remove_if(saved.begin(), saved.end(), [&](const SavedResult &s) {
            return s.unit != unit || s.quantity != name;
        }), saved.end());
    }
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
    if (p->sample().isEmpty()) {   // the next unused "Sample N" (a deleted one leaves a gap: never reuse a taken name)
        QSet<QString> taken;
        for (const SavedResult &o : SampleStore::instance().forMethod(s.method)) taken << o.sample;
        int k = 1;
        while (taken.contains(QStringLiteral("Sample %1").arg(k))) ++k;
        s.sample = QStringLiteral("Sample %1").arg(k);
    } else {
        s.sample = p->sample();
    }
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
        const QString p = QFileDialog::getSaveFileName(&d, QStringLiteral("Export CSV"), s.value("reportDir", QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString() + QStringLiteral("/samples.csv"),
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
    // written to a temporary file and moved into place only when complete
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    QPdfWriter w(&file);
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
    text(QStringLiteral("%1%2").arg(p->title(), p->dataName().isEmpty() || !p->analysis() ? QString() : QStringLiteral(": ") + p->dataName()), 16, true);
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
            text(QStringLiteral("%1: %2").arg(levelName(lv), subscriptNames(f.text)), 9, false, lv == Finding::Note ? Qt::black : (lv == Finding::Stop ? QColor(190, 30, 30) : QColor(170, 100, 0)));
            if (!f.advice.isEmpty()) text(QStringLiteral("→ %1").arg(subscriptNames(f.advice)), 9, false, Qt::darkGray, 12 * pt);
        }
    y += 6 * pt;
    text(QStringLiteral("Inputs"), 11, true);
    for (const QString &s : p->inputs()) text(s, 9);
    const QStringList refs = referencesFor(p->helpTopic());
    if (!refs.isEmpty()) {
        y += 6 * pt;
        text(QStringLiteral("References"), 11, true);
        for (const QString &x : refs) text(x, 8);
    }
    if (!g.end()) return false;
    return file.commit();
}

void MainWindow::copyResult() {
    const Result r = page()->result();
    if (!r.reportable()) return;
    QStringList l;
    for (const Quantity &q : r.values) l << QStringLiteral("%1 = %2").arg(q.name, formatQuantity(q));
    for (const auto &[name, value] : temperatureRows()) l << QStringLiteral("%1: %2").arg(name.isEmpty() ? QStringLiteral("Temperature") : name, value);
    QApplication::clipboard()->setText(l.join(QLatin1Char('\n')));
    statusBar()->showMessage(QStringLiteral("Result copied"), 3000);
}

void MainWindow::about() {
    QMessageBox::about(this, QStringLiteral("About LibreEchem"),
                       QStringLiteral("<h3>LibreEchem %1</h3><p>Analysis of electrochemical measurements, with checks that "
                                      "say when a result should not be reported.</p>"
                                      "<p>C. André Ohlin, Umeå University</p>"
                                      "<p>MIT licence · <a href=\"https://github.com/ohlincha/libreechem\">github.com/ohlincha/libreechem</a></p>")
                           .arg(QApplication::applicationVersion()));
}
