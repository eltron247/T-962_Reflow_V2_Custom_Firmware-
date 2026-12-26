# T-962 V2 reflow oven firmware (fork)

**Not ready to flash.** This fork has run on one T-962 V2 only. On 2026-12-24 each built-in profile ran there start to
end with no stop (firmware 6367d72); no solder paste was qualified and no board temperature measured. What changed
after that firmware has run only on a computer, with the hardware simulated. There are no flashing instructions on
purpose.

**No firmware can switch off a heater that is physically stuck on** (a shorted triac or output driver). The firmware
can only notice and tell you to unplug the oven. Never leave a running oven unattended.

This is firmware for the STM32F103 controller board in the T-962 V2. It is a fork of KeithMcdorman's T-962 V2 custom
firmware; see NOTICE and LICENSE.

## What works (on a computer, with simulated hardware)

- Five built-in reflow profiles, eight custom profiles and a manual temperature hold, on three buttons and the LCD.
  docs/PROFILES.md gives the source of every built-in's numbers.
- One safety supervisor is the only code that turns the heater on. It latches a stop, turns the heater off, runs the
  fan and asks for an acknowledgement when: a side reads above 280 C; the oven runs 30 C above the highest temperature asked for in this run; it
  does not heat while the heater is on; it warms by 20 C while the heater is off (heater stuck on, unplug); the two
  sides read more than 60 C apart for three samples in a row (but see below); a sensor or the cold junction fails;
  the oven cannot follow the profile; or a run lasts too long. A run also stops when neither probe's raw reading changes at all for
  90 seconds or through 15 seconds of heat (PROBE), and when the readings stop answering to the heat given
  (NO RISE). In a profile it also stops (PROBE, with the side) when one probe's raw reading stands still while the
  setpoint climbs 10 C and the other side rises 5 C.
  At the last highest point, a profile stops with CANNOT FOLLOW if the oven average is more than 40 C below the
  peak. If both probes are unavailable at that point, heat stays off and the profile waits for a valid reading
  before it can complete. Persistent probe failure displays SENSOR FAULT and logs `# stop PROBE`.
- The fan blows on the left probe, so a fast cool-down can take the sides more than 60 C apart with both probes
  right. That is an alert instead of a stop only when the gap opens while the fan cools (in a manual hold, a tune,
  or a profile at any PROFILE FAN above 0 for as long as it asks for the fan, the off part of its pulses included)
  and both sides are falling: neither has climbed 6 C above its lowest since the fan came on, each has lost another
  1 C within 20 s, and their average within 8 s. The probes lag the fan, so the same holds for a gap that opens
  within 10 s after such a fan stops, if it was falling so with both sides at least 1 C down and within 60 C, and no
  heat has been asked for since. Those times were set from falls at 100 %: in simulation some slower falls at 10 to
  50 % still stop, a side or the average not 1 C down in its time. The run screen shows SIDES
  APART, the serial log says `# sides apart`, nothing beeps and the run goes on with the heater off until the sides
  have been within 60 C for three samples. With the fan off meanwhile, the gap may first widen, but has to be
  closing by 1 C at least every 30 s; a side that stops falling or rises under the fan, or a gap that stops closing, stops
  the run as before. So does, during the alert only, a side whose raw reading has not changed for 15 seconds. A probe fault, or one side
  still being heated, may show during the alert as the alert only. The firmware has the heat off then, but it cannot
  switch off an element whose driver has failed.
  A gap that was there before the fan came on, one that opens at PROFILE FAN 0 or more than 10 s after the fan
  stopped, and every other stop are as before.
- An independent watchdog resets the controller if the program stops running. After a crash or a watchdog reset the
  oven starts idle and shows why.
- The oven keeps warming after the heater goes off, so the heater follows a thermal model of the oven, corrected by
  the probes, that looks 40 seconds ahead and pulses the heater in periods of at least one second. The fan and the
  safety stops use the measured temperatures, not the model. The model's constants were fitted to one heated run;
  `tools/fit_heat_model.py` refits them from serial logs. See docs/CONTROL_STRATEGY.md.
