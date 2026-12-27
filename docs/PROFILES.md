# Built-in reflow profiles

**All five are tested, which means exactly this:** each ran start to end with no stop on one T-962 V2 on 2026-12-24
(firmware 6367d72), with no solder and no board temperature measured.

**Update, 2026-12-26:** SN63PB37 and the library's MG 4860P have since melted Sn63/Pb37 paste on that oven. The board ran
cooler than the sensors, by about 16 C at 200 C, judged from when the paste melted. That is the opposite of what is
assumed below, and it is what UNIFIED OFFSET corrects (docs/USER_GUIDE.md). The figures below are for an offset of 0.

| Profile | PROFILE FAN | Highest average shown | Peak setpoint |
| --- | --- | --- | --- |
| LOWTEMP SNBI | 100 % | 160 C | 165 C |
| SN63PB37 | 33 % | 198 C | 205 C |
| SN63PB37 RAMP | 33 % | 196 C | 205 C |
| SAC305 | 33 % | 208 C | 215 C |
| SAC305 RAMP | 33 % | 207 C | 215 C |

On SAC305 the hotter side showed 216 C, under the 217 C at which SAC305 melts. Custom profiles are untested whatever
they hold, and the screen does not mark them.

On this oven PROFILE FAN 100 % cooled the left side much faster than the right: in the cooling at the end of LOWTEMP
SNBI the sides came 46 C apart by the display (44.8 C during the run, 46.3 C a few seconds after it ended), 57 C
uncorrected, against the 60 C limit. The side-gap alert was added after these runs: firmware 6367d72 did not have it,
and in this form it has not run on an oven. With it, a gap over 60 C is an alert and not a stop when it opens while
the fan cools both falling sides (at any PROFILE FAN above 0, through the off part of its pulses), or within 10 s
after it stops with no heat asked for since: the screen shows SIDES APART and the run goes on with the heater off
until the sides are within 60 C again. It still stops if a side or the average stops cooling under the fan, if the gap
stops closing once the fan is off, or if a raw reading stays unchanged for 15 s; docs/REFERENCE.md has the conditions.

## What the numbers mean

A paste data sheet gives the temperature of the **board**. The firmware's setpoint is the temperature at the oven's
**air sensors**. The two are not the same, and the difference has not been measured on a T-962 V2. We assume the
board runs hotter than the sensors under these elements. That is an assumption, not a measurement. The numbers here
are the ones with no unified offset (docs/USER_GUIDE.md), which is what makes a setpoint mean the board where an oven's
board has been seen to differ. Because of the assumption:

- each setpoint curve sits at the low end of the published ranges, not in the middle;
- no built-in asks for more than 215 C at the sensors (with no unified offset).

The cap has a plain consequence for lead-free paste: **the SAC305 setpoints peak at 215 C, below the 217 C at which
SAC305 melts.** A board that only reaches the setpoint will not reflow. It reflows only if it runs hotter than the
sensors by enough, and nobody has measured that.

| List | Name | Pastes | Melts | Setpoints, C at seconds from the start | Steps (C/seconds) |
| --- | --- | --- | --- | --- | --- |
| 0 | SN63PB37 | Sn63/Pb37, Sn62/Pb36/Ag2, Sn60/Pb40 | 183 C | 130 at 90, 160 at 170, 205 at 215, 170 at 255 | 130/90, 160/80, 205/45, 170/40 |
| 1 | SN63PB37 RAMP | as above | 183 C | 100 at 75, 205 at 180, 170 at 220 | 100/75, 205/105, 170/40 |
| 2 | SAC305 (default) | Sn96.5/Ag3/Cu0.5 | 217 C | 150 at 100, 170 at 180, 215 at 225, 180 at 265 | 150/100, 170/80, 215/45, 180/40 |
| 3 | LOWTEMP SNBI | Sn42/Bi58, Bi57.6/Ag0.4, Bi57/Ag1 | 138 C | 90 at 90, 130 at 180, 138 at 210, 165 at 240, 138 at 270 | 90/90, 130/90, 138/30, 165/30, 138/30 |
| 4 | SAC305 RAMP | as SAC305 | 217 C | 100 at 75, 215 at 190, 180 at 230 | 100/75, 215/115, 180/40 |

The first ramp starts at the oven's own temperature. Rates and times above the melting point given below for our
curves are worked out from this table with a 25 C start.

Each RAMP's climb is one straight line in two steps: from 25 C the setpoint rises at 1.0 C/s all the way to the peak,
passing 100 C at 75 s. The first step is there for a hot oven.

## Starting on a hot oven

Every curve starts at the temperature the oven has, and its first step goes from there to 90 C (LOWTEMP SNBI), 100 C
(the RAMPs), 130 C (SN63PB37) or 150 C (SAC305). On a hotter oven the setpoint therefore falls first. These are
setpoints in curve time, worked out from the table:

| Curve | From 230 C: above 215 C for | From 260 C: above 215 C for |
| --- | --- | --- |
| SN63PB37 | 14 s | 31 s |
| SN63PB37 RAMP, SAC305 RAMP | 9 s | 21 s |
| SAC305 | 19 s | 41 s |
| LOWTEMP SNBI | 10 s | 24 s |

