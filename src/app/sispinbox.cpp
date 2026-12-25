#include "app/sispinbox.h"

#include <QHideEvent>
#include <QFocusEvent>
#include <QStyle>
#include <QToolTip>
#include <QLineEdit>
#include <QRegularExpression>

#include <cmath>

namespace {
// units that take SI prefixes (others are written without trailing zeros only)
const QStringList kBases{QStringLiteral("Hz"),  QStringLiteral("V"),     QStringLiteral("A"),   QStringLiteral("Ω"),
                         QStringLiteral("ohm"), QStringLiteral("F"),     QStringLiteral("W"),   QStringLiteral("s"),
                         QStringLiteral("V/s"), QStringLiteral("V/min"), QStringLiteral("A/s"), QStringLiteral("C"),
                         QStringLiteral("Wh"),  QStringLiteral("Ah"),    QStringLiteral("g")};
struct Prefix { QChar c; int e; };
const Prefix kPrefixes[] = {{QChar('p'), -12}, {QChar('n'), -9}, {QChar(0x00B5), -6}, {QChar('u'), -6}, {QChar('m'), -3},
                            {QChar('k'), 3},   {QChar('M'), 6},  {QChar('G'), 9}};

int exponentOf(QChar c) {
    for (const Prefix &p : kPrefixes)
        if (p.c == c) return p.e;
    return 0;
}

QString number(double m, int significant) {
    QString t = QString::number(m, 'g', significant);
    if (t.contains(QLatin1Char('e'))) t = QString::number(m, 'f', std::max(0, significant - 1 - int(std::floor(std::log10(std::abs(m))))));
    if (t.contains(QLatin1Char('.')) && !t.contains(QLatin1Char('e'))) {
        while (t.endsWith(QLatin1Char('0'))) t.chop(1);
        if (t.endsWith(QLatin1Char('.'))) t.chop(1);
    }
    return t == QLatin1String("-0") ? QStringLiteral("0") : t;
}
// 28800 -> "8 h 0 min", 90 -> "1 min 30 s"; exact to the millisecond, so that a value read back is the same
QString timeText(double s) {
    const qint64 ms = std::llround(s * 1e3), h = ms / 3600000, min = ms / 60000 % 60;
    const double sec = (ms % 60000) / 1e3;
    const QString rest = sec > 0 ? QLatin1Char(' ') + number(sec, 5) + QStringLiteral(" s") : QString();
    if (h) return QStringLiteral("%1 h %2 min").arg(h).arg(min) + rest;
    return min ? QStringLiteral("%1 min").arg(min) + rest : number(sec, 5) + QStringLiteral(" s");
}
}  // namespace

SiSpinBox::SiSpinBox(QWidget *parent) : QDoubleSpinBox(parent) {
    setDecimals(9);   // the value keeps what is typed; the text shows what matters
    setKeyboardTracking(false);
    connect(lineEdit(), &QLineEdit::textEdited, this, [this](const QString &t) { hint(t); });
    connect(this, &QAbstractSpinBox::editingFinished, this, [this] {
        if (warning_.startsWith(QLatin1String("= "))) {   // a plain reading: nothing left to say
            warning_.clear();
            setProperty("warn", false);
            style()->unpolish(this);
            style()->polish(this);
        }
    });
}

