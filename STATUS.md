# STATUS (LibreEchem / LibreCycler / DTA Converter: three separate programs, one repo)
Done 12-18: 0.7.8. LibreCycler merges BTS's own files of long-running tests: test 255 got records 1-583257 from its file (the file counts cycles differently from the unit; that had blocked the merge). Live panel text fixed.
Done 12-18: LibreEchem 1010E measuring ON. On the Gamry PC, Connect found no instrument (Gamry driver 7.1.0.0, USB\VID_0BD8&PID_0030\IFC1010-30173): 0.7.7+ searches every interface the driver offers; untested there.
Ready for Andy: beryllium ~/work/instruments/for-stick-1218: LibreEchem + LibreCycler 0.7.8 (Windows, Win7, separate), LibreSorb 0.9.8. TICK stick has 0.7.5/0.7.6 + LibreSorb XP (smooth-font build: tested OK on the TriStar PC 12-18, now the XP build).
Next at Gamry PC: install 0.7.8, Connect; if still nothing, photo of the message (now names what Windows lists). Then the dummy-cell steps (calibrate 2 kOhm, OCP, CA, EIS) with LIBREECHEM_1010E_LOG.
Open question for Andy: own Windows driver (WinUSB via installer) instead of Gamry's: Framework on that PC would then need its driver put back. Waiting for Andy's yes/no.
Next: BTS Drive: decode schedule/start/stop from BTS 8.0.1 software (private), then one checklist for a few empty channels next week (old cells OK).
Next: replace bundled LibreEchem Windows installers on GitHub v0.4.0-v0.7.4; CV + constant current on the 1010E from the 12-18 recordings.
Blocked: nothing.
