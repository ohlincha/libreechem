// The pages of the physical-electrochemistry and battery-material analyses (see extrapages.h).
#include "app/exportquestion.h"
#include "app/extrapages.h"

#include "core/arrhenius.h"
#include "core/coulometry.h"
#include "core/cv.h"
#include "core/drt.h"
#include "core/gitt.h"
#include "core/transients.h"
#include "core/voltammetry.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <functional>

using namespace echem;

namespace {
const QColor cData(31, 102, 180), cFit(220, 110, 20), cSecond(40, 150, 90), cRef(150, 150, 150), cBad(190, 40, 40);
const QVector<QColor> kPalette = {QColor(31, 102, 180), QColor(220, 110, 20), QColor(40, 150, 90), QColor(150, 60, 160),
                                 QColor(190, 40, 40),  QColor(20, 150, 160), QColor(120, 120, 40), QColor(90, 90, 90)};
constexpr double kPi = 3.14159265358979323846;

Plot::Series series(const QColor &c, bool line, bool markers, const QString &label = {}) {
    Plot::Series s;
    s.color = c, s.line = line, s.markers = markers, s.label = label;
    return s;
}
View view(const QString &title, const QString &x, const QString &y, const QString &empty, bool logX = false, bool logY = false) {
    View v;
    v.title = title, v.xLabel = x, v.yLabel = y, v.placeholder = empty, v.logX = logX, v.logY = logY;
    return v;
}
View tableView(const QString &title, const QStringList &headers, const QString &empty) {
    View v;
    v.title = title, v.tableHeaders = headers, v.placeholder = empty;
    return v;
}
struct Scale {
    double f;
    QString unit;
};
Scale ampScale(double imax) {
    if (imax >= 1) return {1, QStringLiteral("A")};
    if (imax >= 1e-3) return {1e3, QStringLiteral("mA")};
    if (imax >= 1e-6) return {1e6, QStringLiteral("µA")};
    if (imax >= 1e-9) return {1e9, QStringLiteral("nA")};
    return {1e12, QStringLiteral("pA")};
}
QString fmt(double x, int sig = 3) { return std::isfinite(x) ? QString::number(x, 'g', sig) : QStringLiteral("—"); }
QWidget *pairOf(QWidget *a, QWidget *b) {
    auto *w = new QWidget(a->parentWidget());
    auto *l = new QHBoxLayout(w);
    l->setContentsMargins(0, 0, 0, 0);
    l->addWidget(a, 3);
    l->addWidget(b, 2);
    return w;
}
Finding stop(const QString &t) { return Finding{Finding::Stop, t, {}}; }

// a list of files with one number each (scan rate, concentration, temperature): empty means "from the file"
class FileTable : public QWidget {
public:
    FileTable(const QString &fileHeader, const QString &valueHeader, const QString &addText, QWidget *parent)
        : QWidget(parent) {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(0, 0, 0, 0);
        table_ = new QTableWidget(0, 2, this);
        table_->setProperty("command", QStringLiteral("values"));
        table_->setHorizontalHeaderLabels({fileHeader, valueHeader});
        table_->setTextElideMode(Qt::ElideMiddle);
        table_->verticalHeader()->hide();
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->setMinimumHeight(120);
        table_->setMaximumHeight(150);   // a longer list scrolls inside the table, so the steps below stay in view
        v->addWidget(table_);
        auto *b = new QHBoxLayout;
        auto *add = new QPushButton(addText, this);
        remove_ = new QPushButton(QStringLiteral("Remove"), this);
        remove_->setEnabled(false);
        b->addWidget(add);
        b->addWidget(remove_);
        b->addStretch(1);
        v->addLayout(b);
        connect(add, &QPushButton::clicked, this, [this] {
            QSettings s;
            const QStringList ps = QFileDialog::getOpenFileNames(this, QStringLiteral("Add files"), s.value("lastDir").toString(),
                                                                 QStringLiteral("Data (*.DTA *.dta *.csv *.CSV *.txt);;All files (*)"));
            if (ps.isEmpty()) return;
            s.setValue("lastDir", QFileInfo(ps.first()).absolutePath());
            if (onAdd) onAdd(ps);
        });
        connect(remove_, &QPushButton::clicked, this, [this] {
            QList<int> rows;
            for (const QModelIndex &i : table_->selectionModel()->selectedRows()) rows << i.row();
            std::sort(rows.begin(), rows.end(), std::greater<int>());
            for (int r : rows) {
                table_->removeRow(r);
                if (onRemove) onRemove(r);
            }
            if (onChange) onChange();
        });
        connect(table_, &QTableWidget::itemSelectionChanged, this, [this] { remove_->setEnabled(!table_->selectedItems().isEmpty()); });
        connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *it) {
            if (it->column() != 1 || filling_) return;
            filling_ = true;
            it->setData(Qt::ForegroundRole, QVariant());   // typed: no longer grey as the file's value
            filling_ = false;
            if (onChange) onChange();
        });
    }
    // part: which piece of the file the row is (e.g. "20 mV/s" of a file with several rates)
    void addRow(const QString &path, const QString &placeholder, const QString &part = QString()) {
        filling_ = true;
        const int r = table_->rowCount();
        table_->insertRow(r);
        auto *name = new QTableWidgetItem(QFileInfo(path).fileName() + (part.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(part)));
        name->setFlags(name->flags() & ~Qt::ItemIsEditable);
        name->setToolTip(path);
        table_->setItem(r, 0, name);
        auto *val = new QTableWidgetItem(QString());
        val->setToolTip(QStringLiteral("Empty: %1").arg(placeholder));
        val->setData(Qt::UserRole, placeholder);
        table_->setItem(r, 1, val);
        setShown(r, placeholder);
        filling_ = false;
    }
    // the value typed (NaN: none, use the file's)
    double value(int r) const {
        const QTableWidgetItem *it = table_->item(r, 1);
        if (!it || it->text().trimmed().isEmpty() || it->text().startsWith(QLatin1Char('('))) return kNaN;
        bool ok = false;
        const double v = it->text().trimmed().replace(',', '.').toDouble(&ok);
        return ok ? v : kNaN;
    }
    void setShown(int r, const QString &fromFile) {   // the file's value in brackets while nothing is typed
        QTableWidgetItem *it = table_->item(r, 1);
        if (!it) return;
        const bool was = filling_;
        filling_ = true;
        if (it->text().isEmpty() || it->text().startsWith(QLatin1Char('('))) {
            it->setText(fromFile.isEmpty() ? QString() : QStringLiteral("(%1)").arg(fromFile));
            it->setForeground(kPalette.last());
        }
        filling_ = was;
    }
    void clear() { table_->setRowCount(0); }
    int rows() const { return table_->rowCount(); }
    std::function<void(const QStringList &)> onAdd;
    std::function<void(int)> onRemove;
    std::function<void()> onChange;

private:
    QTableWidget *table_;
    QPushButton *remove_;
    bool filling_ = false;
};

