/* Reads the LCD the driver latched. The glyphs are written out again here, so that a changed or missing glyph in
 * the firmware fails a test instead of agreeing with itself. */
#ifndef SCREEN_H
#define SCREEN_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "main.h"
#include "test.h"

static bool lcd_pixel(unsigned x, unsigned y)
{
    return (host_lcd[y / 8U][x] & (1U << (y % 8U))) != 0U;
}

/* The main 5x7 font, column by column, for the characters the screens under test draw. */
static const uint8_t *main_glyph(char c)
{
    static const uint8_t digits[10][5] = {
        {0x3e,0x51,0x49,0x45,0x3e}, {0,0x42,0x7f,0x40,0}, {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4b,0x31},
        {0x18,0x14,0x12,0x7f,0x10}, {0x27,0x45,0x45,0x45,0x39}, {0x3c,0x4a,0x49,0x49,0x30}, {1,0x71,9,5,3},
        {0x36,0x49,0x49,0x49,0x36}, {6,0x49,0x49,0x29,0x1e}
    };
    static const uint8_t letters[26][5] = {
        {0x7e,0x11,0x11,0x11,0x7e}, {0x7f,0x49,0x49,0x49,0x36}, {0x3e,0x41,0x41,0x41,0x22},
        {0x7f,0x41,0x41,0x22,0x1c}, {0x7f,0x49,0x49,0x49,0x41}, {0x7f,9,9,9,1}, {0x3e,0x41,0x49,0x49,0x7a},
        {0x7f,8,8,8,0x7f}, {0,0x41,0x7f,0x41,0}, {0x20,0x40,0x41,0x3f,1}, {0x7f,8,0x14,0x22,0x41},
        {0x7f,0x40,0x40,0x40,0x40}, {0x7f,2,4,2,0x7f}, {0x7f,2,0x0c,0x10,0x7f}, {0x3e,0x41,0x41,0x41,0x3e},
        {0x7f,9,9,9,6}, {0x3e,0x41,0x51,0x21,0x5e}, {0x7f,9,0x19,0x29,0x46}, {0x46,0x49,0x49,0x49,0x31},
        {1,1,0x7f,1,1}, {0x3f,0x40,0x40,0x40,0x3f}, {0x1f,0x20,0x40,0x20,0x1f}, {0x3f,0x40,0x38,0x40,0x3f},
        {0x63,0x14,8,0x14,0x63}, {3,4,0x78,4,3}, {0x61,0x51,0x49,0x45,0x43}
    };
    static const uint8_t blank[5], minus[5] = {0,0,8,0,0}, slash[5] = {0x20,0x10,8,4,2},
                         colon[5] = {0,0x24,0,0x24,0};
    if (c >= '0' && c <= '9')
        return digits[c - '0'];
    if (c >= 'A' && c <= 'Z')
        return letters[c - 'A'];
    CHECK(c == ' ' || c == '-' || c == '/' || c == ':');
    return c == ' ' ? blank : c == '-' ? minus : c == '/' ? slash : colon;
}

/* The text in the main font, 6 pixels a character, from column x of a row; inverted reads a filled row. */
static inline bool lcd_text(unsigned page, unsigned x, const char *text, bool inverted)
{
    unsigned mask = inverted ? 0xffU : 0U;
    for (; *text; ++text, x += 6U) {
        const uint8_t *glyph = main_glyph(*text);
        for (unsigned col = 0; col < 5U; ++col)
            if ((host_lcd[page][x + col] ^ mask) != glyph[col])
                return false;
        if (x + 5U < 128U && host_lcd[page][x + 5U] != mask)
            return false;
    }
    return true;
}

/* The side column's 3x5 font. Each octal digit is a row, the top one first, and 4 is its left column. */
static uint16_t small_glyph(char c)
{
    static const char letters[] = "ABCDEFIKLMOPRSTUV- :0123456789";
    static const uint16_t glyphs[] = {
        025755, 065656, 034443, 065556, 074647, 074644, 072227, 055655, 044447, 057755, 025552, 065644, 065655,
        034216, 072222, 055557, 055552, 000700, 000000, 002020,
        075557, 026227, 061247, 061216, 055711, 074616, 034652, 071222, 025252, 025316
    };
    const char *at = strchr(letters, c);
    CHECK(c && at);
    return glyphs[at - letters];
}

/* Small text with its top-left pixel at x, y. Inverted reads dark letters in a filled box. */
static inline bool small_text(unsigned x, unsigned y, const char *text, bool inverted)
{
    for (; *text; ++text, x += 4U) {
        uint16_t glyph = small_glyph(*text);
        for (unsigned row = 0; row < 5U; ++row)
            for (unsigned col = 0; col < 3U; ++col) {
                bool ink = (glyph >> (3U * (4U - row) + 2U - col)) & 1U;
                if (lcd_pixel(x + col, y + row) != (ink != inverted))
                    return false;
            }
    }
    return true;
}

/* A side column box over rows y0 to y1: filled from column 108 when selected, else a rule above and below. */
static inline bool side_box(unsigned y0, unsigned y1, bool selected)
{
    for (unsigned y = y0; y <= y1; ++y)
        if (lcd_pixel(108U, y) != selected)
            return false;
    for (unsigned x = 109U; x < 128U; ++x)
        if (!lcd_pixel(x, y0) || !lcd_pixel(x, y1))
            return false;
    return true;
}

/* The running profile's two boxes. "PAUSE" or "RESUME" in the upper one, or nothing when it is not offered. */
static inline bool run_pause(const char *word, bool selected)
{
    if (word == NULL) {
        for (unsigned y = 40U; y <= 52U; ++y)
            for (unsigned x = 108U; x < 128U; ++x)
                if (lcd_pixel(x, y))
                    return false;
        return true;
    }
    if (!side_box(40U, 52U, selected))
        return false;
    if (strcmp(word, "PAUSE") == 0)
        return small_text(109U, 44U, "PAUSE", selected);
    CHECK(strcmp(word, "RESUME") == 0);
    return small_text(113U, 41U, "RE-", selected) && small_text(111U, 47U, "SUME", selected);
}

static inline bool run_abort(bool selected)
{
    return side_box(55U, 63U, selected) && small_text(109U, 57U, "ABORT", selected);
}
#endif