void SiSpinBox::hint(const QString &text) {
    double v = 0;
    QString w;
    bool bad = false;
    if (!text.trimmed().isEmpty() && parse(text, &v)) {
        const QString base = base_.isEmpty() ? suffix_.trimmed() : base_;
        auto show = [&](double x) { return base_.isEmpty() ? textFromValue(x) : si(x * scale_, base_) + extra_; };
        w = QStringLiteral("= ") + show(v);
        const bool outside = v < minimum() || v > maximum();
        const bool odd = std::isfinite(plausibleLo_) && (v < plausibleLo_ || v > plausibleHi_);
        // m and M: a swapped prefix that would make sense is the likely meaning
        QString swap;
        static const QRegularExpression pre(QStringLiteral("^(\\s*[-+]?[\\d.,]+(?:[eE][-+]?\\d+)?\\s*)([mM])(.*)$"));
        const auto m = pre.match(text);
        if ((outside || odd) && m.hasMatch()) {
            const QString other = m.captured(1) + (m.captured(2) == QLatin1String("m") ? QStringLiteral("M") : QStringLiteral("m")) + m.captured(3);
            double y = 0;
            if (parse(other, &y) && y >= minimum() && y <= maximum() &&
                (!std::isfinite(plausibleLo_) || (y >= plausibleLo_ && y <= plausibleHi_)))
                swap = QStringLiteral(" Did you mean %1?").arg(show(y));
        }
        if (outside) {
            w = QStringLiteral("%1 is %2 the %3 %4: not taken.%5")
                    .arg(show(v), v > maximum() ? QStringLiteral("above") : QStringLiteral("below"),
                         v > maximum() ? QStringLiteral("maximum") : QStringLiteral("minimum"), show(v > maximum() ? maximum() : minimum()), swap);
            bad = true;
        } else if (odd) {
            w = QStringLiteral("%1 is unusual here (usually %2 to %3).%4").arg(show(v), show(plausibleLo_), show(plausibleHi_), swap);
            bad = true;
        }
        Q_UNUSED(base);
    } else if (!text.trimmed().isEmpty()) {
        w = timeUnit_ > 0 ? QStringLiteral("Not a duration: type e.g. 8 h 30 min, 90 s or 0.5 h")
                          : QStringLiteral("Not a number%1: type e.g. 100k, 1e5 or 0.5m").arg(base_.isEmpty() ? QString() : QStringLiteral(" in ") + base_);
        bad = true;
    }
    warning_ = w;
    setProperty("warn", bad);
    style()->unpolish(this);
    style()->polish(this);
    if (!w.isEmpty() && hasFocus()) QToolTip::showText(mapToGlobal(QPoint(0, height() + 2)), w, this);
    else QToolTip::hideText();
}

bool SiSpinBox::typeText(const QString &text) {
    QString t = text;
    int pos = 0;
    hint(text);
    if (validate(t, pos) != QValidator::Acceptable) {
        lineEdit()->setText(textFromValue(value()));
        return false;
    }
    setValue(valueFromText(text));
    if (warning_.startsWith(QLatin1String("= "))) warning_.clear();
    return true;
}

void SiSpinBox::focusOutEvent(QFocusEvent *e) {
    // a refused entry is put back to the last value: say so instead of silently (12-19: "maybe it didn't take")
    const QString typed = lineEdit()->text();
    double v = 0;
    const bool refused = !typed.trimmed().isEmpty() && (!parse(typed, &v) || v < minimum() || v > maximum());
    QDoubleSpinBox::focusOutEvent(e);
    if (refused) {
        hint(typed);
        warning_ += QStringLiteral(" Kept %1.").arg(textFromValue(value()));
        setToolTip(warning_);
    } else {
        setToolTip(QString());
    }
}

void SiSpinBox::setSuffix(const QString &suffix) {
    suffix_ = suffix;
    base_.clear();
    extra_.clear();
    scale_ = 1;
    const QString s = suffix.trimmed();
    timeUnit_ = s == QLatin1String("h") ? 3600 : s == QLatin1String("min") ? 60 : s == QLatin1String("s") ? 1 : s == QLatin1String("ms") ? 1e-3 : 0;
    if (timeUnit_ >= 60) setDecimals(12);   // "20 s" in a field of minutes stays 20 s
    const int sp = int(s.indexOf(QLatin1Char(' ')));
    const QString unit = sp < 0 ? s : s.left(sp);
    extra_ = sp < 0 ? QString() : s.mid(sp);
    if (kBases.contains(unit)) {
        base_ = unit;
    } else if (unit.size() > 1 && exponentOf(unit[0]) != 0 && kBases.contains(unit.mid(1))) {
        base_ = unit.mid(1);
        scale_ = std::pow(10.0, exponentOf(unit[0]));
    }
    QDoubleSpinBox::setSuffix(QString());   // the text carries its own unit
    setValue(value());
    lineEdit()->setText(textFromValue(value()));
}

QString SiSpinBox::si(double v, const QString &baseUnit, int significant) {
    if (!std::isfinite(v)) return QStringLiteral("—");
    if (v == 0) return QStringLiteral("0 ") + baseUnit;
    int e = int(std::floor(std::log10(std::abs(v)) / 3)) * 3;
    e = std::clamp(e, -12, 9);
    // a value that rounds up to 1000 of its prefix moves on to the next
    if (std::abs(QString::number(v / std::pow(10.0, e), 'g', significant).toDouble()) >= 1000 && e < 9) e += 3;
    QString prefix;
    for (const Prefix &p : kPrefixes)
        if (p.e == e && p.c != QChar('u')) prefix = p.c;
    return number(v / std::pow(10.0, e), significant) + QLatin1Char(' ') + prefix + baseUnit;
}

