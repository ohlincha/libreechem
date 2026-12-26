#include "calibrationdialog.h"
#include "app/sispinbox.h"

#include "core/g1010dev.h"
#include "core/g1010enc.h"

#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

namespace {
QString si(double v, const QString &unit) {
    static const char *pre[] = {"n", "µ", "m", "", "k", "M", "G"};
    int k = 3;
    while (k > 0 && std::abs(v) < 1) v *= 1000, --k;
    while (k < 6 && std::abs(v) >= 999.5) v /= 1000, ++k;
    const QString n = std::abs(v) >= 99.5 ? QString::number(std::lround(v)) : QString::number(v, 'g', 2);
    return QStringLiteral("%1 %2%3").arg(n, QString::fromUtf8(pre[k]), unit);
}

echem::G1010Instrument *device(const std::shared_ptr<echem::Instrument> &i) {
    return dynamic_cast<echem::G1010Instrument *>(i.get());
}

// the frequencies calibrating range r takes (as G1010Instrument::calibrateCurrentRanges runs them)
QVector<double> frequencies(int r) {
    const double hi = std::min(echem::g1010::defaultEisRangeLimits().fmax[r], echem::g1010::kEisMaxFrequency), lo = std::max(hi / 1000, 1.0);
    const int n = int(std::lround(std::log10(hi / lo) * 5)) + 1;
    QVector<double> f;
    for (int k = 0; k < n; ++k) f << std::pow(10.0, std::log10(hi) - k / 5.0);
    return f;
}
}   // namespace

CalibrationDialog::CalibrationDialog(std::shared_ptr<echem::Instrument> inst, QWidget *parent)
    : QDialog(parent), inst_(std::move(inst)) {
    setWindowTitle(QStringLiteral("Calibrate current ranges"));
    auto *root = new QVBoxLayout(this);

    auto *cell = new QGroupBox(QStringLiteral("1  Cell"), this);
    auto *cellL = new QHBoxLayout(cell);
    auto *leads = new QTableWidget(5, 2, cell);
    leads->setHorizontalHeaderLabels({QStringLiteral("Lead"), QStringLiteral("Socket")});
    const char *rows[5][2] = {{"Green", "Work"}, {"Blue", "Work Sense"}, {"White", "Reference"},
                              {"Orange", "Counter Sense"}, {"Red", "Counter"}};
    for (int r = 0; r < 5; ++r)
        for (int c = 0; c < 2; ++c) leads->setItem(r, c, new QTableWidgetItem(QString::fromLatin1(rows[r][c])));
    leads->verticalHeader()->hide();
    leads->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);   // headers over their cells (12-20)
    leads->setEditTriggers(QAbstractItemView::NoEditTriggers);
    leads->setSelectionMode(QAbstractItemView::NoSelection);
    leads->setFocusPolicy(Qt::NoFocus);
    leads->resizeColumnsToContents();
    leads->horizontalHeader()->setStretchLastSection(true);
    leads->setFixedHeight(leads->horizontalHeader()->height() + 5 * leads->rowHeight(0) + 4);
    cellL->addWidget(leads, 1);
    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setRowWrapPolicy(QFormLayout::DontWrapRows);
    ohms_ = new SiSpinBox(cell);
    ohms_->setRange(1, 1e7);
    ohms_->setDecimals(1);
    ohms_->setSuffix(QStringLiteral(" Ω"));
    ohms_->setValue(2000);
    {   // the label centred on its field
        auto *l = new QLabel(QStringLiteral("Resistor"), cell);
        l->setMinimumHeight(ohms_->sizeHint().height());
        l->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->addRow(l, ohms_);
    }
    farads_ = new SiSpinBox(cell);
    farads_->setRange(0, 1000);
    farads_->setDecimals(1);
    farads_->setSuffix(QStringLiteral(" pF"));
    farads_->setValue(2.5);   // the 2 kOhm calibration cell's capacitor, from its EIS
    {   // the label centred on its field
        auto *l = new QLabel(QStringLiteral("In parallel"), cell);
        l->setMinimumHeight(farads_->sizeHint().height());
        l->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->addRow(l, farads_);
    }
    form->addRow(QString(), new QLabel(QStringLiteral("Calibration cell in the shielded box, lid closed."), cell));
    cellL->addLayout(form, 1);
    root->addWidget(cell);

    auto *rangesBox = new QGroupBox(QStringLiteral("2  Current ranges"), this);
    auto *rangesL = new QVBoxLayout(rangesBox);
    ranges_ = new QTableWidget(9, 4, rangesBox);
    ranges_->setHorizontalHeaderLabels({QStringLiteral("Full scale"), QStringLiteral("Suitable resistor"), QStringLiteral("With this cell"),
                                        QStringLiteral("Status")});
    ranges_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    ranges_->verticalHeader()->hide();
    ranges_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ranges_->setSelectionMode(QAbstractItemView::NoSelection);
    ranges_->setFocusPolicy(Qt::NoFocus);
    ranges_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    ranges_->horizontalHeader()->setStretchLastSection(true);
    rangesL->addWidget(ranges_);
    root->addWidget(rangesBox);

    auto *runBox = new QGroupBox(QStringLiteral("3  Run"), this);
    auto *runL = new QVBoxLayout(runBox);
    auto *buttons = new QHBoxLayout;
    calibrate_ = new QPushButton(QStringLiteral("Calibrate"), runBox);
    calibrate_->setDefault(true);
    stop_ = new QPushButton(QStringLiteral("Stop"), runBox);
    stop_->setObjectName(QStringLiteral("calibrationStop"));
    stop_->setEnabled(false);
    buttons->addWidget(calibrate_);
    buttons->addWidget(stop_);
    buttons->addStretch(1);
    runL->addLayout(buttons);
    bar_ = new QProgressBar(runBox);
    bar_->setTextVisible(false);
    runL->addWidget(bar_);
    status_ = new QLabel(runBox);
    runL->addWidget(status_);
    root->addWidget(runBox);

    auto *box = new QDialogButtonBox(QDialogButtonBox::Close, this);
    close_ = box->button(QDialogButtonBox::Close);
    root->addWidget(box);

    connect(box, &QDialogButtonBox::rejected, this, &CalibrationDialog::reject);
    connect(ohms_, &QDoubleSpinBox::valueChanged, this, &CalibrationDialog::refresh);
    connect(calibrate_, &QPushButton::clicked, this, &CalibrationDialog::start);
    connect(stop_, &QPushButton::clicked, this, [this] {
        stopFlag_ = true;
        stop_->setEnabled(false);
        status_->setText(QStringLiteral("Stopping…"));
    });
    resize(720, sizeHint().height());
    refresh();
}

