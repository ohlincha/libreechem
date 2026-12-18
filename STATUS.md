# STATUS (LibreEchem / LibreCycler / DTA Converter)
Done: 0.7.1 (12-18 early): 102/109 review findings fixed (codex+agy reviews; codex's WIP checked by Claude); 0.7.0 all analyses + formula check; LibreCycler listen-only with BTS-file history.
Done 12-18: separate Windows installers LibreEchem / LibreCycler 0.7.1 (+Win7), branch win-split-installers, CI green; on raman:tmp/ for the TICK stick. Not on the release, not merged: needs Andy's OK.
In progress: nothing running. 12-18: Andy records the Gamry dummy cell (RECORDING-2026-12-18.md) → check-1218.sh → measuring on → Bruce–Vincent.
Blocked (needs Andy 12-18): install the separate LibreCycler-0.7.1 installer + Npcap on both BTS PCs, Listen, leave running; Gamry dummy-cell Tick recording (RECORDING-2026-12-18.md, incl. CP-1/CP-2 for constant current) + .DTA + C:\ProgramData\Gamry Instruments\Echem Analyst\ to beryllium; Saleae udev sudo cp on beryllium.
Next: 1010E data layouts from the 12-18 recording → measuring on; CV/CA/CP vs Echem Analyst (its scripts from the Gamry PC); real Gamry TAGs for Mott–Schottky/RDE; LibreCycler on the BTS PCs.
