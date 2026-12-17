#include "cycler/livedialog.h"

#include "core/btsfiles.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QVBoxLayout>

using namespace echem;

namespace {
QString defaultDir() {
    // Documents as before, unless it is on the network (redirected): then the program's local data folder
    for (const QString &base : {QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
                                QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation),
                                QDir::tempPath()}) {
        if (base.isEmpty()) continue;
        const QString path = QDir(base).filePath(QStringLiteral("LibreCycler/capture"));
        if (localBtsPath(path)) return path;
    }
    return {};
}
constexpr int kSim = -8;   // the source entry of the simulated cycler
}  // namespace

LiveDialog::LiveDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("Live session"));
    auto *l = new QVBoxLayout(this);
    l->setSpacing(8);

    auto *modeLabel = new QLabel(QStringLiteral("MODE"), this);
    modeLabel->setProperty("role", "section");
    l->addWidget(modeLabel);
    listen_ = new QRadioButton(QStringLiteral("Listen: the cycler and BTS keep running the tests; nothing is sent"), this);
    listen_->setChecked(true);
    drive_ = new QRadioButton(QStringLiteral("Drive: LibreCycler controls the cycler"), this);
    drive_->setEnabled(false);
    auto *driveWhy = new QLabel(QStringLiteral("Control of the cycler is not available in this version."), this);
    driveWhy->setProperty("role", "muted");
    driveWhy->setContentsMargins(24, 0, 0, 0);
    l->addWidget(listen_);
    l->addWidget(drive_);
    l->addWidget(driveWhy);
    l->addSpacing(6);

    auto *whereLabel = new QLabel(QStringLiteral("LISTEN ON"), this);
    whereLabel->setProperty("role", "section");
    l->addWidget(whereLabel);
    auto *f = new QFormLayout;
    source_ = new QComboBox(this);
    source_->setMinimumWidth(420);
    QString why;
    if (LiveCapture::available(&why)) {
        ifs_ = LiveCapture::interfaces(&why);
        for (int k = 0; k < ifs_.size(); ++k) source_->addItem(ifs_[k].label, k);
    }
    source_->addItem(QStringLiteral("Simulated cycler · 8 channels"), kSim);
    source_->addItem(QStringLiteral("Simulated cycler · 24 channels"), -24);
    found_ = new QLabel(this);
    found_->setProperty("role", "muted");
    found_->setWordWrap(true);
    if (ifs_.isEmpty()) found_->setText(why.isEmpty() ? QStringLiteral("No network interface to listen on: see Help ▸ Listening to the cycler.") : why);
    port_ = new QSpinBox(this);
    port_->setRange(1, 65535);
    port_->setValue(QSettings().value(QStringLiteral("live/port"), 8001).toInt());
    port_->setToolTip(QStringLiteral("The TCP port of the cycler's connection to BTS (8001)"));
    dir_ = new QLineEdit(savedCaptureDir(), this);
    dir_->setToolTip(QStringLiteral("Everything heard is kept here (pcapng, 100 MB per file, the last 50 files)"));
    browse_ = new QPushButton(QStringLiteral("Change…"), this);
    auto *dirRow = new QHBoxLayout;
    dirRow->addWidget(dir_, 1);
    dirRow->addWidget(browse_);
    // BTS's own files fill in each test's history from before listening began
    bts_ = new QLineEdit(QSettings().value(QStringLiteral("live/btsDir")).toString(), this);
    bts_->setToolTip(QStringLiteral("BTS's folder on this PC (BTSServer80); its files fill in each test's history. "
                                    "Empty: found automatically."));
    btsBrowse_ = new QPushButton(QStringLiteral("Change…"), this);
    auto *btsRow = new QHBoxLayout;
    btsRow->addWidget(bts_, 1);
    btsRow->addWidget(btsBrowse_);
    btsNote_ = new QLabel(this);
    btsNote_->setProperty("role", "muted");
    btsNote_->setWordWrap(true);
    {
        QString how;
        const QString autoDir = locateBtsFolder(&how);
        bts_->setPlaceholderText(autoDir.isEmpty() ? QStringLiteral("not found") : QDir::toNativeSeparators(autoDir));
        btsNote_->setText(autoDir.isEmpty() ? QStringLiteral("BTS's files not found on this PC: the history before "
                                                             "listening comes only from files you open.")
                                            : how.startsWith(QLatin1String("found")) ? QStringLiteral("Found automatically.")
                                                                                     : how);
    }
    speed_ = new QComboBox(this);
    for (const auto &[name, v] : {std::pair{"× 60", 60.0}, {"× 600", 600.0}, {"× 3600", 3600.0}, {"As fast as possible", 0.0}})
        speed_->addItem(QString::fromUtf8(name), v);
    speed_->setCurrentIndex(1);
    f->addRow(QStringLiteral("Source"), source_);
    f->addRow(QString(), found_);
    f->addRow(QStringLiteral("Port"), port_);
    f->addRow(QStringLiteral("Recording folder"), dirRow);
    f->addRow(QStringLiteral("BTS folder"), btsRow);
    f->addRow(QString(), btsNote_);
    f->addRow(QStringLiteral("Speed"), speed_);
    dirLabel_ = qobject_cast<QLabel *>(f->labelForField(dirRow));
    speedLabel_ = qobject_cast<QLabel *>(f->labelForField(speed_));
    btsLabel_ = qobject_cast<QLabel *>(f->labelForField(btsRow));
    l->addLayout(f);

    auto *bb = new QDialogButtonBox(this);
    start_ = bb->addButton(QStringLiteral("Start listening"), QDialogButtonBox::AcceptRole);
    bb->addButton(QDialogButtonBox::Cancel);
    l->addSpacing(6);
    l->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, [this] {
        if ((!simulated() && !localBtsPath(recordDir())) ||
            (!bts_->text().trimmed().isEmpty() && !localBtsPath(bts_->text().trimmed()))) {
            btsNote_->setText(QStringLiteral("Choose local folders."));
            return;
        }
        QSettings().setValue(QStringLiteral("live/port"), port_->value());
        QSettings().setValue(QStringLiteral("live/recordDir"), dir_->text().trimmed());
        QSettings().setValue(QStringLiteral("live/btsDir"), bts_->text().trimmed());
        if (!simulated()) QSettings().setValue(QStringLiteral("live/iface"), iface());
        accept();
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(browse_, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("Recording folder"), dir_->text());
        if (!d.isEmpty()) dir_->setText(d);
    });
    connect(btsBrowse_, &QPushButton::clicked, this, [this] {
        const QString candidate = bts_->text().isEmpty() ? bts_->placeholderText() : bts_->text();
        const QString start = QDir::isAbsolutePath(candidate) && localBtsPath(candidate) ? candidate : QString();
        const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("BTS folder"), start);
        if (d.isEmpty()) return;
        const QString root = btsRootOf(d);
        bts_->setText(QDir::toNativeSeparators(root.isEmpty() ? d : root));
        btsNote_->setText(root.isEmpty() ? QStringLiteral("No BTS data folder (NdcFile, Data, TmpFile) there: its own "
                                                          "files are looked at.")
                                         : QStringLiteral("Set by hand."));
    });
    connect(source_, &QComboBox::currentIndexChanged, this, &LiveDialog::sourceChanged);
    connect(source_, &QComboBox::activated, this, [this] { sourceChosen_ = true; });
    connect(port_, &QSpinBox::editingFinished, this, &LiveDialog::probe);

    // the last interface used, else the first with an address; then look for the cycler's traffic
    const QString last = QSettings().value(QStringLiteral("live/iface")).toString();
    for (int k = 0; k < ifs_.size(); ++k)
        if (ifs_[k].name == last) source_->setCurrentIndex(k);
    if (qEnvironmentVariableIsSet("LIBRECYCLER_SIM_SOURCE")) source_->setCurrentIndex(source_->count() - 2);
    sourceChanged();
    if (!simulated()) probe();
}

