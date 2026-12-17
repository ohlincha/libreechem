#pragma once
// LibreCycler's own record of a cycling test: a CSV file anyone can open (UTF-8, comma, decimal point), with the
// cell's details in "# key: value" lines at the top. LibreCycler opens it again as if just measured.
// Also: any cycler file the program reads (Neware .nda/.ndax, our CSV), and the export to Excel.
#include "core/cycler.h"
#include "core/cycling.h"

namespace echem {

bool writeCyclerCsv(const QString &path, const CyclerData &d, QString *error);
bool readCyclerCsv(const QString &path, CyclerData *out, QString *error);
// by extension: .nda/.ndax (Neware), .csv (ours)
bool readCyclerFile(const QString &path, CyclerData *out, QString *error);
bool isCyclerFile(const QString &path);
// an Excel workbook: the cell, the cycles table (capacities in mAh and mAh/g when a mass is known) and every record
bool writeCyclerXlsx(const QString &path, const CyclerData &d, const CyclingDetail &det, QString *error);

}  // namespace echem
