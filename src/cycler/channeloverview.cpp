#include "cycler/channeloverview.h"
#include "app/theme.h"
#include "core/neware.h"

#include <QAbstractButton>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QGridLayout>
#include <algorithm>
#include <cmath>
#include <functional>
#include <QMouseEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTableWidget>
#include <QVBoxLayout>

using namespace echem;

namespace {
struct FillColors { QColor top, aboveLevel, atLevel, bottom; };

// Keep every stop dark enough for white text, including the lighter CV palette.
const FillColors *fillColors(BtsTile state) {
    static const FillColors charge{QColor("#405a7b"), QColor("#527092"), QColor("#1e56aa"), QColor("#153568")};
    static const FillColors discharge{QColor("#67454e"), QColor("#91616a"), QColor("#a6293c"), QColor("#651e2a")};
    static const FillColors cv{QColor("#506589"), QColor("#5d7396"), QColor("#3d6299"), QColor("#2e4a77")};
    switch (state) {
    case BtsTile::Charge: return &charge;
    case BtsTile::Discharge: return &discharge;
    case BtsTile::Cv: return &cv;
    default: return nullptr;
    }
}

const QColor restColor("#3b4149");
const QColor inactiveColor("#171a20");
const QColor protectionColor("#f2c34b");
const QColor staleTextColor("#bec7d4");

QColor dimmed(QColor color) {
    const QColor base("#101318");
    const auto mix = [](int channel, int dark) { return (channel * 2 + dark * 3) / 5; };
    return QColor(mix(color.red(), base.red()), mix(color.green(), base.green()), mix(color.blue(), base.blue()));
}

QBrush tileBackground(BtsTile tile, std::optional<double> level, bool stale, const QRectF &rect) {
    const auto shade = [stale](QColor color) { return stale ? dimmed(color) : color; };
    const auto *colors = fillColors(tile);
    if (!colors) return shade(tile == BtsTile::Rest ? restColor : inactiveColor);

    QLinearGradient fill(rect.topLeft(), rect.bottomLeft());
    const double edge = level ? 1 - *level : 1;
    if (edge > 0) {
        fill.setColorAt(0, shade(colors->top));
        fill.setColorAt(edge == 1 ? 1 : std::max(0.0, edge - 1.0 / rect.height()), shade(colors->aboveLevel));
    }
    if (edge < 1) {
        fill.setColorAt(edge, shade(colors->atLevel));
        fill.setColorAt(1, shade(colors->bottom));
    }
    return QBrush(fill);
}

QString reading(double x, int digits, const QString &unit) {
    return std::isfinite(x) ? QStringLiteral("%1 %2").arg(x, 0, 'f', digits).arg(unit) : QStringLiteral("—");
}

QString duration(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) return QStringLiteral("—");
    const auto s = qint64(seconds);
    return QStringLiteral("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QLatin1Char('0')).arg(s % 60, 2, 10, QLatin1Char('0'));
}

struct ChannelText {
    QString name, test, state, cycleStep, type, voltage, current, capacity, energy, time, last, stale;
    BtsTile tile;
    std::optional<double> level;

    ChannelText(const BtsChannelInfo &c, double now)
        : name(btsChannelName(c.key)), test(c.testId ? QString::number(c.testId) : QStringLiteral("—")),
          tile(btsTile(c)), level(fillColors(tile) ? btsVoltageLevel(c) : std::nullopt) {
        const QString dash = QStringLiteral("—");
        const auto *s = btsReading(c);
        state = btsTileName(tile);
        if (tile == BtsTile::Protected) state.prepend(QStringLiteral("⚠ "));
        if (btsStale(c, now)) stale = QStringLiteral("no data for %1 min").arg(qint64((now - btsLastHeard(c)) / 60));
        const bool readings = s && tile != BtsTile::NoData && tile != BtsTile::Idle;
        const bool hasStep = readings && s->step > 0;
        const auto kind = s ? newareStep(s->stepCode) : CycStep::Other;
        if (hasStep) {
            cycleStep = QStringLiteral("%1·%2").arg(s->cycle).arg(s->step);
            type = s->stepCode == kNewareEndStep ? QStringLiteral("End") : stepName(kind);
        } else {
            cycleStep = dash;
        }
        voltage = readings ? reading(s->v, 3, QStringLiteral("V")) : dash;
        current = readings ? reading(s->i * 1e3, 3, QStringLiteral("mA")) : dash;
        const auto registerValue = [&](double charge, double discharge) {
            if (isCharge(kind) || tile == BtsTile::Charge) return std::abs(charge);
            if (isDischarge(kind) || tile == BtsTile::Discharge) return std::abs(discharge);
            return std::max(std::abs(charge), std::abs(discharge));
        };
        const bool accumulated = readings && tile != BtsTile::Rest &&
                                 kind != CycStep::Rest && kind != CycStep::Ocv && kind != CycStep::Pause;
        capacity = accumulated ? reading(registerValue(s->qCharge, s->qDischarge) * 1e3, 3, QStringLiteral("mAh")) : dash;
        energy = accumulated ? reading(registerValue(s->eCharge, s->eDischarge) * 1e3, 3, QStringLiteral("mWh")) : dash;
        time = hasStep ? duration(s->stepTime) : dash;
        last = c.lastRecord.isValid() ? c.lastRecord.toString(QStringLiteral("MM-dd HH:mm:ss")) : dash;
    }
};

void setLabel(QLabel *label, const QString &text) {
    if (text != label->text()) label->setText(text);
}
} // namespace

