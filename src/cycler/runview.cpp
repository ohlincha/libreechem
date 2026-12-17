#include "cycler/runview.h"

#include "app/format.h"
#include "app/plot.h"
#include "app/theme.h"
#include "core/cycfile.h"

#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QPainter>
#include <QSet>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QTabBar>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

using namespace echem;

namespace {
enum View { VCapacity, VEfficiency, VFade, VResistance, VProfiles, VDqdv, VPeaks, VTime, VCycles };
constexpr int RecordFirst = Qt::UserRole;
constexpr int RecordLast = Qt::UserRole + 1;

QString esc(const QString &s) { return s.toHtmlEscaped(); }
QString numeric(double x, int digits = 4) {
    return std::isfinite(x) ? QString::number(x, 'g', digits) : QStringLiteral("—");
}

QDoubleSpinBox *decimal(QWidget *parent, double lo, double hi, double value, const QString &suffix) {
    auto *box = new QDoubleSpinBox(parent);
    box->setRange(lo, hi);
    box->setValue(value);
    box->setSuffix(suffix);
    box->setKeyboardTracking(false);
    return box;
}

QSpinBox *cycleBox(QWidget *parent, const QString &label) {
    auto *box = new QSpinBox(parent);
    box->setAccessibleName(label);
    box->setKeyboardTracking(false);
    box->setRange(0, 0);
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
        const Theme &theme = Theme::current();
        QPainter p(this);
        p.setFont(Theme::ui(11));
        const int left = 20, right = width() - 20;
        const double count = std::max(1, last_ - first_ + 1);
        const auto position = [&](double cycle) { return left + (cycle - first_ + 0.5) * (right - left) / count; };
        p.setPen(theme.border2);
        p.drawLine(left, 9, right, 9);
        if (isEnabled()) {
            p.setPen(QPen(theme.accent, 3));
            p.drawLine(QPointF(position(from_ - 0.5), 9), QPointF(position(to_ + 0.5), 9));
        }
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

RunView::RunView(const QString &name, QWidget *parent) : QWidget(parent), name_(name) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(8);

    auto *bar = new QHBoxLayout;
    views_ = new QTabBar(this);
    views_->setObjectName(QStringLiteral("runPlots"));
    views_->setExpanding(false);
    views_->setDrawBase(false);
    for (const auto &[title, view] : {std::pair{"Voltage profiles", VProfiles}, {"Capacity", VCapacity}, {"Fade", VFade},
                                      {"Current and voltage", VTime}, {"Efficiency", VEfficiency}, {"Resistance", VResistance},
                                      {"dQ/dV", VDqdv}, {"dQ/dV peaks", VPeaks}})
        views_->setTabData(views_->addTab(QString::fromUtf8(title)), view);
    bar->addWidget(views_, 1);
    export_ = new QPushButton(QStringLiteral("Export to Excel…"), this);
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
    tree_->setHeaderLabels({QStringLiteral("Cycle / step"), QStringLiteral("Chg Ah"), QStringLiteral("Disch Ah"),
                            QStringLiteral("Chg mAh/g"), QStringLiteral("Disch mAh/g"), QStringLiteral("CE %"),
                            QStringLiteral("Time (h)"), QStringLiteral("Voltage (V)")});
    tree_->header()->setSectionResizeMode(QHeaderView::Interactive);
    const int widths[] = {166, 68, 69, 84, 93, 51, 96, 98};
    for (int k = 0; k < int(std::size(widths)); ++k) tree_->setColumnWidth(k, widths[k]);
    tree_->headerItem()->setToolTip(6, QStringLiteral("Charge / discharge time per cycle, elapsed time per step."));
    tree_->headerItem()->setToolTip(7, QStringLiteral("Start → end voltage per step."));
    tree_->setUniformRowHeights(true);
    tree_->setAlternatingRowColors(true);
    tree_->setIndentation(16);
    split->setSizes({590, 910});
    layout->addWidget(split, 4);

    auto *controls = new QHBoxLayout;
    controls->addWidget(new QLabel(QStringLiteral("Cycles"), this));
    first_ = cycleBox(this, QStringLiteral("First plotted cycle"));
    last_ = cycleBox(this, QStringLiteral("Last plotted cycle"));
    controls->addWidget(first_);
    controls->addWidget(new QLabel(QStringLiteral("–"), this));
    controls->addWidget(last_);
    follow_ = new QCheckBox(QStringLiteral("Latest 5"), this);
    follow_->setChecked(true);
    follow_->setToolTip(QStringLiteral("Follow the latest five cycles."));
    controls->addWidget(follow_);
    controls->addSpacing(14);
    controls->addWidget(new QLabel(QStringLiteral("Active mass"), this));
    mass_ = decimal(this, 0, 100000, 0, QStringLiteral(" mg"));
    mass_->setSpecialValueText(QStringLiteral("Unknown"));
    mass_->setToolTip(QStringLiteral("Mass of active material for specific capacity."));
    controls->addWidget(mass_);
    refSettings_ = new QWidget(this);
    auto *ref = new QHBoxLayout(refSettings_);
    ref->setContentsMargins(8, 0, 0, 0);
    ref->addWidget(new QLabel(QStringLiteral("Retention vs cycle"), this));
    refCycle_ = cycleBox(this, QStringLiteral("Retention reference cycle"));
    refCycle_->setSpecialValueText(QStringLiteral("After formation"));
    ref->addWidget(refCycle_);
    controls->addWidget(refSettings_);
    refSettings_->hide();
    dqSettings_ = new QWidget(this);
    auto *dq = new QHBoxLayout(dqSettings_);
    dq->setContentsMargins(8, 0, 0, 0);
    dq->addWidget(new QLabel(QStringLiteral("dQ/dV cycle"), this));
    dqCycle_ = cycleBox(this, QStringLiteral("dQ/dV cycle"));
    dq->addWidget(dqCycle_);
    dq->addWidget(new QLabel(QStringLiteral("Voltage step"), this));
    dqBin_ = decimal(this, 1, 50, 5, QStringLiteral(" mV"));
    dqBin_->setDecimals(0);
    dq->addWidget(dqBin_);
    controls->addWidget(dqSettings_);
    dqSettings_->hide();
    ruler_ = new CycleRuler(this);
    ruler_->hide();
    controls->addWidget(ruler_, 1);
    layout->addLayout(controls);

    auto *summary = new QHBoxLayout;
    verdict_ = new QLabel(this);
    verdict_->setTextFormat(Qt::RichText);
    summary->addWidget(verdict_, 1);
    copy_ = new QPushButton(QStringLiteral("Copy result"), this);
    copy_->setProperty("chip", true);
    copy_->setProperty("small", true);
    copy_->setEnabled(false);
    summary->addWidget(copy_);
    layout->addLayout(summary);

    auto *result = new QSplitter(this);
    values_ = new QTableWidget(0, 2, result);
    values_->setHorizontalHeaderLabels({QStringLiteral("Quantity"), QStringLiteral("Value")});
    values_->verticalHeader()->hide();
    values_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    values_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    values_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    values_->setSelectionMode(QAbstractItemView::NoSelection);
    findings_ = new QTextBrowser(result);
    result->setSizes({630, 850});
    layout->addWidget(result, 1);

    connect(views_, &QTabBar::currentChanged, this, [this](int i) {
        const int view = views_->tabData(i).toInt();
        dqSettings_->setVisible(view == VDqdv);
        refSettings_->setVisible(view == VFade);
        const bool range = view != VDqdv && !data_.isEmpty();
        first_->setEnabled(range);
        last_->setEnabled(range);
        follow_->setEnabled(range);
        ruler_->setVisible(range);
        plot_->resetView();
        redraw();
    });
    connect(export_, &QPushButton::clicked, this, &RunView::exportExcel);
    connect(copy_, &QPushButton::clicked, this, &RunView::copyResult);
    connect(tree_, &QTreeWidget::itemExpanded, this, &RunView::addRecords);
    connect(mass_, &QDoubleSpinBox::valueChanged, this, [this] { massEdited_ = true; analyse(); });
    connect(refCycle_, &QSpinBox::valueChanged, this, &RunView::analyse);
    connect(dqCycle_, &QSpinBox::valueChanged, this, &RunView::redraw);
    connect(dqBin_, &QDoubleSpinBox::valueChanged, this, &RunView::redraw);
    const auto rangeChanged = [this] {
        const QSignalBlocker block(follow_);
        follow_->setChecked(false);
        first_->setMaximum(last_->value());
        last_->setMinimum(first_->value());
        ruler_->setCycles(first_->minimum(), last_->maximum(), first_->value(), last_->value());
        plot_->resetView();
        redraw();
    };
    connect(first_, &QSpinBox::valueChanged, this, rangeChanged);
    connect(last_, &QSpinBox::valueChanged, this, rangeChanged);
    connect(follow_, &QCheckBox::toggled, this, [this](bool on) {
        if (!on) return;
        updateCycleRange(first_->minimum(), last_->maximum());
        plot_->resetView();
        redraw();
    });
    first_->setEnabled(false);
    last_->setEnabled(false);
    follow_->setEnabled(false);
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

void RunView::showView(int view) {
    if (view == VCycles) {
        tree_->setFocus();
        return;
    }
    for (int k = 0; k < views_->count(); ++k)
        if (views_->tabData(k).toInt() == view) views_->setCurrentIndex(k);
}

bool RunView::inRange(int cycle) const { return cycle >= first_->value() && cycle <= last_->value(); }

void RunView::updateCycleRange(int first, int last) {
    const QSignalBlocker b1(first_), b2(last_), b3(refCycle_), b4(dqCycle_);
    const bool enabled = views_->tabData(views_->currentIndex()).toInt() != VDqdv;
    first_->setEnabled(enabled);
    last_->setEnabled(enabled);
    follow_->setEnabled(enabled);
    ruler_->setVisible(enabled);
    const int lo = follow_->isChecked() ? std::max(first, last - 4) : std::clamp(first_->value(), first, last);
    const int hi = follow_->isChecked() ? last : std::clamp(last_->value(), lo, last);
    ruler_->setCycles(first, last, lo, hi);
    first_->setRange(first, hi);
    last_->setRange(lo, last);
    first_->setValue(lo);
    last_->setValue(hi);
    refCycle_->setMaximum(last);
    dqCycle_->setRange(first, last);
}

void RunView::updateTree(const QVector<CycleSteps> &rows) {
    // Preserve expansion and scroll positions when live data replace the rows.
    QMap<int, QSet<int>> expanded;
    for (int k = 0; k < tree_->topLevelItemCount(); ++k) {
        auto *cycle = tree_->topLevelItem(k);
        if (!cycle->isExpanded()) continue;
        auto &steps = expanded[cycle->data(0, Qt::UserRole).toInt()];
        for (int j = 0; j < cycle->childCount(); ++j)
            if (cycle->child(j)->isExpanded()) steps.insert(j);
    }
    if (!initialCycleExpanded_ && expanded.isEmpty()) {
        const auto firstComplete = std::find_if(rows.begin(), rows.end(), [](const auto &row) { return std::isfinite(row.ce); });
        if (firstComplete != rows.end()) {
            expanded[firstComplete->cycle] = {};
            initialCycleExpanded_ = true;
        }
    }
    const QSignalBlocker blocker(tree_);
    const int scroll = tree_->verticalScrollBar()->value();
    tree_->setUpdatesEnabled(false);
    tree_->clear();
    const double scale = det_.massG > 0 ? 1e3 / det_.massG : kNaN;
    for (const auto &c : rows) {
        auto *cycle = new QTreeWidgetItem(tree_);
        cycle->setData(0, Qt::UserRole, c.cycle);
        cycle->setText(0, c.open ? QStringLiteral("%1 · Open").arg(c.cycle) : QString::number(c.cycle));
        cycle->setText(1, numeric(c.chargeAh));
        cycle->setText(2, numeric(c.dischargeAh));
        cycle->setText(3, numeric(c.chargeAh * scale));
        cycle->setText(4, numeric(c.dischargeAh * scale));
        cycle->setText(5, numeric(c.ce * 100, 5));
        cycle->setText(6, QStringLiteral("%1 / %2").arg(numeric(c.chargeTime / 3600), numeric(c.dischargeTime / 3600)));
        if (c.open) {
            cycle->setForeground(0, Theme::current().warn);
            cycle->setToolTip(0, QStringLiteral("Unfinished cycle. Excluded from efficiency."));
        }
        const bool show = expanded.contains(c.cycle);
        for (int j = 0; j < c.steps.size(); ++j) {
            const auto &s = c.steps[j];
            auto *step = new QTreeWidgetItem(cycle);
            step->setText(0, QStringLiteral("%1 · %2").arg(s.number).arg(stepName(s.kind)));
            step->setToolTip(0, step->text(0));
            step->setText(1, numeric(s.chargeAh));
            step->setText(2, numeric(s.dischargeAh));
            step->setText(3, numeric(s.chargeAh * scale));
            step->setText(4, numeric(s.dischargeAh * scale));
            step->setText(6, numeric(s.duration / 3600));
            step->setText(7, QStringLiteral("%1 → %2").arg(numeric(s.startV), numeric(s.endV)));
            step->setData(0, RecordFirst, s.first);
            step->setData(0, RecordLast, s.last);
            step->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
            if (show && expanded[c.cycle].contains(j)) {
                addRecords(step);
                step->setExpanded(true);
            }
        }
        cycle->setExpanded(show);
    }
    tree_->verticalScrollBar()->setValue(scroll);
    tree_->setUpdatesEnabled(true);
}

void RunView::addRecords(QTreeWidgetItem *item) {
    if (!item->parent() || item->childCount() != 0) return;
    const int first = item->data(0, RecordFirst).toInt();
    const int last = item->data(0, RecordLast).toInt();
    const double scale = det_.massG > 0 ? 1e3 / det_.massG : kNaN;
    for (int k = first; k <= last; ++k) {
        const double ch = data_.qCharge.value(k), dis = data_.qDischarge.value(k);
        const auto record = data_.seq.value(k, k + 1);
        auto *row = new QTreeWidgetItem(item, {QStringLiteral("Record %1").arg(record), numeric(ch), numeric(dis),
                                               numeric(ch * scale), numeric(dis * scale), {},
                                               numeric(data_.stepT.value(k) / 3600), numeric(data_.v[k])});
        row->setToolTip(0, QStringLiteral("Current %1 mA · Test time %2 h")
                              .arg(numeric(data_.i.value(k) * 1e3), numeric(data_.t.value(k) / 3600)));
    }
}

void RunView::analyse() {
    CyclingInput in;
    in.data = data_;
    in.massG = mass_->value() / 1e3;
    in.referenceCycle = refCycle_->value();
    in.running = unfinished_;
    det_ = {};
    if (data_.isEmpty()) {
        result_ = {};
        verdict_->setText(QString());
        values_->setRowCount(0);
        findings_->clear();
        redraw();
        updateTree({});
        copy_->setEnabled(false);
        export_->setEnabled(false);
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
    const auto rows = cycleSteps(data_, det_, unfinished_);
    if (!rows.isEmpty()) updateCycleRange(rows.first().cycle, rows.last().cycle);
    updateTree(rows);
    redraw();
    copy_->setEnabled(result_.reportable());
    export_->setEnabled(true);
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
        plot_->setPlaceholder(QStringLiteral("Waiting for records."));
        return;
    }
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
            const double a = pts.pts.first().x(), end = pts.pts.last().x();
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
            if (!inRange(r.cycle)) continue;
            if (std::isfinite(r.rCharge)) rc.pts << QPointF(r.cycle, r.rCharge);
            if (std::isfinite(r.rDischarge)) rd.pts << QPointF(r.cycle, r.rDischarge);
        }
        s << rc << rd;
        plot_->setLabels(QStringLiteral("Cycle"), QStringLiteral("DC resistance (Ω)"));
        if (rc.pts.isEmpty() && rd.pts.isEmpty()) plot_->setPlaceholder(QStringLiteral("No rest before a charge or discharge: no resistance step."));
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
        int k = 0;
        for (auto it = profiles.cbegin(); it != profiles.cend(); ++it, ++k) {
            bool labelled = false;
            for (const Profile &p : it.value()) {
                const QString label = !labelled && profiles.size() <= 5 ? QString::number(it.key()) : QString();
                Plot::Series x{{}, t.series(k), true, false, label};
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
    } else if (v == VTime) {
        Plot::Series vv{{}, t.series(0), true, false, QStringLiteral("Voltage")};
        vv.rightAxis = true;
        Plot::Series ii{{}, t.series(1), true, false, QStringLiteral("Current")};
        const int stride = std::max(1, data_.size() / 20000);
        for (int k = 0; k < data_.size(); ++k) {
            if (!inRange(data_.cycle[k])) continue;
            const bool boundary = k == 0 || k == data_.size() - 1 || data_.stepCount.value(k) != data_.stepCount.value(k - 1) ||
                                  data_.stepCount.value(k) != data_.stepCount.value(k + 1);
            if (!boundary && k % stride != 0) continue;
            vv.pts << QPointF(data_.t[k] / 3600, data_.v[k]);
            ii.pts << QPointF(data_.t[k] / 3600, data_.i[k] * 1e3);
        }
        s << ii << vv;
        plot_->setLabels(QStringLiteral("Time (h)"), QStringLiteral("Current (mA)"));
        plot_->setRightLabel(QStringLiteral("Voltage (V)"));
    }
    plot_->setSeries(s);
}

void RunView::copyResult() {
    if (!result_.reportable()) return;
    QStringList l;
    l << (name_.isEmpty() ? QStringLiteral("Cell") : name_);
    for (const Quantity &q : result_.values) l << QStringLiteral("%1 = %2").arg(q.name, formatQuantity(q));
    for (const Finding &f : result_.findings)
        if (f.level == Finding::Warning) l << QStringLiteral("Warning: %1").arg(f.text);
    QApplication::clipboard()->setText(l.join(QLatin1Char('\n')));
    emit message(QStringLiteral("Result copied"));
}

void RunView::exportExcel() {
    if (data_.isEmpty()) return;
    const QString base = files_.isEmpty() ? name_ : QFileInfo(files_.first()).completeBaseName();
    const QString dir = files_.isEmpty() ? QSettings().value(QStringLiteral("lastDir")).toString() : QFileInfo(files_.first()).absolutePath();
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Export to Excel"), QDir(dir).filePath(base + QStringLiteral(".xlsx")),
                                                      QStringLiteral("Excel workbook (*.xlsx)"));
    if (path.isEmpty()) return;
    CyclerData d = data_;
    if (d.barcode.isEmpty()) d.barcode = name_;
    QString err;
    if (writeCyclerXlsx(path, d, det_, &err)) emit message(QStringLiteral("Exported: %1").arg(path));
    else QMessageBox::warning(this, QStringLiteral("Export"), err);
}
