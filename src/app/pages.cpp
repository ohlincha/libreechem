#include "circuitview.h"
#include "app/sispinbox.h"
#include "app/format.h"
#include <QApplication>
#include <QHash>
#include <QRegularExpression>
#include "app/pages.h"
#include "app/windowcommands.h"
#include "app/exportquestion.h"
#include "app/transientpages.h"
#include "app/corrosionpages.h"
#include "app/extrapages.h"
#include "core/xytext.h"
#include "core/cv.h"
#include "core/sequence.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QMimeData>
#include <QPushButton>
#include <QDir>
#include <QFontInfo>
#include <QSet>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

using namespace echem;

static constexpr double kPi = 3.14159265358979323846;

namespace {
// a fitted parameter as a person writes it: an SI prefix on its unit, the uncertainty in the same unit and rounded to
// one or two digits, the value to the same place ("2000.09 Ω" ± "0.18 Ω", "2.5 pF" ± "0.2 pF"); a value run to zero
// at a bound reads 0 (not 9.86e-305)
std::pair<QString, QString> fitParamText(const echem::Parameter &p) {
    const bool prefixed = !p.unit.isEmpty() && p.kind == echem::Parameter::Positive;
    if (p.atLimit && std::abs(p.value) < 1e-30) return {prefixed ? QStringLiteral("0 ") + p.unit : QStringLiteral("0"), QString()};
    if (!prefixed) {
        if (p.error > 0 && std::isfinite(p.error)) {
            const QStringList t = formatValue(echem::Quantity{QString(), QString(), p.value, p.error}).split(QStringLiteral(" ± "));
            if (t.size() == 2 && !t[0].contains(QLatin1Char('(')))
                return {t[0], t[1]};
        }
        return {QString::number(p.value, 'g', 5), QString::number(p.error, 'g', 2)};
    }
    static const char *const names[] = {"p", "n", "µ", "m", "", "k", "M", "G"};
    const double a = std::abs(p.value);
    int ex = a != 0 && std::isfinite(a) && (a >= 1e5 || a < 1) ? int(std::floor(std::log10(a) / 3)) * 3 : 0;
    ex = std::clamp(ex, -12, 9);
    const double sc = std::pow(10.0, ex);
    const QString unit = QString::fromUtf8(names[ex / 3 + 4]) + p.unit;
    if (p.error > 0 && std::isfinite(p.error)) {
        const QStringList t = formatValue(echem::Quantity{QString(), QString(), p.value / sc, p.error / sc}).split(QStringLiteral(" ± "));
        if (t.size() == 2 && !t[0].contains(QLatin1Char('(')) && !t[1].contains(QChar(0x00D7)))
            return {t[0] + QLatin1Char(' ') + unit, t[1] + QLatin1Char(' ') + unit};
        return {QString::number(p.value / sc, 'g', 5) + QLatin1Char(' ') + unit, QString::number(p.error / sc, 'g', 2) + QLatin1Char(' ') + unit};
    }
    return {QString::number(p.value / sc, 'g', 5) + QLatin1Char(' ') + unit, QString()};
}
// a value typed into the table: "2000", "2 k", "2.5 pF", "1e-5"
double parseFitParam(const QString &text, bool *ok) {
    static const QRegularExpression re(QStringLiteral("^\\s*([-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?)\\s*([pnuµmkMG]?)"));
    const auto m = re.match(QString(text).replace(QLatin1Char(','), QLatin1Char('.')));
    *ok = m.hasMatch();
    if (!*ok) return 0;
    double v = m.captured(1).toDouble(ok);
    const QString pre = m.captured(2);
    // a prefix only when a unit follows it or it stands alone: "2 m" is 2e-3, "2 mΩ" too; "2 S·sⁿ" has none
    static const QHash<QString, double> scale{{"p", 1e-12}, {"n", 1e-9}, {"u", 1e-6}, {"µ", 1e-6}, {"m", 1e-3}, {"k", 1e3}, {"M", 1e6}, {"G", 1e9}};
    if (!pre.isEmpty()) v *= scale.value(pre, 1);
    return v;
}
}  // namespace

namespace {
const QColor cData(31, 102, 180), cFit(220, 110, 20), cSecond(40, 150, 90), cRef(150, 150, 150);
const QVector<QColor> palette6 = {QColor(31, 102, 180), QColor(220, 110, 20), QColor(40, 150, 90),
                                  QColor(160, 60, 160), QColor(190, 40, 40), QColor(90, 90, 90)};

// current in a readable unit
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

QString displayName(const QString &path) { return QFileInfo(path).fileName(); }

// a frequency box: shows three significant digits in mHz, Hz, kHz or MHz; keeps the value as entered (the text shown
// for a value reads back as that same value, so leaving the box does not round it); the arrows step a tenth of a decade
class FreqSpinBox : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;
    QString textFromValue(double v) const override {
        if (!(v > 0)) return QString();
        static const struct { double f; const char *unit; } units[] = {{1e6, "MHz"}, {1e3, "kHz"}, {1, "Hz"}, {1e-3, "mHz"}};
        for (const auto &u : units)
            if (v >= u.f * 0.9995 || u.f == 1e-3) return QStringLiteral("%1 %2").arg(QString::number(v / u.f, 'g', 3), QLatin1String(u.unit));
        return QString();
    }
    double valueFromText(const QString &text) const override {
        if (text == textFromValue(value())) return value();
        double v = 0;
        parse(text, &v);
        return v;
    }
    QValidator::State validate(QString &text, int &) const override {
        if (text.trimmed().isEmpty()) return QValidator::Intermediate;
        double v = 0;
        return parse(text, &v) ? QValidator::Acceptable : QValidator::Intermediate;
    }
    void stepBy(int steps) override { setValue(value() * std::pow(10.0, 0.1 * steps)); }
private:
    static bool parse(QString t, double *v) {
        t = t.trimmed().replace(QLatin1Char(','), QLatin1Char('.'));
        double f = 1;
        if (t.endsWith(QLatin1String("Hz"), Qt::CaseInsensitive)) t.chop(2);
        t = t.trimmed();
        if (t.endsWith(QLatin1Char('k')) || t.endsWith(QLatin1Char('K'))) f = 1e3, t.chop(1);
        else if (t.endsWith(QLatin1Char('M'))) f = 1e6, t.chop(1);
        else if (t.endsWith(QLatin1Char('m'))) f = 1e-3, t.chop(1);
        bool ok = false;
        const double x = t.trimmed().toDouble(&ok);
        if (!ok || !(x > 0)) return false;
        *v = x * f;
        return true;
    }
};

}  // namespace


// ------------------------------------------------------------------ FileSlot

FileKind fileKind(const QString &path) {
    QFile f(path);
    QString tag;
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray head = f.read(4096);
        const int k = int(head.indexOf("\nTAG\t"));
        if (head.startsWith("EXPLAIN") && k >= 0) {
            const int e = int(head.indexOf('\n', k + 5));
            tag = QString::fromLatin1(head.mid(k + 5, e < 0 ? -1 : e - k - 5)).trimmed().section('\t', 0, 0).toUpper();
        }
    }
    if (tag.isEmpty() && isXyText(path)) {
        try {
            const Kind k = xyKind(path);
            tag = k == Kind::Impedance ? QStringLiteral("EIS") : k == Kind::Curve ? loadCurve(path).meta.experiment : QString();
        } catch (const LoadError &) {
        }
    }
    if (tag.isEmpty()) return {};
    if (tag == QLatin1String("MOTTSCHOTTKY")) return {QStringLiteral("ms"), QStringLiteral("a Mott–Schottky record"), QStringLiteral("Mott–Schottky")};
    if (tag == QLatin1String("DPV") || tag == QLatin1String("SWV"))
        return {QStringLiteral("pulse"), QStringLiteral("a pulse voltammogram"), QStringLiteral("Pulse voltammetry")};
    if (tag == QLatin1String("CHRONOC")) return {QStringLiteral("cc"), QStringLiteral("a charge–time record"), QStringLiteral("Chronocoulometry")};
    if (tag == QLatin1String("GITT") || tag == QLatin1String("PITT"))
        return {QStringLiteral("gitt"), QStringLiteral("a titration record"), QStringLiteral("GITT / PITT")};
    if (tag == QLatin1String("TAFEL") || tag == QLatin1String("POLRES") || tag == QLatin1String("CYCPOL"))
        return {QStringLiteral("corrosion"), QStringLiteral("a polarisation record"), QStringLiteral("Corrosion")};
    if (tag.contains(QLatin1String("EIS"))) return {QStringLiteral("eis"), QStringLiteral("an impedance spectrum"), QStringLiteral("Impedance fit")};
    if (tag == QLatin1String("CV")) return {QStringLiteral("cv"), QStringLiteral("a cyclic voltammogram"), QStringLiteral("Cyclic voltammetry")};
    if (tag == QLatin1String("LSV")) return {QStringLiteral("lsv"), QStringLiteral("a linear sweep"), QStringLiteral("Stability window")};
    if (tag == QLatin1String("CHRONOA")) return {QStringLiteral("ca"), QStringLiteral("a chronoamperometry record"), QStringLiteral("Chronoamperometry")};
    if (tag.startsWith(QLatin1String("PWR800")))
        return {QStringLiteral("gcd"), QStringLiteral("a charge–discharge record"), QStringLiteral("Charge–discharge")};
    if (tag.contains(QLatin1String("CHRONOP")) || tag.contains(QLatin1String("GALVANO")))
        return {QStringLiteral("cp"), QStringLiteral("a constant-current record"), QStringLiteral("Galvanostatic cycling")};
    if (tag == QLatin1String("CORPOT")) return {QStringLiteral("ocp"), QStringLiteral("an open-circuit potential record"), QStringLiteral("Corrosion")};
    return {};
}

int pageForFamily(const QString &family) {
    if (family == QLatin1String("ms")) return echem::PageMottSchottky;
    if (family == QLatin1String("pulse")) return echem::PagePulse;
    if (family == QLatin1String("cc")) return echem::PageChronocoulometry;
    if (family == QLatin1String("gitt")) return echem::PageGitt;
    if (family == QLatin1String("ocp") || family == QLatin1String("corrosion")) return echem::PageCorrosion;
    if (family == QLatin1String("eis")) return echem::PageImpedance;
    if (family == QLatin1String("cv")) return echem::PageCv;
    if (family == QLatin1String("lsv")) return echem::PageWindow;
    if (family == QLatin1String("ca")) return echem::PageChrono;
    if (family == QLatin1String("cp")) return echem::PageGalvanostatic;
    if (family == QLatin1String("gcd")) return echem::PageChargeDischarge;
    return -1;
}

FileSlot::FileSlot(Want want, QWidget *parent) : QWidget(parent), want_(want) {
    if (want == Impedance) setFamilies({QStringLiteral("eis")}, QStringLiteral("an impedance spectrum"));
    else if (want == Curve)
        setFamilies({QStringLiteral("cv"), QStringLiteral("lsv"), QStringLiteral("ca"), QStringLiteral("cp"), QStringLiteral("gcd")},
                    QStringLiteral("a current–time or current–potential record"));
    auto *l = new QHBoxLayout(this);
    l->setContentsMargins(0, 0, 0, 0);
    button_ = new QPushButton(QStringLiteral("Open…"), this);
    button_->setMinimumWidth(180);
    l->addWidget(button_, 1);
    setAcceptDrops(true);
    connect(button_, &QPushButton::clicked, this, [this] {
        QSettings s;
        const QString p = QFileDialog::getOpenFileName(this, QStringLiteral("Open"), s.value("lastDir").toString(),
                                                       QStringLiteral("Data (*.DTA *.dta *.csv *.CSV *.txt *.TXT);;All files (*)"));
        if (p.isEmpty()) return;
        s.setValue("lastDir", QFileInfo(p).absolutePath());
        setPath(p);
    });
}

void FileSlot::setPath(const QString &p) {
    askAboutExports(window(), {p});
    path_ = p;
    const QString name = displayName(p);
    button_->setText(p.isEmpty() ? QStringLiteral("Open…") : fontMetrics().elidedText(name, Qt::ElideMiddle, 260));
    button_->setToolTip(p);
    emit changed(p);
}

void FileSlot::clear() {
    path_.clear();
    button_->setText(QStringLiteral("Open…"));
    button_->setToolTip(QString());
}

void FileSlot::dragEnterEvent(QDragEnterEvent *e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}
void FileSlot::dropEvent(QDropEvent *e) {
    const auto urls = e->mimeData()->urls();
    if (!urls.isEmpty() && urls.first().isLocalFile()) setPath(urls.first().toLocalFile());
}

// ------------------------------------------------------------------ Page

Page::Page(QWidget *parent) : QWidget(parent) {
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    form_ = new QFormLayout;
    form_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form_->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form_->setVerticalSpacing(5);
    v->addLayout(form_);
    auto *help = new QLabel(QStringLiteral("<a href=\"help\">How to measure, what is checked, references</a>"), this);
    help->setContentsMargins(0, 8, 0, 0);
    connect(help, &QLabel::linkActivated, this, [this] { emit helpRequested(helpTopic()); });
    v->addWidget(help);
    v->addStretch(1);
}

