// The corrosion and electrode-kinetics pages (see core/corrosion.h).
#include "app/exportquestion.h"
#include "app/corrosionpages.h"

#include "core/corrosion.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

using namespace echem;

namespace {
const QColor cData(31, 102, 180), cFit(220, 110, 20), cSecond(40, 150, 90), cRef(150, 150, 150), cBad(190, 40, 40);
const QVector<QColor> palette6 = {QColor(31, 102, 180), QColor(220, 110, 20), QColor(40, 150, 90),
                                  QColor(160, 60, 160), QColor(190, 40, 40), QColor(90, 90, 90)};

struct Scale {
    double f;
    QString unit;
};
Scale currentScale(double imax) {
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
    l->addWidget(a, 1);
    l->addWidget(b, 1);
    return w;
}

Plot::Series series(const QColor &c, bool line, bool markers, const QString &label) {
    Plot::Series s;
    s.color = c;
    s.line = line;
    s.markers = markers;
    s.label = label;
    return s;
}

// the metal for a corrosion rate: the list, "none", or "other" with EW and density typed in
class MetalChoice {
public:
    MetalChoice(Page *page, const QString &key) {
        combo = new QComboBox(page);
        combo->addItem(QStringLiteral("— (no corrosion rate)"));
        for (const Metal &m : metals()) combo->addItem(m.name);
        combo->addItem(QStringLiteral("Other (enter EW and density)"));
        combo->setCurrentIndex(std::clamp(QSettings().value(key, 1).toInt(), 0, combo->count() - 1));
        ew = new QDoubleSpinBox(page);
        ew->setRange(1, 300);
        ew->setDecimals(2);
        ew->setPrefix(QStringLiteral("EW "));
        ew->setSuffix(QStringLiteral(" g"));
        ew->setValue(QSettings().value(key + "EW", 27.92).toDouble());
        rho = new QDoubleSpinBox(page);
        rho->setRange(0.5, 25);
        rho->setDecimals(3);
        rho->setPrefix(QStringLiteral("ρ "));
        rho->setSuffix(QStringLiteral(" g/cm³"));
        rho->setValue(QSettings().value(key + "Rho", 7.86).toDouble());
        ew->setProperty("command", QStringLiteral("equivalent-weight"));
        rho->setProperty("command", QStringLiteral("density"));
        for (QDoubleSpinBox *b : {ew, rho}) b->setKeyboardTracking(false);
        QObject::connect(combo, &QComboBox::currentIndexChanged, page, [page, key](int i) {
            QSettings().setValue(key, i);
            page->recompute();
        });
        QObject::connect(ew, &QDoubleSpinBox::valueChanged, page, [page, key](double v) {
            QSettings().setValue(key + "EW", v);
            page->recompute();
        });
        QObject::connect(rho, &QDoubleSpinBox::valueChanged, page, [page, key](double v) {
            QSettings().setValue(key + "Rho", v);
            page->recompute();
        });
        other = pairOf(ew, rho);
    }
    bool isOther() const { return combo->currentIndex() == combo->count() - 1; }
    void get(double *e, double *d) const {
        const int i = combo->currentIndex();
        const QVector<Metal> ms = metals();
        if (i >= 1 && i <= ms.size()) *e = ms[i - 1].ew, *d = ms[i - 1].density;
        else if (isOther()) *e = ew->value(), *d = rho->value();
        else *e = *d = kNaN;
    }
    QString text() const { return isOther() ? QStringLiteral("EW %1 g, ρ %2 g/cm³").arg(ew->value()).arg(rho->value()) : combo->currentText(); }
    QComboBox *combo;
    QDoubleSpinBox *ew, *rho;
    QWidget *other;
};

// a list of files with one editable number each (rpm), Add and Remove
class FileList : public QWidget {
public:
    FileList(Page *page, const QString &addText, const QString &numberHeader, bool impedance)
        : QWidget(page), page_(page), impedance_(impedance) {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(0, 0, 0, 0);
        table = new QTableWidget(0, numberHeader.isEmpty() ? 1 : 2, this);
        QStringList heads{QStringLiteral("File")};
        if (!numberHeader.isEmpty()) heads << numberHeader;
        table->setHorizontalHeaderLabels(heads);
        table->setTextElideMode(Qt::ElideMiddle);
        table->verticalHeader()->hide();
        table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        if (!numberHeader.isEmpty()) table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setMinimumHeight(90);
        table->setMaximumHeight(140);
        v->addWidget(table);
        auto *b = new QHBoxLayout;
        auto *add = new QPushButton(addText, this);
        remove = new QPushButton(QStringLiteral("Remove"), this);
        remove->setEnabled(false);
        b->addWidget(add);
        b->addWidget(remove);
        b->addStretch(1);
        v->addLayout(b);
        connect(add, &QPushButton::clicked, this, [this] {
            QSettings s;
            const QStringList ps = QFileDialog::getOpenFileNames(this, QStringLiteral("Add files"), s.value("lastDir").toString(),
                                                                 QStringLiteral("Data (*.DTA *.dta *.csv *.CSV *.txt);;All files (*)"));
            if (ps.isEmpty()) return;
            s.setValue("lastDir", QFileInfo(ps.first()).absolutePath());
            page_->openFiles(ps);
        });
        connect(remove, &QPushButton::clicked, this, [this] {
            QList<int> rows;
            for (const QModelIndex &i : table->selectionModel()->selectedRows()) rows << i.row();
            std::sort(rows.begin(), rows.end(), std::greater<int>());
            for (int r : rows) {
                table->removeRow(r);
                paths.removeAt(r);
                curves.removeAt(r);
                spectra.removeAt(r);
            }
            page_->recompute();
        });
        connect(table, &QTableWidget::itemSelectionChanged, this, [this] { remove->setEnabled(!table->selectedItems().isEmpty()); });
        connect(table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *it) {
            if (it->column() == 1 && !filling_) page_->recompute();
        });
    }
    // adds a file; false with *err on a load error
    bool add(const QString &path, QString *err) {
        try {
            if (impedance_) {
                spectra << loadImpedance(path);
                curves << Curve{};
            } else {
                askAboutExports(table->window(), {path});
                curves << loadCurve(path);
                spectra << EisData{};
            }
        } catch (const LoadError &e) {
            *err = e.message();
            return false;
        }
        paths << path;
        filling_ = true;
        const int r = table->rowCount();
        table->insertRow(r);
        auto *name = new QTableWidgetItem(QFileInfo(path).fileName());
        name->setFlags(name->flags() & ~Qt::ItemIsEditable);
        name->setToolTip(path);
        table->setItem(r, 0, name);
        if (table->columnCount() > 1) {
            const double rpm = rotationOf(curves.last());
            table->setItem(r, 1, new QTableWidgetItem(std::isfinite(rpm) ? QString::number(rpm) : QString()));
        }
        filling_ = false;
        return true;
    }
    double number(int r) const {
        bool ok = false;
        const double x = table->item(r, 1) ? table->item(r, 1)->text().toDouble(&ok) : 0;
        return ok ? x : kNaN;
    }
    void clear() {
        table->setRowCount(0);
        paths.clear();
        curves.clear();
        spectra.clear();
    }
    QTableWidget *table;
    QPushButton *remove;
    QStringList paths;
    QVector<Curve> curves;
    QVector<EisData> spectra;

private:
    Page *page_;
    bool impedance_;
    bool filling_ = false;
};