260 C is the highest the manual hold and a custom profile take. On the two leaded curves the setpoint is at or below
183 C after at most 43 s from 230 C and 54 s from 260 C. How fast a hot oven really cools has not been measured, so
expect the oven, and a board in it, to stay hot for longer than the setpoint does. The 215 C cap is on the built-in
steps, not on where an oven starts: on a start above 215 C the setpoint is above 215 C until the first step has
brought it down.

On the RAMPs the first step also changes a start that is warm, not hot:

- **Between 25 and 100 C** the setpoint climbs to 100 C more slowly than 1.0 C/s: from 60 C, at about 0.5 C/s. After
  75 s it climbs at 1.0 C/s on the same line as from 25 C. So it stays below the single straight line from 60 C to the
  peak (at 75 s, 100 C against about 120 C for SN63PB37 RAMP) and meets that line only at the peak.
- **Between 100 C and the peak** the setpoint first falls to 100 C in 75 s and then climbs. A run started on an oven
  at 150 C begins by letting it cool.

From 75 s on the RAMP setpoint is the same whatever the start temperature was.

## Reading the sources

All documents were read on 2026-12-24.

- Several are distributor, mirror or Internet Archive copies, not the maker's current file. Chip Quik's own site
  refused access (403), so its sheets are older copies. A newer revision of any sheet is not ruled out.
- "~" and "picture" mean the value was read off a drawn curve and is approximate.
- Most sheets do not say where the temperature is measured. Indium states a thermocouple, MG a "PCB" temperature,
  and AIM advises thermocoupled boards.
- "-" means the sheet states no value.

## Leaded: SN63PB37 and SN63PB37 RAMP

Kester, AIM, Indium and Loctite each print one profile that covers both Sn63 and Sn62, so there is one leaded
alloy entry. **Using it for Sn60/Pb40 is our inference:** we found no maker's separate Sn60 paste profile. AMTECH
lists Sn60/Pb40 paste (melting 183 to 191 C), Sn62/Pb36/Ag2 (179 C) and Sn63/Pb37 (183 C), but the profile figure
visible in that document is for lead-free solder, so it supports no leaded numbers. Note that Sn60 is not fully
molten until 191 C, while the oven counts 183 C as its melting point. That was a short search, so it does not prove
that nobody publishes an Sn60 profile.

### What the sheets publish

| Sheet | Ramp, C/s | Soak | Time above 183 C | Peak, C |
| --- | --- | --- | --- | --- |
| Kester EP256 | under 1.8 | 30-60 s typical, 120 max; drawn ~150 to 183 C | 45-75 s (newer sheet adds 90 max) | 210-225 (2009), 210-230 (newer) |
| AIM NC254 | 1.5-2 max | 150-170 C: 30-60 s (short), 60-90 s (long) | 30-60 s short, 60-90 s long | ~210-220 (table), ~210-228 (picture) |
| Indium6.5R | 1.0-1.5 average to peak (0.5-2.5 acceptable) | optional, 140-150 C, 20-60 s (130-170 C, 20-120 s) | 45-60 s (30-100) | 205-215 (205-235) |
| Indium NC-SMQ92J | 0.5-1 average (0.5-2.5) | optional, 140-150 C, 30-90 s (130-170 C, 30-120 s) | 45-60 s (30-100) | 210-230 (195-233) |
| Loctite MP 218 | 2 max | 130-165 C, 60-120 s | 30-75 s | 205-225 |
| MG 4860P | 2.5 max | picture: ~120-200 C, 90-270 s | ~75 s (picture) | ~225 at ~300 s (picture) |
| Chip Quik NC191AX50 | - | picture: 100 to 150 C over 30-120 s | 90 s (picture) | 235 |

Cooling: AIM allows at most 4 C/s; Indium recommends 2-6 C/s (0.5-6 acceptable).

**Where they disagree:** peak 205 to 235 C; time above liquidus 30 to 100 s across the stated limits; soak anywhere
from 140-150 C (Indium recommended, and optional) to 120-200 C (MG picture), 20 to 120 s and longer; highest ramp
1.8 to 2.5 C/s; cooling limit 4 or 6 C/s.

### Our choice, beside the board values

| Stage | SN63PB37 setpoint | SN63PB37 RAMP setpoint | Published board values |
| --- | --- | --- | --- |
| First ramp | 1.2 C/s to 130 C | 1.0 C/s straight to the peak | 1.0-1.5 average (Indium); ceilings 1.8 to 2.5 |
| Soak | 130 to 160 C over 80 s | none | Loctite 130-165 C, Indium 130-170 C, optional at Indium |
| Peak | 205 C at 215 s | 205 C at 180 s | 205 (lowest floor) to 235 C |
| Above 183 C | about 47 s | about 47 s | 30 to 100 s |
| Cooling asked | to 170 C at 0.9 C/s | to 170 C at 0.9 C/s | at most 4 (AIM) or 6 (Indium) |

