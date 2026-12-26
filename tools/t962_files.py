"""Profiles, profile files, the library and oven backups for the T-962 V2 window. No Tk and no serial port.

The limits and ranges here are the firmware's (Src/commands.c, Src/profiles.c, Src/settings.c). The tests hold them
to the host-built firmware."""

from contextlib import suppress
import copy
from dataclasses import asdict, dataclass, field
from datetime import datetime
from decimal import Decimal
import os
from pathlib import Path
import re
import secrets
import stat
import sys
from typing import Optional

import t962

SLOTS = 8
MAX_STEPS = 8
MIN_POINTS, MAX_POINTS = 2, 48
NAME_LIMIT = 18
TEMP_MIN, TEMP_MAX = 30, 260
SECONDS_MIN, SECONDS_MAX = 5, 600
CURVE_SECONDS = 10
START_C = 25.0  # What a ramp starts from when the oven's own temperature is not known.

BUILTIN_NAMES = ("SN63PB37", "SN63PB37 RAMP", "SAC305", "LOWTEMP SNBI", "SAC305 RAMP")
BUILTIN_MELTING = (183, 183, 217, 138, 217)
MELTING_CHOICES = (138, 183, 217)  # What the editor offers. A file may bring another value of its own.


def melting_from_peak(peak):
    """The melting point the firmware uses for a custom slot."""
    return 217 if peak >= 230 else 183 if peak >= 190 else 138


@dataclass
class Profile:
    name: str = ""
    kind: str = "steps"                        # "steps" or "curve"
    rows: list = field(default_factory=list)   # Text as typed: [C, seconds] for steps, [C] for a curve.
    melting: Optional[int] = None              # Chosen, or the profile's own. None: guessed from the peak.
    # The oven stores no melting point; it only draws the graph's line and the time above it.

    def copy(self):
        return copy.deepcopy(self)

    def to_dict(self):
        return asdict(self)

    @classmethod
    def from_dict(cls, data):
        return cls(str(data["name"]), "curve" if data["kind"] == "curve" else "steps",
                   [[str(cell) for cell in row] for row in data["rows"]],
                   None if data.get("melting") is None else int(data["melting"]))


def blank_steps(name="NEW PROFILE"):
    return Profile(name, "steps", [["150.0", "90"]])


# What is wrong with a value, in words to show at the field; None when the oven takes it.

def name_problem(text):
    if not 1 <= len(text) <= NAME_LIMIT or any(not " " <= c <= "~" for c in text):
        return f"Name: 1 to {NAME_LIMIT} plain characters (no accents or symbols outside ASCII)."
    return None


def temp_problem(text):
    if not re.fullmatch(r"[0-9]{1,4}(\.[0-9])?", text) or not TEMP_MIN <= Decimal(text) <= TEMP_MAX:
        return f"Temp: {TEMP_MIN}.0 to {TEMP_MAX}.0 C, at most one decimal."
    return None


def seconds_problem(text):
    if not re.fullmatch(r"[0-9]{1,4}", text) or not SECONDS_MIN <= int(text) <= SECONDS_MAX:
        return f"Seconds: a whole number from {SECONDS_MIN} to {SECONDS_MAX}."
    return None


def point_problem(text):
    if not re.fullmatch(r"[0-9]{1,4}", text) or not 1 <= int(text) <= TEMP_MAX:
        return f"Curve points are whole degrees from 1 to {TEMP_MAX} C."
    return None


def row_problems(kind, row):
    if kind == "curve":
        return [point_problem(row[0])]
    return [temp_problem(row[0]), seconds_problem(row[1])]


