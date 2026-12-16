# LibreEchem

Open software for electrochemistry instruments (the Gamry Interface 1010E potentiostat first). It starts with
**DTA Converter**: Gamry data files (.DTA) to Excel and CSV, one file at a time or whole folders.

**Latest release: [0.2.0](https://github.com/ohlincha/libreechem/releases/latest)** (16 December 2026): DTA Converter
in C++/Qt with proper installers (Windows setup, macOS app, Debian/Ubuntu packages). Its output is the same as 0.1.0's.

![DTA Converter](docs/screenshot.png)

## DTA Converter

- **Excel**: one workbook per data file. Sheet *Settings*: experiment, title, date, notes and every setting in words
  (potentials say *vs. Eoc* or *vs. Eref*, switches *on*/*off*). One sheet per data table: impedance (`ZCURVE`), the
  open-circuit potential before it (`OCVCURVE`), the curve of a CV, chronoamperometry, … with units in the column
  titles. The cycles of a CV (CURVE1, CURVE2, …) are one sheet with a *Cycle* column.
- **CSV**: one file per table (`<name>_ZCURVE.csv`, …) and `<name>_settings.csv`, UTF-8. Commas and decimal points
  (the default), or semicolons and decimal commas.
- Into one folder, files of the same name from different folders keep apart (`day1/EIS.DTA`, `day2/EIS.DTA` →
  `EIS.xlsx`, `day2_EIS.xlsx`).
- Numbers stay numbers, with every digit in the file (Excel itself shows at most 15). Gamry's overload flags (column *Over*) are kept as text.
- Existing files are only replaced when you say so.

Open DTA Converter, *Add files…* or *Add folder…* (every .DTA file in it and its subfolders; or drop them on the
window), choose where to save (beside each file or one folder) and Excel and/or CSV, then *Convert*.

Command line (`dtaconvert`; on macOS inside the app: `/Applications/DTA Converter.app/Contents/MacOS/dtaconvert`):

```
dtaconvert convert [--xlsx] [--csv | --csv-semicolon] [--out FOLDER] [--overwrite] FILE|FOLDER ...
dtaconvert info FILE
```

## Install

From the [releases](https://github.com/ohlincha/libreechem/releases): Windows (`DTA-Converter-…-Windows-x64-Setup.exe`,
no administrator rights needed), macOS 12+ (`DTA-Converter-…-macOS-universal.dmg`, Apple Silicon and Intel; not notarized:
the first time, open it once, then *System Settings ▸ Privacy & Security ▸ Open Anyway*), Debian 13 / Ubuntu 24.04 (`dta-converter_…deb`, or
`sudo apt install dta-converter` from the [APT repository](https://ohlincha.github.io/apt)).

Build from source: Qt 6.2+ and CMake 3.21+.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build
```

## Status

Tested with: the lab's Gamry Interface 1010E data files (267 files: impedance, CV, chronoamperometry,
chronopotentiometry, LSV, charge/discharge) and public sample files. Controlling the potentiostat is the next step
(the LibreEchem program).

C. André Ohlin, Umeå University. MIT licence.
