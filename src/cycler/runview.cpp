#include "cycler/runview.h"

#include "app/format.h"
#include "app/plot.h"
#include "app/theme.h"
#include "core/cycfile.h"

#include <QRegularExpressionValidator>
#include <QAbstractItemView>
#include <QApplication>
#include <QTimer>
#include <QClipboard>
#include <QCheckBox>
#include <QPainter>
#include <QDir>
#include "app/sispinbox.h"
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QStackedWidget>
#include <QShortcut>
#include <QDate>
#include <QCoreApplication>
#include <QFile>
#include <QRegularExpression>
#include <QMenu>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QComboBox>
#include <QLineEdit>
#include <QSpinBox>
#include <QSplitter>
#include <QTabBar>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <limits>
#include <map>

using namespace echem;

namespace {
enum View { VCapacity, VEfficiency, VFade, VResistance, VProfiles, VDqdv, VPeaks, VTime, VCycles, VRate, VTemperature };
enum ItemRole { CycleNumber = Qt::UserRole, StepNumber, StepKind, RecordFirst, RecordLast, RecordId,
                FirstRecordId, LastRecordId };

QString esc(const QString &s) { return s.toHtmlEscaped(); }
QString numeric(double x, int digits = 4) {
    return std::isfinite(x) ? QString::number(x, 'g', digits) : QStringLiteral("—");
}

QString fixed(double value, int decimals) {
    return std::isfinite(value) ? QString::number(value, 'f', decimals) : QStringLiteral("—");
}

QString capacity(double ah) {
    const double mAh = ah * 1e3;
    if (!std::isfinite(mAh) || mAh == 0) return QStringLiteral("—");
    // four significant digits, at most four decimals (0.1 uAh): a near-zero rest step shows 0, not 0.000002000
    const double rounded = QString::number(mAh, 'g', 4).toDouble();
    if (!std::isfinite(rounded)) return QStringLiteral("—");
    const int decimals = std::clamp(3 - int(std::floor(std::log10(std::abs(rounded)))), 0, 4);
    const QString t = fixed(rounded, decimals);
    return t.toDouble() == 0 ? QStringLiteral("0") : t;
}

QString elapsed(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0 || seconds / 60 >= double(std::numeric_limits<qint64>::max()))
        return QStringLiteral("—");
    const qint64 minutes = qRound64(seconds / 60);
    return QStringLiteral("%1:%2").arg(minutes / 60).arg(minutes % 60, 2, 10, QLatin1Char('0'));
}

void setTreeRow(QTreeWidgetItem *item, const QStringList &text) {
    for (int col = 0; col < text.size(); ++col) {
        if (item->text(col) != text[col]) item->setText(col, text[col]);
        if (col > 0) item->setTextAlignment(col, Qt::AlignRight | Qt::AlignVCenter);
    }
}

QDoubleSpinBox *decimal(QWidget *parent, double lo, double hi, double value, const QString &suffix) {
    auto *box = new SiSpinBox(parent);   // reads "12,5", "0.0125 g"; writes "12.5 mg"
    box->setSuffix(suffix);
    box->setRange(lo, hi);
    box->setValue(value);
    box->setKeyboardTracking(false);
    return box;
}

QSpinBox *cycleBox(QWidget *parent, const QString &label) {
    auto *box = new QSpinBox(parent);
    box->setAccessibleName(label);
    box->setKeyboardTracking(false);
    box->setRange(0, 0);
    box->setMinimumWidth(78);   // four figures: the row does not move while a live test grows from 9 to 10 cycles
    return box;
}
} // namespace

class CycleRuler : public QWidget {
public:
    explicit CycleRuler(QWidget *parent) : QWidget(parent) {
        setMinimumSize(90, 28);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    void setCycles(int first, int last, int from, int to) {
        first_ = first;
        last_ = last;
        from_ = from;
        to_ = to;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        if (!isEnabled()) return;   // no cycles yet
        const Theme &theme = Theme::current();
        QPainter p(this);
        p.setFont(Theme::ui(11));
        const int left = 20, right = width() - 20;
        const double count = std::max(1, last_ - first_ + 1);
        const auto position = [&](double cycle) { return left + (cycle - first_ + 0.5) * (right - left) / count; };
        p.setPen(theme.border2);
        p.drawLine(left, 9, right, 9);
        p.setPen(QPen(theme.accent, 3));
        p.drawLine(QPointF(position(from_ - 0.5), 9), QPointF(position(to_ + 0.5), 9));
        const int ticks = std::min(int(count), std::clamp(width() / 75, 2, 10));
        for (int j = 0; j < ticks; ++j) {
            const int cycle = first_ + (ticks > 1 ? qRound(j * (count - 1) / (ticks - 1)) : 0);
            const double x = position(cycle);
            p.setPen(theme.muted);
            p.drawLine(QPointF(x, 6), QPointF(x, 12));
            p.drawText(QRectF(x - 25, 13, 50, 14), Qt::AlignHCenter, QString::number(cycle));
        }
    }

private:
    int first_ = 0, last_ = 0, from_ = 0, to_ = 0;
};

// the settings common to all tabs and the tab's own beside them; the latter on a line of their own where one line is too
// narrow. By the width alone, so that nothing moves from tab to tab
class SettingsRow : public QWidget {
public:
    using QWidget::QWidget;
    void setParts(QWidget *common, QWidget *own) { common_ = common, own_ = own, place(); }
    QSize minimumSizeHint() const override {
        return {std::max(common_->minimumSizeHint().width(), own_->minimumSizeHint().width()), height()};
    }
    QSize sizeHint() const override { return {common_->sizeHint().width() + own_->sizeHint().width(), height()}; }

protected:
    void resizeEvent(QResizeEvent *) override { place(); }
    bool event(QEvent *e) override {
        const bool done = QWidget::event(e);
        if (e->type() == QEvent::LayoutRequest) place(), updateGeometry();   // a field became wider
        return done;
    }

private:
    void place() {
        if (!common_) return;
        const int a = common_->minimumSizeHint().width(), b = own_->minimumSizeHint().width();
        const int h = std::max(common_->sizeHint().height(), own_->sizeHint().height());
        const bool one = width() >= a + kGap + b;
        setFixedHeight(one ? h : 2 * h + kGap);
        common_->setGeometry(0, 0, one ? a : width(), h);
        own_->setGeometry(one ? a + kGap : 0, one ? 0 : h + kGap, one ? width() - a - kGap : width(), h);
    }
    static constexpr int kGap = 6;
    QWidget *common_ = nullptr, *own_ = nullptr;
};

RunView::RunView(const QString &name, bool live, QWidget *parent) : QWidget(parent), name_(name) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(8);

    auto *bar = new QHBoxLayout;
    views_ = new QTabBar(this);
    views_->setObjectName(QStringLiteral("runPlots"));
    views_->setExpanding(false);
    views_->setDrawBase(false);
    for (const auto &[title, view] : {std::pair{"Voltage profiles", VProfiles}, {"Capacity", VCapacity}, {"Fade", VFade}, {"Rate", VRate},
                                      {"Current and voltage", VTime}, {"Efficiency", VEfficiency}, {"Resistance", VResistance},
                                      {"dQ/dV", VDqdv}, {"dQ/dV peaks", VPeaks}, {"Temperature", VTemperature}})
        views_->setTabData(views_->addTab(QString::fromUtf8(title)), view);
    views_->setTabVisible(views_->count() - 1, false);   // with temperatures only: analyse()
    bar->addWidget(views_, 1);
    export_ = new QPushButton(QStringLiteral("Save / export…"), this);
    {
        auto *m = new QMenu(export_);
        m->addAction(QStringLiteral("Save as (LibreCycler record)…"), this, &RunView::saveNative);
        m->addAction(QStringLiteral("Export to Excel…"), this, &RunView::exportExcel);
        m->addAction(QStringLiteral("Export for AI (Markdown summary)…"), this, &RunView::exportForAi);
        export_->setMenu(m);
    }
    export_->setProperty("chip", true);
    export_->setProperty("small", true);
    export_->setEnabled(false);
    bar->addWidget(export_);
    layout->addLayout(bar);