def problems(profile):
    found = [name_problem(profile.name)]
    if profile.kind == "curve":
        if not MIN_POINTS <= len(profile.rows) <= MAX_POINTS:
            found.append(f"A curve has {MIN_POINTS} to {MAX_POINTS} points.")
    elif not 1 <= len(profile.rows) <= MAX_STEPS:
        found.append(f"A profile has 1 to {MAX_STEPS} steps.")
    for number, row in enumerate(profile.rows, 1):
        what = "Point" if profile.kind == "curve" else "Step"
        found.extend(f"{what} {number}. {problem}" for problem in row_problems(profile.kind, row) if problem)
    return [problem for problem in found if problem]


def import_line(profile, slot):
    if profile.kind == "curve":
        payload = ",".join(str(int(row[0])) for row in profile.rows)
        return f"import profile {slot} {payload}".encode("ascii")
    payload = ",".join(f"{Decimal(temp):.1f}/{int(seconds)}" for temp, seconds in profile.rows)
    return f"import steps {slot} {payload}".encode("ascii")


def serial_lines(profile, slot):
    """The lines that put a valid profile into a slot: its values, then its name."""
    found = problems(profile)
    if found:
        raise t962.InputError(found[0])
    lines = [import_line(profile, slot), b"name profile %d %s" % (slot, profile.name.encode("ascii"))]
    if any(t962.profile_line(line) is None for line in lines):
        raise t962.InputError("the oven would not take this profile")
    return lines


def same(first, second):
    """Whether two profiles put the same thing in a slot."""
    if first is None or second is None:
        return first is second
    if (first.name, first.kind, len(first.rows)) != (second.name, second.kind, len(second.rows)):
        return False
    try:
        return all(Decimal(a) == Decimal(b) for x, y in zip(first.rows, second.rows) for a, b in zip(x, y))
    except ArithmeticError:
        return first.rows == second.rows


def from_lines(data_line, name_line=None, name=""):
    """A profile from checked "import" and "name profile" lines."""
    match = t962.profile_line(data_line)
    kind, _, payload = match.groups()
    items = payload.decode("ascii").split(",")
    if name_line is not None:
        name = t962.profile_line(name_line).group(3).decode("ascii")
    if kind == b"import profile":
        values = [int(item) for item in items]
        while values[-1] == 0:
            values.pop()
        return Profile(name, "curve", [[str(value)] for value in values])
    rows = []
    for item in items:
        temp, seconds = item.split("/")
        rows.append([f"{Decimal(temp):.1f}", str(int(seconds))])
    return Profile(name, "steps", rows)


def from_backup(reply):
    """The eight slots from the lines of a checked "backup" reply."""
    return {slot: from_lines(reply[2 * slot - 2], reply[2 * slot - 1]) for slot in range(1, SLOTS + 1)}


def from_dump(reply):
    """A profile from the lines of a "dump profile" reply."""
    name, profile = None, None
    for line in reply:
        text = line.decode("ascii", errors="replace")
        heading = re.fullmatch(r"# profile (.*) (STEPS|CURVE)", text)
        if heading:
            name = heading.group(1)
            profile = Profile(name, heading.group(2).lower())
            continue
        if profile is None:
            continue
        step = re.fullmatch(r"# step [0-9]+ ([0-9.]+) C ([0-9]+) s", text)
        point = re.fullmatch(r"# point [0-9]+ s ([0-9]+) C", text)
        if step and profile.kind == "steps":
            profile.rows.append([step.group(1), step.group(2)])
        elif point and profile.kind == "curve":
            profile.rows.append([point.group(1)])
    if profile is None or not profile.rows:
        raise t962.OvenError("the oven sent no profile to show")
    return profile


def _number(text):
    try:
        value = float(text)
    except ValueError:
        return None
    return value if 0 <= value < 10000 else None


def vertices(profile):
    """The set temperature as the oven runs it from 25 C: (seconds, C). Rows that do not parse are left out."""
    points = [(0.0, START_C)]
    if profile is None:
        return points
    if profile.kind == "curve":
        # The oven starts from its own temperature and heads for point 2: point 1 is not a target.
        for index, row in enumerate(profile.rows[1:], 1):
            value = _number(row[0])
            if value is not None:
                points.append((float(index * CURVE_SECONDS), value))
        return points
    elapsed = 0.0
    for temp, seconds in profile.rows:
        value, duration = _number(temp), _number(seconds)
        if value is not None and duration is not None:
            elapsed += duration
            points.append((elapsed, value))
    return points


