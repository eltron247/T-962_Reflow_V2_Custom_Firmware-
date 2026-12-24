#ifndef TUNE_H
#define TUNE_H

#include "heat_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The tuning run: a fixed heating sequence that records both probes, then a fit of the heater model to the
 * record, done a little at a time once the heat is off. See docs/CONTROL_STRATEGY.md. */

#define TUNE_TARGET_C_X10 1400    /* The run's target for the supervisor. */
#define TUNE_START_MAX_C_X10 400  /* Both sides must be under this to start. */
#define TUNE_ACCEPT_C_X10    25   /* The largest fit error, RMS, whose constants are kept. */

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
/* Writes the next report line, if one is waiting. */
bool tune_report_pending(void);
bool tune_report(char *out, size_t size);

#endif