    auto *split = new QSplitter(this);
    split->setChildrenCollapsible(false);
    plot_ = new Plot(split);
    plot_->setInteractionEnabled(true);
    plot_->setToolTip(QStringLiteral("Wheel to zoom, drag to pan, double-click to reset."));
    plot_->setPlaceholder(QStringLiteral("Waiting for records."));
    tree_ = new QTreeWidget(split);
    tree_->setObjectName(QStringLiteral("cycleTree"));
    // two-line headers and columns that share the pane's width: every column stays visible on a small screen
    tree_->setHeaderLabels({QStringLiteral("Cycle / step"), QStringLiteral("Chg\nmAh"), QStringLiteral("Disch\nmAh"),
                            QStringLiteral("Chg\nmAh/g"), QStringLiteral("Disch\nmAh/g"), QStringLiteral("CE\n%"),
                            QStringLiteral("Time\n(h:mm)"), QStringLiteral("Voltage\n(V)")});
    tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tree_->header()->setMinimumSectionSize(36);
    tree_->header()->setStretchLastSection(false);   // else the last column ran under the scroll bar, cutting the voltages
    tree_->header()->setSectionResizeMode(QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    for (int col : {6, 7}) tree_->header()->setSectionResizeMode(col, QHeaderView::ResizeToContents);   // the longest texts
    tree_->setColumnWidth(0, 160);
    for (int k = 1; k < tree_->columnCount(); ++k)
        tree_->headerItem()->setTextAlignment(k, Qt::AlignRight | Qt::AlignVCenter);
    tree_->headerItem()->setToolTip(6, QStringLiteral("Charge / discharge time per cycle, elapsed time per step."));
    tree_->headerItem()->setToolTip(7, QStringLiteral("Mean charge / discharge voltage per cycle (energy over charge); start → end voltage per step."));
    tree_->setUniformRowHeights(true);
    tree_->setAlternatingRowColors(true);
    tree_->setIndentation(16);
    split->setSizes({427, 765});
    layout->addWidget(split, 4);

    // compact fields (#runSettings in the style sheet): one line on a 1536-pixel screen beside the right panel
    auto *settings = new SettingsRow(this);
    settings->setObjectName(QStringLiteral("runSettings"));
    auto *common = new QWidget(settings);
    auto *controls = new QHBoxLayout(common);
    controls->setContentsMargins(0, 0, 0, 0);
    controls->addWidget(new QLabel(QStringLiteral("Cycles"), this));
    first_ = cycleBox(this, QStringLiteral("First plotted cycle"));
    last_ = cycleBox(this, QStringLiteral("Last plotted cycle"));
    controls->addWidget(first_);
    controls->addWidget(new QLabel(QStringLiteral("–"), this));
    controls->addWidget(last_);
    follow_ = new QCheckBox(QStringLiteral("Latest 5"), this);
    follow_->setChecked(false);   // all cycles by default, live runs too (12-19: "it only picks up the last five")
    Q_UNUSED(live);
    follow_->setToolTip(QStringLiteral("Follow the latest five cycles in voltage profiles and time plots."));
    controls->addWidget(follow_);
    controls->addSpacing(14);
    controls->addWidget(new QLabel(QStringLiteral("Active mass"), this));
    mass_ = decimal(this, 0, 100000, 0, QStringLiteral(" mg"));
    mass_->setSpecialValueText(QStringLiteral("Unknown"));
    mass_->setToolTip(QStringLiteral("Mass of active material for specific capacity."));
    mass_->setMinimumWidth(116);   // "123.456 mg"
    controls->addWidget(mass_);
    // Enter, Escape or a click anywhere else leaves the field (12-19: "if you click on it you can't get out")
    connect(mass_, &QDoubleSpinBox::editingFinished, mass_, [this] { mass_->clearFocus(); });
    setFocusPolicy(Qt::ClickFocus);
    plot_->setFocusPolicy(Qt::ClickFocus);
    auto *esc = new QShortcut(QKeySequence(Qt::Key_Escape), mass_, nullptr, nullptr, Qt::WidgetWithChildrenShortcut);
    connect(esc, &QShortcut::activated, mass_, [this] { mass_->clearFocus(); });
    refSettings_ = new QWidget(this);
    auto *ref = new QHBoxLayout(refSettings_);
    ref->setContentsMargins(8, 0, 0, 0);
    ref->addWidget(new QLabel(QStringLiteral("Reference"), this));
    // the reference: chosen, or a cycle number typed in 
    refCycle_ = new QComboBox(this);
    refCycle_->setEditable(true);
    refCycle_->setInsertPolicy(QComboBox::NoInsert);
    refCycle_->setAccessibleName(QStringLiteral("Retention reference cycle"));
    refCycle_->addItem(QStringLiteral("After formation"), 0);
    refCycle_->addItem(QStringLiteral("First cycle"), -1);
    // as narrow as the Cycles fields: it shows the cycle number; the list says what it came from (12-20)
    refCycle_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    // "After formation (cycle 15)" in the box itself (12-20), sized to its text
    refCycle_->view()->setMinimumWidth(190);
    refCycle_->setToolTip(QStringLiteral("The cycle retention, fade and cycles to 80 % are measured against, on every tab. "
                                         "Choose from the list or type a cycle number."));
    ref->addWidget(refCycle_);
    // retention, fade and cycles to 80 % in every tab use it: shown on every tab, with the cycles and the mass (12-20)
    controls->addWidget(refSettings_);
    controls->addStretch(1);
    // the tab's own settings share one slot at the end of the row (SettingsRow), so the row never moves (12-19): the cycle ruler, or
    // on dQ/dV, which shows one cycle and has no range, its cycle and voltage step
    tabSettings_ = new QStackedWidget(settings);
    ruler_ = new CycleRuler(this);
    tabSettings_->addWidget(ruler_);
    dqSettings_ = new QWidget(this);
    auto *dq = new QHBoxLayout(dqSettings_);
    dq->setContentsMargins(8, 0, 0, 0);
    dq->addWidget(new QLabel(QStringLiteral("dQ/dV cycle"), this));
    dqCycle_ = cycleBox(this, QStringLiteral("dQ/dV cycle"));
    dq->addWidget(dqCycle_);
    dq->addWidget(new QLabel(QStringLiteral("Step"), this));
    dqBin_ = decimal(this, 1, 50, 5, QStringLiteral(" mV"));
    dqBin_->setDecimals(0);
    dqBin_->setAccessibleName(QStringLiteral("dQ/dV voltage step"));
    dqBin_->setToolTip(QStringLiteral("Voltage step dQ/dV is taken over."));
    dq->addWidget(dqBin_);
    dq->addStretch(1);
    tabSettings_->addWidget(dqSettings_);
    tempSettings_ = new QWidget(this);
    auto *temp = new QHBoxLayout(tempSettings_);
    temp->setContentsMargins(8, 0, 0, 0);
    temp->addWidget(new QLabel(QStringLiteral("Show"), this));
    tempAgainst_ = new QComboBox(this);
    tempAgainst_->setObjectName(QStringLiteral("temperatureAgainst"));
    tempAgainst_->setAccessibleName(QStringLiteral("Temperature against"));
    tempAgainst_->addItems({QStringLiteral("Against time"), QStringLiteral("Per cycle")});
    temp->addWidget(tempAgainst_);
    temp->addStretch(1);
    tabSettings_->addWidget(tempSettings_);
    connect(tempAgainst_, &QComboBox::activated, this, [this] {
        plot_->resetView();
        updateCycleRange();
        redraw();
    });
    settings->setParts(common, tabSettings_);
    layout->addWidget(settings);

    auto *summary = new QHBoxLayout;
    verdict_ = new QLabel(this);
    verdict_->setTextFormat(Qt::RichText);
    summary->addWidget(verdict_, 1);
    totalLabel_ = new QLabel(QStringLiteral("Cycles in total"), this);
    total_ = new QLineEdit(this);
    total_->setObjectName(QStringLiteral("cyclesInTotal"));
    total_->setAccessibleName(QStringLiteral("Cycles in total"));
    total_->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("\\d{0,5}")), total_));
    total_->setFixedWidth(64);
    totalLabel_->hide();
    total_->hide();
    connect(total_, &QLineEdit::editingFinished, this, [this] {
        if (total_->isModified()) total_->setModified(false), emit cyclesInTotalTyped(total_->text().toInt());
    });
    summary->addWidget(totalLabel_);
    summary->addWidget(total_);
    summary->addSpacing(12);
    timeLeft_ = new QLabel(this);
    timeLeft_->setObjectName(QStringLiteral("timeLeft"));
    timeLeft_->setTextFormat(Qt::PlainText);
    timeLeft_->setFont(Theme::ui(12, QFont::Normal));
    timeLeft_->setFixedHeight(2 * QFontMetrics(timeLeft_->font()).lineSpacing());   // two lines, also while empty: the row does not move
    summary->addWidget(timeLeft_);
    summary->addSpacing(12);
    copy_ = new QPushButton(QStringLiteral("Copy result"), this);
    copy_->setProperty("chip", true);
    copy_->setProperty("small", true);
    copy_->setEnabled(false);
    summary->addWidget(copy_);
    layout->addLayout(summary);

    auto *result = new QSplitter(this);
    result->setMinimumHeight(170);
    values_ = new QTableWidget(0, 2, result);
    values_->setHorizontalHeaderLabels({QStringLiteral("Quantity"), QStringLiteral("Value")});
    values_->verticalHeader()->hide();
    values_->verticalHeader()->setDefaultSectionSize(26);
    values_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    values_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    values_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    values_->setSelectionMode(QAbstractItemView::NoSelection);
    findings_ = new QTextBrowser(result);
    result->setSizes({690, 530});   // the quantities' names in full; the findings wrap
    layout->addWidget(result, 2);

    connect(views_, &QTabBar::currentChanged, this, [this](int i) {
        const int view = views_->tabData(i).toInt();
        tabSettings_->setCurrentWidget(view == VDqdv ? dqSettings_ : view == VTemperature ? tempSettings_ : static_cast<QWidget *>(ruler_));
        updateCycleRange();
        plot_->resetView();
        redraw();
        renderFindings();
    });
    connect(copy_, &QPushButton::clicked, this, &RunView::copyResult);
    connect(tree_, &QTreeWidget::itemExpanded, this, &RunView::addRecords);
    connect(mass_, &QDoubleSpinBox::valueChanged, this, [this] { massEdited_ = true; analyse(); });
    connect(refCycle_, &QComboBox::activated, this, [this](int i) {
        refSync_ = true;   // a choice made: the box follows it at once
        refMode_ = i == 0 ? 0 : -1;
        analyse();
    });
    connect(refCycle_->lineEdit(), &QLineEdit::editingFinished, this, [this] {
        refSync_ = true;   // typed text taken (or dropped): the box shows the choice again
        bool ok = false;
        QString t = refCycle_->currentText().trimmed();
        if (t.startsWith(QLatin1String("After")) || t.startsWith(QLatin1String("First"))) return;   // a list entry, unchanged
        t.remove(QStringLiteral("Cycle"), Qt::CaseInsensitive);
        const int c = t.trimmed().toInt(&ok);
        if (!ok || c <= 0 || c == det_.referenceCycle) return;   // unchanged (or not a number): keep the choice
        refMode_ = c;
        analyse();
    });
    connect(dqCycle_, &QSpinBox::valueChanged, this, [this] { dqCycleEdited_ = true; redraw(); });
    connect(dqBin_, &QDoubleSpinBox::valueChanged, this, &RunView::redraw);
    const auto rangeChanged = [this] {
        const QSignalBlocker block(follow_);
        if (follow_->isEnabled()) follow_->setChecked(false);
        manualRange_ = true;
        manualFirst_ = first_->value();
        manualLast_ = last_->value();
        updateCycleRange();
        plot_->resetView();
        redraw();
    };
    connect(first_, &QSpinBox::valueChanged, this, rangeChanged);
    connect(last_, &QSpinBox::valueChanged, this, rangeChanged);
    connect(follow_, &QCheckBox::toggled, this, [this] {
        updateCycleRange();
        plot_->resetView();
        redraw();
    });
    updateCycleControls();
}

