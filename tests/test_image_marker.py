#!/usr/bin/env python3
"""The 16-byte image marker at file offset 0x110, which the flash script reads to find an image's store.

Usage: test_image_marker.py LINKER_SCRIPT IMAGE.bin...
"""
import re
import struct
import sys
from pathlib import Path

# "T962", the store's address and size, and the NOT of the XOR of those three.
MARKER = (0x32363954, 0x0801F000, 0x1000, 0xC5C826AB)
FLASH_END = 0x08000000 + 128 * 1024


def main():
    linker, *images = sys.argv[1:]
    found = re.search(r"^\s*FLASH\s+\(rx\)\s*:\s*ORIGIN = (0x[0-9A-Fa-f]+),\s*LENGTH = (\d+)K",
                      Path(linker).read_text(), re.MULTILINE)
    origin, length = int(found[1], 16), int(found[2]) * 1024
    failed = len(images) != 2
    for name in images:
        image = Path(name).read_bytes()
        words = struct.unpack_from("<4I", image, 0x110)
        problems = []
        if words != MARKER:
            problems.append("marker is " + " ".join(f"0x{word:08X}" for word in words))
        # The program's limit is the store's start, and the store ends with the flash.
        if origin + length != words[1] or words[1] + words[2] != FLASH_END:
            problems.append(f"program region ends at 0x{origin + length:08X}, store is at 0x{words[1]:08X}")
        if len(image) > length:
            problems.append(f"image is {len(image)} bytes, over {length}")
        print("FAIL" if problems else "PASS", "image marker in", name, "; ".join(problems))
        failed = failed or bool(problems)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
