# STATUS (LibreEchem / LibreCycler / DTA Converter)
Done: 0.7.1 (12-18 early): 102/109 review findings fixed (codex+agy reviews; codex's WIP checked by Claude); 0.7.0 all analyses + formula check; LibreCycler listen-only with BTS-file history.
Done 12-18: separate Windows installers LibreEchem / LibreCycler 0.7.1 (+Win7), branch win-split-installers, CI green; on raman:tmp/ for the TICK stick. Not on the release, not merged: needs Andy's OK.
In progress: 1010E driver vs the 12-18 recording (decoded; data layouts confirmed; our plans must copy Framework's sequences: OCP/EIS pre-measurements, monitor cell, mains-cycle duty). Measuring stays off; Bruce–Vincent next week.
Blocked: nothing for 12-18. Later: a short LibreEchem run on the dummy cell under USBPcap once the plans match. Andy: Framework on the Gamry PC is set to 60 Hz mains (Sweden 50 Hz).
Next: planStep = Framework's sequences (CA, OCP, EIS), whole-sequence check → LibreEchem dummy-cell run → measuring on; the new BTS captures in LibreCycler; CV/CA/CP vs Echem Analyst (its scripts from the Gamry PC); real Gamry TAGs for Mott–Schottky/RDE; LibreCycler on the BTS PCs.
