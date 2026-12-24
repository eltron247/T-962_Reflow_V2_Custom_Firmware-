#!/usr/bin/env python3
"""The menus take the built-ins from the profile table: build and run tests/test_menu.c with one more of them.

Copies the sources to a temporary directory, adds a sixth built-in there, with a name of 13 characters, and runs the
menu tests against it.
Nothing in the repository changes.
"""

import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

EXTRA = """static const profile_t g_sixth_profile =
{
    .name = "SN63PB37 RAMP",
    .kind = PROFILE_STEPS,
    .count = 2U,
    .values = {1200, 60, 1500, 30}
};

"""


def patch(path, before, added):
    text = path.read_text()
    if text.count(before) != 1:
        raise SystemExit(f"FAIL built-in count: cannot patch {path.name} at {before!r}")
    path.write_text(text.replace(before, added + before))


def main():
    compiler = sys.argv[1] if len(sys.argv) > 1 else "gcc"
    with tempfile.TemporaryDirectory() as directory:
        tree = Path(directory)
        for name in ("Inc", "Src", "tests"):
            shutil.copytree(ROOT / name, tree / name)
        shutil.copy(ROOT / "Makefile", tree)
        patch(tree / "Inc/profiles.h", "    PROFILE_BUILTIN_COUNT\n", "    PROFILE_BUILTIN_SIXTH,\n")
        patch(tree / "Src/profiles.c", "static profile_t g_profile;\n", EXTRA)
        patch(tree / "Src/profiles.c", "        case PROFILE_BUILTIN_SAC305:\n",
              "        case PROFILE_BUILTIN_SIXTH:\n            return &g_sixth_profile;\n\n")
        subprocess.run(["make", "-s", "-C", str(tree), f"HOSTCC={compiler}", "build/host/test_menu"],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        run = subprocess.run([str(tree / "build/host/test_menu")], capture_output=True, text=True)
    if run.returncode:
        sys.stdout.write(run.stdout + run.stderr)
        raise SystemExit("FAIL menus with six built-ins")
    print("PASS menus with six built-ins")


if __name__ == "__main__":
    main()
