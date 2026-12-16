"""Write a read data file as an Excel workbook (.xlsx) or as CSV files.

Excel: one workbook per data file: a sheet "Settings" (experiment, title, date, notes, every setting) and one sheet
per data table (EIS: OCVCURVE, ZCURVE; CV: CURVE with a Cycle column), column titles with units, numbers as numbers.
Written with the standard library only (Office Open XML: a zip of a few XML files), sheet by sheet, so that large
files need little memory. A table longer than Excel's 1 048 576 rows continues on further sheets.

CSV: one file per table (<name>_<TABLE>.csv) and <name>_settings.csv, UTF-8 with a byte-order mark (so that Excel
shows units such as ° correctly). Two styles: "standard" (comma between values, decimal point) and "excel-comma"
(semicolon between values, decimal comma: what Excel set to Swedish and most European languages opens directly).

Files are written under a temporary name and renamed when complete, so a failed write leaves no half file.
"""
from __future__ import annotations

import csv
import os
import re
import zipfile
from xml.sax.saxutils import escape

from . import __version__
from .dta import DtaFile

MAX_ROWS = 1_048_576          # Excel's rows per sheet
MAX_TEXT = 32_767             # Excel's characters per cell


def _flag(v) -> bool:
    return str(v).strip().upper() == "T"


def describe(s) -> tuple:
    """A setting as (value, description) for people: potentials say vs. Eoc or vs. Eref, switches say on/off."""
    v = s.values
    if s.kind == "POTEN" and len(v) >= 2:   # value, T = vs. open circuit / F = vs. reference
        return v[0], f"{s.label}, vs. {'Eoc' if _flag(v[1]) else 'Eref'}"
    if s.kind == "TOGGLE" and v:
        return ("on" if _flag(v[0]) else "off"), s.label
    if s.kind == "TWOPARAM" and len(v) >= 6:   # on/off, value 1, value 2, label, label 1, label 2
        if not _flag(v[0]):
            return "off", s.label
        return f"{str(v[4]).replace('&', '')} = {v[1]}; {str(v[5]).replace('&', '')} = {v[2]}", s.label
    if s.kind == "VARIABLEANDUNITS" and len(v) >= 4:   # value, unit, value as entered, unit as entered
        return f"{v[0]} {v[1]} ({v[2]} {v[3]})", s.label
    if s.kind == "MULTIPARAM" and len(v) >= 5:   # choice, value, label, the choice in words, unit
        if str(v[3]).strip().lower() == "none":
            return "none", s.label
        return f"{v[3]}: {v[1]} {v[4]}".strip(), s.label
    if len(v) == 1:
        return v[0], s.label
    return " ".join(str(x) for x in v), s.label


def settings_rows(d: DtaFile) -> list:
    rows = [["Experiment", d.experiment, ""], ["Title", d.title, ""], ["Date", d.date, ""], ["Time", d.time, ""]]
    if d.notes:
        rows.append(["Notes", d.notes, ""])
    if d.aborted:
        rows.append(["Aborted", "yes", "the experiment was stopped before the end"])
    rows.append(["File", os.path.basename(d.path), ""])
    rows.append([])
    rows.append(["Setting", "Value", "Description"])
    main_notes = True
    for s in d.settings:
        if s.name in ("TITLE", "DATE", "TIME"):
            continue
        if s.kind == "NOTES" and main_notes and (s.values[:1] == [d.notes]):
            main_notes = False   # (shown above)
            continue
        value, label = describe(s)
        rows.append([s.name, value, label])
    return rows


def _replace(tmp: str, path: str) -> None:
    try:
        os.replace(tmp, path)
    except OSError:
        try:
            os.remove(tmp)
        except OSError:
            pass
        raise


# ---------------------------------------------------------------- names

def _safe(name: str) -> str:
    return re.sub(r"[^\w.-]+", "_", name).strip("_") or "table"


def table_files(d: DtaFile) -> list:
    """[(table name used in file names, Table)], unique (case-insensitively) and never "settings"."""
    used, out = {"settings"}, []
    for name, t in d.table_groups():
        s, k = _safe(name), 2
        base = s
        while s.lower() in used:
            s = f"{base}_{k}"
            k += 1
        used.add(s.lower())
        out.append((s, t))
    return out