// ------------------------------------------------------------------ corrosion

class CorrosionPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("corrosion"); }
    bool comparable() const override { return false; }   // the main value depends on the measurement
    explicit CorrosionPage(QWidget *p) : Page(p) {
        sampleStep();
        slot_ = new FileSlot(FileSlot::Curve, this);
        slot_->setFamilies({QStringLiteral("corrosion"), QStringLiteral("lsv"), QStringLiteral("ocp")},
                           QStringLiteral("a polarisation or potential record"));
        step(QStringLiteral("Polarisation or potential file"), slot_);
        mode_ = new QComboBox(this);
        for (PolKind k : {PolKind::Tafel, PolKind::Lpr, PolKind::Cyclic, PolKind::Ocp}) mode_->addItem(polKindName(k), int(k));
        step(QStringLiteral("Measurement"), mode_);
        area_ = number("corr/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("Area from file"));
        ru_ = number("corr/ru", 0, 0, 1e6, 2, QStringLiteral(" Ω"), QStringLiteral("Ru — (none)"));
        ru_->setToolTip(QStringLiteral("Cell resistance: the high-frequency intercept of an impedance spectrum of the same cell"));
        areaRow_ = pairOf(area_, ru_);
        step(QStringLiteral("Area, cell resistance"), areaRow_, {"electrode-area", "cell-resistance"});
        ba_ = number("corr/ba", 0, 0, 1000, 0, QStringLiteral(" mV/dec"), QStringLiteral("βa —"));
        bc_ = number("corr/bc", 0, 0, 10000, 0, QStringLiteral(" mV/dec"), QStringLiteral("βc ∞"));
        ba_->setToolTip(QStringLiteral("Anodic Tafel slope (from a Tafel scan of a twin sample)"));
        bc_->setToolTip(QStringLiteral("Cathodic Tafel slope; leave at ∞ for a diffusion-limited cathode"));
        b_ = number("corr/b", 0, 0, 500, 1, QStringLiteral(" mV"), QStringLiteral("B —"));
        b_->setToolTip(QStringLiteral("Stern–Geary B, used when the Tafel slopes are not given"));
        slopes_ = pairOf(ba_, bc_);
        slopes_->layout()->addWidget(b_);
        step(QStringLiteral("βa, βc or B"), slopes_, {"beta-anodic", "beta-cathodic", "stern-geary-b"});
        metal_ = new MetalChoice(this, QStringLiteral("corr/metal"));
        step(QStringLiteral("Metal"), metal_->combo);
        form_->addRow(QString(), metal_->other);
        thr_ = number("corr/thr", 100, 1, 10000, 0, QStringLiteral(" µA/cm²"));
        step(QStringLiteral("Breakdown at"), thr_);
        note_ = new QLabel(this);
        note_->setWordWrap(true);
        note_->setForegroundRole(QPalette::PlaceholderText);
        form_->addRow(note_);
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            error_.clear();
            loaded_ = false;
            try {
                c_ = loadPolarisation(path);
                loaded_ = true;
                QSignalBlocker block(mode_);
                mode_->setCurrentIndex(std::max(0, mode_->findData(int(polKindOf(c_)))));
            } catch (const LoadError &e) {
                error_ = e.message();
            }
            showRows();
            recompute();
        });
        connect(mode_, &QComboBox::currentIndexChanged, this, [this] {
            showRows();
            recompute();
        });
        connect(metal_->combo, &QComboBox::currentIndexChanged, this, [this] { showRows(); });
        showRows();
    }
    QString title() const override { return QStringLiteral("Corrosion"); }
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
        QStringList l{QStringLiteral("%1: %2").arg(mode_->currentText(), slot_->path())};
        if (kind() != PolKind::Ocp) l << QStringLiteral("Area: %1 cm²").arg(kind() == PolKind::Tafel ? tafelD_.area : kind() == PolKind::Lpr ? lprD_.area : cycD_.area);
        if (kind() == PolKind::Tafel || kind() == PolKind::Lpr)
            l << QStringLiteral("Cell resistance: %1 Ω; metal: %2").arg(ru_->value()).arg(metal_->text());
        if (kind() == PolKind::Lpr)
            l << QStringLiteral("βa %1, βc %2 mV/decade; B %3 mV").arg(ba_->value()).arg(bc_->value() > 0 ? QString::number(bc_->value()) : QStringLiteral("∞")).arg(b_->value());
        if (kind() == PolKind::Cyclic) l << QStringLiteral("Breakdown threshold: %1 µA/cm²").arg(thr_->value());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Open a Tafel, polarisation resistance, cyclic polarisation or open-circuit file");
        switch (kind()) {
        case PolKind::Ocp: return ocpViews(empty);
        case PolKind::Lpr: return lprViews(empty);
        case PolKind::Cyclic: return cycViews(empty);
        default: return tafelViews(empty);
        }
    }

