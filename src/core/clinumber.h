#pragma once
// Numbers typed on the command line. A point or one comma is the decimal sign ("0,05" = 0.05) when the value
// cannot mean anything else: one comma, no point, only digits on both sides of it. Anything else ("1,234.5",
// "1,2,3", "", "abc", nan, inf) or a value outside the range is refused with a message that names the option and
// the value, so that a run never goes on with 0 in place of a mistyped number.
#include <QString>
#include <cmath>
#include <limits>

namespace clinum {

// The number in text, or false. No range check.
inline bool parseNumber(const QString& text, double* out) {
    QString t = text.trimmed();
    if (t.isEmpty()) return false;
    const int comma = int(t.indexOf(QLatin1Char(',')));
    if (comma >= 0) {
        if (t.indexOf(QLatin1Char(','), comma + 1) >= 0 || t.contains(QLatin1Char('.'))) return false;
        const int start = (t[0] == QLatin1Char('-') || t[0] == QLatin1Char('+')) ? 1 : 0;
        if (comma == start || comma == int(t.size()) - 1) return false;
        for (int i = start; i < int(t.size()); ++i)
            if (i != comma && !(t[i] >= QLatin1Char('0') && t[i] <= QLatin1Char('9'))) return false;
        t[comma] = QLatin1Char('.');
    }
    bool ok = false;
    const double v = t.toDouble(&ok);
    if (!ok || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

inline QString shown(double v) { return QString::number(v, 'g', 10); }

// The value of option `name` within [lo, hi]; otherwise false and *why says what is wrong.
inline bool number(const QString& name, const QString& text, double* out, QString* why,
                   double lo = -std::numeric_limits<double>::infinity(), double hi = std::numeric_limits<double>::infinity()) {
    double v = 0;
    if (!parseNumber(text, &v)) {
        *why = QStringLiteral("%1: \"%2\" is not a number (decimal sign: a point, or one comma)").arg(name, text);
        return false;
    }
    if (v < lo || v > hi) {
        *why = std::isinf(hi)   ? QStringLiteral("%1: %2 is below %3").arg(name, text, shown(lo))
               : std::isinf(lo) ? QStringLiteral("%1: %2 is above %3").arg(name, text, shown(hi))
                                : QStringLiteral("%1: %2 is outside %3 to %4").arg(name, text, shown(lo), shown(hi));
        return false;
    }
    *out = v;
    return true;
}

// A number above 0 (a mass, a duration, a rate).
inline bool positive(const QString& name, const QString& text, double* out, QString* why) {
    double v = 0;
    if (!number(name, text, &v, why)) return false;
    if (!(v > 0)) {
        *why = QStringLiteral("%1: %2 must be above 0").arg(name, text);
        return false;
    }
    *out = v;
    return true;
}

// A whole number within [lo, hi].
inline bool integer(const QString& name, const QString& text, int* out, QString* why, int lo, int hi) {
    bool ok = false;
    const int v = text.trimmed().toInt(&ok);
    if (!ok) {
        *why = QStringLiteral("%1: \"%2\" is not a whole number").arg(name, text);
        return false;
    }
    if (v < lo || v > hi) {
        *why = QStringLiteral("%1: %2 is outside %3 to %4").arg(name, text).arg(lo).arg(hi);
        return false;
    }
    *out = v;
    return true;
}

}  // namespace clinum
