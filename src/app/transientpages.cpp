// The transient methods' pages: chronoamperometry, galvanostatic cycling, charge-discharge (see core/transients.h).
#include "app/transientpages.h"

#include "core/transients.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QSettings>
#include <QSpinBox>
#include <algorithm>
#include <cmath>

using namespace echem;

namespace {
const QColor cData(31, 102, 180), cFit(220, 110, 20), cSecond(40, 150, 90), cRef(150, 150, 150), cBad(190, 40, 40);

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
Scale timeScale(double span) {
    if (span > 3 * 3600) return {1.0 / 3600, QStringLiteral("h")};
    if (span > 600) return {1.0 / 60, QStringLiteral("min")};
    return {1, QStringLiteral("s")};
}
QString fmt(double x, int sig = 3) { return std::isfinite(x) ? QString::number(x, 'g', sig) : QStringLiteral("—"); }

bool tryLoadTransient(const QString &path, Curve *c, QString *err) {
    try {
        *c = loadTransient(path);
        return true;
    } catch (const LoadError &x) {
        *err = x.message();
        return false;
    }
}

QWidget *pairOf(QWidget *a, QWidget *b) {
    auto *w = new QWidget(a->parentWidget());
    auto *l = new QHBoxLayout(w);
    l->setContentsMargins(0, 0, 0, 0);
    l->addWidget(a, 3);
    l->addWidget(b, 2);
    return w;
}

// a page with one curve file
class TransientPage : public Page {
public:
    explicit TransientPage(QWidget *p) : Page(p) {}
    bool hasData() const override { return loaded_; }
    void clearData() override {
        loaded_ = false;
        error_.clear();
        c_ = Curve{};
        slot_->clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {slot_}; }

protected:
    void addFileStep(const QString &label) {
        slot_ = new FileSlot(FileSlot::Curve, this);
        step(label, slot_);
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            error_.clear();
            loaded_ = tryLoadTransient(path, &c_, &error_);
            recompute();
        });
    }
    bool ready() {   // false: nothing to compute (a load error is reported)
        if (loaded_) return true;
        if (!slot_->path().isEmpty()) result_.findings << Finding{Finding::Stop, error_, {}};
        return false;
    }
    double areaOf(QDoubleSpinBox *b) const { return b->value() > 0 ? b->value() : c_.meta.areaCm2; }
    FileSlot *slot_ = nullptr;
    Curve c_;
    bool loaded_ = false;
};

// ------------------------------------------------------------------ chronoamperometry