protected:
    void compute() override {
        tafelD_ = TafelDetail{};
        lprD_ = LprDetail{};
        cycD_ = CycPolDetail{};
        ocpD_ = OcpDetail{};
        if (!loaded_) {
            if (!slot_->path().isEmpty()) result_.findings << Finding{Finding::Stop, error_, {}};
            return;
        }
        const double area = area_->value() > 0 ? area_->value() : kNaN;
        double ew = kNaN, rho = kNaN;
        metal_->get(&ew, &rho);
        const PolKind file = polKindOf(c_);
        if (file != kind() && file != PolKind::Unknown)
            result_.findings << Finding{Finding::Note,
                                        QStringLiteral("The file looks like a %1 measurement; it is analysed as %2.").arg(polKindName(file).toLower(), mode_->currentText().toLower()),
                                        QStringLiteral("Choose the measurement the file holds.")};
        switch (kind()) {
        case PolKind::Tafel: {
            const Result r = tafel(TafelInput{c_, area, ru_->value(), ew, rho}, &tafelD_);
            result_.findings << r.findings;
            result_.values = r.values;
            break;
        }
        case PolKind::Lpr: {
            LprInput in;
            in.curve = c_;
            in.areaCm2 = area;
            in.ruOhm = ru_->value();
            in.ba = ba_->value() > 0 ? ba_->value() * 1e-3 : kNaN;
            in.bc = bc_->value() > 0 ? bc_->value() * 1e-3 : INFINITY;
            in.bV = b_->value() > 0 ? b_->value() * 1e-3 : kNaN;
            in.ew = ew;
            in.density = rho;
            const Result r = polarisationResistance(in, &lprD_);
            result_.findings << r.findings;
            result_.values = r.values;
            break;
        }
        case PolKind::Cyclic: {
            const Result r = cyclicPolarisation({c_, area, thr_->value() * 1e-6}, &cycD_);
            result_.findings << r.findings;
            result_.values = r.values;
            break;
        }
        case PolKind::Ocp:
        case PolKind::Unknown: {
            const Result r = openCircuit(c_, &ocpD_);
            result_.findings << r.findings;
            result_.values = r.values;
            break;
        }
        }
    }

