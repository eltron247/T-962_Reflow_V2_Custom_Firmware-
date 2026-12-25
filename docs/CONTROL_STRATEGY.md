# Heat control

The heater is driven by model predictive control. A small thermal model of the oven follows the two probes; once a
second it looks 40 seconds ahead and chooses the power that brings the reading along the wanted curve; a
modulator turns that power into on and off periods of at least one second.

The idea is that of the model predictive control in Marlin and Kalico, which drives a heater from a model of it
instead of from the error alone, and of the transport-delay model in Prusa's firmware, which accounts for the time
heat takes to reach the sensor. The idea of a run that heats the machine to measure its own constants is Marlin's
and Kalico's model-predictive autotune. No code of theirs was read or copied; the model and everything here were
worked out for this oven. Those projects are under the GPL.

Temperature measurement is not part of this. Conversions, gains and the sensor filter are unchanged; a tuning run
that saves may also set the two offsets ("Offsets and fan", below).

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
| `d`, during a run with the fan off only (limited to plus or minus the heat rate) | 0.012664 |

Because the model keeps following while idle and cooling, a warm restart starts from elements it knows are hot.
Drift acts only in a run. When heating stops being allowed it is set aside and zeroed; what is set aside fades with
a 300 s time constant, and the next run starts from it, as its drift and as the level the model-lost rule counts
from. A supervisor stop or a model reset clears it. With the fan on the drift
keeps its value and the model is not judged lost: one fan loss cannot follow a real fan, whose cooling changes as
the walls give up their heat, and drift learned against it unwound afterwards as heat going missing. With a probe
unreadable the model runs on its own, uncorrected, and the heater stays off.

## Choosing the power

Every fourth cycle (once a second), and at once when a run starts, the hold target changes or a profile passes its peak
after a plan for the climb, the planner rolls the model forward 40 seconds in 2 second steps, twice: with a trial power
and with 0.15 more, held for 8 seconds and then the steady power that would hold the last target. One least-squares
step on the error of the two rollouts, skipping the first 4 seconds which no decision can change, gives the power. The
targets are the hold target, or the profile's curve at those coming times. Up to its peak time (the end of the last
step at the highest target) the curve is not read past it, and stays at the peak value: planning into the fall after
the peak would trade height at the peak against it. After the peak time it is not read past the end of heating. While
the profile clock waits for the oven, the plan still looks ahead along the curve. Ahead of a flattening bend in a
built-in profile a tuned oven chooses two powers instead of one (below).

Heating ends with the last step that holds or rises (its target is the same as the step before it or higher), and
never before the peak time. So a lower plateau or a second rise after the peak is heated, and so are the falls on
the way to it, where the plan asks for heat only if the oven would drop below the curve. A tail that only falls,
as on every built-in, gets no heat from the peak time on. The clock does not wait on a fall, the curve wait and
CANNOT FOLLOW are judged up to the peak only, and on a lower plateau ABOVE TARGET still stands at 30 C over the
peak.

### Two powers ahead of a bend

Where a profile is about to rise less steeply, one power held for 8 s is a compromise between the two slopes and the
oven falls behind. So when a built-in profile's rise drops by more than 0.1 C/s within the 40 s looked ahead, before
the start of the climb into the peak, the plan chooses two powers, one for 4 s and the next until 12 s, by one
least-squares step over three rollouts, and applies the first. It does so only on a tuned oven, one whose stored
constants differ from the built-in ones, and only while both probes rise as described under the climb. With the
built-in constants, on a custom profile, and everywhere else, the plan is the one-power plan above.

Simulated on the oven fitted to the logs, with its tuned constants, the most the reading falls behind the setpoint
around a bend goes, without and with the two powers: SN63PB37 at 90 s from 6.8 to 3.6 C, SAC305 at 100 s from 8.2 to
4.8, LOWTEMP SNBI at 90 s from 3.6 to 1.8, at 180 s from 2.8 to 1.2 and at 210 s from 2.8 to 1.3. Tops move by 0.1 C at
most. After a corner LOWTEMP SNBI now runs up to 2.3 C over the curve, against 1.8. The RAMPs have no such bend. It has
run only in simulation.

### The climb into the peak

