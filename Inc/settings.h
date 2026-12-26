#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>
#include <stdint.h>
#include "heat_model.h"
#include "storage.h"

#define SETTINGS_VERSION 0x000AU
#define SETTINGS_BAKE_MAX_MINUTES 720
#define SETTINGS_UNIFIED_OFFSET_MAX_C_X10 300
/* finish_beep: the sound at the end of a run or a bake. 1 to SETTINGS_BEEP_MAX_DS is one beep of that many tenths
 * of a second, a tune's number (tunes.h, above the lengths) that tune, and SETTINGS_BEEP_OFF none. Every other value
 * is the three short beeps: it was the spare byte, so older records hold 0 there, or 255. */
#define SETTINGS_BEEP_DEFAULT 0U
#define SETTINGS_BEEP_MAX_DS  200U
#define SETTINGS_BEEP_OFF     251U

typedef struct
{
  int32_t left_gain_x1000;
  int16_t left_offset_c_x10;
  uint16_t bake_minutes;
  int32_t right_gain_x1000;
  int16_t right_offset_c_x10;
  int16_t hold_target_c_x10;
  int16_t control_deadband_c_x10;
  int16_t control_cool_margin_c_x10;
  uint8_t display_units_f;
  uint8_t profile_fan_duty_percent;
  uint8_t last_profile_id;
  uint8_t graph_temp_scale_extra_percent;
  uint8_t graph_time_scale_extra_percent;
  uint8_t finish_beep;
  int16_t case_fan_cj_setpoint_c_x10;
  /* The unified offset (temps.h), -300 to 300. Records from before it hold 0 here: no firmware wrote the field. */
  int16_t unified_offset_c_x10;
  int16_t calib_right_offset_c_x10;
} settings_data_t;

void settings_init(void);
const settings_data_t *settings_get(void);
void settings_restore(const settings_data_t *snapshot);

void settings_set_defaults(void);
void settings_set_display_units_f(uint8_t display_units_f);
void settings_set_left_calibration(int32_t gain_x1000, int16_t offset_c_x10);
void settings_set_right_calibration(int32_t gain_x1000, int16_t offset_c_x10);
void settings_set_hold_target_c_x10(int16_t target_c_x10);
void settings_set_bake_minutes(int16_t minutes);
void settings_set_control_deadband_c_x10(int16_t deadband_c_x10);
void settings_set_control_cool_margin_c_x10(int16_t cool_margin_c_x10);
void settings_set_profile_fan_duty_percent(uint8_t duty_percent);
void settings_set_case_fan_cj_setpoint_c_x10(int16_t setpoint_c_x10);
void settings_set_finish_beep(uint8_t beep);
void settings_set_unified_offset_c_x10(int16_t offset_c_x10);
void settings_set_graph_temp_scale_extra_percent(uint8_t extra_percent);
void settings_set_graph_time_scale_extra_percent(uint8_t extra_percent);
uint8_t settings_get_graph_temp_scale_extra_percent(void);
uint8_t settings_get_graph_time_scale_extra_percent(void);
uint8_t settings_get_last_profile_id(void);
void settings_set_last_profile_id(uint8_t id);

/* The heat model's five constants in millionths, in heat_constants_t order. They are kept beside
 * settings_data_t rather than in it, so that records written before they existed still load unchanged. */
const uint32_t *settings_get_heat_model(void);
const uint32_t *settings_default_heat_model(void);
bool settings_heat_model_valid(const uint32_t millionths[HEAT_CONSTANTS]);
/* All five or none: false leaves them as they were. */
bool settings_set_heat_model(const uint32_t millionths[HEAT_CONSTANTS]);

typedef storage_save_result_t settings_save_result_t;
#define SETTINGS_SAVE_FAILED STORAGE_SAVE_FAILED
#define SETTINGS_SAVE_WRITTEN STORAGE_SAVE_WRITTEN
#define SETTINGS_SAVE_UNCHANGED STORAGE_SAVE_UNCHANGED

settings_save_result_t settings_save(void);

#endif
