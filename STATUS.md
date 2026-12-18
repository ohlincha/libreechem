# STATUS (LibreEchem / LibreCycler / DTA Converter: three separate programs, one repo)
Done 12-18 eve: 0.7.11. Windows reaches the 1010E through Gamry's driver or WinUSB (Zadig; README). 0.7.10: `g1010run` (one 1010E run from the command line, same code; in the .deb); CV without a stated current = fixed 3 mA as recorded.
Done 12-18: 0.7.9 CV + constant current (Framework's messages exactly; untested on the instrument). 0.7.8 LibreCycler merges BTS files.
Ready for Sat 12-19: RUN-1219.md (laptop: install .deb, calibrate 2 kOhm, CA/EIS/CV/CP on the red cell with expected values; then Windows on the Gamry PC). Windows installers 0.7.11 -> beryllium ~/work/instruments/for-stick-1218 once CI is done.
Untested on hardware: everything 1010E-measuring; WinUSB path; Windows connect with Gamry's driver (0.7.7+).
Not done: WinUSB as an installer option (needs a signed driver package; Zadig for now).
Done 12-18: old releases v0.4.0-v0.7.4 rebuilt with separate LibreEchem and LibreCycler Windows installers; release notes fixed.
Next: BTS Drive: decode schedule/start/stop from BTS 8.0.1 (private), then a checklist for empty channels next week.
Blocked: nothing.