Why: the soak lies inside both Loctite's and Indium's windows. 205 C is the lowest peak any of these sheets
recommends (Indium6.5R and Loctite). It is under the range Kester, AIM and NC-SMQ92J recommend, which starts at
210 C; a board that runs 5 C or more above the sensors would be inside theirs too. The straight ramp is for
small, even boards and rests on Indium, which makes the soak optional and gives an average ramp to the peak. Its
step at 100 C is on the straight line and is ours, for a hot oven.

## Lead-free: SAC305 and SAC305 RAMP

Sn96.5/Ag3/Cu0.5. The sources give 217 to 220 C for melting.

### What the sheets publish

| Sheet | Ramp, C/s | Soak | Time above 217 C | Peak, C |
| --- | --- | --- | --- | --- |
| Chip Quik SMD291SNL, AMTECH-made "SynTECH-LF" sheet | under 2.0 | 140-200 C, 60-90 s | 30-60 s (its "reflow time"; liquidus marked at 219 C) | 230-249 |
| Chip Quik SMD291SNL, own sheet | - | 150-175 C over 90 s (from its points) | 60 s (from its points) | 249 |
| Kester NP505-HR | under 2.5 | 60-120 s typical (range only drawn) | 45-90 s (its "reflow zone"; no liquidus stated) | 235-250 |
| Indium8.9HF | 1.0-1.5 (0.5-2.5) | optional, 140-160 C, 20-60 s (140-170 C, 30-120 s) | 45-60 s (30-100) | 230-260 (230-262) |
| Indium5.1AT | 0.5-2.5 (0.5-1 ideal) | ramp to spike preferred; optional 20-30 s just under melting, or 200-210 C up to 2 min | 30-100 s (45-60 ideal) | about 232-247 ideal (our sum from 15-30 C over melting) |
| AIM lead-free supplement | 1-3 | 150-200 C, 30-90 s, or none for ramp to spike | 30-90 s | 230-250 |
| AIM NC520 | 2 max | 150-175 C, 15-45 s (short) or 60-90 s (long) | 45-60 s (short), 45-75 s (long) | 230-245 |
| Loctite GC 10 | - | 150-200 C window (text) | - | ~243-262 (four drawn curves) |
| MG 4900P | 2.5 max (text, for forced-air convection with 8 or more zones) | picture: ~120 to 200 C, ~90 to 270 s | - | ~225 (picture) |

Chip Quik's own SMD291SNL sheet draws (seconds, C): (0, 25), (90, 150), (180, 175), (210, 217), (240, 249),
(270, 217). Its two sheets for that one part number disagree on the soak range and the shape.

**Where they disagree:** peak ceiling 245 to 262 C; time above liquidus 30 to 100 s overall, with AMTECH's "reflow
time" ending at 60; soak windows 140-160, 150-175, 140-200, 150-200 and 200-210 C; ramp ceiling 2 to 3 C/s; cooling
ceiling 4 to 6 C/s. The peak floor is mostly 230 C (Kester starts at 235). MG's ~225 C drawn curve is the only one
below 230 C, and it is not offered as an option for heat-sensitive boards.

J-STD-020 sets moisture classification limits measured on the top of a package: 245 to 260 C for lead-free parts
and 220 or 235 C for tin-lead parts, by package size. A user must not exceed them; they are not an assembly recipe.
These figures come from a third-party reproduction of revision E; revision F was not read.

### Our choice, beside the board curve

The "board curve" is what we would ask for if the setpoint were the board temperature: the same shape with a peak
inside the published ranges. The oven runs the capped curve.

| Point | SAC305 board curve | SAC305 setpoint | SAC305 RAMP board curve | SAC305 RAMP setpoint |
| --- | --- | --- | --- | --- |
| End of first ramp | 150 C at 100 s | 150 C at 100 s | - | - |
| End of soak | 170 C at 180 s | 170 C at 180 s | - | - |
| Peak | 240 C at 250 s | **215 C** at 225 s | 240 C at 215 s | **215 C** at 190 s |
| After the peak | 200 C at 290 s | 180 C at 265 s | 200 C at 255 s | 180 C at 230 s |
| Above 217 C | about 46 s | never | about 46 s | never |

Why: two shapes, because Indium and AIM publish both a soak and a straight ramp, for boards with mixed thermal mass
and for small, even boards. AIM recommends the straight ramp for most boards; Indium5.1AT prefers it; Indium8.9HF
says to try it first. No sheet we read publishes a separate low-peak SAC305 profile (about 230 to 238 C), and under
the cap it would equal the normal one, so there is none.

## Low temperature: LOWTEMP SNBI

Sn42/Bi58, Sn42/Bi57.6/Ag0.4 and Sn42/Bi57/Ag1, melting at about 138 C. Chip Quik publishes the same temperature
and time labels for Sn42/Bi58 and Bi57.6/Ag0.4 (we compared the labels, not the drawn line). Indium covers all
three with one sheet and one profile. So there is one entry.

### What the sheets publish

