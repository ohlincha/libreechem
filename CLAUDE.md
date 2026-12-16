# LibreEchem

Open software for electrochemistry instruments: the lab's Gamry Interface 1010E potentiostat first (Neware BTS
battery cycler possibly later). C++17/Qt6 (like LibreDrop); installers by GitHub Actions on a `vX.Y.Z` tag
(Inno Setup .exe, universal .dmg, .deb for Debian 13 / Ubuntu 24.04). Version in CMakeLists.txt `project()`.

- The repo holds two programs: **DTA Converter** (released; 0.1.0 was the same converter in Python/Tk under the name
  LibreEchem) and, later, **LibreEchem** itself (control of the potentiostat, bigger). Don't call the converter
  LibreEchem.
- `src/core`: `dta.*` (.DTA parser: settings, NOTES, TABLE blocks; CURVE1..n joined with a Cycle column by
  `tableGroups`; numbers print as Python's repr did), `export.*` (xlsx written by hand: inline strings, frozen header;
  CSV UTF-8 BOM, comma/decimal point by default), `zipwriter.*` (deflate via qCompress, no Zip64), `convert.*`
  (batch, never overwrites unless asked). `src/cli` = `dtaconvert`, `src/gui` = `DTAConverter` (screenshots:
  `DTACONVERTER_SHOT=out.png,SECONDS`, offscreen works).
- Tests: `ctest --test-dir build`. Public samples in tests/data (MIT, see its README). The lab's files (beryllium
  `~/work/instruments/gamry/gamrydata`, 268 .DTA, one empty) are private: `LIBREECHEM_DTA_DIR=... test_dta labFiles`
  runs them; never copy them into the repo. 0.2.0's output was byte-identical to 0.1.0 (Python) on all of them.
- The Gamry software install on beryllium (`~/work/instruments/gamry/Gamry Instruments`, incl. the Electrochemistry
  Toolkit) is vendor software: never publish it or excerpts. Control of the potentiostat next: Gamry's own Python
  API (Echem ToolkitPy / GamryCOM, Windows), used at run time from the user's install.
- Follow `../knowledge/design/gui-guidelines.md`; About names C. André Ohlin, Umeå University.
