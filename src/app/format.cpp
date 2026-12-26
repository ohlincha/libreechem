#include "app/format.h"

#include <cmath>

using echem::Quantity;

QString superscript(int n) {
    static const QString digits = QStringLiteral("⁰¹²³⁴⁵⁶⁷⁸⁹");
    QString s = n < 0 ? QStringLiteral("⁻") : QString();
    for (QChar c : QString::number(std::abs(n))) s += digits[c.digitValue()];
    return s;
}

// x in scientific notation: 1.23 × 10⁻⁵
static QString sci(double x, int sig) {
    if (x == 0) return QStringLiteral("0");
    int ex = int(std::floor(std::log10(std::abs(x))));
    const int dec = std::max(0, sig - 1);
    const double step = std::pow(10.0, -dec);
    double m = std::round(x / std::pow(10.0, ex) / step) * step;
    if (std::abs(m) >= 10) m /= 10, ++ex;   // 9.99 rounds up to 10
    return QStringLiteral("%1 × 10%2").arg(m, 0, 'f', dec).arg(superscript(ex));
}

QString formatValue(const Quantity &q) {
    if (!std::isfinite(q.value)) return QStringLiteral("—");
    const bool big = std::abs(q.value) >= 1e5 || (std::abs(q.value) < 1e-3 && q.value != 0);
    if (q.error > 0 && std::isfinite(q.error)) {
        // the uncertainty to one significant digit, two when it starts with 1 or 2; the value to the same place
        const int mag = int(std::floor(std::log10(q.error)));
        const double lead = q.error / std::pow(10.0, mag);
        const int place = lead < 3 ? mag - 1 : mag;
        const int edig = place < mag ? 2 : 1;
        const double unit = std::pow(10.0, place);
        double v = std::round(q.value / unit) * unit;
        if (v == 0) v = 0;   // no "-0"
        const double e = std::round(q.error / unit) * unit;
        // the size that decides the layout: the rounded value, or the uncertainty when the value is near zero
        // (1e-6 ± 0.01 is 0.000 ± 0.010, not (0 ± 10000) × 10⁻⁶); 9.96e-5 ± 1e-5 rounds to 1.00e-4
        const double scale = std::max(std::abs(v), e);
        const int ex = scale > 0 ? int(std::floor(std::log10(scale))) : place;
        const bool big = scale >= 1e5 || scale < 1e-3;
        if (ex - place >= 5 && (big || -place > 6)) {
            // the uncertainty is tiny next to the value: the uncertainty in scientific notation, the value to five
            // significant digits (0.50000 ± 7 × 10⁻⁸), more when that would move it by more than half the uncertainty
            int sig = 5;
            while (sig < ex - place + 1) {
                const double u = std::pow(10.0, ex - sig + 1);
                if (std::abs(std::round(q.value / u) * u - q.value) <= q.error / 2) break;
                ++sig;
            }
            const QString val = big ? sci(q.value, sig) : QString::number(q.value, 'f', std::max(0, sig - 1 - ex));
            return QStringLiteral("%1 ± %2").arg(val, sci(e, edig));
        }
        if (big) {
            const double sc = std::pow(10.0, ex);
            const int dec = std::max(0, ex - place);
            return QStringLiteral("(%1 ± %2) × 10%3").arg(v / sc, 0, 'f', dec).arg(e / sc, 0, 'f', dec).arg(superscript(ex));
        }
        const int dec = std::max(0, -place);
        return QStringLiteral("%1 ± %2").arg(v, 0, 'f', dec).arg(e, 0, 'f', dec);
    }
    return big ? sci(q.value, 4) : QString::number(q.value, 'g', 4);
}

namespace {
// an electrode potential (not a difference of two): it means something only with its reference electrode
bool againstReference(const Quantity &q) {
    if (q.unit != QLatin1String("V") && q.unit != QLatin1String("mV")) return false;
    const QString n = q.name.toLower();
    for (const char *w : {"overpotential", "separation", "difference", "drift", "change", "shift", "polarisation", "δ"})
        if (n.contains(QString::fromUtf8(w))) return false;
    return n.contains(QLatin1String("potential")) || n.startsWith(QLatin1String("onset")) || n.contains(QStringLiteral("e½"));
}
}  // namespace

static QString plainQuantity(const Quantity &q);
QString formatQuantity(const Quantity &q) {
    return againstReference(q) && std::isfinite(q.value) ? plainQuantity(q) + QStringLiteral(" vs. the reference used") : plainQuantity(q);
}

static QString plainQuantity(const Quantity &q) {
    // SI units take a prefix that fits the value (2.51 ± 0.19 pF, not (2.51 ± 0.19) × 10⁻¹² F); a resistance or a
    // frequency below 10⁵ keeps its plain unit (2000.1 ± 0.1 Ω)
    static const QStringList prefixable{QStringLiteral("F"), QStringLiteral("Ω"), QStringLiteral("H"), QStringLiteral("A"),
                                        QStringLiteral("V"), QStringLiteral("Hz"), QStringLiteral("s"), QStringLiteral("C"),
                                        QStringLiteral("W"), QStringLiteral("S")};
    if (prefixable.contains(q.unit) && std::isfinite(q.value) && q.value != 0) {
        const double a = std::abs(q.value);
        int ex = a >= 1e5 || a < 1 ? int(std::floor(std::log10(a) / 3)) * 3 : 0;
        ex = std::clamp(ex, -12, 9);
        if (ex != 0) {
            static const char *const names[] = {"p", "n", "µ", "m", "", "k", "M", "G"};
            const double sc = std::pow(10.0, ex);
            Quantity s = q;
            s.value /= sc;
            s.error /= sc;
            return formatValue(s) + QLatin1Char(' ') + QString::fromUtf8(names[ex / 3 + 4]) + q.unit;
        }
    }
    const QString v = formatValue(q);
    return q.unit.isEmpty() ? v : v + QLatin1Char(' ') + q.unit;
}
