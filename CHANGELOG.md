# Versions

LibreEchem and DTA Converter share one version number.

## Not released

- Command line (echemcheck, g1010run, g1010probe): numbers take a point or one comma as the decimal sign
  (`--mass 0,5`). A value that is not a number (`1,234.5`, `1,2,3`, a word) stops the command with a message naming
  the option (exit 2). Before, it was read as 0 and the run went on; g1010run now checks every number before it
  connects. Lists (`--concs`, `--temps`) take semicolons when the numbers have decimal commas (`0,5;1,5`).
  All options are checked before a file is read, a folder made or the instrument touched: an option without its value
  (at the end, before another option, or empty) or given twice, an unknown option or one the chosen mode or
  subcommand does not take (named; e.g. `g1010run ocp ... --reverse 5`), `--electrons` that is not whole, a mass not above 0,
  a value too small for its unit conversion. g1010run checks the instrument's limits first (sample period at most
  600 s, EIS points per decade 1–100, frequencies up to 100 kHz, amplitude up to 126.6 mV rms, cv `--interval` above
  0 and the sweep step it gives in range). Negative numbers stay values (`-0,5`).

## 0.8.8

- Files in UTF-16 without a byte-order mark (.DTA, CSV, text exports) are read; they were refused as holding no data.
- A file that ends in the middle of a line (copied or saved incompletely) leaves that line out and says "cut short":
  its last number could be cut ("-1.2" of -1.23E-004) and was read as it stood. The DTA Converter's settings sheet says so, too.
- CSV: a second table with other column names after the first is no longer read under the first table's names; the first
  table is read, with a note. A missing cycle number takes the cycle of the point before (points and cycles no longer
  shift against each other), with a note; a file without a potential column says so.
