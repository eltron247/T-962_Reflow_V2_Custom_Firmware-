#!/usr/bin/env python3
"""Fit the heater model's constants to serial logs and print the command that loads them.

It reads files and prints. It never opens a serial port and never changes a file.

A log is what tools/t962.py wrote, or the same lines each behind a host time stamp: the CSV rows
Time,Temp0,Temp1,Temp2,Temp3,Set,Actual,Heat,Fan,ColdJ,Mode, one a second. "#" lines are skipped. A log has to
begin with the oven cold and unheated. Each side is fitted as its rise from its own reading at rest, so the two
probes' offsets do not matter. The log has to be taken with the unified offset at 0 (setting 14): with another value
its temperatures are the board's, not the sensors'.

The model has no slow wall mass, so it cools far faster than the oven does once the fan has run. The five
constants are fitted to the rows where the fan has not run since the last heat, and the fan's loss only to the
first minute of each time it runs.

A row says whether the heater was on at that moment, not for how much of the second. Where two rows differ, the
time of the switch between them is fitted along with the constants. Taking the rows as they stand instead puts
the fit of a hold, which switches hundreds of times, far off.
"""

import argparse
import re
import sys

import numpy as np
from scipy.optimize import least_squares
from scipy.signal import lfilter

DT = 0.25               # The firmware's control cycle.
FILTER = 0.125          # sensors.c moves 1/8 of the way each cycle.
ELEMENT_COLD = 0.27     # As in Src/heat_model.c.
FAN_LOSS_IN_FIRMWARE = 0.008
# The five constants the firmware stores, with the ranges it accepts (Src/settings.c).
NAMES = ("element lag s", "probe lag s", "heat rate C/s", "loss /s", "convected share")
LOW = (12.0, 2.2, 1.5, 0.0, 0.0)
HIGH = (45.0, 40.0, 5.5, 0.015, 0.6)
BUILT_IN = (25.0, 10.482, 2.4577, 0.0015, 0.5)
# Two fits whose errors differ by no more than this explain the data about equally well.
TOLERANCE_SHARE, TOLERANCE_C = 0.10, 0.05
FAN_SCORED_S = 60.0     # Fan rows this long after it starts say how fast it cools; later, the walls do.
TAIL_S = 600.0          # Rows this long after the last heat add only the slow loss, and cost time.
# A switch falls anywhere in its second, so over a run of this many switches the heat given stays close to what the
# rows count. Without that the fit can move the average power, and with it the loss, as it pleases.
BLOCK_SWITCHES = 20
READING_NOISE_C = 0.1   # What one reading is worth, to weigh that against.

ROW = re.compile(r"^(?:(\d+\.\d+) )?(\d+\.\d,(?:-?\d+\.\d,){4}-?\d+,-?\d+\.\d,\d+,\d+,-?\d+\.\d,"
                 r"(?:STANDBY|BAKE|REFLOW))\s*$")


class LogError(Exception):
    pass