LiveDialog::~LiveDialog() {
    stopProbe_ = true;
    if (prober_ && prober_->joinable()) prober_->join();
}

void LiveDialog::sourceChanged() {
    const bool sim = simulated();
    port_->setEnabled(!sim);
    dir_->setEnabled(!sim);
    browse_->setEnabled(!sim);
    speed_->setVisible(sim);
    if (speedLabel_) speedLabel_->setVisible(sim);
    for (QWidget *w : {static_cast<QWidget *>(bts_), static_cast<QWidget *>(btsBrowse_), static_cast<QWidget *>(btsNote_),
                       static_cast<QWidget *>(btsLabel_)})
        if (w) w->setVisible(!sim);
    found_->setVisible(!sim && !found_->text().isEmpty());
    adjustSize();
}

void LiveDialog::probe() {
    if (ifs_.isEmpty() || simulated()) return;
    stopProbe_ = true;
    if (prober_ && prober_->joinable()) prober_->join();
    stopProbe_ = false;
    found_->setText(QStringLiteral("Looking for traffic on port %1…").arg(port_->value()));
    found_->setVisible(!simulated());
    QPointer<LiveDialog> self(this);
    const QVector<CaptureInterface> ifs = ifs_;
    const quint16 port = quint16(port_->value());
    const auto generation = ++probeGeneration_;
    prober_ = std::make_unique<std::thread>([self, ifs, port, generation, this] {
        int opened = 0;
        const QString name = LiveCapture::probe(ifs, port, 8000, stopProbe_, &opened);
        if (stopProbe_) return;
        QMetaObject::invokeMethod(
            this,
            [self, name, ifs, port, generation, opened] {
                if (!self || self->probeGeneration_ != generation || self->simulated()) return;
                if (opened == 0) {
                    self->found_->setText(QStringLiteral("No permission to capture: see Help ▸ Listening to the cycler."));
                    self->adjustSize();
                    return;
                }
                if (name.isEmpty()) {
                    self->found_->setText(QStringLiteral("No traffic on port %1 seen within 8 s.").arg(port));
                    self->adjustSize();
                    return;
                }
                for (int k = 0; k < ifs.size(); ++k)
                    if (ifs[k].name == name) {
                        if (!self->sourceChosen_) self->source_->setCurrentIndex(k);
                        self->found_->setText(QStringLiteral("Traffic on port %1 seen on %2.").arg(port).arg(ifs[k].label));
                    }
            },
            Qt::QueuedConnection);
    });
}

