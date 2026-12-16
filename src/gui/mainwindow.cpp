#include "gui/mainwindow.h"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QStatusBar>
#include <QThread>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>

using namespace echem;

enum Col { ColFile, ColExperiment, ColDate, ColPoints, ColResult };

MainWindow::MainWindow() {
    setWindowTitle(QStringLiteral("DTA Converter"));
    setAcceptDrops(true);
    QSettings cfg;

    QMenu *file = menuBar()->addMenu(QStringLiteral("&File"));
    addFilesAct_ = file->addAction(QStringLiteral("Add files…"), QKeySequence::Open, this, &MainWindow::addFiles);
    addFolderAct_ = file->addAction(QStringLiteral("Add folder…"), this, &MainWindow::addFolder);
    file->addSeparator();
    file->addAction(QStringLiteral("Quit"), QKeySequence(QStringLiteral("Ctrl+Q")), this, &QWidget::close);
    QMenu *help = menuBar()->addMenu(QStringLiteral("&Help"));
    help->addAction(QStringLiteral("About DTA Converter"), this, &MainWindow::about);

    auto *central = new QWidget;
    auto *outer = new QVBoxLayout(central);

    // files
    auto *top = new QHBoxLayout;
    auto *title = new QLabel(QStringLiteral("Gamry data files (.DTA)"));
    QFont bold = title->font();
    bold.setBold(true);
    title->setFont(bold);
    top->addWidget(title);
    top->addStretch(1);
    addFiles_ = new QPushButton(QStringLiteral("Add files…"));
    addFolder_ = new QPushButton(QStringLiteral("Add folder…"));
    clear_ = new QPushButton(QStringLiteral("Clear list"));
    top->addWidget(addFiles_);
    top->addWidget(addFolder_);
    top->addWidget(clear_);
    outer->addLayout(top);
    connect(addFiles_, &QPushButton::clicked, this, &MainWindow::addFiles);
    connect(addFolder_, &QPushButton::clicked, this, &MainWindow::addFolder);
    connect(clear_, &QPushButton::clicked, this, &MainWindow::clearList);

    tree_ = new QTreeWidget;
    tree_->setHeaderLabels({QStringLiteral("File"), QStringLiteral("Experiment"), QStringLiteral("Date"),
                            QStringLiteral("Points"), QStringLiteral("Result")});
    tree_->setRootIsDecorated(false);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setUniformRowHeights(true);
    tree_->header()->resizeSection(ColFile, 260);
    tree_->header()->resizeSection(ColExperiment, 160);
    tree_->header()->resizeSection(ColDate, 150);
    tree_->header()->resizeSection(ColPoints, 70);
    tree_->headerItem()->setTextAlignment(ColPoints, Qt::AlignRight | Qt::AlignVCenter);
    tree_->installEventFilter(this);
    outer->addWidget(tree_, 1);
    empty_ = new QLabel(QStringLiteral("Add files or a folder, or drop them here."), tree_->viewport());
    empty_->setStyleSheet(QStringLiteral("color: #666"));
    empty_->setAlignment(Qt::AlignCenter);
    tree_->viewport()->installEventFilter(this);

    // where and what
    auto *opts = new QGridLayout;
    opts->addWidget(new QLabel(QStringLiteral("Save to")), 0, 0);
    beside_ = new QRadioButton(QStringLiteral("the folder of each file"));
    inFolder_ = new QRadioButton(QStringLiteral("this folder:"));
    auto *where = new QButtonGroup(this);
    where->addButton(beside_);
    where->addButton(inFolder_);
    (cfg.value("where").toString() == QLatin1String("folder") ? inFolder_ : beside_)->setChecked(true);
    folder_ = new QLineEdit(cfg.value("folder").toString());
    choose_ = new QPushButton(QStringLiteral("Choose…"));
    opts->addWidget(beside_, 0, 1);
    opts->addWidget(inFolder_, 0, 2);
    opts->addWidget(folder_, 0, 3);
    opts->addWidget(choose_, 0, 4);
    opts->addWidget(new QLabel(QStringLiteral("As")), 1, 0);
    xlsx_ = new QCheckBox(QStringLiteral("Excel (.xlsx)"));
    csv_ = new QCheckBox(QStringLiteral("CSV (one file per table):"));
    xlsx_->setChecked(cfg.value("xlsx", true).toBool());
    csv_->setChecked(cfg.value("csv", false).toBool());
    style_ = new QComboBox;
    style_->addItem(QStringLiteral("comma, decimal point"), int(CsvStyle::Standard));
    style_->addItem(QStringLiteral("semicolon, decimal comma"), int(CsvStyle::ExcelComma));
    style_->setCurrentIndex(cfg.value("csvstyle").toString() == QLatin1String("excel-comma") ? 1 : 0);
    opts->addWidget(xlsx_, 1, 1);
    opts->addWidget(csv_, 1, 2);
    opts->addWidget(style_, 1, 3, Qt::AlignLeft);
    opts->setColumnStretch(3, 1);
    outer->addLayout(opts);
    connect(beside_, &QRadioButton::toggled, this, &MainWindow::updateState);
    connect(folder_, &QLineEdit::textChanged, this, &MainWindow::updateState);
    connect(choose_, &QPushButton::clicked, this, &MainWindow::chooseFolder);
    connect(xlsx_, &QCheckBox::toggled, this, &MainWindow::updateState);
    connect(csv_, &QCheckBox::toggled, this, &MainWindow::updateState);

    auto *bottom = new QHBoxLayout;
    progress_ = new QProgressBar;
    progress_->setTextVisible(false);
    convert_ = new QPushButton(QStringLiteral("Convert"));
    convert_->setDefault(true);
    open_ = new QPushButton(QStringLiteral("Open folder"));
    bottom->addWidget(progress_, 1);
    bottom->addWidget(convert_);
    bottom->addWidget(open_);
    outer->addLayout(bottom);
    connect(convert_, &QPushButton::clicked, this, &MainWindow::start);
    connect(open_, &QPushButton::clicked, this, [this] {
        if (!lastOut_.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(lastOut_));
    });

    setCentralWidget(central);
    status_ = new QLabel(QStringLiteral("Add Gamry data files to convert them."));
    statusBar()->addWidget(status_, 1);
    setMinimumSize(760, 420);
    if (!restoreGeometry(cfg.value("geometry").toByteArray())) resize(900, 540);
    updateState();
}

