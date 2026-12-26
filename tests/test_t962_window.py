#!/usr/bin/env python3
"""Drive the window's real widgets against the host-built firmware. Needs a display:

    xvfb-run -a python3 tests/test_t962_window.py build/host/oven

File choosers are replaced by the paths the test picks. Every port is a pseudo-terminal the test made."""

from contextlib import contextmanager
import json
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace

import gui_fixtures as fixtures
from gui_fixtures import DAMAGED, FLUSH, VALUES, cli, host_oven, scripted_oven
import serial_guard

import t962_files as files
import t962_gui
import t962_link

SIZES = ("1100x720", "900x600")


class Window:
    def __init__(self, data, port, library=None, ports=None, prepare=None):
        import serial
        import tkinter as tk
        self.ports = [port] if ports is None else ports  # Names, or whole listing entries.
        listed = SimpleNamespace(comports=lambda: [fixtures.listed_port(p) if isinstance(p, str) else p
                                                   for p in self.ports])
        self.root = tk.Tk()
        if prepare:
            prepare(self.root)
        self.app = t962_gui.App(self.root, serial, listed, data, library or fixtures.TOOLS / "profiles", port)
        self.root.geometry("1100x720+0+0")
        self.failures = []
        self.root.report_callback_exception = lambda *exc: self.failures.append(exc)
        self.root.update()

    def until(self, predicate, what):
        """Run the window until a state is reached."""
        fixtures.waiting[0] = what
        while not predicate():
            self.check()
            self.root.update()
            time.sleep(0.005)
        self.root.update()
        self.check()

    def check(self):
        if self.failures:
            raise AssertionError(f"the window raised: {self.failures[0][1]!r}") from self.failures[0][1]

    def press(self, button):
        assert not button.instate(["disabled"]), f"{button.cget('text')} is disabled"
        button.invoke()
        self.root.update()

    def disabled(self, button):
        self.root.update()
        return button.instate(["disabled"])

    def connect(self):
        self.press(self.app.connect_button)
        self.until(lambda: self.app.loaded, "the oven to be read")
        self.until(lambda: self.app.values is not None, "readings")

    def saw(self, text):
        return any(text in message for message in self.app.messages)

    def pick(self, listbox, index):
        listbox.selection_clear(0, "end")
        listbox.selection_set(index)
        listbox.event_generate("<<ListboxSelect>>")
        self.root.update()

    def slot(self, number):
        self.pick(self.app.slot_list, number - 1)
        assert self.app.current == ("slot", number)

    def builtin(self, number):
        self.pick(self.app.slot_list, files.SLOTS + number)
        assert self.app.current == ("builtin", number)

    def type(self, entry, text):
        assert str(entry.cget("state")) == "normal", "the field is read only"
        entry.delete(0, "end")
        entry.insert(0, text)
        self.root.update()

    def row(self, index):
        self.app.table.selection_set(str(index))
        self.root.update()

    def step(self, index, temp, seconds=None):
        self.row(index)
        self.type(self.app.cell_entry[0], temp)
        if seconds is not None:
            self.type(self.app.cell_entry[1], seconds)

    def working(self, number):
        return self.app.slots[number]["working"]

    def text(self, widget):
        return widget.get("1.0", "end").strip()

    def all_text(self):
        """Every label and button caption in the window."""
        found, widgets = [], [self.root]
        while widgets:
            widget = widgets.pop()
            widgets.extend(widget.winfo_children())
            if "text" in (widget.keys() or ()):
                found.append(str(widget.cget("text")))
        return found

    def clipped(self):
        """Controls that are cut off or squeezed below the size they ask for."""
        import tkinter as tk
        from tkinter import font as tkfont, ttk
        self.root.update()
        wrong = []
        right = self.root.winfo_rootx() + self.root.winfo_width()
        bottom = self.root.winfo_rooty() + self.root.winfo_height()
        widgets = [self.root]
        kinds = (tk.Button, ttk.Button, ttk.Checkbutton, ttk.Label, tk.Label, ttk.Entry, tk.Entry, ttk.Combobox)
        while widgets:
            widget = widgets.pop()
            widgets.extend(widget.winfo_children())
            if not isinstance(widget, kinds):
                continue
            caption = str(widget.cget("text")) if "text" in widget.keys() else widget.winfo_class()
            if not caption:
                continue
            if not widget.winfo_ismapped():
                # Laid out on the tab being looked at, yet not shown: squeezed out of sight.
                if widget.winfo_manager() and widget.master.winfo_viewable():
                    wrong.append((caption[:40], "not shown"))
                continue
            wraps = "wraplength" in widget.keys() and str(widget.cget("wraplength")) not in ("0", "")
            narrow = widget.winfo_width() < (80 if wraps else widget.winfo_reqwidth())
            if widget is self.app.port_box:  # It gives way in a narrow window, as far as its text allows.
                text = tkfont.nametofont("TkTextFont").measure(widget.get())
                narrow = widget.winfo_width() < max(150, text + 24)
            short = widget.winfo_height() < widget.winfo_reqheight()
            outside = (widget.winfo_rootx() + widget.winfo_width() > right or
                       widget.winfo_rooty() + widget.winfo_height() > bottom)
            if narrow or short or outside:
                wrong.append((caption[:40], widget.winfo_width(), widget.winfo_reqwidth(),
                              widget.winfo_height(), widget.winfo_reqheight(), outside))
        app = self.app
        # A name in a list is read without scrolling sideways.
        for name, listbox in (("library titles", app.library_list), ("slot names", app.slot_list)):
            if listbox.winfo_ismapped() and listbox.xview() != (0.0, 1.0):
                wrong.append((name, "cut off", listbox.xview()))
        # The tables, lists and graphs must keep a usable size.
        for name, widget, width, height in (("steps", app.table, 200, 60), ("slots", app.slot_list, 150, 200),
                                            ("graph", app.graph, 250, 150),
                                            ("library graph", app.library_graph, 300, 120),
                                            ("library text", app.library_info, 200, 80),
                                            ("restore text", app.restore_result, 150, 30),
                                            ("report text", app.tune_report, 200, 50)):
            if widget.winfo_ismapped() and (widget.winfo_width() < width or widget.winfo_height() < height):
                wrong.append((name, widget.winfo_width(), widget.winfo_height()))
        return wrong

    def check_wrapping(self):
        """A label that wraps to its own width must ask for the same width however it wraps. Otherwise the layout can
        move it, which rewraps it, which moves it back, for ever: update() never returns and the window freezes."""
        labels, widgets = [], [self.root]
        while widgets:
            widget = widgets.pop()
            widgets.extend(widget.winfo_children())
            if "wraplength" in (widget.keys() or ()) and widget.bind("<Configure>"):
                labels.append(widget)
        assert len(labels) >= 10, labels
        wrong = []
        for label in labels:
            text, wrap = label.cget("text"), str(label.cget("wraplength"))
            label.configure(text="a path or a sentence " * 12)
            asked = []
            for width in (100, 400):
                label.configure(wraplength=width)
                asked.append(label.winfo_reqwidth())
            label.configure(text=text, wraplength=wrap or 0)
            if asked[0] != asked[1]:
                wrong.append((str(label), str(text)[:30], asked))
        assert not wrong, f"the width asked for follows the wrapping: {wrong}"
        self.root.update()

    def check_layout(self, where):
        for size in SIZES:
            self.root.geometry(f"{size}+0+0")
            for tab in range(3):
                self.app.tabs.select(tab)
                self.until(lambda: self.root.winfo_width() == int(size.split("x")[0]), f"the window to be {size}")
                for _ in range(3):
                    self.root.update_idletasks()
                    self.root.update()
                assert self.app.stop_button.winfo_ismapped()
                wrong = self.clipped()
                assert not wrong, (where, size, tab, wrong)
        self.root.geometry("1100x720+0+0")
        self.app.tabs.select(0)
        self.root.update()


@contextmanager
def window(data, port, library=None, **options):
    one = Window(data, port, library, **options)
    try:
        yield one
        one.check()
    finally:
        one.app.close()


