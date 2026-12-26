#!/usr/bin/env python3
"""The window's logic and port thread, without a display, against the host-built firmware over a PTY.

Every port these tests open is a pseudo-terminal they made; serial_guard refuses anything else.

Usage: test_t962_gui.py build/host/oven"""

from collections import deque
from contextlib import contextmanager
from decimal import Decimal
import os
from pathlib import Path
import queue
import shutil
import stat
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace

import gui_fixtures as fixtures
from gui_fixtures import DAMAGED, FLUSH, VALUES, cli, host_oven, scripted_oven
import serial_guard

import t962
import t962_files as files
import t962_link
from t962_link import Link, parse_values

LIBRARY = fixtures.TOOLS / "profiles"


class Session:
    """A Link and the events it has sent."""

    def __init__(self, data):
        import serial
        self.events = queue.Queue()
        self.log = []
        self.hook = lambda name: None  # Runs on the thread that reports, before it goes on.
        self.link = Link(self._emit, serial, data)

    def _emit(self, event, **details):
        self.events.put((event, details))
        self.hook(event)

    def next(self, *names):
        """The next event with one of these names; the others are only logged."""
        fixtures.waiting[0] = f"event {' or '.join(names)}; last seen {[n for n, _ in self.log[-6:]]}"
        while True:
            name, details = self.events.get()
            self.log.append((name, details))
            if name in names:
                return name, details

    def wait(self, name):
        return self.next(name)[1]

    def names(self):
        return [name for name, _ in self.log]

    def connect(self, port):
        self.link.connect(port, 115200)
        builtins, slots = {}, {}
        while True:
            name, details = self.next("builtin", "slots", "loaded", "disconnected", "error")
            assert name not in ("disconnected", "error"), details
            if name == "builtin":
                builtins[details["number"]] = details["profile"]
            elif name == "slots":
                slots = details["slots"]
            else:
                return builtins, slots

    def disconnect(self):
        self.link.disconnect()
        self.wait("disconnected")

    def read(self, slot):
        self.link.read_slot(slot)
        while True:
            details = self.wait("slot_read")
            if details["slot"] == slot:
                return details["profile"]

    def save(self, slot, profile):
        self.link.save_slot(slot, profile)
        return self.wait("saved")

    def backup(self):
        self.link.backup()
        details = self.wait("backed_up")
        assert details["path"] is not None, details
        return details["path"]

    def restore(self, backup, tuning=True, other=True, profiles=True):
        self.link.restore(backup, tuning, other, profiles)
        return self.wait("restored")

    def until_owed(self, count):
        fixtures.waiting[0] = f"{count} flush(es) to be outstanding"
        while self.link.oven.owed != count:
            time.sleep(0.001)


@contextmanager
def session(directory):
    one = Session(Path(directory) / "data")
    try:
        yield one
    finally:
        one.link.close()
        assert not one.link.thread.is_alive(), "the port thread did not end"


@contextmanager
def no_polling(one):
    """From here on no readings are asked for unprompted, so the only replies outstanding are to what the test asked
    for. Returns with the port thread idle."""
    original = t962_link.POLL_SECONDS
    t962_link.POLL_SECONDS = 3600
    try:
        with one.link.wake:
            one.link.next_poll = time.monotonic() + t962_link.POLL_SECONDS
        one.link.read_builtin(0)  # Runs after whatever is under way.
        while not one.wait("builtin")["asked"]:
            pass
        one.wait("idle")
        yield
    finally:
        t962_link.POLL_SECONDS = original


def raw(oven):
    """A plain t962 connection to a test oven, for looking at it from outside the window."""
    import serial
    return t962.open_port(serial, oven.port)


def ask(oven, *commands):
    """Send commands to a test oven and return each (reply, end)."""
    with raw(oven) as port:
        one = t962.Oven(port)
        return [one.command(command) for command in commands]


def ends(oven, *commands):
    return [end for _, end in ask(oven, *commands)]


def steps(name, *rows, melting=None):
    return files.Profile(name, "steps", [[temp, str(seconds)] for temp, seconds in rows], melting)


def curve(name, *values):
    return files.Profile(name, "curve", [[str(value)] for value in values])


def lowest_settings():
    return {n: str(Decimal(low).scaleb(-decimals)) for n, _, decimals, low, _ in files.SETTINGS}


def numbered_slots():
    return [line for n in range(1, 9) for line in (b"import steps %d 150.0/90" % n, b"name profile %d S%d" % (n, n))]


@contextmanager
def scripted_session(directory):
    """A connected Link on a scripted wire, asking for nothing the test did not ask for."""
    original = t962_link.POLL_SECONDS
    t962_link.POLL_SECONDS = 3600
    try:
        with scripted_oven() as script, session(directory) as one:
            one.link.connect(script.port, 115200)
            script.serve(b"backup")
            script.write(fixtures.standard_reply(b"backup"))
            one.wait("loaded")
            yield script, one
    finally:
        t962_link.POLL_SECONDS = original


def confirm_stop(script):
    """The oven's side of the question that follows a STOP: the flush, then "values"."""
    assert script.line() == FLUSH
    script.write(DAMAGED)
    assert script.line() == b"values\n"
    script.write(VALUES + b"# ok\n")


def until(predicate, what):
    fixtures.waiting[0] = what
    while not predicate():
        time.sleep(0.001)


# The firmware's limits, held to the firmware itself.