class ChannelTile : public QAbstractButton {
public:
    explicit ChannelTile(bool compact, QWidget *parent) : QAbstractButton(parent), fontSize_(compact ? 12 : 14) {
        setObjectName(QStringLiteral("channelTile"));
        setCheckable(true);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto *layout = new QGridLayout(this);
        const int padding = compact ? 2 : 10;
        layout->setContentsMargins(15, padding, 11, padding);
        layout->setHorizontalSpacing(5);
        layout->setVerticalSpacing(compact ? 0 : 3);
        layout->setColumnStretch(0, 1);
        name_ = label(layout, 0, 0, true);
        state_ = label(layout, 0, 1, true);
        step_ = label(layout, 1, 0, false);
        time_ = label(layout, 1, 1, false);
        voltage_ = label(layout, 2, 0, true);
        current_ = label(layout, 2, 1, true);
        capacity_ = label(layout, 3, 0, false);
        energy_ = label(layout, 3, 1, false);
        staleLabel_ = label(layout, 4, 0, true, 2);
        staleLabel_->hide();
    }

    void updateText(const ChannelText &c) {
        const bool stale = !c.stale.isEmpty();
        if (tile_ != c.tile || stale_ != stale || level_ != c.level) {
            tile_ = c.tile;
            stale_ = stale;
            level_ = c.level;
            update();
        }
        const QString textStyle = stale ? QStringLiteral("color: %1").arg(staleTextColor.name())
                                        : QStringLiteral("color: white");
        if (name_->styleSheet() != textStyle) {
            for (auto *l : {name_, step_, time_, voltage_, current_, capacity_, energy_, staleLabel_})
                l->setStyleSheet(textStyle);
        }
        const QString stateStyle = c.tile == BtsTile::Protected ? QStringLiteral("color: %1").arg(protectionColor.name())
                                                               : textStyle;
        if (state_->styleSheet() != stateStyle) state_->setStyleSheet(stateStyle);
        setLabel(name_, QStringLiteral("%1 · Test %2").arg(c.name, c.test));
        setLabel(state_, c.state);
        setLabel(step_, c.type.isEmpty() ? c.cycleStep : QStringLiteral("%1  %2").arg(c.cycleStep, c.type));
        setLabel(time_, c.time);
        setLabel(voltage_, c.voltage);
        setLabel(current_, c.current);
        setLabel(capacity_, c.capacity);
        setLabel(energy_, c.energy);
        setLabel(staleLabel_, c.stale);
        staleLabel_->setVisible(stale);
        const QString state = stale ? QStringLiteral("%1 · %2").arg(c.state, c.stale) : c.state;
        setAccessibleName(QStringLiteral("%1 · Test %2 · %3").arg(c.name, c.test, state));
        setToolTip(QStringLiteral("Channel %1 · Test %2\n%3 · %4\n%5 · %6\nCapacity %7 · Energy %8\nStep time %9")
                       .arg(c.name, c.test, state, step_->text(), c.voltage, c.current, c.capacity, c.energy, c.time));
    }

    std::function<void()> activated;

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool protectedTile = tile_ == BtsTile::Protected;
        const bool selected = isChecked() || hasFocus();
        const qreal inset = protectedTile ? 2 : 1;
        const QRectF box = QRectF(rect()).adjusted(inset, inset, -inset, -inset);
        p.setBrush(tileBackground(tile_, level_, stale_, box));
        const QColor outline = selected ? QColor("#d8e6ff") : underMouse() ? QColor("#8595a9") : QColor("#404854");
        p.setPen(QPen(protectedTile ? protectionColor : outline, protectedTile ? 4 : selected ? 2 : 1));
        p.drawRoundedRect(box, 8, 8);
        if (protectedTile && selected) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(outline, 1, Qt::DashLine));
            p.drawRoundedRect(box.adjusted(4, 4, -4, -4), 5, 5);
        }
    }

    void mouseDoubleClickEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && activated) activated();
    }