- Settings (calibration, units, hold target and the rest) are kept across power-off in two copies in the
  microcontroller's flash, at 0x0801F000 and 0x0801F400. A save that fails shows NOT SAVED. On a chip that reports
  less than 128 KB of flash the firmware writes nothing to it, so saving a changed setting or profile fails, and the
  serial log says why at boot.
- MAIN MENU lists ABOUT, SETUP, BAKE/MANUAL MODE, SELECT PROFILE and RUN REFLOW PROFILE, with the selected
  profile's name and the oven temperature below. UP/DOWN moves the cursor and OK takes the row. The cursor
  starts on SELECT PROFILE and returns there after a run, ABORT, an acknowledged stop and a serial stop.
  BAKE/MANUAL MODE is the manual hold.
- At power-on the start screen shows the firmware name, version and commit for two seconds or until a key, which
  does nothing else. A latched stop shows its stop screen instead, and a serial start goes to the running screen.
  After a factory reset the oven goes straight to MAIN MENU with the save result.
- ABOUT shows the name, version and commit that serial `about` replies with, the last reset reason as in the boot
  log, SEE LICENSE, NOTICE and, on a chip reporting under 128 KB of flash, that settings are not saved. Any key
  returns to MAIN MENU.
- SETUP is one scrolling list: UNITS, FINISH BEEP, PROFILE FAN duty, CASE FAN temperature, LEFT GAIN, LEFT OFFSET,
  RIGHT GAIN, RIGHT OFFSET, UNIFIED OFFSET, FAN DEADBAND, GRAPH TEMP scale, AUTO TUNE, HEATER MODEL, MANUAL FAN,
  DIAGNOSTICS, FACTORY RESET and BACK. OK edits a value, UP/DOWN change it (holding goes on to larger steps) and OK saves it; a stop restores it. MANUAL
  FAN turns the fan on and off with OK. A selected gain or offset shows that probe's temperature, marked
  SENSOR when the unified offset is not 0 (docs/USER_GUIDE.md). DIAGNOSTICS has
  the raw readings and the EEPROM test, and FACTORY RESET asks first. GRAPH TEMP scale stretches the graphs'
  temperature axis. The graph time scale (serial setting 8) is still stored, but the screen no longer lists it.
- FINISH BEEP is the sound at the end of a profile or a timed bake. UP goes from DEFAULT to OFF, the tunes by name
  and then the lengths. DEFAULT is three short beeps and OFF gives none. A length from 0.1 to 20.0 s gives one beep
  that long. A tune is a rhythm of beeps (the buzzer has one tone), played once: BEETHOVEN, COIN, HAIRCUT,
  IMPERIAL, JINGLE, MARIO, ROCK YOU, TETRIS, WM TELL and ZELDA. Stepping onto a tune in SETUP plays it. A new press
  of any of the three keys ends a long beep or a tune, and the press does its usual work. A stop's alarm replaces it
  and a new run ends it. A key does not cut short DEFAULT's beeps, AUTO TUNE's end or an alarm. AUTO TUNE's end,
  saves and alarms sound the same whatever it says.
- AUTO TUNE fits the heater model to your oven, about 8 minutes of heating and cooling and then the fit. It needs
  both sides under 40 C and says why when it cannot start. The cursor starts on BACK; move to START and press OK.
  STOP TUNE ends it with nothing saved. While it fits the heat is off and you may leave the page; the fit goes on
  and AUTO TUNE shows the result when you come back: SAVED, KEPT OLD or NOT SAVED, on two views that UP or DOWN
  turns between. One has what became of each probe offset and how the fan cooled, the other the constants and why
  they were kept. SAVED opens on the first, the others on the second. A stop latched before the save drops the fit,
  and so does saving a probe offset or gain. A serial `tune` shows the same page.
- AUTO TUNE also sets the two probe offsets, from readings the oven takes by itself in the first minute after
  switch-on. **Switch it off, with no run, for at least 2 hours first**, or good offsets may be replaced by ones wrong
  by a few degrees. A side that fails a check keeps its offset and says why, and a tune that is not saved changes
  neither. docs/USER_GUIDE.md has the checks, the reasons and how to put an old offset back.
- HEATER MODEL (DEFAULT or SET) lists the five constants in use. RESTORE DEFAULTS puts back and saves the built-in
  ones, with no further question. Single values are set over serial (`model`).
