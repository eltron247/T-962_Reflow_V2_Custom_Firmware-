#!/usr/bin/env python3
"""Render FINISH BEEP's tunes to WAV files, to hear them on a PC: the oven buzzer's one 2.8 kHz tone as a square
wave, keyed by the rhythm in the firmware's own table (Src/tunes.c, built here for the host)."""

import argparse
import os
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RATE = 48000
TONE_HZ = 2800
LEVEL = 8000  # Of 32767: a full-scale square wave is painfully loud.

# Prints a line for each tune: number, name, then each beep's on and off in ms, separated by tabs.
DUMPER = r"""
#include <stdio.h>
#include "tunes.h"
int main(void)
{
    for (unsigned i = 0; i < tunes_count(); ++i) {
        const tune_t *tune = tunes_get(i);
        printf("%u\t%s", tune->number, tune->name);
        for (unsigned k = 0; k < tune->count; ++k)
            printf("\t%u,%u", tune->beeps[k].on * TUNES_UNIT_MS, tune->beeps[k].off * TUNES_UNIT_MS);
        putchar('\n');
    }
    return 0;
}
"""


def read_table(compiler):
    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory) / "dump_tunes.c"
        program = Path(directory) / "dump_tunes"
        source.write_text(DUMPER)
        subprocess.run([compiler, "-std=gnu11", "-I", str(ROOT / "Inc"), str(source), str(ROOT / "Src/tunes.c"),
                        "-o", str(program)], check=True)
        lines = subprocess.check_output([str(program)], text=True).splitlines()
    tunes = []
    for line in lines:
        number, name, *beeps = line.split("\t")
        tunes.append((int(number), name, [tuple(map(int, beep.split(","))) for beep in beeps]))
    return tunes


def samples(beeps):
    frames = bytearray()
    for on_ms, off_ms in beeps:
        for i in range(RATE * on_ms // 1000):
            level = LEVEL if i * TONE_HZ * 2 // RATE % 2 == 0 else -LEVEL
            frames += level.to_bytes(2, "little", signed=True)
        frames += bytes(2 * (RATE * off_ms // 1000))
    return bytes(frames)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tunes", nargs="*", help="numbers or names (default: all)")
    parser.add_argument("-o", "--output", type=Path, default=Path("."), help="folder for the WAV files")
    args = parser.parse_args()
    table = read_table(os.environ.get("HOSTCC", "cc"))
    chosen = []
    for wanted in args.tunes:
        match = [tune for tune in table if wanted == str(tune[0]) or wanted.upper() == tune[1]]
        if not match:
            parser.error(f"no tune {wanted!r}; there are " + ", ".join(f"{n} {name}" for n, name, _ in table))
        chosen += match
    args.output.mkdir(parents=True, exist_ok=True)
    for number, name, beeps in chosen or sorted(table):
        path = args.output / f"{number}-{name.lower().replace(' ', '-')}.wav"
        with wave.open(str(path), "wb") as out:
            out.setnchannels(1)
            out.setsampwidth(2)
            out.setframerate(RATE)
            out.writeframes(samples(beeps))
        print(path)


if __name__ == "__main__":
    sys.exit(main())