private:
    QLabel *label(QGridLayout *layout, int row, int column, bool strong, int span = 1) {
        auto *l = new QLabel(this);
        l->setFont(Theme::ui(fontSize_, strong ? QFont::DemiBold : QFont::Normal));
        l->setAttribute(Qt::WA_TransparentForMouseEvents);
        l->setTextFormat(Qt::PlainText);
        if (column == 1) l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        layout->addWidget(l, row, column, 1, span);
        return l;
    }

    int fontSize_;
    BtsTile tile_ = BtsTile::NoData;
    std::optional<double> level_;
    bool stale_ = false;
    QLabel *name_, *state_, *step_, *time_, *voltage_, *current_, *capacity_, *energy_, *staleLabel_;
};

ChannelOverview::ChannelOverview(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 8, 12, 8);
    auto *bar = new QHBoxLayout;
    auto *title = new QLabel(QStringLiteral("Channels"), this);
    title->setProperty("role", "title");
    bar->addWidget(title);
    bar->addStretch();
    listToggle_ = new QPushButton(QStringLiteral("List"), this);
    listToggle_->setProperty("chip", true);
    listToggle_->setProperty("small", true);
    listToggle_->setCheckable(true);
    listToggle_->setEnabled(false);
    bar->addWidget(listToggle_);
    open_ = new QPushButton(QStringLiteral("Open run"), this);
    open_->setProperty("chip", true);
    open_->setProperty("small", true);
    open_->setEnabled(false);
    bar->addWidget(open_);
    layout->addLayout(bar);

    legend_ = new QLabel(this);
    QStringList entries;
    const auto entry = [&](const QColor &color, const QString &symbol, const QString &name) {
        entries << QStringLiteral("<span style='color:%1'>%2</span> %3").arg(color.name(), symbol, name);
    };
    for (auto state : {BtsTile::Charge, BtsTile::Discharge, BtsTile::Cv})
        entry(fillColors(state)->atLevel.lighter(145), QStringLiteral("■"), btsTileName(state));
    entry(restColor.lighter(180), QStringLiteral("■"), QStringLiteral("Rest"));
    entry(QColor("#737d8c"), QStringLiteral("□"), QStringLiteral("Finished / stopped / idle / no data"));
    entry(protectionColor, QStringLiteral("⚠"), QStringLiteral("Protection"));
    entry(staleTextColor, QStringLiteral("◩"), QStringLiteral("Stale (>3 min)"));
    entries << QStringLiteral("Fill height = voltage within range");
    legend_->setText(entries.join(QStringLiteral("&nbsp;&nbsp;&nbsp; ")));
    legend_->setWordWrap(true);
    legend_->hide();
    layout->addWidget(legend_);

    pages_ = new QStackedWidget(this);
    empty_ = new QLabel(QStringLiteral("Open cycling data, or choose the cycler or the simulator at the top left."), pages_);
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setProperty("role", "muted");
    pages_->addWidget(empty_);

    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    tiles_ = new QWidget(scroll);
    groups_ = new QVBoxLayout(tiles_);
    groups_->setContentsMargins(0, 3, 0, 0);
    groups_->setSpacing(6);
    scroll->setWidget(tiles_);
    pages_->addWidget(scroll);

    const QStringList headers{QStringLiteral("Channel"), QStringLiteral("Test"), QStringLiteral("State"), QStringLiteral("Cycle·step"),
                              QStringLiteral("Step type"), QStringLiteral("Voltage"), QStringLiteral("Current"),
                              QStringLiteral("Capacity"), QStringLiteral("Energy"), QStringLiteral("Step time"), QStringLiteral("Last record")};
    list_ = new QTableWidget(0, headers.size(), pages_);
    list_->setHorizontalHeaderLabels(headers);
    list_->verticalHeader()->hide();
    list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list_->setSelectionBehavior(QAbstractItemView::SelectRows);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    list_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    list_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    list_->horizontalHeader()->setSectionResizeMode(10, QHeaderView::ResizeToContents);
    pages_->addWidget(list_);
    layout->addWidget(pages_, 1);

    connect(listToggle_, &QPushButton::toggled, this, [this](bool on) { pages_->setCurrentIndex(channels_.isEmpty() ? 0 : on ? 2 : 1); });
    connect(open_, &QPushButton::clicked, this, &ChannelOverview::openSelected);
    connect(list_, &QTableWidget::currentCellChanged, this, [this](int row) { select(row); });
    connect(list_, &QTableWidget::cellDoubleClicked, this, [this](int row) { select(row); openSelected(); });
}

