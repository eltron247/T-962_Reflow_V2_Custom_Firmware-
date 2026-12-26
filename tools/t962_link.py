"""The one thread that owns the serial port for the T-962 V2 window. No Tk: it reports through a callback."""

from collections import deque
from contextlib import suppress
from datetime import datetime
import os
from pathlib import Path
import re
import sys
import threading
import time

import t962
import t962_files as files

POLL_SECONDS = 1.0  # How often the temperatures are asked for while nothing else is going on.
OPENING = "Opening the port"
DISCONNECTING = "Disconnecting"
STOPPING = "Stopping"
STOP_BYTES = b"\x18\nstop\n"  # What t962.Oven.command(b"stop") writes first.


class OvenRestarted(t962.LinkError):
    pass


class GuiOven(t962.Oven):
    """t962.Oven with what a long-lived connection needs: what arrived unasked, and the oven restarting."""

    def __init__(self, port):
        super().__init__(port)
        self.booted = False        # A restart was found just before a STOP, which went out all the same.
        self.stop_written = False  # The STOP line has left this program.
        self.confirmed = 0         # Commands the oven has answered "# ok" since this was last set.

    def drain(self):
        """Take in what has already arrived, without waiting, before a command is sent. Old replies go by and a
        tuning report is kept. Returns whether the oven restarted: then nothing from before is still coming."""
        failed = None
        try:
            waiting = self.port.in_waiting  # Only what is there now: a port that never falls quiet holds nothing up.
            while waiting > 0:
                chunk = self.port.read(min(waiting, 4096))
                if not chunk:
                    break
                self.pending.extend(chunk)
                waiting -= len(chunk)
        except OSError as exc:
            failed = exc  # What was read before it still counts.
        booted = False
        while True:
            end = self.pending.find(b"\n")
            if end < 0:
                break
            line = t962.line_text(bytes(self.pending[:end + 1]))
            del self.pending[:end + 1]
            if line == b"# boot":
                self.forget()
                booted = True
            elif not self.take_report(line) and line == t962.DAMAGED and self.owed:
                self.owed -= 1
        if len(self.pending) > 4096:
            self.pending.clear()
        if failed is not None:
            raise t962.LinkError(f"serial link: {failed}") from failed
        return booted

    def read_line(self, deadline=None):
        raw = super().read_line(deadline)
        if raw and t962.line_text(raw) == b"# boot":
            self.forget()
            raise OvenRestarted("the oven restarted")
        return raw

    def write(self, data):
        super().write(data)
        if data == STOP_BYTES:
            self.stop_written = True

    def command(self, command):
        if command == b"stop":
            # Nothing may stand between STOP and the wire. A dead port shows when the write fails.
            with suppress(Exception):
                self.booted = self.drain() or self.booted
        elif self.drain():
            raise OvenRestarted("the oven restarted")
        reply, end = super().command(command)
        if end == b"# ok":
            self.confirmed += 1
        return reply, end


def port_holder(device):
    """(name, PID) of another program that has this serial port open, or None. A serial monitor that takes no lock
    would otherwise share the port and eat the oven's replies. Linux only, and only programs whose open files this
    user may see. The port itself is not opened to find out."""
    if not sys.platform.startswith("linux"):
        return None
    target = os.path.realpath(device)
    for process in Path("/proc").iterdir():
        if not process.name.isdigit() or int(process.name) == os.getpid():
            continue
        try:
            links = list((process / "fd").iterdir())
        except OSError:
            continue  # Another user's, or gone by now.
        for link in links:
            try:
                if os.readlink(link) != target:
                    continue
            except OSError:
                continue
            try:
                name = (process / "comm").read_text(errors="replace").strip()
            except OSError:
                name = "another program"
            return name, int(process.name)
    return None