void RunView::setData(CyclerData data, const QStringList &files, bool unfinished, const QVector<Finding> &liveFindings) {
    data_ = std::move(data);
    files_ = files;
    unfinished_ = unfinished;
    liveFindings_ = liveFindings;
    if (!massEdited_) {
        const QSignalBlocker block(mass_);
        mass_->setValue(data_.activeMassG * 1e3);
    }
    analyse();
}

// the findings that concern the tab shown first, then those about the whole test (12-19: fade and formation warnings
// read as if they were about the rate plot)
void RunView::renderFindings() {
    // each tab shows its own findings, then those about the whole test (data, formation, mass); findings that belong
    // to another tab are left out there (12-19: "if I have fade open, I'd expect the warnings to focus on that")
    const Theme &t = Theme::current();
    const int view = views_->tabData(views_->currentIndex()).toInt();
    static const QVector<QPair<QVector<int>, QStringList>> topics{
        {{VRate}, {QStringLiteral("rate"), QStringLiteral("current changes"), QStringLiteral("currents"), QStringLiteral("recover")}},
        {{VCapacity, VFade}, {QStringLiteral("fade"), QStringLiteral("retention"), QStringLiteral("reference"), QStringLiteral("trend"),
                              QStringLiteral("capacity rises"), QStringLiteral("80 %")}},
        {{VEfficiency}, {QStringLiteral("coulombic"), QStringLiteral("efficiency")}},
        {{VResistance}, {QStringLiteral("resistance")}},
        {{VDqdv, VPeaks}, {QStringLiteral("dq/dv"), QStringLiteral("peak")}},
        {{VProfiles}, {QStringLiteral("hysteresis"), QStringLiteral("voltage profile")}}};
    // which tabs a finding is about (none: the whole test)
    auto tabsOf = [&](const Finding &f) {
        const QString x = f.text.toLower();
        QVector<int> v;
        for (const auto &tp : topics)
            if (std::any_of(tp.second.cbegin(), tp.second.cend(), [&](const QString &k) { return x.contains(k); })) v += tp.first;
        return v;
    };
    auto block = [&](auto keep) {
        QString html;
        for (const Finding::Level lv : {Finding::Stop, Finding::Warning, Finding::Note})
            for (const Finding &f : result_.findings) {
                if (f.level != lv || !keep(f)) continue;
                const QColor c = lv == Finding::Stop ? t.bad : lv == Finding::Warning ? t.warn : t.muted;
                html += QStringLiteral("<p><b style='color:%1'>%2</b> %3").arg(c.name(), levelName(lv), esc(f.text));
                if (!f.advice.isEmpty()) html += QStringLiteral("<br><span style='color:%1'>What to do:</span> %2").arg(t.accent.name(), esc(f.advice));
                html += QStringLiteral("</p>");
            }
        return html;
    };
    const bool general = !std::any_of(topics.cbegin(), topics.cend(), [&](const auto &tp) { return tp.first.contains(view); });
    // a stop always shows, wherever it belongs: it blocks every result
    const QString mine = general ? QString() : block([&](const Finding &f) { return tabsOf(f).contains(view); });
    const QString whole = block([&](const Finding &f) {
        const QVector<int> v = tabsOf(f);
        return general || v.isEmpty() || (f.level == Finding::Stop && !v.contains(view));
    });
    // the findings about the whole measurement are in the Summary at the right; here only this tab's (and any stop)
    QString html;
    if (!mine.isEmpty())
        html += QStringLiteral("<p style='color:%1;font-weight:600'>%2</p>").arg(t.text.name(), views_->tabText(views_->currentIndex()).toHtmlEscaped()) + mine;
    else if (!general)
        html += QStringLiteral("<p style='color:%1'>Nothing to note about %2.</p>")
                    .arg(t.muted.name(), views_->tabText(views_->currentIndex()).toHtmlEscaped());
    const QString stops = block([&](const Finding &f) { return f.level == Finding::Stop && !tabsOf(f).contains(view); });
    if (general) html += whole;
    else html += stops;
    findings_->setHtml(html);
    // the Summary: the verdict, the key numbers and what concerns the whole measurement
    QString sum = verdict_->text();
    QStringList keys;
    for (const Quantity &q : result_.values) {
        if (keys.size() >= 3) break;
        if (q.name.startsWith(QLatin1String("Capacity ")) || q.name.startsWith(QLatin1String("Rate fit")) || q.name.startsWith(QLatin1String("Recovery")))
            continue;   // the rate tab's details
        keys << QStringLiteral("<tr><td style='color:%1;padding-right:8px'>%2</td><td>%3</td></tr>")
                    .arg(t.muted.name(), q.name.toHtmlEscaped(), formatQuantity(q).toHtmlEscaped());
    }
    if (!keys.isEmpty()) sum += QStringLiteral("<table style='margin-top:6px'>%1</table>").arg(keys.join(QString()));
    // the whole test's warnings, poor coulombic efficiency and a resistance-limited cell (about the cell, not one plot)
    const QString wholeOnly = block([&](const Finding &f) {
        return f.level != Finding::Note && (tabsOf(f).isEmpty() || f.text.startsWith(QLatin1String("Coulombic efficiency is poor")) ||
                                              f.text.startsWith(QLatin1String("Capacity and retention at")));
    });
    sum += wholeOnly.isEmpty() ? QStringLiteral("<p style='color:%1'>No warnings about the measurement as a whole.</p>").arg(t.muted.name())
                               : wholeOnly;
    summary_ = sum;
    emit summaryChanged();
}

void RunView::showView(int view) {
    if (view == VCycles) {
        tree_->setFocus();
        return;
    }
    for (int k = 0; k < views_->count(); ++k)
        if (views_->tabData(k).toInt() == view) views_->setCurrentIndex(k);
}

bool RunView::inRange(int cycle) const { return cycle >= first_->value() && cycle <= last_->value(); }