class Log:
    """One log on the model's time grid."""

    def __init__(self, path, left_dead):
        rows, clock, previous = [], 0.0, None
        with open(path, encoding="ascii", errors="replace") as source:
            for line in source:
                match = ROW.match(line)
                if not match:
                    continue
                stamp, fields = match.group(1), match.group(2).split(",")
                time = float(fields[0])
                stamp = float(stamp) if stamp else None
                if previous is not None:
                    step = time - previous[0]
                    if not 0.0 < step <= 5.0:  # A run restarted the oven's clock, or rows are missing.
                        step = stamp - previous[1] if stamp and previous[1] else 1.0
                    clock += max(step, DT)
                previous = (time, stamp)
                left, right = float(fields[1]), float(fields[2])
                if left <= 0.0 or right <= 0.0:  # An unreadable probe.
                    continue
                rows.append((clock, left, right, int(fields[7]) / 255.0, 1.0 if int(fields[8]) else 0.0))
        if not rows:
            raise LogError(f"{path}: no log rows")
        time, left, right, heat, fan = (np.array(column) for column in zip(*rows))
        heated = np.flatnonzero(heat > 0.0)
        if not heated.size:
            raise LogError(f"{path}: the heater never ran")
        first = heated[0]
        if first < 5:
            raise LogError(f"{path}: needs at least 5 rows at rest before the first heat")
        rest = slice(max(0, first - 30), first)
        self.rest = (float(np.median(left[rest])), float(np.median(right[rest])))
        self.warm = max(np.ptp(left[rest]), np.ptp(right[rest])) > 0.5
        last = np.flatnonzero(heat > 0.0)[-1]
        keep = time <= time[last] + TAIL_S
        time, left, right, heat, fan = (column[keep] for column in (time, left, right, heat, fan))
        self.path, self.rows, self.dead = path, len(time), left_dead
        steps = int(time[-1] / DT) + 1
        held = np.clip(np.searchsorted(time, np.arange(steps) * DT, side="right") - 1, 0, len(time) - 1)
        self.heat, self.fan = heat[held], fan[held]
        self.sampled = self.heat
        # Where the heater switched between two rows a second apart: first grid cell, cells, and whether on.
        switches = []
        for i in np.flatnonzero((heat[:-1] > 0.5) != (heat[1:] > 0.5)):
            cells = np.flatnonzero(held == i)
            if cells.size and time[i + 1] - time[i] < 1.5:
                switches.append((int(cells[0]), int(cells.size), bool(heat[i + 1] > 0.5)))
        self.switches = switches
        self.at = np.minimum((time / DT + 0.5).astype(int), steps - 1)
        self.measured = (left - self.rest[0], right - self.rest[1])
        # Rows that score the five constants, and rows that score the fan's loss.
        self.still = np.ones(len(time), bool)
        self.fanned = np.zeros(len(time), bool)
        fan_since = None
        for i in range(len(time)):
            if heat[i] > 0.0:
                fan_since = None
            elif fan[i] > 0.0 and fan_since is None:
                fan_since = time[i]
            if fan_since is not None:
                self.still[i] = False
                self.fanned[i] = fan[i] > 0.0 and time[i] - fan_since <= FAN_SCORED_S
        self.has_fan = bool(fan.any())

    def place(self, shares):
        """Sets each switch within its second: shares is the part of that second with the heater on."""
        heat = self.sampled.copy()
        for (first, cells, rising), share in zip(self.switches, shares):
            cell = np.arange(cells)
            heat[first:first + cells] = np.clip(cell + 1 - cells * (1.0 - share) if rising
                                                else cells * share - cell, 0.0, 1.0)
        self.heat = heat

    def switch_slopes(self, element_tau, convected, share):
        """How the element's output at each step changes with each switch's share."""
        cold4 = ELEMENT_COLD ** 4
        per_full = 1.0 / ((1.0 - cold4) * (1.0 - convected) + convected * (1.0 - ELEMENT_COLD))
        x = np.empty(len(self.heat))
        self.output(element_tau, convected, x)
        slope = (4.0 * (1.0 - convected) * x ** 3 + convected) * per_full
        rate = DT / element_tau
        added = {}
        for n, ((first, cells, rising), s) in enumerate(zip(self.switches, share)):
            edge = cells * (1.0 - s) if rising else cells * s
            added.setdefault(first + min(int(edge), cells - 1), []).append((n, rate * cells))
        state, slopes = np.zeros(len(self.switches)), np.empty((len(x), len(self.switches)))
        for i in range(len(x)):
            slopes[i] = slope[i] * state
            state *= 1.0 - rate * slope[i]
            for n, amount in added.get(i, ()):
                state[n] += amount
        return slopes

    def output(self, element_tau, convected, states=None):
        """The element's output, as a share of full, at each step."""
        cold4 = ELEMENT_COLD ** 4
        per_full = 1.0 / ((1.0 - cold4) * (1.0 - convected) + convected * (1.0 - ELEMENT_COLD))
        radiated, linear = (1.0 - convected) * per_full, convected * per_full
        offset = (cold4 * (1.0 - convected) + convected * ELEMENT_COLD) * per_full
        rate, x = DT / element_tau, ELEMENT_COLD
        out = [0.0] * len(self.heat)
        for i, power in enumerate(self.heat.tolist()):
            square = x * x
            q = square * square * radiated + linear * x - offset
            out[i] = q
            if states is not None:
                states[i] = x
            x += rate * (power - q)
            if x < ELEMENT_COLD:
                x = ELEMENT_COLD
        return np.array(out)

    def reading(self, output, rate, probe_tau, loss, fan_loss):
        """The reading's rise for one side, without the left input's dead zone."""
        """With output a column for each switch, the same of the reading's slopes."""
        loses = loss + fan_loss * self.fan
        if self.has_fan:
            chamber, rise = 0.0, np.empty(output.shape)
            for i, out in enumerate(loses.tolist()):
                chamber = chamber + DT * (rate * output[i] - out * chamber)
                rise[i] = chamber
        else:
            rise = lfilter([DT * rate], [1.0, -(1.0 - DT * loss)], output, axis=0)
        lag = DT / probe_tau
        probe = lfilter([lag], [1.0, -(1.0 - lag)], rise, axis=0)
        shown = lfilter([FILTER], [1.0, -(1.0 - FILTER)], probe, axis=0)
        # The firmware predicts a cycle and then corrects; a row shows the state after its cycle.
        return shown[self.at]

    def sides(self, p):
        element_tau, convected, loss, fan_loss, rate_l, tau_l, rate_r, tau_r = p
        output = self.output(element_tau, convected)
        return (self.reading(output, rate_l, tau_l, loss, fan_loss),
                self.reading(output, rate_r, tau_r, loss, fan_loss))