// the step's label names its controls for libreechem-cli; several fields in one step: a name for each
static void nameStep(QWidget *field, const QString &label, const QStringList &names) {
    const QString own = names.size() == 1 ? names.first() : WindowCommands::slug(label);   // one name: kept when the label changed
    QList<QWidget *> parts;
    const QList<QWidget *> all = QList<QWidget *>{field} + field->findChildren<QWidget *>();
    for (QWidget *w : all) {
        const bool inner = w != field && (qobject_cast<QAbstractSpinBox *>(w->parentWidget()) || qobject_cast<QComboBox *>(w->parentWidget()));
        if (!inner && (qobject_cast<QAbstractSpinBox *>(w) || qobject_cast<QComboBox *>(w) || qobject_cast<QPushButton *>(w) || qobject_cast<QTableWidget *>(w)))
            parts << w;
    }
    int fields = 0, n = 0;
    for (QWidget *w : parts) fields += !qobject_cast<QPushButton *>(w);
    for (QWidget *w : parts) {
        if (w->property("command").isValid()) continue;
        QString name = own;
        if (auto *b = qobject_cast<QPushButton *>(w)) name += QLatin1Char('-') + WindowCommands::slug(b->text());
        else if (fields > 1) {
            Q_ASSERT(n < names.size());   // a new pair of fields without names
            name = n < names.size() ? names.at(n) : own + QLatin1Char('-') + QString::number(n + 1);
            ++n;
        }
        w->setProperty("command", name);
    }
}

void Page::step(const QString &label, QWidget *field, const QStringList &names) {
    ++steps_;
    form_->addRow(QStringLiteral("%1. %2").arg(steps_).arg(label), field);
    nameStep(field, label, names);
}

void Page::sampleStep() {
    sample_ = new QLineEdit(this);
    sample_->setPlaceholderText(QStringLiteral("e.g. sample 1"));
    connect(sample_, &QLineEdit::editingFinished, this, &Page::recompute);
    step(QStringLiteral("Sample"), sample_);
}

QString Page::firstFile() const {
    for (FileSlot *f : slots_())
        if (!f->path().isEmpty()) return f->path();
    return QString();
}

QString Page::sample() const {
    if (sample_ && !sample_->text().trimmed().isEmpty()) return sample_->text().trimmed();
    // the file's name without its extension; names without one (Gamry files saved as "CV 0.1mV") stay whole
    const QFileInfo fi(firstFile());
    static const QStringList known{QStringLiteral("dta"), QStringLiteral("csv"), QStringLiteral("txt")};
    return known.contains(fi.suffix().toLower()) ? fi.completeBaseName() : fi.fileName();
}

QString Page::dataName() const {
    const bool series = firstFile() != Page::firstFile() && filesToCheck().size() > 1;
    if (series && !(sample_ && !sample_->text().trimmed().isEmpty())) return QStringLiteral("%1 files").arg(filesToCheck().size());
    return sample();
}

void Page::setSample(const QString &name) {
    if (sample_) sample_->setText(name);
}

void Page::note(const QString &text) {
    auto *l = new QLabel(text, this);
    l->setWordWrap(true);
    QFont f = l->font();
    f.setPixelSize(std::max(9, int(QFontInfo(f).pixelSize() * 0.9)));
    l->setFont(f);
    l->setForegroundRole(QPalette::PlaceholderText);
    form_->addRow(l);
}

QDoubleSpinBox *Page::number(const QString &key, double def, double lo, double hi, int decimals, const QString &suffix,
                             const QString &special) {
    auto *b = new SiSpinBox(this);
    b->setRange(lo, hi);
    b->setDecimals(decimals);
    b->setSuffix(suffix);
    b->setKeyboardTracking(false);
    if (!special.isEmpty()) b->setSpecialValueText(special);
    b->setValue(QSettings().value(key, def).toDouble());
    connect(b, &QDoubleSpinBox::valueChanged, this, [this, key](double v) {
        QSettings().setValue(key, v);
        recompute();
    });
    return b;
}

void Page::openFiles(const QStringList &files) {
    const QVector<FileSlot *> fileSlots = slots_();
    for (int k = 0; k < files.size() && k < fileSlots.size(); ++k) fileSlots[k]->setPath(files[k]);
}

QVector<Page::FileCheck> Page::filesToCheck() const {
    QVector<FileCheck> v;
    for (FileSlot *f : slots_())
        if (!f->path().isEmpty()) v << FileCheck{f->path(), f->families(), f->need()};
    return v;
}

QStringList Page::takes() const {
    const QVector<FileSlot *> f = slots_();
    return f.isEmpty() ? QStringList() : f.first()->families();
}

echem::Result Page::result() const {
    echem::Result r = result_;
    if (hasData() && runIncomplete_)
        r.findings << Finding{Finding::Stop, QStringLiteral("This run is incomplete."), {}};
    return r;
}

void Page::setRunIncomplete(bool incomplete) {
    if (runIncomplete_ == incomplete) return;
    runIncomplete_ = incomplete;
    emit updated();
}

void Page::recompute() {
    result_ = Result();
    compute();
    // a file of another kind in an input (a CV where a spectrum belongs): no result, and where it belongs
    Findings wrong;
    QSet<QString> seen;
    for (const FileCheck &c : filesToCheck()) {
        if (seen.contains(c.path)) continue;   // a file split by scan rate: one finding
        seen << c.path;
        const FileKind k = fileKind(c.path);
        if (k.family.isEmpty() || c.families.isEmpty() || c.families.contains(k.family)) continue;
        const QString name = QFileInfo(c.path).fileName();
        wrong << Finding{Finding::Stop, QStringLiteral("%1 is %2, not %3.").arg(name, k.what, c.need),
                         k.method.isEmpty() ? QStringLiteral("It holds no current to analyse; open the measurement that belongs here.")
                                            : QStringLiteral("Open it under %1; here open %2.").arg(k.method, c.need)};
    }
    if (!wrong.isEmpty()) {
        result_.values.clear();
        for (const Finding &f : result_.findings)   // the loader's own message about the same file says less
            if (f.text != error_) wrong << f;
        result_.findings = wrong;
    }
    emit updated();
}

// ------------------------------------------------------------------ plots

QVector<View> spectrumViews(const EisData &e, const KkResult &kk, const Circuit *c, const FitResult *fit, double fmin,
                            double fmax, const QString &tag) {
    const QString pre = tag.isEmpty() ? QString() : tag + QStringLiteral(": ");
    View ny{pre + QStringLiteral("Nyquist"), {}, QStringLiteral("Z' (Ω)"), QStringLiteral("−Z'' (Ω)"), false, false, true, {}};
    View mod{pre + QStringLiteral("|Z|"), {}, QStringLiteral("Frequency (Hz)"), QStringLiteral("|Z| (Ω)"), true, true, false, {}};
    View ph{pre + QStringLiteral("Phase"), {}, QStringLiteral("Frequency (Hz)"), QStringLiteral("−Phase (°)"), true, false, false, {}};
    View res{pre + QStringLiteral("Kramers–Kronig"), {}, QStringLiteral("Frequency (Hz)"), QStringLiteral("Residual (%)"), true, false, false,
             QStringLiteral("No check")};
    Plot::Series d{{}, cData, false, true, QStringLiteral("Measured"), {}, {}}, dm = d, dp = d;
    for (int i = 0; i < e.s.freq.size(); ++i) {
        const double f = e.s.freq[i];
        const cplx z = e.s.z[i];
        const bool kkBad = kk.ok && kk.fails(i);
        const bool stray = std::abs(z) > 0.1 / (2 * kPi * f * kStrayCapacitance);
        const bool out = fmax > 0 && (f < fmin * 0.999 || f > fmax * 1.001);
        d.pts << QPointF(z.real(), -z.imag());
        dm.pts << QPointF(f, std::abs(z));
        dp.pts << QPointF(f, -std::arg(z) * 180 / kPi);
        for (Plot::Series *s : {&d, &dm, &dp}) {
            s->flagged << (kkBad || stray);
            s->faded << out;
        }
    }
    ny.series << d;
    mod.series << dm;
    ph.series << dp;
    if (c && fit && fit->ok) {
        QVector<double> v;
        for (const Parameter &p : fit->params) v << p.value;
        double lo = fmin, hi = fmax;
        if (!(hi > 0)) {
            lo = *std::min_element(e.s.freq.begin(), e.s.freq.end());
            hi = *std::max_element(e.s.freq.begin(), e.s.freq.end());
        }
        Plot::Series f{{}, cFit, true, false, QStringLiteral("Fit"), {}, {}}, fm = f, fp = f;
        for (int k = 0; k <= 240; ++k) {
            const double fr = lo * std::pow(hi / lo, k / 240.0);
            const cplx z = c->impedance(fr, v);
            f.pts << QPointF(z.real(), -z.imag());
            fm.pts << QPointF(fr, std::abs(z));
            fp.pts << QPointF(fr, -std::arg(z) * 180 / kPi);
        }
        ny.series << f;
        mod.series << fm;
        ph.series << fp;
    }
    if (kk.ok) {
        Plot::Series re{{}, cData, true, true, QStringLiteral("Z'"), {}, {}}, im{{}, cFit, true, true, QStringLiteral("Z''"), {}, {}};
        for (int i = 0; i < e.s.freq.size(); ++i) {
            re.pts << QPointF(e.s.freq[i], kk.resReal[i] * 100);
            im.pts << QPointF(e.s.freq[i], kk.resImag[i] * 100);
        }
        Plot::Series lim{{}, cRef, true, false, QStringLiteral("±%1 %").arg(kk.limit * 100, 0, 'g', 2), {}, {}}, lim2 = lim;
        lim2.label.clear();
        const double lo = *std::min_element(e.s.freq.begin(), e.s.freq.end()), hi = *std::max_element(e.s.freq.begin(), e.s.freq.end());
        lim.pts << QPointF(lo, kk.limit * 100) << QPointF(hi, kk.limit * 100);
        lim2.pts << QPointF(lo, -kk.limit * 100) << QPointF(hi, -kk.limit * 100);
        res.series << re << im << lim << lim2;
    }
    // a resistor's spectrum is one spot in Nyquist: |Z| first then (the tab shown first)
    double rlo = INFINITY, rhi = -INFINITY, ilo = INFINITY, ihi = -INFINITY, zmax = 0;
    for (const cplx &z : e.s.z) {
        if (!std::isfinite(std::abs(z))) continue;
        rlo = std::min(rlo, z.real()), rhi = std::max(rhi, z.real());
        ilo = std::min(ilo, -z.imag()), ihi = std::max(ihi, -z.imag());
        zmax = std::max(zmax, std::abs(z));
    }
    if (e.s.z.size() >= 3 && zmax > 0 && std::max(rhi - rlo, ihi - ilo) < 0.05 * zmax) return {mod, ph, ny, res};
    return {ny, mod, ph, res};
}

View curveView(const Curve &c, const QString &title) {
    double imax = 0, vmin = INFINITY, vmax = -INFINITY;
    for (double i : c.i) imax = std::max(imax, std::abs(i));
    for (double v : c.v)
        if (std::isfinite(v)) vmin = std::min(vmin, v), vmax = std::max(vmax, v);
    const Scale sc = currentScale(imax);
    const QString x = c.meta.experiment.toUpper();
    const bool vsTime = x.contains(QLatin1String("CHRONO")) || x.contains(QLatin1String("GALV")) || !(vmax - vmin > 0.005);
    View v{title.isEmpty() ? QStringLiteral("Curve") : title, {}, vsTime ? QStringLiteral("Time (s)") : QStringLiteral("Potential (V vs. the reference used)"),
           QStringLiteral("Current (%1)").arg(sc.unit), false, false, false, {}};
    Plot::Series s{{}, cData, true, c.i.size() < 600, QString(), {}, {}};
    for (int k = 0; k < c.i.size(); ++k) {
        s.pts << QPointF(vsTime ? c.t[k] : c.v[k], c.i[k] * sc.f);
        const QString &o = k < c.over.size() ? c.over[k] : QString();
        s.flagged << (o.size() > 8 && (o[4] != '.' || o[5] != '.' || o[8] != '.'));
    }
    if (std::any_of(s.flagged.begin(), s.flagged.end(), [](bool b) { return b; })) s.markers = true;
    v.series << s;
    return v;
}

// ------------------------------------------------------------------ the pages

// the Nyquist view of a blocking cell zoomed on the bulk resistance (the capacitive line would hide it)
// two fields on one step's row (a value and its uncertainty)
static QWidget *pair(QWidget *a, QWidget *b) {
    auto *w = new QWidget(a->parentWidget());
    auto *l = new QHBoxLayout(w);
    l->setContentsMargins(0, 0, 0, 0);
    l->addWidget(a, 3);
    l->addWidget(b, 2);
    return w;
}

static void zoomOnIntercept(View *v, const QVector<double> &intercepts) {
    double r = 0;
    for (double x : intercepts)
        if (x > r) r = x;
    if (r > 0) v->xMax = r * 3;
}

