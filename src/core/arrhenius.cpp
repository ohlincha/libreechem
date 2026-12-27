#include "core/arrhenius.h"

#include "core/lsq.h"
#include "core/regress.h"

#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace echem {

namespace {
Finding make(Finding::Level l, const QString &t, const QString &a = {}) { return Finding{l, t, a}; }
}  // namespace

namespace {
double setTemperature(const Meta &m) {
    const double t = m.setting(QStringLiteral("TEMP"));
    if (std::isfinite(t)) return t;
    static const QRegularExpression c(QStringLiteral("(?<![\\d.])(-?\\d{1,3}(?:[.,]\\d+)?)\\s*(?:°\\s*C|deg\\s*C|C)(?![a-zA-Z])"));
    static const QRegularExpression k(QStringLiteral("(?<![\\d.])(\\d{3}(?:[.,]\\d+)?)\\s*K(?![a-zA-Z])"));
    for (const QString &s : {m.title, QFileInfo(m.path).completeBaseName()}) {
        QRegularExpressionMatch x = c.match(s);
        if (x.hasMatch()) return x.captured(1).replace(',', '.').toDouble();
        x = k.match(s);
        if (x.hasMatch()) return x.captured(1).replace(',', '.').toDouble() - 273.15;
    }
    return kNaN;
}
}  // namespace

CellTemperature cellTemperature(const Meta &m) {
    CellTemperature c;
    c.set = setTemperature(m);
    c.mean = m.setting(QStringLiteral("TEMPMEAN"));
    c.lowest = m.setting(QStringLiteral("TEMPMIN"));
    c.highest = m.setting(QStringLiteral("TEMPMAX"));
    const QString n = m.settings.value(QStringLiteral("TEMPCOVERAGE"));
    c.with = n.section('/', 0, 0).toInt(), c.of = n.section('/', 1, 1).toInt();
    const QString place = m.settings.value(QStringLiteral("TEMPPLACE")).trimmed();
    const bool measured = std::isfinite(c.mean) && place != QLatin1String("reader"), cell = place == QLatin1String("cell");   // (reader: inside its own box)
    c.source = measured && cell ? CellTemperature::Cell : std::isfinite(c.set) ? CellTemperature::Set
             : measured ? CellTemperature::Room : CellTemperature::None;
    c.celsius = c.source == CellTemperature::Set ? c.set : c.source == CellTemperature::None ? kNaN : c.mean;
    return c;
}

QString CellTemperature::text(bool used) const {
    const QString part = coverageText(with, of);
    if (source == Cell && std::abs(set - mean) > 2)
        return QStringLiteral("Set %1 °C, measured %2 at the cell%3.").arg(QString::number(set, 'g', 4), temperatureText(mean), part) +
               (used ? QStringLiteral(" Measured value used.") : QString());
    return source == Cell ? QStringLiteral("measured at the cell") + part : source == Room ? QStringLiteral("room") + part
         : source == Set ? QStringLiteral("set") : QString();
}

double temperatureOf(const Meta &m) { return cellTemperature(m).celsius; }

