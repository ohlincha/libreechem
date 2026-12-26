#include "app/samples.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

SampleStore &SampleStore::instance() {
    static SampleStore s;
    return s;
}

QString SampleStore::path() const {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/samples.json");
}

// a result kept by version 0.8.0 or older, under its present name: compared with new ones by name
QString SampleStore::currentName(const QString &name, const QString &unit) {
    static const QHash<QString, QString> renamed{
        {QStringLiteral("Read at"), QStringLiteral("Current read at potential")},
        {QStringLiteral("ik read at"), QStringLiteral("Kinetic current ik read at potential")},
        {QStringLiteral("Limiting current read at"), QStringLiteral("Limiting current read at potential")},
        {QStringLiteral("Deviation"), QStringLiteral("Deviation from the resistor's nominal value")},
        {QStringLiteral("Record length"), QStringLiteral("Length of the open-circuit record")},
        {QStringLiteral("Specific capacity"), QStringLiteral("Specific discharge capacity (last cycle)")},
        {QStringLiteral("ΔV"), QStringLiteral("Polarisation voltage ΔV")},
        {QStringLiteral("Capacitance (last cycle)"), QStringLiteral("Cell capacitance (last cycle)")},
        {QStringLiteral("Rest time"), QStringLiteral("Length of the rest")},
        {QStringLiteral("Area-specific resistance"), QStringLiteral("Resistance × geometric area")},
        {QStringLiteral("Frequency used"), QStringLiteral("Capacitance taken at frequency")},
        {QStringLiteral("Fit mean deviation"), QStringLiteral("Mean deviation of the fit from the data")},
    };
    if (name == QLatin1String("Drift at the end"))
        return unit.contains(QLatin1Char('V')) ? QStringLiteral("Potential drift at the end") : QStringLiteral("Current drift at the end of the hold");
    return renamed.value(name, name);
}

SampleStore::SampleStore() {
    QFile f(path());
    if (!f.open(QIODevice::ReadOnly)) return;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) {
        // unreadable: keep it aside rather than overwrite it with the next save
        f.close();
        QFile::rename(path(), path() + QStringLiteral(".unreadable-") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
        return;
    }
    const QJsonArray a = doc.array();
    for (const QJsonValue &v : a) {
        const QJsonObject o = v.toObject();
        SavedResult r;
        r.method = o.value("method").toString();
        r.sample = o.value("sample").toString();
        r.unit = o.value("unit").toString();
        r.quantity = currentName(o.value("quantity").toString(), r.unit);
        r.date = o.value("date").toString();
        r.value = o.value("value").toDouble();
        r.error = o.value("error").toDouble();
        for (const QJsonValue &f : o.value("files").toArray()) r.files << f.toString();
        items_ << r;
    }
}

void SampleStore::save() const {
    QJsonArray a;
    for (const SavedResult &r : items_) {
        QJsonObject o{{"method", r.method}, {"sample", r.sample}, {"quantity", r.quantity}, {"unit", r.unit},
                      {"date", r.date}, {"value", r.value}, {"error", r.error}};
        o.insert("files", QJsonArray::fromStringList(r.files));
        a << o;
    }
    QDir().mkpath(QFileInfo(path()).absolutePath());
    QSaveFile f(path());
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(a).toJson());
        f.commit();
    }
}

QVector<SavedResult> SampleStore::forMethod(const QString &method) const {
    QVector<SavedResult> v;
    for (const SavedResult &r : items_)
        if (r.method == method) v << r;
    return v;
}

void SampleStore::add(const SavedResult &r) {
    for (SavedResult &x : items_)
        if (x.method == r.method && x.sample == r.sample) {
            x = r;
            save();
            return;
        }
    items_ << r;
    save();
}

void SampleStore::remove(int index) {
    if (index < 0 || index >= items_.size()) return;
    items_.removeAt(index);
    save();
}

static QString csvField(const QString &s) {
    if (s.contains(QLatin1Char(',')) || s.contains(QLatin1Char('"')) || s.contains(QLatin1Char('\n')))
        return QLatin1Char('"') + QString(s).replace(QLatin1String("\""), QLatin1String("\"\"")) + QLatin1Char('"');
    return s;
}

bool SampleStore::exportCsv(const QString &p) const {
    QSaveFile f(p);
    if (!f.open(QIODevice::WriteOnly)) return false;
    QStringList lines{QStringLiteral("Method,Sample,Quantity,Value,Uncertainty,Unit,Date,Files")};
    for (const SavedResult &r : items_)
        lines << QStringList{csvField(r.method), csvField(r.sample), csvField(r.quantity), QString::number(r.value, 'g', 10),
                             QString::number(r.error, 'g', 4), csvField(r.unit), r.date, csvField(r.files.join(QLatin1String("; ")))}
                     .join(QLatin1Char(','));
    f.write("\xEF\xBB\xBF");   // UTF-8 BOM: Excel reads µ, ², Ω correctly
    f.write(lines.join(QLatin1String("\r\n")).toUtf8() + "\r\n");
    return f.commit();
}
