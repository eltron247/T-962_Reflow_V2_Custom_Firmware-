#!/usr/bin/env python3
"""Run independent test commands, at most four at once. Each one's output is printed whole, in the order given,
and every command that failed is named at the end. Exits 1 if any failed."""

import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

AT_ONCE = 4


def run(command):
    return subprocess.run(command, shell=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, errors="replace")


def main(commands):
    failed = []
    with ThreadPoolExecutor(AT_ONCE) as pool:
        for command, done in zip(commands, pool.map(run, commands)):
            print(done.stdout, end="", flush=True)
            if done.returncode:
                failed.append(f"FAILED (exit {done.returncode}): {command}")
    print("\n".join(failed) if failed else f"All {len(commands)} test programs passed.", flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