namespace {

// the circuit choice shared by fitting pages
QComboBox *circuitCombo(QWidget *parent, const QString &key, const QString &def) {
    auto *c = new QComboBox(parent);
    c->setEditable(true);
    for (const Preset &p : presets()) {
        c->addItem(circuitDisplay(p.circuit), p.circuit);
        c->setItemData(c->count() - 1, QStringLiteral("%1\nType your own as e.g. R0-p(R1,Q1)").arg(p.use), Qt::ToolTipRole);
    }
    const QString saved = QSettings().value(key, def).toString();
    const int i = c->findData(saved);
    if (i >= 0) c->setCurrentIndex(i);
    else c->setEditText(saved);
    return c;
}
QString circuitText(const QComboBox *c) {
    const int i = c->findText(c->currentText());
    return i >= 0 ? c->itemData(i).toString() : c->currentText().trimmed().remove(' ');
}

bool tryLoad(const QString &path, EisData *e, QString *err, Frequencies need = Frequencies::Needed) {
    try {
        *e = loadImpedance(path, need);
        return true;
    } catch (const LoadError &x) {
        *err = x.message();
        return false;
    }
}
bool tryLoad(const QString &path, Curve *c, QString *err) {
    try {
        *c = loadCurve(path);
        return true;
    } catch (const LoadError &x) {
        *err = x.message();
        return false;
    }
}

Finding stopFinding(const QString &t, const QString &a = {}) { return Finding{Finding::Stop, t, a}; }

// the metal of the cell (sodium or lithium), remembered across pages
QComboBox *metalCombo(QWidget *parent) {
    auto *c = new QComboBox(parent);
    c->addItem(QStringLiteral("Sodium"), QStringLiteral("Na"));
    c->addItem(QStringLiteral("Lithium"), QStringLiteral("Li"));
    c->setCurrentIndex(QSettings().value("cell/metal", "Na").toString() == QLatin1String("Li") ? 1 : 0);
    return c;
}

// ---- Impedance fit
class ImpedancePage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("impedance"); }
    bool comparable() const override { return false; }   // a fit, not one number per sample
public:
    explicit ImpedancePage(QWidget *p) : Page(p) {
        sampleStep();
        slot_ = new FileSlot(FileSlot::Impedance, this);
        step(QStringLiteral("Spectrum"), slot_);
        circuit_ = circuitCombo(this, "fit/circuit", "R0-p(R1,Q1)");
        step(QStringLiteral("Circuit"), circuit_);
        form_->addRow(QString(), circuitTools(circuit_, this));
        use_ = new QLabel(this);   // what the circuit describes: a caption under its drawing
        use_->setWordWrap(true);
        use_->setProperty("role", "muted");
        use_->setAlignment(Qt::AlignHCenter);
        form_->addRow(QString(), use_);
        auto_ = new QCheckBox(QStringLiteral("Automatic (leaves out failing ends)"), this);
        auto_->setChecked(true);
        step(QStringLiteral("Fit range"), auto_);
        auto *range = new QWidget(this);
        auto *rl = new QHBoxLayout(range);
        rl->setContentsMargins(0, 0, 0, 0);
        lo_ = new FreqSpinBox(this);
        nameCommand(lo_, "lowest-frequency");
        hi_ = new FreqSpinBox(this);
        nameCommand(hi_, "highest-frequency");
        for (QDoubleSpinBox *b : {lo_, hi_}) {
            b->setRange(1e-5, 1e8);
            b->setDecimals(6);   // the value as entered; the box shows three significant digits
            b->setSpecialValueText(QStringLiteral("—"));   // no spectrum yet
            b->setKeyboardTracking(false);
            b->setEnabled(false);
        }
        rl->addWidget(lo_);
        rl->addWidget(new QLabel(QStringLiteral("to"), this));
        rl->addWidget(hi_);
        form_->addRow(QString(), range);
        table_ = new QTableWidget(0, 4, this);
        nameCommand(table_, "circuit-values");
        table_->setHorizontalHeaderLabels({QStringLiteral("Parameter"), QStringLiteral("Value"), QStringLiteral("±"), QStringLiteral("Fixed")});
        table_->verticalHeader()->hide();
        table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table_->setFixedHeight(150);   // a header and four parameters; more scroll inside the table
        form_->addRow(table_);
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            loaded_ = tryLoad(path, &e_, &error_);
            fixed_.clear();
            shapeNote_.clear();
            fit_ = FitResult{};
            if (loaded_) {   // start from the simplest circuit the data support, over the points that pass the checks
                kk_ = linKK(e_.s);
                autoRange();
                const Choice ch = chooseCircuit(e_.s, fmin_, fmax_);
                if (!ch.circuit.isEmpty()) {
                    {
                        QSignalBlocker block(circuit_);
                        const int i = circuit_->findData(ch.circuit);
                        if (i >= 0) circuit_->setCurrentIndex(i);
                        else circuit_->setEditText(ch.circuit);
                    }
                    emit circuit_->currentTextChanged(circuit_->currentText());   // the drawing follows
                    lastCircuit_ = circuitText(circuit_);
                    shapeNote_ = QStringLiteral("Circuit chosen as the simplest of %1 that describes the data; change it "
                                                "if the system calls for another.").arg(ch.tried);
                    // a resistor (with at most the cables' stray capacitance): say so plainly
                    if ((ch.circuit == QLatin1String("R0") || ch.circuit == QLatin1String("p(R0,C1)")) && !ch.fit.params.isEmpty()) {
                        const Parameter &r = ch.fit.params[0];
                        QString t = QStringLiteral("The cell behaves as a resistor: R = %1 ± %2 Ω; no arcs are expected.")
                                        .arg(r.value, 0, 'f', r.value >= 100 ? 1 : 3).arg(r.error, 0, 'g', 2);
                        if (ch.fit.params.size() > 1)
                            t += QStringLiteral(" C1 (%1 pF) is stray capacitance, e.g. the cables'.").arg(ch.fit.params[1].value * 1e12, 0, 'g', 2);
                        shapeNote_ = t;
                    }
                }
            }
            recompute();
        });
        // a circuit picked from the list, or typed and finished with Enter / leaving the field (not every keystroke)
        auto circuitChanged = [this] {
            const QString t = circuitText(circuit_);
            if (t == lastCircuit_) return;
            lastCircuit_ = t;
            try {
                Circuit test(t);
                QSettings().setValue("fit/circuit", t);
            } catch (const CircuitError &) {
            }
            fixed_.clear();
            shapeNote_.clear();
            recompute();
        };
        connect(circuit_, &QComboBox::activated, this, circuitChanged);
        if (circuit_->lineEdit()) connect(circuit_->lineEdit(), &QLineEdit::editingFinished, this, circuitChanged);
        lastCircuit_ = circuitText(circuit_);
        connect(auto_, &QCheckBox::toggled, this, [this](bool on) {
            lo_->setEnabled(!on);
            hi_->setEnabled(!on);
            recompute();
        });
        for (QDoubleSpinBox *b : {lo_, hi_}) connect(b, &QDoubleSpinBox::valueChanged, this, [this] {
                if (!auto_->isChecked()) recompute();
            });
        connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *it) {
            if (filling_) return;
            const QString name = table_->item(it->row(), 0)->text();
            if (it->column() == 3) {
                if (it->checkState() == Qt::Checked) fixed_[name] = valueOf(name);
                else fixed_.remove(name);
            } else if (it->column() == 1) {
                bool ok = false;
                const double v = parseFitParam(it->text(), &ok);
                Parameter::Kind kind = Parameter::Positive;
                for (const Parameter &p : c_.parameters())
                    if (p.name == name) kind = p.kind;
                const bool valid = ok && std::isfinite(v) && (kind == Parameter::Positive ? v > 0 : kind == Parameter::Exponent ? (v > 0 && v <= 1) : true);
                if (valid) fixed_[name] = v;
            }
            // the table is rebuilt by recompute: not inside its own signal
            QTimer::singleShot(0, this, &Page::recompute);
        });
    }
    QString title() const override { return QStringLiteral("Impedance fit"); }
    bool hasData() const override { return loaded_; }
    void clearData() override {
        loaded_ = false;
        slot_->clear();
        fixed_.clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {slot_}; }
    QStringList inputs() const override {
        return {QStringLiteral("Spectrum: %1").arg(slot_->path()), QStringLiteral("Circuit: %1").arg(circuitDisplay(circuitText(circuit_))),
                QStringLiteral("Fit range: %1 – %2 Hz").arg(fmin_, 0, 'g', 4).arg(fmax_, 0, 'g', 4)};
    }
    QVector<View> views() const override {
        if (!loaded_) {
            View v{QStringLiteral("Nyquist"), {}, QStringLiteral("Z' (Ω)"), QStringLiteral("−Z'' (Ω)"), false, false, true,
                   QStringLiteral("Open a spectrum (Gamry .DTA or CSV)")};
            return {v};
        }
        return spectrumViews(e_, kk_, circuitOk_ ? &c_ : nullptr, &fit_, fmin_, fmax_);
    }

protected:
    void compute() override {
        use_->clear();
        fit_ = FitResult{};
        for (const Preset &p : presets())
            if (p.circuit == circuitText(circuit_)) use_->setText(subscriptNames(p.use));
        circuitOk_ = false;
        if (!loaded_) {
            fillTable();
            if (!slot_->path().isEmpty()) result_.findings << stopFinding(error_);
            return;
        }
        kk_ = linKK(e_.s);
        result_.findings << checkSpectrum(e_, kk_);
        try {
            c_ = Circuit(circuitText(circuit_));
            circuitOk_ = true;
        } catch (const CircuitError &x) {
            result_.findings << stopFinding(x.message(), QStringLiteral("Write the circuit as e.g. R0-p(R1,Q1)."));
            fillTable();
            return;
        }
        // the range
        if (auto_->isChecked()) {
            autoRange();
            QSignalBlocker a(lo_), b(hi_);
            lo_->setValue(fmin_);
            hi_->setValue(fmax_);
        } else {
            fmin_ = lo_->value();
            fmax_ = hi_->value();
        }
        QVector<Parameter> start = c_.parameters();
        const QVector<double> g = initialGuess(c_, e_.s);
        for (int k = 0; k < start.size(); ++k) {
            start[k].value = g[k];
            if (fixed_.contains(start[k].name)) {
                start[k].value = fixed_[start[k].name];
                start[k].fixed = true;
            }
        }
        // the starting guess from the points in range only
        Spectrum part;
        for (int i = 0; i < e_.s.freq.size(); ++i)
            if (e_.s.freq[i] >= fmin_ * 0.999 && e_.s.freq[i] <= fmax_ * 1.001) part.freq << e_.s.freq[i], part.z << e_.s.z[i];
        if (part.freq.size() >= 3) {
            const QVector<double> g2 = initialGuess(c_, part);
            for (int k = 0; k < start.size(); ++k)
                if (!start[k].fixed) start[k].value = g2[k];
        }
        fit_ = fit(c_, e_.s, start, fmin_, fmax_);
        // automatic range: end points the circuit cannot follow are left out too, and the fit repeated without them
        // (12-19, the AC dummy cell: 20-100 kHz off by 6-28 %, the cables; they made the mean deviation 3.2 %)
        if (auto_->isChecked() && fit_.ok) {
            QVector<double> vals;
            for (const Parameter &p : fit_.params) vals << p.value;
            QVector<cplx> zf;
            for (double f : e_.s.freq) zf << c_.impedance(f, vals);
            const double a0 = fmin_, b0 = fmax_;
            const int more = trimPoorEnds(e_.s, zf, &fmin_, &fmax_);
            if (more > 0) {
                QVector<Parameter> again = fit_.params;
                const FitResult f2 = fit(c_, e_.s, again, fmin_, fmax_);
                if (f2.ok && f2.meanError < fit_.meanError) {
                    fit_ = f2;
                    QStringList where;
                    if (fmax_ < b0) where << QStringLiteral("above %1").arg(engineering(fmax_, QStringLiteral("Hz")));
                    if (fmin_ > a0) where << QStringLiteral("below %1").arg(engineering(fmin_, QStringLiteral("Hz")));
                    const QString t = QStringLiteral("%1 points %2 are left out: the circuit does not follow them (at high "
                                                     "frequency often the cables).").arg(more).arg(where.join(QStringLiteral(" and ")));
                    rangeNote_ = rangeNote_.isEmpty() ? t : rangeNote_ + QLatin1Char(' ') + t;
                    QSignalBlocker a(lo_), b(hi_);
                    lo_->setValue(fmin_);
                    hi_->setValue(fmax_);
                } else {
                    fmin_ = a0, fmax_ = b0;
                }
            }
        }
        result_.findings << checkFit(c_, fit_);
        if (!rangeNote_.isEmpty()) result_.findings.prepend(Finding{Finding::Note, rangeNote_, {}});
        if (!shapeNote_.isEmpty()) result_.findings.prepend(Finding{Finding::Note, shapeNote_, {}});
        if (fit_.ok && fit_.meanError > 0.03) {   // a better circuit for these points?
            const Choice ch = chooseCircuit(e_.s, fmin_, fmax_);
            if (!ch.circuit.isEmpty() && ch.circuit != circuitText(circuit_) && ch.fit.meanError < fit_.meanError * 0.7)
                result_.findings << Finding{Finding::Note,
                                            QStringLiteral("%1 describes these points better (mean deviation %2 %).")
                                                .arg(ch.circuit).arg(ch.fit.meanError * 100, 0, 'f', 1),
                                            QStringLiteral("Choose it under step 2 if it suits the system.")};
        }
        if (fit_.ok) {   // the resistances first, how well the circuit fits last
            const Quantity rp = polarisationResistanceOf(c_, fit_, fmin_, fmax_);
            if (std::isfinite(rp.value)) result_.values << rp;
            for (const bool first : {true, false})
                for (const Parameter &p : fit_.params)
                    if ((p.unit == QStringLiteral("Ω")) == first) result_.values << Quantity{p.name, p.unit, p.value, p.error};
            QStringList cpeNotes;
            result_.values << cpeCapacitances(c_, fit_, e_.meta.areaCm2, &cpeNotes);
            for (const QString &t : cpeNotes) result_.findings << Finding{Finding::Note, t, {}};
            result_.values << Quantity{QStringLiteral("Mean deviation of the fit"), QStringLiteral("%"), std::round(fit_.meanError * 1000) / 10, 0};
        }
        fillTable();
    }