class ChronoamperometryPage : public TransientPage {
public:
    QString helpTopic() const override { return QStringLiteral("chronoamperometry"); }
    explicit ChronoamperometryPage(QWidget *p) : TransientPage(p) {
        sampleStep();
        addFileStep(QStringLiteral("Current–time file"));
        slot_->setFamilies({QStringLiteral("ca")}, QStringLiteral("a chronoamperometry record"));
        area_ = number("ca/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Electrode area"), area_);
        n_ = new QSpinBox(this);
        n_->setRange(0, 6);
        n_->setSpecialValueText(QStringLiteral("— (no D)"));
        n_->setValue(QSettings().value("ca/n", 0).toInt());
        conc_ = number("ca/conc", 0, 0, 10000, 3, QStringLiteral(" mM"), QStringLiteral("—"));
        step(QStringLiteral("Electrons n, concentration"), pairOf(n_, conc_), {"electrons", "concentration"});
        note(QStringLiteral("Potential steps or a hold; n and the concentration give D (Cottrell)."));
        connect(n_, &QSpinBox::valueChanged, this, [this](int v) {
            QSettings().setValue("ca/n", v);
            recompute();
        });
    }
    QString title() const override { return QStringLiteral("Chronoamperometry"); }
    QStringList inputs() const override {
        QStringList l{QStringLiteral("Current–time: %1").arg(slot_->path()), QStringLiteral("Area: %1 cm²").arg(areaOf(area_))};
        if (n_->value() > 0) l << QStringLiteral("n = %1; concentration %2 mM").arg(n_->value()).arg(conc_->value());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Open a chronoamperometry file");
        View cur{QStringLiteral("Current"), {}, QStringLiteral("Time (s)"), QStringLiteral("Current"), false, false, false, empty};
        View cot{QStringLiteral("Cottrell"), {}, QStringLiteral("t^-½ (s^-½)"), QStringLiteral("Current"), false, false, false, empty};
        View log{QStringLiteral("log–log"), {}, QStringLiteral("Time since the step (s)"), QStringLiteral("|Current|"), true, true,
                 false, empty};
        View tab{QStringLiteral("Steps"), {}, {}, {}, false, false, false, empty};
        tab.tableHeaders = {QStringLiteral("Step"), QStringLiteral("Potential (V)"), QStringLiteral("From (s)"), QStringLiteral("To (s)"),
                            QStringLiteral("Charge (C)"), QStringLiteral("Current at end (A)")};
        if (!loaded_ || c_.t.isEmpty()) return {cur, cot, log, tab};
        double imax = 0;
        for (double i : c_.i) imax = std::max(imax, std::abs(i));
        const Scale is = currentScale(imax), ts = timeScale(c_.t.last() - c_.t.first());
        cur.xLabel = QStringLiteral("Time (%1)").arg(ts.unit);
        cur.yLabel = cot.yLabel = QStringLiteral("Current (%1)").arg(is.unit);
        log.yLabel = QStringLiteral("|Current| (%1)").arg(is.unit);
        const CaDetail &d = d_;
        Plot::Series s{{}, cData, true, c_.t.size() < 400, QStringLiteral("Measured"), {}, {}};
        for (int k = 0; k < c_.t.size(); ++k) {
            s.pts << QPointF(c_.t[k] * ts.f, c_.i[k] * is.f);
            s.flagged << c_.overloadedAt(k);
        }
        if (std::any_of(s.flagged.begin(), s.flagged.end(), [](bool b) { return b; })) s.markers = true;
        cur.series << s;
        for (int k = 0; k < d.steps.size(); ++k)
            tab.tableRows << QStringList{QString::number(k + 1), fmt(d.steps[k].v, 4), fmt(d.steps[k].t0, 5), fmt(d.steps[k].t1, 5),
                                         fmt(d.steps[k].charge), fmt(d.steps[k].iEnd)};
        if (d.step < 0) return {cur, cot, log, tab};
        const CaStep &st = d.steps[d.step];
        if (std::isfinite(d.tau)) {
            Plot::Series f{{}, cFit, true, false, QStringLiteral("I∞ + A·e^(−t/τ), τ = %1 %2").arg(d.tau * timeScale(d.tau * 3).f, 0, 'g', 3).arg(timeScale(d.tau * 3).unit), {}, {}};
            for (int k = st.first + 1; k <= st.last; ++k) {
                const double t = c_.t[k] - st.t0;
                f.pts << QPointF(c_.t[k] * ts.f, (d.iInf + d.amp * std::exp(-t / d.tau)) * is.f);
            }
            cur.series << f;
        }
        {   // the end current used
            const double t0 = c_.t[st.last - std::max(3, (st.last - st.first + 1) / 10) + 1], t1 = c_.t[st.last];
            cur.series << Plot::Series{{QPointF(t0 * ts.f, d.iss * is.f), QPointF(t1 * ts.f, d.iss * is.f)}, cSecond, true, false,
                                       QStringLiteral("End current"), {}, {}};
        }
        Plot::Series cs{{}, cData, false, true, QStringLiteral("Measured"), {}, {}}, ls = cs;
        cs.size = 3;
        ls.size = 3;
        for (int k = st.first + 1; k <= st.last; ++k) {
            const double t = c_.t[k] - st.t0;
            if (!(t > 0)) continue;
            cs.pts << QPointF(1 / std::sqrt(t), c_.i[k] * is.f);
            const bool in = d.cotFirst >= 0 && k >= d.cotFirst && k <= d.cotLast;
            cs.faded << !in;
            if (std::abs(c_.i[k]) > 0) ls.pts << QPointF(t, std::abs(c_.i[k]) * is.f);
        }
        if (d.cotFirst < 0) cs.faded.clear();
        cot.series << cs;
        log.series << ls;
        if (d.cotFirst >= 0) {
            const double x0 = 1 / std::sqrt(c_.t[d.cotLast] - st.t0), x1 = 1 / std::sqrt(c_.t[d.cotFirst] - st.t0);
            cot.series << Plot::Series{{QPointF(0, d.cotIntercept * is.f), QPointF(x1, (d.cotIntercept + d.cotSlope * x1) * is.f)},
                                       cFit, true, false, QStringLiteral("Straight stretch"), {}, {}};
            Q_UNUSED(x0);
            // the t^-1/2 line on the log-log plot
            Plot::Series half{{}, cFit, true, false, QStringLiteral("slope −½"), {}, {}};
            for (int k : {d.cotFirst, d.cotLast}) {
                const double t = c_.t[k] - st.t0;
                half.pts << QPointF(t, std::abs(d.cotIntercept + d.cotSlope / std::sqrt(t)) * is.f);
            }
            log.series << half;
        }
        return {cur, cot, log, tab};
    }

