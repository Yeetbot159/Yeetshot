#!/usr/bin/env python3
"""YeetShot ROMFS Optimiser - the windowed app (Tkinter).

    YeetShot-RomfsOptimise.exe            the window (or: drop a romfs folder on the exe)
    python romfs_optimise.py <romfs>      the console version

The window lets you pick your extracted ROMFS folder, the output folder, the number of mip-drop
passes, the worker count and whether to reduce the BFRES models; it runs the same pipeline as the
Xbox app's Optimise ROMFS row and shows the optimiser output live.
"""
import multiprocessing
import os
import queue
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import tkinter as tk
from tkinter import filedialog, messagebox, scrolledtext, ttk


def _here():
    return os.path.dirname(os.path.abspath(__file__))


if getattr(sys, "frozen", False) and hasattr(sys, "_MEIPASS"):
    sys.path.insert(0, sys._MEIPASS)
sys.path.insert(0, _here())
import romfs_optimise as core  # noqa: E402


class _QueueStream:
    """stdout/stderr replacement for a windowed app: the optimiser scripts' prints go to the window."""

    encoding = "utf-8"

    def __init__(self, q):
        self.q = q

    def write(self, s):
        if s:
            self.q.put(("out", s))
        return len(s)

    def flush(self):
        pass

    def isatty(self):
        return False


