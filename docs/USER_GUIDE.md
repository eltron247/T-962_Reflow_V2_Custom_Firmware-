# User Guide

See main README for overview.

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