def test_profiles(executable, directory):
    data = directory / "data"
    with host_oven(executable, directory) as oven:
        with window(data, oven.port) as w:
            app = w.app
            # Before connecting: what cannot work is disabled and says why. Nothing has touched the port.
            assert str(app.stop_button.cget("state")) == "disabled" and "connection" in app.stop_reason.cget("text")
            assert w.disabled(app.tool["read"]) and w.disabled(app.tool["save_oven"])
            assert "not connected" in app.tool_reason.cget("text")
            assert w.disabled(app.backup_button) and w.disabled(app.tune_button)
            assert app.port.get() == oven.port and not app.connected and oven.received() == b""
            w.check_wrapping()
            w.check_layout("before connecting")

            w.connect()
            assert str(app.stop_button.cget("state")) == "normal"
            shown = " | ".join(w.all_text())
            assert "Left Temp:" in shown and "Right Temp:" in shown and "Average Temp:" in shown
            assert "right now" not in shown.lower()
            assert app.status["mode"].cget("text") == "Mode: STANDBY"
            assert app.firmware_label.cget("text").startswith("Firmware: v1.0 RC")
            assert [app.slot_list.get(i) for i in range(13)][8:] == [f"Built-in  {n}" for n in files.BUILTIN_NAMES]

            # Edit a slot.
            w.slot(3)
            oven_copy = w.working(3).copy()
            w.type(app.name_entry, "Window test")
            w.step(0, "140.5", "75")
            assert w.working(3).name == "Window test" and w.working(3).rows[0] == ["140.5", "75"]
            assert app.slot_list.get(2) == "3  Window test  *"
            # A value outside the oven's limits is shown as such and blocks saving.
            w.step(0, "400")
            assert "30.0 to 260.0" in app.problem.cget("text") and w.disabled(app.tool["save_oven"])
            assert "fix the values" in app.tool_reason.cget("text") and w.disabled(app.tool["export"])
            assert str(app.cell_entry[0].cget("background")) == t962_gui.BAD
            w.step(0, "150")
            assert not app.problem.cget("text") and not w.disabled(app.tool["save_oven"])

            count = len(w.working(3).rows)
            w.row(1)
            w.press(app.row_button["add"])
            assert len(w.working(3).rows) == count + 1 and w.working(3).rows[2][1] == "30"
            w.press(app.row_button["up"])
            assert w.working(3).rows[1][1] == "30" and app.selected_row() == 1
            w.press(app.row_button["down"])
            w.press(app.row_button["delete"])
            assert len(w.working(3).rows) == count
            w.press(app.tool["undo"])
            assert len(w.working(3).rows) == count + 1
            while len(w.working(3).rows) < files.MAX_STEPS:
                w.press(app.row_button["add"])
            assert w.disabled(app.row_button["add"]) and "8 is the most" in app.row_reason.cget("text")
            edited = w.working(3).copy()

            # Edits stay when another slot is looked at.
            w.slot(4)
            assert w.working(4).name == "CUSTOM 4"
            w.slot(3)
            assert files.same(w.working(3), edited) and app.name.get() == "Window test"

            # Save to the oven, with the read-back.
            w.press(app.tool["save_oven"])
            w.until(lambda: w.saw("Slot 3 saved to the oven and read back."), "the save")
            assert app.slot_list.get(2) == "3  Window test"
            # Read from the oven replaces the editor's copy; Undo brings the edit back.
            w.step(0, "111", "11")
            w.press(app.tool["read"])
            w.until(lambda: w.saw("Read slot 3 from the oven."), "the read")
            assert files.same(w.working(3), edited)
            w.press(app.tool["undo"])
            assert w.working(3).rows[0] == ["111", "11"]
            w.press(app.tool["read"])
            w.until(lambda: files.same(w.working(3), edited), "the second read")

            # A built-in is read only; a copy of it is not.
            w.builtin(2)
            assert str(app.name_entry.cget("state")) == "readonly" and app.name.get() == "SAC305"
            assert str(app.cell_entry[0].cget("state")) == "readonly" and w.disabled(app.row_button["add"])
            assert w.disabled(app.tool["save_oven"]) and "built-ins cannot be written" in app.tool_reason.cget("text")
            assert app.graph.melting == 217 and app.graph.find_withtag("melting")
            app.copy_slot.set("6")
            w.press(app.tool["copy"])
            assert app.current == ("slot", 6) and w.working(6).name == "SAC305"

            # A curve, made from the steps.
            w.press(app.curve_button)
            assert w.working(6).kind == "curve" and len(w.working(6).rows) > 8
            assert str(app.cell_entry[1].winfo_ismapped()) == "0" and w.disabled(app.curve_button)
            w.step(3, "99")
            assert w.working(6).rows[3] == ["99"]
            w.press(app.tool["save_oven"])
            w.until(lambda: w.saw("Slot 6 saved to the oven and read back."), "the curve's save")

            # Files: save, open, export, import, through the choosers.
            saved, table = directory / "saved.txt", directory / "out.csv"
            w.slot(3)
            app.ask_save = lambda **_: str(saved)
            w.press(app.tool["save"])
            assert saved.read_text().splitlines()[-1] == "name profile 1 Window test"
            app.ask_save = lambda **_: str(table)
            w.press(app.tool["export"])
            assert table.read_text().startswith("# name: Window test\n# kind: steps\nseconds,C\n")
            assert app.slots[3]["file"] == str(saved)  # Export does not move Save.
            w.step(0, "155")
            app.ask_save = lambda **_: (_ for _ in ()).throw(AssertionError("Save asked for a name again"))
            w.press(app.tool["save"])
            assert "155.0/" in saved.read_text()
            w.slot(7)
            app.ask_open = lambda **_: str(table)
            w.press(app.tool["import"])
            assert files.same(w.working(7), edited) and app.slots[7]["file"] is None
            app.ask_open = lambda **_: str(saved)
            w.press(app.tool["open"])
            assert w.working(7).rows[0][0] == "155.0" and app.slots[7]["file"] == str(saved)
            app.ask_open = lambda **_: str(directory / "missing.txt")
            w.press(app.tool["open"])
            assert app.messages[-1].startswith("Not loaded:") and w.working(7).rows[0][0] == "155.0"
            app.ask_open = lambda **_: ""  # Cancelled.
            w.press(app.tool["open"])
            assert w.working(7).rows[0][0] == "155.0"

            # The library.
            app.tabs.select(1)
            w.root.update()
            assert app.entries, "tools/profiles is empty"
            index = next(i for i, e in enumerate(app.entries) if e.profile and e.melting)
            entry = app.entries[index]
            w.pick(app.library_list, index)
            info = w.text(app.library_info)
            assert entry.title in info and f"Melting point: {entry.melting} C" in info, info
            assert app.library_graph.melting == entry.melting and app.library_graph.find_withtag("curve")
            app.load_slot.set("8")
            before = len(oven.received())
            w.press(app.load_button)
            assert app.current == ("slot", 8) and app.tabs.index("current") == 0
            assert files.same(w.working(8), entry.profile) and w.working(8).melting == entry.melting
            assert app.graph.melting == entry.melting
            assert b"import" not in oven.received()[before:]  # Loading writes nothing to the oven.
            w.check_layout("profiles loaded")

            # An edit that was never saved.
            w.slot(2)
            w.type(app.name_entry, "Not on oven")

        # Closing sent nothing to start or stop anything, and the program opened again still has the edit.
        assert b"\nstop\n" not in oven.received() and b"\nreflow\n" not in oven.received()
        done = cli(oven.port, "cmd", "list profiles")
        assert b"# 7 Window test\n" in done.stdout and b"Not on oven" not in done.stdout, done.stdout
        with window(data, oven.port) as w:
            assert w.app.current == ("slot", 2) and w.working(2).name == "Not on oven"
            assert w.app.slot_list.get(1) == "2  Not on oven  *"
            w.connect()
            assert w.working(2).name == "Not on oven" and w.app.slot_list.get(1) == "2  Not on oven  *"
            assert w.saw("unsaved edits in slot")
            w.slot(8)
            assert w.working(8).melting is not None  # A library profile's melting point stays with it.

        # A damaged state file is put aside, not overwritten.
        state = data / "editor.json"
        state.write_text("{ not json")
        with window(data, oven.port) as w:
            w.until(lambda: w.saw("could not be read"), "the message")
        kept = list(data.glob("editor-unreadable-*.json"))
        assert len(kept) == 1 and kept[0].read_text() == "{ not json"


