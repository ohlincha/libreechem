#pragma once
// What LibreCycler keeps per test (unit, channel and test number) in its settings: the cell's name typed by the user, and
// the test's schedule once it was seen, so both are there after a restart. A new test on a channel has neither.
#include "core/btslive.h"

#include <QString>
#include <optional>

const QString kSimulatedCycler = QStringLiteral("Simulated cycler");   // the instrument in the simulator's data and records

namespace TestStore {
// The simulator's tests are kept apart from a real unit's with the same number: set at the start of each session.
void setSimulated(bool on);
// "24-1-6-123"; empty where the test is not known (then nothing is kept)
QString id(const echem::BtsTestKey &key);
QString id(const echem::CyclerData &d);   // from the channel and test number of a file; else the file's own path

// the name typed (may be empty: the barcode was cleared); none if the user gave none
std::optional<QString> name(const QString &id);
void setName(const QString &id, const QString &name, const QString &barcode);
QString cellName(const QString &id, const QString &barcode);   // the name typed, else the barcode

echem::CyclePlan plan(const QString &id);
void setPlan(const QString &id, const echem::CyclePlan &plan);
// cycles in all as typed by the user, for a test whose schedule is not known; 0: unknown
int cyclesInTotal(const QString &id);
void setCyclesInTotal(const QString &id, int cycles);
bool askCycles(QWidget *parent, const QString &id, const QString &where);   // false if cancelled

// asks for the name; false if cancelled. where: "1-6, test 123"
bool ask(QWidget *parent, const QString &id, const QString &where, const QString &barcode);
}  // namespace TestStore

// Times of the step and of the test, with the same four labels everywhere: "Step remaining: 1 h 25 min", "Step elapsed: 8 h 44 min",
// "Test remaining: 41 d", "Test elapsed: 12 d 4 h". What is not known is empty; nothing remains of a test that does not run
struct LeftText {
    QString stepElapsed, stepRemaining, testElapsed, testRemaining;   // the values alone
    QString cycles;   // remaining: "118"
    QString end;      // the date of the end, where the estimate is good enough
    QString stale;    // "not heard for 3 h"; then there is no time
    QString tip;      // what the estimate rests on
    bool runs = false;
    LeftText() = default;
    LeftText(const echem::BtsChannelInfo &c, double now);
    QStringList lines() const;   // for the run and the tooltips: the step's times, the test's and the cycles
};
QString labelled(const char *label, const QString &value);   // "Test elapsed: 12 d 4 h"; empty without a value
QString tightUnits(const QString &text);   // "12 d 4 h" as "12d 4h", where there is little room

QString plainTip(const QStringList &lines);   // a tooltip that shows names as typed, never as markup
QString shortened(const QString &name, int length);
