"""Reading Gamry .DTA files and writing Excel/CSV. Public samples in tests/data (see its README); the lab's own
files when LIBREECHEM_DTA_DIR points at them (private, never in the repository)."""
import csv
import os
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from libreechem import convert, dta, export  # noqa: E402

DATA = os.path.join(os.path.dirname(__file__), "data")


class TestRead(unittest.TestCase):
    def test_eis(self):
        d = dta.read(os.path.join(DATA, "eispot_data.dta"))
        self.assertEqual(d.experiment, "EISPOT")
        self.assertEqual(d.title, "Potentiostatic EIS")
        self.assertEqual([n for n, _ in d.table_groups()], ["ZCURVE"])
        t = d.tables[0]
        self.assertEqual(t.header()[2:5], ["Freq (Hz)", "Zreal (ohm)", "Zimag (ohm)"])
        self.assertEqual(t.header()[7], "Zphz (°)")
        self.assertEqual(len(t.rows), 10)
        self.assertAlmostEqual(t.rows[0][3], 224.6075)
        self.assertEqual(d.setting("VAC").values, [10])
        self.assertFalse(d.aborted)

    def test_aborted(self):
        d = dta.read(os.path.join(DATA, "eispot_data_curveaborted.dta"))
        self.assertTrue(d.aborted)
        self.assertEqual(len(d.tables[0].rows), 5)

    def test_cv_cycles_joined(self):
        d = dta.read(os.path.join(DATA, "cv_data.dta"))
        self.assertEqual(len(d.tables), 5)
        (name, t), = d.table_groups()
        self.assertEqual(name, "CURVE")
        self.assertEqual(t.columns[0], "Cycle")
        self.assertEqual(len(t.rows), 50)
        self.assertEqual({r[0] for r in t.rows}, {1, 2, 3, 4, 5})
        self.assertEqual(d.notes, "test-notes-data")

    def test_single_numbered_table_keeps_its_name(self):
        d = dta.read(os.path.join(DATA, "ocvcurve_data.dta"))
        self.assertEqual([n for n, _ in d.table_groups()], ["OCVCURVE", "CURVE1"])

    def test_no_explain_line_and_crlf(self):
        d = dta.read(os.path.join(DATA, "vfp600_data.dta"))
        self.assertEqual(d.experiment, "VFP600")
        self.assertEqual(d.tables[0].header(), ["Voltage (V)", "Current (A)"])

    def test_incomplete_file(self):
        self.assertEqual(dta.read(os.path.join(DATA, "cv_data_incompleteheader.dta")).tables, [])

    def test_empty_and_foreign(self):
        self.assertRaises(dta.DtaError, dta.parse, "")
        self.assertRaises(dta.DtaError, dta.parse, "a\tb\tc\n1\t2\t3\n")

    def test_decimal_comma_and_cp1252(self):
        text = "EXPLAIN\r\nTAG\tCV\r\nCURVE\tTABLE\r\n\tPt\tVf\tZphz\r\n\t#\tV\t\xb0\r\n\t0\t0,5\t-1,25E-003\r\n"
        d = dta.parse(dta.decode(text.encode("cp1252")))
        self.assertEqual(d.tables[0].rows[0], [0, 0.5, -0.00125])
        self.assertEqual(d.tables[0].header()[2], "Zphz (°)")

    def test_settings_in_words(self):
        d = dta.read(os.path.join(DATA, "cv_data.dta"))
        rows = {r[0]: r for r in export.settings_rows(d) if r}
        self.assertEqual(rows["VLIMIT1"][1:], [0.1, "Scan Limit 1 (V), vs. Eref"])
        self.assertEqual(rows["CHECKTOGGLE"][1], "off")
        self.assertEqual(rows["CHECK2PARAM"][1], "Time(s) = 300; E(V) = 0.5")
        self.assertEqual(rows["CONDIT"][1], "off")


