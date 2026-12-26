# LibreEchem for AI agents

Drive the open window: `libreechem-cli --remote COMMAND [arguments]` (`--help`). Settings > Remote control must be on; a person switches it on.
`commands [TEXT]` lists every control (PAGE.CONTROL), `state` says what is connected and which dialog is open, `answer` answers it.
Exit code 0 done, 1 refused with the reason, 2 no window or wrong call.

Real instrument: it applies voltage and current to a real cell.
- Remote control is switched on by a person only, never from outside.
- The window shows CLAUDE IS DRIVING while it is used; Take over ends it at once, also with a dialog open.
- A dialog that a person opened is finished by a person; `stop` always works.

Try everything first with `practice on`, then `connect`.

Code: a new control needs a clear name (its label, or `nameCommand(control, "name")`, src/app/windowcommands.h); tests/gui/test_commands.cpp fails without.
Tests never open a device: they use the practice run.
