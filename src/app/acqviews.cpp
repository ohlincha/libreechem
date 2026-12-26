#include "app/acqviews.h"
#include "app/sispinbox.h"

#include "app/plot.h"
#include "app/theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QTimer>
#include <QHash>
#include <QKeyEvent>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollBar>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QRegularExpression>
#include <QSettings>
#include <QSplitter>
#include <QScrollArea>
#include <QSpinBox>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

using namespace echem;

QVector<MethodEntry> methodEntries() {
    QVector<MethodEntry> e;
    // one per analysis page, in the window's order (PageId) and groups
    const char *names[] = {"Impedance spectrum", "Relaxation times (DRT)", "Conductivity", "Conductivity vs temperature",
                           "MacMullin stack", "Transference number", "Stability window",
                           "Cyclic voltammetry", "Double-layer capacitance", "Electron transfer rate", "Pulse voltammetry",
                           "Chronoamperometry", "Chronocoulometry",
                           "Galvanostatic cycling", "Charge–discharge", "GITT / PITT",
                           "Corrosion", "Rotating disc", "Mott–Schottky", "Charge transfer", "Cell constant", "Instrument check"};
    static_assert(sizeof(names) / sizeof(names[0]) == PageCount);
    for (int i = 0; i < PageCount; ++i) {
        if (i >= PageCorrosion && i <= PageChargeTransfer) {   // corrosion and kinetics: a sequence per technique (by key)
            if (i == PageCorrosion)
                for (const QString &k : kineticsKeys())
                    e << MethodEntry{kineticsSequence(k).name, -1, Technique::Eis, k, pageGroup(i)};
            continue;
        }
        e << MethodEntry{QString::fromUtf8(names[i]), i, Technique::Eis, QString(), pageGroup(i)};
    }
    const QString single = QStringLiteral("Single technique");
    e << MethodEntry{QStringLiteral("Open circuit"), -1, Technique::Ocp, QString(), single}
      << MethodEntry{QStringLiteral("Impedance (single)"), -1, Technique::Eis, QString(), single}
      << MethodEntry{QStringLiteral("Constant potential"), -1, Technique::Hold, QString(), single}
      << MethodEntry{QStringLiteral("Constant current"), -1, Technique::Current, QString(), single}
      << MethodEntry{QStringLiteral("Sweep (single)"), -1, Technique::Sweep, QString(), single};
    return e;
}

namespace {
QString methodKey(const MethodEntry &entry) {
    if (entry.page >= 0) return QStringLiteral("page/") + pageTopic(entry.page);
    if (!entry.key.isEmpty()) return QStringLiteral("kinetics/") + entry.key;
    switch (entry.technique) {
    case Technique::Ocp: return QStringLiteral("single/ocp");
    case Technique::Eis: return QStringLiteral("single/eis");
    case Technique::Hold: return QStringLiteral("single/hold");
    case Technique::Current: return QStringLiteral("single/current");
    case Technique::Sweep: return QStringLiteral("single/sweep");
    }
    return {};
}

// a list of scan rates as typed: "10 20 50", "10, 20, 50", "10,20,50", or with decimal commas "0,1; 0,2" or "0,1 0,2".
// A comma followed by a space separates; with ';' or spaces present, a comma inside a number is a decimal comma;
// "10,20,50" alone is a list, but "0,5" is one number
QStringList rateTokens(QString text) {
    text.replace(QRegularExpression(QStringLiteral(",(?=\\s)")), QStringLiteral(" "));
    QStringList toks = text.split(QRegularExpression(QStringLiteral("[;\\s]+")), Qt::SkipEmptyParts);
    if (toks.size() == 1 && !text.contains(QLatin1Char(';')) && toks[0].contains(QLatin1Char(',')) &&
        !QRegularExpression(QStringLiteral("^0,\\d+$")).match(toks[0]).hasMatch())
        toks = toks[0].split(QLatin1Char(','), Qt::SkipEmptyParts);
    return toks;
}
QLabel *section(const QString &t, QWidget *parent) {
    auto *l = new QLabel(t.toUpper(), parent);
    l->setProperty("role", "section");
    return l;
}
// buttons and labels in a row; those with no place left go into the next one, so that no text is cut
class WrapRow : public QWidget {
public:
    using QWidget::QWidget;
    void setLast(QWidget *w) { last_ = w; }   // at the right end, where there is room
    QSize minimumSizeHint() const override {
        int w = 0;
        for (auto *c : findChildren<QPushButton *>()) w = std::max(w, c->sizeHint().width());
        return {w, 0};
    }

protected:
    void resizeEvent(QResizeEvent *) override { place(); }
    bool event(QEvent *e) override {
        const bool r = QWidget::event(e);
        if (e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show) place();
        return r;
    }

private:
    void place() {
        int x = 0, y = 0, h = 0;
        for (auto *c : findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
            if (c->isHidden() || c->isWindow()) continue;
            QSize s = c->sizeHint();
            if (s.width() > width()) s = QSize(width(), std::max(s.height(), c->heightForWidth(width())));
            if (x && x + s.width() > width()) x = 0, y += h + 6, h = 0;
            c->setGeometry(c == last_ ? std::max(x, width() - s.width()) : x, y, s.width(), s.height());
            x += s.width() + 6, h = std::max(h, s.height());
        }
        if (y + h != height()) setFixedHeight(y + h);
    }
    QWidget *last_ = nullptr;
};
// each step of a list as high as its text needs at the list's width
void fitItems(QListWidget *list, int least) {
    const int width = list->viewport()->width() - 2 * list->spacing() - 6;   // a little less: the style's own margins
    for (int k = 0; k < list->count(); ++k)
        if (auto *w = list->itemWidget(list->item(k))) {
            w->ensurePolished();
            if (w->layout()) w->layout()->activate();
            const QMargins m = w->contentsMargins();   // the card's border
            const QSize s(100, std::max(least, w->layout() ? w->layout()->totalHeightForWidth(width - m.left() - m.right()) + m.top() + m.bottom() + 2
                                                           : w->heightForWidth(width)));
            if (list->item(k)->sizeHint() != s) list->item(k)->setSizeHint(s);
        }
}
QFrame *sidePanel(const char *side, int width, QWidget *parent) {
    auto *f = new QFrame(parent);
    f->setObjectName(QStringLiteral("sidePanel"));
    f->setProperty("side", side);
    f->setMinimumWidth(width * 3 / 4);   // the side panels are resized by dragging their edge (12-21)
    f->setMaximumWidth(width * 2);
    f->setProperty("initialWidth", width);
    return f;
}
// the splitter's sizes: the panels' own widths at first (the centre takes the rest), then as last dragged
void keepSizes(QSplitter *sp, const QString &key) {
    sp->setStretchFactor(1, 1);
    QList<int> sizes;
    for (int i = 0; i < sp->count(); ++i) sizes << sp->widget(i)->property("initialWidth").toInt();
    if (sizes.size() == 3) sizes[1] = 2000;
    const QVariantList saved = QSettings().value(key).toList();
    if (saved.size() == sp->count()) { sizes.clear(); for (const QVariant &v : saved) sizes << v.toInt(); }
    sp->setSizes(sizes);
    QObject::connect(sp, &QSplitter::splitterMoved, sp, [sp, key] {
        QVariantList v;
        for (int x : sp->sizes()) v << x;
        QSettings().setValue(key, v);
    });
}
QFrame *card(QWidget *parent) {
    auto *f = new QFrame(parent);
    f->setProperty("card", true);
    return f;
}
QLabel *muted(const QString &t, QWidget *parent) {
    auto *l = new QLabel(t, parent);
    l->setProperty("role", "muted");
    l->setWordWrap(true);
    return l;
}
QString hhmm(double secsFromNow) {
    return QDateTime::currentDateTime().addSecs(qint64(secsFromNow)).toString(QStringLiteral("HH:mm"));
}
}  // namespace

// ------------------------------------------------------------------------------------------------------- Set up

