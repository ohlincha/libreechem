# LibreCycler

Open software for battery cyclers: see all channels live, and get told what a test shows. For Neware (BTS).

![LibreCycler: eight channels (simulated)](librecycler-listen.png)

**[Download the latest release](https://github.com/ohlincha/libreechem/releases/latest)**: the files that begin with `LibreCycler`
(Windows 7, 10, 11; macOS) or `librecycler` (Debian, Ubuntu; or `sudo apt install librecycler` from the
[APT repository](https://ohlincha.github.io/apt)).

## Watch running tests

Install LibreCycler on the computer that runs BTS and press **Start listening**. It only listens: nothing is sent to the cycler.

- **Every channel on one page**: state, voltage, current, capacity and energy of the step.
- **Step remaining** and **Step elapsed**, from the test's own last cycles.
- **Test remaining** and **Test elapsed**. If LibreCycler was running when the test began, it knows the number of cycles. Else type
  *Cycles in total* once: right-click the channel.
- The history from before is read from BTS's own files.
- Right-click a channel to give the cell a name. Double-click it to see its curves.

Windows needs [Npcap](https://npcap.com) for listening. Channels are numbered as in BTS.

## Analyse a test

![LibreCycler: one test with its cycles (simulated)](librecycler-run.png)

Open .ndax, .nda (BTS 7, 8, 9), .ndc, or the Excel export of BTS.

- Capacity, coulombic and energy efficiency, retention, fade per cycle with its uncertainty, cycles to 80 %
- Rate tests are found by themselves; retention is given at one current only
- Voltage profiles, dQ/dV, resistance, temperature
- A verdict in words: what is wrong, what is still valid
- Excel export; *Open and join* combines the files of a test that was restarted

## Temperature

A USB thermometer (TEMPer and compatible) is found by itself. Temperature and humidity stand at the bottom right, are saved with the
records and shown against time or per cycle. Tried with a real sensor on Linux, not yet on Windows and macOS.

## From the command line

`librecycler-cli` does in the open window whatever a user can do there, for scripts and AI assistants. Answers are JSON.

```
librecycler-cli channels
librecycler-cli open test.ndax
librecycler-cli export test.xlsx
librecycler-cli help
```

More: [AGENTS.md](../AGENTS.md).

## Thanks

The layout of Neware's files was worked out by the [NewareNDA](https://github.com/d-cogswell/NewareNDA) project (BSD-3-Clause).
LibreCycler's reader is its own code, checked against that project's sample files. Message format: [protocols/neware-bts.md](../protocols/neware-bts.md).