void RunView::updateCycleControls() {
    const int view = views_->tabData(views_->currentIndex()).toInt();
    const bool range = hasCycles_ && view != VDqdv;
    const bool profilesOrTime = view == VProfiles || view == VTime || (view == VTemperature && tempAgainst_->currentIndex() == 0);
    first_->setEnabled(range);
    last_->setEnabled(range);
    follow_->setEnabled(range && profilesOrTime);
    follow_->setVisible(true);   // always in its place (disabled where it does not apply)
    dqCycle_->setEnabled(hasCycles_);
    ruler_->setEnabled(hasCycles_);
}

void RunView::updateCycleRange() {
    updateCycleControls();
    if (!hasCycles_) return;
    const QSignalBlocker b1(first_), b2(last_);
    const bool follow = follow_->isEnabled() && follow_->isChecked();
    const int lo = follow ? std::max(firstCycle_, lastCycle_ - 4)
                          : manualRange_ ? std::clamp(manualFirst_, firstCycle_, lastCycle_) : firstCycle_;
    const int hi = !follow && manualRange_ ? std::clamp(manualLast_, lo, lastCycle_) : lastCycle_;
    ruler_->setCycles(firstCycle_, lastCycle_, lo, hi);
    first_->setRange(firstCycle_, hi);
    last_->setRange(lo, lastCycle_);
    first_->setValue(lo);
    last_->setValue(hi);
}

void RunView::updateCycleRange(int first, int last) {
    hasCycles_ = true;
    firstCycle_ = first;
    lastCycle_ = last;
    const QSignalBlocker dqBlock(dqCycle_);
    dqCycle_->setRange(first, last);
    if (!dqCycleEdited_) {
        const auto complete = std::find_if(det_.rows.cbegin(), det_.rows.cend(), [](const CycleRow &row) { return row.complete; });
        dqCycle_->setValue(complete == det_.rows.cend() ? first : complete->cycle);
    }
    updateCycleRange();
}

void RunView::updateTree(const QVector<CycleSteps> &rows) {
    const QSignalBlocker blocker(tree_);
    const int scroll = tree_->verticalScrollBar()->value();
    tree_->setUpdatesEnabled(false);
    const double scale = det_.massG > 0 ? 1e3 / det_.massG : kNaN;
    // mAh/g only with an active mass: without one these columns hold only dashes and take room the others need
    tree_->setColumnHidden(3, !(det_.massG > 0));
    tree_->setColumnHidden(4, !(det_.massG > 0));
    const auto recordId = [this](int k) { return data_.seq.value(k, k + 1); };
    // the cycle's mean charge / discharge voltage (energy over charge): with the CE, what the energy efficiency rests on
    const auto meanVoltages = [this](int cycle) {
        const auto row = std::find_if(det_.rows.cbegin(), det_.rows.cend(), [cycle](const CycleRow &r) { return r.cycle == cycle; });
        if (row == det_.rows.cend()) return QString();
        const auto v = [](double x) { return std::isfinite(x) && x > 0 ? QString::number(x, 'f', 2) : QStringLiteral("—"); };
        return QStringLiteral("%1 / %2").arg(v(row->vCharge), v(row->vDischarge));
    };
    int cycleIndex = 0;
    for (const auto &c : rows) {
        auto *cycle = tree_->topLevelItem(cycleIndex);
        while (cycle && cycle->data(0, CycleNumber).toInt() < c.cycle) {
            delete tree_->takeTopLevelItem(cycleIndex);
            cycle = tree_->topLevelItem(cycleIndex);
        }
        if (!cycle || cycle->data(0, CycleNumber).toInt() != c.cycle) {
            cycle = new QTreeWidgetItem;
            cycle->setData(0, CycleNumber, c.cycle);
            tree_->insertTopLevelItem(cycleIndex, cycle);
        }
        ++cycleIndex;
        setTreeRow(cycle, {c.open ? QStringLiteral("%1 · Open").arg(c.cycle) : QString::number(c.cycle),
                           capacity(c.chargeAh), capacity(c.dischargeAh),
                           c.chargeAh != 0 ? fixed(c.chargeAh * scale, 1) : QStringLiteral("—"),
                           c.dischargeAh != 0 ? fixed(c.dischargeAh * scale, 1) : QStringLiteral("—"),
                           fixed(c.ce * 100, 1), QStringLiteral("%1 / %2").arg(elapsed(c.chargeTime), elapsed(c.dischargeTime)),
                           meanVoltages(c.cycle)});
        cycle->setForeground(0, c.open ? QBrush(Theme::current().warn) : QBrush());
        cycle->setToolTip(0, c.open ? QStringLiteral("Unfinished cycle. Excluded from efficiency.") : QString());

        std::map<std::pair<int, CycStep>, QVector<QTreeWidgetItem *>> existing;
        for (int j = 0; j < cycle->childCount(); ++j) {
            auto *step = cycle->child(j);
            existing[{step->data(0, StepNumber).toInt(), CycStep(step->data(0, StepKind).toInt())}] << step;
        }
        int stepIndex = 0;
        for (const auto &s : c.steps) {
            const qint64 firstId = recordId(s.first), lastId = recordId(s.last);
            auto &matching = existing[{s.number, s.kind}];
            const auto prior = std::find_if(matching.begin(), matching.end(), [&](QTreeWidgetItem *item) {
                // Step numbers can repeat within one cycle. The record span distinguishes those runs.
                return item->data(0, FirstRecordId).toLongLong() <= lastId &&
                       item->data(0, LastRecordId).toLongLong() >= firstId;
            });
            QTreeWidgetItem *step;
            int previousFirst = -1;
            if (prior == matching.end()) {
                step = new QTreeWidgetItem;
                cycle->insertChild(stepIndex, step);
                step->setData(0, StepNumber, s.number);
                step->setData(0, StepKind, int(s.kind));
                step->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
            } else {
                step = *prior;
                matching.erase(prior);
                previousFirst = step->data(0, RecordFirst).toInt();
                const int oldIndex = cycle->indexOfChild(step);
                if (oldIndex != stepIndex) {
                    auto *current = tree_->currentItem();
                    const bool restoreCurrent = current && (current == step || current->parent() == step);
                    const bool expanded = step->isExpanded();
                    cycle->takeChild(oldIndex);
                    cycle->insertChild(stepIndex, step);
                    step->setExpanded(expanded);
                    if (restoreCurrent) tree_->setCurrentItem(current);
                }
            }
            ++stepIndex;
            step->setData(0, RecordFirst, s.first);
            step->setData(0, RecordLast, s.last);
            step->setData(0, FirstRecordId, firstId);
            step->setData(0, LastRecordId, lastId);
            setTreeRow(step, {QStringLiteral("%1 · %2").arg(s.number).arg(stepName(s.kind)),
                              capacity(s.chargeAh), capacity(s.dischargeAh),
                              s.chargeAh != 0 ? fixed(s.chargeAh * scale, 1) : QStringLiteral("—"),
                              s.dischargeAh != 0 ? fixed(s.dischargeAh * scale, 1) : QStringLiteral("—"), {},
                              elapsed(s.duration), QStringLiteral("%1 → %2").arg(fixed(s.startV, 3), fixed(s.endV, 3))});
            step->setToolTip(0, step->text(0));
            if (step->isExpanded() || step->childCount() > 0) updateRecords(step, previousFirst);
        }
        while (cycle->childCount() > stepIndex) delete cycle->takeChild(stepIndex);
        if (!initialCycleExpanded_ && std::isfinite(c.ce)) {
            cycle->setExpanded(true);
            initialCycleExpanded_ = true;
        }
    }
    while (tree_->topLevelItemCount() > cycleIndex) delete tree_->takeTopLevelItem(cycleIndex);
    tree_->verticalScrollBar()->setValue(scroll);
    tree_->setUpdatesEnabled(true);
    treeData_ = data_;
    treeMassG_ = det_.massG;
}

void RunView::addRecords(QTreeWidgetItem *item) {
    if (!item->parent() || item->parent()->parent() || item->childCount() != 0) return;
    updateRecords(item, -1);
}