Result conductivityTemperature(const ArrheniusInput &in, ArrheniusDetail *detail) {
    Result r;
    ArrheniusDetail d;
    auto done = [&]() {
        if (detail) *detail = d;
        r.findings = joinRepeated(r.findings);
        return r;
    };
    const int n = int(in.spectra.size());
    if (n == 0) {
        r.findings << make(Finding::Stop, QStringLiteral("Open impedance spectra of one sample at three or more temperatures."));
        return done();
    }
    // without thickness/area or a cell constant the conductance 1/R stands in for σ: the activation energy and T0 are
    // the same (σ = k/R with k fixed), only σ itself and the prefactor need the geometry
    const bool geometry = (in.thicknessCm > 0 && in.areaCm2 > 0) || in.cellConstantPerCm > 0;
    d.relative = !geometry;
    QVector<double> x, y;   // 1/T, ln σ
    for (int k = 0; k < n; ++k) {
        const EisData &e = in.spectra[k];
        const QString name = QFileInfo(e.meta.path).fileName();
        const double tc = k < in.tempC.size() && std::isfinite(in.tempC[k]) ? in.tempC[k] : temperatureOf(e.meta);
        const Result c = geometry ? conductivity(e, in.thicknessCm, in.areaCm2, in.cellConstantPerCm, in.bulkArc)
                                  : conductivity(e, kNaN, kNaN, 1.0, in.bulkArc);   // k = 1/cm: σ in S/cm = 1/R in S
        double sigma = kNaN, res = kNaN;
        if (c.reportable()) {
            for (const Quantity &q : c.values) {
                if (q.name == QLatin1String("Conductivity")) sigma = q.value * 1e-3;   // mS/cm
                if (q.name == QLatin1String("Resistance")) res = q.value;
            }
        } else {
            for (const Finding &f : c.findings)
                if (f.level == Finding::Stop) {
                    r.findings << make(Finding::Warning, QStringLiteral("%1 is left out: %2").arg(name, f.text), f.advice);
                    break;
                }
        }
        d.tK << tc + 273.15;
        d.sigma << sigma;
        d.r << res;
        const bool ok = std::isfinite(tc) && tc > -273.15 && std::isfinite(sigma) && sigma > 0;
        d.used << ok;
        if (!std::isfinite(tc))
            r.findings << make(Finding::Stop, QStringLiteral("%1: no temperature.").arg(name),
                               QStringLiteral("Enter it in the table (or name the file e.g. \"PEO 60C\")."));
        else if (tc <= -273.15)
            r.findings << make(Finding::Stop, QStringLiteral("%1: temperature must be above 0 K.").arg(name));
        if (ok) x << 1 / (tc + 273.15), y << std::log(sigma);
    }
    for (int k = 0; k < n; ++k)
        if (!std::isfinite(in.tempC.value(k, kNaN)) && cellTemperature(in.spectra[k].meta).source == CellTemperature::Room) {
            r.findings << make(Finding::Warning, QStringLiteral("Room temperature used, not the cell's."), QStringLiteral("Set the cell temperature."));
            break;
        }
    if (blocks(r.findings)) return done();
    QVector<double> unique = x;
    std::sort(unique.begin(), unique.end());
    unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
    if (unique.size() < 3) {
        r.findings << make(Finding::Stop, QStringLiteral("Use conductivities at three or more distinct temperatures."),
                           QStringLiteral("Measure at 5 or more temperatures, letting the cell settle 30–60 min at each."));
        return done();
    }
    double tmin = INFINITY, tmax = -INFINITY;
    for (int k = 0; k < n; ++k)
        if (d.used[k]) tmin = std::min(tmin, d.tK[k]), tmax = std::max(tmax, d.tK[k]);
    if (tmax - tmin < 20)
        r.findings << make(Finding::Warning, QStringLiteral("The temperatures span %1 K: the slope is poorly defined.").arg(tmax - tmin, 0, 'f', 0),
                           QStringLiteral("Span 40 K or more."));
    {   // the same temperature twice with very different conductivity: not one sample, or not settled
        QVector<double> seen;
        for (int k = 0; k < x.size(); ++k)
            for (int j = 0; j < k; ++j)
                if (std::abs(1 / x[k] - 1 / x[j]) < 0.5 && std::abs(y[k] - y[j]) > 0.1)
                    seen << 1 / x[k];
        if (!seen.isEmpty())
            r.findings << make(Finding::Warning, QStringLiteral("At %1 °C two spectra differ by more than 10 % in conductivity: the cell had "
                                                                "not settled, or heating and cooling differ (hysteresis).").arg(seen.first() - 273.15, 0, 'f', 0),
                               QStringLiteral("Wait longer at each temperature; report heating and cooling separately."));
    }
    // Arrhenius: ln σ = ln A − Ea/(R T)
    const rg::Line l = rg::fitLine(x, y);
    d.ea = -l.slope * rg::kGas / 1e3, d.eaErr = l.slopeErr * rg::kGas / 1e3, d.lnA = l.intercept, d.r2 = l.r2;
    d.curved = x.size() >= 4 && rg::curved(x, y, 0, int(x.size()) - 1);
    if (!(d.ea > 0))
        r.findings << make(Finding::Warning, QStringLiteral("The conductivity does not rise with temperature."),
                           QStringLiteral("Check the temperatures entered and that every spectrum is of the same sample."));
    // VTF on ln σ: ln A − ½ ln T − B/(T − T0)
    if (unique.size() >= 4 && tmin > 5) {
        QVector<double> T;
        for (double v : x) T << 1 / v;
        std::function<double(const QVector<double> &, double)> model = [](const QVector<double> &p, double t) {
            return p[0] - 0.5 * std::log(t) - p[1] / (t - p[2]);
        };
        double best = INFINITY;
        LsqResult bestFit;
        for (double t0 : {tmin - 150.0, tmin - 100.0, tmin - 60.0, tmin - 30.0}) {
            if (t0 <= 0) continue;
            // starting A and B from a straight line in 1/(T − T0)
            QVector<double> u, w;
            for (int k = 0; k < T.size(); ++k) u << 1 / (T[k] - t0), w << y[k] + 0.5 * std::log(T[k]);
            const rg::Line g = rg::fitLine(u, w);
            if (!(g.slope < 0)) continue;
            const LsqResult f = lsqFit(model, T, y, {g.intercept, -g.slope, t0}, {-1e3, 1, 0}, {1e3, 1e5, tmin - 5});
            if (f.ok && f.ssr < best) best = f.ssr, bestFit = f;
        }
        if (bestFit.ok && std::abs(bestFit.p[0]) < 999 && bestFit.p[1] > 1.001 && bestFit.p[1] < 99999 &&
            bestFit.p[2] > 0.01 && bestFit.p[2] < tmin - 5.01 &&
            std::isfinite(bestFit.err[0]) && std::isfinite(bestFit.err[1]) &&
            bestFit.err[2] > 0 && bestFit.err[2] < 0.5 * bestFit.p[2]) {
            d.vtf = true;
            d.vA = std::exp(bestFit.p[0]);
            d.vB = bestFit.p[1], d.vBErr = bestFit.err[1];
            d.vT0 = bestFit.p[2], d.vT0Err = bestFit.err[2];
            d.eaVtf = d.vB * rg::kGas / 1e3, d.eaVtfErr = d.vBErr * rg::kGas / 1e3;
            LsqResult arr;
            arr.p = {0, 0};
            arr.n = int(x.size());
            arr.ssr = 0;
            for (int k = 0; k < x.size(); ++k) arr.ssr += std::pow(y[k] - l.at(x[k]), 2);
            d.aicArr = arr.aic();
            d.aicVtf = bestFit.aic();
            // and only when the curvature matters: the apparent activation energy of the VTF line, R·(B·T²/(T − T0)² − T/2),
            // changes by more than 5 % over the range (T0 a few kelvin is a straight line with a tiny bend)
            auto eaAt = [&](double t) { return d.vB * t * t / ((t - d.vT0) * (t - d.vT0)) - t / 2; };
            const bool bends = std::abs(eaAt(tmin) / eaAt(tmax) - 1) > 0.05;
            d.vtfBetter = std::isfinite(d.aicVtf) && d.aicVtf < d.aicArr - 2 && d.vT0Err < 0.5 * d.vT0 && d.vT0 > 0 && bends;
        }
    }
    if (d.curved || d.r2 < 0.995) {
        r.findings << make(Finding::Warning,
                           d.vtfBetter ? QStringLiteral("ln σ against 1/T is curved and the VTF form describes it better (T₀ = %1 K): "
                                                        "ion motion coupled to the host's segmental motion (polymer, glass-forming "
                                                        "liquid). The Arrhenius Ea is an average over the range.").arg(d.vT0, 0, 'f', 0)
                                       : QStringLiteral("ln σ against 1/T is not straight (r² = %1): a phase change (e.g. melting of a "
                                                        "crystalline polymer) or VTF behaviour; one activation energy does not describe "
                                                        "the whole range.").arg(d.r2, 0, 'f', 4),
                           QStringLiteral("Report Ea for each straight part separately, or the VTF parameters."));
    }
    r.findings << make(Finding::Note, QStringLiteral("Arrhenius in the form σ = A·exp(−Ea/RT); the form σT = A·exp(−Ea/RT) gives an "
                                                     "Ea larger by about RT (≈ 2.6 kJ/mol near room temperature)."));
    r.values << Quantity{QStringLiteral("Activation energy (Arrhenius)"), QStringLiteral("kJ/mol"), d.ea, d.eaErr};
    r.values << Quantity{QStringLiteral("Activation energy (Arrhenius)"), QStringLiteral("eV"), d.ea * 1e3 / 96485.33212, d.eaErr * 1e3 / 96485.33212};
    r.values << Quantity{QStringLiteral("r² (Arrhenius)"), QString(), d.r2, 0};
    if (d.vtf) {
        r.values << Quantity{QStringLiteral("Pseudo-activation energy (VTF)"), QStringLiteral("kJ/mol"), d.eaVtf, d.eaVtfErr};
        r.values << Quantity{QStringLiteral("T₀ (VTF)"), QStringLiteral("K"), d.vT0, d.vT0Err};
    }
    for (int k = 0; k < n; ++k)
        if (d.used[k] && !d.relative)
            r.values << Quantity{QStringLiteral("σ at %1 °C").arg(d.tK[k] - 273.15, 0, 'f', 1), QStringLiteral("mS/cm"), d.sigma[k] * 1e3, 0};
        else if (d.used[k])
            r.values << Quantity{QStringLiteral("R at %1 °C").arg(d.tK[k] - 273.15, 0, 'f', 1), QStringLiteral("Ω"), d.r[k], 0};
    if (d.relative)
        r.findings << make(Finding::Note, QStringLiteral("No thickness and area (or cell constant): the fit uses the conductance 1/R. "
                                                         "Ea and T₀ do not depend on the geometry; σ itself does."),
                           QStringLiteral("Enter thickness and area for the conductivities."));
    return done();
}

