#!/usr/bin/env python3
"""A small window for the T-962 V2 serial tool: profiles, the profile library, backups and AUTO TUNE."""

import argparse
from functools import partial
import json
import math
from pathlib import Path
import queue
import re
import sys
import time
import tkinter as tk
from tkinter import filedialog, font as tkfont, messagebox, ttk

import t962
import t962_files as files
from t962_link import Link

HERE = Path(__file__).resolve().parent
BAUDS = ("115200", "230400", "57600", "38400", "19200", "9600")
UNDO_LIMIT = 100
SAME_FILE = object()  # In an undo step: the change did not alter which file the slot's content belongs to.
# A file chooser of Tk's own takes all input while it is open, and STOP must still work then: it gets no grab. Nor do
# the questions it asks ("overwrite?"): they are Tk's own boxes, as on Linux, not the Windows message box.
NO_GRAB = """
rename ::tk::SetFocusGrab ::tk::t962SetFocusGrab
proc ::tk::SetFocusGrab {grab {focus {}}} {::tk::t962SetFocusGrab $grab $focus; grab release $grab}
rename ::tk_messageBox ::tk::t962MessageBox
proc ::tk_messageBox {args} {::tk::MessageBox {*}$args}
"""
GRAB_AGAIN = """
rename ::tk::SetFocusGrab {}
rename ::tk::t962SetFocusGrab ::tk::SetFocusGrab
rename ::tk_messageBox {}
rename ::tk::t962MessageBox ::tk_messageBox
"""
CHOOSER_OPEN = "a file window is open"
# A tune holds both buttons. What to do about one ended at the oven is said once, beside Back up, to fit the column.
TUNE_HOLDS = "Waiting for AUTO TUNE. If ended at the oven, press STOP."
TUNE_HOLDS_TOO = "Waiting for AUTO TUNE."
BACKING_UP = "Reading the oven\u2026"
NO_BACKUP = "The backup was not finished; no file was written."
TUNE_NEEDS = (
    "What it needs:\n"
    "\u2022 Both sides under 40 C.\n"
    "\u2022 For good probe offsets: the oven switched off for at least 2 hours, then switched on. Start soon "
    "after switching on.\n"
    "\u2022 About 8 minutes of heating and cooling, then the fit with the heater off.\n"
    "\u2022 Stay beside the oven while it heats.\n"
    "The oven saves the heater model and the probe offsets by itself."
)
BAD = "#ffd6d6"
PORT_WIDTHS = (24, 44)  # The port box, in characters: what it was, and the widest that leaves the rest of its row room.


def declare_dpi_aware(windll=None):
    """Tell Windows this program follows the display's scale, or Windows stretches its window and it looks blurred.
    Before the first tk.Tk()."""
    if sys.platform != "win32":
        return
    if windll is None:
        from ctypes import windll
    try:
        windll.shcore.SetProcessDpiAwareness(1)  # The main display's scale; Tk 8.6 cannot follow one per display.
    except (AttributeError, OSError):
        try:
            windll.user32.SetProcessDPIAware()  # Before Windows 8.1.
        except (AttributeError, OSError):
            pass


def display_scale(root):
    """How much larger than usual Windows draws: 1.5 at 150 %. Sizes given in pixels are multiplied by it. Elsewhere 1:
    the window is as it always was."""
    return root.winfo_fpixels("1i") / 96 if sys.platform == "win32" else 1.0


def window_size(scale, screen_width, screen_height):
    """(geometry, minimum size). On Windows neither is larger than the screen less the title bar and task bar."""
    width, height, least_width, least_height = (round(size * scale) for size in (1100, 720, 900, 600))
    place = ""
    if sys.platform == "win32":
        room = screen_height - round(80 * scale)
        if width > screen_width or height > room:
            place = "+0+0"  # It fills the screen: left where Windows puts it, the bottom would be off it.
        width, height = min(width, screen_width), min(height, room)
        least_width, least_height = min(least_width, width), min(least_height, height)
    return f"{width}x{height}{place}", (least_width, least_height)


def port_order(device):
    """COM3 before COM10."""
    return [int(part) if part.isdigit() else part for part in re.split(r"([0-9]+)", device)]


def port_list(found):
    """[(device, label, is a USB port)] for the port box: USB ports first. Ports the system knows nothing about (the
    dead /dev/ttyS ones on Linux) are left out; their names can still be typed."""
    listed = {}
    for port in found:
        if not port.device or port.hwid == "n/a":
            continue
        usb = port.vid is not None
        text, repeated = port.description or "", f" ({port.device})"
        if text.endswith(repeated):  # Windows adds the port's name itself.
            text = text[:-len(repeated)]
        useless = text in ("", "n/a", port.device, port.device.rsplit("/", 1)[-1])
        listed[port.device] = (port.device, port.device if useless else f"{port.device} - {text}", usb)
    return sorted(listed.values(), key=lambda entry: (not entry[2], port_order(entry[0])))


def suggested_name(name, suffix):
    """A file name from a profile's name that Windows and Linux both take."""
    stem = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "-", name).strip(" .") or "profile"
    # Windows keeps these names for devices, with any extension.
    if re.fullmatch(r"CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|(COM|LPT)[0-9]", stem.split(".")[0].rstrip(), re.IGNORECASE):
        stem = f"profile {stem}"
    return stem + suffix


def install_advice():
    """What to say when pyserial is not there."""
    if sys.platform == "win32":
        where, command = "Open Command Prompt and run:", "py -m pip install pyserial"
    elif sys.platform == "darwin":
        where, command = "Open Terminal and run:", "python3 -m pip install pyserial"
    else:
        where, command = "On Debian or Ubuntu, open a terminal and run:", "sudo apt install python3-serial"
    return (f"This program needs pyserial, which is not installed.\n\n{where}\n\n{command}\n\n"
            "Then start this program again.")


def show_error(text):
    """Say why the program cannot start, in a window: started by a double click, it has no console to be read."""
    print(text, file=sys.stderr)  # Goes nowhere, harmlessly, when there is no console.
    declare_dpi_aware()
    try:
        root = tk.Tk()
    except tk.TclError:
        return
    root.withdraw()
    messagebox.showerror("T-962 V2", text, parent=root)
    root.destroy()


def tk_file_window(root):
    """Whether files are chosen in Tk's own window: on Linux and on Windows, where the system's window would take all
    input and STOP could not be pressed. macOS keeps the system's."""
    return root.tk.call("tk", "windowingsystem") != "aqua"


def ask_file(root, kind, **options):
    """Ask for a file to "open" or "save": its path, or "" when cancelled."""
    if not tk_file_window(root):
        system = filedialog.askopenfilename if kind == "open" else filedialog.asksaveasfilename
        return system(**options)
    words = [word for name, value in options.items() for word in (f"-{name}", value)]
    path = root.tk.call("::tk::dialog::file::", kind, *words)  # What tk_getOpenFile runs on Linux.
    return str(path) if path else ""


def shown(value):
    return "\u2013" if value is None else f"{value:.1f} C"


def clock(seconds):
    return f"{int(seconds) // 60}:{int(seconds) % 60:02d}"


