"""Convert Gamry data files to Excel and/or CSV, one by one or a whole folder."""
from __future__ import annotations

import os
from dataclasses import dataclass, field

from . import dta, export


@dataclass
class Result:
    source: str
    written: list = field(default_factory=list)
    skipped: list = field(default_factory=list)    # existing files left alone
    error: str = ""
    experiment: str = ""
    points: int = 0


def expand(paths) -> list:
    """Files as given; folders: every .DTA file in them and their subfolders (sorted)."""
    out = []
    for p in paths:
        if os.path.isdir(p):
            for root, dirs, files in os.walk(p):
                dirs.sort()
                out += [os.path.join(root, f) for f in sorted(files) if dta.is_dta(f)]
        else:
            out.append(p)
    seen, unique = set(), []
    for p in out:
        k = os.path.normcase(os.path.abspath(p))
        if k not in seen:
            seen.add(k)
            unique.append(p)
    return unique


def plan(files, out_dir: str | None) -> dict:
    """Where each file's results go: {file: (folder, base name)}. Into one folder, files of the same name (from
    different folders) get their folder's name in front (day1_EIS, day2_EIS), and a number if that is not enough."""
    out, used = {}, set()
    for p in files:
        folder = out_dir or os.path.dirname(os.path.abspath(p))
        stem = os.path.splitext(os.path.basename(p))[0]
        base = stem
        key = os.path.normcase(os.path.join(folder, base))
        if key in used:
            parent = os.path.basename(os.path.dirname(os.path.abspath(p)))
            base = f"{parent}_{stem}" if parent else stem
            k = 2
            while os.path.normcase(os.path.join(folder, base)) in used:
                base = f"{parent}_{stem}_{k}" if parent else f"{stem}_{k}"
                k += 1
            key = os.path.normcase(os.path.join(folder, base))
        used.add(key)
        out[p] = (folder, base)
    return out


def targets(d: dta.DtaFile, folder: str, base: str, xlsx: bool, csv: bool) -> list:
    t = []
    if xlsx:
        t.append(export.xlsx_path(folder, base))
    if csv:
        t += export.csv_paths(d, folder, base)
    return t


def convert_file(path: str, out_dir: str | None = None, xlsx: bool = True, csv: bool = False,
                 overwrite: bool = False, base: str | None = None, csv_style: str = "standard") -> Result:
    r = Result(path)
    try:
        d = dta.read(path)
    except (OSError, dta.DtaError, ValueError, UnicodeError) as e:
        r.error = str(e) or type(e).__name__
        return r
    r.experiment = d.experiment
    r.points = sum(len(t.rows) for _, t in d.table_groups())
    if not d.tables:
        r.error = "no data in the file"
        return r
    folder = out_dir or os.path.dirname(os.path.abspath(path))
    base = base or os.path.splitext(os.path.basename(path))[0]
    try:
        os.makedirs(folder, exist_ok=True)
        if xlsx:
            p = export.xlsx_path(folder, base)
            if os.path.exists(p) and not overwrite:
                r.skipped.append(p)
            else:
                r.written.append(export.write_xlsx(d, p))
        if csv:
            keep = [] if overwrite else [p for p in export.csv_paths(d, folder, base) if os.path.exists(p)]
            r.skipped += keep
            r.written += export.write_csv(d, folder, base, csv_style, skip=set(keep))
    except OSError as e:
        r.error = f"could not write: {e.strerror or e}"
    return r