void RunView::updateRecords(QTreeWidgetItem *item, int previousFirst) {
    if (!item->data(0, RecordFirst).isValid() || !item->data(0, RecordLast).isValid()) return;
    const int first = item->data(0, RecordFirst).toInt();
    const int last = item->data(0, RecordLast).toInt();
    if (first < 0 || last < first || last >= data_.size()) return;

    const double scale = det_.massG > 0 ? 1e3 / det_.massG : kNaN;
    const auto differs = [](double a, double b) { return a != b && !(std::isnan(a) && std::isnan(b)); };
    int index = 0, prev = previousFirst;
    for (int k = first; k <= last; ++k, ++index) {
        const qint64 record = data_.seq.value(k, k + 1);
        auto *row = item->child(index);
        while (row && row->data(0, RecordId).toLongLong() < record) {
            delete item->takeChild(index);
            ++prev;
            row = item->child(index);
        }
        const bool insert = !row || row->data(0, RecordId).toLongLong() != record;
        if (insert) {
            row = new QTreeWidgetItem;
            row->setData(0, RecordId, record);
            item->insertChild(index, row);
        }
        const auto kind = data_.kind.value(k, CycStep::Other);
        const auto current = data_.i.value(k, kNaN);
        const bool mixed = kind == CycStep::Pulse || kind == CycStep::Other;
        const double ch = isCharge(kind) || (mixed && current > 0) ? data_.qCharge.value(k) : 0;
        const double dis = isDischarge(kind) || (mixed && current < 0) ? data_.qDischarge.value(k) : 0;
        const auto time = data_.stepT.value(k, kNaN);
        const auto testTime = data_.t.value(k, kNaN);
        if (insert || prev < 0 || treeMassG_ != det_.massG ||
            differs(data_.qCharge.value(k), treeData_.qCharge.value(prev)) ||
            differs(data_.qDischarge.value(k), treeData_.qDischarge.value(prev)) ||
            differs(current, treeData_.i.value(prev, kNaN)) || differs(time, treeData_.stepT.value(prev, kNaN)) ||
            differs(testTime, treeData_.t.value(prev, kNaN)) || differs(data_.v[k], treeData_.v.value(prev, kNaN))) {
            setTreeRow(row, {QStringLiteral("Record %1").arg(record), capacity(ch), capacity(dis),
                             ch != 0 ? fixed(ch * scale, 1) : QStringLiteral("—"),
                             dis != 0 ? fixed(dis * scale, 1) : QStringLiteral("—"), {}, elapsed(time), fixed(data_.v[k], 3)});
            row->setToolTip(0, QStringLiteral("Current %1 mA · Test time %2")
                                  .arg(numeric(current * 1e3), elapsed(testTime)));
        }
        if (!insert) ++prev;
    }
    while (item->childCount() > index) delete item->takeChild(index);
}

// 0: after formation (found by the analysis); otherwise the cycle typed or the first cycle
int RunView::refValueFirst() const {
    for (const CycleRow &row : det_.rows) if (row.complete) return row.cycle;
    return firstCycle_ > 0 ? firstCycle_ : 1;
}

int RunView::refValue() const { return refMode_ >= 0 ? refMode_ : refValueFirst(); }

void RunView::analyse() {
    CyclingInput in;
    in.data = data_;
    in.massG = mass_->value() / 1e3;
    in.referenceCycle = refValue();
    in.running = unfinished_;
    det_ = {};
    tracks_.clear();
    {   // offered with temperatures only
        const int tab = views_->count() - 1;
        const bool has = data_.hasTemperatures() && std::any_of(data_.temp.cbegin(), data_.temp.cend(), [](double x) { return std::isfinite(x); });
        if (!has && views_->currentIndex() == tab) views_->setCurrentIndex(0);
        views_->setTabVisible(tab, has);
    }
    hasCycles_ = false;
    if (data_.isEmpty()) {
        result_ = {};
        verdict_->setText(QString());
        values_->setRowCount(0);
        findings_->clear();
        updateCycleControls();
        plot_->resetView();
        redraw();
        updateTree({});
        copy_->setEnabled(false);
        export_->setEnabled(false);
        return;
    }
    result_ = cycling(in, &det_);
    // the box shows the cycle the choice came to; the list says how (not while a cycle number is being typed: a live
    // run analyses every second, 12-21)
    if (refSync_ || !refCycle_->lineEdit()->hasFocus()) {   // (never under the cursor of someone in the box)
        refSync_ = false;
        const QSignalBlocker b(refCycle_);
        // no complete cycle yet: no cycle to name
        const bool any = det_.referenceCycle > 0;
        refCycle_->setItemText(0, any && refMode_ == 0 ? QStringLiteral("After formation (cycle %1)").arg(det_.referenceCycle)
                                                       : QStringLiteral("After formation"));
        refCycle_->setItemText(1, any && refMode_ < 0 ? QStringLiteral("First cycle (cycle %1)").arg(det_.referenceCycle)
                                                      : QStringLiteral("First cycle"));
        {   // wide enough for all of its text before the text goes in (a narrower box scrolled it to its end, 12-21)
            const QString txt = refMode_ > 0 ? QStringLiteral("Cycle %1").arg(any ? det_.referenceCycle : refMode_)
                                             : refCycle_->itemText(refMode_ == 0 ? 0 : 1);
            refCycle_->setMinimumWidth(refCycle_->fontMetrics().horizontalAdvance(txt) + 48);
        }
        refCycle_->setCurrentIndex(refMode_ == 0 ? 0 : refMode_ < 0 ? 1 : -1);
        if (refMode_ > 0) refCycle_->setEditText(QStringLiteral("Cycle %1").arg(any ? det_.referenceCycle : refMode_));
        else refCycle_->setEditText(refCycle_->itemText(refCycle_->currentIndex()));   // the box says the cycle too (12-21)
        refCycle_->lineEdit()->setCursorPosition(0);   // the start of the text in view, not its end
        QTimer::singleShot(0, refCycle_, [this] {   // after the box has resized (unless typing began meanwhile)
            if (!refCycle_->lineEdit()->hasFocus()) refCycle_->lineEdit()->setCursorPosition(0);
        });
    }
    // dQ/dV peaks followed over the cycles (at most 60 cycles, evenly spread); after the run, as it takes a moment
    if (!in.running) {
        QVector<int> cyc;
        for (const CycleRow &r : det_.rows)
            if (r.complete) cyc << r.cycle;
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
    result_.findings += liveFindings_;
    const bool stop = blocks(result_.findings);
    bool warn = false;
    for (const Finding &f : result_.findings) warn |= f.level == Finding::Warning;
    const Theme &t = Theme::current();
    const QString state = stop ? QStringLiteral("<span style='color:%1'>Results blocked</span>").arg(t.bad.name())
                          : warn ? QStringLiteral("<span style='color:%1'>Usable with warnings</span>").arg(t.warn.name())
                                 : QStringLiteral("<span style='color:%1'>Usable</span>").arg(t.green.name());
    verdict_->setText(QStringLiteral("<span style='font-size:17px; font-weight:600'>%1</span>").arg(state));
    values_->setRowCount(stop ? 0 : int(result_.values.size()));
    if (!stop)
        for (int k = 0; k < result_.values.size(); ++k) {
            values_->setItem(k, 0, new QTableWidgetItem(result_.values[k].name));
            values_->item(k, 0)->setToolTip(result_.values[k].name);
            values_->setItem(k, 1, new QTableWidgetItem(formatQuantity(result_.values[k])));
        }
    renderFindings();
    // screenshots and tests: LIBRECYCLER_EXPORT_AI=file.md writes the AI summary after each analysis
    if (qEnvironmentVariableIsSet("LIBRECYCLER_EXPORT_AI")) {
        QFile out(qEnvironmentVariable("LIBRECYCLER_EXPORT_AI"));
        if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) out.write(aiSummary().toUtf8());
    }
    auto rows = cycleSteps(data_, det_, unfinished_);
    const auto firstActive = std::find_if(rows.begin(), rows.end(), [](const CycleSteps &row) {
        return row.chargeAh > 0 || row.dischargeAh > 0;
    });
    rows.erase(rows.begin(), firstActive);
    if (!rows.isEmpty()) updateCycleRange(rows.first().cycle, rows.last().cycle);
    else updateCycleControls();
    updateTree(rows);
    redraw();
    copy_->setEnabled(result_.reportable());
    export_->setEnabled(hasCyclingColumns(data_));
}