- Open-circuit records of time and potential only: times in ms, hours or days are converted (ms was read as s), an
  unknown time unit is refused with the reason, a temperature column is no longer taken as the time, and tab-separated
  files with decimal commas, Windows-1252 and UTF-16 files are read. A second table stops the reading with a note (its
  columns were taken in the first table's order); a potential column whose name does not say so is named in a note.

## 0.8.7

- Impedance: the effective capacitance of each constant-phase element, by Brug et al. (1984; time constants spread over
  the electrode surface) and by Hsu and Mansfeld (2001; spread through a film), each named, with its uncertainty, in µF/cm²
  when the file gives the area. A note says which to quote (Hirschorn et al. 2010); when neither applies it says which
  resistance is missing.
- Cyclic voltammetry: with a cell resistance entered, the diffusion coefficient is given iR-corrected and without the
  correction; a note gives how much the correction raised the peaks and that its terms come from LibreEchem's own
  simulations.
- Electron transfer: Nicholson's k₀ with the peaks corrected by i·R alone is given beside the full correction when the two
  differ by more than 10 %.
- The simulator is only called simulator: `connect` with the instrument `practice` no longer chooses it
  (`simulator on`, or `connect` with `Simulator`).

## 0.8.6

- The instrument menu at the top left lists **Gamry 1010E** and **Simulator**; Connect connects the one chosen. Every start is on the
  Gamry 1010E, also when the simulator was used last. Help > Practice run is gone. Files open always.
- Leaving the simulator brings back the real thermometer and hides the SIMULATOR mark. Quit during a simulated run says that it stops the simulator.
- Command line: `simulator on` and `simulator off` replace `practice`; `state` has `simulator`.
- Remote control: `connect` with the simulator no longer connects the Gamry 1010E when `simulator off` comes before the Connect click; Connect is pressed only if the instrument chosen is still selected.
- While the calibration is open, the instrument cannot be changed, connected or disconnected: not in the menu, not with Connect/Disconnect, and not from outside (`connect`, `disconnect`, `simulator`).
- Remote control: `connect` with any name of the simulator ("sim") uses the simulator, and a refused choice is reported instead of connecting the instrument selected before.

## 0.8.5

- Remote control: a relative XDG_RUNTIME_DIR is not used (the socket stays in the private folder); on Windows a pipe that is busy or refuses also counts as another window listening.

## 0.8.4

- Remote control is always on, as in LibreCycler: the window listens from the start, Settings > Remote control is gone, Take over ends the session only, and `LibreEchem --remote COMMAND` drives the open window (`--remote` alone still opens it).
- Only one window of a user takes commands: a second window says that another LibreEchem window has remote control and leaves the first one alone. On Linux and macOS the socket is in a folder of the user's own (mode 0700), so other users cannot reach it.
- Take over also cancels what the ended session asked for and has not happened yet (a click, a menu item, a file to open).
- `LibreEchem --remote FILE` no longer opens FILE: it is refused with "--remote takes a command; to open files: LibreEchem FILE". Older calls of that form must drop `--remote`.

## 0.8.3

Repairs of eight faults found in 0.8.2 by a review with calculated measurements. Each is now covered by a test.

- Cyclic polarisation: a weak loop at high currents near the vertex (reverse current 1.3 times the forward one) could hide a strong pitting loop below it (20 times, 250 mV wide) and the verdict read "Pitting not seen". A loop that meets the whole pitting verdict, down to 30 mV below Eb, now decides; one that ends above that no longer hides one that does. New in 0.8.2; look again at cyclic polarisation verdicts made with 0.8.2.
- Chronocoulometry: a blank recorded as sampled current, whose first reading comes long after the step, misses its double-layer charge; its intercept of about 0 was used as Qdl and the sample's whole double layer was reported as adsorbed (about 1e-10 mol/cm² from nothing). Such a blank's intercept is now used only when its first samples resolve the charging (two readings above the steady current, decaying, within the first time constants), with the charge missed before the first reading in its uncertainty; otherwise not, with a warning. A fixed limit on the delay of the first reading did not do: a fast double layer (0.1 ms) sampled every 1 ms still gave a false Γ. Since the blank was added; look again at Γ from current-only blanks.
- Voltammetry, capacitive share: only a straight-line steady background was taken off, so a curved one (a leak growing with the potential) stayed in and the share came out several times too small (8–30 % instead of 100 % for a pure capacitor). The background is now taken off at every potential. New in 0.8.2; look again at shares with a sloping or curved background.
- Charge-discharge: after a rest logged more slowly than the discharge, the first discharge point was credited with the whole gap since the last rest reading; capacity and efficiency were up to 39 % high, with a small uncertainty. From the times alone, lost readings and a late switch look the same: without a recorded switch time, capacity, efficiency and ESR are now given for the middle of the possible start, with both ends in their ± and a note (taking the late start lost real discharge when readings were missing: 20 % too little charge, ESR 9 Ω instead of 5 Ω). Since the first version; look again at capacities of discharges that follow a slowly logged rest.
- Charge-discharge, ESR: when the first discharge reading after a charge was lost, the switch was taken one interval late and the ESR could come out several times too large (0.6 Ω instead of 0.1 Ω). The later start is now assumed only after a slowly logged rest. New in 0.8.2.
- Impedance, Rp from a circuit: a broad Havriliak–Negami relaxation had not died away at the frequency used as infinite, so Rp was a few per cent low (4 % in an example). The limit is now followed until it is reached, or no Rp is given. New in 0.8.2; small.
- GITT, spheres: the uncertainty of D from the slope used the planar dependence on the equilibrium change; the share of the uncertainty from it was about 24 % too small. The same for D from the end of the pulse, whose transient change comes from the iterated fit's intercept: its ± now follows the whole refit (2.9 % was given where 3.2 % is right). The value itself was right. New in 0.8.2.
- Chronocoulometry: the uncertainty of the adsorbed amount left out that the blank's Qdl and residual current come from one line; it was up to a third too small. The value itself was right. Since the blank was added.

## 0.8.2

Corrosion, impedance, voltammetry, GITT, chronocoulometry and charge-discharge: numbers that could be wrong before are now right, or the program says what the measurement does not fix. Tested on about 3000 calculated curves of known values.

Corrosion:

- Tafel: only the part of the curve that the corrosion equation describes is fitted. A passivating anode, a diffusion-limited cathode (also with hydrogen evolution after it, or with coarse steps) and an unnoticed cell resistance no longer distort icorr, Ecorr and the slopes; the plot shows the fit over the part used. A current that levels off is fitted with its limit, and βc is that of the reaction before it.
- A slope that the curve does not fix is not given, above all βc with diffusion and hydrogen evolution.
- Passivation is reported also when the current later rises above the active peak (transpassive range, pitting).
- Cell resistance not entered: the ± of icorr and of the slopes allows for it.
- Files that count the cathodic current as positive are recognised and turned round, with a note (Tafel, polarisation resistance and cyclic polarisation, also when the scan starts at Ecorr).
- Polarisation resistance: the current is fitted against the potential, not the reverse. With a noisy current Rp came out too low and icorr too high.
- Ecorr from a noisy crossing is no longer drawn to the start of the scan, a single stray point at the end no longer moves it, and it has an uncertainty.
- The Tafel lines start where the reverse reaction is below 2 % of the current (they started 30 mV from Ecorr, which made icorr from the lines about 15 % low for slopes of 120 mV/decade).
- All values have an uncertainty, also when only the Tafel lines are used (icorr, Ecorr and the corrosion rate showed ± 0); it includes what the values change by over a shorter part of the curve.
- Cyclic polarisation: pitting is judged from both scan directions over the whole reverse scan on a logarithmic scale: likely, not seen or not decided, with the reason. Before, the current 50 mV below the vertex decided, so real pitting could be reported as "not pitting" and transpassive dissolution as pitting. Erp has an uncertainty.
- Cyclic polarisation with cathodic current positive: also recognised when the scan starts above Ecorr and turns back soon after the breakdown.
- Cyclic polarisation: the loop with the largest area decides. A wide stretch lower down where the reverse current is only a little higher no longer turns a clear pitting loop into "pitting not seen".

Impedance:

- A single wrong point (a range change, a dropout, |Z| = 0) no longer takes over the circuit fit, the Kramers–Kronig check and the relaxation times. It is left out and named, e.g. "The point at 50 Hz does not fit the rest of the spectrum".
- Kramers–Kronig check: valid spectra with sharp arcs or an inductive loop, measured with 5–6 points per decade, no longer fail.
- Relaxation times: a small arc beside a diffusion or blocking tail, or before a much larger arc, is found; two tops within a factor of 2 in τ are one peak.
- Drift at an end is recognised as such also when the outermost point is a dropout.
- Repeated frequencies count once in the Kramers–Kronig check and in the points per decade of the relaxation times.
- A fit says "converged" only at a minimum; the choice of circuit takes its starting values from the chosen range.
- Kramers–Kronig check: the limit follows the noise of the spectrum (2 % for a quiet one, more for a noisy one), so noise alone seldom fails a valid spectrum. Points that are off together fail also below the limit. The result and the plot show the limit used.
- Kramers–Kronig check: one bad point no longer hides a drift, and valid spectra with noise near 1 % are rejected about a third as often (3 % instead of 8 % of calculated ones).
- Relaxation times: the ± of the polarisation resistance and of the peaks was about a tenth of the real error (it came only from λ); now from parts of the spectrum and other λ, it covers the true value. A peak counts only when it is stable; others are called possible, with a warning (false peaks on calculated spectra: from 0.43 to 0.03 per spectrum).
- Polarisation resistance from a circuit fit: its ± uses how the fitted values depend on each other. For two overlapping arcs it was about 5 times too large.
- Circuit fit: 100 random starting points instead of 40 (two strongly overlapping arcs could stop at another assignment of the arcs), and the same fit on Windows, macOS and Linux.

Voltammetry:

- Cyclic voltammetry: the peak of the return sweep and a second peak are measured above the earlier peak's decaying current (ipc was typically 10 % too small, D from it accordingly).
- Diffusion coefficient and k0 of quasi-reversible couples are corrected for their lower peaks; uncertainties include it.
- Files that draw oxidation negative are recognised and turned round, with a note (peaks, double-layer capacitance, electron transfer).
- Peaks on a background of the other sign are found; the main peak is the largest above its baseline.
- Several scan rates: the same peak is followed at every rate.
- Scans that start inside the window: both peaks are found, and the last cycle is used.
- Capacitive share: from the area between the two sweeps instead of potential by potential. A steady background and a peak that moves with the scan rate no longer distort it; the median error on calculated series fell from 7 to 0.5 percentage points. It has an uncertainty, and none is given where it does not apply.
- Capacitive share: it is the share without the steady background, which is now also taken off the total (at 0.1 to 0.3 of the peak current it moved the share by 10 to 50 percentage points).
- Couples that are reduced first: the forward peak is the cathodic one, also for the correction of D and for peaks that fall from cycle to cycle.
- Several cycles at several scan rates: the 3 % between cycles is in the ± of every peak, of b and of D. The ± of k0 for n > 1 allows for 2 mV in the separation itself.
- Peak currents on a sloping or noisy background: the baseline is fitted together with the foot of the wave (it lay too low, the peak came out a few per cent too large). b follows, with a realistic uncertainty.
- Cell resistance: it separates the peaks by more than current times resistance (about 1.4 times, calculated). k0 from slow or resistive cells came out about 10 % too low.
- Slow scans with noise: the baseline could be missed (ipa up to 35 % too large, without a warning). Every peak current, peak potential, the separation and ipa/ipc now have an uncertainty; on calculated voltammograms it covers the true value.
- Return peak of a slow couple: up to 18 % too small, now within 6 %.
- D and k0 with a large cell resistance: each scan rate counts by the uncertainty of its peak, and a peak that falls from cycle to cycle is left out, with a note. D came out 30–85 % too low, k0 accordingly.
- Pulse voltammetry: the baseline goes past noise to the foot of the peak.
- Reduction only, several cycles: a cathodic peak that falls from cycle to cycle is now noticed and left out of D, with a note (D came out up to 5 times too low).
- D from two or three scan rates: the ± includes the uncertainty of the peak currents (it was up to 4 times too small).
- k0 near the ends of Nicholson's table: the ± and the weight of that rate are right (the uncertainty there was too small).
- Electron transfer: a separation that scatters by a few millivolts without growing with the scan rate counts as reversible (k0 only a lower limit); before, one rate just over 63 mV gave a k0.

GITT, PITT, chronocoulometry, charge-discharge:

- GITT: a particle radius is now used as volume/area = r/3, with the solution for a sphere. D was up to 9 times too large when a radius was entered (0.7.0 to 0.8.1). Slab or sphere must be chosen when a length is entered.
- GITT: right start of the pulse when the rest is sampled coarsely. PITT: a residual current is fitted with the decay; steps sampled logarithmically are fitted, too, or the program says that the end of the step has too few points.
- Chronocoulometry: pre-step and residual current of the blank; the first sample of an integrated current no longer counts 1.5 times (adsorbed amount too large before).
- Charge-discharge: ESR from the straight start of a curved discharge; no energy efficiency for potentials below 0 V.
- Uncertainties for ESR, the efficiencies, lowest and highest D; more complete ones for D, Qdl and the adsorbed amount.
- Charge-discharge: ESR of a curved discharge from a parabola; discharge capacity, retention and voltage retention have an uncertainty.
- Charge-discharge: the ESR is right when the rest before the discharge is logged more slowly than the discharge. The ± of the voltage after a rest no longer grows where the logging slows down.
- Chronocoulometry: the ± of D and of the adsorbed amount includes the uncertainty of the blank's residual current and the whole charge missed before the first sample. GITT with spheres: the ± of D for long pulses (it was up to a third too small).

Window:

- Impedance: the first result is the polarisation resistance with its ± (for a circuit that ends in a capacitance or open diffusion, its resistances), not the deviation of the fit.
- An unnamed series is headed "5 files", not by the name of its first file.
- The legend of a plot no longer covers a curve: it moves to a free place, or the plot gets head room.
- A note that applies to several files is given once, with the files named.
- Electron transfer and double-layer capacitance: files with oxidation negative are drawn turned round, as the note says.
- Long names in the value table wrap instead of ending in "…"; units are no longer broken over two lines.
- Practice run: the instrument menu reads "Simulated 1010E" (the longer name was cut with the fonts of macOS and Windows).

Conductivity against temperature:

- VTF is preferred over Arrhenius only when the bend matters (the apparent activation energy changes by more than 5 % over the range); a straight Arrhenius series could be called curved, with T0 of a few kelvin.

## 0.8.1

- `libreechem-cli --remote COMMAND`: the open window from the command line, every control and menu entry by name, answers in JSON (`libreechem-cli --help`).
- With an instrument connected, a dialog that a person opened is only finished by a person; from outside it can be stopped or closed. Take over is also shown beside an open dialog.
- Help > Practice run: a simulated instrument, with the same steps as a real one. The instrument menu holds instruments only; files open without a choice.
- When the last session ended without switching the cell off (a crash, a power loss), the window says so before Connect is pressed.
- Fields that share a step have a command name each, for example `cv.electrons` and `cv.concentration`.
- Stop takes effect at every moment of a run, also while it is only starting: no further setting is sent to the instrument and a missing answer is not waited for. Many points in a short time no longer hold up the window and its Stop button.
- **Look at the cell state after a stop in 0.7.2 to 0.8.0:** an impedance run stopped during its set-up could switch the cell on for a moment after the stop, then off. A current-range calibration stopped while the cell could not be confirmed off ended without a message. Both corrected; tested on a simulated instrument.
- Connecting switches the cell off also when a run left behind is still sending data.
- Potentials name their reference in results, reports and plots ("vs. the reference used"). Results kept by older versions are compared with new ones as before.
- The step settings in Set up fit a 1366 × 768 screen for more methods.

## 0.8.0

- LibreCycler has its own repository from version 0.8.0: https://github.com/ohlincha/librecycler. An installed LibreCycler stays as it is.

## 0.7.50 (25 December 2026)

- USB thermometer with humidity in LibreEchem and LibreCycler; saved with the measurement.
- LibreEchem opens text exports of voltammograms, transients and spectra; nothing is cut in narrow windows; durations are written "8 h 0 min".
- LibreCycler: time elapsed and remaining of step and test; Excel exports of the cycler's own software; every command of the window from the command line (`librecycler-cli`).

## 0.7.48

LibreCycler: every page fits a 1536 × 864 screen; the fade check names only the cycles that are really off, not their neighbours; a channel whose schedule is not known says which file to open for the time left.

## 0.7.47

One instrument menu at the top left, the same in every program: No instrument, the instrument, or the Simulator; choosing never connects (press Connect), and the last choice is selected again next time. LibreCycler: cycles and time left on every channel, channels numbered as in BTS (1-6, cycle-step 216-2), optional cell names (right-click), and a warning when most of the charge passes at constant voltage.

## 0.7.46

The same look on Windows 11 as elsewhere (selected rows, tables, scroll bars); new LibreEchem icon.

## 0.7.45

Help ▸ References in LibreEchem and LibreCycler: every method with its source (DOI) and what the program takes from it; LibreCycler's C-rate fit cites Tian et al. 2019 in full.

## 0.7.44

LibreEchem: a 1010E switched off or unplugged is disconnected with a message; Instrument ▸ Check on a dummy cell opens the check, and a spectrum with an arc uses the AC dummy cell; the method list and the right panel can be widened; "→ result" marks the step the result comes from; no conditioning advice for the transference number.

## 0.7.43

LibreEchem: the instrument list (Gamry 1010E or Simulator) and Connect at the top left; the dot on Connect shows connected (green), instrument found (amber) or not found (grey); opens in Set up; Windows: connects when Gamry's driver gives no usable device path, and says when the 1010E is off. LibreCycler: BTS history is read also when some records arrive without their test time; File ▸ Open reads .ndc files.

## 0.7.42

LibreEchem: Instrument ▸ Connect to the Interface 1010E (USB), to the simulator, or Disconnect, from every page. LibreCycler: the reference box shows all of its text, e.g. "After formation (cycle 3)"; Fade draws only the best model and those that fit as well, each named.

## 0.7.41

Cyclic voltammetry: a click on a legend entry hides or shows a series; the live plot shows each scan rate in its own colour with its rate and cycle; settled or not from the measured peak currents.

## 0.7.40

The instrument traffic shows in a bar at the bottom of the window; Disconnect after a run frees the 1010E.

## 0.7.39

LibreCycler: reference box shows the start of its text; rate fit "failed" when the low-rate capacity is only extrapolated.

## 0.7.38

LibreCycler knows the BTS clock setting (every 6 h) and no longer lists it as unknown; reference box before the first cycle.

## 0.7.37

Calibration tables aligned; an uncalibrated current range is named by its full scale with what to do.

## 0.7.36

Instrument ▸ Check on a dummy cell: pick the 2 kΩ calibration cell or the AC dummy cell (R0 + R1‖C1) and get pass/fail.

## 0.7.35

LibreCycler: reference box shows the cycle it picked ("After formation (cycle 15)").

## 0.7.34

LibreCycler: Reference cycle sits with Cycles and Active mass on every tab, and each number it changes names it.

## 0.7.33

LibreCycler finds an activation phase (capacity rising first) and measures retention and fade from its top.

## 0.7.32

Finds long cycling after a rate test and gives it its own retention, fade and pauses; the rate fit uses the rate steps only and says "fit failed" at a bound or a poor match; the retention reference can be chosen or typed.

## 0.7.31

LibreEchem tries every Windows path of the 1010E and shows Windows' own error when none opens. LibreCycler: each cycle's current is its main step's; the first cycle at a new current is shown apart and left out of means and fade; poor coulombic efficiency at one current is a warning; capacity change per cycle is the average since the reference (named cycles, negative = loss), fade models never span a rate step, outliers judged against the local trend, too-uncertain crossings not shown, rate legend shows its colour scale.

## 0.7.30

LibreEchem: Source choice under Start, one run block (Start, Finish step now, Stop) in Set up and Measure, clearer calibration dialog; LibreCycler's empty window tidied.

## 0.7.29

LibreEchem: Start, Finish step now and Stop at the top right, under the cell name.

## 0.7.28

Whole cycles on LibreCycler's cycle axes, shorter verdict lines.

## 0.7.27

Shorter status and dialog text in both programs.

## 0.7.26

LibreCycler: number fields read what you type ("2,5", "0.0125 g", "4200 mV") and show values without trailing zeros.

## 0.7.25

LibreCycler: Active mass field lets go on Enter, Escape or a click elsewhere.

## 0.7.24

LibreCycler: cycle row no longer shifts between tabs.

## 0.7.23

LibreCycler colours cycles by order (yellow first, purple last) in the rate plot and in voltage profiles, which now show all cycles by default.

## 0.7.22

LibreCycler shows each tab's findings only, and a Summary of the whole measurement at the right.

## 0.7.21

LibreCycler saves its own record of any tab (Save / export ▸ Save as) and exports a Markdown summary for an AI assistant; number fields in LibreEchem show what was typed (= 1 mHz), say when an entry is refused, and suggest m↔M slips.

## 0.7.20

LibreCycler: findings follow the tab (the plot's own first, then the whole test); rate means as points (only the fit is a line); the repeated slow rate is named and its recovery reported.

## 0.7.19

LibreCycler fits the rate capability (Tian et al., Nat. Commun. 10 (2019) 1933): low-rate capacity, characteristic time τ and exponent n with uncertainties, the curve drawn through the rates, and advice when the rates miss the knee.

## 0.7.18

Impedance fits from the 1010E's dummy cells: the simplest adequate circuit (a resistor is R, not two arcs at their limits), end points the circuit cannot follow (cables at high frequency) left out automatically, a steadier Kramers–Kronig check, values in SI units (2.51 ± 0.19 pF), |Z| shown first for a resistor; EIS files carry Idc, Vdc and time.

## 0.7.17

Number fields in SI units ("100 kHz", type 100k, 1e5 or 500m); zoom in every plot (wheel, Ctrl/Shift per axis, right-drag box, Auto scale); live Nyquist/Bode; a green stable range on the rest plot; spectra start at 100 kHz, checked before Start; a stopped step is marked with its reason.

## 0.7.16

LibreEchem from the first runs on the 1010E: a rest until stable shows its drift against the limit, the spread and the time; live plots mark the latest point with a red circle and say FINISHED; Settings ▸ Show measured points (all plots, both programs); a straight-line CV reports its resistance; method search and clearer headings; numbered Set up / Measure / Results; cell details belong to the cell's name.

## 0.7.15

LibreCycler: Rate tab (capacity against current: each cycle, the mean ± SD per current, returns to a slower current apart); legends wrap instead of being cut. LibreEchem: remote control (`--remote`; the header shows that the window is driven) and `--help`.

## 0.7.14

LibreCycler fills in a listened test's earlier records from BTS's file as soon as it is found (named after the test), not only once the file holds records also heard.

## 0.7.13

LibreCycler fits small screens: the cycle table's columns share the pane's width (mAh/g only with an active mass) and the live-session values stay on one line (whole text as tooltip).

## 0.7.12

Settings ▸ Appearance (light, dark or the desktop's) in LibreEchem and LibreCycler.

## 0.7.11

On Windows LibreEchem also reaches the 1010E through WinUSB (set up with Zadig).

## 0.7.10

`g1010run` runs one Interface 1010E measurement from the command line with LibreEchem's own code (Linux package); a CV without a stated current uses a fixed 3 mA range.

## 0.7.9

Cyclic voltammetry and constant current on the 1010E (not yet run on the instrument).
