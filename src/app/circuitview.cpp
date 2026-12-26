#include "circuitview.h"

#include "core/eis.h"
#include "theme.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>

#include <functional>

// ---- the tree

namespace {

QStringList splitTop(const QString &s, QChar sep) {
    QStringList parts;
    int depth = 0, from = 0;
    for (int i = 0; i < s.size(); ++i) {
        if (s[i] == '(') ++depth;
        else if (s[i] == ')') --depth;
        else if (s[i] == sep && depth == 0) {
            parts << s.mid(from, i - from);
            from = i + 1;
        }
    }
    parts << s.mid(from);
    return parts;
}

bool parseSeries(const QString &s, CircuitPart *out);

bool parseTerm(const QString &t, CircuitPart *out) {
    if (t.startsWith(QLatin1String("p(")) && t.endsWith(')')) {
        out->type = CircuitPart::Parallel;
        for (const QString &m : splitTop(t.mid(2, t.size() - 3), ',')) {
            CircuitPart k;
            if (!parseSeries(m, &k)) return false;
            if (k.type == CircuitPart::Parallel) out->kids << k.kids;   // p(p(a,b),c) = p(a,b,c)
            else out->kids << k;
        }
        return out->kids.size() >= 2;
    }
    static const QRegularExpression re(QStringLiteral("^(Ws|Wo|Tb|R|C|L|Q|W|G|T|H)(\\d+)$"));
    const auto m = re.match(t);
    if (!m.hasMatch()) return false;
    out->type = CircuitPart::Element;
    out->kind = m.captured(1);
    out->name = t;
    return true;
}

bool parseSeries(const QString &s, CircuitPart *out) {
    const QStringList terms = splitTop(s, '-');
    if (terms.size() == 1) return parseTerm(terms[0], out);
    out->type = CircuitPart::Series;
    for (const QString &t : terms) {
        CircuitPart k;
        if (!parseTerm(t, &k)) return false;
        out->kids << k;
    }
    return true;
}

QString subscript(const QString &name) {
    static const QString sub = QStringLiteral("₀₁₂₃₄₅₆₇₈₉");
    QString o;
    for (QChar c : name) o += c.isDigit() ? sub.at(c.digitValue()) : c;
    return o;
}

// remove one-member groups and groups of the same type inside each other
void normalise(CircuitPart *p) {
    for (CircuitPart &k : p->kids) normalise(&k);
    if (p->type == CircuitPart::Element) return;
    QVector<CircuitPart> kids;
    for (const CircuitPart &k : p->kids) {
        if (k.type == p->type) kids << k.kids;
        else if (k.type != CircuitPart::Element && k.kids.isEmpty()) continue;
        else kids << k;
    }
    p->kids = kids;
    if (p->kids.size() == 1) {
        const CircuitPart only = p->kids[0];
        *p = only;
    }
}

}  // namespace

bool parseCircuitParts(const QString &code, CircuitPart *out) {
    const QString c = QString(code).remove(' ');
    *out = CircuitPart{};
    if (c.isEmpty() || !parseSeries(c, out)) return false;
    normalise(out);
    return true;
}

QString circuitCode(const CircuitPart &root, bool renumber) {
    QMap<QString, int> next;
    std::function<QString(const CircuitPart &, bool)> code = [&](const CircuitPart &p, bool inParallel) -> QString {
        switch (p.type) {
        case CircuitPart::Element: {
            if (!renumber) return p.name;
            if (!next.contains(p.kind)) next[p.kind] = p.kind == QLatin1String("R") ? 0 : 1;
            return p.kind + QString::number(next[p.kind]++);
        }
        case CircuitPart::Series: {
            QStringList t;
            for (const CircuitPart &k : p.kids) t << code(k, false);
            Q_UNUSED(inParallel)
            return t.join('-');
        }
        case CircuitPart::Parallel: {
            QStringList t;
            for (const CircuitPart &k : p.kids) t << code(k, true);
            return QStringLiteral("p(%1)").arg(t.join(','));
        }
        }
        return {};
    };
    if (root.type != CircuitPart::Element && root.kids.isEmpty()) return {};
    return code(root, false);
}

// ---- the drawing

