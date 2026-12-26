#ifndef PROFILES_H
#define PROFILES_H

#include <stdbool.h>
#include <stdint.h>
#include "storage.h"

#define PROFILE_CUSTOM_SLOTS 8U
#define PROFILE_NAME_LENGTH 18U
#define PROFILE_MAX_VALUES 48U
#define PROFILE_MAX_STEPS 8U
#define PROFILE_CURVE_INTERVAL_MS 10000U
#define PROFILE_MAX_SEGMENTS (PROFILE_MAX_VALUES - 1U)
#define PROFILE_MAX_STEP_SECONDS 600U
#define PROFILE_WAIT_MAX_MS 120000U
/* A profile may first heat the elements with its clock stopped, for at most this long. A requirement time. */
#define PROFILE_PREHEAT_MAX_MS 30000U
#define PROFILE_AMBIENT_C_X10 250
/* The coast after a peak is aimed this far above it: the model expects a little more than the oven gives. */
#ifndef PROFILE_COAST_ABOVE_C_X10
#define PROFILE_COAST_ABOVE_C_X10 15
#endif
/* A rising curve's aim is read this far ahead. It is the safety supervisor's target and what the screen draws.
 * The heat planner reads the curve itself. */
#define HEAT_LEAD_MS 8000U

typedef struct
{
    int16_t target_c_x10;
    uint32_t duration_ms;
} profile_step_t;

typedef enum
{
    PROFILE_STEPS = 0,
    PROFILE_CURVE
} profile_kind_t;

typedef struct
{
    char name[PROFILE_NAME_LENGTH + 1U];
    uint8_t kind;
    uint16_t count;
    uint16_t values[PROFILE_MAX_VALUES];
} profile_t;

_Static_assert(sizeof(profile_t) == 118U, "profile layout changed");

typedef enum
{
    PROFILE_BUILTIN_SN63PB37 = 0,
    PROFILE_BUILTIN_SN63PB37_RAMP,
    PROFILE_BUILTIN_SAC305,
    PROFILE_BUILTIN_LOWTEMP,
    PROFILE_BUILTIN_SAC305_RAMP,
    PROFILE_BUILTIN_COUNT
} profile_builtin_id_t;

#define PROFILE_ID_COUNT (PROFILE_BUILTIN_COUNT + PROFILE_CUSTOM_SLOTS)
/* The highest number a settings record can hold for a profile. Every number up to it has a meaning. */
#define PROFILE_STORED_CODE_MAX 14U

typedef struct
{
    uint8_t active;
    uint8_t completed;
    uint8_t paused;
    uint8_t current_step;
    uint8_t step_count;
    uint8_t rising;
    uint8_t heat_allowed;
    uint8_t cannot_follow;
    int16_t start_c_x10; /* This and the two targets are sensor temperatures. */
    int16_t current_target_c_x10;
    int16_t aim_c_x10;
    uint32_t elapsed_ms;
    uint32_t step_elapsed_ms;
    uint32_t step_remaining_ms;
    uint8_t preheating; /* Full heat before the clock starts. */
} profile_status_t;

void profiles_init(void);
void profiles_start(uint32_t now_ms, int16_t start_c_x10);
void profiles_abort(void);
uint8_t profiles_can_pause(uint32_t now_ms);
void profiles_toggle_pause(uint32_t now_ms);
void profiles_update(uint32_t now_ms, uint8_t average_valid, int16_t current_temp_c_x10);
/* The average rise the curve asks for over its first 30 s, C/s; zero or less when it asks for no heat. */
float profiles_first_rise_c_s(void);
/* The elements are ready: the profile clock starts now. */
void profiles_end_preheat(uint32_t now_ms);
const profile_status_t *profiles_get_status(void);
/* The running curve this long from now. Before the peak it is held at the peak once past the peak time: a planner
 * that saw the fall after the peak would trade height at the peak against it. After the peak it is held at the end
 * of the last step that holds or rises. */
int16_t profiles_curve_ahead_c_x10(uint32_t ahead_ms);
/* What the planner aims at: the same, but a rise into the peak is carried on past it. */
int16_t profiles_plan_ahead_c_x10(uint32_t ahead_ms);
/* In the climb into the peak, from its start until the peak, the highest reading a coast may reach; otherwise 0. */
int16_t profiles_coast_cap_c_x10(void);
/* Whether the profile is a built-in and, within what the heat plan sees and before the start of the climb into the
 * peak, its curve goes on from a rise to a less steep one or to a hold. */
bool profiles_flattens_ahead(void);
/* The current built-in or the custom slot working copy. */
const profile_t *profiles_get_profile(void);
/* Built-ins and the slot table, independent of selection and unsaved edits. */
const profile_t *profiles_get_by_id(unsigned id);
bool profiles_marked_untested(unsigned id); /* A built-in that has not been run on an oven. Never a custom slot. */
bool profiles_select_id(uint8_t id); /* Returns true for a custom slot. */
/* A settings record holds a stored code, not the list id: the ids move when the built-ins change and a stored
 * code does not. The first takes an id below PROFILE_ID_COUNT; the second takes any number. */
uint8_t profiles_stored_code(uint8_t id);
uint8_t profiles_id_from_stored(uint8_t code);
storage_save_result_t profiles_replace_slot(uint8_t slot, const profile_t *replacement);
int16_t profiles_get_melting_c_x10(int16_t peak_target_c_x10);
uint8_t profiles_segment_count(const profile_t *profile);
profile_step_t profiles_segment(const profile_t *profile, uint8_t index);
int16_t profiles_get_highest_target_c_x10(const profile_t *profile);
uint32_t profiles_get_total_duration_ms(const profile_t *profile);
/* The running curve at a time: sensor temperature, as start_c_x10 is (temps.h). Every other target here is the
 * profile's own number. */
int16_t profiles_get_curve_target_c_x10(const profile_t *profile, uint32_t elapsed_ms, int16_t start_c_x10);

void profiles_set_edit_step(uint8_t step_index);
uint8_t profiles_get_edit_step(void);
void profiles_adjust_edit_target_c_x10(int16_t delta_c_x10);
void profiles_adjust_edit_duration_s(int16_t delta_s);
bool profiles_save_pending(void);
storage_save_result_t profiles_save(void);
storage_save_result_t profiles_restore_defaults(void);
void profiles_select_default(void);
void profiles_select_builtin(profile_builtin_id_t builtin_id);
/* Slot and point indices are zero-based. Selection loads the session copy. */
void profiles_select_slot(uint8_t slot);
const char *profiles_get_slot_name(uint8_t slot);
bool profiles_set_step(uint8_t index, uint16_t target_c_x10, uint16_t seconds);
bool profiles_set_curve_point(uint8_t index, uint16_t target_c);
bool profiles_insert_step_after(uint8_t index);
bool profiles_delete_step(uint8_t index);

#endif /* PROFILES_H */