- SELECT PROFILE graphs one profile at a time. UP/DOWN goes through the built-ins and all eight custom slots;
  looking at a profile selects nothing. OK chooses a built-in. On a custom slot OK offers USE, EDIT and BACK.
  The choice is saved and restored at the next power-on. UNTESTED marks a built-in that has not run on an oven, here
  and on MAIN MENU; none of the five now in the list is marked.
  A column at the right of this screen and of the running screen shows what the buttons do.
- EDIT shows the profile on the running screen's frame with the selected point marked, and that point's number,
  temperature and time in the top row (a step's own time; a curve point's place along the curve). The column has
  the fields POINT, TEMP, TIME, ADD, DEL and BACK. UP/DOWN selects a field and OK enters or leaves POINT, TEMP or
  TIME. An entered field shows two arrows and its value in the top row is inverted; UP/DOWN then change it. Leaving
  a changed TEMP or TIME saves. ADD inserts a 30 s step with the selected target and selects it. DEL removes the
  selected step. Both save immediately and respect the one-to-eight-step limits, and the top row says when one is
  at its limit. CURVE profiles offer POINT, TEMP and BACK and keep their 10 s spacing. A stop cancels the value
  currently being edited.
- The eight custom profiles share two flash pages at 0x0801F800 and 0x0801FC00. NOT SAVED means the edit
  remains available for the session. Factory reset restores all eight custom profiles and selects SAC305.
  The LCD displays profile names in capitals.
- Each profile step ramps in a straight line to its target over its configured time. Equal targets hold steady.
  The first ramp starts at the oven's measured average, or 25 C if no average is available. The serial Set column
  shows the current curve temperature. The heater plans along the coming curve, and up to the last highest point
  never past it. On a rise up to that point the safety supervisor and the screen use the curve 8 seconds ahead.
  After the last highest point, heat stays allowed to the end of the last step that holds or rises, so a lower
  plateau or a second rise is followed. Steps after that which only fall get no heat. A curve that only falls after
  its highest point, as every built-in does, is unheated from that point on.
  The fan uses the profile duty setting on flat or falling segments when more than 3 C above the curve, and runs
  until the average returns to the curve. The curve does not wait for the oven on a fall: a down step shorter than
  the oven needs eats into the plateau after it (docs/PROFILES.md has the times).
- The running screen graphs the measured oven average as a solid line and the heater aim and remaining profile
  curve as a dotted line. The column shows SET (aim) and ACT (measured) in C or F, the remaining profile time
  in minutes and seconds, PAUSE or RESUME, and ABORT.
- Below the lower of 150 C and the peak minus 60 C, the curve can wait up to 120 seconds total if the oven is
  more than 15 C behind and the curve is still before its last highest point. PAUSE is available below that same
  curve temperature limit. Pause turns heat off and freezes the curve. RESUME requires a fresh OK after one second.
  ABORT is always available and is highlighted when neither PAUSE nor RESUME is shown. A button chord cannot start
  or resume heating. A double tap on OK cannot start heating.
- After a profile's normal end the result screen shows, on the running screen's frame and over the time the run
  took, what was asked (dotted, waits and pauses included) and what was measured (solid). Its header shows the
  highest measured oven average, the melting point used and whole seconds at or above it, and keeps following both
  from valid samples until the average falls below melting and more than 2 C below the peak. The column shows ACT,
  the oven's temperature now, as it cools, or -- while a probe cannot be read. UP, DOWN or OK returns to MAIN MENU; a key already held when the screen appears is ignored. The melting point is 217 C for
  SAC305 and SAC305 RAMP, 138 C for LOWTEMP SNBI and 183 C for SN63PB37 and SN63PB37 RAMP. Custom profiles use
  217 C for peak targets of 230 C or higher, 183 C from 190 C to just under 230 C, and 138 C below 190 C.
- The supervisor allows the scheduled profile duration plus 120 seconds and the time actually paused. Pausing for
  more than 10 minutes total triggers TIME LIMIT.