private:
    double valueOf(const QString &name) const {
        for (const Parameter &p : fit_.params)
            if (p.name == name) return p.value;
        return 0;
    }
    void autoRange() {
        rangeNote_.clear();
        const int left = autoFitRange(e_.s, kk_, &fmin_, &fmax_);
        if (left > 0)
            rangeNote_ = QStringLiteral("Fit range %1–%2 Hz: %3 failing points at the ends are left out.")
                             .arg(fmin_, 0, 'g', 3).arg(fmax_, 0, 'g', 3).arg(left);
    }
    void fillTable() {
        filling_ = true;
        table_->setRowCount(0);
        if (circuitOk_) {
            const QVector<Parameter> ps = fit_.ok ? fit_.params : c_.parameters();
            table_->setRowCount(int(ps.size()));
            for (int k = 0; k < ps.size(); ++k) {
                const Parameter &p = ps[k];
                auto *n = new QTableWidgetItem(subscriptNames(p.unit.isEmpty() ? p.name : QStringLiteral("%1 (%2)").arg(p.name, p.unit)));
                n->setData(Qt::UserRole, p.name);
                n->setText(subscriptNames(p.name));
                n->setToolTip(p.unit);
                n->setFlags(Qt::ItemIsEnabled);
                const auto [vt, et] = fitParamText(p);
                auto *v = new QTableWidgetItem(fit_.ok ? vt : QString());
                auto *e = new QTableWidgetItem(!fit_.ok || p.fixed ? QString()
                                               : p.atLimit                  ? QStringLiteral("at limit")
                                               : p.error > 0                ? et
                                                                            : QStringLiteral("—"));
                e->setFlags(Qt::ItemIsEnabled);
                if (fit_.ok && !result_.reportable()) {   // shown for diagnosis only
                    for (QTableWidgetItem *x : {v, e}) {
                        x->setForeground(QColor(150, 150, 150));
                        x->setToolTip(QStringLiteral("Not reportable: see the findings"));
                    }
                }
                auto *f = new QTableWidgetItem;
                f->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
                f->setCheckState(fixed_.contains(p.name) ? Qt::Checked : Qt::Unchecked);
                table_->setItem(k, 0, n);
                table_->setItem(k, 1, v);
                table_->setItem(k, 2, e);
                table_->setItem(k, 3, f);
            }
        }
        filling_ = false;
    }

    FileSlot *slot_;
    QComboBox *circuit_;
    QLabel *use_;
    QCheckBox *auto_;
    QDoubleSpinBox *lo_, *hi_;
    QTableWidget *table_;
    EisData e_;
    bool loaded_ = false, circuitOk_ = false, filling_ = false;
    KkResult kk_;
    Circuit c_{QStringLiteral("R0")};
    FitResult fit_;
    double fmin_ = 0, fmax_ = 0;
    QHash<QString, double> fixed_;
    QString rangeNote_, shapeNote_, lastCircuit_;
};

// ---- the stored cell constant
struct CellConstant {
    double k = 0;
    QString text;   // "0.0127 cm⁻¹ (KCl 12.88 mS/cm, 2026-12-16)"
    static CellConstant load() {
        QSettings s;
        CellConstant c;
        c.k = s.value("cell/constant", 0).toDouble();
        if (c.k > 0)
            c.text = QStringLiteral("%1 cm⁻¹ (KCl %2 mS/cm, %3)")
                         .arg(c.k, 0, 'g', 4).arg(s.value("cell/standard").toDouble(), 0, 'g', 4).arg(s.value("cell/date").toString());
        return c;
    }
};

// ---- Conductivity
class ConductivityPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("conductivity"); }
    explicit ConductivityPage(QWidget *p) : Page(p) {
        sampleStep();
        slot_ = new FileSlot(FileSlot::Impedance, this);
        step(QStringLiteral("Spectrum (blocking electrodes)"), slot_);
        kind_ = new QComboBox(this);
        kind_->addItem(QStringLiteral("Liquid, or liquid in a separator"));
        kind_->addItem(QStringLiteral("Polymer or solid (the arc is the bulk)"));
        kind_->setCurrentIndex(QSettings().value("cond/bulkArc", 0).toInt());
        step(QStringLiteral("Electrolyte"), kind_);
        thick_ = number("cond/thickness", 0, 0, 100000, 1, QStringLiteral(" µm"), QStringLiteral("—"));
        step(QStringLiteral("Thickness"), thick_);
        area_ = number("cond/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("—"));
        step(QStringLiteral("Electrode area"), area_);
        useK_ = new QCheckBox(this);
        step(QStringLiteral("Cell constant"), useK_);
        temp_ = number("cond/temp", 25, -40, 150, 1, QStringLiteral(" °C"));
        step(QStringLiteral("Temperature (for the report)"), temp_);
        note(QStringLiteral("With a calibrated cell constant, thickness and area are only checked against it."));
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            loaded_ = tryLoad(path, &e_, &error_);
            recompute();
        });
        connect(useK_, &QCheckBox::toggled, this, &Page::recompute);
        connect(kind_, &QComboBox::currentIndexChanged, this, [this](int i) {
            QSettings().setValue("cond/bulkArc", i);
            recompute();
        });
    }
    QString title() const override { return QStringLiteral("Conductivity"); }
    void shown() override {   // a new calibration since the last result: compute again
        if (CellConstant::load().k != kValue_) recompute();
    }
    bool hasData() const override { return loaded_; }
    void clearData() override {
        loaded_ = false;
        slot_->clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {slot_}; }
    QStringList inputs() const override {
        QStringList l{QStringLiteral("Spectrum: %1").arg(slot_->path()),
                      QStringLiteral("Thickness: %1 µm, area: %2 cm²").arg(thick_->value()).arg(area_->value()),
                      QStringLiteral("Electrolyte: %1").arg(kind_->currentText()),
                      QStringLiteral("Temperature: %1 °C").arg(temp_->value())};
        if (!kUsed_.isEmpty()) l << QStringLiteral("Cell constant: %1").arg(kUsed_);
        return l;
    }
    QVector<View> views() const override {
        if (!loaded_)
            return {View{QStringLiteral("Nyquist"), {}, QStringLiteral("Z' (Ω)"), QStringLiteral("−Z'' (Ω)"), false, false, true,
                         QStringLiteral("Open the spectrum of the cell")}};
        QVector<View> v = spectrumViews(e_, kk_, nullptr, nullptr, 0, 0);
        if (e_.noFrequency) v = {spectrumViews(e_, KkResult{}, nullptr, nullptr, 0, 0)[0]};
        const Intercept x = readIntercept(e_.s, kind_->currentIndex() == 1);
        if (x.r > 0) v[0].series << Plot::Series{{QPointF(x.r, 0)}, cFit, false, true, QStringLiteral("R read here"), {}, {}};
        zoomOnIntercept(&v[0], {x.r});
        return v;
    }

protected:
    void compute() override {
        const CellConstant k = CellConstant::load();
        {
            QSignalBlocker block(useK_);
            useK_->setEnabled(k.k > 0);
            useK_->setText(k.k > 0 ? QStringLiteral("Use %1").arg(k.text) : QStringLiteral("None calibrated"));
            if (k.k <= 0) useK_->setChecked(false);
        }
        kUsed_.clear();
        kValue_ = k.k;
        if (!loaded_) {
            if (!slot_->path().isEmpty()) result_.findings << stopFinding(error_);
            return;
        }
        kk_ = e_.noFrequency ? KkResult{} : linKK(e_.s);
        if (useK_->isChecked()) kUsed_ = k.text;
        result_ = conductivity(e_, thick_->value() * 1e-4, area_->value(), useK_->isChecked() ? k.k : 0, kind_->currentIndex() == 1);
    }

private:
    FileSlot *slot_;
    QDoubleSpinBox *thick_, *area_, *temp_;
    QCheckBox *useK_;
    QComboBox *kind_;
    QString kUsed_;          // the cell constant this result was computed with (for the report)
    double kValue_ = 0;
    EisData e_;
    KkResult kk_;
    bool loaded_ = false;
};