def test_machine(executable, directory):
    data = directory / "data"
    with host_oven(executable, directory) as oven, window(data, oven.port) as w:
        app = w.app
        w.connect()
        app.tabs.select(2)
        w.press(app.backup_button)
        w.until(lambda: w.saw("Backup written"), "the backup")
        backup = next(data.glob("backup-*.txt"))
        assert str(backup) in app.backup_result.cget("text")

        app.ask_open = lambda **_: str(backup)
        app.restore_parts["other"].set(False)
        app.restore_parts["profiles"].set(False)
        w.press(app.restore_button)  # No question asked: the choice of the file is all it takes.
        w.until(lambda: w.saw("Restored tuning: 5 values written."), "the restore")
        assert "all match" in w.text(app.restore_result)
        for var in app.restore_parts.values():
            var.set(False)
        app.update_buttons()
        assert w.disabled(app.restore_button) and "Choose what" in app.restore_reason.cget("text")
        for var in app.restore_parts.values():
            var.set(True)
        app.update_buttons()

        short = directory / "short.txt"
        short.write_text(backup.read_text()[:200])
        app.ask_open = lambda **_: str(short)
        before = len(oven.received())
        w.press(app.restore_button)
        assert w.text(app.restore_result).startswith("Nothing was sent.")
        sent = oven.received()[before:]
        assert b"setting " not in sent and b"import" not in sent and b"model" not in sent
        w.check_layout("after backup and restore")

        # STOP removes what has not started: no text is left saying it is under way.
        with app.link.wake:
            w.press(app.backup_button)
            app.ask_open = lambda **_: str(backup)
            w.press(app.restore_button)
            app.stop_button.invoke()
        w.until(lambda: w.saw("STOP sent. The oven reports STANDBY."), "STOP to be confirmed")
        assert app.backup_result.cget("text") == t962_gui.NO_BACKUP
        assert w.text(app.restore_result).startswith("Nothing was sent")
        w.press(app.backup_button)  # And STOP while a backup is under way.
        app.stop_button.invoke()
        w.until(lambda: app.backup_result.cget("text") != t962_gui.BACKING_UP, "the backup's text to settle")
        # A tune request that fails leaves the button usable.
        app.tune_state = "asked"
        app.on_error("Starting AUTO TUNE failed.")
        assert app.tune_state == ""


def test_stop_and_tune(executable, directory):
    data = directory / "data"
    with host_oven(executable, directory, plant=True) as oven, window(data, oven.port) as w:
        app = w.app
        w.connect()
        app.tabs.select(2)
        w.until(lambda: not app.tune_button.instate(["disabled"]), "AUTO TUNE to be possible")

        def minute():
            seen = app.seen.get("values", 0)
            oven.control(b"M")
            w.until(lambda: app.seen.get("values", 0) > seen + 1, "readings after a simulated minute")

        w.press(app.tune_button)
        w.until(lambda: app.tune_state == "running", "the tune to start")
        minute()
        assert app.values["mode"] == "TUNE" and "mode TUNE" in app.tune_live.cget("text")
        assert app.banner_shown and "running" in app.banner.cget("text")
        assert w.disabled(app.tune_button) and "running" in app.tune_reason.cget("text")
        assert w.disabled(app.restore_button) and w.disabled(app.tool["save_oven"])
        w.check_layout("tuning")
        app.stop_button.invoke()  # From a tab that is not the Machine tab, too.
        w.until(lambda: w.saw("STOP sent. The oven reports STANDBY."), "STOP to be confirmed")
        assert app.tune_state == "stopped" and "sends no report" in app.tune_note.cget("text")
        w.until(lambda: not app.banner_shown, "the running banner to go")

        fixtures.waiting[0] = "the simulated oven to cool"
        while app.values["left"] >= 40 or app.values["right"] >= 40:
            assert w.disabled(app.tune_button) and "under 40 C" in app.tune_reason.cget("text")
            minute()
        app.tabs.select(2)
        w.press(app.tune_button)
        w.until(lambda: app.tune_state == "running", "the second tune to start")
        minutes = 0
        while app.tune_state != "reported":
            oven.control(b"M")
            seen = app.seen.get("values", 0)
            w.until(lambda: app.tune_state == "reported" or app.seen.get("values", 0) > seen, "the tune to move on")
            minutes += 1
            assert minutes < 40, app.tune_state  # Simulated minutes.
        report = w.text(app.tune_report)
        assert report.startswith("# tune old model") and "# tune saved, fit error" in report
        path = next(data.glob("tune-*.txt"))
        assert str(path) in app.tune_saved.cget("text")
        w.check_layout("after the report")


def test_running_at_connect_and_cable(executable, directory):
    data = directory / "data"
    # The simulated oven, so that the run heats as it should: with fixed probes the firmware stops it for NO RISE
    # after a while, and how long that is depends on how long the window has been asking.
    with host_oven(executable, directory, plant=True) as oven:
        oven.control(b"p")
        assert cli(oven.port, "cmd", "reflow").returncode == 0
        with window(data, oven.port) as w:
            app = w.app
            w.connect()
            assert app.banner_shown and "The oven is running (mode REFLOW)" in app.banner.cget("text")
            assert w.disabled(app.tool["save_oven"]) and "the oven is running" in app.tool_reason.cget("text")
            w.check_layout("running")
        assert b"mode REFLOW" in cli(oven.port, "cmd", "values").stdout
        with window(data, oven.port) as w:
            app = w.app
            w.connect()
            app.stop_button.invoke()
            w.until(lambda: app.values["mode"] == "STANDBY" and not app.banner_shown, "the run to stop")

            # The cable is pulled; the port comes back under another name.
            oven.unplug()
            app.ports_before = list(w.ports)
            w.ports.clear()
            w.until(lambda: not app.connected, "the lost link to be noticed")
            assert "was lost" in " ".join(app.messages) and app.port.get() == ""
            assert w.disabled(app.connect_button) and "Choose a port" in app.connect_reason.cget("text")
            assert app.status["left"].cget("text") == "Left Temp: \u2013"
            with host_oven(executable, directory, "rx2") as again:
                w.ports.append(again.port)
                w.press(app.refresh_button)
                assert app.port.get() == again.port and not app.connected  # Refresh does not connect.
                w.connect()
                assert app.values["mode"] == "STANDBY"
                w.press(app.connect_button)  # Disconnect.
                w.until(lambda: not app.connected, "the disconnect")


def choose_melting(w, value):
    assert not w.app.melting_box.instate(["disabled"])
    w.app.melting_choice.set(str(value))
    w.app.melting_box.event_generate("<<ComboboxSelected>>")
    w.root.update()


def answered(w, event, action):
    """Press something and wait for the event it leads to."""
    seen = w.app.seen.get(event, 0)
    action()
    w.until(lambda: w.app.seen.get(event, 0) > seen, f"the event {event}")