namespace {

// sizes in units of the element cell; scaled to the widget's font
constexpr double kElemW = 60, kElemH = 46, kElemMid = 32, kGap = 8, kRail = 14, kBranchGap = 4;

struct Box { double w = 0, h = 0, mid = 0; };

Box measure(const CircuitPart &p) {
    switch (p.type) {
    case CircuitPart::Element: return {kElemW, kElemH, kElemMid};
    case CircuitPart::Series: {
        Box b;
        double below = 0;
        for (int i = 0; i < p.kids.size(); ++i) {
            const Box k = measure(p.kids[i]);
            b.w += k.w + (i ? kGap : 0);
            b.mid = std::max(b.mid, k.mid);
            below = std::max(below, k.h - k.mid);
        }
        b.h = b.mid + below;
        return b;
    }
    case CircuitPart::Parallel: {
        Box b;
        double first = 0, last = 0;
        for (int i = 0; i < p.kids.size(); ++i) {
            const Box k = measure(p.kids[i]);
            b.w = std::max(b.w, k.w);
            if (i == 0) first = k.mid;
            if (i == p.kids.size() - 1) last = b.h + (i ? kBranchGap : 0) + k.mid;
            b.h += k.h + (i ? kBranchGap : 0);
        }
        b.w += 2 * kRail;
        b.mid = (first + last) / 2;
        return b;
    }
    }
    return {};
}

void drawSymbol(QPainter &g, const QString &kind, double x0, double y) {
    // the symbol sits between x0 + 15 and x0 + 45; leads from the cell's edges
    const double a = x0 + 15, b = x0 + 45, c = (a + b) / 2;
    auto line = [&g](double x1, double y1, double x2, double y2) { g.drawLine(QPointF(x1, y1), QPointF(x2, y2)); };
    if (kind == QLatin1String("R")) {
        line(x0, y, a, y);
        line(b, y, x0 + kElemW, y);
        g.drawRect(QRectF(a, y - 6, b - a, 12));
    } else if (kind == QLatin1String("C") || kind == QLatin1String("Q")) {
        line(x0, y, c - 3, y);
        line(c + 3, y, x0 + kElemW, y);
        if (kind == QLatin1String("C")) {
            line(c - 3, y - 10, c - 3, y + 10);
            line(c + 3, y - 10, c + 3, y + 10);
        } else {   // constant-phase element: two angled plates
            for (double dx : {-3.0, 3.0}) {
                line(c + dx + 3, y - 10, c + dx - 2, y);
                line(c + dx - 2, y, c + dx + 3, y + 10);
            }
        }
    } else if (kind == QLatin1String("L")) {
        line(x0, y, a, y);
        line(b, y, x0 + kElemW, y);
        QPainterPath path(QPointF(a, y));
        for (int i = 0; i < 3; ++i) path.arcTo(QRectF(a + i * 10, y - 6, 10, 12), 180, -180);
        g.drawPath(path);
    } else if (kind == QLatin1String("T") || kind == QLatin1String("Tb")) {
        // transmission line: the electrolyte in the pores on top (a resistor), the solid below, the pore wall between
        // (rungs: capacitors for blocking walls, boxes for walls with a reaction)
        const double l = x0 + 8, r = x0 + kElemW - 8, top = y - 8, bot = y + 8;
        line(x0, y, l, y);
        line(l, y, l, top);
        g.drawRect(QRectF(l, top - 3, r - l, 6));
        line(r, bot, r, y);
        line(r, y, x0 + kElemW, y);
        line(l + 4, bot, r, bot);
        for (int k = 0; k < 3; ++k) {
            const double rx = l + (r - l) * (k + 0.5) / 3;
            if (kind == QLatin1String("Tb")) {
                line(rx, top + 3, rx, y - 2);
                line(rx - 4, y - 2, rx + 4, y - 2);
                line(rx - 4, y + 2, rx + 4, y + 2);
                line(rx, y + 2, rx, bot);
            } else {
                line(rx, top + 3, rx, y - 3);
                g.drawRect(QRectF(rx - 3, y - 3, 6, 6));
                line(rx, y + 3, rx, bot);
            }
        }
    } else {   // Warburg, Gerischer, Havriliak–Negami: a box with the letter
        line(x0, y, a, y);
        line(b, y, x0 + kElemW, y);
        g.drawRect(QRectF(a, y - 8, b - a, 16));
        QFont f = g.font();
        QFont small = f;
        small.setPixelSize(std::max(7, f.pixelSize() - 3));
        g.setFont(small);
        g.drawText(QRectF(a, y - 8, b - a, 16), Qt::AlignCenter, kind);
        g.setFont(f);
    }
}

}  // namespace

CircuitDiagram::CircuitDiagram(QWidget *parent, bool selectable) : QWidget(parent), selectable_(selectable) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (selectable) setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void CircuitDiagram::setCircuit(const QString &code) {
    valid_ = parseCircuitParts(code, &root_);
    sel_.clear();
    updateGeometry();
    update();
}