// ---- MacMullin
class MacMullinPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("macmullin"); }
    explicit MacMullinPage(QWidget *p) : Page(p) {
        sampleStep();
        table_ = new QTableWidget(0, 2, this);
        nameCommand(table_, "values");
        table_->setHorizontalHeaderLabels({QStringLiteral("Spectrum"), QStringLiteral("Layers")});
        table_->verticalHeader()->hide();
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->setFixedHeight(124);   // a header and three rows; more scroll inside the table
        auto *box = new QWidget(this);
        auto *bl = new QVBoxLayout(box);
        bl->setContentsMargins(0, 0, 0, 0);
        bl->addWidget(table_);
        auto *buttons = new QHBoxLayout;
        add_ = new QPushButton(QStringLiteral("Add spectra…"), this);
        remove_ = new QPushButton(QStringLiteral("Remove"), this);
        buttons->addWidget(add_);
        buttons->addWidget(remove_);
        buttons->addStretch(1);
        bl->addLayout(buttons);
        step(QStringLiteral("Spectra (1, 2, 3… layers)"), box);
        thick_ = number("mm/thickness", 0, 0, 100000, 1, QStringLiteral(" µm"), QStringLiteral("—"));
        thickErr_ = number("mm/thicknessErr2", 0, 0, 1000, 1, QStringLiteral(" µm"), QStringLiteral("± — (not given)"));
        thickErr_->setPrefix(QStringLiteral("± "));
        thickErr_->setToolTip(QStringLiteral("Spread of several readings, or the micrometer's resolution"));
        step(QStringLiteral("Thickness of one layer"), pair(thick_, thickErr_), {"layer-thickness", "layer-thickness-uncertainty"});
        area_ = number("mm/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("—"));
        step(QStringLiteral("Electrode area"), area_);
        sigma_ = number("mm/sigma0", 0, 0, 1000, 3, QStringLiteral(" mS/cm"), QStringLiteral("—"));
        sigmaErr_ = number("mm/sigma0Err2", 0, 0, 50, 1, QStringLiteral(" %"), QStringLiteral("± — (not given)"));
        sigmaErr_->setPrefix(QStringLiteral("± "));
        step(QStringLiteral("Electrolyte conductivity"), pair(sigma_, sigmaErr_), {"electrolyte-conductivity", "electrolyte-conductivity-uncertainty"});
        sigmaT_ = number("mm/sigma0T", 25, -40, 150, 1, QStringLiteral(" °C"));
        step(QStringLiteral("… measured at"), sigmaT_);
        measT_ = number("mm/measT", 25, -40, 150, 1, QStringLiteral(" °C"));
        step(QStringLiteral("Separator measured at"), measT_);
        poro_ = number("mm/porosity", 0, 0, 99, 0, QStringLiteral(" %"), QStringLiteral("— (optional)"));
        step(QStringLiteral("Porosity"), poro_);
        note(QStringLiteral("Stacks of 1, 2 and 3 layers remove the contact resistance (slope of R against layers)."));
        remove_->setEnabled(false);
        connect(add_, &QPushButton::clicked, this, [this] {
            QSettings s;
            const QStringList ps = QFileDialog::getOpenFileNames(this, QStringLiteral("Add spectra"), s.value("lastDir").toString(),
                                                                 QStringLiteral("Data (*.DTA *.dta *.csv *.CSV *.txt);;All files (*)"));
            if (ps.isEmpty()) return;
            s.setValue("lastDir", QFileInfo(ps.first()).absolutePath());
            errors_.clear();
            for (const QString &p : ps) addFile(p);
            recompute();
        });
        connect(remove_, &QPushButton::clicked, this, [this] {
            QList<int> rows;
            for (const QModelIndex &i : table_->selectionModel()->selectedRows()) rows << i.row();
            std::sort(rows.begin(), rows.end(), std::greater<int>());
            for (int r : rows) {
                table_->removeRow(r);
                data_.removeAt(r);
            }
            recompute();
        });
        connect(table_, &QTableWidget::itemSelectionChanged, this, [this] { remove_->setEnabled(!table_->selectedItems().isEmpty()); });
    }
    QString title() const override { return QStringLiteral("MacMullin number"); }
    QStringList takes() const override { return {QStringLiteral("eis")}; }
    QVector<FileCheck> filesToCheck() const override {
        QVector<FileCheck> v;
        for (const Layered &l : data_) v << FileCheck{l.data.meta.path, {QStringLiteral("eis")}, QStringLiteral("an impedance spectrum")};
        return v;
    }
    bool hasData() const override { return !data_.isEmpty(); }
    void clearData() override {
        table_->setRowCount(0);
        data_.clear();
        detail_ = MacMullinDetail{};
        errors_.clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {}; }
    void openFiles(const QStringList &files) override {
        errors_.clear();
        askAboutExports(window(), files);
        for (const QString &p : files) addFile(p);
        recompute();
    }
    QStringList inputs() const override {
        QStringList l;
        for (int r = 0; r < data_.size(); ++r) l << QStringLiteral("Spectrum, %1 layer(s): %2").arg(layers(r)).arg(data_[r].data.meta.path);
        l << QStringLiteral("Thickness of one layer: %1 ± %2 µm; electrode area: %3 cm²").arg(thick_->value()).arg(thickErr_->value()).arg(area_->value())
          << QStringLiteral("Electrolyte conductivity: %1 mS/cm ± %2 % at %3 °C; separator measured at %4 °C")
                 .arg(sigma_->value()).arg(sigmaErr_->value()).arg(sigmaT_->value()).arg(measT_->value());
        if (poro_->value() > 0) l << QStringLiteral("Porosity: %1 %").arg(poro_->value());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Add the spectra of the stacks");
        View ny{QStringLiteral("Nyquist"), {}, QStringLiteral("Z' (Ω)"), QStringLiteral("−Z'' (Ω)"), false, false, true, empty};
        View rl{QStringLiteral("Resistance against layers"), {}, QStringLiteral("Layers"), QStringLiteral("R (Ω)"), false, false,
                false, empty};
        View tab{QStringLiteral("Stacks"), {}, {}, {}, false, false, false, empty};
        tab.tableHeaders = {QStringLiteral("Layers"), QStringLiteral("File"), QStringLiteral("R (Ω)"), QStringLiteral("Line (Ω)"),
                            QStringLiteral("Off the line")};
        const MacMullinDetail &d = detail_;
        Plot::Series read{{}, QApplication::palette().color(QPalette::WindowText), false, true, QStringLiteral("R read here"), {}, {}};
        read.ring = true;
        read.size = 6;
        QVector<double> ys;
        int maxL = 1;
        for (int r = 0; r < data_.size(); ++r) {
            const int L = layers(r);
            maxL = std::max(maxL, L);
            Plot::Series s{{}, palette6[r % palette6.size()], true, true, QStringLiteral("%1 %2").arg(L).arg(L == 1 ? "layer" : "layers"), {}, {}};
            for (int i = 0; i < data_[r].data.s.freq.size(); ++i) s.pts << QPointF(data_[r].data.s.z[i].real(), -data_[r].data.s.z[i].imag());
            ny.series << s;
            const double R = r < d.r.size() ? d.r[r] : kNaN;
            read.pts << QPointF(R, 0);
            ys << R;
        }
        if (!read.pts.isEmpty()) ny.series << read;
        zoomOnIntercept(&ny, ys);
        for (int L = 0; L <= maxL; ++L) rl.xCategories << QString::number(L);
        if (!d.r.isEmpty()) {
            Plot::Series pts{{}, cData, false, true, QStringLiteral("Measured"), {}, {}};
            pts.size = 5;
            for (int k = 0; k < d.r.size(); ++k) pts.pts << QPointF(d.layers[k], d.r[k]);
            rl.series << Plot::Series{{QPointF(0, 0)}, cData, false, false, QString(), {}, {}};   // R axis from 0
            if (std::isfinite(d.slope)) {
                rl.series << Plot::Series{{QPointF(0, d.intercept), QPointF(maxL, d.intercept + d.slope * maxL)}, cFit, true, false,
                                          QStringLiteral("Line: slope = one layer"), {}, {}};
                Plot::Series c{{QPointF(0, d.intercept)}, cFit, false, true, QString(), {}, {}};
                c.ring = true;
                c.size = 6;
                c.yErr = {d.interceptErr};
                c.text = {QStringLiteral("contacts %1 Ω").arg(d.intercept, 0, 'g', 3)};
                rl.series << c;
            }
            rl.series << pts;   // over the line
        }
        for (int k = 0; k < d.r.size(); ++k) {
            const double line = d.lineR.value(k, kNaN);
            tab.tableRows << QStringList{QString::number(d.layers[k]), displayName(data_[k].data.meta.path),
                                         QString::number(d.r[k], 'g', 4),
                                         std::isfinite(line) ? QString::number(line, 'g', 4) : QStringLiteral("—"),
                                         std::isfinite(line) && line != 0 ? QStringLiteral("%1 %").arg(std::round((d.r[k] - line) / line * 1000) / 10 + 0.0, 0, 'f', 1)
                                                                          : QStringLiteral("—")};
        }
        return {rl, ny, tab};
    }
    QString firstFile() const override { return data_.isEmpty() ? QString() : data_.first().data.meta.path; }

protected:
    void compute() override {
        detail_ = MacMullinDetail{};
        if (data_.isEmpty()) {
            for (const QString &e : errors_) result_.findings << stopFinding(e);
            return;
        }
        MacMullinInput in;
        for (int r = 0; r < data_.size(); ++r) {
            Layered l = data_[r];
            l.layers = layers(r);
            in.measurements << l;
        }
        in.layerThicknessCm = thick_->value() * 1e-4;
        in.areaCm2 = area_->value();
        in.sigma0 = sigma_->value() * 1e-3;
        in.sigma0TempC = sigmaT_->value();
        in.measuredTempC = measT_->value();
        in.thicknessErrCm = thickErr_->value() * 1e-4;
        in.sigma0ErrRel = sigmaErr_->value() / 100;
        in.porosity = poro_->value() > 0 ? poro_->value() / 100 : kNaN;
        result_ = macMullin(in, &detail_);
        for (const QString &e : errors_) result_.findings.prepend(stopFinding(e));
    }

private:
    int layers(int row) const {
        auto *s = qobject_cast<QSpinBox *>(table_->cellWidget(row, 1));
        return s ? s->value() : 1;
    }
    void addFile(const QString &p) {
        EisData e;
        QString err;
        if (!tryLoad(p, &e, &err, Frequencies::Optional)) {
            errors_ << err;
            return;
        }
        const int row = table_->rowCount();
        table_->insertRow(row);
        auto *it = new QTableWidgetItem(displayName(p));
        it->setToolTip(p);
        it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        table_->setItem(row, 0, it);
        auto *sp = new QSpinBox(this);
        sp->setRange(1, 20);
        sp->setValue(row + 1);
        connect(sp, &QSpinBox::valueChanged, this, &Page::recompute);
        table_->setCellWidget(row, 1, sp);
        data_ << Layered{e, row + 1};
    }
    QTableWidget *table_;
    QPushButton *add_, *remove_;
    QDoubleSpinBox *thick_, *thickErr_, *area_, *sigma_, *sigmaErr_, *sigmaT_, *measT_, *poro_;
    QVector<Layered> data_;
    MacMullinDetail detail_;
    QStringList errors_;
};

// ---- Transference number
class TransferencePage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("transference"); }
    explicit TransferencePage(QWidget *p) : Page(p) {
        sampleStep();
        metal_ = metalCombo(this);
        cell_ = new QCheckBox(QStringLiteral("metal | electrolyte | metal"), this);
        cell_->setObjectName(QStringLiteral("symmetricCell"));
        auto setLabel = [this] {
            const QString m = metal_->currentData().toString();
            cell_->setText(QStringLiteral("%1 | electrolyte | %1").arg(m));
        };
        setLabel();
        step(QStringLiteral("Cell"), pair(metal_, cell_));
        connect(metal_, &QComboBox::currentIndexChanged, this, [this, setLabel] {
            QSettings().setValue("cell/metal", metal_->currentData().toString());
            setLabel();
            recompute();
        });
        before_ = new FileSlot(FileSlot::Impedance, this);
        step(QStringLiteral("Spectrum before"), before_);
        curve_ = new FileSlot(FileSlot::Curve, this);
        curve_->setFamilies({QStringLiteral("ca")}, QStringLiteral("the polarisation (a chronoamperometry record)"));
        step(QStringLiteral("Polarisation (current–time)"), curve_);
        after_ = new FileSlot(FileSlot::Impedance, this);
        step(QStringLiteral("Spectrum after"), after_);
        circuit_ = circuitCombo(this, "bv/circuit", "R0-p(R1,Q1)");
        step(QStringLiteral("Circuit for the spectra"), circuit_);
        form_->addRow(QString(), circuitTools(circuit_, this));
        dv_ = number("bv/dv", 0, 0, 100, 2, QStringLiteral(" mV"), QStringLiteral("From the file"));
        step(QStringLiteral("ΔV"), dv_);
        i0_ = new QComboBox(this);
        i0_->addItems({QStringLiteral("ΔV / (Rb + Ri) from the spectrum before"), QStringLiteral("First measured point")});
        step(QStringLiteral("Initial current"), i0_);
        note(QStringLiteral("The series R is the electrolyte; the R's in parallel groups are the interface. The spectra "
                            "are fitted over their arcs, up to the diffusion tail."));
        for (FileSlot *s : {before_, after_})
            connect(s, &FileSlot::changed, this, [this, s](const QString &path) {
                EisData &e = s == before_ ? b_ : a_;
                QString &err = s == before_ ? errB_ : errA_;
                err.clear();
                (s == before_ ? okB_ : okA_) = tryLoad(path, &e, &err, Frequencies::Optional);
                recompute();
            });
        connect(curve_, &FileSlot::changed, this, [this](const QString &path) {
            errC_.clear();
            okC_ = tryLoad(path, &c_, &errC_);
            // spectra taken during this polarisation sit next to it: "<name> spectrum 1.DTA", ...
            during_.clear();
            const QFileInfo fi(path);
            const QStringList sib = QDir(fi.absolutePath()).entryList({fi.completeBaseName() + QStringLiteral(" spectrum *.DTA")}, QDir::Files, QDir::Name);
            for (const QString &f : sib) {
                EisData e;
                QString err;
                if (tryLoad(QDir(fi.absolutePath()).filePath(f), &e, &err)) during_ << e;
            }
            recompute();
        });
        connect(cell_, &QCheckBox::toggled, this, &Page::recompute);
        auto circuitChanged = [this] {
            const QString t = circuitText(circuit_);
            if (t == lastCircuit_) return;
            lastCircuit_ = t;
            QSettings().setValue("bv/circuit", t);
            recompute();
        };
        connect(circuit_, &QComboBox::activated, this, circuitChanged);
        if (circuit_->lineEdit()) connect(circuit_->lineEdit(), &QLineEdit::editingFinished, this, circuitChanged);
        lastCircuit_ = circuitText(circuit_);
        connect(i0_, &QComboBox::currentIndexChanged, this, &Page::recompute);
    }
    void setElectrodes(const QString &e) override {
        const QString m = e.trimmed().left(2);
        if (m != QLatin1String("Na") && m != QLatin1String("Li")) return;
        metal_->setCurrentIndex(m == QLatin1String("Li") ? 1 : 0);
        cell_->setChecked(e.count(m) == 2);   // Na | Na: symmetric, as recorded in Set up
    }
    QString title() const override { return QStringLiteral("Transference number (Bruce–Vincent)"); }
    bool hasData() const override { return okB_ || okA_ || okC_; }
    void clearData() override {
        okB_ = okA_ = okC_ = false;
        errB_.clear(), errA_.clear(), errC_.clear();
        d_ = BruceVincentDetail{};
        for (FileSlot *s : {before_, curve_, after_}) s->clear();
        b_ = a_ = EisData{};
        c_ = Curve{};
        during_.clear();
        cell_->setChecked(false);
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {before_, curve_, after_}; }
    // by role, not by position: a run stopped during the polarisation has no spectrum after, and its spectra during
    // the run (TPOL, found next to the polarisation's file) must not stand in for it. Every slot is replaced, so
    // nothing of an earlier run stays.
    void openFiles(const QStringList &files) override {
        QString before, curve, after;
        for (const QString &f : files) {
            const Kind k = kindOf(f);
            if (k == Kind::Curve && curve.isEmpty()) {
                curve = f;
            } else if (k == Kind::Impedance) {
                EisData e;
                QString err;
                if (tryLoad(f, &e, &err) && std::isfinite(e.meta.setting(QStringLiteral("TPOL")))) continue;   // during
                if (before.isEmpty() && curve.isEmpty()) before = f;
                else if (after.isEmpty()) after = f;
            }
        }
        okB_ = okA_ = okC_ = false;
        errB_.clear(), errA_.clear(), errC_.clear();
        during_.clear();
        for (FileSlot *s : {before_, curve_, after_}) s->clear();
        // each setPath loads its file (and the polarisation its spectra during the run)
        if (!before.isEmpty()) before_->setPath(before);
        if (!curve.isEmpty()) curve_->setPath(curve);
        if (!after.isEmpty()) after_->setPath(after);
        recompute();
    }
    QStringList inputs() const override {
        return {QStringLiteral("Cell confirmed symmetric %1|electrolyte|%1: %2").arg(metal_->currentData().toString(), cell_->isChecked() ? "yes" : "no"),
                QStringLiteral("Spectrum before: %1").arg(before_->path()), QStringLiteral("Polarisation: %1").arg(curve_->path()),
                QStringLiteral("Spectrum after: %1").arg(after_->path()), QStringLiteral("Circuit: %1").arg(circuitDisplay(circuitText(circuit_))),
                QStringLiteral("Initial current: %1").arg(i0_->currentText()),
                QStringLiteral("Fit ranges: before %1, after %2").arg(rangeText(b_, d_.fminBefore, d_.fmaxBefore), rangeText(a_, d_.fminAfter, d_.fmaxAfter))};
    }
    QVector<View> views() const override {
        View ny{QStringLiteral("Spectra"), {}, QStringLiteral("Z' (Ω)"), QStringLiteral("−Z'' (Ω)"), false, false, true,
                QStringLiteral("Open the spectra before and after the polarisation")};
        auto add = [&](const EisData &e, const FitResult &f, const ArcCircle &a, double lo, double hi, const QColor &col, const QString &name) {
            Plot::Series s{{}, col, false, true, name, {}, {}};
            for (int i = 0; i < e.s.freq.size(); ++i) {
                s.pts << QPointF(e.s.z[i].real(), -e.s.z[i].imag());
                s.faded << (hi > 0 && (e.s.freq[i] < lo * 0.999 || e.s.freq[i] > hi * 1.001));
            }
            ny.series << s;
            if (f.ok && circuitOk_) {
                QVector<double> v;
                for (const Parameter &p : f.params) v << p.value;
                Plot::Series l{{}, col.darker(140), true, false, QString(), {}, {}};
                for (int k = 0; k <= 200; ++k) {
                    const double fr = lo * std::pow(hi / lo, k / 200.0);
                    const cplx z = circ_.impedance(fr, v);
                    l.pts << QPointF(z.real(), -z.imag());
                }
                ny.series << l;
            }
            if (a.ok) {   // no frequencies: the circle, from axis to axis
                Plot::Series l{{}, col.darker(140), true, false, QString(), {}, {}};
                const double from = std::atan2(-a.cy, a.left - a.cx), to = std::atan2(-a.cy, a.right - a.cx);
                const double start = from < to ? from + 2 * M_PI : from;   // over the top
                for (int k = 0; k <= 200; ++k) {
                    const double w = start + (to - start) * k / 200;
                    l.pts << QPointF(a.cx + a.radius * std::cos(w), a.cy + a.radius * std::sin(w));
                }
                ny.series << l;
            }
        };
        if (okB_) add(b_, d_.fitBefore, d_.circleBefore, d_.fminBefore, d_.fmaxBefore, cData, QStringLiteral("Before"));
        if (okA_) add(a_, d_.fitAfter, d_.circleAfter, d_.fminAfter, d_.fmaxAfter, cFit, QStringLiteral("After"));
        View cv = okC_ ? curveView(c_, QStringLiteral("Polarisation"))
                       : View{QStringLiteral("Polarisation"), {}, QStringLiteral("Time (s)"), QStringLiteral("Current"), false, false, false,
                              QStringLiteral("Open the current–time curve")};
        if (okC_ && std::isfinite(d_.iss) && !c_.t.isEmpty()) {
            double imax = 0;
            for (double i : c_.i) imax = std::max(imax, std::abs(i));
            const double f = currentScale(imax).f, sign = c_.i.last() < 0 ? -1 : 1;
            cv.series << Plot::Series{{QPointF(c_.t.first(), sign * d_.iss * f), QPointF(c_.t.last(), sign * d_.iss * f)}, cFit, true, false,
                                      QStringLiteral("Iₛₛ"), {}, {}};
        }
        if (d_.duringTplus.isEmpty()) return {ny, cv};
        View tv{QStringLiteral("t₊ over time"), {}, QStringLiteral("Polarisation time (h)"), QStringLiteral("t₊"), false, false, false, {}};
        Plot::Series pts{{}, cData, true, true, QStringLiteral("t₊ at each spectrum"), {}, {}};
        for (int k = 0; k < d_.duringTplus.size(); ++k) pts.pts << QPointF(d_.duringT[k] / 3600, d_.duringTplus[k]);
        tv.series << pts;
        tv.series << Plot::Series{{QPointF(0, 0), QPointF(0, 1)}, QColor(), false, false, QString(), {}, {}};   // the axis 0–1
        return {ny, cv, tv};
    }

