#!/usr/bin/env python3
"""Drive the window's real widgets against the host-built firmware. Needs a display:

    xvfb-run -a python3 tests/test_t962_window.py build/host/oven

File choosers are replaced by the paths the test picks. Every port is a pseudo-terminal the test made."""

from contextlib import contextmanager
from pathlib import Path
import sys
import tempfile
import time
from types import SimpleNamespace

import gui_fixtures as fixtures
from gui_fixtures import cli, host_oven
import serial_guard

import t962_files as files
import t962_gui

SIZES = ("1100x720", "900x600")


class Window:
    def __init__(self, data, port, library=None):
        import serial
        import tkinter as tk
        self.ports = [port]
        listed = SimpleNamespace(comports=lambda: [SimpleNamespace(device=p) for p in self.ports])
        self.root = tk.Tk()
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
        from tkinter import ttk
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
def window(data, port, library=None):
    one = Window(data, port, library)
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
                           ("running at connect, cable pulled, reconnect", test_running_at_connect_and_cable)):
            directory = Path(temporary) / test.__name__
            directory.mkdir()
            test(executable, directory)
            print(f"PASS {name}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
