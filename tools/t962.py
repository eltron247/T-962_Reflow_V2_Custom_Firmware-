#!/usr/bin/env python3
"""Serial command and logging tool for the T-962 V2 firmware."""

import argparse
from collections import deque
from contextlib import suppress
from pathlib import Path
import re
import sys
import tempfile
import time

HEADER = b"Time,Temp0,Temp1,Temp2,Temp3,Set,Actual,Heat,Fan,ColdJ,Mode\n"
DAMAGED = b"# error: damaged line"
ERROR = b"# error: "
REPLY_TIMEOUT = 30
ROW = re.compile(rb"[0-9]+\.[0-9],(?:[^,\r\n]+,){9}(?:STANDBY|BAKE|REFLOW)")
PRINTABLE_LINE = re.compile(rb"[ -~]{1,250}")
PROFILE_LINE = re.compile(
    rb"(import profile|import steps|name profile) ([0-9]+) (.+)"
)
CURVE = re.compile(rb"[0-9]+(?:,[0-9]+)*")
STEPS = re.compile(rb"[0-9]+(?:\.[0-9])?/[0-9]+(?:,[0-9]+(?:\.[0-9])?/[0-9]+)*")
REFLOW_START = b"Starting reflow with profile: "
EVENTS = (b"# Time, ", b"# reset ", b"# stop ", b"# ack ", REFLOW_START)


class InputError(Exception):
    pass


class LinkError(Exception):
    pass


class OvenError(Exception):
    pass


def line_text(raw):
    if raw.endswith(b"\n"):
        return raw[:-2] if raw.endswith(b"\r\n") else raw[:-1]
    return raw


def profile_line(line):
    if not PRINTABLE_LINE.fullmatch(line):
        return None
    match = PROFILE_LINE.fullmatch(line)
    if match:
        kind, _, payload = match.groups()
        syntax = {b"import profile": CURVE, b"import steps": STEPS}.get(kind)
        if syntax is None or syntax.fullmatch(payload):
            return match
    return None


def read_profile_file(path, slot):
    commands = []
    with open(path, "rb") as source:
        for number, raw in enumerate(source, 1):
            line = line_text(raw)
            if b"\r" in line:
                raise InputError(f"{path}, line {number}: unexpected carriage return")
            if not line.strip(b" \t") or line.lstrip(b" \t").startswith(b"#"):
                continue
            match = profile_line(line)
            if not match:
                raise InputError(f"{path}, line {number}: expected a profile import or name line")
            if slot is not None:
                kind, _, payload = match.groups()
                line = b"%s %d %s" % (kind, slot, payload)
            commands.append((number, line))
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


def open_port(serial, device):
    port = serial.Serial(
        port=None, baudrate=115200, bytesize=serial.EIGHTBITS, parity=serial.PARITY_NONE,
        stopbits=serial.STOPBITS_ONE, timeout=0.2, write_timeout=5,
        xonxoff=False, rtscts=False, dsrdtr=False,
    )
    port.dtr = False
    port.rts = False
    port.port = device
    try:
        port.open()
    except (OSError, ValueError) as exc:
        raise InputError(f"cannot open serial port {device}: {exc}") from exc
    return port


class Oven:
    def __init__(self, port):
        self.port = port
        self.pending = bytearray()

    def read_line(self, deadline=None):
        while deadline is None or time.monotonic() < deadline:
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
        raise LinkError("timed out waiting for an oven reply")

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
        try:
            return self._finish_command(command, stop)
        except LinkError as exc:
            if stop:
                raise LinkError(f"stop was sent but not confirmed. Check the oven ({exc})") from exc
            raise

    def _finish_command(self, command, command_sent):
        deadline = time.monotonic() + REPLY_TIMEOUT
        try:
            while line_text(self.read_line(deadline)) != DAMAGED:
                pass
        except LinkError as exc:
            raise LinkError(f"serial flush: {exc}") from exc

        if not command_sent:
            self.write(command + b"\n")
        deadline = time.monotonic() + REPLY_TIMEOUT
        reply = []
        eeprom = deque(maxlen=32)
        while True:
            line = line_text(self.read_line(deadline))
            if line == b"# ok" or (line.startswith(ERROR) and len(line) > len(ERROR)):
                return reply + list(eeprom), line
            if line.startswith(b"# eeprom "):
                # An automatic boot dump can precede the command's own 32 rows.
                if command == b"eeprom dump" and line != b"# eeprom read failed":
                    eeprom.append(line)
            elif (line not in (b"# boot", b"# log event overflow")
                  and not line.startswith(EVENTS) and not ROW.fullmatch(line)):
                reply.append(line)


def display(line):
    return line.decode("ascii", errors="replace")


def apply_profiles(oven, path, commands):
    for applied, (number, command) in enumerate(commands):
        try:
            _, end = oven.command(command)
            if end != b"# ok":
                raise OvenError(display(end))
        except (OvenError, LinkError) as exc:
            raise OvenError(f"{path}, line {number} failed ({applied} already applied): {exc}") from exc


def save_profiles(oven, path, command, count):
    reply, end = oven.command(command)
    if end != b"# ok":
        raise OvenError(display(end))
    if len(reply) != count or any(not profile_line(line) for line in reply):
        raise OvenError(f"expected {count} profile data line(s) from the oven")
    if count == 1 and not reply[0].startswith(b"import profile "):
        raise OvenError("expected an export profile line from the oven")

    destination = Path(path)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=destination.parent, delete=False) as target:
            temporary = Path(target.name)
            target.write(b"\n".join(reply) + b"\n")
        temporary.replace(destination)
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
                backup = args.action == "backup"
                save_profiles(oven, args.file, b"backup" if backup else b"export profile %d" % args.id,
                              16 if backup else 1)
            else:
                reply, end = oven.command(command)
                for line in reply + [end]:
                    print(display(line))
                return 0 if end == b"# ok" else 1
    except KeyboardInterrupt:
        if args.action == "log":
            return 0
        print("interrupted", file=sys.stderr)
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