def stats(profile, melting=None):
    points = vertices(profile)
    rise = fall = above = 0.0
    for (start, low), (end, high) in zip(points, points[1:]):
        length = end - start
        if length <= 0:
            continue
        slope = (high - low) / length
        rise, fall = max(rise, slope), min(fall, slope)
        if melting is not None:
            if low >= melting and high >= melting:
                above += length
            elif low >= melting or high >= melting:
                above += length * (max(low, high) - melting) / abs(high - low)
    peak = max(value for _, value in points[1:]) if len(points) > 1 else 0.0
    return {"total": points[-1][0], "peak": peak, "rise": rise, "fall": -fall, "above": above}


def melting_line(profile, builtin=None):
    """(melting point, where it comes from)."""
    if builtin is not None:
        return BUILTIN_MELTING[builtin], "built-in"
    if profile is None:
        return None, ""
    if profile.melting is not None:
        return profile.melting, "as chosen"
    peak = stats(profile)["peak"]
    return (melting_from_peak(peak), "from the peak") if peak else (None, "")


# Files

def write_file(path, text):
    """Replace a file whole, or leave it as it was. A file that was there keeps its permissions; a new one gets the
    usual ones for this user."""
    destination = Path(path)
    temporary = destination.parent / f".t962-{secrets.token_hex(8)}.tmp"
    created = False
    try:
        # Made with 0666 less the umask, as any new file is: tempfile's private 0600 would stay on the result.
        descriptor = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_BINARY", 0), 0o666)
        created = True
        with os.fdopen(descriptor, "wb") as target:
            target.write(text.encode("utf-8", errors="surrogateescape"))
        # On Windows the only permission is "read-only", and a temporary file marked so could not be removed again.
        if sys.platform != "win32":
            with suppress(FileNotFoundError):
                os.chmod(temporary, stat.S_IMODE(os.stat(destination).st_mode))
        t962.replace_file(temporary, destination)
    finally:
        if created:
            with suppress(OSError):  # Already in place, or not removable: the error that matters is the one before.
                temporary.unlink()


KEY_VALUE = re.compile(r"\s*#\s*([A-Za-z ]+?)\s*:\s*(.*?)\s*")


def text_lines(path):
    """A file's lines: UTF-8 with or without a byte order mark, any line ending."""
    return Path(path).read_bytes().decode("utf-8-sig", errors="replace").splitlines()


def comments(path, lines=None):
    """The "# key: value" lines of a file."""
    found = []
    for line in text_lines(path) if lines is None else lines:
        match = KEY_VALUE.fullmatch(line)
        if match:
            found.append((match.group(1).lower(), match.group(2)))
    return found


def _melting(text):
    if re.fullmatch(r"[0-9]{2,3}", text or "") and 1 <= int(text) <= TEMP_MAX:
        return int(text)
    return None


def _name_from(text):
    plain = "".join(c for c in text if " " <= c <= "~")[:NAME_LIMIT].strip()
    return plain or "IMPORTED"


def holds_one(commands):
    """Whether a profile file's lines are one profile and no more: at most one import and one name."""
    return len(commands) <= 2 and sum(line.startswith(b"import ") for _, line in commands) == 1


def kept_comments(path):
    """The comment lines of a file that holds one profile, to be written back with it. None for a file that holds
    more: saving one profile over it would lose the others."""
    if not holds_one(t962.read_profile_file(path, None)):
        return None
    text = Path(path).read_bytes().decode("utf-8-sig", errors="surrogateescape")  # Any bytes go back as they were.
    return [line for line in re.split("\r\n|\r|\n", text) if line.lstrip(" \t").startswith("#")]