SetupView::SetupView(QWidget *parent) : QWidget(parent) {
    auto *h = new QHBoxLayout(this);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(0);
    auto *sp = new QSplitter(this);   // the method list and the right panel can be widened (12-21)
    sp->setChildrenCollapsible(false);
    h->addWidget(sp);

    // left: the methods
    QFrame *left = sidePanel("left", 250, this);
    auto *lv = new QVBoxLayout(left);
    lv->setContentsMargins(14, 14, 14, 14);
    lv->addWidget(section(QStringLiteral("Method"), left));
    // type to narrow the list: names, abbreviations and other names of the methods
    auto *search = new QLineEdit(left);
    search->setObjectName(QStringLiteral("methodSearch"));
    search->setPlaceholderText(QStringLiteral("Search: CV, EIS, GITT"));
    search->setClearButtonEnabled(true);
    lv->addWidget(search);
    methods_ = new QListWidget(left);
    methods_->setObjectName(QStringLiteral("methodList"));
    const QVector<MethodEntry> entries = methodEntries();
    auto header = [this](const QString &t, bool first) {
        auto *it = new QListWidgetItem(t.toUpper(), methods_);
        it->setFlags(Qt::NoItemFlags);
        it->setForeground(Theme::current().text);
        it->setFont(Theme::ui(13, QFont::Bold));
        it->setSizeHint(QSize(10, first ? 28 : 40));   // space above each group
        it->setTextAlignment(Qt::AlignLeft | Qt::AlignBottom);
        it->setData(Qt::UserRole + 1, true);   // a heading
    };
    for (int i = 0; i < entries.size(); ++i) {
        if (i == 0 || entries[i].group != entries[i - 1].group) header(entries[i].group, i == 0);
        auto *it = new QListWidgetItem(QStringLiteral("    ") + entries[i].title, methods_);   // indented under its heading
        it->setData(Qt::UserRole, i);
        it->setToolTip(entries[i].title);
    }
    // other names a user may type (abbreviations, the vendor's names, the quantity measured)
    static const QHash<QString, QString> also{
        {QStringLiteral("Impedance spectrum"), QStringLiteral("eis peis impedance nyquist bode spectrum fit circuit")},
        {QStringLiteral("Relaxation times (DRT)"), QStringLiteral("drt distribution relaxation times impedance eis")},
        {QStringLiteral("Conductivity"), QStringLiteral("ionic conductivity electrolyte eis bulk resistance")},
        {QStringLiteral("Conductivity vs temperature"), QStringLiteral("arrhenius vtf activation energy temperature conductivity")},
        {QStringLiteral("MacMullin stack"), QStringLiteral("macmullin tortuosity separator stack")},
        {QStringLiteral("Transference number"), QStringLiteral("bruce vincent bruce-vincent bruce–vincent transference t+ transport number polarisation")},
        {QStringLiteral("Stability window"), QStringLiteral("electrochemical stability window esw lsv linear sweep")},
        {QStringLiteral("Cyclic voltammetry"), QStringLiteral("cv cyclic voltammetry voltammogram randles sevcik scan rates")},
        {QStringLiteral("Double-layer capacitance"), QStringLiteral("cdl double layer capacitance ecsa cv")},
        {QStringLiteral("Electron transfer rate"), QStringLiteral("nicholson laviron k0 electron transfer kinetics cv")},
        {QStringLiteral("Pulse voltammetry"), QStringLiteral("dpv swv differential pulse square wave")},
        {QStringLiteral("Chronoamperometry"), QStringLiteral("ca chronoamperometry cottrell potential step hold potentiostatic")},
        {QStringLiteral("Chronocoulometry"), QStringLiteral("cc chronocoulometry anson charge")},
        {QStringLiteral("Galvanostatic cycling"), QStringLiteral("gcpl plating stripping symmetric cell galvanostatic cp current")},
        {QStringLiteral("Charge–discharge"), QStringLiteral("charge discharge gcd capacity battery cycling")},
        {QStringLiteral("GITT / PITT"), QStringLiteral("gitt pitt titration diffusion coefficient")},
        {QStringLiteral("Tafel"), QStringLiteral("tafel corrosion current icorr polarisation")},
        {QStringLiteral("Polarisation resistance"), QStringLiteral("lpr rp linear polarisation resistance stern geary")},
        {QStringLiteral("Cyclic polarisation"), QStringLiteral("pitting cyclic polarisation potentiodynamic")},
        {QStringLiteral("Corrosion potential"), QStringLiteral("ecorr ocp open circuit corrosion potential")},
        {QStringLiteral("Rotating disc"), QStringLiteral("rde rotating disc disk levich koutecky")},
        {QStringLiteral("Mott–Schottky"), QStringLiteral("mott schottky flat band semiconductor capacitance")},
        {QStringLiteral("Charge transfer"), QStringLiteral("charge transfer resistance rct exchange current")},
        {QStringLiteral("Cell constant"), QStringLiteral("cell constant kcl standard conductivity")},
        {QStringLiteral("Instrument check"), QStringLiteral("dummy cell instrument check resistor calibration")},
        {QStringLiteral("Open circuit"), QStringLiteral("ocp ocv open circuit potential voltage rest")},
        {QStringLiteral("Impedance (single)"), QStringLiteral("eis peis impedance single")},
        {QStringLiteral("Constant potential"), QStringLiteral("ca potentiostatic hold constant potential")},
        {QStringLiteral("Constant current"), QStringLiteral("cp galvanostatic chronopotentiometry constant current")},
        {QStringLiteral("Sweep (single)"), QStringLiteral("lsv cv sweep linear single")}};
    connect(search, &QLineEdit::textChanged, this, [this, entries](const QString &text) {
        const QStringList words = text.toLower().split(QRegularExpression(QStringLiteral("[\\s,]+")), Qt::SkipEmptyParts);
        QListWidgetItem *heading = nullptr;
        bool headingUsed = false;
        auto closeGroup = [&] {
            if (heading) heading->setHidden(!headingUsed);
        };
        QListWidgetItem *firstHit = nullptr;
        for (int r = 0; r < methods_->count(); ++r) {
            QListWidgetItem *it = methods_->item(r);
            if (it->data(Qt::UserRole + 1).toBool()) {
                closeGroup();
                heading = it, headingUsed = false;
                continue;
            }
            const MethodEntry &e = entries[it->data(Qt::UserRole).toInt()];
            const QString hay = (e.title + QLatin1Char(' ') + e.group + QLatin1Char(' ') + also.value(e.title)).toLower();
            const bool hit = std::all_of(words.cbegin(), words.cend(), [&](const QString &w) { return hay.contains(w); });
            it->setHidden(!hit);
            if (hit) {
                headingUsed = true;
                if (!firstHit) firstHit = it;
            }
        }
        closeGroup();
        if (firstHit && !words.isEmpty()) methods_->scrollToItem(firstHit);
    });
    // Enter takes the first method shown; Down moves into the list
    connect(search, &QLineEdit::returnPressed, this, [this] {
        for (int r = 0; r < methods_->count(); ++r)
            if (!methods_->item(r)->isHidden() && methods_->item(r)->data(Qt::UserRole).isValid()) {
                methods_->setCurrentRow(r);
                methods_->setFocus();
                return;
            }
    });
    search->installEventFilter(this);
    methodSearch_ = search;
    // the list is long: it scrolls inside its own box (never sideways), the window does not
    methods_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    methods_->setTextElideMode(Qt::ElideRight);
    lv->addWidget(methods_, 1);
    sp->addWidget(left);

    // centre: the sequence
    auto *centre = new QWidget(this);
    auto *cv = new QVBoxLayout(centre);
    cv->setContentsMargins(14, 14, 14, 14);
    QFrame *seqCard = card(centre);
    auto *sv = new QVBoxLayout(seqCard);
    sv->setContentsMargins(18, 14, 18, 14);
    seqCard_ = seqCard;
    seqCard->installEventFilter(this);   // arrangeSequence()
    auto *top = seqTop_ = new QHBoxLayout;
    seqTitle_ = new QLabel(seqCard);
    seqTitle_->setWordWrap(true);
    seqTitle_->setObjectName(QStringLiteral("sequenceTitle"));
    seqTitle_->setProperty("role", "title");
    seqInfo_ = new QLabel(seqCard);
    seqInfo_->setProperty("role", "mono");
    top->addWidget(seqTitle_, 1);
    top->addWidget(seqInfo_);
    sv->addLayout(top);
    steps_ = new QListWidget(seqCard);
    steps_->setObjectName(QStringLiteral("stepList"));
    steps_->setSpacing(3);
    steps_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    steps_->viewport()->installEventFilter(this);   // arrangeSequence()
    sv->addWidget(steps_, 1);
    auto *edit = new WrapRow(seqCard);
    auto *add = new QPushButton(QStringLiteral("Add step"), edit);
    auto *menu = new QMenu(add);
    for (Technique t : {Technique::Ocp, Technique::Eis, Technique::Hold, Technique::Current, Technique::Sweep})
        menu->addAction(techniqueName(t), this, [this, t] {
            SequenceStep q = singleTechnique(t).steps.first();
            q.analysed = false;   // an added step is measured, not analysed
            const int at = current() + 1;
            seq_.steps.insert(std::clamp(at, 0, int(seq_.steps.size())), q);
            rebuildSteps();
            steps_->setCurrentRow(std::clamp(at, 0, int(seq_.steps.size()) - 1));
        });
    menu->addAction(QStringLiteral("Conditioning (plating/stripping)"), this, [this] {
        SequenceStep q = defaultSequence(PageTransference).steps.value(1);   // the transference sequence's conditioning step
        const int at = current() + 1;
        seq_.steps.insert(std::clamp(at, 0, int(seq_.steps.size())), q);
        rebuildSteps();
        steps_->setCurrentRow(std::clamp(at, 0, int(seq_.steps.size()) - 1));
    });
    // the extra techniques, as their analyses' sequences set them up
    auto addFrom = [this](int page, int stepIndex, const std::function<void(SequenceStep &)> &adjust) {
        SequenceStep q = defaultSequence(page).steps.value(stepIndex);
        if (adjust) adjust(q);
        q.analysed = q.analysed && pageOfTopic(seq_.topic) == page;   // into another method's sequence: measured only
        const int at = current() + 1;
        seq_.steps.insert(std::clamp(at, 0, int(seq_.steps.size())), q);
        rebuildSteps();
        steps_->setCurrentRow(std::clamp(at, 0, int(seq_.steps.size()) - 1));
    };
    menu->addSeparator();
    menu->addAction(QStringLiteral("Differential pulse"), this, [addFrom] {
        addFrom(PagePulse, 1, [](SequenceStep &q) {
            q.step.name = QStringLiteral("Differential pulse");
            q.step.conc = kNaN;
        });
    });
    menu->addAction(QStringLiteral("Square wave"), this, [addFrom] {
        addFrom(PagePulse, 1, [](SequenceStep &q) {
            q.step.name = QStringLiteral("Square wave");
            q.step.pulse = Step::Swv;
            q.step.pulseMv = 25;
            q.step.pulseS = 0.02;   // 25 Hz
            q.step.conc = kNaN;
        });
    });
    menu->addAction(QStringLiteral("Chronocoulometry (double step)"), this, [addFrom] { addFrom(PageChronocoulometry, 2, {}); });
    menu->addAction(QStringLiteral("GITT pulses"), this, [addFrom] { addFrom(PageGitt, 1, {}); });
    menu->addAction(QStringLiteral("PITT steps"), this, [addFrom] {
        addFrom(PageGitt, 1, [](SequenceStep &q) {
            q.step.kind = Technique::Hold;
            q.step.name = QStringLiteral("PITT steps");
            q.step.pulses = 0;
            q.step.steps = 10;
            q.step.stepV = 0.01;
            q.step.value = 0;
            q.step.vsOcp = true;
            q.step.duration = 3600;
        });
    });
    add->setMenu(menu);
    remove_ = new QPushButton(QStringLiteral("Remove"), edit);
    up_ = new QPushButton(QStringLiteral("Move up"), edit);
    down_ = new QPushButton(QStringLiteral("Move down"), edit);
    sv->addWidget(edit);
    checks_ = new QLabel(seqCard);
    checks_->setWordWrap(true);
    checks_->setTextFormat(Qt::RichText);
    checks_->setObjectName(QStringLiteral("checks"));
    sv->addWidget(checks_);
    cv->addWidget(seqCard, 1);
    centre->setMinimumWidth(360);   // dragged side panels never crush the centre
    sp->addWidget(centre);

    // right: the cell, the selected step's settings, Start
    QFrame *right = sidePanel("right", 330, this);
    auto *rv = new QVBoxLayout(right);
    rv->setContentsMargins(16, 14, 16, 14);
    rv->setSpacing(6);
    rv->addWidget(section(QStringLiteral("Cell"), right));
    auto *box = new QFrame(right);
    box->setObjectName(QStringLiteral("sampleBox"));
    auto *bl = new QHBoxLayout(box);
    bl->setContentsMargins(12, 0, 12, 0);
    cellName_ = new QLineEdit(box);
    cellName_->setObjectName(QStringLiteral("sampleName"));
    cellName_->setPlaceholderText(QStringLiteral("Cell name"));
    bl->addWidget(cellName_);
    rv->addWidget(box);
    auto *cf = cellForm_ = new QFormLayout;
    cf->setHorizontalSpacing(10);
    cf->setVerticalSpacing(5);
    electrodes_ = new QComboBox(right);
    electrodes_->setEditable(true);
    electrodes_->addItems({QStringLiteral("Na | Na"), QStringLiteral("Li | Li"), QStringLiteral("Steel | steel"),
                           QStringLiteral("Working | counter | reference")});
    electrolyte_ = new QLineEdit(right);
    electrolyte_->setPlaceholderText(QStringLiteral("e.g. 1 M NaPF6 in PC"));
    separator_ = new QLineEdit(right);
    separator_->setPlaceholderText(QStringLiteral("e.g. GF/A, 260 µm"));
    area_ = new SiSpinBox(right);
    area_->setRange(0.001, 1000);
    area_->setDecimals(3);
    area_->setSuffix(QStringLiteral(" cm²"));
    electrodes_->lineEdit()->setPlaceholderText(QStringLiteral("e.g. Pt | Pt | Ag/AgCl"));
    // a cell's details belong to it: a name used before brings its own back, a new name starts empty (12-19: details
    // of an earlier cell showed on a fresh run)
    auto loadCell = [this](const QString &name) {
        QSettings st;
        const QString g = QStringLiteral("cells/%1/").arg(name.trimmed().isEmpty() ? QStringLiteral("Cell") : name.trimmed());
        const bool known = st.contains(g + QStringLiteral("area"));
        electrodes_->setCurrentIndex(-1);
        electrodes_->setCurrentText(known ? st.value(g + QStringLiteral("electrodes")).toString() : QString());
        electrolyte_->setText(known ? st.value(g + QStringLiteral("electrolyte")).toString() : QString());
        separator_->setText(known ? st.value(g + QStringLiteral("separator")).toString() : QString());
        area_->setValue(known ? st.value(g + QStringLiteral("area")).toDouble() : 1.0);
    };
    QSettings s;
    cellName_->setText(s.value("cell/name").toString());
    loadCell(cellName_->text());
    connect(cellName_, &QLineEdit::editingFinished, this, [this, loadCell] { loadCell(cellName_->text()); });
    cf->addRow(QStringLiteral("Electrodes"), electrodes_);
    cf->addRow(QStringLiteral("Electrolyte"), electrolyte_);
    cf->addRow(QStringLiteral("Separator"), separator_);
    cf->addRow(QStringLiteral("Electrode area"), area_);
    rv->addLayout(cf);
    rv->addSpacing(6);
    stepTitle_ = section(QString(), right);
    rv->addWidget(stepTitle_);
    auto *settingsScroll = new QScrollArea(right);
    settingsScroll->setFrameShape(QFrame::NoFrame);
    settingsScroll->setWidgetResizable(true);
    settingsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);   // only a long form scrolls, and only down
    settings_ = new QWidget(settingsScroll);
    settings_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);   // the panel's width, as before
    settingsScroll->setWidget(settings_);
    rv->addWidget(settingsScroll, 1);
    // run controls at the top right, under the cell name (as in every Libre* program)
    startWhy_ = muted(QString(), right);
    start_ = new QPushButton(QStringLiteral("Start"), right);
    start_->setObjectName(QStringLiteral("measure"));
    rv->insertWidget(rv->indexOf(box) + 1, start_);
    // the same run block as in Measure: Start, then Finish step now | Stop (disabled until a run)
    {
        auto *row = new QHBoxLayout;
        setupFinish_ = new QPushButton(QStringLiteral("Finish step now"), right);
        setupFinish_->setObjectName(QStringLiteral("clear"));
        setupStop_ = new QPushButton(QStringLiteral("Stop"), right);
        setupStop_->setObjectName(QStringLiteral("stop"));
        setupFinish_->setEnabled(false);
        setupStop_->setEnabled(false);
        row->addWidget(setupFinish_);
        row->addWidget(setupStop_);
        rv->insertLayout(rv->indexOf(start_) + 1, row);
        connect(setupStop_, &QPushButton::clicked, this, &SetupView::stopRequested);
        connect(setupFinish_, &QPushButton::clicked, this, &SetupView::finishStepRequested);
    }
    rv->insertWidget(rv->indexOf(start_) + 2, startWhy_);
    sp->addWidget(right);
    keepSizes(sp, QStringLiteral("setup/split"));

    connect(methods_, &QListWidget::currentRowChanged, this, [this](int row) {
        QListWidgetItem *it = methods_->item(row);
        if (it && it->data(Qt::UserRole).isValid()) selectMethod(it->data(Qt::UserRole).toInt());
    });
    connect(steps_, &QListWidget::currentRowChanged, this, [this] { rebuildSettings(); });
    connect(remove_, &QPushButton::clicked, this, [this] {
        const int k = current();
        if (k < 0 || seq_.steps.size() <= 1) return;
        seq_.steps.removeAt(k);
        rebuildSteps();
        steps_->setCurrentRow(std::min(k, int(seq_.steps.size()) - 1));
    });
    auto move = [this](int d) {
        const int k = current(), j = k + d;
        if (k < 0 || j < 0 || j >= seq_.steps.size()) return;
        seq_.steps.swapItemsAt(k, j);
        rebuildSteps();
        steps_->setCurrentRow(j);
    };
    connect(up_, &QPushButton::clicked, this, [move] { move(-1); });
    connect(down_, &QPushButton::clicked, this, [move] { move(1); });
    connect(start_, &QPushButton::clicked, this, [this] {
        QSettings s;
        s.setValue("cell/name", cellName_->text());
        const QString g = QStringLiteral("cells/%1/").arg(cellName_->text().trimmed().isEmpty() ? QStringLiteral("Cell") : cellName_->text().trimmed());
        s.setValue(g + QStringLiteral("electrodes"), electrodes_->currentText());
        s.setValue(g + QStringLiteral("electrolyte"), electrolyte_->text());
        s.setValue(g + QStringLiteral("separator"), separator_->text());
        s.setValue(g + QStringLiteral("area"), area_->value());
        emit startRequested();
    });
    connect(cellName_, &QLineEdit::textChanged, this, [this] { updateChecks(); });
    QSettings settings;
    QString key = settings.value("setup/methodKey").toString();
    if (key.isEmpty()) {
        const int index = settings.value("setup/method", 3).toInt();
        const int page = legacyPage(index);
        static const QStringList singles{"single/ocp", "single/eis", "single/hold", "single/current", "single/sweep"};
        key = page >= 0 ? QStringLiteral("page/") + pageTopic(page) : singles.value(index - 11);
    }
    const auto selected = std::find_if(entries.cbegin(), entries.cend(), [&](const MethodEntry &e) { return methodKey(e) == key; });
    selectMethod(selected == entries.cend() ? 0 : int(selected - entries.cbegin()));
}

