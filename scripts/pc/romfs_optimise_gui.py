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
import shutil
import sys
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
        self.bar = ttk.Progressbar(btns, mode="indeterminate", length=240)
        self.bar.pack(side="left", padx=(14, 0), fill="x", expand=True)

        # log
        self.log = scrolledtext.ScrolledText(frm, height=18, wrap="word", state="disabled")
        self.log.grid(row=7, column=0, columnspan=3, sticky="nsew")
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
        src, err = core.check_source(self.src_var.get().strip())
        if err:
            messagebox.showerror("YeetShot ROMFS Optimiser", err)
            return
        parent = os.path.dirname(src)
        out = core.pick_out(src, self.out_var.get().strip() or None)
        if os.path.abspath(out) == src:
            messagebox.showerror("YeetShot ROMFS Optimiser", "The output folder must differ from the source.")
            return
        try:
            need = core.tree_bytes(src) + (1 << 30)
            free = shutil.disk_usage(parent).free
        except OSError as e:
            messagebox.showerror("YeetShot ROMFS Optimiser", str(e))
            return
        if free < need:
            messagebox.showerror("YeetShot ROMFS Optimiser",
                                 f"Not enough free space on {os.path.splitdrive(parent)[0]}: need {core.human(need)}, "
                                 f"have {core.human(free)}.")
            return
        self.stop.clear()
        self.started = True
        self.out_dir = out
        self.start_btn.config(state="disabled")
        self.stop_btn.config(state="normal")
        self.bar.start(12)
        self.status.config(text="Running...")
        self.write_log(f"Optimising {src}\n-> {out}\n")

        def work():
            try:
                ok, msg = core.run_pipeline(src, out, passes=int(self.passes_var.get()), jobs=int(self.jobs_var.get()),
                                            models=bool(self.models_var.get()), stop=self.stop,
                                            log=lambda s: self.q.put(("log", str(s))))
                self.q.put(("done", (ok, msg)))
            except Exception as e:  # noqa: BLE001 - the window must survive any optimiser error
                self.q.put(("done", (False, f"unexpected error: {e}")))

        self.worker = threading.Thread(target=work, daemon=True)
        self.worker.start()

    def stop_now(self):
        self.stop.set()
        self.status.config(text="Stopping after the current stage...")

    def on_close(self):
        if self.worker and self.worker.is_alive():
            if not messagebox.askokcancel("YeetShot ROMFS Optimiser", "An optimisation is running. Stop and quit?"):
                return
            self.stop.set()
        self.root.destroy()

    # ---- the log / status pump ----
    def write_log(self, s):
        self.log.config(state="normal")
        self.log.insert("end", s + ("" if s.endswith("\n") else "\n"))
        self.log.see("end")
        self.log.config(state="disabled")

    def poll(self):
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

