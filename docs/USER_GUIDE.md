# User Guide

The [README](../README.md) has the overview, and the [reference](REFERENCE.md) has every screen and command.

## Unified offset

The probes are in the oven's air and read higher than the board does. SETUP > UNIFIED OFFSET, or serial
`setting 14 <C>`, sets by how much, so that the screen, the serial log and the profiles mean the board's temperature.
It is given at 200 C (392 F) and shrinks to nothing at 25 C: a temperature T above 25 C is shown as
T + offset * (T - 25) / 175, and one at or below 25 C as it is. It goes from -30.0 to 30.0 C, in steps of 0.5 C on
the oven and 0.1 C over serial. It is 0.0 as shipped and after FACTORY RESET, and AUTO TUNE leaves it alone. With it
at 0.0 nothing is converted.

### How to measure it

With the offset at 0.0, run a profile with a piece of solder of a known alloy where the board goes, and watch it.
When it melts, read the average on the screen. The offset is the alloy's melting point minus that average: Sn63 melts
at 183 C, so if it melts while the screen reads 202, set -19.0. A reading taken at another temperature than 200 C is
close enough near it. The figure is right for a rising reflow. It may be too much for a long hold, since part of the
difference is the board lagging behind the air.

### What it changes

- A profile's setpoints and a BAKE setpoint are board temperatures. The oven heats until its sensors read what
  makes the board read that. Saved, exported and backed up numbers stay the ones you typed.
- Everything shown, logged and sent over serial is board temperature: MAIN MENU, the graphs, the running page, the
  result with its peak and time above melting, BAKE, the AUTO TUNE page, `values` and the log. Each side is shown
  moved by as much as the average is, so the gap between the sides is the measured one.
- LEFT and RIGHT GAIN and OFFSET, and DIAGNOSTICS, keep showing what the probes read, marked SENSOR when the offset
  is not 0.0. The cold junction and the CASE FAN temperature are not converted.
- The sensors' limits do not move: AUTO TUNE, the stops and their temperatures, and the 280 C trip.
- A setpoint never asks the sensors for more than 260 C. With a negative offset the highest board temperature is
  therefore lower (at -18.5 it is 235 C). A profile that asks for more is followed up to there and marked, for
  example MAX 235C, on SELECT PROFILE and on the running page; BAKE shows the limited setpoint with MAX; and the
  replies of `select profile`, `reflow` and `bake` end with `, limited to 235.1 C`. On a limited BAKE setpoint
  DOWN steps down from the number shown, and UP does not go past it.
- A negative offset makes the oven run hotter for the same numbers. At -18.5 the built-in SAC305 profiles' 215 C
  asks the sensors for 237 C, and is 215 C on the board, which does not melt SAC305 (217 C): raise the peak in a
  custom copy. A profile you had raised to make up for the board running cold is then raised twice.
- A serial log taken with an offset holds board temperatures. `tools/fit_heat_model.py` needs logs taken at 0.0.
- A run is counted at the offset it started with: changing it over serial while the oven cools ends the time above
  melting and the peak there. The result's graph, PK and time above melting stay as counted at the old offset, while
  ACT shows the new one.

### How high a peak

The limit does not say the oven gets there: the side that runs hotter can reach the 280 C trip first, and the run
stops. These figures are simulated, not measured, for one oven at -18.5, with the SAC305 236 profile
(`tools/profiles/12-ti-adc-sac305.txt`) and its peak changed (the 236.0 step and both 235.9 steps together):

- The highest peak with no stop in any case was 233 C. The hot side then came within 3 C of the trip.
- At 233, the left, cooler side was at 217 C or more for 30 to 39 s with the mains at rated voltage. At 232 that was
  27 to 39 s, at 228 it was 0 to 28 s, and at 224 the left side never got there. The range is over cold and warm
  starts and how far apart the sides run.
- With the mains 10 % low the left side never got to 217 C, at any of these peaks.
- A peak above 233 may end in a 280 C stop at the top of the run.

### Going back

- The previous firmware (2b67a7b) does not use the offset. Going back to it keeps the stored number only up to 20.0
  either way: beyond that it drops to 0 when that firmware saves.
- The PC program from before this change cannot back up this firmware.

## AUTO TUNE

SETUP > AUTO TUNE, or the serial command `tune`. About 8 minutes of heating and cooling, then the fit. It fits the
heater model to your oven, sets the two probe offsets and reports how the fan cools.
AUTO TUNE also turns on the pulses: with constants other than the built-in ones, a built-in profile plans two heater powers ahead of a flattening bend and falls less far behind there (simulated). Custom profiles run without the pulses.

### Before you run it

Switch the oven off and leave it switched off, with no run, for **at least 2 hours** first. Then switch it on and
start AUTO TUNE. There is nothing else to do: the oven reads its probes by itself in the first minute, with the
heater off. A tune started within that minute waits for it.

The wait matters. A probe's offset is what it reads away from the controller board in a cold oven. A board or a
chamber that is still a little warm can pass every check, and good offsets are then replaced by ones wrong by a few
degrees: one hour after a run the chamber was still about 4 C warm.

The readings are watched until the heater first comes on, and a side that moves more than a degree keeps its old
offset.

### Reading the result

The result shows SAVED, KEPT OLD or NOT SAVED on two views, and UP or DOWN turns between them: each side's offset
and the cooling, and the heater constants with the reason they were kept. SAVED opens on the offsets, the others on
the constants. OK leaves.

`L 0.0 KEPT` is a left offset that stayed 0.0. `R 0.0 NOW -11.2` is a right offset changed from 0.0 to -11.2. Under
a replaced side, `IF IT WAS OFF 2H` repeats the condition above. Under a kept side is the reason:

| Screen | Meaning |
| --- | --- |
| NOT A SWITCH-ON | The controller was reset, not switched on. Switch off, wait, switch on. |
| HEATED TOO SOON | The heater came on in the first minute. |
| READING MOVED | A probe or the cold junction changed while it was watched: not at room temperature. |
| BOARD OVER 35C | The controller board was warm (95F on a Fahrenheit display). |
| PROBE UNREADABLE | A reading of that probe failed. |
| CJ UNREADABLE | A reading of the cold junction failed, or it was too hot. |
| AT ZERO FLOOR | The probe reads nothing in a cold oven, so its error cannot be measured. |
| OVER 20C OFF | The offset needed is outside the setting's range (36F). |

A kept side with no reason passed its check, but the tune was not saved, so nothing changed. The offsets and the
constants are saved together or not at all. A tune that is stopped or refused changes nothing, and neither does one
whose fit was dropped because you saved a probe offset or gain while it ran: your value stays.

FALL is how fast the fan brought the oven down, on average. GAP is the most the two sides came apart while it did,
each counted from where it started. AUTO TUNE does not change PROFILE FAN: set that yourself in SETUP. Very small settings may not turn the fan at all.

On the serial line the same result reads, for example:

    # tune offset left 0.0 kept: at zero floor
    # tune offset right 0.0 now -11.2 C
    # tune offsets assume the oven was switched off for at least 2 hours before this switch-on
    # tune cooling: fan 100 %, fall 0.85 C/s, sides up to 38.0 C apart

### Putting an old value back

- An offset: SETUP > LEFT OFFSET or RIGHT OFFSET, or serial `setting 9 <C>` (left) and `setting 11 <C>` (right),
  with the old value the result showed.
- The heater constants: HEATER MODEL > RESTORE DEFAULTS, or serial `model default`, gives the built-in ones.
- Everything: SETUP > FACTORY RESET.
