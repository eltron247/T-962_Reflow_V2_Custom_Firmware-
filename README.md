# T-962 V2 Reflow Oven Firmware

Custom firmware for the Puhui T-962 V2 (STM32 controller). Runs on the stock hardware, no modifications needed.

For the older T-962 with the LPC controller, use
[T-962-improvements](https://github.com/UnifiedEngineering/T-962-improvements).

![Set and measured temperature during one run](docs/images/reflow-run.svg)

*Logged from an oven running the MG 4860P profile, with UNIFIED OFFSET set to -16.*

[Features](#features) · [Status](#status) · [Safety](#safety) · [Install](#install) ·
[First-time setup](#first-time-setup) · [Running a board](#running-a-board) · [Profiles](#profiles) ·
[PC program](#pc-program) · [Stop messages](#stop-messages)

## Features

- Model predictive heater control
- AUTO TUNE, which fits the heater model to your oven
- UNIFIED OFFSET, which corrects for the difference between probe and board temperature
- 5 built-in profiles and 8 custom slots, editable on the oven or from a PC
- Live graph during a run, with peak and time above melting shown at the end
- Bake mode, up to 12 hours
- Automatic stop on probe faults, over-temperature and heater faults
- Serial logging and control at 115200 baud
- 10 finish tunes, including Mario, Zelda and Tetris

| Main menu | Select profile |
| :---: | :---: |
| ![Main menu](docs/images/screen-menu.png) | ![Select profile](docs/images/screen-profile.png) |
| **Running** | **Result** |
| ![Running](docs/images/screen-run.png) | ![Result](docs/images/screen-result.png) |

## Status

Tested on one oven with leaded paste. Lead-free and low-temperature pastes have not been tested. Other V2 ovens may
have a different board revision, so check the [wiring](#wiring) against yours before flashing.

## Safety

- Do not leave the oven unattended during a run. If the heater driver fails shorted, the firmware cannot turn the
  heater off. The screen shows `STOP - UNPLUG`. Unplug the oven.
- Unplug the oven from the mains before connecting an ST-Link, and keep it unplugged until the ST-Link is removed.

## Install

There are no prebuilt binaries. You need an ST-Link.

### Build

Debian or Ubuntu:

```bash
sudo apt install git make gcc-arm-none-eabi libnewlib-arm-none-eabi openocd
git clone https://github.com/eltron247/T-962_Reflow_V2_Custom_Firmware-.git t962-v2
cd t962-v2
make CROSS=arm-none-eabi-
```

Output: `build/fw.bin`

### Wiring

Connect to P1, the 20-pin debug header ([pinout](Media/Screenshot%202026-04-19%20221250.png)):

| ST-Link | P1 pin |
| --- | --- |
| 3.3 V | 1 |
| SWDIO | 7 |
| SWCLK | 9 |
| GND | 4 |

The USB stick type of ST-Link powers the board through the 3.3 V pin. If yours only senses voltage on that pin, power
the board from a separate 3.3 V supply.

### Flash

Back up the factory firmware:

```bash
openocd -f interface/stlink.cfg -f target/stm32f1x.cfg \
  -c "init; reset halt; flash read_bank 0 factory.bin; shutdown"
```

This fails if the chip is read-protected. Removing the protection erases the factory firmware.

Write the new firmware:

```bash
openocd -f interface/stlink.cfg -f target/stm32f1x.cfg \
  -c "program build/fw.bin 0x08000000 verify reset exit"
```

If the write is interrupted, run it again.

Settings and custom profiles are kept when you update. Make a backup with the [PC program](#pc-program) first.

To restore the factory firmware, write `factory.bin` with the same command (not tested).

## First-time setup

### 1. AUTO TUNE

1. Switch the oven off for at least 2 hours so it is fully cold.
2. Switch it on and go to SETUP > AUTO TUNE > START, with the oven empty.
3. Wait about 8 minutes. The screen should show SAVED.

### 2. UNIFIED OFFSET

The probes measure air temperature, which is higher than the board temperature. On the test oven the difference is
about 16 °C at 200 °C.

1. Set SETUP > UNIFIED OFFSET to 0.
2. Put paste on a scrap board and run a profile.
3. Note the ACT temperature when the paste melts.
4. Set UNIFIED OFFSET to the melting point minus ACT. Example: Sn63/Pb37 melts at 183 °C. If ACT is 199, set -16.

For low-temperature paste, use (melting point - ACT) × 175 / (ACT - 25).

With the offset set, all profile and displayed temperatures are board temperatures.

## Running a board

1. SELECT PROFILE: choose a profile. For a custom slot, choose USE.
2. Place the board in the middle of the drawer and close it.
3. RUN REFLOW PROFILE. The dotted line is the profile, the solid line is the measured temperature. ABORT ends the run.
4. Let the solder solidify before opening the drawer. The result screen shows the temperature as it cools.

For drying or other constant-temperature use, set the temperature and timer in BAKE/MANUAL MODE.

## Profiles

| Built-in | Paste | Melting point | Peak |
| --- | --- | ---: | ---: |
| SN63PB37 | Leaded, with soak | 183 °C | 205 °C |
| SN63PB37 RAMP | Leaded, no soak | 183 °C | 205 °C |
| LOWTEMP SNBI | Tin-bismuth | 138 °C | 165 °C |
| SAC305 | Lead-free, with soak | 217 °C | 215 °C |
| SAC305 RAMP | Lead-free, no soak | 217 °C | 215 °C |

> [!IMPORTANT]
> The built-in SAC305 profiles peak below the melting point of SAC305 and will not reflow it. Use a custom profile with
> a higher peak. At an offset of -16 the maximum setpoint is 238 °C, and the over-temperature stop can trip before that.
> See the [user guide](docs/USER_GUIDE.md#how-high-a-peak).

[tools/profiles](tools/profiles) has 24 profiles, most of them from paste data sheets (Kester, AIM, Indium,
MG Chemicals, Chip Quik and others). Each file lists its source and whether it has been run. They were written before
UNIFIED OFFSET was added, so check the peak against your data sheet.

Sources for the built-in profiles are in [PROFILES.md](docs/PROFILES.md).

## PC program

Edits profiles, backs up and restores the oven, and starts AUTO TUNE. It can stop a run but not start one.

![PC program](docs/images/pc-program.png)

Linux:

```bash
sudo apt install python3-tk python3-serial
python3 tools/t962_gui.py
```

Windows (tested under Wine only):

1. Install Python 3 from [python.org](https://www.python.org/downloads/) with "tcl/tk and IDLE" selected.
2. Run `py -m pip install pyserial`.
3. Double-click `tools\t962_gui.pyw`.

### Serial connection

Connect a 3.3 V USB serial adapter to P9:

| Adapter | P9 pin |
| --- | --- |
| TX | 1 |
| RX | 2 |
| GND | 4 |

Pin 3 is the board's 3.3 V. Leave it unconnected. Check that P9 is isolated from the mains before connecting it to a
computer.

### Command line

```bash
python3 tools/t962.py log oven.csv       # log temperatures to a file
python3 tools/t962.py cmd help           # list the serial commands
```

Only one program can use the port at a time.

## Stop messages

On a fault the heater turns off, the fan runs and the screen shows the cause. Press OK to clear it.

| Message | Cause |
| --- | --- |
| OVER TEMPERATURE | A probe read above 280 °C |
| ABOVE SETPOINT | One side is 30 °C above the highest setpoint so far. Can happen after pausing during a ramp |
| NOT HEATING | Temperature is not responding to the heater. Run AUTO TUNE if you have not |
| HEATER STUCK ON | Temperature is rising with the heater off. Unplug the oven |
| SIDES DISAGREE | Left and right differ by more than 60 °C |
| SENSOR FAULT | A probe failed or its reading stopped changing |
| COLD JUNCTION | The controller board's temperature sensor failed, or the board is too hot |
| CANNOT FOLLOW | More than 40 °C below the peak setpoint |
| TIME LIMIT | The run took too long |
| (any) RESET | The controller crashed or was reset by the watchdog |

SIDES APART during cooling is a notice, not a stop. The fan cools the left side faster than the right.

## Documentation

- [User guide](docs/USER_GUIDE.md): UNIFIED OFFSET and AUTO TUNE
- [Reference](docs/REFERENCE.md): all screens, settings and serial commands
- [Profiles](docs/PROFILES.md): sources and test results
- [Heat control](docs/CONTROL_STRATEGY.md): the heater model
- [Changelog](CHANGELOG.md)

Run the tests with `make test CROSS=arm-none-eabi-`. No oven is needed.

## Credits and license

Fork of [KeithMcdorman/T-962_Reflow_V2_Custom_Firmware-](https://github.com/KeithMcdorman/T-962_Reflow_V2_Custom_Firmware-).
The original LICENSE file is incomplete. See [NOTICE](NOTICE).
