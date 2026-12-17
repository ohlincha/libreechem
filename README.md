# LibreEchem

Open software for electrochemistry instruments: **LibreEchem** (potentiostats, the Gamry Interface 1010E first),
**LibreCycler** (battery cyclers, Neware first) and **DTA Converter** (Gamry .DTA files to Excel and CSV). The
programs share one core and open each other's files.

**Latest release: [0.6.0](https://github.com/ohlincha/libreechem/releases/latest)** (17 December 2026): new analyses
(chronoamperometry, galvanostatic cycling of metal cells, charge–discharge and self-discharge), the circuit drawn and
built by clicking, and fixes from checks against independent software on the lab's own files (impedance fits against
impedance.py, CV peaks, LibreCycler against BTS's exports).

![DTA Converter](docs/screenshot.png)

## LibreEchem

Analysis and measurement in one window: **Set up** a method, **Measure** (the Gamry Interface 1010E, or the built-in
simulator for practice), **Results** with numbered steps, plots and findings. Every result passes its checks before
it can be copied or reported, and the findings say what to do when it doesn't.

- Impedance fit (equivalent circuits, Kramers–Kronig check), conductivity, MacMullin number (stacks of 1, 2, 3
  layers), transference number (Bruce–Vincent, with conditioning and spectra during the polarisation), stability
  window (threshold and tangent onset), cyclic voltammetry (peaks, b-value, capacitive share, Randles–Ševčík D),
  chronoamperometry (charge, steady state, decay time, Cottrell D), galvanostatic cycling of symmetric Na/Li cells
  (overpotential per cycle, short circuits, Sand's transition time; V/I of a resistor), charge–discharge of
  capacitors and batteries (capacitance, ESR, efficiencies, retention, self-discharge), corrosion (Tafel slopes and
  icorr with a Butler–Volmer fit and Tafel lines, polarisation resistance, corrosion rate by ASTM G102, cyclic
  polarisation: breakdown and repassivation potentials, corrosion potential and its drift), rotating disc (Levich D or
  n, Koutecký–Levich kinetic current), Mott–Schottky (flat-band potential, carrier density, frequency dispersion),
  exchange current from the charge-transfer resistance, cell constant and instrument check.
- Every analysis can also be measured: Set up holds a sequence for each (with its checks before Start), and the
  simulator has cells for them (corroding steel, a stainless steel that pits, a rotating disc, a semiconductor).
- Reads Gamry .DTA files and CSV. A CV run steps through several scan rates in one file; Gamry's one file per rate
  works too. An overloaded rate stops, is kept apart, and the faster rates are skipped.
- Uncertainties (k = 1) on every result, a comparison across samples, PDF reports with all plots, inputs and findings.

![LibreEchem: cyclic voltammetry over five scan rates (simulated redox couple)](docs/libreechem.png)

Command line checker: `echemcheck --summary FILE…`, `echemcheck --cv FILE…`, `--window`, `--ca`, `--cp`, `--gcd`,
`--corrosion`, `--rde`, `--mott-schottky`, `--kinetics`; `--simulate KEY DIR` writes a simulator run's files.

## LibreCycler

Battery cycling tests: open a Neware file (.ndax, .nda: BTS 7, 8 and 9) or LibreCycler's own record and read the
verdict, the values and the findings.

- Capacity and coulombic and energy efficiency per cycle (cells that start with a charge or with a discharge),
  retention and fade per cycle with its uncertainty, cycles to 80 %, first-cycle loss, mean voltages and hysteresis.
- Rate tests found by themselves: the capacity at each current; retention and fade only at one current.
- Interruptions and pauses are listed; several files of one cell (a test restarted after a stop) join into one record.
- Voltage profiles of chosen cycles, dQ/dV, voltage and current over time, the table of cycles; export to Excel.
- A simulated cell (CCCV charge, CC discharge) for practice. Control of the cycler itself comes later.

![LibreCycler: voltage profiles of a simulated cell](docs/librecycler.png)

Neware file layout as worked out by the [NewareNDA](https://github.com/d-cogswell/NewareNDA) project (BSD-3-Clause);
LibreCycler's reader is its own C++ code, checked against NewareNDA's reference outputs for its 12 sample files.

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
rights needed; LibreCycler comes with LibreEchem), macOS 12+ (`LibreEchem-…`, `LibreCycler-…`, `DTA-Converter-…-macOS-universal.dmg`, Apple Silicon and
Intel; not notarized: the first time, open it once, then *System Settings ▸ Privacy & Security ▸ Open Anyway*), Debian
13 / Ubuntu 24.04 (`libreechem_…deb`, `librecycler_…deb`, `dta-converter_…deb`, or `sudo apt install libreechem librecycler dta-converter` from the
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
LibreCycler: tested with public Neware sample files (BTS 7.6, 8.0, 9.0, 9.1) and its simulator; not yet with the lab's
own Neware files.

C. André Ohlin, Umeå University. MIT licence.
