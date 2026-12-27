# T-962 V2 firmware

Custom firmware for the Puhui T-962 V2 reflow oven, the one with an STM32 on the controller board. It runs on the
stock hardware with no mods. The older T-962 with the LPC chip needs
[different firmware](https://github.com/UnifiedEngineering/T-962-improvements).

![Set and measured temperature during a run](docs/images/reflow-run.svg)

That's a run from my oven with MG 4860P leaded paste. The dashed line is the profile and the blue line is what the oven did.

The heater is run from a thermal model of the oven, which works a lot better than switching it on and off around a
setpoint because these elements keep heating for a while after you cut the power. AUTO TUNE fits the model to your oven.

There are five built-in profiles and eight slots for your own, a bake mode with a timer, a serial port for logging, and
a small PC program for editing profiles. When a run finishes it can beep the Mario theme at you.

| | |
| :---: | :---: |
| ![Main menu](docs/images/screen-menu.png) | ![Selecting a profile](docs/images/screen-profile.png) |
| ![During a run](docs/images/screen-run.png) | ![Result after a run](docs/images/screen-result.png) |

So far it has only been used on one oven, with leaded paste. Nobody has tried lead-free on it yet. Puhui may have
changed the board between batches, so compare yours with the pinout below before flashing.

Don't leave the oven running unattended. If the heater driver fails shorted, no firmware can turn it off. The screen
will say `STOP - UNPLUG`, and you have to pull the plug.

## Building

On Debian or Ubuntu:

```bash
sudo apt install git make gcc-arm-none-eabi libnewlib-arm-none-eabi openocd
git clone https://github.com/eltron247/T-962_Reflow_V2_Custom_Firmware-.git t962-v2
cd t962-v2
make CROSS=arm-none-eabi-
```

This gives you `build/fw.bin`. To run the tests (no oven needed), use `make test CROSS=arm-none-eabi-`.

## Flashing

You need an ST-Link. The cheap red USB stick works.

Unplug the oven from the wall and leave it unplugged the whole time the ST-Link is connected. The debug header is P1,
the 20-pin one ([pinout](Media/Screenshot%202026-04-19%20221250.png)):

| ST-Link | P1 |
| --- | --- |
| 3.3V | 1 |
| SWDIO | 7 |
| SWCLK | 9 |
| GND | 4 |

The stick powers the board through the 3.3V pin. Some other ST-Links only sense voltage there, and then you have to
supply 3.3V yourself.

Save a copy of the factory firmware first:

```bash
openocd -f interface/stlink.cfg -f target/stm32f1x.cfg \
  -c "init; reset halt; flash read_bank 0 factory.bin; shutdown"
```

My chip wasn't read-protected. If yours is, you can't make a copy, and unlocking it wipes the factory firmware.

Then flash the new one:

```bash
openocd -f interface/stlink.cfg -f target/stm32f1x.cfg \
  -c "program build/fw.bin 0x08000000 verify reset exit"
```

If it drops out partway, check your wires and run it again. That happened to me and the second try was fine.

Flashing a newer version later doesn't touch your settings or profiles, but back them up with the PC program anyway.
Writing `factory.bin` the same way should get you back to stock. I haven't tried that.

## Setting it up

### AUTO TUNE

Do this first. The oven has to be completely cold, so leave it switched off for at least two hours, then turn it on and
go to SETUP > AUTO TUNE. It heats and cools for about 8 minutes and should finish with SAVED.

### UNIFIED OFFSET

The probes read the air, and on my oven the board runs about 16 °C cooler than that at reflow temperature. UNIFIED OFFSET
corrects for it, so the profiles and the display are in board temperature.

To find yours, leave the offset at 0, put some paste on a scrap board and run a profile. Watch for the paste to melt and
note what ACT says at that moment. The offset is the melting point minus that number. Leaded paste melts at 183 °C, so
if ACT says 199, set it to -16.

This works for leaded and lead-free. The correction shrinks at lower temperatures, so with low-temp paste use
(melting point - ACT) × 175 / (ACT - 25) instead.

## Running a board

Pick a profile under SELECT PROFILE, put the board in the middle of the drawer, and choose RUN REFLOW PROFILE. You can
abort at any point. Afterwards you get the peak temperature and the time spent above melting, and it keeps showing the
temperature while the oven cools. Let the solder set before you pull the drawer out.

For drying parts, use BAKE/MANUAL MODE. It holds one temperature for up to 12 hours.

## Profiles

| Built-in | Paste | Melts | Peak |
| --- | --- | ---: | ---: |
| SN63PB37 | leaded | 183 °C | 205 °C |
| SN63PB37 RAMP | leaded, no soak | 183 °C | 205 °C |
| LOWTEMP SNBI | tin-bismuth | 138 °C | 165 °C |
| SAC305 | lead-free | 217 °C | 215 °C |
| SAC305 RAMP | lead-free, no soak | 217 °C | 215 °C |

The RAMP versions go straight up to the peak and are meant for small boards.

As you can see, the SAC305 profiles don't get hot enough to melt SAC305. Their peak was kept low on purpose before the
offset existed. For lead-free you'll need a custom profile with a higher peak. With my offset the most you can ask for is
238 °C, and the hot side of the oven may trip the over-temperature stop before it gets there. There are some simulated
numbers in the [user guide](docs/USER_GUIDE.md#how-high-a-peak).

[tools/profiles](tools/profiles) has 24 profiles, mostly taken from the data sheets of Kester, AIM, Indium, MG Chemicals,
Chip Quik and a few others. Only a handful have been run on a real oven, and each file says if it has. Check the peak
against your paste's data sheet before using one. [PROFILES.md](docs/PROFILES.md) explains where the numbers come from.

## PC program

![PC program](docs/images/pc-program.png)

You can edit profiles and send them to the oven, back up and restore the settings, and start AUTO TUNE. You can stop a
run from it, but you have to start one at the oven.

On Linux:

```bash
sudo apt install python3-tk python3-serial
python3 tools/t962_gui.py
```

On Windows, install Python from [python.org](https://www.python.org/downloads/) (keep "tcl/tk and IDLE" ticked), run
`py -m pip install pyserial`, then double-click `tools\t962_gui.pyw`. I've only run the Windows version under Wine.

You need a 3.3V USB serial adapter on P9:

| Adapter | P9 |
| --- | --- |
| TX | 1 |
| RX | 2 |
| GND | 4 |

Leave pin 3 alone, it's the board's 3.3V. The adapter stays connected while the oven is plugged in, so make sure your P9
is isolated from mains before you hook it up to a computer.

If you'd rather use a terminal, there's also `tools/t962.py`:

```bash
python3 tools/t962.py log oven.csv
python3 tools/t962.py cmd help
```

Only one program can have the port open at a time.

## When it stops

If something looks wrong, the oven turns the heater off, runs the fan and shows one of these. Press OK to clear it once
the problem is gone.

| Screen | Meaning |
| --- | --- |
| OVER TEMPERATURE | a probe went over 280 °C |
| ABOVE SETPOINT | one side is 30 °C over the highest temperature asked for; pausing halfway up a ramp can do this |
| NOT HEATING | heater is on but the temperature isn't following; run AUTO TUNE if you haven't |
| HEATER STUCK ON | it's heating with the heater turned off, so unplug it |
| SIDES DISAGREE | left and right are more than 60 °C apart |
| SENSOR FAULT | a probe failed or its reading froze |
| COLD JUNCTION | the temperature sensor on the controller board failed, or the board is too hot |
| CANNOT FOLLOW | it was more than 40 °C short at the peak |
| TIME LIMIT | the run took too long |
| anything ending in RESET | the controller crashed or restarted |

You may also see SIDES APART while it cools. The fan blows on the left side, so that side drops faster. It's normal and
the run keeps going.

## Other docs

- [USER_GUIDE.md](docs/USER_GUIDE.md): more on the offset and AUTO TUNE
- [REFERENCE.md](docs/REFERENCE.md): every setting, screen and serial command
- [CONTROL_STRATEGY.md](docs/CONTROL_STRATEGY.md): how the heater control works
- [CHANGELOG.md](CHANGELOG.md)

## Credits

Forked from [KeithMcdorman's firmware](https://github.com/KeithMcdorman/T-962_Reflow_V2_Custom_Firmware-), which worked
out the board and got the first version running. The MIT license file there is cut short, so see [NOTICE](NOTICE)
before reusing any of this.