# Parameters of the two-sided fit: element lag, convected, loss, fan loss, then rate and probe lag per side.
START = np.array([25.0, 0.3, 0.003, FAN_LOSS_IN_FIRMWARE, 2.2, 10.0, 2.8, 8.0])
BOUNDS = (np.array([12.0, 0.0, 0.0, 0.0, 0.8, 1.0, 0.8, 1.0]),
          np.array([45.0, 0.6, 0.015, 0.1, 8.0, 60.0, 8.0, 60.0]))


def side_errors(logs, p, fanned=False):
    errors = []
    for log in logs:
        left, right = log.sides(p)
        use = log.fanned if fanned else log.still
        errors.append((np.maximum(left - log.dead, 0.0) - np.maximum(log.measured[0], 0.0))[use])
        errors.append((right - log.measured[1])[use])
    return np.concatenate(errors)


def fit_sides(logs, start, fixed):
    """Least squares over the parameters not named in fixed (index: value)."""
    free = [i for i in range(len(start)) if i not in fixed]
    base = start.copy()
    for index, value in fixed.items():
        base[index] = value

    def full(x):
        p = base.copy()
        p[free] = x
        return p

    low, high = BOUNDS[0][free], BOUNDS[1][free]
    result = least_squares(lambda x: side_errors(logs, full(x)), np.clip(base[free], low, high),
                           bounds=(low, high), x_scale=(high - low) / 10.0, xtol=1e-4, ftol=1e-4)
    return full(result.x), float(np.sqrt(np.mean(result.fun ** 2)))


def fit_switches(logs, start, fixed):
    """Fits the time of every switch with the constants not named in fixed, and leaves the logs' heat so set."""
    free = [i for i in range(len(start)) if i not in fixed]
    base = start.copy()
    for index, value in fixed.items():
        base[index] = value
    ends = np.cumsum([len(free)] + [len(log.switches) for log in logs])
    # One row for each block of switches: (heat on added by its switches) over its standard deviation.
    blocks, expected = [], []
    for log, first, end in zip(logs, ends, ends[1:]):
        for at in range(first, end, BLOCK_SWITCHES):
            count = min(BLOCK_SWITCHES, end - at)
            row = np.zeros(ends[-1])
            row[at:at + count] = READING_NOISE_C / np.sqrt(count / 12.0)
            blocks.append(row)
            falling = sum(not rising for _, _, rising in log.switches[at - first:at - first + count])
            expected.append(falling * READING_NOISE_C / np.sqrt(count / 12.0))
    blocks, expected = np.array(blocks), np.array(expected)

    def errors(x):
        p = base.copy()
        p[free] = x[:len(free)]
        for log, first, end in zip(logs, ends, ends[1:]):
            log.place(x[first:end])
        return np.concatenate([side_errors(logs, p), blocks @ x - expected])

    def slopes(x):
        here = errors(x)
        out = np.zeros((len(here), len(x)))
        out[len(here) - len(blocks):] = blocks
        for column in range(len(free)):
            step = 1e-6 * max(abs(x[column]), 1e-3)
            moved = x.copy()
            moved[column] += step
            out[:, column] = (errors(moved) - here) / step
            out[len(here) - len(blocks):, column] = 0.0
        errors(x)
        p = base.copy()
        p[free] = x[:len(free)]
        element_tau, convected, loss, fan_loss, rate_l, tau_l, rate_r, tau_r = p
        row = 0
        for log, first, end in zip(logs, ends, ends[1:]):
            heat = log.switch_slopes(element_tau, convected, x[first:end])
            left = log.sides(p)[0]
            for side, (rate, tau) in enumerate(((rate_l, tau_l), (rate_r, tau_r))):
                of_side = log.reading(heat, rate, tau, loss, fan_loss)
                if side == 0:
                    of_side[left <= log.dead] = 0.0
                use = of_side[log.still]
                out[row:row + len(use), first:end] = use
                row += len(use)
        return out

    switches = ends[-1] - len(free)
    low = np.concatenate([BOUNDS[0][free], np.zeros(switches)])
    high = np.concatenate([BOUNDS[1][free], np.ones(switches)])
    x0 = np.concatenate([base[free], np.full(switches, 0.5)])
    scale = np.concatenate([(BOUNDS[1][free] - BOUNDS[0][free]) / 10.0, np.full(switches, 0.3)])
    result = least_squares(errors, x0, jac=slopes, bounds=(low, high), x_scale=scale, ftol=1e-4, xtol=1e-5)
    errors(result.x)
    p = base.copy()
    p[free] = result.x[:len(free)]
    return p


