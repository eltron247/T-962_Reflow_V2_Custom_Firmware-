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

# One more row for the table in profiles.c. A new built-in takes the next free stored number.
EXTRA = """    [PROFILE_BUILTIN_SIXTH] =
    {
        .profile = {.name = "SIXTH BUILTIN", .kind = PROFILE_STEPS, .count = 2U, .values = {1200, 60, 1500, 30}},
        .melting_c_x10 = 1830, .stored_code = 15U,
    },
"""


def patch(path, before, added, replaced=False):
    text = path.read_text()
    if text.count(before) != 1:
        raise SystemExit(f"FAIL built-in count: cannot patch {path.name} at {before!r}")
    path.write_text(text.replace(before, added if replaced else added + before))


def main():
    compiler = sys.argv[1] if len(sys.argv) > 1 else "gcc"
    with tempfile.TemporaryDirectory() as directory:
        tree = Path(directory)
        for name in ("Inc", "Src", "tests"):
            shutil.copytree(ROOT / name, tree / name)
        shutil.copy(ROOT / "Makefile", tree)
        patch(tree / "Inc/profiles.h", "    PROFILE_BUILTIN_COUNT\n", "    PROFILE_BUILTIN_SIXTH,\n")
        patch(tree / "Inc/profiles.h", "#define PROFILE_STORED_CODE_MAX 14U\n",
              "#define PROFILE_STORED_CODE_MAX 15U\n", replaced=True)
        patch(tree / "Src/profiles.c", "};\n\n/* A stored number never changes meaning", EXTRA)
        subprocess.run(["make", "-s", "-C", str(tree), f"HOSTCC={compiler}", "build/host/test_menu"],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        run = subprocess.run([str(tree / "build/host/test_menu")], capture_output=True, text=True)
    if run.returncode:
        sys.stdout.write(run.stdout + run.stderr)
        raise SystemExit("FAIL menus with six built-ins")
    print("PASS menus with six built-ins")


if __name__ == "__main__":
    main()
