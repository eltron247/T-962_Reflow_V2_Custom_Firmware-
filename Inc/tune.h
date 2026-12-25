#ifndef TUNE_H
#define TUNE_H

#include "heat_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The tuning run: a fixed heating sequence that records both probes, then a fit of the heater model to the
 * record, done a little at a time once the heat is off. See docs/CONTROL_STRATEGY.md.
 *
 * The same save replaces the probe offsets with what a cold sample measured: both probes against the cold junction,
 * in the first minute after a switch-on and before any heat. */

#define TUNE_TARGET_C_X10 1400    /* The run's target for the supervisor. */
#define TUNE_START_MAX_C_X10 400  /* Both sides must be under this to start. */
#define TUNE_ACCEPT_C_X10    25   /* The largest fit error, RMS, whose constants are kept. */
#define TUNE_BOARD_MAX_C_X10 350  /* A junction over this is a warm board: no offsets are measured. */
#define TUNE_OFFSET_MAX_C_X10 200 /* The offset settings' range, either way. */

/* What became of the last tuning run. */
typedef enum
{
    TUNE_NO_RESULT,   /* None since start-up, or it is still running or fitting. */
    TUNE_SAVED,
    TUNE_TOO_ROUGH,   /* Kept the old constants: the fit's error is over TUNE_ACCEPT_C_X10. */
    TUNE_PROBE_STUCK, /* Kept the old constants. */
    TUNE_NOT_SAVED,   /* The flash write failed. */
    TUNE_CUT_SHORT    /* The run or its fit was ended before it finished. */
} tune_outcome_t;

/* What became of one side's offset. */
typedef enum
{
    TUNE_OFFSET_NOW,  /* Replaced by the measurement. */
    TUNE_OFFSET_KEPT, /* Measured, but the tune was not saved. */
    TUNE_OFFSET_NOT_A_SWITCH_ON,
    TUNE_OFFSET_HEATED,
    TUNE_OFFSET_MOVED,
    TUNE_OFFSET_BOARD_HOT,
    TUNE_OFFSET_UNREADABLE,
    TUNE_OFFSET_CJ_UNREADABLE,
    TUNE_OFFSET_AT_FLOOR,
    TUNE_OFFSET_TOO_FAR
} tune_offset_t;

/* What the last finished fit reports besides the constants. Sides are left, then right. */
typedef struct
{
    int16_t old_c_x10[2], new_c_x10[2]; /* The offsets before and after. */
    uint8_t why[2];                     /* tune_offset_t */
    int16_t fall_c_s_x100;              /* How fast the fan stage cooled the average. */
    int16_t gap_c_x10;                  /* The widest the sides came apart in it, each from its own rest. */
} tune_measured_t;

/* One control cycle's readings, for the cold sample. */
typedef struct
{
    bool heat_on, cj_valid, cj_hot, valid[2];
    uint16_t code[2];              /* The probes' raw ADC codes. */
    int16_t cj_c_x10, rise_c_x10[2]; /* The junction, and each probe's filtered reading over it. */
} tune_sample_t;

/* Once at start-up, before the first sample. Only a power-on reset gives a sample. */
void tune_sample_reset(bool switched_on);
/* Once per control cycle, whether or not a run is on. */
void tune_sample(const tune_sample_t *now);
/* Starts a new record. Forgets any fit still in progress and any report lines not yet sent. */
void tune_begin(void);
/* One control cycle of the run: records what the outputs did since the last one and says what to do next. */
void tune_cycle(const int16_t side_c_x10[2], bool heat_was_on, bool fan_was_on, bool *heat, bool *fan);
/* The sequence has finished and the run can be ended. */
bool tune_sequence_done(void);
/* The run has ended. Only a run whose sequence finished is fitted. */
void tune_end(void);
/* Drops the run or the fit under way. The report of a fit that had finished is still sent. */
void tune_cancel(void);
/* A fit is waiting or under way. */
bool tune_fitting(void);
/* A bounded amount of fitting. Call once per control cycle while no run is active. may_save says whether the
 * settings can be written now; a finished fit waits until they can. */
void tune_fit_task(bool may_save);
/* For the screen: reading it takes nothing from the serial report. After a finished fit, found (if not NULL) gets
 * the constants the fit found. */
tune_outcome_t tune_outcome(uint32_t found[HEAT_CONSTANTS]);
/* Valid once tune_outcome says a fit has finished. */
const tune_measured_t *tune_measured(void);
/* The reason in lower case, or "" for TUNE_OFFSET_NOW and TUNE_OFFSET_KEPT. */
const char *tune_offset_reason(tune_offset_t why);
/* Writes the next report line, if one is waiting. */
bool tune_report_pending(void);
bool tune_report(char *out, size_t size);

#endif
