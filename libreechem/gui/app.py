"""The window: a list of Gamry data files, where to put the converted files, Excel and/or CSV, Convert."""
from __future__ import annotations

import os
import queue
import subprocess
import sys
import threading
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from .. import __version__, convert, dta, export

SETTINGS = os.path.join(os.path.expanduser("~"), ".libreechem")


def _load() -> dict:
    out = {}
    try:
        with open(SETTINGS, encoding="utf-8") as f:
            for line in f:
                k, _, v = line.rstrip("\n").partition("=")
                out[k] = v
    except OSError:
        pass
    return out


def _save(d: dict) -> None:
    try:
        with open(SETTINGS, "w", encoding="utf-8") as f:
            for k, v in d.items():
                f.write(f"{k}={v}\n")
    except OSError:
        pass


def open_folder(path: str) -> None:
    try:
        if sys.platform.startswith("win"):
            os.startfile(path)   # noqa: S606 (a folder the user chose)
        elif sys.platform == "darwin":
            subprocess.Popen(["open", path])
        else:
            subprocess.Popen(["xdg-open", path])
    except OSError:
        pass


class App:
    def __init__(self, root: tk.Tk):
        self.root = root
        self.cfg = _load()
        self.files: list = []
        self.tables: list = []           # per file: its CSV table names, None if it cannot be converted
        self.busy = False
        self.events: queue.Queue = queue.Queue()   # from the converting thread to the window
        self.stop = threading.Event()
        self.closing = False
        root.title("LibreEchem")
        root.minsize(760, 420)
        root.geometry(self.cfg.get("geometry", "900x520"))
        try:
            icon = tk.PhotoImage(file=os.path.join(os.path.dirname(__file__), "icon.png"))
            root.iconphoto(True, icon)
            self._icon = icon   # (kept: Tk forgets an image nobody holds)
        except tk.TclError:
            pass

        menu = tk.Menu(root)
        fm = tk.Menu(menu, tearoff=False)
        fm.add_command(label="Add files…", accelerator="Ctrl+O", command=self.add_files)
        fm.add_command(label="Add folder…", command=self.add_folder)
        fm.add_separator()
        fm.add_command(label="Quit", accelerator="Ctrl+Q", command=self.quit)
        menu.add_cascade(label="File", menu=fm)
        hm = tk.Menu(menu, tearoff=False)
        hm.add_command(label="About LibreEchem", command=self.about)
        menu.add_cascade(label="Help", menu=hm)
        root.config(menu=menu)
        root.bind_all("<Control-o>", lambda e: self.add_files())
        root.bind_all("<Control-q>", lambda e: self.quit())

        outer = ttk.Frame(root, padding=10)
        outer.pack(fill="both", expand=True)

        # files
        top = ttk.Frame(outer)
        top.pack(fill="x")
        ttk.Label(top, text="Gamry data files (.DTA)", font=("TkDefaultFont", 10, "bold")).pack(side="left")
        self.clear_btn = ttk.Button(top, text="Clear list", command=self.clear)
        self.clear_btn.pack(side="right")
        self.add_folder_btn = ttk.Button(top, text="Add folder…", command=self.add_folder)
        self.add_folder_btn.pack(side="right", padx=(0, 6))
        self.add_files_btn = ttk.Button(top, text="Add files…", command=self.add_files)
        self.add_files_btn.pack(side="right", padx=(0, 6))

        cols = ("experiment", "date", "points", "status")
        box = ttk.Frame(outer)
        box.pack(fill="both", expand=True, pady=(6, 8))
        self.tree = ttk.Treeview(box, columns=cols, show="tree headings", selectmode="extended")
        self.tree.heading("#0", text="File")
        self.tree.heading("experiment", text="Experiment")
        self.tree.heading("date", text="Date")
        self.tree.heading("points", text="Points")
        self.tree.heading("status", text="Result")
        self.tree.column("#0", width=260)
        self.tree.column("experiment", width=150)
        self.tree.column("date", width=140)
        self.tree.column("points", width=70, anchor="e")
        self.tree.column("status", width=220)
        sb = ttk.Scrollbar(box, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=sb.set)
        self.tree.pack(side="left", fill="both", expand=True)
        sb.pack(side="right", fill="y")
        self.tree.bind("<Delete>", lambda e: self.remove_selected())
        self.empty = ttk.Label(self.tree, text="Add files or a folder to start (File ▸ Add files…).", foreground="#666")
        self.empty.place(relx=0.5, rely=0.5, anchor="center")

        # where and what
        opts = ttk.Frame(outer)
        opts.pack(fill="x")
        ttk.Label(opts, text="Save to").grid(row=0, column=0, sticky="w", padx=(0, 8))
        self.where = tk.StringVar(value=self.cfg.get("where", "beside"))
        self.r_beside = ttk.Radiobutton(opts, text="the folder of each file", value="beside", variable=self.where,
                                        command=self.update_state)
        self.r_beside.grid(row=0, column=1, sticky="w")
        self.r_folder = ttk.Radiobutton(opts, text="this folder:", value="folder", variable=self.where,
                                        command=self.update_state)
        self.r_folder.grid(row=0, column=2, sticky="w", padx=(12, 4))
        self.folder = tk.StringVar(value=self.cfg.get("folder", ""))
        self.folder.trace_add("write", lambda *a: self.update_state())
        self.folder_entry = ttk.Entry(opts, textvariable=self.folder, width=40)
        self.folder_entry.grid(row=0, column=3, sticky="ew")
        self.folder_btn = ttk.Button(opts, text="Choose…", command=self.choose_folder)
        self.folder_btn.grid(row=0, column=4, padx=(6, 0))
        opts.columnconfigure(3, weight=1)
        ttk.Label(opts, text="As").grid(row=1, column=0, sticky="w", pady=(8, 0))
        self.xlsx = tk.BooleanVar(value=self.cfg.get("xlsx", "1") == "1")
        self.csv = tk.BooleanVar(value=self.cfg.get("csv", "0") == "1")
        self.c_xlsx = ttk.Checkbutton(opts, text="Excel (.xlsx)", variable=self.xlsx, command=self.update_state)
        self.c_xlsx.grid(row=1, column=1, sticky="w", pady=(8, 0))
        self.c_csv = ttk.Checkbutton(opts, text="CSV (one file per table):", variable=self.csv, command=self.update_state)
        self.c_csv.grid(row=1, column=2, sticky="w", padx=(12, 4), pady=(8, 0))
        self.styles = {"comma, decimal point": "standard", "semicolon, decimal comma (Excel in Swedish)": "excel-comma"}
        self.csv_style = tk.StringVar(value=next((k for k, v in self.styles.items() if v == self.cfg.get("csvstyle")),
                                                 "semicolon, decimal comma (Excel in Swedish)"))
        self.style_box = ttk.Combobox(opts, textvariable=self.csv_style, values=list(self.styles), state="readonly", width=40)
        self.style_box.grid(row=1, column=3, sticky="w", pady=(8, 0))

        bottom = ttk.Frame(outer)
        bottom.pack(fill="x", pady=(10, 0))
        self.progress = ttk.Progressbar(bottom, mode="determinate")
        self.progress.pack(side="left", fill="x", expand=True, padx=(0, 10))
        self.open_btn = ttk.Button(bottom, text="Open folder", command=self.open_output)
        self.open_btn.pack(side="right", padx=(6, 0))
        self.go = ttk.Button(bottom, text="Convert", command=self.start)
        self.go.pack(side="right")

        self.status = tk.StringVar(value="Add Gamry data files to convert them.")
        ttk.Label(root, textvariable=self.status, relief="sunken", anchor="w", padding=(6, 2)).pack(fill="x", side="bottom")
        root.protocol("WM_DELETE_WINDOW", self.quit)
        self.last_out = ""
        self.update_state()

    # ------------------------------------------------------------ list
    def add_paths(self, paths) -> None:
        known = {os.path.abspath(p) for p in self.files}
        new = [p for p in convert.expand(paths) if os.path.abspath(p) not in known]
        for p in new:
            exp, date, pts, names = "", "", "", None
            try:
                d = dta.read(p)
                exp, date = d.title or d.experiment, f"{d.date} {d.time}".strip()
                pts = str(sum(len(t.rows) for _, t in d.table_groups()))
                status = "" if d.tables else "no data in the file"
                names = [n for n, _ in export.table_files(d)] if d.tables else None
            except (OSError, dta.DtaError, ValueError, UnicodeError) as e:
                status = str(e) or type(e).__name__
            self.files.append(p)
            self.tables.append(names)
            self.tree.insert("", "end", iid=str(len(self.files) - 1), text=self._shown(p),
                             values=(exp, date, pts, status))
        self._relabel()
        if new:
            self.status.set(f"{len(self.files)} file(s) in the list.")
        elif paths:
            self.status.set("No new Gamry data files there.")
        self.update_state()

    def _shown(self, p: str) -> str:
        """The file's name, with its folder when another file in the list has the same name."""
        return os.path.basename(p)

    def _relabel(self) -> None:
        names = [os.path.basename(p).lower() for p in self.files]
        for i, p in enumerate(self.files):
            dup = names.count(os.path.basename(p).lower()) > 1
            text = os.path.join(os.path.basename(os.path.dirname(os.path.abspath(p))), os.path.basename(p)) if dup \
                else os.path.basename(p)
            self.tree.item(str(i), text=text)

    def add_files(self) -> None:
        if self.busy:
            return
        p = filedialog.askopenfilenames(parent=self.root, title="Add Gamry data files",
                                        initialdir=self.cfg.get("lastdir") or os.path.expanduser("~"),
                                        filetypes=[("Gamry data files", "*.DTA *.dta"), ("All files", "*")])
        if p:
            self.cfg["lastdir"] = os.path.dirname(p[0])
            self.add_paths(list(p))

    def add_folder(self) -> None:
        if self.busy:
            return
        p = filedialog.askdirectory(parent=self.root, title="Add every Gamry data file in a folder",
                                    initialdir=self.cfg.get("lastdir") or os.path.expanduser("~"))
        if p:
            self.cfg["lastdir"] = p
            self.add_paths([p])

    def remove_selected(self) -> None:
        if self.busy:
            return
        drop = {int(i) for i in self.tree.selection()}
        keep = [i for i in range(len(self.files)) if i not in drop]
        rows = [self.tree.item(str(i)) for i in keep]
        self.files = [self.files[i] for i in keep]
        self.tables = [self.tables[i] for i in keep]
        self.tree.delete(*self.tree.get_children())
        for i, r in enumerate(rows):
            self.tree.insert("", "end", iid=str(i), text=r["text"], values=r["values"])
        self._relabel()
        self.update_state()

    def clear(self) -> None:
        if self.busy:
            return
        self.tree.delete(*self.tree.get_children())
        self.files = []
        self.tables = []
        self.status.set("Add Gamry data files to convert them.")
        self.update_state()

    def choose_folder(self) -> None:
        if self.busy:
            return
        p = filedialog.askdirectory(parent=self.root, title="Save the converted files in",
                                    initialdir=self.folder.get() or self.cfg.get("lastdir") or os.path.expanduser("~"))
        if p:
            self.folder.set(p)
            self.where.set("folder")
            self.update_state()

    def update_state(self) -> None:
        have = bool(self.files)
        if have:
            self.empty.place_forget()
        else:
            self.empty.place(relx=0.5, rely=0.5, anchor="center")
        folder_mode = self.where.get() == "folder"
        on, off = ["!disabled"], ["disabled"]
        self.folder_entry.state(on if folder_mode and not self.busy else off)
        for w in (self.folder_btn, self.add_files_btn, self.add_folder_btn, self.r_beside, self.r_folder,
                  self.c_xlsx, self.c_csv):
            w.state(on if not self.busy else off)
        self.style_box.state(["!disabled", "readonly"] if self.csv.get() and not self.busy else ["disabled"])
        can = have and not self.busy and (self.xlsx.get() or self.csv.get()) and \
            (not folder_mode or bool(self.folder.get().strip()))
        self.go.state(["!disabled"] if can else ["disabled"])
        self.clear_btn.state(["!disabled"] if have and not self.busy else ["disabled"])
        self.open_btn.state(["!disabled"] if self.last_out and not self.busy else ["disabled"])

    # ------------------------------------------------------------ convert
    def start(self) -> None:
        if self.busy or not self.files:
            return
        out = self.folder.get().strip() if self.where.get() == "folder" else None
        if self.where.get() == "folder" and not out:
            return
        xlsx, csv, style = self.xlsx.get(), self.csv.get(), self.styles.get(self.csv_style.get(), "standard")
        where = convert.plan(self.files, out)
        existing = 0
        for p, names in zip(self.files, self.tables):
            if names is None:
                continue
            folder, base = where[p]
            paths = ([os.path.join(folder, base + ".xlsx")] if xlsx else []) + \
                ([os.path.join(folder, f"{base}_{n}.csv") for n in names + ["settings"]] if csv else [])
            existing += sum(os.path.exists(t) for t in paths)
        overwrite = False
        if existing:
            ans = messagebox.askyesnocancel(
                "Files exist", f"{existing} converted file(s) already exist. Replace them?\n"
                               "Yes: replace. No: keep them and convert the others.", parent=self.root)
            if ans is None:
                return
            overwrite = ans
        self.busy = True
        self.stop.clear()
        self.last_out = ""
        self.update_state()
        self.progress.configure(maximum=len(self.files), value=0)
        self.status.set("Converting…")
        jobs = [(i, p) + where[p] for i, p in enumerate(self.files)]

        def work():   # never touches Tk: everything goes through self.events
            for i, p, folder, base in jobs:
                if self.stop.is_set():
                    break
                try:
                    r = convert.convert_file(p, folder, xlsx, csv, overwrite, base, style)
                except Exception as e:   # noqa: BLE001 (one bad file must not stop the rest)
                    r = convert.Result(p, error=f"{type(e).__name__}: {e}")
                self.events.put(("row", i, r, folder))
            self.events.put(("done",))

        threading.Thread(target=work, daemon=True).start()
        self.root.after(50, self._poll)

    def _poll(self) -> None:
        while True:
            try:
                ev = self.events.get_nowait()
            except queue.Empty:
                break
            if ev[0] == "row":
                self._row_done(*ev[1:])
            else:
                self._all_done()
                return
        self.root.after(50, self._poll)

    def _row_done(self, i, r, folder) -> None:
        if r.error:
            text = r.error
        else:
            parts = []
            if r.written:
                parts.append(", ".join(os.path.basename(x) for x in r.written[:2]) +
                             (f" + {len(r.written) - 2}" if len(r.written) > 2 else ""))
            if r.skipped:
                parts.append(f"{len(r.skipped)} kept as they were")
            text = "; ".join(parts)
        vals = list(self.tree.item(str(i), "values"))
        vals[3] = text
        self.tree.item(str(i), values=vals)
        self.progress.configure(value=int(self.progress.cget("value")) + 1)
        self.counts = getattr(self, "counts", None) or {"files": 0, "written": 0, "skipped": 0, "failed": 0}
        self.counts["files"] += 1
        self.counts["written"] += len(r.written)
        self.counts["skipped"] += len(r.skipped)
        self.counts["failed"] += bool(r.error)
        if r.written:
            self.last_out = folder

    def _all_done(self) -> None:
        self.busy = False
        c = getattr(self, "counts", None) or {"files": 0, "written": 0, "skipped": 0, "failed": 0}
        self.counts = None
        if self.closing:
            self.root.destroy()
            return
        msg = f"{c['files']} file(s) done: {c['written']} file(s) written"
        if c["skipped"]:
            msg += f", {c['skipped']} kept as they were"
        if c["failed"]:
            msg += f", {c['failed']} failed (see Result)"
        if self.stop.is_set():
            msg += "; stopped"
        self.status.set(msg + ".")
        self.update_state()

    def open_output(self) -> None:
        if self.last_out:
            open_folder(self.last_out)

    def about(self) -> None:
        messagebox.showinfo(
            "About LibreEchem",
            f"LibreEchem {__version__}\n\nOpen software for electrochemistry instruments.\n"
            "Converts Gamry data files (.DTA) to Excel and CSV.\n\n"
            "C. André Ohlin, Umeå University\n\nTested with: Gamry Interface 1010E data files (EIS, CV, "
            "chronoamperometry, chronopotentiometry, LSV).\nMIT licence. https://github.com/ohlincha/libreechem",
            parent=self.root)

    def quit(self) -> None:
        if self.busy and not messagebox.askyesno(
                "Converting", "Files are being converted. Stop after the current file and quit?", parent=self.root):
            return
        self.cfg.update(where=self.where.get(), folder=self.folder.get(), xlsx="1" if self.xlsx.get() else "0",
                        csv="1" if self.csv.get() else "0", csvstyle=self.styles.get(self.csv_style.get(), "standard"),
                        geometry=self.root.geometry())
        _save(self.cfg)
        if self.busy:   # the current file is finished first (no half-written file), then the window closes
            self.closing = True
            self.stop.set()
            self.status.set("Stopping after the current file…")
            return
        self.root.destroy()


def run(files=None) -> int:
    root = tk.Tk()
    app = App(root)
    if files:
        app.add_paths(files)
    shot = os.environ.get("LIBREECHEM_SHOT")   # screenshots: LIBREECHEM_SHOT=out.png,SECONDS
    if shot:
        path, _, secs = shot.partition(",")

        def grab():
            root.update()
            subprocess.run(["import", "-window", "root", path], check=False)
            root.destroy()

        root.after(int(float(secs or 2) * 1000), grab)
    root.mainloop()
    return 0