void CircuitDiagram::setTree(const CircuitPart &root) {
    root_ = root;
    valid_ = true;
    updateGeometry();
    update();
}

void CircuitDiagram::select(const QVector<int> &path) {
    sel_ = path;
    update();
    emit selectionChanged();
}

QSize CircuitDiagram::sizeHint() const {
    const Box b = valid_ ? measure(root_) : Box{kElemW, kElemH, kElemMid};
    return QSize(int(b.w + 2 * kRail), int(std::max(b.h, kElemH) + 8));
}

QSize CircuitDiagram::minimumSizeHint() const {
    if (selectable_) return QSize(360, 160);
    const QSize s = sizeHint();
    return QSize(std::min(s.width(), 200), std::min(s.height(), 110));
}

void CircuitDiagram::paintEvent(QPaintEvent *) {
    QPainter g(this);
    g.setRenderHint(QPainter::Antialiasing);
    const Theme &t = Theme::current();
    hits_.clear();
    g.setFont(Theme::ui(12));
    const bool empty = valid_ && root_.type != CircuitPart::Element && root_.kids.isEmpty();
    if (!valid_ || empty) {
        g.setPen(t.muted);
        g.drawText(rect(), Qt::AlignCenter,
                   empty ? QStringLiteral("Empty: choose an element and add it") : QStringLiteral("Not a circuit the fit can read"));
        return;
    }
    const Box b = measure(root_);
    const double w = b.w + 2 * kRail, h = std::max(b.h, kElemH) + 8;
    scale_ = std::min({1.6, width() / w, height() / h});
    const double ox = (width() / scale_ - w) / 2, oy = (height() / scale_ - h) / 2;
    g.scale(scale_, scale_);
    const QPen wire(t.text, 1.4);
    g.setPen(wire);

    std::function<void(const CircuitPart &, double, double, double, const QVector<int> &)> draw =
        [&](const CircuitPart &p, double x, double top, double width, const QVector<int> &path) {
            const Box bx = measure(p);
            const double y = top + bx.mid;
            const QRectF area(x, top, width, bx.h);
            if (selectable_ && path == sel_ && !(sel_.isEmpty())) {
                g.save();
                QColor fill = t.accent;
                fill.setAlpha(45);
                g.setPen(QPen(t.accent, 1.2));
                g.setBrush(fill);
                g.drawRoundedRect(area.adjusted(-2, -2, 2, 2), 5, 5);
                g.restore();
            }
            switch (p.type) {
            case CircuitPart::Element: {
                const double x0 = x + (width - kElemW) / 2;   // centred, with wire either side
                g.drawLine(QPointF(x, y), QPointF(x0, y));
                g.drawLine(QPointF(x0 + kElemW, y), QPointF(x + width, y));
                drawSymbol(g, p.kind, x0, y);
                g.save();
                g.setPen(t.muted);
                g.drawText(QRectF(x0, top + 2, kElemW, 16), Qt::AlignCenter, subscript(p.name));
                g.restore();
                break;
            }
            case CircuitPart::Series: {
                double cx = x + (width - bx.w) / 2;
                g.drawLine(QPointF(x, y), QPointF(cx, y));
                for (int i = 0; i < p.kids.size(); ++i) {
                    const Box k = measure(p.kids[i]);
                    if (i) {
                        g.drawLine(QPointF(cx, y), QPointF(cx + kGap, y));
                        cx += kGap;
                    }
                    draw(p.kids[i], cx, y - k.mid, k.w, QVector<int>(path) << i);
                    cx += k.w;
                }
                g.drawLine(QPointF(cx, y), QPointF(x + width, y));
                break;
            }
            case CircuitPart::Parallel: {
                const double l = x + (width - bx.w) / 2 + kRail / 2, r = x + (width + bx.w) / 2 - kRail / 2;
                g.drawLine(QPointF(x, y), QPointF(l, y));
                g.drawLine(QPointF(r, y), QPointF(x + width, y));
                double cy = top, first = 0, last = 0;
                for (int i = 0; i < p.kids.size(); ++i) {
                    const Box k = measure(p.kids[i]);
                    if (i) cy += kBranchGap;
                    const double ky = cy + k.mid;
                    if (i == 0) first = ky;
                    last = ky;
                    g.drawLine(QPointF(l, ky), QPointF(l + kRail / 2, ky));
                    g.drawLine(QPointF(r - kRail / 2, ky), QPointF(r, ky));
                    draw(p.kids[i], l + kRail / 2, cy, r - l - kRail, QVector<int>(path) << i);
                    cy += k.h;
                }
                g.drawLine(QPointF(l, first), QPointF(l, last));
                g.drawLine(QPointF(r, first), QPointF(r, last));
                break;
            }
            }
            if (!path.isEmpty())
                hits_ << Hit{QRectF(area.x() * scale_, area.y() * scale_, area.width() * scale_, area.height() * scale_), path};
        };
    // terminals
    draw(root_, ox + kRail, oy + 4, b.w, {});
    g.setBrush(t.text);
    g.drawEllipse(QPointF(ox + kRail, oy + 4 + b.mid), 2.5, 2.5);
    g.drawEllipse(QPointF(ox + kRail + b.w, oy + 4 + b.mid), 2.5, 2.5);
    g.setPen(QPen(t.text, 1.4));
    g.drawLine(QPointF(ox + 4, oy + 4 + b.mid), QPointF(ox + kRail, oy + 4 + b.mid));
    g.drawLine(QPointF(ox + kRail + b.w, oy + 4 + b.mid), QPointF(ox + w - 4, oy + 4 + b.mid));
}

