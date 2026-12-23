#!/usr/bin/env python3
"""Exercise the PC script against the host firmware over a PTY."""

from contextlib import contextmanager, nullcontext, redirect_stderr
import importlib.util
from io import StringIO
import os
from pathlib import Path
import pty
import runpy
import signal
import subprocess
import sys
import tempfile
import time
import tty
from types import SimpleNamespace
from unittest.mock import patch

SCRIPT = Path(__file__).resolve().parents[1] / "tools" / "t962.py"
HEADER = b"Time,Temp0,Temp1,Temp2,Temp3,Set,Actual,Heat,Fan,ColdJ,Mode\n"
FLUSH = b"\x18\n"
DAMAGED = b"# error: damaged line\n"


@contextmanager
def terminal():
    master, slave = pty.openpty()
    with os.fdopen(master, "r+b", buffering=0) as wire, os.fdopen(slave, "rb"):
        tty.setraw(slave)
        yield wire, os.ttyname(slave)


@contextmanager
def process(argv, **kwargs):
    with subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kwargs) as child:
        try:
            yield child
        finally:
            if child.poll() is None:
                child.kill()
            child.wait()


def cli(port, *args):
    return [sys.executable, str(SCRIPT), "--port", port, *map(str, args)]


def run(port, *args, code=0):
    argv = cli(port, *args)
    with process(argv) as child:
        stdout, stderr = child.communicate()
        result = subprocess.CompletedProcess(argv, child.returncode, stdout, stderr)
    assert result.returncode == code, (args, result.returncode, result.stdout, result.stderr)
    return result


def control(oven, action):
    oven.stdin.write(action)
    oven.stdin.flush()
    assert oven.stdout.readline() == b"ready\n"


def wait_file(path, predicate):
    while True:
        try:
            data = path.read_bytes()
        except FileNotFoundError:
            data = b""
        if predicate(data):
            return data
        time.sleep(0.01)


def rows(data):
    return [line for line in data.splitlines() if line.endswith(b",STANDBY")]


def test_firmware(directory, executable):
    audit = directory / "rx"
    with terminal() as (wire, port), process(
        [executable, str(wire.fileno()), str(audit)],
        stdin=subprocess.PIPE, pass_fds=(wire.fileno(),),
    ) as oven:
        # Only the host process retains a master so its exit simulates unplugging.
        wire.close()
        control(oven, b"p")
        result = run(port, "cmd", "values")
        assert result.stdout.startswith(b"# left ") and b"mode STANDBY" in result.stdout
        assert result.stdout.endswith(b"\n# ok\n") and result.stdout.count(b"\n") == 2
        assert audit.read_bytes() == FLUSH + b"values\n"
        assert run(port, "cmd", "no such command", code=1).stdout == b"# error: unknown command\n"
        assert audit.read_bytes() == FLUSH + b"values\n" + FLUSH + b"no such command\n"
        dump = run(port, "cmd", "eeprom dump").stdout.splitlines()
        assert [line[9:11] for line in dump[:-1]] == [b"%02X" % i for i in range(0, 256, 8)]
        assert dump[-1] == b"# ok"
        before = audit.read_bytes()
        for invalid in ("reflow\nstop", "reflow\r", "é", "x" * 251):
            run(port, "cmd", invalid, code=2)
        assert audit.read_bytes() == before

        original, fetched = directory / "original", directory / "fetched"
        run(port, "fetch", 0, original)
        curve = original.read_bytes()
        assert curve.startswith(b"import profile 1 ") and len(curve.split(b",")) == 48
        # Exercise CRLF, comment handling and significant name spaces.
        source = directory / "send"
        source.write_bytes(b"# exported curve\r\n\r\n" + curve.rstrip(b"\n") +
                           b"\r\nname profile 1  Trial curve \r\n")
        run(port, "send", source, 8)
        run(port, "fetch", 12, fetched)
        assert fetched.read_bytes() == curve.replace(b"profile 1 ", b"profile 8 ", 1)
        assert b"# 12  Trial curve \n" in run(port, "cmd", "list profiles").stdout
        before = audit.read_bytes()
        source.write_bytes(curve + curve)
        run(port, "send", source, 8, code=2)
        source.write_bytes(curve + b"name profile 1 a\nname profile 1 b\n")
        run(port, "send", source, 8, code=2)
        assert audit.read_bytes() == before

        source.write_bytes(b"# eight distinct slots\n" + b"".join(
            f"import steps {slot} {30 + slot}.1/{5 + slot},{60 + slot}.2/{10 + slot}\n"
            f"name profile {slot} Slot {slot}\n".encode("ascii") for slot in range(1, 8)
        ))
        run(port, "restore", source)
        saved, defaults, restored = (directory / name for name in ("saved", "defaults", "restored"))
        run(port, "backup", saved)
        expected = source.read_bytes().split(b"\n", 1)[1] + fetched.read_bytes() + b"name profile 8  Trial curve \n"
        assert saved.read_bytes() == expected and len(expected.splitlines()) == 16
        control(oven, b"r")
        run(port, "backup", defaults)
        assert all(a != b for a, b in zip(defaults.read_bytes().splitlines(), expected.splitlines()))
        run(port, "restore", saved)
        run(port, "backup", restored)
        assert restored.read_bytes() == expected

        source.write_bytes(b"name profile 1 Smuggled\n# comment\nreflow\n")
        before = audit.read_bytes()
        with process(cli(port, "restore", source)) as client:
            _, errors = client.communicate()
            assert audit.read_bytes() == before, "restore sent data before validating the whole file"
            assert client.returncode == 2 and b"line 3" in errors
        source.write_bytes(b"name profile 1 Smuggled\rreflow\n")
        run(port, "restore", source, code=2)
        assert audit.read_bytes() == before

        source.write_bytes(b"# allow valid commands through\nname profile 1 Applied\n"
                           b"import profile 2 30,261\nname profile 3 Unapplied\n")
        partial = run(port, "restore", source, code=1)
        assert b"line 3" in partial.stderr and b"1 already applied" in partial.stderr
        assert audit.read_bytes()[len(before):] == (
            FLUSH + b"name profile 1 Applied\n" + FLUSH + b"import profile 2 30,261\n"
        )
        run(port, "backup", restored)
        assert restored.read_bytes() == expected.replace(b"name profile 1 Slot 1", b"name profile 1 Applied")

        run(port, "cmd", "reflow")
        assert b"mode REFLOW" in run(port, "cmd", "values").stdout
        assert run(port, "cmd", "stop").stdout == b"# ok\n"
        assert b"mode STANDBY" in run(port, "cmd", "values").stdout

        logfile = directory / "log"
        logfile.touch()
        before = audit.read_bytes()
        plot = ["--plot"] if importlib.util.find_spec("matplotlib") is None else []
        with process(cli(port, "log", logfile, *plot)) as logger:
            wait_file(logfile, lambda data: data.startswith(HEADER))
            control(oven, b"t")
            first = wait_file(logfile, rows)
            assert all(len(line.split(b",")) == 11 for line in rows(first))
            logger.send_signal(signal.SIGINT)
            _, errors = logger.communicate()
            assert logger.returncode == 0, errors
            if plot:
                assert b"matplotlib is unavailable" in errors

        assert audit.read_bytes() == before


