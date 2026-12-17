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
  capacitors and batteries (capacitance, ESR, efficiencies, retention, self-discharge), cell constant and instrument
  check.
- Reads its own files, Gamry .DTA files and CSV. *File ▸ Open* puts a run of its own back into its method as if just
  measured, and any other file into the method for its kind; a file of the wrong kind in an input says where it
  belongs. A CV run steps through several scan rates in one file; Gamry's one file per rate works too. An overloaded
  rate stops, is kept apart, and the faster rates are skipped.
- *Set up* has a ready sequence for every analysis (rest, conditioning, spectra, polarisation, sweeps, steps, cycling)
  and the single techniques (open circuit, impedance, constant potential, constant current, sweep); every one runs in
  the simulator (a dummy cell, a resistor, blocking and sodium cells, a redox couple, a capacitor) for practice.
- Uncertainties (k = 1) on every result, a comparison across samples, PDF and text reports with all plots, inputs,
  findings and the method's references.

![LibreEchem: cyclic voltammetry over five scan rates (simulated redox couple)](docs/libreechem.png)

Command line checker (`echemcheck`, every method): `--summary FILE…` (the checks, one line per file), `--impedance`,
`--conductivity`, `--macmullin`, `--bv`, `--window`, `--cv`, `--ca`, `--cp`, `--gcd`, `--cell-constant`, `--instrument`;
`echemcheck` alone lists the options.

## LibreCycler

Battery cycling tests: open a Neware file (.ndax, .nda: BTS 7, 8 and 9) or LibreCycler's own record and read the
verdict, the values and the findings.

- Capacity and coulombic and energy efficiency per cycle (cells that start with a charge or with a discharge),
  retention and fade per cycle with its uncertainty, cycles to 80 %, first-cycle loss, mean voltages and hysteresis.
- Rate tests found by themselves: the capacity at each current; retention and fade only at one current.
- Interruptions and pauses are listed; several files of one cell (a test restarted after a stop) join into one record.
- Voltage profiles of chosen cycles, dQ/dV, voltage and current over time, the table of cycles; export to Excel.
- **Listen** to a running Neware cycler: on the BTS PC, LibreCycler overhears the unit's network traffic to BTS
  (read-only packet capture through Npcap/libpcap; nothing is sent) and shows every channel live, with the selected
  test in the analysis views as it runs. Records from before listening come from the test's .ndax (matched by record
  number). Everything heard is kept as pcapng files; File ▸ Replay a capture plays them again. Message format:
  [protocols/neware-bts.md](protocols/neware-bts.md). Control of the cycler (Drive) comes later.
- A simulated cell (CCCV charge, CC discharge) and a simulated eight-channel cycler unit for practice.

![LibreCycler: voltage profiles of a simulated cell](docs/librecycler.png)

![LibreCycler listening: the channels of a simulated cycler unit, one test analysed as it runs](docs/librecycler-listen.png)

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

Tested with: the lab's Gamry Interface 1010E data files (345 files: impedance, CV, chronoamperometry,
chronopotentiometry, LSV, charge/discharge), public sample files and the simulator. The 1010E: LibreEchem connects
and identifies it (tested against the vendor software's messages, not yet on the instrument); measuring on it is
being added. Until then, measure with Gamry's software and analyse the files in LibreEchem.
LibreCycler: tested with public Neware sample files (BTS 7.6, 8.0, 9.0, 9.1), the lab's Neware files and its simulator.
Listen: decoder checked on captures of the lab's two Neware units (8 and 24 channels) and against the BTS screen; live
capture tested on Linux (loopback), not yet on the BTS PCs (Windows, Npcap).

C. André Ohlin, Umeå University. MIT licence.
