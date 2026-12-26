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
    static const uint8_t blank[5], minus[5] = {8,8,8,8,8}, slash[5] = {0x20,0x10,8,4,2},
                         colon[5] = {0,0x36,0x36,0,0}, dot[5] = {0,0,0x60,0,0},
                         percent[5] = {0x23,0x13,8,0x64,0x62}, plus[5] = {8,8,0x3e,8,8};
    if (c >= '0' && c <= '9')
        return digits[c - '0'];
    if (c >= 'A' && c <= 'Z')
        return letters[c - 'A'];
    if (c == '.' || c == '%' || c == '+')
        return c == '.' ? dot : c == '%' ? percent : plus;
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

/* The main menu with its cursor on this row and no other: 0 ABOUT, 1 SETUP, 2 BAKE, 3 SELECT PROFILE, 4 RUN.
 * The cursor's tag fills column 0 of its row. */
enum { MENU_ABOUT, MENU_SETUP, MENU_BAKE, MENU_SELECT, MENU_RUN };

static inline bool main_menu(unsigned cursor)
{
    for (unsigned item = MENU_ABOUT; item <= MENU_RUN; ++item)
        if (lcd_pixel(0U, 8U * (item + 1U)) != (item == cursor))
            return false;
    return lcd_text(0, 0, "MAIN MENU", false);
}

static uint16_t small_glyph(char c);

/* MAIN MENU's inverted profile row, the whole of it: the name centered, or, when the profile is marked, centered
 * left of UNTESTED, which is in the small font at the right end. */
static inline bool menu_profile_row(const char *name, bool untested)
{
    uint8_t ink[128] = {0};
    unsigned length = (unsigned)strlen(name);
    unsigned x = ((untested ? 94U : 128U) - (6U * length - 1U)) / 2U;
    for (unsigned i = 0; i < length; ++i, x += 6U)
        memcpy(&ink[x], main_glyph(name[i]), 5U);
    static const char mark[] = "UNTESTED";
    for (unsigned i = 0; untested && mark[i]; ++i) {
        uint16_t glyph = small_glyph(mark[i]);
        for (unsigned row = 0; row < 5U; ++row)
            for (unsigned col = 0; col < 3U; ++col)
                if ((glyph >> (3U * (4U - row) + 2U - col)) & 1U)
                    ink[96U + 4U * i + col] |= (uint8_t)(2U << row);
    }
    for (unsigned i = 0; i < 128U; ++i)
        if (host_lcd[6][i] != (uint8_t)~ink[i])
            return false;
    return true;
}