// voltammograms in a table (one rate each; a file with several rates is split), shared by Cdl and electron transfer
class VoltammogramPage : public Page {
public:
    explicit VoltammogramPage(QWidget *p) : Page(p) {}
    bool hasData() const override { return !data_.isEmpty(); }
    void clearData() override {
        table_->clear();
        data_.clear();
        errors_.clear();
        recompute();
    }
    QStringList takes() const override { return {QStringLiteral("cv")}; }
    QVector<FileCheck> filesToCheck() const override {
        QVector<FileCheck> files;
        for (const auto &d : data_)
            files << FileCheck{d.meta.path, takes(), QStringLiteral("a cyclic voltammogram")};
        return files;
    }
    QVector<FileSlot *> slots_() const override { return {}; }
    void openFiles(const QStringList &files) override {
        errors_.clear();
        askAboutExports(window(), files);
        for (const QString &f : files) {
            try {
                for (const Curve &c : splitByRate(loadCurve(f))) {
                    data_ << c;
                    table_->addRow(f, fmt(scanRateOf(c) * 1e3, 4), c.part);
                }
            } catch (const LoadError &e) {
                errors_ << e.message();
            }
        }
        recompute();
    }

protected:
    void addTable() {
        table_ = new FileTable(QStringLiteral("Voltammogram"), QStringLiteral("mV/s"), QStringLiteral("Add voltammograms…"), this);
        table_->onAdd = [this](const QStringList &ps) { openFiles(ps); };
        table_->onRemove = [this](int r) { data_.removeAt(r); errors_.clear(); };
        table_->onChange = [this] { recompute(); };
        step(QStringLiteral("Voltammograms"), table_);
    }
    QString firstFile() const override { return data_.isEmpty() ? QString() : data_.first().meta.path; }
    QVector<double> rates() const {
        QVector<double> r;
        for (int k = 0; k < data_.size(); ++k) {
            const double v = table_->value(k);
            r << (std::isfinite(v) && v > 0 ? v * 1e-3 : kNaN);
        }
        return r;
    }
    QStringList fileInputs() const {
        QStringList l;
        const QVector<double> rs = rates();
        for (int k = 0; k < data_.size(); ++k)
            l << QStringLiteral("Voltammogram, %1 mV/s: %2%3").arg((std::isfinite(rs[k]) ? rs[k] : scanRateOf(data_[k])) * 1e3, 0, 'g', 4)
                     .arg(data_[k].meta.path, data_[k].part.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(data_[k].part));
        return l;
    }
    bool ready() {
        for (const QString &e : errors_) result_.findings << stop(e);
        return !data_.isEmpty() && errors_.isEmpty();
    }
    virtual bool turned(int) const { return false; }   // the analysis turned this curve round: shown so
    View curvesView(const QString &empty, double eMark = kNaN) const {
        View v = view(QStringLiteral("Voltammograms"), QStringLiteral("Potential (V vs. the reference used)"), QStringLiteral("Current"), empty);
        double imax = 0;
        for (const Curve &c : data_)
            for (double i : c.i) imax = std::max(imax, std::abs(i));
        const Scale s = ampScale(imax);
        v.yLabel = QStringLiteral("Current (%1)").arg(s.unit);
        const QVector<double> rs = rates();
        for (int k = 0; k < data_.size(); ++k) {
            const Curve &c = data_[k];
            Plot::Series ser = series(kPalette[k % kPalette.size()], true, false,
                                      QStringLiteral("%1 mV/s").arg((std::isfinite(rs[k]) ? rs[k] : scanRateOf(c)) * 1e3, 0, 'g', 3));
            for (int j = 0; j < c.v.size(); ++j) ser.pts << QPointF(c.v[j], (turned(k) ? -c.i[j] : c.i[j]) * s.f);
            v.series << ser;
        }
        if (std::isfinite(eMark) && imax > 0)
            v.series << Plot::Series{{QPointF(eMark, -imax * s.f), QPointF(eMark, imax * s.f)}, cRef, true, false, QStringLiteral("Read here"), {}, {}};
        return v;
    }
    FileTable *table_ = nullptr;
    QVector<Curve> data_;
    QStringList errors_;
};

// ------------------------------------------------------------------ distribution of relaxation times

class DrtPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("drt"); }
    bool comparable() const override { return true; }
    explicit DrtPage(QWidget *p) : Page(p) {
        sampleStep();
        slot_ = new FileSlot(FileSlot::Impedance, this);
        step(QStringLiteral("Impedance spectrum"), slot_);
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            error_.clear();
            try {
                e_ = loadImpedance(path);
                loaded_ = true;
            } catch (const LoadError &x) {
                error_ = x.message();
                loaded_ = false;
            }
            recompute();
        });
        lambda_ = new QDoubleSpinBox(this);
        lambda_->setProperty("command", QStringLiteral("drt-log-lambda"));
        lambda_->setDecimals(1);
        lambda_->setRange(-8, 2);
        lambda_->setSingleStep(0.5);
        lambda_->setPrefix(QStringLiteral("log λ = "));
        lambda_->setSpecialValueText(QStringLiteral("automatic (L-curve)"));
        lambda_->setMinimum(-8.5);
        lambda_->setValue(QSettings().value("drt/loglambda", -8.5).toDouble());
        lambda_->setKeyboardTracking(false);
        lambda_->setToolTip(QStringLiteral("The regularisation: larger λ gives smoother, broader peaks"));
        connect(lambda_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
            QSettings().setValue("drt/loglambda", v);
            recompute();
        });
        step(QStringLiteral("Regularisation"), lambda_);
        note(QStringLiteral("A spectrum that passes the Kramers–Kronig check, 10 points per decade, over five decades or more."));
    }
    QString title() const override { return QStringLiteral("Relaxation times (DRT)"); }
    bool hasData() const override { return loaded_; }
    void clearData() override {
        loaded_ = false;
        error_.clear();
        e_ = EisData{};
        slot_->clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {slot_}; }
    QStringList inputs() const override {
        return {QStringLiteral("Spectrum: %1").arg(slot_->path()),
                std::isfinite(d_.lambda) ? QStringLiteral("λ = %1 (%2)").arg(d_.lambda, 0, 'g', 2).arg(d_.lambdaSelector) : QStringLiteral("λ —")};
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Open an impedance spectrum");
        View g = view(QStringLiteral("DRT"), QStringLiteral("τ (s)"), QStringLiteral("γ (Ω)"), empty, true, false);
        View tab = tableView(QStringLiteral("Peaks"), {QStringLiteral("Peak"), QStringLiteral("τ (s)"), QStringLiteral("f (Hz)"),
                                                       QStringLiteral("R (Ω)"), QStringLiteral("± (Ω)"), QStringLiteral("Note")},
                             empty);
        if (!loaded_) {
            View ny = view(QStringLiteral("Nyquist"), QStringLiteral("Z' (Ω)"), QStringLiteral("−Z'' (Ω)"), empty);
            return {g, ny, tab};
        }
        QVector<View> sv = spectrumViews(e_, d_.kk, nullptr, nullptr, d_.fmin, d_.fmax);
        View ny = sv[0];
        if (!d_.zFit.isEmpty()) {
            Plot::Series m = series(cFit, true, false, QStringLiteral("DRT model"));
            for (const cplx &z : d_.zFit) m.pts << QPointF(z.real(), -z.imag());
            ny.series << m;
        }
        if (!d_.gamma.isEmpty()) {
            Plot::Series lo = series(cRef, true, false, QStringLiteral("λ/3 and 3λ")), hi = series(cRef, true, false);
            Plot::Series s = series(cData, true, false, QStringLiteral("γ"));
            for (int k = 0; k < d_.tau.size(); ++k) {
                s.pts << QPointF(d_.tau[k], d_.gamma[k]);
                lo.pts << QPointF(d_.tau[k], d_.gammaLo[k]);
                hi.pts << QPointF(d_.tau[k], d_.gammaHi[k]);
            }
            g.series << lo << hi << s;
            Plot::Series pk = series(cFit, false, true, QStringLiteral("Peaks"));
            pk.ring = true;
            for (int k = 0; k < d_.peaks.size(); ++k) {
                pk.pts << QPointF(d_.peaks[k].tau, d_.peaks[k].gammaMax);
                pk.text << QString::number(k + 1);
                pk.flagged << (d_.peaks[k].nearEdge || d_.peaks[k].possible);
            }
            g.series << pk;
            // the measured range
            double gmax = 0;
            for (double x : d_.gamma) gmax = std::max(gmax, x);
            for (double t : {1 / (2 * kPi * d_.fmax), 1 / (2 * kPi * d_.fmin)})
                g.series << Plot::Series{{QPointF(t, 0), QPointF(t, gmax)}, cRef, true, false, QString(), {}, {}};
            for (int k = 0; k < d_.peaks.size(); ++k) {
                const DrtPeak &p = d_.peaks[k];
                tab.tableRows << QStringList{QString::number(k + 1), fmt(p.tau), fmt(p.f), fmt(p.r), fmt(p.rErr, 2),
                                             p.nearEdge ? QStringLiteral("near the range's end") : p.possible ? QStringLiteral("only possible") : QString()};
            }
        }
        return {g, ny, tab};
    }