class TestWrite(unittest.TestCase):
    def test_every_sample(self):
        with tempfile.TemporaryDirectory() as out:
            for f in sorted(os.listdir(DATA)):
                if not dta.is_dta(f):
                    continue
                r = convert.convert_file(os.path.join(DATA, f), out, xlsx=True, csv=True)
                if f == "cv_data_incompleteheader.dta":
                    self.assertTrue(r.error)
                    continue
                self.assertFalse(r.error, f)
                for p in r.written:
                    self.assertTrue(os.path.getsize(p) > 0, p)
                with zipfile.ZipFile(os.path.join(out, f[:-4] + ".xlsx")) as z:
                    self.assertIsNone(z.testzip())
                    self.assertIn("xl/worksheets/sheet2.xml", z.namelist())

    def test_csv_values(self):
        with tempfile.TemporaryDirectory() as out:
            convert.convert_file(os.path.join(DATA, "eispot_data.dta"), out, xlsx=False, csv=True)
            with open(os.path.join(out, "eispot_data_ZCURVE.csv"), encoding="utf-8-sig", newline="") as f:
                rows = list(csv.reader(f))
            self.assertEqual(rows[0][2], "Freq (Hz)")
            self.assertEqual(float(rows[1][3]), 224.6075)
            self.assertEqual(len(rows), 11)

    def test_existing_files_kept(self):
        with tempfile.TemporaryDirectory() as out:
            src = os.path.join(DATA, "eispot_data.dta")
            self.assertTrue(convert.convert_file(src, out).written)
            r = convert.convert_file(src, out)
            self.assertEqual((r.written, len(r.skipped)), ([], 1))
            self.assertTrue(convert.convert_file(src, out, overwrite=True).written)

    def test_xlsx_opens(self):
        try:
            import openpyxl
        except ImportError:
            self.skipTest("openpyxl not installed")
        with tempfile.TemporaryDirectory() as out:
            convert.convert_file(os.path.join(DATA, "cv_data.dta"), out)
            wb = openpyxl.load_workbook(os.path.join(out, "cv_data.xlsx"))
            self.assertEqual(wb.sheetnames, ["Settings", "CURVE"])
            ws = wb["CURVE"]
            self.assertEqual(ws["A1"].value, "Cycle")
            self.assertEqual(ws.max_row, 51)
            self.assertAlmostEqual(ws["E2"].value, 7.80498e-09)