QString SiSpinBox::textFromValue(double value) const {
    if (!specialValueText().isEmpty() && value == minimum()) return specialValueText();
    if (timeUnit_ >= 60 && value >= 0 && value * timeUnit_ >= 1e-3) return timeText(value * timeUnit_);
    if (timeUnit_ > 0 && value * timeUnit_ >= 60) return timeText(value * timeUnit_);
    if (base_.isEmpty()) return suffix_.isEmpty() ? number(value, 6) : number(value, 6) + suffix_;
    if (value == 0) return QStringLiteral("0") + suffix_;   // zero in the field's own unit: "0 mV"
    return si(value * scale_, base_) + extra_;
}

bool SiSpinBox::parse(const QString &text, double *out) const {
    QString t = text.trimmed();
    if (!specialValueText().isEmpty() && t == specialValueText()) {
        *out = minimum();
        return true;
    }
    if (!extra_.isEmpty() && t.endsWith(extra_.trimmed())) t.chop(extra_.trimmed().size());
    t = t.trimmed();
    // a decimal comma: "1,5" (no thousands separators in these fields)
    t.replace(QLatin1Char(','), QLatin1Char('.'));
    static const QRegularExpression re(QStringLiteral("^([-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?)\\s*(.*)$"));
    const auto m = re.match(t);
    if (!m.hasMatch()) return false;
    bool ok = false;
    double v = m.captured(1).toDouble(&ok);
    if (!ok) return false;
    QString unit = m.captured(2).trimmed();
    if (timeUnit_ > 0 && !unit.isEmpty()) {
        static const QRegularExpression whole(QStringLiteral("^(?:(?:\\d+\\.?\\d*|\\.\\d+)\\s*(?:h|min|s)\\s*)+$")),
            part(QStringLiteral("(\\d+\\.?\\d*|\\.\\d+)\\s*(h|min|s)"));
        if (whole.match(t).hasMatch()) {
            double sum = 0;
            for (auto i = part.globalMatch(t); i.hasNext();) {
                const auto p = i.next();
                sum += p.captured(1).toDouble() * (p.captured(2) == QLatin1String("h") ? 3600 : p.captured(2) == QLatin1String("min") ? 60 : 1);
            }
            *out = sum / timeUnit_;
            return true;
        }
    }
    if (base_.isEmpty()) {   // no prefixes: the number, with or without the field's unit
        if (!unit.isEmpty() && unit != suffix_.trimmed()) return false;
        *out = v;
        return true;
    }
    if (unit.isEmpty()) {   // a bare number: in the field's own unit
        *out = v;
        return true;
    }
    if (unit.endsWith(base_)) unit.chop(base_.size());
    else if (base_ == QLatin1String("Ω") && unit.endsWith(QLatin1String("ohm"))) unit.chop(3);
    int e = 0;
    if (unit.size() == 1) {
        e = exponentOf(unit[0]);
        if (e == 0) return false;
    } else if (!unit.isEmpty()) {
        return false;
    }
    *out = v * std::pow(10.0, e) / scale_;   // base units, then the field's unit
    return true;
}

double SiSpinBox::valueFromText(const QString &text) const {
    double v = 0;
    return parse(text, &v) ? v : value();
}

QValidator::State SiSpinBox::validate(QString &input, int &) const {
    double v = 0;
    if (parse(input, &v)) return v >= minimum() && v <= maximum() ? QValidator::Acceptable : QValidator::Intermediate;
    static const QRegularExpression time(QStringLiteral("^[\\d.,\\shmins]*$"));
    if (timeUnit_ > 0 && time.match(input).hasMatch()) return QValidator::Intermediate;
    // part-way through typing: a number, maybe a prefix, maybe part of the unit
    static const QRegularExpression partial(QStringLiteral("^\\s*[-+]?[\\d.,]*([eE][-+]?\\d*)?\\s*[pnuµmkMG]?\\S*\\s*\\S*$"));
    return partial.match(input).hasMatch() ? QValidator::Intermediate : QValidator::Invalid;
}

void SiSpinBox::fixup(QString &input) const { input = textFromValue(value()); }