def test_limits_match_the_firmware(executable, directory):
    with host_oven(executable, directory) as oven:
        oven.control(b"p")  # A partial line, so the first flush has something to damage.
        reply, _ = ask(oven, b"list settings")[0]
        listed = {}
        for line in reply:
            head, _, span = line.decode().rpartition(" (")
            _, number, rest = head.split(" ", 2)
            name, _, _ = rest.rpartition(" ")
            low, high = span.rstrip(")").split("..")
            listed[int(number)] = name, low, high
        assert sorted(listed) == [row[0] for row in files.SETTINGS], listed
        for number, name, decimals, low, high in files.SETTINGS:
            shown = [str(Decimal(value).scaleb(-decimals)) for value in (low, high)]
            assert listed[number][0] == name, (number, listed[number])
            assert [Decimal(x) for x in listed[number][1:]] == [Decimal(x) for x in shown], (number, listed[number])
            step = Decimal(1).scaleb(-decimals)
            for text, allowed in ((shown[0], True), (shown[1], True),
                                  (str(Decimal(shown[1]) + step), False), (str(Decimal(shown[0]) - step), False)):
                end = ends(oven, f"setting {number} {text}".encode())[0]
                assert (end == b"# ok") is allowed, (number, text, end)
                assert (files.setting_units(number, text) is not None) is allowed, (number, text)

        def model(values):
            return " ".join(f"{Decimal(value).scaleb(-6):f}" for value in values)

        middle = [(low + high) // 2 for low, high in zip(files.MODEL_LOW, files.MODEL_HIGH)]
        cases = [(list(files.MODEL_LOW), True), (list(files.MODEL_HIGH), True)]
        for index in range(5):
            for bound, past in ((files.MODEL_HIGH, 1), (files.MODEL_LOW, -1)):
                values = middle.copy()
                values[index] = bound[index] + past
                if values[index] >= 0:
                    cases.append((values, False))
                values = middle.copy()
                values[index] = bound[index]
                cases.append((values, True))
        for values, allowed in cases:
            end = ends(oven, f"model {model(values)}".encode())[0]
            assert (end == b"# ok") is allowed, (values, end)
            assert (files.model_units(model(values)) is not None) is allowed, values

        # A profile the editor passes is one the oven takes, and the other way round.
        cases = [steps("A" * 18, ("30.0", 5), ("260.0", 600)), steps("A" * 19, ("150", 60)),
                 steps("", ("150", 60)), steps("LIMITS", *[("150", 60)] * 8), steps("LIMITS", *[("150", 60)] * 9),
                 curve("C", *[260] * 48), curve("C", *[100] * 49), curve("C", 1, 1), curve("C", 100)]
        cases += [steps("LIMITS", (temp, 60)) for temp in ("29.9", "260.1", "30.00", "150")]
        cases += [steps("LIMITS", ("150", seconds)) for seconds in (4, 5, 600, 601)]
        cases += [curve("C", 100, value, 100) for value in (0, 1, 260, 261)]
        for profile in cases:
            name = b"name profile 2 " + profile.name.encode()
            if profile.kind == "curve":
                data = b"import profile 2 " + ",".join(row[0] for row in profile.rows).encode()
            else:
                data = b"import steps 2 " + ",".join("/".join(row) for row in profile.rows).encode()
            end_data, end_name = ends(oven, data, name)
            taken = end_data == b"# ok" and end_name == b"# ok"
            assert (not files.problems(profile)) is taken, (profile, end_data, end_name)

        # The melting point: the firmware's own answers.
        words = oven.control(b"m")[0].split()
        assert words[0] == b"melting"
        assert tuple(int(w) // 10 for w in words[1:6]) == files.BUILTIN_MELTING
        for word in words[6:]:
            peak, melting = (int(part) for part in word.split(b":"))
            assert files.melting_from_peak(peak / 10) == melting // 10, (peak, melting)


def test_files(directory):
    directory = Path(directory)
    one = steps("Round trip", ("150.0", 90), ("217.5", 45), ("30.0", 600), melting=183)
    two = curve(" A curve ", 25, 60, 100, 150, 200, 220, 200, 150, 100, 60, 40)
    for index, profile in enumerate((one, two)):
        for kind in ("txt", "csv"):
            path = directory / f"{index}.{kind}"
            files.write_file(path, files.export_text(path, profile))
            loaded, note = files.load_file(path)
            assert files.same(loaded, profile) and loaded.melting == profile.melting and not note, (loaded, profile)
    assert (directory / "0.csv").read_text().splitlines()[3:] == [
        "seconds,C", "0,25.0", "90,150.0", "135,217.5", "735,30.0"]
    assert (directory / "1.csv").read_text().splitlines()[-1] == "100,40"

    # A spreadsheet's CSV: no comments, a title row, CRLF and a byte order mark.
    table = directory / "from sheet.csv"
    table.write_bytes(b"\xef\xbb\xbfTime (s),Temp (C)\r\n0,25\r\n90,150\r\n180,180.5\r\n")
    loaded, _ = files.load_file(table)
    assert files.same(loaded, steps("from sheet", ("150", 90), ("180.5", 90))), loaded
    table.write_text("seconds,C\n" + "".join(f"{n * 10},{25 + n}\n" for n in range(12)))
    loaded, _ = files.load_file(table)
    assert loaded.kind == "curve" and [row[0] for row in loaded.rows] == [str(25 + n) for n in range(12)]
    # Many rows at odd times become a curve through them.
    table.write_text("".join(f"{n * 7},{25 + n * 7}\n" for n in range(21)))
    loaded, note = files.load_file(table)
    assert loaded.kind == "curve" and "curve" in note
    assert [int(row[0]) for row in loaded.rows] == [25 + 10 * n for n in range(15)], loaded.rows
    for bad in ("0,25\n90,150\n60,100\n", "0,25\n3,150\n", "0,25\n90,400\n", "0,25\n90,abc\n", "",
                "".join(f"{n * 40},{100}\n" for n in range(14))):
        table.write_text(bad)
        try:
            files.load_file(table)
        except t962.InputError:
            pass
        else:
            raise AssertionError(bad)

    # A file with every slot: the chosen slot's profile, and a clear answer otherwise.
    every = directory / "eight.txt"
    every.write_text("".join(f"import steps {n} {100 + n}/30\nname profile {n} S{n}\n" for n in range(1, 9)))
    loaded, note = files.load_file(every, 3)
    assert files.same(loaded, steps("S3", ("103", 30))) and "slot 3" in note
    try:
        files.load_file(every)
    except t962.InputError as exc:
        assert "8 profiles" in str(exc)
    else:
        raise AssertionError("an ambiguous file was accepted")


def test_library(executable, directory):
    directory = Path(directory)
    folder = directory / "library"
    folder.mkdir()
    (folder / "bare.txt").write_text("import steps 1 150/90,200/30\n")
    (folder / "full.txt").write_text(
        "# title: Full one\n# source: sheet A, 250 \u00b0C\n# melting: 217\n# sheet peak: 245\n# our peak: 215\n"
        "# status: untested\n# note: first\n# note: second\nimport steps 1 150/90,215/30\nname profile 1 FULL\n",
        encoding="utf-8")
    (folder / "broken.txt").write_text("# title: Broken\nimport steps 1 500/90\n")
    (folder / "two.txt").write_text("import steps 1 150/90\nimport steps 2 150/90\n")
    entries = {entry.path.name: entry for entry in files.load_library(folder)}
    full = entries["full.txt"]
    assert (full.title, full.source, full.melting, full.sheet_peak, full.our_peak, full.status, full.notes) == \
        ("Full one", "sheet A, 250 \u00b0C", 217, "245", "215", "untested", ["first", "second"])
    assert full.profile.name == "FULL" and full.profile.melting == 217 and not full.error
    bare = entries["bare.txt"]
    assert bare.title == "bare" and bare.melting is None and bare.profile.name == "bare" and not bare.error
    assert entries["broken.txt"].profile is None and "line 2" in entries["broken.txt"].error
    assert entries["two.txt"].profile is None and entries["two.txt"].error

    # Every file in the real library goes to the oven and reads back the same.
    real = files.load_library(LIBRARY)
    with host_oven(executable, directory) as oven, session(directory) as one:
        one.connect(oven.port)
        for number, entry in enumerate(real):
            assert not entry.error, (entry.path.name, entry.error)
            assert not files.problems(entry.profile), (entry.path.name, files.problems(entry.profile))
            slot = number % files.SLOTS + 1
            saved = one.save(slot, entry.profile)
            assert saved["ok"], (entry.path.name, saved["message"])
            assert files.same(one.read(slot), entry.profile), entry.path.name
    return len(real)


def test_read_edit_save(executable, directory):
    directory = Path(directory)
    with host_oven(executable, directory) as oven, session(directory) as one:
        builtins, slots = one.connect(oven.port)
        assert sorted(builtins) == list(range(5)) and sorted(slots) == list(range(1, 9))
        assert [builtins[n].name for n in range(5)] == list(files.BUILTIN_NAMES)
        assert files.same(builtins[0], steps("SN63PB37", ("130.0", 90), ("160.0", 80), ("205.0", 45),
                                             ("170.0", 40))), builtins[0]
        assert one.link.firmware.startswith("v1.0 RC commit ")
        # Connecting only asks.
        sent = [line for line in oven.received().split(b"\n") if line not in (b"\x18", b"")]
        assert all(line in (b"values", b"about", b"list profiles", b"backup") or
                   line.startswith(b"dump profile ") for line in sent), sent

        edited = one.read(3)
        edited.name = " Edited one "
        edited.rows = [["140.5", "75"], ["183.0", "60"], ["214.9", "40"]]
        saved = one.save(3, edited)
        assert saved["ok"] and "read back" in saved["message"], saved
        assert files.same(one.read(3), edited)
        points = curve("Curve seven", 25, 80, 140, 160, 180, 205, 190, 120)
        assert one.save(7, points)["ok"]
        assert files.same(one.read(7), points)
        assert one.read(3).name == " Edited one "
        # Seen from outside the window, the oven holds what was typed.
        one.disconnect()
        assert ask(oven, b"dump profile 7")[0][0] == [
            b"# profile  Edited one  STEPS", b"# step 1 140.5 C 75 s", b"# step 2 183.0 C 60 s",
            b"# step 3 214.9 C 40 s"]

        # A saved file works with the command line, and reads back the same.
        saved_file = directory / "saved.txt"
        for slot, profile in ((5, steps("From a file", ("150", 90), ("215", 45), melting=217)), (6, points)):
            files.write_file(saved_file, files.to_text(profile))
            done = cli(oven.port, "send", saved_file, slot)
            assert done.returncode == 0, done.stderr
            one.connect(oven.port)
            assert files.same(one.read(slot), profile)
            one.disconnect()

        # An invalid profile is never sent, and the link stays up.
        one.connect(oven.port)
        before = len(oven.received())
        saved = one.save(1, steps("BAD", ("500", 5)))
        assert not saved["ok"] and "nothing was sent" in saved["message"], saved
        one.backup()
        assert b"500" not in oven.received()[before:]


def differs_everywhere(first, second):
    """The settings, slots and model that two backups have the same."""
    a, b = files.parse_backup(first), files.parse_backup(second)
    same = [n for n in a.settings if a.settings[n] == b.settings[n]]
    same += [f"slot {n}" for n in a.profiles if a.profiles[n] == b.profiles[n]]
    return same + (["model"] if a.model == b.model else [])


def body(path):
    return [line for line in path.read_text().splitlines() if not line.startswith("# date:")]


# Two sets of settings with no value in common, neither of them the defaults.
FIRST = {0: "101.5", 1: "33", 2: "7.5", 3: "12.5", 4: "1", 5: "55", 6: "44.4", 7: "21", 8: "22", 9: "-3.4",
         10: "1.017", 11: "5.6", 12: "0.981", 13: "203", 14: "-18.5"}
SECOND = {0: "88.0", 1: "7", 2: "3.0", 3: "8.0", 4: "0", 5: "12", 6: "51.0", 7: "33", 8: "44", 9: "2.0",
          10: "0.950", 11: "-1.5", 12: "1.100", 13: "251", 14: "4.0"}
MODEL = "30.000000 9.000000 3.000000 0.002000 0.400000"
OTHER_MODEL = "20.000000 8.000000 2.000000 0.001000 0.300000"


def set_everything(oven, settings, model, tag):
    commands = [f"setting {n} {value}".encode() for n, value in settings.items()]
    commands.append(f"model {model}".encode())
    for slot in range(1, 9):
        commands += [b"import steps %d %d/%d" % (slot, 100 + tag + slot, 20 + tag + slot),
                     b"name profile %d %s%d" % (slot, b"T%d-" % tag, slot)]
    assert set(ends(oven, *commands)) == {b"# ok"}


def test_backup_restore(executable, directory):
    directory = Path(directory)
    with host_oven(executable, directory) as oven, session(directory) as one:
        oven.control(b"p")
        # As shipped: a model flagged "default", and two slots holding curves.
        for slot in (2, 8):
            assert ends(oven, b"import profile %d 25,90,150,180" % slot) == [b"# ok"]
        for round_, model in enumerate(("default", MODEL)):
            if model != "default":
                set_everything(oven, FIRST, model, 1)
            one.connect(oven.port)
            first = one.backup()
            backup = files.parse_backup(first)
            assert backup.model == model, backup.model
            assert f"model {model}" in first.read_text()
            assert backup.header["firmware"].startswith("v1.0 RC commit ") and backup.header["date"]
            one.disconnect()
            # A fahrenheit display has two values, so each round changes to the set that differs from its backup.
            set_everything(oven, FIRST if round_ == 0 else SECOND, OTHER_MODEL if round_ == 0 else "default", 2)
            one.connect(oven.port)
            assert differs_everywhere(first, one.backup()) == []
            restored = one.restore(backup)
            assert restored["ok"] and "all match" in restored["message"], restored
            assert "unified offset" not in restored["message"], restored  # Both sides have it.
            assert len(restored["written"]) == 15 + 1 + 16
            third = one.backup()
            assert body(third) == body(first), (body(third), body(first))
            one.disconnect()

        # Only the chosen part is written.
        set_everything(oven, SECOND, OTHER_MODEL, 3)
        one.connect(oven.port)
        before = files.parse_backup(one.backup())
        for chosen, ids, count in (((True, False, False), files.TUNING_SETTINGS, 6),
                                   ((False, True, False), (0, 1, 2, 3, 4, 5, 6, 7, 8, 13), 10),
                                   ((False, False, True), (), 16)):
            start = len(oven.received())
            restored = one.restore(backup, *chosen)
            assert restored["ok"] and len(restored["written"]) == count, restored
            sent = oven.received()[start:].split(b"\n")
            assert {int(l.split()[1]) for l in sent if l.startswith(b"setting ")} == set(ids), (chosen, sent)
            assert any(l.startswith(b"model ") for l in sent) is chosen[0]
            assert any(l.startswith((b"import ", b"name ")) for l in sent) is chosen[2]
            after = files.parse_backup(one.backup())
            for number, value in after.settings.items():
                assert value == (backup if number in ids else before).settings[number], (chosen, number, value)
            assert after.model == (backup if chosen[0] else before).model
            assert after.profiles == (backup if chosen[2] else before).profiles
            before = after


def test_restore_checks_the_whole_file(directory):
    directory = Path(directory)
    good = files.format_backup("v", lowest_settings(), "default", numbered_slots())
    path = directory / "backup.txt"
    path.write_text(good)
    assert files.parse_backup(path).model == "default"
    path.write_bytes(good.replace("\n", "\r\n").encode())
    assert files.parse_backup(path).settings[9] == "-20.0"
    lines = good.splitlines()

    def without(text):
        return "\n".join(line for line in lines if not line.startswith(text)) + "\n"

    bad = {
        "not a backup": "setting 0 75\n" + good,
        "cut short": good[:len(good) // 2],
        "no end": without("# end of backup"),
        "missing setting": without("setting 13 "),
        "missing model": without("model "),
        "missing slot": without("import steps 8 "),
        "missing name": without("name profile 3 "),
        "out of range": good.replace("setting 2 0.5\n", "setting 2 30.1\n"),
        "gain out of range": good.replace("setting 10 0.800\n", "setting 10 0.799\n"),
        "model out of range": good.replace("model default", "model 45.000001 9 3 0.002 0.4"),
        "model short": good.replace("model default", "model 30 9 3 0.002"),
        "bad step": good.replace("import steps 4 150.0/90", "import steps 4 150.0/601"),
        "repeated": good.replace("model default", "model default\nsetting 0 75"),
        "a command": good.replace("model default", "model default\nreflow"),
        "slot 9": good.replace("import steps 4 ", "import steps 9 "),
    }
    for why, text in bad.items():
        assert text != good, why
        path.write_text(text)
        try:
            files.parse_backup(path)
        except t962.InputError as exc:
            assert str(path) in str(exc), exc
        else:
            raise AssertionError(why)


def test_a_setting_one_side_lacks(directory):
    """Older firmware has no unified offset. It is neither sent nor expected, and the program says what it left."""
    directory = Path(directory)
    older = [row for row in files.SETTINGS if row[0] not in files.LATER_SETTINGS]
    values = lowest_settings()
    values[14] = "-18.5"
    new, old = directory / "new.txt", directory / "old.txt"
    new.write_text(files.format_backup("v", values, "default", numbered_slots()))
    old.write_text(files.format_backup("v", {row[0]: values[row[0]] for row in older}, "default", numbered_slots()))
    assert "\nsetting 14 -18.5\n" in new.read_text() and "setting 14" not in old.read_text()
    assert files.parse_backup(new).settings[14] == "-18.5" and 14 not in files.parse_backup(old).settings

    def drive(script, rows, held, until_command, refuse=None):
        listing = b"".join(b"# %d %s %s (0..1)\n" % (row[0], row[1].encode(), held[row[0]].encode()) for row in rows)
        sent = []
        while not sent or sent[-1] != until_command:
            line = script.line()
            if line == FLUSH:
                script.write(DAMAGED)
                continue
            sent.append(line[:-1])
            if sent[-1] == refuse:
                script.write(b"# error: busy\n")
                return sent
            script.write(listing + b"# ok\n" if sent[-1] == b"list settings" else fixtures.standard_reply(sent[-1]))
        return sent

    def settings_sent(sent):
        return [int(line.split()[1]) for line in sent if line.startswith(b"setting ")]

    newer_oven = dict(values)
    newer_oven[14] = "-7.0"
    cases = (
        # The file, the oven's rows and values, what is chosen, the settings sent, what is said.
        (new, older, values, True, [9, 10, 11, 12],
         "This firmware has no setting 14 (unified offset C): the file's -18.5 was not sent."),
        (old, files.SETTINGS, newer_oven, True, [9, 10, 11, 12],
         "The file has no setting 14 (unified offset C): the oven's -7.0 was left as it is."),
        (old, older, values, True, [9, 10, 11, 12], None),
        (new, files.SETTINGS, values, True, [9, 10, 11, 12, 14], None),
        (new, older, values, False, [0, 1, 2, 3, 4, 5, 6, 7, 8, 13], None),
    )
    for number, (path, rows, held, tuning, expected, said) in enumerate(cases):
        folder = directory / f"case{number}"
        folder.mkdir()
        with scripted_session(folder) as (script, one):
            one.link.restore(files.parse_backup(path), tuning, not tuning, False)
            sent = drive(script, rows, held, b"backup")
            restored = one.wait("restored")
            assert settings_sent(sent) == expected, (number, sent)
            assert restored["ok"] and "all match" in restored["message"], (number, restored)
            if said:
                assert restored["message"].endswith(said), (number, restored)
            else:
                assert "unified offset" not in restored["message"], (number, restored)

    folder = directory / "refused"
    folder.mkdir()
    with scripted_session(folder) as (script, one):
        one.link.restore(files.parse_backup(new), True, True, True)
        assert drive(script, older, values, b"backup", refuse=b"list settings") == [b"list settings"]
        restored = one.wait("restored")
        assert not restored["ok"] and not restored["written"], restored
        assert restored["message"].startswith("Nothing was written: "), restored

    for rows, said in ((older, True), (files.SETTINGS, False)):
        folder = directory / f"backup{said}"
        folder.mkdir()
        with scripted_session(folder) as (script, one):
            one.link.backup()
            drive(script, rows, values, b"backup")
            done = one.wait("backed_up")
            written = files.parse_backup(done["path"])
            assert (14 in written.settings) is not said
            assert ("This firmware has no setting 14 (unified offset C), so it is not in the file."
                    in done["message"]) is said, done


def test_refusals_and_a_running_oven(executable, directory):
    directory = Path(directory)
    # The simulated oven heats as it should; with fixed probes the run would sooner or later stop for NO RISE.
    with host_oven(executable, directory, plant=True) as oven:
        oven.control(b"p")
        assert ends(oven, b"reflow") == [b"# ok"]  # Running before the program connects.
        start = len(oven.received())
        with session(directory) as one:
            one.link.connect(oven.port, 115200)
            assert one.wait("values")["values"]["mode"] == "REFLOW"
            one.wait("loaded")
            saved = one.save(1, steps("NO", ("150", 90)))
            assert not saved["ok"] and "the oven is running" in saved["message"], saved
            assert "Nothing was written" in saved["message"]
            path = directory / "whole.txt"
            path.write_text(files.format_backup("v", lowest_settings(), "default", numbered_slots()))
            restored = one.restore(files.parse_backup(path))
            assert not restored["ok"] and "the oven is running" in restored["message"], restored
            assert "0 of 32 written" in restored["message"], restored
            one.link.tune()
            assert "running" in one.wait("tune_refused")["message"]
        # Closing sent nothing but what was asked for, and left the run going.
        sent = oven.received()[start:].split(b"\n")
        assert b"stop" not in sent and b"reflow" not in sent, sent
        assert b"mode REFLOW" in ask(oven, b"values")[0][0][-1]
        with session(directory) as one:
            start = len(oven.received())
            one.connect(oven.port)
            assert b"stop" not in oven.received()[start:].split(b"\n")
            one.link.stop()
            result = one.wait("stop_result")
            assert result["ok"] and "STANDBY" in result["message"], result
            assert one.wait("values")["values"]["mode"] == "STANDBY"


def test_stop_while_a_reply_is_owed(executable, directory):
    """STOP while the oven has not even answered the flush: the firmware then answers both flushes first."""
    directory = Path(directory)
    with host_oven(executable, directory) as oven, session(directory) as one:
        one.connect(oven.port)
        with no_polling(one):
            oven.pause()
            one.link.backup()
            one.until_owed(1)
            one.link.stop()
            one.until_owed(2)
            oven.resume()
            result = one.wait("stop_result")
        assert result["ok"], result
        assert "gave_up" in one.names() and "backed_up" not in one.names(), one.names()
        assert one.save(1, steps("AFTER", ("150", 90)))["ok"]  # The pairing is still right.


def test_stop_before_a_job_starts(executable, directory):
    """STOP pressed while the port thread has not yet taken up what was asked for."""
    with host_oven(executable, directory) as oven, session(directory) as one:
        ask(oven, b"values")  # The simulated oven says "# boot" on first contact; have that over with.
        with one.link.wake:  # The port thread cannot take a job meanwhile.
            one.link.connect(oven.port, 115200)
            one.link.stop()
        assert one.wait("stop_result")["ok"], one.log  # The port is still opened, and STOP sent on it.
        assert "connected" in one.names() and "dropped" not in one.names(), one.names()
        one.wait("loaded")
        with no_polling(one):
            start = len(oven.received())
            with one.link.wake:
                one.link.backup()
                one.link.tune()
                one.link.stop()
            assert [one.wait("dropped")["what"] for _ in range(2)] == ["Backing up", "Starting AUTO TUNE"]
            assert one.wait("stop_result")["ok"]
        sent = oven.received()[start:].split(b"\n")
        assert b"tune" not in sent and b"about" not in sent and b"stop" in sent, sent


def test_stop_during_a_transfer(directory):
    """STOP with a backup half received; a queued AUTO TUNE must not be sent afterwards."""
    with scripted_oven() as script, session(directory) as one:
        one.link.connect(script.port, 115200)
        script.serve(b"backup")  # The initial read.
        script.write(fixtures.standard_reply(b"backup"))
        one.wait("loaded")
        one.link.backup()
        script.serve(b"backup")
        reply = fixtures.standard_reply(b"backup").splitlines(keepends=True)
        script.write(b"".join(reply[:5]))
        one.link.tune()
        one.link.stop()
        assert script.line() == FLUSH and script.line() == b"stop\n"  # Sent with the transfer unfinished.
        script.write(b"".join(reply[5:]) + DAMAGED + b"# ok\n")
        assert script.line() == FLUSH
        script.write(DAMAGED)
        assert script.line() == b"values\n"
        script.write(VALUES + b"# ok\n")
        assert one.wait("stop_result")["ok"]
        script.serve(b"values")  # The next poll: a queued tune would have come before it.
        script.write(VALUES + b"# ok\n")
        assert b"tune\n" not in script.received, script.received
        assert "backed_up" not in one.names()

        # A STOP the oven does not confirm.
        one.link.stop()
        script.serve(b"values")
        script.write(VALUES.replace(b"STANDBY", b"REFLOW") + b"# ok\n")
        result = one.wait("stop_result")
        assert not result["ok"] and "Check the oven" in result["message"], result
        assert "sent, not confirmed" in result["message"] and "STANDBY" in result["message"], result


def test_editing_and_restart(directory):
    with scripted_oven() as script, session(directory) as one:
        one.link.connect(script.port, 115200)
        script.serve(b"backup")
        script.write(fixtures.standard_reply(b"backup"))
        one.wait("loaded")
        for reply, words in ((b"# error: editing\n", "edited on the oven"),
                             (b"# error: not saved\n", "did not save")):
            one.link.save_slot(1, steps("X", ("150", 90)))
            script.serve(b"import steps 1 150.0/90")
            script.write(reply)
            saved = one.wait("saved")
            assert not saved["ok"] and words in saved["message"], saved

        # The oven restarts with a command outstanding.
        one.link.backup()
        script.serve(b"about")
        script.write(b"# boot\n")
        assert one.wait("restarted")["what"] == "Backing up"
        script.serve(b"backup")  # It reads the oven again by itself.
        script.write(fixtures.standard_reply(b"backup"))
        one.wait("loaded")


@contextmanager
def reply_limit_on_request(one):
    """The oven's time to answer runs out when the test says so, not by the clock: until then it never does, and the
    saying is taken back on the port thread itself, before it asks again."""
    expired, owed, now = threading.Event(), [], [0.0]

    def monotonic():
        if expired.is_set():
            now[0] += t962.REPLY_TIMEOUT
        return now[0]

    def hook(name):
        if name == "silent":
            expired.clear()
            owed.append(one.link.oven.owed)

    original = t962.time
    t962.time = SimpleNamespace(monotonic=monotonic)
    one.hook = hook
    try:
        yield expired, owed
    finally:
        t962.time = original


def test_silent_oven(directory):
    with scripted_oven() as script, session(directory) as one, reply_limit_on_request(one) as (expired, owed):
        one.link.connect(script.port, 115200)
        assert script.line() == FLUSH  # Never answered.
        expired.set()
        one.wait("silent")
        assert owed == [0]  # Nothing from before is waited for.
        assert script.line() == FLUSH
        script.write(DAMAGED)
        script.serve(b"backup")
        script.write(fixtures.standard_reply(b"backup"))
        one.wait("loaded")


def test_tune(executable, directory):
    directory = Path(directory)
    with host_oven(executable, directory, plant=True) as oven, session(directory) as one:
        one.connect(oven.port)
        values = one.wait("values")["values"]
        assert values["mode"] == "STANDBY" and values["left"] < 40 and values["right"] < 40, values

        def minute():
            oven.control(b"M")
            return one.wait("values")["values"]

        one.link.tune()
        one.wait("tune_started")
        assert minute()["mode"] == "TUNE"
        one.link.stop()
        assert one.wait("stop_result")["ok"]
        for _ in range(12):  # Simulated minutes: a report would have come within 9.
            assert minute()["mode"] == "STANDBY"
        assert "tune_report" not in one.names()

        # Cool to under 40 C again, then a whole tune to the firmware's own report.
        fixtures.waiting[0] = "the simulated oven to cool under 40 C"
        while True:
            values = minute()
            if values["left"] < 40 and values["right"] < 40:
                break
        one.link.tune()
        one.wait("tune_started")
        modes, report = [], None
        while report is None:
            oven.control(b"M")
            name, details = one.next("values", "tune_report")
            if name == "tune_report":
                report = details
            else:
                modes.append(details["values"]["mode"])
                assert len(modes) < 40, modes  # Simulated minutes, not real ones.
        assert "TUNE" in modes and "STANDBY" in modes, modes
        lines = report["lines"]
        assert lines[0].startswith("# tune old model element ") and lines[-1].startswith("# tune saved, fit error ")
        assert any(line.startswith("# tune cooling: ") for line in lines)
        assert report["path"].parent == directory / "data"
        kept = report["path"].read_text().splitlines()
        assert kept[0] == "# T-962 V2 AUTO TUNE report" and kept[1].startswith("# firmware: v1.0 RC")
        assert kept[3:] == lines
        assert one.wait("values")["values"]["mode"] == "STANDBY"  # The report's "# ok" was not taken as ours.
        # The oven now holds the constants the report names, and a backup carries them.
        new = lines[1].split()
        assert new[:3] == ["#", "tune", "new"]
        assert files.parse_backup(one.backup()).model == " ".join(new[5::2]), lines[1]


def test_port_busy(executable, directory):
    with host_oven(executable, directory) as oven:
        with raw(oven), session(directory) as one:
            one.link.connect(oven.port, 115200)
            details = one.wait("disconnected")
            assert "in use by another program" in details["message"], details
            refused = cli(oven.port, "cmd", "values")
            assert refused.returncode == 2 and b"in use by another program" in refused.stderr, refused.stderr
        with session(directory) as one:
            one.connect(oven.port)  # Free again.
            refused = cli(oven.port, "cmd", "values")
            assert refused.returncode == 2 and b"in use" in refused.stderr, refused.stderr
            one.disconnect()
            assert cli(oven.port, "cmd", "values").returncode == 0


def test_cable_pulled(executable, directory):
    directory = Path(directory)
    with session(directory) as one:
        with host_oven(executable, directory) as oven:  # Pulled while idle.
            one.connect(oven.port)
            oven.unplug()
            details = one.wait("disconnected")
            assert details["lost"] and "was lost" in details["message"], details
        with host_oven(executable, directory, "rx2") as oven:  # Pulled with a command waiting.
            one.connect(oven.port)
            with no_polling(one):
                oven.pause()
                one.link.backup()
                one.until_owed(1)
                oven.unplug()
                assert one.wait("disconnected")["lost"]
        with host_oven(executable, directory, "rx3") as oven:  # Pulled, then STOP.
            one.connect(oven.port)
            oven.unplug()
            one.link.stop()
            name, details = one.next("disconnected", "stop_result")
            if name == "stop_result":
                assert not details["ok"], details
                assert one.wait("disconnected")["lost"]
        with host_oven(executable, directory, "rx4") as oven:  # And it connects again.
            one.connect(oven.port)
            assert one.save(1, steps("BACK", ("150", 90)))["ok"]
            one.disconnect()
        one.link.connect("/dev/pts/999999", 115200)
        assert "Cannot open" in one.wait("disconnected")["message"]


def test_new_files_are_not_private(directory):
    directory = Path(directory)
    old = os.umask(0o022)
    try:
        path = directory / "profile.txt"
        files.write_file(path, "first\n")
        assert stat.S_IMODE(path.stat().st_mode) == 0o644, oct(path.stat().st_mode)
        path.chmod(0o640)
        files.write_file(path, "second\n")
        assert stat.S_IMODE(path.stat().st_mode) == 0o640 and path.read_text() == "second\n"
        assert list(directory.iterdir()) == [path]  # Nothing is left beside it.
    finally:
        os.umask(old)


def test_comments_go_back_with_one_profile(directory):
    directory = Path(directory)
    path = directory / "mine.txt"
    path.write_bytes(b"# title: Mine\n# source: a sheet, \xb0C\n#melting : 217\n  # note: keep me\n"
                     b"import steps 1 150/90,215/30\nname profile 1 MINE\n")
    kept = files.kept_comments(path)
    profile, _ = files.load_file(path)
    profile.melting = 183
    files.write_file(path, files.export_text(path, profile, kept))
    assert path.read_bytes().splitlines() == [
        b"# title: Mine", b"# source: a sheet, \xb0C", b"# melting: 183", b"  # note: keep me",
        b"import steps 1 150.0/90,215.0/30", b"name profile 1 MINE"]
    for text in ("import steps 1 150/90\nimport steps 2 150/90\n",
                 "import steps 1 150/90\nname profile 1 A\nname profile 2 B\n"):
        path.write_text(text)
        assert files.kept_comments(path) is None, text  # Saving one profile over it would lose the rest.


def test_save_without_a_reply(directory):
    """A line that left here and got no reply may have been taken; one that never left was not."""
    for case, (answered, last, words) in enumerate((
        (0, FLUSH, "Nothing was written"),
        (0, b"import steps 1 150.0/90\n", "The values may have been written; read the slot to check"),
        (1, b"name profile 1 NEW\n",
         "The values were written; the name may have been written; read the slot to check"),
    )):
        folder = Path(directory) / str(case)
        folder.mkdir()
        with scripted_session(folder) as (script, one):
            one.link.save_slot(1, steps("NEW", ("150", 90)))
            for _ in range(answered):
                script.serve(b"import steps 1 150.0/90")
                script.write(b"# ok\n")
            if last == FLUSH:
                assert script.line() == FLUSH
            else:
                script.serve(last[:-1])
            script.wire.close()  # The cable.
            saved = one.wait("saved")
            assert not saved["ok"] and words in saved["message"], (words, saved["message"])


def test_stop_during_a_save(directory):
    with scripted_session(directory) as (script, one):
        one.link.save_slot(2, steps("NEW", ("150", 90)))
        script.serve(b"import steps 2 150.0/90")
        script.write(b"# ok\n")
        script.serve(b"name profile 2 NEW")
        one.link.stop()
        assert script.line() == FLUSH and script.line() == b"stop\n"
        script.write(b"# ok\n" + DAMAGED + b"# ok\n")
        confirm_stop(script)
        name, cut = one.next("cut_short", "stop_result")
        assert name == "cut_short", "nothing was said about the save that STOP cut short"
        assert cut["slots"] == [2], cut
        assert "values were written; the name may have been written" in cut["message"], cut
        assert one.wait("stop_result")["ok"]
        script.serve(b"backup")  # Idle: the slot is read again without being asked.
        script.write(fixtures.standard_reply(b"backup"))
        assert list(one.wait("slots")["slots"]) == [2]


def test_stop_during_a_restore(directory):
    directory = Path(directory)
    path = directory / "backup.txt"
    path.write_text(files.format_backup("v", lowest_settings(), "default", numbered_slots()))
    with scripted_session(directory) as (script, one):
        one.link.restore(files.parse_backup(path), False, False, True)
        for line in numbered_slots()[:2]:
            script.serve(line)
            script.write(b"# ok\n")
        script.serve(numbered_slots()[2])
        one.link.stop()
        assert script.line() == FLUSH and script.line() == b"stop\n"
        script.write(b"# ok\n" + DAMAGED + b"# ok\n")
        confirm_stop(script)
        restored = one.wait("restored")
        assert "2 of 16 written and confirmed" in restored["message"], restored
        assert "slot 2 profile may have been written" in restored["message"], restored
        name, cut = one.next("cut_short", "stop_result")
        assert name == "cut_short", "the slots the restore touched are still taken as known"
        assert cut["slots"] == [1, 2], cut
        assert one.wait("stop_result")["ok"]
        script.serve(b"backup")
        script.write(fixtures.standard_reply(b"backup"))
        assert list(one.wait("slots")["slots"]) == [1, 2]


def test_restart_found_between_commands(directory):
    """A "# boot" that is already waiting when the next command is about to go out."""
    with scripted_session(directory) as (script, one):
        script.write(b"# boot\n")
        until(lambda: one.link.oven.port.in_waiting >= 7, "the restart message to arrive")
        t962_link.POLL_SECONDS = 1  # The pause after a restart, before the oven is read again.
        one.link.read_builtin(0)
        assert script.line() == FLUSH
        seen = []
        while not one.events.empty():
            seen.append(one.events.get())
        restarted = [details for name, details in seen if name == "restarted"]
        assert restarted == [{"what": "Reading a built-in"}], f"the restart went unnoticed: {[n for n, _ in seen]}"
        script.write(DAMAGED)
        assert script.line() == b"values\n"  # Reading it all again, not the command that was about to go.
        script.write(VALUES + b"# ok\n")
        script.serve(b"backup")
        script.write(fixtures.standard_reply(b"backup"))
        one.wait("loaded")


def test_restart_found_before_stop(directory):
    with scripted_session(directory) as (script, one):
        script.write(b"# boot\n")
        until(lambda: one.link.oven.port.in_waiting >= 7, "the restart message to arrive")
        t962_link.POLL_SECONDS = 1
        one.link.stop()
        assert script.line() == FLUSH and script.line() == b"stop\n"  # Not held back by the restart.
        script.write(DAMAGED + b"# ok\n")
        confirm_stop(script)
        result = one.wait("stop_result")
        assert result["ok"] and "restarted" in result["message"], result
        assert "restarted" in one.names(), one.names()
        script.serve(b"backup")  # And everything is read again.
        script.write(fixtures.standard_reply(b"backup"))
        one.wait("loaded")


def test_stop_written_though_the_drain_fails(executable, directory):
    directory = Path(directory)
    for number, failure in enumerate((t962.LinkError("serial link: passing trouble"), ValueError("odd"))):
        folder = directory / str(number)
        folder.mkdir()
        with host_oven(executable, folder) as oven, session(folder) as one:
            one.connect(oven.port)
            with no_polling(one):
                real, failures = one.link.oven.drain, [failure]

                def drain():
                    if failures:
                        raise failures.pop()
                    return real()

                one.link.oven.drain = drain
                start = len(oven.received())
                one.link.stop()
                name, result = one.next("stop_result", "disconnected")
                assert name == "stop_result" and result["ok"], (failure, name, result)
                assert b"\nstop\n" in oven.received()[start:]


def test_stop_that_could_not_be_written(executable, directory):
    directory = Path(directory)
    with scripted_session(directory) as (script, one):
        def write(data):
            raise OSError(5, "Input/output error")

        one.link.oven.port.write = write
        one.link.stop()
        result = one.wait("stop_result")
        assert not result["ok"] and "could not be sent" in result["message"], result
        assert "sent, not confirmed" not in result["message"] and one.wait("disconnected")["lost"]
    with host_oven(executable, directory) as oven, session(directory) as one:  # The connection already gone.
        one.connect(oven.port)
        oven.unplug()
        assert one.wait("disconnected")["lost"]
        one.link.stop()
        until(lambda: not one.link.stop_wanted, "STOP to be taken up")
        one.link.disconnect()
        name, result = one.next("stop_result", "disconnected")
        assert name == "stop_result", "STOP vanished without a word"
        assert not result["ok"] and "could not be sent" in result["message"], result


def test_stop_written_before_closing(executable, directory):
    """STOP pressed and the window closed before the port thread got to it."""
    directory = Path(directory)
    for case, job, at in (("waiting for a reply", "backup", "gave_up"), ("opening the port", "connect", "busy"),
                          ("not opened yet", "later", "disconnected")):
        folder = directory / job
        folder.mkdir()
        with host_oven(executable, folder) as oven, session(folder) as one:
            held, release = threading.Event(), threading.Event()

            def hook(name):
                if name == at and not held.is_set():
                    held.set()
                    release.wait()

            ask(oven, b"values")
            start = len(oven.received())
            if job == "backup":
                one.connect(oven.port)
                with no_polling(one):
                    oven.pause()
                    one.link.backup()
                    one.until_owed(1)
                    one.hook = hook
                    one.link.stop()
                    held.wait()
            elif job == "connect":
                one.hook = hook
                one.link.connect(oven.port, 115200)
                held.wait()
                one.link.stop()
            else:
                one.hook = hook
                one.link.disconnect()
                held.wait()
                one.link.connect(oven.port, 115200)
                one.link.stop()
            closer = threading.Thread(target=one.link.close)
            closer.start()
            until(lambda: one.link.quitting, "the window to be closing")
            release.set()
            closer.join()
            if job == "backup":
                oven.resume()
            ask(oven, b"values")  # By its reply the oven has taken in everything written before.
            assert b"\nstop\n" in oven.received()[start:], (case, oven.received()[start:])


def test_stop_pressed_twice(directory):
    """A second STOP gives up the first, which then reports nothing: the second says how STOP went, and tells of a
    restart the first had found. A first STOP given up by Disconnect or by closing still reports."""
    directory = Path(directory)
    for case in ("twice", "twice after a restart", "disconnect", "close", "twice and close"):
        folder = directory / case.replace(" ", "-")
        folder.mkdir()
        restart = case == "twice after a restart"
        with scripted_session(folder) as (script, one):
            if restart:
                script.write(b"# boot\n")
                until(lambda: one.link.oven.port.in_waiting >= 7, "the restart message to arrive")
                t962_link.POLL_SECONDS = 1
            held, release, real = threading.Event(), threading.Event(), one.link.oven.port.read

            def read(size):
                held.set()
                release.wait()
                return real(size)

            if case == "twice and close":
                one.link.oven.port.read = read
            one.link.stop()
            assert script.line() == FLUSH and script.line() == b"stop\n"  # Written, and not answered.
            if case in ("twice", "twice after a restart"):
                one.link.stop()
                assert script.line() == FLUSH and script.line() == b"stop\n"
                script.write(DAMAGED + b"# ok\n" + DAMAGED + b"# ok\n")
                confirm_stop(script)
                result = one.wait("stop_result")
                assert result["ok"] and one.names().count("stop_result") == 1, (case, result, one.names())
                assert "gave_up" in one.names(), one.names()
                assert ("had restarted" in result["message"]) is restart, (case, result)
                assert one.names().count("restarted") == restart, (case, one.names())
                if restart:
                    script.serve(b"backup")  # Everything is read again.
                    script.write(fixtures.standard_reply(b"backup"))
                    one.wait("loaded")
                continue
            if case == "disconnect":
                one.link.disconnect()
            elif case == "close":
                one.link.close()
            else:  # The second never runs, so the first is the only one that can report.
                until(held.is_set, "the first STOP to be waiting in a read")
                one.link.stop()
                closer = threading.Thread(target=one.link.close)
                closer.start()
                until(lambda: one.link.quitting, "the close to be asked for")
                release.set()
                closer.join()
                assert script.line() == FLUSH and script.line() == b"stop\n"  # Written before closing.
            result = one.wait("stop_result")
            assert not result["ok"] and "sent, not confirmed" in result["message"], (case, result)


def test_lost_link_drops_queued_work(executable, directory):
    directory = Path(directory)
    path = directory / "backup.txt"
    path.write_text(files.format_backup("v", lowest_settings(), "default", numbered_slots()))
    backup = files.parse_backup(path)
    with host_oven(executable, directory) as oven, session(directory) as one:
        one.connect(oven.port)
        with no_polling(one):
            oven.pause()
            one.link.backup()
            one.until_owed(1)
            one.link.restore(backup, True, True, True)
            oven.unplug()
            lost = one.wait("disconnected")
            assert lost["lost"] and "was lost" in lost["message"], lost
            one.link.restore(backup, True, True, True)  # Pressed before the window learnt of it.
            one.link.connect("/dev/pts/999999", 115200)  # A marker: it runs after whatever is left.
            after = one.wait("disconnected")
            assert "Cannot open" in after["message"], f"the cable message was overwritten: {after['message']}"
        dropped = [details["what"] for name, details in one.log if name == "dropped"]
        assert dropped == ["Restoring", "Restoring"], dropped


def test_report_kept_when_the_link_drops(directory):
    report = [b"# tune old model", b"# tune saved, fit error 0.10 C"]
    with scripted_session(directory) as (script, one):
        one.link.backup()
        script.serve(b"about")
        script.write(b"".join(line + b"\n" for line in report) + b"# ok\n")
        until(lambda: len(one.link.oven.reports) == 1, "the report to be read")
        script.wire.close()  # The cable, in the same job.
        name, details = one.next("tune_report", "disconnected")
        assert name == "tune_report", "the report was lost with the link"
        assert details["path"].read_text().splitlines()[-2:] == [line.decode() for line in report]
        assert one.wait("disconnected")["lost"]


HOLDER = """import os, sys
sys.path.insert(0, sys.argv[1])
import serial_guard
serial_guard.check(sys.argv[2])
os.open(sys.argv[2], os.O_RDWR | os.O_NOCTTY)
print("open", flush=True)
sys.stdin.read()
"""


def test_port_open_without_a_lock(executable, directory):
    """A serial monitor that takes no lock: another process, holding the port."""
    if not sys.platform.startswith("linux"):
        return
    directory = Path(directory)
    with host_oven(executable, directory) as oven, session(directory) as one:
        alias = directory / "by-id-name"
        alias.symlink_to(oven.port)
        with subprocess.Popen([sys.executable, "-c", HOLDER, str(fixtures.TESTS), oven.port],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as holder:
            assert holder.stdout.readline() == b"open\n"
            name = Path(f"/proc/{holder.pid}/comm").read_text().strip()
            for device in (oven.port, str(alias)):
                one.link.connect(device, 115200)
                event, details = one.next("connected", "disconnected")
                assert event == "disconnected", f"{device} was opened beside {name} {holder.pid}"
                assert f"open in {name} (PID {holder.pid})" in details["message"], details
            assert oven.received() == b""
            holder.stdin.close()
        one.connect(str(alias))  # Free again.


# The shared serial code, on a wire that hands out exactly what the test says.

class Wire:
    in_waiting = 255

    def __init__(self, *exchanges):
        self.exchanges = deque(exchanges)

    def write(self, data):
        expected = self.exchanges.popleft()
        assert data == expected, (data, expected)
        return len(data)

    def read(self, _size):
        item = self.exchanges.popleft()
        if callable(item):  # STOP pressed now.
            item()
            return b""
        assert isinstance(item, bytes) and item.startswith((b"#", b"name", b"import", b"1.0")), item
        return item


def test_pairing_after_giving_up():
    values = b"# left 25.0 right 25.0 actual 25.0 mode STANDBY stop none\n"
    confirm = [FLUSH, DAMAGED, b"values\n", values + b"# ok\n"]
    for before, after in (
        # Given up before the flush was answered: two "damaged line" replies are coming.
        ([FLUSH], [FLUSH + b"stop\n", DAMAGED, DAMAGED + b"# ok\n"]),
        # Given up with the command sent: its reply comes first.
        ([FLUSH, DAMAGED, b"backup\n"], [FLUSH + b"stop\n", b"name profile 1 A\n# ok\n", DAMAGED + b"# ok\n"]),
    ):
        event = threading.Event()
        wire = Wire(*before, event.set, *after, *confirm)
        oven = t962.Oven(wire)
        oven.abort = event
        try:
            oven.command(b"backup")
        except t962.Aborted:
            pass
        else:
            raise AssertionError("the command was not given up")
        event.clear()
        assert oven.command(b"stop") == ([], b"# ok")
        assert not wire.exchanges and oven.owed == 0


def test_report_wherever_it_arrives():
    report = [b"# tune old model\n", b"# tune new model\n", b"# tune saved, fit error 0.10 C\n"]
    expected = [line.rstrip(b"\n") for line in report]
    row = b"1.0,25.0,25.0,0.0,0.0,0,25.0,0,0,25.0,BAKE\n"
    for exchanges in (
        # While the flush is waited for.
        [FLUSH, *report, b"# ok\n", DAMAGED, b"values\n", VALUES, b"# ok\n"],
        # Between the flush's reply and the command's, with rows and events in among its lines.
        [FLUSH, DAMAGED, b"values\n", report[0], row, b"# sides apart\n", report[1], report[2], b"# ok\n", VALUES,
         b"# ok\n"],
    ):
        wire = Wire(*exchanges)
        oven = t962.Oven(wire)
        reply, end = oven.command(b"values")
        assert (reply, end) == ([VALUES.rstrip(b"\n")], b"# ok"), (reply, end)
        assert oven.reports == [expected] and not wire.exchanges
    # The reply to the "tune" command itself is not a report.
    wire = Wire(FLUSH, DAMAGED, b"tune\n", b"# tune\n", b"# ok\n")
    oven = t962.Oven(wire)
    assert oven.command(b"tune") == ([b"# tune"], b"# ok") and oven.reports == []
    assert parse_values([VALUES.rstrip(b"\n")])["mode"] == "STANDBY"


def test_a_timeout_forgets_what_was_owed():
    now = [0]

    def read(_size):
        now[0] += t962.REPLY_TIMEOUT
        return b""

    wire = SimpleNamespace(in_waiting=0, write=len, read=read)
    original = t962.time
    t962.time = SimpleNamespace(monotonic=lambda: now[0])
    try:
        oven = t962.Oven(wire)
        for _ in range(2):
            try:
                oven.command(b"values")
            except t962.LinkTimeout as exc:
                assert "serial flush" in str(exc)
            else:
                raise AssertionError("no timeout")
            assert oven.owed == 0
    finally:
        t962.time = original


# Windows: what differs there, tried on Linux through a changed sys.platform and stand-ins.

def window_module():
    """t962_gui needs tkinter, which these tests otherwise do not."""
    try:
        import t962_gui
    except ImportError:
        return None
    return t962_gui


def test_files_from_windows(executable, directory):
    """A byte order mark and CRLF, as Notepad and Excel may write them."""
    directory = Path(directory)
    body = b"# title: From Notepad\r\n# melting: 217\r\nimport steps 1 150/90,215/30\r\nname profile 1 NOTEPAD\r\n"
    expected = steps("NOTEPAD", ("150", 90), ("215", 30), melting=217)
    for number, data in enumerate((b"\xef\xbb\xbf" + body, b"\xef\xbb\xbfimport steps 1 150/90,215/30\r\n")):
        path = directory / f"{number}.txt"
        path.write_bytes(data)
        assert len(t962.read_profile_file(path, None)) == 2 - number
        loaded, _ = files.load_file(path)
        assert [row[0] for row in loaded.rows] == ["150.0", "215.0"], loaded
    path = directory / "0.txt"
    assert files.same(files.load_file(path)[0], expected)
    assert files.kept_comments(path) == ["# title: From Notepad", "# melting: 217"]
    entry = files.library_entry(path)
    assert not entry.error and entry.title == "From Notepad" and files.same(entry.profile, expected), entry
    with host_oven(executable, directory) as oven:  # The command line takes it too.
        done = cli(oven.port, "send", path, 4)
        assert done.returncode == 0, done.stderr

    # A backup opened and saved on Windows.
    text = files.format_backup("v", lowest_settings(), "default", numbered_slots())
    plain, windows = directory / "plain.txt", directory / "windows.txt"
    plain.write_bytes(text.encode())
    windows.write_bytes(b"\xef\xbb\xbf" + text.replace("\n", "\r\n").encode())
    assert files.parse_backup(windows) == files.parse_backup(plain)


def as_saved_by_a_spreadsheet(text):
    """A CSV opened and saved again: every line as wide as the table, CRLF, a byte order mark."""
    rows = text.splitlines()
    width = max(row.count(",") for row in rows)
    return b"\xef\xbb\xbf" + "".join(row + "," * (width - row.count(",")) + "\r\n" for row in rows).encode()


def test_csv_back_from_a_spreadsheet(directory):
    path = Path(directory) / "sheet.csv"
    for profile in (steps("SHEET", ("150", 90), ("215.5", 45), melting=217),
                    curve("A CURVE", 25, 60, 100, 150, 200, 220)):  # Few enough points to be taken for steps.
        path.write_bytes(as_saved_by_a_spreadsheet(files.to_csv(profile)))
        loaded, note = files.load_file(path)
        assert files.same(loaded, profile) and loaded.melting == profile.melting and not note, (loaded, profile)
    ends_with_a_comma = steps("A, B,", ("150", 90), melting=183)  # As written here: nothing is taken off.
    files.write_file(path, files.to_csv(ends_with_a_comma))
    assert files.same(files.load_file(path)[0], ends_with_a_comma)


@contextmanager
def windows_files(held=None):
    """Replacing and removing files as Windows does: not onto a read-only file or one held open, and a read-only file
    cannot be removed."""
    real_replace, real_unlink = Path.replace, Path.unlink

    def read_only(path):
        return path.exists() and not path.stat().st_mode & stat.S_IWUSR

    def replace(self, target):
        if Path(target) == held or read_only(Path(target)):
            raise PermissionError(13, "Access is denied")
        return real_replace(self, target)

    def unlink(self, *args, **kwargs):
        if read_only(self):
            raise PermissionError(13, "Access is denied")
        return real_unlink(self, *args, **kwargs)

    with fixtures.patched(Path, "replace", replace), fixtures.patched(Path, "unlink", unlink):
        yield


class Replies:
    """An oven that only answers "backup"."""

    def command(self, command):
        lines = fixtures.standard_reply(command).splitlines()
        return lines[:-1], lines[-1]


def test_replacing_a_file_windows_refuses(directory):
    directory = Path(directory)
    path = directory / "profile.txt"
    writers = (lambda: files.write_file(path, "new\n"), lambda: t962.save_profiles(Replies(), path))
    for mode, held, words in ((0o444, None, "it is read-only"), (0o644, path, "another program has it open")):
        for write in writers:
            path.write_text("old\n")
            path.chmod(mode)
            with fixtures.platform(), windows_files(held):
                try:
                    write()
                except OSError as exc:
                    assert words in str(exc) and str(path) in str(exc), exc
                else:
                    raise AssertionError("the refusal was not reported")
            assert list(directory.iterdir()) == [path], list(directory.iterdir())  # No temporary file is left.
            assert path.read_text() == "old\n" and stat.S_IMODE(path.stat().st_mode) == mode
            path.chmod(0o644)
    # Linux: its own error, as before.
    with windows_files(path):
        try:
            files.write_file(path, "new\n")
        except PermissionError as exc:
            assert "Access is denied" in str(exc)
        else:
            raise AssertionError("the refusal was not reported")


class WindowsSerial:
    """Stands in for pyserial on Windows: no device is behind it. `refusal` is what opening raises."""

    EIGHTBITS, PARITY_NONE, STOPBITS_ONE = 8, "N", 1

    def __init__(self, refusal=""):
        self.refusal, self.unplugged = refusal, False

    def Serial(self, **_):
        owner = self

        class Port:
            def open(self):
                if owner.refusal:
                    raise OSError(owner.refusal)

            def close(self):
                pass

            def write(self, data):
                return len(data)

            @property
            def in_waiting(self):
                owner.unplugged = True
                raise OSError("ClearCommError failed (PermissionError(13, 'Zugriff verweigert', None, 22))")

        return Port()


def refused(serial, kind):
    try:
        t962.open_port(serial, "COM3")
    except kind as exc:
        return str(exc)
    raise AssertionError("it opened")


def test_busy_port_on_windows(directory):
    german = WindowsSerial("could not open port 'COM3': PermissionError(13, 'Zugriff verweigert', None, 5)")
    missing = WindowsSerial("could not open port 'COM3': FileNotFoundError(2, 'Das System kann die Datei nicht "
                            "finden.', None, 2)")
    with fixtures.platform():
        assert "in use by another program" in refused(german, t962.PortBusy)
        assert "in use" not in refused(missing, t962.InputError)
        link_events = queue.Queue()
        link = Link(lambda event, **details: link_events.put((event, details)), german, Path(directory) / "data")
        link.connect("COM3", 115200)
        fixtures.waiting[0] = "the refusal to be reported"
        while True:
            name, details = link_events.get()
            if name == "disconnected":
                break
        assert "in use by another program" in details["message"] and not details["lost"], details
        link.close()
        # A pulled cable is error 13 there too: that is a lost link, not a port in use.
        pulled = WindowsSerial()
        link = Link(lambda event, **details: link_events.put((event, details)), pulled, Path(directory) / "data")
        link.connect("COM3", 115200)
        fixtures.waiting[0] = "the lost link to be reported"
        while True:
            name, details = link_events.get()
            if name == "disconnected":
                break
        link.close()
        assert pulled.unplugged and details["lost"] and "was lost" in details["message"], details
        assert "in use" not in details["message"], details
    with fixtures.platform("linux"):  # There error 13 means no permission: as before.
        assert "Zugriff verweigert" in refused(german, t962.InputError)


def test_port_list(gui):
    listed_port = fixtures.listed_port
    found = [listed_port("/dev/ttyS0", hwid="n/a"), listed_port("/dev/ttyS1", "ttyS1", hwid="PNP0501"),
             listed_port("COM10", "Prolific PL2303GT USB Serial COM Port (COM10)", vid=0x67b),
             listed_port("/dev/ttyUSB0", "USB-Serial Controller", vid=0x67b),
             listed_port("COM3", "Prolific PL2303GT USB Serial COM Port (COM3)", vid=0x67b),
             listed_port("COM1", "Communications Port (COM1)", hwid="ACPI\\PNP0501\\1"),
             listed_port("/dev/ttyACM0", "ttyACM0", vid=0x483), listed_port("", "a modem", hwid="ROOT")]
    assert gui.port_list(found) == [
        ("/dev/ttyACM0", "/dev/ttyACM0", True),
        ("/dev/ttyUSB0", "/dev/ttyUSB0 - USB-Serial Controller", True),
        ("COM3", "COM3 - Prolific PL2303GT USB Serial COM Port", True),
        ("COM10", "COM10 - Prolific PL2303GT USB Serial COM Port", True),
        ("/dev/ttyS1", "/dev/ttyS1", False),
        ("COM1", "COM1 - Communications Port", False)], gui.port_list(found)


def test_suggested_names(gui):
    for name, expected in (("SAC305 <A/B>", "SAC305 -A-B-"), ('a:b"c\\d|e?f*g', "a-b-c-d-e-f-g"), ("CON", "profile CON"),
                           ("nul", "profile nul"), ("COM1", "profile COM1"), ("LPT1.x", "profile LPT1.x"),
                           ("com1 .b", "profile com1 .b"), (" trailing. . ", "trailing"), ("...", "profile"),
                           ("", "profile"), ("COM10", "COM10"), ("CONSTANT", "CONSTANT"),
                           ("MG 4860P 205C", "MG 4860P 205C")):
        assert gui.suggested_name(name, ".csv") == expected + ".csv", (name, gui.suggested_name(name, ".csv"))


def test_windows_scaling(gui):
    asked = []

    def windll(shcore=True):
        def aware(value):
            if not shcore:
                raise OSError("no shcore")
            asked.append(("shcore", value))
        return SimpleNamespace(shcore=SimpleNamespace(SetProcessDpiAwareness=aware),
                               user32=SimpleNamespace(SetProcessDPIAware=lambda: asked.append(("user32",))))

    with fixtures.platform("linux"):
        gui.declare_dpi_aware(windll())
    assert not asked
    with fixtures.platform():
        gui.declare_dpi_aware(windll())
        gui.declare_dpi_aware(windll(shcore=False))
    assert asked == [("shcore", 1), ("user32",)], asked

    root = SimpleNamespace(winfo_fpixels=lambda _: 144.0)
    with fixtures.platform("linux"):
        assert gui.display_scale(root) == 1.0
        assert gui.window_size(1.0, 800, 600) == ("1100x720", (900, 600))  # As before, whatever the screen.
    with fixtures.platform():
        assert gui.display_scale(root) == 1.5
        assert gui.window_size(1.0, 1920, 1080) == ("1100x720", (900, 600))
        assert gui.window_size(1.25, 2560, 1440) == ("1375x900", (1125, 750))
        assert gui.window_size(1.5, 1920, 1080) == ("1650x960+0+0", (1350, 900))
        assert gui.window_size(1.5, 1366, 768) == ("1366x648+0+0", (1350, 648))


def test_aware_before_the_window(gui):
    import tkinter
    order = []

    def no_display():
        order.append("Tk")
        raise tkinter.TclError("no display in this test")

    with fixtures.patched(gui, "declare_dpi_aware", lambda: order.append("declare")), \
            fixtures.patched(gui.tk, "Tk", no_display):
        assert gui.main([]) == 2
    assert order == ["declare", "Tk"], order


def test_pyserial_missing(gui):
    for system, command in (("win32", "py -m pip install pyserial"), ("linux", "sudo apt install python3-serial"),
                            ("darwin", "python3 -m pip install pyserial")):
        shown = []
        with fixtures.platform(system), fixtures.patched(gui, "show_error", shown.append), \
                without_module("serial"):
            assert gui.main([]) == 2
        assert len(shown) == 1 and "pyserial" in shown[0] and f"\n{command}\n" in shown[0], (system, shown)
        assert ("pip" in shown[0]) == (system != "linux"), shown

    # The window itself, with no console at all, as under pythonw.
    import tkinter
    done = []
    root = SimpleNamespace(withdraw=lambda: done.append("withdraw"), destroy=lambda: done.append("destroy"))
    box = SimpleNamespace(showerror=lambda title, text, parent: done.append((title, text, parent is root)))

    def no_display():
        raise tkinter.TclError("no display")

    with fixtures.patched(sys, "stderr", None), fixtures.patched(sys, "stdout", None), \
            fixtures.patched(gui, "messagebox", box):
        with fixtures.patched(gui.tk, "Tk", lambda: root):
            gui.show_error("what to do")
        with fixtures.patched(gui.tk, "Tk", no_display):
            gui.show_error("nowhere to say it")
    assert done == ["withdraw", ("T-962 V2", "what to do", True), "destroy"], done


@contextmanager
def without_module(name):
    """Importing it fails, as when it is not installed."""
    missing = object()
    before = sys.modules.get(name, missing)
    sys.modules[name] = None
    try:
        yield
    finally:
        if before is missing:
            del sys.modules[name]
        else:
            sys.modules[name] = before


def test_double_click_file():
    """t962_gui.pyw runs the program. --help ends it before any port is looked for."""
    done = subprocess.run([sys.executable, str(fixtures.TESTS / "serial_guard.py"),
                           str(fixtures.TOOLS / "t962_gui.pyw"), "--help"], capture_output=True)
    assert done.returncode == 0 and b"--port" in done.stdout, (done.returncode, done.stderr)


def check_the_guard(directory):
    """The guard stops an open before it happens. An ordinary file stands in for a forbidden device."""
    import serial
    stand_in = Path(directory) / "not-a-terminal"
    stand_in.write_bytes(b"")
    try:
        serial.Serial(str(stand_in))
    except serial_guard.RealPort:
        return
    raise AssertionError("the guard does not refuse a path outside /dev/pts/")


def main():
    try:
        import serial  # noqa: F401
    except ImportError:
        print("SKIP window logic tests (pyserial is unavailable)")
        return
    serial_guard.install()
    executable = Path(sys.argv[1]).resolve()
    fixtures.watchdog(int(sys.argv[2]) if len(sys.argv) > 2 else 600)
    with tempfile.TemporaryDirectory(prefix="t962-gui-test-") as temporary:
        root = Path(temporary)

        def fresh(name):
            path = root / name
            shutil.rmtree(path, ignore_errors=True)
            path.mkdir()
            return path

        check_the_guard(root)
        test_pairing_after_giving_up()
        test_report_wherever_it_arrives()
        test_a_timeout_forgets_what_was_owed()
        print("PASS replies stay paired after giving up and after a timeout; a tune report is taken wherever it comes", flush=True)
        test_limits_match_the_firmware(executable, fresh("limits"))
        print("PASS setting, model, profile and melting limits are the host firmware's", flush=True)
        test_files(fresh("files"))
        print("PASS text and CSV round trips and refusals", flush=True)
        count = test_library(executable, fresh("library"))
        print(f"PASS library parsing; {count} file(s) in tools/profiles accepted, saved and read back", flush=True)
        test_read_edit_save(executable, fresh("save"))
        print("PASS read, edit, save and read back for steps and curves; saved files work with t962.py send", flush=True)
        test_backup_restore(executable, fresh("backup"))
        print("PASS back up, change everything, restore, identical; only the chosen parts are written", flush=True)
        test_restore_checks_the_whole_file(fresh("bad"))
        test_a_setting_one_side_lacks(fresh("lacks"))
        print("PASS a setting the file or the oven lacks is left alone and said", flush=True)
        print("PASS a bad backup file is refused whole", flush=True)
        test_refusals_and_a_running_oven(executable, fresh("running"))
        print("PASS a running oven: refusals in plain words, connect and close change nothing, STOP stops it", flush=True)
        test_stop_while_a_reply_is_owed(executable, fresh("owed"))
        test_stop_before_a_job_starts(executable, fresh("queued"))
        test_stop_during_a_transfer(fresh("transfer"))
        print("PASS STOP while waiting and during a transfer; queued work is dropped", flush=True)
        test_editing_and_restart(fresh("editing"))
        test_silent_oven(fresh("silent"))
        print("PASS editing and not-saved refusals, oven restart, silent oven", flush=True)
        test_restart_found_between_commands(fresh("boot"))
        test_restart_found_before_stop(fresh("bootstop"))
        print("PASS a restart found before a command is reported and the oven read again; STOP still goes out",
              flush=True)
        test_new_files_are_not_private(fresh("modes"))
        test_comments_go_back_with_one_profile(fresh("comments"))
        print("PASS written files keep the usual permissions; a single profile keeps its comment lines", flush=True)
        test_save_without_a_reply(fresh("unanswered"))
        test_stop_during_a_save(fresh("stopsave"))
        test_stop_during_a_restore(fresh("stoprestore"))
        print("PASS a save or restore without a reply or cut short says what may have been written", flush=True)
        test_stop_written_though_the_drain_fails(executable, fresh("drain"))
        test_stop_that_could_not_be_written(executable, fresh("unsent"))
        test_stop_written_before_closing(executable, fresh("closing"))
        print("PASS STOP reaches the wire or says it could not; a STOP asked for is written before closing",
              flush=True)
        test_stop_pressed_twice(fresh("twice"))
        print("PASS a second STOP gives up the first, which reports nothing; Disconnect and closing still report",
              flush=True)
        test_lost_link_drops_queued_work(executable, fresh("lostqueue"))
        test_report_kept_when_the_link_drops(fresh("lostreport"))
        print("PASS a lost link drops what waited and keeps a tune report already read", flush=True)
        test_tune(executable, fresh("tune"))
        print("PASS AUTO TUNE stopped, then run to the firmware's report and kept in a file", flush=True)
        test_port_busy(executable, fresh("busy"))
        print("PASS a port in use is refused in plain words, both ways", flush=True)
        test_port_open_without_a_lock(executable, fresh("holder"))
        print("PASS a program holding the port without a lock is named and the port left alone", flush=True)
        test_cable_pulled(executable, fresh("pulled"))
        print("PASS cable pulled idle, waiting and before STOP; connects again", flush=True)
        test_files_from_windows(executable, fresh("bom"))
        test_csv_back_from_a_spreadsheet(fresh("sheet"))
        print("PASS a byte order mark and CRLF are read; a CSV saved again by a spreadsheet keeps its meaning",
              flush=True)
        test_replacing_a_file_windows_refuses(fresh("refused"))
        print("PASS Windows: a read-only or held file is named in plain words and nothing is left behind", flush=True)
        test_busy_port_on_windows(fresh("winbusy"))
        print("PASS Windows: a port in use is told apart from a pulled cable in any language", flush=True)
        gui = window_module()
        if gui is None:
            print("SKIP window helpers (tkinter is unavailable)", flush=True)
            return
        test_port_list(gui)
        test_suggested_names(gui)
        print("PASS USB ports first in natural order, dead ones left out; file names both systems take", flush=True)
        test_windows_scaling(gui)
        test_aware_before_the_window(gui)
        print("PASS Windows: declared DPI aware before the window; sizes follow the scale and fit the screen",
              flush=True)
        test_pyserial_missing(gui)
        test_double_click_file()
        print("PASS pyserial missing is said in a window with its command; t962_gui.pyw starts the program",
              flush=True)


if __name__ == "__main__":
    main()