def csv_paths(d: DtaFile, out_dir: str, base: str) -> list:
    return [os.path.join(out_dir, f"{base}_{n}.csv") for n, _ in table_files(d)] + \
        [os.path.join(out_dir, f"{base}_settings.csv")]


def xlsx_path(out_dir: str, base: str) -> str:
    return os.path.join(out_dir, base + ".xlsx")


# ---------------------------------------------------------------- CSV

CSV_STYLES = ("standard", "excel-comma")


def _csv_value(v, comma: bool):
    if isinstance(v, float):
        t = repr(v)
        return t.replace(".", ",") if comma else t
    return v


def write_csv(d: DtaFile, out_dir: str, base: str, style: str = "standard", skip=()) -> list:
    """Writes <base>_<TABLE>.csv per table and <base>_settings.csv (except the paths in skip); returns the paths."""
    comma = style == "excel-comma"
    written = []

    def save(path, rows):
        if path in skip:
            return
        tmp = path + ".part"
        try:
            with open(tmp, "w", newline="", encoding="utf-8-sig") as f:
                w = csv.writer(f, delimiter=";" if comma else ",")
                for r in rows:
                    w.writerow([_csv_value(v, comma) for v in r])
        except OSError:
            try:
                os.remove(tmp)
            except OSError:
                pass
            raise
        _replace(tmp, path)
        written.append(path)

    paths = csv_paths(d, out_dir, base)
    for (name, t), path in zip(table_files(d), paths):
        save(path, [t.header()] + t.rows)
    save(paths[-1], settings_rows(d))
    return written


# ---------------------------------------------------------------- Excel

_RESERVED = {"history"}


def _sheet_name(name: str, used: set) -> str:
    s = re.sub(r"[\[\]:*?/\\]", "_", name).strip("'")[:31] or "Data"
    if s.lower() in _RESERVED:
        s = s + "_"
    base, k = s, 2
    while s.lower() in used:
        suffix = f" ({k})"
        s = base[: 31 - len(suffix)] + suffix
        k += 1
    used.add(s.lower())
    return s


def _xml_text(text: str) -> str:
    """Cell text for OOXML: literal _xHHHH_ protected, characters XML cannot hold written as _xHHHH_."""
    text = re.sub(r"_(x[0-9A-Fa-f]{4}_)", r"_x005F_\1", text)
    text = re.sub("[\x00-\x08\x0b\x0c\x0e-\x1f￾￿]", lambda m: f"_x{ord(m.group()):04X}_", text)
    return escape(text)


def _col(i: int) -> str:
    s = ""
    i += 1
    while i:
        i, r = divmod(i - 1, 26)
        s = chr(65 + r) + s
    return s


def _cell(ref: str, v, bold: bool) -> str:
    style = ' s="1"' if bold else ""
    if isinstance(v, bool):
        v = "yes" if v else "no"
    if isinstance(v, (int, float)):
        if v != v or v in (float("inf"), float("-inf")):   # NaN, inf: as text
            return f'<c r="{ref}" t="inlineStr"{style}><is><t>{v}</t></is></c>'
        return f'<c r="{ref}"{style}><v>{repr(v) if isinstance(v, float) else v}</v></c>'
    text = str(v)
    if text == "":
        return ""
    if len(text) > MAX_TEXT:
        text = text[: MAX_TEXT - 20] + " … (cut: too long)"
    space = ' xml:space="preserve"' if text != text.strip() or "\n" in text else ""
    return f'<c r="{ref}" t="inlineStr"{style}><is><t{space}>{_xml_text(text)}</t></is></c>'


def _write_sheet(f, rows, header_bold: bool) -> None:
    f.write(b'<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
            b'<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">')
    if header_bold and rows:   # keep the column titles in view
        f.write(b'<sheetViews><sheetView workbookViewId="0"><pane ySplit="1" topLeftCell="A2" activePane="bottomLeft" '
                b'state="frozen"/></sheetView></sheetViews>')
    widths = {}
    for r in rows[:200]:
        for j, v in enumerate(r):
            widths[j] = max(widths.get(j, 0), min(60, len(str(v)) if not isinstance(v, float) else 12))
    if widths:
        f.write(b"<cols>" + "".join(f'<col min="{j + 1}" max="{j + 1}" width="{max(8, widths[j] + 2)}" customWidth="1"/>'
                                     for j in sorted(widths)).encode() + b"</cols>")
    f.write(b"<sheetData>")
    buf = []
    for i, r in enumerate(rows):
        bold_row = (header_bold and i == 0) or (not header_bold and r[:1] == ["Setting"])
        cells = "".join(_cell(f"{_col(j)}{i + 1}", v, bold_row or (not header_bold and j == 0 and v != ""))
                        for j, v in enumerate(r))
        buf.append(f'<row r="{i + 1}">{cells}</row>')
        if len(buf) >= 2000:
            f.write("".join(buf).encode("utf-8"))
            buf = []
    f.write("".join(buf).encode("utf-8"))
    f.write(b"</sheetData></worksheet>")


