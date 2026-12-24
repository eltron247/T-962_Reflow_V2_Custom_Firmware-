#ifndef TUNES_H
#define TUNES_H

#include <stdint.h>

/* FINISH BEEP's tunes. The buzzer has one tone, so a tune is a rhythm of beeps. The setting stores a tune's number,
 * which is its own for good: a new tune takes an unused one. */
#define TUNES_NUMBER_FIRST 201U
#define TUNES_NUMBER_LAST  250U
#define TUNES_NAME_MAX     10U /* What fits beside FINISH BEEP in the small font. */
#define TUNES_UNIT_MS      10U

typedef struct
{
  uint8_t on, off; /* In units of TUNES_UNIT_MS. The last beep's off is 0. */
} tune_beep_t;

typedef struct
{
  uint8_t number;
  const char *name;
  const tune_beep_t *beeps;
  uint8_t count;
} tune_t;

unsigned tunes_count(void);
const tune_t *tunes_get(unsigned index);        /* In the menu's order, by name. NULL past the end. */
const tune_t *tunes_by_number(unsigned number); /* NULL when no tune has this number. */
const tune_t *tunes_named(const char *name);    /* NULL when no tune has this name. */

#endif /* TUNES_H */
