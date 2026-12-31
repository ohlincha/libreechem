# LibreEchem

Open software for electrochemistry: measure with a potentiostat, analyse, and get told whether the result can be used.

![LibreEchem: cyclic voltammetry at five scan rates (simulated)](docs/libreechem.png)

| Program | For |
|---|---|
| **LibreEchem** | Potentiostats: measurement (Gamry Interface 1010E) and analysis |
| **DTA Converter** | Gamry .DTA files to Excel and CSV |

## Install

**[Download the latest release](https://github.com/ohlincha/libreechem/releases/latest)**. Each program has its own installer.

| System | File |
|---|---|
| Windows 10, 11 | `…-Windows-x64-Setup.exe` (no administrator rights needed) |
| Windows 7 | `…-Windows7-x64-Setup.exe` (LibreEchem) |
| macOS 12 or later | `…-macOS-universal.dmg`. First start: open it once, then *System Settings ▸ Privacy & Security ▸ Open Anyway* |
| Debian 13, Ubuntu 24.04 | `.deb`, or `sudo apt install libreechem` from the [APT repository](https://ohlincha.github.io/apt) |

## LibreEchem

1. **Set up**: choose a method. A ready sequence of steps is filled in; change what you like.
2. **Measure**: with the instrument, or with a simulated instrument (**Simulator** in the instrument menu).
3. **Results**: values with their uncertainty, plots, and a verdict. Each finding says what is wrong and what to do.

No instrument? Open existing files: LibreEchem's own, Gamry .DTA, text exports of Gamry's analysis program, CSV.

### Methods

| Group | Methods |
|---|---|
| Impedance and transport | Impedance fit with equivalent circuits, distribution of relaxation times, conductivity (also against temperature), MacMullin number, transference number, stability window |
| Voltammetry and steps | Cyclic voltammetry, double-layer capacitance, electron transfer rate, pulse voltammetry, chronoamperometry, chronocoulometry |
| Batteries | Galvanostatic cycling, charge–discharge, GITT and PITT |
| Corrosion and kinetics | Tafel, polarisation resistance, cyclic polarisation, corrosion potential, rotating disc, Mott–Schottky, charge transfer |
| Calibration | Cell constant, instrument check with a dummy cell |

The source of every formula is in *Help ▸ References*, and each formula has a test against its paper or standard.

### Connecting the Interface 1010E

- **Linux**: plug it in. The package sets the access rights.
- **Windows**: works with the installed Gamry driver. Without Gamry's software: give the instrument the WinUSB driver with
  [Zadig](https://zadig.akeo.ie) (*Options ▸ List All Devices*, USB ID 0BD8 0030). Gamry's own software then needs its driver back.

Before you rely on a measurement: *Instrument ▸ Check on a dummy cell*.

### Temperature

A USB thermometer (TEMPer and compatible, USB 0c45:7401, 7402, 7403) is found by itself. Temperature, and humidity if the sensor has it,
stand at the bottom right and are saved with the measurement. Say for each sensor whether it is **at the cell** or **in the room**:
only the first counts for conductivity and activation energy. Details: [docs/temperature.md](docs/temperature.md).

### From the command line

- `echemcheck` analyses files without a window; alone, it lists its options.
- A script or an AI assistant can operate the open window while you watch: `LibreEchem --remote COMMAND` (on Windows
  `libreechem-cli --remote COMMAND`). The window listens from the start; **Take over** ends the session. Also: `tools/libreremote.py` (`list`, `click Connect`, `set Duration 10`, `shot out.png`).

## DTA Converter

![DTA Converter](docs/screenshot.png)

Add files or folders, choose Excel or CSV, *Convert*. Each .DTA file becomes one workbook: a sheet with all settings in words, and one
sheet per table with units. Every digit is kept. Existing files are replaced only if you say so.

```
dtaconvert convert [--xlsx] [--csv | --csv-semicolon] [--out FOLDER] [--overwrite] FILE|FOLDER ...
dtaconvert info FILE
libreechem-cli --remote COMMAND      # drives the open LibreEchem window; --help lists the commands
```

## What has been tried

| | Tried | Not yet |
|---|---|---|
| Interface 1010E | First runs on the instrument | Linear sweep and pulse methods are not available on it |
| Analysis | Gamry files, public sample files, the simulator | |
| USB thermometer | A real sensor on Linux | Windows, macOS |
| Thermocouple reader (7403) | | Against known temperatures: compare it first |

## Build

Qt 6.2 or later and CMake 3.21 or later:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build
```

[What is new](CHANGELOG.md)

LibreCycler (battery cyclers) has its own repository: https://github.com/ohlincha/librecycler

C. André Ohlin, Umeå University. MIT licence.