private:
    PolKind kind() const { return PolKind(mode_->currentData().toInt()); }
    void showRows() {
        const PolKind k = kind();
        const bool tl = k == PolKind::Tafel || k == PolKind::Lpr;
        form_->setRowVisible(areaRow_, k != PolKind::Ocp);
        ru_->setVisible(tl);
        form_->setRowVisible(slopes_, k == PolKind::Lpr);
        form_->setRowVisible(metal_->combo, tl);
        form_->setRowVisible(metal_->other, tl && metal_->isOther());
        form_->setRowVisible(thr_, k == PolKind::Cyclic);
        // the steps numbered as they are shown
        int n = 0;
        for (int r = 0; r < form_->rowCount(); ++r) {
            QLayoutItem *li = form_->itemAt(r, QFormLayout::LabelRole);
            auto *lab = li ? qobject_cast<QLabel *>(li->widget()) : nullptr;
            QLayoutItem *fi = form_->itemAt(r, QFormLayout::FieldRole);
            if (!lab || !fi || !fi->widget() || lab->text().isEmpty() || !lab->text().at(0).isDigit()) continue;
            const QString rest = lab->text().section(QStringLiteral(". "), 1);
            if (form_->isRowVisible(r)) lab->setText(QStringLiteral("%1. %2").arg(++n).arg(rest));
        }
        const char *notes[] = {"A slow scan of ±250 mV around Eoc (TAFEL, POTENTIODYNAMIC). Both branches are fitted near Ecorr and "
                               "Tafel lines are found on each.",
                               "A scan of ±10–30 mV around Eoc (POLRES, ASTM G59). Rp from the slope at zero current; icorr needs B.",
                               "Up from Eoc until the current is large, then back (CYCPOL, ASTM G61): breakdown and repassivation "
                               "potentials, passive current.",
                               "The open-circuit potential against time (CORPOT): final value, drift and whether it has settled."};
        note_->setText(QString::fromUtf8(notes[std::max(0, mode_->currentIndex())]));
    }
    QVector<View> tafelViews(const QString &empty) const {
        View tv{QStringLiteral("Tafel plot"), {}, QStringLiteral("|Current density| (A/cm²)"), QStringLiteral("Potential (V vs. the reference used)"), true, false, false, empty};
        View lin{QStringLiteral("Curve"), {}, QStringLiteral("Potential (V vs. the reference used)"), QStringLiteral("Current density (A/cm²)"), false, false, false, empty};
        if (!loaded_ || tafelD_.e.isEmpty()) return {tv, lin};
        const TafelDetail &d = tafelD_;
        double jmax = 0;
        for (double j : d.j) jmax = std::max(jmax, std::abs(j));
        const Scale js = currentScale(jmax);
        tv.xLabel = QStringLiteral("|Current density| (%1/cm²)").arg(js.unit);
        lin.yLabel = QStringLiteral("Current density (%1/cm²)").arg(js.unit);
        tv.yLabel = QStringLiteral("Potential%1 (V)").arg(d.maxIrDrop > 0 ? QStringLiteral(", iR-corrected") : QString());
        Plot::Series m = series(cData, false, true, QStringLiteral("Measured")), ml = series(cData, true, false, QString());
        m.size = 2;
        // the log axis: from a twentieth of icorr (the points at Ecorr itself go to zero)
        const double ic0 = d.bvOk ? d.icorr : std::isfinite(d.icorrT) ? d.icorrT : jmax * 1e-5;
        const double cut = std::max(ic0 / 20, jmax * 1e-7);
        for (int k = 0; k < d.e.size(); ++k) {
            if (std::abs(d.j[k]) >= cut) m.pts << QPointF(std::abs(d.j[k]) * js.f, d.e[k]);
            ml.pts << QPointF(d.e[k], d.j[k] * js.f);
        }
        tv.series << m;
        lin.series << ml;
        if (d.bvOk) {
            Plot::Series f = series(cFit, true, false, QStringLiteral("Butler–Volmer fit")), fl = f;
            const bool lim = std::isinf(d.bc);
            for (int k = 0; k <= 300; ++k) {
                const double e = d.ecorr - d.window + 2 * d.window * k / 300.0, eta = e - d.ecorr;
                const double j = lim ? d.icorr * (std::pow(10, eta / d.ba) - 1) : d.icorr * (std::pow(10, eta / d.ba) - std::pow(10, -eta / d.bc));
                if (std::abs(j) >= cut) f.pts << QPointF(std::abs(j) * js.f, e);
                fl.pts << QPointF(e, j * js.f);
            }
            tv.series << f;
            lin.series << fl;
        }
        for (const TafelLine *t : {&d.anodic, &d.cathodic}) {
            if (!t->ok) continue;
            const double e0 = std::isfinite(d.ecorrT) ? d.ecorrT : d.ecorr0, e1 = t == &d.anodic ? std::max(d.e[t->first], d.e[t->last]) : std::min(d.e[t->first], d.e[t->last]);
            Plot::Series l = series(cSecond, true, false, t == &d.anodic ? QStringLiteral("Tafel lines") : QString());
            for (double e : {e0, e1}) l.pts << QPointF(std::pow(10, t->a + t->b * e) * js.f, e);
            tv.series << l;
        }
        if (result_.reportable()) {
            Plot::Series pt = series(cBad, false, true, QStringLiteral("icorr, Ecorr"));
            pt.ring = true;
            pt.size = 6;
            const double ic = d.bvOk ? d.icorr : d.icorrT, ec = d.bvOk ? d.ecorr : d.ecorrT;
            pt.pts << QPointF(ic * js.f, ec);
            tv.series << pt;
        }
        return {tv, lin};
    }
    QVector<View> lprViews(const QString &empty) const {
        View nv{QStringLiteral("Near Ecorr"), {}, QStringLiteral("Current density (A/cm²)"), QStringLiteral("Potential (V vs. the reference used)"), false, false, false, empty};
        View lin{QStringLiteral("Curve"), {}, QStringLiteral("Potential (V vs. the reference used)"), QStringLiteral("Current density (A/cm²)"), false, false, false, empty};
        if (!loaded_ || lprD_.e.isEmpty()) return {nv, lin};
        const LprDetail &d = lprD_;
        double jmax = 0;
        for (double j : d.j) jmax = std::max(jmax, std::abs(j));
        const Scale js = currentScale(jmax);
        nv.xLabel = QStringLiteral("Current density (%1/cm²)").arg(js.unit);
        lin.yLabel = nv.xLabel;
        Plot::Series m = series(cData, false, true, QStringLiteral("Measured")), ml = series(cData, true, false, QString());
        m.size = 2;
        for (int k = 0; k < d.e.size(); ++k) {
            m.pts << QPointF(d.j[k] * js.f, d.e[k] - d.j[k] * ru_->value() * d.area);
            m.faded << (std::abs(d.e[k] - d.ecorr) > 0.01);
            ml.pts << QPointF(d.e[k], d.j[k] * js.f);
        }
        nv.series << m;
        lin.series << ml;
        if (std::isfinite(d.rp)) {
            double jlo = INFINITY, jhi = -INFINITY;
            for (int k = 0; k < d.e.size(); ++k)
                if (std::abs(d.e[k] - d.ecorr) <= 0.01) jlo = std::min(jlo, d.j[k]), jhi = std::max(jhi, d.j[k]);
            Plot::Series f = series(cFit, true, false, QStringLiteral("Rp at i = 0: %1 Ω·cm²").arg(fmt(d.rp)));
            for (double j : {jlo, jhi}) f.pts << QPointF(j * js.f, d.ecorr + d.rp * j);
            nv.series << f;
        }
        return {nv, lin};
    }
    QVector<View> cycViews(const QString &empty) const {
        View pv{QStringLiteral("Polarisation curve"), {}, QStringLiteral("|Current density| (A/cm²)"), QStringLiteral("Potential (V vs. the reference used)"), true, false, false, empty};
        View lin{QStringLiteral("Current"), {}, QStringLiteral("Potential (V vs. the reference used)"), QStringLiteral("Current density (A/cm²)"), false, false, false, empty};
        if (!loaded_ || cycD_.e.isEmpty()) return {pv, lin};
        const CycPolDetail &d = cycD_;
        double jmax = 0;
        for (double j : d.j) jmax = std::max(jmax, std::abs(j));
        const Scale js = currentScale(jmax);
        pv.xLabel = QStringLiteral("|Current density| (%1/cm²)").arg(js.unit);
        lin.yLabel = QStringLiteral("Current density (%1/cm²)").arg(js.unit);
        Plot::Series fw = series(cData, true, false, QStringLiteral("Forward")), rv = series(cFit, true, false, QStringLiteral("Reverse"));
        Plot::Series fl = fw, rl = rv;
        for (int k = 0; k < d.e.size(); ++k) {
            Plot::Series &s = k <= d.apex ? fw : rv;
            Plot::Series &sl = k <= d.apex ? fl : rl;
            if (std::abs(d.j[k]) >= jmax * 1e-6) s.pts << QPointF(std::abs(d.j[k]) * js.f, d.e[k]);
            sl.pts << QPointF(d.e[k], d.j[k] * js.f);
        }
        pv.series << fw << rv;
        lin.series << fl << rl;
        double jlo = INFINITY;
        for (double j : d.j)
            if (std::abs(j) >= jmax * 1e-6) jlo = std::min(jlo, std::abs(j));
        auto hline = [&](double e, const QColor &c, const QString &label) {
            Plot::Series s = series(c, true, false, label);
            s.pts << QPointF(jlo * js.f, e) << QPointF(jmax * js.f, e);
            pv.series << s;
        };
        if (std::isfinite(d.ebreak)) hline(d.ebreak, cBad, QStringLiteral("Eb %1 V").arg(d.ebreak, 0, 'f', 3));
        if (std::isfinite(d.erp)) hline(d.erp, cSecond, QStringLiteral("Erp %1 V").arg(d.erp, 0, 'f', 3));
        if (d.passive) {
            Plot::Series s = series(cRef, true, false, QStringLiteral("Passive current"));
            s.pts << QPointF(d.ipass * js.f, d.passiveFrom) << QPointF(d.ipass * js.f, d.passiveTo);
            pv.series << s;
        }
        return {pv, lin};
    }
    QVector<View> ocpViews(const QString &empty) const {
        View v{QStringLiteral("Potential"), {}, QStringLiteral("Time (min)"), QStringLiteral("Potential (V vs. the reference used)"), false, false, false, empty};
        if (!loaded_ || c_.t.isEmpty()) return {v};
        const double t0 = c_.t.first();
        Plot::Series m = series(cData, true, c_.t.size() < 300, QStringLiteral("Measured"));
        for (int k = 0; k < c_.t.size(); ++k) m.pts << QPointF((c_.t[k] - t0) / 60, c_.v[k]);
        v.series << m;
        const OcpDetail &d = ocpD_;
        if (std::isfinite(d.eFinal)) {
            const int n = int(c_.t.size()), tail = std::max(10, n / 10);
            Plot::Series f = series(cSecond, true, false, QStringLiteral("End value"));
            f.pts << QPointF((c_.t[n - tail] - t0) / 60, d.eFinal) << QPointF((c_.t[n - 1] - t0) / 60, d.eFinal);
            v.series << f;
        }
        if (std::isfinite(d.einf)) {
            // E∞ dashed in grey as a reference line over the record
            Plot::Series f = series(cRef, true, false, QStringLiteral("E∞ (extrapolated)"));
            f.pts << QPointF(0, d.einf) << QPointF((c_.t.last() - t0) / 60, d.einf);
            v.series << f;
        }
        return {v};
    }
    FileSlot *slot_;
    QComboBox *mode_;
    QDoubleSpinBox *area_, *ru_, *ba_, *bc_, *b_, *thr_;
    QWidget *slopes_, *areaRow_;
    MetalChoice *metal_;
    QLabel *note_;
    Curve c_;
    bool loaded_ = false;
    TafelDetail tafelD_;
    LprDetail lprD_;
    CycPolDetail cycD_;
    OcpDetail ocpD_;
};