MainWindow::~MainWindow() {
    if (worker_) {   // (quit by the system while converting: the current file is finished first)
        stop_ = true;
        worker_->wait();
        delete worker_;
    }
}

QString MainWindow::lastDir() const {
    const QString d = QSettings().value("lastdir").toString();
    return d.isEmpty() ? QDir::homePath() : d;
}

// ------------------------------------------------------------------ list

void MainWindow::addPaths(const QStringList &paths) {
    auto key = [](const QString &p) {   // as the system compares names
        const QString a = QFileInfo(p).absoluteFilePath();
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        return a.toLower();
#else
        return a;
#endif
    };
    QSet<QString> known;
    for (const Item &it : items_) known.insert(key(it.path));
    int added = 0;
    for (const QString &p : expand(paths)) {
        if (known.contains(key(p))) continue;
        Item it{p, {}, false};
        QString exp, date, pts, status;
        try {
            const DtaFile d = read(p);
            exp = d.title().isEmpty() ? d.experiment : d.title();
            date = QStringLiteral("%1 %2").arg(d.date(), d.time()).trimmed();
            pts = QString::number(d.points());
            it.convertible = !d.tables.isEmpty();
            if (it.convertible) it.tables = tableFileNames(d);
            else status = QStringLiteral("no data in the file");
        } catch (const DtaError &e) {
            status = e.message();
        }
        auto *row = new QTreeWidgetItem({QFileInfo(p).fileName(), exp, date, pts, status});
        row->setTextAlignment(ColPoints, Qt::AlignRight | Qt::AlignVCenter);
        row->setToolTip(ColFile, QDir::toNativeSeparators(p));
        tree_->addTopLevelItem(row);
        items_.append(it);
        known.insert(key(p));
        ++added;
    }
    relabel();
    if (added) status_->setText(QStringLiteral("%1 file(s) in the list.").arg(items_.size()));
    else if (!paths.isEmpty()) status_->setText(QStringLiteral("No new Gamry data files there."));
    updateState();
}

// The file's name, with its folder when another file in the list has the same name.
void MainWindow::relabel() {
    QHash<QString, int> count;
    for (const Item &it : items_) ++count[QFileInfo(it.path).fileName().toLower()];
    for (int i = 0; i < items_.size(); ++i) {
        const QFileInfo fi(items_[i].path);
        const bool dup = count.value(fi.fileName().toLower()) > 1;
        tree_->topLevelItem(i)->setText(ColFile, dup ? QFileInfo(fi.absolutePath()).fileName() + '/' + fi.fileName()
                                                     : fi.fileName());
    }
}

void MainWindow::addFiles() {
    if (busy_) return;
    const QStringList p = QFileDialog::getOpenFileNames(this, QStringLiteral("Add Gamry data files"), lastDir(),
                                                        QStringLiteral("Gamry data files (*.DTA *.dta);;All files (*)"));
    if (p.isEmpty()) return;
    QSettings().setValue("lastdir", QFileInfo(p.first()).absolutePath());
    addPaths(p);
}