def average_constants(logs, p):
    """The firmware models one chamber, on the average of the two sides. Returns its five constants and the
    error against the measured average."""
    element_tau, convected, loss, fan_loss = p[:4]
    outputs = [log.output(element_tau, convected) for log in logs]
    wanted = [0.5 * sum(log.sides(p)) for log in logs]

    def errors(x):
        return np.concatenate([(log.reading(output, x[0], x[1], loss, fan_loss) - target)[log.still]
                               for log, output, target in zip(logs, outputs, wanted)])

    start = np.array([0.5 * (p[4] + p[6]), 0.5 * (p[5] + p[7])])
    rate, probe_tau = least_squares(errors, start, bounds=([0.8, 1.0], [8.0, 60.0]), xtol=1e-5).x
    against = []
    for log, output in zip(logs, outputs):
        both = log.reading(output, rate, probe_tau, loss, fan_loss)
        measured = 0.5 * (np.maximum(log.measured[0], 0.0) + log.measured[1])
        left = log.sides(p)[0]
        against.append((both - 0.5 * np.minimum(np.maximum(left, 0.0), log.dead) - measured)[log.still])
    error = float(np.sqrt(np.mean(np.concatenate(against) ** 2)))
    return np.array([element_tau, probe_tau, rate, loss, convected]), error


def from_built_in(constants):
    return sum(((value - usual) / (high - low)) ** 2
               for value, usual, low, high in zip(constants, BUILT_IN, LOW, HIGH))