def xlsx_sheets(d: DtaFile) -> list:
    """[(sheet name, rows, header row bold)]: Settings, then each table (split where longer than Excel allows)."""
    sheets = [("Settings", settings_rows(d), False)]
    used = {"settings"}
    for name, t in d.table_groups():
        per = MAX_ROWS - 1
        parts = [t.rows[k:k + per] for k in range(0, len(t.rows), per)] or [[]]
        for part in parts:
            sheets.append((_sheet_name(name, used), [t.header()] + part, True))
    return sheets


def write_xlsx(d: DtaFile, path: str) -> str:
    write_workbook(path, xlsx_sheets(d))
    return path


def write_workbook(path: str, sheets: list) -> None:
    """sheets: [(name, rows, header_row_bold)]; rows are lists of str/int/float."""
    n = len(sheets)
    ct = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
          '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
          '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
          '<Default Extension="xml" ContentType="application/xml"/>'
          '<Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>'
          '<Override PartName="/xl/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml"/>'
          '<Override PartName="/docProps/app.xml" ContentType="application/vnd.openxmlformats-officedocument.extended-properties+xml"/>'
          + "".join(f'<Override PartName="/xl/worksheets/sheet{i + 1}.xml" '
                    'ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>' for i in range(n))
          + "</Types>")
    rels = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
            '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
            '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="xl/workbook.xml"/>'
            '<Relationship Id="rId2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties" Target="docProps/app.xml"/>'
            "</Relationships>")
    app = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
           '<Properties xmlns="http://schemas.openxmlformats.org/officeDocument/2006/extended-properties">'
           f"<Application>LibreEchem {escape(__version__)}</Application></Properties>")
    wb = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
          '<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" '
          'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
          '<bookViews><workbookView/></bookViews><sheets>'
          + "".join(f'<sheet name="{escape(s[0], {chr(34): "&quot;"})}" sheetId="{i + 1}" r:id="rId{i + 1}"/>'
                    for i, s in enumerate(sheets))
          + "</sheets></workbook>")
    wbrels = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
              '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
              + "".join(f'<Relationship Id="rId{i + 1}" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" '
                        f'Target="worksheets/sheet{i + 1}.xml"/>' for i in range(n))
              + f'<Relationship Id="rId{n + 1}" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/>'
              "</Relationships>")
    styles = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
              '<styleSheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">'
              '<fonts count="2"><font><sz val="11"/><name val="Calibri"/></font>'
              '<font><b/><sz val="11"/><name val="Calibri"/></font></fonts>'
              '<fills count="2"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill></fills>'
              '<borders count="1"><border><left/><right/><top/><bottom/><diagonal/></border></borders>'
              '<cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>'
              '<cellXfs count="2"><xf numFmtId="0" fontId="0" fillId="0" borderId="0" xfId="0"/>'
              '<xf numFmtId="0" fontId="1" fillId="0" borderId="0" xfId="0" applyFont="1"/></cellXfs>'
              '<cellStyles count="1"><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles>'
              "</styleSheet>")
    tmp = path + ".part"
    try:
        with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, allowZip64=True) as z:
            z.writestr("[Content_Types].xml", ct)
            z.writestr("_rels/.rels", rels)
            z.writestr("docProps/app.xml", app)
            z.writestr("xl/workbook.xml", wb)
            z.writestr("xl/_rels/workbook.xml.rels", wbrels)
            z.writestr("xl/styles.xml", styles)
            for i, (name, rows, bold) in enumerate(sheets):
                with z.open(f"xl/worksheets/sheet{i + 1}.xml", "w", force_zip64=True) as f:
                    _write_sheet(f, rows, bold)
    except BaseException:
        try:
            os.remove(tmp)
        except OSError:
            pass
        raise
    _replace(tmp, path)