- BAKE/MANUAL MODE shows on one page SETPOINT, TIMER (OFF, or 1 to 720 minutes; holding UP or DOWN moves faster),
  the time left, ACT, the left and right probe temperatures and the cold junction temperature. While a hold runs, TIMER
  is that hold's own, also for a serial bake: OFF, whole minutes, or HH:MM:SS. The side column has
  START and BACK; while running it has STOP alone. The countdown starts when a valid oven average is within 2 C of
  the setpoint and the cold junction reading is valid and within its limit. The supervisor allows one hour from
  START plus the set time. When the countdown finishes, the hold ends with the FINISH BEEP. STOP and the end of the
  countdown leave the page up with BACK selected. Manual fan ON applies while idle and resumes when a hold or profile ends normally.
- A serial log at 115200 baud, 8N1, with one row a second plus lines starting `#` for boot, reset reason,
  stops, acknowledgements and `# sides apart`. Profile starts log the selected profile's full name. A failed probe's column keeps its last filtered value.
  Rows carry no fault flag. The log reports a latched fault on a `# stop` line. Rows are dropped if the port falls behind. After each boot, while the oven is idle, it
  also prints the 256 bytes of the EEPROM in hex, so the factory data can be saved. A latched stop or a run delays
  that, and a read error ends it with one `#` line. Send `help` or `?` followed by CR or LF to see the
  command list. Replies end with `# ok` or `# error: <reason>`. Send CAN (0x18) then LF to flush a partial line.

### Serial diagnostics, settings, and profiles

- `about` reports the firmware version and build commit. Local changes add `-dirty`. Builds without Git
  metadata and host tests report `unknown`.
- `values` shows the latest readings and setpoint in Celsius (board temperatures when there is a unified offset), the heat and fan output pins, the planned heater
  power, the model's drift in C/s, the longest time and most heat through which neither raw reading changed in the
  current or last run, the mode, and any latched stop. Unavailable readings are marked `invalid`. The average requires both probes
  and a valid cold junction. `list settings` shows the current settings with their ranges.
- `list profiles` shows built-ins at IDs 0–4 and custom slots 1–8 at IDs 5–12. `dump profile <id>`
  shows the stored steps or points. `export profile <id>` emits one `import profile` line with 48
  whole-C values, padded with zeros. Built-ins export to slot 1. Step exports sample from 25 C at
  10-second intervals. Each step ends at the nearest available grid point while leaving one point
  for each remaining step. A total duration greater than 470 seconds produces an error.
- `backup` emits an import line and a name line for each of the eight custom slots. It preserves
  steps to one decimal place and keeps the exact times, curve points, and names. It reads the slot
  table, including edits already applied to a slot. Replay the lines in order and wait for each
  `# ok` before sending the next.
- `select profile <id>` saves the selection and updates the oven's menus. `setting <id> <value>`
  takes the decimal precision and range shown by `list settings`. Setting 13 is the finish beep: 1 to 200 tenths of
  a second, 251 for off, 0 for DEFAULT, or a tune: 201 MARIO, 202 COIN, 203 ZELDA, 204 IMPERIAL, 205 TETRIS,
  206 WM TELL, 207 BEETHOVEN, 208 HAIRCUT, 209 JINGLE, 210 ROCK YOU. A number with no tune is DEFAULT. Setting 14 is
  the unified offset (docs/USER_GUIDE.md). Use a leading
  digit before a decimal point and write temperatures in Celsius even with a Fahrenheit display. Before `# ok`,
  a successful setting replies with `# <id> <name> <value>` for the stored value, in list format
  without the range.
- `import profile <slot> t,t,...` accepts 2–48 whole-C curve points from 1 to 260 and drops
  trailing zero padding. `import steps <slot> t/s,t/s,...` accepts 1–8 targets from 30 to
  260 °C with up to one decimal digit and whole durations from 5 to 600 seconds. Imports keep
  the slot's name. `name profile <slot> <text>` preserves 1–18 printable ASCII bytes,
  including spaces after the slot separator and at the end.
- Serial writes require idle heat and no active oven edit. A time-gated save may wait up to
  32 main-loop attempts. A failed write leaves the previous committed record in use, even if the
  inactive page was partly written. A successful
  profile change refreshes the relevant screen on the next pass and requires a fresh button press
  when the highlighted action changes.