class TestReview(unittest.TestCase):
    def test_label_text_kept(self):
        d = dta.read(os.path.join(DATA, "chronoa_de_data.dta"))
        self.assertEqual(d.setting("PSTATSERIALNO").values, ["00000"])
        self.assertEqual(d.setting("INSTRUMENTVERSION").values, ["0,00"])

    def test_multi_fields_in_words(self):
        d = dta.read(os.path.join(DATA, "ccd_data.dta"))
        rows = {r[0]: r for r in export.settings_rows(d) if r}
        self.assertEqual(rows["MAXCHARGETIME"][1:], ["7200 s (2 hour(s))", "Max Charge Time"])
        self.assertEqual(rows["CHARGESTOPAT1"][1:], ["Voltage > Limit: 1.3 V", "Stop At 1"])
        self.assertEqual(rows["CHARGESTOPAT2"][1], "none")

    def test_units_must_match_to_join(self):
        text = ("EXPLAIN\nTAG\tCV\nCURVE1\tTABLE\n\tPt\tVf\n\t#\tV\n\t0\t1\n"
                "CURVE2\tTABLE\n\tPt\tVf\n\t#\tmV\n\t1\t1000\n")
        self.assertEqual([n for n, _ in dta.parse(text).table_groups()], ["CURVE1", "CURVE2"])

    def test_no_units_line_keeps_first_row(self):
        text = "EXPLAIN\nTAG\tCV\nCURVE\tTABLE\n\tPt\tVf\tOver\n\t0\t0.5\t....a\n\t1\t0.6\t.....\n"
        t = dta.parse(text).tables[0]
        self.assertEqual(t.units, [])
        self.assertEqual(len(t.rows), 2)

    def test_blank_line_inside_table(self):
        text = "EXPLAIN\nTAG\tCV\nCURVE\tTABLE\n\tPt\tVf\n\t#\tV\n\t0\t1\n\n\t1\t2\n"
        self.assertEqual(len(dta.parse(text).tables[0].rows), 2)

    def test_bad_notes_count(self):
        d = dta.parse("EXPLAIN\nTAG\tCV\nNOTES\tNOTES\t-3\tNotes\nCURVE\tTABLE\n\tPt\n\t#\n\t0\n")
        self.assertEqual(len(d.tables[0].rows), 1)

    def test_utf16(self):
        text = "EXPLAIN\r\nTAG\tCV\r\nCURVE\tTABLE\r\n\tPt\tZphz\r\n\t#\t°\r\n\t0\t-1.5\r\n"
        d = dta.parse(dta.decode(text.encode("utf-16")))
        self.assertEqual(d.tables[0].rows, [[0, -1.5]])

    def test_same_names_from_two_folders(self):
        with tempfile.TemporaryDirectory() as src, tempfile.TemporaryDirectory() as out:
            with open(os.path.join(DATA, "eispot_data.dta"), "rb") as f:
                data = f.read()
            for day in ("day1", "day2"):
                os.mkdir(os.path.join(src, day))
                with open(os.path.join(src, day, "EIS.DTA"), "wb") as f:
                    f.write(data)
            files = convert.expand([src])
            where = convert.plan(files, out)
            self.assertEqual(sorted(b for _, b in where.values()), ["EIS", "day2_EIS"])
            for f in files:
                folder, base = where[f]
                self.assertTrue(convert.convert_file(f, folder, base=base).written)
            self.assertEqual(sorted(os.listdir(out)), ["EIS.xlsx", "day2_EIS.xlsx"])
            # beside each file: no change of name
            self.assertEqual({b for _, b in convert.plan(files, None).values()}, {"EIS"})

    def test_csv_swedish_excel(self):
        with tempfile.TemporaryDirectory() as out:
            convert.convert_file(os.path.join(DATA, "eispot_data.dta"), out, xlsx=False, csv=True,
                                 csv_style="excel-comma")
            with open(os.path.join(out, "eispot_data_ZCURVE.csv"), encoding="utf-8-sig", newline="") as f:
                rows = list(csv.reader(f, delimiter=";"))
            self.assertEqual(rows[1][3], "224,6075")
            self.assertEqual(rows[0][2], "Freq (Hz)")

    def test_csv_kept_one_by_one(self):
        with tempfile.TemporaryDirectory() as out:
            src = os.path.join(DATA, "eispot_data.dta")
            convert.convert_file(src, out, xlsx=False, csv=True)
            os.remove(os.path.join(out, "eispot_data_ZCURVE.csv"))
            r = convert.convert_file(src, out, xlsx=False, csv=True)
            self.assertEqual([os.path.basename(p) for p in r.written], ["eispot_data_ZCURVE.csv"])
            self.assertEqual([os.path.basename(p) for p in r.skipped], ["eispot_data_settings.csv"])

    def test_workbook_view_and_names(self):
        used = {"settings"}
        self.assertEqual(export._sheet_name("History", used), "History_")
        self.assertEqual(export._sheet_name("'x'", used), "x")
        self.assertEqual(export._xml_text("a_x0041_b\x01"), "a_x005F_x0041_b_x0001_")
        with tempfile.TemporaryDirectory() as out:
            convert.convert_file(os.path.join(DATA, "cv_data.dta"), out)
            with zipfile.ZipFile(os.path.join(out, "cv_data.xlsx")) as z:
                self.assertIn(b"<bookViews>", z.read("xl/workbook.xml"))
                self.assertFalse([n for n in os.listdir(out) if n.endswith(".part")])


@unittest.skipUnless(os.environ.get("LIBREECHEM_DTA_DIR"), "LIBREECHEM_DTA_DIR not set (the lab's own files)")
class TestLabFiles(unittest.TestCase):
    def test_all(self):
        d = os.environ["LIBREECHEM_DTA_DIR"]
        files = convert.expand([d])
        self.assertTrue(files)
        with tempfile.TemporaryDirectory() as out:
            failed = []
            for f in files:
                if os.path.getsize(f) == 0:
                    continue
                r = convert.convert_file(f, out, xlsx=True, csv=True, overwrite=True)
                if r.error:
                    failed.append((os.path.basename(f), r.error))
            self.assertEqual(failed, [])


if __name__ == "__main__":
    unittest.main()