protected:
    void compute() override {
        d_ = DrtDetail{};
        if (!loaded_) {
            if (!slot_->path().isEmpty()) result_.findings << stop(error_);
            return;
        }
        DrtInput in;
        in.data = e_;
        in.lambda = lambda_->value() < -8 ? 0 : std::pow(10.0, lambda_->value());
        result_ = distributionOfRelaxationTimes(in, &d_);
    }

private:
    FileSlot *slot_;
    QDoubleSpinBox *lambda_;
    EisData e_;
    bool loaded_ = false;
    DrtDetail d_;
};

// ------------------------------------------------------------------ double-layer capacitance

class CdlPage : public VoltammogramPage {
public:
    bool comparable() const override { return false; }
    QString helpTopic() const override { return QStringLiteral("cdl"); }
    explicit CdlPage(QWidget *p) : VoltammogramPage(p) {
        sampleStep();
        addTable();
        emid_ = number("cdl/emid", -10.001, -10.001, 10, 3, QStringLiteral(" V"), QStringLiteral("Middle of the window"));
        step(QStringLiteral("Read the current at"), emid_);
        cs_ = number("cdl/cs", 0, 0, 1000, 1, QStringLiteral(" µF/cm²"), QStringLiteral("— (no area)"));
        cs_->setToolTip(QStringLiteral("Capacitance of a flat surface of the material in this electrolyte (often 20–60 µF/cm²)"));
        step(QStringLiteral("Specific capacitance"), cs_);
        area_ = number("cdl/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Geometric area"), area_);
        note(QStringLiteral("CVs at five or more rates in a window of 100–200 mV where nothing reacts (a level box)."));
    }
    QString title() const override { return QStringLiteral("Double-layer capacitance"); }
    QStringList inputs() const override {
        QStringList l = fileInputs();
        l << QStringLiteral("Read at: %1; specific capacitance %2 µF/cm²; area %3 cm²")
                 .arg(emid_->value() < -10 ? QStringLiteral("middle of the window") : QStringLiteral("%1 V").arg(emid_->value()))
                 .arg(cs_->value()).arg(fmt(area_->value() > 0 ? area_->value() :
                                            data_.isEmpty() ? kNaN : data_.first().meta.areaCm2));
        return l;
    }
    bool turned(int k) const override { return d_.turned.value(k); }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Add voltammograms at several scan rates");
        View cv = curvesView(empty, d_.eMid);
        View rate = view(QStringLiteral("Current against rate"), QStringLiteral("Scan rate (mV/s)"), QStringLiteral("Current"), empty);
        View tab = tableView(QStringLiteral("Rates"), {QStringLiteral("Rate (mV/s)"), QStringLiteral("Cycle"), QStringLiteral("i anodic (A)"),
                                                       QStringLiteral("i cathodic (A)"), QStringLiteral("(ia − ic)/2 (A)")},
                             empty);
        if (d_.rate.isEmpty()) return {cv, rate, tab};
        double imax = 0;
        for (int k = 0; k < d_.rate.size(); ++k) imax = std::max({imax, std::abs(d_.ia[k]), std::abs(d_.ic[k])});
        const Scale s = ampScale(imax);
        rate.yLabel = QStringLiteral("Current (%1)").arg(s.unit);
        Plot::Series a = series(cData, false, true, QStringLiteral("Anodic")), c = series(cSecond, false, true, QStringLiteral("−Cathodic")),
                     h = series(cFit, false, true, QStringLiteral("(ia − ic)/2"));
        double vmax = 0;
        for (int k = 0; k < d_.rate.size(); ++k) {
            a.pts << QPointF(d_.rate[k] * 1e3, d_.ia[k] * s.f);
            c.pts << QPointF(d_.rate[k] * 1e3, -d_.ic[k] * s.f);
            h.pts << QPointF(d_.rate[k] * 1e3, 0.5 * (d_.ia[k] - d_.ic[k]) * s.f);
            vmax = std::max(vmax, d_.rate[k]);
            tab.tableRows << QStringList{fmt(d_.rate[k] * 1e3, 4), QString::number(d_.cycle.value(k)), fmt(d_.ia[k]), fmt(d_.ic[k]),
                                         fmt(0.5 * (d_.ia[k] - d_.ic[k]))};
        }
        rate.series << a << c << h;
        if (std::isfinite(d_.cdl))
            rate.series << Plot::Series{{QPointF(0, d_.intercept * s.f), QPointF(vmax * 1e3, (d_.intercept + d_.cdl * vmax) * s.f)}, cFit, true,
                                        false, QStringLiteral("Cdl = %1 µF").arg(d_.cdl * 1e6, 0, 'g', 3), {}, {}};
        return {cv, rate, tab};
    }

protected:
    void compute() override {
        d_ = CdlDetail{};
        if (!ready()) return;
        CdlInput in;
        in.curves = data_;
        in.rates = rates();
        in.eMid = emid_->value() < -10 ? kNaN : emid_->value();
        in.specificCapUFcm2 = cs_->value() > 0 ? cs_->value() : kNaN;
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        result_ = doubleLayerCapacitance(in, &d_);
    }

private:
    QDoubleSpinBox *emid_, *cs_, *area_;
    CdlDetail d_;
};

// ------------------------------------------------------------------ electron transfer