void CircuitDiagram::mousePressEvent(QMouseEvent *e) {
    if (!selectable_) return QWidget::mousePressEvent(e);
    // the smallest part under the pointer: elements before the groups around them
    QVector<int> best;
    double area = 1e18;
    for (const Hit &h : hits_)
        if (h.r.contains(e->position()) && h.r.width() * h.r.height() < area) {
            area = h.r.width() * h.r.height();
            best = h.path;
        }
    select(best);
}

// ---- the builder

namespace {

CircuitPart *at(CircuitPart *root, const QVector<int> &path) {
    CircuitPart *p = root;
    for (int i : path) {
        if (i < 0 || i >= p->kids.size()) return nullptr;
        p = &p->kids[i];
    }
    return p;
}

const char *kKinds[][2] = {{"R", "Resistor R"},          {"C", "Capacitor C"},   {"Q", "Constant-phase element Q"},
                           {"L", "Inductor L"},          {"W", "Warburg W (semi-infinite)"},
                           {"Ws", "Warburg Ws (short, transmissive)"}, {"Wo", "Warburg Wo (open, reflective)"},
                           {"G", "Gerischer G"}, {"T", "Transmission line T (porous electrode)"},
                           {"Tb", "Transmission line Tb (porous, blocking)"}, {"H", "Havriliak–Negami H"}};

}  // namespace

CircuitBuilder::CircuitBuilder(const QString &code, QWidget *parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("Build a circuit"));
    if (!parseCircuitParts(code, &root_)) root_ = CircuitPart{CircuitPart::Series, {}, {}, {}};
    auto *v = new QVBoxLayout(this);
    auto *hint = new QLabel(QStringLiteral("Click a part, then add an element in series or in parallel with it. "
                                           "Click empty space to work on the whole circuit."), this);
    hint->setWordWrap(true);
    v->addWidget(hint);
    diagram_ = new CircuitDiagram(this, true);
    diagram_->setMinimumSize(560, 220);
    v->addWidget(diagram_, 1);
    auto *row = new QHBoxLayout;
    kind_ = new QComboBox(this);
    for (const auto &k : kKinds) kind_->addItem(QString::fromUtf8(k[1]), QString::fromLatin1(k[0]));
    kind_->setCurrentIndex(2);
    kind_->setAccessibleName(QStringLiteral("Element"));
    row->addWidget(kind_, 1);
    auto *series = new QPushButton(QStringLiteral("Add in series"), this);
    auto *parallel = new QPushButton(QStringLiteral("Add in parallel"), this);
    remove_ = new QPushButton(QStringLiteral("Remove"), this);
    undo_ = new QPushButton(QStringLiteral("Undo"), this);
    for (QPushButton *b : {series, parallel, remove_, undo_}) row->addWidget(b);
    v->addLayout(row);
    code_ = new QLabel(this);
    code_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(code_);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    ok_ = buttons->button(QDialogButtonBox::Ok);
    ok_->setText(QStringLiteral("Use this circuit"));
    v->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(series, &QPushButton::clicked, this, [this] { add(false); });
    connect(parallel, &QPushButton::clicked, this, [this] { add(true); });
    connect(remove_, &QPushButton::clicked, this, &CircuitBuilder::remove);
    connect(undo_, &QPushButton::clicked, this, &CircuitBuilder::undo);
    connect(diagram_, &CircuitDiagram::selectionChanged, this, [this] { remove_->setEnabled(true); });
    changed();
}

QString CircuitBuilder::code() const { return circuitCode(root_, true); }