protected:
    void compute() override {
        d_ = CaDetail{};
        if (!ready()) return;
        CaInput in;
        in.curve = c_;
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.electrons = n_->value();
        in.concMolL = conc_->value() > 0 ? conc_->value() * 1e-3 : kNaN;
        result_ = chronoamperometry(in, &d_);
    }

private:
    QDoubleSpinBox *area_, *conc_;
    QSpinBox *n_;
    CaDetail d_;
};

// ------------------------------------------------------------------ galvanostatic cycling

class GalvanostaticPage : public TransientPage {
public:
    QString helpTopic() const override { return QStringLiteral("galvanostatic"); }
    explicit GalvanostaticPage(QWidget *p) : TransientPage(p) {
        sampleStep();
        cell_ = new QComboBox(this);
        cell_->addItem(QStringLiteral("Na | electrolyte | Na"), int(CpCell::SodiumSymmetric));
        cell_->addItem(QStringLiteral("Li | electrolyte | Li"), int(CpCell::LithiumSymmetric));
        cell_->addItem(QStringLiteral("Resistor or solid sample"), int(CpCell::Resistor));
        cell_->setCurrentIndex(std::clamp(QSettings().value("cp/cell", 0).toInt(), 0, 2));
        step(QStringLiteral("Cell"), cell_);
        addFileStep(QStringLiteral("Potential–time file"));
        slot_->setFamilies({QStringLiteral("cp")}, QStringLiteral("a constant-current record"));
        area_ = number("cp/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Electrode area"), area_);
        note(QStringLiteral("+I, −I repeated (plating–stripping), or current steps through a sample."));
        connect(cell_, &QComboBox::currentIndexChanged, this, [this](int i) {
            QSettings().setValue("cp/cell", i);
            recompute();
        });
    }
    void setElectrodes(const QString &e) override {
        const QString t = e.trimmed();
        if (t.startsWith(QLatin1String("Na")) && t.count(QLatin1String("Na")) == 2) cell_->setCurrentIndex(0);
        else if (t.startsWith(QLatin1String("Li")) && t.count(QLatin1String("Li")) == 2) cell_->setCurrentIndex(1);
    }
    QString title() const override { return QStringLiteral("Galvanostatic cycling"); }
    QStringList inputs() const override {
        return {QStringLiteral("Potential–time: %1").arg(slot_->path()),
                QStringLiteral("Cell: %1; area %2 cm²").arg(cell_->currentText()).arg(areaOf(area_))};
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Open a chronopotentiometry file");
        View volt{QStringLiteral("Voltage"), {}, QStringLiteral("Time (s)"), QStringLiteral("Voltage (mV)"), false, false, false, empty};
        const bool resistor = cellType() == CpCell::Resistor;
        View eta{resistor ? QStringLiteral("V–I") : QStringLiteral("Overpotential"), {},
                 resistor ? QStringLiteral("Current") : QStringLiteral("Cycle"),
                 resistor ? QStringLiteral("Voltage (mV)") : QStringLiteral("Overpotential (mV)"), false, false, false, empty};
        View prof{QStringLiteral("Cycle profiles"), {}, QStringLiteral("Time in the cycle (s)"), QStringLiteral("Voltage (mV)"), false,
                  false, false, empty};
        View tab{QStringLiteral("Steps"), {}, {}, {}, false, false, false, empty};
        tab.tableHeaders = {QStringLiteral("Step"), QStringLiteral("Cycle"), QStringLiteral("Current (A)"), QStringLiteral("From (s)"),
                            QStringLiteral("To (s)"), QStringLiteral("Mean V (mV)"), QStringLiteral("End V (mV)"),
                            QStringLiteral("Transition τ (s)"), QStringLiteral("State")};
        if (!loaded_ || c_.t.isEmpty()) return {volt, eta, prof, tab};
        const CpDetail &d = d_;
        const Scale ts = timeScale(c_.t.last() - c_.t.first());
        volt.xLabel = QStringLiteral("Time (%1)").arg(ts.unit);
        Plot::Series s{{}, cData, true, false, QString(), {}, {}};
        // long files: every point would be too many to draw well; keep the extremes of each bin
        const int n = int(c_.t.size()), bins = 4000;
        const int per = std::max(1, n / bins);
        for (int k = 0; k < n; k += per) {
            int lo = k, hi = k;
            for (int j = k; j < std::min(n, k + per); ++j) {
                if (c_.v[j] < c_.v[lo]) lo = j;
                if (c_.v[j] > c_.v[hi]) hi = j;
            }
            for (int j : {std::min(lo, hi), std::max(lo, hi)}) s.pts << QPointF(c_.t[j] * ts.f, c_.v[j] * 1e3);
        }
        volt.series << s;
        if (std::isfinite(d.shortTime)) {
            double vmin = INFINITY, vmax = -INFINITY;
            for (double v : c_.v) vmin = std::min(vmin, v), vmax = std::max(vmax, v);
            volt.series << Plot::Series{{QPointF(d.shortTime * ts.f, vmin * 1e3), QPointF(d.shortTime * ts.f, vmax * 1e3)}, cBad, true,
                                        false, QStringLiteral("Short circuit"), {}, {}};
        }
        for (int k = 0; k < d.segs.size(); ++k) {
            const CpSegment &g = d.segs[k];
            tab.tableRows << QStringList{QString::number(k + 1), g.cycle > 0 ? QString::number(g.cycle) : QStringLiteral("—"), fmt(g.i),
                                         fmt(g.t0, 6), fmt(g.t1, 6), fmt(g.vMean * 1e3, 4), fmt(g.vEnd * 1e3, 4), fmt(g.sandTau, 3),
                                         g.rest ? QStringLiteral("rest") : g.shorted ? QStringLiteral("shorted") : QString()};
        }
        if (resistor) {
            double imax = 0;
            for (double i : c_.i) imax = std::max(imax, std::abs(i));
            const Scale is = currentScale(imax);
            eta.xLabel = QStringLiteral("Current (%1)").arg(is.unit);
            Plot::Series pts{{}, cData, false, true, QStringLiteral("Steps"), {}, {}};
            double lo = 0, hi = 0;
            for (const CpSegment &g : d.segs) {
                pts.pts << QPointF(g.i * is.f, (std::isfinite(g.vMean) ? g.vMean : 0) * 1e3);
                lo = std::min(lo, g.i), hi = std::max(hi, g.i);
            }
            eta.series << pts;
            if (std::isfinite(d.r))
                eta.series << Plot::Series{{QPointF(lo * is.f, (d.offset + d.r * lo) * 1e3), QPointF(hi * is.f, (d.offset + d.r * hi) * 1e3)},
                                           cFit, true, false, QStringLiteral("R = %1 Ω").arg(d.r, 0, 'g', 4), {}, {}};
            return {volt, eta, tab};
        }
        Plot::Series mean{{}, cData, true, true, QStringLiteral("Mean of both steps"), {}, {}}, end{{}, cFit, true, true,
                                                                                                  QStringLiteral("End of step (larger)"), {}, {}};
        mean.size = end.size = 3;
        for (int k = 0; k < d.cycleEta.size(); ++k)
            if (std::isfinite(d.cycleEta[k])) {
                mean.pts << QPointF(k + 1, d.cycleEta[k] * 1e3);
                end.pts << QPointF(k + 1, d.cycleEtaEnd[k] * 1e3);
            }
        eta.series << end << mean;
        // first, middle and last complete cycle before a short
        QVector<int> good;
        for (int k = 0; k < d.cycleEta.size(); ++k)
            if (std::isfinite(d.cycleEta[k])) good << k + 1;
        QVector<int> pick;
        if (!good.isEmpty()) pick = {good.first(), good[good.size() / 2], good.last()};
        std::sort(pick.begin(), pick.end());
        pick.erase(std::unique(pick.begin(), pick.end()), pick.end());
        const QColor cols[3] = {cData, cSecond, cFit};
        double cycleLen = 0;
        for (int i = 0; i < pick.size(); ++i) {
            Plot::Series p{{}, cols[i % 3], true, false, QStringLiteral("Cycle %1").arg(pick[i]), {}, {}};
            double t0 = kNaN;
            for (const CpSegment &g : d.segs) {
                if (g.cycle != pick[i] || g.rest) continue;
                if (!std::isfinite(t0)) t0 = g.t0;
                for (int k = g.first; k <= g.last; ++k) p.pts << QPointF(c_.t[k] - t0, c_.v[k] * 1e3);
                cycleLen = std::max(cycleLen, g.t1 - t0);
            }
            prof.series << p;
        }
        const Scale cs = timeScale(cycleLen);
        prof.xLabel = QStringLiteral("Time in the cycle (%1)").arg(cs.unit);
        for (Plot::Series &p : prof.series)
            for (QPointF &q : p.pts) q.setX(q.x() * cs.f);
        return {volt, eta, prof, tab};
    }