- The serial writer checks the first 80 ms of each 250 ms temperature interval after UI work
  and again after record preparation. The 74 ms maximum flash-busy allowance leaves 96 ms for
  the writer's CPU work, polling, and the deferred LCD update. A diff redraw uses at most
  1,056 LCD transfers across the 16 half-pages. SELECT PROFILE draws its curve one line for
  each segment: counted for a 48-point curve that fills the graph, one redraw is under 1,300
  pixel writes, 400 page-mask writes and 150 segment reads (about 15 ms at 8 MHz), so under
  55 ms with every LCD transfer. The cycle counter accounts for SysTick interrupts coalesced
  during flash busy. These timings are counted, not measured, and still need board measurement.
- `model` lists the heater model's five constants. `model <element s> <probe s> <rate> <loss> <convected>`
  replaces them all at once, and `model default` restores the built-in ones. See docs/CONTROL_STRATEGY.md.
- `tune` runs the oven through a heating and cooling sequence of about 8 minutes, fits those constants and saves
  them, together with the probe offsets measured after switch-on (see docs/USER_GUIDE.md). It needs a cold oven (both
  sides under 40 °C) and can be ended with `stop`. SETUP > AUTO TUNE does the same. Before its last line, the
  verdict, the report gives `# tune offset left …` and `# tune offset right …` (the old value, and the new one or why
  it was kept) and `# tune cooling: …`. See docs/CONTROL_STRATEGY.md.
- `eeprom dump` reads all 256 bytes while idle. `quiet` toggles standby rows until reboot. Run and hold
  rows and event lines continue. This setting is temporary.

### PC serial tool

`tools/t962.py` uses Python 3 and pyserial. Use `--port PORT` before the command, or omit it when
exactly one serial port is found. The tool uses 115200 baud, 8N1, and no flow control, with DTR and RTS
requested inactive when opening.

    python3 tools/t962.py --port PORT cmd "list settings"
    python3 tools/t962.py --port PORT log oven.csv [--plot]
    python3 tools/t962.py --port PORT fetch 0 curve.txt
    python3 tools/t962.py --port PORT send curve.txt 8
    python3 tools/t962.py --port PORT backup profiles.txt
    python3 tools/t962.py --port PORT restore profiles.txt

`cmd` sends one line. Try `cmd help` for the command list and `cmd "list settings"` for the IDs used by
`setting <id> <value>`. `fetch` saves a validated curve for the export slot of the requested ID.
`backup` checks for a valid import and name for each custom slot in order before saving.
`send` puts one import and its optional name into the requested slot. `restore` applies profile lines in order
and reports the failing line and how many previous lines were accepted on an oven refusal.
Both require at least one profile line and check the full file before sending. After all lines are
accepted, both verify the fields they wrote with `backup`. Later writes to the same field take
precedence. Verification checks profile kind, numeric values (ignoring curve zero padding), and
exact name bytes. A mismatch or failed read-back exits 1. Ctrl-C exits 1 and reports how many
lines the oven confirmed, any unconfirmed write, or whether only verification remained.
`log` appends until Ctrl-C and skips rows with malformed numbers.
`--plot` shows set and actual temperatures when matplotlib is available.

Use one serial client at a time. The tool flushes a partial command with CAN and LF and waits for the flush reply
before sending the command. `cmd stop` sends the flush and command together, then waits for both replies
and queries `values`. It reports success only when the oven reports `mode STANDBY`.
The serial port has no checksum or reply IDs. Exit status is 0 for success, 1 for an oven
refusal, missing reply or link failure, and 2 for usage, file, port selection or opening, or dependency errors.

### PC window

    python3 tools/t962_gui.py [--port PORT] [--data DIR] [--library DIR]

Needs Python 3 with tkinter, and pyserial. On Debian or Ubuntu: `sudo apt install python3-tk python3-serial`. On
macOS: `python3 -m pip install pyserial`. On Windows:

1. Install Python 3 from python.org. Keep "tcl/tk and IDLE" ticked: the window needs it.
2. In Command Prompt, run `py -m pip install pyserial`.
3. Install the driver for your USB serial adapter, from the adapter's maker, unless Windows has done it already.
   Device Manager then lists the adapter under "Ports (COM & LPT)".