class App:
    def __init__(self, root, initial=None, autostart=False):
        self.root = root
        self.autostart = autostart
        self.root.title("YeetShot ROMFS Optimiser")
        self.root.geometry("900x620")
        self.root.minsize(740, 500)
        self.q = queue.Queue()
        self.stop = threading.Event()
        self.worker = None
        self.out_dir = None
        self.started = False
        self.log_text = ""
        self.proc = None
        self.log_path = None
        self.log_pos = 0
        # (a windowed exe has no console: the optimiser scripts' prints go to the window)
        sys.stdout = _QueueStream(self.q)
        sys.stderr = _QueueStream(self.q)

        frm = ttk.Frame(root, padding=12)
        frm.pack(fill="both", expand=True)

        ttk.Label(frm, text="YeetShot ROMFS Optimiser", font=("Segoe UI", 14, "bold")).grid(row=0, column=0, columnspan=3, sticky="w")
        ttk.Label(frm, text="Your own extracted ROMFS (longshot-builder extract-romfs). The source is never modified; "
                            "the result is a full playable copy.").grid(row=1, column=0, columnspan=3, sticky="w", pady=(2, 10))

        # source
        ttk.Label(frm, text="ROMFS folder:").grid(row=2, column=0, sticky="w", pady=4)
        self.src_var = tk.StringVar(value=initial or "")
        ttk.Entry(frm, textvariable=self.src_var, width=70).grid(row=2, column=1, sticky="ew", padx=(6, 6))
        ttk.Button(frm, text="Browse...", command=self.browse_src).grid(row=2, column=2, sticky="ew")

        # output
        ttk.Label(frm, text="Output folder:").grid(row=3, column=0, sticky="w", pady=4)
        self.out_var = tk.StringVar(value="")
        ttk.Entry(frm, textvariable=self.out_var, width=70).grid(row=3, column=1, sticky="ew", padx=(6, 6))
        ttk.Button(frm, text="Browse...", command=self.browse_out).grid(row=3, column=2, sticky="ew")
        ttk.Label(frm, text="(empty = <parent>\\romfs-optimised, a new name each run)").grid(row=4, column=1, sticky="w", padx=6)

        # options
        opt = ttk.LabelFrame(frm, text="Options", padding=8)
        opt.grid(row=5, column=0, columnspan=3, sticky="ew", pady=10)
        ttk.Label(opt, text="Mip-drop passes:").grid(row=0, column=0, sticky="w")
        self.passes_var = tk.IntVar(value=5)
        ttk.Spinbox(opt, from_=1, to=8, width=5, textvariable=self.passes_var).grid(row=0, column=1, sticky="w", padx=(4, 18))
        ttk.Label(opt, text="Workers:").grid(row=0, column=2, sticky="w")
        self.jobs_var = tk.IntVar(value=max(1, min(8, (os.cpu_count() or 8))))
        ttk.Spinbox(opt, from_=1, to=32, width=5, textvariable=self.jobs_var).grid(row=0, column=3, sticky="w", padx=(4, 18))
        self.models_var = tk.BooleanVar(value=True)
        ttk.Checkbutton(opt, text="Reduce BFRES models to 1 LOD", variable=self.models_var).grid(row=0, column=4, sticky="w")

        # buttons
        btns = ttk.Frame(frm)
        btns.grid(row=6, column=0, columnspan=3, sticky="ew", pady=(0, 8))
        self.start_btn = ttk.Button(btns, text="Start optimisation", command=self.start)
        self.start_btn.pack(side="left")
        self.stop_btn = ttk.Button(btns, text="Stop", command=self.stop_now, state="disabled")
        self.stop_btn.pack(side="left", padx=(8, 0))
        self.bar = ttk.Progressbar(btns, mode="determinate", length=240, maximum=100)
        self.bar.pack(side="left", padx=(14, 0), fill="x", expand=True)

        # (console-like log: monospaced, no wrapping, with a horizontal scrollbar beside the vertical one)
        logf = ttk.Frame(frm)
        logf.grid(row=7, column=0, columnspan=3, sticky="nsew")
        self.log = tk.Text(logf, height=18, wrap="none", state="disabled", font=("Consolas", 10),
                           bg="#101010", fg="#d8d8d8", insertbackground="#d8d8d8")
        vs = ttk.Scrollbar(logf, orient="vertical", command=self.log.yview)
        hs = ttk.Scrollbar(logf, orient="horizontal", command=self.log.xview)
        self.log.configure(yscrollcommand=vs.set, xscrollcommand=hs.set)
        self.log.grid(row=0, column=0, sticky="nsew")
        vs.grid(row=0, column=1, sticky="ns")
        hs.grid(row=1, column=0, sticky="ew")
        logf.rowconfigure(0, weight=1)
        logf.columnconfigure(0, weight=1)
        frm.rowconfigure(7, weight=1)
        frm.columnconfigure(1, weight=1)

        self.status = ttk.Label(frm, text="Ready.", anchor="w")
        self.status.grid(row=8, column=0, columnspan=3, sticky="ew", pady=(6, 0))

        self.root.protocol("WM_DELETE_WINDOW", self.on_close)
        self.root.after(100, self.poll)

    # ---- file pickers ----
    def browse_src(self):
        d = filedialog.askdirectory(title="Select your extracted ROMFS folder")
        if d:
            self.src_var.set(os.path.normpath(d))
            if not self.out_var.get():
                self.out_var.set(core.pick_out(d))

    def browse_out(self):
        d = filedialog.askdirectory(title="Select the output folder's parent")
        if d:
            self.out_var.set(os.path.join(os.path.normpath(d), "romfs-optimised"))

    # ---- the run ----
    def start(self):
        if self.worker and self.worker.is_alive():
            return
        if self.proc is not None and self.proc.poll() is None:
            return
        src, err = core.check_source(self.src_var.get().strip())
        if err:
            messagebox.showerror("YeetShot ROMFS Optimiser", err)
            return
        parent = os.path.dirname(src)
        out = core.pick_out(src, self.out_var.get().strip() or None)
        if os.path.abspath(out) == src:
            messagebox.showerror("YeetShot ROMFS Optimiser", "The output folder must differ from the source.")
            return
        self.stop.clear()
        self.started = True
        self.out_dir = out
        self.start_btn.config(state="disabled")
        self.stop_btn.config(state="normal")
        self.bar.config(value=0)
        self.status.config(text="Running...")
        self.write_log(f"Optimising {src}\n-> {out}\n")
        # (the pipeline runs in a child process, not a thread: the window's thread never shares the interpreter's
        # lock or the CPU with the optimiser, so the window keeps repainting and answering while it works)
        self.log_path = os.path.join(tempfile.gettempdir(), f"YeetShot-RomfsOptimise-{os.getpid()}.log")
        try:
            if os.path.exists(self.log_path):
                os.remove(self.log_path)
        except OSError:
            pass
        args = [src, out, "--passes", str(int(self.passes_var.get())), "--jobs", str(int(self.jobs_var.get())),
                "--log", self.log_path]
        if not self.models_var.get():
            args.append("--no-models")
        if getattr(sys, "frozen", False):
            cmd = [sys.executable, "--cli", *args]
        else:
            cmd = [sys.executable, os.path.join(_here(), "romfs_optimise.py"), *args]
        try:
            self.proc = subprocess.Popen(cmd, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        except OSError as e:
            self.start_btn.config(state="normal")
            self.stop_btn.config(state="disabled")
            self.bar.stop()
            self.status.config(text="Could not start.")
            messagebox.showerror("YeetShot ROMFS Optimiser", str(e))
            return
        self.worker = None
        self.log_pos = 0

    def stop_now(self):
        self.stop.set()
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
        self.status.config(text="Stopping...")

    def on_close(self):
        if self.proc is not None and self.proc.poll() is None:
            if not messagebox.askokcancel("YeetShot ROMFS Optimiser", "An optimisation is running. Stop and quit?"):
                return
            self.proc.terminate()
        self.root.destroy()

    # ---- the log / status pump ----
    def write_log(self, s):
        self.log.config(state="normal")
        self.log.insert("end", s + ("" if s.endswith("\n") else "\n"))
        self.log.see("end")
        self.log.config(state="disabled")

    # (the progress line + the percentage, read from the console output of the optimiser)
    def update_progress(self, text):
        val = None
        for line in text.splitlines():
            t = line.strip()
            if not t:
                continue
            m = re.match(r"texture mip drop pass (\d+)/(\d+)", t)
            if m:
                p, n = int(m.group(1)), max(1, int(m.group(2)))
                val = 10 + int(60 * (p - 1) / n)
                self.status.config(text=f"Pass {p}/{n}: texture mip drop...")
            elif t.startswith("copying the ROMFS"):
                val = 2; self.status.config(text="Copying the ROMFS...")
            elif t.startswith("  copied "):
                val = 10; self.status.config(text="Copy done; texture mip drops...")
            elif t.startswith("single-mip UI"):
                val = 70; self.status.config(text="UI / RBake downscale...")
            elif t.startswith("[") and "/" in t and "ok=" in t:
                m = re.match(r"\[(\d+)/(\d+)\]", t)
                if m:
                    a, b = int(m.group(1)), max(1, int(m.group(2)))
                    val = 70 + int(10 * a / b)
            elif t.startswith("RBake lightmap"):
                val = 81; self.status.config(text="RBake lightmap pass...")
            elif t.startswith("rbake:"):
                val = 86
            elif t.startswith("HeapDef trim"):
                val = 87; self.status.config(text="HeapDef trim...")
            elif t.startswith("heapdef:"):
                val = 91
            elif t.startswith("BFRES models"):
                val = 92; self.status.config(text="BFRES models to 1 LOD...")
            elif t.startswith("done in ") or t.startswith("models:"):
                val = 98
            elif t.startswith("Done in "):
                val = 100
        if val is not None:
            self.bar.config(value=val)

    def poll(self):
        # (the child's log file: read what is new, and end when the child exits)
        if self.log_path:
            try:
                with open(self.log_path, "r", encoding="utf-8", errors="replace") as f:
                    f.seek(self.log_pos)
                    data = f.read()
                    self.log_pos = f.tell()
                if data:
                    self.update_progress(data)
                    self.write_log(data.rstrip("\n"))
            except OSError:
                pass
        if self.proc is not None and self.proc.poll() is not None:
            rc = self.proc.returncode
            self.proc = None
            self.bar.stop()
            self.start_btn.config(state="normal")
            self.stop_btn.config(state="disabled")
            if rc == 0:
                self.bar.config(value=100)
                self.status.config(text=f"Done: optimised in {self.out_dir}")
                if not self.autostart:
                    messagebox.showinfo("YeetShot ROMFS Optimiser", f"Done.\n\nOptimised in {self.out_dir}")
            else:
                self.status.config(text=f"Stopped or failed (exit {rc}).")
                if not self.autostart:
                    messagebox.showwarning("YeetShot ROMFS Optimiser", f"The optimiser stopped (exit {rc}). See the log.")
        try:
            while True:
                kind, payload = self.q.get_nowait()
                if kind == "out":
                    self.log_text += payload
                elif kind == "log":
                    if self.log_text:
                        self.write_log(self.log_text.rstrip("\n"))
                        self.log_text = ""
                    self.write_log(payload)
                elif kind == "done":
                    if self.log_text:
                        self.write_log(self.log_text.rstrip("\n"))
                        self.log_text = ""
                    ok, msg = payload
                    self.bar.stop()
                    self.start_btn.config(state="normal")
                    self.stop_btn.config(state="disabled")
                    if ok:
                        self.status.config(text=f"Done: {msg}")
                        if not self.autostart:
                            messagebox.showinfo("YeetShot ROMFS Optimiser", f"Done.\n\n{msg}")
                    else:
                        self.status.config(text=msg)
                        if not self.autostart:
                            messagebox.showwarning("YeetShot ROMFS Optimiser", msg)
        except queue.Empty:
            pass
        if self.log_text and ("\n" in self.log_text or len(self.log_text) > 200):
            head, _, tail = self.log_text.rpartition("\n")
            if head:
                self.write_log(head)
                self.log_text = tail
        self.root.after(100, self.poll)


def main():
    # (headless mode from the windowed exe: --cli <romfs> [out] ... ; output goes to --log <file> or <romfs>.log
    if "--cli" in sys.argv[1:]:
        args = [a for a in sys.argv[1:] if a != "--cli"]
        log_path = None
        if "--log" in args:
            i = args.index("--log")
            if i + 1 < len(args):
                log_path = args[i + 1]
                del args[i:i + 2]
        if log_path is None:
            log_path = os.path.join(os.path.dirname(os.path.abspath(args[0])) if args else ".",
                                    "romfs-optimise.log")
        stream = open(log_path, "w", encoding="utf-8", errors="replace")
        sys.stdout = stream
        sys.stderr = stream
        rc = core.main(args)
        stream.flush()
        stream.close()
        return rc
    initial = None
    out_val = None
    autostart = "--autostart" in sys.argv[1:]
    argv = sys.argv[1:]
    for i, a in enumerate(argv):
        if a == "--out" and i + 1 < len(argv):
            out_val = argv[i + 1]
        elif os.path.isdir(a):
            initial = os.path.normpath(a)
    root = tk.Tk()
    try:
        root.call("tk", "scaling", 1.0)
    except Exception:
        pass
    app = App(root, initial, autostart=autostart)
    if autostart:
        if out_val:
            app.out_var.set(out_val)
        root.after(700, app.start)
    root.mainloop()
    return 0


if __name__ == "__main__":
    multiprocessing.freeze_support()
    sys.exit(main())