// a low screen (1366 × 768): the rows closer together, so the settings of a step need no scrolling
void SetupView::resizeEvent(QResizeEvent *e) {
    for (QFormLayout *f : {cellForm_, form_})
        if (f) f->setVerticalSpacing(height() < 650 ? 1 : 5);
    QWidget::resizeEvent(e);
}

bool SetupView::eventFilter(QObject *o, QEvent *e) {
    if (o == methodSearch_ && e->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Down) {
        for (int r = 0; r < methods_->count(); ++r)
            if (!methods_->item(r)->isHidden() && methods_->item(r)->data(Qt::UserRole).isValid()) {
                methods_->setCurrentRow(r);
                methods_->setFocus();
                return true;
            }
    }
    if (e->type() == QEvent::Resize && (o == seqCard_ || o == steps_->viewport())) QTimer::singleShot(0, this, [this] { arrangeSequence(); });
    return QWidget::eventFilter(o, e);
}

CellRecord SetupView::cell() const {
    CellRecord c;
    c.name = cellName_->text().trimmed().isEmpty() ? QStringLiteral("Cell") : cellName_->text().trimmed();
    c.electrodes = electrodes_->currentText();
    c.electrolyte = electrolyte_->text();
    c.separator = separator_->text();
    c.areaCm2 = area_->value();
    return c;
}

int SetupView::current() const { return steps_->currentRow(); }

void SetupView::selectMethod(int entry) {
    const QVector<MethodEntry> entries = methodEntries();
    if (entry < 0 || entry >= entries.size()) return;
    entry_ = entry;
    QSettings().setValue("setup/methodKey", methodKey(entries[entry]));
    const MethodEntry &m = entries[entry];
    seq_ = !m.key.isEmpty() ? kineticsSequence(m.key) : m.page >= 0 ? defaultSequence(m.page) : singleTechnique(m.technique);
    for (int r = 0; r < methods_->count(); ++r)
        if (methods_->item(r)->data(Qt::UserRole).toInt() == entry && methods_->item(r)->data(Qt::UserRole).isValid()) {
            methods_->blockSignals(true);
            methods_->setCurrentRow(r);
            methods_->scrollToItem(methods_->item(r));
            methods_->blockSignals(false);
        }
    rebuildSteps();
    // the step most often changed: the polarisation (transference), else the first that isn't a rest
    int pick = 0;
    for (int k = 0; k < seq_.steps.size(); ++k)
        if (seq_.steps[k].step.kind == Technique::Hold) pick = k;
    if (pick == 0 && seq_.steps.size() > 1 && seq_.steps[0].step.kind == Technique::Ocp) pick = 1;
    steps_->setCurrentRow(pick);
}

void SetupView::setRunning(bool running) {
    setupFinish_->setEnabled(running);
    setupStop_->setEnabled(running);
}

void SetupView::setCanStart(bool can, const QString &why) {
    start_->setEnabled(can);
    startWhy_->setText(why);
    startWhy_->setVisible(!can && !why.isEmpty());
}

QString timeWord(const Sequence &s);

void SetupView::rebuildSteps() {
    const int keep = current();
    steps_->blockSignals(true);
    steps_->clear();
    for (int k = 0; k < seq_.steps.size(); ++k) {
        const SequenceStep &q = seq_.steps[k];
        auto *it = new QListWidgetItem(steps_);
        auto *w = new QFrame;
        w->setObjectName(QStringLiteral("stepCard"));
        auto *hl = new QHBoxLayout(w);
        hl->setContentsMargins(12, 6, 12, 6);
        hl->setSpacing(10);
        auto *n = new QLabel(QString::number(k + 1), w);
        n->setObjectName(QStringLiteral("stepNo"));
        n->setAlignment(Qt::AlignCenter);
        n->setFixedSize(22, 22);
        auto *tag = new QLabel(techniqueTag(q.step), w);
        tag->setObjectName(QStringLiteral("techTag"));
        tag->setAlignment(Qt::AlignCenter);
        tag->setFixedWidth(48);
        auto *text = new QLabel(QStringLiteral("%1<br><span style='color:%3;font-size:12px'>%2</span>")
                                    .arg(q.step.name.toHtmlEscaped(), stepSummary(q).toHtmlEscaped(), Theme::current().muted.name()),
                                w);
        text->setTextFormat(Qt::RichText);
        text->setWordWrap(true);
        hl->addWidget(n);
        hl->addWidget(tag);
        hl->addWidget(text, 1);
        if (q.analysed) {
            // the step the result is calculated from (12-21: "analysed" read as if it had run)
            auto *a = new QLabel(QStringLiteral("→ result"), w);
            a->setToolTip(QStringLiteral("The result is calculated from this step's data"));
            a->setProperty("role", "muted");
            hl->addWidget(a);
        }
        it->setSizeHint(QSize(100, 54));
        steps_->setItemWidget(it, w);
    }
    steps_->blockSignals(false);
    if (keep >= 0 && keep < seq_.steps.size()) steps_->setCurrentRow(keep);
    const int files = int(seq_.steps.size());
    seqTitle_->setText(QStringLiteral("%1 · sequence").arg(seq_.name));
    seqInfo_->setText(QStringLiteral("%1 %2, %3 step%4").arg(timeWord(seq_), duration(seq_.expectedSeconds())).arg(files).arg(files == 1 ? QString() : QStringLiteral("s")));
    remove_->setEnabled(seq_.steps.size() > 1);
    updateChecks();
    arrangeSequence();
}