def test_melting_point(executable, directory):
    data = directory / "data"
    saved, table, odd = directory / "saved.txt", directory / "saved.csv", directory / "odd.txt"
    odd.write_text("# melting: 221\nimport steps 1 150/90,240/30\n")
    with host_oven(executable, directory) as oven:
        with window(data, oven.port) as w:
            app = w.app
            shown = lambda: (app.melting_choice.get(), app.graph.melting)
            w.connect()
            # A built-in's is fixed, and a copy starts with it although its peak of 215 C would suggest 183.
            w.builtin(2)
            assert shown() == ("217", 217) and app.melting_box.instate(["disabled"])
            assert "Fixed" in app.melting_hint.cget("text")
            app.copy_slot.set("1")
            w.press(app.tool["copy"])
            assert shown() == ("217", 217) and w.working(1).melting == 217

            w.slot(2)  # Peak 215 C, nothing chosen: guessed from the peak.
            assert shown() == ("183", 183) and w.working(2).melting is None
            assert "not sent to the oven" in app.melting_hint.cget("text")
            at_183 = app.stats.cget("text")
            choose_melting(w, 217)
            assert shown() == ("217", 217) and w.working(2).melting == 217
            assert app.graph.find_withtag("melting")
            text = app.stats.cget("text")
            assert "above melting (217 C, as chosen): 0 s" in text and text != at_183, text
            assert "The oven uses 183 C." in app.melting_hint.cget("text")
            assert app.slot_list.get(1) == "2  CUSTOM 2"  # Nothing the oven stores has changed.
            w.slot(3)
            assert shown() == ("183", 183)
            w.slot(2)
            assert shown() == ("217", 217)
            w.press(app.tool["undo"])
            assert shown() == ("183", 183) and w.working(2).melting is None
            choose_melting(w, 217)

            # Kept through a save and the read that follows it, and through connecting again.
            start = len(oven.received())
            answered(w, "saved", lambda: w.press(app.tool["save_oven"]))
            answered(w, "slot_read", lambda: w.press(app.tool["read"]))
            assert shown() == ("217", 217) and w.working(2).melting == 217
            assert b"melting" not in oven.received()[start:]
            w.press(app.connect_button)
            w.until(lambda: not app.connected, "the disconnect")
            w.connect()
            assert shown() == ("217", 217)
            w.press(app.curve_button)
            assert shown() == ("217", 217) and w.working(2).kind == "curve"
            w.check_layout("a curve with a chosen melting point")  # The most text there is under the graph.
            w.press(app.tool["undo"])

            # It travels in the files.
            app.ask_save = lambda **_: str(saved)
            w.press(app.tool["save"])
            app.ask_save = lambda **_: str(table)
            w.press(app.tool["export"])
            assert "# melting: 217\n" in saved.read_text() and "# melting: 217\n" in table.read_text()
            for slot, path in ((4, saved), (5, table)):
                w.slot(slot)
                app.ask_open = lambda **_: str(path)
                w.press(app.tool["open"])
                assert shown() == ("217", 217) and w.working(slot).melting == 217, path

            # Choosing the guessed value fixes it; a value never chosen follows the peak.
            w.slot(6)
            choose_melting(w, 183)
            w.step(2, "240")
            assert shown() == ("183", 183)
            w.slot(7)
            w.step(2, "240")
            assert shown() == ("217", 217) and w.working(7).melting is None

            # A file's own value, offered beside the three; and a library profile's.
            app.ask_open = lambda **_: str(odd)
            w.press(app.tool["open"])
            assert shown() == ("221", 221) and app.melting_box.cget("values") == ("138", "183", "217", "221")
            index = next(i for i, e in enumerate(app.entries) if e.melting == 138)
            app.tabs.select(1)
            w.root.update()
            w.pick(app.library_list, index)
            app.load_slot.set("8")
            w.press(app.load_button)
            assert shown() == ("138", 138)
            w.check_layout("melting chosen")
            w.slot(2)

        assert cli(oven.port, "send", saved, 4).returncode == 0  # The comment does not trouble the command line.
        with window(data, oven.port) as w:
            assert w.app.current == ("slot", 2) and w.app.melting_choice.get() == "217"


# Save writes to the file a slot was opened from. These are the ways the slot comes to hold something else; after each,
# Save must ask for a name and leave the file alone.

class Opened:
    def __init__(self, w, oven, directory):
        self.w, self.oven, self.directory = w, oven, directory
        self.first, self.second = directory / "first.txt", directory / "second.txt"
        for path, name, temp in ((self.first, "First", "150"), (self.second, "Second", "160")):
            files.write_file(path, files.to_text(files.Profile(name, "steps", [[temp, "90"], ["215", "45"]])))
        self.kept = {path: path.read_bytes() for path in (self.first, self.second)}
        self.names_asked = 0

    def open(self, slot, path):
        self.w.slot(slot)
        self.w.app.ask_open = lambda **_: str(path)
        self.w.press(self.w.app.tool["open"])

    def save(self, to=None):
        """Press Save. `to` is the opened file it should write without asking; None means it must ask."""
        asked = []
        new = self.directory / f"new{self.names_asked}.txt"
        self.w.app.ask_save = lambda **_: asked.append(1) or str(new)
        before = {path: path.read_bytes() for path in self.kept}
        self.w.press(self.w.app.tool["save"])
        self.w.check()
        changed = [path.name for path in before if path.read_bytes() != before[path]]
        assert not [name for name in changed if to is None or name != to.name], f"Save wrote over {changed}"
        if to is None:
            assert asked and new.exists(), "Save did not ask for a name"
            self.names_asked += 1
        else:
            assert not asked, "Save asked for a name"


def after_read(o):
    o.open(1, o.first)
    answered(o.w, "slot_read", lambda: o.w.press(o.w.app.tool["read"]))
    o.save()


def after_read_undone(o):
    o.open(2, o.first)
    answered(o.w, "slot_read", lambda: o.w.press(o.w.app.tool["read"]))
    o.w.press(o.w.app.tool["undo"])
    o.save(to=o.first)


def after_copy(o):
    o.open(3, o.first)
    o.w.builtin(0)
    o.w.app.copy_slot.set("3")
    o.w.press(o.w.app.tool["copy"])
    o.save()


def after_blank(o):
    o.open(4, o.first)
    o.w.press(o.w.app.blank_button)
    o.save()


def after_library(o):
    o.open(5, o.first)
    o.w.app.load_slot.set("5")
    o.w.press(o.w.app.load_button)
    o.save()


def after_open_undone(o):
    o.open(6, o.first)
    o.open(6, o.second)
    o.w.press(o.w.app.tool["undo"])
    assert o.w.working(6).name == "First"
    o.save(to=o.first)
    assert o.second.read_bytes() == o.kept[o.second]


def after_the_oven_changed(o):
    app = o.w.app
    o.open(7, o.first)
    answered(o.w, "saved", lambda: o.w.press(app.tool["save_oven"]))  # Unedited now: the oven holds the same.
    o.w.press(app.connect_button)
    o.w.until(lambda: not app.connected, "the disconnect")
    assert cli(o.oven.port, "send", o.second, 7).returncode == 0
    o.w.connect()
    assert o.w.working(7).name == "Second", "the oven's copy did not replace the unedited one"
    o.save()


def after_a_curve(o):
    o.open(8, o.first)
    o.w.press(o.w.app.curve_button)  # The same profile in the other form: still that file's.
    o.save(to=o.first)


SAVE_CASES = (after_read, after_read_undone, after_copy, after_blank, after_library, after_open_undone,
              after_the_oven_changed, after_a_curve)


def test_save_after_the_slot_changed(executable, directory, cases=SAVE_CASES):
    for case in cases:
        folder = directory / case.__name__
        folder.mkdir()
        with host_oven(executable, folder) as oven, window(folder / "data", oven.port) as w:
            w.connect()
            case(Opened(w, oven, folder))


# File choosers and Save.

def press_save(w, new):
    """Press Save, answering with `new` if it asks. Returns whether it asked."""
    asked = []
    w.app.ask_save = lambda **_: asked.append(1) or str(new)
    w.press(w.app.tool["save"])
    return bool(asked)


def open_file(w, slot, path):
    w.slot(slot)
    w.app.ask_open = lambda **_: str(path)
    w.press(w.app.tool["open"])


def test_save_keeps_the_rest_of_a_file(executable, directory):
    """A file holding several profiles, or one of the library's, is not written over by Save."""
    library = directory / "library"
    library.mkdir()
    paste = library / "paste.txt"
    paste.write_text("# title: A paste\n# source: its sheet\nimport steps 1 150/90,215/30\nname profile 1 PASTE\n")
    eight = directory / "eight.txt"
    eight.write_text("".join(f"import steps {n} {100 + n}/30\nname profile {n} S{n}\n" for n in range(1, 9)))
    with host_oven(executable, directory) as oven, window(directory / "data", oven.port, library) as w:
        for slot, path in ((3, eight), (4, paste)):
            before = path.read_bytes()
            open_file(w, slot, path)
            assert w.app.current == ("slot", slot) and w.working(slot) is not None
            new = directory / f"new{slot}.txt"
            asked = press_save(w, new)
            assert path.read_bytes() == before, f"Save wrote over {path.name}"
            assert asked and new.exists(), "Save did not ask for a name"
        assert "# title: A paste" in (directory / "new4.txt").read_text()
        assert "# source: its sheet" in (directory / "new4.txt").read_text()