void CircuitBuilder::changed() {
    // keep the names in step with the code the fit will use
    CircuitPart fresh;
    const QString c = code();
    if (!c.isEmpty() && parseCircuitParts(c, &fresh)) root_ = fresh;
    const QVector<int> keep = diagram_->selected();
    diagram_->setTree(root_);
    diagram_->select(at(&root_, keep) ? keep : QVector<int>{});
    bool ok = !c.isEmpty();
    if (ok) {
        try {
            echem::Circuit test(c);
        } catch (const echem::CircuitError &) {
            ok = false;
        }
    }
    code_->setText(c.isEmpty() ? QString() : QStringLiteral("%1     (code: %2)").arg(echem::circuitDisplay(c), c));
    ok_->setEnabled(ok);
    undo_->setEnabled(!history_.isEmpty());
    remove_->setEnabled(!c.isEmpty());
}

void CircuitBuilder::add(bool parallel) {
    history_ << root_;
    CircuitPart e{CircuitPart::Element, kind_->currentData().toString(), kind_->currentData().toString() + QStringLiteral("99"), {}};
    QVector<int> path = diagram_->selected();
    const bool empty = root_.type != CircuitPart::Element && root_.kids.isEmpty();
    QVector<int> newPath;
    if (empty) {
        root_ = e;
    } else {
        const CircuitPart::Type want = parallel ? CircuitPart::Parallel : CircuitPart::Series;
        CircuitPart *parent = path.isEmpty() ? nullptr : at(&root_, path.mid(0, path.size() - 1));
        if (parent && parent->type == want) {   // another member of the group the part is in, right after it
            parent->kids.insert(path.last() + 1, e);
            newPath = path;
            newPath.last() += 1;
        } else {
            CircuitPart *target = at(&root_, path);
            if (!target) target = &root_;
            if (target->type == want) {          // the whole group was clicked: add to it
                target->kids << e;
                newPath = path;
                newPath << int(target->kids.size() - 1);
            } else {
                const CircuitPart old = *target;
                *target = CircuitPart{want, {}, {}, {old, e}};
                newPath = path;
                newPath << 1;
            }
        }
    }
    normalise(&root_);
    diagram_->setTree(root_);
    diagram_->select(at(&root_, newPath) && !empty ? newPath : QVector<int>{});
    changed();
}

void CircuitBuilder::remove() {
    const QVector<int> path = diagram_->selected();
    history_ << root_;
    if (path.isEmpty()) {
        root_ = CircuitPart{CircuitPart::Series, {}, {}, {}};
    } else {
        CircuitPart *parent = at(&root_, path.mid(0, path.size() - 1));
        if (parent) parent->kids.remove(path.last());
        normalise(&root_);
    }
    diagram_->select({});
    changed();
}

void CircuitBuilder::undo() {
    if (history_.isEmpty()) return;
    root_ = history_.takeLast();
    diagram_->select({});
    changed();
}

bool CircuitBuilder::edit(QWidget *parent, QString *code) {
    CircuitBuilder b(*code, parent);
    if (b.exec() != QDialog::Accepted) return false;
    *code = b.code();
    return true;
}

// ---- beside a circuit field

namespace {
QString comboCircuit(const QComboBox *c) {
    const int i = c->findText(c->currentText());
    return i >= 0 ? c->itemData(i).toString() : c->currentText().trimmed().remove(' ');
}
}  // namespace

QWidget *circuitTools(QComboBox *combo, QWidget *parent, CircuitDiagram **diagram) {
    auto *w = new QWidget(parent);
    auto *h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto *d = new CircuitDiagram(w);
    d->setToolTip(QStringLiteral("The circuit as drawn; Build… changes it by clicking"));
    h->addWidget(d, 1);
    auto *build = new QPushButton(QStringLiteral("Build…"), w);
    build->setToolTip(QStringLiteral("Build the circuit from elements"));
    h->addWidget(build, 0, Qt::AlignVCenter);
    auto refresh = [combo, d] { d->setCircuit(comboCircuit(combo)); };
    QObject::connect(combo, &QComboBox::currentTextChanged, d, refresh);
    QObject::connect(build, &QPushButton::clicked, w, [combo, w] {
        QString code = comboCircuit(combo);
        if (!CircuitBuilder::edit(w->window(), &code) || code == comboCircuit(combo)) return;
        const int i = combo->findData(code);
        if (i >= 0) {
            combo->setCurrentIndex(i);
            emit combo->activated(i);
        } else {
            combo->setEditText(code);
            if (combo->lineEdit()) emit combo->lineEdit()->editingFinished();
        }
    });
    refresh();
    if (diagram) *diagram = d;
    return w;
}