CalibrationDialog::~CalibrationDialog() { stopAndWait(); }

void CalibrationDialog::stopAndWait() {
    stopFlag_ = true;
    if (worker_.joinable()) worker_.join();
}

void CalibrationDialog::reject() {
    if (!running_) QDialog::reject();
}

int CalibrationDialog::pointsFor(double ohms) const {
    int n = 0;
    for (int r = 4; r <= 12; ++r)
        if (echem::g1010::ieCalibrationAmplitude(ohms, r) > 0) n += frequencies(r).size();
    return n;
}

void CalibrationDialog::refresh() {
    const double ohms = ohms_->value();
    QVector<int> calibrated = simulated_;
    if (auto *d = device(inst_)) calibrated = d->calibratedRanges();
    bool any = false;
    for (int r = 4; r <= 12; ++r) {
        const int row = r - 4;
        const double fs = echem::g1010::ieFullScale(r);
        const bool suits = echem::g1010::ieCalibrationAmplitude(ohms, r) > 0;
        any = any || suits;
        const QString cells[4] = {si(fs, QStringLiteral("A")),
                                  si(0.01414 / fs, QStringLiteral("Ω")) + QStringLiteral(" – ") + si(1.414 * double(echem::g1010::kEisMaxAmplitude) / (0.05 * fs), QStringLiteral("Ω")),
                                  suits ? QStringLiteral("✓") : QStringLiteral("—"),
                                  calibrated.contains(r) ? (inst_ && inst_->simulated() ? QStringLiteral("Calibrated (simulated)")
                                                                                        : QStringLiteral("Calibrated"))
                                                         : QStringLiteral("Not calibrated")};
        for (int c = 0; c < 4; ++c) {
            auto *it = ranges_->item(row, c);
            if (!it) ranges_->setItem(row, c, it = new QTableWidgetItem);
            it->setText(cells[c]);
        }
    }
    ranges_->setFixedHeight(ranges_->horizontalHeader()->height() + 9 * ranges_->rowHeight(0) + 4);
    QString why;
    if (!inst_) why = QStringLiteral("Not connected. Close this dialog and press Connect.");
    else if (!inst_->simulated() && !device(inst_)) why = QStringLiteral("This instrument has no current-range calibration.");
    else if (!inst_->simulated() && !echem::G1010Instrument::experimentsEnabled())
        why = QStringLiteral("Measurements on the Interface 1010E are not available in this version.");
    else if (!any) why = QStringLiteral("This resistor suits no current range.");
    calibrate_->setEnabled(!running_ && why.isEmpty());
    ohms_->setEnabled(!running_);
    farads_->setEnabled(!running_);
    close_->setEnabled(!running_);
    if (!running_) status_->setText(why);
}

