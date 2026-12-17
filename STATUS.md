# STATUS (LibreEchem / LibreCycler / DTA Converter)
Done (12-18 night, main, not pushed): corrosion + extras branches merged; 22 methods in 5 groups; formulas checked against papers/ASTM (fixes: Nicholson Table I, G59 tangent Rp, Lin-KK μ loop, Bisquert ref), test_formulas; lab files: no crashes.
Done: 0.6.3 (12-17 night): LibreCycler fills history from BTS's own files, listen-only test; EIS fit run-off fix (Echem Analyst comparison: same model/χ²); 0.6.2 tiles + run tabs; 1010E encoder = vendor in 58 VM runs.
In progress: nothing running. 12-18: Andy records the Gamry dummy cell (RECORDING-2026-12-18.md) → check-1218.sh → measuring on → Bruce–Vincent; LibreCycler 0.6.2 on the BTS PCs (Listen).
Blocked (needs Andy 12-18): install 0.6.3 on both BTS PCs, LibreCycler Listen, leave running; Gamry dummy-cell Tick recording (RECORDING-2026-12-18.md) + .DTA + C:\ProgramData\Gamry Instruments\Echem Analyst\ to beryllium; Saleae udev sudo cp on beryllium.
Next: review + tag 0.7.0 (Andy: OK to release?); open: real Gamry TAGs for Mott–Schottky/RDE unknown; Drive mode later.
