# LibreCycler: driving the window

`librecycler-cli COMMAND [arguments]` drives the open LibreCycler window; `LibreCycler --remote COMMAND` is the same. Windows: beside LibreCycler.exe;
macOS: LibreCycler.app/Contents/MacOS; Linux: /usr/bin. The program only listens: no command sends anything to a cycler.

- `help` lists all commands with arguments and an example; `state` says what the window shows.
- The answer is one JSON object. Exit code 0: done, 1: refused (`error`, often `choices`: what to send instead), 2: no window.
- `channels` gives numbers with their units in the names (`voltage_V`, `current_mA`), times in s (`elapsed_s`, `step_elapsed_s`, `step_remaining_s`,
  `test_remaining_s`) and `cycles_remaining`. What is not known is left out. The remaining times are estimates, with their range.
- A file that exists is replaced only with `--replace`; `quit` needs `--yes` while it listens.
- The commands go to the window opened first. While a dialog is open only `state`, `channels` and `picture` answer.
- `LIBRECYCLER_REMOTE` gives the socket another name, for a second window or a test.

Example without a cycler: `simulate 8 600`, `channels`, `channel NAME`, `view Fade`, `export test.xlsx`, `stop`.

In the code: `src/cycler/remote.cpp` has the one list of commands. A new control needs its command in `bind()`; the test `driven` in
`tests/gui/test_cyclerwindow.cpp` fails when one has none.