class EtPage : public VoltammogramPage {
public:
    bool comparable() const override { return false; }
    QString helpTopic() const override { return QStringLiteral("electrontransfer"); }
    explicit EtPage(QWidget *p) : VoltammogramPage(p) {
        sampleStep();
        addTable();
        regime_ = new QComboBox(this);
        regime_->addItem(QStringLiteral("From the data (b-value)"), int(EtRegime::Auto));
        regime_->addItem(QStringLiteral("Dissolved couple (Nicholson)"), int(EtRegime::Diffusion));
        regime_->addItem(QStringLiteral("Surface-bound couple (Laviron)"), int(EtRegime::Surface));
        regime_->setCurrentIndex(std::clamp(QSettings().value("et/regime", 0).toInt(), 0, 2));
        connect(regime_, &QComboBox::currentIndexChanged, this, [this](int i) {
            QSettings().setValue("et/regime", i);
            recompute();
        });
        step(QStringLiteral("Couple"), regime_);
        n_ = new QSpinBox(this);
        n_->setRange(1, 6);
        n_->setValue(QSettings().value("et/n", 1).toInt());
        n_->setPrefix(QStringLiteral("n = "));
        connect(n_, &QSpinBox::valueChanged, this, [this](int v) {
            QSettings().setValue("et/n", v);
            recompute();
        });
        temp_ = number("et/temp", 25, -40, 150, 1, QStringLiteral(" °C"));
        step(QStringLiteral("Electrons, temperature"), pairOf(n_, temp_), {"electrons", "temperature"});
        dlog_ = number("et/logd", -10.5, -10.5, -3, 2, QString(), QStringLiteral("D from Randles–Ševčík"));
        dlog_->setPrefix(QStringLiteral("log D = "));
        dlog_->setToolTip(QStringLiteral("log₁₀ of the diffusion coefficient in cm²/s (Nicholson only)"));
        conc_ = number("et/conc", 0, 0, 10000, 3, QStringLiteral(" mM"), QStringLiteral("—"));
        step(QStringLiteral("Diffusion coefficient, conc."), pairOf(dlog_, conc_), {"log-diffusion-coefficient", "concentration"});
        area_ = number("et/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Electrode area"), area_);
        ru_ = number("et/ru", 0, 0, 1e6, 2, QStringLiteral(" Ω"), QStringLiteral("— (not corrected)"));
        ru_->setToolTip(QStringLiteral("High-frequency intercept of an impedance spectrum of the same cell"));
        step(QStringLiteral("Cell resistance"), ru_);
        note(QStringLiteral("CVs of one couple at five or more rates; the peak separation must grow with the rate."));
    }
    QString title() const override { return QStringLiteral("Electron transfer rate"); }
    QStringList inputs() const override {
        QStringList l = fileInputs();
        l << QStringLiteral("%1; n = %2; %3 °C; Ru %4 Ω").arg(regime_->currentText()).arg(n_->value()).arg(temp_->value()).arg(ru_->value());
        const double area = area_->value() > 0 ? area_->value() : data_.isEmpty() ? kNaN : data_.first().meta.areaCm2;
        l << QStringLiteral("Concentration %1 mM · area %2 cm²").arg(fmt(conc_->value())).arg(fmt(area));
        if (dlog_->value() > -10.4) l << QStringLiteral("D = %1 cm²/s").arg(std::pow(10.0, dlog_->value()), 0, 'g', 3);
        return l;
    }
    bool turned(int k) const override { return d_.turned.value(k); }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Add voltammograms of one couple at several scan rates");
        View cv = curvesView(empty);
        View sep = view(QStringLiteral("Peak separation"), QStringLiteral("Scan rate (V/s)"), QStringLiteral("ΔEp (mV)"), empty, true, false);
        View lav = view(QStringLiteral("Peak potentials"), QStringLiteral("Scan rate (V/s)"), QStringLiteral("Ep − E°' (mV)"), empty, true, false);
        const bool surf = d_.regime == EtRegime::Surface;
        View tab = tableView(QStringLiteral("Rates"), {QStringLiteral("Rate (V/s)"), QStringLiteral("Epa (V)"), QStringLiteral("Epc (V)"),
                                                       QStringLiteral("ΔEp (mV)"), surf ? QStringLiteral("ks (1/s)") : QStringLiteral("ψ"),
                                                       surf ? QString() : QStringLiteral("k₀ (cm/s)")},
                             empty);
        if (d_.rate.isEmpty()) return {cv, sep, lav, tab};
        Plot::Series s = series(cData, true, true, QStringLiteral("Measured")), a = series(cData, false, true, QStringLiteral("Anodic")),
                     c = series(cSecond, false, true, QStringLiteral("Cathodic"));
        for (int k = 0; k < d_.rate.size(); ++k) {
            s.pts << QPointF(d_.rate[k], d_.dEp[k] * 1e3);
            a.pts << QPointF(d_.rate[k], (d_.epa[k] - d_.e0) * 1e3);
            c.pts << QPointF(d_.rate[k], (d_.epc[k] - d_.e0) * 1e3);
            tab.tableRows << QStringList{fmt(d_.rate[k], 4), fmt(d_.epa[k], 4), fmt(d_.epc[k], 4), fmt(d_.dEp[k] * 1e3, 3),
                                         surf ? fmt(d_.ksRate.value(k, kNaN)) : fmt(d_.psi.value(k, kNaN)),
                                         surf ? QString() : fmt(d_.k0.value(k, kNaN))};
        }
        sep.series << s;
        const double rev = 59.2 / n_->value();
        if (!surf)
            sep.series << Plot::Series{{QPointF(d_.rate.first(), rev), QPointF(d_.rate.last(), rev)}, cRef, true, false,
                                       QStringLiteral("Reversible (59/n mV)"), {}, {}};
        lav.series << a << c;
        return {cv, sep, lav, tab};
    }

protected:
    void compute() override {
        d_ = EtDetail{};
        if (!ready()) return;
        EtInput in;
        in.curves = data_;
        in.rates = rates();
        in.electrons = n_->value();
        in.tempC = temp_->value();
        in.dCm2s = dlog_->value() > -10.4 ? std::pow(10.0, dlog_->value()) : kNaN;
        in.concMolL = conc_->value() > 0 ? conc_->value() * 1e-3 : kNaN;
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.ruOhm = ru_->value() > 0 ? ru_->value() : kNaN;
        in.regime = EtRegime(regime_->currentData().toInt());
        result_ = electronTransfer(in, &d_);
    }

private:
    QComboBox *regime_;
    QSpinBox *n_;
    QDoubleSpinBox *temp_, *dlog_, *conc_, *area_, *ru_;
    EtDetail d_;
};

// ------------------------------------------------------------------ chronocoulometry

