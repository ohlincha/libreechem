"""Gamry data files (.DTA): read the settings and the data tables.

A .DTA file is tab-separated text (Windows-1252 or UTF-8, CRLF or LF):

    EXPLAIN                                 (first line; some files start with the experiment name instead)
    TAG     EISPOT                          the experiment
    VDC     POTEN   1.3E+000  F  DC &Voltage (V)          name, type, value(s), label
    NOTES   NOTES   2         &Notes...     then 2 lines, each starting with a tab
    ZCURVE  TABLE   [rows]                  a data table: column names, units, then rows
            Pt  Time  Freq  Zreal ...       (every table line starts with a tab)
            #   s     Hz    ohm   ...
            0   1     10000 224.6 ...

Several tables may follow one another (CV: CURVE1, CURVE2, ... one per cycle; EIS: OCVCURVE then ZCURVE).
Values are read as numbers where they are numbers; anything else (the overload flags "....a......") stays text.
"""
from __future__ import annotations

import os
import re
from dataclasses import dataclass, field


@dataclass
class Setting:
    name: str          # e.g. VDC
    kind: str          # e.g. POTEN, QUANT, LABEL, TOGGLE, TWOPARAM
    values: list       # the fields between the type and the label
    label: str         # e.g. "DC Voltage (V)" (Gamry's "&" accelerator removed)

    def text(self) -> str:
        return " ".join(str(v) for v in self.values)


@dataclass
class Table:
    name: str                      # e.g. ZCURVE, CURVE3
    columns: list                  # e.g. ["Pt", "Time", "Freq", ...]
    units: list                    # e.g. ["#", "s", "Hz", ...] (may be shorter or empty)
    rows: list = field(default_factory=list)   # lists of float or str

    def header(self) -> list:
        """Column titles with units, e.g. "Freq (Hz)"; "#" and empty units are left out."""
        out = []
        for i, c in enumerate(self.columns):
            u = self.units[i] if i < len(self.units) else ""
            out.append(f"{c} ({u})" if u and u != "#" else c)
        return out


@dataclass
class DtaFile:
    path: str
    experiment: str = ""            # the TAG, e.g. EISPOT, CV
    settings: list = field(default_factory=list)   # Setting, in file order
    notes: str = ""
    tables: list = field(default_factory=list)     # Table, in file order
    aborted: bool = False

    def setting(self, name: str):
        for s in self.settings:
            if s.name == name:
                return s
        return None

    @property
    def title(self) -> str:
        s = self.setting("TITLE")
        return s.text() if s else ""

    @property
    def date(self) -> str:
        s = self.setting("DATE")
        return s.text() if s else ""

    @property
    def time(self) -> str:
        s = self.setting("TIME")
        return s.text() if s else ""

    def table_groups(self) -> list:
        """Tables as they are best exported: consecutive tables CURVE1, CURVE2, ... (one per cycle) with the same
        columns become one table "CURVE" with a first column "Cycle"; others stay as they are. Returns [(name, Table)]."""
        groups = []   # [base, number list, tables]
        for t in self.tables:
            m = re.fullmatch(r"(.*?\D)(\d+)", t.name)
            if m and groups and groups[-1][0] == m.group(1) and groups[-1][2][0].columns == t.columns and \
                    groups[-1][2][0].units == t.units:
                groups[-1][1].append(int(m.group(2)))
                groups[-1][2].append(t)
            elif m:
                groups.append([m.group(1), [int(m.group(2))], [t]])
            else:
                groups.append([None, [], [t]])
        out = []
        for base, nums, tables in groups:
            if base is None or len(tables) == 1:
                out.append((tables[0].name, tables[0]))
                continue
            first = tables[0]
            rows = [[n] + r for n, t in zip(nums, tables) for r in t.rows]
            out.append((base, Table(base, ["Cycle"] + first.columns, ["#"] + first.units, rows)))
        return out


class DtaError(ValueError):
    pass


def _label(s: str) -> str:
    return s.replace("&", "").strip()


def _number(s: str):
    s = s.strip()
    if not s:
        return ""
    try:
        return float(s)
    except ValueError:
        pass
    if re.fullmatch(r"[+-]?(?:\d+,\d*|\d*,\d+)(?:[eE][-+]?\d+)?", s):   # a decimal comma (a Windows locale)
        try:
            return float(s.replace(",", "."))
        except ValueError:
            pass
    return s


def _int_if_whole(v):
    if isinstance(v, float) and v.is_integer() and abs(v) < 1e15:
        return int(v)
    return v