void ChannelOverview::rebuildTiles() {
    cards_.clear();
    while (auto *item = groups_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    std::pair<quint32, int> group{0, -1};
    QGridLayout *grid = nullptr;
    int index = 0;
    for (int row = 0; row < channels_.size(); ++row) {
        const BtsChannelKey &key = channels_[row].key;
        const std::pair<quint32, int> next{key.ip, key.unit};
        if (group != next) {
            group = next;
            auto *box = new QWidget(tiles_);
            auto *layout = new QVBoxLayout(box);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(4);
            auto *heading = new QLabel(QStringLiteral("Unit %1  /  Sub-unit %2").arg(key.ip & 0xff).arg(key.unit), box);
            heading->setProperty("role", "section");
            layout->addWidget(heading);
            grid = new QGridLayout;
            grid->setSpacing(5);
            for (int col = 0; col < columns_; ++col) grid->setColumnStretch(col, 1);
            layout->addLayout(grid);
            groups_->addWidget(box);
            index = 0;
        }
        auto *tile = new ChannelTile(channels_.size() > 16, tiles_);
        grid->addWidget(tile, index / columns_, index % columns_, Qt::AlignTop);
        ++index;
        connect(tile, &QAbstractButton::clicked, this, [this, row] { select(row); });
        tile->activated = [this, row] { select(row); openSelected(); };
        cards_.emplace(key, tile);
    }
    groups_->addStretch();
}

void ChannelOverview::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    const int fit = (event->size().width() - 40) / 215;
    const int columns = fit >= 8 ? 8 : std::clamp(fit, 1, 4);
    if (columns == columns_) return;
    columns_ = columns;
    rebuildTiles();
    setChannels(channels_, captureTime_, empty_->text());
}

void ChannelOverview::setChannels(const QVector<BtsChannelInfo> &channels, double now, const QString &empty) {
    const QSignalBlocker blocker(list_);
    const bool same = std::equal(channels.begin(), channels.end(), channels_.begin(), channels_.end(),
                                 [](const auto &a, const auto &b) { return a.key == b.key; });
    const bool hadSelection = selected_ >= 0 && selected_ < channels_.size();
    const auto old = hadSelection ? channels_[selected_].key : BtsChannelKey{};
    channels_ = channels;
    captureTime_ = now;
    if (!same) {
        rebuildTiles();
        list_->clearContents();
        list_->setRowCount(channels_.size());
        selected_ = -1;
    }
    int selected = -1;
    for (int r = 0; r < channels_.size(); ++r) {
        const auto &info = channels_[r];
        if (hadSelection && info.key == old) selected = r;
        const ChannelText c(info, now);
        cards_.at(info.key)->updateText(c);
        const QString state = c.stale.isEmpty() ? c.state : QStringLiteral("%1 · %2").arg(c.state, c.stale);
        const QStringList vals{c.name, c.test, state, c.cycleStep, c.type, c.voltage, c.current, c.capacity, c.energy, c.time, c.last};
        for (int col = 0; col < vals.size(); ++col) {
            auto *item = list_->item(r, col);
            if (!item) {
                item = new QTableWidgetItem;
                list_->setItem(r, col, item);
            }
            if (item->text() != vals[col]) item->setText(vals[col]);
        }
    }
    select(selected);
    legend_->setVisible(!channels_.isEmpty());
    listToggle_->setEnabled(!channels_.isEmpty());
    empty_->setText(empty);
    pages_->setCurrentIndex(channels_.isEmpty() ? 0 : listToggle_->isChecked() ? 2 : 1);
}

void ChannelOverview::select(int row) {
    if (row < 0 || row >= channels_.size()) row = -1;
    if (selected_ >= 0 && selected_ != row) cards_.at(channels_[selected_].key)->setChecked(false);
    selected_ = row;
    const QSignalBlocker blocker(list_);
    if (row >= 0) {
        cards_.at(channels_[row].key)->setChecked(true);
        if (list_->currentRow() != row || !list_->item(row, 0)->isSelected())
            list_->setCurrentCell(row, 0, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    } else {
        list_->setCurrentCell(-1, -1, QItemSelectionModel::Clear);
    }
    open_->setEnabled(row >= 0 && channels_[row].testId != 0);
}

void ChannelOverview::openSelected() {
    if (selected_ >= 0 && channels_[selected_].testId)
        emit runRequested({channels_[selected_].key, channels_[selected_].testId});
}

bool ChannelOverview::openChannel(const QString &name) {
    for (int row = 0; row < channels_.size(); ++row)
        if (btsChannelName(channels_[row].key) == name && channels_[row].testId) {
            select(row);
            openSelected();
            return true;
        }
    return false;
}
