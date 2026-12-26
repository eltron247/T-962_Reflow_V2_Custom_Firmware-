#ifndef APP_H
#define APP_H

#include "main.h"
#include "profiles.h"
#include "settings.h"
#include <stdbool.h>
#include <stdint.h>

#define APP_RUN_TRACE_MAX_SAMPLES 160U

typedef struct
{
    uint16_t left_raw;
    uint16_t right_raw;
    uint16_t cj_raw;
    uint16_t left_filtered_raw;
    uint16_t right_filtered_raw;
    uint16_t cj_filtered_raw;
    uint32_t left_mv;
    uint32_t right_mv;
    uint32_t cj_mv;
    uint32_t left_filtered_mv;
    uint32_t right_filtered_mv;
    uint32_t cj_filtered_mv;
    int16_t left_c_x10;
    int16_t left_uncalibrated_c_x10;
    int16_t right_uncalibrated_c_x10;
    int16_t right_c_x10;
    int16_t cj_c_x10;
    int16_t left_display_x10;
    int16_t right_display_x10;
    int16_t cj_display_x10;
    int16_t oven_avg_c_x10;
    int16_t oven_avg_display_x10;
    uint8_t oven_avg_valid;
    uint8_t one_probe; /* The average is one probe's reading; the other's is not valid. */
    uint8_t cj_valid;
} app_temps_t;


/* Live samples use 100 ms wall-time units; even the longest permitted run
 * (4800 s + 120 s of waits + 600 s paused) fits in uint16_t. */
typedef struct
{
    uint16_t elapsed_ds;
    int16_t aim_c_x10;      /* Board temperatures, this and the next. */
    int16_t measured_c_x10; /* INT16_MIN when no average is available */
} app_live_sample_t;

typedef struct
{
    uint8_t valid;
    uint8_t completed;
    uint32_t nominal_duration_ms;
    uint32_t total_elapsed_ms;
    uint32_t above_melt_ms;
    int16_t melting_c_x10;
    int16_t peak_c_x10; /* INT16_MIN until the first valid control sample */
    uint32_t live_profile_ms;
    app_live_sample_t live_latest;
    uint16_t live_count;
    app_live_sample_t live[APP_RUN_TRACE_MAX_SAMPLES];
    uint8_t target_hit_valid[PROFILE_MAX_STEPS];
    uint32_t target_hit_elapsed_ms[PROFILE_MAX_STEPS];
    int16_t target_hit_c_x10[PROFILE_MAX_STEPS];
} app_run_trace_t;

typedef struct
{
    app_temps_t temps;
    uint8_t fan_forced_on;
    uint8_t heat_output_on;
    uint8_t case_fan_output_on;
    uint8_t display_units_f;
    uint32_t fault_bits;
    uint8_t fault_critical;
    uint8_t control_enabled;
    uint8_t control_heat_request;
    uint8_t control_fan_request;
    uint8_t bake_warming_up;
    uint8_t tuning; /* A tuning run is active. */
    uint16_t bake_remaining_s;
    uint16_t bake_duration_s; /* The running hold's own timer: 0 when it has none, or no hold runs. */
    int16_t control_target_display_x10;
    uint8_t control_target_limited; /* The hold asked for more than a setpoint can reach: the target shown is that. */
    int16_t control_temp_display_x10;
    int16_t control_deadband_display_x10;
    int16_t control_cool_margin_display_x10;
    uint8_t profile_fan_duty_percent;
    int16_t case_fan_cj_setpoint_display_x10;
    uint8_t profile_active;
    uint8_t profile_paused;
    uint8_t profile_completed;
    uint8_t profile_step_index;
    uint8_t profile_step_count;
    int16_t profile_target_display_x10;
    int16_t profile_current_display_x10;
    uint32_t profile_step_elapsed_s;
    uint32_t profile_step_remaining_s;
} app_status_t;

/* Why a heat start is refused. */
typedef enum
{
    APP_START_OK = 0,
    APP_START_STOPPED, /* A stop is latched. */
    APP_START_RUNNING,
    APP_START_CJ_INVALID,
    APP_START_CJ_HOT,
    APP_START_LEFT_PROBE,
    APP_START_RIGHT_PROBE,
    APP_START_TOO_HOT /* A side is not cool enough to tune from. */
} app_refusal_t;

void app_init(void);
void app_task(uint32_t now_ms);

const app_status_t *app_get_status(void);
const app_run_trace_t *app_get_run_trace(void);
void app_toggle_fan_force(void);
void app_toggle_display_units(void);
void app_toggle_heat_force(uint32_t now_ms);
void app_start_hold(uint32_t now_ms, int16_t target_override_c_x10, uint32_t duration_ms);
void app_stop_hold(uint32_t now_ms);
/* A bad cold junction or probe, which refuses every serial start and auto-tune. */
app_refusal_t app_sensor_refusal(void);
/* Why auto-tune cannot start now. The one rule for the panel and serial `tune`. */
app_refusal_t app_tune_refusal(void);
/* Starts a tuning run, or says why not and changes nothing. */
app_refusal_t app_start_tune(uint32_t now_ms);
void app_adjust_hold_target_c_x10(int16_t delta_c_x10);
void app_adjust_deadband_c_x10(int16_t delta_c_x10);
void app_adjust_cool_margin_c_x10(int16_t delta_c_x10);
void app_adjust_profile_fan_duty_percent(int16_t delta_percent);
void app_adjust_case_fan_cj_setpoint_c_x10(int16_t delta_c_x10);
void app_adjust_unified_offset_c_x10(int16_t delta_c_x10);
/* A side's temperature as shown: moved by what the unified offset moves the average, so that the gap shown is the gap
 * measured. mean_c_x10 is the two sides' average as the caller rounds it; with one probe alone, that probe's reading
 * is the average instead. */
int16_t app_shown_side_c_x10(int16_t side_c_x10, int16_t mean_c_x10);
void app_adjust_left_cal_offset_c_x10(int16_t delta_c_x10);
void app_adjust_left_cal_gain_x1000(int16_t delta_x1000);
void app_adjust_right_cal_offset_c_x10(int16_t delta_c_x10);
void app_adjust_right_cal_gain_x1000(int16_t delta_x1000);
settings_save_result_t app_save_settings(void);
/* All five heater constants at once, for serial `model` and the panel's RESTORE DEFAULTS. Refused during a run;
 * a save that fails leaves the old five; a saved set drops a fit still under way. */
settings_save_result_t app_save_heat_model(const uint32_t millionths[HEAT_CONSTANTS]);
void app_refresh_settings_display(void);
void app_restore_settings(const settings_data_t *snapshot);
void app_toggle_profile(uint32_t now_ms);
void app_start_profile(uint32_t now_ms);
void app_toggle_profile_pause(uint32_t now_ms);
void app_abort_profile(void);
settings_save_result_t app_factory_reset(void);

#endif /* APP_H */
