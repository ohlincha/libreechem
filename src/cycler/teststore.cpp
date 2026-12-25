#include "cycler/teststore.h"

#include <QDateTime>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QLocale>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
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
}

int cyclesInTotal(const QString &id) { return id.isEmpty() ? 0 : std::max(0, QSettings().value(key(id, "cycles")).toInt()); }

void setCyclesInTotal(const QString &id, int cycles) {
    if (id.isEmpty()) return;
    if (cycles > 0) QSettings().setValue(key(id, "cycles"), cycles);
    else QSettings().remove(key(id, "cycles"));
}

bool askCycles(QWidget *parent, const QString &id, const QString &where) {
    if (id.isEmpty()) return false;
    QInputDialog d(parent);
    d.setWindowTitle(QStringLiteral("Cycles in total"));
    d.setLabelText(QStringLiteral("%1 (empty: unknown)").arg(where));
    if (const int n = cyclesInTotal(id)) d.setTextValue(QString::number(n));
    if (auto *edit = d.findChild<QLineEdit *>()) edit->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("\\d{0,5}")), edit));
    if (d.exec() != QDialog::Accepted) return false;
    setCyclesInTotal(id, d.textValue().toInt());
    return true;
}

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
    const BtsStatus *s = btsReading(c);
    if (!s || tile == BtsTile::Idle || tile == BtsTile::NoData) return;
    if (btsStale(c, now)) {
        stale = QStringLiteral("not heard for %1").arg(elapsedText(now - btsLastHeard(c)));
        return;
    }
    testElapsed = elapsedText(btsTestSeconds(c));
    if (s->step > 0 && s->stepCode != kNewareEndStep) stepElapsed = elapsedText(s->stepTime);
    runs = tile == BtsTile::Charge || tile == BtsTile::Discharge || tile == BtsTile::Cv || tile == BtsTile::Rest;
    if (!runs || t.state == TimeLeft::NotRunning || t.state == TimeLeft::Paused) return;
    if (c.stepLeft.known) {
        stepRemaining = remainingText(c.stepLeft.low, c.stepLeft.high);
        tip = QStringLiteral("Step: estimate from the last cycles, %1 to %2.").arg(durationText(c.stepLeft.low), durationText(c.stepLeft.high));
    }
    if (!cyclesLeftText(t).isEmpty()) cycles = QString::number(t.cycles);
    if (t.state != TimeLeft::Estimated) return;
    testRemaining = timeLeftText(t);
    if (!tip.isEmpty()) tip += QLatin1Char('\n');
    tip += t.fromCycles ? QStringLiteral("Test: estimate from the last cycles") : QStringLiteral("Test: estimate from the schedule and the duration of the last cycles");
    tip += QStringLiteral(", %1 to %2").arg(durationText(t.low), durationText(t.high));
    if (t.fromCycles) {
        tip += QLatin1Char('.');
        return;
    }
    if (t.certain()) {
        const double grid = t.seconds < 6 * 3600 ? 600 : 3600;   // no more precise than the estimate
        const QDateTime at = QDateTime::fromMSecsSinceEpoch(qint64(std::round((c.leftFrom + t.seconds) / grid) * grid * 1000));
        end = QLocale::c().toString(at, t.seconds < 2 * 86400     ? QStringLiteral("d MMM HH:mm")
                                        : t.seconds < 180.0 * 86400 ? QStringLiteral("d MMM") : QStringLiteral("d MMM yyyy"));
        tip += QStringLiteral(". End: %1").arg(end);
    }
    if (t.newCurrents) tip += QStringLiteral(". Some steps left run at a current not used yet");
    tip += QLatin1Char('.');
}

QString labelled(const char *label, const QString &value) {
    return value.isEmpty() ? QString() : QStringLiteral("%1: %2").arg(QLatin1String(label), value);
}
QStringList LeftText::lines() const {
    QStringList step{labelled("Step remaining", stepRemaining), labelled("Step elapsed", stepElapsed)};
    QStringList test{labelled("Test remaining", testRemaining), labelled("Test elapsed", testElapsed), labelled("Cycles remaining", cycles),
                     labelled("End", end), stale};
    step.removeAll(QString());
    test.removeAll(QString());
    QStringList l{step.join(QStringLiteral(" · ")), test.join(QStringLiteral(" · "))};
    l.removeAll(QString());
    return l;
}
QString tightUnits(const QString &text) {
    static const QRegularExpression unit(QStringLiteral("(\\d) (d|h|min)\\b"));
    return QString(text).replace(unit, QStringLiteral("\\1\\2"));
}

QString plainTip(const QStringList &lines) {
    QStringList o;
    for (const QString &l : lines)
        if (!l.isEmpty()) o << l.toHtmlEscaped();
    return QStringLiteral("<div>%1</div>").arg(o.join(QStringLiteral("<br>")));
}

QString shortened(const QString &name, int length) {
    return name.size() <= length ? name : name.left(length - 1).trimmed() + QStringLiteral("…");
}