// a narrow window: the duration under the title, each step as high as its text needs
void SetupView::arrangeSequence() {
    const QMargins m = seqCard_->layout()->contentsMargins();
    const int room = seqCard_->width() - m.left() - m.right();
    const int title = seqTitle_->fontMetrics().horizontalAdvance(seqTitle_->text()) + 4;
    const int info = seqInfo_->fontMetrics().horizontalAdvance(seqInfo_->text()) + 4;
    seqInfo_->setWordWrap(info > room);   // a narrow window: on two lines, not cut
    seqTop_->setDirection(title + seqTop_->spacing() + info > room ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    fitItems(steps_, 54);
    // the list as wide as its longest name (the scroll bar beside it)
    methods_->ensurePolished();
    const int need = methods_->sizeHintForColumn(0) + methods_->verticalScrollBar()->sizeHint().width() + 2 * methods_->frameWidth() + 2;
    if (methods_->minimumWidth() != need) methods_->setMinimumWidth(need);
}

void SetupView::rebuildSettings() {
    const int k = current();
    delete settings_->layout();
    for (QWidget *w : settings_->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
        w->blockSignals(true);   // an old field's last edit (focus leaving it) must not write into the new step
        w->hide();
        w->deleteLater();
    }
    up_->setEnabled(k > 0);
    down_->setEnabled(k >= 0 && k + 1 < seq_.steps.size());
    if (k < 0 || k >= seq_.steps.size()) {
        stepTitle_->clear();
        return;
    }
    SequenceStep &q = seq_.steps[k];
    stepTitle_->setText(QStringLiteral("STEP %1 · %2 (%3)").arg(k + 1).arg(q.step.name.toUpper(), techniqueTag(q.step)));
    form_ = new QFormLayout(settings_);
    form_->setContentsMargins(0, 0, 0, 0);
    form_->setHorizontalSpacing(10);
    form_->setVerticalSpacing(height() < 650 ? 1 : 5);
    form_->setRowWrapPolicy(QFormLayout::WrapLongRows);   // a narrow panel: the field under its name, not cut
    auto changed = [this, k] {
        // refresh the step's card without losing the form
        const SequenceStep &q = seq_.steps[k];
        if (QListWidgetItem *it = steps_->item(k))
            if (auto *w = steps_->itemWidget(it))
                for (QLabel *l : w->findChildren<QLabel *>())
                    if (l->textFormat() == Qt::RichText)
                        l->setText(QStringLiteral("%1<br><span style='color:%3;font-size:12px'>%2</span>")
                                       .arg(q.step.name.toHtmlEscaped(), stepSummary(q).toHtmlEscaped(), Theme::current().muted.name()));
        QTimer::singleShot(0, this, [this] { arrangeSequence(); });
        seqInfo_->setText(QStringLiteral("%1 %2, %3 step%4").arg(timeWord(seq_), duration(seq_.expectedSeconds())).arg(seq_.steps.size()).arg(seq_.steps.size() == 1 ? QString() : QStringLiteral("s")));
        updateChecks();
    };
    // each field writes through the step's index, looked up when it changes (never a pointer kept into the sequence)
    auto num = [&](const QString &label, double v, double lo, double hi, int dec, const QString &suffix,
                   std::function<void(SequenceStep &, double)> set) {
        auto *b = new SiSpinBox(settings_);
        b->setRange(lo, hi);
        b->setDecimals(dec);
        b->setSuffix(suffix);
        b->setValue(v);
        b->setKeyboardTracking(false);
        connect(b, &QDoubleSpinBox::valueChanged, this, [this, k, set, changed](double x) {
            if (k >= seq_.steps.size()) return;
            set(seq_.steps[k], x);
            changed();
        });
        form_->addRow(label, b);
        return b;
    };
    auto vsBox = [&](bool vsOcp) {
        auto *c = new QComboBox(settings_);
        c->addItems({QStringLiteral("open circuit"), QStringLiteral("reference")});
        c->setCurrentIndex(vsOcp ? 0 : 1);
        connect(c, &QComboBox::currentIndexChanged, this, [this, k, changed](int i) {
            seq_.steps[k].step.vsOcp = i == 0;
            changed();
        });
        form_->addRow(QStringLiteral("Potential against"), c);
    };
    auto plausible = [](QDoubleSpinBox *b, double lo, double hi) {
        if (auto *si = qobject_cast<SiSpinBox *>(b)) si->setPlausible(lo, hi);
    };
    const Step *s = &q.step;   // for reading the current values only
    switch (s->kind) {
    case Technique::Ocp:
        num(s->settleMvPerMin > 0 ? QStringLiteral("Rest at most") : QStringLiteral("Rest"), s->duration / 60, 0.1, 10000, 1, QStringLiteral(" min"), [](SequenceStep &q_, double x) { q_.step.duration = x * 60; });
        num(QStringLiteral("Point every"), s->interval, 0.01, 3600, 2, QStringLiteral(" s"), [](SequenceStep &q_, double x) { q_.step.interval = x; });
        num(QStringLiteral("Stable when drift is below"), s->settleMvPerMin, 0, 100, 2, QStringLiteral(" mV/min"), [this](SequenceStep &q_, double x) {
            if ((x > 0) != (q_.step.settleMvPerMin > 0)) QTimer::singleShot(0, this, [this] { rebuildSettings(); });   // "at most" or the whole time
            q_.step.settleMvPerMin = x;
        })->setSpecialValueText(QStringLiteral("not used"));
        break;
    case Technique::Eis:
        // usual ranges (outside them the field warns, e.g. a typed m for M): spectra 1 mHz to 100 kHz, 1-50 mV rms
        plausible(num(QStringLiteral("Start frequency"), s->fStart, 1e-4, 1e5, 4, QStringLiteral(" Hz"), [](SequenceStep &q_, double x) { q_.step.fStart = x; }), 1e-3, 1e5);
        plausible(num(QStringLiteral("End frequency"), s->fEnd, 1e-4, 1e5, 4, QStringLiteral(" Hz"), [](SequenceStep &q_, double x) { q_.step.fEnd = x; }), 1e-3, 1e5);
        num(QStringLiteral("Points per decade"), s->perDecade, 1, 100, 0, QString(), [](SequenceStep &q_, double x) { q_.step.perDecade = x; });
        plausible(num(QStringLiteral("Amplitude"), s->vacMv, 0.1, 1000, 1, QStringLiteral(" mV rms"), [](SequenceStep &q_, double x) { q_.step.vacMv = x; }), 1, 50);
        num(QStringLiteral("DC potential"), s->vdc * 1e3, -10000, 10000, 1, QStringLiteral(" mV"), [](SequenceStep &q_, double x) { q_.step.vdc = x / 1e3; });
        if (std::isfinite(s->msTo)) {   // Mott-Schottky: the DC potential steps to here
            num(QStringLiteral("DC potential to"), s->msTo * 1e3, -10000, 10000, 1, QStringLiteral(" mV"), [](SequenceStep &q_, double x) { q_.step.msTo = x / 1e3; });
            num(QStringLiteral("Potential step"), s->msStep * 1e3, 1, 1000, 1, QStringLiteral(" mV"), [](SequenceStep &q_, double x) { q_.step.msStep = x / 1e3; });
        }
        vsBox(s->vsOcp);
        num(QStringLiteral("Cell temperature"), std::isfinite(s->tempC) ? s->tempC : -100, -100, 300, 1, QStringLiteral(" °C"),
            [](SequenceStep &q_, double x) { q_.step.tempC = x <= -100 ? kNaN : x; })
            ->setSpecialValueText(QStringLiteral("not stated"));
        {   // what a thermometer measures now, under the field (beside it there is no room): only shown, never filled in
            auto *now = new QLabel(settings_);
            now->setObjectName(QStringLiteral("temperatureNow"));
            now->setProperty("role", "muted");
            form_->addRow(QString(), now);
            auto *timer = new QTimer(now);
            const auto show = [this, now] { now->setText(temperatureNow_ ? temperatureNow_() : QString()); };
            connect(timer, &QTimer::timeout, now, show);
            timer->start(1000);
            show();
        }
        break;
    case Technique::Hold:
        if (s->coulometry || s->steps > 0) {   // chronocoulometry (a double step) or PITT (potential steps)
            num(s->steps > 0 ? QStringLiteral("Start potential") : QStringLiteral("Potential 1"), s->value * 1e3, -10000, 10000, 1, QStringLiteral(" mV"),
                [](SequenceStep &q_, double x) { q_.step.value = x / 1e3; });
            vsBox(s->vsOcp);
            if (s->steps > 0) {
                num(QStringLiteral("Potential steps"), s->steps, 1, 1000, 0, QString(), [](SequenceStep &q_, double x) { q_.step.steps = int(x); });
                num(QStringLiteral("Size of each step"), s->stepV * 1e3, -1000, 1000, 1, QStringLiteral(" mV"), [](SequenceStep &q_, double x) { q_.step.stepV = x / 1e3; });
                num(QStringLiteral("Time at each step"), s->duration / 60, 0.1, 10000, 1, QStringLiteral(" min"), [](SequenceStep &q_, double x) { q_.step.duration = x * 60; });
                num(QStringLiteral("Point every"), s->interval, 0.01, 3600, 2, QStringLiteral(" s"), [](SequenceStep &q_, double x) { q_.step.interval = x; });
            } else {
                num(QStringLiteral("Time at potential 1"), s->duration, 0.01, 100000, 3, QStringLiteral(" s"), [](SequenceStep &q_, double x) { q_.step.duration = x; });
                num(QStringLiteral("Potential 2"), s->step2V * 1e3, -10000, 10000, 1, QStringLiteral(" mV"), [](SequenceStep &q_, double x) { q_.step.step2V = x / 1e3; });
                num(QStringLiteral("Time at potential 2"), s->step2S, 0, 100000, 3, QStringLiteral(" s"), [](SequenceStep &q_, double x) { q_.step.step2S = x; })
                    ->setSpecialValueText(QStringLiteral("none"));
                num(QStringLiteral("Point every"), s->interval * 1e3, 0.1, 1e6, 1, QStringLiteral(" ms"), [](SequenceStep &q_, double x) { q_.step.interval = x / 1e3; });
            }
            break;
        }
        num(QStringLiteral("Potential"), s->value * 1e3, -10000, 10000, 1, QStringLiteral(" mV"), [](SequenceStep &q_, double x) { q_.step.value = x / 1e3; });
        vsBox(s->vsOcp);
        num(QStringLiteral("Duration"), s->duration / 60, 0.1, 60000, 1, QStringLiteral(" min"), [](SequenceStep &q_, double x) { q_.step.duration = x * 60; });
        num(QStringLiteral("Point every"), s->interval, 0.01, 3600, 2, QStringLiteral(" s"), [](SequenceStep &q_, double x) { q_.step.interval = x; });
        num(QStringLiteral("Spectrum every"), q.eisEveryS / 60, 0, 10000, 0, QStringLiteral(" min"), [](SequenceStep &q_, double x) { q_.eisEveryS = x * 60; })
            ->setSpecialValueText(QStringLiteral("none"));
        if (seq_.page == PageTransference) {   // t₊ is the transference number's
            auto *c = new QCheckBox(QStringLiteral("Stop when t₊ is steady"), settings_);
            c->setChecked(q.untilSteady);
            c->setToolTip(QStringLiteral("t₊ is estimated from each spectrum during the polarisation; the run ends when two in a row "
                                         "agree within 0.01 (after at least 2 h). Duration is then the longest it may take."));
            connect(c, &QCheckBox::toggled, this, [this, k, changed](bool on) {
                if (k >= seq_.steps.size()) return;
                seq_.steps[k].untilSteady = on;
                changed();
            });
            form_->addRow(c);
        }
        break;
    case Technique::Current:
        num(QStringLiteral("Current"), s->value * 1e6, -1e6, 1e6, 3, QStringLiteral(" µA"), [](SequenceStep &q_, double x) { q_.step.value = x / 1e6; });
        if (s->pulses > 0) {   // GITT
            num(QStringLiteral("Number of pulses"), s->pulses, 1, 10000, 0, QString(), [](SequenceStep &q_, double x) { q_.step.pulses = int(x); });
            num(QStringLiteral("Pulse length"), s->duration / 60, 0.01, 10000, 2, QStringLiteral(" min"), [](SequenceStep &q_, double x) { q_.step.duration = x * 60; });
            num(QStringLiteral("Rest after each pulse"), s->restS / 60, 0, 100000, 1, QStringLiteral(" min"), [](SequenceStep &q_, double x) { q_.step.restS = x * 60; });
            num(QStringLiteral("Point every"), s->interval, 0.01, 3600, 2, QStringLiteral(" s"), [](SequenceStep &q_, double x) { q_.step.interval = x; });
            break;
        }
        {
            const bool was = s->reverseS > 0;
            num(QStringLiteral("Reverse every"), s->reverseS / 60, 0, 10000, 1, QStringLiteral(" min"), [this, was](SequenceStep &q_, double x) {
                q_.step.reverseS = x * 60;
                if ((q_.step.reverseS > 0) != was) QTimer::singleShot(0, this, [this] { rebuildSettings(); });   // other fields apply
            })->setSpecialValueText(QStringLiteral("never"));
        }
        if (s->reverseS > 0)
            num(QStringLiteral("Cycles"), s->cycles, 1, 1000, 0, QString(), [](SequenceStep &q_, double x) { q_.step.cycles = int(x); });
        if (s->reverseS > 0 && (seq_.page == PageTransference || q.stableIfPct > 0)) {   // conditioning in rounds
            num(QStringLiteral("Repeat until R is steady within"), q.stableIfPct, 0, 100, 1, QStringLiteral(" %"), [](SequenceStep &q_, double x) { q_.stableIfPct = x; })
                ->setSpecialValueText(QStringLiteral("once"));
            num(QStringLiteral("Repeat at most"), q.maxRounds, 1, 100, 0, QStringLiteral(" rounds"), [](SequenceStep &q_, double x) { q_.maxRounds = int(x); });
        } else if (s->reverseS <= 0) {
            num(QStringLiteral("Duration"), s->duration / 3600, 0.01, 1000, 2, QStringLiteral(" h"), [](SequenceStep &q_, double x) { q_.step.duration = x * 3600; });
        }
        num(QStringLiteral("Point every"), s->interval, 0.01, 3600, 2, QStringLiteral(" s"), [](SequenceStep &q_, double x) { q_.step.interval = x; });
        break;
    case Technique::Sweep:
        if (s->pulse != Step::NoPulse) {   // differential pulse or square wave
            const bool dpv = s->pulse == Step::Dpv;
            num(QStringLiteral("Start potential"), s->vInit, -10, 10, 3, QStringLiteral(" V"), [](SequenceStep &q_, double x) { q_.step.vInit = x; });
            num(QStringLiteral("End potential"), s->v1, -10, 10, 3, QStringLiteral(" V"), [](SequenceStep &q_, double x) { q_.step.v1 = x; });
            vsBox(s->vsOcp);
            num(QStringLiteral("Potential step"), s->vStep * 1e3, 0.1, 100, 1, QStringLiteral(" mV"), [](SequenceStep &q_, double x) { q_.step.vStep = x / 1e3; });
            num(dpv ? QStringLiteral("Pulse height") : QStringLiteral("Amplitude"), s->pulseMv, 0.1, 1000, 1, QStringLiteral(" mV"),
                [](SequenceStep &q_, double x) { q_.step.pulseMv = x; });
            if (dpv) {
                num(QStringLiteral("Pulse width"), s->pulseS * 1e3, 1, 10000, 0, QStringLiteral(" ms"), [](SequenceStep &q_, double x) { q_.step.pulseS = x / 1e3; });
                num(QStringLiteral("Period"), s->periodS, 0.01, 100, 2, QStringLiteral(" s"), [](SequenceStep &q_, double x) { q_.step.periodS = x; });
            } else {
                num(QStringLiteral("Frequency"), 1 / (2 * s->pulseS), 0.1, 10000, 1, QStringLiteral(" Hz"), [](SequenceStep &q_, double x) { q_.step.pulseS = 1 / (2 * x); });
            }
            num(QStringLiteral("Concentration"), std::isfinite(s->conc) ? s->conc : -1, -1, 1e9, 3, QStringLiteral(" ") + s->concUnit,
                [](SequenceStep &q_, double x) { q_.step.conc = x < 0 ? kNaN : x; })
                ->setSpecialValueText(QStringLiteral("not stated"));
            break;
        }
        num(QStringLiteral("Start potential"), s->vInit, -10, 10, 3, QStringLiteral(" V"), [](SequenceStep &q_, double x) { q_.step.vInit = x; });
        num(s->lsv ? QStringLiteral("End potential") : QStringLiteral("Potential limit 1"), s->v1, -10, 10, 3, QStringLiteral(" V"), [](SequenceStep &q_, double x) { q_.step.v1 = x; });
        if (!s->lsv) {
            num(QStringLiteral("Potential limit 2"), s->v2, -10, 10, 3, QStringLiteral(" V"), [](SequenceStep &q_, double x) { q_.step.v2 = x; });
            num(s->rates.size() > 1 ? QStringLiteral("Cycles per scan rate") : QStringLiteral("Cycles"), s->cycles, 1, 1000, 0, QString(), [](SequenceStep &q_, double x) { q_.step.cycles = int(x); });
        }
        vsBox(s->vsOcp);
        if (s->lsv) {
            num(QStringLiteral("Scan rate"), s->rate * 1e3, 0.001, 100000, 3, QStringLiteral(" mV/s"), [](SequenceStep &q_, double x) { q_.step.rate = x / 1e3; });
        } else {
            // several scan rates in turn, one file: "10, 20, 50, 100"
            QStringList cur;
            for (double r : sweepRates(*s)) cur << QString::number(r * 1e3, 'g', 6);
            auto *e = new QLineEdit(cur.join(QStringLiteral(", ")), settings_);
            e->ensurePolished();
            e->setMinimumWidth(e->fontMetrics().horizontalAdvance(e->text()) + 22);
            e->setToolTip(QStringLiteral("One or more scan rates in mV/s, run in turn (each for all cycles) and saved in one file"));
            connect(e, &QLineEdit::editingFinished, this, [this, k, e, changed] {
                if (k >= seq_.steps.size()) return;
                QVector<double> rs;
                for (const QString &t : rateTokens(e->text())) {
                    bool ok = false;
                    const double x = QString(t).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);
                    if (ok && x >= 0.001 && x <= 100000) rs << x / 1e3;
                }
                Step &st = seq_.steps[k].step;
                if (rs.isEmpty()) rs = {st.rate};
                if ((rs.size() > 1) != (st.rates.size() > 1)) QTimer::singleShot(0, this, [this] { rebuildSettings(); });   // "per scan rate"
                st.rate = rs.first();
                st.rates = rs.size() > 1 ? rs : QVector<double>{};
                QStringList l;
                for (double r : rs) l << QString::number(r * 1e3, 'g', 6);
                e->setText(l.join(QStringLiteral(", ")));
                e->setCursorPosition(0);
                changed();
            });
            e->setCursorPosition(0);
            form_->addRow(QStringLiteral("Scan rates (mV/s)"), e);
        }
        num(QStringLiteral("Potential step"), s->vStep * 1e3, 0.01, 100, 2, QStringLiteral(" mV"), [](SequenceStep &q_, double x) { q_.step.vStep = x / 1e3; });
        if (s->rpm > 0 || seq_.topic == QLatin1String("rde"))   // rotating disc electrode
            num(QStringLiteral("Rotation"), s->rpm, 0, 10000, 0, QStringLiteral(" rpm"), [](SequenceStep &q_, double x) { q_.step.rpm = x; })
                ->setSpecialValueText(QStringLiteral("none"));
        if (s->apexI > 0 || s->tag == QLatin1String("CYCPOL"))   // cyclic polarisation: reverse at this current
            num(QStringLiteral("Reverse at current"), s->apexI * 1e3, 0, 1000, 2, QStringLiteral(" mA"), [](SequenceStep &q_, double x) { q_.step.apexI = x / 1e3; })
                ->setSpecialValueText(QStringLiteral("potential limit 1 only"));
        break;
    }
}