// ------------------------------------------------------------------ rotating disc

class RdePage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("rde"); }
    bool comparable() const override { return false; }
    explicit RdePage(QWidget *p) : Page(p) {
        sampleStep();
        files_ = new FileList(this, QStringLiteral("Add sweeps…"), QStringLiteral("rpm"), false);
        connect(files_->remove, &QPushButton::clicked, this, [this] { errors_.clear(); recompute(); });
        step(QStringLiteral("Sweeps, one per rotation rate"), files_);
        area_ = number("rde/area", 0, 0, 100, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Disc area"), area_);
        n_ = new QSpinBox(this);
        n_->setRange(0, 8);
        n_->setSpecialValueText(QStringLiteral("n —"));
        n_->setPrefix(QStringLiteral("n = "));
        n_->setValue(QSettings().value("rde/n", 1).toInt());
        conc_ = number("rde/conc", 1, 0, 10000, 3, QStringLiteral(" mM"), QStringLiteral("—"));
        step(QStringLiteral("Electrons, concentration"), pairOf(n_, conc_), {"electrons", "concentration"});
        nu_ = number("rde/nu", 0.01, 0.001, 1, 4, QStringLiteral(" cm²/s"));
        nu_->setToolTip(QStringLiteral("Kinematic viscosity: water 0.010 cm²/s at 20 °C"));
        diff_ = number("rde/d", 0, 0, 1e-3, 8, QStringLiteral(" cm²/s"), QStringLiteral("D unknown"));
        diff_->setToolTip(QStringLiteral("A known diffusion coefficient gives n instead of D"));
        step(QStringLiteral("Viscosity ν, known D"), pairOf(nu_, diff_), {"viscosity", "diffusion-coefficient"});
        pot_ = number("rde/pot", -5, -5, 5, 3, QStringLiteral(" V"), QStringLiteral("Automatic"));
        klPot_ = number("rde/klpot", -5, -5, 5, 3, QStringLiteral(" V"), QStringLiteral("Automatic"));
        step(QStringLiteral("Potentials: plateau, K–L"), pairOf(pot_, klPot_), {"plateau-potential", "koutecky-levich-potential"});
        note(QStringLiteral("Linear sweeps at several rotation rates (rpm from the file or its name, else type it). Levich gives D (or n); "
                            "Koutecký–Levich at the foot of the wave gives the kinetic current."));
        connect(n_, &QSpinBox::valueChanged, this, [this](int v) {
            QSettings().setValue("rde/n", v);
            recompute();
        });
    }
    QString title() const override { return QStringLiteral("Rotating disc"); }
    bool hasData() const override { return !files_->paths.isEmpty(); }
    void clearData() override {
        files_->clear();
        errors_.clear();
        recompute();
    }
    QString firstFile() const override { return files_->paths.value(0); }
    QStringList takes() const override { return {QStringLiteral("lsv")}; }
    QVector<FileCheck> filesToCheck() const override {
        QVector<FileCheck> files;
        for (const auto &path : files_->paths)
            files << FileCheck{path, takes(), QStringLiteral("a linear sweep")};
        return files;
    }
    QVector<FileSlot *> slots_() const override { return {}; }
    void openFiles(const QStringList &files) override {
        errors_.clear();
        for (const QString &f : files) {
            QString err;
            if (!files_->add(f, &err)) errors_ << err;
        }
        recompute();
    }
    QStringList inputs() const override {
        QStringList l;
        for (int r = 0; r < files_->paths.size(); ++r) l << QStringLiteral("%1 rpm: %2").arg(fmt(files_->number(r), 5), files_->paths[r]);
        l << QStringLiteral("Area %1 cm²; n = %2; %3 mM; ν %4 cm²/s").arg(fmt(d_.area)).arg(n_->value()).arg(conc_->value()).arg(nu_->value());
        if (diff_->value() > 0) l << QStringLiteral("D = %1 cm²/s").arg(diff_->value());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Add linear sweeps at several rotation rates");
        View sw{QStringLiteral("Sweeps"), {}, QStringLiteral("Potential (V vs. the reference used)"), QStringLiteral("Current"), false, false, false, empty};
        View lev{QStringLiteral("Levich"), {}, QStringLiteral("ω^½ (rad^½ s^-½)"), QStringLiteral("Limiting current"), false, false, false,
                 QStringLiteral("Needs two or more rotation rates")};
        View kl{QStringLiteral("Koutecký–Levich"), {}, QStringLiteral("ω^-½ (s^½ rad^-½)"), QStringLiteral("1/I"), false, false, false,
                QStringLiteral("Needs two or more rotation rates")};
        View tab{QStringLiteral("Rates"), {}, {}, {}, false, false, false, empty};
        tab.tableHeaders = {QStringLiteral("rpm"), QStringLiteral("ω^½"), QStringLiteral("I at plateau (A)"), QStringLiteral("I at K–L potential (A)")};
        if (files_->curves.isEmpty()) return {sw, lev, kl, tab};
        double imax = 0;
        for (const Curve &c : files_->curves)
            for (double i : c.i) imax = std::max(imax, std::abs(i));
        const Scale is = currentScale(imax);
        sw.yLabel = QStringLiteral("Current (%1)").arg(is.unit);
        lev.yLabel = QStringLiteral("Limiting current (%1)").arg(is.unit);
        kl.yLabel = QStringLiteral("1/I (1/%1)").arg(is.unit);
        for (int k = 0; k < files_->curves.size(); ++k) {
            const Curve &c = files_->curves[k];
            Plot::Series s = series(palette6[k % palette6.size()], true, false, QStringLiteral("%1 rpm").arg(fmt(files_->number(k), 5)));
            for (int q = 0; q < c.v.size(); ++q) s.pts << QPointF(c.v[q], c.i[q] * is.f);
            sw.series << s;
        }
        const RdeDetail &d = d_;
        auto vline = [&](double e, const QColor &col, const QString &label) {
            if (!std::isfinite(e)) return;
            Plot::Series s = series(col, true, false, label);
            s.pts << QPointF(e, -imax * is.f) << QPointF(e, imax * is.f);
            sw.series << s;
        };
        vline(d.potential, cRef, QStringLiteral("Plateau"));
        vline(d.klPotential, cBad, QStringLiteral("K–L"));
        if (d.rpm.isEmpty()) return {sw, lev, kl, tab};
        Plot::Series lp = series(cData, false, true, QStringLiteral("Measured")), kp = lp;
        double xmax = 0, kxmax = 0;
        for (int k = 0; k < d.rpm.size(); ++k) {
            lp.pts << QPointF(d.omegaHalf[k], d.iLim[k] * is.f);
            xmax = std::max(xmax, d.omegaHalf[k]);
            if (d.iKl[k] > 0) {
                kp.pts << QPointF(1 / d.omegaHalf[k], 1 / (d.iKl[k] * is.f));
                kxmax = std::max(kxmax, 1 / d.omegaHalf[k]);
            }
            tab.tableRows << QStringList{fmt(d.rpm[k], 5), fmt(d.omegaHalf[k], 4), fmt(d.iLim[k]), fmt(d.iKl[k])};
        }
        lev.series << lp;
        Plot::Series ll = series(cFit, true, false, QStringLiteral("Levich (through 0)"));
        ll.pts << QPointF(0, 0) << QPointF(xmax * 1.05, d.levSlope * xmax * 1.05 * is.f);
        lev.series << ll;
        kl.series << kp;
        if (std::isfinite(d.klSlope)) {
            Plot::Series kf = series(cFit, true, false, QStringLiteral("Straight line; intercept 1/ik"));
            kf.pts << QPointF(0, d.klIntercept / is.f) << QPointF(kxmax * 1.05, (d.klIntercept + d.klSlope * kxmax * 1.05) / is.f);
            kl.series << kf;
        }
        return {sw, lev, kl, tab};
    }

protected:
    void compute() override {
        d_ = RdeDetail{};
        for (const QString &e : errors_) result_.findings << Finding{Finding::Stop, e, {}};
        if (files_->curves.isEmpty()) return;
        RdeInput in;
        for (int k = 0; k < files_->curves.size(); ++k) in.curves << RdeCurve{files_->curves[k], files_->number(k)};
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.electrons = n_->value();
        in.concMolL = conc_->value() > 0 ? conc_->value() * 1e-3 : kNaN;
        in.nuCm2s = nu_->value();
        in.diffCm2s = diff_->value() > 0 ? diff_->value() : kNaN;
        in.potential = pot_->value() > -5 ? pot_->value() : kNaN;
        in.klPotential = klPot_->value() > -5 ? klPot_->value() : kNaN;
        const Result r = rotatingDisc(in, &d_);
        result_.findings << r.findings;
        result_.values = r.values;
    }

private:
    FileList *files_;
    QDoubleSpinBox *area_, *conc_, *nu_, *diff_, *pot_, *klPot_;
    QSpinBox *n_;
    QStringList errors_;
    RdeDetail d_;
};