void RunView::redraw() {
    const int v = views_->tabData(views_->currentIndex()).toInt();
    const Theme &t = Theme::current();
    const bool mass = det_.massG > 0;
    const double qs = mass ? 1e3 / det_.massG : 1e3;
    const QString qUnit = mass ? QStringLiteral("mAh/g") : QStringLiteral("mAh");
    QVector<Plot::Series> s;
    plot_->setLabels({}, {});
    plot_->setRightLabel({});
    plot_->setPlaceholder(QStringLiteral("No data in the selected cycles."));
    if (data_.isEmpty()) {
        plot_->clear();
        plot_->setPlaceholder(unfinished_ ? QStringLiteral("Waiting for records.")
                                          : QStringLiteral("No records."));
        return;
    }
    if (!hasCycles_) {
        plot_->clear();
        return;
    }
    plot_->setLog(false, false);   // only the rate plot uses a log scale
    plot_->setMinYSpan(v == VTemperature ? 1 : 0);   // a sensor's last digit stays small
    if (v == VCapacity) {
        Plot::Series ch{{}, t.series(1), false, true, QStringLiteral("Charge")}, dis{{}, t.series(0), false, true, QStringLiteral("Discharge")};
        for (const CycleRow &r : det_.rows) {
            if (!inRange(r.cycle) || !r.complete) continue;
            if (r.qDischarge > 0) {
                dis.pts << QPointF(r.cycle, r.qDischarge * qs);
                dis.flagged << r.flagged;
            }
            if (r.qCharge > 0) ch.pts << QPointF(r.cycle, r.qCharge * qs);
        }
        s << ch << dis;
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("Capacity (%1)").arg(qUnit));
    } else if (v == VFade) {
        // retention at the reference current, the fitted models (the best drawn strongest) and where they head
        Plot::Series pts{{}, t.series(0), false, true, QStringLiteral("Retention")};
        for (int k = 0; k < det_.fitCycles.size(); ++k) {
            if (!inRange(int(det_.fitCycles[k]))) continue;
            pts.pts << QPointF(det_.fitCycles[k], det_.fitRetention[k] * 100);
            pts.flagged << det_.outliers.contains(int(det_.fitCycles[k]));
        }
        s << pts;
        if (!pts.pts.isEmpty()) {
            const double a = pts.pts.first().x(), b = pts.pts.last().x();
            const double end = b + (b > a ? b - a : std::max(1.0, det_.fitCycles.last() - det_.fitCycles.first()));
            // the best, and the models that fit about as well (ΔAIC < 2), each named in the legend; the others not
            // drawn (unnamed lines read as data, 12-21)
            for (int m = int(det_.models.size()) - 1; m >= 0; --m) {   // the best drawn last, on top
                const FadeModel &fm = det_.models[m];
                if (m > 0 && !(fm.dAic < 2)) continue;
                Plot::Series c{{}, m == 0 ? t.series(1) : t.faint, true, false,
                               m == 0 ? QStringLiteral("%1 (best)").arg(fm.name) : QStringLiteral("%1 (as good)").arg(fm.name)};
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
    } else if (v == VRate) {
        // a rate test: each cycle's capacity at its current (faint), and each current's mean ± standard deviation, joined
        // in the order of the current; log current when the currents span more than a factor of 5
        const bool cRate = data_.nominalAh > 0;
        const double xs = cRate ? 1 / data_.nominalAh : 1e3;
        Plot::Series cycles{{}, t.faint, false, true, QStringLiteral("Cycles")};
        // means as points with error bars: no line joining them (a line is only the fitted model, 12-19)
        Plot::Series means{{}, t.series(0), false, true, QStringLiteral("Mean ± SD")};
        means.ring = true;   // open: the cycles' colours show through
        Plot::Series again{{}, t.text, false, true, QStringLiteral("Repeated later (recovery)")};
        again.ring = true;   // a current run before, after faster ones
        // each cycle coloured by its place at its rate, first (yellow) to last (purple): a drift within a rate shows as
        // a colour trend, scatter as mixed colours (12-19)
        auto order = [](double f) {
            const QColor a(0xFD, 0xE7, 0x25), b(0xF0, 0x60, 0x5D), c(0x9C, 0x17, 0x9E);
            const QColor &x = f < 0.5 ? a : b, &y = f < 0.5 ? b : c;
            const double u = f < 0.5 ? f * 2 : (f - 0.5) * 2;
            return QColor::fromRgbF(x.redF() + u * (y.redF() - x.redF()), x.greenF() + u * (y.greenF() - x.greenF()),
                                    x.blueF() + u * (y.blueF() - x.blueF()));
        };
        cycles.label = QStringLiteral("Cycles, yellow first → purple last");
        cycles.color = order(0.5);
        cycles.legendColors = {order(0), order(0.5), order(1)};
        cycles.size = 3.2;
        for (const auto &l : det_.rateLevels) {
            QVector<double> q;
            const int nk = int(l.cycles.size());
            for (int k = 0; k < nk; ++k)
                if (inRange(l.cycles[k])) {
                    cycles.pts << QPointF(l.i * xs, l.q[k] * qs);
                    cycles.pointColor << order(nk > 1 ? double(k) / (nk - 1) : 0.0);
                    q << l.q[k];
                }
            if (q.isEmpty()) continue;
            double m = 0, ss = 0;
            for (double x : q) m += x;
            m /= q.size();
            for (double x : q) ss += (x - m) * (x - m);
            Plot::Series &to = l.again ? again : means;
            to.pts << QPointF(l.i * xs, m * qs);
            to.yErr << (q.size() > 1 ? std::sqrt(ss / (q.size() - 1)) * qs : 0);
            to.text << QString::number(q.size());
        }
        // joined in the order of the current
        QVector<int> idx(means.pts.size());
        std::iota(idx.begin(), idx.end(), 0);
        std::sort(idx.begin(), idx.end(), [&](int a, int b) { return means.pts[a].x() < means.pts[b].x(); });
        Plot::Series sorted = means;
        for (int k = 0; k < idx.size(); ++k) {
            sorted.pts[k] = means.pts[idx[k]];
            sorted.yErr[k] = means.yErr[idx[k]];
            sorted.text[k] = means.text[idx[k]];
        }
        s << cycles << sorted;
        if (!again.pts.isEmpty()) s << again;
        {   // the first cycle at each new current: apart, open, not in the means
            Plot::Series tr{{}, t.muted, false, true, QStringLiteral("First cycle at a new current (left out)")};
            tr.ring = true;
            tr.size = 3.2;
            for (const auto &x : det_.transitions)
                if (inRange(x.cycle)) tr.pts << QPointF(x.i * xs, x.q * qs);
            if (!tr.pts.isEmpty()) s << tr;
        }
        // the fitted rate capability (Tian et al. 2019), drawn over the measured rates and a little beyond
        if (det_.rateFit.ok) {
            const auto &f = det_.rateFit;
            double rlo = INFINITY, rhi = 0;
            for (const auto &l : det_.rateLevels)
                if (l.mean > 0) rlo = std::min(rlo, l.i / l.mean), rhi = std::max(rhi, l.i / l.mean);
            Plot::Series curve{{}, t.series(2), true, false,
                               QStringLiteral("Fit: τ = %1 min, n = %2").arg(f.tau * 60, 0, 'g', 3).arg(f.n, 0, 'f', 2)};
            for (int k = 0; k <= 120 && rhi > 0; ++k) {
                const double r = rlo / 2 * std::pow(rhi * 2 / (rlo / 2), k / 120.0);
                const double q = CyclingDetail::rateModel(r, f.qm, f.tau, f.n);
                curve.pts << QPointF(r * q * xs, q * qs);
            }
            s << curve;
        }
        double lo = INFINITY, hi = 0;
        for (const QPointF &p : sorted.pts) lo = std::min(lo, p.x()), hi = std::max(hi, p.x());
        plot_->setLog(sorted.pts.size() > 1 && hi > 5 * lo, false);
        plot_->setLabels(cRate ? QStringLiteral("Rate (C)") : QStringLiteral("Current (mA)"),
                         QStringLiteral("Capacity (%1)").arg(qUnit));
        if (det_.rateLevels.isEmpty())
            plot_->setPlaceholder(QStringLiteral("Not a rate test: the current does not change between cycles."));
    } else if (v == VResistance) {
        Plot::Series rc{{}, t.series(1), false, true, QStringLiteral("At the start of charge")}, rd{{}, t.series(0), false, true, QStringLiteral("At the start of discharge")};
        for (const CycleRow &r : det_.rows) {
            if (!inRange(r.cycle)) continue;
            if (std::isfinite(r.rCharge)) rc.pts << QPointF(r.cycle, r.rCharge);
            if (std::isfinite(r.rDischarge)) rd.pts << QPointF(r.cycle, r.rDischarge);
        }
        s << rc << rd;
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("DC resistance (Ω)"));
        const auto hasResistance = [](const CycleRow &row) {
            return std::isfinite(row.rCharge) || std::isfinite(row.rDischarge);
        };
        if (std::none_of(det_.rows.cbegin(), det_.rows.cend(), hasResistance))
            plot_->setPlaceholder(QStringLiteral("No rest before a charge or discharge: no resistance step."));
    } else if (v == VEfficiency) {
        Plot::Series ce{{}, t.series(0), false, true, QStringLiteral("Coulombic")}, ee{{}, t.series(1), false, true, QStringLiteral("Energy")};
        for (const CycleRow &r : det_.rows) {
            if (!inRange(r.cycle)) continue;
            if (std::isfinite(r.ce)) ce.pts << QPointF(r.cycle, r.ce * 100);
            if (std::isfinite(r.ee)) ee.pts << QPointF(r.cycle, r.ee * 100);
        }
        s << ce << ee;
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("Efficiency (%)"));
    } else if (v == VProfiles) {
        const auto profiles = voltageProfiles(data_, first_->value(), last_->value());
        // up to five cycles: a colour each, named; more: coloured by cycle number, yellow first to purple last, the
        // first and last named
        auto order = [](double f) {
            const QColor a(0xFD, 0xE7, 0x25), b(0xF0, 0x60, 0x5D), c(0x9C, 0x17, 0x9E);
            const QColor &x = f < 0.5 ? a : b, &y = f < 0.5 ? b : c;
            const double u = f < 0.5 ? f * 2 : (f - 0.5) * 2;
            return QColor::fromRgbF(x.redF() + u * (y.redF() - x.redF()), x.greenF() + u * (y.greenF() - x.greenF()),
                                    x.blueF() + u * (y.blueF() - x.blueF()));
        };
        const bool few = profiles.size() <= 5;
        const int n = int(profiles.size());
        int k = 0;
        for (auto it = profiles.cbegin(); it != profiles.cend(); ++it, ++k) {
            bool labelled = false;
            for (const Profile &p : it.value()) {
                const bool named = few || k == 0 || k == n - 1;
                const QString label = !labelled && named ? QStringLiteral("Cycle %1").arg(it.key()) : QString();
                Plot::Series x{{}, few ? t.series(k) : order(n > 1 ? double(k) / (n - 1) : 0.0), true, false, label};
                for (int j = 0; j < p.q.size(); ++j) x.pts << QPointF(p.q[j] * qs, p.v[j]);
                s << x;
                labelled = true;
            }
        }
        plot_->setLabels(mass ? QStringLiteral("Specific capacity (mAh/g)") : QStringLiteral("Capacity (mAh)"),
                         QStringLiteral("Voltage (V)"));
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
            for (int k = 0; k < tr.cycles.size(); ++k)
                if (inRange(tr.cycles[k])) x.pts << QPointF(tr.cycles[k], tr.v[k]);
            s << x;
        }
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("Peak position (V)"));
        if (s.isEmpty())
            plot_->setPlaceholder(unfinished_ ? QStringLiteral("Peaks are followed when the run ends.")
                                                         : QStringLiteral("No dQ/dV peak followed over two or more cycles."));
    } else if (v == VTime && hasCyclingColumns(data_)) {
        Plot::Series vv{{}, t.series(0), true, false, QStringLiteral("Voltage")};
        vv.rightAxis = true;
        Plot::Series ii{{}, t.series(1), true, false, QStringLiteral("Current")};
        const auto points = std::count_if(data_.cycle.cbegin(), data_.cycle.cend(), [this](int c) { return inRange(c); });
        const auto stride = std::max<decltype(points)>(1, (points + 19999) / 20000);
        int selected = 0;
        for (int k = 0; k < data_.size(); ++k) {
            if (!inRange(data_.cycle[k])) continue;
            const bool boundary = startsCyclingStep(data_, k) || k == data_.size() - 1 || startsCyclingStep(data_, k + 1);
            if (selected++ % stride != 0 && !boundary) continue;
            vv.pts << QPointF(data_.t[k] / 3600, data_.v[k]);
            ii.pts << QPointF(data_.t[k] / 3600, data_.i[k] * 1e3);
        }
        s << ii << vv;
        plot_->setLabels(QStringLiteral("Time (h)"), QStringLiteral("Current (mA)"));
        plot_->setRightLabel(QStringLiteral("Voltage (V)"));
    }
    if (v == VTemperature && data_.hasTemperatures()) {
        QString place = data_.tempPlace == QLatin1String("cell") ? QStringLiteral("At the cell")
                        : data_.tempPlace == QLatin1String("room") ? QStringLiteral("Room") : QString();
        if (!data_.tempSensor.isEmpty() && !place.isEmpty()) place = data_.tempSensor + QStringLiteral(", ") + place.toLower();
        double lowest = INFINITY, highest = -INFINITY;
        QVector<double> shown;
        qsizetype records = 0;
        for (int k = 0; k < data_.size(); ++k) {
            if (!inRange(data_.cycle[k])) continue;
            ++records;
            if (std::isfinite(data_.temp[k])) shown << data_.temp[k];
        }
        const QString part = coverageText(shown.size(), records, QStringLiteral("records")).mid(2);
        QStringList notes;   // legend lines of their own: the plot may be narrow
        if (tempAgainst_->currentIndex() == 0) {
            const TemperatureMean m = temperatureMean(shown);
            lowest = m.lowest, highest = m.highest;
            Plot::Series x{{}, t.series(0), true, false, place.isEmpty() ? temperatureText(m) : place};
            const qsizetype stride = std::max<qsizetype>(1, (shown.size() + 19999) / 20000);
            qsizetype n = 0;
            for (int k = 0; k < data_.size(); ++k)
                if (inRange(data_.cycle[k]) && std::isfinite(data_.temp[k]) && n++ % stride == 0) x.pts << QPointF(data_.t[k] / 3600, data_.temp[k]);
            if (!x.pts.isEmpty()) s << x;
            if (!place.isEmpty()) notes << temperatureText(m);
        } else {
            Plot::Series mean{{}, t.series(0), false, true, place.isEmpty() ? QStringLiteral("Mean") : place + QStringLiteral(", mean")};
            Plot::Series lo{{}, t.faint, true, false, QStringLiteral("Lowest and highest")}, hi{{}, t.faint, true, false, QString()};
            for (const CycleTemperature &c : cycleTemperatures(data_)) {
                if (!inRange(c.cycle)) continue;
                mean.pts << QPointF(c.cycle, c.t.mean);
                lo.pts << QPointF(c.cycle, c.t.lowest);
                hi.pts << QPointF(c.cycle, c.t.highest);
                lowest = std::min(lowest, c.t.lowest), highest = std::max(highest, c.t.highest);
            }
            if (!mean.pts.isEmpty()) s << lo << hi << mean;
        }
        if (!part.isEmpty()) notes << part;
        if (!s.isEmpty()) {   // room above the curves for the legend: not drawn
            const QPointF top(s.first().pts.first().x(), highest + (0.3 + 0.15 * notes.size()) * std::max(highest - lowest, 1.0));
            s << Plot::Series{{top}, QColor(), false, false, QString(), {}, {}};
            for (const QString &n : std::as_const(notes)) s << Plot::Series{{}, QColor(Qt::transparent), false, false, n, {}, {}};
        }
        plot_->setLabels(tempAgainst_->currentIndex() == 0 ? QStringLiteral("Time (h)") : QStringLiteral("Cycle"), QStringLiteral("Temperature (°C)"));
    }
    plot_->setSeries(s);
}