def to_text(profile, kept=None):
    """The format `t962.py send` takes. `kept` are the comment lines of the file it came from."""
    found = problems(profile)
    if found:
        raise t962.InputError(found[0])
    head = ["# T-962 V2 profile"] if kept is None else list(kept)
    if profile.melting is not None:
        line = f"# melting: {profile.melting}"
        matches = [KEY_VALUE.fullmatch(old) for old in head]
        here = [n for n, match in enumerate(matches) if match and match.group(1).lower() == "melting"]
        for number in here:
            head[number] = line
        if not here:
            head.append(line)
    return "".join(f"{line}\n" for line in head) + "".join(
        line.decode("ascii") + "\n" for line in serial_lines(profile, 1))


def load_text(path, slot=None):
    """(profile, note) from a file of import and name lines. With several profiles, the one for this slot."""
    commands = t962.read_profile_file(path, None)
    imports, names = {}, {}
    for _, line in commands:
        kind, number, _ = t962.profile_line(line).groups()
        (names if kind == b"name profile" else imports)[int(number)] = line
    note = ""
    if len(imports) == 1:
        chosen = next(iter(imports))
    elif slot in imports:
        chosen = slot
        note = f"The file holds {len(imports)} profiles; took the one for slot {slot}."
    else:
        raise t962.InputError(f"{path}: holds {len(imports)} profiles and none for this slot")
    name_line = names.get(chosen)
    if name_line is None and len(imports) == 1 and len(names) == 1:
        name_line = next(iter(names.values()))
    meta = dict(comments(path))
    profile = from_lines(imports[chosen], name_line, _name_from(meta.get("title", Path(path).stem)))
    profile.melting = _melting(meta.get("melting"))
    return profile, note


def to_csv(profile):
    """seconds,C: a curve's points, or the start and then the end of every step."""
    found = problems(profile)
    if found:
        raise t962.InputError(found[0])
    lines = [f"# name: {profile.name}", f"# kind: {profile.kind}"]
    if profile.melting is not None:
        lines.append(f"# melting: {profile.melting}")
    lines.append("seconds,C")
    if profile.kind == "curve":
        lines.extend(f"{index * CURVE_SECONDS},{int(row[0])}" for index, row in enumerate(profile.rows))
    else:
        lines.append(f"0,{START_C:.1f}")
        elapsed = 0
        for temp, seconds in profile.rows:
            elapsed += int(seconds)
            lines.append(f"{elapsed},{Decimal(temp):.1f}")
    return "\n".join(lines) + "\n"