void MainWindow::addFolder() {
    if (busy_) return;
    const QString p = QFileDialog::getExistingDirectory(this, QStringLiteral("Add every Gamry data file in a folder"), lastDir());
    if (p.isEmpty()) return;
    QSettings().setValue("lastdir", p);
    addPaths({p});
}

void MainWindow::chooseFolder() {
    if (busy_) return;
    const QString p = QFileDialog::getExistingDirectory(this, QStringLiteral("Save the converted files in"),
                                                        folder_->text().isEmpty() ? lastDir() : folder_->text());
    if (p.isEmpty()) return;
    folder_->setText(QDir::toNativeSeparators(p));
    inFolder_->setChecked(true);
    updateState();
}

void MainWindow::removeSelected() {
    if (busy_) return;
    QList<int> rows;
    for (QTreeWidgetItem *it : tree_->selectedItems()) rows << tree_->indexOfTopLevelItem(it);
    std::sort(rows.begin(), rows.end(), std::greater<int>());
    for (int r : rows) {
        delete tree_->takeTopLevelItem(r);
        items_.removeAt(r);
    }
    relabel();
    updateState();
}

void MainWindow::clearList() {
    if (busy_) return;
    tree_->clear();
    items_.clear();
    status_->setText(QStringLiteral("Add Gamry data files to convert them."));
    updateState();
}

void MainWindow::updateState() {
    const bool have = !items_.isEmpty();
    empty_->setVisible(!have);
    const bool folderMode = inFolder_->isChecked();
    folder_->setEnabled(folderMode && !busy_);
    for (QWidget *w : std::initializer_list<QWidget *>{choose_, addFiles_, addFolder_, beside_, inFolder_, xlsx_, csv_})
        w->setEnabled(!busy_);
    addFilesAct_->setEnabled(!busy_);
    addFolderAct_->setEnabled(!busy_);
    style_->setEnabled(csv_->isChecked() && !busy_);
    convert_->setEnabled(have && !busy_ && (xlsx_->isChecked() || csv_->isChecked()) &&
                         (!folderMode || !folder_->text().trimmed().isEmpty()));
    clear_->setEnabled(have && !busy_);
    open_->setEnabled(!lastOut_.isEmpty() && !busy_);
}

// ------------------------------------------------------------------ convert

void MainWindow::start() {
    if (busy_ || items_.isEmpty()) return;
    const QString out = inFolder_->isChecked() ? QDir::fromNativeSeparators(folder_->text().trimmed()) : QString();
    if (inFolder_->isChecked() && out.isEmpty()) return;
    Options o;
    o.xlsx = xlsx_->isChecked();
    o.csv = csv_->isChecked();
    o.style = CsvStyle(style_->currentData().toInt());
    QStringList files;
    for (const Item &it : items_) files << it.path;
    const auto where = plan(files, out);
    int existing = 0;
    for (const Item &it : items_) {
        if (!it.convertible) continue;
        const Target t = where.value(it.path);
        QStringList paths;
        if (o.xlsx) paths << xlsxPath(t.folder, t.base);
        if (o.csv) paths += csvPaths(it.tables, t.folder, t.base);
        for (const QString &p : paths) existing += QFileInfo::exists(p);
    }
    if (existing) {
        QMessageBox box(QMessageBox::Question, QStringLiteral("Files exist"),
                        QStringLiteral("%1 converted file(s) already exist. Replace them?").arg(existing),
                        QMessageBox::Cancel, this);
        QPushButton *replace = box.addButton(QStringLiteral("Replace"), QMessageBox::YesRole);
        QPushButton *keep = box.addButton(QStringLiteral("Keep them"), QMessageBox::NoRole);
        box.setInformativeText(QStringLiteral("Keep them: convert only the others."));
        box.exec();
        if (box.clickedButton() == replace) o.overwrite = true;
        else if (box.clickedButton() != keep) return;
    }
    busy_ = true;
    stop_ = false;
    lastOut_.clear();
    done_ = written_ = skipped_ = failed_ = 0;
    progress_->setRange(0, int(items_.size()));
    progress_->setValue(0);
    status_->setText(QStringLiteral("Converting…"));
    updateState();

    struct Job { int row; QString path; Target t; };
    QVector<Job> jobs;
    for (int i = 0; i < items_.size(); ++i) jobs.append({i, items_[i].path, where.value(items_[i].path)});
    worker_ = QThread::create([this, jobs, o] {   // never touches widgets: results go back through the event loop
        for (const Job &j : jobs) {
            if (stop_) break;
            Result r;
            try {
                r = convertFile(j.path, j.t.folder, j.t.base, o);
            } catch (const std::exception &e) {   // one bad file must not stop the rest
                r.source = j.path;
                r.error = QString::fromUtf8(e.what());
            }
            QMetaObject::invokeMethod(this, [this, row = j.row, r, folder = j.t.folder] { rowDone(row, r, folder); },
                                      Qt::QueuedConnection);
        }
    });
    connect(worker_, &QThread::finished, this, &MainWindow::allDone, Qt::QueuedConnection);
    worker_->start();
}