QString TemperatureCurve::name() const {
    const QString where = place == QLatin1String("cell") ? QStringLiteral("at the cell") : place == QLatin1String("room") ? QStringLiteral("room") : QString();
    return sensor.isEmpty() || where.isEmpty() ? sensor + where : QStringLiteral("%1, %2").arg(sensor, where);
}
QString TemperatureCurve::numbers() const {
    return temperatureText(TemperatureMean{mean, lowest, highest}) + coverageText(points.size(), total);
}

QVector<TemperatureCurve> temperatureCurves(const DtaFile &d) {
    QVector<TemperatureCurve> v;
    for (const char *n : {"TEMP", "TEMP2"}) {
        TemperatureCurve c;
        auto text = [&](const char *what) {
            const Setting *x = d.setting(QLatin1String(n) + QLatin1String(what));
            return x && !x->values.isEmpty() ? x->values.first().toString() : QString();
        };
        c.sensor = text("SENSOR"), c.place = text("PLACE");
        const QString column = n[4] ? QStringLiteral("Temp2") : QStringLiteral("Temp");
        c.key = QLatin1String(n);
        QVector<double> all;
        for (const Table &t : d.tables) {
            const int y = int(t.columns.indexOf(column));
            const int x = int(std::max(t.columns.indexOf(QStringLiteral("T")), t.columns.indexOf(QStringLiteral("Time"))));
            if (x < 0 || y < 0 || (d.tables.size() > 1 && t.name == QLatin1String("OCVCURVE"))) continue;   // (the rest before)
            c.total += int(t.rows.size());
            for (const Row &r : t.rows) {
                if (x >= r.size() || y >= r.size() || !r[x].isNum || !r[y].isNum) continue;
                const double celsius = r[y].num;
                if (!std::isfinite(r[x].num) || !isTemperature(celsius)) continue;
                c.points << QPointF(r[x].num, celsius);
                all << celsius;
            }
        }
        if (c.points.isEmpty()) continue;
        const TemperatureMean m = temperatureMean(all);
        c.mean = m.mean, c.lowest = m.lowest, c.highest = m.highest;
        if (c.place.isEmpty() && noSensor(m)) continue;   // no sensor connected
        c.path = d.path;
        c.file = QFileInfo(d.path).fileName();
        v << c;
    }
    return v;
}
namespace {
struct Kept { QDateTime at; qint64 size = -1; QVector<TemperatureCurve> v; CellTemperature cell; };
const Kept &keptOf(const QString &path) {   // each file is read once, until it changes
    static QHash<QString, Kept> kept;   // (used by the window's thread only)
    const QFileInfo i(path);
    Kept &k = kept[path];
    if (k.at != i.lastModified() || k.size != i.size()) {
        k = {i.lastModified(), i.size(), {}, {}};
        try {
            if (i.exists() && isDta(path)) {
                const DtaFile d = read(path);
                k.v = temperatureCurves(d);
                if (!k.v.isEmpty()) k.cell = cellTemperature(metaOf(d));
            }
        } catch (const DtaError &) {
        }
    }
    return k;
}
}  // namespace
QVector<TemperatureCurve> temperatureCurves(const QString &path) { return keptOf(path).v; }
CellTemperature cellTemperature(const QString &path) { return keptOf(path).cell; }

}  // namespace echem