class AnsonPage : public Page {
public:
    bool comparable() const override { return false; }
    QString helpTopic() const override { return QStringLiteral("chronocoulometry"); }
    explicit AnsonPage(QWidget *p) : Page(p) {
        sampleStep();
        slot_ = new FileSlot(FileSlot::Curve, this);
        slot_->setFamilies({QStringLiteral("cc"), QStringLiteral("ca")}, QStringLiteral("a charge–time record"));
        step(QStringLiteral("Chronocoulometry file"), slot_);
        blank_ = new FileSlot(FileSlot::Curve, this);
        blank_->setFamilies(slot_->families(), QStringLiteral("a charge–time record"));
        blank_->setToolTip(QStringLiteral("The same step in supporting electrolyte alone (for Qdl when there is no reverse step)"));
        step(QStringLiteral("Blank (optional)"), blank_);
        for (FileSlot *s : {slot_, blank_})
            connect(s, &FileSlot::changed, this, [this] { load(); });
        area_ = number("cc/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Electrode area"), area_);
        n_ = new QSpinBox(this);
        n_->setRange(0, 6);
        n_->setSpecialValueText(QStringLiteral("— (no D)"));
        n_->setValue(QSettings().value("cc/n", 0).toInt());
        connect(n_, &QSpinBox::valueChanged, this, [this](int v) {
            QSettings().setValue("cc/n", v);
            recompute();
        });
        conc_ = number("cc/conc", 0, 0, 10000, 3, QStringLiteral(" mM"), QStringLiteral("—"));
        step(QStringLiteral("Electrons n, concentration"), pairOf(n_, conc_), {"electrons", "concentration"});
        qdl_ = number("cc/qdl", 0, 0, 1e6, 3, QStringLiteral(" µC"), QStringLiteral("— (from a reverse step or blank)"));
        step(QStringLiteral("Double-layer charge"), qdl_);
        note(QStringLiteral("A step from where nothing reacts to past the peak, 0.25–2 s, sampled every 1–10 ms; a step back "
                            "gives the double-layer charge."));
    }
    QString title() const override { return QStringLiteral("Chronocoulometry"); }
    bool hasData() const override { return loaded_; }
    void clearData() override {
        loaded_ = false;
        error_.clear();
        data_ = CoulometryData{};
        blankData_ = CoulometryData{};
        slot_->clear();
        blank_->clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {slot_, blank_}; }
    QStringList inputs() const override {
        QStringList l{QStringLiteral("Charge–time: %1").arg(slot_->path())};
        if (!blank_->path().isEmpty()) l << QStringLiteral("Blank: %1").arg(blank_->path());
        l << QStringLiteral("n = %1; %2 mM; area %3 cm²; Qdl %4 µC").arg(n_->value()).arg(conc_->value()).arg(fmt(area_->value() > 0 ? area_->value() : data_.curve.meta.areaCm2)).arg(qdl_->value());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Open a chronocoulometry or chronoamperometry file");
        View q = view(QStringLiteral("Charge"), QStringLiteral("Time (s)"), QStringLiteral("Charge (µC)"), empty);
        View an = view(QStringLiteral("Anson plot"), QStringLiteral("t^½ (s^½), θ (s^½)"), QStringLiteral("Charge (µC)"), empty);
        if (!loaded_ || d_.q.isEmpty()) return {q, an};
        const Curve &c = data_.curve;
        Plot::Series s = series(cData, true, false, d_.integrated ? QStringLiteral("Integrated current") : QStringLiteral("Measured"));
        for (int k = 0; k < c.t.size(); ++k)
            if (std::isfinite(d_.q[k])) s.pts << QPointF(c.t[k], d_.q[k] * 1e6);
        q.series << s;
        Plot::Series f = series(cData, false, true, QStringLiteral("Forward")), r = series(cSecond, false, true, QStringLiteral("Reverse (Qr against θ)"));
        f.size = r.size = 2.5;
        for (int k = 0; k < c.t.size(); ++k) {
            if (std::isfinite(d_.x[k])) {
                f.pts << QPointF(d_.x[k], d_.y[k] * 1e6);
                f.faded << !(k >= d_.forward.first && k <= d_.forward.last);
            }
            if (std::isfinite(d_.xr[k])) {
                r.pts << QPointF(d_.xr[k], d_.yr[k] * 1e6);
                r.faded << !(k >= d_.reverse.first && k <= d_.reverse.last);
            }
        }
        an.series << f;
        if (!r.pts.isEmpty()) an.series << r;
        auto line = [&](const AnsonFit &fit, const QVector<double> &x, const QColor &col, const QString &label) {
            if (fit.first < 0) return;
            const double x1 = x[fit.last];
            an.series << Plot::Series{{QPointF(0, fit.intercept * 1e6), QPointF(x1, (fit.intercept + fit.slope * x1) * 1e6)}, col, true, false,
                                      label, {}, {}};
        };
        line(d_.forward, d_.x, cFit, QStringLiteral("Forward line"));
        line(d_.reverse, d_.xr, cSecond, QStringLiteral("Reverse line (intercept Qdl)"));
        return {q, an};
    }

protected:
    void load() {
        error_.clear();
        loaded_ = false;
        blankData_ = CoulometryData{};
        try {
            if (!slot_->path().isEmpty()) {
                data_ = loadCoulometry(slot_->path());
                loaded_ = true;
            }
            if (!blank_->path().isEmpty()) blankData_ = loadCoulometry(blank_->path());
        } catch (const LoadError &x) {
            error_ = x.message();
        }
        recompute();
    }
    void compute() override {
        d_ = AnsonDetail{};
        if (!error_.isEmpty()) result_.findings << stop(error_);
        if (!loaded_) return;
        AnsonInput in;
        in.data = data_;
        in.blank = blankData_;
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.electrons = n_->value();
        in.concMolL = conc_->value() > 0 ? conc_->value() * 1e-3 : kNaN;
        in.qdl = qdl_->value() > 0 ? qdl_->value() * 1e-6 : kNaN;
        result_ = chronocoulometry(in, &d_);
        if (!error_.isEmpty()) result_.findings.prepend(stop(error_));
    }

private:
    FileSlot *slot_, *blank_;
    QDoubleSpinBox *area_, *conc_, *qdl_;
    QSpinBox *n_;
    CoulometryData data_, blankData_;
    bool loaded_ = false;
    AnsonDetail d_;
};

// ------------------------------------------------------------------ pulse voltammetry

