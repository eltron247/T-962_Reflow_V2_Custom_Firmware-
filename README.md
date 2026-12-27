# T-962 V2 Reflow Oven Firmware

Replacement firmware for the **Puhui T-962 V2**, the version with the STM32 controller. It runs on the stock board,
with the stock screen, buttons, heater and fan.

It heats by predicting where the oven is going instead of chasing the thermometer, so the temperature stays close to
the curve you picked. It tunes itself to your oven, and it comes with a PC program for editing profiles.

![Set and measured temperature during one run](docs/images/reflow-run.svg)

*A real run with Sn63/Pb37 paste (profile MG 4860P), corrected to board temperature with
[UNIFIED OFFSET](#2-match-it-to-your-board).*

**[Features](#features) · [Safety](#safety) · [Install](#install) · [First-time setup](#first-time-setup) ·
[Run a board](#run-a-board) · [Profiles](#profiles) · [PC program](#pc-program) · [If it stops](#if-it-stops)**

## Features

- **Predictive heat control** that looks 40 seconds ahead and eases off before it overshoots.
- **AUTO TUNE** measures your oven in about 8 minutes and saves the result.
- **Board temperature, not air temperature.** One setting corrects for the board running cooler than the probes.
- **5 built-in profiles and 8 of your own**, edited on the oven or on a PC.
- **Live graph** of the profile and the real temperature, then a result screen with the peak and the time above melting.
- **Bake mode** with a timer of up to 12 hours.
- **Automatic stops** for a failed probe, a runaway or an oven that isn't heating.
- **Serial port** for logging and control.
- **Ten finish tunes.** Mario, Zelda and Tetris included.

| Main menu | Pick a profile |
| :---: | :---: |
| ![Main menu](docs/images/screen-menu.png) | ![Profile graph](docs/images/screen-profile.png) |
| **During a run** | **Result** |
| ![Run in progress](docs/images/screen-run.png) | ![Result screen](docs/images/screen-result.png) |

## Status

This firmware is in use on **one** T-962 V2, where it has reflowed leaded paste. Lead-free paste hasn't been tried, and
neither has a second oven. Boards may differ between production runs, so check yours against the
[wiring](#wiring) before you flash it.

## Safety

- **Stay with the oven while it runs.** Firmware can't switch off a heater whose driver has failed shorted. If the
  screen says **STOP - UNPLUG**, pull the plug.
- **Never connect a programmer while the oven is plugged into the mains.**

## Install

You need an ST-Link programmer. There are no ready-made downloads yet, so you build the firmware first.

### Build

On Debian or Ubuntu:

```bash
sudo apt install git make gcc-arm-none-eabi libnewlib-arm-none-eabi openocd
git clone https://github.com/eltron247/T-962_Reflow_V2_Custom_Firmware-.git t962-v2
cd t962-v2
make CROSS=arm-none-eabi-
```

The result is `build/fw.bin`.

### Wiring

Unplug the oven from the mains, then connect the ST-Link to **P1**, the 20-pin header on the controller board:

| ST-Link | P1 pin |
| --- | --- |
| 3.3 V | 1 |
| SWDIO | 7 |
| SWCLK | 9 |
| GND | 4 (or any even pin from 4 to 20) |

The [connector drawing](Media/Screenshot%202026-04-19%20221250.png) shows the whole header.

The board runs from the ST-Link's 3.3 V pin while you program it. Some ST-Links only sense the voltage on that pin. With
one of those, the board needs its own 3.3 V supply.

### Flash

**Save the factory firmware first.** It's your only way back:

```bash
openocd -f interface/stlink.cfg -f target/stm32f1x.cfg \
  -c "init; reset halt; flash read_bank 0 factory.bin; shutdown"
```

To go back, write `factory.bin` with the command below. We haven't needed to, so that's untested.

If the chip is read-protected, it can't be saved, and removing the protection erases it for good. The one oven we've
opened wasn't protected.

Then write the new one:

```bash
openocd -f interface/stlink.cfg -f target/stm32f1x.cfg \
  -c "program build/fw.bin 0x08000000 verify reset exit"
```

If the connection drops halfway, fix the wiring and run the command again. A half-written chip can still be programmed.

Updating later keeps your settings and profiles. Back them up first anyway; the [PC program](#pc-program) does it in
one click.

## First-time setup

### 1. Tune it

Leave the oven **switched off for at least 2 hours**, so that everything inside is at room temperature. Then switch it
on and choose **SETUP > AUTO TUNE > START**, with the oven empty. It takes about 8 minutes of heating and cooling, and
should end with **SAVED**.

### 2. Match it to your board

The probes hang in the air, and the air is hotter than your board. **UNIFIED OFFSET** corrects for that:

1. Leave the offset at 0. Put a scrap board with a dab of your paste in the oven and run a profile.
2. Watch the paste. When it melts, note the **ACT** temperature on the screen.
3. Set **SETUP > UNIFIED OFFSET** to the paste's melting point minus that reading.

For example, Sn63/Pb37 melts at 183 °C. If it melts when the screen says 199, set −16. That's the value our oven uses.

The offset is defined at 200 °C, so plain subtraction is right for leaded and lead-free paste. For low-temperature
paste, use (melting point − reading) × 175 ÷ (reading − 25).

From then on, every temperature you set or see means the board's. If you raised a profile earlier to make up for a cool
board, lower it again.

## Run a board

**UP** and **DOWN** move, **OK** selects.

1. **SELECT PROFILE**: scroll to the one for your paste and press OK. On one of your own, then choose USE.
2. Put the board in the middle of the drawer and close it.
3. **RUN REFLOW PROFILE**: the dotted line is the plan and the solid line is the oven. **ABORT** is always there.
4. Wait for the solder to set before you move the drawer. The result screen keeps showing the temperature as it cools.

For a steady temperature, such as drying parts, use **BAKE/MANUAL MODE**: set the temperature and timer, then START.

## Profiles

| Built-in | For | Melts | Peak |
| --- | --- | ---: | ---: |
| SN63PB37 | Leaded, with a soak | 183 °C | 205 °C |
| SN63PB37 RAMP | Leaded, straight ramp for small boards | 183 °C | 205 °C |
| LOWTEMP SNBI | Tin-bismuth | 138 °C | 165 °C |
| SAC305 | Lead-free, with a soak | 217 °C | 215 °C |
| SAC305 RAMP | Lead-free, straight ramp for small boards | 217 °C | 215 °C |

> [!IMPORTANT]
> **The built-in SAC305 profiles peak just below SAC305's melting point.** They won't reflow it.
> For lead-free, use a custom profile with a higher peak. There isn't much room: with an offset of −16 the most you can
> ask for is about 238 °C, and the hotter side may trip the over-temperature stop before that. The
> [user guide](docs/USER_GUIDE.md#how-high-a-peak) has the figures.

For your own paste, copy the curve from its data sheet into one of the eight custom slots, or start from the
[library](tools/profiles), which has 24 profiles for pastes from Kester, AIM, Indium, MG Chemicals, Chip Quik and
others. Each file says where its numbers come from and whether it has been run on an oven. They were chosen before the
offset existed, so compare the peak with your paste's data sheet before you use one.

[More about the profiles](docs/PROFILES.md)

## PC program

Edit profiles, browse the library, back up the oven and start AUTO TUNE from Linux or Windows. It has a STOP button but
no start button for a reflow: that stays on the oven.

![PC program](docs/images/pc-program.png)

**Linux**

```bash
sudo apt install python3-tk python3-serial
python3 tools/t962_gui.py
```

**Windows**

1. Install Python 3 from [python.org](https://www.python.org/downloads/), with "tcl/tk and IDLE" ticked.
2. Run `py -m pip install pyserial` in Command Prompt.
3. Double-click `tools\t962_gui.pyw`.

Then choose the port and press **Connect**. It has been tested on Linux, and on Windows only under Wine.

### Serial cable

Use a **3.3 V** USB serial adapter on connector **P9**. The port runs at 115200 baud.

| Adapter | P9 pin |
| --- | --- |
| TX | 1 |
| RX | 2 |
| GND | 4 |

Leave pin 3 (the board's 3.3 V) unconnected. The adapter stays connected while the oven is on the mains, so check first
that your P9 is at 3.3 V and isolated from the mains.

There's also a command-line tool:

```bash
python3 tools/t962.py log oven.csv       # record temperatures until Ctrl-C
python3 tools/t962.py cmd help           # list the oven's commands
```

Add `--port PORT` right after `t962.py` if you have more than one serial port. Only one program can use the port at a time.

## If it stops

A stop turns the heater off, runs the fan and shows the reason. Once the cause has cleared, press OK.

| Screen | What happened |
| --- | --- |
| OVER TEMPERATURE | A probe read more than 280 °C. |
| ABOVE SETPOINT | A side got 30 °C hotter than the highest temperature asked for. Pausing in the middle of a ramp can cause it. |
| NOT HEATING | The heater is on but the temperature isn't following. Run AUTO TUNE if you haven't. |
| HEATER STUCK ON | The oven is warming with the heater off. **Unplug it.** |
| SIDES DISAGREE | Left and right are more than 60 °C apart. |
| SENSOR FAULT | A probe failed, or its reading froze. |
| COLD JUNCTION | The controller board's own temperature sensor failed, or the board is too hot. |
| CANNOT FOLLOW | The oven was more than 40 °C short of the peak. |
| TIME LIMIT | The run took too long. |
| ... RESET | The controller restarted unexpectedly. The oven comes back idle. |

**SIDES APART** during cooling is only a notice. The fan cools the left side faster, and the run carries on.

## More

| | |
| --- | --- |
| [User guide](docs/USER_GUIDE.md) | UNIFIED OFFSET and AUTO TUNE in detail |
| [Profiles](docs/PROFILES.md) | Where every built-in number comes from |
| [Reference](docs/REFERENCE.md) | Every screen, setting, serial command and safety rule |
| [Heat control](docs/CONTROL_STRATEGY.md) | How the predictive control works |
| [Changelog](CHANGELOG.md) | What's new |

`make test CROSS=arm-none-eabi-` runs the tests on your computer, without an oven. The [reference](docs/REFERENCE.md#build-and-test) lists
what they need.

## Credits and license

This is a fork of [KeithMcdorman's T-962 V2 firmware](https://github.com/KeithMcdorman/T-962_Reflow_V2_Custom_Firmware-),
which did the hard work of mapping out the board. The original's MIT license file is incomplete, so read the
[NOTICE](NOTICE) before you reuse the code.
