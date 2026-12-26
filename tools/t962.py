#!/usr/bin/env python3
"""Serial command and logging tool for the T-962 V2 firmware."""

import argparse
import codecs
from collections import deque
from contextlib import suppress
from decimal import Decimal
import os
from pathlib import Path
import re
import sys
import tempfile
import time

HEADER = b"Time,Temp0,Temp1,Temp2,Temp3,Set,Actual,Heat,Fan,ColdJ,Mode\n"
DAMAGED = b"# error: damaged line"
ERROR = b"# error: "
REPLY_TIMEOUT = 30
ROW_SHAPE = re.compile(rb"[0-9]+\.[0-9],(?:[^,\r\n]+,){9}(?:STANDBY|BAKE|REFLOW)")
ROW = re.compile(
    rb"[0-9]+\.[0-9],(?:-?[0-9]+\.[0-9],){4}-?[0-9]+,-?[0-9]+\.[0-9],"
    rb"[0-9]+,[0-9]+,-?[0-9]+\.[0-9],(?:STANDBY|BAKE|REFLOW)"
)
STANDBY = re.compile(rb"# left .* mode STANDBY stop \S+(?: \S+)?")
PRINTABLE_LINE = re.compile(rb"[ -~]{1,250}")
PROFILE_LINE = re.compile(
    rb"(import profile|import steps|name profile) ([0-9]+) (.+)"
)
CURVE = re.compile(rb"[0-9]+(?:,[0-9]+)*")
STEPS = re.compile(rb"[0-9]+(?:\.[0-9])?/[0-9]+(?:,[0-9]+(?:\.[0-9])?/[0-9]+)*")
REFLOW_START = b"Starting reflow with profile: "
EVENTS = (b"# Time, ", b"# reset ", b"# stop ", b"# ack ", b"# sides apart", REFLOW_START)


class InputError(Exception):
    pass


class PortBusy(InputError):
    pass


class LinkError(Exception):
    pass


class LinkTimeout(LinkError):
    pass


class OvenError(Exception):
    pass


class Aborted(Exception):
    """The caller gave up a command that was waiting for the oven."""


def line_text(raw):
    if raw.endswith(b"\n"):
        return raw[:-2] if raw.endswith(b"\r\n") else raw[:-1]
    return raw


def profile_line(line):
    if not PRINTABLE_LINE.fullmatch(line):
        return None
    match = PROFILE_LINE.fullmatch(line)
    if not match:
        return None
    kind, slot, payload = match.groups()
    if not 1 <= int(slot) <= 8:
        return None
    if kind == b"name profile":
        return match if len(payload) <= 18 else None
    items = payload.split(b",")
    if kind == b"import profile":
        if len(items) > 48 or not CURVE.fullmatch(payload):
            return None
        values = list(map(int, items))
        while values and values[-1] == 0:
            values.pop()
        if len(values) < 2 or any(not 1 <= value <= 260 for value in values):
            return None
    else:
        if len(items) > 8 or not STEPS.fullmatch(payload):
            return None
        for item in items:
            target, seconds = item.split(b"/")
            whole, _, tenth = target.partition(b".")
            if not 300 <= 10 * int(whole) + int(tenth or b"0") <= 2600:
                return None
            if not 5 <= int(seconds) <= 600:
                return None
    return match


def read_profile_file(path, slot):
    commands = []
    with open(path, "rb") as source:
        lines = (line for raw in source for line in line_text(raw).split(b"\r"))
        for number, line in enumerate(lines, 1):
            if number == 1 and line.startswith(codecs.BOM_UTF8):  # Windows editors may put one there.
                line = line[len(codecs.BOM_UTF8):]
            if not line.strip(b" \t") or line.lstrip(b" \t").startswith(b"#"):
                continue
            match = profile_line(line)
            if not match:
                raise InputError(f"{path}, line {number}: expected a profile import or name line")
            if slot is not None:
                kind, _, payload = match.groups()
                line = b"%s %d %s" % (kind, slot, payload)
            commands.append((number, line))
    if not commands:
        raise InputError(f"{path}: no profile lines")
    if slot is not None:
        imports = sum(line.startswith(b"import ") for _, line in commands)
        if imports != 1 or len(commands) > 2:
            raise InputError(f"{path}: send requires one import and at most one name")
    return commands


