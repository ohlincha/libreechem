# Neware cycler ↔ BTS: network messages (as heard)

Our own description of the TCP traffic between a Neware cycler unit and the BTS software on its PC, worked out from
passive captures of the lab's two setups (December 2026; BTS 8.0, two firmware generations). It is what LibreCycler's
Listen mode decodes (`src/core/btslive.*`). No vendor code or files were used. Fields marked "?" are not understood.

## Connection

- The **cycler unit is the TCP client**: unit (e.g. 192.168.1.24, 192.168.1.37) → BTS PC (192.168.1.250), **port
  8001**. The unit's address is set on the unit together with the "server" (PC) address.
- The unit pushes everything; in hours of capture the PC only acknowledged. One start and one stop of a test have
  been seen since (below).
- Listening is passive (a packet capture on the PC); nothing in this document requires sending anything.

## Frame

```
FF FF FF FF FF FF FF FF | ver | addr | len u16 LE | type (1 or 2 bytes) | payload | sum8 | 5A
```

- `len`: the whole frame, from the first FF to the 5A.
- `sum8`: the low byte of the sum of all bytes from `ver` to the last payload byte.
- `ver`: 0x25 (unit 240037, 8 channels) and 0x18 (unit 250024, 24 channels); the layout of records and status
  differs between the two (A and B below).
- `addr`: the sub-unit (1–3) in status frames, 0xFE in other frames from the unit, 0 from the PC.
- The shortest frame (15 bytes) has a one-byte type (0x30) and no payload; the others a two-byte type (written here
  big end first, e.g. 7F15 = bytes 7F 15).

## Message types

| Type | From | Length | Meaning |
|---|---|---|---|
| 7F39 | unit | 822 | status of a sub-unit's channels, layout A (every 2–4 s) |
| 7F4C | unit | 830 | status, layout B (one frame per sub-unit) |
| 7F15 | unit | 116, 210 | data records, layout A |
| 7F4B | unit | 151 | data records, layout B |
| 7F41 | unit | 22 | every 5 s, payload 00 01 01 01 01 00 |
| 7F27 | unit | 41 | every 60 s, a counter |
| 30 | unit | 15 | every 17 s, no payload |
| FF00 | PC | 22 | acknowledgement of a record frame: `<type low byte> 80 <id u32>` |
| 73CD, 7F3D, 7F4D | PC | 37, 30, 41 | around the start of a test (see below); F300 and FF00 frames answer them |
| 7F4A | PC | 294 | start of a test: its schedule |
| 7F3A | PC | 41 | start of a test: channel and test ID |
| 1104 → 9100 | PC → unit | 23, 24 | seen when a test was stopped by the user |
| 7F24 | PC | 17 | every 6 h (00:00, 06:00, 12:00, 18:00), payload `00`: starts the clock setting |
| 031A | PC | 21 | right after: the PC's clock, `<month> <day> <hour> <min> <s>` (e.g. `0c 13 12 00 00` = 19 Dec 18:00:00) |
| 7433 | PC | 19 | right after, payload `01 00 00` |
| 8300, F400, FF00 (19 bytes) | unit | 16, 20, 19 | the unit's answers to these (F400 `33 01 00 00` echoes 7433) |

A record frame the PC has not acknowledged is held by the unit and sent again (the resume mechanism after the PC was
away); duplicates are recognised by the record number.

## Record frames (7F15, 7F4B)

Payload: `00 | n | id u32 | n × record`. `id` grows by 94 per record in layout A (a byte position in the unit's
store). In layout B each record is preceded by 16 bytes (?).

