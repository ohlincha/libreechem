#include "core/traffic.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>

#include <cmath>
#include <deque>

namespace echem {

namespace {
QMutex g_mx;
std::deque<TrafficLine> g_lines;
qint64 g_seq = 0;

QString num(double v, const char *unit) {
    return std::isfinite(v) ? QStringLiteral("%1 %2").arg(v, 0, 'g', 5).arg(QLatin1String(unit)) : QString();
}
}  // namespace

void traffic(char dir, const QString &text) {
    const QString arrow = dir == '>' ? QStringLiteral("→ ") : dir == '<' ? QStringLiteral("← ") : QStringLiteral("· ");
    QMutexLocker l(&g_mx);
    g_lines.push_back({++g_seq, QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz")) + QStringLiteral("  ") +
                                    arrow + text.left(200)});
    while (g_lines.size() > 2000) g_lines.pop_front();
}

QVector<TrafficLine> trafficSince(qint64 seq) {
    QMutexLocker l(&g_mx);
    QVector<TrafficLine> out;
    for (const TrafficLine &t : g_lines)
        if (t.seq > seq) out.push_back(t);
    return out;
}

bool TrafficInstrument::run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint,
                            const std::atomic_bool &stop, QString *error) {
    traffic('>', QStringLiteral("%1%2").arg(techniqueName(s.kind), s.name.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(s.name)));
    QElapsedTimer clock;
    clock.start();
    qint64 last = -1000;
    int n = 0;
    const bool ok = m_inner->run(
        s, ocp,
        [&](const Point &p) {
            ++n;
            if (clock.elapsed() - last >= 1000) {   // a reading a second at most
                last = clock.elapsed();
                QStringList parts;
                if (std::isfinite(p.f)) parts << num(p.f, "Hz") << QStringLiteral("|Z| %1 Ω").arg(std::abs(p.z), 0, 'g', 4);
                else parts << num(p.t, "s") << num(p.v, "V") << num(p.i, "A");
                parts.removeAll(QString());
                traffic('<', QStringLiteral("point %1: %2").arg(n).arg(parts.join(QStringLiteral(", "))));
            }
            onPoint(p);
        },
        stop, error);
    traffic('.', ok ? QStringLiteral("%1 done, %2 points").arg(techniqueName(s.kind)).arg(n)
                    : (error && !error->isEmpty() ? QStringLiteral("%1: %2").arg(techniqueName(s.kind), *error)
                                                  : QStringLiteral("%1 stopped").arg(techniqueName(s.kind))));
    return ok;
}

}  // namespace echem