void MainWindow::rowDone(int i, const Result &r, const QString &folder) {
    QString text;
    if (!r.error.isEmpty()) {
        text = r.error;
    } else {
        QStringList parts;
        if (!r.written.isEmpty()) {
            QStringList names;
            for (int k = 0; k < std::min<qsizetype>(2, r.written.size()); ++k) names << QFileInfo(r.written[k]).fileName();
            parts << names.join(QStringLiteral(", ")) +
                         (r.written.size() > 2 ? QStringLiteral(" + %1").arg(r.written.size() - 2) : QString());
        }
        if (!r.skipped.isEmpty()) parts << QStringLiteral("%1 kept as they were").arg(r.skipped.size());
        text = parts.join(QStringLiteral("; "));
    }
    if (QTreeWidgetItem *row = tree_->topLevelItem(i)) {
        row->setText(ColResult, text);
        row->setToolTip(ColResult, text);
    }
    progress_->setValue(progress_->value() + 1);
    ++done_;
    written_ += int(r.written.size());
    skipped_ += int(r.skipped.size());
    failed_ += !r.error.isEmpty();
    if (!r.written.isEmpty()) lastOut_ = folder;
}

void MainWindow::allDone() {
    worker_->wait();
    worker_->deleteLater();
    worker_ = nullptr;
    busy_ = false;
    if (closing_) {
        close();
        return;
    }
    QString msg = QStringLiteral("%1 file(s) done: %2 file(s) written").arg(done_).arg(written_);
    if (skipped_) msg += QStringLiteral(", %1 kept as they were").arg(skipped_);
    if (failed_) msg += QStringLiteral(", %1 failed (see Result)").arg(failed_);
    if (stop_) msg += QStringLiteral("; stopped");
    status_->setText(msg + '.');
    updateState();
}

// ------------------------------------------------------------------ window

void MainWindow::about() {
    QMessageBox::about(this, QStringLiteral("About DTA Converter"),
                       QStringLiteral("<b>DTA Converter %1</b><p>Converts Gamry data files (.DTA) to Excel and CSV.<br>"
                                      "Part of LibreEchem, open software for electrochemistry.</p>"
                                      "<p>C. André Ohlin, Umeå University</p>"
                                      "<p>Tested with: Gamry Interface 1010E data files (EIS, CV, chronoamperometry, "
                                      "chronopotentiometry, LSV).</p><p>MIT licence. "
                                      "<a href=\"https://github.com/ohlincha/libreechem\">github.com/ohlincha/libreechem</a></p>")
                           .arg(QStringLiteral(LIBREECHEM_VERSION)));
}

void MainWindow::saveSettings() {
    QSettings cfg;
    cfg.setValue("where", inFolder_->isChecked() ? "folder" : "beside");
    cfg.setValue("folder", folder_->text());
    cfg.setValue("xlsx", xlsx_->isChecked());
    cfg.setValue("csv", csv_->isChecked());
    cfg.setValue("csvstyle", style_->currentIndex() == 1 ? "excel-comma" : "standard");
    cfg.setValue("geometry", saveGeometry());
}

void MainWindow::closeEvent(QCloseEvent *e) {
    if (busy_) {
        if (!closing_ && QMessageBox::question(this, QStringLiteral("Converting"),
                                               QStringLiteral("Stop after the current file and quit?")) != QMessageBox::Yes) {
            e->ignore();
            return;
        }
        if (!busy_) {   // it finished while the question was open
            saveSettings();
            e->accept();
            return;
        }
        saveSettings();
        closing_ = true;   // the current file is finished first (no half-written file), then the window closes
        stop_ = true;
        status_->setText(QStringLiteral("Stopping after the current file…"));
        e->ignore();
        return;
    }
    if (!closing_) saveSettings();
    e->accept();
}

void MainWindow::dragEnterEvent(QDragEnterEvent *e) {
    if (!busy_ && e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *e) {
    QStringList paths;
    for (const QUrl &u : e->mimeData()->urls())
        if (u.isLocalFile()) paths << u.toLocalFile();
    if (!paths.isEmpty() && !busy_) addPaths(paths);
}

bool MainWindow::eventFilter(QObject *o, QEvent *e) {
    if (o == tree_ && e->type() == QEvent::KeyPress) {
        const int k = static_cast<QKeyEvent *>(e)->key();
        if (k == Qt::Key_Delete || k == Qt::Key_Backspace) {
            removeSelected();
            return true;
        }
    }
    if (o == tree_->viewport() && e->type() == QEvent::Resize) empty_->setGeometry(tree_->viewport()->rect());
    return QMainWindow::eventFilter(o, e);
}
