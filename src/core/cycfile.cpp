#include "core/cycfile.h"
#include "core/xlsxcycler.h"

#include "core/dta.h"
#include "core/export.h"
#include "core/btsfiles.h"
#include "core/neware.h"

#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QTextStream>
#include <cmath>

namespace echem {

namespace {
// the step kinds as written in our files
const struct { CycStep k; const char *name; } kKinds[] = {
    {CycStep::Rest, "Rest"},           {CycStep::CcCharge, "CC_Chg"},     {CycStep::CcDischarge, "CC_DChg"},
    {CycStep::CvCharge, "CV_Chg"},     {CycStep::CvDischarge, "CV_DChg"}, {CycStep::CccvCharge, "CCCV_Chg"},
    {CycStep::CccvDischarge, "CCCV_DChg"}, {CycStep::CpCharge, "CP_Chg"}, {CycStep::CpDischarge, "CP_DChg"},
    {CycStep::CrDischarge, "CR_DChg"}, {CycStep::Pulse, "Pulse"},         {CycStep::Ocv, "OCV"},
    {CycStep::Pause, "Pause"},         {CycStep::Other, "Other"}};
QString kindCode(CycStep k) {
    for (const auto &x : kKinds)
        if (x.k == k) return QString::fromLatin1(x.name);
    return QStringLiteral("Other");
}
CycStep kindFrom(const QString &s) {
    for (const auto &x : kKinds)
        if (s == QLatin1String(x.name)) return x.k;
    return CycStep::Other;
}
QString num(double v) { return std::isfinite(v) ? QString::number(v, 'g', 10) : QString(); }
const char *kMagic = "# LibreCycler record";
}  // namespace

bool writeCyclerCsv(const QString &path, const CyclerData &d, QString *error) {
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Cannot write %1: %2").arg(path, f.errorString());
        return false;
    }
    QTextStream o(&f);
    o.setEncoding(QStringConverter::Utf8);
    o << kMagic << " 1\n";
    auto meta = [&](const char *k, const QString &v) {
        if (!v.isEmpty()) o << "# " << k << ": " << QString(v).replace(QLatin1Char('\n'), QLatin1Char(' ')) << "\n";
    };
    meta("cell", d.barcode);
    meta("instrument", d.instrument);
    meta("channel", d.channel);
    meta("test", d.testId > 0 ? QString::number(d.testId) : QString());
    meta("started", d.started.isValid() ? d.started.toString(Qt::ISODate) : QString());
    meta("active mass (g)", d.activeMassG > 0 ? num(d.activeMassG) : QString());
    meta("nominal capacity (Ah)", d.nominalAh > 0 ? num(d.nominalAh) : QString());
    meta("remarks", d.remarks);
    if (d.temp.size() == d.size()) meta("temperature measured", d.tempPlace == QLatin1String("cell") ? QStringLiteral("at the cell") : d.tempPlace);
    if (d.temp.size() == d.size()) meta("thermometer", d.tempSensor);
    const bool temp = d.temp.size() == d.size();
    const bool humidity = d.humidity.size() == d.size();
    if (humidity) meta("humidity measured", d.humidityFrom);
    o << "Cycle,Step,Step count,Step type,Time (s),Step time (s),Voltage (V),Current (A),Charge capacity (Ah),"
         "Discharge capacity (Ah),Charge energy (Wh),Discharge energy (Wh)"
      << (temp ? ",Temperature (°C)" : "") << (humidity ? ",Humidity (%RH)" : "") << "\n";
    for (int k = 0; k < d.size(); ++k) {
        o << d.cycle.value(k) << ',' << d.step.value(k) << ',' << d.stepCount.value(k) << ',' << kindCode(d.kind.value(k)) << ','
          << num(d.t.value(k)) << ',' << num(d.stepT.value(k)) << ',' << num(d.v[k]) << ',' << num(d.i.value(k)) << ','
          << num(d.qCharge.value(k)) << ',' << num(d.qDischarge.value(k)) << ',' << num(d.eCharge.value(k)) << ','
          << num(d.eDischarge.value(k));
        if (temp) o << ',' << num(d.temp[k]);
        if (humidity) o << ',' << num(d.humidity[k]);
        o << '\n';
    }
    o.flush();
    if (!f.commit()) {
        if (error) *error = QStringLiteral("Cannot write %1: %2").arg(path, f.errorString());
        return false;
    }
    return true;
}

