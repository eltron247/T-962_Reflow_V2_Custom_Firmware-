# Changelog

## Unreleased
- New README. The details that were in it are now in `docs/REFERENCE.md`.
- UNIFIED OFFSET (SETUP, serial setting 14): how far the board is from the probes' temperature, at 200 C. With it the
  screen, the log and the profiles mean the board's temperature. 0.0 as shipped, which changes nothing.
- Model predictive heat control replaces the on/off heater rule and its duty window.
- Stops added for frozen probe readings and for readings that no longer answer to the heater.
- While the fan cools and both sides fall (in a profile at any PROFILE FAN above 0, the off part of its pulses
  included), and for 10 s after it stops with no heat since, sides more than 60 C apart are an alert (SIDES APART,
  serial `# sides apart`) with the heater off, not the DISAGREE stop. A probe whose raw reading stands still for 15 s
  during the alert stops the run.
- The five built-in profiles are no longer marked UNTESTED: each ran start to end with no stop on one T-962 V2 on
  2026-12-24. No solder paste is qualified and no board temperature was measured.
- SETUP's gain and offset rows show that probe's temperature below the list as TEMP.
- A profile's result screen keeps showing the oven's temperature (ACT) as it cools.
- Heater model constants stored with the settings; `model` serial command; `tools/fit_heat_model.py`.
- Profiles that start cold preheat the elements first (at most 30 s) before their clock starts.
- `tune` serial command: a run that measures the oven and saves its heater model constants.
- FINISH BEEP has ten tunes (beep rhythms), settings 201 to 210, played as a preview when stepped onto. Its longest
  length is now 20.0 s: a stored 20.1 to 25.0 s is now a tune (201 to 210) or DEFAULT (211 to 250).
- `tools/tune_wav.py` renders the tunes to WAV files on a PC.

## v1.0 RC
- Initial release candidate
- Stable control system
- Menu-driven UI