// ------------------------------------------------------------------ Mott–Schottky

class MottSchottkyPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("mottschottky"); }
    explicit MottSchottkyPage(QWidget *p) : Page(p) {
        sampleStep();
        files_ = new FileList(this, QStringLiteral("Add files…"), QString(), true);
        connect(files_->remove, &QPushButton::clicked, this, [this] { errors_.clear(); recompute(); });
        step(QStringLiteral("Mott–Schottky file or spectra"), files_);
        area_ = number("ms/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Electrode area"), area_);
        eps_ = number("ms/eps", 0, 0, 10000, 1, QString(), QStringLiteral("— (no carrier density)"));
        eps_->setToolTip(QStringLiteral("Relative permittivity of the semiconductor"));
        step(QStringLiteral("Relative permittivity ε"), eps_);
        temp_ = number("ms/temp", 25, -40, 150, 1, QStringLiteral(" °C"));
        step(QStringLiteral("Temperature"), temp_);
        note(QStringLiteral("Impedance at one or more fixed frequencies over a range of DC potentials: one file (Gamry's Mott–Schottky) or "
                            "one spectrum per potential. C from the series RC: C = −1/(2πf·Z'')."));
    }
    QString title() const override { return QStringLiteral("Mott–Schottky"); }
    bool hasData() const override { return !files_->paths.isEmpty(); }
    void clearData() override {
        files_->clear();
        errors_.clear();
        recompute();
    }
    QString firstFile() const override { return files_->paths.value(0); }
    QStringList takes() const override { return {QStringLiteral("eis"), QStringLiteral("ms")}; }
    QVector<FileCheck> filesToCheck() const override {
        QVector<FileCheck> files;
        for (const auto &path : files_->paths)
            files << FileCheck{path, takes(), QStringLiteral("a spectrum or Mott–Schottky record")};
        return files;
    }
    QVector<FileSlot *> slots_() const override { return {}; }
    void openFiles(const QStringList &files) override {
        errors_.clear();
        for (const QString &f : files) {
            QString err;
            if (!files_->add(f, &err)) errors_ << err;
        }
        recompute();
    }
    QStringList inputs() const override {
        QStringList l = files_->paths;
        l << QStringLiteral("Area %1 cm²; ε %2; %3 °C").arg(d_.area).arg(eps_->value()).arg(temp_->value());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Open a Mott–Schottky file or spectra at several DC potentials");
        View ms{QStringLiteral("Mott–Schottky"), {}, QStringLiteral("Potential (V vs. the reference used)"), QStringLiteral("1/C² (cm⁴/F²)"), false, false, false, empty};
        View ph{QStringLiteral("Phase"), {}, QStringLiteral("Potential (V vs. the reference used)"), QStringLiteral("−Phase (°)"), false, false, false, empty};
        View tab{QStringLiteral("Frequencies"), {}, {}, {}, false, false, false, empty};
        tab.tableHeaders = {QStringLiteral("Frequency (Hz)"), QStringLiteral("Type"), QStringLiteral("Efb (V)"), QStringLiteral("N (cm⁻³)"),
                            QStringLiteral("r²"), QStringLiteral("Straight from (V)"), QStringLiteral("to (V)")};
        double ymax = 0;
        for (const MsSeries &s : d_.series)
            for (double y : s.invC2) ymax = std::max(ymax, y);
        const double exp = ymax > 0 ? std::floor(std::log10(ymax)) : 0, f = std::pow(10, -exp);
        if (ymax > 0) ms.yLabel = QStringLiteral("1/C² (10^%1 cm⁴/F²)").arg(exp);
        for (int k = 0; k < d_.series.size(); ++k) {
            const MsSeries &s = d_.series[k];
            const QColor col = palette6[k % palette6.size()];
            Plot::Series p = series(col, false, true, QStringLiteral("%1 Hz").arg(fmt(s.f))), q = series(col, true, true, QStringLiteral("%1 Hz").arg(fmt(s.f)));
            p.size = 3;
            q.size = 2;
            for (int i = 0; i < s.e.size(); ++i) {
                p.pts << QPointF(s.e[i], s.invC2[i] * f);
                p.faded << (s.first >= 0 && (i < s.first || i > s.last));
                q.pts << QPointF(s.e[i], s.phase[i]);
            }
            ms.series << p;
            ph.series << q;
            if (s.first >= 0 && k == d_.main) {
                Plot::Series l = series(col, true, false, QStringLiteral("Line to 1/C² = 0"));
                const double x1 = s.nType ? s.e[s.last] : s.e[s.first];
                l.pts << QPointF(s.e0, 0) << QPointF(x1, (s.intercept + s.slope * x1) * f);
                ms.series << l;
            }
            tab.tableRows << QStringList{fmt(s.f, 4), s.first < 0 ? QStringLiteral("—") : s.nType ? QStringLiteral("n") : QStringLiteral("p"),
                                         fmt(s.efb, 4), fmt(s.n), fmt(s.r2, 4), s.first >= 0 ? fmt(s.e[s.first], 4) : QStringLiteral("—"),
                                         s.first >= 0 ? fmt(s.e[s.last], 4) : QStringLiteral("—")};
        }
        return {ms, ph, tab};
    }