def choose_port(requested, list_ports):
    if requested is not None:
        return requested
    ports = sorted(port.device for port in list_ports.comports())
    if len(ports) != 1:
        raise InputError("specify --port; serial ports found: " + (", ".join(ports) or "(none)"))
    return ports[0]


def port_busy(exc):
    """Whether opening failed because another program has the port."""
    text = str(exc)
    # Windows words its errors in the user's language: go by the numbers. 5 is "access denied", 32 "sharing violation".
    # On Linux, error 13 means this user may not open the port.
    if sys.platform == "win32" and re.search(r"could not open port .*PermissionError\(13, .*, None, (5|32)\)", text):
        return True
    return any(sign in text for sign in ("exclusively lock", "Errno 16", "Access is denied"))


def open_port(serial, device, baudrate=115200):
    # Exclusive: two programs reading one port steal each other's bytes.
    port = serial.Serial(
        port=None, baudrate=baudrate, bytesize=serial.EIGHTBITS, parity=serial.PARITY_NONE,
        stopbits=serial.STOPBITS_ONE, timeout=0.2, write_timeout=5,
        xonxoff=False, rtscts=False, dsrdtr=False, exclusive=True,
    )
    port.dtr = False
    port.rts = False
    port.port = device
    try:
        port.open()
    except (OSError, ValueError) as exc:
        if port_busy(exc):
            raise PortBusy(f"cannot open serial port {device}: it is in use by another program") from exc
        raise InputError(f"cannot open serial port {device}: {exc}") from exc
    return port


class Oven:
    def __init__(self, port):
        self.port = port
        self.pending = bytearray()
        self.line_send = None
        self.abort = None    # A threading.Event: when set, a waiting command raises Aborted.
        self.owed = 0        # Flushes sent whose "damaged line" reply has not been read.
        self.report = []     # The lines of a tuning report being received.
        self.reports = []    # Whole tuning reports, for a caller that wants them.

    def forget(self):
        """Nothing outstanding is coming any more: the link timed out or the oven restarted."""
        self.owed = 0
        self.report = []

    def take_report(self, line):
        """A finished tuning fit reports unasked: "# tune " lines, then an "# ok" of their own, at any time the oven
        is not already replying. Returns True for a line that belongs to such a report."""
        if line.startswith(b"# tune "):
            self.report.append(line)
            return True
        if line == b"# ok" and self.report:
            self.reports.append(self.report)
            self.report = []
            return True
        return False

    def read_line(self, deadline=None):
        while deadline is None or time.monotonic() < deadline:
            if self.abort is not None and self.abort.is_set():
                raise Aborted("gave up waiting for the oven")
            end = self.pending.find(b"\n")
            if end >= 0:
                raw = bytes(self.pending[:end + 1])
                del self.pending[:end + 1]
                return raw
            try:
                chunk = self.port.read(min(self.port.in_waiting or 1, 4096))
            except OSError as exc:
                raise LinkError(f"serial link: {exc}") from exc
            if not chunk and deadline is None:
                return None
            self.pending.extend(chunk)
            if len(self.pending) > 4096 and b"\n" not in self.pending:
                raise LinkError("overlong serial line")
        raise LinkTimeout("timed out waiting for an oven reply")

    def write(self, data):
        try:
            count = self.port.write(data)
        except OSError as exc:
            raise LinkError(f"serial link: {exc}") from exc
        if count != len(data):
            raise LinkError("incomplete serial write")

    def command(self, command):
        stop = command == b"stop"
        self.write(b"\x18\nstop\n" if stop else b"\x18\n")
        self.owed += 1
        try:
            reply, end = self._finish_command(command, stop)
            if stop:
                if end != b"# ok":
                    raise OvenError(display(end))
                values, values_end = self.command(b"values")
                if values_end != b"# ok" or len(values) != 1 or not STANDBY.fullmatch(values[0]):
                    raise OvenError("values did not report STANDBY")
            return reply, end
        except (LinkError, OvenError, KeyboardInterrupt) as exc:
            if stop:
                raise OvenError(f"stop was sent but the oven was not confirmed stopped. Check the oven ({exc})") from exc
            raise

    def _finish_command(self, command, command_sent):
        deadline = time.monotonic() + REPLY_TIMEOUT
        try:
            # Each flush gets exactly one "damaged line". One given up earlier may still owe its own.
            while self.owed:
                line = line_text(self.read_line(deadline))
                if not self.take_report(line) and line == DAMAGED:
                    self.owed -= 1
        except LinkError as exc:
            self.forget()
            raise type(exc)(f"serial flush: {exc}") from exc

        if not command_sent:
            self.line_send = "writing"
            self.write(command + b"\n")
            self.line_send = "sent"
        deadline = time.monotonic() + REPLY_TIMEOUT
        reply = []
        eeprom = deque(maxlen=32)
        while True:
            try:
                line = line_text(self.read_line(deadline))
            except LinkError:
                self.forget()
                raise
            if self.take_report(line):
                continue
            if line == b"# ok" or (line.startswith(ERROR) and len(line) > len(ERROR)):
                return reply + list(eeprom), line
            if line.startswith(b"# eeprom "):
                # An automatic boot dump can precede the command's own 32 rows.
                if command == b"eeprom dump" and line != b"# eeprom read failed":
                    eeprom.append(line)
            elif (line not in (b"# boot", b"# log event overflow")
                  and not line.startswith(EVENTS) and not ROW_SHAPE.fullmatch(line)):
                reply.append(line)