bool readCyclerCsv(const QString &path, CyclerData *out, QString *error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot open %1: %2").arg(path, f.errorString());
        return false;
    }
    QTextStream in(&f);
    in.setEncoding(QStringConverter::Utf8);
    CyclerData d;
    d.path = path;
    QString line = in.readLine();
    if (!line.startsWith(QLatin1String(kMagic))) {
        if (error) *error = QStringLiteral("%1 is not a LibreCycler record.").arg(QFileInfo(path).fileName());
        return false;
    }
    QStringList cols;
    int humidity = -1;
    while (!in.atEnd()) {
        line = in.readLine();
        if (line.startsWith(QLatin1String("# "))) {
            const QString k = line.mid(2).section(QStringLiteral(": "), 0, 0), v = line.section(QStringLiteral(": "), 1);
            if (k == QLatin1String("cell")) d.barcode = v;
            else if (k == QLatin1String("instrument")) d.instrument = v;
            else if (k == QLatin1String("channel")) d.channel = v;
            else if (k == QLatin1String("test")) d.testId = v.toLongLong();
            else if (k == QLatin1String("started")) d.started = QDateTime::fromString(v, Qt::ISODate);
            else if (k == QLatin1String("active mass (g)")) d.activeMassG = v.toDouble();
            else if (k == QLatin1String("nominal capacity (Ah)")) d.nominalAh = v.toDouble();
            else if (k == QLatin1String("temperature measured")) d.tempPlace = v == QLatin1String("at the cell") ? QStringLiteral("cell") : v;
            else if (k == QLatin1String("thermometer")) d.tempSensor = v;
            else if (k == QLatin1String("humidity measured")) d.humidityFrom = v;
            else if (k == QLatin1String("remarks")) d.remarks = v;
            continue;
        }
        if (cols.isEmpty()) {
            cols = line.split(QLatin1Char(','));
            humidity = int(cols.indexOf(QStringLiteral("Humidity (%RH)")));
            continue;
        }
        const QStringList p = line.split(QLatin1Char(','));
        if (p.size() < 12) continue;
        auto dbl = [&](int c) {
            bool ok = false;
            const double x = p[c].toDouble(&ok);
            return ok ? x : kNaN;
        };
        d.cycle << p[0].toInt();
        d.step << p[1].toInt();
        d.stepCount << p[2].toInt();
        d.kind << kindFrom(p[3]);
        d.t << dbl(4);
        d.stepT << dbl(5);
        d.v << dbl(6);
        d.i << dbl(7);
        d.qCharge << dbl(8);
        d.qDischarge << dbl(9);
        d.eCharge << dbl(10);
        d.eDischarge << dbl(11);
        if (cols.size() > 12 && p.size() > 12 && humidity != 12) d.temp << dbl(12);
        if (humidity >= 12 && p.size() > humidity) d.humidity << dbl(humidity);
    }
    if (d.temp.size() != d.size()) d.temp.clear();
    if (d.humidity.size() != d.size()) d.humidity.clear();
    d.checkTemperatures();
    if (d.isEmpty()) {
        if (error) *error = QStringLiteral("%1 has no records.").arg(QFileInfo(path).fileName());
        return false;
    }
    *out = d;
    return true;
}

bool isCyclerFile(const QString &path) {
    const QString s = QFileInfo(path).suffix().toLower();
    return s == QLatin1String("nda") || s == QLatin1String("ndax") || s == QLatin1String("csv") || s == QLatin1String("ndc") ||
           s == QLatin1String("xlsx");
}

