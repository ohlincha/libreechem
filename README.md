# LibreEchem

Open software for electrochemistry instruments (the Gamry Interface 1010E potentiostat first). It starts with
**DTA Converter**: Gamry data files (.DTA) to Excel and CSV, one file at a time or whole folders.

**Latest release: [0.3.1](https://github.com/ohlincha/libreechem/releases/latest)** (17 December 2026): first release of
LibreEchem itself (analyses, guided runs, simulator; measuring on the 1010E is still off), next to the DTA Converter.

![DTA Converter](docs/screenshot.png)

## LibreEchem

Analysis and measurement in one window: **Set up** a method, **Measure** (the Gamry Interface 1010E, or the built-in
simulator for practice), **Results** with numbered steps, plots and findings. Every result passes its checks before
it can be copied or reported, and the findings say what to do when it doesn't.

- Impedance fit (equivalent circuits, Kramers–Kronig check), conductivity, MacMullin number (stacks of 1, 2, 3
  layers), transference number (Bruce–Vincent, with conditioning and spectra during the polarisation), stability
  window, cyclic voltammetry (peaks, b-value, capacitive share, Randles–Ševčík D), cell constant and instrument check.
- Reads Gamry .DTA files and CSV. A CV run steps through several scan rates in one file; Gamry's one file per rate
  works too. An overloaded rate stops, is kept apart, and the faster rates are skipped.
- Uncertainties (k = 1) on every result, a comparison across samples, PDF reports with all plots, inputs and findings.

![LibreEchem: cyclic voltammetry over five scan rates (simulated redox couple)](docs/libreechem.png)

Command line checker: `echemcheck --summary FILE…`, `echemcheck --cv FILE…`.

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

From the [releases](https://github.com/ohlincha/libreechem/releases): Windows (`LibreEchem-…-Windows-x64-Setup.exe`,
`LibreEchem-…-Windows7-x64-Setup.exe` for Windows 7 SP1, `DTA-Converter-…-Windows-x64-Setup.exe`; no administrator
rights needed), macOS 12+ (`LibreEchem-…-macOS-universal.dmg`, `DTA-Converter-…-macOS-universal.dmg`, Apple Silicon and
Intel; not notarized: the first time, open it once, then *System Settings ▸ Privacy & Security ▸ Open Anyway*), Debian
13 / Ubuntu 24.04 (`libreechem_…deb`, `dta-converter_…deb`, or `sudo apt install libreechem dta-converter` from the
[APT repository](https://ohlincha.github.io/apt)). On Linux the libreechem package gives the logged-in user access to
the 1010E (udev rule); on Windows LibreEchem uses the instrument's installed Gamry USB driver.

Build from source: Qt 6.2+ and CMake 3.21+.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build
```

## Status

Tested with: the lab's Gamry Interface 1010E data files (267 files: impedance, CV, chronoamperometry,
chronopotentiometry, LSV, charge/discharge), public sample files and the simulator. The 1010E: LibreEchem connects
and identifies it (tested against the vendor software's messages, not yet on the instrument); measuring on it is
being added. Until then, measure with Gamry's software and analyse the files in LibreEchem.

C. André Ohlin, Umeå University. MIT licence.