protected:
    void compute() override {
        d_ = BruceVincentDetail{};
        for (const QString &e : {errB_, errC_, errA_})
            if (!e.isEmpty()) result_.findings << stopFinding(e);
        if (!(okB_ && okA_ && okC_)) return;
        circuitOk_ = false;
        try {
            circ_ = Circuit(circuitText(circuit_));
            circuitOk_ = true;
        } catch (const CircuitError &) {
        }
        BruceVincentInput in;
        in.before = b_;
        in.after = a_;
        in.polarisation = c_;
        in.dV = dv_->value() > 0 ? dv_->value() * 1e-3 : kNaN;
        in.circuit = circuitText(circuit_);
        in.symmetricMetalCell = cell_->isChecked();
        in.metal = metal_->currentData().toString();
        in.useMeasuredI0 = i0_->currentIndex() == 1;
        in.during = during_;
        result_ = bruceVincent(in, &d_);
    }

private:
    static QString rangeText(const EisData &e, double lo, double hi) {
        return e.noFrequency ? QStringLiteral("circle through the arc (no frequencies)") : QStringLiteral("%1–%2 Hz").arg(lo, 0, 'g', 3).arg(hi, 0, 'g', 3);
    }
    QCheckBox *cell_;
    FileSlot *before_, *curve_, *after_;
    QComboBox *circuit_, *i0_;
    QDoubleSpinBox *dv_;
    EisData b_, a_;
    QVector<EisData> during_;
    Curve c_;
    bool okB_ = false, okA_ = false, okC_ = false, circuitOk_ = false;
    Circuit circ_{QStringLiteral("R0")};
    QComboBox *metal_;
    BruceVincentDetail d_;
    QString errB_, errA_, errC_, lastCircuit_;
};

// ---- Stability window
class WindowPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("window"); }
    explicit WindowPage(QWidget *p) : Page(p) {
        sampleStep();
        slot_ = new FileSlot(FileSlot::Curve, this);
        slot_->setFamilies({QStringLiteral("lsv"), QStringLiteral("cv")}, QStringLiteral("a linear sweep"));
        step(QStringLiteral("Linear sweep"), slot_);
        area_ = number("esw/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Working electrode area"), area_);
        thr_ = number("esw/threshold", 0.01, 0.001, 10, 3, QStringLiteral(" mA/cm²"));
        step(QStringLiteral("Breakdown at"), thr_);
        metal_ = metalCombo(this);
        step(QStringLiteral("Counter and reference"), metal_);
        note(QStringLiteral("Metal | separator + electrolyte | stainless steel, swept from the open-circuit potential at 0.1–1 mV/s."));
        connect(metal_, &QComboBox::currentIndexChanged, this, [this] {
            QSettings().setValue("cell/metal", metal_->currentData().toString());
            recompute();
        });
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            loaded_ = tryLoad(path, &c_, &error_);
            recompute();
        });
    }
    void setElectrodes(const QString &e) override {   // the counter and reference metal
        if (e.trimmed().startsWith(QLatin1String("Li"))) metal_->setCurrentIndex(1);
        else if (e.trimmed().startsWith(QLatin1String("Na"))) metal_->setCurrentIndex(0);
    }
    QString title() const override { return QStringLiteral("Stability window"); }
    bool hasData() const override { return loaded_; }
    void clearData() override {
        loaded_ = false;
        slot_->clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {slot_}; }
    QStringList inputs() const override {
        return {QStringLiteral("Sweep: %1").arg(slot_->path()),
                QStringLiteral("Area: %1 cm²; breakdown at %2 mA/cm²; potentials vs. %3").arg(area()).arg(thr_->value())
                    .arg(metal_->currentData().toString())};
    }
    QVector<View> views() const override {
        View v{QStringLiteral("Current density"), {}, QStringLiteral("Potential (V vs. the reference used)"), QStringLiteral("|Current density| (mA/cm²)"),
               false, true, false, QStringLiteral("Open the linear sweep")};
        if (!loaded_ || !(area() > 0)) {
            if (loaded_) return {curveView(c_)};
            return {v};
        }
        Plot::Series s{{}, cData, true, false, QString(), {}, {}};
        double vmin = INFINITY, vmax = -INFINITY;
        for (int k = 0; k < c_.i.size(); ++k) {
            s.pts << QPointF(c_.v[k], std::abs(c_.i[k]) / area() * 1e3);
            vmin = std::min(vmin, c_.v[k]);
            vmax = std::max(vmax, c_.v[k]);
        }
        v.series << s;
        v.series << Plot::Series{{QPointF(vmin, thr_->value()), QPointF(vmax, thr_->value())}, cRef, true, false, QStringLiteral("Threshold"), {}, {}};
        if (!result_.values.isEmpty() && std::isfinite(result_.values[0].value)) {
            double ymax = 0, ymin = INFINITY;
            for (const QPointF &q : s.pts)
                if (q.y() > 0) ymax = std::max(ymax, q.y()), ymin = std::min(ymin, q.y());
            const double x = result_.values[0].value;
            v.series << Plot::Series{{QPointF(x, ymin), QPointF(x, ymax)}, cFit, true, false, QStringLiteral("Limit"), {}, {}};
        }
        if (std::isfinite(wd_.onset)) {   // tangent method: baseline and tangent (|j| on the log axis, sampled)
            Plot::Series b{{}, cRef, true, false, QString(), {}, {}}, t = b;
            for (int k = 0; k <= 40; ++k) {
                const double e0 = wd_.base0 + (wd_.base1 - wd_.base0) * k / 40.0, e1 = wd_.tan0 + (wd_.tan1 - wd_.tan0) * k / 40.0;
                const double j0 = std::abs(wd_.baseA + wd_.baseB * e0) * 1e3, j1 = std::abs(wd_.tanA + wd_.tanB * e1) * 1e3;
                if (j0 > 0) b.pts << QPointF(e0, j0);
                if (j1 > 0) t.pts << QPointF(e1, j1);
            }
            v.series << b << t;
        }
        return {v};
    }

protected:
    void compute() override {
        if (!loaded_) {
            if (!slot_->path().isEmpty()) result_.findings << stopFinding(error_);
            return;
        }
        WindowInput in;
        in.sweep = c_;
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.thresholdAcm2 = thr_->value() * 1e-3;
        in.metal = metal_->currentData().toString();
        wd_ = WindowDetail{};
        result_ = stabilityWindow(in, &wd_);
    }

private:
    double area() const { return area_->value() > 0 ? area_->value() : c_.meta.areaCm2; }
    WindowDetail wd_;
    FileSlot *slot_;
    QDoubleSpinBox *area_, *thr_;
    QComboBox *metal_;
    Curve c_;
    bool loaded_ = false;
};