4. Double-click `tools\t962_gui.pyw`. To give it options, run `py -3 tools\t962_gui.py --port COM3`.

Choose the port and press Connect; it never connects by itself. USB ports are listed first, with their names.
`--port` only fills in the port box. STOP stops the oven at any time; there is no button to start a reflow.
STOP also works while a file window is open, on Linux and on Windows. To reach another Windows drive in that file
window, type it in the "File name" box, for example `D:\`, and press Enter. The Windows version has been tried with
Windows Python under Wine, not yet on a Windows PC. One limit: on macOS the system's own file window takes all input, so STOP cannot be clicked
while one is open. Close it first, or use the oven's buttons.

- **Profile:** the eight custom slots and the five built-ins (read only). Read from and save to the oven (saving
  reads the slot back), edit steps or a curve with a live graph, open and save the same text files that
  `t962.py send` takes, and import or export CSV (seconds, C). Unsaved edits are kept, also after closing.
  The melting point (138, 183 or 217 C) is yours to choose; it starts from the profile's own value, else from the
  peak. It draws the graph and the time above melting, is kept in saved files, and is not sent to the oven.
  Save writes to the file the slot was opened from; once the slot holds something else, it asks for a name.
  Files move between Linux and Windows as they are. A file open in another program may not be writable on Windows:
  close it there first.
- **Library:** the profiles in `tools/profiles/`, each with its source and notes, to load into a slot's editor.
- **Machine:** back up and restore the settings, the heater model and the custom profiles; start AUTO TUNE and keep
  its report. A setting that the backup file or the oven's older firmware does not have is left alone, and said.

Backups, tune reports and unsaved edits go in `~/t962/`, or the folder given with `--data`. Closing or
disconnecting leaves a running oven running. Only one program can use the port: close any other one first. On Linux
Connect names a program that already has it open, as far as your user may see.
Tested on Linux; macOS and Windows have not been tried.

### Serial run controls

- `reflow` runs the selected profile and displays the live run page. `bake <C> [seconds]` displays
  BAKE/MANUAL MODE with STOP selected. Use whole values from 30 to 260 °C and, when supplied, from
  1 to 43,200 seconds. The timer starts on the first valid oven average within 2 °C of the
  requested target with a valid, cool cold junction. The supervisor allows up to one hour plus
  that duration from the start. Omitting seconds leaves the timer off and limits the hold to
  one hour. The target and timer apply only to that run. START on the oven still uses the
  saved setpoint and timer. Before `# ok`, a successful start replies with `# reflow <profile name>`,
  `# bake <C> C <seconds> s`, or `# bake <C> C no timer`. A target over what the unified offset lets the sensors'
  260 C reach is followed up to there, and that line, and `select profile`'s reply, end `, limited to <C> C`.
- A start requires a prior line ending since boot, idle heat, a valid cold junction reading, healthy probes and
  no active oven edit or latched stop. Commands are case-sensitive and require a complete
  CR- or LF-terminated line. A gap of 10 seconds or a flash write damages a partial line. A UART
  overrun reported with a delimiter damages both adjacent lines. Serial starts and stops
  ignore each held button until its own release is debounced. Fresh OK can stop or pause
  with other buttons held. Starting or resuming heat from the panel still requires UP and DOWN released.
- `stop` ends an active or paused profile or a hold. A stopped profile shows MAIN MENU with the cursor on SELECT
  PROFILE; a stopped hold stays on BAKE/MANUAL MODE with BACK selected, and a stopped tuning run shows NOT SAVED on
  AUTO TUNE. With no run or with a latched stop it returns `# ok` and leaves the oven as it was. Only the
  oven's OK button can acknowledge a latched stop. The UART interrupt recognizes a complete,
  clean `stop` even when replies or saves are pending. The main loop applies it at the start
  of its next pass. Any older queued start returns `# error: stopped`.
- The 512-byte receive ring uses its last slot to mark overflow damage and discards bytes
  while full. A clean `stop` still takes effect when its bytes are discarded from the ring.
  It gets an ordered `# ok` when retained and has no reply when discarded. A stop with
  bytes missing or damaged on the UART, an expired gap or an unfinished line needs a fresh
  complete line. The oven's controls remain available. Disconnecting the cable leaves a run
  under the same supervisor limits.

