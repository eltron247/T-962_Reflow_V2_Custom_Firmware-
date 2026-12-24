# Changelog

## Unreleased
- Model predictive heat control replaces the on/off heater rule and its duty window.
- Stops added for frozen probe readings and for readings that no longer answer to the heater.
- Heater model constants stored with the settings; `model` serial command; `tools/fit_heat_model.py`.
- Profiles that start cold preheat the elements first (at most 30 s) before their clock starts.
- `tune` serial command: a run that measures the oven and saves its heater model constants.

## v1.0 RC
- Initial release candidate
- Stable control system
- Menu-driven UI
