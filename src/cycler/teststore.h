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
// a file of the test was opened and had no schedule to read: said instead of asking for the file again
void setNoPlan(const QString &id);
bool noPlan(const QString &id);

// asks for the name; false if cancelled. where: "1-6, test 123"
bool ask(QWidget *parent, const QString &id, const QString &where, const QString &barcode);
}  // namespace TestStore

// cycles and time left as the overview, the list and the run show them
struct LeftText {
    QString cycles;   // "34 cycles left"
    QString count;    // "34"
    QString time;     // "≈ 12 days · 3 Jan"
    QString tip;      // what it rests on, or why it is not known
    QString missing;  // running, nothing known: what to do about it, in a few words ("Time left: open the .ndax file")
    bool halted = false;   // stopped or paused: there is no time left to know
    LeftText() = default;
    LeftText(const echem::BtsChannelInfo &c, double now);
    QString line() const;     // both; empty when neither is known
};

QString plainTip(const QStringList &lines);   // a tooltip that shows names as typed, never as markup
QString shortened(const QString &name, int length);