def test_save_keeps_comment_lines(executable, directory):
    mine = directory / "mine.txt"
    mine.write_text("# title: Mine\n# source: a sheet\n# melting: 217\n# note: keep me\n"
                    "import steps 1 150/90,215/30\nname profile 1 MINE\n")
    mine.chmod(0o640)
    comments = ["# title: Mine", "# source: a sheet", "# melting: 183", "# note: keep me"]
    data = directory / "data"
    with host_oven(executable, directory) as oven:
        with window(data, oven.port) as w:
            open_file(w, 2, mine)
            choose_melting(w, 183)
            w.type(w.app.name_entry, "EDITED")
            assert not press_save(w, directory / "other.txt"), "Save asked for a name"
            lines = mine.read_text().splitlines()
            assert lines[:4] == comments and lines[-1] == "name profile 1 EDITED", lines
            assert stat.S_IMODE(mine.stat().st_mode) == 0o640
            # What replaces the slot takes the file and its comments away, and Undo brings both back.
            w.press(w.app.blank_button)
            new = directory / "blank.txt"
            assert press_save(w, new) and "note: keep me" not in new.read_text()
            w.press(w.app.tool["undo"])
        with window(data, oven.port) as w:  # Kept with the editor's state.
            w.type(w.app.name_entry, "AGAIN")
            assert not press_save(w, directory / "other.txt"), "Save asked for a name"
            assert mine.read_text().splitlines()[:4] == comments


# Cut short, lost, and held during a tune.

@contextmanager
def scripted_window(directory):
    """The window on a scripted wire, asking for nothing that was not asked for."""
    original = t962_link.POLL_SECONDS
    t962_link.POLL_SECONDS = 3600
    try:
        with scripted_oven() as script, window(directory / "data", script.port) as w:
            connect_scripted(w, script)
            yield script, w
    finally:
        t962_link.POLL_SECONDS = original


def connect_scripted(w, script):
    w.press(w.app.connect_button)
    script.serve(b"backup")
    script.write(fixtures.standard_reply(b"backup"))
    w.until(lambda: w.app.loaded, "the oven to be read")


def stop_on_the_script(w, script, owed):
    """STOP with a command unanswered: what it owes comes first, then STOP's own replies."""
    w.app.stop_button.invoke()
    assert script.line() == FLUSH and script.line() == b"stop\n"
    script.write(owed + DAMAGED + b"# ok\n")
    assert script.line() == FLUSH
    script.write(DAMAGED)
    assert script.line() == b"values\n"
    script.write(VALUES + b"# ok\n")
    w.until(lambda: w.saw("STOP sent. The oven reports STANDBY."), "STOP to be confirmed")


def backup_reply(changes):
    lines = fixtures.standard_reply(b"backup").splitlines(keepends=True)
    for old, new in changes:
        lines = [line.replace(old, new) for line in lines]
    return b"".join(lines)


def test_save_cut_short(executable, directory):
    with scripted_window(directory) as (script, w):
        app = w.app
        w.slot(1)
        w.type(app.name_entry, "DRAFT")
        w.press(app.tool["save_oven"])
        script.serve(b"import steps 1 150.0/90")
        script.write(b"# ok\n")
        script.serve(b"name profile 1 DRAFT")
        stop_on_the_script(w, script, b"# ok\n")
        shown = app.message.cget("text")
        assert "STOP sent." in shown and "name may have been written" in shown, shown
        assert app.slots[1]["oven"] is None, "the old copy is still taken as the oven's"
        assert w.working(1).name == "DRAFT" and app.slot_list.get(0) == "1  DRAFT  *"
        w.check_layout("the longest message after a STOP")
        script.serve(b"backup")  # Read again when idle; this oven did not take the name.
        script.write(fixtures.standard_reply(b"backup"))
        w.until(lambda: app.slots[1]["oven"] is not None, "the slot to be read again")
        assert app.slots[1]["oven"].name == "P5" and w.working(1).name == "DRAFT"

        # Disconnect in the middle, and connect again: the draft is still the user's.
        w.press(app.tool["save_oven"])
        script.serve(b"import steps 1 150.0/90")
        script.write(b"# ok\n")
        script.serve(b"name profile 1 DRAFT")
        app.connect_button.invoke()
        w.until(lambda: not app.connected, "the disconnect")
        shown = app.message.cget("text")
        assert "Disconnected." in shown and "name may have been written" in shown, shown
        assert app.slots[1]["oven"] is None
        connect_scripted(w, script)
        assert w.working(1).name == "DRAFT" and app.slots[1]["oven"].name == "P5"


def test_restore_cut_short(executable, directory):
    path = directory / "backup.txt"
    slots = [line for n in range(1, 9) for line in
             (b"import steps %d 200.0/60" % n, b"name profile %d NEW%d" % (n, n))]
    path.write_text(files.format_backup("v", {n: str(low / 10 ** d) if d else str(low)
                                              for n, _, d, low, _ in files.SETTINGS}, "default", slots))
    with scripted_window(directory) as (script, w):
        app = w.app
        w.slot(1)
        w.type(app.name_entry, "DRAFT")
        for key in ("tuning", "other"):
            app.restore_parts[key].set(False)
        app.ask_open = lambda **_: str(path)
        w.press(app.restore_button)
        for line in slots[:2]:
            script.serve(line)
            script.write(b"# ok\n")
        script.serve(slots[2])
        stop_on_the_script(w, script, b"# ok\n")
        assert "2 of 16 written" in app.message.cget("text"), app.message.cget("text")
        w.check_layout("a restore cut short")
        assert app.slots[1]["oven"] is None and app.slots[2]["oven"] is None and app.slots[3]["oven"] is not None
        script.serve(b"backup")
        script.write(backup_reply(((b"name profile 1 P5", b"name profile 1 NEW1"),
                                   (b"name profile 2 P6", b"name profile 2 TAKEN"))))
        w.until(lambda: app.slots[2]["oven"] is not None, "the slots to be read again")
        assert w.working(1).name == "DRAFT" and app.slots[1]["oven"].name == "NEW1"
        assert w.working(2).name == "TAKEN", "a slot that was not edited did not follow the oven"


def test_stop_wording(executable, directory):
    with host_oven(executable, directory) as oven, window(directory / "data", oven.port) as w:
        app = w.app
        w.connect()
        with app.link.wake:  # The port thread cannot have written it yet.
            app.stop_button.invoke()
            assert app.message.cget("text").startswith("Sending STOP"), app.message.cget("text")
        w.until(lambda: w.saw("STOP sent. The oven reports STANDBY."), "STOP to be confirmed")
        # The cable goes, and STOP is pressed before the window has learnt of it.
        oven.unplug()
        fixtures.waiting[0] = "the port thread to notice the lost link"
        while app.link.oven is not None:
            time.sleep(0.001)
        assert app.connected
        app.stop_button.invoke()
        w.until(lambda: not app.connected and app.seen.get("stop_result", 0) >= 2, "STOP's result")
        shown = app.message.cget("text")
        assert "was lost" in shown and "not confirmed" not in shown, shown  # The cable message stays.
        assert app.banner_shown and "could not be sent" in app.banner.cget("text")
        w.check_layout("STOP on a lost link")


def test_lost_link_with_work_waiting(executable, directory):
    data = directory / "data"
    with host_oven(executable, directory) as oven, window(data, oven.port) as w:
        app = w.app
        w.connect()
        app.tabs.select(2)
        w.press(app.backup_button)
        w.until(lambda: w.saw("Backup written"), "the backup")
        backup = next(data.glob("backup-*.txt"))
        oven.pause()
        w.press(app.backup_button)
        app.ask_open = lambda **_: str(backup)
        w.press(app.restore_button)
        oven.unplug()
        w.until(lambda: not app.connected, "the lost link to be noticed")
        app.link.connect("/dev/pts/999999", 115200)  # A marker: it runs after whatever is left.
        w.until(lambda: w.saw("Cannot open"), "the marker")
        assert not w.saw("Something went wrong"), app.messages
        assert not w.text(app.restore_result).startswith("Restoring"), w.text(app.restore_result)
        assert app.backup_result.cget("text") == t962_gui.NO_BACKUP