class PulsePage : public Page {
public:
    bool comparable() const override { return false; }
    QString helpTopic() const override { return QStringLiteral("pulse"); }
    explicit PulsePage(QWidget *p) : Page(p) {
        sampleStep();
        table_ = new FileTable(QStringLiteral("Voltammogram"), QStringLiteral("Concentration"), QStringLiteral("Add voltammograms…"), this);
        table_->onAdd = [this](const QStringList &ps) { openFiles(ps); };
        table_->onRemove = [this](int r) { data_.removeAt(r); errors_.clear(); };
        table_->onChange = [this] { recompute(); };
        step(QStringLiteral("DPV or SWV files"), table_);
        unit_ = new QComboBox(this);
        unit_->addItems({QStringLiteral("nM"), QStringLiteral("µM"), QStringLiteral("mM"), QStringLiteral("mg/L"), QStringLiteral("µg/L")});
        unit_->setCurrentText(QSettings().value("pulse/unit", QStringLiteral("µM")).toString());
        connect(unit_, &QComboBox::currentTextChanged, this, [this](const QString &u) {
            QSettings().setValue("pulse/unit", u);
            recompute();
        });
        step(QStringLiteral("Concentration unit"), unit_);
        ep_ = number("pulse/ep", -10.001, -10.001, 10, 3, QStringLiteral(" V"), QStringLiteral("The largest peak"));
        step(QStringLiteral("Peak at"), ep_);
        note(QStringLiteral("One file per solution; enter each concentration (0 for a blank). Three or more concentrations give "
                            "the calibration and the detection limit."));
    }
    QString title() const override { return QStringLiteral("Pulse voltammetry"); }
    bool hasData() const override { return !data_.isEmpty(); }
    void clearData() override {
        table_->clear();
        data_.clear();
        errors_.clear();
        recompute();
    }
    QStringList takes() const override { return {QStringLiteral("pulse")}; }
    QVector<FileCheck> filesToCheck() const override {
        QVector<FileCheck> files;
        for (const auto &d : data_)
            files << FileCheck{d.meta.path, takes(), QStringLiteral("a pulse voltammogram")};
        return files;
    }
    QVector<FileSlot *> slots_() const override { return {}; }
    void openFiles(const QStringList &files) override {
        errors_.clear();
        for (const QString &f : files) {
            try {
                const PulseData p = loadPulse(f);
                data_ << p;
                const double c = pulseConcentration(p, unit_->currentText());
                table_->addRow(f, std::isfinite(c) ? QString::number(c, 'g', 6) : QString());
            } catch (const LoadError &e) {
                errors_ << e.message();
            }
        }
        recompute();
    }
    QStringList inputs() const override {
        QStringList l;
        for (int k = 0; k < data_.size(); ++k)
            l << QStringLiteral("%1: %2 %3").arg(data_[k].meta.path).arg(fmt(concOf(k), 6)).arg(unit_->currentText());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Add differential pulse or square-wave voltammograms");
        View v = view(QStringLiteral("Voltammograms"), QStringLiteral("Potential (V vs. the reference used)"), QStringLiteral("Difference current"), empty);
        View cal = view(QStringLiteral("Calibration"), QStringLiteral("Concentration"), QStringLiteral("Peak current"), QStringLiteral("Needs three or more concentrations"));
        View tab = tableView(QStringLiteral("Peaks"), {QStringLiteral("File"), QStringLiteral("Conc."), QStringLiteral("Ep (V)"),
                                                       QStringLiteral("ip (A)"), QStringLiteral("Width (mV)"), QStringLiteral("Noise (A)")},
                             empty);
        if (data_.isEmpty()) return {v, cal, tab};
        double imax = 0;
        for (const PulseData &p : data_)
            for (double x : p.di) imax = std::max(imax, std::abs(x));
        const Scale s = ampScale(imax);
        v.yLabel = QStringLiteral("Difference current (%1)").arg(s.unit);
        for (int k = 0; k < data_.size(); ++k) {
            const PulseData &p = data_[k];
            Plot::Series ser = series(kPalette[k % kPalette.size()], true, false,
                                      std::isfinite(concOf(k)) ? QStringLiteral("%1 %2").arg(concOf(k)).arg(unit_->currentText()) : QFileInfo(p.meta.path).completeBaseName());
            for (int j = 0; j < p.e.size(); ++j) ser.pts << QPointF(p.e[j], p.di[j] * s.f);
            v.series << ser;
            if (k < d_.peaks.size() && d_.peaks[k].found && d_.peaks[k].left >= 0 && d_.peaks[k].right >= 0) {
                const PulsePeak &pk = d_.peaks[k];
                const double e0 = p.e[pk.left], e1 = p.e[pk.right];
                v.series << Plot::Series{{QPointF(e0, (pk.baseA + pk.baseB * e0) * s.f), QPointF(e1, (pk.baseA + pk.baseB * e1) * s.f)},
                                         cRef, true, false, k == 0 ? QStringLiteral("Baselines") : QString(), {}, {}};
            }
            if (k < d_.peaks.size())
                tab.tableRows << QStringList{QFileInfo(p.meta.path).fileName(), fmt(concOf(k), 6), fmt(d_.peaks[k].ep, 4), fmt(d_.peaks[k].ip),
                                             fmt(d_.peaks[k].halfWidth * 1e3), fmt(d_.peaks[k].noise, 2)};
        }
        if (std::isfinite(d_.slope)) {
            double pmax = 0, cmax = 0;
            for (int k : d_.used) pmax = std::max(pmax, std::abs(d_.peaks[k].ip)), cmax = std::max(cmax, concOf(k));
            const Scale ps = ampScale(pmax);
            cal.xLabel = QStringLiteral("Concentration (%1)").arg(unit_->currentText());
            cal.yLabel = QStringLiteral("Peak current (%1)").arg(ps.unit);
            Plot::Series pts = series(cData, false, true, QStringLiteral("Files"));
            for (int k : d_.used) pts.pts << QPointF(concOf(k), d_.peaks[k].ip * ps.f);
            cal.series << pts;
            cal.series << Plot::Series{{QPointF(0, d_.intercept * ps.f), QPointF(cmax, (d_.intercept + d_.slope * cmax) * ps.f)}, cFit, true, false,
                                       QStringLiteral("Line"), {}, {}};
            if (std::isfinite(d_.lod))
                cal.series << Plot::Series{{QPointF(d_.lod, 0), QPointF(d_.lod, d_.slope * cmax * ps.f * 0.3)}, cBad, true, false,
                                           QStringLiteral("LOD"), {}, {}};
        }
        return {v, cal, tab};
    }

protected:
    QString firstFile() const override { return data_.isEmpty() ? QString() : data_.first().meta.path; }
    double concOf(int k) const {
        const double v = table_->value(k);
        return std::isfinite(v) ? v : (k < data_.size() ? pulseConcentration(data_[k], unit_->currentText()) : kNaN);
    }
    void compute() override {
        d_ = PulseDetail{};
        for (const QString &e : errors_) result_.findings << stop(e);
        if (data_.isEmpty()) return;
        PulseInput in;
        in.files = data_;
        for (int k = 0; k < data_.size(); ++k) {
            const double c = concOf(k);
            table_->setShown(k, std::isfinite(c) ? fmt(c, 6) : QString());
            if (!std::isfinite(c) && std::isfinite(data_[k].concFromFile))
                result_.findings << stop(QStringLiteral("Enter the concentration in the selected unit."));
            in.conc << c;
        }
        if (blocks(result_.findings)) return;
        in.concUnit = unit_->currentText();
        in.ePeak = ep_->value() < -10 ? kNaN : ep_->value();
        const Findings before = result_.findings;
        result_ = pulseVoltammetry(in, &d_);
        result_.findings = before + result_.findings;
    }

private:
    FileTable *table_;
    QComboBox *unit_;
    QDoubleSpinBox *ep_;
    QVector<PulseData> data_;
    QStringList errors_;
    PulseDetail d_;
};

// ------------------------------------------------------------------ GITT / PITT

class GittPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("gitt"); }
    explicit GittPage(QWidget *p) : Page(p) {
        sampleStep();
        slot_ = new FileSlot(FileSlot::Curve, this);
        slot_->setFamilies({QStringLiteral("gitt"), QStringLiteral("ca"), QStringLiteral("cp")}, QStringLiteral("a titration record"));
        step(QStringLiteral("GITT or PITT file"), slot_);
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            error_.clear();
            try {
                c_ = loadTransient(path);
                loaded_ = true;
            } catch (const LoadError &x) {
                error_ = x.message();
                loaded_ = false;
            }
            recompute();
        });
        mass_ = number("gitt/mass", 0, 0, 1e5, 3, QStringLiteral(" mg"), QStringLiteral("—"));
        step(QStringLiteral("Active mass"), mass_);
        mm_ = number("gitt/molar", 0, 0, 1e4, 2, QStringLiteral(" g/mol"), QStringLiteral("—"));
        vm_ = number("gitt/vm", 0, 0, 1e4, 2, QStringLiteral(" cm³/mol"), QStringLiteral("—"));
        step(QStringLiteral("Molar mass, molar volume"), pairOf(mm_, vm_), {"molar-mass", "molar-volume"});
        area_ = number("gitt/area", 0, 0, 1e5, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Electrode area"), area_);
        len_ = number("gitt/len", 0, 0, 1e4, 3, QStringLiteral(" µm"), QStringLiteral("— (from mass and area)"));
        len_->setToolTip(QStringLiteral("Instead of m·V_M/(M·S). Slab: the film's thickness (one face blocked). Sphere: the particle's radius r (the "
                                       "program takes volume/area = r/3 for GITT)."));
        step(QStringLiteral("Film thickness or particle radius"), len_, {"diffusion-length"});
        geometry_ = new QComboBox(this);
        geometry_->addItems({QStringLiteral("Choose geometry"), QStringLiteral("Slab"), QStringLiteral("Sphere")});
        connect(geometry_, &QComboBox::currentIndexChanged, this, [this] { recompute(); });
        step(QStringLiteral("Geometry"), geometry_, {"pitt-geometry"});
        note(QStringLiteral("GITT: short current pulses, each followed by a rest until the potential is steady. PITT: small "
                            "potential steps held until the current has decayed."));
    }
    QString title() const override { return QStringLiteral("GITT / PITT"); }
    bool hasData() const override { return loaded_; }
    void clearData() override {
        loaded_ = false;
        error_.clear();
        c_ = Curve{};
        slot_->clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {slot_}; }
    QStringList inputs() const override {
        return {QStringLiteral("Titration: %1").arg(slot_->path()),
                QStringLiteral("Mass %1 mg; M %2 g/mol; V_M %3 cm³/mol; area %4 cm²; L %5 µm")
                    .arg(mass_->value()).arg(mm_->value()).arg(vm_->value()).arg(area_->value() > 0 ? area_->value() : c_.meta.areaCm2).arg(fmt(d_.length * 1e4))};
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Open a GITT or PITT file");
        View pot = view(QStringLiteral("Potential"), QStringLiteral("Time (h)"), QStringLiteral("Potential (V)"), empty);
        View dd = view(d_.pitt ? QStringLiteral("D per step") : QStringLiteral("D per pulse"), QStringLiteral("Δx (per formula unit)"), QStringLiteral("D (cm²/s)"),
                       QStringLiteral("Enter mass, molar mass and molar volume"), false, true);
        View one = view(QStringLiteral("One pulse"), QStringLiteral("√t (s^½)"), QStringLiteral("Potential (V)"), empty);
        View tab = tableView(d_.pitt ? QStringLiteral("Steps") : QStringLiteral("Pulses"), {QStringLiteral("#"), QStringLiteral("Δx"), QStringLiteral("ΔEs (mV)"),
                                                        QStringLiteral("ΔEt (mV)"), QStringLiteral("iR (mV)"), QStringLiteral("D (cm²/s)"),
                                                        QStringLiteral("D √t (cm²/s)"), QStringLiteral("State")},
                             empty);
        if (!loaded_) return {pot, dd, one, tab};
        Plot::Series s = series(cData, true, false);
        const int n = int(c_.t.size()), per = std::max(1, n / 6000);
        for (int k = 0; k < n; k += per) s.pts << QPointF(c_.t[k] / 3600, c_.v[k]);
        pot.series << s;
        if (d_.pitt) {
            tab.tableHeaders = {QStringLiteral("#"), QStringLiteral("Δx"), QStringLiteral("E (V)"), QStringLiteral("Charge (C)"),
                                QStringLiteral("D (cm²/s)"), QStringLiteral("State")};
            pot.yLabel = QStringLiteral("Potential (V)");
            if (std::none_of(d_.steps.cbegin(), d_.steps.cend(), [](const PittStep &step) { return std::isfinite(step.x); }))
                dd.xLabel = QStringLiteral("Step");
            Plot::Series ds = series(cData, true, true, QStringLiteral("PITT"));
            for (int k = 0; k < d_.steps.size(); ++k) {
                const PittStep &st = d_.steps[k];
                if (std::isfinite(st.d) && !st.early) {
                    ds.pts << QPointF(std::isfinite(st.x) ? st.x : k + 1, st.d);
                        }
                tab.tableRows << QStringList{QString::number(k + 1), fmt(st.x, 3), fmt(st.v, 4), fmt(st.charge), fmt(st.early ? kNaN : st.d),
                                             st.early ? QStringLiteral("too early") : !std::isfinite(st.slope) ? QStringLiteral("no exponential part")
                                             : st.residual != 0         ? QStringLiteral("residual %1 A").arg(fmt(st.residual)) : QString()};
            }
            dd.series << ds;
            if (!d_.steps.isEmpty()) {   // ln|I| of the middle step
                const PittStep &st = d_.steps[d_.steps.size() / 2];
                one.title = QStringLiteral("One step");
                one.xLabel = QStringLiteral("Time in the step (s)");
                one.yLabel = QStringLiteral("|Current| (A)");
                one.logY = true;
                Plot::Series m = series(cData, false, true, QStringLiteral("Step %1").arg(d_.steps.size() / 2 + 1));
                m.size = 2.5;
                for (int k = st.first; k <= st.last; ++k)
                    if (std::abs(c_.i[k]) > 0) m.pts << QPointF(c_.t[k] - st.tStart, std::abs(c_.i[k]));
                one.series << m;
            }
            return {pot, dd, one, tab};
        }
        Plot::Series ds = series(cData, true, true, QStringLiteral("Full formula")), dq = series(cFit, true, true, QStringLiteral("√t slope"));
        for (int k = 0; k < d_.pulses.size(); ++k) {
            const GittPulse &p = d_.pulses[k];
            const double x = std::isfinite(p.x) ? p.x : k + 1;
            if (std::isfinite(p.d) && p.linear && !p.longPulse) {
                ds.pts << QPointF(x, p.d);
            }
            if (std::isfinite(p.dSqrt) && p.linear && !p.longPulse) dq.pts << QPointF(x, p.dSqrt);
            QString state;
            if (!p.relaxed) state = QStringLiteral("not relaxed");
            else if (p.plateau) state = QStringLiteral("plateau");
            else if (!p.linear) state = QStringLiteral("not straight in √t");
            else if (p.longPulse) state = QStringLiteral("pulse too long");
            tab.tableRows << QStringList{QString::number(k + 1), fmt(p.x, 3), fmt(p.dEs * 1e3), fmt(p.dEt * 1e3), fmt(p.ir * 1e3), fmt(p.d),
                                         fmt(p.dSqrt), state};
        }
        if (std::none_of(d_.pulses.begin(), d_.pulses.end(), [](const GittPulse &p) { return std::isfinite(p.x); }))
            dd.xLabel = QStringLiteral("Pulse");
        dd.series << ds << dq;
        if (!d_.pulses.isEmpty()) {
            const GittPulse &p = d_.pulses[d_.pulses.size() / 2];
            one.title = QStringLiteral("Pulse %1").arg(d_.pulses.size() / 2 + 1);
            Plot::Series m = series(cData, false, true, QStringLiteral("Measured"));
            m.size = 2.5;
            for (int k = p.first; k <= p.last; ++k) {
                m.pts << QPointF(std::sqrt(c_.t[k] - p.tStart), c_.v[k]);
                m.faded << !(k >= p.sqrtFirst && k <= p.sqrtLast);
            }
            one.series << m;
            if (std::isfinite(p.slope)) {
                const double x1 = std::sqrt(p.tau);
                Plot::Series fit{{}, cFit, true, false, QStringLiteral("Fit"), {}, {}};
                for (int k = 0; k <= 40; ++k) fit.pts << QPointF(x1 * k / 40, p.e0plus + p.slope * echem::pulseAbscissa(p, x1 * x1 * k * k / 1600));
                one.series << fit;
            }
            if (std::isfinite(p.e0))
                one.series << Plot::Series{{QPointF(0, p.e0)}, cSecond, false, true, QStringLiteral("Relaxed before"), {}, {}};
        }
        return {pot, dd, one, tab};
    }

protected:
    void compute() override {
        d_ = GittDetail{};
        if (!loaded_) {
            if (!slot_->path().isEmpty()) result_.findings << stop(error_);
            return;
        }
        GittInput in;
        in.curve = c_;
        in.massMg = mass_->value() > 0 ? mass_->value() : kNaN;
        in.molarMassGmol = mm_->value() > 0 ? mm_->value() : kNaN;
        in.molarVolumeCm3 = vm_->value() > 0 ? vm_->value() : kNaN;
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.geometry = PittGeometry(geometry_->currentIndex());
        in.lengthCm = len_->value() > 0 ? len_->value() * 1e-4 : kNaN;
        result_ = titration(in, &d_);
    }

private:
    QComboBox *geometry_;
    FileSlot *slot_;
    QDoubleSpinBox *mass_, *mm_, *vm_, *area_, *len_;
    Curve c_;
    bool loaded_ = false;
    GittDetail d_;
};

// ------------------------------------------------------------------ conductivity against temperature

class ArrheniusPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("arrhenius"); }
    explicit ArrheniusPage(QWidget *p) : Page(p) {
        sampleStep();
        table_ = new FileTable(QStringLiteral("Spectrum"), QStringLiteral("°C"), QStringLiteral("Add spectra…"), this);
        table_->onAdd = [this](const QStringList &ps) { openFiles(ps); };
        table_->onRemove = [this](int r) { data_.removeAt(r); errors_.clear(); };
        table_->onChange = [this] { recompute(); };
        step(QStringLiteral("Spectra and temperatures"), table_);
        thick_ = number("arr/thick", 0, 0, 100000, 1, QStringLiteral(" µm"), QStringLiteral("—"));
        area_ = number("arr/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("—"));
        step(QStringLiteral("Thickness, area"), pairOf(thick_, area_), {"thickness", "electrode-area"});
        k_ = number("arr/k", 0, 0, 1000, 4, QStringLiteral(" 1/cm"), QStringLiteral("— (from thickness and area)"));
        step(QStringLiteral("Cell constant"), k_);
        bulk_ = new QCheckBox(QStringLiteral("Read at the end of the bulk arc (polymer, solid)"), this);
        bulk_->setChecked(QSettings().value("arr/bulk", false).toBool());
        connect(bulk_, &QCheckBox::toggled, this, [this](bool on) {
            QSettings().setValue("arr/bulk", on);
            recompute();
        });
        step(QStringLiteral("Resistance"), bulk_);
        note(QStringLiteral("One spectrum per temperature, each after the cell has settled; five or more temperatures over 40 K "
                            "or more."));
    }
    QString title() const override { return QStringLiteral("Conductivity vs temperature"); }
    bool hasData() const override { return !data_.isEmpty(); }
    void clearData() override {
        table_->clear();
        data_.clear();
        errors_.clear();
        recompute();
    }
    QStringList takes() const override { return {QStringLiteral("eis")}; }
    QVector<FileCheck> filesToCheck() const override {
        QVector<FileCheck> files;
        for (const auto &d : data_)
            files << FileCheck{d.meta.path, takes(), QStringLiteral("an impedance spectrum")};
        return files;
    }
    bool usesTemperatureOf(const QString &path) const override {
        for (int k = 0; k < data_.size(); ++k)
            if (data_[k].meta.path == path) return sourceOf(k) != QLatin1String("entered");
        return false;
    }
    QVector<FileSlot *> slots_() const override { return {}; }
    void openFiles(const QStringList &files) override {
        errors_.clear();
        for (const QString &f : files) {
            try {
                const EisData e = loadImpedance(f);
                data_ << e;
                const double t = temperatureOf(e.meta);
                table_->addRow(f, textOf(data_.last().meta, t));
            } catch (const LoadError &e) {
                errors_ << e.message();
            }
        }
        recompute();
    }
    QStringList inputs() const override {
        QStringList l;
        for (int k = 0; k < data_.size(); ++k) l << QStringLiteral("%1: %2 °C").arg(data_[k].meta.path).arg(fmt(tempOf(k), 4));
        l << QStringLiteral("Thickness %1 µm; area %2 cm²; cell constant %3 1/cm%4").arg(thick_->value()).arg(area_->value()).arg(k_->value())
                 .arg(bulk_->isChecked() ? QStringLiteral("; bulk arc") : QString());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Add spectra at several temperatures");
        View ar = view(QStringLiteral("Arrhenius"), QStringLiteral("1000/T (1/K)"), QStringLiteral("σ (S/cm)"), empty, false, true);
        View ny = view(QStringLiteral("Spectra"), QStringLiteral("Z' (Ω)"), QStringLiteral("−Z'' (Ω)"), empty);
        ny.equal = true;
        View tab = tableView(QStringLiteral("Values"), {QStringLiteral("File"), QStringLiteral("T (°C)"), QStringLiteral("Temperature is"), QStringLiteral("R (Ω)"),
                                                              QStringLiteral("σ (mS/cm)")},
                             empty);
        if (data_.isEmpty()) return {ar, ny, tab};
        double rmax = 0;
        for (int k = 0; k < data_.size(); ++k) {
            Plot::Series s = series(kPalette[k % kPalette.size()], false, true, QStringLiteral("%1 °C").arg(fmt(tempOf(k), 3)));
            s.size = 2.5;
            for (const cplx &z : data_[k].s.z) s.pts << QPointF(z.real(), -z.imag());
            ny.series << s;
            if (k < d_.r.size() && std::isfinite(d_.r[k])) rmax = std::max(rmax, d_.r[k]);
        }
        if (rmax > 0) ny.xMax = rmax * 3;
        Plot::Series pts = series(cData, false, true, QStringLiteral("Measured"));
        double xlo = INFINITY, xhi = -INFINITY;
        for (int k = 0; k < d_.tK.size(); ++k) {
            tab.tableRows << QStringList{QFileInfo(data_[k].meta.path).fileName(), sourceOf(k) == QLatin1String("entered") ? fmt(tempOf(k), 4) : textOf(data_[k].meta, tempOf(k)), sourceOf(k), fmt(d_.r[k], 4), d_.relative ? QStringLiteral("—") : fmt(d_.sigma[k] * 1e3, 4)};
            if (!d_.used.value(k)) continue;
            const double x = 1000 / d_.tK[k];
            pts.pts << QPointF(x, d_.sigma[k]);
            xlo = std::min(xlo, x), xhi = std::max(xhi, x);
        }
        ar.series << pts;
        if (d_.relative) ar.yLabel = QStringLiteral("1/R (S)");
        if (std::isfinite(d_.ea) && xhi > xlo) {
            Plot::Series a = series(cFit, true, false, QStringLiteral("Arrhenius, Ea = %1 kJ/mol").arg(d_.ea, 0, 'f', 1));
            Plot::Series v = series(cSecond, true, false, QStringLiteral("VTF, T₀ = %1 K").arg(d_.vT0, 0, 'f', 0));
            for (int j = 0; j <= 50; ++j) {
                const double x = xlo + (xhi - xlo) * j / 50, T = 1000 / x;
                a.pts << QPointF(x, std::exp(d_.lnA - d_.ea * 1e3 / (8.314462618 * T)));
                if (d_.vtf) v.pts << QPointF(x, d_.vA / std::sqrt(T) * std::exp(-d_.vB / (T - d_.vT0)));
            }
            ar.series << a;
            if (d_.vtf) ar.series << v;
        }
        return {ar, ny, tab};
    }

protected:
    QString firstFile() const override { return data_.isEmpty() ? QString() : data_.first().meta.path; }
    // °C as everywhere else: measured to 0.1, set as it was typed
    static QString textOf(const Meta &m, double celsius) {
        if (!std::isfinite(celsius)) return {};
        const auto s = cellTemperature(m).source;
        return s == CellTemperature::Cell || s == CellTemperature::Room ? QString::number(celsius, 'f', 1) : QString::number(celsius, 'g', 5);
    }
    QString sourceOf(int k) const {
        const CellTemperature c = cellTemperature(data_[k].meta);   // (a typed value is not measured, however close)
        return std::isfinite(table_->value(k)) || c.source == CellTemperature::None ? QStringLiteral("entered") : c.text();
    }
    double tempOf(int k) const {
        const double v = table_->value(k);
        return std::isfinite(v) ? v : temperatureOf(data_[k].meta);
    }
    void compute() override {
        d_ = ArrheniusDetail{};
        for (const QString &e : errors_) result_.findings << stop(e);
        if (data_.isEmpty()) return;
        ArrheniusInput in;
        in.spectra = data_;
        for (int k = 0; k < data_.size(); ++k) in.tempC << table_->value(k);   // (NaN: the file's own)
        in.thicknessCm = thick_->value() > 0 ? thick_->value() * 1e-4 : kNaN;
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.cellConstantPerCm = k_->value();
        in.bulkArc = bulk_->isChecked();
        const Findings before = result_.findings;
        result_ = conductivityTemperature(in, &d_);
        result_.findings = before + result_.findings;
    }

private:
    FileTable *table_;
    QDoubleSpinBox *thick_, *area_, *k_;
    QCheckBox *bulk_;
    QVector<EisData> data_;
    QStringList errors_;
    ArrheniusDetail d_;
};

}  // namespace

QVector<Page *> makeExtraPages(QWidget *parent) {
    return {new DrtPage(parent),   new CdlPage(parent),  new EtPage(parent),        new AnsonPage(parent),
            new PulsePage(parent), new GittPage(parent), new ArrheniusPage(parent)};
}