// ---- Cyclic voltammetry
class CvPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("cv"); }
    explicit CvPage(QWidget *p) : Page(p) {
        sampleStep();
        table_ = new QTableWidget(0, 2, this);
        table_->setHorizontalHeaderLabels({QStringLiteral("Voltammogram"), QStringLiteral("Scan rate")});
        table_->setTextElideMode(Qt::ElideMiddle);
        table_->verticalHeader()->hide();
        table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);   // as wide as its field (set when a file is added)
        table_->setColumnWidth(1, 150);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->setFixedHeight(124);   // a header and three rows; more scroll inside the table
        auto *box = new QWidget(this);
        auto *bl = new QVBoxLayout(box);
        bl->setContentsMargins(0, 0, 0, 0);
        bl->addWidget(table_);
        auto *buttons = new QHBoxLayout;
        add_ = new QPushButton(QStringLiteral("Add voltammograms…"), this);
        remove_ = new QPushButton(QStringLiteral("Remove"), this);
        buttons->addWidget(add_);
        buttons->addWidget(remove_);
        buttons->addStretch(1);
        bl->addLayout(buttons);
        step(QStringLiteral("Voltammograms"), box);
        area_ = number("cv/area", 0, 0, 1000, 4, QStringLiteral(" cm²"), QStringLiteral("From the file"));
        step(QStringLiteral("Working electrode area"), area_);
        ru_ = number("cv/ru", 0, 0, 1e6, 2, QStringLiteral(" Ω"), QStringLiteral("— (optional)"));
        ru_->setToolTip(QStringLiteral("High-frequency intercept of an impedance spectrum of the same cell"));
        step(QStringLiteral("Cell resistance"), ru_);
        n_ = new QSpinBox(this);
        n_->setRange(0, 6);
        n_->setSpecialValueText(QStringLiteral("— (no D)"));
        n_->setValue(QSettings().value("cv/n", 0).toInt());
        conc_ = number("cv/conc", 0, 0, 10000, 3, QStringLiteral(" mM"), QStringLiteral("—"));
        step(QStringLiteral("Electrons n, concentration"), pair(n_, conc_), {"electrons", "concentration"});
        temp_ = number("cv/temp", 25, -40, 150, 1, QStringLiteral(" °C"));
        step(QStringLiteral("Temperature"), temp_);
        note(QStringLiteral("A file per scan rate, or one run through several rates (split by rate). Three or more rates "
                            "spanning a factor of four give b and the capacitive share; n and the concentration give D."));
        remove_->setEnabled(false);
        connect(n_, &QSpinBox::valueChanged, this, [this](int v) {
            QSettings().setValue("cv/n", v);
            recompute();
        });
        connect(add_, &QPushButton::clicked, this, [this] {
            QSettings s;
            const QStringList ps = QFileDialog::getOpenFileNames(this, QStringLiteral("Add voltammograms"), s.value("lastDir").toString(),
                                                                 QStringLiteral("Data (*.DTA *.dta *.csv *.CSV *.txt);;All files (*)"));
            if (ps.isEmpty()) return;
            s.setValue("lastDir", QFileInfo(ps.first()).absolutePath());
            openFiles(ps);
        });
        connect(remove_, &QPushButton::clicked, this, [this] {
            QList<int> rows;
            for (const QModelIndex &i : table_->selectionModel()->selectedRows()) rows << i.row();
            std::sort(rows.begin(), rows.end(), std::greater<int>());
            for (int r : rows) {
                table_->removeRow(r);
                data_.removeAt(r);
            }
            recompute();
        });
        connect(table_, &QTableWidget::itemSelectionChanged, this, [this] { remove_->setEnabled(!table_->selectedItems().isEmpty()); });
    }
    QString title() const override { return QStringLiteral("Cyclic voltammetry"); }
    QStringList takes() const override { return {QStringLiteral("cv")}; }
    QVector<FileCheck> filesToCheck() const override {
        QVector<FileCheck> v;
        for (const Curve &c : data_) v << FileCheck{c.meta.path, {QStringLiteral("cv")}, QStringLiteral("a cyclic voltammogram")};
        return v;
    }
    bool hasData() const override { return !data_.isEmpty(); }
    void clearData() override {
        table_->setRowCount(0);
        data_.clear();
        detail_ = CvDetail{};
        errors_.clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {}; }
    void openFiles(const QStringList &files) override {
        errors_.clear();
        askAboutExports(window(), files);
        for (const QString &p : files) addFile(p);
        recompute();
    }
    QStringList inputs() const override {
        QStringList l;
        for (int r = 0; r < data_.size(); ++r)
            l << QStringLiteral("Voltammogram, %1 mV/s: %2%3").arg(rate(r) * 1e3, 0, 'g', 4).arg(data_[r].meta.path,
                                                                                      data_[r].part.isEmpty() ? QString() : QStringLiteral(" (%1 part)").arg(data_[r].part));
        l << QStringLiteral("Area: %1 cm²; cell resistance: %2 Ω; %3 °C").arg(areaUsed()).arg(ru_->value()).arg(temp_->value());
        if (n_->value() > 0) l << QStringLiteral("n = %1; concentration %2 mM").arg(n_->value()).arg(conc_->value());
        return l;
    }
    QVector<View> views() const override {
        const QString empty = QStringLiteral("Add the voltammograms");
        const double area = areaUsed();
        const bool dens = area > 0;
        const double scale = dens ? 1e3 / area : 1e3;
        const QString iLabel = dens ? QStringLiteral("Current density (mA/cm²)") : QStringLiteral("Current (mA)");
        View cv{QStringLiteral("Voltammograms"), {}, QStringLiteral("Potential (V vs. the reference used)"), iLabel, false, false, false, empty};
        View bv{QStringLiteral("b-value"), {}, QStringLiteral("Scan rate (mV/s)"), QStringLiteral("Peak current (mA)"), true, true,
                false, QStringLiteral("Needs three or more scan rates")};
        View dunn{QStringLiteral("Capacitive share"), {}, QStringLiteral("Scan rate (mV/s)"), QStringLiteral("Capacitive share (%)"),
                  false, false, false, QStringLiteral("Needs three or more scan rates")};
        View tab{QStringLiteral("Peaks"), {}, {}, {}, false, false, false, empty};
        tab.tableHeaders = {QStringLiteral("Scan rate (mV/s)"), QStringLiteral("File"), QStringLiteral("Cycle"),
                            QStringLiteral("Epa (V)"), QStringLiteral("ipa (mA)"), QStringLiteral("Epc (V)"), QStringLiteral("ipc (mA)"),
                            QStringLiteral("ΔEp (mV)")};
        const CvDetail &d = detail_;
        Plot::Series peaks{{}, QApplication::palette().color(QPalette::WindowText), false, true, QStringLiteral("Peaks"), {}, {}};
        peaks.ring = true;
        peaks.size = 6;
        auto fmt = [](double x, char f, int p) { return std::isfinite(x) ? QString::number(x, f, p) : QStringLiteral("—"); };
        auto height = [&](const CvPeak &p) { return p.found ? formatValue(Quantity{{}, {}, p.ip * 1e3, p.ipErr * 1e3}) : QStringLiteral("—"); };
        for (int r = 0; r < data_.size(); ++r) {
            const Curve &c = data_[r];
            const CvCurveDetail *cd = r < d.curves.size() ? &d.curves[r] : nullptr;
            const QColor col = palette6[r % palette6.size()];
            Plot::Series s{{}, col, true, false, QStringLiteral("%1 mV/s").arg(rate(r) * 1e3, 0, 'g', 3), {}, {}};
            // the cycle used, else everything
            int first = 0, last = int(c.v.size()) - 1;
            if (cd && !cd->sweeps.isEmpty()) first = cd->sweeps.first().first, last = cd->sweeps.last().last;
            for (int k = first; k <= last && k < c.v.size(); ++k) s.pts << QPointF(c.v[k], (cd && cd->turned ? -c.i[k] : c.i[k]) * scale);
            cv.series << s;
            if (cd) {
                for (const CvPeak *p : {&cd->anodic, &cd->cathodic}) {
                    if (!p->found) continue;
                    peaks.pts << QPointF(p->ep, p->iRaw * scale);
                    if (!p->baseE.isEmpty()) {   // under the decay of an earlier peak
                        Plot::Series b{{}, cRef, true, false, QString(), {}, {}};
                        for (int k = 0; k < p->baseE.size(); ++k) b.pts << QPointF(p->baseE[k], p->baseI[k] * scale);
                        cv.series << b;
                    } else if (std::isfinite(p->eBase0) && std::isfinite(p->baseA)) {
                        const double e0 = p->eBase0, e1 = p->ep;
                        cv.series << Plot::Series{{QPointF(e0, (p->baseA + p->baseB * e0) * scale), QPointF(e1, (p->baseA + p->baseB * e1) * scale)},
                                                  cRef, true, false, QString(), {}, {}};
                    }
                }
                tab.tableRows << QStringList{QString::number(rate(r) * 1e3, 'g', 4), displayName(c.meta.path),
                                             cd->cycle > 0 ? QString::number(cd->cycle) : QStringLiteral("—"),   // as the file numbers it
                                             cd->anodic.found ? fmt(cd->anodic.ep, 'f', 3) : QStringLiteral("—"),
                                             height(cd->anodic),
                                             cd->cathodic.found ? fmt(cd->cathodic.ep, 'f', 3) : QStringLiteral("—"),
                                             height(cd->cathodic),
                                             cd->anodic.found && cd->cathodic.found ? fmt((cd->anodic.ep - cd->cathodic.ep) * 1e3, 'f', 0)
                                                                                     : QStringLiteral("—")};
            }
        }
        if (!peaks.pts.isEmpty()) cv.series << peaks;
        // b-value: log ip against log v
        double vmin = INFINITY, vmax = 0;
        for (int dir = 0; dir < 2; ++dir) {
            const bool an = dir == 0;
            Plot::Series s{{}, an ? cData : cFit, false, true, an ? QStringLiteral("Anodic") : QStringLiteral("Cathodic"), {}, {}};
            s.size = 5;
            for (const CvCurveDetail &cd : d.curves) {
                const CvPeak &p = an ? cd.anodic : cd.cathodic;
                if (p.found && cd.rate > 0) {
                    s.pts << QPointF(cd.rate * 1e3, p.ip * 1e3);
                    vmin = std::min(vmin, cd.rate), vmax = std::max(vmax, cd.rate);
                }
            }
            const double b = an ? d.bA : d.bC, la = an ? d.logaA : d.logaC;
            if (std::isfinite(b) && s.pts.size() >= 3) {
                Plot::Series l{{}, s.color, true, false, QStringLiteral("b = %1").arg(b, 0, 'f', 2), {}, {}};
                for (double v : {vmin, vmax}) l.pts << QPointF(v * 1e3, std::pow(10, la + b * std::log10(v)) * 1e3);
                bv.series << l;
            }
            if (std::isfinite(b)) bv.series << s;
        }
        // capacitive share per scan rate
        QVector<int> order;
        for (int f = 0; f < d.capShare.size(); ++f)
            if (std::isfinite(d.capShare[f]) && f < d.curves.size()) order << f;
        std::sort(order.begin(), order.end(), [&](int a, int b) { return d.curves[a].rate < d.curves[b].rate; });
        if (!order.isEmpty()) {
            Plot::Series s{{}, cData, true, true, QStringLiteral("k₁·v share"), {}, {}};
            s.size = 5;
            for (int f : order) {
                s.pts << QPointF(d.curves[f].rate * 1e3, d.capShare[f] * 100);
                s.text << QStringLiteral("%1 %").arg(std::round(d.capShare[f] * 100));
            }
            dunn.series << Plot::Series{{QPointF(0, 0), QPointF(0, 100)}, cData, false, false, QString(), {}, {}};   // 0..100 %
            dunn.series << s;
        }
        return {cv, bv, dunn, tab};
    }
    QString firstFile() const override { return data_.isEmpty() ? QString() : data_.first().meta.path; }

protected:
    void compute() override {
        detail_ = CvDetail{};
        if (data_.isEmpty()) {
            for (const QString &e : errors_) result_.findings << stopFinding(e);
            return;
        }
        CvInput in;
        for (int r = 0; r < data_.size(); ++r) {
            in.curves << data_[r];
            in.rates << rate(r);
        }
        in.areaCm2 = area_->value() > 0 ? area_->value() : kNaN;
        in.ruOhm = ru_->value() > 0 ? ru_->value() : kNaN;
        in.electrons = n_->value();
        in.concMolL = conc_->value() > 0 ? conc_->value() * 1e-3 : kNaN;
        in.tempC = temp_->value();
        result_ = cyclicVoltammetry(in, &detail_);
        for (const QString &e : errors_) result_.findings.prepend(stopFinding(e));
    }

private:
    double areaUsed() const { return area_->value() > 0 ? area_->value() : (data_.isEmpty() ? kNaN : data_.first().meta.areaCm2); }
    // V/s: typed in the table (mV/s), else from the file
    double rate(int row) const {
        auto *s = qobject_cast<QDoubleSpinBox *>(table_->cellWidget(row, 1));
        if (s && s->value() > 0) return s->value() * 1e-3;
        return row < data_.size() ? scanRateOf(data_[row]) : kNaN;
    }
    void addFile(const QString &p) {
        Curve whole;
        QString err;
        if (!tryLoad(p, &whole, &err)) {
            errors_ << err;
            return;
        }
        for (const Curve &c : splitByRate(whole)) addCurve(c);   // a run stepping the scan rate: one row per rate
    }
    void addCurve(const Curve &c) {
        const QString p = c.meta.path;
        const int row = table_->rowCount();
        table_->insertRow(row);
        auto *it = new QTableWidgetItem(c.part.isEmpty() ? displayName(p) : QStringLiteral("%1 · %2").arg(displayName(p), c.part));
        it->setToolTip(p);
        it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        table_->setItem(row, 0, it);
        auto *sp = new SiSpinBox(this);
        sp->setRange(0, 100000);
        sp->setDecimals(3);
        sp->setSuffix(QStringLiteral(" mV/s"));
        const double fromFile = scanRateOf(c);
        const bool known = std::isfinite(fromFile) && fromFile > 0;
        sp->setSpecialValueText(known ? QStringLiteral("%1 mV/s").arg(fromFile * 1e3, 0, 'g', 4) : QStringLiteral("— enter"));
        sp->setToolTip(known ? QStringLiteral("From the file; type another value to override") : QStringLiteral("Not in the file: enter it"));
        sp->ensurePolished();   // the style sheet's font, so the width fits the text
        sp->setMinimumWidth(sp->fontMetrics().horizontalAdvance(QStringLiteral("1000.000 mV/s")) + 36);
        sp->setValue(0);
        connect(sp, &QDoubleSpinBox::valueChanged, this, &Page::recompute);
        table_->setCellWidget(row, 1, sp);
        table_->setColumnWidth(1, sp->minimumWidth());
        data_ << c;
    }
    QTableWidget *table_;
    QPushButton *add_, *remove_;
    QDoubleSpinBox *area_, *ru_, *conc_, *temp_;
    QSpinBox *n_;
    QVector<Curve> data_;
    CvDetail detail_;
    QStringList errors_;
};