def display(line):
    return line.decode("ascii", errors="replace")


def profile_values(lines):
    values = {}
    for line in lines:
        kind, slot, payload = PROFILE_LINE.fullmatch(line).groups()
        name = kind == b"name profile"
        if name:
            value = payload
        elif kind == b"import profile":
            value = list(map(int, payload.split(b",")))
            while value[-1] == 0:
                value.pop()
        else:
            value = [tuple(map(Decimal, item.decode("ascii").split("/")))
                     for item in payload.split(b",")]
        values[int(slot), name] = kind, value
    return values


def apply_profiles(oven, path, commands):
    expected = profile_values(line for _, line in commands)
    accepted = 0
    number = None
    try:
        for number, command in commands:
            oven.line_send = None
            try:
                _, end = oven.command(command)
                if end != b"# ok":
                    raise OvenError(display(end))
            except (OvenError, LinkError) as exc:
                raise OvenError(f"{path}, line {number} failed ({accepted} already applied): {exc}") from exc
            accepted += 1
        try:
            actual = profile_values(read_profiles(oven))
        except (OvenError, LinkError) as exc:
            raise OvenError(f"{accepted} lines accepted but not verified: {exc}") from exc
        for (slot, name), value in expected.items():
            if actual[slot, name] != value:
                field = "name" if name else "profile"
                raise OvenError(f"slot {slot}: {field} differs from the accepted input")
    except KeyboardInterrupt as exc:
        detail = ""
        if accepted == len(commands):
            detail = "; only verification remained"
        elif oven.line_send == "sent":
            detail = f"; line {number} was sent but not confirmed"
        elif oven.line_send == "writing":
            detail = f"; line {number} may have been sent but was not confirmed"
        units = "line" if accepted == 1 else "lines"
        raise OvenError(f"interrupted: {accepted} {units} accepted{detail}") from exc


def read_profiles(oven, profile_id=None):
    backup = profile_id is None
    command = b"backup" if backup else b"export profile %d" % profile_id
    reply, end = oven.command(command)
    if end != b"# ok":
        raise OvenError(display(end))
    received = []
    for line in reply:
        match = profile_line(line)
        if not match:
            raise OvenError("invalid profile data from the oven")
        kind, slot, _ = match.groups()
        received.append((kind, int(slot)))
    if backup:
        if len(received) != 16 or any(
            kind not in (b"import profile", b"import steps") or import_slot != slot
            or name != (b"name profile", slot)
            for slot, ((kind, import_slot), name) in enumerate(zip(received[::2], received[1::2]), 1)
        ):
            raise OvenError("expected an import and name for each slot in order")
    elif received != [(b"import profile", max(1, profile_id - 4))]:
        raise OvenError("expected an exported curve for the requested slot")
    return reply


def replace_file(temporary, destination):
    """Put a finished temporary file in the destination's place. Windows refuses when the destination is read-only or
    another program holds it open: say so in plain words."""
    destination = Path(destination)
    try:
        Path(temporary).replace(destination)
    except PermissionError as exc:
        if sys.platform != "win32":
            raise
        if destination.exists() and not os.access(destination, os.W_OK):
            why = "it is read-only"
        else:
            why = ("another program has it open (a spreadsheet, for example), or you may not write there. "
                   "Close it in that program and try again")
        raise OSError(f"cannot write {destination}: {why}") from exc