| Sheet and paste | Ramp, C/s | Soak | Time above 138 C | Peak, C |
| --- | --- | --- | --- | --- |
| Chip Quik, Bi57.6/Ag0.4 and Sn42/Bi58 (picture) | ~0.7 to preheat | 90 to 130 C over 90 s | 60 s | 165 |
| Indium5.7LT-1 (profile drawn for Bi57/Ag1) | 0.5-1, linear | none | ~3.5 min (picture) | 25-45 C above melting; text says 175 shown, drawn ~170 |
| Kester NP505-LT, Bi57/Ag1 | 0.7-2.0 | 110-125 C, 80-100 s | 80-100 s, target 90 | 175-190 |
| MG 4902P, Bi57/Ag1 | 2.5 max (figure: preheat 1 max) | 110-139 C, ~55 s (picture) | 60-90 s | 160-180 (drawn ~184) |
| BBIEN LF-05, Sn42/Bi58 | 1-3 | 80-130 C, 60-120 s | 40-80 s (the sheet prints 180 C here, probably a typo for 138) | 170 plus or minus 5 |

Chip Quik's points (seconds, C) are (0, 25), (90, 90), (180, 130), (210, 138), (240, 165), (270, 138).

**Where they disagree:** peak 165 to 190 C; time above liquidus from 40 s to about 3.5 minutes; soak from none to
80-130 C; ramp ceiling from 0.5-1 to 2-3 C/s.

### Our choice, beside the published curve

| Point | Chip Quik's published curve | Our setpoint |
| --- | --- | --- |
| Preheat | 90 C at 90 s | 90 C at 90 s |
| Soak end | 130 C at 180 s | 130 C at 180 s |
| Melting | 138 C at 210 s | 138 C at 210 s |
| Peak | 165 C at 240 s | 165 C at 240 s |
| Back to melting | 138 C at 270 s (60 s above) | 138 C at 270 s (60 s above) |

Why: this is Chip Quik's published curve. Its 165 C is at the low end of what the sheets publish, though not under
all of them: MG's range starts at 160 C, and Indium's "25 to 45 C above melting" is 163 to 183 C (its text says 175 C
is shown, its drawing reaches about 170 C). BBIEN gives 165 to 175 C. A low peak fits a board that runs hotter than
the sensors. **Kester starts at 175 C, so for its Bi57/Ag1 paste this profile is under the maker's range unless the
board runs that much hotter.** A value near 175 C would sit inside more of the ranges; we chose the low end. The
earlier LOWTEMP built-in peaked at 180 C.

## What would lift the 215 C cap

A thermocouple on a real board, logged against both oven sensors through a run with the capped curve. That gives the
difference between board and sensors near the peak, and how it varies across the drawer. The bench runs of
2026-12-24 had no thermocouple and no solder on the board, so that measurement is still to be made. When it is, the
cap and the setpoints go back to the project owner with the numbers. No curve changes before that.

## What was left out

- **Chip Quik NC191AX50** (the earlier built-in). It is Sn63/Pb37 paste, so SN63PB37 covers it. Its 235 C peak is at
  or above every other maker's top, its first ramp of 2.5 C/s is over Kester's, AIM's and Loctite's limits, and held
  to 215 C it is nearly a duplicate. To run it anyway, held to 215 C, enter it as a custom profile; see below.
