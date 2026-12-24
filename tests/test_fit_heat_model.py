#!/usr/bin/env python3
"""tools/fit_heat_model.py on logs made from a known oven: it finds the constants again and prints the command.

    test_fit_heat_model.py build/host/hold_log
"""

from concurrent.futures import ProcessPoolExecutor
import io
from pathlib import Path
import random
import re
import subprocess
import sys
import tempfile
from contextlib import redirect_stderr, redirect_stdout

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import fit_heat_model  # noqa: E402

# Element lag, probe lag, heat rate, loss, convected share: not the built-in ones.
OVEN = (32.0, 7.0, 2.0, 0.004, 0.25)


def write_log(path, script, seed, stamped):
    """A log as the oven writes it: script is [(seconds, heat on share, fan on)]. The right side heats 1.2 times
    as fast as the left and reads 11.2 C high; the left input reads nothing for its first 1.8 C of rise."""
    element_tau, probe_tau, rate, loss, convected = OVEN
    noise = random.Random(seed)
    cold = 0.27
    full = (1 - cold ** 4) * (1 - convected) + convected * (1 - cold)
    element, chamber, probe, shown = cold, [0.0, 0.0], [0.0, 0.0], [0.0, 0.0]
    share, lag = (2 / 2.2, 2.4 / 2.2), (probe_tau * 1.15, probe_tau * 0.87)
    lines, second, credit = ["# left 25.0 right 36.2\n", "# ok\n"], 0, 0.0
    for duration, power, fan in script:
        for _ in range(duration):
            credit += power
            heat = credit >= 1.0 - 1e-9
            credit -= heat
            left = 22.6 + max(shown[0] - 1.8, 0.0) + noise.uniform(-0.05, 0.05)
            right = 33.8 + shown[1] + noise.uniform(-0.05, 0.05)
            # The clock restarts where the first heat does, as it does when a run starts.
            clock = second if second < 15 else second - 15
            row = (f"{clock}.0,{left:.1f},{right:.1f},0.0,0.0,0,{(left + right) / 2:.1f},{255 if heat else 0},"
                   f"{255 if fan else 0},22.6,BAKE\n")
            lines.append(f"{1798000000 + second}.1 {row}" if stamped else row)
            for _ in range(4):
                output = ((element ** 4 - cold ** 4) * (1 - convected) + convected * (element - cold)) / full
                element = max(element + 0.25 * ((1.0 if heat else 0.0) - output) / element_tau, cold)
                for side in (0, 1):
                    lost = loss + (0.02 if fan else 0.0)
                    chamber[side] += 0.25 * (rate * share[side] * output - lost * chamber[side])
                    probe[side] += 0.25 * (chamber[side] - probe[side]) / lag[side]
                    shown[side] += 0.125 * (probe[side] - shown[side])
            second += 1
    path.write_text("".join(lines))


def run(*args):
    out, err = io.StringIO(), io.StringIO()
    with redirect_stdout(out), redirect_stderr(err):
        status = fit_heat_model.main([str(a) for a in args])
    return status, out.getvalue(), err.getvalue()


# Ovens whose pulsed holds are far off if the rows are taken as they stand: probe lag 1.5 s for 4 in the first,
# element lag 35 s for 26 in the second.
PULSED = ((20.0, 4.0, 2.6, 0.002, 0.5), (26.0, 10.0, 2.3, 0.004, 0.4))


def pulsed_hold(job):
    """The host-built firmware's own log of a hold on this oven, fitted."""
    program, oven, path = job
    with open(path, "w", encoding="ascii") as log:
        subprocess.run([program, *map(str, oven)], stdout=log, check=True)
    return run("--left-dead", "0", path)


def check_pulsed_holds(program, folder):
    jobs = [(program, oven, folder / f"hold{i}.csv") for i, oven in enumerate(PULSED)]
    with ProcessPoolExecutor() as pool:
        for oven, (status, out, err) in zip(PULSED, pool.map(pulsed_hold, jobs)):
            assert status == 0 and not err, (status, err)
            command = re.search(r"^model (\S+) (\S+) (\S+) (\S+) (\S+)$", out, re.MULTILINE)
            found = [float(value) for value in command.groups()]
            for value, true, slack in zip(found, oven, (6.0, 2.0, 0.2, 0.0015, 0.2)):
                assert abs(value - true) <= slack, (found, oven, out)
            error = float(re.search(r"both sides: rms error ([0-9.]+) C", out).group(1))
            switched = re.search(r"the heater switched (\d+) times", out)
            assert error < 0.3 and switched and int(switched.group(1)) > 50, out
    print("PASS fit tool finds the oven behind the firmware's own log of a pulsed hold")


def main(argv):
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        # A cold start at full power and its coast, a long hold, then the fan: enough to separate them.
        first = folder / "first.csv"
        write_log(first, [(15, 0, False), (70, 1, False), (90, 0, False), (400, 0.3, False), (60, 0, True)], 1, True)
        second = folder / "second.csv"
        write_log(second, [(15, 0, False), (45, 1, False), (300, 0, False)], 2, False)
        status, out, err = run(first, second)
        assert status == 0 and not err, (status, err)
        command = re.search(r"^model (\S+) (\S+) (\S+) (\S+) (\S+)$", out, re.MULTILINE)
        assert command, out
        found = [float(value) for value in command.groups()]
        for value, true, slack, low, high in zip(found, OVEN, (6.0, 2.0, 0.2, 0.0015, 0.2), fit_heat_model.LOW,
                                                 fit_heat_model.HIGH):
            assert abs(value - true) <= slack and low <= value <= high, (found, OVEN, out)
        error = float(re.search(r"one-chamber model on the average: rms error ([0-9.]+) C", out).group(1))
        fan = float(re.search(r"fan loss /s +([0-9.]+)", out).group(1))
        assert error < 0.3 and abs(fan - 0.02) < 0.006, out
        assert "rest left 22.6 right 33.8" in out and "element lag s" in out, out
        print("PASS fit tool finds a known oven's constants from two logs and prints the command")

        check_pulsed_holds(argv[1], folder)

        nothing = folder / "idle.csv"
        write_log(nothing, [(60, 0, False)], 3, True)
        status, out, err = run(nothing)
        assert status == 1 and "heater never ran" in err and "model " not in out, (status, out, err)
        status, out, err = run(folder / "missing.csv")
        assert status == 1 and "missing.csv" in err, (status, err)
        print("PASS fit tool refuses a log it cannot use")

    # It only reads and prints: no serial port is ever opened.
    assert "serial" not in sys.modules and "termios" not in sys.modules
    print("PASS fit tool has no serial port")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