def save_profiles(oven, path, profile_id=None):
    reply = read_profiles(oven, profile_id)
    destination = Path(path)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=destination.parent, delete=False) as target:
            temporary = Path(target.name)
            target.write(b"\n".join(reply) + b"\n")
        replace_file(temporary, destination)
    finally:
        if temporary is not None:
            with suppress(FileNotFoundError):
                temporary.unlink()


def live_plot():
    try:
        import matplotlib.pyplot as plt
    except ImportError:
        print("matplotlib is unavailable; continuing without a plot", file=sys.stderr)
        return None
    figure, axes = plt.subplots()
    set_line, = axes.plot([], [], label="Set")
    actual_line, = axes.plot([], [], label="Actual")
    axes.set(xlabel="Log sample", ylabel="Temperature (°C)")
    axes.legend()
    samples = deque(maxlen=600)
    targets = deque(maxlen=600)
    actuals = deque(maxlen=600)
    plt.show(block=False)

    def update(row):
        if not plt.fignum_exists(figure.number):
            return
        if row:
            fields = row.split(b",")
            samples.append(samples[-1] + 1 if samples else 0)
            targets.append(float(fields[5]))
            actuals.append(float(fields[6]))
            set_line.set_data(samples, targets)
            actual_line.set_data(samples, actuals)
            axes.relim()
            axes.autoscale_view()
            figure.canvas.draw_idle()
        figure.canvas.flush_events()

    return update


def log(oven, target, plot):
    update = live_plot() if plot else None
    while True:
        raw = oven.read_line()
        row = raw and ROW.fullmatch(line_text(raw))
        if raw and raw.startswith(REFLOW_START):
            raw = b"# " + raw
        if raw and (row or raw.startswith(b"#")):
            target.write(raw)
            target.flush()
        if update:
            update(raw if row else None)


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="serial device (default: the only port found)")
    sub = parser.add_subparsers(dest="action", required=True)
    sub.add_parser("cmd", help="send one command").add_argument("text", metavar="TEXT")
    logger = sub.add_parser("log", help="append the serial log until Ctrl-C")
    logger.add_argument("file", metavar="FILE")
    logger.add_argument("--plot", action="store_true")
    send = sub.add_parser("send", help="import a profile into a custom slot")
    send.add_argument("file", metavar="FILE")
    send.add_argument("slot", type=int, choices=range(1, 9), metavar="SLOT")
    fetch = sub.add_parser("fetch", help="save an exported curve")
    fetch.add_argument("id", type=int, choices=range(13), metavar="ID")
    fetch.add_argument("file", metavar="FILE")
    sub.add_parser("backup", help="save all eight custom profiles").add_argument("file", metavar="FILE")
    sub.add_parser("restore", help="apply profile data in file order").add_argument("file", metavar="FILE")
    return parser.parse_args()


def main():
    args = arguments()
    try:
        import serial
        from serial.tools import list_ports
    except ImportError:
        print("pyserial is required", file=sys.stderr)
        return 2

    try:
        if args.action == "cmd":
            command = args.text.encode("utf-8", errors="surrogateescape")
            if not PRINTABLE_LINE.fullmatch(command):
                raise InputError("TEXT must be one line of 1 to 250 printable ASCII characters")
        elif args.action in ("send", "restore"):
            commands = read_profile_file(args.file, getattr(args, "slot", None))
        device = choose_port(args.port, list_ports)
        with open_port(serial, device) as port:
            oven = Oven(port)
            if args.action == "log":
                with open(args.file, "ab") as target:
                    if target.tell() == 0:
                        target.write(HEADER)
                        target.flush()
                    log(oven, target, args.plot)
            elif args.action in ("send", "restore"):
                apply_profiles(oven, args.file, commands)
            elif args.action in ("backup", "fetch"):
                save_profiles(oven, args.file, getattr(args, "id", None))
            else:
                reply, end = oven.command(command)
                for line in reply + [end]:
                    print(display(line))
                return 0 if end == b"# ok" else 1
    except KeyboardInterrupt:
        if args.action == "log":
            return 0
        print("interrupted: 0 lines accepted" if args.action in ("send", "restore") else "interrupted",
              file=sys.stderr)
        return 1
    except (InputError, OSError) as exc:
        if isinstance(exc, serial.SerialException):
            print(f"serial link: {exc}", file=sys.stderr)
            return 1
        print(exc, file=sys.stderr)
        return 2
    except (LinkError, OvenError) as exc:
        print(exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
