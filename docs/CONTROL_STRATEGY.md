# Heat control

The heater is driven by model predictive control. A small thermal model of the oven follows the two probes; once a
second it looks 40 seconds ahead and chooses the power that brings the reading along the wanted curve; a
modulator turns that power into on and off periods of at least one second.

The idea is that of the model predictive control in Marlin and Kalico, which drives a heater from a model of it
instead of from the error alone, and of the transport-delay model in Prusa's firmware, which accounts for the time
heat takes to reach the sensor. No code of theirs was read or copied; the model and everything here were worked out
for this oven. Those projects are under the GPL.

Temperature measurement is not part of this. Conversions, offsets, gains and the sensor filter are unchanged.

## What the model is

Heat passes from the elements to the air and then to the probes, and each step takes time. The model keeps five
numbers, updated every 250 ms cycle (`Src/heat_model.c`):

| State | Meaning |
| --- | --- |
| `x` | Element temperature as a share of its full-power absolute temperature. Cold is 0.27, never below. |
| `T` | Air at the probes, C. |
| `s` | The thermocouple itself, C. |
| `z` | The reading after the firmware's own ADC filter, C. |
| `d` | Drift, C/s: what the model cannot explain (board, mains voltage, warming walls). |

The elements give off a share `q(x)` of their full output, partly by radiation and partly by convection, `c` being
the convected share. `q` is 0 cold and 1 at full-power temperature:

    q(x) = ((x^4 - 0.27^4) (1 - c) + c (x - 0.27)) / ((1 - 0.27^4) (1 - c) + c (1 - 0.27))

