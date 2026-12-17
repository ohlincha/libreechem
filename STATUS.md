# STATUS (LibreEchem / LibreCycler / DTA Converter)
Done: 0.6.2 (12-17 night): LibreCycler tiles (blue charge/red discharge levels) + run tabs (codex, reviewed by agy, 23 fixes); 1010E encoder = vendor in 58 VM runs; 0.6.1 Listen; 0.6.0 analyses.
In progress: nothing running. 12-18: Andy records the Gamry dummy cell (RECORDING-2026-12-18.md) → check-1218.sh → measuring on → Bruce–Vincent; LibreCycler 0.6.2 on the BTS PCs (Listen).
Blocked: start/stop/continue messages not yet seen. Andy can't touch BTS: LibreCycler Listen (recording ring, replaces Wireshark) on the BTS PCs catches users' starts/stops; BTS MiddleLog gives their times; then copy captures + logs to beryllium bts/. Bruce–Vincent default sequence has a constant-current conditioning step: not available on the 1010E (remove it in Set up).
Next (one agent at a time): merge corrosion branch, finish extras+circuits branch (memory: status-2026-12-17-agents-stopped) → 0.7.0; Drive mode later.
