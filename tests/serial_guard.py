#!/usr/bin/env python3
"""Keep the tests off real serial ports: after install(), opening any device that is not a pseudo-terminal raises.

Run as a program it installs the guard and then runs another script with the rest of the arguments."""

import os
import runpy
import sys


class RealPort(AssertionError):
    pass


def check(path):
    real = os.path.realpath(os.fsdecode(path))
    if not real.startswith("/dev/pts/"):
        raise RealPort(f"a test tried to open {path!r}: only pseudo-terminals under /dev/pts/ are allowed")


def install():
    real_open = os.open

    def guarded_open(path, *args, **kwargs):
        if not isinstance(path, int):
            text = os.fsdecode(path)
            device = os.path.realpath(text)
            if device.startswith(("/dev/tty", "/dev/serial", "/dev/cu.", "/dev/rfcomm")) and device != "/dev/tty":
                check(text)
        return real_open(path, *args, **kwargs)

    os.open = guarded_open
    try:
        import serial
    except ImportError:
        return
    if getattr(serial.Serial.open, "guarded", False):
        return
    serial_open = serial.Serial.open

    def guarded_serial_open(self):
        check(str(self.port))
        return serial_open(self)

    guarded_serial_open.guarded = True
    serial.Serial.open = guarded_serial_open


if __name__ == "__main__":
    install()
    sys.argv = sys.argv[1:]
    sys.path.insert(0, os.path.dirname(os.path.abspath(sys.argv[0])))
    runpy.run_path(sys.argv[0], run_name="__main__")