void CalibrationDialog::start() {
    if (running_ || !inst_) return;
    running_ = true;
    stopFlag_ = false;
    total_ = pointsFor(ohms_->value());
    count_ = 0;
    bar_->setRange(0, std::max(1, total_));
    bar_->setValue(0);
    stop_->setEnabled(true);
    refresh();
    const double ohms = ohms_->value();
    if (inst_->simulated()) {   // the same ranges and frequencies, no instrument and nothing kept
        auto plan = std::make_shared<QVector<std::pair<int, double>>>();
        for (int r = 4; r <= 12; ++r)
            if (echem::g1010::ieCalibrationAmplitude(ohms, r) > 0)
                for (double f : frequencies(r)) *plan << std::make_pair(r, f);
        auto done = std::make_shared<QVector<int>>();
        simTimer_ = new QTimer(this);
        connect(simTimer_, &QTimer::timeout, this, [this, plan, done] {
            if (stopFlag_ || plan->isEmpty()) {
                simTimer_->deleteLater();
                simTimer_ = nullptr;
                if (!stopFlag_)
                    for (int r : *done)
                        if (!simulated_.contains(r)) simulated_ << r;
                finished(true, QString(), *done);
                return;
            }
            const auto [r, f] = plan->takeFirst();
            if (!done->contains(r)) *done << r;
            progress(r, f);
        });
        simTimer_->start(60);
        return;
    }
    auto inst = inst_;
    const double farads = farads_->value() * 1e-12;
    worker_ = std::thread([this, inst, ohms, farads] {
        QString error;
        QVector<int> done;
        auto *d = device(inst);
        bool ok = false;
        try {   // nothing may escape the thread (that would end the program); the run itself switched the cell off
            ok = d && d->calibrateCurrentRanges(ohms, farads, [this](int r, double f) {
                QMetaObject::invokeMethod(this, [this, r, f] { progress(r, f); }, Qt::QueuedConnection);
            }, stopFlag_, &done, &error);
        } catch (...) {
            ok = false;
            error = QStringLiteral("The calibration failed.");
        }
        QMetaObject::invokeMethod(this, [this, ok, error, done] { finished(ok, error, done); }, Qt::QueuedConnection);
    });
}

void CalibrationDialog::progress(int range, double f) {
    bar_->setValue(++count_);
    status_->setText(QStringLiteral("%1 range · %2").arg(si(echem::g1010::ieFullScale(range), QStringLiteral("A")),
                                                        si(f, QStringLiteral("Hz"))));
}

void CalibrationDialog::finished(bool ok, const QString &error, const QVector<int> &done) {
    if (worker_.joinable()) worker_.join();
    running_ = false;
    stop_->setEnabled(false);
    const bool stopped = stopFlag_;
    refresh();
    if (!ok) status_->setText(error.isEmpty() ? QStringLiteral("Stopped.") : error);
    else if (stopped) status_->setText(QStringLiteral("Stopped. Ranges finished before the stop are kept."));
    else {
        bar_->setValue(bar_->maximum());
        status_->setText(QStringLiteral("%1 range(s) calibrated.").arg(done.size()));
    }
}
