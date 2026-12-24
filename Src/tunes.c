/* The tune table. It has no HAL in it: tools/tune_wav.py builds it for the host. */
#include "tunes.h"
#include <stddef.h>
#include <string.h>

static const tune_beep_t beethoven[] = {
  {15, 7}, {15, 7}, {15, 7}, {100, 40}, {15, 7}, {15, 7}, {15, 7}, {160, 0}
};
static const tune_beep_t coin[] = {
  {8, 7}, {70, 0}
};
static const tune_beep_t haircut[] = {
  {24, 6}, {10, 6}, {10, 6}, {24, 6}, {24, 36}, {24, 6}, {24, 0}
};
static const tune_beep_t imperial[] = {
  {42, 8}, {42, 8}, {42, 8}, {31, 6}, {7, 6}, {42, 8}, {31, 6}, {7, 6}, {90, 0}
};
static const tune_beep_t jingle[] = {
  {16, 7}, {16, 7}, {36, 10}, {16, 7}, {16, 7}, {36, 10}, {16, 7}, {16, 7}, {36, 7}, {16, 7}, {80, 0}
};
static const tune_beep_t mario[] = {
  {9, 6}, {9, 21}, {9, 21}, {9, 6}, {24, 6}, {24, 36}, {24, 36}, {24, 21}, {24, 21}, {24, 21}, {24, 6}, {24, 6},
  {9, 6}, {24, 0}
};
static const tune_beep_t rock_you[] = {
  {20, 17}, {20, 17}, {40, 35}, {20, 17}, {20, 17}, {40, 35}, {20, 17}, {20, 17}, {40, 35}, {20, 17}, {20, 17},
  {40, 0}
};
static const tune_beep_t tetris[] = {
  {34, 6}, {14, 6}, {14, 6}, {34, 6}, {14, 6}, {14, 6}, {34, 6}, {14, 6}, {14, 6}, {34, 6}, {14, 6}, {14, 6},
  {54, 6}, {14, 6}, {34, 6}, {34, 6}, {34, 6}, {34, 6}, {70, 0}
};
static const tune_beep_t wm_tell[] = {
  {7, 6}, {7, 6}, {17, 7}, {7, 6}, {7, 6}, {17, 7}, {7, 6}, {7, 6}, {17, 7}, {17, 7}, {17, 7}, {7, 6}, {7, 6},
  {17, 7}, {7, 6}, {7, 6}, {17, 7}, {60, 0}
};
static const tune_beep_t zelda[] = {
  {90, 6}, {42, 30}, {8, 6}, {8, 6}, {8, 6}, {8, 6}, {90, 30}, {14, 6}, {14, 6}, {14, 6}, {96, 0}
};

#define TUNE(number, name, beeps) {number, name, beeps, (uint8_t)(sizeof beeps / sizeof beeps[0])}

/* In the menu's order: by name. */
static const tune_t tunes[] = {
  TUNE(207U, "BEETHOVEN", beethoven),
  TUNE(202U, "COIN", coin),
  TUNE(208U, "HAIRCUT", haircut),
  TUNE(204U, "IMPERIAL", imperial),
  TUNE(209U, "JINGLE", jingle),
  TUNE(201U, "MARIO", mario),
  TUNE(210U, "ROCK YOU", rock_you),
  TUNE(205U, "TETRIS", tetris),
  TUNE(206U, "WM TELL", wm_tell),
  TUNE(203U, "ZELDA", zelda),
};
#define TUNE_COUNT (sizeof tunes / sizeof tunes[0])

unsigned tunes_count(void)
{
  return TUNE_COUNT;
}

const tune_t *tunes_get(unsigned index)
{
  return index < TUNE_COUNT ? &tunes[index] : NULL;
}

const tune_t *tunes_by_number(unsigned number)
{
  for (unsigned i = 0U; i < TUNE_COUNT; ++i)
    if (tunes[i].number == number)
      return &tunes[i];
  return NULL;
}

const tune_t *tunes_named(const char *name)
{
  for (unsigned i = 0U; i < TUNE_COUNT; ++i)
    if (strcmp(tunes[i].name, name) == 0)
      return &tunes[i];
  return NULL;
}