// ---- Calibration: cell constant
class CellConstantPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("cellconstant"); }
        bool analysis() const override { return false; }
    explicit CellConstantPage(QWidget *p) : Page(p) {
        std_ = new QComboBox(this);
        std_->addItem(QStringLiteral("KCl 0.01 M (1.413 mS/cm)"), 1.413);
        std_->addItem(QStringLiteral("KCl 0.1 M (12.88 mS/cm)"), 12.88);
        std_->addItem(QStringLiteral("KCl 1 D, demal (111.3 mS/cm)"), 111.3);
        std_->addItem(QStringLiteral("Other (value at 25 °C)"), 0.0);
        std_->setCurrentIndex(QSettings().value("cal/std", 1).toInt());
        step(QStringLiteral("Standard"), std_);
        sigma_ = number("cal/sigma25", 12.88, 0, 1000, 3, QStringLiteral(" mS/cm at 25 °C"), QStringLiteral("—"));
        step(QStringLiteral("Its conductivity"), sigma_);
        temp_ = number("cal/temp", -1, -1, 35, 1, QStringLiteral(" °C"), QStringLiteral("—"));
        step(QStringLiteral("Temperature of the standard"), temp_);
        slot_ = new FileSlot(FileSlot::Impedance, this);
        step(QStringLiteral("Spectrum of the cell with the standard"), slot_);
        save_ = new QPushButton(QStringLiteral("Use this cell constant"), this);
        step(QStringLiteral("Store"), save_);
        current_ = new QLabel(this);
        current_->setWordWrap(true);
        form_->addRow(QString(), current_);
        note(QStringLiteral("Assemble the cell as for the samples (same spacer, same electrodes), filled with the standard. "
                            "Pick the standard nearest the samples' conductivity."));
        auto pick = [this] {
            const double v = std_->currentData().toDouble();
            QSettings().setValue("cal/std", std_->currentIndex());
            sigma_->setEnabled(v == 0);
            if (v > 0) sigma_->setValue(v);
            recompute();
        };
        connect(std_, &QComboBox::currentIndexChanged, this, pick);
        sigma_->setEnabled(std_->currentData().toDouble() == 0);
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            loaded_ = tryLoad(path, &e_, &error_);
            recompute();
        });
        connect(save_, &QPushButton::clicked, this, [this] {
            QSettings s;
            s.setValue("cell/constant", result_.values[0].value);
            s.setValue("cell/standard", sigma_->value());
            s.setValue("cell/date", QDate::currentDate().toString(Qt::ISODate));
            s.setValue("cell/file", slot_->path());
            recompute();
        });
    }
    QString title() const override { return QStringLiteral("Calibration: cell constant"); }
    bool hasData() const override { return loaded_; }
    void clearData() override {
        loaded_ = false;
        slot_->clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {slot_}; }
    QStringList inputs() const override {
        return {QStringLiteral("Standard: %1 mS/cm at 25 °C, measured at %2 °C").arg(sigma_->value()).arg(temp_->value()),
                QStringLiteral("Spectrum: %1").arg(slot_->path())};
    }
    QVector<View> views() const override {
        if (!loaded_)
            return {View{QStringLiteral("Nyquist"), {}, QStringLiteral("Z' (Ω)"), QStringLiteral("−Z'' (Ω)"), false, false, true,
                         QStringLiteral("Open the spectrum of the cell filled with the standard")}};
        QVector<View> v = spectrumViews(e_, kk_, nullptr, nullptr, 0, 0);
        const Intercept x = readIntercept(e_.s);
        if (x.r > 0) v[0].series << Plot::Series{{QPointF(x.r, 0)}, cFit, false, true, QStringLiteral("R read here"), {}, {}};
        zoomOnIntercept(&v[0], {x.r});
        return v;
    }

protected:
    void compute() override {
        const CellConstant k = CellConstant::load();
        current_->setText(k.k > 0 ? QStringLiteral("In use: %1").arg(k.text) : QStringLiteral("No cell constant stored."));
        save_->setEnabled(false);
        if (!loaded_) {
            if (!slot_->path().isEmpty()) result_.findings << stopFinding(error_);
            return;
        }
        kk_ = linKK(e_.s);
        result_ = cellConstant(e_, sigma_->value() * 1e-3, temp_->value() < 0 ? kNaN : temp_->value());
        save_->setEnabled(result_.reportable());
    }

private:
    QComboBox *std_;
    QDoubleSpinBox *sigma_, *temp_;
    FileSlot *slot_;
    QPushButton *save_;
    QLabel *current_;
    EisData e_;
    KkResult kk_;
    bool loaded_ = false;
};

// ---- Calibration: instrument check on a resistor
class InstrumentPage : public Page {
public:
    QString helpTopic() const override { return QStringLiteral("instrument"); }
        bool analysis() const override { return false; }
    explicit InstrumentPage(QWidget *p) : Page(p) {
        // the cells kept with the instrument, by name, with their values and tolerances (12-20)
        cell_ = new QComboBox(this);
        cell_->addItem(QStringLiteral("Resistor (value measured)"));
        cell_->addItem(QStringLiteral("Calibration cell, 2 kΩ (red)"));
        cell_->addItem(QStringLiteral("AC dummy cell: 200 Ω + 3 kΩ‖860 nF"));
        cell_->setCurrentIndex(QSettings().value(QStringLiteral("chk/cell"), 0).toInt());
        step(QStringLiteral("Cell"), cell_);
        r_ = number("chk/r", 0, 0, 1e9, 3, QStringLiteral(" Ω"), QStringLiteral("—"));
        step(QStringLiteral("Resistor (as measured with a multimeter)"), r_);
        tol_ = number("chk/tol", 0.5, 0.01, 20, 2, QStringLiteral(" %"));
        step(QStringLiteral("Tolerance"), tol_);
        r0_ = number("chk/r0", 200, 0, 1e9, 1, QStringLiteral(" Ω"));
        step(QStringLiteral("R0"), r0_);
        r1_ = number("chk/r1", 3000, 0, 1e9, 1, QStringLiteral(" Ω"));
        step(QStringLiteral("R1"), r1_);
        c1_ = number("chk/c1", 860, 0, 1e9, 1, QStringLiteral(" nF"));
        step(QStringLiteral("C1"), c1_);
        auto apply = [this] {
            const int k = cell_->currentIndex();
            QSettings().setValue(QStringLiteral("chk/cell"), k);
            if (k == 1) {
                const QSignalBlocker b1(r_), b2(tol_);
                r_->setValue(2000);
                tol_->setValue(1);
            }
            form_->setRowVisible(r_, k != 2);
            form_->setRowVisible(tol_, k != 2);
            form_->setRowVisible(r0_, k == 2);
            form_->setRowVisible(r1_, k == 2);
            form_->setRowVisible(c1_, k == 2);
            recompute();
        };
        connect(cell_, &QComboBox::currentIndexChanged, this, apply);
        QTimer::singleShot(0, this, apply);
        slot_ = new FileSlot(FileSlot::Any, this);
        slot_->setFamilies({QStringLiteral("cv"), QStringLiteral("lsv"), QStringLiteral("eis")}, QStringLiteral("a sweep or an impedance spectrum"));
        step(QStringLiteral("Measurement on the resistor"), slot_);
        note(QStringLiteral("A CV or linear sweep (e.g. −1 to +1 V) checks every current range the instrument uses; an "
                            "impedance spectrum shows up to which frequency it measures correctly at this |Z|. Use resistors "
                            "from 100 Ω to 1 MΩ to cover the ranges."));
        connect(slot_, &FileSlot::changed, this, [this](const QString &path) {
            kind_ = kindOf(path);
            loaded_ = kind_ == Kind::Impedance ? tryLoad(path, &e_, &error_) : kind_ == Kind::Curve ? tryLoad(path, &c_, &error_) : false;
            if (kind_ == Kind::Unknown) error_ = QStringLiteral("%1 is neither a spectrum nor a curve.").arg(displayName(path));
            recompute();
        });
    }
    QString title() const override { return QStringLiteral("Calibration: instrument check"); }
    bool hasData() const override { return loaded_; }
    void clearData() override {
        loaded_ = false;
        slot_->clear();
        recompute();
    }
    QVector<FileSlot *> slots_() const override { return {slot_}; }
    QStringList inputs() const override {
        if (cell_->currentIndex() == 2)
            return {QStringLiteral("AC dummy cell: R0 %1 Ω, R1 %2 Ω, C1 %3 nF (resistors ±1 %, capacitor ±5 %)")
                        .arg(r0_->value()).arg(r1_->value()).arg(c1_->value()),
                    QStringLiteral("Measurement: %1").arg(slot_->path())};
        return {QStringLiteral("Resistor: %1 Ω (tolerance %2 %)").arg(r_->value()).arg(tol_->value()),
                QStringLiteral("Measurement: %1").arg(slot_->path())};
    }
    QVector<View> views() const override {
        if (!loaded_)
            return {View{QStringLiteral("Measurement"), {}, QString(), QString(), false, false, false,
                         QStringLiteral("Open a CV, sweep or spectrum measured on the resistor")}};
        if (kind_ == Kind::Impedance) {
            QVector<View> v = spectrumViews(e_, kk_, nullptr, nullptr, 0, 0);
            if (r_->value() > 0) {
                const double lo = *std::min_element(e_.s.freq.begin(), e_.s.freq.end()), hi = *std::max_element(e_.s.freq.begin(), e_.s.freq.end());
                v[1].series << Plot::Series{{QPointF(lo, r_->value()), QPointF(hi, r_->value())}, cRef, true, false, QStringLiteral("Resistor"), {}, {}};
            }
            return {v[1], v[2], v[0]};
        }
        View v = curveView(c_, QStringLiteral("Current–potential"));
        if (r_->value() > 0 && !c_.v.isEmpty()) {
            double imax = 0, vmin = INFINITY, vmax = -INFINITY;
            for (double i : c_.i) imax = std::max(imax, std::abs(i));
            for (double x : c_.v) vmin = std::min(vmin, x), vmax = std::max(vmax, x);
            const double f = currentScale(imax).f;
            v.series << Plot::Series{{QPointF(vmin, vmin / r_->value() * f), QPointF(vmax, vmax / r_->value() * f)}, cFit, true, false,
                                     QStringLiteral("V / R"), {}, {}};
        }
        return {v};
    }

protected:
    void compute() override {
        if (!loaded_) {
            if (!slot_->path().isEmpty()) result_.findings << stopFinding(error_);
            return;
        }
        if (kind_ == Kind::Impedance) {
            kk_ = linKK(e_.s);
            // a spectrum with a clear capacitive arc is no plain resistor: with no resistor value typed, the AC dummy
            // cell is meant (12-21: the black cell's run showed "enter the resistor's value"); once per file, so a
            // choice made afterwards stands
            if (!autoDone_.contains(slot_->path())) {
                autoDone_.insert(slot_->path());
                int arc = 0;
                for (const cplx &z : e_.s.z) arc += z.real() > 0 && -std::arg(z) * 180 / M_PI > 10;
                if (cell_->currentIndex() == 0 && r_->value() <= 0 && arc >= 3)
                    QTimer::singleShot(0, cell_, [this, path = slot_->path()] {   // its own signal updates the page
                        if (slot_->path() == path && cell_->currentIndex() == 0 && r_->value() <= 0) cell_->setCurrentIndex(2);
                    });
            }
            result_ = cell_->currentIndex() == 2 ? dummyCellCheckAc(e_, r0_->value(), r1_->value(), c1_->value() * 1e-9, 0.01, 0.05)
                                                 : resistorCheckAc(e_, r_->value(), tol_->value() / 100);
        } else {
            QVector<RangeCheck> rc;
            result_ = resistorCheckDc(c_, r_->value(), tol_->value() / 100, &rc);
            for (const RangeCheck &x : rc)
                if (x.pass)
                    result_.findings << Finding{Finding::Note,
                                                (x.range >= 0 ? QStringLiteral("Current range %1 (up to about %2 A): ").arg(x.range).arg(gamryRangeFullScale(x.range), 0, 'g', 1)
                                                              : QStringLiteral("All points: "))
                                                    + QStringLiteral("%1 Ω, %2 %, within tolerance.").arg(x.r, 0, 'g', 6).arg(x.deviation * 100, 0, 'f', 2),
                                                {}};
        }
    }

private:
    QDoubleSpinBox *r_, *tol_;
    FileSlot *slot_;
    Kind kind_ = Kind::Unknown;
    EisData e_;
    Curve c_;
    KkResult kk_;
    bool loaded_ = false;
    QSet<QString> autoDone_;   // files the cell was chosen for automatically (once each; a later choice stands)
    QComboBox *cell_ = nullptr;
    QDoubleSpinBox *r0_ = nullptr, *r1_ = nullptr, *c1_ = nullptr;
};

}  // namespace

QVector<Page *> makePages(QWidget *parent) {
    QVector<Page *> pages{new ImpedancePage(parent),    new ConductivityPage(parent), new MacMullinPage(parent), new TransferencePage(parent),
            new WindowPage(parent),       new CvPage(parent)};
    pages << makeTransientPages(parent);   // chronoamperometry, galvanostatic cycling, charge-discharge
    pages << makeCorrosionPages(parent);   // corrosion, rotating disc, Mott-Schottky, charge transfer
    pages << makeExtraPages(parent);       // DRT, Cdl, electron transfer, chronocoulometry, pulse, GITT, Arrhenius
    pages << QVector<Page *>{new CellConstantPage(parent), new InstrumentPage(parent)};
    // in the window's order (PageId): by help topic
    QVector<Page *> ordered(PageCount, nullptr);
    for (Page *p : pages) {
        const int k = pageOfTopic(p->helpTopic());
        Q_ASSERT(k >= 0 && !ordered[k]);
        ordered[k] = p;
    }
    return ordered;
}