void SetupView::updateChecks() {
    // checks before Start: the settings a method's analysis depends on
    QStringList ok, warn, note;   // note: advice that is not a fault of the sequence
    const Theme &t = Theme::current();
    const SequenceStep *hold = nullptr, *eis = nullptr, *ocp = nullptr;
    for (const SequenceStep &q : seq_.steps) {
        if (q.step.kind == Technique::Hold && !hold) hold = &q;
        if (q.step.kind == Technique::Eis && !eis) eis = &q;
        if (q.step.kind == Technique::Ocp && !ocp) ocp = &q;
        if (q.step.kind == Technique::Eis && q.step.vacMv > 20)
            warn << QStringLiteral("%1: an amplitude above 20 mV may be outside the linear range.").arg(q.step.name);
    }
    if (seq_.page == PageTransference) {
        if (!hold || !eis) warn << QStringLiteral("The transference number needs a spectrum before, a polarisation and a spectrum after.");
        if (hold) {
            const double dv = std::abs(hold->step.value);
            if (dv <= 0.0257) ok << QStringLiteral("ΔV %1 mV is below RT/F (25.7 mV).").arg(dv * 1e3, 0, 'f', 0);
            else warn << QStringLiteral("ΔV %1 mV is above RT/F (25.7 mV): the method assumes a small polarisation.").arg(dv * 1e3, 0, 'f', 0);
            if (hold->step.duration < 3600) warn << QStringLiteral("A polarisation under 1 h rarely reaches steady state.");
            else ok << (hold->untilSteady ? QStringLiteral("At most %1 of polarisation; the program checks for steady state as it runs.")
                                    : QStringLiteral("%1 of polarisation; the program checks for steady state as it runs.")).arg(duration(hold->step.duration));
            if (hold->eisEveryS > 0) ok << QStringLiteral("Spectra during the polarisation show whether the interface changes.");
        }
        if (eis && eis->step.fEnd > 1) warn << QStringLiteral("Spectra ending above 1 Hz may miss the interface arc.");
        if (!ocp) warn << QStringLiteral("Without a rest first, the cell may still drift.");
        bool conditioned = false;
        for (const SequenceStep &q : seq_.steps)
            if (q.step.kind == Technique::Current && q.step.reverseS > 0) conditioned = true;
        if (conditioned) ok << QStringLiteral("The cell is conditioned (plating/stripping) before the spectrum.");
        // (12-21: conditioning isn't part of the method; no advice when it is left out)
    }
    if (seq_.page == PageConductivity || seq_.page == PageMacMullin || seq_.page == PageCellConstant) {
        if (eis && eis->step.fStart < 1e5) warn << QStringLiteral("Start at 100 kHz or higher to see the electrolyte's resistance.");
        else if (eis) ok << QStringLiteral("The spectrum starts high enough to read the electrolyte's resistance.");
    }
    if (seq_.page == PageCv) {
        for (const SequenceStep &q : seq_.steps) {
            if (q.step.kind != Technique::Sweep || q.step.lsv) continue;
            QVector<double> rs = sweepRates(q.step);
            std::sort(rs.begin(), rs.end());
            if (rs.size() >= 3 && rs.last() / rs.first() >= 4)
                ok << QStringLiteral("%1 scan rates over a factor of %2: enough for b and the capacitive share.").arg(rs.size()).arg(rs.last() / rs.first(), 0, 'g', 2);
            else
                warn << QStringLiteral("b and the capacitive share need three or more scan rates spanning a factor of four.");
            if (q.step.cycles < 2) warn << QStringLiteral("One cycle per rate: whether the electrode has settled cannot be checked.");
        }
    }
    if (!seq_.topic.isEmpty()) kineticsChecks(seq_, &ok, &warn);
    if (seq_.expectedSeconds() > 24 * 3600) warn << QStringLiteral("The sequence takes more than a day.");
    QString html;
    for (const QString &s : ok)
        html += QStringLiteral("<div style='margin-bottom:3px'><b style='color:%1'>Check</b> %2</div>").arg(t.green.name(), s.toHtmlEscaped());
    for (const QString &s : warn)
        html += QStringLiteral("<div style='margin-bottom:3px'><b style='color:%1'>Warning</b> %2</div>").arg(t.warn.name(), s.toHtmlEscaped());
    for (const QString &s : note)
        html += QStringLiteral("<div style='margin-bottom:3px'><b style='color:%1'>Note</b> %2</div>").arg(t.muted.name(), s.toHtmlEscaped());
    checks_->setText(html);
    checks_->setVisible(!html.isEmpty());
}

