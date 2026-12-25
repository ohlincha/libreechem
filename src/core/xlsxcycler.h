#pragma once
// The Excel export (.xlsx) of Neware's BTS client: sheets unit, test, cycle, step, record, log, ... The record sheet
// becomes the CyclerData; the test sheet gives the active mass, the nominal capacity, names and start.
//
// The export rounds: capacity (Ah) and current (A) often stand to 0.1 mAh and 0.1 mA, while the specific capacity
// (mAh/g) keeps two decimals. With the active mass stated, the capacity is made from the finer column, and the current
// of a constant-current step whose column is too coarse from the step's own charge and time; both are said.
//
// Sheets can be hundreds of MB unpacked: they are read as a stream, a few MB at a time.
#include "cycler.h"

namespace echem {

bool readCyclerXlsx(const QString &path, CyclerData *out, QString *error);

}  // namespace echem