protected:
    void compute() override {
        d_ = MsDetail{};
        for (const QString &e : errors_) result_.findings << Finding{Finding::Stop, e, {}};
        if (files_->spectra.isEmpty()) return;
        MsInput in;
        in.files = files_->spectra;
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.permittivity = eps_->value() > 0 ? eps_->value() : kNaN;
        in.tempC = temp_->value();
        const Result r = mottSchottky(in, &d_);
        result_.findings << r.findings;
        result_.values = r.values;
    }

private:
    FileList *files_;
    QDoubleSpinBox *area_, *eps_, *temp_;
    QStringList errors_;
    MsDetail d_;
};

// ------------------------------------------------------------------ charge transfer

class KineticsPage : public Page {
public:
    bool comparable() const override { return false; }
    QString helpTopic() const override { return QStringLiteral("kinetics"); }
    explicit KineticsPage(QWidget *p) : Page(p) {
        sampleStep();
        slot_ = new FileSlot(FileSlot::Impedance, this);
        step(QStringLiteral("Spectrum at the open circuit"), slot_);
        mode_ = new QComboBox(this);
        mode_->addItem(QStringLiteral("Redox couple at equilibrium (j₀)"));
        mode_->addItem(QStringLiteral("Corroding metal at Ecorr (icorr)"));
        mode_->setCurrentIndex(std::clamp(QSettings().value("kin/mode", 0).toInt(), 0, 1));
        step(QStringLiteral("System"), mode_);
        circuit_ = new QComboBox(this);
        circuit_->addItem(QStringLiteral("R₀ + R₁‖Q₁ (charge transfer)"), QStringLiteral("R0-p(R1,Q1)"));
        circuit_->addItem(QStringLiteral("R₀ + (R₁ + W₁)‖Q₁ (with diffusion)"), QStringLiteral("R0-p(R1-W1,Q1)"));
        circuit_->addItem(QStringLiteral("R₀ + R₁‖C₁ (ideal double layer)"), QStringLiteral("R0-p(R1,C1)"));
        circuit_->setCurrentIndex(std::clamp(QSettings().value("kin/circuit", 0).toInt(), 0, 2));
        step(QStringLiteral("Circuit (R₁ = Rct)"), circuit_);
        area_ = number("kin/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Electrode area"), area_);
        n_ = new QSpinBox(this);
        n_->setRange(1, 8);
        n_->setPrefix(QStringLiteral("n = "));
        n_->setValue(QSettings().value("kin/n", 1).toInt());
        temp_ = number("kin/temp", 25, -40, 150, 1, QStringLiteral(" °C"));
        step(QStringLiteral("Electrons, temperature"), pairOf(n_, temp_), {"electrons", "temperature"});
        conc_ = number("kin/conc", 0, 0, 10000, 3, QStringLiteral(" mM"), QStringLiteral("— (no k⁰)"));
        conc_->setToolTip(QStringLiteral("Concentration of each form (equal amounts of oxidised and reduced) for the rate constant"));
        step(QStringLiteral("Concentration of each form"), conc_);
        b_ = number("kin/b", 0, 0, 500, 1, QStringLiteral(" mV"), QStringLiteral("— (no icorr)"));
        b_->setToolTip(QStringLiteral("Stern–Geary B = βa·βc / (2.303(βa+βc)), from a Tafel scan"));
        metal_ = new MetalChoice(this, QStringLiteral("kin/metal"));
        bRow_ = pairOf(b_, metal_->combo);
        step(QStringLiteral("Stern–Geary B, metal"), bRow_, {"stern-geary-b", "metal"});
        form_->addRow(QString(), metal_->other);
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            error_.clear();
            loaded_ = false;
            try {
                e_ = loadImpedance(path);
                loaded_ = true;
            } catch (const LoadError &x) {
                error_ = x.message();
            }
            recompute();
        });
        connect(mode_, &QComboBox::currentIndexChanged, this, [this](int i) {
            QSettings().setValue("kin/mode", i);
            showRows();
            recompute();
        });
        connect(circuit_, &QComboBox::currentIndexChanged, this, [this](int i) {
            QSettings().setValue("kin/circuit", i);
            recompute();
        });
        connect(n_, &QSpinBox::valueChanged, this, [this](int v) {
            QSettings().setValue("kin/n", v);
            recompute();
        });
        connect(metal_->combo, &QComboBox::currentIndexChanged, this, [this] { showRows(); });
        showRows();
    }
    QString title() const override { return QStringLiteral("Charge transfer"); }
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
        QStringList l{QStringLiteral("Spectrum: %1").arg(slot_->path()), QStringLiteral("%1; circuit %2").arg(mode_->currentText(), circuit_->currentData().toString()),
                      QStringLiteral("Area %1 cm²; n = %2; %3 °C").arg(d_.area).arg(n_->value()).arg(temp_->value())};
        if (mode_->currentIndex() == 1) l << QStringLiteral("B %1 mV; metal %2").arg(b_->value()).arg(metal_->text());
        else if (conc_->value() > 0) l << QStringLiteral("Concentration %1 mM").arg(conc_->value());
        return l;
    }
    QVector<View> views() const override {
        if (!loaded_) {
            View v{QStringLiteral("Nyquist"), {}, QStringLiteral("Z' (Ω)"), QStringLiteral("−Z'' (Ω)"), false, false, true,
                   QStringLiteral("Open a spectrum measured at the open circuit")};
            return {v};
        }
        try {
            const Circuit c(circuit_->currentData().toString());
            return spectrumViews(e_, d_.kk, &c, &d_.fit, d_.fmin, d_.fmax);
        } catch (const CircuitError &) {
            return spectrumViews(e_, d_.kk, nullptr, nullptr, 0, 0);
        }
    }

