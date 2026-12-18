# STATUS (LibreEchem / LibreCycler / DTA Converter: three separate programs, one repo)
Done 12-18: 0.7.9. LibreEchem runs CV and constant current on the 1010E: CA, OCP, CP-1/1B/2, CV-1/2 send exactly Framework's messages (private seqcheck IDENTICAL); CV points carry their cycle; 0x040d sent when the mode changes. LSV, pulses, repeated CP reversals still refused. Untested on the instrument.
Done 12-18: 0.7.8. LibreCycler merges BTS's own files of long-running tests (test 255: records 1-583257).
Done 12-18: LibreEchem 1010E measuring ON. 0.7.7+ searches every interface the Gamry driver offers; untested on the Gamry PC.
Ready for Andy: beryllium ~/work/instruments/for-stick-1218: LibreEchem + LibreCycler 0.7.9 (Windows, Win7, separate), LibreSorb 0.9.8.
Next at Gamry PC: install 0.7.9, Connect; if nothing, photo of the message. Then dummy cell (calibrate 2 kOhm, OCP, CA, CV, CP, EIS) with LIBREECHEM_1010E_LOG.
Open question for Andy: own Windows driver (WinUSB via installer) instead of Gamry's? Waiting for yes/no.
Next: BTS Drive: decode schedule/start/stop from BTS 8.0.1 software (private), then a checklist for empty channels next week.
Next: replace bundled LibreEchem Windows installers on GitHub v0.4.0-v0.7.4.
Blocked: nothing.