def test_reply_and_files(directory):
    output = directory / "export"
    output.write_bytes(b"previous export\n")
    old_inode = directory / "old_inode"
    os.link(output, old_inode)
    data = b"import profile 1 30,50\n"
    for response, status in ((b"# error: refused after data\n", 1), (b"# ok\n", 0)):
        with terminal() as (wire, port), process(cli(port, "fetch", 0, output)) as client:
            assert wire.readline() == FLUSH
            wire.write(b"# ok\n" + b"# error: damaged line extra\n" + DAMAGED)
            assert wire.readline() == b"export profile 0\n"
            wire.write(b"# stop CJ CJ\n" + data + b"1.0,25.0,25.0,0.0,0.0,0,25.0,0,0,25.0,STANDBY\n")
            wire.write(response)
            _, errors = client.communicate()
            assert client.returncode == status, errors
            if status:
                assert b"refused after data" in errors
                assert output.read_bytes() == b"previous export\n"
    assert output.read_bytes() == data and old_inode.read_bytes() == b"previous export\n"

    with terminal() as (wire, port), process(cli(port, "backup", output)) as client:
        assert wire.readline() == FLUSH
        wire.write(DAMAGED)
        assert wire.readline() == b"backup\n"
        wire.write(data + b"# ok\n")
        client.communicate()
        assert client.returncode == 1 and output.read_bytes() == data

    with terminal() as (wire, port), process(cli(port, "fetch", 0, output)) as client:
        assert wire.readline() == FLUSH
        wire.write(DAMAGED)
        assert wire.readline() == b"export profile 0\n"
        wire.write(b"import profile 1 25,80\n")
        client.send_signal(signal.SIGINT)
        client.communicate()
        assert client.returncode == 1 and output.read_bytes() == data


def test_log_append_and_unplug(directory):
    for original in (HEADER + b"# existing\n", b""):
        path = directory / "append-log"
        path.write_bytes(original)
        # Repeat the event until the file shows that the logger has opened
        # the link and received it. Activity alone does not prove readiness.
        with terminal() as (wire, port), process(cli(port, "log", path)) as logger:
            event = b"# link event\n"
            while not path.read_bytes().endswith(event):
                assert logger.poll() is None
                wire.write(event)
                time.sleep(0.01)
            row = b"1.0,25.0,25.0,0.0,0.0,0,25.0,0,0,25.0,STANDBY\n"
            wire.write(b"Starting reflow with profile: Example\n" + row)
            wait_file(path, lambda data: data.endswith(row))
            wire.close()
            _, errors = logger.communicate()
            assert logger.returncode == 1 and b"serial link" in errors, (logger.returncode, errors)
        logged = path.read_bytes()
        assert logged.startswith((original or HEADER) + event)
        assert logged.count(HEADER) == 1
        assert logged.endswith(b"# Starting reflow with profile: Example\n" + row)