def decode(data: bytes) -> str:
    if data[:2] in (b"\xff\xfe", b"\xfe\xff"):
        return data.decode("utf-16")
    for enc in ("utf-8-sig", "cp1252"):
        try:
            return data.decode(enc)
        except UnicodeDecodeError:
            continue
    return data.decode("latin-1")


_NUMERIC = {"QUANT", "IQUANT", "POTEN", "SELECTOR", "TWOPARAM", "VARIABLEANDUNITS", "MULTIPARAM", "TOGGLE"}


def _setting(name: str, kind: str, fields: list) -> Setting:
    """name, type, then the type's fields; the label is the last field except where noted. Text types (LABEL,
    PSTAT, ...) keep their text as it is (serial 00000 stays 00000)."""
    if not fields:
        return Setting(name, kind, [], "")
    num = (lambda v: _int_if_whole(_number(v))) if kind in _NUMERIC else (lambda v: v)
    if kind == "TWOPARAM":       # on/off, value 1, value 2, label, label of value 1, label of value 2
        return Setting(name, kind, [num(v) if j < 3 else v for j, v in enumerate(fields)],
                       _label(fields[3]) if len(fields) > 3 else "")
    if kind == "MULTIPARAM":     # choice, value, label, the choice in words, unit
        return Setting(name, kind, [num(v) if j < 2 else _label(v) for j, v in enumerate(fields)],
                       _label(fields[2]) if len(fields) > 2 else "")
    if len(fields) == 1:
        return Setting(name, kind, [num(fields[0])], "")
    return Setting(name, kind, [num(v) for v in fields[:-1]], _label(fields[-1]))


def read(path: str) -> DtaFile:
    with open(path, "rb") as f:
        return parse(decode(f.read()), path)


def parse(text: str, path: str = "") -> DtaFile:
    lines = text.splitlines()
    while lines and not lines[0].strip():
        lines.pop(0)
    if not lines:
        raise DtaError("the file is empty")
    out = DtaFile(path)
    first = lines[0].split("\t")
    if first[0].strip() not in ("EXPLAIN",) and len(first) > 1:
        raise DtaError("not a Gamry data file")
    i = 1
    n = len(lines)
    while i < n:
        line = lines[i]
        if not line.strip():
            i += 1
            continue
        parts = line.split("\t")
        if parts[0] == "":          # a stray data line outside a table: skip it
            i += 1
            continue
        name = parts[0].strip()
        kind = parts[1].strip() if len(parts) > 1 else ""
        if name == "TAG":
            out.experiment = kind
            i += 1
            continue
        if kind == "NOTES":
            c = _number(parts[2]) if len(parts) > 2 else 0
            count = max(0, int(c)) if isinstance(c, (int, float)) else 0
            k = i + 1
            notes = []
            while k < n and len(notes) < count and lines[k].startswith("\t"):
                notes.append(lines[k][1:])
                k += 1
            text = "\n".join(notes).strip()
            if name == "NOTES" or not out.notes:
                out.notes = text
            out.settings.append(Setting(name, kind, [text], _label(parts[3]) if len(parts) > 3 else "Notes"))
            i = k
            continue
        if kind == "TABLE":
            i += 1
            cols = lines[i].split("\t")[1:] if i < n and lines[i].startswith("\t") else []
            i += 1 if cols else 0
            units = []
            if i < n and lines[i].startswith("\t"):
                cand = lines[i].split("\t")[1:]
                filled = [c for c in cand if c.strip()]
                # the units line: text only (#, s, Hz, V vs. Ref., °); a data row always holds numbers
                if filled and not any(isinstance(_number(c), (int, float)) for c in filled):
                    units = cand
                    i += 1
            t = Table(name, [c.strip() for c in cols], [u.strip() for u in units])
            while i < n:
                if lines[i].startswith("\t"):
                    t.rows.append([_int_if_whole(_number(v)) for v in lines[i].split("\t")[1:]])
                    i += 1
                elif not lines[i].strip() and i + 1 < n and lines[i + 1].startswith("\t"):
                    i += 1   # a blank line inside the table
                else:
                    break
            out.tables.append(t)
            continue
        if name == "EXPERIMENTABORTED":
            out.aborted = len(parts) > 2 and parts[2].strip().upper() == "T"
        fields = [f.strip() for f in parts[2:]]
        out.settings.append(_setting(name, kind, fields))
        i += 1
    if not out.experiment:
        out.experiment = first[0].strip() if first[0].strip() != "EXPLAIN" else ""
    return out


def is_dta(path: str) -> bool:
    return os.path.splitext(path)[1].lower() == ".dta"
