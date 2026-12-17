# LibreEchem

Open software for electrochemistry instruments: the lab's Gamry Interface 1010E potentiostat first (Neware BTS
battery cycler possibly later). C++17/Qt6 (like LibreDrop); installers by GitHub Actions on a `vX.Y.Z` tag
(Inno Setup .exe, universal .dmg, .deb for Debian 13 / Ubuntu 24.04). Version in CMakeLists.txt `project()`.

- **LibreCycler** (`src/cycler`, battery cyclers: Neware first; separate program, same core): `core/cycler.h` (data
  model, SI units), `neware.*` (.nda v29/v130, .ndax ndc 2/5/11/14/16/17; own inflate+zip in `inflate.*`; checked
  against NewareNDA's reference outputs: `NEWARE_SAMPLES=... NEWARE_REFS=... build/test_neware`), `cycling.*`
  (analysis + findings), `cyclesim.*` (simulated cell), `cycfile.*` (our CSV record, xlsx export). Screenshots:
  `LIBRECYCLER_SHOT=out.png,SECONDS[,VIEW]`, `LIBRECYCLER_RUN=1`, `LIBRECYCLER_SIM_SPEED`. Packaged as its own .deb and
  .dmg; on Windows inside the LibreEchem installer. Cycler control (Neware BTSPLUS) later; must resume interrupted runs.
- The repo also holds two programs: **DTA Converter** (released; 0.1.0 was the same converter in Python/Tk under the name
  LibreEchem) and **LibreEchem** (`src/app`; analysis first: impedance fit, conductivity/cell constant, MacMullin,
  Bruce–Vincent, stability window, CV, chronoamperometry, galvanostatic cycling, charge–discharge, instrument check;
  control of the potentiostat later).
- LibreEchem analysis: `src/core/eis.*`, `measure.*`, `checks.*` (Findings: Note/Warning/Stop; a Stop blocks the
  result), `methods.*`, `transients.*` (CA, CP, charge–discharge; pages in `app/transientpages.*`); CLI `echemcheck`; tests
  `test_eis`, `test_transients`. Corrosion and kinetics (Tafel, LPR, cyclic polarisation, OCP, RDE, Mott–Schottky,
  charge transfer): `core/corrosion.*`, pages `app/corrosionpages.*`, Set up sequences + checks `core/corrosionseq.cpp`
  (land on their page by help topic, `Sequence::topic`), simulator cells in `simcell.cpp` (`runKinetics`), `test_corrosion`. Screenshots: `LIBREECHEM_SHOT=out.png,SECONDS`,
  `--method N FILE...`. Users include weak students: every result must pass its checks before it can be copied.
- Don't call the converter LibreEchem.
- `src/core`: `dta.*` (.DTA parser: settings, NOTES, TABLE blocks; CURVE1..n joined with a Cycle column by
  `tableGroups`; numbers print as Python's repr did), `export.*` (xlsx written by hand: inline strings, frozen header;
  CSV UTF-8 BOM, comma/decimal point by default), `zipwriter.*` (deflate via qCompress, no Zip64), `convert.*`
  (batch, never overwrites unless asked). `src/cli` = `dtaconvert`, `src/gui` = `DTAConverter` (screenshots:
  `DTACONVERTER_SHOT=out.png,SECONDS`, offscreen works).
- Tests: `ctest --test-dir build`. Public samples in tests/data (MIT, see its README). The lab's files (beryllium
  `~/work/instruments/gamry/gamrydata`, 268 .DTA, one empty) are private: `LIBREECHEM_DTA_DIR=... test_dta labFiles`
  runs them; never copy them into the repo. 0.2.0's output was byte-identical to 0.1.0 (Python) on all of them.
- The Gamry software install on beryllium (`~/work/instruments/gamry/Gamry Instruments`, incl. the Electrochemistry
  Toolkit) is vendor software: never publish it or excerpts. Control of the potentiostat: our own driver
  for the 1010E (USB 0BD8:0030), no Gamry software at run time; worked out privately on beryllium
  (`~/work/instruments/gamry/re`: Ghidra output, VM with a stand-in USB DLL, Tick recordings). LibreEchem never
  sends a command TYPE the vendor software wasn't seen to send, and never uploads vendor firmware. Values: our
  encoder must match the vendor software byte for byte over many settings (scripted in the VM with the stand-in
  instrument), only within the ranges the vendor software accepts; a short sniff on the real 1010E confirms the VM
  matches the instrument before the driver is unlocked (our own caution, not Andy's rule; Andy 2026-12-16: we can't record every
  permutation, a short sniff confirms).
- Follow `../knowledge/design/gui-guidelines.md`; About names C. André Ohlin, Umeå University.