// A data .ndc from BTS's own folder (file type 1), read with the same shared snapshot reader as Listen; versions 11-17
// take their runInfo (type 18) and step (type 7) parts from beside it (<name>_runInfo.ndc, <name>_step.ndc). Errors name the
// file's type and version, so a format not read yet shows what it is.
static bool readNdcFile(const QString &path, CyclerData *out, QString *error) {
    const QFileInfo fi(path);
    const bool bts = insideBtsFolder(path);
    QByteArray data;
    if (!readFileShared(path, &data, error, -1, bts)) return false;
    int type = 0, version = 0;
    if (!ndcFileInfo(data, &type, &version)) {
        if (error) *error = QStringLiteral("%1 is empty or not an .ndc file.").arg(fi.fileName());
        return false;
    }
    if (type != 1) {
        if (error) *error = QStringLiteral("%1 is an .ndc part without records (file type %2, version %3); open the "
                                           "data file beside it.").arg(fi.fileName()).arg(type).arg(version);
        return false;
    }
    QByteArray runInfo, step;
    if (newareNdcNeedsParts(version)) {
        QString runPath, stepPath, why;
        for (const QFileInfo &o : fi.dir().entryInfoList({QStringLiteral("*.ndc")}, QDir::Files, QDir::Name)) {
            const QString b = o.completeBaseName(), stem = fi.completeBaseName();   // exactly <stem>_runInfo / <stem>_step
            if (b.compare(stem + QLatin1String("_runInfo"), Qt::CaseInsensitive) &&
                b.compare(stem + QLatin1String("_step"), Qt::CaseInsensitive)) continue;
            QByteArray h;
            int t = 0;
            if (!readFileShared(o.absoluteFilePath(), &h, &why, 4, bts) || !ndcFileInfo(h, &t, nullptr)) continue;
            if (t == 18 && runPath.isEmpty()) runPath = o.absoluteFilePath();
            if (t == 7 && stepPath.isEmpty()) stepPath = o.absoluteFilePath();
        }
        if (runPath.isEmpty() || stepPath.isEmpty()) {
            if (error) *error = QStringLiteral("%1 (ndc version %2) needs its runInfo and step parts beside it; they are "
                                               "not there.").arg(fi.fileName()).arg(version);
            return false;
        }
        if (!readFileShared(runPath, &runInfo, error, -1, bts) || !readFileShared(stepPath, &step, error, -1, bts)) return false;
    }
    QString why;
    if (!readNdcData(data, runInfo.isEmpty() ? nullptr : &runInfo, step.isEmpty() ? nullptr : &step, out, &why)) {
        if (error) *error = QStringLiteral("%1 (ndc version %2) could not be read: %3.").arg(fi.fileName()).arg(version).arg(why);
        return false;
    }
    out->path = path;
    return true;
}

bool readCyclerFile(const QString &path, CyclerData *out, QString *error) {
    const QString s = QFileInfo(path).suffix().toLower();
    if (s == QLatin1String("nda") || s == QLatin1String("ndax")) return readNeware(path, out, error);
    if (s == QLatin1String("xlsx")) return readCyclerXlsx(path, out, error);
    if (s == QLatin1String("csv")) return readCyclerCsv(path, out, error);
    if (s == QLatin1String("ndc")) return readNdcFile(path, out, error);
    if (error) *error = QStringLiteral("%1: not a cycler file this program reads (.nda, .ndax, .xlsx, .ndc, .csv).").arg(QFileInfo(path).fileName());
    return false;
}