def test_one_bad_event(executable, directory):
    with host_oven(executable, directory) as oven, window(directory / "data", oven.port) as w:
        app = w.app
        w.connect()
        app.events.put(("about", {"nonsense": 1}))
        fixtures.waiting[0] = "the bad event to raise"
        while not w.failures:
            w.root.update()
            time.sleep(0.005)
        w.failures.clear()
        assert app.pump_id in w.root.tk.splitlist(w.root.tk.call("after", "info")), "no further events will be read"
        app.stop_button.invoke()
        w.until(lambda: w.saw("STOP sent. The oven reports STANDBY."), "STOP to be confirmed")


def test_held_during_a_tune(executable, directory):
    with host_oven(executable, directory, plant=True) as oven, window(directory / "data", oven.port) as w:
        app = w.app
        w.connect()
        app.tabs.select(2)
        w.until(lambda: not app.tune_button.instate(["disabled"]), "AUTO TUNE to be possible")
        w.press(app.backup_button)
        w.until(lambda: w.saw("Backup written"), "the backup")
        path = next((directory / "data").glob("backup-*.txt"))

        def held():
            return [b.instate(["disabled"]) for b in (app.backup_button, app.restore_button)]

        def reasons():
            return [r.cget("text") for r in (app.backup_reason, app.restore_reason)]

        def explained():
            backup, restore = reasons()
            return "AUTO TUNE" in backup and "press STOP" in backup and "AUTO TUNE" in restore

        app.tune_button.invoke()  # Asked; the oven has not answered yet.
        assert held() == [True, True] and explained(), (held(), reasons())
        w.until(lambda: app.tune_state == "running", "the tune to start")
        assert held() == [True, True] and explained(), (held(), reasons())
        w.check_layout("tune asked for")
        app.stop_button.invoke()
        assert not app.backup_button.instate(["disabled"]), reasons()  # At once.
        w.until(lambda: app.values["mode"] == "STANDBY" and not app.banner_shown, "the tune to stop")
        assert held() == [False, False] and reasons() == ["", ""], (held(), reasons())  # Nothing is awaited.

        def left_waiting():
            """As after the heating: the oven no longer says TUNE and the report has not come."""
            app.tune_state = "running"
            app.on_values(dict(app.values, mode="STANDBY", heat=0, stop=""))
            assert app.tune_state == "left" and held() == [True, True], (app.tune_state, held())
            w.check_layout("waiting for the report")
            assert app.tune_state == "left" and held() == [True, True], (app.tune_state, held())

        # STOP after the heating: the firmware ignores it while it fits, so the report still comes.
        warning = "A tune report is still awaited: restoring tuning now would discard that fit."

        def free():
            return held() == [False, False] and reasons() == ["", ""]

        def awaited():
            """Both buttons usable, with the warning beside Restore."""
            return held() == [False, False] and reasons() == ["", warning]

        def stop_answered():
            w.until(lambda: not app.stop_pending, "STOP to be confirmed")
            seen = app.seen.get("values", 0)
            w.until(lambda: app.seen.get("values", 0) > seen, "readings after STOP")

        def stopped_waiting():
            left_waiting()
            app.stop_button.invoke()
            assert awaited(), (held(), reasons())  # At once.
            stop_answered()
            assert awaited(), (held(), reasons())

        stopped_waiting()
        w.check_layout("report awaited after STOP")
        for ticked, expected in ((False, free), (True, awaited)):
            app.restore_parts["tuning"].set(ticked)
            app.update_buttons()  # What the tick box does.
            assert expected(), (ticked, held(), reasons())
        app.stop_button.invoke()  # Again: the fit goes on.
        assert awaited(), (held(), reasons())
        stop_answered()
        app.tune_state = "asked"
        app.on_tune_refused("AUTO TUNE did not start.")  # No new tune: the fit goes on.
        assert awaited(), (held(), reasons())

        # What ends the wait after such a STOP.
        app.on_values(dict(app.values, stop="NO RISE LEFT"))
        assert warning not in reasons(), reasons()
        app.on_values(dict(app.values, stop=""))
        assert free(), (held(), reasons())
        stopped_waiting()
        app.on_restarted("")
        assert free(), (held(), reasons())
        stopped_waiting()
        app.on_tune_report(["# tune saved, fit error 0.10 C"], None, "not kept")
        assert free(), (held(), reasons())
        stopped_waiting()
        w.press(app.connect_button)
        w.until(lambda: not app.connected, "the disconnect")
        w.connect()
        assert free(), (held(), reasons())
        stopped_waiting()
        app.tune_state = "asked"
        app.on_tune_started()  # A new tune throws the old fit away.
        assert held() == [True, True], (held(), reasons())
        app.stop_button.invoke()
        assert free(), (held(), reasons())
        stop_answered()

        # Every way in which no report can any longer come. No event is handled between each step and its check.
        left_waiting()
        app.on_values(dict(app.values, stop="NO RISE LEFT"))
        assert app.tune_state == "" and not app.backup_button.instate(["disabled"]), reasons()
        left_waiting()
        app.on_restarted("")
        assert held() == [False, False], reasons()
        left_waiting()
        app.on_tune_report(["# tune saved, fit error 0.10 C"], None, "not kept")
        assert held() == [False, False], reasons()
        left_waiting()
        w.press(app.connect_button)
        w.until(lambda: not app.connected, "the disconnect")
        w.connect()
        assert held() == [False, False], reasons()

        # A tune begins while the restore's file chooser is open: nothing is sent.
        def chooser(**_):
            app.tune_state = "left"
            return str(path)

        app.ask_open = chooser
        start = len(oven.received())
        w.press(app.restore_button)
        assert w.text(app.restore_result).startswith("Nothing was sent. Waiting for AUTO TUNE"), \
            w.text(app.restore_result)
        assert b"setting " not in oven.received()[start:]


# Tk's own file chooser, with real clicks on the display.

FILE = ".__tk_filedialog"
ENTRY = f"{FILE}.contents.f2.ent"
QUESTION = f"{FILE}.__tk__messagebox"


def mapped(w, name):
    return w.root.tk.eval(f"winfo exists {name}") == "1" and w.root.tk.eval(f"winfo ismapped {name}") == "1"


def click(w, widget):
    """A click as the display delivers it: a grab elsewhere swallows it, which button.invoke() would not notice."""
    w.root.update()
    x = widget.winfo_rootx() + widget.winfo_width() // 2
    y = widget.winfo_rooty() + widget.winfo_height() // 2
    assert w.root.winfo_containing(x, y) == widget, "something covers the button"
    # Away first: the button must see the pointer arrive, wherever it was left.
    subprocess.run(["xdotool", "mousemove", "1", "1", "mousemove", str(x), str(y), "click", "1"], check=True)
    w.root.update()


def when_shown(w, name, then, failed):
    """Run `then` from inside the dialog's own wait, once it is up. What it raises is kept for the caller."""
    def look():
        try:  # All of it: the watchdog may strike here too, and Tk would swallow that and wait for ever.
            if not mapped(w, name):
                w.root.after(10, look)
                return
            then()
        except BaseException as exc:
            failed.append(exc)
            if not w.app.closed:
                if mapped(w, QUESTION):
                    w.root.tk.eval(f"{QUESTION}.no invoke")
                if mapped(w, FILE):
                    w.root.tk.eval(f"{FILE}.contents.f2.cancel invoke")

    fixtures.waiting[0] = f"the dialog {name}"
    w.root.after(10, look)


def with_chooser(w, open_it, then):
    ran, failed = [], []
    when_shown(w, FILE, lambda: ran.append(True) or then(), failed)
    open_it()  # Returns when the chooser has closed.
    if failed:
        raise failed[0]
    assert ran, "no file chooser opened"


def type_name(w, path):
    w.root.tk.call(ENTRY, "delete", 0, "end")
    w.root.tk.call(ENTRY, "insert", 0, str(path))


def accept(w):
    w.root.tk.eval(f"{FILE}.contents.f2.ok invoke")


