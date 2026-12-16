"""libreechem [FILE|FOLDER ...]   the window (with these files in the list)
libreechem convert [--xlsx] [--csv] [--csv-semicolon] [--out FOLDER] [--overwrite] FILE|FOLDER ...
                                 Gamry .DTA files to Excel (the default) and/or CSV
                                 (--csv-semicolon: semicolons and decimal commas, for Excel in Swedish)
libreechem info FILE             what is in a data file"""
from __future__ import annotations

import os
import sys

from . import __version__, convert, dta


def _usage(msg: str = "") -> int:
    if msg:
        print(f"libreechem: {msg}", file=sys.stderr)
    print(__doc__, file=sys.stderr)
    return 2


def main(argv=None) -> int:
    a = list(sys.argv[1:] if argv is None else argv)
    if not a or all(os.path.exists(x) for x in a):
        from .gui.app import run   # the window
        return run(a)
    if a[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    if a[0] in ("-V", "--version"):
        print("LibreEchem", __version__)
        return 0
    if a[0] == "info":
        if len(a) != 2:
            return _usage("info takes one file")
        try:
            d = dta.read(a[1])
        except (OSError, dta.DtaError, ValueError, UnicodeError) as e:
            print(f"{a[1]}: {e}", file=sys.stderr)
            return 1
        print(f"{d.experiment}: {d.title}  {d.date} {d.time}{'  (aborted)' if d.aborted else ''}")
        for s in d.settings:
            print(f"  {s.name:<22} {s.text():<30} {s.label}")
        for name, t in d.table_groups():
            print(f"  table {name}: {len(t.rows)} rows: {', '.join(t.header())}")
        return 0
    if a[0] != "convert":
        return _usage(f"unknown command or missing file: {a[0]}")
    out, xlsx, csv, style, overwrite, files = None, False, False, "standard", False, []
    args = a[1:]
    i = 0
    while i < len(args):
        x = args[i]
        if x == "--out":
            if i + 1 >= len(args):
                return _usage("--out needs a folder")
            out = args[i + 1]
            i += 2
            continue
        if x == "--csv":
            csv = True
        elif x == "--csv-semicolon":
            csv, style = True, "excel-comma"
        elif x == "--xlsx":
            xlsx = True
        elif x == "--overwrite":
            overwrite = True
        elif x.startswith("-"):
            return _usage(f"unknown option {x}")
        else:
            files.append(x)
        i += 1
    if not files:
        return _usage("no files given")
    if not csv:
        xlsx = True
    bad = 0
    found = convert.expand(files)
    where = convert.plan(found, out)
    for f in found:
        folder, base = where[f]
        r = convert.convert_file(f, folder, xlsx, csv, overwrite, base, style)
        if r.error:
            bad += 1
            print(f"{f}: {r.error}", file=sys.stderr)
            continue
        for p in r.written:
            print(p)
        for p in r.skipped:
            print(f"{p}: exists (--overwrite to replace)", file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