def _resample(path, rows):
    """A curve through arbitrary (seconds, C) rows: a whole-degree point every 10 s."""
    if rows[0][0] > 0:
        rows = [(Decimal(0), Decimal(int(START_C)))] + rows
    end = rows[-1][0]
    count = int((end + CURVE_SECONDS / Decimal(2)) // CURVE_SECONDS) + 1
    if count > MAX_POINTS:
        raise t962.InputError(f"{path}: {end} s is too long for a curve ({(MAX_POINTS - 1) * CURVE_SECONDS} s); "
                              "with 8 rows or fewer it would be read as steps")
    points, index = [], 0
    for number in range(count):
        at = min(Decimal(number * CURVE_SECONDS), end)
        while index + 2 < len(rows) and rows[index + 1][0] <= at:
            index += 1
        (start, low), (stop, high) = rows[index], rows[index + 1]
        value = low + (high - low) * (at - start) / (stop - start)
        points.append([str(int(value + Decimal("0.5")))])
    return points


def _without_padding(lines):
    """A spreadsheet that saves a CSV again (Excel does) pads each comment line with commas to the width of the table.
    Such a file has them on its "# kind:" line or on every comment line; a file written here does not."""
    notes = [line for line in lines if line.startswith("#")]
    padded = notes and (all(line.endswith(",") for line in notes) or
                        any(line.startswith("# kind:") and line.endswith(",") for line in notes))
    return [line.rstrip(",") if padded and line.startswith("#") else line for line in lines]


def load_csv(path):
    """(profile, note) from seconds,C rows."""
    path = Path(path)
    rows, name = [], None
    lines = _without_padding(text_lines(path))
    for number, line in enumerate(lines, 1):
        if line.startswith("# name: "):
            name = line[len("# name: "):]  # As written: a name may begin or end with spaces.
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        match = re.fullmatch(r"([0-9]+(?:\.[0-9]*)?)\s*,\s*([0-9]+(?:\.[0-9]*)?)\s*,?", line)
        if not match:
            if not rows and not line[0].isdigit():
                continue  # The column titles.
            raise t962.InputError(f"{path}, line {number}: expected seconds,C")
        at, temp = Decimal(match.group(1)), Decimal(match.group(2))
        if rows and at <= rows[-1][0]:
            raise t962.InputError(f"{path}, line {number}: the seconds must go up")
        rows.append((at, temp))
    if not rows:
        raise t962.InputError(f"{path}: no seconds,C rows")
    meta = dict(comments(path, lines))
    kind, note = meta.get("kind"), ""
    regular = all(at == index * CURVE_SECONDS for index, (at, _) in enumerate(rows))
    whole = all(temp == int(temp) for _, temp in rows)
    steps = rows[1:] if rows[0][0] == 0 else rows
    if kind == "curve" or (kind is None and regular and whole and len(steps) > MAX_STEPS):
        if not regular or not whole:
            raise t962.InputError(f"{path}: a curve has a whole-degree point at 0, 10, 20 ... seconds")
        result = [[str(int(temp))] for _, temp in rows]
        kind = "curve"
    elif kind == "steps" or len(steps) <= MAX_STEPS:
        result, before = [], Decimal(0)
        for at, temp in steps:
            length = at - before
            if length != int(length):
                raise t962.InputError(f"{path}: a step lasts a whole number of seconds")
            result.append([f"{temp:.1f}" if temp * 10 == int(temp * 10) else str(temp), str(int(length))])
            before = at
        kind = "steps"
    else:
        result, kind = _resample(path, rows), "curve"
        note = "Too many rows for steps: made a curve with a point every 10 s."
    if name is None or name_problem(name):
        name = _name_from(meta.get("name", path.stem))
    profile = Profile(name, kind, result, _melting(meta.get("melting")))
    found = problems(profile)
    if found:
        raise t962.InputError(f"{path}: {found[0]}")
    return profile, note


def load_file(path, slot=None):
    return load_csv(path) if Path(path).suffix.lower() == ".csv" else load_text(path, slot)


def export_text(path, profile, kept=None):
    return to_csv(profile) if Path(path).suffix.lower() == ".csv" else to_text(profile, kept)


# The library

@dataclass
class Entry:
    path: Path
    title: str = ""
    source: str = ""
    melting: Optional[int] = None
    sheet_peak: str = ""
    our_peak: str = ""
    status: str = ""
    notes: list = field(default_factory=list)
    profile: Optional[Profile] = None
    error: str = ""


def library_entry(path):
    entry = Entry(Path(path), title=Path(path).stem)
    try:
        for key, value in comments(path):
            if key == "title":
                entry.title = value
            elif key == "source":
                entry.source = f"{entry.source}; {value}" if entry.source else value
            elif key == "melting":
                entry.melting = _melting(value)
            elif key == "sheet peak":
                entry.sheet_peak = value
            elif key == "our peak":
                entry.our_peak = value
            elif key == "status":
                entry.status = value
            elif key == "note":
                entry.notes.append(value)
        if not holds_one(t962.read_profile_file(path, None)):
            raise t962.InputError(f"{path}: wants one import line and one name line")
        entry.profile = load_text(path)[0]
    except (OSError, t962.InputError) as exc:
        entry.error = str(exc)
    return entry


def load_library(folder):
    return [library_entry(path) for path in sorted(Path(folder).glob("*.txt"))]


# The settings and the heater model, in the oven's own units.

SETTINGS = (
    # id, name, decimals, lowest, highest (Src/commands.c SERIAL_SETTINGS)
    (0, "hold target C", 1, 300, 2600),
    (1, "bake minutes", 0, 0, 720),
    (2, "deadband C", 1, 5, 300),
    (3, "cool margin C", 1, 10, 500),
    (4, "fahrenheit display", 0, 0, 1),
    (5, "profile fan duty %", 0, 0, 100),
    (6, "case fan setpoint C", 1, 200, 700),
    (7, "graph temp scale extra %", 0, 0, 100),
    (8, "graph time scale extra %", 0, 0, 100),
    (9, "left offset C", 1, -200, 200),
    (10, "left gain", 3, 800, 1200),
    (11, "right offset C", 1, -200, 200),
    (12, "right gain", 3, 800, 1200),
    (13, "finish beep 0.1 s, 0 default, 201-250 tune, 251 off", 0, 0, 251),
    (14, "unified offset C", 1, -300, 300),
)
TUNING_SETTINGS = (9, 10, 11, 12, 14)  # The probes' offsets and gains, and the unified offset.
LATER_SETTINGS = (14,)  # Older firmware has no such setting, so a backup made from it has none either.


SETTINGS_IDS = tuple(row[0] for row in SETTINGS)


def setting_title(number):
    return f"setting {number} ({SETTINGS[number][1]})"

# Heater model, millionths (Src/settings.c): element lag s, probe lag s, rate C/s, loss /s, convected share.
MODEL_LOW = (12000000, 2200000, 1500000, 0, 0)
MODEL_HIGH = (45000000, 40000000, 5500000, 15000, 600000)


def setting_units(number, text):
    """The value in the oven's integer units, or None if the oven would refuse it."""
    _, _, decimals, low, high = SETTINGS[number]
    pattern = "-?" if low < 0 else ""
    pattern += r"[0-9]{1,6}" + (r"(\.[0-9]{1,%d})?" % decimals if decimals else "")
    if not re.fullmatch(pattern, text):
        return None
    value = int(Decimal(text).scaleb(decimals))
    return value if low <= value <= high else None


def model_units(text):
    """The five constants in millionths, or None if the oven would refuse them."""
    items = text.split(" ")
    if len(items) != len(MODEL_LOW) or not all(re.fullmatch(r"[0-9]{1,4}(\.[0-9]{1,6})?", item) for item in items):
        return None
    values = tuple(int(Decimal(item).scaleb(6)) for item in items)
    return values if all(lo <= v <= hi for v, lo, hi in zip(values, MODEL_LOW, MODEL_HIGH)) else None


def parse_settings(reply):
    """{id: value text} from the lines of "list settings"."""
    found = {}
    for line in reply:
        match = re.fullmatch(rb"# ([0-9]+) (.+) (-?[0-9.]+) \((-?[0-9.]+)\.\.(-?[0-9.]+)\)", line)
        if not match:
            continue
        number, name = int(match.group(1)), match.group(2).decode("ascii")
        if number >= len(SETTINGS) or SETTINGS[number][1] != name:
            raise t962.OvenError(f"this firmware's setting {number} is not one this program knows: {name}")
        found[number] = match.group(3).decode("ascii")
    if any(row[0] not in found and row[0] not in LATER_SETTINGS for row in SETTINGS):
        raise t962.OvenError(f"the oven listed {len(found)} of {len(SETTINGS)} settings")
    return found


def parse_model(reply):
    """"default", or the five constants as the oven printed them."""
    for line in reply:
        match = re.fullmatch(rb"# model element ([0-9.]+) probe ([0-9.]+) rate ([0-9.]+) loss ([0-9.]+) "
                             rb"convected ([0-9.]+) (default|stored)", line)
        if match:
            if match.group(6) == b"default":
                return "default"
            return " ".join(item.decode("ascii") for item in match.groups()[:5])
    raise t962.OvenError("the oven did not report its heater model")


# Backups

BACKUP_FIRST = "# T-962 V2 oven backup"
BACKUP_LAST = "# end of backup"


@dataclass
class Backup:
    header: dict
    settings: dict    # {id: value text}
    model: str        # "default" or five numbers
    profiles: dict    # {slot: (import line, name line)}


def format_backup(firmware, settings, model, profile_reply, when=None):
    when = when or datetime.now()
    lines = [BACKUP_FIRST, f"# firmware: {firmware}", f"# date: {when:%Y-%m-%d %H:%M:%S}",
             "# Each line is a serial command. Restore from the Machine tab.", "# settings"]
    for number, name, *_ in SETTINGS:
        if number not in settings:
            continue  # An older firmware.
        lines.append(f"# {number}: {name}")
        lines.append(f"setting {number} {settings[number]}")
    lines += ["# heater model", f"model {model}", "# custom profiles"]
    lines += [line.decode("ascii") for line in profile_reply]
    lines.append(BACKUP_LAST)
    return "\n".join(lines) + "\n"


def parse_backup(path):
    """Check a whole backup file. Nothing is returned unless every line is good and nothing is missing."""
    text = Path(path).read_bytes().decode("utf-8-sig", errors="replace")
    lines = [line[:-1] if line.endswith("\r") else line for line in text.split("\n")]
    while lines and not lines[-1]:
        lines.pop()
    if not lines or lines[0] != BACKUP_FIRST:
        raise t962.InputError(f"{path}: not an oven backup made by this program")
    if lines[-1] != BACKUP_LAST:
        raise t962.InputError(f"{path}: the file is cut short (no \"{BACKUP_LAST}\" line)")
    header, settings, model, imports, names = {}, {}, None, {}, {}
    for number, line in enumerate(lines, 1):
        def bad(why):
            return t962.InputError(f"{path}, line {number}: {why}")
        if line.startswith("#"):
            match = re.fullmatch(r"# (firmware|date): (.*)", line)
            if match:
                header[match.group(1)] = match.group(2)
            continue
        if not line:
            continue
        setting = re.fullmatch(r"setting ([0-9]{1,2}) (\S+)", line)
        heater = re.fullmatch(r"model (.+)", line)
        if setting:
            key = int(setting.group(1))
            if key >= len(SETTINGS) or key in settings:
                raise bad("unknown or repeated setting")
            if setting_units(key, setting.group(2)) is None:
                raise bad(f"the oven does not take {setting.group(2)} for {SETTINGS[key][1]}")
            settings[key] = setting.group(2)
        elif heater:
            value = heater.group(1)
            if model is not None:
                raise bad("repeated heater model")
            if value != "default" and model_units(value) is None:
                raise bad("the heater model is outside the oven's limits")
            model = value
        else:
            data = line.encode("utf-8")
            match = t962.profile_line(data)
            if not match:
                raise bad("not a line the oven would take")
            kind, slot, _ = match.groups()
            target = names if kind == b"name profile" else imports
            if int(slot) in target:
                raise bad("repeated profile line")
            target[int(slot)] = data
    missing = [f"setting {number}" for number, *_ in SETTINGS
               if number not in settings and number not in LATER_SETTINGS]
    missing += [] if model is not None else ["the heater model"]
    missing += [f"slot {slot}" for slot in range(1, SLOTS + 1) if slot not in imports or slot not in names]
    if missing:
        raise t962.InputError(f"{path}: missing {', '.join(missing[:4])}{' ...' if len(missing) > 4 else ''}")
    return Backup(header, settings, model, {slot: (imports[slot], names[slot]) for slot in imports})


def restore_commands(backup, tuning, other, profiles, oven=SETTINGS_IDS):
    """[(what it is, command)] for the chosen parts, in the order to send them. A setting the file or the oven, whose
    settings are `oven`, does not have is not sent."""
    commands = []
    for number, name, *_ in SETTINGS:
        if number in backup.settings and number in oven and (tuning if number in TUNING_SETTINGS else other):
            commands.append((f"setting {number} ({name})", f"setting {number} {backup.settings[number]}".encode()))
    if tuning:
        commands.append(("heater model", f"model {backup.model}".encode()))
    if profiles:
        for slot in range(1, SLOTS + 1):
            data, name = backup.profiles[slot]
            commands += [(f"slot {slot} profile", data), (f"slot {slot} name", name)]
    return commands


def restore_differences(backup, tuning, other, profiles, settings, model, profile_reply):
    """What the oven now holds that is not what was restored."""
    wrong = []
    for number, name, *_ in SETTINGS:
        if number in backup.settings and number in settings and (tuning if number in TUNING_SETTINGS else other):
            if setting_units(number, settings[number]) != setting_units(number, backup.settings[number]):
                wrong.append(f"setting {number} ({name}) is {settings[number]}, file has {backup.settings[number]}")
    if tuning:
        matches = model == backup.model if "default" in (model, backup.model) \
            else model_units(model) == model_units(backup.model)
        if not matches:
            wrong.append(f"the heater model is {model}, file has {backup.model}")
    if profiles:
        wanted = t962.profile_values(line for pair in backup.profiles.values() for line in pair)
        actual = t962.profile_values(profile_reply)
        for (slot, name), value in sorted(wanted.items()):
            if actual.get((slot, name)) != value:
                wrong.append(f"slot {slot} {'name' if name else 'profile'} differs from the file")
    return wrong


def restore_left_alone(backup, tuning, other, settings):
    """What could not be restored because the file or the oven, which listed `settings`, lacks the setting."""
    said = []
    for number in LATER_SETTINGS:
        if not (tuning if number in TUNING_SETTINGS else other):
            continue
        if number not in settings and number in backup.settings:
            said.append(f"This firmware has no {setting_title(number)}: the file's {backup.settings[number]} was not sent.")
        elif number in settings and number not in backup.settings:
            said.append(f"The file has no {setting_title(number)}: the oven's {settings[number]} was left as it is.")
    return said


def backup_left_out(settings):
    """What a backup of an oven that listed `settings` does not hold."""
    return [f"This firmware has no {setting_title(number)}, so it is not in the file."
            for number in LATER_SETTINGS if number not in settings]


# The oven's refusals in plain words.

REFUSALS = {
    "running": "the oven is running; stop the run or let it finish",
    "editing": "a value is being edited on the oven itself; finish or leave that edit there",
    "not saved": "the oven did not save it (a stop is showing on the oven, or its memory write failed)",
    "too hot": "a side is 40 C or hotter",
    "stopped": "a stop got in first",
    "damaged line": "the command was damaged on the way; try again",
    "invalid setting": "the oven rejected the value",
    "invalid model": "the oven rejected the heater model values",
    "invalid slot data": "the oven rejected the profile",
    "invalid left probe": "the left probe has no valid reading",
    "invalid right probe": "the right probe has no valid reading",
    "invalid cold junction": "the cold junction sensor has no valid reading",
    "cold junction too hot": "the controller board is too warm",
    "first line": "the oven wants one more line first; try again",
    "unknown command": "this firmware does not know the command",
}


def plain_refusal(reply):
    """"# error: running" as words a person can act on."""
    text = reply[len("# error: "):] if reply.startswith("# error: ") else reply
    if text.startswith("stop "):
        return f"the oven shows a stop ({text[5:]}); acknowledge it with OK on the oven"
    return REFUSALS.get(text, text)
