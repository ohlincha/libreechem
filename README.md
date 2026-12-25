# LibreEchem

Open software for electrochemistry instruments: **LibreEchem** (potentiostats, the Gamry Interface 1010E first),
**LibreCycler** (battery cyclers, Neware first) and **DTA Converter** (Gamry .DTA files to Excel and CSV). The
programs share one core and open each other's files.

**Driving LibreCycler from the command line.** `librecycler-cli COMMAND` (or `LibreCycler --remote COMMAND`) does in the open window what a user can do there, and answers in JSON, for scripts and AI assistants: `librecycler-cli channels`, `librecycler-cli open test.ndax`, `librecycler-cli export test.xlsx`. `librecycler-cli help` lists the commands. Nothing is sent to the cycler. More in [AGENTS.md](AGENTS.md).

**Latest release: [0.7.50](https://github.com/ohlincha/libreechem/releases/latest)** (25 December 2026): USB thermometer in LibreEchem and in LibreCycler; LibreEchem opens text exports of voltammograms and spectra; LibreCycler opens the Excel exports of the cycler's own software; shorter messages; every setting says what it is of, and durations are written and typed as "8 h 0 min". 0.7.48: LibreCycler: every page fits a 1536 × 864 screen; the fade check names only the cycles that are really off, not their neighbours; a channel whose schedule is not known says which file to open for the time left. 0.7.47: One instrument menu at the top left, the same in every program: No instrument, the instrument, or the Simulator; choosing never connects (press Connect), and the last choice is selected again next time. LibreCycler: cycles and time left on every channel, channels numbered as in BTS (1-6, cycle-step 216-2), optional cell names (right-click), and a warning when most of the charge passes at constant voltage. 0.7.46: the same look on Windows 11 as elsewhere (selected rows, tables, scroll bars); new LibreEchem icon. 0.7.45: Help ▸ References in LibreEchem and LibreCycler: every method with its source (DOI) and what the program takes from it; LibreCycler's C-rate fit cites Tian et al. 2019 in full. 0.7.44: LibreEchem: a 1010E switched off or unplugged is disconnected with a message; Instrument ▸ Check on a dummy cell opens the check, and a spectrum with an arc uses the AC dummy cell; the method list and the right panel can be widened; "→ result" marks the step the result comes from; no conditioning advice for the transference number. 0.7.43: LibreEchem: the instrument list (Gamry 1010E or Simulator) and Connect at the top left; the dot on Connect shows connected (green), instrument found (amber) or not found (grey); opens in Set up; Windows: connects when Gamry's driver gives no usable device path, and says when the 1010E is off. LibreCycler: BTS history is read also when some records arrive without their test time; File ▸ Open reads .ndc files. 0.7.42: LibreEchem: Instrument ▸ Connect to the Interface 1010E (USB), to the simulator, or Disconnect, from every page. LibreCycler: the reference box shows all of its text, e.g. "After formation (cycle 3)"; Fade draws only the best model and those that fit as well, each named. 0.7.41: Cyclic voltammetry: a click on a legend entry hides or shows a series; the live plot shows each scan rate in its own colour with its rate and cycle; settled or not from the measured peak currents. 0.7.40: The instrument traffic shows in a bar at the bottom of the window; Disconnect after a run frees the 1010E. 0.7.39: LibreCycler's
reference box shows the start of its text; rate fit "failed" when the low-rate capacity is only extrapolated. 0.7.38: LibreCycler
knows the BTS clock setting (every 6 h) and no longer lists it as unknown; reference box before the first cycle. 0.7.37: calibration
tables aligned; an uncalibrated current range is named by its full scale with what to do. 0.7.36: Instrument ▸
Check on a dummy cell: pick the 2 kΩ calibration cell or the AC dummy cell (R0 + R1‖C1) and get pass/fail. 0.7.35: LibreCycler's
reference box shows the cycle it picked ("After formation (cycle 15)"). 0.7.34: LibreCycler's
Reference cycle sits with Cycles and Active mass on every tab, and each number it changes names it. 0.7.33: LibreCycler
finds an activation phase (capacity rising first) and measures retention and fade from its top. 0.7.32:
finds long cycling after a rate test and gives it its own retention, fade and pauses; the rate fit uses the rate steps
only and says "fit failed" at a bound or a poor match; the retention reference can be chosen or typed. 0.7.31: LibreEchem tries
every Windows path of the 1010E and shows Windows' own error when none opens. LibreCycler: each cycle's current is
its main step's; the first cycle at a new current is shown apart and left out of means and fade; poor coulombic
efficiency at one current is a warning;
capacity change per cycle is the average since the reference (named cycles, negative = loss), fade models never span a
rate step, outliers judged against the local trend, too-uncertain crossings not shown, rate legend shows its colour
scale. 0.7.30: LibreEchem's
Source choice under Start, one run block (Start, Finish step now, Stop) in Set up and Measure, clearer calibration
dialog; LibreCycler's empty window tidied. 0.7.29: LibreEchem's
Start, Finish step now and Stop at the top right, under the cell name. 0.7.28: whole cycles on
LibreCycler's cycle axes, shorter verdict lines. 0.7.27: shorter status
and dialog text in both programs. 0.7.26: LibreCycler's
number fields read what you type ("2,5", "0.0125 g", "4200 mV") and show values without trailing zeros. 0.7.25: LibreCycler's
Active mass field lets go on Enter, Escape or a click elsewhere. 0.7.24: LibreCycler's
cycle row no longer shifts between tabs. 0.7.23: LibreCycler
colours cycles by order (yellow first, purple last) in the rate plot and in voltage profiles, which now show all cycles by
default. 0.7.22: LibreCycler
shows each tab's findings only, and a Summary of the whole measurement at the right. 0.7.21: LibreCycler
saves its own record of any tab (Save / export ▸ Save as) and exports a Markdown summary for an AI assistant; number
fields in LibreEchem show what was typed (= 1 mHz), say when an entry is refused, and suggest m↔M slips. 0.7.20: LibreCycler's
findings follow the tab (the plot's own first, then the whole test); rate means as points (only the fit is a line);
the repeated slow rate is named and its recovery reported. 0.7.19: LibreCycler fits
the rate capability (Tian et al., Nat. Commun. 10 (2019) 1933): low-rate capacity, characteristic time τ and exponent
n with uncertainties, the curve drawn through the rates, and advice when the rates miss the knee. 0.7.18: impedance fits
from the 1010E's dummy cells: the simplest adequate circuit (a resistor is R, not two arcs at their limits), end points
the circuit cannot follow (cables at high frequency) left out automatically, a steadier Kramers–Kronig check, values in
SI units (2.51 ± 0.19 pF), |Z| shown first for a resistor; EIS files carry Idc, Vdc and time. 0.7.17: number fields in
SI units ("100 kHz", type 100k, 1e5 or 500m); zoom in every plot (wheel, Ctrl/Shift per axis, right-drag box, Auto
scale); live Nyquist/Bode; a green stable range on the rest plot; spectra start at 100 kHz, checked before Start; a
stopped step is marked with its reason. 0.7.16: LibreEchem from
the first runs on the 1010E: a rest until stable shows its drift against the limit, the spread and the time; live plots
mark the latest point with a red circle and say FINISHED; Settings ▸ Show measured points (all plots, both programs); a
straight-line CV reports its resistance; method search and clearer headings; numbered Set up / Measure / Results; cell
details belong to the cell's name. 0.7.15: LibreCycler's Rate tab
(capacity against current: each cycle, the mean ± SD per current, returns to a slower current apart); legends wrap
instead of being cut. LibreEchem: remote control (`--remote`; the header shows CLAUDE IS DRIVING) and `--help`.
0.7.14: LibreCycler fills in a
listened test's earlier records from BTS's file as soon as it is found (named after the test), not only once the file
holds records also heard. 0.7.13: LibreCycler fits small
screens: the cycle table's columns share the pane's width (mAh/g only with an active mass) and the live-session
values stay on one line (whole text as tooltip). 0.7.12: Settings ▸
Appearance (light, dark or the desktop's) in LibreEchem and LibreCycler. 0.7.11: on Windows LibreEchem also reaches the 1010E through WinUSB (set up with Zadig). 0.7.10: `g1010run`
runs one Interface 1010E measurement from the command line with LibreEchem's own code (Linux package); a CV without a
stated current uses a fixed 3 mA range. 0.7.9: cyclic voltammetry and constant current on the 1010E (not yet run on
the instrument).

![DTA Converter](docs/screenshot.png)

## LibreEchem

Analysis and measurement in one window: **Set up** a method, **Measure** (the Gamry Interface 1010E, or the built-in
simulator for practice), **Results** with numbered steps, plots and findings. Every result passes its checks before
it can be copied or reported, and the findings say what to do when it doesn't. The menu at the top left chooses
**No instrument**, the instrument (selected when it is found on USB; Connect connects) or the **Simulator**.

- Impedance fit (equivalent circuits with R, C, L, CPE, Warburg (semi-infinite, short, open), Gerischer, transmission
  line of porous electrodes (with and without reaction), Havriliak–Negami; presets for common cells; Kramers–Kronig check), conductivity, MacMullin number (stacks of 1, 2, 3
  layers), transference number (Bruce–Vincent, with conditioning and spectra during the polarisation), stability
  window (threshold and tangent onset), cyclic voltammetry (peaks, b-value, capacitive share, Randles–Ševčík D),
  chronoamperometry (charge, steady state, decay time, Cottrell D), galvanostatic cycling of symmetric Na/Li cells
  (overpotential per cycle, short circuits, Sand's transition time; V/I of a resistor), charge–discharge of
  capacitors and batteries (capacitance, ESR, efficiencies, retention, self-discharge), corrosion (Tafel slopes and
  icorr with a Butler–Volmer fit and Tafel lines, polarisation resistance, corrosion rate by ASTM G102, cyclic
  polarisation: breakdown and repassivation potentials, corrosion potential and its drift), rotating disc (Levich D or
  n, Koutecký–Levich kinetic current), Mott–Schottky (flat-band potential, carrier density, frequency dispersion),
  exchange current from the charge-transfer resistance, distribution of relaxation times (DRT, regularisation by
  L-curve or GCV), conductivity against temperature (Arrhenius and VTF), double-layer capacitance and active area,
  electron transfer rate (Nicholson for dissolved couples, Laviron for adsorbed ones), pulse voltammetry (DPV/SWV
  calibration, detection and quantification limits), chronocoulometry (Anson: D and adsorbed amount), GITT/PITT
  (diffusion coefficient per pulse), cell constant and instrument check. The methods are listed in groups
  (impedance and transport, voltammetry and steps, batteries, corrosion and kinetics, calibration); each formula is
  checked against its paper or standard by a test.
- Reads its own files, Gamry .DTA files, the text export of Gamry's analysis program (it asks for what the export
  leaves out, such as the scan rate) and CSV. *File ▸ Open* puts a run of its own back into its method as if just
  measured, and any other file into the method for its kind; a file of the wrong kind in an input says where it
  belongs. A CV run steps through several scan rates in one file; Gamry's one file per rate works too. An overloaded
  rate stops, is kept apart, and the faster rates are skipped.
- *Set up* has a ready sequence for every analysis (rest, conditioning, spectra, polarisation, sweeps, steps, cycling)
  and the single techniques (open circuit, impedance, constant potential, constant current, sweep); every one runs in
  the simulator (a dummy cell, a resistor, blocking and sodium cells, a redox couple, a capacitor, corroding steel, a
  stainless steel that pits, a rotating disc, a semiconductor, an intercalation electrode) for practice.
- Uncertainties (k = 1) on every result, a comparison across samples, PDF and text reports with all plots, inputs,
  findings and the method's references.

![LibreEchem: cyclic voltammetry over five scan rates (simulated redox couple)](docs/libreechem.png)

Remote control (`LibreEchem --remote`, or Settings ▸ Remote control): another program on the same computer, such as
a Claude session, operates the window while you watch: it sets fields, presses buttons, uses the menus and opens files
through the window's own controls, so every check and question still applies. The header shows **CLAUDE IS DRIVING**
while it does; **Take over** ends it. One JSON object per line on the local socket `libreechem-<user>` (this user
only); `tools/libreremote.py` is a client (`libreremote.py list`, `click Connect`, `set Duration 10`, `shot out.png`).
`LibreEchem --help` lists the options.

Command line checker (`echemcheck`, every method): `--summary FILE…` (the checks, one line per file), `--impedance`,
`--conductivity`, `--macmullin`, `--bv`, `--window`, `--cv`, `--ca`, `--cp`, `--gcd`, `--cell-constant`, `--instrument`,
`--corrosion`, `--rde`, `--mott-schottky`, `--kinetics`, `--drt`, `--arrhenius`, `--cdl`, `--electron-transfer`,
`--pulse`, `--anson`, `--gitt`; `--simulate KEY DIR` writes the files of any Set up sequence run in the simulator;
`--thermometers` lists the USB thermometers with three readings of each. `echemcheck` alone lists the options.

## LibreCycler

Battery cycling tests: open a Neware file (.ndax, .nda: BTS 7, 8 and 9, or the client's Excel export with its
record sheet) or LibreCycler's own record and read the verdict, the values and the findings.

- Capacity and coulombic and energy efficiency per cycle (cells that start with a charge or with a discharge),
  retention and fade per cycle with its uncertainty, cycles to 80 %, first-cycle loss, mean voltages and hysteresis.
- Rate tests found by themselves: the capacity at each current; retention and fade only at one current.
- Interruptions and pauses are listed. File ▸ Open and join combines files from a restarted test.
- Each file or live test has its own run tab with a cycle range, voltage profiles, capacity and fade, current and
  voltage over time, dQ/dV, an expandable cycle and step table, and Excel export. The open cycle is excluded from
  efficiency.
- **Listen** passively captures the Neware cycler's traffic through Npcap/libpcap. Nothing is sent. The Overview
  groups channels by unit and sub-unit. Blue marks charge, lighter blue marks CV charge, red marks discharge, and
  grey marks rest. Fill height shows voltage within the step limits or the observed range. Protection has an amber
  border, and stale tiles show the time since data last arrived. Double-click a tile to open its live run.
  On the BTS PC, BTS's own files fill in each test's history from before listening began, automatically and
  read-only; elsewhere, a matching .ndax adds step limits and fills missing records by record number. File ▸ Replay a capture
  plays recorded pcapng files. [Neware BTS message format](protocols/neware-bts.md)
- Channels are named as in BTS (1-6). Right-click a tile or tab ▸ Name cell… gives the cell of that test
  a name, used in every export. Time remaining of the running step is
  estimated from the test's last cycles; type the cycles in total once (right-click the tile, or on the run's page) for
  the time remaining of the whole test. A test started while listening needs neither: its schedule is heard.
- A warning when most of the charge goes in at constant voltage: retention may then be resistance, not lost material.
- The menu at the top left chooses No instrument, the cycler or the Simulator (one cell, or an eight- or 24-channel cycler).

![LibreCycler overview of an eight-channel simulated unit](docs/librecycler-listen.png)

![LibreCycler overview of a simulated unit with three eight-channel sub-units](docs/librecycler-listen-24.png)

![LibreCycler live run with voltage profiles and cycle and step data from the simulator](docs/librecycler-run.png)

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

## USB thermometer

Read with a real sensor on Linux; on Windows and macOS not tried yet.

LibreEchem and LibreCycler each: A USB thermometer (USB 0c45:7401, 7402 or 7403) is found by itself, its reading shown in the bar at the bottom and logged with the measurement. It measures the air beside the cell, not the cell. A sensor inside the stick warms itself by a few degrees: use a short USB extension cable; the offset corrects the rest. A thermocouple reader's probe (7403) is a sensor of its own, at the cell unless set otherwise. It reads above 0 °C only and is not yet checked against known temperatures: compare it with a thermometer, set the offset. The reader's own temperature never counts as the cell's. Name, place (in the room, or at the cell in its chamber) and offset: Instrument (LibreEchem) or File (LibreCycler) ▸ USB thermometer. Not yet tested with a sensor.

- LibreEchem: the readings of the step beside the live plot, against time in Results (also from the vendor's files with a sensor), and the reading now under a spectrum's Temperature in Set up. Conductivity against temperature uses the mean measured at the cell instead of the value set, and says so.
- LibreCycler: temperature against time, or per cycle (mean, lowest and highest), also from the cycler's own file with a sensor.

## Install

From the [releases](https://github.com/ohlincha/libreechem/releases): Windows (`LibreEchem-…-Windows-x64-Setup.exe`,
`LibreEchem-…-Windows7-x64-Setup.exe` for Windows 7 SP1, `LibreCycler-…-Windows-x64-Setup.exe` and
`LibreCycler-…-Windows7-x64-Setup.exe`, `DTA-Converter-…-Windows-x64-Setup.exe`; each program has its own installer; no
administrator rights needed), macOS 12+ (`LibreEchem-…`, `LibreCycler-…`, `DTA-Converter-…-macOS-universal.dmg`, Apple Silicon and
Intel; not notarized: the first time, open it once, then *System Settings ▸ Privacy & Security ▸ Open Anyway*), Debian
13 / Ubuntu 24.04 (`libreechem_…deb`, `librecycler_…deb`, `dta-converter_…deb`, or `sudo apt install libreechem librecycler dta-converter` from the
[APT repository](https://ohlincha.github.io/apt)). On Linux the libreechem package gives the logged-in user access to
the 1010E (udev rule). On Windows LibreEchem uses the instrument's installed Gamry USB driver, or Windows' own WinUSB
driver if the 1010E has been switched to it (with [Zadig](https://zadig.akeo.ie): *Options ▸ List All Devices*, pick
the Interface 1010E, USB ID 0BD8 0030, driver WinUSB, *Replace Driver*). The vendor software needs its own driver back
(Device Manager ▸ the instrument ▸ *Update driver* ▸ pick Gamry's), so keep Gamry's driver on PCs that still run it.

Build from source: Qt 6.2+ and CMake 3.21+.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build
```

## Status

Tested with: Gamry Interface 1010E data files (impedance, CV, chronoamperometry,
chronopotentiometry, LSV, charge/discharge), public sample files and the simulator. The 1010E: LibreEchem connects
and identifies it; open circuit, constant potential, impedance, cyclic voltammetry and constant current send the
same messages as the vendor software did on the instrument (checked against a recording; our own runs on the
instrument are still to come). Linear sweeps and pulse methods are not available on it yet.
LibreCycler: tested with public Neware sample files (BTS 7.6, 8.0, 9.0, 9.1) and its simulator.
Listen: decoder checked on captures of Neware units with 8 and 24 channels and against the BTS screen; live
capture tested on Linux (loopback), not yet on the BTS PCs (Windows, Npcap).

C. André Ohlin, Umeå University. MIT licence.
