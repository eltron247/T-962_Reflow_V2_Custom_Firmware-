"""The ovens the window's tests talk to: the host-built firmware over a pty, and a scripted wire for what that
firmware cannot be made to do. Nothing here waits for a time: only for bytes, events and process state."""

from contextlib import contextmanager
import os
from pathlib import Path
import pty
import signal
import subprocess
import sys
import tty
from types import SimpleNamespace

TESTS = Path(__file__).resolve().parent
TOOLS = TESTS.parent / "tools"
sys.path.insert(0, str(TOOLS))

import serial_guard
import t962_files as files

FLUSH = b"\x18\n"
DAMAGED = b"# error: damaged line\n"
waiting = ["start"]  # What the test is waiting for, for the watchdog's message.


@contextmanager
def patched(owner, name, value):
    """owner.name is value for as long as the block runs."""
    missing = object()
    before = getattr(owner, name, missing)
    setattr(owner, name, value)
    try:
        yield
    finally:
        if before is missing:
            delattr(owner, name)
        else:
            setattr(owner, name, before)


def platform(name="win32"):
    """The program takes itself to be on this system. Only what it decides for itself changes."""
    return patched(sys, "platform", name)


def listed_port(device, description="n/a", vid=None, hwid=None):
    """One entry as pyserial's port listing gives it. No test lists the real ports."""
    return SimpleNamespace(device=device, description=description, vid=vid,
                           hwid=hwid or ("TEST" if vid is None else f"USB VID:PID={vid:04X}:2303"))


def watchdog(seconds):
    """Stops a hung test. It never decides a pass."""
    def fire(_signal, _frame):
        raise TimeoutError(f"test watchdog: still waiting for {waiting[0]}")
    signal.signal(signal.SIGALRM, fire)
    signal.alarm(seconds)


class Oven:
    """The host-built firmware. Only it holds the pty's master, so its exit is the cable being pulled."""

    def __init__(self, process, port, audit):
        self.process, self.port, self.audit = process, port, audit

    def control(self, action):
        waiting[0] = f"the host oven to finish action {action!r}"
        self.process.stdin.write(action)
        self.process.stdin.flush()
        lines = []
        while True:
            line = self.process.stdout.readline()
            assert line, f"the host oven died during {action!r}"
            if line == b"ready\n":
                return lines
            lines.append(line)

    def received(self):
        return self.audit.read_bytes()

    def pause(self):
        self.process.send_signal(signal.SIGSTOP)

    def resume(self):
        self.process.send_signal(signal.SIGCONT)

    def unplug(self):
        self.process.kill()
        self.process.wait()


@contextmanager
def host_oven(executable, directory, name="rx", plant=False):
    master, slave = pty.openpty()
    tty.setraw(slave)
    audit = Path(directory) / name
    with os.fdopen(slave, "rb"):
        process = subprocess.Popen([str(executable), str(master), str(audit), *(["plant"] if plant else [])],
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE, pass_fds=(master,))
        os.close(master)
        oven = Oven(process, os.ttyname(slave), audit)
        try:
            yield oven
        finally:
            if process.poll() is None:
                process.kill()
            process.wait()
            process.stdin.close()
            process.stdout.close()


def cli(port, *args):
    """t962.py on a test port, with the guard installed."""
    return subprocess.run([sys.executable, str(TESTS / "serial_guard.py"), str(TOOLS / "t962.py"), "--port", port,
                           *map(str, args)], capture_output=True)


VALUES = (b"# left 25.0 right 25.0 actual 25.0 cold junction 25.0 set 0.0 heat 0 fan 0 power 0 drift 0.00 "
          b"unchanged 0.0 heated 0.0 mode STANDBY stop none\n")


def standard_reply(command):
    """What an idle oven answers, for a scripted wire."""
    if command == b"values":
        lines = [VALUES]
    elif command == b"about":
        lines = [b"# T-962 V2 firmware v1.0 RC commit scripted\n"]
    elif command == b"list profiles":
        lines = [b"# %d P%d\n" % (n, n) for n in range(13)]
    elif command == b"list settings":
        lines = [b"# %d %s 1 (0..1)\n" % (row[0], row[1].encode()) for row in files.SETTINGS]
    elif command == b"model":
        lines = [b"# model element 25.000000 probe 10.482000 rate 2.457700 loss 0.001500 convected 0.500000 default\n"]
    elif command.startswith(b"dump profile "):
        lines = [b"# profile P STEPS\n", b"# step 1 150.0 C 90 s\n"]
    elif command == b"backup":
        lines = [line for slot in range(1, 9) for line in
                 (b"import steps %d 150.0/90\n" % slot, b"name profile %d P%d\n" % (slot, slot + 4))]
    else:
        lines = []
    return b"".join(lines) + b"# ok\n"


class Script:
    """The oven's end of a pty, driven line by line by the test."""

    def __init__(self, master, port):
        self.wire, self.port, self.received = master, port, []

    def line(self):
        waiting[0] = "a line from the program on the scripted wire"
        line = self.wire.readline()
        assert line, "the program closed the scripted wire"
        self.received.append(line)
        return line

    def write(self, data):
        self.wire.write(data)

    def serve(self, until):
        """Answer like an idle oven until the command `until` arrives, and leave that one unanswered."""
        while True:
            line = self.line()
            if line == FLUSH:
                self.write(DAMAGED)
            elif line == until + b"\n":
                return
            elif line == b"stop\n":
                self.write(b"# ok\n")
            else:
                self.write(standard_reply(line[:-1]))


@contextmanager
def scripted_oven():
    master, slave = pty.openpty()
    tty.setraw(slave)
    with os.fdopen(master, "r+b", buffering=0) as wire, os.fdopen(slave, "rb"):
        yield Script(wire, os.ttyname(slave))