class Graph(tk.Canvas):
    """Set temperature against time, with the melting line."""

    def __init__(self, parent, scale=1.0, **options):
        super().__init__(parent, background="white", highlightthickness=1, highlightbackground="#bbb", **options)
        self.scale = scale
        self.points, self.melting, self.mark = [], None, None
        self.bind("<Configure>", lambda _: self.draw())

    def show(self, points, melting=None, mark=None):
        self.points, self.melting, self.mark = points, melting, mark
        self.draw()

    def draw(self):
        self.delete("all")
        width, height = self.winfo_width(), self.winfo_height()

        def px(size):
            return round(size * self.scale)

        left, right, top, bottom = px(38), width - px(20), px(10), height - px(22)
        if right - left < px(40) or bottom - top < px(40):
            return
        end = max([60.0] + [t for t, _ in self.points])
        high = max([275.0] + [c + 15 for _, c in self.points])

        def place(t, c):
            return left + (right - left) * t / end, bottom - (bottom - top) * c / high

        for degrees in range(0, int(high) + 1, 50):
            y = place(0, degrees)[1]
            self.create_line(left, y, right, y, fill="#e4e4e4")
            self.create_text(left - px(4), y, text=str(degrees), anchor="e", fill="#555")
        room = max(2, (right - left) // px(60))
        step = next((s for s in (10, 30, 60, 120, 300, 600) if end / s <= room), 900)
        for seconds in range(0, int(end) + 1, step):
            x = place(seconds, 0)[0]
            self.create_line(x, top, x, bottom, fill="#eeeeee")
            self.create_text(x, bottom + px(4), text=clock(seconds), anchor="n", fill="#555")
        self.create_line(left, bottom, right, bottom)
        self.create_line(left, top, left, bottom)
        if self.melting is not None:
            y = place(0, self.melting)[1]
            self.create_line(left, y, right, y, fill="#c62828", dash=(px(5), px(3)), tags="melting")
            self.create_text(left + px(6), y - px(2), text=f"melting {self.melting} C", anchor="sw", fill="#c62828")
        if len(self.points) > 1:
            self.create_line(*[v for point in self.points for v in place(*point)], fill="#1565c0", width=px(2),
                             tags="curve")
            for index, point in enumerate(self.points):
                x, y = place(*point)
                radius = px(5) if index == self.mark else px(2)
                self.create_oval(x - radius, y - radius, x + radius, y + radius, fill="#1565c0", outline="#1565c0")


def scrolled(parent, widget_class, **options):
    """A widget with its own vertical scroll bar; returns (frame, widget)."""
    frame = ttk.Frame(parent)
    widget = widget_class(frame, **options)
    bar = ttk.Scrollbar(frame, orient="vertical", command=widget.yview)
    widget.configure(yscrollcommand=bar.set)
    widget.grid(row=0, column=0, sticky="nsew")
    bar.grid(row=0, column=1, sticky="ns")
    frame.rowconfigure(0, weight=1)
    frame.columnconfigure(0, weight=1)
    return frame, widget


def wrapping(label, margin=4):
    """Let a label's text wrap to the width its container gives it. It asks for no width of its own: were its request
    to follow the wrapping, the layout could move it, which rewraps it, which moves it back, and the window freezes."""
    label.configure(width=1)
    label.bind("<Configure>", lambda event: label.configure(wraplength=max(80, event.width - margin)))
    return label


def set_text(widget, text):
    widget.configure(state="normal")
    widget.delete("1.0", "end")
    widget.insert("1.0", text)
    widget.configure(state="disabled")


class App:
    def __init__(self, root, serial, list_ports, data_folder, library_folder, port=None):
        self.root = root
        self.list_ports = list_ports
        self.data = Path(data_folder)
        self.library_folder = Path(library_folder)
        self.state_file = self.data / "editor.json"
        self.ask_open = partial(ask_file, root, "open")  # Replaced by tests.
        self.ask_save = partial(ask_file, root, "save")

        self.events = queue.Queue()
        self.link = Link(lambda event, **details: self.events.put((event, details)), serial, self.data)
        self.connected = self.connecting = self.loaded = False
        self.values = None
        self.silent = False
        self.firmware = None
        self.stop_unconfirmed = ""
        self.stop_pending = False
        self.tune_state = ""     # "", "asked", "running", "left", "stopped", "reported"
        self.tune_since = None
        self.fit_awaited = False  # STOP was pressed after the heating: the fit goes on, and its report may still come.
        self.busy = ""
        self.cut_short = ""      # What a STOP or Disconnect left part done, to say with its result.
        self.choosing = False    # A file chooser is open.
        self.close_wanted = False
        self.messages = []
        self.closed = False
        self.seen = {}           # Event name -> how many have been handled.

        self.names = {}
        self.builtins = {}
        # "oven" is what the oven holds, None when that is not known; "last" is what it held before then. "file" is
        # where Save writes without asking, "comments" the comment lines that go with the slot's content.
        self.slots = {n: {"working": None, "oven": None, "last": None, "file": None, "comments": None}
                      for n in range(1, files.SLOTS + 1)}
        self.current = ("slot", 1)
        self.undo = {}
        self.undo_mark = None
        self.filling = False
        self.save_queued = False
        saved_port = self.load_state()

        root.title("T-962 V2")
        self.scale = display_scale(root)
        geometry, least = window_size(self.scale, root.winfo_screenwidth(), root.winfo_screenheight())
        root.geometry(geometry)
        root.minsize(*least)
        if sys.platform == "win32":  # Tk 8.6 gives a table's rows a fixed height in pixels, which cuts scaled text.
            line = tkfont.nametofont("TkDefaultFont").metrics("linespace")
            ttk.Style(root).configure("Treeview", rowheight=line + self.px(4))
        root.protocol("WM_DELETE_WINDOW", self.close)
        self.build_top()
        foot = ttk.Frame(root)
        foot.pack(side="bottom", fill="x")
        self.firmware_label = ttk.Label(foot, anchor="e", padding=(8, 2), foreground="#666")
        self.firmware_label.pack(side="right", anchor="s")
        self.message = wrapping(ttk.Label(foot, anchor="w", padding=(8, 2), text="Choose the port, then Connect."), 20)
        self.message.pack(side="left", fill="x", expand=True)
        self.tabs = ttk.Notebook(root)
        self.tabs.pack(fill="both", expand=True, padx=6, pady=(2, 0))
        self.build_profile_tab()
        self.build_library_tab()
        self.build_machine_tab()

        self.present, self.labels = set(), {}  # The ports last found; the port box's text for each listed one.
        self.refresh_ports(first=port or saved_port, given=port is not None)
        self.render()
        self.load_library()
        self.pump_id = root.after(30, self.pump)

    # The window

    def px(self, size):
        return round(size * self.scale)

    def build_top(self):
        top = ttk.Frame(self.root, padding=(8, 6, 8, 0))
        top.pack(fill="x")
        self.stop_button = tk.Button(top, text="STOP", width=8, font=("TkDefaultFont", 16, "bold"),
                                     background="#c62828", foreground="white", activebackground="#8e0000",
                                     activeforeground="white", disabledforeground="#f4f4f4", command=self.stop)
        self.stop_button.pack(side="right", padx=(6, 0))
        # A grid, so that a narrow window takes the room from the port box and from nothing else.
        line = ttk.Frame(top)
        line.pack(side="left")
        line.columnconfigure(1, weight=1)
        ttk.Label(line, text="Port").grid(row=0, column=0)
        self.port = tk.StringVar()
        self.port_box = ttk.Combobox(line, textvariable=self.port, width=PORT_WIDTHS[0], style="Port.TCombobox",
                                     postcommand=self.widen_port_list)
        self.port_box.grid(row=0, column=1, sticky="ew", padx=4)
        self.refresh_button = ttk.Button(line, text="Refresh", command=self.refresh_ports)
        self.refresh_button.grid(row=0, column=2)
        ttk.Label(line, text="Baud").grid(row=0, column=3, padx=(12, 4))
        self.baud = tk.StringVar(value=BAUDS[0])
        self.baud_box = ttk.Combobox(line, textvariable=self.baud, values=BAUDS, width=8)
        self.baud_box.grid(row=0, column=4)
        self.connect_button = ttk.Button(line, text="Connect", command=self.toggle_connection)
        self.connect_button.grid(row=0, column=5, padx=8)
        self.connect_reason = ttk.Label(line, foreground="#666")
        self.connect_reason.grid(row=0, column=6)
        self.port.trace_add("write", lambda *_: self.update_buttons())

        status = ttk.Frame(self.root, padding=(8, 4, 8, 0))
        status.pack(fill="x")
        self.stop_reason = ttk.Label(status, foreground="#666")  # Under STOP.
        self.stop_reason.pack(side="right")
        self.status = {}
        for key in ("left", "right", "average", "mode", "heater"):
            label = ttk.Label(status)
            label.pack(side="left", padx=(0, 16))
            self.status[key] = label
        self.banner = wrapping(tk.Label(self.root, anchor="w", justify="left", padx=8, pady=3,
                                        background="#fff0c2", foreground="black"), 20)
        self.banner_shown = False

    def build_profile_tab(self):
        tab = ttk.Frame(self.tabs, padding=6)
        self.tabs.add(tab, text="Profile")
        tab.columnconfigure(2, weight=1)
        tab.rowconfigure(2, weight=1)

        bar = ttk.Frame(tab)
        bar.grid(row=0, column=0, columnspan=3, sticky="w")
        self.tool = {}
        for key, text, action in (("read", "Read from oven", self.read_from_oven),
                                  ("save_oven", "Save to oven", self.save_to_oven),
                                  ("undo", "Undo", self.undo_last), ("open", "Open\u2026", self.open_file),
                                  ("save", "Save", self.save_file), ("import", "Import\u2026", self.import_file),
                                  ("export", "Export\u2026", self.export_file),
                                  ("copy", "Copy to slot", self.copy_to_slot)):
            button = ttk.Button(bar, text=text, command=action, width=0)
            button.pack(side="left", padx=(0, 4))
            self.tool[key] = button
        self.copy_slot = tk.StringVar(value="1")
        self.copy_box = ttk.Combobox(bar, textvariable=self.copy_slot, width=3, state="readonly",
                                     values=[str(n) for n in range(1, files.SLOTS + 1)])
        self.copy_box.pack(side="left")
        self.tool_reason = wrapping(ttk.Label(tab, foreground="#8a5300", anchor="w"))
        self.tool_reason.grid(row=1, column=0, columnspan=3, sticky="ew", pady=(2, 4))

        self.slot_list = tk.Listbox(tab, width=28, exportselection=False, activestyle="none")
        self.slot_list.grid(row=2, column=0, sticky="nsew")
        self.slot_list.bind("<<ListboxSelect>>", self.choose_slot)

        editor = ttk.Frame(tab, padding=(8, 0))
        editor.grid(row=2, column=1, sticky="nsew")
        editor.rowconfigure(3, weight=1)
        editor.columnconfigure(0, weight=1)

        line = ttk.Frame(editor)
        line.grid(row=0, column=0, sticky="w")
        ttk.Label(line, text="Name").pack(side="left")
        self.name = tk.StringVar()
        self.name_entry = tk.Entry(line, textvariable=self.name, width=20)
        self.name_entry.pack(side="left", padx=4)
        ttk.Label(line, text="1 to 18 characters", foreground="#666").pack(side="left")
        self.name.trace_add("write", lambda *_: self.edit_name())

        line = ttk.Frame(editor)
        line.grid(row=1, column=0, sticky="w", pady=4)
        self.kind_label = ttk.Label(line, width=24)
        self.kind_label.pack(side="left")
        self.blank_button = ttk.Button(line, text="Blank steps", command=self.blank)
        self.blank_button.pack(side="left")
        self.curve_button = ttk.Button(line, text="Make curve", command=self.make_curve)
        self.curve_button.pack(side="left", padx=4)
        self.kind_reason = wrapping(ttk.Label(editor, foreground="#8a5300"))
        self.kind_reason.grid(row=2, column=0, sticky="ew")

        frame, self.table = scrolled(editor, ttk.Treeview, columns=("n", "a", "b"), show="headings", height=4,
                                     selectmode="browse")
        frame.grid(row=3, column=0, sticky="nsew")
        for column, width in (("n", 50), ("a", 110), ("b", 110)):
            self.table.column(column, width=self.px(width), anchor="e", stretch=True)
        self.table.bind("<<TreeviewSelect>>", lambda _: self.fill_fields())

        fields = ttk.Frame(editor)
        fields.grid(row=4, column=0, sticky="w", pady=4)
        self.cell, self.cell_entry, self.cell_label, self.cell_limit = [], [], [], []
        for column, (text, limit) in enumerate((("Temp", "30.0 to 260.0 C"), ("Seconds", "5 to 600 s"))):
            label = ttk.Label(fields, text=text, width=8)
            label.grid(row=column, column=0, sticky="w")
            var = tk.StringVar()
            entry = tk.Entry(fields, textvariable=var, width=8)
            entry.grid(row=column, column=1, padx=4, pady=1)
            hint = ttk.Label(fields, text=limit, foreground="#666")
            hint.grid(row=column, column=2, sticky="w")
            var.trace_add("write", lambda *_, c=column: self.edit_cell(c))
            self.cell.append(var)
            self.cell_entry.append(entry)
            self.cell_label.append(label)
            self.cell_limit.append(hint)

        line = ttk.Frame(editor)
        line.grid(row=5, column=0, sticky="w")
        self.row_button = {}
        for key, text, action in (("add", "Add", self.add_row), ("delete", "Delete", self.delete_row),
                                  ("up", "Move up", lambda: self.move_row(-1)),
                                  ("down", "Move down", lambda: self.move_row(1))):
            button = ttk.Button(line, text=text, command=action, width=0)
            button.pack(side="left", padx=(0, 4))
            self.row_button[key] = button
        self.row_reason = wrapping(ttk.Label(editor, foreground="#666"))
        self.row_reason.grid(row=6, column=0, sticky="ew")
        self.problem = wrapping(ttk.Label(editor, foreground="#b00020", justify="left"))
        self.problem.grid(row=7, column=0, sticky="ew")

        right = ttk.Frame(tab)
        right.grid(row=2, column=2, sticky="nsew")
        right.columnconfigure(0, weight=1)
        right.rowconfigure(0, weight=1)
        self.graph = Graph(right, self.scale, width=self.px(320), height=self.px(240))
        self.graph.grid(row=0, column=0, sticky="nsew")
        line = ttk.Frame(right)
        line.grid(row=1, column=0, sticky="w", pady=(4, 0))
        ttk.Label(line, text="Melting point").pack(side="left")
        self.melting_choice = tk.StringVar()
        self.melting_box = ttk.Combobox(line, textvariable=self.melting_choice, width=4, state="readonly")
        self.melting_box.pack(side="left", padx=4)
        self.melting_box.bind("<<ComboboxSelected>>", lambda _: self.choose_melting())
        ttk.Label(line, text="C").pack(side="left")
        self.melting_hint = wrapping(ttk.Label(right, foreground="#666", justify="left"))
        self.melting_hint.grid(row=2, column=0, sticky="ew")
        self.stats = wrapping(ttk.Label(right, justify="left", anchor="nw"))
        self.stats.grid(row=3, column=0, sticky="ew", pady=(4, 0))

    def build_library_tab(self):
        tab = ttk.Frame(self.tabs, padding=6)
        self.tabs.add(tab, text="Library")
        tab.columnconfigure(1, weight=1)
        tab.rowconfigure(0, weight=1)
        frame, self.library_list = scrolled(tab, tk.Listbox, width=42, exportselection=False, activestyle="none")
        frame.grid(row=0, column=0, rowspan=3, sticky="nsew", padx=(0, 8))
        across = ttk.Scrollbar(frame, orient="horizontal", command=self.library_list.xview)
        across.grid(row=1, column=0, sticky="ew")
        self.library_list.configure(xscrollcommand=across.set)
        self.library_list.bind("<<ListboxSelect>>", lambda _: self.show_entry())
        self.library_graph = Graph(tab, self.scale, width=self.px(480), height=self.px(220))
        self.library_graph.grid(row=0, column=1, sticky="nsew")
        frame, self.library_info = scrolled(tab, tk.Text, height=11, width=40, wrap="word", state="disabled")
        frame.grid(row=1, column=1, sticky="nsew", pady=6)
        line = ttk.Frame(tab)
        line.grid(row=2, column=1, sticky="w")
        self.load_button = ttk.Button(line, text="Load into editor", command=self.load_entry)
        self.load_button.pack(side="left")
        ttk.Label(line, text="slot").pack(side="left", padx=4)
        self.load_slot = tk.StringVar(value="1")
        ttk.Combobox(line, textvariable=self.load_slot, width=3, state="readonly",
                     values=[str(n) for n in range(1, files.SLOTS + 1)]).pack(side="left")
        self.load_reason = ttk.Label(line, foreground="#8a5300")
        self.load_reason.pack(side="left", padx=8)
        self.entries = []

    def build_machine_tab(self):
        tab = ttk.Frame(self.tabs, padding=6)
        self.tabs.add(tab, text="Machine")
        tab.columnconfigure(0, weight=9, uniform="part")
        tab.columnconfigure(1, weight=11, uniform="part")
        tab.rowconfigure(0, weight=1)

        left = ttk.Frame(tab)
        left.grid(row=0, column=0, sticky="nsew", padx=(0, 8))
        box = ttk.LabelFrame(left, text="Back up", padding=8)
        box.pack(fill="x")
        wrapping(ttk.Label(box, justify="left", text="All settings, the heater model and the eight custom "
                           "profiles, into one file.")).pack(fill="x")
        line = ttk.Frame(box)
        line.pack(fill="x", pady=4)
        self.backup_button = ttk.Button(line, text="Back up now", command=self.back_up)
        self.backup_button.pack(side="left")
        self.backup_reason = wrapping(ttk.Label(line, foreground="#8a5300"))
        self.backup_reason.pack(side="left", fill="x", expand=True, padx=8)
        self.backup_result = wrapping(ttk.Label(box, justify="left", text=f"Backups go to {self.data}"))
        self.backup_result.pack(fill="x")

        box = ttk.LabelFrame(left, text="Restore", padding=8)
        box.pack(fill="both", expand=True, pady=(8, 0))
        self.restore_parts = {}
        for key, text in (("tuning", "Tuning: heater model, probe offsets and gains"),
                          ("other", "Other settings"), ("profiles", "The eight custom profiles")):
            var = tk.BooleanVar(value=True)
            ttk.Checkbutton(box, text=text, variable=var, command=self.update_buttons).pack(anchor="w")
            self.restore_parts[key] = var
        line = ttk.Frame(box)
        line.pack(fill="x", pady=4)
        self.restore_button = ttk.Button(line, text="Restore from file\u2026", command=self.restore_from_file)
        self.restore_button.pack(side="left")
        self.restore_reason = wrapping(ttk.Label(line, foreground="#8a5300"))
        self.restore_reason.pack(side="left", fill="x", expand=True, padx=8)
        frame, self.restore_result = scrolled(box, tk.Text, height=4, width=30, wrap="word", state="disabled")
        frame.pack(fill="both", expand=True)

        box = ttk.LabelFrame(tab, text="AUTO TUNE", padding=8)
        box.grid(row=0, column=1, sticky="nsew")
        box.columnconfigure(0, weight=1)
        box.rowconfigure(4, weight=1)
        wrapping(ttk.Label(box, justify="left", text=TUNE_NEEDS)).grid(row=0, column=0, sticky="ew")
        line = ttk.Frame(box)
        line.grid(row=1, column=0, sticky="ew", pady=4)
        self.tune_button = ttk.Button(line, text="Start AUTO TUNE", command=self.start_tune)
        self.tune_button.pack(side="left")
        self.tune_reason = wrapping(ttk.Label(line, foreground="#8a5300"))
        self.tune_reason.pack(side="left", fill="x", expand=True, padx=8)
        self.tune_live = wrapping(ttk.Label(box, justify="left"))
        self.tune_live.grid(row=2, column=0, sticky="ew")
        self.tune_note = wrapping(ttk.Label(box, justify="left", foreground="#8a5300"))
        self.tune_note.grid(row=3, column=0, sticky="ew")
        frame, self.tune_report = scrolled(box, tk.Text, height=4, width=30, wrap="word", state="disabled")
        frame.grid(row=4, column=0, sticky="nsew", pady=4)
        self.tune_saved = wrapping(ttk.Label(box, justify="left"))
        self.tune_saved.grid(row=5, column=0, sticky="ew")

    # Saved editor state

    def load_state(self):
        try:
            state = json.loads(self.state_file.read_text(encoding="utf-8-sig"))
        except FileNotFoundError:
            return None
        except (OSError, ValueError) as exc:
            self.keep_unreadable_state(exc)
            return None
        try:
            for number, slot in state["slots"].items():
                entry = self.slots[int(number)]
                for key in ("working", "oven", "last"):
                    data = slot.get(key) if key == "last" else slot[key]
                    entry[key] = data and files.Profile.from_dict(data)
                entry["file"] = slot.get("file")
                kept = slot.get("comments")
                entry["comments"] = None if kept is None else [str(line) for line in kept]
            self.builtins = {int(n): files.Profile.from_dict(p) for n, p in state.get("builtins", {}).items()}
            self.names = {int(n): name for n, name in state.get("names", {}).items()}
            kind, number = state.get("current", ["slot", 1])
            if (kind == "slot" and number in self.slots) or (kind == "builtin" and 0 <= number < 5):
                self.current = (kind, number)
            return state.get("port")
        except (AttributeError, KeyError, TypeError, ValueError, IndexError) as exc:
            self.keep_unreadable_state(exc)
            return None

    def keep_unreadable_state(self, why):
        """Unsaved edits are never thrown away: a file that cannot be read is put aside, not written over."""
        aside = self.data / f"editor-unreadable-{int(time.time())}.json"
        try:
            self.state_file.replace(aside)
        except OSError:
            return
        self.root.after_idle(self.say, f"The saved editor could not be read ({why}); it is kept in {aside}.", True)

    def keep(self):
        """Write the editor's state soon."""
        if not self.save_queued:
            self.save_queued = True
            self.root.after_idle(self.write_state)

    def write_state(self):
        self.save_queued = False
        state = {
            "port": self.device(), "current": list(self.current),
            "slots": {n: {**{key: s[key] and s[key].to_dict() for key in ("working", "oven", "last")},
                          "file": s["file"], "comments": s["comments"]}
                      for n, s in self.slots.items()},
            "builtins": {n: p.to_dict() for n, p in self.builtins.items()},
            "names": self.names,
        }
        try:
            self.data.mkdir(parents=True, exist_ok=True)
            files.write_file(self.state_file, json.dumps(state, indent=1))
        except OSError as exc:
            self.say(f"Cannot keep the editor's edits: {exc}", True)

    def close(self):
        if self.closed:
            return
        if self.choosing:
            # The chooser must end first: cancel it, and an "overwrite?" question in front of it.
            self.close_wanted = True
            self.root.tk.eval('set ::tk::Priv(button) no; set ::tk::Priv(selectFilePath) ""')
            return
        self.closed = True
        self.write_state()
        self.link.close()
        self.root.after_cancel(self.pump_id)
        self.root.destroy()

    def say(self, text, bad=False):
        self.messages.append(text)
        del self.messages[:-200]
        self.message.configure(text=text, foreground="#b00020" if bad else "black")

    # Connection

    def device(self):
        """The port named in the box: the one its label stands for, or what was typed."""
        text = self.port.get()
        return self.labels.get(text, text.strip())

    def refresh_ports(self, first=None, given=False):
        try:
            found = list(self.list_ports.comports())
        except OSError as exc:
            found = []
            self.say(f"Cannot list the serial ports: {exc}", True)
        chosen = self.device()
        present = {port.device for port in found}
        if chosen in self.present and chosen not in present:
            chosen = ""  # It was there and is gone: pulled out, or renamed.
        self.present = present
        listed = port_list(found)
        self.labels = {label: device for device, label, _ in listed}
        font = tkfont.nametofont("TkTextFont")
        widest = max((font.measure(label) for label in self.labels), default=0)
        least, most = PORT_WIDTHS
        self.port_box.configure(values=list(self.labels),
                                width=min(most, max(least, math.ceil(widest / font.measure("0")) + 1)))
        if not chosen:
            usb = [device for device, _, is_usb in listed if is_usb]
            if first and (given or first in present):
                chosen = first
            elif len(usb) == 1:
                chosen = usb[0]
            elif not usb and len(listed) == 1:
                chosen = listed[0][0]
        # Choosing a port opens nothing: only Connect does.
        self.port.set(next((label for label, device in self.labels.items() if device == chosen), chosen))

    def widen_port_list(self):
        """Tk makes the drop list as wide as the box. Make it wide enough for the longest entry."""
        font = tkfont.nametofont("TkDefaultFont")
        widest = max((font.measure(label) for label in self.labels), default=0)
        more = max(0, widest + self.px(30) - self.port_box.winfo_width())
        ttk.Style(self.root).configure("Port.TCombobox", postoffset=(0, 0, more, 0))

    def toggle_connection(self):
        if self.connected or self.connecting:
            self.link.disconnect()
            return
        device = self.device()
        try:
            baud = int(self.baud.get())
            if baud <= 0:
                raise ValueError
        except ValueError:
            self.say("The baud rate is a whole number, normally 115200.", True)
            return
        self.connecting = True
        self.say(f"Opening {device}\u2026")
        self.link.connect(device, baud)
        self.update_buttons()

    def stop(self):
        if not (self.connected or self.connecting):
            return
        if self.tune_state == "left":
            self.fit_awaited = True
        if self.tune_holds() or (self.values or {}).get("mode") == "TUNE":
            self.tune_state = "stopped"
        self.link.stop()  # First: nothing stands between the press and the wire.
        self.stop_pending = True
        self.say("Sending STOP\u2026")
        self.update_buttons()
        self.render_tune()

    # Events from the port thread

    def pump(self):
        try:
            while not self.closed:
                try:
                    event, details = self.events.get_nowait()
                except queue.Empty:
                    break
                getattr(self, f"on_{event}")(**details)
                self.seen[event] = self.seen.get(event, 0) + 1
        finally:  # One event that raises must not be the last one handled.
            if not self.closed:
                self.pump_id = self.root.after(30, self.pump)

    def on_busy(self, what):
        self.busy = what

    def on_idle(self):
        if self.busy == "Backing up" and self.backup_result.cget("text") == BACKING_UP:
            self.backup_result.configure(text=NO_BACKUP)  # STOP or a failure cut it short.
        self.busy = ""

    def on_gave_up(self, what):
        pass  # STOP's own result says what happened; on_idle tidies up.

    def on_dropped(self, what):
        """A job STOP or Disconnect removed before it started."""
        if what == "Backing up":
            self.backup_result.configure(text=NO_BACKUP)
        elif what == "Restoring":
            set_text(self.restore_result, "Nothing was sent: STOP, Disconnect or a lost link came first.")
        elif what == "Starting AUTO TUNE":
            self.tune_not_asked()

    def tune_not_asked(self):
        if self.tune_state == "asked":
            self.tune_state = ""
            self.update_buttons()

    def on_connected(self, device):
        self.connected, self.connecting, self.loaded = True, False, False
        self.values, self.silent, self.firmware, self.stop_unconfirmed = None, False, None, ""
        self.cut_short = ""
        self.say(f"Opened {device}. Reading the oven\u2026")
        self.keep()
        self.render_status()

    def on_disconnected(self, message, lost):
        self.connected = self.connecting = self.loaded = False
        self.values, self.silent, self.firmware = None, False, None  # A STOP that failed stays in the banner.
        self.fit_awaited = False
        if self.tune_holds():
            self.tune_state = ""
            message += " A tune report sent while disconnected cannot be read back."
        if self.cut_short:
            message, self.cut_short = f"{message} {self.cut_short}", ""
        self.say(message, lost or "Disconnected" not in message)
        if lost:
            self.refresh_ports()
        self.render_status()

    def on_silent(self):
        first = not self.silent
        self.silent = True
        self.tune_not_asked()
        if first:
            self.say("No answer from the oven. Check it is switched on, the cable and the baud rate (115200). "
                     "Still trying.", True)
        self.render_status()

    def on_restarted(self, what):
        unfinished = what not in ("", "Reading the oven")  # Reading it starts again by itself.
        self.say("The oven restarted." + (f" \"{what}\" was not finished." if unfinished else ""), True)
        if self.tune_holds() or self.fit_awaited:
            self.tune_state, self.fit_awaited = "", False
            self.update_buttons()
            self.render_tune()

    def on_error(self, message):
        self.say(message, True)
        self.tune_not_asked()

    def on_values(self, values):
        answered_again = self.silent
        self.values, self.silent = values, False
        if values["mode"] == "STANDBY":
            self.stop_unconfirmed = ""
        if values["stop"]:  # The oven stopped it: no report comes.
            self.fit_awaited = False
            if self.tune_state in ("running", "left"):
                self.tune_state = ""
        if values["mode"] == "TUNE":
            if self.tune_state != "running" and not self.stop_pending:
                self.tune_state, self.tune_since = "running", time.monotonic()
        elif self.tune_state == "running":
            self.tune_state = "left"
        if answered_again:
            self.say("The oven answers again.")
        self.render_status()

    def on_about(self, firmware):
        self.firmware = firmware
        self.render_status()

    def on_names(self, names):
        self.names = names
        self.keep()
        self.render_slot_list()

    def on_builtin(self, number, profile, asked):
        self.builtins[number] = profile
        self.keep()
        if asked:
            self.say(f"Read the built-in {profile.name} from the oven.")
        self.render()

    def take_from_oven(self, slot, profile):
        """What the oven holds now. An edited copy is left alone."""
        entry = self.slots[slot]
        working, before = entry["working"], self.known(slot)
        entry["oven"], entry["last"] = profile.copy(), None
        if working is None or files.same(working, before):
            if not files.same(working, profile):
                if working is not None:
                    self.remember(("slot", slot), replaced=True)
                entry["working"], entry["file"], entry["comments"] = profile.copy(), None, None

    def on_slots(self, slots):
        for slot, profile in slots.items():
            self.take_from_oven(slot, profile)
            self.names[len(files.BUILTIN_NAMES) + slot - 1] = profile.name
        self.keep()
        self.render()

    def on_loaded(self):
        self.loaded = True
        edited = [str(n) for n in self.slots if self.edited(n)]
        note = f" Your unsaved edits in slot {', '.join(edited)} are kept." if edited else ""
        self.say(f"Connected. Read the oven's profiles.{note}")
        self.update_buttons()

    def on_slot_read(self, slot, profile):
        entry = self.slots[slot]
        if not files.same(entry["working"], profile):
            self.remember(("slot", slot), replaced=True)
            entry["working"], entry["file"], entry["comments"] = profile.copy(), None, None
        entry["oven"], entry["last"] = profile.copy(), None
        self.keep()
        self.say(f"Read slot {slot} from the oven.")
        self.render()

    def on_saved(self, slot, ok, profile, message):
        if ok:
            self.slots[slot]["oven"], self.slots[slot]["last"] = profile.copy(), None
            self.names[len(files.BUILTIN_NAMES) + slot - 1] = profile.name
            self.keep()
        self.say(message, not ok)
        self.render()

    def on_cut_short(self, slots, message):
        for slot in slots:  # What the oven holds there is not known now; the port thread reads it again.
            entry = self.slots[slot]
            if entry["oven"] is not None:
                entry["last"], entry["oven"] = entry["oven"], None
        self.cut_short = message
        self.say(message, True)
        self.keep()
        self.render()

    def on_backed_up(self, path, message):
        self.backup_result.configure(text=message)
        self.say(message, path is None)

    def on_progress(self, text):
        self.say(text)
        set_text(self.restore_result, text)

    def on_restored(self, ok, written, message):
        set_text(self.restore_result, message)
        self.say(message, not ok)

    def on_stop_result(self, ok, message):
        self.stop_pending = False
        self.stop_unconfirmed = "" if ok else message
        if self.connected or ok:
            self.say(f"{message} {self.cut_short}".rstrip(), not ok or bool(self.cut_short))
        # Otherwise the banner says how STOP went, and the line below keeps why the connection ended.
        self.cut_short = ""
        self.render_status()

    def on_tune_started(self):
        self.fit_awaited = False  # A new tune: an earlier fit is thrown away.
        if self.tune_state != "stopped":
            self.tune_state, self.tune_since = "running", time.monotonic()
        set_text(self.tune_report, "")
        self.show_line(self.tune_saved, "")
        self.say("AUTO TUNE started. Stay beside the oven.")
        self.update_buttons()
        self.render_tune()

    def on_tune_refused(self, message):
        self.tune_state = ""
        self.say(message, True)
        self.update_buttons()
        self.render_tune()

    def on_tune_report(self, lines, path, error):
        self.tune_state, self.fit_awaited = "reported", False
        set_text(self.tune_report, "\n".join(lines))
        saved = f"Report kept in {path}" if path else f"Could not keep the report: {error}"
        self.show_line(self.tune_saved, saved)
        self.say(f"AUTO TUNE report received. {saved}", path is None)
        self.update_buttons()
        self.render_tune()

    # Drawing what is known

    def running(self):
        values = self.values
        return bool(values) and (values["mode"] != "STANDBY" or bool(values["heat"]))

    def render_status(self):
        values = self.values or {}
        for key, text in (("left", "Left Temp"), ("right", "Right Temp"), ("average", "Average Temp")):
            self.status[key].configure(text=f"{text}: {shown(values.get(key))}")
        self.status["mode"].configure(text=f"Mode: {values.get('mode', chr(0x2013))}")
        heater = "\u2013" if values.get("heat") is None else "on" if values["heat"] else "off"
        fan = "\u2013" if values.get("fan") is None else "on" if values["fan"] else "off"
        self.status["heater"].configure(text=f"Heater: {heater}  Fan: {fan}")
        self.firmware_label.configure(text=f"Firmware: {self.firmware}" if self.firmware else "")
        for label in self.status.values():
            label.configure(foreground="#888" if self.silent else "black")

        text, colour = "", "#fff0c2"
        if self.stop_unconfirmed:
            text, colour = self.stop_unconfirmed, "#ffc9c9"
        elif self.connected and self.silent:
            text = "The oven is not answering. The readings above are old."
        elif values.get("stop"):
            text, colour = (f"The oven shows a stop: {values['stop']}. Press OK on the oven to acknowledge it.",
                            "#ffc9c9")
        elif self.running():
            text = (f"The oven is running (mode {values['mode']}). Closing or disconnecting leaves it running. "
                    "STOP ends the run.")
        self.banner.configure(text=text, background=colour)
        if text and not self.banner_shown:
            self.banner.pack(fill="x", padx=8, pady=(4, 0), before=self.tabs)
        elif not text and self.banner_shown:
            self.banner.pack_forget()
        self.banner_shown = bool(text)
        self.update_buttons()
        self.render_tune()

    def render_tune(self):
        values = self.values
        live = ""
        if values:
            heat = "\u2013" if values["heat"] is None else "on" if values["heat"] else "off"
            fan = "\u2013" if values["fan"] is None else "on" if values["fan"] else "off"
            power = "" if values["power"] is None else f", power {values['power']} %"
            live = (f"Oven: mode {values['mode']}, heater {heat}, fan {fan}{power}\n"
                    f"Left Temp {shown(values['left'])}, Right Temp {shown(values['right'])}")
            if self.tune_state == "running":
                live += f", tune running {clock(time.monotonic() - self.tune_since)}"
        self.show_line(self.tune_live, live)
        note = {
            "left": "The oven no longer reports TUNE. If the run reached its end, the report comes after the fit, "
                    "with the heater off; stay connected. A tune ended early sends none, and a new tune now would "
                    "throw away a fit still under way.",
            "stopped": "STOP was pressed during the tune. A tune stopped while heating saves nothing and sends no "
                       "report; a fit already under way still finishes and reports.",
        }.get(self.tune_state, "")
        self.show_line(self.tune_note, note)

    def show_line(self, label, text):
        """A line that takes no room when it has nothing to say."""
        label.configure(text=text)
        label.grid() if text else label.grid_remove()

    def known(self, slot):
        """What the oven held in a slot when last seen."""
        entry = self.slots[slot]
        return entry["last"] if entry["oven"] is None else entry["oven"]

    def tune_holds(self):
        """A tune is asked for or under way and its report may still come."""
        return self.tune_state in ("asked", "running", "left")

    def edited(self, slot):
        entry = self.slots[slot]
        return entry["working"] is not None and not files.same(entry["working"], self.known(slot))

    def slot_name(self, slot):
        profile = self.slots[slot]["working"]
        if profile is not None:
            return profile.name
        return self.names.get(len(files.BUILTIN_NAMES) + slot - 1, "(not read)")

    def rows(self):
        return [("slot", n) for n in self.slots] + [("builtin", n) for n in range(len(files.BUILTIN_NAMES))]

    def render_slot_list(self):
        lines = [f"{n}  {self.slot_name(n)}{'  *' if self.edited(n) else ''}" for n in self.slots]
        for number, default in enumerate(files.BUILTIN_NAMES):
            name = self.builtins[number].name if number in self.builtins else self.names.get(number, default)
            lines.append(f"Built-in  {name}")
        if list(self.slot_list.get(0, "end")) != lines:
            self.slot_list.delete(0, "end")
            self.slot_list.insert("end", *lines)
        self.slot_list.selection_clear(0, "end")
        self.slot_list.selection_set(self.rows().index(self.current))

    def choose_slot(self, _event=None):
        chosen = self.slot_list.curselection()
        if not chosen or self.rows()[chosen[0]] == self.current:
            return
        self.select(self.rows()[chosen[0]])

    def select(self, key):
        self.current = key
        self.undo_mark = None
        if key[0] == "slot":
            self.load_slot.set(str(key[1]))
        self.keep()
        self.table.selection_set(())
        self.render()

    def profile(self, key=None):
        kind, number = key or self.current
        return self.slots[number]["working"] if kind == "slot" else self.builtins.get(number)

    def writable(self):
        return self.current[0] == "slot"

    def selected_row(self):
        chosen = self.table.selection()
        return int(chosen[0]) if chosen else None

    def render(self, row=None):
        """Everything the Profile tab shows, from the chosen profile."""
        profile = self.profile()
        if row is None:
            row = self.selected_row()
        self.filling = True
        if self.name.get() != (profile.name if profile else ""):
            self.name.set(profile.name if profile else "")
        curve = bool(profile) and profile.kind == "curve"
        for column, text in (("n", "Point" if curve else "Step"), ("a", "At s" if curve else "Temp C"),
                             ("b", "Temp C" if curve else "Seconds")):
            self.table.heading(column, text=text)
        self.table.delete(*self.table.get_children())
        count = len(profile.rows) if profile else 0
        for index in range(count):
            cells = profile.rows[index]
            values = (index + 1, index * files.CURVE_SECONDS, cells[0]) if curve else (index + 1, *cells)
            self.table.insert("", "end", iid=str(index), values=values)
        if count:
            row = min(row if row is not None else 0, count - 1)
            self.table.selection_set(str(row))
            self.table.see(str(row))
        self.filling = False
        self.fill_fields()
        self.render_slot_list()
        self.render_derived()

    def fill_fields(self):
        profile, row = self.profile(), self.selected_row()
        curve = bool(profile) and profile.kind == "curve"
        self.filling = True
        cells = profile.rows[row] if profile and row is not None and row < len(profile.rows) else []
        for column in (0, 1):
            value = cells[column] if column < len(cells) else ""
            if self.cell[column].get() != value:
                self.cell[column].set(value)
        self.cell_limit[0].configure(text="1 to 260 whole C" if curve else "30.0 to 260.0 C")
        for widget in (self.cell_label[1], self.cell_entry[1], self.cell_limit[1]):
            widget.grid_remove() if curve else widget.grid()
        self.filling = False
        self.undo_mark = None
        self.update_editor_buttons()
        self.draw_graph()

    def draw_graph(self):
        profile = self.profile()
        builtin = self.current[1] if self.current[0] == "builtin" else None
        melting, _ = files.melting_line(profile, builtin)
        row = self.selected_row()
        mark = None
        if profile and row is not None:
            mark = row if profile.kind == "curve" else row + 1
        self.graph.show(files.vertices(profile) if profile else [], melting, mark)

    def render_derived(self):
        """What follows from the values: problems, numbers, graph and buttons."""
        profile = self.profile()
        builtin = self.current[1] if self.current[0] == "builtin" else None
        found = files.problems(profile) if profile and builtin is None else []
        self.problem.configure(text="\n".join(found[:3]) + (f"\nand {len(found) - 3} more" if len(found) > 3 else ""))
        self.name_entry.configure(background=BAD if profile and builtin is None and
                                  files.name_problem(profile.name) else "white")
        if profile is None:
            if builtin is not None:
                text = "Connect to read this built-in from the oven."
            else:
                text = "Nothing in this slot yet. Read it from the oven, open a file or pick from the Library."
        else:
            melting, origin = files.melting_line(profile, builtin)
            numbers = files.stats(profile, melting)
            text = (f"Total time {clock(numbers['total'])}   Peak {numbers['peak']:g} C\n"
                    f"Steepest rise {numbers['rise']:.2f} C/s   Steepest fall {numbers['fall']:.2f} C/s\n")
            if melting is not None:
                text += f"Set temperature above melting ({melting} C, {origin}): {numbers['above']:.0f} s\n"
            text += ("Drawn from 25 C; a curve starts from the oven's own temperature." if profile.kind == "curve"
                     else "Drawn from a 25 C start.")
        self.stats.configure(text=text)
        self.show_melting(profile, builtin)
        self.draw_graph()
        self.update_buttons()

    def show_melting(self, profile, builtin):
        melting, _ = files.melting_line(profile, builtin)
        choices = sorted({*files.MELTING_CHOICES, *([] if melting is None else [melting])})
        self.melting_box.configure(values=[str(value) for value in choices])
        self.melting_choice.set("" if melting is None else str(melting))
        pickable = builtin is None and profile is not None
        self.melting_box.state(["!disabled"] if pickable else ["disabled"])
        hint = "Fixed for this built-in." if builtin is not None else "For the graph only: not sent to the oven."
        if builtin is None and profile is not None and profile.melting is not None:
            rule = files.melting_from_peak(files.stats(profile)["peak"])
            if rule != profile.melting:
                hint += f" The oven uses {rule} C."
        self.melting_hint.configure(text=hint)

    def choose_melting(self):
        profile = self.profile()
        if not self.writable() or profile is None or not self.melting_choice.get():
            return
        value = int(self.melting_choice.get())
        if profile.melting != value:  # Choosing the value already guessed fixes it too.
            self.remember()
            profile.melting = value
            self.keep()
            self.render_derived()

    def update_editor_buttons(self):
        profile, row = self.profile(), self.selected_row()
        editable = self.writable() and profile is not None
        curve = editable and profile.kind == "curve"
        count = len(profile.rows) if profile else 0
        low, high = (files.MIN_POINTS, files.MAX_POINTS) if curve else (1, files.MAX_STEPS)
        states = {"add": editable and count < high, "delete": editable and row is not None and count > low,
                  "up": editable and row is not None and row > 0,
                  "down": editable and row is not None and row < count - 1}
        for key, button in self.row_button.items():
            button.state(["!disabled"] if states[key] else ["disabled"])
        what = "points" if curve else "steps"
        reason = ""
        if not self.writable():
            reason = "Built-ins are read only. Copy to slot makes one you can edit."
        elif profile is None:
            reason = "No profile here yet."
        else:
            reason = f"{count} {what}; {low} to {high}."
            if count >= high:
                reason += f" Add: {high} is the most."
            if count <= low:
                reason += f" Delete: {low} is the fewest."
        self.row_reason.configure(text=reason)
        self.name_entry.configure(state="normal" if editable else "readonly")
        for entry in self.cell_entry:
            entry.configure(state="normal" if editable and row is not None else "readonly")
        for column, entry in enumerate(self.cell_entry):
            value = self.cell[column].get()
            bad = None
            if editable and row is not None and (column == 0 or not curve):
                check = files.point_problem if curve else files.temp_problem if column == 0 else files.seconds_problem
                bad = check(value)
            entry.configure(background=BAD if bad else "white")

        self.kind_label.configure(text="" if profile is None else
                                  "Curve: a point each 10 s" if profile.kind == "curve" else "Steps")
        self.blank_button.state(["!disabled"] if self.writable() else ["disabled"])
        why = ""
        if not self.writable():
            why = ""
        elif profile is None:
            why = "Make curve: no profile here yet."
        elif profile.kind == "curve":
            why = "Make curve: this is a curve already."
        elif files.problems(profile):
            why = "Make curve: fix the steps first."
        elif files.stats(profile)["total"] > (files.MAX_POINTS - 1) * files.CURVE_SECONDS:
            why = "Make curve: a curve lasts 470 s at most."
        self.curve_button.state(["disabled"] if why or not self.writable() else ["!disabled"])
        self.kind_reason.configure(text=why)

    def update_buttons(self):
        if not hasattr(self, "tune_button"):
            return  # Still being built.
        profile = self.profile()
        live = self.connected
        self.connect_button.configure(text="Disconnect" if self.connected or self.connecting else "Connect")
        choosable = not (self.connected or self.connecting)
        self.port_box.state(["!disabled"] if choosable else ["disabled"])
        self.baud_box.state(["!disabled"] if choosable else ["disabled"])
        no_port = choosable and not self.device()
        self.connect_button.state(["disabled"] if no_port else ["!disabled"])
        self.connect_reason.configure(text="Choose a port." if no_port else "")
        can_stop = self.connected or self.connecting
        self.stop_button.configure(state="normal" if can_stop else "disabled",
                                   background="#c62828" if can_stop else "#b0b0b0")
        self.stop_reason.configure(text="" if can_stop else "STOP needs a connection")

        values = self.values or {}
        offline = "" if live else "not connected"
        refused = offline or ("the oven is running" if self.running() else
                              "a stop is showing on the oven" if values.get("stop") else "")
        builtin = not self.writable()
        invalid = "there is no profile" if profile is None else \
            "fix the values marked below" if not builtin and files.problems(profile) else ""
        chooser = CHOOSER_OPEN if self.choosing else ""
        asks = builtin or not self.slots[self.current[1]]["file"]  # Save opens a chooser.
        reasons = {
            "read": offline,
            "save_oven": "built-ins cannot be written" if builtin else invalid or refused,
            "undo": "" if self.undo.get(self.current) else "nothing to undo",
            "open": "built-ins are read only" if builtin else chooser,
            "save": invalid or (chooser if asks else ""),
            "import": "built-ins are read only" if builtin else chooser,
            "export": invalid or chooser,
            "copy": "only for a built-in" if not builtin else "" if profile is not None else "read it first",
        }
        for key, button in self.tool.items():
            button.state(["disabled"] if reasons[key] else ["!disabled"])
        self.copy_box.state(["!disabled"] if not reasons["copy"] else ["disabled"])
        grouped = {}
        for key, reason in reasons.items():
            if reason:
                grouped.setdefault(reason, []).append(str(self.tool[key].cget("text")).rstrip("\u2026"))
        self.tool_reason.configure(text="   ".join(f"{', '.join(names)}: {reason}."
                                                   for reason, names in grouped.items()))

        why = "Not connected." if not live else TUNE_HOLDS if self.tune_holds() else ""
        self.backup_button.state(["disabled"] if why else ["!disabled"])
        self.backup_reason.configure(text=why)
        why = self.restore_refusal() or ("A file window is open." if self.choosing else "")
        self.restore_button.state(["disabled"] if why else ["!disabled"])
        if not why and self.fit_awaited and self.restore_parts["tuning"].get():
            why = "A tune report is still awaited: restoring tuning now would discard that fit."
        self.restore_reason.configure(text=why)

        why = ""
        if not live:
            why = "Not connected."
        elif self.values is None or self.silent:
            why = "Waiting for the oven's readings."
        elif values["stop"]:
            why = "A stop is showing on the oven: press OK there."
        elif self.running():
            why = "The oven is running."
        elif values["left"] is None or values["right"] is None:
            why = "A probe has no valid reading."
        elif values["left"] >= 40 or values["right"] >= 40:
            why = f"Left {values['left']:.1f} C, right {values['right']:.1f} C: both sides must be under 40 C."
        elif self.tune_state == "asked":
            why = "Asked; waiting for the oven."
        self.tune_button.state(["disabled"] if why else ["!disabled"])
        self.tune_reason.configure(text=why)

    def restore_refusal(self):
        """Why nothing can be restored now, or ""."""
        values = self.values or {}
        return "Not connected." if not self.connected else \
            "Choose what to restore." if not any(v.get() for v in self.restore_parts.values()) else \
            TUNE_HOLDS_TOO if self.tune_holds() else \
            "The oven is running." if self.running() else \
            "A stop is showing on the oven." if values.get("stop") else ""

    # Editing

    def remember(self, key=None, replaced=False):
        """Keep the profile as it is now, for Undo. When all of it is about to be replaced, its file goes with it."""
        key = key or self.current
        entry = self.slots[key[1]]
        profile = entry["working"]
        stack = self.undo.setdefault(key, [])
        origin = (entry["file"], entry["comments"]) if replaced else SAME_FILE
        stack.append((None if profile is None else profile.copy(), origin))
        del stack[:-UNDO_LIMIT]
        self.undo_mark = None

    def changed(self, row=None):
        self.keep()
        self.render(row)

    def edit_name(self):
        profile = self.profile()
        if self.filling or not self.writable() or profile is None or profile.name == self.name.get():
            return
        mark = (self.current, "name")
        if self.undo_mark != mark:
            self.remember()
            self.undo_mark = mark
        profile.name = self.name.get()
        self.keep()
        self.render_slot_list()
        self.render_derived()

    def edit_cell(self, column):
        profile, row = self.profile(), self.selected_row()
        if self.filling or not self.writable() or profile is None or row is None:
            return
        if column >= len(profile.rows[row]) or profile.rows[row][column] == self.cell[column].get():
            return
        mark = (self.current, row, column)
        if self.undo_mark != mark:
            self.remember()
            self.undo_mark = mark
        profile.rows[row][column] = self.cell[column].get()
        curve = profile.kind == "curve"
        values = (row + 1, row * files.CURVE_SECONDS, profile.rows[row][0]) if curve else (row + 1, *profile.rows[row])
        self.table.item(str(row), values=values)
        self.keep()
        self.update_editor_buttons()
        self.render_slot_list()
        self.render_derived()

    def add_row(self):
        profile, row = self.profile(), self.selected_row()
        row = len(profile.rows) - 1 if row is None else row
        self.remember()
        if profile.kind == "curve":
            profile.rows.insert(row + 1, list(profile.rows[row]) if profile.rows else ["25"])
        else:
            # As on the oven: a 30 s step at the chosen step's temperature.
            profile.rows.insert(row + 1, [profile.rows[row][0] if profile.rows else "150.0", "30"])
        self.changed(row + 1)

    def delete_row(self):
        profile, row = self.profile(), self.selected_row()
        self.remember()
        del profile.rows[row]
        self.changed(max(0, row - 1) if row >= len(profile.rows) else row)

    def move_row(self, by):
        profile, row = self.profile(), self.selected_row()
        self.remember()
        profile.rows[row], profile.rows[row + by] = profile.rows[row + by], profile.rows[row]
        self.changed(row + by)

    def replace(self, profile, key=None, converted=False):
        """Put a whole profile into a slot's editor. Undo brings back what was there. Unless it is only the same
        profile converted, the slot's file is forgotten: Save then asks for a name and writes over nothing."""
        key = key or self.current
        self.remember(key, replaced=not converted)
        entry = self.slots[key[1]]
        entry["working"] = profile
        if not converted:
            entry["file"] = entry["comments"] = None
        self.keep()
        self.select(key)

    def blank(self):
        name = self.slot_name(self.current[1])
        self.replace(files.blank_steps(name if not files.name_problem(name) else "NEW PROFILE"))

    def make_curve(self):
        profile = self.profile()
        points = files.vertices(profile)
        count = max(2, int((points[-1][0] + files.CURVE_SECONDS / 2) // files.CURVE_SECONDS) + 1)
        values, index = [], 0
        for number in range(min(count, files.MAX_POINTS)):
            at = min(number * files.CURVE_SECONDS, points[-1][0])
            while index + 2 < len(points) and points[index + 1][0] <= at:
                index += 1
            (start, low), (end, high) = points[index], points[index + 1]
            values.append([str(int(low + (high - low) * (at - start) / (end - start) + 0.5))])
        self.replace(files.Profile(profile.name, "curve", values, profile.melting), converted=True)

    def undo_last(self):
        stack = self.undo.get(self.current)
        if not stack:
            return
        entry = self.slots[self.current[1]]
        entry["working"], origin = stack.pop()
        if origin is not SAME_FILE:
            entry["file"], entry["comments"] = origin
        self.undo_mark = None
        self.changed()

    def copy_to_slot(self):
        profile = self.profile().copy()
        profile.melting = files.BUILTIN_MELTING[self.current[1]]
        slot = int(self.copy_slot.get())
        self.replace(profile, ("slot", slot))
        self.say(f"Copied {profile.name} into the editor for slot {slot}. Save to oven to store it there.")

    # Oven and files

    def read_from_oven(self):
        kind, number = self.current
        if kind == "slot":
            self.link.read_slot(number)
        else:
            self.link.read_builtin(number)

    def save_to_oven(self):
        profile = self.profile()
        self.say(f"Saving slot {self.current[1]}\u2026")
        self.link.save_slot(self.current[1], profile)

    def choose(self, ask, **options):
        """Ask for a file. The window stays usable meanwhile, for STOP; one chooser at a time."""
        if self.choosing:
            return ""
        ours = tk_file_window(self.root)
        self.choosing = True
        self.update_buttons()
        if ours:
            self.root.tk.eval(NO_GRAB)
        try:
            return ask(**options)
        finally:
            self.choosing = False
            if ours:
                self.root.tk.eval(GRAB_AGAIN)
            if self.close_wanted:
                self.close()
            else:
                self.update_buttons()

    def open_file(self):
        self.take_file("Open a profile", [("Profiles", "*.txt"), ("All files", "*")], keep_path=True)

    def import_file(self):
        self.take_file("Import a profile", [("CSV or profile", "*.csv *.txt"), ("All files", "*")], keep_path=False)

    def in_library(self, path):
        folders = (self.library_folder.resolve(), (HERE / "profiles").resolve())
        return Path(path).resolve().parent in folders

    def take_file(self, title, kinds, keep_path):
        slot = self.current[1]  # The slot chosen now, whatever is looked at while the chooser is open.
        path = self.choose(self.ask_open, title=title, filetypes=kinds)
        if not path or self.closed:
            return
        try:
            profile, note = files.load_file(path, slot)
            # Save writes back only to a file that was opened and holds this profile alone, never over one that was
            # imported or one of the library's.
            opened = keep_path and Path(path).suffix.lower() != ".csv"
            kept = files.kept_comments(path) if opened else None
        except (OSError, t962.InputError) as exc:
            self.say(f"Not loaded: {exc}", True)
            return
        self.replace(profile, ("slot", slot))
        entry = self.slots[slot]
        entry["comments"] = kept
        entry["file"] = str(path) if kept is not None and not self.in_library(path) else None
        self.keep()
        self.update_buttons()
        self.say(f"Loaded {path} into slot {slot}. {note}".rstrip())

    def write_profile(self, path, key, kept=None):
        try:
            files.write_file(path, files.export_text(path, self.profile(key), kept))
        except (OSError, t962.InputError) as exc:
            self.say(f"Not written: {exc}", True)
            return False
        self.say(f"Written: {path}")
        return True

    def save_file(self):
        key = kind, number = self.current
        path = self.slots[number]["file"] if kind == "slot" else None
        if not path:
            path = self.choose(self.ask_save, title="Save the profile", defaultextension=".txt",
                               initialfile=suggested_name(self.profile().name, ".txt"),
                               filetypes=[("Profiles", "*.txt")])
        if not path or self.closed:
            return
        kept = self.slots[number]["comments"] if kind == "slot" else None
        if self.write_profile(path, key, kept) and kind == "slot" and Path(path).suffix.lower() != ".csv":
            self.slots[number]["file"] = str(path)
            self.keep()
            self.update_buttons()

    def export_file(self):
        key = self.current
        path = self.choose(self.ask_save, title="Export the profile", defaultextension=".csv",
                           initialfile=suggested_name(self.profile().name, ".csv"),
                           filetypes=[("CSV: seconds, C", "*.csv"), ("Profiles", "*.txt")])
        if path and not self.closed:
            self.write_profile(path, key)

    # Library

    def load_library(self):
        self.entries = files.load_library(self.library_folder)
        self.library_list.delete(0, "end")
        for entry in self.entries:
            self.library_list.insert("end", entry.title + ("  (cannot read)" if entry.error else ""))
        if self.entries:
            self.library_list.selection_set(0)
        self.show_entry()

    def chosen_entry(self):
        chosen = self.library_list.curselection()
        return self.entries[chosen[0]] if chosen else None

    def show_entry(self):
        entry = self.chosen_entry()
        if entry is None:
            why = f"No profiles in {self.library_folder}" if not self.entries else "Pick a profile."
            set_text(self.library_info, why)
            self.library_graph.show([])
        else:
            lines = [entry.title, ""]
            if entry.error:
                lines.append(f"Cannot read this file: {entry.error}")
            for label, value in (("Source", entry.source),
                                 ("Melting point", f"{entry.melting} C" if entry.melting else ""),
                                 ("Sheet peak", entry.sheet_peak), ("Our peak", entry.our_peak),
                                 ("Status", entry.status)):
                if value:
                    lines.append(f"{label}: {value}")
            lines.extend(f"Note: {note}" for note in entry.notes)
            lines.append(f"File: {entry.path.name}")
            set_text(self.library_info, "\n".join(lines))
            profile = entry.profile
            melting = None if profile is None else files.melting_line(profile)[0]
            self.library_graph.show(files.vertices(profile) if profile else [], melting)
        usable = entry is not None and entry.profile is not None
        self.load_button.state(["!disabled"] if usable else ["disabled"])
        self.load_reason.configure(text="" if usable else "No profile to load.")

    def load_entry(self):
        entry = self.chosen_entry()
        if entry is None or entry.profile is None:
            return
        slot = int(self.load_slot.get())
        self.replace(entry.profile.copy(), ("slot", slot))
        self.tabs.select(0)
        self.say(f"Loaded \"{entry.title}\" into the editor for slot {slot}. Save to oven to store it there.")

    # Machine

    def back_up(self):
        self.backup_result.configure(text=BACKING_UP)
        self.link.backup()

    def restore_from_file(self):
        path = self.choose(self.ask_open, title="Restore a backup", initialdir=str(self.data),
                           filetypes=[("Oven backups", "*.txt"), ("All files", "*")])
        if not path or self.closed:
            return
        why = self.restore_refusal()  # The oven may have changed while the chooser was open.
        if why:
            set_text(self.restore_result, f"Nothing was sent. {why}")
            self.say(f"Nothing was sent. {why}", True)
            return
        try:
            backup = files.parse_backup(path)  # The whole file, before anything is sent.
        except (OSError, t962.InputError) as exc:
            set_text(self.restore_result, f"Nothing was sent. {exc}")
            self.say(f"Nothing was sent. {exc}", True)
            return
        parts = {key: var.get() for key, var in self.restore_parts.items()}
        set_text(self.restore_result, f"Restoring from {path}\u2026")
        self.link.restore(backup, parts["tuning"], parts["other"], parts["profiles"])

    def start_tune(self):
        self.tune_state = "asked"
        self.update_buttons()
        self.link.tune()


def arguments(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="put this port in the list's box; Connect still has to be pressed")
    parser.add_argument("--data", default=str(Path.home() / "t962"),
                        help="folder for backups, tune reports and the editor's state (default: ~/t962)")
    parser.add_argument("--library", default=str(HERE / "profiles"), help="folder of library profiles")
    return parser.parse_args(argv)


def main(argv=None):
    args = arguments(argv)
    try:
        import serial
        from serial.tools import list_ports
    except ImportError:
        show_error(install_advice())
        return 2
    declare_dpi_aware()
    try:
        root = tk.Tk()
    except tk.TclError as exc:
        print(f"cannot open a window: {exc}", file=sys.stderr)
        return 2
    app = App(root, serial, list_ports, args.data, args.library, args.port)
    try:
        root.mainloop()
    except KeyboardInterrupt:
        app.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