- **A separate SN60PB40 entry** (the other earlier built-in): no maker's profile for it was found.
- **A low-peak SAC305 profile:** nobody we read publishes one.
- **A second low-temperature shape:** only Indium publishes a straight ramp.
- **A mid-temperature profile (Sn64/Bi35/Ag1):** only two weak sources were found
  ([BBIEN LF-03](https://www.bbiensolder.com/Content/ue/net/upload//6361377008611094967869172.pdf) and a
  [JF Solder web page](https://jfsolder.com/product-3-3-mid-temperature-solder-paste-en/146124/)), and the second has
  visibly scrambled columns. Use a custom profile.
- **A drying bake:** the shortest user bake found is 3 h at 125 C, in a
  [third-party reproduction of the J-STD-033 tables](https://eesemi.com/baketables.htm) with no revision stated. A
  profile holds at most 80 minutes; the manual hold with its timer already does this.

### Chip Quik NC191AX50 as a custom profile

The sheet's labeled points, as board temperatures: 25 C at 0 s, 100 C at 30 s, 150 C at 120 s, 183 C at 150 s,
235 C at 210 s, 183 C at 240 s. As serial steps for slot 1, with the peak entered as 215 C:

    import steps 1 100.0/30,150.0/90,183.0/30,215.0/60,183.0/30

The sheet's 235 C peak is a **board** temperature; 215 C is the most any built-in asks for at the sensors. This is
exactly the curve of the earlier built-in. Nothing here has been tested on an oven. The run summary takes a custom
profile's melting point from its peak: with this 215 C peak it shows 183 C, which is right for this paste. A peak of
230 C or more would show 217 C.

## After an update from the earlier firmware

| The oven had chosen | It now runs |
| --- | --- |
| SN63PB37 | SN63PB37, new curve |
| SN60PB40 or NC191AX50 | SN63PB37 (same solder family, lower peak) |
| SAC305 | SAC305, new curve |
| LOWTEMP | LOWTEMP SNBI, new curve, with a lower peak |
| CUSTOM 1 to 8 | the same custom slot |

Custom slots that were saved do not change. A slot that was never saved is a copy of SAC305, so it follows the new
curve only on an oven with no saved customs, or after a factory reset: saving any one slot writes all eight, so an
oven that has done that keeps the old SAC305 copy in the untouched slots. Going back to the older firmware, a saved
choice of SN63PB37 RAMP or SAC305 RAMP shows as SAC305.

## Falling to a lower plateau

A custom profile may step down and hold, or dip and rise again: heat stays allowed to the end of the last step after
the peak that holds or rises. The heater cannot hurry a fall, and the profile clock does not wait for one, so a down
step shorter than the time the oven needs eats into the plateau after it. About how long this oven takes, from a long
hold at the upper temperature to within 2 C of the lower one, heater off:

| From, to (C) | PROFILE FAN 100 % | PROFILE FAN 33 % |
| --- | --- | --- |
| 230 to 150 | 87 s | 187 s |
| 215 to 150 | 72 s | 153 s |
| 200 to 180 | 19 s | 41 s |
| 200 to 150 | 56 s | 119 s |
| 200 to 100 | 175 s | 370 s |
| 150 to 100 | 90 s | 196 s |

One oven, in shown degrees (the temperature scale may read up to 16 % low). Above 150 C is extrapolated. These are
worked out from a model fitted to this oven's logs, with 33 % taken as a third of the full fan; they were not timed
on the oven.

**Run AUTO TUNE before using a profile with a plateau or a second rise after its peak** (SETUP > AUTO TUNE from a
cold oven, and check that it shows SAVED). With the built-in heater model constants such a run can stop partway
although nothing is wrong. The screen then shows `STOP`, `NOT HEATING`, `BOTH` and `PRESS OK`, the buzzer beeps three
times and the serial port sends `# stop NO_RISE BOTH`. The heater is off and the fan runs. OK acknowledges the stop
and returns to MAIN MENU; the run is over and does not resume.

In simulation of 200 C followed by a 150 C plateau, started cold, with the built-in constants, this stopped 40 of 398
runs that got past the peak (10 %) with a fan as weak as this oven's, and 102 of 396 (26 %) with a stronger one. No
run stopped falsely with ideal constants for each simulated oven (the values it was built from, not what `tune`
fits), or with this oven's tuned constants on a simulated oven built from them
(`tests/test_heat_model.c`).

## Results on the simulated ovens

These compare the five curves above with the five they replace, under the same control code. The curves they replace
are run as custom profiles, so on the rows with own constants, a tuned oven's, only the five new ones have the two
powers ahead of a bend (docs/CONTROL_STRATEGY.md). **They are simulations**: ovens fitted to one heated run of a real
oven, with no board in them. They say how the control follows each curve, not what a board reaches.

**All stop counts here, in every table, are from simulation.** One oven has run on the bench (a 75 C hold, a tuning
run and the five built-ins, with no stop), which does not say how often other ovens stop.

Every run in the first two tables starts from a cold oven. For an oven still warm from the last run, see "Started on
a warm oven" below; "What this leaves open" in docs/CONTROL_STRATEGY.md has other restarts.

Each curve ran 234 times: 26 ovens, the right side given 1.15, 1.25 or 1.40 times the heat of the left, and heating
power of 0.81, 1.00 or 1.15 of rated (line voltage). "Built-in" constants are the heat model the firmware ships
with; "own" constants are what an ideal measurement of each oven would give. Peak error is the highest average
shown, less the curve's peak. Lag is the most the average was under the setpoint up to the peak. Hot side is the
hotter side's highest air temperature less the peak. Peak error, lag and the hot side median cover runs that did not
stop; the hot side maximum covers all runs. All in C.

| Constants | Curve | Stops of 234 (causes) | Peak error median / min / max | Lag median / max | Hot side median / max |
| --- | --- | --- | --- | --- | --- |
| built-in | old SN63PB37 | 63 (3 no rise, 48 disagree, 12 cannot follow) | -5.5 / -30.0 / +2.6 | 13.2 / 36.6 | 14.2 / 35.7 |
| built-in | SN63PB37 | **72** (6 no rise, 66 disagree) | -2.1 / -31.7 / +2.5 | 8.9 / 32.7 | 17.0 / 33.6 |
| built-in | old SN60PB40 | 74 (3 no rise, 59 disagree, 12 cannot follow) | -4.7 / -29.3 / +3.2 | 11.2 / 34.6 | 14.7 / 36.1 |
| built-in | SN63PB37 RAMP | 69 (66 disagree, 3 cannot follow) | -2.2 / -29.8 / +2.9 | 6.9 / 31.8 | 16.3 / 31.3 |
| built-in | old SAC305 | 79 (3 no rise, 67 disagree, 9 cannot follow) | -3.3 / -36.2 / +3.8 | 9.4 / 39.5 | 15.4 / 37.0 |
| built-in | SAC305 | 78 (9 no rise, 69 disagree) | -2.0 / -36.6 / +2.6 | 10.0 / 37.3 | 17.3 / 33.1 |
| built-in | old LOWTEMP | 9 (1 above target, 8 no rise) | -1.5 / -20.7 / +2.8 | 6.8 / 22.7 | 18.0 / 37.4 |
| built-in | LOWTEMP SNBI | 3 (no rise) | -1.5 / -9.4 / +1.3 | 5.2 / 11.8 | 16.7 / 32.7 |
| built-in | old NC191AX50 | 80 (9 no rise, 71 disagree) | -0.6 / -36.3 / +1.7 | 15.3 / 37.1 | 17.7 / 27.6 |
| built-in | SAC305 RAMP | 77 (2 no rise, 72 disagree, 3 cannot follow) | -2.3 / -36.2 / +2.6 | 6.6 / 37.9 | 16.9 / 32.4 |
| own | old SN63PB37 | 63 (54 disagree, 9 cannot follow) | -3.7 / -34.9 / +0.4 | 13.4 / 39.4 | 16.2 / 36.4 |
| own | SN63PB37 | **71** (disagree) | -0.3 / -30.2 / +2.0 | 6.2 / 31.0 | 18.6 / 33.7 |
| own | old SN60PB40 | 68 (61 disagree, 7 cannot follow) | -2.6 / -37.2 / +1.8 | 9.8 / 40.0 | 16.9 / 33.8 |
| own | SN63PB37 RAMP | **72** (disagree) | -0.1 / -37.4 / +2.0 | 5.7 / 38.8 | 18.7 / 30.8 |
| own | old SAC305 | 75 (67 disagree, 8 cannot follow) | -0.9 / -37.7 / +2.7 | 7.7 / 40.0 | 17.8 / 34.3 |
| own | SAC305 | 72 (disagree) | -0.2 / -34.7 / +2.0 | 6.6 / 35.3 | 19.2 / 31.5 |
| own | old LOWTEMP | 2 (above target) | 0.2 / -20.0 / +2.3 | 4.9 / 21.9 | 20.5 / 36.6 |
| own | LOWTEMP SNBI | 0 | 0.3 / -8.6 / +1.7 | 4.3 / 10.6 | 18.5 / 32.8 |
| own | old NC191AX50 | 74 (disagree) | 0.4 / -35.3 / +1.8 | 15.3 / 35.9 | 18.7 / 28.2 |
| own | SAC305 RAMP | **75** (72 disagree, 3 cannot follow) | -0.3 / -34.9 / +2.4 | 5.7 / 36.5 | 19.4 / 31.5 |

What this shows:

- The new curves are followed more closely: the median lag is smaller in every pair but SAC305 with built-in
  constants.
- A run can finish well under its peak without stopping: up to 37 C under on some simulated ovens. A profile stops
  with CANNOT FOLLOW only beyond 40 C.
- **Four rows stop more often than the curve they replace** (bold): SN63PB37 with built-in constants by nine runs;
  with own constants SN63PB37 by eight, SN63PB37 RAMP by four and SAC305 RAMP by one. Planning the climb into the
  peak added many of them: an oven with its sides 1.40 apart now gets hot enough to pass 60 C between them.
  - With own constants every stop from cold is the oven's limit: sides 1.40 apart, or an oven too weak for the peak
    at that line voltage. SN63PB37's and its RAMP's extra stops are all the 60 C between-sides limit at side ratio
    1.40 (17 and 11 runs stop only with the new curve there, and 9 and 7 only with the old one across all three
    ratios).
  - With built-in constants, some stops are not explained by the oven: NO RISE, on old and new curves. There are
    more of them with SN63PB37 (6 against 3) and SAC305 (9 against 3), and fewer with the two RAMPs (0 against 3, and
    2 against 9) and LOWTEMP SNBI (3 against 8). With the oven's own constants there are none from cold.
  - No curve or limit was adjusted to change these numbers.

### A pause in the middle of a ramp

Pausing turns the heater off, but the elements still hold heat. On some simulated ovens a side then coasts more than
30 C above the highest temperature asked for, and the run stops with ABOVE TARGET. The old curves do this too. Each
curve was paused for 100 s, asked for at every 10 s from 10 to 230 s, with own constants, side ratio 1.25, rated
power, on 26 ovens:

| Curve | Stops (one per oven and instant) | Ovens affected | Stopping pauses were asked at |
| --- | --- | --- | --- |
| old SN63PB37 | 24 (23 above target, 1 cannot follow) | 9 | 30 to 190 s |
| SN63PB37 | 20 (above target) | 4 | 30 to 90 s |
| old SN60PB40 | 22 (21 above target, 1 cannot follow) | 8 | 30 to 190 s |
| SN63PB37 RAMP | 31 (above target) | 3 | 30 to 130 s |
| old SAC305 | 26 (24 above target, 2 cannot follow) | 7 | 30 to 190 s |
| SAC305 | 25 (above target) | 4 | 20 to 100 s |
| old LOWTEMP | 0 | 0 | - |
| LOWTEMP SNBI | 0 | 0 | - |
| old NC191AX50 | 25 (above target) | 11 | 30 to 140 s |
| SAC305 RAMP | 33 (32 above target, 1 cannot follow) | 4 | 30 to 140 s |

The straight ramps stop more often under a pause than the curves they replace, though on fewer ovens.

To repeat the tables here: `make build/host/builtin_ovens && build/host/builtin_ovens` (source:
`tests/builtin_ovens.c`). It prints where a curve stops more often than the one it replaces, and exits with an
error only if a new curve, with own constants, stops for something the oven's limit does not explain.

### Started on a warm oven

**Several new curves stop falsely with NO RISE on a warm oven more often than the ones they replace.** Each run here
is a 150 C hold that ends well, then a curve started 10 s to 20 minutes after the hold is turned off. The second run
starts from the drift the hold learned, as the firmware does after a run that ended well. A hold stands in for the run
before; a tuning run before the profile was not simulated. Each cell is **NO RISE stops / all stops**, of 627 runs
with built-in constants and 687 with own constants.

| Constants | Curve | 10 s after | 1 min | 5 min | 20 min |
| --- | --- | --- | --- | --- | --- |
| built-in | old SN63PB37 | 79 / 214 | 0 / 153 | 0 / 160 | 0 / 156 |
| built-in | SN63PB37 | 70 / 220 | 6 / 164 | 2 / 169 | 6 / 166 |
| built-in | old SN60PB40 | 79 / 239 | 0 / 183 | 0 / 186 | 0 / 187 |
| built-in | SN63PB37 RAMP | 55 / 214 | 0 / 171 | 1 / 170 | 0 / 174 |
| built-in | old SAC305 | 71 / 246 | 0 / 197 | 0 / 198 | 0 / 196 |
| built-in | SAC305 | 60 / 223 | 1 / 180 | 7 / 184 | 8 / 185 |
| built-in | old LOWTEMP | 71 / 71 | 4 / 4 | 8 / 8 | 9 / 9 |
| built-in | LOWTEMP SNBI | 53 / 53 | 3 / 3 | 1 / 1 | 0 / 0 |
| built-in | old NC191AX50 | 4 / 189 | 6 / 191 | 7 / 192 | 9 / 192 |
| built-in | SAC305 RAMP | 53 / 234 | 1 / 190 | 1 / 190 | 0 / 189 |
| own | old SN63PB37 | 0 / 178 | 0 / 180 | 0 / 179 | 0 / 177 |
| own | SN63PB37 | 0 / 195 | 0 / 197 | 0 / 197 | 0 / 197 |
| own | old SN60PB40 | 0 / 194 | 0 / 191 | 0 / 195 | 0 / 195 |
| own | SN63PB37 RAMP | 0 / 192 | 0 / 195 | 0 / 198 | 0 / 198 |
| own | old SAC305 | 0 / 213 | 0 / 211 | 0 / 213 | 0 / 213 |
| own | SAC305 | 0 / 201 | 0 / 201 | 0 / 201 | 0 / 201 |
| own | old LOWTEMP | 0 / 6 | 0 / 7 | 0 / 4 | 0 / 7 |
| own | LOWTEMP SNBI | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| own | old NC191AX50 | 0 / 207 | 0 / 207 | 0 / 207 | 0 / 207 |
| own | SAC305 RAMP | 0 / 220 | 0 / 210 | 0 / 210 | 0 / 210 |

- **SN63PB37**, the profile meant to be run first:
  - With own constants neither the old nor the new curve has a NO RISE stop. The new curve stops 17 to 20 more times
    of 687. All its stops are at side ratio 1.40; at 1.15 and 1.25 it has none, where the old one has 18 at each
    gap.
  - With built-in constants it stops falsely less often than the old one 10 s after the hold (70 against 79) and more
    often later: 6, 2 and 6 against none at 1, 5 and 20 minutes. All stops together are 6 to 11 more, all of them at
    side ratio 1.40: at 1.15 and 1.25 there are fewer than with the old curve.
- With own constants no curve, old or new, has a NO RISE stop on a warm oven.
- With built-in constants every case of SAC305 at 5 and 20 minutes was one simulated oven at 1.15 of rated power
  (looked at before the climb into the peak was planned; the counts at 5 and 20 minutes are the same). From
  cold, too, the new SAC305 stops this way more often than the old one (9 against 3 of 234, above).
- The heater is off after each of these stops.
- Why, for SAC305: the new curve asks for 150 C at 100 s, where the old one asked for 120 C at 90 s. It heats harder
  on the first ramp and is stopped by the same NO RISE rule that stops a repeated 150 C hold on these ovens (0, 8 and
  15 of 627 at 1, 5 and 20 minutes with built-in constants). This cost is accepted; the curve was not changed to remove
  it.

The runs are 26 ovens, the right side given 1.15, 1.25 or 1.40 times the heat of the left, heating power of 0.81,
1.00 or 1.15 of rated, and fan losses of 0.008, 0.010 and 0.022 /s. Only runs whose hold ended well are counted.
`tests/builtin_ovens.c` prints these counts, with the stops at side ratio 1.15 or 1.25 apart; `make test` holds the
built-in NO RISE counts for SAC305 under a bound (`tests/test_heat_model.c`).

## Sources

Revision as printed on the copy read; every one read on 2026-12-24.

Leaded:

- [Kester EP256, rev 21Sep09](https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/876/EP256_Global_(21Sep09)%5B1%5D.pdf)
- [Kester EP256, newer undated sheet](https://cdn.shopify.com/s/files/1/2225/4317/files/TDS_EP256_Solder_Paste.pdf)
- [AIM NC254, Sn62 and Sn63, no revision date noted](https://farnell.com/datasheets/1770478.pdf)
- [Indium6.5R, Form 100151 R2, 2025](https://assets.testequity.com/te1/Documents/pdf/Indium/Indium_6.5RSeries_DataSheet_0425.pdf)
- [Indium NC-SMQ92J, Form 97703 R13, 2018](https://assets.testequity.com/te1/Documents/pdf/Indium.ncsmq92j.datasheet.pdf)
- [Loctite MP 218, September 2016](https://www.farnell.com/datasheets/2892082.pdf)
- [MG Chemicals 4860P, ver. 4.0, 24 September 2025](https://mgchemicals.com/downloads/tds/tds-4860p.pdf)
- [Chip Quik NC191AX50, rev 1.1, 2020 (Internet Archive copy of 2024-07-14)](https://web.archive.org/web/20240714070515id_/http://www.chipquik.com/datasheets/NC191AX50.pdf)
- [Chip Quik SMD291AX, rev 1.5 (Internet Archive copy)](https://web.archive.org/web/20250805135700id_/http://www.chipquik.com/datasheets/SMD291AX.pdf)
  and [TS391AX, rev 1.2 (distributor copy)](https://akizukidenshi.com/goodsaffix/TS391AX.pdf): the same curve labels
  as NC191AX50, so these are not three independent confirmations.
- [AMTECH NC-559-ASM, rev June 14, 2022](https://static.mercateo.com/76/4ec93a8d8fb44f73b3366f501184b2d8/pdf/Technisches%20Datenblatt%20NC-559-ASM-TF.pdf)
  (alloys and melting points only)

SAC305:

- [Chip Quik SMD291SNL, AMTECH-made sheet, Rev 05/10 (mirror)](https://www.electrokit.com/upload/product/41012/41012958/SMD291SNLSMD291SNL10-DS.pdf)
- [Chip Quik SMD291SNL, rev 1.0, 1994-2015 (mirror)](https://static.datasheets.com/doc/9197116-chip-quik-smd291snl-ds.pdf)
- [Kester NP505-HR, issue 20 October 2021 (distributor copy)](https://gotopac.com/mwdownloads/download/link/id/1849)
- [Indium8.9HF, T5/T6, 99211 R6, 2026](https://www.indium.com/wp-content/uploads/2025/01/Indium8.9HF-T5-and-T6-Powders-PDS-99211-R6-1.pdf)
  and [T3/T4, 98485 R26, 2024](https://www.indium.com/wp-content/uploads/2025/01/Indium8.9HF-Pb-Free-Solder-Paste-PDS-98485-G-A4-R26.pdf)
- [Indium5.1AT, 98153 R9, 2020](https://www.indium.com/wp-content/uploads/2025/03/Indium5.1AT-Pb-Free-Solder-Paste-PDS-98153-A4-R9-1.pdf)
- [AIM lead-free reflow profile supplement, Rev 4](https://www.aimsolder.com/wp-content/uploads/reflow_profile_supplement_-_lead-free_solder_paste.pdf)
- [AIM NC520 SAC305, Rev 7, 11/15 (distributor copy)](https://res.cloudinary.com/iwh/image/upload/q_auto,g_center/assets/1/26/AIM-Solder_NC520-SAC305_Technical-Data-Sheet_0324.pdf)
- [Loctite GC 10, March 2019](https://www.farnell.com/datasheets/2828212.pdf)
- [MG Chemicals 4900P, ver. 4.0, 02 October 2025](https://www.mgchemicals.com/downloads/tds/tds-4900p.pdf)
- [J-STD-020 revision E values as reproduced by Mercury Systems, Rev. 3, 7 August 2025](https://www.mrcy.com/download_file/5829beb4-99ba-4288-b426-cde76d6991c6/1984)

Low temperature:

- Chip Quik, Bi57.6/Ag0.4 (distributor copies):
  [SMDLTLFP60T4, rev 1.3, 2022](https://datasheet.sic-components.com/SMDLTLFP60T4.pdf),
  [TS991LT500T4C, rev 1.1](https://mouser.com/datasheet/2/73/TS991LT500T4C-3535558.pdf),
  [TS391LT, rev 1.0, 2017](https://datasheet.chipsmall.com/TS391LT/525968.pdf)
- [Chip Quik, Sn42/Bi58, smdltlfp10t5, rev 1.0 (distributor copy)](https://pim.galco.com/Manufacturer/Chip%20Quik/TechDocument/Data%20Sheet/sold_remall_smdltlfp10t5_dat.pdf)
- [Indium5.7LT-1, Form 99375 R5, 2023](https://www.indium.com/wp-content/uploads/2025/01/Indium5.7LT-1-Low-Temp-Solder-Paste-PDS-99375-R5.pdf)
- [Kester NP505-LT, issue 07 January 2021 (distributor mirror)](https://mx.gotopac.com/mwdownloads/download/link/id/1850)
- [MG Chemicals 4902P, ver. 3.1, 29 April 2026](https://mgchemicals.com/downloads/tds/tds-4902p.pdf)
- [BBIEN LF-05, no revision seen](https://www.bbiensolder.com/Content/ue/net/upload//6361359048470273636300300.pdf)
