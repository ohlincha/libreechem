# STATUS (LibreEchem / LibreCycler / DTA Converter)
Done: 0.5.0 tagged: LibreCycler fade-model fits (cycles to 80 % ± error), DC resistance per cycle, dQ/dV peak fits tracked over cycles, data checks (spikes, noise, current scatter, short cycles, temperature); 0.4.0 first LibreCycler; Win7 installer check is a warning on the CI runner.
In progress: 0.5.0 installers building on GitHub.
Blocked: cycler control and stop-in-BTS/continue-in-ours need the Neware protocol; firmware analysis by agent was stopped by the model's safety filter, so the route is a passive Tick/LibreTap recording of BTS (incl. one stop + continue) at the lab: needs Andy.
Next: Andy: send the lab's .ndax files (check fits/checks on real data); then the BTS recording; LibreEchem experiment messages for the 1010E.
