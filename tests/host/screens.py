"""Turn the raw LCD records of tests/host/screens.c into one PNG each and a labelled contact sheet."""

from pathlib import Path
import re
import sys

from PIL import Image, ImageDraw, ImageFont

WIDTH, HEIGHT, SCALE = 128, 64, 4
RECORD = 64 + WIDTH * HEIGHT // 8
PAPER, INK = (196, 214, 168), (22, 34, 26)
COLUMNS, GAP, LABEL = 4, 12, 22


def screen(pages):
    image = Image.new("RGB", (WIDTH, HEIGHT), PAPER)
    for page in range(HEIGHT // 8):
        for x in range(WIDTH):
            for bit in range(8):
                if pages[page * WIDTH + x] & (1 << bit):
                    image.putpixel((x, page * 8 + bit), INK)
    return image.resize((WIDTH * SCALE, HEIGHT * SCALE), Image.NEAREST)


def main(raw_path, out_dir):
    raw = Path(raw_path).read_bytes()
    if not raw or len(raw) % RECORD:
        sys.exit(f"{raw_path}: {len(raw)} bytes is not a whole number of records")
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    frames = []
    for offset in range(0, len(raw), RECORD):
        name = raw[offset:offset + 64].split(b"\0")[0].decode("ascii")
        image = screen(raw[offset + 64:offset + RECORD])
        stem = f"{len(frames) + 1:02d}-" + re.sub(r"[^A-Za-z0-9]+", "-", name).strip("-").lower()
        image.save(out / f"{stem}.png")
        frames.append((stem, name, image))

    cell_w, cell_h = WIDTH * SCALE + GAP, HEIGHT * SCALE + LABEL + GAP
    rows = (len(frames) + COLUMNS - 1) // COLUMNS
    sheet = Image.new("RGB", (COLUMNS * cell_w + GAP, rows * cell_h + GAP), (110, 110, 110))
    draw = ImageDraw.Draw(sheet)
    font = ImageFont.load_default(size=16)
    for index, (stem, name, image) in enumerate(frames):
        x = GAP + (index % COLUMNS) * cell_w
        y = GAP + (index // COLUMNS) * cell_h
        draw.text((x, y), f"{stem[:2]}  {name}", fill=(255, 255, 255), font=font)
        sheet.paste(image, (x, y + LABEL))
    sheet.save(out / "contact-sheet.png")
    print(f"{len(frames)} screens and contact-sheet.png in {out}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: screens.py <raw file> <output directory>")
    main(sys.argv[1], sys.argv[2])
