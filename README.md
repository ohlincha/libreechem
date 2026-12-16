# LibreEchem

Open software for electrochemistry instruments. First step: **convert Gamry data files (.DTA) to Excel and CSV**,
one file at a time or whole folders.

**Latest release: [0.1.0](https://github.com/ohlincha/libreechem/releases/latest)** (16 December 2026): Gamry .DTA →
Excel (.xlsx) and CSV. Installers for Windows, macOS and Linux.

![LibreEchem](docs/screenshot.png)

## What it does

- **Excel**: one workbook per data file. Sheet *Settings*: experiment, title, date, notes and every setting in words
  (potentials say *vs. Eoc* or *vs. Eref*, switches *on*/*off*). One sheet per data table: impedance (`ZCURVE`), the
  open-circuit potential before it (`OCVCURVE`), the curve of a CV, chronoamperometry, … with units in the column
  titles. The cycles of a CV (CURVE1, CURVE2, …) are one sheet with a *Cycle* column.
- **CSV**: one file per table (`<name>_ZCURVE.csv`, …) and `<name>_settings.csv`, UTF-8. Either semicolons and
  decimal commas (opens directly in Excel set to Swedish) or commas and decimal points.
- Into one folder, files of the same name from different folders keep apart (`day1/EIS.DTA`, `day2/EIS.DTA` →
  `EIS.xlsx`, `day2_EIS.xlsx`).
- Numbers stay numbers; nothing is rounded. Gamry's overload flags (column *Over*) are kept as text.
- Existing files are only replaced when you say so.

## Use

Open LibreEchem, *Add files…* or *Add folder…* (every .DTA file in it and its subfolders), choose where to save
(beside each file or one folder) and Excel and/or CSV, then *Convert*.

Command line:

```
libreechem convert [--xlsx] [--csv | --csv-semicolon] [--out FOLDER] [--overwrite] FILE|FOLDER ...
libreechem info FILE
```

## Install

Windows (.exe), macOS (.dmg) and Linux (.deb) from the [releases](https://github.com/ohlincha/libreechem/releases).
Or run from source with Python 3.8+ (Tk included): `python3 -m libreechem`.

## Status

Tested with: the lab's Gamry Interface 1010E data files (267 files: impedance, CV, chronoamperometry,
chronopotentiometry, LSV, charge/discharge) and public sample files. Controlling the potentiostat is the next step.

C. André Ohlin, Umeå University. MIT licence.