protected:
    void compute() override {
        d_ = CpDetail{};
        if (!ready()) return;
        CpInput in;
        in.curve = c_;
        in.cell = cellType();
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        result_ = galvanostatic(in, &d_);
    }

private:
    CpCell cellType() const { return CpCell(cell_->currentData().toInt()); }
    QComboBox *cell_;
    QDoubleSpinBox *area_;
    CpDetail d_;
};

// ------------------------------------------------------------------ charge-discharge

class ChargeDischargePage : public TransientPage {
public:
    QString helpTopic() const override { return QStringLiteral("chargedischarge"); }
    explicit ChargeDischargePage(QWidget *p) : TransientPage(p) {
        sampleStep();
        addFileStep(QStringLiteral("Charge–discharge file"));
        slot_->setFamilies({QStringLiteral("cp"), QStringLiteral("gcd")}, QStringLiteral("a charge–discharge record"));
        mass_ = number("gcd/mass", 0, 0, 100000, 3, QStringLiteral(" mg"), QStringLiteral("— (optional)"));
        mass_->setToolTip(QStringLiteral("Active material of both electrodes"));
        step(QStringLiteral("Active mass"), mass_);
        note(QStringLiteral("Constant-current cycling; a rest after the charge gives the self-discharge."));
    }
    QString title() const override { return QStringLiteral("Charge–discharge"); }
    QStringList inputs() const override {
        QStringList l{QStringLiteral("Charge–discharge: %1").arg(slot_->path())};
        if (mass_->value() > 0) l << QStringLiteral("Active mass: %1 mg").arg(mass_->value());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Open a charge–discharge or self-discharge file");
        View volt{QStringLiteral("Voltage"), {}, QStringLiteral("Time (s)"), QStringLiteral("Voltage (V)"), false, false, false, empty};
        View per{QStringLiteral("Per cycle"), {}, QStringLiteral("Cycle"), QStringLiteral("Retention, efficiency (%)"), false, false, false,
                 QStringLiteral("Needs charge and discharge steps")};
        View sd{QStringLiteral("Self-discharge"), {}, QStringLiteral("Time at open circuit (s)"), QStringLiteral("Voltage (V)"), true, false,
                false, QStringLiteral("Needs a rest after a charge")};
        View tab{QStringLiteral("Cycles"), {}, {}, {}, false, false, false, empty};
        tab.tableHeaders = {QStringLiteral("Cycle"),          QStringLiteral("C slope (F)"),  QStringLiteral("C integral (F)"),
                            QStringLiteral("r² discharge"),   QStringLiteral("ESR (Ω)"),      QStringLiteral("Q charge (mAh)"),
                            QStringLiteral("Q discharge (mAh)"), QStringLiteral("Coulombic (%)"), QStringLiteral("Energy (%)")};
        if (!loaded_ || c_.t.isEmpty()) return {volt, per, sd, tab};
        const GcdDetail &d = d_;
        const Scale ts = timeScale(c_.t.last() - c_.t.first());
        volt.xLabel = QStringLiteral("Time (%1)").arg(ts.unit);
        Plot::Series s{{}, cData, true, c_.t.size() < 300, QString(), {}, {}};
        for (int k = 0; k < c_.t.size(); ++k) s.pts << QPointF(c_.t[k] * ts.f, c_.v[k]);
        volt.series << s;
        Plot::Series ret{{}, cData, true, true, QStringLiteral("Retention"), {}, {}}, ce{{}, cFit, true, true, QStringLiteral("Coulombic"), {}, {}},
            ee{{}, cSecond, true, true, QStringLiteral("Energy"), {}, {}};
        double ref = kNaN;
        for (int k = 0; k < d.cycles.size(); ++k) {
            const GcdCycle &cy = d.cycles[k];
            const double x = cy.linearity >= 0.995 ? cy.cap : cy.qDischarge;
            if (!std::isfinite(ref) && std::isfinite(x) && x > 0) ref = x;
            if (std::isfinite(x) && ref > 0) ret.pts << QPointF(k + 1, x / ref * 100);
            if (std::isfinite(cy.ce)) ce.pts << QPointF(k + 1, cy.ce * 100);
            if (std::isfinite(cy.ee)) ee.pts << QPointF(k + 1, cy.ee * 100);
            tab.tableRows << QStringList{QString::number(k + 1), fmt(cy.cap), fmt(cy.capIntegral), fmt(cy.linearity, 4), fmt(cy.esr),
                                         fmt(cy.qCharge / 3.6), fmt(cy.qDischarge / 3.6), fmt(cy.ce * 100), fmt(cy.ee * 100)};
        }
        if (!d.cycles.isEmpty()) per.series << ret << ce << ee;
        if (d.restSeg >= 0) {
            const GcdSegment &g = d.segs[d.restSeg];
            Plot::Series r{{}, cData, true, g.last - g.first < 300, QStringLiteral("Open circuit"), {}, {}};
            for (int k = g.first + 1; k <= g.last; ++k)
                if (c_.t[k] > c_.t[g.first]) r.pts << QPointF(c_.t[k] - c_.t[g.first], c_.v[k]);
            sd.series << r;
        }
        return {volt, per, sd, tab};
    }

protected:
    void compute() override {
        d_ = GcdDetail{};
        if (!ready()) return;
        GcdInput in;
        in.curve = c_;
        in.massMg = mass_->value() > 0 ? mass_->value() : kNaN;
        result_ = chargeDischarge(in, &d_);
    }

private:
    QDoubleSpinBox *mass_;
    GcdDetail d_;
};

}  // namespace

QVector<Page *> makeTransientPages(QWidget *parent) {
    return {new ChronoamperometryPage(parent), new GalvanostaticPage(parent), new ChargeDischargePage(parent)};
}