## What does not work yet, or is not known

- **No built-in profile is qualified for solder.** Each counts as tested, and is not marked UNTESTED, because it ran
  start to end with no stop on one T-962 V2 on 2026-12-24: no solder paste was qualified and no board temperature
  measured. Their peak setpoints are at most 215 C at the sensors. Until qualification, only the leaded SN63PB37
  profile (205 C) is meant to be run, and only attended.
- **Run the tuning before running any profile:** switch the oven off, with no run, for at least 2 hours, switch
  it on, and run SETUP > AUTO TUNE (or the serial command `tune`). Check that it shows SAVED (serial replies
  `# tune saved`) and what it made of each probe offset. The built-in heater model constants come from one heated run and may not
  fit your oven. With them, some simulated ovens stop a built-in profile with NO RISE although nothing is wrong. With
  ideal constants for each simulated oven (the values it was built from, not what `tune` fits), no simulated profile
  run started cold stopped that way.
- **A pause in the middle of a ramp can end the run.** This is a known open limit. Pause turns the heater off, but
  the elements still hold heat. On some simulated ovens a side then coasts, with the heater off, more than 30 C above
  the highest temperature asked for, and the run stops with ABOVE SETPOINT.
- The temperature shown is at the air sensors, not on the board. SETUP > UNIFIED OFFSET (docs/USER_GUIDE.md) makes
  the screen, the log and the profiles mean the board's; a profile already raised to make up for the difference, such
  as MG 4860P at 215, is then raised twice.
- The serial pins, PA9 (TX) and PA10 (RX), work on one T-962 V2 board (connector P9). Measure the connector's voltage
  and isolation before connecting anything to yours.
- Not checked on hardware: the heater output while the controller is in reset, how long a flash write takes, and
  how accurate the sensors and calibration are.
- The model-based heat control has run on one T-962 V2 only: with its preheat in the five built-in runs of
  2026-12-24. The tuning run has run on that oven too; its offset measurement and cooling report have not.
- The files under docs/, except CONTROL_STRATEGY.md, PROFILES.md and USER_GUIDE.md, describe the original firmware and have not
  been updated. Where they differ, this file and the code are right.

## Build and test

You need GNU make, a host gcc and an Arm GNU toolchain (13.2 was used). The host tests also use Python 3.
The fit tool and its test also need numpy and scipy.
The serial end-to-end test connects the real host-compiled firmware to the PC tool through a pseudo-terminal
and is skipped when pyserial is unavailable.
Point CROSS at the toolchain's prefix:

    make CROSS=/path/to/bin/arm-none-eabi-        # build/fw.elf and build/fw.bin
    make test                                     # host tests, no hardware needed
    make test-window                              # the PC window on a virtual display (needs xvfb-run, xdotool)
    make screens SCREENS_DIR=<dir>                # PNGs of the oven's screen from the host build (needs PIL)
    make clean

`make test` also builds both firmware images, to check the marker in each, so it needs the Arm toolchain too.

The chip is a 128 KB part and the program must stay under 124 KB. The last 4 KB, from 0x0801F000, are the store:
settings use 2 KB of it and the custom profile record uses the other 2 KB. Each image says where its store is in
16 bytes at file offset 0x110: "T962", the address, the size, and the NOT of the XOR of those three.

The parent campaign's flash script moves the store (it reads the store address from the marker of the image on the
chip and of the new image, saves both stores to disk, and whenever the addresses differ, in either direction, copies
the store and verifies it); without that script, a flash starts from defaults.

## Attended watchdog check

Build the one-use image with `make freeze-check` (`build-freeze/fw-FREEZE-CHECK.bin`).
The display says FREEZE CHECK from boot. Start a manual hold with START on BAKE/MANUAL MODE.
After five continuous seconds of heat, the display should freeze. Watch for the heater to go off across the reset
and for WATCHDOG RESET to appear. The stop stays latched until a fresh OK press when PRESS OK appears.
Flash the normal `build/fw.bin` afterwards.

## Factory firmware

The oven's original firmware may not be readable or recoverable. Anything that erases the chip removes it for good.