// "up to" when a step ends by itself (a rest until stable, conditioning or a polarisation until t₊ is steady)
QString timeWord(const Sequence &s) {   // whose time it is, and that it is the longest
    for (const SequenceStep &q : s.steps)
        if (q.untilSteady || q.inRounds() || q.step.settleMvPerMin > 0) return QStringLiteral("Whole sequence: up to");
    return QStringLiteral("Whole sequence: about");
}

// ------------------------------------------------------------------------------------------------------- Measure

MeasureView::MeasureView(QWidget *parent) : QWidget(parent) {
    auto *h = new QHBoxLayout(this);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(0);
    auto *sp = new QSplitter(this);
    sp->setChildrenCollapsible(false);
    h->addWidget(sp);

    QFrame *left = sidePanel("left", 250, this);
    auto *lv = new QVBoxLayout(left);
    lv->setContentsMargins(16, 14, 16, 14);
    lv->addWidget(section(QStringLiteral("Run"), left));
    QFrame *run = card(left);
    run->setObjectName(QStringLiteral("runCard"));
    auto *rl = new QVBoxLayout(run);
    rl->setContentsMargins(12, 10, 12, 10);
    runTitle_ = new QLabel(run);
    runTitle_->setProperty("role", "title");
    runTitle_->setWordWrap(true);
    runStep_ = muted(QString(), run);
    runBar_ = new QProgressBar(run);
    runBar_->setRange(0, 1000);
    rl->addWidget(runTitle_);
    rl->addWidget(runStep_);
    rl->addWidget(runBar_);
    lv->addWidget(run);
    lv->addSpacing(8);
    lv->addWidget(section(QStringLiteral("Instrument"), left));
    instrument_ = new QLabel(left);
    instrument_->setProperty("role", "mono");
    instrument_->setTextFormat(Qt::PlainText);
    lv->addWidget(instrument_);
    // a rest until stable: why it is still waiting (drifting, or the first minute), and how long it may take
    drawLater_ = new QTimer(this);
    drawLater_->setSingleShot(true);
    drawLater_->setInterval(250);
    connect(drawLater_, &QTimer::timeout, this, [this] {
        lastDraw_ = QDateTime::currentMSecsSinceEpoch();
        redraw();
    });
    settleBox_ = new QWidget(left);
    auto *sv = new QVBoxLayout(settleBox_);
    sv->setContentsMargins(0, 8, 0, 0);
    sv->setSpacing(4);
    sv->addWidget(section(QStringLiteral("Stability"), settleBox_));
    settle_ = new QLabel(settleBox_);
    settle_->setTextFormat(Qt::RichText);
    settle_->setWordWrap(true);
    settle_->setToolTip(QStringLiteral("The rest ends once the potential changes less than the limit over a minute, "
                                       "after the first minute. Finish step now ends it at once."));
    sv->addWidget(settle_);
    settleBox_->hide();
    lv->addWidget(settleBox_);
    lv->addStretch(1);
    sp->addWidget(left);

    auto *centre = new QWidget(this);
    auto *cv = new QVBoxLayout(centre);
    cv->setContentsMargins(14, 14, 14, 14);
    cv->setSpacing(10);
    QFrame *pc = card(centre);
    auto *pv = new QVBoxLayout(pc);
    pv->setContentsMargins(18, 12, 18, 12);
    auto *pt = new WrapRow(pc);
    plotTitle_ = new QLabel(pt);
    plotTitle_->setProperty("role", "title");
    plotInfo_ = new QLabel(pc);
    plotInfo_->setProperty("role", "mono");
    // impedance: Nyquist or Bode (a resistor's spectrum is one spot in Nyquist)
    nyquistBtn_ = new QPushButton(QStringLiteral("Nyquist"), pt);
    bodeBtn_ = new QPushButton(QStringLiteral("Bode"), pt);
    for (auto [b, v] : {std::pair{nyquistBtn_, 1}, std::pair{bodeBtn_, 2}}) {
        b->setCheckable(true);
        b->setVisible(false);
        b->setProperty("seg", true);
        b->setProperty("small", true);
        connect(b, &QPushButton::clicked, this, [this, v = v] {
            eisView_ = v;
            tempView_ = false;
            plot_->resetView();
            redraw();
        });
    }
    // with a thermometer: the step's temperatures instead (the spectrum's own two buttons lead back; other steps: Signal)
    signalBtn_ = new QPushButton(QStringLiteral("Signal"), pt);
    tempBtn_ = new QPushButton(QStringLiteral("Temperature"), pt);
    tempBtn_->setObjectName(QStringLiteral("liveTemperature"));
    for (auto [b, on] : {std::pair{signalBtn_, false}, std::pair{tempBtn_, true}}) {
        b->setCheckable(true);
        b->setVisible(false);
        b->setProperty("seg", true);
        b->setProperty("small", true);
        connect(b, &QPushButton::clicked, this, [this, on = on] {
            tempView_ = on;
            plot_->resetView();
            redraw();
        });
    }
    plotInfo_->setParent(pt);   // after the buttons
    pt->setLast(plotInfo_);
    pv->addWidget(pt);
    plot_ = new Plot(pc);
    pv->addWidget(plot_, 1);
    cv->addWidget(pc, 3);
    log_ = new QPlainTextEdit(centre);
    log_->setReadOnly(true);
    log_->setObjectName(QStringLiteral("runLog"));
    cv->addWidget(log_, 1);
    centre->setMinimumWidth(360);   // dragged side panels never crush the centre
    sp->addWidget(centre);

    QFrame *right = sidePanel("right", 330, this);
    auto *rv = new QVBoxLayout(right);
    rv->setContentsMargins(16, 14, 16, 14);
    rv->setSpacing(6);
    rv->addWidget(section(QStringLiteral("Cell"), right));
    cellTitle_ = new QLabel(right);
    cellTitle_->setProperty("role", "title");
    cellInfo_ = muted(QString(), right);
    rv->addWidget(cellTitle_);
    rv->addWidget(cellInfo_);
    stepList_ = new QListWidget(right);
    stepList_->setObjectName(QStringLiteral("runSteps"));
    stepList_->setSelectionMode(QAbstractItemView::NoSelection);
    stepList_->setFocusPolicy(Qt::NoFocus);
    stepList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    stepList_->viewport()->installEventFilter(this);
    rv->addWidget(stepList_, 1);
    // the run block, as in Set up: Start, then Finish step now | Stop; Show results under it
    measureStart_ = new QPushButton(QStringLiteral("Start"), right);
    measureStart_->setObjectName(QStringLiteral("measure"));
    measureStart_->setEnabled(false);
    rv->insertWidget(rv->indexOf(cellInfo_) + 1, measureStart_);
    connect(measureStart_, &QPushButton::clicked, this, &MeasureView::startRequested);
    results_ = new QPushButton(QStringLiteral("Show results"), right);
    results_->setProperty("primary", true);
    auto *bl = new QHBoxLayout;
    finish_ = new QPushButton(QStringLiteral("Finish step now"), right);
    finish_->setObjectName(QStringLiteral("clear"));
    stop_ = new QPushButton(QStringLiteral("Stop"), right);
    stop_->setObjectName(QStringLiteral("stop"));
    bl->addWidget(finish_);
    bl->addWidget(stop_);
    rv->insertLayout(rv->indexOf(measureStart_) + 1, bl);
    rv->insertWidget(rv->indexOf(measureStart_) + 2, results_);
    sp->addWidget(right);
    keepSizes(sp, QStringLiteral("measure/split"));

    connect(stop_, &QPushButton::clicked, this, &MeasureView::stopRequested);
    connect(finish_, &QPushButton::clicked, this, &MeasureView::finishStepRequested);
    connect(results_, &QPushButton::clicked, this, &MeasureView::showResults);
    finish_->setEnabled(false);
    stop_->setEnabled(false);
    results_->setEnabled(false);   // keeps its place: Finish and Stop never move
    plot_->setPlaceholder(QStringLiteral("Set up a method and press Start"));
    runTitle_->setText(QStringLiteral("Nothing running"));
}

void MeasureView::begin(const Sequence &seq, const CellRecord &cell, const QString &instrument, double speed) {
    seq_ = seq;
    speed_ = std::max(1.0, speed);
    expected_ = seq.expectedSeconds();
    simT_ = 0;
    prevT_ = NAN;
    step_ = -1;
    pts_.clear();
    holdPts_.clear();
    readings_.clear();
    running_ = true;
    eisView_ = 0;
    tempView_ = false;
    sensors_.clear();
    stoppedAt_ = -1;
    stopReason_.clear();
    totalPoints_ = 0;
    plotInfo_->setStyleSheet(QString());
    runBar_->setValue(0);
    startedMs_ = QDateTime::currentMSecsSinceEpoch();
    runTitle_->setText(seq.name);
    cellTitle_->setText(cell.name);
    QStringList info;
    // only what was given (nothing left over from another cell)
    QStringList parts;
    if (!cell.electrodes.trimmed().isEmpty()) parts << cell.electrodes.trimmed();
    if (!cell.electrolyte.trimmed().isEmpty()) parts << cell.electrolyte.trimmed();
    parts << QStringLiteral("%1 cm²").arg(cell.areaCm2);
    info << parts.join(QStringLiteral(" · "));
    info << QStringLiteral("Started %1 · estimated finish %2").arg(hhmm(0), hhmm(expected_ / speed_));
    runBar_->setFormat(QStringLiteral("%p % of the time"));
    cellInfo_->setText(info.join('\n'));
    log_->clear();
    log(QStringLiteral("%1 on %2").arg(seq.name, instrument));
    finish_->setEnabled(true);
    stop_->setEnabled(true);
    results_->setEnabled(false);   // keeps its place: Finish and Stop never move
    markSteps();
}