bool LiveDialog::simulated() const { return source_->currentData().toInt() < 0; }
QString LiveDialog::iface() const {
    const int k = source_->currentData().toInt();
    return k >= 0 && k < ifs_.size() ? ifs_[k].name : QString();
}
QString LiveDialog::ifaceLabel() const { return source_->currentText(); }
quint16 LiveDialog::port() const { return quint16(port_->value()); }
QString LiveDialog::recordDir() const { return dir_->text().trimmed().isEmpty() ? defaultDir() : dir_->text().trimmed(); }
QString LiveDialog::savedCaptureDir() {
    const QString dir = QSettings().value(QStringLiteral("live/recordDir")).toString().trimmed();
    return localBtsPath(dir) ? dir : defaultDir();
}
QString LiveDialog::btsFolder(QString *how) {
    const QString set = QSettings().value(QStringLiteral("live/btsDir")).toString().trimmed();
    if (!set.isEmpty() && !qEnvironmentVariableIsSet("LIBRECYCLER_BTSDIR")) {
        if (!localBtsPath(set)) return {};
        if (how) *how = QStringLiteral("set by hand");
        const QString root = btsRootOf(set);
        return QDir::fromNativeSeparators(root.isEmpty() ? set : root);
    }
    return locateBtsFolder(how);
}

double LiveDialog::simSpeed() const { return speed_->currentData().toDouble(); }

int LiveDialog::simChannels() const { return -source_->currentData().toInt(); }