/* The side column's 3x5 font. Each octal digit is a row, the top one first, and 4 is its left column. */
static uint16_t small_glyph(char c)
{
    static const char letters[] = "ABCDEFGHIJKLMNOPRSTUVWYZ,- :0123456789/.QX";
    static const uint16_t glyphs[] = {
        025755, 065656, 034443, 065556, 074647, 074644, 034553, 055755, 072227, 011152, 055655, 044447, 057755, 065555,
        025552, 065644, 065655, 034216, 072222, 055557, 055552, 055775, 055222, 071247, 000024, 000700, 000000, 002020,
        075557, 026227, 061247, 061216, 055711, 074616, 034652, 071222, 025252, 025316, 011244, 000002, 025563, 055255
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

/* SELECT PROFILE while browsing: the up and down arrows and OK / SEL. */
static inline bool browsing(void)
{
    return side_box(0U, 10U, true) && side_box(13U, 23U, true) && side_box(49U, 63U, true) &&
           small_text(115U, 51U, "OK", true) && small_text(113U, 57U, "SEL", true);
}

/* A custom profile's boxes, with this one chosen. */
enum { BOX_USE, BOX_EDIT, BOX_BACK };

static inline bool boxes(unsigned chosen)
{
    return side_box(2U, 16U, chosen == BOX_USE) && small_text(113U, 7U, "USE", chosen == BOX_USE) &&
           side_box(24U, 38U, chosen == BOX_EDIT) && small_text(111U, 29U, "EDIT", chosen == BOX_EDIT) &&
           side_box(46U, 60U, chosen == BOX_BACK) && small_text(111U, 51U, "BACK", chosen == BOX_BACK);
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

/* BAKE/MANUAL MODE, idle: its items in cursor order. A selected row is inverted up to the side column. */
enum { BAKE_SETPOINT, BAKE_TIMER, BAKE_START, BAKE_BACK };

static inline bool bake_rows(unsigned item)
{
    return lcd_text(0, 0, "BAKE/MANUAL MODE", false) && (host_lcd[1][106] == 0xff) == (item == BAKE_SETPOINT) &&
           (host_lcd[2][106] == 0xff) == (item == BAKE_TIMER);
}

/* This item is selected and no other, with the START and BACK boxes beside it. */
static inline bool bake_selection(unsigned item)
{
    return bake_rows(item) && side_box(22U, 36U, item == BAKE_START) && small_text(109U, 27U, "START", item == BAKE_START) &&
           side_box(40U, 54U, item == BAKE_BACK) && small_text(111U, 45U, "BACK", item == BAKE_BACK);
}

/* A value of this row is being changed: the column shows the two arrows and OK / SAVE. */
static inline bool bake_editing(unsigned item)
{
    return bake_rows(item) && side_box(9U, 19U, true) && side_box(22U, 32U, true) && side_box(40U, 54U, true) &&
           small_text(115U, 42U, "OK", true) && small_text(111U, 48U, "SAVE", true);
}

/* Running or warming up: only STOP, selected. */
static inline bool bake_running(void)
{
    for (unsigned y = 37U; y < 56U; ++y)
        for (unsigned x = 108U; x < 128U; ++x)
            if (lcd_pixel(x, y))
                return false;
    return lcd_text(0, 0, "BAKE/MANUAL MODE", false) && side_box(22U, 36U, true) && small_text(111U, 27U, "STOP", true);
}

/* SETUP's rows, top to bottom. */
enum { SET_UNITS, SET_FINISH_BEEP, SET_PROFILE_FAN, SET_CASE_FAN, SET_LEFT_GAIN, SET_LEFT_OFFSET, SET_RIGHT_GAIN, SET_RIGHT_OFFSET,
       SET_UNIFIED_OFFSET, SET_DEADBAND, SET_GRAPH_TEMP, SET_AUTO_TUNE, SET_HEATER_MODEL, SET_MANUAL_FAN, SET_DIAG, SET_RESET, SET_BACK, SET_COUNT };
#define SETUP_ROWS 5U

/* The text row that shows item while item is selected. */
static inline unsigned setup_page(unsigned item)
{
    unsigned first = item < 2U ? 0U : item - 2U;
    if (first > SET_COUNT - SETUP_ROWS)
        first = SET_COUNT - SETUP_ROWS;
    return 1U + item - first;
}

/* SETUP with this row, and only this one, inverted up to the side column. */
static inline bool setup_selected(unsigned item)
{
    static const char *const labels[SET_COUNT] = {
        "UNITS", "FINISH BEEP", "PROFILE FAN", "CASE FAN", "LEFT GAIN", "LEFT OFFSET", "RIGHT GAIN", "RIGHT OFFSET", "UNIFIED OFFSET",
        "FAN DEADBAND", "GRAPH TEMP", "AUTO TUNE", "HEATER MODEL", "MANUAL FAN", "DIAGNOSTICS", "FACTORY RESET", "BACK"
    };
    unsigned at = setup_page(item);
    for (unsigned page = 1U; page <= SETUP_ROWS; ++page)
        if (!lcd_text(page, 0U, labels[item - at + page], page == at))
            return false;
    return lcd_text(0U, 0U, "SETUP", false);
}

/* The value at the right end of this text row. A minus sign is three pixels wide there, and DEFAULT, which would
 * run into its name, is in the small font. */
static inline bool setup_value(unsigned page, const char *value, bool inverted)
{
    if (strcmp(value, "DEFAULT") == 0)
        /* Also HEATER MODEL's. */
        return small_text(107U - (4U * 7U - 1U), 8U * page + 1U, value, inverted);
    unsigned negative = value[0] == '-' ? 1U : 0U;
    const char *digits = value + negative;
    unsigned x = 107U - (6U * (unsigned)strlen(digits) - 1U + 4U * negative);
    uint8_t mask = inverted ? 0xffU : 0U;
    for (unsigned col = 0U; negative && col < 4U; ++col, ++x)
        if ((host_lcd[page][x] ^ mask) != (col < 3U ? 8U : 0U))
            return false;
    for (; *digits; ++digits, x += 6U) {
        const uint8_t *glyph = main_glyph(*digits);
        for (unsigned col = 0U; col < 5U; ++col)
            if ((host_lcd[page][x + col] ^ mask) != glyph[col])
                return false;
    }
    return true;
}

/* UNIFIED OFFSET's value: its name leaves room for the small font only. */
static inline bool setup_unified_value(unsigned page, const char *value, bool inverted)
{
    unsigned x = 106U - (4U * (unsigned)strlen(value) - 1U);
    if (strlen(value) < 6U)
        return small_text(x, 8U * page + 1U, value, inverted);
    /* The longest gives up the minus sign's left column, which stays empty next to the name. */
    uint8_t mask = inverted ? 0xffU : 0U;
    for (unsigned col = 0U; col < 4U; ++col)
        if ((((host_lcd[page][x + col] ^ mask) >> 1U) & 0x1fU) != (col == 1U || col == 2U ? 4U : 0U))
            return false;
    return small_text(x + 4U, 8U * page + 1U, value + 1, inverted);
}

/* From MAIN MENU with the cursor on SELECT PROFILE, to SETUP with this row selected. */
static inline void open_setup(void (*press)(uint16_t), unsigned item)
{
    CHECK(main_menu(MENU_SELECT));
    press(UP_Pin);
    press(UP_Pin); /* SETUP. */
    press(OK_START_Pin);
    if (item <= SET_COUNT / 2U)
        for (unsigned i = 0U; i < item; ++i)
            press(DOWN_Pin);
    else
        for (unsigned i = item; i < SET_COUNT; ++i)
            press(UP_Pin);
    CHECK(setup_selected(item));
}

/* What power-on shows until a key or a couple of seconds. */
static inline bool start_screen(void)
{
    return lcd_text(1U, 30U, "T-962 V2", false) && lcd_text(2U, 30U, "FIRMWARE", false);
}

/* One UP press leaves it for MAIN MENU and does nothing else. No press when it is not up: a latched stop or a
 * factory reset boots past it. */
static inline void leave_start_screen(void (*press)(uint16_t))
{
    if (start_screen())
        press(UP_Pin);
}
#endif