def test_unconfirmed_stop():
    tool = runpy.run_path(str(SCRIPT))

    class Wire:
        in_waiting = 0

        def __init__(self, flush_reply):
            self.reply = flush_reply
            self.writes = []
            self.now = 0

        def write(self, data):
            self.writes.append(data)
            return len(data)

        def read(self, _size):
            assert self.writes == [FLUSH + b"stop\n"], self.writes
            if self.reply:
                reply, self.reply = self.reply, b""
                return reply
            self.now += tool["REPLY_TIMEOUT"]
            return b""

    main = tool["main"]
    for flush_reply in (b"", DAMAGED):
        wire = Wire(flush_reply)
        fake = {
            "open_port": lambda *_: nullcontext(wire),
            "time": SimpleNamespace(monotonic=lambda: wire.now),
        }
        errors = StringIO()
        with patch.dict(main.__globals__, fake), patch.object(
            sys, "argv", [str(SCRIPT), "--port", "fake", "cmd", "stop"],
        ), redirect_stderr(errors):
            assert main() == 1
        assert wire.writes == [FLUSH + b"stop\n"], wire.writes
        assert "stop was sent but not confirmed" in errors.getvalue()
        assert "Check the oven" in errors.getvalue()


def test_port_and_ordering(serial):
    tool = runpy.run_path(str(SCRIPT))

    class Probe(serial.Serial):
        def open(self):
            assert self.port == "fake"
            assert (self.baudrate, self.bytesize, self.parity, self.stopbits) == (115200, 8, "N", 1)
            assert not any((self.dtr, self.rts, self.xonxoff, self.rtscts, self.dsrdtr))

    settings = SimpleNamespace(Serial=Probe, EIGHTBITS=8, PARITY_NONE="N", STOPBITS_ONE=1)
    tool["open_port"](settings, "fake")
    for ports in ([], ["portB", "portA"]):
        listed = SimpleNamespace(comports=lambda: [SimpleNamespace(device=p) for p in ports])
        try:
            tool["choose_port"](None, listed)
        except tool["InputError"] as exc:
            assert all(p in str(exc) for p in (ports or ["(none)"]))
        else:
            raise AssertionError("ambiguous port discovery was accepted")
    listed = SimpleNamespace(comports=lambda: [SimpleNamespace(device="only")])
    assert tool["choose_port"](None, listed) == "only"
    assert tool["choose_port"]("given", listed) == "given"

    # A deterministic wire makes premature writes observable without scheduling
    # assumptions. Split one reply over reads and include near-match terminators.
    exchanges = iter([
        FLUSH, b"# ok\n", b"# error: damaged line extra\n", DAMAGED,
        b"name profile 1 A\n", b"# o", b"k extra\n", b"# ok\n",
        FLUSH, DAMAGED, b"name profile 2 B\n", b"# ok\n",
    ])

    class OrderedWire:
        in_waiting = 255

        def write(self, data):
            assert next(exchanges) == data, ("premature or unexpected write", data)
            return len(data)

        def read(self, _size):
            data = next(exchanges)
            assert data.startswith((b"#", b"k")), ("unexpected read", data)
            return data

    tool["apply_profiles"](tool["Oven"](OrderedWire()), "fake", [
        (1, b"name profile 1 A"), (2, b"name profile 2 B"),
    ])
    assert next(exchanges, None) is None

    row = b"1.0,25.0,25.0,0.0,0.0,0,25.0,0,0,25.0,STANDBY\n"
    events = [row, b"# boot\n"]
    source = iter([*events, b"Starting reflow with profile: Example\n"])
    written = []
    target = SimpleNamespace(write=written.append, flush=lambda: written.append("flush"))
    try:
        tool["log"](SimpleNamespace(read_line=lambda: next(source)), target, False)
    except StopIteration:
        assert written == [
            row, "flush", b"# boot\n", "flush",
            b"# Starting reflow with profile: Example\n", "flush",
        ]


def watchdog(_signal, _frame):
    raise TimeoutError("serial end-to-end test watchdog expired")


def main():
    try:
        import serial
    except ImportError:
        print("SKIP serial end-to-end tests (pyserial is unavailable)")
        return
    signal.signal(signal.SIGALRM, watchdog)
    signal.alarm(60)
    try:
        with tempfile.TemporaryDirectory(prefix="t962-test-") as temporary:
            directory = Path(temporary)
            test_firmware(directory, sys.argv[1])
            print("PASS CLI commands, profile round trips, restore preflight, reflow/stop and log")
            test_reply_and_files(directory)
            print("PASS serial reply framing and atomic export on success, refusal and interrupt")
            test_log_append_and_unplug(directory)
            print("PASS log append, profile start and link failure")
            test_unconfirmed_stop()
            print("PASS stop sent in one write without a reply and reported as unconfirmed")
            test_port_and_ordering(serial)
            print("PASS serial open settings, port discovery and one-line reply ordering")
    finally:
        signal.alarm(0)


if __name__ == "__main__":
    main()