void RunView::copyResult() {
    if (!result_.reportable()) return;
    QStringList l;
    QStringList who{!cell().isEmpty() ? cell() : name_.isEmpty() ? QStringLiteral("Cell") : name_};
    if (!data_.channel.isEmpty()) who << data_.channel;
    if (data_.testId > 0) who << QStringLiteral("test %1").arg(data_.testId);
    l << who.join(QStringLiteral(" · "));
    for (const Quantity &q : result_.values) l << QStringLiteral("%1 = %2").arg(q.name, formatQuantity(q));
    for (const Finding &f : result_.findings)
        if (f.level == Finding::Warning) l << QStringLiteral("Warning: %1").arg(f.text);
    QApplication::clipboard()->setText(l.join(QLatin1Char('\n')));
    emit message(QStringLiteral("Result copied"));
}

CyclerData RunView::exportData() const {
    CyclerData d = data_;
    d.barcode = cell().isEmpty() ? name_ : cell();
    return d;
}

QString RunView::exportName() const {
    QString n = name_.isEmpty() ? QStringLiteral("cell") : name_;
    if (!cell().isEmpty() && cell() != name_) n += QStringLiteral(" · ") + cell();
    return n.replace(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]")), QStringLiteral("-"));
}

void RunView::setTimeLeft(const QString &text, const QString &tip) {
    if (timeLeft_->text() != text) timeLeft_->setText(text);
    if (timeLeft_->toolTip() != tip) timeLeft_->setToolTip(tip);
}

void RunView::setCyclesInTotal(bool shown, int cycles) {
    totalLabel_->setVisible(shown);
    total_->setVisible(shown);
    if (!total_->hasFocus()) total_->setText(cycles > 0 ? QString::number(cycles) : QString());
}

// LibreCycler's own record (every point, with the cell and channel in its header): opens again with File ▸ Open
bool RunView::writeTo(const QString &path, QString *error, FileKind kind) const {
    if (kind == Record) return writeCyclerCsv(path, exportData(), error);
    if (kind == Workbook) return writeCyclerXlsx(path, exportData(), det_, error);
    const QByteArray text = aiSummary().toUtf8();
    QFile out(path);
    if (out.open(QIODevice::WriteOnly | QIODevice::Truncate) && out.write(text) == text.size() && out.flush()) return true;
    *error = QStringLiteral("Could not write %1.").arg(path);
    return false;
}
void RunView::saveNative() {
    if (data_.isEmpty()) return;
    const QString base = files_.isEmpty() ? exportName() : QFileInfo(files_.first()).completeBaseName();
    const QString dir = files_.isEmpty() ? QSettings().value(QStringLiteral("lastDir")).toString() : QFileInfo(files_.first()).absolutePath();
    QString safe = base;
    safe.replace(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]")), QStringLiteral("-"));
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Save as"), QDir(dir).filePath(safe + QStringLiteral(".csv")),
                                                      QStringLiteral("LibreCycler record (*.csv)"));
    if (path.isEmpty()) return;
    QString err;
    if (writeTo(path, &err, Record)) emit message(QStringLiteral("Saved: %1").arg(path));
    else QMessageBox::warning(this, QStringLiteral("Save as"), err);
}