bool writeCyclerXlsx(const QString &path, const CyclerData &d, const CyclingDetail &det, QString *error) {
    DtaFile f;
    f.path = path;
    f.experiment = QStringLiteral("Cycling");
    auto set = [&](const QString &name, const QString &label, const Value &v) {
        Setting s;
        s.name = name;
        s.kind = QStringLiteral("LABEL");
        s.values << v;
        s.label = label;
        f.settings << s;
    };
    set(QStringLiteral("CELL"), QStringLiteral("Cell"), d.barcode);
    set(QStringLiteral("SOURCE"), QStringLiteral("File"), QFileInfo(d.path).fileName());
    set(QStringLiteral("INSTRUMENT"), QStringLiteral("Instrument"), d.instrument);
    if (!d.channel.isEmpty()) set(QStringLiteral("CHANNEL"), QStringLiteral("Channel"), d.channel);
    if (d.testId > 0) set(QStringLiteral("TEST"), QStringLiteral("Test"), QString::number(d.testId));
    if (d.started.isValid()) set(QStringLiteral("STARTED"), QStringLiteral("Started"), d.started.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    if (det.massG > 0) set(QStringLiteral("MASS"), QStringLiteral("Active mass (g)"), det.massG);
    set(QStringLiteral("REFCYCLE"), QStringLiteral("Retention relative to cycle"), double(det.referenceCycle));
    if (!d.remarks.isEmpty()) set(QStringLiteral("REMARKS"), QStringLiteral("Remarks"), d.remarks);

    const bool mass = det.massG > 0;
    Table c;
    c.name = QStringLiteral("Cycles");
    c.columns = {QStringLiteral("Cycle"), QStringLiteral("Charge capacity"), QStringLiteral("Discharge capacity")};
    c.units = {QStringLiteral("#"), QStringLiteral("mAh"), QStringLiteral("mAh")};
    if (mass) {
        c.columns << QStringLiteral("Specific charge capacity") << QStringLiteral("Specific discharge capacity");
        c.units << QStringLiteral("mAh/g") << QStringLiteral("mAh/g");
    }
    c.columns << QStringLiteral("Coulombic efficiency") << QStringLiteral("Energy efficiency") << QStringLiteral("Retention")
              << QStringLiteral("Charge energy") << QStringLiteral("Discharge energy") << QStringLiteral("Mean charge voltage")
              << QStringLiteral("Mean discharge voltage") << QStringLiteral("Charge current") << QStringLiteral("Discharge current")
              << QStringLiteral("Charge at constant voltage") << QStringLiteral("Start") << QStringLiteral("End");
    c.units << QStringLiteral("%") << QStringLiteral("%") << QStringLiteral("%") << QStringLiteral("mWh") << QStringLiteral("mWh")
            << QStringLiteral("V") << QStringLiteral("V") << QStringLiteral("mA") << QStringLiteral("mA") << QStringLiteral("%")
            << QStringLiteral("h") << QStringLiteral("h");
    auto opt = [](double v, double s = 1) { return std::isfinite(v) ? Value(v * s) : Value(QString()); };
    for (const CycleRow &r : det.rows) {
        Row row{double(r.cycle), r.qCharge * 1e3, r.qDischarge * 1e3};
        if (mass) row << r.qCharge * 1e3 / det.massG << r.qDischarge * 1e3 / det.massG;
        row << opt(r.ce, 100) << opt(r.ee, 100) << opt(r.retention, 100) << r.eCharge * 1e3 << r.eDischarge * 1e3 << opt(r.vCharge)
            << opt(r.vDischarge) << opt(r.iCharge, 1e3) << opt(r.iDischarge, 1e3) << opt(r.cvShare, 100) << r.tStart / 3600 << r.tEnd / 3600;
        c.rows << row;
    }
    Table t;
    t.name = QStringLiteral("Records");
    t.columns = {QStringLiteral("Cycle"), QStringLiteral("Step"), QStringLiteral("Step type"), QStringLiteral("Time"),
                 QStringLiteral("Step time"), QStringLiteral("Voltage"), QStringLiteral("Current"), QStringLiteral("Charge capacity"),
                 QStringLiteral("Discharge capacity"), QStringLiteral("Charge energy"), QStringLiteral("Discharge energy")};
    t.units = {QStringLiteral("#"), QStringLiteral("#"), QString(), QStringLiteral("s"), QStringLiteral("s"), QStringLiteral("V"),
               QStringLiteral("mA"), QStringLiteral("mAh"), QStringLiteral("mAh"), QStringLiteral("mWh"), QStringLiteral("mWh")};
    const bool temp = d.temp.size() == d.size();
    if (temp) t.columns << QStringLiteral("Temperature"), t.units << QStringLiteral("°C");
    const bool humidity = d.humidity.size() == d.size();
    if (humidity) t.columns << QStringLiteral("Humidity"), t.units << QStringLiteral("%RH");
    for (int k = 0; k < d.size(); ++k) {
        Row row{double(d.cycle.value(k)), double(d.step.value(k)), stepName(d.kind.value(k)), opt(d.t.value(k)), opt(d.stepT.value(k)),
                opt(d.v[k]), opt(d.i.value(k), 1e3), opt(d.qCharge.value(k), 1e3), opt(d.qDischarge.value(k), 1e3),
                opt(d.eCharge.value(k), 1e3), opt(d.eDischarge.value(k), 1e3)};
        if (temp) row << opt(d.temp[k]);
        if (humidity) row << opt(d.humidity[k]);
        t.rows << row;
    }
    f.tables << c << t;
    try {
        writeXlsx(f, path);
    } catch (const WriteError &e) {
        if (error) *error = e.message();
        return false;
    }
    return true;
}

}  // namespace echem
