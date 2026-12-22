#include "cycler/teststore.h"

#include <QDateTime>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QLocale>
#include <QRegularExpression>
#include <QSettings>
#include <cmath>

using namespace echem;

namespace TestStore {
namespace {
bool simulated = false;
QString key(const QString &id, const char *what) { return QStringLiteral("tests/%1/%2").arg(id, QLatin1String(what)); }
}

void setSimulated(bool on) { simulated = on; }

QString id(const BtsTestKey &k) {
    return k.testId ? QStringLiteral("%1%2-%3").arg(simulated ? QStringLiteral("sim-") : QString(), btsChannelName(k.ch)).arg(k.testId) : QString();
}

QString id(const CyclerData &d) {
    static const QRegularExpression full(QStringLiteral("^Unit (\\d+) · channel (\\d+)-(\\d+)$"));
    const auto m = full.match(d.channel);
    if (m.hasMatch() && d.testId > 0)
        return QStringLiteral("%1%2-%3-%4-%5").arg(d.instrument == kSimulatedCycler ? QStringLiteral("sim-") : QString(), m.captured(1), m.captured(2),
                                                     m.captured(3)).arg(d.testId);
    if (d.path.isEmpty()) return {};
    // another test saved under the same file name is another test: its start and first records count too
    QStringList what{QFileInfo(d.path).absoluteFilePath(), d.started.toString(Qt::ISODate), d.channel, QString::number(d.testId)};
    for (int k = 0; k < std::min(50, d.size()); ++k) what << QString::number(d.v[k], 'g', 6);
    return QStringLiteral("file-") + QString::fromLatin1(
        QCryptographicHash::hash(what.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha1).toHex().left(16));
}

std::optional<QString> name(const QString &id) {
    const QSettings s;
    if (id.isEmpty() || !s.contains(key(id, "name"))) return std::nullopt;
    return s.value(key(id, "name")).toString();
}

void setName(const QString &id, const QString &name, const QString &barcode) {
    if (id.isEmpty()) return;
    QString t = name.simplified().left(80);
    QSettings s;
    if (t == barcode.simplified()) s.remove(key(id, "name"));   // the barcode itself, or nothing where there is none
    else s.setValue(key(id, "name"), t);
}

QString cellName(const QString &id, const QString &barcode) { return name(id).value_or(barcode.simplified()); }

CyclePlan plan(const QString &id) { return id.isEmpty() ? CyclePlan{} : planFromText(QSettings().value(key(id, "schedule")).toString()); }

void setPlan(const QString &id, const CyclePlan &p) {
    if (id.isEmpty() || !usablePlan(p)) return;
    QSettings s;
    s.setValue(key(id, "schedule"), planToText(p));
    s.remove(key(id, "no_schedule"));
}

void setNoPlan(const QString &id) {
    if (!id.isEmpty() && plan(id).isEmpty()) QSettings().setValue(key(id, "no_schedule"), true);
}

bool noPlan(const QString &id) { return !id.isEmpty() && QSettings().value(key(id, "no_schedule")).toBool(); }

bool ask(QWidget *parent, const QString &id, const QString &where, const QString &barcode) {
    if (id.isEmpty()) return false;
    bool ok = false;
    const QString t = QInputDialog::getText(parent, QStringLiteral("Name cell"), where, QLineEdit::Normal, cellName(id, barcode), &ok);
    if (ok) setName(id, t, barcode);
    return ok;
}
}  // namespace TestStore

LeftText::LeftText(const BtsChannelInfo &c, double now) {
    const TimeLeft &t = c.left;
    const BtsTile tile = btsTile(c);
    if (tile == BtsTile::Idle || tile == BtsTile::NoData || tile == BtsTile::Finished) return;   // nothing runs
    halted = t.state == TimeLeft::NotRunning || t.state == TimeLeft::Paused;
    cycles = cyclesLeftText(t);
    if (!cycles.isEmpty()) count = QString::number(t.cycles);
    const bool runs = tile != BtsTile::Stopped && tile != BtsTile::Protected && !btsStale(c, now);
    switch (t.state) {
    case TimeLeft::NoPlan:
        if (!c.testId) return;
        if (TestStore::noPlan(TestStore::id(BtsTestKey{c.key, c.testId}))) {
            tip = QStringLiteral("Time left unknown: the file opened has no schedule. Export the test from BTS as .ndax and open that (File ▸ Open).");
            if (runs) missing = QStringLiteral("Time left: no schedule in the file");
        } else {
            tip = QStringLiteral("Time left unknown: no schedule. Open this channel's .ndax file (File ▸ Open).");
            if (runs) missing = QStringLiteral("Time left: open the .ndax file");
        }
        return;
    case TimeLeft::NoMatch:
        if (runs) missing = QStringLiteral("Time left: open a new .ndax file");
        tip = QStringLiteral("Time left unknown: the schedule was changed during the test. Open a new .ndax export of it (File ▸ Open).");
        return;
    case TimeLeft::Finished: return;
    case TimeLeft::NotRunning:
        cycles = t.cycles == 0 ? QStringLiteral("in the last cycle") : t.cycles == 1 ? QStringLiteral("1 cycle not run")
                                                                       : QStringLiteral("%1 cycles not run").arg(t.cycles);
        tip = QStringLiteral("The test is stopped: no finishing time.");
        return;
    case TimeLeft::Paused: tip = QStringLiteral("The test is paused: no finishing time."); return;
    case TimeLeft::CyclesOnly:
        tip = QStringLiteral("Time left unknown until each kind of step has run once.");
        return;
    case TimeLeft::Estimated: break;
    }
    if (btsStale(c, now)) {
        tip = QStringLiteral("Time left unknown: no data from the channel.");
        return;
    }
    time = timeLeftText(t);
    tip = QStringLiteral("Estimate from the schedule and the duration of the last cycles");
    if (t.certain()) {
        const double grid = t.seconds < 6 * 3600 ? 600 : 3600;   // no more precise than the estimate
        const QDateTime at = QDateTime::fromMSecsSinceEpoch(qint64(std::round((c.leftFrom + t.seconds) / grid) * grid * 1000));
        const QLocale en = QLocale::c();
        time += QStringLiteral(" · ") + en.toString(at, t.seconds < 2 * 86400     ? QStringLiteral("d MMM HH:mm")
                                                        : t.seconds < 180.0 * 86400 ? QStringLiteral("d MMM") : QStringLiteral("d MMM yyyy"));
        tip += QStringLiteral(": %1–%2").arg(durationText(t.low), durationText(t.high));
    }
    if (t.newCurrents) tip += QStringLiteral(". Some steps left run at a current not used yet");
    tip += QLatin1Char('.');
}

QString LeftText::line() const { return time.isEmpty() ? cycles : QStringLiteral("%1 · %2").arg(cycles, time); }

QString plainTip(const QStringList &lines) {
    QStringList o;
    for (const QString &l : lines)
        if (!l.isEmpty()) o << l.toHtmlEscaped();
    return QStringLiteral("<div>%1</div>").arg(o.join(QStringLiteral("<br>")));
}

QString shortened(const QString &name, int length) {
    return name.size() <= length ? name : name.left(length - 1).trimmed() + QStringLiteral("…");
}