void MeasureView::attach(Runner *r) {
    connect(r, &Runner::stepStarted, this, &MeasureView::onStep);
    connect(r, &Runner::sensorsSeen, this, [this](const QVector<TempSensor> &s) { sensors_ = s; });
    connect(r, &Runner::points, this, &MeasureView::onPoints);
    connect(r, &Runner::logLine, this, &MeasureView::log);
    connect(r, &Runner::stepDone, this, [this](int k, const QString &file) {
        Q_UNUSED(file);
        if (k == step_ && kind_ == Technique::Eis) log(QStringLiteral("%1: %2 points").arg(stepTitle_).arg(pts_.size()));
    });
}

void MeasureView::end(bool completed, const QString &error) {
    running_ = false;
    redraw();
    finish_->setEnabled(false);
    stop_->setEnabled(false);
    // a stopped run keeps its step marked as the one that did not finish (red, with the reason)
    if (!completed) {
        stoppedAt_ = std::clamp(step_, 0, int(seq_.steps.size()) - 1);
        stopReason_ = error.isEmpty() ? QStringLiteral("Stopped") : error;
    }
    step_ = int(seq_.steps.size());
    markSteps();
    QStringList info = cellInfo_->text().split('\n');
    info.last() = info.last().section(QStringLiteral(" · estimated"), 0, 0) + (completed ? QStringLiteral(" · finished %1") : QStringLiteral(" · stopped %1")).arg(hhmm(0));
    cellInfo_->setText(info.join('\n'));
    if (!instrument_->text().isEmpty()) instrument_->setText(QStringLiteral("Last point\n") + instrument_->text());
    runBar_->setValue(completed ? 1000 : runBar_->value());
    runStep_->setText(completed ? QStringLiteral("Finished") : QStringLiteral("Stopped: ") + stopReason_);
    log(completed ? QStringLiteral("Finished") : error.isEmpty() ? QStringLiteral("Stopped") : QStringLiteral("Stopped: ") + error);
    results_->setEnabled(totalPoints_ > 0 && (seq_.page >= 0 || !seq_.topic.isEmpty()));
    if (!completed && pts_.isEmpty()) plot_->setPlaceholder(QStringLiteral("Stopped: ") + stopReason_);
    // plainly over the plot: the run is over (a frozen plot otherwise looks like a hang)
    const Theme &t = Theme::current();
    const QString when = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm"));
    plotInfo_->setText(completed ? QStringLiteral("FINISHED %1").arg(when) : QStringLiteral("STOPPED %1").arg(when));
    plotInfo_->setStyleSheet(QStringLiteral("color:%1;font-weight:bold;").arg((completed ? t.green : t.bad).name()));
}