def test_chooser_leaves_stop_working(executable, directory, prepare=None):
    if not shutil.which("xdotool"):
        raise AssertionError("xdotool is needed for this test")
    with host_oven(executable, directory, plant=True) as oven:
        oven.control(b"p")
        with window(directory / "data", oven.port, prepare=prepare) as w:
            app = w.app
            w.connect()
            for size, tab, button, kind in (("1100x720", 0, app.tool["open"], "open"),
                                            ("900x600", 0, app.tool["export"], "save"),
                                            ("900x600", 2, app.restore_button, "restore")):
                w.root.geometry(f"{size}+0+0")
                app.tabs.select(tab)
                w.until(lambda: w.root.winfo_width() == int(size.split("x")[0]) and not button.instate(["disabled"]),
                        f"the window to be {size} and the button usable")

                def press_stop():
                    grab = w.root.tk.eval("grab current")
                    start_a_run(w)  # As from the oven's own panel, while the user is choosing.
                    seen = app.seen.get("stop_result", 0)
                    click(w, app.stop_button)
                    assert not grab and (app.stop_pending or app.seen.get("stop_result", 0) > seen), \
                        f"STOP did not take the click while the {kind} chooser was open (grab: {grab!r})"
                    w.until(lambda: app.seen.get("stop_result", 0) > seen and app.values["mode"] == "STANDBY",
                            "the oven to be stopped")
                    assert app.message.cget("text").startswith("STOP sent. The oven reports STANDBY.")
                    assert mapped(w, FILE)  # Still choosing.
                    w.root.tk.eval(f"{FILE}.contents.f2.cancel invoke")

                with_chooser(w, button.invoke, press_stop)
                w.until(lambda: not app.choosing and not button.instate(["disabled"]), "the button to be free again")
                # Tk's grab and message box are as they were for every later dialog.
                assert w.root.tk.eval("info commands ::tk::t962SetFocusGrab") == ""
                assert w.root.tk.eval("info commands ::tk::SetFocusGrab") == "::tk::SetFocusGrab"
                assert w.root.tk.eval("info commands ::tk::t962MessageBox") == ""


def start_a_run(w):
    """Set the oven running, by a command through the window's own port thread."""
    w.app.link._submit(lambda: w.app.link._ask(b"reflow"), "Starting a run for the test")
    w.until(lambda: w.app.running(), "the oven to be running")


def test_chooser_keeps_its_slot(executable, directory, prepare=None):
    source, saved, exists = directory / "source.txt", directory / "saved.txt", directory / "exists.txt"
    source.write_text("import steps 1 150/90,215/30\nname profile 1 SOURCE\n")
    exists.write_text("import steps 1 150/90\nname profile 1 OTHER\n")
    with host_oven(executable, directory) as oven, window(directory / "data", oven.port, prepare=prepare) as w:
        app = w.app
        w.connect()
        w.slot(3)

        def while_opening():
            # One chooser at a time.
            for key in ("open", "import", "export", "save"):
                assert w.disabled(app.tool[key]), f"{key} can open a second chooser"
            assert w.disabled(app.restore_button) and "file window is open" in app.tool_reason.cget("text")
            assert app.restore_reason.cget("text") == "A file window is open."
            w.check_layout("a file chooser open")
            w.slot(7)  # The window is usable meanwhile.
            type_name(w, source)
            accept(w)

        other = w.working(7).copy()
        with_chooser(w, app.tool["open"].invoke, while_opening)
        assert w.working(3).name == "SOURCE" and app.current == ("slot", 3), "opened into the wrong slot"
        assert files.same(w.working(7), other) and app.slots[3]["file"] == str(source)

        w.slot(5)
        kept = w.working(5).copy()

        def while_saving():
            w.slot(6)
            type_name(w, saved)
            accept(w)

        with_chooser(w, app.tool["save"].invoke, while_saving)
        assert files.same(files.load_file(saved)[0], kept), "another slot's profile was saved"
        assert app.slots[5]["file"] == str(saved) and app.slots[6]["file"] is None

        # The chooser's own "overwrite?" question takes no grab either.
        w.slot(8)

        def while_asked():
            assert not w.root.tk.eval("grab current"), "the question holds the grab"
            seen = app.seen.get("stop_result", 0)
            click(w, app.stop_button)
            assert app.stop_pending or app.seen.get("stop_result", 0) > seen, "STOP did not take the click"
            w.root.tk.eval(f"{QUESTION}.no invoke")

        def onto_a_file():
            failed = []
            when_shown(w, QUESTION, while_asked, failed)
            type_name(w, exists)
            accept(w)  # Returns when the question has been answered.
            if failed:
                raise failed[0]
            w.root.tk.eval(f"{FILE}.contents.f2.cancel invoke")

        with_chooser(w, app.tool["export"].invoke, onto_a_file)
        assert "OTHER" in exists.read_text()

        # Closing the window with a chooser open ends both.
        def close_it():
            app.close()

        with_chooser(w, app.tool["open"].invoke, close_it)
        assert app.closed and not app.link.thread.is_alive()


# Stand in for Windows on Linux: Tk says "win32", and the system's file windows and message box only note that they
# were asked. A real one could be neither driven nor closed from here.
AS_WINDOWS = """
rename ::tk ::tk_on_x11
proc ::tk {args} {
    if {$args eq "windowingsystem"} {return win32}
    uplevel 1 [list ::tk_on_x11 {*}$args]
}
proc ::tk_getOpenFile {args} {system_window open; return ""}
proc ::tk_getSaveFile {args} {system_window save; return ""}
proc ::tk_messageBox {args} {system_window message; return no}
"""


def test_choosers_on_windows(executable, directory):
    """On Windows the file windows are Tk's, so that STOP can be pressed: the two chooser tests again, as there, and
    closing the window with a question up."""
    asked = []

    def as_windows(root):
        root.createcommand("system_window", asked.append)
        root.tk.eval(AS_WINDOWS)

    for name, test in (("stop", test_chooser_leaves_stop_working), ("slot", test_chooser_keeps_its_slot)):
        (directory / name).mkdir()
        try:
            test(executable, directory / name, prepare=as_windows)
        finally:
            assert not asked, f"the system's own window was asked for: {asked}"

    exists = directory / "exists.txt"
    exists.write_text("import steps 1 150/90\nname profile 1 OTHER\n")
    before = exists.read_bytes()
    with host_oven(executable, directory) as oven, window(directory / "data", oven.port, prepare=as_windows) as w:
        app = w.app
        w.connect()
        w.slot(2)

        def onto_a_file():
            failed = []
            when_shown(w, QUESTION, app.close, failed)  # Close ends the question, the chooser and the window.
            type_name(w, exists)
            accept(w)
            if failed:
                raise failed[0]

        with_chooser(w, app.tool["export"].invoke, onto_a_file)
        assert app.closed and not app.link.thread.is_alive()
    assert exists.read_bytes() == before and not asked, asked


PROLIFIC = "Prolific PL2303GT USB Serial COM Port"


