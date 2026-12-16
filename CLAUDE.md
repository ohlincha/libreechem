# LibreEchem

Open software for electrochemistry instruments: the lab's Gamry Interface 1010E potentiostat first (Neware BTS
battery cycler possibly later). Python 3.8+, standard library only (Tk window), like CrossTitrate; installers by
GitHub Actions (PyInstaller .exe/.dmg, .deb) on a `vX.Y.Z` tag.

- 0.1.0: converter. `libreechem/dta.py` (.DTA parser: settings, NOTES, TABLE blocks; CURVE1..n joined with a Cycle
  column by `table_groups`), `export.py` (xlsx written by hand: inline strings, frozen header; CSV UTF-8 BOM),
  `convert.py` (batch, never overwrites unless asked), `__main__.py` (CLI; no arguments or only paths → window),
  `gui/app.py` (Tk; settings in ~/.libreechem; screenshots `LIBREECHEM_SHOT=out.png,SECONDS` under xvfb-run).
- Tests: `python3 -m unittest discover -s tests`. Public samples in tests/data (MIT, see its README). The lab's files
  (beryllium `~/work/instruments/gamry/gamrydata`, 268 .DTA, one empty) are private: `LIBREECHEM_DTA_DIR=... ` runs
  them; never copy them into the repo.
- The Gamry software install on beryllium (`~/work/instruments/gamry/Gamry Instruments`, incl. the Electrochemistry
  Toolkit) is vendor software: never publish it or excerpts. Control of the potentiostat next: Gamry's own Python
  API (Echem ToolkitPy / GamryCOM, Windows), used at run time from the user's install.
- Follow `../knowledge/design/gui-guidelines.md`; About names C. André Ohlin, Umeå University.