void MeasureView::log(const QString &t) {
    log_->appendPlainText(QStringLiteral("%1  %2").arg(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm")), t));
}

void MeasureView::onStep(int k, const QString &title) {
    const bool newStep = k != step_ || title != stepTitle_;
    if (!newStep) return;
    const bool resumeHold = k == step_ && kind_ == Technique::Eis && seq_.steps[k].step.kind == Technique::Hold &&
                            !title.startsWith(QLatin1String("Spectrum "));
    const Technique was = kind_;
    // spectra inside a step (during a hold, after each conditioning round) are impedance, whatever the step is
    kind_ = title.startsWith(QLatin1String("Spectrum ")) ? Technique::Eis : seq_.steps[k].step.kind;
    prevT_ = NAN;
    // a hold interrupted by spectra: keep its points, show them again when it continues
    if (was == Technique::Hold && kind_ == Technique::Eis && k == step_) holdPts_ = pts_;
    if (resumeHold) pts_ = holdPts_;
    else pts_.clear();
    if (!resumeHold && kind_ != Technique::Eis) holdPts_.clear();
    step_ = k;
    stepTitle_ = title;
    log(title);
    markSteps();
    showSettle();
    redraw();
}

namespace {
bool settling(const echem::Sequence &seq, int step, Technique kind) {
    return step >= 0 && step < seq.steps.size() && kind == Technique::Ocp && seq.steps[step].step.kind == Technique::Ocp &&
           seq.steps[step].step.settleMvPerMin > 0;
}
QString clock(double s) {
    const qint64 n = qint64(std::max(0.0, s));
    return n >= 3600 ? QStringLiteral("%1:%2:%3").arg(n / 3600).arg(n / 60 % 60, 2, 10, QLatin1Char('0')).arg(n % 60, 2, 10, QLatin1Char('0'))
                     : QStringLiteral("%1:%2").arg(n / 60).arg(n % 60, 2, 10, QLatin1Char('0'));
}
}  // namespace

void MeasureView::showSettle() {
    const bool on = settling(seq_, step_, kind_);
    settleBox_->setVisible(on);
    if (!on) return;
    const Theme &t = Theme::current();
    const Step &st = seq_.steps[step_].step;
    const SettleState ss = settleState(pts_, st.settleMvPerMin);
    QString head, colour;
    if (pts_.isEmpty()) head = QStringLiteral("Starting"), colour = t.muted.name();
    else if (ss.stable) head = QStringLiteral("Stable: the rest ends"), colour = t.green.name();
    else if (!std::isfinite(ss.drift) || !ss.minimumMet) head = QStringLiteral("First minute: measuring the drift"), colour = t.muted.name();
    else head = QStringLiteral("Still drifting"), colour = t.warn.name();
    const auto mv = [](double x, int d) { return std::isfinite(x) ? QString::number(x, 'f', d) : QStringLiteral("—"); };
    QStringList lines;
    lines << QStringLiteral("<b style='color:%1'>%2</b>").arg(colour, head);
    lines << QStringLiteral("Drift %1 mV/min, needs &lt; %2").arg(mv(ss.drift, ss.drift < 10 ? 2 : 1), QString::number(st.settleMvPerMin));
    lines << QStringLiteral("Spread %1 mV over the last minute").arg(mv(ss.spread, ss.spread < 10 ? 2 : 1));
    lines << QStringLiteral("%1 of at most %2").arg(duration(ss.elapsed), duration(st.duration));
    settle_->setText(lines.join(QStringLiteral("<br>")));
}

void MeasureView::setCanStart(bool can) { measureStart_->setEnabled(can); }

QJsonObject MeasureView::waitState() const {
    if (!settling(seq_, step_, kind_)) return {};
    const Step &st = seq_.steps[step_].step;
    const SettleState ss = settleState(pts_, st.settleMvPerMin);
    const auto num = [](double x) { return std::isfinite(x) ? QJsonValue(x) : QJsonValue(); };
    return QJsonObject{{QStringLiteral("step"), st.name},
                       {QStringLiteral("state"), ss.stable ? QStringLiteral("stable")
                                                 : !ss.minimumMet || !std::isfinite(ss.drift) ? QStringLiteral("first minute")
                                                                                               : QStringLiteral("drifting")},
                       {QStringLiteral("drift_mV_per_min"), num(ss.drift)},
                       {QStringLiteral("limit_mV_per_min"), st.settleMvPerMin},
                       {QStringLiteral("spread_mV"), num(ss.spread)},
                       {QStringLiteral("potential_V"), num(ss.potential)},
                       {QStringLiteral("elapsed_s"), ss.elapsed},
                       {QStringLiteral("max_s"), st.duration}};
}

void MeasureView::onPoints(int k, const QVector<Point> &v) {
    if (k != step_ || v.isEmpty()) return;
    for (const Point &p : v) {
        if (!std::isfinite(p.t)) continue;
        if (std::isfinite(prevT_) && p.t >= prevT_) simT_ += p.t - prevT_;
        prevT_ = p.t;
    }
    pts_ << v;
    totalPoints_ += v.size();
    const Point &p = v.last();
    QStringList r;
    if (kind_ == Technique::Eis) {
        r << QStringLiteral("f  %1").arg(engineering(p.f, QStringLiteral("Hz")))
          << QStringLiteral("|Z| %1").arg(engineering(std::abs(p.z), QStringLiteral("Ω")));
    }
    r << QStringLiteral("E  %1").arg(engineering(p.v, QStringLiteral("V"))) << QStringLiteral("I  %1").arg(engineering(p.i, QStringLiteral("A")));
    if (p.range >= 0) {   // Gamry's range n: full scale 10^(n-12) A, written as 10 mA, 100 µA, 1 nA
        static const char *const prefix[] = {"p", "n", "µ", "m", ""};
        const int e = p.range - 12, group = int(std::floor(e / 3.0));
        const int mant = int(std::lround(std::pow(10.0, e - 3 * group)));
        if (group >= -4 && group <= 0)
            r << QStringLiteral("Current range %1 %2A").arg(mant).arg(QString::fromUtf8(prefix[group + 4]));
    }
    instrument_->setText(r.join('\n'));
    showSettle();
    readings_ = QStringLiteral("E %1 · I %2").arg(engineering(p.v, QStringLiteral("V")), engineering(p.i, QStringLiteral("A")));
    emit readingsChanged();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - lastDraw_ > 200) {
        lastDraw_ = now;
        redraw();
    } else if (!drawLater_->isActive()) {
        drawLater_->start();
    }
}

bool MeasureView::eventFilter(QObject *o, QEvent *e) {
    if (e->type() == QEvent::Resize && o == stepList_->viewport()) QTimer::singleShot(0, this, [this] { fitItems(stepList_, 56); });
    return QWidget::eventFilter(o, e);
}

void MeasureView::markSteps() {
    stepList_->clear();
    const Theme &t = Theme::current();
    for (int k = 0; k < seq_.steps.size(); ++k) {
        const SequenceStep &q = seq_.steps[k];
        const bool failed = k == stoppedAt_, skipped = stoppedAt_ >= 0 && k > stoppedAt_;
        const QString mark = failed ? QStringLiteral("✗") : skipped ? QStringLiteral("–") : k < step_ ? QStringLiteral("✓") : QString::number(k + 1);
        auto *it = new QListWidgetItem(stepList_);
        auto *w = new QLabel;
        w->setTextFormat(Qt::RichText);
        const QColor c = failed ? t.bad : skipped ? t.faint : k < step_ ? t.green : k == step_ ? t.accent : t.faint;
        w->setText(QStringLiteral("<table><tr><td style='padding:2px 10px 0 4px'><b style='color:%1'>%2</b></td><td>%3<br>"
                                  "<span style='color:%4;font-size:12px'>%5</span></td></tr></table>")
                       .arg(c.name(), mark, q.step.name.toHtmlEscaped(), (failed ? t.bad : t.muted).name(),
                            (failed ? stopReason_ : stepSummary(q)).toHtmlEscaped()));
        w->setWordWrap(true);
        w->setContentsMargins(4, 4, 4, 4);
        if (k == step_) w->setStyleSheet(QStringLiteral("background:%1;border-radius:8px").arg(QColor(t.accent.red(), t.accent.green(), t.accent.blue(), 36).name(QColor::HexArgb)));
        it->setSizeHint(QSize(100, 56));
        stepList_->setItemWidget(it, w);
    }
    fitItems(stepList_, 56);
    if (step_ >= 0 && step_ < seq_.steps.size())
        runStep_->setText(QStringLiteral("Step %1 of %2: %3").arg(step_ + 1).arg(seq_.steps.size()).arg(stepTitle_));
}

void MeasureView::drawTemperatures() {
    const Theme &t = Theme::current();
    double tMax = 0, lowest = INFINITY, highest = -INFINITY;
    for (const Point &p : pts_) tMax = std::max(tMax, p.t);
    const bool hours = tMax > 2 * 3600;
    QVector<Plot::Series> all;
    QVector<int> order;   // those at the cell first
    for (bool cell : {true, false})
        for (int k = 0; k < sensors_.size(); ++k)
            if (sensors_[k].atCell == cell) order << k;
    for (int k : order) {
        Plot::Series s{{}, t.series(int(all.size())), true, false,
                       sensors_[k].internal ? sensors_[k].name : QStringLiteral("%1, %2").arg(sensors_[k].name, sensors_[k].atCell ? QStringLiteral("at the cell") : QStringLiteral("room"))};
        for (const Point &p : pts_)
            if (const double c = p.temps.value(k, kNaN); std::isfinite(c)) {
                s.pts << QPointF(p.t / (hours ? 3600 : 60), c);
                lowest = std::min(lowest, c), highest = std::max(highest, c);
            }
        if (!s.pts.isEmpty()) all << s;
    }
    if (!all.isEmpty())   // room above the curves for the legend: not drawn
        all << Plot::Series{{QPointF(all.first().pts.first().x(), highest + 0.3 * std::max(highest - lowest, 1.0))}, QColor(), false, false, QString(), {}, {}};
    plot_->setEqualScale(false);
    plot_->setLog(false, false);
    plot_->setRightLinear(false);
    plot_->setRightLabel({});
    plot_->setYBand(false);
    plot_->setMinYSpan(1);   // a sensor's last digit stays small
    plot_->setLabels(hours ? QStringLiteral("Time (h)") : QStringLiteral("Time (min)"), QStringLiteral("Temperature (°C)"));
    plot_->setSeries(all);
    plot_->setLatest(running_ && !all.isEmpty(), all.isEmpty() ? QPointF() : all.first().pts.last());
    if (all.isEmpty() && !pts_.isEmpty()) plot_->setPlaceholder(QStringLiteral("No temperature"));
}

void MeasureView::redraw() {
    const Theme &t = Theme::current();
    Plot::Series s;
    s.color = t.accent;
    s.line = kind_ != Technique::Eis;
    s.markers = kind_ == Technique::Eis;
    double tMax = 0;
    for (const Point &p : pts_) tMax = std::max(tMax, p.t);
    const bool hours = tMax > 2 * 3600;
    const double ts = hours ? 3600 : 60;
    const QString tl = hours ? QStringLiteral("Time (h)") : QStringLiteral("Time (min)");
    double minSpan = 0;
    bool band = false, bodeNow = false;
    QVector<Plot::Series> extra;
    bool currentLast = false;   // several scan rates: the current one drawn last (on top), the legend in rate order
    switch (kind_) {
    case Technique::Ocp:
        for (const Point &p : pts_) s.pts << QPointF(p.t / ts, p.v * 1e3);
        plot_->setLabels(tl, QStringLiteral("E (mV)"));
        // a stable cell looks flat: the axis spans at least twice the drift allowed in a minute (and 1 mV), so
        // microvolt noise is not drawn as a steep rise (12-19)
        if (step_ >= 0 && step_ < seq_.steps.size())
            minSpan = std::max(1.0, 2 * seq_.steps[step_].step.settleMvPerMin);
        // the green bar: where the potential may be now and the cell still count as stable
        if (settling(seq_, step_, kind_)) {
            const SettleState st = settleState(pts_, seq_.steps[step_].step.settleMvPerMin);
            if (std::isfinite(st.reference)) {
                const double ref = st.reference * 1e3, lim = st.limit;
                band = true;
                plot_->setYBand(true, ref - lim, ref + lim, QStringLiteral("stable range ±%1 mV/min").arg(lim, 0, 'g', 3));
            }
        }
        break;
    case Technique::Eis: {
        bool bode = eisView_ == 2;
        if (eisView_ == 0 && pts_.size() >= 3) {   // automatic: Bode when the points cluster on one spot
            double rlo = INFINITY, rhi = -INFINITY, ilo = INFINITY, ihi = -INFINITY, zmax = 0;
            for (const Point &p : pts_) {
                if (!std::isfinite(std::abs(p.z))) continue;
                rlo = std::min(rlo, p.z.real()), rhi = std::max(rhi, p.z.real());
                ilo = std::min(ilo, -p.z.imag()), ihi = std::max(ihi, -p.z.imag());
                zmax = std::max(zmax, std::abs(p.z));
            }
            bode = zmax > 0 && std::max(rhi - rlo, ihi - ilo) < 0.05 * zmax;
        }
        nyquistBtn_->setChecked(!bode && !tempView_);
        bodeBtn_->setChecked(bode && !tempView_);
        if (!bode) {
            for (const Point &p : pts_) s.pts << QPointF(p.z.real(), -p.z.imag());
            plot_->setLabels(QStringLiteral("Z′ (Ω)"), QStringLiteral("−Z″ (Ω)"));
            break;
        }
        Plot::Series ph;
        ph.color = t.series(1);
        ph.markers = true;
        ph.rightAxis = true;
        ph.label = QStringLiteral("−phase");
        s.label = QStringLiteral("|Z|");
        for (const Point &p : pts_) {
            s.pts << QPointF(p.f, std::abs(p.z));
            ph.pts << QPointF(p.f, -std::arg(p.z) * 180 / M_PI);
        }
        extra << ph;
        bodeNow = true;
        plot_->setLabels(QStringLiteral("f (Hz)"), QStringLiteral("|Z| (Ω)"));
        break;
    }
    case Technique::Hold:
        for (const Point &p : pts_) s.pts << QPointF(p.t / ts, p.i * 1e6);
        plot_->setLabels(tl, QStringLiteral("I (µA)"));
        break;
    case Technique::Current:
        for (const Point &p : pts_) s.pts << QPointF(p.t / ts, p.v);
        plot_->setLabels(tl, QStringLiteral("E (V)"));
        break;
    case Technique::Sweep: {
        // several scan rates in turn: one colour and legend entry per rate (as in the results), the current one last
        QVector<double> rs;
        int per = 1;
        if (step_ >= 0 && step_ < seq_.steps.size()) {
            rs = sweepRates(seq_.steps[step_].step);
            per = std::max(1, seq_.steps[step_].step.cycles);
        }
        if (rs.size() <= 1) {
            for (const Point &p : pts_) s.pts << QPointF(p.v, p.i * 1e6);
        } else {
            QVector<Plot::Series> byRate(rs.size());
            int last = 0;
            for (const Point &p : pts_) {
                const int k = std::clamp((std::max(1, p.cycle) - 1) / per, 0, int(rs.size()) - 1);
                byRate[k].pts << QPointF(p.v, p.i * 1e6);
                last = std::max(last, k);
            }
            for (int k = 0; k <= last; ++k) {
                Plot::Series &b = byRate[k];
                b.color = t.series(k);
                b.line = true;
                b.markers = false;
                b.label = QStringLiteral("%1 mV/s").arg(rs[k] * 1e3, 0, 'g', 4);
            }
            s = byRate[last];
            for (int k = 0; k < last; ++k) extra << byRate[k];
            currentLast = true;
        }
        plot_->setLabels(QStringLiteral("E (V)"), QStringLiteral("I (µA)"));
        break;
    }
    }
    nyquistBtn_->setVisible(kind_ == Technique::Eis);
    bodeBtn_->setVisible(kind_ == Technique::Eis);
    signalBtn_->setVisible(kind_ != Technique::Eis && !sensors_.isEmpty());
    signalBtn_->setChecked(!tempView_);
    tempBtn_->setVisible(!sensors_.isEmpty());
    tempBtn_->setChecked(tempView_);
    plot_->setEqualScale(kind_ == Technique::Eis && !bodeNow);
    plot_->setLog(bodeNow, bodeNow);
    plot_->setRightLinear(bodeNow);
    plot_->setRightLabel(bodeNow ? QStringLiteral("−phase (°)") : QString());
    plot_->setMinYSpan(minSpan);
    if (!band) plot_->setYBand(false);
    plot_->setSeries(currentLast ? extra + QVector<Plot::Series>{s} : QVector<Plot::Series>{s} + extra);
    plot_->setLatest(running_ && !s.pts.isEmpty(), s.pts.isEmpty() ? QPointF() : s.pts.last());
    plot_->setPlaceholder(!pts_.isEmpty() ? QString()
                          : stoppedAt_ >= 0 ? QStringLiteral("Stopped: ") + stopReason_
                                            : QStringLiteral("Waiting for the first point"));
    if (tempView_) drawTemperatures();
    plotTitle_->setText(stepTitle_);
    if (!pts_.isEmpty() && kind_ == Technique::Sweep && step_ >= 0 && step_ < seq_.steps.size()) {
        // a sweep: the scan rate and cycle now (several rates run in turn, the cycles numbered on across them)
        const Step &st = seq_.steps[step_].step;
        const QVector<double> rs = sweepRates(st);
        const int per = std::max(1, st.cycles), c = std::max(1, pts_.last().cycle);
        const int k = std::min(int(rs.size()) - 1, (c - 1) / per);
        QString t = stepTitle_ + QStringLiteral(" · %1 mV/s").arg(rs.value(k) * 1e3, 0, 'g', 4);
        if (rs.size() > 1) t += QStringLiteral(" (%1 of %2)").arg(k + 1).arg(rs.size());
        if (per > 1) t += QStringLiteral(" · cycle %1 of %2").arg((c - 1) % per + 1).arg(per);
        plotTitle_->setText(t);
    }
    if (step_ >= seq_.steps.size()) return;   // over: "FINISHED 14:05" and the full bar stay
    if (!pts_.isEmpty()) {
        const Point &p = pts_.last();
        plotInfo_->setText(kind_ == Technique::Eis ? QStringLiteral("%1 points, now at %2").arg(pts_.size()).arg(engineering(p.f, QStringLiteral("Hz")))
                                                   : QStringLiteral("%1 %2, after %3").arg(kind_ == Technique::Hold ? QStringLiteral("I") : QStringLiteral("E"), engineering(kind_ == Technique::Hold ? p.i : p.v,
                                                                                               kind_ == Technique::Hold ? QStringLiteral("A") : QStringLiteral("V")),
                                                                                   duration(p.t)));
    } else {
        plotInfo_->clear();
    }
    if (expected_ > 0) runBar_->setValue(int(std::min(1.0, simT_ / expected_) * 1000));
}