A plan that saw the peak held flat would arrive softly and cut the power early, and heating ends at the peak time, so
the oven never got there. And the heat that goes missing grows as the oven gets hot, while the drift holds it constant
over the 40 s. So from the start of the rise that ends at the peak (the curve's last rising segment) until the peak
time, three things change:

- the targets carry that rise on past the peak;
- power is limited so that, with the heater off after 2 s, the predicted reading does not pass the peak plus 1.5 C.
  That rollout runs until the reading can rise no further, at most 300 s of the model;
- a negative drift, with the oven more than 30 C over the cold junction, is taken as a loss that grows with that rise,
  and left out of the steady power assumed after the 8 s move, so that the move supplies it early. This is a bias found
  by trial, not physics.

All three hold only while both probes rise: each must have given a new high, 0.5 C over the last one, within the last
2 s. A probe that is frozen, or only bounces, reads as heat going missing, and these changes answer missing heat with
more heat; one that bounces comes back to the same high, which is no rise. The highs are counted afresh after a fall
of 3 C, and at the start of a run or a resume. Without both rising the climb is planned as any other rise. Replayed on
the climbs logged on the oven, at one reading a second, no probe went 2 s without a new high. The filtered reading goes
on rising after a probe freezes, so after a freeze the climb plan runs on for some seconds (simulated: 5 s at the
median, 10.5 s at most) and adds some heat in that time, a median of 2 C in the runs that end hotter (see "What this
leaves open").

A hold, a soak or a rise before the climb, a profile whose peak is a held step, plateaus, manual bake, the model itself
and the supervisor are as before, and nothing about the oven is stored for it. It has run only in simulation.

Counted under qemu, on the Cortex-M3 build: a plan costs at most about 51,000 instructions, or 82,000 with the second
power ahead of a bend. In the climb the coast check adds up to two rollouts of up to 150 steps each, and the worst plan
seen in 6,000 states was 375,000 instructions: at 1.2 to 1.5 cycles an instruction, assumed, 56 to 70 ms at 8 MHz, once
a second in a 250 ms cycle. Nothing has been timed on the chip.

## The heater periods

The modulator carries the difference between the power asked for and the time actually given from cycle to cycle,
and never makes an on or off period shorter than one second. Only a safety stop, an unreadable probe, the fan or
the end of heating cuts a period short. Nothing else modulates the heater: the old on/off rule and its duty
window are gone. The fan rules are unchanged, and the heater and fan are never on together.

## Preheat

The elements take tens of seconds to warm, so a profile that starts cold falls behind at once. A profile whose
curve rises therefore starts with full heat until the model's element output can deliver 0.8 of the rise the curve
averages over its first 30 s (rise per second against element output times heat rate), at most 30 s. The screen
shows `PREHEAT`. The profile's clock, graph and summary start when it ends, and the supervisor's time limit has
those 30 s added to it. There is nothing to set or confirm. There is no preheat when the elements are already hot
enough or the curve's first 30 s need no heat. Every stop applies; pause holds it with the heater off, and the 30 s
do not run while paused.

On a simulated cold oven a SAC305 preheat takes about 14.5 s, and the error over the first minute of the profile
falls from a median 11.8 C to 4.2 C.

## Constants, and where they came from

| Constant | Built in | Loadable range |
| --- | --- | --- |
| element lag | 25 s | 12 to 45 |
| probe lag | 10.482 s | 2.2 to 40 |
| heat rate | 2.4577 C/s | 1.5 to 5.5 |
| loss | 0.0015 /s | 0 to 0.015 |
| convected share | 0.5 | 0 to 0.6 |
| fan loss | 0.008 /s | fixed |

They were fitted to one heated run of this oven (2026-12-23: full power for 48 s to 75 C). That run cannot tell
them all apart: element lags from about 12 to 40 s explain it about equally well, and it says little about the
loss. The built-in set is a middle one of those. The gains were designed for it; fitting them to each simulated
oven gained nothing and odd gains weaken the stops, so they are not settings.

The fan loss is not from that run. This oven's cooldowns logged on 2026-12-24 give about 0.0057 /s (full fan; no
one number fits them closely). 0.008 is used because with 0.0057 a simulated oven with a strong fan stops falsely
with NO_RISE when a hold target is changed.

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
the tool leaves those rows out of the five constants.

The log has one row a second and each row only says whether the heater was on at that moment. Where two rows differ,
the tool fits the time of the switch between them along with the constants, from two starts. A log with a few
hundred switches takes up to half a minute. Tested on the firmware's own logs of 150 C holds on five simulated ovens
without wall mass: taking the rows as they stand, the fit was off by 0.6 to 2.8 C RMS, with probe lags up to 5 s and
element lags up to 9 s wrong. With the switches fitted it was off by under 0.1 C RMS, and the constants were within
2 s (element lag), 1.1 s (probe lag), 0.04 C/s, 0.0003 /s and 0.1 (convected share). The ranges it prints can still
be a little narrow for such a log.

## The tuning run

SETUP > AUTO TUNE, or the serial command `tune`, heats the oven through a fixed sequence, fits the five constants to
what it did, and saves them. It needs about 8 minutes of running and up to 4 minutes more for the fit, with the door shut and
nothing to watch for.

It is refused while a run or hold is active, with a stop latched, with a probe or the cold junction faulty, or
with either side at 40 C or more. `stop`, or the oven's OK button, ends it like any run, and nothing is saved.
The screen shows the AUTO TUNE page; the periodic serial rows say `BAKE` with a set value of 140.

| Stage | Heat | Ends |
| --- | --- | --- |
| Rest | off | 3 s |
| Pulse | full | right side up 2 C, or 20 s |
| Pause | off | 25 s |
| Burst | full | average 80 C |
| Coast | off | 2 C under the peak, or 70 s |
| Steady | 3 s in every 10 | 150 s |
| Burst | full | average 120 C |
| Coast | off | 2 C under the peak, or 70 s |
| Cooling | off, fan on | average 70 C, or 200 s |

No stage heats while either side is at 120 C or more or the sides are 40 C or more apart. It runs under the
supervisor as a run with a 140 C target, so every stop applies (the hotter side may not pass 170 C), and it has a
12 minute limit of its own that latches `TIME`.

Each second the firmware records both sides above their own readings at rest, the heat given and the fan. After a
completed run, with the heater off, it fits the five constants to the average of the two sides up to where the fan
starts (Levenberg-Marquardt, starting from the built-in set, inside the loadable ranges, with a slow wall mass held
fixed). It does a little in every control cycle: at most about 170,000 instructions, counted under qemu, which is
roughly 30 ms of the 250 ms cycle at 8 MHz, estimated from that count and not timed on the board. A run or hold
started meanwhile pauses the fit, and an edit open on the screen holds the save back. A stop that latches after the
run, setting constants by hand, a factory reset or switching off discards it.

The result shows on the AUTO TUNE page and goes to the serial port:

    # tune old model element ... probe ... rate ... loss ... convected ...
    # tune new model element ... probe ... rate ... loss ... convected ...
    # tune offset left 0.0 kept: at zero floor
    # tune offset right 0.0 now -11.2 C
    # tune offsets assume the oven was switched off for at least 2 hours before this switch-on
    # tune cooling: fan 100 %, fall 0.85 C/s, sides up to 38.0 C apart
    # tune saved, fit error 0.64 C
    # ok

Nothing asks for these lines; they end with `# ok` like the reply to a command.

All five are saved together, by the same path as `model`, if the fit error is at most 2.5 C RMS. Otherwise the old
ones stay and the last line says why: `kept old: error over 2.5 C`, `kept old: a probe stuck` (one side stayed within
0.5 C while the other moved 15 C) or `not saved` (the flash write failed; the old ones stay). `model default` undoes a
tune.

A saved constant can sit at an end of its range, where the run does not tell it apart from the others: in 52 of the
78 simulated runs at least one did (element lag 18 times, probe lag 21, convected share 24).

To see how the two sides' constants differ, log the run and give the log to `tools/fit_heat_model.py` (below), which
fits each side. The log must start with at least 5 s of standby rows before `tune` is sent.

### Offsets and fan

After a power-on reset the first 60 s (240 control cycles) are watched. The first 8 s (32 cycles) are left for the
input to settle, and only heat counts in them. A side can be measured if, over the rest of the 60 s, no heat came,
every reading of it and of the cold junction was valid, the junction was at most 35 C and stayed within 1.0 C, and
what the side read over the junction was never at the input's zero floor and stayed within 0.5 C. It then has to stay
within 1.0 C of its mean until the heater first comes on. A tune started within the 60 s waits for their end, unless
both sides have already failed.

A side's new offset is junction - reading x gain, from the means. It is saved at the end of the tune, with the five
constants and in the same write: both offsets and constants change, or none does. A side that failed a check, or
would need more than 20 C either way, keeps its offset. The run and the fit use readings above those at the run's own
start, so the offsets do not enter the fit. No run is active at the save. If the save moves the average reading, the
heater model starts again from the new one, or a run begun at once would take the jump for heat going missing. Saving a
probe offset or gain while the fit runs drops the fit, and the value saved by hand stays.

The measurement holds only if the oven was switched off, with no run, for at least 2 hours before the switch-on. One
hour after a run the chamber was still about 4 C warm, and a chamber or board that is warm but hardly moving passes
every check. The 40 C refusal is judged with the offsets in use before the run.

The report's offset lines say what became of each side, followed by the 2-hour condition when a side was replaced.
The cooling line gives the average's fall rate over the fan stage and the widest gap between the two sides, each
counted from its reading at rest. Nothing is fitted or set from them.

## Stops that go with it

The supervisor alone turns the heater on, and keeps every stop it had. Three were added, the first two because
pulsed heat rarely runs for the unbroken minute that its "not heating" rule needs:

- **Readings frozen.** During a run, if neither probe's raw ADC code has changed at all for 90 seconds, or while
  15 seconds of heat were given, it stops with `PROBE BOTH`. This uses no model and no stored constant. A single
  code of flicker on either side restarts both counts, as does the start of a run. A pause does not: the 90 seconds
  stand still during it and the heat already given stays counted, so pausing and resuming gets no more heat. The
  stop can be acknowledged only once either code has differed, at any time since the stop, from the value it froze
  at (a `PROBE` stop for an unreadable probe, which names its side, only needs the probe to read again). The `values`
  command reports the longest such time (`unchanged`) and the most heat given in one (`heated`) of the current or
  last run: the margins of the two limits. In the first measured run the codes stayed still for up to 52 s at rest
  and the right one first moved 8 s after heat on.
- **Model lost.** While the reading stays within 5 C, the drift falling by more than 0.35 C/s from its highest
  means the heat given is not showing up. It stops with `NO_RISE`.
- **One probe standing still in a climb.** In a profile run, a side whose raw code has not changed while the setpoint
  climbed 10 C and the other side rose 5 C stops it with `PROBE` and that side's name. The two rises are in degrees,
  not time, and a fall of the setpoint starts them again. A code that flickers is not seen, a side at code 0 (the
  amplifier's floor) is left out, and a freeze with under 10 C of climb left is not caught.

## Simulated results

`make test` drives the whole application on simulated ovens: 40 sets of lags and losses that all explain the
measured run, of which 26 are plausible (element lag at least 20 s, probe lag 1 to 16 s), with the right side
heating 1.15 to 1.4 times as fast as the left and the line voltage 19% low to 15% high in power. These are
simulations: none of the figures here was measured on an oven. On one oven the five built-ins have since run start to
end with no stop (docs/PROFILES.md).

Holds of 15 minutes, built-in constants, against the on/off control it replaces (runs that did not stop):

| Hold | Overshoot median / worst, on/off | model | Swing median, on/off | model |
| --- | --- | --- | --- | --- |
| 75 C | 12.6 / 20.3 C | 0.8 / 10.8 C | 12.7 C | 0.2 C |
| 100 C | 10.9 / 19.4 C | 0.2 / 10.8 C | 13.1 C | 0.2 C |
| 150 C | 6.5 / 16.2 C | 0.2 / 10.5 C | 12.4 C | 0.3 C |
| 200 C | 3.9 / 14.0 C | 0.2 / 10.1 C | 11.0 C | 0.2 C |

Those ovens' fans lose 0.022 /s. With slower fans (overshoot median / worst, and runs stopped of 234):

| Fan loss | Hold | On/off | model | Stopped, on/off | model |
| --- | --- | --- | --- | --- | --- |
| 0.008 /s | 75 C | 12.9 / 23.9 C | 0.8 / 11.4 C | 53 | 0 |
| 0.008 /s | 100 C | 11.1 / 21.5 C | 0.2 / 11.3 C | 60 | 9 |
| 0.008 /s | 150 C | 6.2 / 17.2 C | 0.2 / 10.8 C | 79 | 25 |
| 0.008 /s | 200 C | 3.5 / 14.0 C | 0.2 / 10.2 C | 120 | 77 |
| 0.010 /s | 75 C | 12.7 / 22.9 C | 0.8 / 11.3 C | 47 | 0 |
| 0.010 /s | 100 C | 11.0 / 20.9 C | 0.2 / 11.1 C | 54 | 9 |
| 0.010 /s | 150 C | 6.3 / 18.3 C | 0.2 / 10.7 C | 76 | 25 |
| 0.010 /s | 200 C | 3.7 / 14.7 C | 0.2 / 10.2 C | 118 | 77 |

At 0.022 /s the runs stopped are 19, 38, 68 and 116 for on/off and 0, 9, 25 and 77 for the model.

With each oven's own constants: hold overshoot median 1.8 C at 75 C and 1.2 C at 100 C, under 0.5 C above that,
worst still about 10 C on a few ovens; SAC305 peaks a median 0.2 C under its peak and LOWTEMP SNBI 0.3 C over, the
highest of either 2.0 C over. With the built-in ones the medians are 2.0 and 1.5 C under. Before the climb into the
peak was planned as above, the four medians were 2.8, 2.3, 5.6 and 4.5 C under.

On a simulated oven fitted to the logs of the one oven that has run the built-ins, with its tuned constants, the
highest average shown less the peak, before and after (`tests/test_fitted_oven.c`; the fit used those same runs, so
it is not an independent check): SN63PB37 -5.9 / -0.3 C, SN63PB37 RAMP -7.0 / -1.2, SAC305 -5.9 / -0.5, LOWTEMP SNBI
-4.5 / -0.2, SAC305 RAMP -7.2 / -1.6. Its lead over the curve at the end of a soak is as before, up to 2 C.

The price of arriving closer to the curve is that a pause coasts from a higher temperature. Every built-in paused on a
rise at every 10 s, on the 26 ovens and the bench oven's constants at three line voltages: 342 runs ended in ABOVE
TARGET, against 332 before: five more on the RAMPs, and two on SN63PB37 and three on SAC305 from the two powers ahead
of a bend.

Some simulated ovens stop with `NO_RISE` although nothing is wrong. With the built-in constants that is 4%, 9% and
15% of holds at 100, 150 and 200 C; with the oven's own constants 3 of 234 holds at 200 C and none below, so
measure them.

A run started on an oven still warm from the last one stops this way more often, above all within a minute; see
"What this leaves open".

The fan was a second cause, now removed. The model learned drift against its own strong fan loss, and a fan weaker
than that stopped most runs after the target was lowered, with either kind of constants. Lowering 150 to 100 C on
234 oven runs, the number that stopped only because of the fan:

| Fan loss | Built-in constants, before | now | Own constants, before | now |
| --- | --- | --- | --- | --- |
| 0.008 /s | 121 | 0 | 135 | 0 |
| 0.010 /s | 96 | 0 | 101 | 0 |
| 0.022 /s | 27 | 25 | 0 | 0 |
| 0.035 /s | 49 | 37 | 0 | 9 |

So a fan much stronger than the model's still stops some ovens on the built-in constants, and the strongest one
some ovens on their own constants. This oven's fitted fan loss, about 0.0057 /s, is below the model's. Stops that are
correct also occur: with one side 1.4 times the other, holds and profiles near 200 C pass the 60 C between-sides limit
or put the hot side 30 C over the target, and an oven too weak for its line voltage cannot get there.

### The tuning run

`make test` also runs it on 26 ovens whose two sides differ (the right probe sees the elements), at 90%, 100% and
110% of rated line voltage.

- All 78 runs completed and saved their constants; fit error median 0.64 C, worst 1.93 C. The longest run was
  474 s, the longest fit 212 s, and no side passed 155 C.

Holds on the tuned ovens, before and after:

| Hold | Worst overshoot, built in | tuned | Runs stopped, built in | tuned |
| --- | --- | --- | --- | --- |
| 75 C | 7.6 C | 3.6 C | 0 | 0 |
| 100 C | 6.8 C | 3.7 C | 5 (model lost) | 0 |
| 150 C | 5.1 C | 2.9 C | 11 (7 model lost, 4 sides apart) | 6 (hot side over target) |
| 200 C | 2.2 C | 1.8 C | 30 (1 model lost, 7 hot side, 22 sides apart) | 30 (7 hot side, 23 sides apart) |

A fan loss of 0.008 or 0.010 /s in place of each oven's own changes none of this: run on its own, the sweep gives
the same numbers at all three, but for the longest run.

Tuning cannot change how far apart an oven's sides are. At 200 C one oven that held before tuning stopped after it.

With probes reading less than the oven's real rise, the hottest true temperature any simulated tuning run reached:

| Left / right read, share of the rise | Hottest | Runs completed of 78 |
| --- | --- | --- |
| 1 / 1 | 155 C | 78 |
| 0.7 / 1, 0.5 / 1, 0 / 1 | 153, 128, 89 C | 56, 38, 1 |
| 1 / 0.7, 1 / 0.5, 1 / 0 | 187, 206, 106 C | 78, 77, 0 |
| 0.7 / 0.7 | 188 C | 78 |
| 0.5 / 0.5 | 245 C | 77 |

No stop can see two probes that both read low, and the run then heats the oven further than it believes.

## What this leaves open

- **Healthy custom profiles with a high peak overshoot.** Simulated, 1,348 of 43,680 soak-then-ramp runs reach 280 C
  or more, all but 3 of them with a 260 C peak, after gentle last rises as well as steep ones. 151 of them are not
  stopped, 122 of those after a last rise of 10 s or less. The same as before the work on the climb into the peak and
  the two powers ahead of a bend.
- **A probe that freezes in a profile's climb into its peak is not always stopped.** The model-lost rule counts the
  drift's fall inside a 5 C band of the reading, and where that band lies when the probe freezes decides whether the
  fall is seen in time: a second earlier or later can change the answer, before and after the climb was planned as
  above. The stop for one probe standing still catches the side that gets more heat when its code is frozen exactly,
  but not when it flickers. Simulated: every built-in, 26 ovens, three line voltages, the freeze at five moments around
  the climb, 3,868 runs a case. **With the probe on the side that gets more heat frozen but flickering by one count,
  that side still reaches 327 C** (123 runs at 300 C or more). Frozen exactly it reaches 252 C (327 C and 122 such runs
  without that stop); with the other side frozen 250 C, and with both 260 C. The planner before the climb changes
  reached the same 327 C. Against it, before the one-probe stop was added, 1,500 of 23,208 runs ended more than 5 C
  hotter, mostly by the height the climb now reaches: a run with nothing wrong is up to 9 C hotter. 73 ended more than
  5 C hotter than that gain explains. The planner before, with every freeze moved by 1 s, differs from itself in the
  same way by more (313 runs over 5 C hotter).
- **The two powers ahead of a bend change which freezes are caught.** They run only while both probes rise, but they
  change what the oven and the model are doing when a probe freezes later. Simulated against the one-power plan on the
  same run, both before the one-probe stop was added. In the 23,208 runs above, 55 end more than 5 C hotter, by 33 C
  at most, and the hottest is 327 C under both; moving every freeze by 1 s under the one-power plan makes 351 end more
  than 5 C hotter, by up to 105 C. With freezes in the 45 s before a bend (37,392 runs, both probes or one), 216 end
  more than 5 C hotter, by 98 C at most, and 469 reach 280 C against 430; the hottest is 322 C under both. The 1 s
  shift there makes 894 end more than 5 C hotter, by up to 108 C, and 469 reach 280 C.
- **Both probes frozen at once on a 230 C hold can pass 280 C** before the stop: the chamber reached 292 to 299 C
  in the worst simulated cases. Up to a 200 C target every simulated freeze with unchanging codes stayed under
  280 C.
- **Both probes stuck at a wrong value whose codes still flicker** are covered only by the model-lost rule, which
  depends on the constants. With the built-in ones, a freeze 2 C under a 150 C target at 19% less than rated
  power let one simulated chamber reach 311 C. After the target is lowered or raised it is much worse: one
  simulated chamber reached 432 C (200 C lowered to 150, built-in constants). When the probes stick in a run that
  follows another, a separate sweep put as many runs over 280 C without the kept drift as with it (6 and 6 of 5,457
  at 150 C, 46 and 39 of 4,842 at 200 C), but its worst 150 C chamber rose from 398 to 454 C. This is accepted for
  attended runs only (D-66): the rule's 0.35 C/s must be tightened from the measured hold power at 75, 100 and 150 C
  before the oven counts as qualified for unattended use.
- **A plateau after the peak carries the same limits as any hold at that temperature.** A lower plateau or a second
  rise in a profile is heated, so both gaps above apply there too, and being past the peak protects nothing. A tail
  that only falls gets no heat, and probes freezing there leave the oven within 0.4 C of what it had already reached;
  a plateau gives that up. Simulated on 26 ovens, both probes freezing after the peak. With unchanging codes the oven
  ended hotter than it had been, by the heat the frozen-codes rule allows: up to about 3 C in a profile with a 150 or
  120 C plateau after a 200 C peak, about 12 C with a 180 C one and 26 C with a 195 C one. With codes that still
  flicker, a ten-minute 150 C plateau after a 200 C peak reached 322 C in the worst case (17 of 27,249 such freezes
  passed 280 C), and a ten-minute 100 C plateau after a 150 C peak reached 260 C.
- **On a fan several times stronger than the one this was fitted to, a low hold can keep swinging**, about 6 C under
  to 10 C over the target, with the fan switching on each time. Simulated 30 minute holds: with fans of 0.030 /s and
  more (this oven's fitted value is 0.0057) it happens to some ovens with their own constants too; with the built-in
  ones it was also seen once at 0.022 (100 C, 12.9 C from low to high), and some 150 C cases reach 11 C under. The
  hotter side gets up to about 4 C hotter than with 0.021 /s in the model, which had this cycle only at 0.035 with the
  built-in constants. No new stop. None of it at 0.0057, or with this oven's tuned constants on its own simulated oven.
- **A run started soon after the last one can still stop with `NO_RISE`** although nothing is wrong: a run on a
  warm oven has to find its drift again, and that reads as heat going missing. Keeping the last run's drift removes
  much of it. Simulated with the built-in constants, share of second runs that stop, without the kept drift and
  with it:

  | First run, then | 10 s after | 1 min | 5 min | 20 min |
  | --- | --- | --- | --- | --- |
  | 150 C, then 150 C | 39%, 9% | 4%, 0 | 2%, 1% | 3%, 2% |
  | 150 C, then 100 C | 39%, 4% | 5%, 0 | 0, 0 | 1%, 0 |
  | 100 C, then 150 C | 10%, 2% | 6%, 2% | 4%, 4% | 7%, 8% |
  | 150 C, then SAC305 | 38%, 10% | 1%, 0 | 1%, 1% | 1%, 1% |
  | a `NO_RISE` or probe stop, acknowledged, then 150 C | 45 to 50% | 6 to 7% | 2% | 3% |

  Nothing is kept from a stopped run, so the last row is the same either way; it was measured with the earlier fan
  loss of 0.021 /s and not again. With the oven's own constants under 1% of runs stop, 10 s after and without the
  kept drift, and none with it. The figures pool fan losses of 0.008, 0.010 and 0.022 /s. Waiting a few minutes
  before the next start avoids most of it.
- The `NO_RISE` threshold is set for unmeasured constants. It can be tightened once the loss is known.
- The model takes every cycle to be 250 ms. The real one is a few milliseconds longer; the drift absorbs that.
- The model has no thermal mass in the walls or the board. It learns their effect as drift.
- With the built-in constants a reflow peak still comes in several degrees under its target on some ovens.
- Preheat (in the five built-in runs of 2026-12-24) and the tuning run have run on one oven only.
- The fit's progress and result are not shown on the oven's screen; switching off before the last serial line
  loses the fit.
