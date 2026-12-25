# Where the temperature is stored

1. A USB thermometer (0c45:7401, 7402, 7403) is read every 5 s by a thread of its own (`src/core/thermometer.*`).
   A thermocouple reader (7403) sends the temperature of its own box and the values of two probe inputs. The box's is
   shown and logged, never as the cell's. Each input with a probe is a sensor of its own ("Thermocouple"; "Thermocouple,
   input 2"; key of the reader with `#1`, `#2`), at the cell unless set otherwise. A probe that is not connected is no sensor.
   Scale and correction are in `probeCelsius` and `probeCorrection` (thermometer.cpp): value x 0.25 °C + a correction, which the
   reader keeps and which is asked for once after opening (no usual reply: 0). Range: above 0 °C to below 1023 °C; 4095: no
   probe. For input 2 the scale is an assumption. Not yet checked against known temperatures.
   The values are also kept as sent (.DTA: columns `Probe1`, `Probe2`, unit #; temperature.csv: the last two columns, in the
   lines of the reader's own temperature).
2. LibreEchem: each point takes the latest reading of every sensor when it arrives. A failed reading or an unplugged
   sensor is none at once; one older than 30 s (a slow sensor) counts as none, too.
3. It goes into a last column `Temp` (deg C) of the .DTA tables: the vendor's files use the same name and unit,
   so other readers know it or skip it. A point without a reading has -328.00 there (as the vendor's
   files without a sensor; no temperature to `isTemperature`), -99999 in `Probe1`, `Probe2`.
4. The header gets TEMPPLACE (cell, room; reader: inside a thermocouple reader's
   own box, never used as the cell's), TEMPSENSOR, TEMPMEAN, TEMPMIN, TEMPMAX; a second sensor TEMP2..., column Temp2.
   TEMP stays the value set by the user; which one counts for the cell: `cellTemperature` (arrhenius.h).
   The numbers are made again from the column on reading (`temperatureMean`, measure.h): header, plot and findings agree.
   Points or records with a reading for less than 90 % of them: plot, table and findings say for how many.
5. Without a reading during the step neither column nor header lines are written: the file is as before.
6. LibreCycler: the readings go with their times (computer's clock, UTC) into `temperature.csv` in the recording folder:
   time, °C, place, the sensor's name, its key (`echemcheck --thermometers` lists the keys), the probes' values as sent.
7. A record takes the reading nearest in time, at most 60 s away; the cycler's clock is moved to the computer's by the
   smallest delay (arrival minus the cycler's time) heard around that hour (`BtsListener::data`).
   A jump between the cycler's time and the test time (a clock set, summer time, a pause) ends that: records beyond it
   have no temperature unless one of them was heard without delay (`BtsListener::madeAt`). The same for a file whose clock
   is neither the cycler's nor the computer's, and for times that came twice because the computer's clock was set back.
   After a restart the records from the cycler's files have their times from there (`CyclerData::atMs`), and the readings
   come back from `temperature.csv`: a running test keeps its temperatures.
   One sensor for a whole test, never two mixed (`TemperatureLog::best`): one at the cell before one in the room, of
   several the one with readings for most of the records. Its place is that of the last
   reading, so a corrected place counts for all of a running test (LibreEchem: for all of a running step).
8. They are saved in the column `Temperature (°C)` of LibreCycler's record, with the place and the sensor's name in the
   lines above the table. A test with temperatures of its own keeps them.
