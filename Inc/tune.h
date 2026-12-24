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

/* Starts a new record. Forgets any fit still in progress. */
void tune_begin(void);
/* One control cycle of the run: records what the outputs did since the last one and says what to do next. */
void tune_cycle(const int16_t side_c_x10[2], bool heat_was_on, bool fan_was_on, bool *heat, bool *fan);
/* The sequence has finished and the run can be ended. */
bool tune_sequence_done(void);
/* The run has ended. Only a run whose sequence finished is fitted. */
void tune_end(void);
void tune_cancel(void);
/* A fit is waiting or under way. */
bool tune_fitting(void);
/* A bounded amount of fitting. Call once per control cycle while no run is active. may_save says whether the
 * settings can be written now; a finished fit waits until they can. */
void tune_fit_task(bool may_save);
/* Writes the next report line, if one is waiting. */
bool tune_report_pending(void);
bool tune_report(char *out, size_t size);

#endif
