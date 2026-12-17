#pragma once
// Neware BTS battery-cycler files: .nda (versions 29 and 130: BTS 7.x, 9.0, 9.1) and .ndax (zip of XML + .ndc
// binary files, ndc versions 2, 5, 11, 14, 16, 17). Read into CyclerData in SI units, current positive = charge.
#include "cycler.h"

#include <QByteArray>
#include <QString>

namespace echem {

// Reads one .nda or .ndax file (chosen by extension, falling back to the content). Cycle numbers are counted the
// way NewareNDA's default does: a new cycle starts at a charge step that follows a discharge.
bool readNeware(const QString &path, CyclerData *out, QString *error);

// The same from memory, for files read elsewhere (e.g. with full sharing from BTS's own folders while BTS writes
// them). A data .ndc on its own (file type 1) needs its runInfo and step parts for versions 11 to 17
// (newareNdcNeedsParts); a record that does not parse ends the data instead of failing it (a file being written).
// Version 2 records carry the test's identity, returned in *id (zero otherwise).
struct NdcIdentity {
    int unit = 0, channel = 0;
    quint32 testId = 0;
};
bool ndcFileInfo(const QByteArray &d, int *fileType, int *version);   // false if too short
bool newareNdcNeedsParts(int version);
bool readNdcData(const QByteArray &data, const QByteArray *runInfo, const QByteArray *step, CyclerData *out,
                 QString *error, NdcIdentity *id = nullptr);
bool readNdaxData(const QString &path, const QByteArray &bytes, CyclerData *out, QString *error);

// Neware's step-type codes (the "status" of a record: 1 CC charge, 2 CC discharge, 4 rest, 7 CCCV charge, ...), as
// in the files and on the network
CycStep newareStep(int code);
bool newareKnownStep(int code);
int newareCode(CycStep kind);   // the inverse, for the simulated cycler (0: none)
// the current-range setting of a record -> mA per raw unit (NaN: not known)
double newareRangeMa(qint32 range);

}  // namespace echem