def parse_values(reply):
    """The fields of the oven's "values" line that the window shows. None where the oven says invalid."""
    for line in reply:
        text = line.decode("ascii", errors="replace")
        head = re.match(r"# left (\S+) right (\S+) actual (\S+) ", text)
        tail = re.search(r" mode (\S+) stop (.+)$", text)
        if not head or not tail:
            continue
        values = {}
        for key, item in zip(("left", "right", "average"), head.groups()):
            try:
                values[key] = float(item)
            except ValueError:
                values[key] = None
        for key in ("heat", "fan", "power"):
            found = re.search(rf" {key} ([0-9]+) ", text)
            values[key] = int(found.group(1)) if found else None
        values["mode"] = tail.group(1)
        values["stop"] = "" if tail.group(2) == "none" else tail.group(2)
        return values
    raise t962.OvenError("the oven sent no readings")


class Link:
    """Jobs run one at a time on the worker thread. STOP goes before all of them and gives up the one under way.

    emit(event, **details) is called from the worker thread."""

    def __init__(self, emit, serial, data_folder):
        self.emit = emit
        self.serial = serial
        self.data = Path(data_folder)
        self.jobs = deque()
        self.wake = threading.Condition()
        self.abort = threading.Event()
        self.stop_wanted = False
        self.quitting = False
        self.oven = None
        self.device = None
        self.firmware = "unknown"
        self.need_load = False
        self.reread = set()  # Slots whose contents in the oven are not known since a save or restore was cut short.
        self.silent = False
        self.next_poll = 0.0
        self.thread = threading.Thread(target=self._run, name="oven-port", daemon=True)
        self.thread.start()

    # Called from the main thread.

    def _submit(self, job, what):
        with self.wake:
            self.jobs.append((job, what))
            self.wake.notify()

    def connect(self, device, baudrate):
        self._submit(lambda: self._connect(device, baudrate), OPENING)

    def _drop_waiting(self, keep=()):
        """Forget the jobs not yet started, and say which. The caller holds the lock."""
        kept = []
        for job, what in self.jobs:
            if what in keep:
                kept.append((job, what))
            else:
                self.emit("dropped", what=what)
        self.jobs = deque(kept)

    def disconnect(self):
        with self.wake:
            self._drop_waiting()
            self.jobs.append((self._disconnect, DISCONNECTING))
            self.abort.set()
            self.wake.notify()

    def stop(self):
        with self.wake:
            # Anything waiting to be sent is dropped: a tune queued before STOP must not start after it. Opening the
            # port stays, or there would be nothing to send STOP on.
            self._drop_waiting(keep=(OPENING,))
            self.stop_wanted = True
            self.abort.set()
            self.wake.notify()

    def read_slot(self, slot):
        self._submit(lambda: self._read_slot(slot), f"Reading slot {slot}")

    def read_builtin(self, number):
        self._submit(lambda: self._read_builtin(number, True), "Reading a built-in")

    def save_slot(self, slot, profile):
        snapshot = profile.copy()
        self._submit(lambda: self._save_slot(slot, snapshot), f"Saving slot {slot}")

    def backup(self):
        self._submit(self._backup, "Backing up")

    def restore(self, backup, tuning, other, profiles):
        self._submit(lambda: self._restore(backup, tuning, other, profiles), "Restoring")

    def tune(self):
        self._submit(self._tune, "Starting AUTO TUNE")

    def close(self):
        """Give up whatever is under way and close the port. Nothing is sent to the oven, except a STOP already asked
        for and not yet written."""
        with self.wake:
            self.quitting = True
            self.abort.set()
            self.wake.notify()
        self.thread.join(10)

    # The worker thread.

    def _next(self):
        with self.wake:
            while True:
                if self.quitting:
                    return None
                wait = None
                if self.stop_wanted and (self.oven is not None or not self.jobs):  # The port is opened first.
                    self.stop_wanted = False
                    self.abort.clear()
                    return self._stop, STOPPING
                if self.jobs:
                    self.abort.clear()
                    return self.jobs.popleft()
                if self.oven is not None:
                    wait = self.next_poll - time.monotonic()
                    if wait <= 0:
                        self.abort.clear()
                        return (self._load, "Reading the oven") if self.need_load else (self._poll, "")
                self.wake.wait(wait)

    def _run(self):
        while True:
            task = self._next()
            if task is None:
                break
            job, what = task
            if self.oven is None and what not in (OPENING, DISCONNECTING, STOPPING):
                self.emit("dropped", what=what)  # Asked for before the window learnt that the connection had ended.
                continue
            if what:
                self.emit("busy", what=what)
            try:
                job()
            except t962.Aborted:
                if what:
                    self.emit("gave_up", what=what)
            except OvenRestarted:
                self.need_load = True
                # A pause, so that replies to what was sent across the restart arrive and are drained.
                self.next_poll = time.monotonic() + POLL_SECONDS
                self.emit("restarted", what=what)
            except t962.LinkError as exc:
                self._link_failed(exc)
            except t962.OvenError as exc:
                self.emit("error", message=f"{what or 'Reading the oven'} failed: {t962_reason(exc)}.")
                self.next_poll = time.monotonic() + POLL_SECONDS
            except Exception as exc:  # The thread must outlive any surprise, and say what it was.
                self._drop(f"Something went wrong with the serial port ({type(exc).__name__}: {exc}).")
            self._reports()
            if what:
                self.emit("idle")
        self._last_stop()
        self._close_port()

    def _last_stop(self):
        """The window is closing with a STOP still to be written: write it, and wait for no reply."""
        if not self.stop_wanted:
            return
        if self.oven is None:
            for job, what in self.jobs:
                if what == OPENING:
                    job()  # Pressed while the port was being opened.
        if self.oven is not None:
            with suppress(Exception):
                self.oven.write(STOP_BYTES)

    def _close_port(self):
        self._reports()  # One already read is kept, whatever happened to the link since.
        if self.oven is not None:
            try:
                self.oven.port.close()
            except Exception:
                pass  # A port that has been pulled out may not close cleanly.
        self.oven = None

    def _drop(self, message):
        self._close_port()
        with self.wake:
            self._drop_waiting(keep=(OPENING,))  # They have no port to go to.
        self.emit("disconnected", message=message, lost=True)

    def _link_failed(self, exc):
        if isinstance(exc, t962.LinkTimeout):
            self.silent = True
            self.next_poll = time.monotonic() + POLL_SECONDS
            self.emit("silent")
        elif "overlong" in str(exc):
            self._drop("What arrives cannot be read. Check the baud rate (the oven uses 115200) and connect again.")
        else:
            self._drop(f"The serial link to {self.device} was lost. Check the cable, press Refresh and Connect. ({exc})")

    def _connect(self, device, baudrate):
        self._close_port()
        holder = port_holder(device)
        if holder is not None:
            self.emit("disconnected", lost=False, message=f"{device} is open in {holder[0]} (PID {holder[1]}). "
                      "Close that program, then press Connect.")
            return
        try:
            port = t962.open_port(self.serial, device, baudrate)
        except t962.PortBusy:
            self.emit("disconnected", lost=False, message=f"{device} is in use by another program (another copy of "
                      "this window, t962.py or a serial monitor). Close that one, then press Connect.")
            return
        except Exception as exc:  # pyserial and the drivers raise several kinds.
            self.emit("disconnected", lost=False, message=f"Cannot open {device}: {exc}")
            return
        self.oven = GuiOven(port)
        self.oven.abort = self.abort
        self.device = device
        self.firmware = "unknown"
        self.need_load = True
        self.reread.clear()
        self.silent = False
        self.next_poll = 0.0
        self.emit("connected", device=device)

    def _disconnect(self):
        self._close_port()
        self.emit("disconnected", message="Disconnected.", lost=False)

    def _ask(self, command):
        """One command's reply lines; a refusal raises."""
        reply, end = self.oven.command(command)
        if end != b"# ok":
            raise t962.OvenError(t962.display(end))
        return reply

    def _values(self):
        values = parse_values(self._ask(b"values"))
        self.silent = False
        self.emit("values", values=values)

    def _poll(self):
        try:
            self._values()
            if self.reread:
                slots = self._slots()
                self.emit("slots", slots={slot: slots[slot] for slot in sorted(self.reread)})
                self.reread.clear()
        finally:
            self.next_poll = time.monotonic() + POLL_SECONDS

    def _reports(self):
        while self.oven is not None and self.oven.reports:
            lines = [t962.display(line) for line in self.oven.reports.pop(0)]
            when = datetime.now()
            text = "".join(f"{line}\n" for line in [f"# T-962 V2 AUTO TUNE report", f"# firmware: {self.firmware}",
                                                    f"# date: {when:%Y-%m-%d %H:%M:%S}", *lines])
            try:
                path = self._new_file(f"tune-{when:%Y%m%d-%H%M%S}", text)
            except OSError as exc:
                self.emit("tune_report", lines=lines, path=None, error=str(exc))
            else:
                self.emit("tune_report", lines=lines, path=path, error="")

    def _new_file(self, stem, text):
        self.data.mkdir(parents=True, exist_ok=True)
        path = self.data / f"{stem}.txt"
        number = 1
        while path.exists():
            number += 1
            path = self.data / f"{stem}-{number}.txt"
        files.write_file(path, text)
        return path

    def _stop(self):
        oven = self.oven
        if oven is None:
            self.emit("stop_result", ok=False,
                      message="STOP could not be sent: there is no connection to the oven. Check the oven.")
            return
        oven.stop_written = False
        try:
            oven.command(b"stop")
        except Exception as exc:
            if isinstance(exc, t962.Aborted) and self.stop_wanted and not self.quitting:
                raise  # Given up for the STOP that waits: that one reports, a restart found here (oven.booted) too.
            link = caused_by_link(exc)
            restarted = self._note_restart(oven, isinstance(link, OvenRestarted))
            how = ("STOP sent, not confirmed: the oven did not confirm that it stopped." if oven.stop_written else
                   "STOP could not be sent.")
            self.emit("stop_result", ok=False,
                      message=f"{how} Check the oven. ({t962_reason(exc.__cause__ or exc)}){restarted}")
            if not isinstance(exc, (t962.OvenError, t962.LinkError)):
                raise
            if link is not None and not isinstance(link, (t962.LinkTimeout, OvenRestarted)):
                self._link_failed(link)
        else:
            restarted = self._note_restart(oven)
            self.emit("stop_result", ok=True, message=f"STOP sent. The oven reports STANDBY.{restarted}")
        if not self.need_load:
            self.next_poll = 0.0

    def _note_restart(self, oven, seen=False):
        """A restart found while STOP was being sent: handled as any other. Returns what to add to STOP's result."""
        restarted, oven.booted = oven.booted or seen, False
        if not restarted:
            return ""
        self.need_load = True
        self.next_poll = time.monotonic() + POLL_SECONDS
        self.emit("restarted", what="")
        return " The oven had restarted."

    def _about(self):
        for line in self._ask(b"about"):
            match = re.fullmatch(rb"# T-962 V2 firmware (.*)", line)
            if match:
                self.firmware = match.group(1).decode("ascii", errors="replace")
        self.emit("about", firmware=self.firmware)

    def _names(self):
        names = {}
        for line in self._ask(b"list profiles"):
            match = re.fullmatch(rb"# ([0-9]{1,2}) (.+)", line)
            if match and int(match.group(1)) < len(files.BUILTIN_NAMES) + files.SLOTS:
                names[int(match.group(1))] = match.group(2).decode("ascii", errors="replace")
        self.emit("names", names=names)

    def _read_builtin(self, number, asked):
        profile = files.from_dump(self._ask(b"dump profile %d" % number))
        self.emit("builtin", number=number, profile=profile, asked=asked)

    def _slots(self):
        return files.from_backup(t962.read_profiles(self.oven))

    def _load(self):
        """What the window shows after connecting. It only asks: nothing here changes the oven."""
        try:
            self._values()  # First: whether the heater is on.
            self._about()
            self._names()
            for number in range(len(files.BUILTIN_NAMES)):
                self._read_builtin(number, False)
            self.emit("slots", slots=self._slots())
        except t962.OvenError as exc:
            # Asking again would be refused again, unless the line was only damaged on the way.
            self.need_load = "damaged line" in str(exc)
            raise
        self.need_load = False
        self.reread.clear()
        self.next_poll = time.monotonic() + POLL_SECONDS
        self.emit("loaded")

    def _read_slot(self, slot):
        self.emit("slot_read", slot=slot, profile=self._slots()[slot])

    def _save_slot(self, slot, profile):
        try:
            lines = files.serial_lines(profile, slot)
        except t962.InputError as exc:
            self.emit("saved", slot=slot, ok=False, profile=profile, message=f"Slot {slot}: nothing was sent. {exc}")
            return
        self.oven.confirmed = 0
        try:
            t962.apply_profiles(self.oven, f"slot {slot}", list(enumerate(lines, 1)))
        except t962.Aborted:  # STOP or Disconnect.
            done, maybe = self.oven.confirmed, self.oven.line_send is not None
            if done >= len(lines):
                what = "The values and the name were written; reading them back did not finish."
            elif done:
                what = ("The values were written; the name may have been written; read the slot to check." if maybe
                        else "The values were written, the name was not.")
            else:
                what = ("The values may have been written; read the slot to check." if maybe
                        else "Nothing was written.")
            self._cut_short([slot] if done or maybe else [], f"Slot {slot}: the save was cut short. {what}")
            raise
        except t962.OvenError as exc:
            text = str(exc)
            done = re.search(r"\(([0-9]+) already applied\)", text)
            if done:
                # Without a reply to a line that left here, the oven may well have taken it.
                unanswered = caused_by_link(exc) is not None and self.oven.line_send is not None
                if done.group(1) == "0":
                    part = "The values may have been written; read the slot to check" if unanswered \
                        else "Nothing was written"
                else:
                    part = "The values were written; the name may have been written; read the slot to check" \
                        if unanswered else "The values were written, the name was not"
                message = f"{part}: {t962_reason(exc)}."
            elif "not verified" in text:
                message = f"Written, but reading it back failed: {t962_reason(exc)}."
            else:
                message = f"The read-back does not match: {text}."
            self.emit("saved", slot=slot, ok=False, profile=profile, message=f"Slot {slot}: {message}")
            link = caused_by_link(exc)
            if link is not None:
                raise link from exc
        else:
            self.emit("saved", slot=slot, ok=True, profile=profile,
                      message=f"Slot {slot} saved to the oven and read back.")

    def _cut_short(self, slots, message):
        """A save or restore stopped part way: say what is known, and read the touched slots again when idle."""
        self.reread.update(slots)
        self.emit("cut_short", slots=slots, message=message)

    def _backup(self):
        self._about()
        settings = files.parse_settings(self._ask(b"list settings"))
        model = files.parse_model(self._ask(b"model"))
        profiles = t962.read_profiles(self.oven)
        try:
            path = self._new_file(f"backup-{datetime.now():%Y%m%d-%H%M%S}",
                                  files.format_backup(self.firmware, settings, model, profiles))
        except OSError as exc:
            self.emit("backed_up", path=None, message=f"Could not write the backup: {exc}")
        else:
            self.emit("backed_up", path=path,
                      message=" ".join([f"Backup written: {path}", *files.backup_left_out(settings)]))

    def _restore(self, backup, tuning, other, profiles):
        oven = files.SETTINGS_IDS
        if tuning and any(number in backup.settings for number in files.LATER_SETTINGS):
            try:  # An older firmware would refuse a setting it does not have, and the restore would stop there.
                oven = files.parse_settings(self._ask(b"list settings"))
            except (t962.OvenError, t962.LinkError, t962.Aborted) as exc:
                message = "Restore cut short: nothing was written." if isinstance(exc, t962.Aborted) \
                    else f"Nothing was written: {t962_reason(exc)}."
                self.emit("restored", ok=False, written=[], message=message)
                if isinstance(exc, t962.LinkError):
                    raise
                return
        commands = files.restore_commands(backup, tuning, other, profiles, oven)
        written = []
        try:
            for what, command in commands:
                self.emit("progress", text=f"Restoring {len(written) + 1} of {len(commands)}: {what}")
                self.oven.line_send = None
                self._ask(command)
                written.append(what)
            settings = files.parse_settings(self._ask(b"list settings"))
            model = files.parse_model(self._ask(b"model"))
            reply = t962.read_profiles(self.oven)
        except (t962.OvenError, t962.LinkError, t962.Aborted) as exc:
            count = f"{len(written)} of {len(commands)} written"
            maybe = len(written) < len(commands) and self.oven.line_send is not None  # Left here, not answered.
            if isinstance(exc, t962.Aborted):
                if len(written) == len(commands):
                    message = f"Restore cut short: all {count}, but reading back did not finish."
                else:
                    also = f"; {commands[len(written)][0]} may have been written" if maybe else ""
                    message = f"Restore cut short: {count} and confirmed{also}; the rest was not sent."
            else:
                if len(written) == len(commands):
                    message = f"All {count}, but reading back did not finish"
                elif isinstance(exc, t962.OvenError):
                    message = f"Refused at {commands[len(written)][0]} ({count})"
                else:
                    also = "; that one may have been written" if maybe else ""
                    message = f"Stopped at {commands[len(written)][0]} ({count}{also})"
                message = f"{message}: {t962_reason(exc)}."
            self.emit("restored", ok=False, written=written, message=message)
            if isinstance(exc, t962.OvenError):
                return
            if isinstance(exc, t962.Aborted):
                sent = commands[:len(written) + maybe]
                slots = sorted({int(t962.profile_line(command).group(2)) for _, command in sent
                                if t962.profile_line(command)})
                self._cut_short(slots, message)
            raise
        wrong = files.restore_differences(backup, tuning, other, profiles, settings, model, reply)
        parts = [name for name, chosen in (("tuning", tuning), ("other settings", other), ("profiles", profiles))
                 if chosen]
        message = f"Restored {', '.join(parts)}: {len(written)} values written. "
        message += f"Read back: {'; '.join(wrong)}." if wrong else "Read back: all match the file."
        message = " ".join([message, *files.restore_left_alone(backup, tuning, other, settings)])
        self.emit("restored", ok=not wrong, written=written, message=message)
        self.emit("slots", slots=files.from_backup(reply))  # Already read: STOP cannot come between.
        self._names()

    def _tune(self):
        reply, end = self.oven.command(b"tune")
        if end != b"# ok":
            self.emit("tune_refused", message=f"AUTO TUNE did not start: {files.plain_refusal(t962.display(end))}.")
            return
        self.emit("tune_started")
        self.next_poll = 0.0


def caused_by_link(exc):
    """The link error inside an error that t962 wrapped, or None."""
    while exc is not None:
        if isinstance(exc, t962.LinkError):
            return exc
        exc = exc.__cause__
    return None


def t962_reason(exc):
    """The reason inside t962's error text, in plain words."""
    link = caused_by_link(exc)
    if link is not None:
        if isinstance(link, t962.LinkTimeout):
            return "the oven did not answer"
        return str(link)
    found = re.search(r"# error: .*?(?=\)|$)", str(exc))
    return files.plain_refusal(found.group(0)) if found else str(exc)