def test_port_box(executable, directory):
    from tkinter import font as tkfont
    listed_port = fixtures.listed_port
    data = directory / "data"
    # Stand-in names: none of these is opened, and only the pseudo-terminal is ever connected to.
    dead = [listed_port(f"/dev/ttyS{n}", hwid="n/a") for n in (90, 91)]
    built_in = [listed_port(f"/dev/ttyS{n}", f"ttyS{n}", hwid="PNP0501") for n in (92, 93)]

    def fits(w):
        w.root.update()
        text = tkfont.nametofont("TkTextFont").measure(w.app.port.get())
        assert w.app.port_box.winfo_width() >= text + 24, (w.app.port.get(), w.app.port_box.winfo_width(), text)

    with host_oven(executable, directory) as oven:
        usb = listed_port(oven.port, "USB-Serial Controller", vid=0x67b)
        label = f"{oven.port} - USB-Serial Controller"
        ports = [*dead, *built_in, usb]
        with window(data, None, ports=ports) as w:
            app = w.app
            assert list(app.port_box.cget("values")) == [label, "/dev/ttyS92", "/dev/ttyS93"]
            assert app.port.get() == label  # The one USB port.
            fits(w)
            w.check_layout("a USB port with its description")
            w.connect()
            assert w.saw(f"Opened {oven.port}.")
            w.press(app.connect_button)
            w.until(lambda: not app.connected, "the port to close")
            assert app.stop_reason.cget("text") == "STOP needs a connection"
            w.check_layout("after disconnecting")  # The readings' row holds the reason under STOP.
        assert json.loads((data / "editor.json").read_text())["port"] == oven.port  # The name, not the label.

        # The saved file, as an editor on Windows might leave it, and --port.
        state = data / "editor.json"
        state.write_bytes(b"\xef\xbb\xbf" + state.read_bytes())
        with window(data, None, ports=ports) as w:
            assert w.app.port.get() == label and not w.saw("could not be read")
        for given, shown in ((oven.port, label), ("/dev/ttyS90", "/dev/ttyS90")):  # A port left out can be asked for.
            with window(data, given, ports=ports) as w:
                assert w.app.port.get() == shown

        with window(directory / "other", None, ports=list(ports)) as w:
            app = w.app
            w.ports.remove(usb)  # Pulled out.
            w.press(app.refresh_button)
            assert app.port.get() == "" and app.connect_reason.cget("text") == "Choose a port."
            w.ports.append(usb)
            w.press(app.refresh_button)
            assert app.port.get() == label
            app.port.set("/dev/pts/999999")  # Typed.
            w.press(app.refresh_button)
            assert app.port.get() == "/dev/pts/999999"
            w.press(app.connect_button)
            w.until(lambda: w.saw("Cannot open /dev/pts/999999:"), "the typed port to be tried")

    # Windows's names, which end in the port's own. Two USB ports: neither is chosen.
    ports = [listed_port(name, f"{PROLIFIC} ({name})", vid=0x67b) for name in ("COM10", "COM3")]
    with window(directory / "windows", None, ports=ports) as w:
        app = w.app
        assert list(app.port_box.cget("values")) == [f"COM3 - {PROLIFIC}", f"COM10 - {PROLIFIC}"]
        assert app.port.get() == ""
        w.check_layout("two USB ports, none chosen")
        app.port_box.current(1)
        w.root.update()
        fits(w)
        w.check_layout("a long port name chosen")

        def drop_list_holds(longest):
            w.root.tk.call("ttk::combobox::Post", app.port_box)
            listbox = f"{app.port_box}.popdown.f.l"
            w.until(lambda: mapped(w, listbox), "the drop list")
            width = int(w.root.tk.eval(f"winfo width {listbox}"))
            w.root.tk.call("ttk::combobox::Unpost", app.port_box)
            w.root.update()
            assert width >= tkfont.nametofont("TkDefaultFont").measure(longest), (width, longest)

        w.root.geometry("900x600+0+0")
        drop_list_holds(f"COM10 - {PROLIFIC}")
        ports[0].description = "A serial adapter whose maker gave it a much longer name than the box will ever hold"
        w.press(app.refresh_button)
        drop_list_holds(f"COM10 - {ports[0].description}")
        assert app.port.get() == f"COM10 - {ports[0].description}" and app.device() == "COM10"


def test_suggested_file_name(executable, directory):
    with window(directory / "data", None, ports=[]) as w:
        app = w.app
        suggested = []
        app.ask_save = lambda **options: suggested.append(options["initialfile"]) or ""
        w.press(app.blank_button)
        for name, button in (("SAC305 <A/B>", "export"), ("CON", "save")):
            w.type(app.name_entry, name)
            w.press(app.tool[button])
        assert suggested == ["SAC305 -A-B-.csv", "profile CON.txt"], suggested


def test_display_scale(executable, directory):
    """Windows at 150 %, stood in for by Tk's own scaling and fonts sized in points, as Windows has them."""
    from tkinter import font as tkfont, ttk

    def at_150(root):
        root.tk.call("tk", "scaling", 2.0)  # 144 dots per inch.
        for name in ("TkDefaultFont", "TkTextFont", "TkHeadingFont"):
            tkfont.nametofont(name, root).configure(size=9)

    def row_height(w):
        return str(ttk.Style(w.root).lookup("Treeview", "rowheight"))

    with host_oven(executable, directory) as oven:
        with fixtures.platform("linux"), window(directory / "linux", oven.port, prepare=at_150) as w:
            assert w.root.minsize() == (900, 600) and not row_height(w)  # Linux is as it was.
        with fixtures.platform(), window(directory / "data", oven.port, prepare=at_150) as w:
            app = w.app
            screen = w.root.winfo_screenwidth(), w.root.winfo_screenheight()
            least = w.root.minsize()
            assert least[0] <= screen[0] and least[1] < screen[1], (least, screen)
            w.connect()
            line = tkfont.nametofont("TkDefaultFont", w.root).metrics("linespace")
            assert int(row_height(w) or 20) >= line, (row_height(w), line)  # 20: Tk's own, which cuts the text.
            assert abs(app.scale - 1.5) < 0.02, app.scale
            w.root.geometry(f"{screen[0]}x{screen[1]}+0+0")
            w.until(lambda: app.graph.winfo_width() > 100, "the graph")
            labels = [item for item in app.graph.find_all() if app.graph.type(item) == "text"]
            assert labels
            for item in labels:  # The margins hold the scaled figures.
                left, top, right, bottom = app.graph.bbox(item)
                assert left >= 0 and bottom <= app.graph.winfo_height(), (app.graph.itemcget(item, "text"),
                                                                          app.graph.bbox(item))
            assert app.stop_button.winfo_ismapped()


def test_cannot_start(executable, directory):
    """Without pyserial a window says what to run. Here Tk's real message box, answered from inside."""
    import tkinter as tk
    said = []

    class Answered(tk.Tk):
        def withdraw(self):
            super().withdraw()
            self.after(10, self.look)

        def look(self):
            box = ".__tk__messagebox"
            if not int(self.tk.eval(f"winfo exists {box}.ok")):
                self.after(10, self.look)
                return
            said.append(self.tk.eval(f"{box}.msg cget -text"))
            self.tk.eval(f"{box}.ok invoke")

    fixtures.waiting[0] = "the message box about pyserial"
    before = sys.modules["serial"]
    sys.modules["serial"] = None
    try:
        with fixtures.patched(t962_gui.tk, "Tk", Answered):
            assert t962_gui.main([]) == 2
    finally:
        sys.modules["serial"] = before
    assert len(said) == 1 and "sudo apt install python3-serial" in said[0], said


def main():
    try:
        import serial  # noqa: F401
        import tkinter
        tkinter.Tk().destroy()
    except ImportError:
        print("SKIP window tests (pyserial or tkinter is unavailable)")
        return 0
    except tkinter.TclError as exc:
        print(f"the window tests need a display (run under xvfb-run): {exc}", file=sys.stderr)
        return 2
    serial_guard.install()
    executable = Path(sys.argv[1]).resolve()
    fixtures.watchdog(int(sys.argv[2]) if len(sys.argv) > 2 else 600)
    with tempfile.TemporaryDirectory(prefix="t962-window-test-") as temporary:
        for name, test in (("profiles: edit, save, read, files, library, edits kept", test_profiles),
                           ("melting point chosen, kept and written to files", test_melting_point),
                           ("Save never writes another profile over an opened file", test_save_after_the_slot_changed),
                           ("machine: back up, restore, a bad file", test_machine),
                           ("STOP and AUTO TUNE", test_stop_and_tune),
                           ("running at connect, cable pulled, reconnect", test_running_at_connect_and_cable),
                           ("Save leaves a many-profile file and a library file alone", test_save_keeps_the_rest_of_a_file),
                           ("Save keeps a file's comment lines", test_save_keeps_comment_lines),
                           ("a save cut short says so and keeps the draft", test_save_cut_short),
                           ("a restore cut short says so; the slots are read again", test_restore_cut_short),
                           ("STOP's wording, and STOP on a lost link", test_stop_wording),
                           ("a lost link drops the work that waited", test_lost_link_with_work_waiting),
                           ("one bad event does not stop the rest", test_one_bad_event),
                           ("back up and restore held during AUTO TUNE", test_held_during_a_tune),
                           ("STOP works with a file chooser open", test_chooser_leaves_stop_working),
                           ("a chooser keeps to its slot, one at a time", test_chooser_keeps_its_slot),
                           ("as on Windows: Tk's own file windows, STOP and close working", test_choosers_on_windows),
                           ("the port box: names, descriptions, drop list, typed and pulled ports", test_port_box),
                           ("a file name both systems take is suggested", test_suggested_file_name),
                           ("Windows display scale: sizes follow it and fit the screen", test_display_scale),
                           ("pyserial missing: a window says what to run", test_cannot_start)):
            directory = Path(temporary) / test.__name__
            directory.mkdir()
            test(executable, directory)
            print(f"PASS {name}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