protected:
    void compute() override {
        d_ = KineticsDetail{};
        if (!loaded_) {
            if (!slot_->path().isEmpty()) result_.findings << Finding{Finding::Stop, error_, {}};
            return;
        }
        KineticsInput in;
        in.data = e_;
        in.circuit = circuit_->currentData().toString();
        in.electrons = n_->value();
        in.tempC = temp_->value();
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.corroding = mode_->currentIndex() == 1;
        in.bV = b_->value() > 0 ? b_->value() * 1e-3 : kNaN;
        in.concMolL = conc_->value() > 0 ? conc_->value() * 1e-3 : kNaN;
        metal_->get(&in.ew, &in.density);
        const Result r = chargeTransfer(in, &d_);
        result_.findings << r.findings;
        result_.values = r.values;
    }

private:
    void showRows() {
        const bool corr = mode_->currentIndex() == 1;
        form_->setRowVisible(conc_, !corr);
        form_->setRowVisible(bRow_, corr);
        form_->setRowVisible(metal_->other, corr && metal_->isOther());
        int n = 0;
        for (int r = 0; r < form_->rowCount(); ++r) {
            QLayoutItem *li = form_->itemAt(r, QFormLayout::LabelRole);
            auto *lab = li ? qobject_cast<QLabel *>(li->widget()) : nullptr;
            if (!lab || lab->text().isEmpty() || !lab->text().at(0).isDigit()) continue;
            if (form_->isRowVisible(r)) lab->setText(QStringLiteral("%1. %2").arg(++n).arg(lab->text().section(QStringLiteral(". "), 1)));
        }
    }
    FileSlot *slot_;
    QComboBox *mode_, *circuit_;
    QDoubleSpinBox *area_, *temp_, *conc_, *b_;
    QSpinBox *n_;
    MetalChoice *metal_;
    QWidget *bRow_;
    EisData e_;
    bool loaded_ = false;
    KineticsDetail d_;
};

}  // namespace

QVector<Page *> makeCorrosionPages(QWidget *parent) {
    return {new CorrosionPage(parent), new RdePage(parent), new MottSchottkyPage(parent), new KineticsPage(parent)};
}