// the test in a few pages of Markdown for an AI assistant (or a colleague): the cell, the per-cycle table, the rate
// levels and fit, every result and finding with how it was found; not the raw points. Saved and put on the clipboard
QString RunView::aiSummary() const {
    QStringList o;
    const QString cell = !this->cell().isEmpty() ? this->cell() : name_.isEmpty() ? QStringLiteral("Cell") : name_;
    o << QStringLiteral("# Battery cycling test: %1").arg(cell) << QString();
    o << QStringLiteral("Exported by LibreCycler %1 on %2. Capacities in mAh%3; currents in mA; potentials in V.")
             .arg(QCoreApplication::applicationVersion(), QDate::currentDate().toString(Qt::ISODate),
                  det_.massG > 0 ? QStringLiteral(" (and mAh/g, active mass %1 mg)").arg(det_.massG * 1e3, 0, 'g', 4) : QString())
      << QString();
    o << QStringLiteral("## Test") << QString();
    if (!data_.instrument.isEmpty()) o << QStringLiteral("- Instrument: %1").arg(data_.instrument);
    if (!data_.channel.isEmpty()) o << QStringLiteral("- Channel: %1").arg(data_.channel);
    if (data_.testId) o << QStringLiteral("- Test id: %1").arg(data_.testId);
    if (data_.started.isValid()) o << QStringLiteral("- Started: %1").arg(data_.started.toString(Qt::ISODate));
    if (data_.nominalAh > 0) o << QStringLiteral("- Nominal capacity: %1 mAh").arg(data_.nominalAh * 1e3, 0, 'g', 4);
    if (!data_.remarks.isEmpty()) o << QStringLiteral("- Remarks: %1").arg(data_.remarks);
    o << QStringLiteral("- Records: %1 over %2 h, %3 cycles").arg(data_.size()).arg(data_.t.isEmpty() ? 0.0 : data_.t.last() / 3600, 0, 'f', 1).arg(det_.rows.size());
    for (const QString &a : data_.assumptions) o << QStringLiteral("- Read with the assumption: %1").arg(a);
    o << QString() << QStringLiteral("## Verdict and results") << QString();
    const bool stop = std::any_of(result_.findings.cbegin(), result_.findings.cend(), [](const Finding &f) { return f.level == Finding::Stop; });
    const bool warn = std::any_of(result_.findings.cbegin(), result_.findings.cend(), [](const Finding &f) { return f.level == Finding::Warning; });
    o << (stop ? QStringLiteral("**Results blocked.**") : warn ? QStringLiteral("**Usable with warnings.**") : QStringLiteral("**Usable.**")) << QString();
    o << QStringLiteral("| Quantity | Value |") << QStringLiteral("|---|---|");
    for (const Quantity &q : result_.values) o << QStringLiteral("| %1 | %2 |").arg(q.name, formatQuantity(q));
    o << QString() << QStringLiteral("## Findings") << QString();
    for (const Finding &f : result_.findings) {
        const QString lv = f.level == Finding::Stop ? QStringLiteral("STOP") : f.level == Finding::Warning ? QStringLiteral("Warning") : QStringLiteral("Note");
        o << QStringLiteral("- **%1**: %2%3").arg(lv, f.text, f.advice.isEmpty() ? QString() : QStringLiteral(" *What to do:* ") + f.advice);
    }
    if (!det_.rateLevels.isEmpty()) {
        o << QString() << QStringLiteral("## Rate levels (in the order run)") << QString()
          << QStringLiteral("| Current (mA) | Cycles | Mean capacity (mAh) | SD (mAh) | Repeated later |") << QStringLiteral("|---|---|---|---|---|");
        for (const auto &l : det_.rateLevels)
            o << QStringLiteral("| %1 | %2–%3 | %4 | %5 | %6 |").arg(l.i * 1e3, 0, 'g', 4).arg(l.cycles.first()).arg(l.cycles.last())
                     .arg(l.mean * 1e3, 0, 'g', 5).arg(l.sd * 1e3, 0, 'g', 2).arg(l.again ? QStringLiteral("yes") : QStringLiteral("no"));
        if (det_.rateFit.ok)
            o << QString() << QStringLiteral("Fit (Tian et al., Nat. Commun. 10 (2019) 1933, Q = Qm[1 − (Rτ)ⁿ(1 − e^(−(Rτ)^−n))], R = I/Q): "
                                             "Qm = %1 ± %2 mAh, τ = %3 ± %4 min, n = %5 ± %6, mean deviation %7 %.")
                                     .arg(det_.rateFit.qm * 1e3, 0, 'g', 4).arg(det_.rateFit.qmErr * 1e3, 0, 'g', 2)
                                     .arg(det_.rateFit.tau * 60, 0, 'g', 3).arg(det_.rateFit.tauErr * 60, 0, 'g', 2)
                                     .arg(det_.rateFit.n, 0, 'f', 2).arg(det_.rateFit.nErr, 0, 'f', 2).arg(det_.rateFit.rms * 100, 0, 'f', 1);
    }
    o << QString() << QStringLiteral("## Cycles") << QString()
      << QStringLiteral("| Cycle | Charge (mAh) | Discharge (mAh) | CE (%) | EE (%) | V charge | V discharge | I charge (mA) | I discharge (mA) | Charge at constant voltage (%) | R (Ω) | Retention (%) | Flagged |")
      << QStringLiteral("|---|---|---|---|---|---|---|---|---|---|---|---|---|");
    auto f = [](double x, double sc, int d) { return std::isfinite(x) ? QString::number(x * sc, 'f', d) : QStringLiteral("–"); };
    for (const CycleRow &r : det_.rows) {
        const double res = std::isfinite(r.rDischarge) ? r.rDischarge : r.rCharge;
        o << QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | %7 | %8 | %9 | %10 | %11 | %12 | %13 |")
                 .arg(r.cycle).arg(f(r.qCharge, 1e3, 4), f(r.qDischarge, 1e3, 4), f(r.ce, 100, 1), f(r.ee, 100, 1), f(r.vCharge, 1, 3),
                      f(r.vDischarge, 1, 3), f(r.iCharge, 1e3, 3), f(r.iDischarge, 1e3, 3))
                 .arg(f(r.cvShare, 100, 0), f(res, 1, 1), f(r.retention, 100, 1), r.flagged ? QStringLiteral("yes") : QString());
    }
    o << QString() << QStringLiteral("Methods: Help ▸ Methods and Help ▸ References in LibreCycler. Raw points are not included; "
                                     "the LibreCycler record (File ▸ Save as) holds them.");
    return o.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

void RunView::exportForAi() {
    if (data_.isEmpty()) return;
    const QString base = files_.isEmpty() ? exportName() : QFileInfo(files_.first()).completeBaseName();
    const QString dir = files_.isEmpty() ? QSettings().value(QStringLiteral("lastDir")).toString() : QFileInfo(files_.first()).absolutePath();
    QString safe = base;
    safe.replace(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]")), QStringLiteral("-"));
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Export for AI"), QDir(dir).filePath(safe + QStringLiteral(" summary.md")),
                                                      QStringLiteral("Markdown (*.md)"));
    if (path.isEmpty()) return;
    QString err;
    if (!writeTo(path, &err, Summary)) {
        QMessageBox::warning(this, QStringLiteral("Export for AI"), err);
        return;
    }
    QApplication::clipboard()->setText(aiSummary());
    emit message(QStringLiteral("Saved %1 and copied it: paste it into an AI assistant").arg(path));
}

void RunView::exportExcel() {
    if (data_.isEmpty()) return;
    const QString base = files_.isEmpty() ? exportName() : QFileInfo(files_.first()).completeBaseName();
    const QString dir = files_.isEmpty() ? QSettings().value(QStringLiteral("lastDir")).toString() : QFileInfo(files_.first()).absolutePath();
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Export to Excel"), QDir(dir).filePath(base + QStringLiteral(".xlsx")),
                                                      QStringLiteral("Excel workbook (*.xlsx)"));
    if (path.isEmpty()) return;
    QString err;
    if (writeTo(path, &err, Workbook)) emit message(QStringLiteral("Exported: %1").arg(path));
    else QMessageBox::warning(this, QStringLiteral("Export"), err);
}
