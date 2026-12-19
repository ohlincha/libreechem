# LibreEchem

Open software for electrochemistry instruments: the lab's Gamry Interface 1010E potentiostat first (Neware BTS
battery cycler possibly later). C++17/Qt6 (like LibreDrop); installers by GitHub Actions on a `vX.Y.Z` tag
(Inno Setup .exe, universal .dmg, .deb for Debian 13 / Ubuntu 24.04). Version in CMakeLists.txt `project()`.

- **LibreCycler** (`src/cycler`, battery cyclers: Neware first; separate program, same core): `core/cycler.h` (data
  model, SI units), `neware.*` (.nda v29/v130, .ndax ndc 2/5/11/14/16/17; own inflate+zip in `inflate.*`; checked
  against NewareNDA's reference outputs: `NEWARE_SAMPLES=... NEWARE_REFS=... build/test_neware`), `cycling.*`
  (analysis + findings), `cyclesim.*` (simulated cell), `cycfile.*` (our CSV record, xlsx export). Screenshots:
  `LIBRECYCLER_SHOT=out.png,SECONDS[,VIEW]`, `LIBRECYCLER_RUN=1`, `LIBRECYCLER_SIM_SPEED`. Packaged as its own .deb,
  .dmg and Windows installer (`packaging/windows/librecycler.iss`; until 0.7.1 it was inside LibreEchem's). Live: "Listen" (passive capture, sends nothing; default) and "Drive" (control, later); every live session asks first which mode, so running jobs are never disturbed. Drive must resume interrupted runs.
  Listen: `core/btslive.*` (TCP reassembly, frames, records/status layouts A and B, per-test CyclerData, gaps, .ndax
  merge by record number; simulated unit), `core/pcapfile.*` (pcap/pcapng read+write by hand, recording ring),
  `core/pcaplive.*` (libpcap/Npcap dlopen'd at run time, receive only, no promiscuous mode), `cycler/livesession.*`,
  `cycler/livedialog.*`; format in `protocols/neware-bts.md`. Hooks: `LIBRECYCLER_REPLAY=path|sim|sim24[,speed]`,
  `LIBRECYCLER_CHANNEL=37-1-8` opens that live run tab. Overview groups tiles by unit and sub-unit and colours the
  voltage fill by state, using the step limits from a matching .ndax or the observed voltage span. Each tab
  holds a file or live test, and the cycle range drives the plots. Other hooks: `LIBRECYCLER_LISTEN=iface`, `LIBRECYCLER_SHOT_DIALOG`, `LIBRECYCLER_EXPORT_AI=file.md`, `LIBRECYCLER_SIM_RATES=0.2,0.5,1,2`. Tests: `test_btslive` (synthetic);
  `BTS_CAPTURE=a.pcapng,b.pcapng` (private captures, beryllium `~/work/instruments/bts/`); live path:
  `BTS_LIVE_LO=1 unshare -rn sh -c 'ip link set lo up; ./test_btslive liveLoopback'`. Captures are private: never commit.
  BTS's own files (`core/btsfiles.*`, on the BTS PC): BTS folder from registry/service/default paths (or the dialog's
  setting), polled every 30 s; local paths only (no UNC/network/removable drives, no links), only files untouched for
  60 s, read whole (≤ 256 MiB) with full sharing into memory and closed at once (`readFileShared`, never QFile, never
  written or locked; File ▸ Open of a .nda/.ndax uses the same reader), .ndc/.ndax/.raw matched to tests heard by
  identity or by informative records that agree (offsets consistent, no duplicate record numbers), merged by record
  number (a changed file's rows are replaced); capture only on real local adapters, Npcap only from System32 paths;
  per-test window of 1M records; `test_btsfiles`
  (`BTS_NDAX=a.ndax,... ` runs real files laid out as BTSServer keeps them); hooks `LIBRECYCLER_BTSDIR=folder`
  (also for replays), `LIBRECYCLER_BTSPOLL=seconds`.
  LibreCycler is listen-only: no sending code exists; a test enforces it (`test_btslive listenOnly`).
- The repo also holds two programs: **DTA Converter** (released; 0.1.0 was the same converter in Python/Tk under the name
  LibreEchem) and **LibreEchem** (`src/app`; analysis first: impedance fit, conductivity/cell constant, MacMullin,
  Bruce–Vincent, stability window, CV, chronoamperometry, galvanostatic cycling, charge–discharge, instrument check;
  control of the potentiostat later).
- Circuit elements (`eis.*` Node, parser, presets; `app/circuitview.*` kKinds + drawSymbol): R C L Q W Ws Wo G T Tb H;
  parameter names are saved in settings and reports: never rename them; test_circuits checks limits and fit recovery.
- LibreEchem analysis: `src/core/eis.*`, `measure.*`, `checks.*` (Findings: Note/Warning/Stop; a Stop blocks the
  result), `methods.*`, `transients.*` (CA, CP, charge–discharge; pages in `app/transientpages.*`); CLI `echemcheck`; tests
  `test_eis`, `test_transients`. Corrosion and kinetics (Tafel, LPR, cyclic polarisation, OCP, RDE, Mott–Schottky,
  charge transfer): `core/corrosion.*`, pages `app/corrosionpages.*`, Set up sequences + checks `core/corrosionseq.cpp`
  (land on their page by help topic, `Sequence::topic`), simulator cells in `simcell.cpp` (`runKinetics`), `test_corrosion`.
  Extras (DRT, Arrhenius/VTF, Cdl, electron transfer, pulse voltammetry, Anson, GITT/PITT): `core/drt.*`,
  `voltammetry.*` (Cdl, electron transfer, pulse), `arrhenius.*`, `coulometry.*`, `gitt.*`, pages `app/extrapages.*`, CLI `cli/checkextra.cpp`, `test_extra`. Pages are grouped
  (`PageId` in `sequence.h`, `pageGroup`); pages are placed by help topic (`pageTopic`/`pageOfTopic`), cell.json
  stores the topic. `test_formulas` pins each formula to its paper's or standard's own values (Evans, Nicholson
  Table I, Laviron, G59, G102, Boukamp, Bisquert, Schönleber): change a formula only with its test. Screenshots: `LIBREECHEM_SHOT=out.png,SECONDS`,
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
  Status 2026-12-17: `g1010enc` (signals Const/Dstep/Ramp/Updn, acquisitions, EIS per frequency, start/stop/close)
  equals the vendor software's messages in every VM run (private harness beryllium `re/vmcheck.py`); plans: CA/hold =
  Dstep, OCP = Const + Ocv (cell off), EIS = SetVoltage + DtaqEis per frequency, LSV = Ramp, one CV cycle = Updn;
  2026-12-18: measuring on; CA, OCP, CV (`cvPlan`: Rupdn 0x1e01 + acquisition 0x0321, points 0x1301 with the curve
  at 0x30) and constant current (`cpPlan`: Dstep galvanostatic, ChronoPot; `gstatRange`/`gstatVolts` with the
  IERANGERES resistors) equal Framework's real-instrument runs (private `tools/seqcheck.py`); 0x040d sent only when
  the mode changes (device tracks it, -1 after connect). LSV, pulses, repeated CP reversals refused. `g1010probe --encode` prints any of them. Still guesses until the real
  recording (`re/check-1218.sh SESSION DTADIR R`): the 0x0901/0x0d01 data layouts, 0x0491's meaning, 0x0485 calibration.
- Follow `../knowledge/design/gui-guidelines.md`; About names C. André Ohlin, Umeå University.
