// The comms feed: short lines on what goes to and comes from the instrument (the 1010E's bytes, each step's start,
// readings and end), for the bar at the bottom of the window. Thread-safe; keeps the last 2000 lines.
#pragma once

#include "core/acquire.h"

#include <QString>
#include <QVector>

#include <memory>

namespace echem {

struct TrafficLine {
    qint64 seq = 0;
    QString text;   // "hh:mm:ss.zzz  → …" (sent), "← …" (received), "· …" (note)
};

void traffic(char dir, const QString &text);   // dir: '>' sent, '<' received, anything else a note
QVector<TrafficLine> trafficSince(qint64 seq);  // the lines after seq, oldest first

// an instrument whose steps and readings go to the comms feed (readings at most once a second)
class TrafficInstrument : public Instrument {
public:
    explicit TrafficInstrument(std::shared_ptr<Instrument> inner) : m_inner(std::move(inner)) {}
    QString name() const override { return m_inner->name(); }
    bool simulated() const override { return m_inner->simulated(); }
    bool run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
             QString *error) override;

private:
    std::shared_ptr<Instrument> m_inner;
};

}  // namespace echem