Over one cycle of `dt` = 0.25 s, with `u` the heater (1 on, 0 off), `f` the fan and `Ta` the cold junction:

    x += dt (u - q(x)) / element_lag                  (not below 0.27)
    T += dt (heat_rate q(x) - (loss + f fan_loss) (T - Ta) + d)
    s += dt (T_before - s) / probe_lag
    z += (s - z) / 8                                  (sensors.c's filter)

`x` and `q` use the values from before the cycle.

## Following the oven

Every cycle, run or no run, the model advances with what the outputs really did and is then corrected by the
reading `y` (the average of both probes) with fixed Kalman gains, `e = y - z`:

| Corrected | Gain |
| --- | --- |
| `x` (kept within 0.27 to 1.02) | 0.005451 |
| `T` | 0.366865 |
| `s` | 0.132782 |
| `z` | 0.097816 |
| `d`, during a run only (limited to plus or minus the heat rate) | 0.012664 |

Because the model keeps following while idle and cooling, a warm restart starts from elements it knows are hot.
Drift belongs to a run: it is zeroed when heating stops being allowed and when it starts again. With a probe
unreadable the model runs on its own, uncorrected, and the heater stays off.

## Choosing the power

Every fourth cycle (once a second), and at once when a run starts or the hold target changes, the planner rolls
the model forward 40 seconds in 2 second steps, twice: with a trial power and with 0.15 more, held for 8 seconds
and then the steady power that would hold the last target. One least-squares step on the error of the two
rollouts, skipping the first 4 seconds which no decision can change, gives the power. The targets are the hold
target, or the profile's curve at those coming times but never past its peak time, where it stays at the peak
value: planning into the fall after the peak would trade height at the peak against it. While the profile clock
waits for the oven, the plan still looks ahead along the curve.

A plan costs about 29,000 instructions on the Cortex-M3, counted under qemu. The same arithmetic with a division
where each reciprocal now stands took 51,000.

## The heater periods

The modulator carries the difference between the power asked for and the time actually given from cycle to cycle,
and never makes an on or off period shorter than one second. Only a safety stop, an unreadable probe, the fan or
the end of heating cuts a period short. Nothing else modulates the heater: the old on/off rule and its duty
window are gone. The fan rules are unchanged, and the heater and fan are never on together.

## Constants, and where they came from

| Constant | Built in | Loadable range |
| --- | --- | --- |
| element lag | 25 s | 12 to 45 |
| probe lag | 10.482 s | 2.2 to 40 |
| heat rate | 2.4577 C/s | 1.5 to 5.5 |
| loss | 0.0015 /s | 0 to 0.015 |
| convected share | 0.5 | 0 to 0.6 |
| fan loss | 0.021 /s | fixed |

They were fitted to one heated run of this oven (2026-12-23: full power for 48 s to 75 C). That run cannot tell
them all apart: element lags from about 12 to 40 s explain it about equally well, and it says little about the
loss. The built-in set is a middle one of those. The gains were designed for it; fitting them to each simulated
oven gained nothing and odd gains weaken the stops, so they are not settings.

The five loadable constants are kept with the settings in flash, saved all together or not at all. A stored set
that is missing, damaged or out of range means all five built-in values. A record with the built-in set is the
same, byte for byte, as the previous firmware's. Over the serial port:

    model                                     lists them and says whether they are the built-in ones
    model <element s> <probe s> <rate> <loss> <convected>
    model default

Setting them is refused while a run is active. Factory reset also restores the built-in set.

## Refitting

    python3 tools/fit_heat_model.py oven.csv [more.csv ...]

Give it logs written by `tools/t962.py log`, each starting with the oven cold and unheated. It needs numpy and
scipy, only reads and prints, and ends with the `model` line to send. It fits each side from its own reading at
rest, so calibration offsets do not matter, and allows for the left input reading flat for the first 1.8 C.
It says which constants the logs cannot tell apart; where they cannot, it gives the values nearest the built-in
ones. A log with a long steady hold pins down the loss, and a cold start at full power followed by its coast
pins down the lags. The model has no slow wall mass, so after the fan has run it cools much faster than the oven;
the tool leaves those rows out of the five constants. The log has one row a second, so heater periods between one
and two seconds are only roughly known from it.

## Stops that go with it

The supervisor alone turns the heater on, and keeps every stop it had. Two were added, because pulsed heat rarely
runs for the unbroken minute that its "not heating" rule needs:

- **Readings frozen.** During a run, if neither probe's raw ADC code has changed at all for 90 seconds, or while
  15 seconds of heat were given, it stops with `PROBE BOTH`. This uses no model and no stored constant. A single
  code of flicker on either side restarts both counts, as does the start or resume of a run. The `values` command
  reports the longest such time (`unchanged`) and the most heat given in one (`heated`) of the current or last
  run: the margins of the two limits. In the first measured run the codes stayed still for up to 52 s at rest and
  the right one first moved 8 s after heat on.
- **Model lost.** While the reading stays within 5 C, the drift falling by more than 0.35 C/s from its highest
  means the heat given is not showing up. It stops with `NO_RISE`.

## Simulated results

`make test` drives the whole application on simulated ovens: 40 sets of lags and losses that all explain the
measured run, of which 26 are plausible (element lag at least 20 s, probe lag 1 to 16 s), with the right side
heating 1.15 to 1.4 times as fast as the left and the line voltage 19% low to 15% high in power. These are
simulations; the new control has not run on the oven.

Holds of 15 minutes, built-in constants, against the on/off control it replaces (runs that did not stop):

| Hold | Overshoot median / worst, on/off | model | Swing median, on/off | model |
| --- | --- | --- | --- | --- |
| 75 C | 12.6 / 20.3 C | 0.8 / 10.8 C | 12.7 C | 0.2 C |
| 100 C | 10.9 / 19.4 C | 0.2 / 10.8 C | 13.1 C | 0.2 C |
| 150 C | 6.5 / 16.2 C | 0.2 / 10.5 C | 12.4 C | 0.3 C |
| 200 C | 3.9 / 14.0 C | 0.2 / 10.1 C | 11.0 C | 0.2 C |

With each oven's own constants: hold overshoot median 1.8 C at 75 C and 1.2 C at 100 C, under 0.5 C above that,
worst still about 10 C on a few ovens; SAC305 peaks a median 3.8 C and LOWTEMP 2.5 C under their peaks.

With the built-in constants some ovens stop with `NO_RISE` although nothing is wrong: up to 15% of runs, more the
higher the target. It does not happen with the oven's own constants, so measure them. Stops that are correct also
occur: with one side 1.4 times the other, holds and profiles near 200 C pass the 60 C between-sides limit or put
the hot side 30 C over the target, and an oven too weak for its line voltage cannot get there.

## What this leaves open

- **Both probes frozen at once on a 230 C hold can pass 280 C** before the stop: the chamber reached 292 to 299 C
  in the worst simulated cases. Up to a 200 C target every simulated freeze with unchanging codes stayed under
  280 C.
- **Both probes stuck at a wrong value whose codes still flicker** are covered only by the model-lost rule, which
  depends on the constants. With the built-in ones, a freeze 2 C under a 150 C target at 19% less than rated
  power let one simulated chamber reach 311 C.
- The `NO_RISE` threshold is set for unmeasured constants. It can be tightened once the loss is known.
- The model takes every cycle to be 250 ms. The real one is a few milliseconds longer; the drift absorbs that.
- The model has no thermal mass in the walls or the board. It learns their effect as drift.
- With the built-in constants a reflow peak comes in several degrees under its target on many ovens.