def fit(paths, left_dead):
    logs = [Log(path, left_dead) for path in paths]
    fixed = {3: FAN_LOSS_IN_FIRMWARE}
    # A log with switches between its rows: fit their times with the constants, from a lightly and a heavily
    # losing start, since the two can trade. The better one's times are used from here on; how far apart the two
    # end up is part of what the logs cannot tell.
    switched = []
    if any(log.switches for log in logs):
        for element_tau, loss in ((18.0, 0.001), (32.0, 0.010)):
            start = START.copy()
            start[0], start[2] = element_tau, loss
            p = fit_switches(logs, start, fixed)
            error = float(np.sqrt(np.mean(side_errors(logs, p) ** 2)))
            switched.append(((*average_constants(logs, p), p, error), [log.heat for log in logs]))
        for log, heat in zip(logs, min(switched, key=lambda found: found[0][3])[1]):
            log.heat = heat
    best, best_error = min((fit_sides(logs, np.where(np.arange(8) == 0, tau, START), fixed)
                            for tau in (18.0, 32.0)), key=lambda found: found[1])
    # Hold one constant at a time over its range and refit the rest: how far it can move without the error
    # growing is how well the data pin it down.
    profile = [(best, best_error)]
    for index, values in ((0, (12, 16, 20, 25, 30, 35, 40, 45)), (2, (0.0, 0.0015, 0.004, 0.008, 0.012, 0.015)),
                          (1, (0.0, 0.2, 0.4, 0.5, 0.6))):
        for value in values:
            profile.append(fit_sides(logs, best, {**fixed, index: float(value)}))
    profile.append(fit_sides(logs, best, {**fixed, 0: BUILT_IN[0], 2: BUILT_IN[3], 1: BUILT_IN[4]}))
    best_error = min([error for _, error in profile] + [found[0][3] for found in switched])
    limit = max(best_error * (1.0 + TOLERANCE_SHARE), best_error + TOLERANCE_C)
    near = [(*average_constants(logs, p), p, error) for p, error in profile if error <= limit]
    near += [found for found, _ in switched if found[3] <= limit]
    # Of the fits that explain the data about equally well, take the one nearest the built-in constants: where
    # the data cannot tell, there is no reason to move.
    chosen, average_error, best, side_error = min(near, key=lambda found: from_built_in(found[0]))
    spread = np.array([constants for constants, *_ in near])
    fan_loss = None
    if any(log.fanned.any() for log in logs):
        def cooling(x):
            p = best.copy()
            p[3] = x[0]
            return side_errors(logs, p, fanned=True)
        fan_loss = float(least_squares(cooling, [FAN_LOSS_IN_FIRMWARE], bounds=([0.0], [0.1])).x[0])
    return logs, best, side_error, chosen, average_error, spread.min(axis=0), spread.max(axis=0), fan_loss


def report(paths, left_dead):
    logs, sides, side_error, chosen, average_error, low, high, fan_loss = fit(paths, left_dead)
    for log in logs:
        warm = " (not at rest before the first heat: treat this fit with suspicion)" if log.warm else ""
        print(f"{log.path}: {log.rows} rows, rest left {log.rest[0]:.1f} right {log.rest[1]:.1f}{warm}")
    switches = sum(len(log.switches) for log in logs)
    if switches:
        print(f"the heater switched {switches} times between two rows; when, within that second, was fitted too")
    print(f"both sides: rms error {side_error:.2f} C; left heat rate {sides[4]:.3f} probe lag {sides[5]:.1f}, "
          f"right heat rate {sides[6]:.3f} probe lag {sides[7]:.1f}")
    print(f"the firmware's one-chamber model on the average: rms error {average_error:.2f} C")
    print("\nconstant          value      fits about as well from .. to")
    unseparated = []
    for i, name in enumerate(NAMES):
        print(f"{name:17s} {chosen[i]:9.4f}  {low[i]:9.4f} .. {high[i]:.4f}")
        if high[i] - low[i] > 0.2 * (HIGH[i] - LOW[i]) or (i < 3 and high[i] > 1.3 * low[i]):
            unseparated.append(name)
    if fan_loss is None:
        print(f"fan loss /s       not fitted: no log has the fan running (firmware: {FAN_LOSS_IN_FIRMWARE})")
    else:
        print(f"fan loss /s       {fan_loss:9.4f}  (for information; fixed in the firmware at "
              f"{FAN_LOSS_IN_FIRMWARE})")
    if unseparated:
        print(f"\nThese data cannot separate: {', '.join(unseparated)}. Other values explain the logs as well, "
              "and of those the ones nearest the built-in constants are given. A log with a long steady hold pins "
              "down the loss; one with a cold start at full power and the coast after it, the lags.")
    clipped = [NAMES[i] for i in range(5) if not LOW[i] <= chosen[i] <= HIGH[i]]
    values = np.clip(chosen, LOW, HIGH)
    if clipped:
        print(f"\nOutside what the firmware accepts, so limited to its range: {', '.join(clipped)}. Check that "
              "the logs are of this oven with working probes.")
    print("\nTo load them, send this line over the serial port when no run is active:")
    print(f"model {values[0]:.2f} {values[1]:.3f} {values[2]:.4f} {values[3]:.6f} {values[4]:.3f}")
    print('"model default" goes back to the built-in constants.')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("logs", nargs="+", help="serial logs of the same oven")
    parser.add_argument("--left-dead", type=float, default=1.8,
                        help="rise in C for which the left input still reads its rest value (default 1.8)")
    args = parser.parse_args(argv)
    try:
        report(args.logs, args.left_dead)
    except (OSError, LogError) as error:
        print(f"fit_heat_model: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
