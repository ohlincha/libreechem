#include "app/sispinbox.h"

#include <QHideEvent>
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
}  // namespace

SiSpinBox::SiSpinBox(QWidget *parent) : QDoubleSpinBox(parent) {
    setDecimals(9);   // the value keeps what is typed; the text shows what matters
    setKeyboardTracking(false);
}

void SiSpinBox::setSuffix(const QString &suffix) {
    suffix_ = suffix;
    base_.clear();
    extra_.clear();
    scale_ = 1;
    const QString s = suffix.trimmed();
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
    // part-way through typing: a number, maybe a prefix, maybe part of the unit
    static const QRegularExpression partial(QStringLiteral("^\\s*[-+]?[\\d.,]*([eE][-+]?\\d*)?\\s*[pnuµmkMG]?\\S*\\s*\\S*$"));
    return partial.match(input).hasMatch() ? QValidator::Intermediate : QValidator::Invalid;
}

void SiSpinBox::fixup(QString &input) const { input = textFromValue(value()); }