### Record, layout A (94 bytes, little-endian; the same layout as the records of .ndc version 2 files)

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | 0x55 |
| 1 | u8 | sub-unit |
| 2 | u16 | channel |
| 4 | u32 | test ID |
| 8 | u32 | record number in the test (from 1) |
| 12 | u32 | cycle (from 0) |
| 16 | u8 | step number in the schedule |
| 17 | u8 | step type (Neware's codes: 1 CC charge, 2 CC discharge, 3 CV charge, 4 rest, 7 CCCV charge, 20 CCCV discharge, …) |
| 18 | 5 bytes | ? (constant per channel) |
| 23 | u64 | step time, ms |
| 31 | s32 | voltage, 0.1 mV |
| 35 | s32 | current, in units of the range at 82 (−1: 10 nA); negative in discharge |
| 43 | s64 | charge capacity in the step, current unit × s |
| 51 | s64 | discharge capacity in the step |
| 59 | s64 | charge energy, (current unit × V) × s |
| 67 | s64 | discharge energy |
| 75 | u16, 5 × u8 | the unit's clock: year, month, day, hour, minute, second (local time) |
| 82 | s32 | current range (−1 seen: 10 nA per unit) |
| 86 | u64 | test time, ms |

Checked against the BTS screen for one channel (0.4943 V, 0.1300 mA, CCCV charge step 4, cycle 19, 0.00032 Ah,
0.00009 Wh) and against the status frames of all channels of the 8-channel unit. Discharge (negative current, the
second capacity) and the step types were checked on .ndc v5 records of the same unit, which share the layout from
offset 8.

### Record, layout B (113 bytes after the 16-byte prefix)

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | 0x55 |
| 1 | u8 | sub-unit |
| 2 | u16 | channel |
| 4 | u32 | test ID |
| 8 | u32 | record number |
| 12 | u32 | cycle (from 0) |
| 16 | u16 | step number |
| 18 | u8 | step type |
| 19 | 5 bytes | ? |
| 24 | u64 | step time, ms |
| 32 | f32 | voltage, 0.1 mV |
| 36 | f32 | current, mA |
| 40 | 4 bytes | ? (0) |
| 44 | f64 | charge capacity, mA·s |
| 52 | f64 | discharge capacity, mA·s |
| 60 | f64 | charge energy, mW·s |
| 68 | f64 | discharge energy, mW·s |
| 76 | u16, 5 × u8 | clock |
| 83 | f32 | ? (1.0) |
| 87 | u64 | test time, ms |

From two records only (one charge, one discharge); capacity / current × step time agreed for both.

## Status frames (7F39, 7F4C)

Payload: `00 | 01 | 00 00 00 | n` and `n` blocks, one per channel (`n` = 8). The frame's `addr` is the sub-unit.

### Status block, layout A (100 bytes)

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | 0x55 |
| 1 | u8 | channel |
| 3 | u32 | cycle (from 0) |
| 7 | u8 | step number |
| 8 | u8 | step type |
| 9 | u8 | work state: 16 running, 32 stopped by the user (BTS logs also show 255, protection) |
| 13 | u64 | step time, ms |
| 21 | s32 | voltage, 0.1 mV |
| 25 | s32 | current (range at 65) |
| 31 | u8 | step number again |
| 33, 41, 49, 57 | s64 | charge / discharge capacity, charge / discharge energy (as in the records) |
| 65 | s32 | current range |
| 73 | u64 | test time, ms |
| 89 | u32 | test ID |

### Status block, layout B (101 bytes)

As A with the step number widened to u16 at 7: step type 9, state 10, step time 14, voltage f32 22 (0.1 mV),
current f32 26 (mA), capacities and energies f64 at 34, 42, 50, 58 (mA·s, mW·s), test time u64 70 (?), test ID u32 90.

## Cycle counter

The cycle in records and status goes up by one each time a loop step sends the test **back**, not when the loop is left:
a schedule of blocks of 10 cycles reads (from 0) 0…9 in the first block and starts the second at 9. Cycle and step together
therefore name one place in the schedule. Checked on one test with six finished blocks and one with a rest first; loops
inside loops are assumed to follow the same rule (none seen).

## Start of a test: the schedule (7F4A, 7F3A)

Seen once (12-18, layout-B unit, a six-step schedule); the messages before and after it are in the table above. Both carry
the same 16-byte identifier, which ties the schedule to the channel. Payload of 7F4A, little-endian:
`00 | identifier 16 | 01 01 | ? u32 (4) | bytes of all steps u32 | number of steps u16 | ? 3 bytes (02 01 00)`, then the steps:

| Offset | Type | Field |
|---|---|---|
| 0 | u16 | length of this step |
| 2, 4 | u16 | step number (from 1), twice |
| 6 | u8 | step type (as in records; 5 loop, 6 end) |
| 7 | 3 bytes | ? |
| 10 | u32 | ? (0x81 with a recording interval, else 0x80) |
| 14 | u8 | 0 |
| 15 | | settings: rest `04 <time u64, ms>`; CC `04` or `06 <current f32, mA>` then the other `<voltage f32, 0.1 mV>`; loop `01 <first step u32> 01 <times in all u32>`; end: none |
| | | `42 00 00 00 67 00 00 00`, with a recording interval `04 <ms u32> 00 00 00 00`, `01 00 00 00` |

Payload of 7F3A: `00 | identifier 16 | 01 00 | sub-unit u8 | channel u8 | test ID u32`. LibreCycler takes a schedule only when
every length, number and type is as above (other known step types: one to five settings of a kind byte and four bytes). Nothing else in the traffic tells a test's schedule or total number of cycles; the
.ndc files BTSServer keeps do not either. The .ndax has it (Step.xml: `Step_Type` 5 with `Start_Step` and `Cycle_Count`, the
number of times in all; confirmed by the finished blocks of 14 tests).

### Test numbers and schedules

A test number does **not** stand for one schedule: BTS gives the same number to different tests on several channels of a
unit. In the recordings (33 tests on two units) five numbers were shared by two or three channels; in three of these the
channels ran different schedules (other step numbers and types: e.g. one at a constant-current charge as step 37, another
at a CCCV charge as step 4 of its schedule; or a CC against a CCCV charge at the same step), some also on sub-units of the
same unit. The .ndax files with a shared number say the same: one group of three had schedules of 6, 41 and 46 steps, and
two pairs started two minutes apart had the same steps at different currents (each set for its cell's mass).
Another pair (started within a minute, from one schedule file) had the same steps throughout, so equal numbers may mean one
schedule, but do not have to. A schedule is therefore kept per channel and test, and one channel's .ndax is never used for another's.

## Naming

LibreCycler shows a channel as BTS does, `<sub-unit>-<channel>`, e.g. 1-8, with the unit address's last number in front
(37-1-8) when several units are heard; exports and files carry it in full. It labels the test
"Unit 37 · channel 1-8" as the .ndax files do (DevID equals the last number of the unit's address in both setups).
Cycle numbers are shown from 1 (the field + 1), as LibreCycler counts cycles in the test's .ndax file.

## BTS's own files (BTSServer 8.0)

BTSServer keeps the data under its folder (default `C:\Program Files (x86)\NEWARE\BTSServer80`): every 5 minutes it
writes the records received to a temporary file `TmpFile/<device>/<time>_<from>_<to>.raw` (the numbers are the 7F15
byte positions, not record numbers), about 20 s later adds them to the test's .ndc under `NdcFile/<yyyymmdd>/`
(seen as `<yyyymmdd_hhmmss>_<device>_<sub-unit>_<channel>_<test ID>.ndc` plus `…_log.ndc`) and renames the temporary
file to `…tmp.raw`, deleted later. An .ndax export holds the same .ndc parts. LibreCycler does not rely on the names:
an .ndc of file type 1 is read as data (version 2 records carry test ID, sub-unit and channel; versions 5 and 11 to 17
do not, and 11 to 17 need the runInfo (type 18) and step (type 7) parts beside them, found by name prefix and type),
and matched to a test heard by the identity in its records (version 2) or in its name (sub-unit, channel, test ID; checked 12-18: `…_250024_2_6_255` is 24-2-6, test 255; such a file may end before the first record heard), or when at least three records of the same number agree in voltage and current (and no
other test fits). The .raw files are scanned for layout-A records passing every check (marker, current range, clock,
step type); if none pass, the file is skipped without a message. Seen 12-18 on the downstairs BTS: version 11 data
files lie beside `…_runInfo.ndc`, `…_step.ndc`, `…_log.ndc` and `…_es.ndc` (all updated as the test runs). Their
cycle numbers are counted as NewareNDA does (a new cycle at a charge after a discharge), while the unit's records carry
its schedule's loop counter, which can differ by several and change at another record; a merged test is therefore
counted the file's way throughout, records heard afterwards included. The live tile keeps the unit's own counter.

## Open

- Continue: not captured. Start with the schedule: captured once; its unknown bytes and other step types are open.
- Meaning of 7F27, 7F41, the one-byte 30 frame; the 16-byte prefix of layout B records; offset 18 of layout A.
- Status states other than 16 and 32 (finished, paused, protection) to be seen in recordings.
