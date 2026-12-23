#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdint.h>

/* EEPROM layout for the stock board EEPROM as verified by diagnostics.
 *
 * Hardware findings:
 * - Only I2C slave address 0x50 ACKs.
 * - 8-bit internal addressing works from 0x000-0x0FF.
 * - 16-bit internal addressing corrupts low-address writes.
 * - Addresses above 0x0FF are not usable on this installed EEPROM/board.
 *
 * Therefore this build uses the first 256 bytes only. This will overwrite
 * the OEM table area in external EEPROM, but it stays strictly external
 * EEPROM-only and does not hide failures with STM32 flash fallback.
 *
 * 0x070-0x097 : settings copy A
 * 0x098-0x0BF : settings copy B
 * 0x0C0-0x0FF : custom profile block
 */

#define SETTINGS_VERSION      0x0008U
#define SETTINGS_SLOT_A_ADDR  0x0070U
#define SETTINGS_SLOT_B_ADDR  0x0098U
#define SETTINGS_SLOT_SIZE    0x0028U

typedef struct
{
  int32_t left_gain_x1000;
  int16_t left_offset_c_x10;
  int32_t right_gain_x1000;
  int16_t right_offset_c_x10;
  int16_t hold_target_c_x10;
  int16_t control_deadband_c_x10;
  int16_t control_cool_margin_c_x10;
  uint8_t display_units_f;
  uint8_t profile_fan_duty_percent;
  uint8_t last_builtin_profile_plus1;
  uint8_t graph_temp_scale_extra_percent;
  uint8_t graph_time_scale_extra_percent;
  uint8_t reserved[1];
  int16_t case_fan_cj_setpoint_c_x10;
  int16_t calib_left_offset_c_x10;
  int16_t calib_right_offset_c_x10;
} settings_data_t;

void settings_init(void);
const settings_data_t *settings_get(void);

void settings_set_defaults(void);
void settings_set_display_units_f(uint8_t display_units_f);
void settings_set_left_calibration(int32_t gain_x1000, int16_t offset_c_x10);
void settings_set_right_calibration(int32_t gain_x1000, int16_t offset_c_x10);
void settings_set_hold_target_c_x10(int16_t target_c_x10);
void settings_set_control_deadband_c_x10(int16_t deadband_c_x10);
void settings_set_control_cool_margin_c_x10(int16_t cool_margin_c_x10);
void settings_set_profile_fan_duty_percent(uint8_t duty_percent);
void settings_set_case_fan_cj_setpoint_c_x10(int16_t setpoint_c_x10);
void settings_set_graph_temp_scale_extra_percent(uint8_t extra_percent);
void settings_set_graph_time_scale_extra_percent(uint8_t extra_percent);
uint8_t settings_get_graph_temp_scale_extra_percent(void);
uint8_t settings_get_graph_time_scale_extra_percent(void);
uint8_t settings_get_last_builtin_profile_id(void);
void settings_set_last_builtin_profile_id(uint8_t builtin_id);

void settings_save(void);

#endif
