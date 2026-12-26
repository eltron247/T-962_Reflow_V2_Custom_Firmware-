#include "ui.h"
#include "app.h"
#include "control.h"
#include "sensors.h"
#include "board.h"
#include "commands.h"
#include "faults.h"
#include "profiles.h"
#include "settings.h"
#include "storage.h"
#include "supervisor.h"
#include "temps.h"
#include "tune.h"
#include "tunes.h"
#include "main.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
  uint8_t stable_pressed;
  uint8_t last_sample_pressed;
  bool held_over;
  uint32_t last_change_ms;
  uint32_t last_repeat_ms;
  uint16_t repeats; /* Since this press began. */
} button_debounce_t;

typedef enum
{
  UI_PAGE_HOME = 0, /* MAIN MENU */
  UI_PAGE_SELECT,   /* SELECT PROFILE */
  UI_PAGE_EDITOR,
  UI_PAGE_RUN,
  UI_PAGE_PROFILE_STATUS,
  UI_PAGE_RESULT,   /* After a profile's normal end. */
  UI_PAGE_SETUP,
  UI_PAGE_DIAG,
  UI_PAGE_FACTORY_RESET,
  UI_PAGE_START, /* At power-on. */
  UI_PAGE_ABOUT,
  UI_PAGE_TUNE, /* AUTO TUNE */
  UI_PAGE_MODEL, /* HEATER MODEL */
  UI_PAGE_COUNT
} ui_page_t;

/* What AUTO TUNE shows. It follows the tuning run and its fit, whoever started them. */
typedef enum
{
  UI_TUNE_READY = 0, /* START, or why not */
  UI_TUNE_RUNNING,
  UI_TUNE_FITTING,
  UI_TUNE_RESULT
} ui_tune_view_t;

typedef enum
{
  UI_TUNE_START = 0,
  UI_TUNE_BACK,
  UI_TUNE_ITEM_COUNT
} ui_tune_item_t;

/* The main menu's rows, top to bottom. */
typedef enum
{
  UI_MENU_ABOUT = 0,
  UI_MENU_SETUP,
  UI_MENU_BAKE,
  UI_MENU_SELECT,
  UI_MENU_RUN,
  UI_MENU_COUNT
} ui_menu_item_t;

/* The boxes SELECT PROFILE opens on a custom profile. */
typedef enum
{
  UI_BOX_USE = 0,
  UI_BOX_EDIT,
  UI_BOX_BACK,
  UI_BOX_COUNT
} ui_box_item_t;

typedef enum
{
  UI_EDITOR_POINT = 0,
  UI_EDITOR_TEMP,
  UI_EDITOR_TIME,
  UI_EDITOR_ADD,
  UI_EDITOR_DELETE,
  UI_EDITOR_BACK,
  UI_EDITOR_COUNT
} ui_editor_field_t;

typedef enum
{
  UI_RUN_ITEM_TARGET = 0,
  UI_RUN_ITEM_TIME,
  UI_RUN_ITEM_START,
  UI_RUN_ITEM_BACK,
  UI_RUN_ITEM_COUNT
} ui_run_item_t;

typedef enum
{
  UI_PROFILE_ITEM_PAUSE = 0, /* PAUSE or RESUME */
  UI_PROFILE_ITEM_ABORT,
  UI_PROFILE_ITEM_COUNT
} ui_profile_item_t;

/* The second page of DIAGNOSTICS and FACTORY RESET: what the two boxes are. */
typedef enum
{
  UI_DIALOG_ACT = 0, /* TEST or RESET */
  UI_DIALOG_BACK,
  UI_DIALOG_COUNT
} ui_dialog_item_t;

/* One row of SETUP. A row has a value that OK edits and UP and DOWN change, or an action that OK performs. */
typedef struct
{
  const char *label;
  void (*value)(char *dst, size_t size); /* NULL: nothing on the right. */
  void (*adjust)(int steps);             /* NULL: ok() is the action. */
  void (*ok)(void);
  uint8_t fast;                          /* Steps at a time once a held key has repeated for a while. */
  uint8_t probe;                         /* UI_PROBE_*: whose live temperature the row shows below the list. */
} ui_setting_t;

#define UI_PROBE_NONE  0U
#define UI_PROBE_LEFT  1U
#define UI_PROBE_RIGHT 2U

typedef enum
{
  UI_EDIT_NONE = 0,
  UI_EDIT_SETTINGS,
  UI_EDIT_PROFILE
} ui_edit_mode_t;

/* What the graph in lcd_back was drawn from. It is redrawn only when this changes. */
typedef struct
{
  uint8_t page; /* UI_PAGE_COUNT: no graph is there. */
  uint8_t units_f;
  uint8_t temp_scale;
  uint8_t id;
  int16_t start_c_x10; /* Board temperature. */
  int16_t unified_offset_c_x10;
  uint16_t elapsed_ds;
} ui_graph_key_t;

typedef struct
{
  const char *save_message;
  uint32_t last_lcd_update_ms;
  button_debounce_t up;
  button_debounce_t down;
  button_debounce_t ok;
  uint8_t lcd_front[8][128];
  uint8_t lcd_back[8][128];
  settings_data_t settings_before_edit;
  ui_edit_mode_t edit_mode;
  uint8_t page;
  uint8_t menu_item;
  uint8_t select_id; /* The profile SELECT PROFILE shows. Looking at it does not select it. */
  bool boxes_open;
  uint8_t box_item;
  uint8_t editor_field;
  uint16_t editor_before;
  uint8_t run_item;
  uint8_t profile_item;
  bool profile_pause_visible;
  ui_graph_key_t graph;
  uint8_t setup_item;
  uint8_t dialog_item;
  uint32_t ok_press_ms;
  bool ok_navigation_overlap;
  bool ok_heat_blocked;
  bool redraw_pending;
  uint32_t start_ms; /* When the start screen appeared. */
  uint8_t tune_view;
  uint8_t tune_item;
  bool tune_watch; /* A tuning run was shown and its result has not been left with OK. */
  bool tune_model; /* A result shows its constants, not its offsets and cooling. One that was not saved opens so. */
  uint32_t tune_start_ms;
  uint32_t model_shown[HEAT_CONSTANTS]; /* What HEATER MODEL shows. */
} ui_state_t;

#define UI_LCD_UPDATE_MS 250U
#define UI_DEBOUNCE_MS   20U
#define UI_RESUME_GUARD_MS 1000U /* A repeated press on PAUSE must not resume. */
#define UI_START_GUARD_MS 400U   /* A double tap must not start heat; a quick select, then start, must. */
#define UI_REPEAT_START_MS 500U
#define UI_START_SCREEN_MS 2000U /* How long the start screen stays with no key: what it is for. */
#define UI_REPEAT_RATE_MS  100U
#define UI_BAKE_REPEAT_MINUTES 10
#define UI_FAST_AFTER_REPEATS  10U /* A key held this long changes a SETUP value in larger steps. */
#define UI_SETUP_ROWS          5U
#define UI_EDIT_MAX_C_X10      2600 /* The editor's scale is fixed, so that a changed point moves, not the scale. */
#define UI_FIELD_HEIGHT        9U
#define BUZZER_SHORT_MS 70U
#define BUZZER_FINISHED_MS 300U
#define BUZZER_GAP_MS 90U
/* Silence before whatever takes over from a tune, so that it does not run on from the tune's beep. With the main
 * loop's passes it is heard as 50 to 60 ms: a stop's alarm must not wait longer. */
#define BUZZER_HANDOVER_MS 50U

#define UI_GRAPH_MIN_C_X10       0
#define UI_GRAPH_MIN_MAX_C_X10 1000
#define UI_GRAPH_MAX_C_X10    3500

/* The graph screens: name on row 0, the graph and its axes in columns 0 to 106, and a side column from column
 * 109 that shows what the buttons do. Columns 107 and 108 are blank; a selected box also fills column 108, so
 * that a five-letter word in it has a left edge. */
#define UI_PLOT_LEFT   13U
#define UI_PLOT_RIGHT  106U
#define UI_PLOT_TOP    9U
#define UI_PLOT_BOTTOM 55U
#define UI_AXIS_X      12U
#define UI_AXIS_Y      56U
#define UI_SIDE_X      109U
#define UI_FILL_X      (UI_SIDE_X - 1U)
#define UI_SIDE_WIDTH  19U
#define UI_TIME_LABEL_MIN_PX 16U /* Between time labels, so that they do not run together. */
#define UI_UNTESTED_X 96U /* UNTESTED on MAIN MENU ends one pixel short of the right edge. */

#define LCD_CONTROLLER_A    0x01U
#define LCD_CONTROLLER_B    0x02U
#define LCD_CONTROLLER_BOTH (LCD_CONTROLLER_A | LCD_CONTROLLER_B)

static ui_state_t g_ui;

static bool ButtonPressed(GPIO_TypeDef *port, uint16_t pin);
static bool ButtonUpdate(button_debounce_t *btn, bool sample_pressed, uint32_t now_ms);
static bool ButtonRepeat(button_debounce_t *btn, uint32_t now_ms);

static uint8_t buzzer_count;
static uint16_t buzzer_on_ms;
static bool buzzer_finish; /* The pattern playing is a finish beep of a chosen length, or a tune. */
static uint32_t buzzer_start;     /* When the pattern was asked for. */
static uint32_t buzzer_from;      /* The tick it sounds from. */
static bool buzzer_waiting;       /* It has not begun: it takes over from a tune, and silence comes first. */
static const tune_t *buzzer_tune; /* NULL: no tune is playing. */
static int buzzer_part;           /* A tune's: even a beep and odd the gap after it. */
static uint32_t buzzer_edge;      /* The tick that ends the part. */
static bool buzzer_cut;           /* A tune ended at buzzer_cut_ms, and the silence after it may not be over. */
static uint32_t buzzer_cut_ms;
static stop_cause_t displayed_stop;
static bool stop_ready;
static uint32_t stop_beep_ms;

static void Buzzer_Play(uint8_t count, uint16_t on_ms)
{
  uint32_t now_ms = HAL_GetTick();
  /* A tune may have been ended by the key press that asks for this pattern, so the time is kept, not the tune. */
  buzzer_cut = buzzer_tune != NULL || (buzzer_cut && now_ms - buzzer_cut_ms < BUZZER_HANDOVER_MS);
  if (buzzer_tune != NULL)
    buzzer_cut_ms = now_ms;
  buzzer_finish = false;
  buzzer_tune = NULL;
  buzzer_count = count;
  buzzer_on_ms = on_ms;
  buzzer_start = now_ms;
  buzzer_waiting = buzzer_cut && count != 0U;
  buzzer_from = buzzer_waiting ? buzzer_cut_ms + BUZZER_HANDOVER_MS : now_ms;
  board_buzzer_set(count != 0U && !buzzer_waiting);
}

static void Buzzer_BeepCount(uint8_t count)
{
  if (buzzer_count == 0U || buzzer_on_ms == BUZZER_SHORT_MS)
    Buzzer_Play(count, BUZZER_SHORT_MS);
}

static uint32_t Buzzer_PartMs(const tune_t *tune, int part)
{
  const tune_beep_t *beep = &tune->beeps[part / 2];
  return (uint32_t)(part % 2 == 0 ? beep->on : beep->off) * TUNES_UNIT_MS;
}

/* A tune plays once. It counts as a beep of a chosen length: a new press ends it, and a key's own beep does not
 * overwrite it. */
static void Buzzer_PlayTune(const tune_t *tune)
{
  Buzzer_Play(1U, 0U);
  buzzer_finish = true;
  buzzer_tune = tune;
  buzzer_part = 0;
  buzzer_edge = buzzer_from + Buzzer_PartMs(tune, 0);
}

/* The end of a profile or a timed bake, as the FINISH BEEP setting says. */
static void Buzzer_Finish(void)
{
  uint8_t beep = settings_get()->finish_beep;
  const tune_t *tune = tunes_by_number(beep);
  if (beep >= 1U && beep <= SETTINGS_BEEP_MAX_DS)
  {
    Buzzer_Play(1U, (uint16_t)(beep * 100U));
    buzzer_finish = true;
  }
  else if (tune != NULL)
    Buzzer_PlayTune(tune);
  else if (beep != SETTINGS_BEEP_OFF)
    Buzzer_Play(3U, BUZZER_FINISHED_MS);
}

static void UI_ReportSave(settings_save_result_t result)
{
  switch (result)
  {
    case SETTINGS_SAVE_UNCHANGED:
    case SETTINGS_SAVE_WRITTEN:
      g_ui.save_message = "SAV";
      Buzzer_Play(2U, BUZZER_SHORT_MS);
      break;
    default:
      g_ui.save_message = "NOT SAVED";
      Buzzer_Play(3U, BUZZER_SHORT_MS);
      break;
  }
}

static void Buzzer_Update(uint32_t now_ms)
{
  if (buzzer_waiting)
  {
    if ((int32_t)(now_ms - buzzer_from) < 0)
      return;
    /* Counted from this pass, so that the first beep is whole. */
    buzzer_waiting = false;
    buzzer_from = now_ms;
    if (buzzer_tune != NULL)
      buzzer_edge = now_ms + Buzzer_PartMs(buzzer_tune, 0);
  }
  if (buzzer_tune != NULL)
  {
    /* Each part's end is counted from the pass that starts it: no beep or gap is ever shorter than the table says,
     * and a late pass stretches the tune. */
    if ((int32_t)(now_ms - buzzer_edge) >= 0)
    {
      if (++buzzer_part > 2 * (buzzer_tune->count - 1)) /* Past the last beep. */
      {
        Buzzer_Play(0U, 0U);
        return;
      }
      buzzer_edge = now_ms + Buzzer_PartMs(buzzer_tune, buzzer_part);
    }
    board_buzzer_set(buzzer_part % 2 == 0);
    return;
  }
  uint32_t elapsed = now_ms - buzzer_from;
  uint32_t period = buzzer_on_ms + BUZZER_GAP_MS;
  if (elapsed / period >= buzzer_count)
    buzzer_count = 0U;
  board_buzzer_set(buzzer_count != 0U && elapsed % period < buzzer_on_ms);
}

static void LCD_Init(void);
static void LCD_Select(uint8_t controller_mask);
static void LCD_SetDataBus(uint8_t data);
static void LCD_PulseEnable(void);
static void LCD_Command(uint8_t cmd, uint8_t controller_mask);
static void LCD_Data(uint8_t data, uint8_t controller_mask);
static void LCD_BufferClear(uint8_t buffer[8][128]);
static uint8_t Font5x7_GetColumn(char c, uint8_t col);
static void LCD_BufferWriteChar(uint8_t buffer[8][128], uint8_t x, uint8_t page, char c);
static void LCD_BufferWriteString(uint8_t buffer[8][128], uint8_t x, uint8_t page, const char *s);
static void LCD_BufferInvertPage(uint8_t buffer[8][128], uint8_t page);
static void LCD_BufferSetPixel(uint8_t buffer[8][128], uint8_t x, uint8_t y);
static void LCD_BufferDrawLine(uint8_t buffer[8][128], uint8_t x0, uint8_t y0, uint8_t x1, uint8_t y1);
static int UI_WholeDisplayTemp(int16_t c_x10, bool fahrenheit);
static void LCD_FlushDiff(void);

static void FormatDiagTripleLine(char *dst, char prefix, uint16_t a, uint16_t b, uint16_t c);
static void FormatDiagTempDualLine(char *dst, char left_prefix, int16_t left_x10, char right_prefix, int16_t right_x10, uint8_t units_f);
static void FormatStorageStatusLine(char *dst);
static void UI_Render(void);
static void UI_DrawEditor(void);
static void UI_DrawArrowBox(uint8_t y, bool up);
static void UI_ShowMainMenu(ui_menu_item_t item);
static void UI_ShowSelect(void);
static void UI_ShowRun(bool reflow, bool started);
static void UI_OpenDiag(void);
static void UI_OpenReset(void);
static void UI_OpenTune(void);
static void UI_OpenModel(void);
static void UI_ToggleFan(void);
static void UI_LeaveSetup(void);
static void UI_ButtonsScreenChanged(bool up, bool down, bool ok, uint32_t now_ms);
static void UI_RequestRedraw(bool changed_action);
static bool UI_IsNavigationLocked(const app_status_t *status);
static uint8_t UI_GetLockedPage(const app_status_t *status);

static bool ButtonPressed(GPIO_TypeDef *port, uint16_t pin)
{
  return (HAL_GPIO_ReadPin(port, pin) == GPIO_PIN_RESET);
}

static bool ButtonUpdate(button_debounce_t *btn, bool sample_pressed, uint32_t now_ms)
{
  if ((uint8_t)sample_pressed != btn->last_sample_pressed)
  {
    btn->last_sample_pressed = (uint8_t)sample_pressed;
    btn->last_change_ms = now_ms;
  }

  if ((now_ms - btn->last_change_ms) >= UI_DEBOUNCE_MS)
  {
    if (btn->stable_pressed != btn->last_sample_pressed)
    {
      btn->stable_pressed = btn->last_sample_pressed;
      if (btn->stable_pressed != 0U)
      {
        btn->last_repeat_ms = now_ms;
        btn->repeats = 0U;
        /* A new press ends a finish beep of a chosen length, or a tune. A key that was down before it started is not
         * one. */
        if (buzzer_finish && now_ms - btn->last_change_ms <= now_ms - buzzer_start)
          Buzzer_Play(0U, 0U);
        return true;
      }

      btn->held_over = false;
      btn->last_repeat_ms = 0U;
    }
  }

  return false;
}

static bool UI_UpdateOkButton(bool sample_pressed, uint32_t now_ms, bool block_heat)
{
  bool was_held_over = g_ui.ok.held_over;
  bool pressed = ButtonUpdate(&g_ui.ok, sample_pressed, now_ms);
  if (pressed)
    g_ui.ok_heat_blocked = block_heat;
  /* A rejected chord must not restart the guard for a clean retry. */
  if (was_held_over || (g_ui.ok.stable_pressed != 0U && !g_ui.ok_heat_blocked))
  {
    g_ui.ok_press_ms = now_ms; /* The guard starts when OK is let go. */
  }
  return pressed;
}

static bool ButtonRepeat(button_debounce_t *btn, uint32_t now_ms)
{
  if ((btn->stable_pressed == 0U) || (btn->last_repeat_ms == 0U))
  {
    return false;
  }

  if ((now_ms - btn->last_change_ms) < (UI_DEBOUNCE_MS + UI_REPEAT_START_MS))
  {
    return false;
  }

  if ((now_ms - btn->last_repeat_ms) >= UI_REPEAT_RATE_MS)
  {
    btn->last_repeat_ms = now_ms;
    if (btn->repeats < UINT16_MAX)
      btn->repeats++;
    return true;
  }

  return false;
}

static void LCD_Select(uint8_t controller_mask)
{
  HAL_GPIO_WritePin(LCD_CSA_GPIO_Port, LCD_CSA_Pin,
                    (controller_mask & LCD_CONTROLLER_A) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_CSB_GPIO_Port, LCD_CSB_Pin,
                    (controller_mask & LCD_CONTROLLER_B) ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

static void LCD_SetDataBus(uint8_t data)
{
  HAL_GPIO_WritePin(LCD_DB0_GPIO_Port, LCD_DB0_Pin, (data & 0x01U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_DB1_GPIO_Port, LCD_DB1_Pin, (data & 0x02U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_DB2_GPIO_Port, LCD_DB2_Pin, (data & 0x04U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_DB3_GPIO_Port, LCD_DB3_Pin, (data & 0x08U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_DB4_GPIO_Port, LCD_DB4_Pin, (data & 0x10U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_DB5_GPIO_Port, LCD_DB5_Pin, (data & 0x20U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_DB6_GPIO_Port, LCD_DB6_Pin, (data & 0x40U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_DB7_GPIO_Port, LCD_DB7_Pin, (data & 0x80U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

static void LCD_DelayUs(uint32_t us)
{
  for (uint32_t loops = us * 2U; loops != 0U; --loops)
    __NOP();
}

static void LCD_PulseEnable(void)
{
  HAL_GPIO_WritePin(LCD_E_GPIO_Port, LCD_E_Pin, GPIO_PIN_SET);
  LCD_DelayUs(2U);
  HAL_GPIO_WritePin(LCD_E_GPIO_Port, LCD_E_Pin, GPIO_PIN_RESET);
  LCD_DelayUs(2U);
}

static void LCD_Command(uint8_t cmd, uint8_t controller_mask)
{
  HAL_GPIO_WritePin(LCD_RS_GPIO_Port, LCD_RS_Pin, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_RW_GPIO_Port, LCD_RW_Pin, GPIO_PIN_RESET);
  LCD_Select(controller_mask);
  LCD_SetDataBus(cmd);
  LCD_PulseEnable();
}

static void LCD_Data(uint8_t data, uint8_t controller_mask)
{
  HAL_GPIO_WritePin(LCD_RS_GPIO_Port, LCD_RS_Pin, GPIO_PIN_SET);
  HAL_GPIO_WritePin(LCD_RW_GPIO_Port, LCD_RW_Pin, GPIO_PIN_RESET);
  LCD_Select(controller_mask);
  LCD_SetDataBus(data);
  LCD_PulseEnable();
}

static void LCD_BufferClear(uint8_t buffer[8][128])
{
  memset(buffer, 0, 8U * 128U);
}

static uint8_t Font5x7_GetColumn(char c, uint8_t col)
{
  static const uint8_t digits[10][5] = {
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}
  };
  switch (c)
  {
    case '0' ... '9': return digits[(uint8_t)(c - '0')][col];
    case ' ': return 0x00;
    case '.': return (col == 2U) ? 0x60U : 0x00U;
    case ':': return (col == 1U || col == 2U) ? 0x36U : 0x00U;
    case '/': return (uint8_t[]){0x20,0x10,0x08,0x04,0x02}[col];
    case '-': return 0x08U;
    case '+': return (uint8_t[]){0x08,0x08,0x3E,0x08,0x08}[col];
    case '%': return (uint8_t[]){0x23,0x13,0x08,0x64,0x62}[col];
    case '>': return (uint8_t[]){0x00,0x41,0x22,0x14,0x08}[col];
    case '!': return (uint8_t[]){0x00,0x00,0x5F,0x00,0x00}[col];
    case '"': return (uint8_t[]){0x00,0x07,0x00,0x07,0x00}[col];
    case '#': return (uint8_t[]){0x14,0x7F,0x14,0x7F,0x14}[col];
    case '$': return (uint8_t[]){0x24,0x2A,0x7F,0x2A,0x12}[col];
    case '&': return (uint8_t[]){0x36,0x49,0x55,0x22,0x50}[col];
    case '\'': return (uint8_t[]){0x00,0x00,0x07,0x00,0x00}[col];
    case '(': return (uint8_t[]){0x00,0x1C,0x22,0x41,0x00}[col];
    case ')': return (uint8_t[]){0x00,0x41,0x22,0x1C,0x00}[col];
    case '*': return (uint8_t[]){0x14,0x08,0x3E,0x08,0x14}[col];
    case ',': return (uint8_t[]){0x00,0x40,0x20,0x00,0x00}[col];
    case ';': return (uint8_t[]){0x00,0x40,0x24,0x00,0x00}[col];
    case '<': return (uint8_t[]){0x08,0x14,0x22,0x41,0x00}[col];
    case '=': return (uint8_t[]){0x14,0x14,0x14,0x14,0x14}[col];
    case '@': return (uint8_t[]){0x3E,0x41,0x5D,0x55,0x1E}[col];
    case '[': return (uint8_t[]){0x00,0x7F,0x41,0x41,0x00}[col];
    case '\\': return (uint8_t[]){0x02,0x04,0x08,0x10,0x20}[col];
    case ']': return (uint8_t[]){0x00,0x41,0x41,0x7F,0x00}[col];
    case '^': return (uint8_t[]){0x04,0x02,0x01,0x02,0x04}[col];
    case '_': return (uint8_t[]){0x40,0x40,0x40,0x40,0x40}[col];
    case '`': return (uint8_t[]){0x00,0x01,0x02,0x00,0x00}[col];
    case '{': return (uint8_t[]){0x08,0x36,0x41,0x41,0x00}[col];
    case '|': return (uint8_t[]){0x00,0x00,0x7F,0x00,0x00}[col];
    case '}': return (uint8_t[]){0x00,0x41,0x41,0x36,0x08}[col];
    case '~': return (uint8_t[]){0x08,0x04,0x08,0x10,0x08}[col];
    case 'A': return (uint8_t[]){0x7E,0x11,0x11,0x11,0x7E}[col];
    case 'B': return (uint8_t[]){0x7F,0x49,0x49,0x49,0x36}[col];
    case 'C': return (uint8_t[]){0x3E,0x41,0x41,0x41,0x22}[col];
    case 'D': return (uint8_t[]){0x7F,0x41,0x41,0x22,0x1C}[col];
    case 'E': return (uint8_t[]){0x7F,0x49,0x49,0x49,0x41}[col];
    case 'F': return (uint8_t[]){0x7F,0x09,0x09,0x09,0x01}[col];
    case 'G': return (uint8_t[]){0x3E,0x41,0x49,0x49,0x7A}[col];
    case 'H': return (uint8_t[]){0x7F,0x08,0x08,0x08,0x7F}[col];
    case 'I': return (uint8_t[]){0x00,0x41,0x7F,0x41,0x00}[col];
    case 'J': return (uint8_t[]){0x20,0x40,0x41,0x3F,0x01}[col];
    case 'K': return (uint8_t[]){0x7F,0x08,0x14,0x22,0x41}[col];
    case 'L': return (uint8_t[]){0x7F,0x40,0x40,0x40,0x40}[col];
    case 'M': return (uint8_t[]){0x7F,0x02,0x04,0x02,0x7F}[col];
    case 'N': return (uint8_t[]){0x7F,0x02,0x0C,0x10,0x7F}[col];
    case 'O': return (uint8_t[]){0x3E,0x41,0x41,0x41,0x3E}[col];
    case 'P': return (uint8_t[]){0x7F,0x09,0x09,0x09,0x06}[col];
    case 'Q': return (uint8_t[]){0x3E,0x41,0x51,0x21,0x5E}[col];
    case 'R': return (uint8_t[]){0x7F,0x09,0x19,0x29,0x46}[col];
    case 'S': return (uint8_t[]){0x46,0x49,0x49,0x49,0x31}[col];
    case 'T': return (uint8_t[]){0x01,0x01,0x7F,0x01,0x01}[col];
    case 'U': return (uint8_t[]){0x3F,0x40,0x40,0x40,0x3F}[col];
    case 'V': return (uint8_t[]){0x1F,0x20,0x40,0x20,0x1F}[col];
    case 'W': return (uint8_t[]){0x3F,0x40,0x38,0x40,0x3F}[col];
    case 'X': return (uint8_t[]){0x63,0x14,0x08,0x14,0x63}[col];
    case 'Y': return (uint8_t[]){0x03,0x04,0x78,0x04,0x03}[col];
    case 'Z': return (uint8_t[]){0x61,0x51,0x49,0x45,0x43}[col];
    case 's': return (uint8_t[]){0x48,0x54,0x54,0x54,0x20}[col];
    case '?':
    default: return (uint8_t[]){0x02,0x01,0x51,0x09,0x06}[col];
  }
}

static void LCD_BufferWriteChar(uint8_t buffer[8][128], uint8_t x, uint8_t page, char c)
{
  uint8_t col;
  if (page >= 8U || x >= 128U) return;
  for (col = 0U; col < 5U && x < 128U; col++, x++)
  {
    buffer[page][x] = Font5x7_GetColumn(c, col);
  }
  if (x < 128U) buffer[page][x] = 0x00U;
}

static void LCD_BufferWriteString(uint8_t buffer[8][128], uint8_t x, uint8_t page, const char *s)
{
  while ((*s != '\0') && (x <= 122U))
  {
    LCD_BufferWriteChar(buffer, x, page, *s++);
    x = (uint8_t)(x + 6U);
  }
}

static void LCD_BufferWriteName(uint8_t x, uint8_t page, const char *name)
{
  while (*name != '\0' && x <= 122U)
  {
    char c = *name++;
    if (c >= 'a' && c <= 'z')
      c = (char)(c - 'a' + 'A');
    LCD_BufferWriteChar(g_ui.lcd_back, x, page, c);
    x += 6U;
  }
}

static void LCD_BufferInvertPage(uint8_t buffer[8][128], uint8_t page)
{
  uint8_t x;

  if (page >= 8U)
  {
    return;
  }

  for (x = 0U; x < 128U; x++)
  {
    buffer[page][x] = (uint8_t)(~buffer[page][x]);
  }
}

static void LCD_BufferSetPixel(uint8_t buffer[8][128], uint8_t x, uint8_t y)
{
  if ((x >= 128U) || (y >= 64U))
  {
    return;
  }

  buffer[y >> 3U][x] |= (uint8_t)(1U << (y & 0x07U));
}

static void LCD_BufferClearPixel(uint8_t buffer[8][128], uint8_t x, uint8_t y)
{
  if (x < 128U && y < 64U)
    buffer[y >> 3U][x] &= (uint8_t)~(1U << (y & 0x07U));
}

/* The small font, for the side column and the graph labels: 3 columns by 5 rows. Each octal digit is a row,
 * the top one first, and 4 is its left column. */
static uint16_t Font3x5_Glyph(char c)
{
  static const uint16_t digits[10] = {
    075557, 026227, 061247, 061216, 055711, 074616, 034652, 071222, 025252, 025316
  };
  static const uint16_t letters[26] = {
    025755, 065656, 034443, 065556, 074647, 074644, 034553, 055755, 072227, 011152, 055655, 044447, 057755,
    065555, 025552, 065644, 025563, 065655, 034216, 072222, 055557, 055552, 055775, 055255, 055222, 071247
  };
  if (c >= '0' && c <= '9')
    return digits[c - '0'];
  if (c >= 'A' && c <= 'Z')
    return letters[c - 'A'];
  switch (c)
  {
    case ' ': return 000000;
    case ':': return 002020;
    case '-': return 000700;
    case ',': return 000024;
    case '.': return 000002;
    case '/': return 011244;
    case '%': return 051245;
    default:  return 071202; /* ? */
  }
}

/* Small text, 4 pixels a character, at any height. Inverse clears the glyph out of a filled box. */
static void LCD_Small(uint8_t x, uint8_t y, const char *s, bool inverse)
{
  for (; *s != '\0' && x <= 125U; ++s, x = (uint8_t)(x + 4U))
  {
    uint16_t glyph = Font3x5_Glyph(*s);
    for (uint8_t row = 0U; row < 5U; ++row)
      for (uint8_t col = 0U; col < 3U; ++col)
        if ((glyph >> (3U * (4U - row) + 2U - col)) & 1U)
        {
          if (inverse)
            LCD_BufferClearPixel(g_ui.lcd_back, x + col, y + row);
          else
            LCD_BufferSetPixel(g_ui.lcd_back, x + col, y + row);
        }
  }
}

static uint8_t LCD_SmallWidth(const char *s)
{
  size_t length = strlen(s);
  return length ? (uint8_t)(4U * length - 1U) : 0U;
}

static void LCD_Fill(uint8_t x0, uint8_t y0, uint8_t x1, uint8_t y1)
{
  for (uint8_t y = y0; y <= y1; ++y)
    for (uint8_t x = x0; x <= x1; ++x)
      LCD_BufferSetPixel(g_ui.lcd_back, x, y);
}

/* A button's box in the side column: filled when selected, otherwise a rule above and below. One or two lines. */
static void UI_DrawBox(uint8_t y, uint8_t height, bool selected, const char *top, const char *bottom)
{
  uint8_t last = (uint8_t)(y + height - 1U);
  uint8_t text_y = (uint8_t)(y + (height - (bottom != NULL ? 11U : 5U)) / 2U);
  if (selected)
    LCD_Fill(UI_FILL_X, y, 127U, last);
  else
  {
    LCD_Fill(UI_SIDE_X, y, 127U, y);
    LCD_Fill(UI_SIDE_X, last, 127U, last);
  }
  LCD_Small((uint8_t)(UI_SIDE_X + (UI_SIDE_WIDTH - LCD_SmallWidth(top)) / 2U), text_y, top, selected);
  if (bottom != NULL)
    LCD_Small((uint8_t)(UI_SIDE_X + (UI_SIDE_WIDTH - LCD_SmallWidth(bottom)) / 2U), text_y + 6U, bottom,
              selected);
}

static int16_t UI_AbsI16(int16_t v)
{
  return (v < 0) ? (int16_t)(-v) : v;
}

static void LCD_BufferDrawLine(uint8_t buffer[8][128], uint8_t x0, uint8_t y0, uint8_t x1, uint8_t y1)
{
  int16_t x = (int16_t)x0;
  int16_t y = (int16_t)y0;
  int16_t dx = UI_AbsI16((int16_t)x1 - (int16_t)x0);
  int16_t dy = (int16_t)(-UI_AbsI16((int16_t)y1 - (int16_t)y0));
  int16_t sx = (x0 < x1) ? 1 : -1;
  int16_t sy = (y0 < y1) ? 1 : -1;
  int16_t err = (int16_t)(dx + dy);

  for (;;)
  {
    LCD_BufferSetPixel(buffer, (uint8_t)x, (uint8_t)y);

    if ((x == (int16_t)x1) && (y == (int16_t)y1))
    {
      break;
    }

    {
      int16_t e2 = (int16_t)(2 * err);
      if (e2 >= dy)
      {
        err = (int16_t)(err + dy);
        x = (int16_t)(x + sx);
      }
      if (e2 <= dx)
      {
        err = (int16_t)(err + dx);
        y = (int16_t)(y + sy);
      }
    }
  }
}

static void UI_GetGraphScale(const profile_t *profile, int16_t start_c_x10, int16_t *min_c_x10, int16_t *max_c_x10)
{
  int16_t profile_max_c_x10 = UI_GRAPH_MIN_MAX_C_X10;
  uint8_t extra_pct = settings_get_graph_temp_scale_extra_percent();
  int32_t scaled_max;

  *min_c_x10 = start_c_x10 < UI_GRAPH_MIN_C_X10 ? start_c_x10 : UI_GRAPH_MIN_C_X10;
  if (start_c_x10 > profile_max_c_x10)
    profile_max_c_x10 = start_c_x10;

  int16_t peak = profiles_get_highest_target_c_x10(profile);
  if (peak > profile_max_c_x10)
    profile_max_c_x10 = peak;

  scaled_max = ((int32_t)profile_max_c_x10 * (int32_t)(100U + extra_pct)) / 100;
  *max_c_x10 = (int16_t)scaled_max;

  if (*max_c_x10 < UI_GRAPH_MIN_MAX_C_X10)
  {
    *max_c_x10 = UI_GRAPH_MIN_MAX_C_X10;
  }
  if (*max_c_x10 > UI_GRAPH_MAX_C_X10)
  {
    *max_c_x10 = UI_GRAPH_MAX_C_X10;
  }
}

static uint8_t UI_GraphY(int16_t temp_c_x10, int16_t min_c_x10, int16_t max_c_x10, uint8_t y_top, uint8_t y_bottom)
{
  int32_t range = (int32_t)max_c_x10 - (int32_t)min_c_x10;
  int32_t height = (int32_t)y_bottom - (int32_t)y_top;
  int32_t scaled;

  if (range <= 0)
  {
    return y_bottom;
  }

  if (temp_c_x10 < min_c_x10)
  {
    temp_c_x10 = min_c_x10;
  }
  if (temp_c_x10 > max_c_x10)
  {
    temp_c_x10 = max_c_x10;
  }

  scaled = (((int32_t)temp_c_x10 - (int32_t)min_c_x10) * height) / range;
  return (uint8_t)((int32_t)y_bottom - scaled);
}

static void UI_LivePlotLine(uint8_t x0, uint8_t y0, uint8_t x1, uint8_t y1, bool dotted)
{
  int dx = x1 - x0;
  int dy = y1 - y0;
  bool steep = UI_AbsI16(dy) > dx;
  if (!steep)
  {
    for (int x = x0; x <= x1; ++x)
    {
      if (!dotted || (x & 1) == 0)
      {
        int magnitude = dx ? (UI_AbsI16(dy) * (x - x0) + dx / 2) / dx : 0;
        LCD_BufferSetPixel(g_ui.lcd_back, x, dy < 0 ? y0 - magnitude : y0 + magnitude);
      }
    }
    return;
  }

  /* Steep segments cover a vertical span per column. Write page masks so
   * even a full-height jump takes at most five writes per column. */
  int start = y0;
  for (int x = x0; x <= x1; ++x)
  {
    int end = x == x1 ? y1 : y0 + dy * (2 * (x - x0) + 1) / (2 * dx);
    int top = start < end ? start : end;
    int bottom = start > end ? start : end;
    for (int page = top / 8; page <= bottom / 8; ++page)
    {
      unsigned mask = 0xffU;
      if (page == top / 8)
        mask &= 0xffU << (top % 8);
      if (page == bottom / 8)
        mask &= 0xffU >> (7 - bottom % 8);
      g_ui.lcd_back[page][x] |= (uint8_t)(dotted ? mask & 0x55U : mask);
    }
    start = end;
  }
}

static uint8_t UI_PlotX(uint32_t ms, uint32_t total_ms)
{
  return (uint8_t)(UI_PLOT_LEFT + ms * (UI_PLOT_RIGHT - UI_PLOT_LEFT) / total_ms);
}

static uint8_t UI_PlotY(int16_t temp_c_x10, int16_t min_c_x10, int16_t max_c_x10)
{
  return UI_GraphY(temp_c_x10, min_c_x10, max_c_x10, UI_PLOT_TOP, UI_PLOT_BOTTOM);
}

/* Axes, temperature labels every 50 C or 100 F, time labels in minutes, a dot where two labels cross, and the
 * unit in the bottom-left corner. */
static void UI_DrawGraphFrame(int16_t min_c_x10, int16_t max_c_x10, uint32_t total_ms, bool fahrenheit)
{
  static const uint8_t minute_steps[] = {1U, 2U, 5U, 10U, 20U, 30U, 60U};
  char tiny[12];
  uint32_t step_ms = 60000U;
  for (uint8_t i = 0U; i < sizeof minute_steps; ++i)
  {
    step_ms = minute_steps[i] * 60000U;
    if (step_ms / 100U * (UI_PLOT_RIGHT - UI_PLOT_LEFT) / (total_ms / 100U + 1U) >= UI_TIME_LABEL_MIN_PX)
      break;
  }

  LCD_BufferDrawLine(g_ui.lcd_back, UI_AXIS_X, 8U, UI_AXIS_X, UI_AXIS_Y);
  LCD_BufferDrawLine(g_ui.lcd_back, UI_AXIS_X, UI_AXIS_Y, UI_PLOT_RIGHT, UI_AXIS_Y);
  LCD_Small(0U, 59U, fahrenheit ? "F" : "C", false);

  for (uint32_t ms = 0U; ms <= total_ms; ms += step_ms)
  {
    uint8_t x = UI_PlotX(ms, total_ms);
    snprintf(tiny, sizeof tiny, "%u", (unsigned)(ms / 60000U));
    int left = x - LCD_SmallWidth(tiny) / 2;
    int limit = (int)UI_PLOT_RIGHT + 1 - LCD_SmallWidth(tiny);
    if (left > limit)
      left = limit;
    LCD_BufferSetPixel(g_ui.lcd_back, x, UI_AXIS_Y + 1U);
    LCD_Small((uint8_t)left, 59U, tiny, false);
  }

  int interval = fahrenheit ? 100 : 50;
  int lowest = UI_WholeDisplayTemp(min_c_x10, fahrenheit);
  int highest = UI_WholeDisplayTemp(max_c_x10, fahrenheit);
  for (int value = lowest / interval * interval; value <= highest; value += interval)
  {
    int16_t c_x10 = (int16_t)(fahrenheit ? (value - 32) * 50 / 9 : value * 10);
    if (c_x10 < min_c_x10 || c_x10 > max_c_x10)
      continue;
    uint8_t y = UI_PlotY(c_x10, min_c_x10, max_c_x10);
    snprintf(tiny, sizeof tiny, "%d", value);
    LCD_Small((uint8_t)(UI_AXIS_X - 1U - LCD_SmallWidth(tiny)), (uint8_t)(y < 10U ? 8U : y - 2U), tiny, false);
    for (uint32_t ms = step_ms; ms <= total_ms; ms += step_ms)
      LCD_BufferSetPixel(g_ui.lcd_back, UI_PlotX(ms, total_ms), y);
  }
}

/* What was asked, dotted, and what was measured, solid. Returns where the asked line ends. */
static void UI_DrawHistory(const app_run_trace_t *trace, uint32_t total, int16_t min_c_x10, int16_t max_c_x10,
                           uint8_t *end_x, uint8_t *end_aim_y)
{
  uint8_t last_x = 0U, last_aim_y = 0U, last_measured_y = 0U;
  bool have_measured = false;
  for (uint16_t i = 0; i <= trace->live_count; ++i)
  {
    const app_live_sample_t *sample = i < trace->live_count ? &trace->live[i] : &trace->live_latest;
    uint8_t x = UI_PlotX(sample->elapsed_ds * 100U, total);
    uint8_t y = UI_PlotY(sample->aim_c_x10, min_c_x10, max_c_x10);
    if (i == 0U)
      LCD_BufferSetPixel(g_ui.lcd_back, x, y);
    else
      UI_LivePlotLine(last_x, last_aim_y, x, y, true);
    last_aim_y = y;

    if (sample->measured_c_x10 != INT16_MIN)
    {
      y = UI_PlotY(sample->measured_c_x10, min_c_x10, max_c_x10);
      if (have_measured)
        UI_LivePlotLine(last_x, last_measured_y, x, y, false);
      else
        LCD_BufferSetPixel(g_ui.lcd_back, x, y);
      last_measured_y = y;
    }
    have_measured = sample->measured_c_x10 != INT16_MIN;
    last_x = x;
  }
  *end_x = last_x;
  *end_aim_y = last_aim_y;
}

static void UI_DrawLiveGraph(const app_run_trace_t *trace, bool fahrenheit)
{
  const profile_t *profile = profiles_get_profile();
  int16_t start = profiles_get_status()->start_c_x10;
  int16_t min_c_x10, max_c_x10;
  UI_GetGraphScale(profile, temps_board_c_x10(start), &min_c_x10, &max_c_x10);
  if (trace->peak_c_x10 > max_c_x10)
    max_c_x10 = trace->peak_c_x10;

  uint32_t now = trace->live_latest.elapsed_ds * 100U;
  uint32_t remaining = trace->nominal_duration_ms - trace->live_profile_ms;
  uint32_t total = now + remaining;
  /* The sampled time can trail the profile's clock by part of a second. That must not cost the last time label. */
  if (total < trace->nominal_duration_ms)
    total = trace->nominal_duration_ms;
  if (total == 0U)
    total = 1U;
  UI_DrawGraphFrame(min_c_x10, max_c_x10, total, fahrenheit);

  uint8_t last_x, last_aim_y;
  UI_DrawHistory(trace, total, min_c_x10, max_c_x10, &last_x, &last_aim_y);

  /* Start the forecast at the nominal curve's current position. A rising
   * look-ahead aim and the nominal curve can differ at this boundary. */
  if (remaining != 0U)
  {
    int16_t from_c_x10 =
        temps_board_setpoint_c_x10(profiles_get_curve_target_c_x10(profile, trace->live_profile_ms, start));
    /* The forecast is flat where the profile asks for more than a setpoint can reach. */
    int16_t limit_c_x10 = temps_board_max_c_x10();
    if (limit_c_x10 < from_c_x10)
      limit_c_x10 = from_c_x10;
    last_aim_y = UI_PlotY(from_c_x10, min_c_x10, max_c_x10);
    uint32_t end_ms = 0U;
    uint8_t segments = profiles_segment_count(profile);
    for (uint8_t i = 0; i < segments; ++i)
    {
      profile_step_t segment = profiles_segment(profile, i);
      end_ms += segment.duration_ms;
      if (end_ms <= trace->live_profile_ms)
        continue;
      uint8_t x = UI_PlotX(now + end_ms - trace->live_profile_ms, total);
      int16_t to_c_x10 = segment.target_c_x10;
      uint8_t y = UI_PlotY(to_c_x10 > limit_c_x10 ? limit_c_x10 : to_c_x10, min_c_x10, max_c_x10);
      if ((from_c_x10 > limit_c_x10) != (to_c_x10 > limit_c_x10))
      {
        uint8_t bend_x = (uint8_t)(last_x + (x - last_x) * (limit_c_x10 - from_c_x10) / (to_c_x10 - from_c_x10));
        uint8_t bend_y = UI_PlotY(limit_c_x10, min_c_x10, max_c_x10);
        UI_LivePlotLine(last_x, last_aim_y, bend_x, bend_y, true);
        last_x = bend_x;
        last_aim_y = bend_y;
      }
      UI_LivePlotLine(last_x, last_aim_y, x, y, true);
      from_c_x10 = to_c_x10;
      last_x = x;
      last_aim_y = y;
    }
  }
}

/* The profile asks for more than a setpoint can reach: up to where it is followed, at the graph's top left. */
static void UI_DrawMaxTag(const profile_t *profile, bool fahrenheit)
{
  if (!temps_setpoint_limited(profiles_get_highest_target_c_x10(profile)))
    return;
  int max = temps_board_max_c_x10();
  char tiny[12]; /* Whole degrees, truncated: never overstated. */
  if (fahrenheit)
    snprintf(tiny, sizeof tiny, "MAX %dF", (max * 9 / 5 + 320) / 10);
  else
    snprintf(tiny, sizeof tiny, "MAX %dC", max / 10);
  for (uint8_t y = 8U; y < 15U; ++y)
    for (uint8_t x = UI_PLOT_LEFT; x < UI_PLOT_LEFT + LCD_SmallWidth(tiny) + 2U; ++x)
      LCD_BufferClearPixel(g_ui.lcd_back, x, y);
  LCD_Small(UI_PLOT_LEFT + 1U, 9U, tiny, false);
}

#ifdef FREEZE_CHECK
static void LCD_DrawFreezeCheck(void)
{
  /* Leave columns 0 through 53 free for the longest save message. The main menu uses all of row 7, and a graph
   * screen has its side column, so the banner moves out of their way. */
  uint8_t x = 56U, page = 7U;
  if (supervisor_stop()->cause == STOP_NONE)
  {
    if (g_ui.page == UI_PAGE_HOME)
      page = 1U;
    else if (g_ui.page == UI_PAGE_TUNE)
      page = 0U; /* Beside the short title: the page uses every row below it. */
    else if (g_ui.page == UI_PAGE_PROFILE_STATUS || g_ui.page == UI_PAGE_SELECT || g_ui.page == UI_PAGE_RESULT ||
             g_ui.page == UI_PAGE_START || g_ui.page == UI_PAGE_ABOUT)
      x = 36U;
  }
  LCD_BufferWriteString(g_ui.lcd_back, x, page, "FREEZE CHECK");
}
#endif

static void LCD_FlushDiff(void)
{
#ifdef FREEZE_CHECK
  LCD_DrawFreezeCheck();
#endif
  for (uint8_t page = 0; page < 8U; ++page)
  {
    for (uint8_t chip = 0; chip < 2U; ++chip)
    {
      uint8_t controller = chip == 0U ? LCD_CONTROLLER_A : LCD_CONTROLLER_B;
      bool page_set = false;
      bool adjacent = false;
      for (uint8_t col = 0; col < 64U; ++col)
      {
        uint8_t x = chip * 64U + col;
        uint8_t data = g_ui.lcd_back[page][x];
        if (data == g_ui.lcd_front[page][x])
        {
          adjacent = false;
          continue;
        }
        if (!page_set)
        {
          LCD_Command(0xB8U | page, controller);
          page_set = true;
        }
        if (!adjacent)
          LCD_Command(0x40U | col, controller);
        LCD_Data(data, controller);
        g_ui.lcd_front[page][x] = data;
        adjacent = true;
      }
    }
  }
}

static void LCD_Init(void)
{
  HAL_Delay(50U);
  HAL_GPIO_WritePin(LCD_RW_GPIO_Port, LCD_RW_Pin, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_E_GPIO_Port, LCD_E_Pin, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LCD_RS_GPIO_Port, LCD_RS_Pin, GPIO_PIN_RESET);
  LCD_Select(LCD_CONTROLLER_BOTH);
  HAL_Delay(10U);

  LCD_Command(0x3FU, LCD_CONTROLLER_BOTH);
  LCD_Command(0xC0U, LCD_CONTROLLER_BOTH);
  LCD_Command(0xB8U, LCD_CONTROLLER_BOTH);
  LCD_Command(0x40U, LCD_CONTROLLER_BOTH);

  memset(g_ui.lcd_front, 0xFF, sizeof(g_ui.lcd_front));
  LCD_BufferClear(g_ui.lcd_back);
  LCD_FlushDiff();
}

static void FormatDiagTripleLine(char *dst, char prefix, uint16_t a, uint16_t b, uint16_t c)
{
  (void)snprintf(dst, 20U, "%c%4u %4u %4u",
                 prefix,
                 (unsigned int)a,
                 (unsigned int)b,
                 (unsigned int)c);
}

static void FormatDiagTempDualLine(char *dst, char left_prefix, int16_t left_x10, char right_prefix, int16_t right_x10, uint8_t units_f)
{
  int16_t left_abs = (left_x10 < 0) ? (int16_t)(-left_x10) : left_x10;
  int16_t right_abs = (right_x10 < 0) ? (int16_t)(-right_x10) : right_x10;

  (void)units_f;
  (void)snprintf(dst, 20U, "%c%d.%1d %c%d.%1d",
                 left_prefix,
                 (int)(left_x10 / 10),
                 (int)(left_abs % 10),
                 right_prefix,
                 (int)(right_x10 / 10),
                 (int)(right_abs % 10));
}

static void FormatStorageStatusLine(char *dst)
{
  const storage_status_t *st = storage_get_status();

  if (storage_diag_has_run() == 0U || st->last_op == 'W')
  {
    (void)snprintf(dst, 20U, "OK TEST EEPROM");
  }
  else if ((st->last_result == 0) && (st->last_op == 'S'))
  {
    (void)snprintf(dst, 20U, "EE ACK MASK %02X",
                   (unsigned int)(st->last_offset & 0xFFU));
  }
  else if (st->last_result == 0)
  {
    (void)snprintf(dst, 20U, "EE OK %c %03X",
                   (char)st->last_op,
                   (unsigned int)st->last_offset);
  }
  else if (st->last_result == -4 || st->last_result == -7)
  {
    (void)snprintf(dst, 20U, "EE BAD %03X %02X/%02X",
                   (unsigned int)st->mismatch_index,
                   (unsigned int)st->expected,
                   (unsigned int)st->actual);
  }
  else
  {
    (void)snprintf(dst, 20U, "EE ERR %d %c%03X",
                   st->last_result,
                   (char)st->last_op,
                   (unsigned int)st->last_offset);
  }
}

static void UI_RememberProfile(uint8_t id)
{
  settings_set_last_profile_id(id);
  if (app_save_settings() == SETTINGS_SAVE_FAILED)
    UI_ReportSave(SETTINGS_SAVE_FAILED);
  else
    Buzzer_BeepCount(1U);
}

void ui_init(bool factory_reset, settings_save_result_t reset_result)
{
  memset(&g_ui, 0, sizeof(g_ui));
  if (ButtonPressed(OK_START_GPIO_Port, OK_START_Pin))
  {
    g_ui.ok.stable_pressed = 1U;
    g_ui.ok.last_sample_pressed = 1U;
  }
  /* A factory reset comes back to the main menu, which reports whether it was saved. */
  g_ui.page = (uint8_t)(factory_reset ? UI_PAGE_HOME : UI_PAGE_START);
  g_ui.start_ms = HAL_GetTick();
  g_ui.graph.page = UI_PAGE_COUNT;
  (void)profiles_select_id(settings_get_last_profile_id());
  g_ui.select_id = settings_get_last_profile_id();
  g_ui.menu_item = (uint8_t)UI_MENU_SELECT;
  g_ui.run_item = (uint8_t)UI_RUN_ITEM_TARGET;
  g_ui.profile_item = (uint8_t)UI_PROFILE_ITEM_PAUSE;
  LCD_Init();
  board_buzzer_init();
  buzzer_count = 0U;
  buzzer_finish = false;
  buzzer_tune = NULL;
  buzzer_waiting = false;
  buzzer_cut = false;
  displayed_stop = STOP_NONE;
  if (factory_reset)
    UI_ReportSave(reset_result);
  else
    Buzzer_BeepCount(2U);
  if (supervisor_stop()->cause == STOP_NONE)
    UI_Render();
}


static int UI_WholeDisplayTemp(int16_t c_x10, bool fahrenheit)
{
  int16_t displayed = fahrenheit ? temps_c_to_f_x10(c_x10) : c_x10;
  return (displayed + (displayed < 0 ? -5 : 5)) / 10;
}

static uint16_t UI_EditorValue(void)
{
  const profile_t *profile = profiles_get_profile();
  uint8_t point = profiles_get_edit_step();
  if (g_ui.editor_field == UI_EDITOR_POINT)
    return point;
  if (profile->kind == PROFILE_CURVE)
    return profile->values[point];
  profile_step_t step = profiles_segment(profile, point);
  return g_ui.editor_field == UI_EDITOR_TEMP ? step.target_c_x10 : step.duration_ms / 1000U;
}

static void UI_RenderStop(const supervisor_stop_t *stop)
{
  static const char *const causes[] = {
    [STOP_OVERTEMP] = "OVER TEMPERATURE", [STOP_ABOVE_TARGET] = "ABOVE SETPOINT",
    [STOP_NO_RISE] = "NOT HEATING", [STOP_STUCK] = "HEATER STUCK ON",
    [STOP_DISAGREE] = "SIDES DISAGREE", [STOP_PROBE] = "SENSOR FAULT",
    [STOP_CJ] = "COLD JUNCTION", [STOP_TIME] = "TIME LIMIT",
    [STOP_WATCHDOG] = "WATCHDOG RESET", [STOP_NMI] = "NMI RESET",
    [STOP_HARDFAULT] = "HARD FAULT RESET", [STOP_MEMMANAGE] = "MEM FAULT RESET",
    [STOP_BUSFAULT] = "BUS FAULT RESET", [STOP_USAGEFAULT] = "USAGE FAULT RESET",
    [STOP_ERROR] = "ERROR HANDLER RESET", [STOP_CANNOT_FOLLOW] = "CANNOT FOLLOW",
  };
  static const char *const sides[] = {
    [SIDE_BOTH] = "BOTH", [SIDE_LEFT] = "LEFT", [SIDE_RIGHT] = "RIGHT", [SIDE_CJ] = "CJ",
  };

  g_ui.save_message = NULL;
  g_ui.graph.page = UI_PAGE_COUNT;
  LCD_BufferClear(g_ui.lcd_back);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U,
                        stop->cause == STOP_STUCK ? "STOP - UNPLUG" : "STOP");
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, causes[stop->cause]);
  bool run_stop = stop->cause < STOP_WATCHDOG || stop->cause == STOP_CANNOT_FOLLOW;
  /* Both readings froze: OK is refused until one of them changes, and nothing at the oven need be wrong still. */
  bool frozen = stop->cause == STOP_PROBE && stop->side == SIDE_BOTH;
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, !run_stop ? "" : frozen ? "BOTH FROZEN" : sides[stop->side]);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U,
                        stop->ready ? "PRESS OK" : frozen ? "WAIT FOR A CHANGE" : "CAUSE STILL PRESENT");
  LCD_FlushDiff();
}

/* True when lcd_back already holds this graph. Otherwise its area is cleared for drawing. */
static bool UI_KeepGraph(const ui_graph_key_t *key)
{
  const ui_graph_key_t *drawn = &g_ui.graph;
  if (drawn->page == key->page && drawn->units_f == key->units_f && drawn->temp_scale == key->temp_scale &&
      drawn->id == key->id && drawn->start_c_x10 == key->start_c_x10 &&
      drawn->unified_offset_c_x10 == key->unified_offset_c_x10 && drawn->elapsed_ds == key->elapsed_ds)
    return true;
  g_ui.graph = *key;
  for (uint8_t page = 1U; page < 8U; ++page)
    memset(g_ui.lcd_back[page], 0, UI_PLOT_RIGHT + 1U);
  return false;
}

/* A side column temperature, three characters of the main font. */
static void UI_SideValue(uint8_t page, bool valid, int value)
{
  char line[8] = " --";
  if (valid)
    snprintf(line, sizeof line, "%3d", value > 999 ? 999 : value < -99 ? -99 : value);
  LCD_BufferWriteString(g_ui.lcd_back, UI_SIDE_X + 1U, page, line);
}

/* ACT in the side column, in the same place on the run and result screens. */
static void UI_SideActual(bool fahrenheit, bool valid, int value)
{
  LCD_Small(UI_SIDE_X, 17U, fahrenheit ? "ACT F" : "ACT C", false);
  UI_SideValue(3U, valid, value);
}

static void UI_DrawRunPage(const app_status_t *status)
{
  const app_run_trace_t *trace = app_get_run_trace();
  bool fahrenheit = status->display_units_f;

  const ui_graph_key_t key = {
    .page = UI_PAGE_PROFILE_STATUS,
    .units_f = fahrenheit,
    .temp_scale = settings_get_graph_temp_scale_extra_percent(),
    .unified_offset_c_x10 = settings_get()->unified_offset_c_x10,
    .elapsed_ds = trace->live_latest.elapsed_ds,
  };
  if (!UI_KeepGraph(&key))
    UI_DrawLiveGraph(trace, fahrenheit);
  UI_DrawMaxTag(profiles_get_profile(), fahrenheit);

  if (supervisor_sides_apart())
    LCD_BufferWriteName(0U, 0U, "SIDES APART");
  else if (status->profile_paused)
    LCD_BufferWriteName(0U, 0U, "PAUSED");
  else if (profiles_get_status()->preheating)
    LCD_BufferWriteName(0U, 0U, "PREHEAT");
  else
    LCD_BufferWriteName(0U, 0U, profiles_get_profile()->name);

  char tiny[12];
  LCD_Small(UI_SIDE_X, 1U, fahrenheit ? "SET F" : "SET C", false);
  UI_SideValue(1U, true, UI_WholeDisplayTemp(trace->live_latest.aim_c_x10, fahrenheit));
  bool measured = trace->live_latest.measured_c_x10 != INT16_MIN;
  UI_SideActual(fahrenheit, measured,
                measured ? UI_WholeDisplayTemp(trace->live_latest.measured_c_x10, fahrenheit) : 0);
  uint32_t seconds = (trace->nominal_duration_ms - trace->live_profile_ms + 999U) / 1000U;
  if (seconds > 5999U)
    seconds = 5999U; /* 99:59 fills the column; the longest profile is 80 minutes. */
  snprintf(tiny, sizeof tiny, "%u:%02u", (unsigned)(seconds / 60U), (unsigned)(seconds % 60U));
  LCD_Small((uint8_t)(UI_SIDE_X + (UI_SIDE_WIDTH - LCD_SmallWidth(tiny)) / 2U), 33U, tiny, false);

  g_ui.profile_pause_visible = status->profile_paused || profiles_can_pause(HAL_GetTick());
  if (!g_ui.profile_pause_visible)
    g_ui.profile_item = UI_PROFILE_ITEM_ABORT;
  else if (status->profile_paused)
    UI_DrawBox(40U, 13U, g_ui.profile_item == UI_PROFILE_ITEM_PAUSE, "RE-", "SUME");
  else
    UI_DrawBox(40U, 13U, g_ui.profile_item == UI_PROFILE_ITEM_PAUSE, "PAUSE", NULL);
  UI_DrawBox(55U, 9U, g_ui.profile_item == UI_PROFILE_ITEM_ABORT, "ABORT", NULL);
}

/* The finished run on the run screen's frame, over the time it took. The header follows the cool-down. */
static void UI_DrawResultPage(const app_status_t *status)
{
  const app_run_trace_t *trace = app_get_run_trace();
  bool fahrenheit = status->display_units_f;
  const ui_graph_key_t key = {
    .page = UI_PAGE_RESULT,
    .units_f = fahrenheit,
    .temp_scale = settings_get_graph_temp_scale_extra_percent(),
    .unified_offset_c_x10 = settings_get()->unified_offset_c_x10,
    .elapsed_ds = trace->live_latest.elapsed_ds,
  };
  if (!UI_KeepGraph(&key))
  {
    int16_t min_c_x10, max_c_x10;
    uint32_t total = trace->total_elapsed_ms != 0U ? trace->total_elapsed_ms : 1U;
    uint8_t end_x, end_aim_y;
    UI_GetGraphScale(profiles_get_profile(), temps_board_c_x10(profiles_get_status()->start_c_x10), &min_c_x10,
                     &max_c_x10);
    if (trace->peak_c_x10 > max_c_x10)
      max_c_x10 = trace->peak_c_x10;
    UI_DrawGraphFrame(min_c_x10, max_c_x10, total, fahrenheit);
    UI_DrawHistory(trace, total, min_c_x10, max_c_x10, &end_x, &end_aim_y);
  }

  char line[36];
  char unit = fahrenheit ? 'F' : 'C';
  char peak[8] = "--";
  if (trace->peak_c_x10 != INT16_MIN)
    snprintf(peak, sizeof peak, "%d%c", UI_WholeDisplayTemp(trace->peak_c_x10, fahrenheit), unit);
  snprintf(line, sizeof line, "PK %s >%d%c %luS", peak,
           UI_WholeDisplayTemp(trace->melting_c_x10, fahrenheit), unit,
           (unsigned long)(trace->above_melt_ms / 1000U));
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, line);
  /* The oven now, as it cools: the trace ended with the run. The value is already in display units. */
  UI_SideActual(fahrenheit, (status->fault_bits & (FAULT_LEFT_SENSOR | FAULT_RIGHT_SENSOR | FAULT_CJ_SENSOR)) == 0U,
                UI_WholeDisplayTemp(status->control_temp_display_x10, false));
  UI_DrawBox(49U, 15U, true, "OK", "MENU");
}

/* A probe's own temperature, without the unified offset, in the display's unit. */
static int16_t UI_SensorTemp(const app_status_t *status, int16_t c_x10)
{
  return status->display_units_f ? temps_c_to_f_x10(c_x10) : c_x10;
}

/* A temperature to one decimal with its unit, or FAULT. */
static void UI_FormatTemp(char *dst, size_t size, bool valid, int16_t x10, bool fahrenheit)
{
  unsigned magnitude = (unsigned)(x10 < 0 ? -x10 : x10);
  if (!valid)
    snprintf(dst, size, "FAULT");
  else
    snprintf(dst, size, "%s%u.%u%c", x10 < 0 ? "-" : "", magnitude / 10U, magnitude % 10U,
             fahrenheit ? 'F' : 'C');
}

/* Inverts a text row left of the side column. */
static void UI_InvertRow(uint8_t page)
{
  for (uint8_t x = 0U; x <= UI_PLOT_RIGHT; ++x)
    g_ui.lcd_back[page][x] = (uint8_t)~g_ui.lcd_back[page][x];
}

/* What UP, DOWN and OK do while a value is being changed. A page that reports saves keeps its side column out of
 * row 7, which the report takes. */
static void UI_DrawEditButtons(void)
{
  UI_DrawArrowBox(9U, true);
  UI_DrawArrowBox(22U, false);
  UI_DrawBox(40U, 15U, true, "OK", "SAVE");
}

/* BAKE/MANUAL MODE: the manual hold and a serial bake, on one page. */
static void UI_DrawBakePage(const app_status_t *status)
{
  bool running = status->control_enabled != 0U || status->heat_output_on != 0U;
  /* A running hold has its own timer, which a serial bake sets apart from the panel's. */
  unsigned timer = running ? status->bake_duration_s : settings_get()->bake_minutes * 60U;
  bool fahrenheit = status->display_units_f;
  char line[24], first[10], second[10];

  LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "BAKE/MANUAL MODE");
  UI_FormatTemp(first, sizeof first, true, status->control_target_display_x10, fahrenheit);
  snprintf(line, sizeof line, "SETPOINT %s", first);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 1U, line);
  if (status->control_target_limited) /* In the small font, which clears the side column. */
    LCD_Small((uint8_t)(6U * strlen(line) + 3U), 9U, "MAX", false);
  if (timer == 0U)
    snprintf(line, sizeof line, "TIMER OFF");
  else if (timer % 60U == 0U)
    snprintf(line, sizeof line, "TIMER %u MIN", timer / 60U);
  else
    snprintf(line, sizeof line, "TIMER %02u:%02u:%02u", timer / 3600U, timer / 60U % 60U, timer % 60U);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);

  if (running)
  {
    const char *state = "HOLD ACTIVE";
    if (status->bake_warming_up)
      state = "WARMING UP";
    else if (status->bake_remaining_s != 0U)
    {
      unsigned seconds = status->bake_remaining_s;
      snprintf(line, sizeof line, "LEFT %02u:%02u:%02u", seconds / 3600U, seconds / 60U % 60U, seconds % 60U);
      state = line;
    }
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 3U, state);
  }

  bool probes = (status->fault_bits & (FAULT_LEFT_SENSOR | FAULT_RIGHT_SENSOR)) !=
                (FAULT_LEFT_SENSOR | FAULT_RIGHT_SENSOR);
  UI_FormatTemp(first, sizeof first, probes, status->control_temp_display_x10, fahrenheit);
  snprintf(line, sizeof line, "ACT %s", first);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
  UI_FormatTemp(first, sizeof first, (status->fault_bits & FAULT_LEFT_SENSOR) == 0U,
                status->temps.left_display_x10, fahrenheit);
  UI_FormatTemp(second, sizeof second, (status->fault_bits & FAULT_RIGHT_SENSOR) == 0U,
                status->temps.right_display_x10, fahrenheit);
  snprintf(line, sizeof line, "L %s R %s", first, second);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 5U, line);
  LCD_Small(0U, 49U, "COLD JUNCTION", false);
  UI_FormatTemp(first, sizeof first, (status->fault_bits & FAULT_CJ_SENSOR) == 0U,
                status->temps.cj_display_x10, fahrenheit);
  LCD_BufferWriteString(g_ui.lcd_back, 60U, 6U, first);
  if (supervisor_sides_apart())
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 7U, "SIDES APART");

  if (running)
  {
    g_ui.run_item = (uint8_t)UI_RUN_ITEM_START;
    UI_DrawBox(22U, 15U, true, "STOP", NULL);
    return;
  }
  if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_TARGET)
    UI_InvertRow(1U);
  if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_TIME)
    UI_InvertRow(2U);
  if (g_ui.edit_mode != UI_EDIT_NONE)
    UI_DrawEditButtons();
  else
  {
    UI_DrawBox(22U, 15U, g_ui.run_item == (uint8_t)UI_RUN_ITEM_START, "START", NULL);
    UI_DrawBox(40U, 15U, g_ui.run_item == (uint8_t)UI_RUN_ITEM_BACK, "BACK", NULL);
  }
}

/* A difference of temperatures converts without the 32 degrees. */
static int16_t UI_DisplayDifference(int16_t c_x10)
{
  if (!settings_get()->display_units_f)
    return c_x10;
  return (int16_t)(((int32_t)c_x10 * 9 + (c_x10 < 0 ? -2 : 2)) / 5);
}

/* One of the five heater constants, held in millionths, rounded to the decimals worth showing. */
static void UI_FormatModelValue(char *dst, size_t size, unsigned which, uint32_t millionths)
{
  static const uint32_t half[HEAT_CONSTANTS] = {500U, 500U, 50U, 0U, 500U};
  static const uint8_t decimals[HEAT_CONSTANTS] = {3U, 3U, 4U, 6U, 3U};
  uint32_t value = millionths + half[which];
  int length = snprintf(dst, size, "%lu.%06lu", (unsigned long)(value / 1000000U), (unsigned long)(value % 1000000U));
  dst[length - 6 + decimals[which]] = '\0';
}

/* The five constants, named, one to a text row, ending where the list ends. */
static void UI_DrawModel(uint8_t page, const uint32_t model[HEAT_CONSTANTS])
{
  static const char *const names[HEAT_CONSTANTS] = {"ELEMENT S", "PROBE S", "RATE C/S", "LOSS /S", "CONVECTED"};
  for (uint8_t i = 0U; i < HEAT_CONSTANTS; ++i)
  {
    char value[16];
    UI_FormatModelValue(value, sizeof value, i, model[i]);
    LCD_BufferWriteString(g_ui.lcd_back, 0U, (uint8_t)(page + i), names[i]);
    LCD_BufferWriteString(g_ui.lcd_back, (uint8_t)(UI_PLOT_RIGHT + 2U - 6U * strlen(value)), (uint8_t)(page + i),
                          value);
  }
}

static ui_tune_view_t UI_TuneView(const app_status_t *status)
{
  if (status->tuning)
    return UI_TUNE_RUNNING;
  if (tune_fitting())
    return UI_TUNE_FITTING;
  return g_ui.tune_watch && tune_outcome(NULL) != TUNE_NO_RESULT ? UI_TUNE_RESULT : UI_TUNE_READY;
}

/* The oven's temperature and each side's, on rows 3 and 4. */
static void UI_DrawTuneTemps(const app_status_t *status)
{
  bool fahrenheit = status->display_units_f;
  bool probes = (status->fault_bits & (FAULT_LEFT_SENSOR | FAULT_RIGHT_SENSOR)) !=
                (FAULT_LEFT_SENSOR | FAULT_RIGHT_SENSOR);
  char line[24], first[10], second[10];
  UI_FormatTemp(first, sizeof first, probes, status->control_temp_display_x10, fahrenheit);
  snprintf(line, sizeof line, "ACT %s", first);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 3U, line);
  UI_FormatTemp(first, sizeof first, (status->fault_bits & FAULT_LEFT_SENSOR) == 0U,
                status->temps.left_display_x10, fahrenheit);
  UI_FormatTemp(second, sizeof second, (status->fault_bits & FAULT_RIGHT_SENSOR) == 0U,
                status->temps.right_display_x10, fahrenheit);
  snprintf(line, sizeof line, "L %s R %s", first, second);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
}

static void UI_DrawTuneReady(const app_status_t *status)
{
  static const char *const reasons[] = {
    [APP_START_STOPPED] = "STOP LATCHED",
    [APP_START_RUNNING] = "A RUN IS ACTIVE",
    [APP_START_CJ_INVALID] = "COLD JUNCTION BAD",
    [APP_START_CJ_HOT] = "COLD JUNCTION HOT",
    [APP_START_LEFT_PROBE] = "LEFT PROBE BAD",
    [APP_START_RIGHT_PROBE] = "RIGHT PROBE BAD",
    [APP_START_TOO_HOT] = "OVEN TOO HOT",
  };
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 1U, "FITS THE HEATER");
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, "MODEL TO THIS OVEN");
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 3U, "TAKES ABOUT 8 MIN");
  app_refusal_t why = app_tune_refusal();
  if (why == APP_START_OK)
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 5U, "READY");
  else
  {
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 5U, "CANNOT START:");
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, reasons[why]);
  }
  if (why == APP_START_TOO_HOT)
  {
    char line[24];
    snprintf(line, sizeof line, "MUST BE UNDER %d%c",
             UI_WholeDisplayTemp(temps_board_c_x10(TUNE_START_MAX_C_X10), status->display_units_f),
             status->display_units_f ? 'F' : 'C');
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 7U, line);
  }
  UI_DrawBox(22U, 15U, g_ui.tune_item == (uint8_t)UI_TUNE_START, "START", NULL);
  UI_DrawBox(40U, 15U, g_ui.tune_item == (uint8_t)UI_TUNE_BACK, "BACK", NULL);
}

static void UI_FormatTenths(char *dst, size_t size, int tenths)
{
  snprintf(dst, size, "%s%d.%d", tenths < 0 ? "-" : "", abs(tenths) / 10, abs(tenths) % 10);
}

/* A result's other view: what became of each probe offset, and how the fan cooled. */
static void UI_DrawTuneMeasured(bool fahrenheit)
{
  const tune_measured_t *measured = tune_measured();
  char unit = fahrenheit ? 'F' : 'C';
  char line[24];

  for (uint8_t i = 0U; i < 2U; ++i)
  {
    uint8_t page = (uint8_t)(2U + 2U * i);
    tune_offset_t why = (tune_offset_t)measured->why[i];
    char old[8], fresh[8];

    UI_FormatTenths(old, sizeof old, UI_DisplayDifference(measured->old_c_x10[i]));
    UI_FormatTenths(fresh, sizeof fresh, UI_DisplayDifference(measured->new_c_x10[i]));
    if (why == TUNE_OFFSET_NOW)
      snprintf(line, sizeof line, "%c %s NOW %s", i ? 'R' : 'L', old, fresh);
    else
      snprintf(line, sizeof line, "%c %s KEPT", i ? 'R' : 'L', old);
    LCD_BufferWriteString(g_ui.lcd_back, 0U, page, line);

    if (why == TUNE_OFFSET_NOW)
      snprintf(line, sizeof line, "IF IT WAS OFF 2H"); /* The measurement holds only then. */
    else if (why == TUNE_OFFSET_BOARD_HOT)
      snprintf(line, sizeof line, "BOARD OVER %d%c", UI_WholeDisplayTemp(TUNE_BOARD_MAX_C_X10, fahrenheit), unit);
    else if (why == TUNE_OFFSET_TOO_FAR)
      snprintf(line, sizeof line, "OVER %d%c OFF", UI_DisplayDifference(TUNE_OFFSET_MAX_C_X10) / 10, unit);
    else
      snprintf(line, sizeof line, "%s", tune_offset_reason(why));
    LCD_BufferWriteName(12U, (uint8_t)(page + 1U), line);
  }

  int fall = UI_DisplayDifference(measured->fall_c_s_x100);
  snprintf(line, sizeof line, "FALL %d.%02d%c/S", fall / 100, fall % 100, unit);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, line);
  snprintf(line, sizeof line, "GAP %d%c", (UI_DisplayDifference(measured->gap_c_x10) + 5) / 10, unit);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 7U, line);
}

static void UI_DrawTuneResult(const app_status_t *status)
{
  bool fahrenheit = status->display_units_f;
  uint32_t found[HEAT_CONSTANTS];
  tune_outcome_t outcome = tune_outcome(found);
  bool saved = outcome == TUNE_SAVED;
  bool kept = outcome == TUNE_TOO_ROUGH || outcome == TUNE_PROBE_STUCK;

  LCD_BufferWriteString(g_ui.lcd_back, 0U, 1U, saved ? "SAVED" : kept ? "KEPT OLD" : "NOT SAVED");
  if (outcome != TUNE_CUT_SHORT)
    LCD_Small((uint8_t)(128U - LCD_SmallWidth("UP/DOWN MORE")), 1U, "UP/DOWN MORE", false);
  if (outcome != TUNE_CUT_SHORT && !g_ui.tune_model)
  {
    UI_DrawTuneMeasured(fahrenheit);
    UI_DrawBox(49U, 15U, true, "OK", "BACK");
    return;
  }
  /* Whether the constants below are the ones the oven now uses: they may have been replaced since the run. */
  if (outcome != TUNE_CUT_SHORT)
  {
    bool used = memcmp(found, settings_get_heat_model(), sizeof found) == 0;
    LCD_Small((uint8_t)(UI_PLOT_RIGHT + 1U - LCD_SmallWidth(used ? "IN USE" : "NOT IN USE")), 9U,
              used ? "IN USE" : "NOT IN USE", false);
  }

  char line[24] = "NEW CONSTANTS:";
  if (outcome == TUNE_TOO_ROUGH)
  {
    int limit = UI_DisplayDifference(TUNE_ACCEPT_C_X10);
    snprintf(line, sizeof line, "ERROR OVER %d.%d%c", limit / 10, limit % 10, fahrenheit ? 'F' : 'C');
  }
  else if (outcome == TUNE_PROBE_STUCK)
    snprintf(line, sizeof line, "A PROBE STUCK");
  else if (outcome == TUNE_NOT_SAVED)
    snprintf(line, sizeof line, "FLASH WRITE FAILED");
  else if (outcome == TUNE_CUT_SHORT)
    snprintf(line, sizeof line, "TUNE CUT SHORT");
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);

  if (outcome != TUNE_CUT_SHORT)
    UI_DrawModel(3U, found);
  UI_DrawBox(49U, 15U, true, "OK", "BACK");
}

static void UI_DrawTunePage(const app_status_t *status)
{
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "AUTO TUNE");
  switch ((ui_tune_view_t)g_ui.tune_view)
  {
    case UI_TUNE_RUNNING:
    {
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 1U, "MEASURING");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, supervisor_sides_apart() ? "SIDES APART" :
                            status->heat_output_on ? "HEATER ON" :
                            status->control_fan_request ? "FAN COOLING" : "HEATER OFF");
      UI_DrawTuneTemps(status);
      unsigned seconds = (unsigned)((HAL_GetTick() - g_ui.tune_start_ms) / 1000U);
      char line[24];
      snprintf(line, sizeof line, "ELAPSED %u:%02u", seconds / 60U % 100U, seconds % 60U);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 7U, "NEXT: FITTING");
      UI_DrawBox(22U, 15U, true, "STOP", "TUNE");
      break;
    }
    case UI_TUNE_FITTING:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 1U, "FITTING");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, "HEATER OFF");
      UI_DrawTuneTemps(status);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, "YOU MAY GO BACK");
      UI_DrawBox(40U, 15U, true, "BACK", NULL);
      break;
    case UI_TUNE_RESULT:
      UI_DrawTuneResult(status);
      break;
    default:
      UI_DrawTuneReady(status);
      break;
  }
}

static void UI_ValueUnits(char *dst, size_t size)
{
  snprintf(dst, size, "%c", settings_get()->display_units_f ? 'F' : 'C');
}

static void UI_ValueFinishBeep(char *dst, size_t size)
{
  unsigned beep = settings_get()->finish_beep;
  const tune_t *tune = tunes_by_number(beep);
  if (beep == SETTINGS_BEEP_OFF)
    snprintf(dst, size, "OFF");
  else if (beep >= 1U && beep <= SETTINGS_BEEP_MAX_DS)
    snprintf(dst, size, "%u.%uS", beep / 10U, beep % 10U);
  else if (tune != NULL)
    snprintf(dst, size, "%s", tune->name);
  else
    snprintf(dst, size, "DEFAULT");
}

static bool UI_ModelIsDefault(void)
{
  return memcmp(settings_get_heat_model(), settings_default_heat_model(), HEAT_CONSTANTS * sizeof(uint32_t)) == 0;
}

static void UI_ValueModel(char *dst, size_t size)
{
  if (UI_ModelIsDefault())
    snprintf(dst, size, "DEFAULT");
  else
    snprintf(dst, size, "SET");
}

static void UI_ValueFanDuty(char *dst, size_t size)
{
  snprintf(dst, size, "%u%%", (unsigned)settings_get()->profile_fan_duty_percent);
}

static void UI_ValueCaseFan(char *dst, size_t size)
{
  bool fahrenheit = settings_get()->display_units_f;
  int16_t value = settings_get()->case_fan_cj_setpoint_c_x10;
  UI_FormatTemp(dst, size, true, fahrenheit ? temps_c_to_f_x10(value) : value, fahrenheit);
}

static void UI_ValueGain(char *dst, size_t size, int32_t gain_x1000)
{
  unsigned gain = gain_x1000 < 0 ? 0U : (unsigned)gain_x1000;
  snprintf(dst, size, "%u.%03u", gain / 1000U, gain % 1000U);
}

static void UI_ValueLeftGain(char *dst, size_t size)
{
  UI_ValueGain(dst, size, settings_get()->left_gain_x1000);
}

static void UI_ValueRightGain(char *dst, size_t size)
{
  UI_ValueGain(dst, size, settings_get()->right_gain_x1000);
}

static void UI_ValueDifference(char *dst, size_t size, int16_t c_x10)
{
  UI_FormatTemp(dst, size, true, UI_DisplayDifference(c_x10), settings_get()->display_units_f);
}

static void UI_ValueLeftOffset(char *dst, size_t size)
{
  UI_ValueDifference(dst, size, settings_get()->left_offset_c_x10);
}

static void UI_ValueRightOffset(char *dst, size_t size)
{
  UI_ValueDifference(dst, size, settings_get()->right_offset_c_x10);
}

static void UI_ValueUnifiedOffset(char *dst, size_t size)
{
  UI_ValueDifference(dst, size, settings_get()->unified_offset_c_x10);
}

static void UI_ValueDeadband(char *dst, size_t size)
{
  UI_ValueDifference(dst, size, settings_get()->control_deadband_c_x10);
}

static void UI_ValueGraphTemp(char *dst, size_t size)
{
  snprintf(dst, size, "+%u%%", (unsigned)settings_get_graph_temp_scale_extra_percent());
}

static void UI_ValueFan(char *dst, size_t size)
{
  snprintf(dst, size, "%s", app_get_status()->fan_forced_on ? "ON" : "OFF");
}

static void UI_AdjustUnits(int steps)
{
  (void)steps;
  app_toggle_display_units();
}

/* Along DEFAULT, OFF, the tunes by name, then each tenth of a second up to the longest. A step onto a tune plays
 * it. A number that has no tune is at DEFAULT. */
static void UI_AdjustFinishBeep(int steps)
{
  int beep = settings_get()->finish_beep;
  int tunes = (int)tunes_count();
  const tune_t *tune = tunes_by_number((unsigned)beep);
  int from = beep == SETTINGS_BEEP_OFF ? 1
             : beep >= 1 && beep <= (int)SETTINGS_BEEP_MAX_DS ? 1 + tunes + beep
             : tune != NULL ? 2 + (int)(tune - tunes_get(0U))
                            : 0;
  int last = 1 + tunes + (int)SETTINGS_BEEP_MAX_DS;
  int at = from + steps;
  at = at < 0 ? 0 : at > last ? last : at;
  if (at == from)
    return; /* Held at DEFAULT or 20.0S: nothing changes, and a stored number with no tune is kept. */
  tune = at >= 2 && at < 2 + tunes ? tunes_get((unsigned)(at - 2)) : NULL;
  settings_set_finish_beep((uint8_t)(tune != NULL ? (int)tune->number
                                     : at == 0    ? (int)SETTINGS_BEEP_DEFAULT
                                     : at == 1    ? (int)SETTINGS_BEEP_OFF
                                                  : at - 1 - tunes));
  if (tune != NULL)
    Buzzer_PlayTune(tune);
  else if (buzzer_tune != NULL)
    Buzzer_Play(0U, 0U);
}

static void UI_AdjustFanDuty(int steps) { app_adjust_profile_fan_duty_percent((int16_t)steps); }
static void UI_AdjustCaseFan(int steps) { app_adjust_case_fan_cj_setpoint_c_x10((int16_t)(5 * steps)); }
static void UI_AdjustLeftGain(int steps) { app_adjust_left_cal_gain_x1000((int16_t)steps); }
static void UI_AdjustLeftOffset(int steps) { app_adjust_left_cal_offset_c_x10((int16_t)steps); }
static void UI_AdjustRightGain(int steps) { app_adjust_right_cal_gain_x1000((int16_t)steps); }
static void UI_AdjustRightOffset(int steps) { app_adjust_right_cal_offset_c_x10((int16_t)steps); }
static void UI_AdjustUnifiedOffset(int steps) { app_adjust_unified_offset_c_x10((int16_t)(5 * steps)); }
static void UI_AdjustDeadband(int steps) { app_adjust_deadband_c_x10((int16_t)(5 * steps)); }

/* A graph scale's extra percentage: 0 to 100 in fives. */
static uint8_t UI_ScalePercent(uint8_t value, int steps)
{
  int next = (int)value + 5 * steps;
  return (uint8_t)(next < 0 ? 0 : next > 100 ? 100 : next);
}

static void UI_AdjustGraphTemp(int steps)
{
  settings_set_graph_temp_scale_extra_percent(UI_ScalePercent(settings_get_graph_temp_scale_extra_percent(), steps));
}

/* SETUP's rows, top to bottom. A new row needs only a line here. */
static const ui_setting_t ui_settings[] = {
  {"UNITS", UI_ValueUnits, UI_AdjustUnits, NULL, 0U, UI_PROBE_NONE},
  {"FINISH BEEP", UI_ValueFinishBeep, UI_AdjustFinishBeep, NULL, 10U, UI_PROBE_NONE},
  {"PROFILE FAN", UI_ValueFanDuty, UI_AdjustFanDuty, NULL, 5U, UI_PROBE_NONE},
  {"CASE FAN", UI_ValueCaseFan, UI_AdjustCaseFan, NULL, 4U, UI_PROBE_NONE},
  {"LEFT GAIN", UI_ValueLeftGain, UI_AdjustLeftGain, NULL, 10U, UI_PROBE_LEFT},
  {"LEFT OFFSET", UI_ValueLeftOffset, UI_AdjustLeftOffset, NULL, 10U, UI_PROBE_LEFT},
  {"RIGHT GAIN", UI_ValueRightGain, UI_AdjustRightGain, NULL, 10U, UI_PROBE_RIGHT},
  {"RIGHT OFFSET", UI_ValueRightOffset, UI_AdjustRightOffset, NULL, 10U, UI_PROBE_RIGHT},
  {"UNIFIED OFFSET", UI_ValueUnifiedOffset, UI_AdjustUnifiedOffset, NULL, 2U, UI_PROBE_NONE},
  {"FAN DEADBAND", UI_ValueDeadband, UI_AdjustDeadband, NULL, 4U, UI_PROBE_NONE},
  {"GRAPH TEMP", UI_ValueGraphTemp, UI_AdjustGraphTemp, NULL, 2U, UI_PROBE_NONE},
  {"AUTO TUNE", NULL, NULL, UI_OpenTune, 0U, UI_PROBE_NONE},
  {"HEATER MODEL", UI_ValueModel, NULL, UI_OpenModel, 0U, UI_PROBE_NONE},
  {"MANUAL FAN", UI_ValueFan, NULL, UI_ToggleFan, 0U, UI_PROBE_NONE},
  {"DIAGNOSTICS", NULL, NULL, UI_OpenDiag, 0U, UI_PROBE_NONE},
  {"FACTORY RESET", NULL, NULL, UI_OpenReset, 0U, UI_PROBE_NONE},
  {"BACK", NULL, NULL, UI_LeaveSetup, 0U, UI_PROBE_NONE},
};
#define UI_SETTING_COUNT ((uint8_t)(sizeof ui_settings / sizeof ui_settings[0]))

/* The row whose OK does this, to put the cursor back on it. */
static uint8_t UI_SettingIndex(void (*ok)(void))
{
  uint8_t item = 0U;
  while (ui_settings[item].ok != ok)
    ++item;
  return item;
}

/* A row's value, ending where the list ends. A minus sign is three pixels wide, so that the longest value stays
 * clear of the longest name. DEFAULT and a tune's name would run into their row's name, so they are in the small
 * font. */
static void UI_WriteValue(uint8_t page, const char *value)
{
  bool negative = value[0] == '-';
  const char *digits = value + (negative ? 1 : 0);
  size_t width = 6U * strlen(digits) - 1U + (negative ? 4U : 0U);
  uint8_t x = (uint8_t)(UI_PLOT_RIGHT + 1U - width);
  if (strcmp(value, "DEFAULT") == 0)
  {
    LCD_Small((uint8_t)(UI_PLOT_RIGHT + 1U - LCD_SmallWidth("DEFAULT")), (uint8_t)(8U * page + 1U), "DEFAULT", false);
    return;
  }
  const tune_t *tune = tunes_named(value);
  if (tune != NULL)
  {
    /* A column short of the other values: a selected row ends there, and most last letters need an edge of it. */
    LCD_Small((uint8_t)(UI_PLOT_RIGHT - LCD_SmallWidth(tune->name)), (uint8_t)(8U * page + 1U), tune->name, false);
    return;
  }
  if (negative)
  {
    LCD_Fill(x, (uint8_t)(8U * page + 3U), (uint8_t)(x + 2U), (uint8_t)(8U * page + 3U));
    x = (uint8_t)(x + 4U);
  }
  LCD_BufferWriteString(g_ui.lcd_back, x, page, digits);
}

static void UI_DrawSetupPage(const app_status_t *status)
{
  uint8_t item = g_ui.setup_item;
  uint8_t first = item < 2U ? 0U : (uint8_t)(item - 2U);
  if (first > UI_SETTING_COUNT - UI_SETUP_ROWS)
    first = (uint8_t)(UI_SETTING_COUNT - UI_SETUP_ROWS);

  LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "SETUP");
  for (uint8_t row = 0U; row < UI_SETUP_ROWS; ++row)
  {
    const ui_setting_t *setting = &ui_settings[first + row];
    LCD_BufferWriteString(g_ui.lcd_back, 0U, (uint8_t)(row + 1U), setting->label);
    if (setting->value != NULL)
    {
      char value[TUNES_NAME_MAX + 1U];
      setting->value(value, sizeof value);
      if (setting->value == UI_ValueUnifiedOffset) /* The long name leaves room for the small font only. */
      {
        const char *difference = value;
        /* A column short of the other values, as a tune's name is: the C needs an edge of the selected row. */
        uint8_t x = (uint8_t)(UI_PLOT_RIGHT - LCD_SmallWidth(difference));
        LCD_Small(x, (uint8_t)(8U * row + 9U), difference, false);
        /* Six characters, a negative value of two digits, reach the name's last column: the minus gives up its left
         * one, so that the two stay apart. */
        if (x < 6U * strlen(setting->label))
          LCD_BufferClearPixel(g_ui.lcd_back, x, (uint8_t)(8U * row + 11U));
      }
      else
        UI_WriteValue((uint8_t)(row + 1U), value);
    }
    if (first + row == item)
      UI_InvertRow((uint8_t)(row + 1U));
  }

  const ui_setting_t *selected = &ui_settings[item];
  if (selected->probe != UI_PROBE_NONE)
  {
    bool left = selected->probe == UI_PROBE_LEFT;
    char temp[10], line[24];
    UI_FormatTemp(temp, sizeof temp,
                  (status->fault_bits & (left ? FAULT_LEFT_SENSOR : FAULT_RIGHT_SENSOR)) == 0U,
                  UI_SensorTemp(status, left ? status->temps.left_c_x10 : status->temps.right_c_x10),
                  status->display_units_f);
    /* A probe is set by what it reads itself, which with a unified offset is not the temperature shown elsewhere. */
    snprintf(line, sizeof line, "%s %s", settings_get()->unified_offset_c_x10 ? "SENSOR" : "TEMP", temp);
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, line);
  }
  else if (selected->value == UI_ValueUnifiedOffset) /* Where the offset is the whole of its value. */
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, status->display_units_f ? "AT 392 F" : "AT 200 C");

  if (g_ui.edit_mode != UI_EDIT_NONE)
  {
    UI_DrawEditButtons();
    return;
  }
  UI_DrawArrowBox(9U, true);
  UI_DrawArrowBox(22U, false);
  if (selected->adjust != NULL)
    UI_DrawBox(40U, 15U, true, "OK", "EDIT");
  else if (selected->ok == UI_LeaveSetup)
    UI_DrawBox(40U, 15U, true, "OK", "BACK");
  else if (selected->ok == UI_ToggleFan)
    UI_DrawBox(40U, 15U, true, "OK", status->fan_forced_on ? "OFF" : "ON");
  else
    UI_DrawBox(40U, 15U, true, "OK", "OPEN");
}

/* DIAGNOSTICS: raw and filtered readings, both probes, and the EEPROM test on OK. */
static void UI_DrawDiagPage(const app_status_t *status)
{
  char line[24];
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "DIAGNOSTICS");
  FormatDiagTripleLine(line, 'A', status->temps.left_raw, status->temps.right_raw, status->temps.cj_raw);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
  FormatDiagTripleLine(line, 'F', status->temps.left_filtered_raw, status->temps.right_filtered_raw,
                       status->temps.cj_filtered_raw);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 3U, line);
  FormatDiagTempDualLine(line, 'L', UI_SensorTemp(status, status->temps.left_c_x10), 'R',
                         UI_SensorTemp(status, status->temps.right_c_x10), status->display_units_f);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
  if (settings_get()->unified_offset_c_x10) /* These two are without it. */
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 5U, "SENSOR");
  FormatStorageStatusLine(line);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, line);
  UI_DrawBox(22U, 15U, g_ui.dialog_item == (uint8_t)UI_DIALOG_ACT, "TEST", NULL);
  UI_DrawBox(40U, 15U, g_ui.dialog_item == (uint8_t)UI_DIALOG_BACK, "BACK", NULL);
}

/* The five constants in use. RESTORE DEFAULTS is a row under them; BACK is where the cursor lands. */
static void UI_DrawModelPage(void)
{
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "HEATER MODEL");
  UI_DrawModel(1U, g_ui.model_shown);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, "RESTORE DEFAULTS");
  if (g_ui.dialog_item == (uint8_t)UI_DIALOG_ACT)
    UI_InvertRow(6U);
  UI_DrawBox(40U, 15U, g_ui.dialog_item == (uint8_t)UI_DIALOG_BACK, "BACK", NULL);
}

static void UI_DrawResetPage(void)
{
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "FACTORY RESET");
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 3U, "RESTORE DEFAULTS?");
  UI_DrawBox(22U, 15U, g_ui.dialog_item == (uint8_t)UI_DIALOG_ACT, "RESET", NULL);
  UI_DrawBox(40U, 15U, g_ui.dialog_item == (uint8_t)UI_DIALOG_BACK, "BACK", NULL);
}

/* A field's box in the editor's side column. The entered one shows the two arrows in place of its name. */
static void UI_DrawFieldBox(ui_editor_field_t field, const char *top)
{
  uint8_t y = (uint8_t)(UI_FIELD_HEIGHT * field);
  bool selected = g_ui.editor_field == field;
  if (!selected || g_ui.edit_mode != UI_EDIT_PROFILE)
  {
    UI_DrawBox(y, UI_FIELD_HEIGHT, selected, top, NULL);
    return;
  }
  LCD_Fill(UI_FILL_X, y, 127U, (uint8_t)(y + UI_FIELD_HEIGHT - 1U));
  for (uint8_t row = 0U; row < 3U; ++row)
    for (uint8_t x = (uint8_t)(2U - row); x <= 2U + row; ++x)
    {
      LCD_BufferClearPixel(g_ui.lcd_back, (uint8_t)(111U + x), (uint8_t)(y + 3U + row));
      LCD_BufferClearPixel(g_ui.lcd_back, (uint8_t)(120U + x), (uint8_t)(y + 5U - row));
    }
}

/* The top row's next part, inverted while it is being changed. Returns where the one after it starts. */
static uint8_t UI_DrawEditorPart(uint8_t x, const char *text, bool entered)
{
  uint8_t width = (uint8_t)(6U * strlen(text) - 1U);
  LCD_BufferWriteString(g_ui.lcd_back, x, 0U, text);
  if (entered)
    for (uint8_t column = x == 0U ? 0U : (uint8_t)(x - 1U); column <= x + width; ++column)
      g_ui.lcd_back[0][column] = (uint8_t)~g_ui.lcd_back[0][column];
  return (uint8_t)(x + width + 7U);
}

/* The profile on the run screen's frame with the selected point marked, the point in the top row and the six
 * fields in the side column. */
static void UI_DrawEditor(void)
{
  const profile_t *profile = profiles_get_profile();
  bool curve = profile->kind == PROFILE_CURVE;
  bool fahrenheit = settings_get()->display_units_f;
  uint8_t point = profiles_get_edit_step();
  uint32_t total_ms = profiles_get_total_duration_ms(profile);
  int16_t first_c_x10 = curve ? (int16_t)(profile->values[0] * 10U) : PROFILE_AMBIENT_C_X10;
  UI_DrawGraphFrame(0, UI_EDIT_MAX_C_X10, total_ms, fahrenheit);

  uint8_t x = UI_PLOT_LEFT;
  uint8_t y = UI_PlotY(first_c_x10, 0, UI_EDIT_MAX_C_X10);
  uint8_t marker_x = x;
  uint8_t marker_y = y;
  uint32_t end_ms = 0U;
  int16_t point_c_x10 = first_c_x10;
  uint32_t point_s = 0U;
  uint8_t segments = profiles_segment_count(profile);
  for (uint8_t i = 0U; i < segments; ++i)
  {
    profile_step_t segment = profiles_segment(profile, i);
    end_ms += segment.duration_ms;
    uint8_t next_x = UI_PlotX(end_ms, total_ms);
    uint8_t next_y = UI_PlotY(segment.target_c_x10, 0, UI_EDIT_MAX_C_X10);
    UI_LivePlotLine(x, y, next_x, next_y, false);
    x = next_x;
    y = next_y;
    if (point == i + (curve ? 1U : 0U))
    {
      marker_x = x;
      marker_y = y;
      point_c_x10 = segment.target_c_x10;
      /* A step's own time; a curve point's place along the curve. */
      point_s = (curve ? end_ms : segment.duration_ms) / 1000U;
    }
  }
  /* The marker stays out of the top row and clear of the side column. */
  LCD_Fill((uint8_t)(marker_x - 2U), (uint8_t)(marker_y < 10U ? 8U : marker_y - 2U),
           (uint8_t)(marker_x > UI_FILL_X - 3U ? UI_FILL_X - 1U : marker_x + 2U), (uint8_t)(marker_y + 2U));

  if (g_ui.editor_field == UI_EDITOR_ADD && profile->count == PROFILE_MAX_STEPS)
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "MAX 8 STEPS");
  else if (g_ui.editor_field == UI_EDITOR_DELETE && profile->count == 1U)
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "MIN 1 STEP");
  else
  {
    bool entered = g_ui.edit_mode == UI_EDIT_PROFILE;
    char part[10];
    snprintf(part, sizeof part, "%u/%u", (unsigned)(point + !curve), (unsigned)(profile->count - curve));
    uint8_t at = UI_DrawEditorPart(0U, part, entered && g_ui.editor_field == UI_EDITOR_POINT);
    UI_FormatTemp(part, sizeof part, true, fahrenheit ? temps_c_to_f_x10(point_c_x10) : point_c_x10, fahrenheit);
    at = UI_DrawEditorPart(at, part, entered && g_ui.editor_field == UI_EDITOR_TEMP);
    snprintf(part, sizeof part, "%uS", (unsigned)point_s);
    (void)UI_DrawEditorPart(at, part, entered && g_ui.editor_field == UI_EDITOR_TIME);
  }

  UI_DrawFieldBox(UI_EDITOR_POINT, "POINT");
  UI_DrawFieldBox(UI_EDITOR_TEMP, "TEMP");
  if (!curve)
  {
    UI_DrawFieldBox(UI_EDITOR_TIME, "TIME");
    UI_DrawFieldBox(UI_EDITOR_ADD, "ADD");
    UI_DrawFieldBox(UI_EDITOR_DELETE, "DEL");
  }
  UI_DrawFieldBox(UI_EDITOR_BACK, "BACK");
}

static void UI_DrawStartPage(void)
{
  static const char *const name[] = {"T-962 V2", "FIRMWARE"};
  for (uint8_t i = 0U; i < 2U; ++i)
    LCD_BufferWriteName((uint8_t)((UI_PLOT_RIGHT + 2U - 6U * strlen(name[i])) / 2U), (uint8_t)(1U + i), name[i]);
  LCD_BufferWriteName((uint8_t)((UI_PLOT_RIGHT + 2U - 6U * strlen(commands_version)) / 2U), 4U, commands_version);
  LCD_BufferWriteName((uint8_t)((UI_PLOT_RIGHT + 2U - 6U * strlen(commands_commit)) / 2U), 5U, commands_commit);
  UI_DrawBox(49U, 15U, true, "OK", "MENU");
}

/* One name of the last reset, on the next line when it would reach the side column. */
static void UI_AboutReset(uint8_t *x, uint8_t *y, bool set, const char *top)
{
  if (!set)
    return;
  if (*x != 0U && *x + LCD_SmallWidth(top) > UI_PLOT_RIGHT + 1U)
  {
    *x = 0U;
    *y = (uint8_t)(*y + 6U);
  }
  LCD_Small(*x, *y, top, false);
  *x = (uint8_t)(*x + LCD_SmallWidth(top) + 5U);
}

static void UI_DrawAboutPage(void)
{
  LCD_BufferWriteName(0U, 0U, "T-962 V2 FIRMWARE");
  LCD_BufferWriteName(0U, 1U, commands_version);
  LCD_BufferWriteName(0U, 2U, commands_commit);
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 3U, "LAST RESET:");

  /* The boot log's names. */
  uint32_t reset = supervisor_reset_flags();
  uint8_t x = 0U;
  uint8_t y = 32U;
  UI_AboutReset(&x, &y, reset & RCC_CSR_PORRSTF, "POWER-ON");
  UI_AboutReset(&x, &y, reset & RCC_CSR_PINRSTF, "PIN");
  UI_AboutReset(&x, &y, reset & RCC_CSR_SFTRSTF, "SOFTWARE");
  UI_AboutReset(&x, &y, reset & RCC_CSR_IWDGRSTF, "INDEPENDENT-WATCHDOG");
  UI_AboutReset(&x, &y, reset & RCC_CSR_WWDGRSTF, "WINDOW-WATCHDOG");
  UI_AboutReset(&x, &y, reset & RCC_CSR_LPWRRSTF, "LOW-POWER");

  LCD_Small(0U, 51U, "SEE LICENSE, NOTICE", false);
  if (storage_flash_too_small())
  {
    char tiny[28];
    snprintf(tiny, sizeof tiny, "NOT SAVED: %uKB FLASH", (unsigned)storage_flash_size_kb());
    LCD_Small(0U, 58U, tiny, false);
  }
  UI_DrawBox(49U, 15U, true, "OK", "MENU");
}

static void UI_DrawMainMenu(const app_status_t *status)
{
  static const char *const labels[UI_MENU_COUNT] = {
    "ABOUT", "SETUP", "BAKE/MANUAL MODE", "SELECT PROFILE", "RUN REFLOW PROFILE"
  };
  uint8_t id = settings_get_last_profile_id();
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "MAIN MENU");

  for (uint8_t item = 0U; item < UI_MENU_COUNT; ++item)
  {
    uint8_t top = (uint8_t)(8U * (item + 1U));
    LCD_BufferWriteString(g_ui.lcd_back, 14U, (uint8_t)(item + 1U), labels[item]);
    if (item == g_ui.menu_item)
    {
      LCD_Fill(0U, top, 11U, top + 6U);
      LCD_Small(2U, top + 1U, "OK", true);
    }
    else
      LCD_Fill(4U, top + 3U, 5U, top + 4U);
  }

  const char *name = profiles_get_by_id(id)->name;
  size_t length = strnlen(name, PROFILE_NAME_LENGTH);
  /* The name is centered in its row, or in the space left of UNTESTED when that is at the row's right end. */
  bool untested = profiles_marked_untested(id);
  size_t width = untested ? UI_UNTESTED_X - 2U : 128U;
  size_t pixels = length ? 6U * length - 1U : 0U;
  LCD_BufferWriteName((uint8_t)(pixels < width ? (width - pixels) / 2U : 0U), 6U, name);
  if (untested)
    LCD_Small(UI_UNTESTED_X, 49U, "UNTESTED", false);
  LCD_BufferInvertPage(g_ui.lcd_back, 6U);

  char line[24] = "OVEN TEMP FAULT";
  if (status->temps.oven_avg_valid)
  {
    int whole = UI_WholeDisplayTemp(temps_board_c_x10(status->temps.oven_avg_c_x10), status->display_units_f);
    whole = whole > 999 ? 999 : whole < -99 ? -99 : whole;
    snprintf(line, sizeof line, "OVEN TEMPERATURE %d%c", whole, status->display_units_f ? 'F' : 'C');
  }
  LCD_BufferWriteString(g_ui.lcd_back, (uint8_t)((128U - (6U * strlen(line) - 1U)) / 2U), 7U, line);
}

/* The whole of one profile from the temperature it would start at, on the run screen's frame. */
static void UI_DrawSelectGraph(const profile_t *profile, int16_t start_c_x10, bool fahrenheit)
{
  int16_t min_c_x10, max_c_x10;
  UI_GetGraphScale(profile, start_c_x10, &min_c_x10, &max_c_x10);
  uint32_t total = profiles_get_total_duration_ms(profile);
  if (total == 0U)
    total = 1U;
  UI_DrawGraphFrame(min_c_x10, max_c_x10, total, fahrenheit);

  /* The curve is straight between segment ends, so only the ends are evaluated: one line for each segment. */
  uint8_t last_x = UI_PLOT_LEFT;
  uint8_t last_y = UI_PlotY(start_c_x10, min_c_x10, max_c_x10);
  uint32_t end_ms = 0U;
  uint8_t segments = profiles_segment_count(profile);
  for (uint8_t i = 0U; i < segments; ++i)
  {
    profile_step_t segment = profiles_segment(profile, i);
    end_ms += segment.duration_ms;
    uint8_t x = UI_PlotX(end_ms, total);
    uint8_t y = UI_PlotY(segment.target_c_x10, min_c_x10, max_c_x10);
    UI_LivePlotLine(last_x, last_y, x, y, false);
    last_x = x;
    last_y = y;
  }
}

static void UI_DrawArrowBox(uint8_t y, bool up)
{
  LCD_Fill(UI_FILL_X, y, 127U, y + 10U);
  for (uint8_t row = 0U; row < 5U; ++row)
  {
    uint8_t half = up ? row : (uint8_t)(4U - row);
    for (uint8_t x = 118U - half; x <= 118U + half; ++x)
      LCD_BufferClearPixel(g_ui.lcd_back, x, y + 3U + row);
  }
}

static void UI_DrawSelectPage(const app_status_t *status)
{
  const profile_t *profile = profiles_get_by_id(g_ui.select_id);
  int16_t start = temps_board_c_x10(status->temps.oven_avg_valid ? status->temps.oven_avg_c_x10 :
                                                                   PROFILE_AMBIENT_C_X10);
  int16_t offset = settings_get()->unified_offset_c_x10;
  /* Keep the start the graph was drawn from until it has moved by 1 C, so that noise does not redraw it. */
  if (g_ui.graph.page == UI_PAGE_SELECT && g_ui.graph.unified_offset_c_x10 == offset &&
      UI_AbsI16(start - g_ui.graph.start_c_x10) < 10)
    start = g_ui.graph.start_c_x10;

  const ui_graph_key_t key = {
    .page = UI_PAGE_SELECT,
    .units_f = status->display_units_f,
    .temp_scale = settings_get_graph_temp_scale_extra_percent(),
    .id = g_ui.select_id,
    .start_c_x10 = start,
    .unified_offset_c_x10 = offset,
  };
  if (!UI_KeepGraph(&key))
  {
    UI_DrawSelectGraph(profile, start, status->display_units_f);
    if (profiles_marked_untested(g_ui.select_id))
    {
      for (uint8_t y = 8U; y < 15U; ++y)
        for (uint8_t x = UI_PLOT_LEFT; x < UI_PLOT_LEFT + 33U; ++x)
          LCD_BufferClearPixel(g_ui.lcd_back, x, y);
      LCD_Small(UI_PLOT_LEFT + 1U, 9U, "UNTESTED", false);
    }
  }
  UI_DrawMaxTag(profile, status->display_units_f);

  LCD_BufferWriteName(0U, 0U, profile->name);
  if (g_ui.boxes_open)
  {
    UI_DrawBox(2U, 15U, g_ui.box_item == UI_BOX_USE, "USE", NULL);
    UI_DrawBox(24U, 15U, g_ui.box_item == UI_BOX_EDIT, "EDIT", NULL);
    UI_DrawBox(46U, 15U, g_ui.box_item == UI_BOX_BACK, "BACK", NULL);
  }
  else
  {
    UI_DrawArrowBox(0U, true);
    UI_DrawArrowBox(13U, false);
    UI_DrawBox(49U, 15U, true, "OK", "SEL");
  }
}

static void UI_Render(void)
{
  g_ui.redraw_pending = false;
  g_ui.last_lcd_update_ms = HAL_GetTick();
  const app_status_t *status = app_get_status();

  if (g_ui.page == UI_PAGE_PROFILE_STATUS || g_ui.page == UI_PAGE_SELECT || g_ui.page == UI_PAGE_RESULT)
  {
    /* A graph screen keeps its graph; the name row and the side column are drawn afresh. */
    memset(g_ui.lcd_back[0], 0, 128U);
    for (uint8_t page = 1U; page < 8U; ++page)
      memset(&g_ui.lcd_back[page][UI_PLOT_RIGHT + 1U], 0, 127U - UI_PLOT_RIGHT);
  }
  else
  {
    g_ui.graph.page = UI_PAGE_COUNT;
    LCD_BufferClear(g_ui.lcd_back);
  }

  switch ((ui_page_t)g_ui.page)
  {
    case UI_PAGE_HOME:
      UI_DrawMainMenu(status);
      break;

    case UI_PAGE_SELECT:
      UI_DrawSelectPage(status);
      break;

    case UI_PAGE_EDITOR:
      UI_DrawEditor();
      break;

    case UI_PAGE_SETUP:
      UI_DrawSetupPage(status);
      break;

    case UI_PAGE_RUN:
      UI_DrawBakePage(status);
      break;

    case UI_PAGE_DIAG:
      UI_DrawDiagPage(status);
      break;

    case UI_PAGE_FACTORY_RESET:
      UI_DrawResetPage();
      break;

    case UI_PAGE_RESULT:
      UI_DrawResultPage(status);
      break;

    case UI_PAGE_PROFILE_STATUS:
      UI_DrawRunPage(status);
      break;

    case UI_PAGE_START:
      UI_DrawStartPage();
      break;

    case UI_PAGE_ABOUT:
      UI_DrawAboutPage();
      break;

    case UI_PAGE_TUNE:
      UI_DrawTunePage(status);
      break;

    case UI_PAGE_MODEL:
      UI_DrawModelPage();
      break;

    default:
      break;
  }

  if (g_ui.save_message != NULL)
  {
    memset(g_ui.lcd_back[7], 0, sizeof(g_ui.lcd_back[7]));
    LCD_BufferWriteString(g_ui.lcd_back, 0U, 7U, g_ui.save_message);
    g_ui.graph.page = UI_PAGE_COUNT; /* The message took the graph's bottom row. */
  }

  LCD_FlushDiff();
}


static bool UI_IsNavigationLocked(const app_status_t *status)
{
  return ((status->profile_active != 0U) ||
          (status->control_enabled != 0U) ||
          (status->heat_output_on != 0U));
}

static uint8_t UI_GetLockedPage(const app_status_t *status)
{
  if (status->profile_active != 0U)
  {
    return (uint8_t)UI_PAGE_PROFILE_STATUS;
  }

  return (uint8_t)(status->tuning ? UI_PAGE_TUNE : UI_PAGE_RUN);
}

static void UI_BeginSettingsEdit(void)
{
  g_ui.settings_before_edit = *settings_get();
  g_ui.edit_mode = UI_EDIT_SETTINGS;
}

static void UI_AbandonSettingsEdit(void)
{
  if (g_ui.edit_mode == UI_EDIT_SETTINGS)
  {
    app_restore_settings(&g_ui.settings_before_edit);
    g_ui.edit_mode = UI_EDIT_NONE;
  }
}

static void UI_AbandonProfileEdit(void)
{
  if (g_ui.edit_mode != UI_EDIT_PROFILE)
    return;

  const profile_t *profile = profiles_get_profile();
  uint8_t point = profiles_get_edit_step();
  if (g_ui.editor_field == UI_EDITOR_POINT)
    profiles_set_edit_step(g_ui.editor_before);
  else if (profile->kind == PROFILE_CURVE)
    profiles_set_curve_point(point, g_ui.editor_before);
  else
  {
    profile_step_t step = profiles_segment(profile, point);
    if (g_ui.editor_field == UI_EDITOR_TEMP)
      profiles_set_step(point, g_ui.editor_before, step.duration_ms / 1000U);
    else
      profiles_set_step(point, step.target_c_x10, g_ui.editor_before);
  }
  g_ui.edit_mode = UI_EDIT_NONE;
}

static void UI_MoveEditor(int direction)
{
  const profile_t *profile = profiles_get_profile();
  uint8_t point = profiles_get_edit_step();
  if (g_ui.edit_mode == UI_EDIT_PROFILE)
  {
    switch (g_ui.editor_field)
    {
      case UI_EDITOR_POINT:
        if (point > 0U || direction > 0)
          profiles_set_edit_step(point + direction);
        break;
      case UI_EDITOR_TEMP:
        profiles_adjust_edit_target_c_x10(direction * (profile->kind == PROFILE_CURVE ? 10 : 5));
        break;
      case UI_EDITOR_TIME:
        profiles_adjust_edit_duration_s(direction * 5);
        break;
      default:
        break;
    }
    return;
  }

  ui_editor_field_t next = (g_ui.editor_field + UI_EDITOR_COUNT - direction) % UI_EDITOR_COUNT;
  if (profile->kind == PROFILE_CURVE && next >= UI_EDITOR_TIME && next <= UI_EDITOR_DELETE)
    next = direction < 0 ? UI_EDITOR_BACK : UI_EDITOR_TEMP;
  g_ui.editor_field = next;
}

static void UI_EditorOk(void)
{
  uint8_t point = profiles_get_edit_step();
  if (g_ui.edit_mode == UI_EDIT_PROFILE)
  {
    g_ui.edit_mode = UI_EDIT_NONE;
    if (g_ui.editor_field != UI_EDITOR_POINT &&
        (UI_EditorValue() != g_ui.editor_before || profiles_save_pending()))
      UI_ReportSave(profiles_save());
    return;
  }

  switch (g_ui.editor_field)
  {
    case UI_EDITOR_POINT:
    case UI_EDITOR_TEMP:
    case UI_EDITOR_TIME:
      g_ui.editor_before = UI_EditorValue();
      g_ui.edit_mode = UI_EDIT_PROFILE;
      break;
    case UI_EDITOR_ADD:
      if (profiles_insert_step_after(point))
      {
        profiles_set_edit_step(point + 1U);
        UI_ReportSave(profiles_save());
      }
      break;
    case UI_EDITOR_DELETE:
      if (profiles_delete_step(point))
        UI_ReportSave(profiles_save());
      break;
    default:
      UI_ShowSelect();
      break;
  }
}

static void UI_OpenDiag(void)
{
  storage_diag_reset();
  g_ui.page = (uint8_t)UI_PAGE_DIAG;
  g_ui.dialog_item = (uint8_t)UI_DIALOG_ACT;
  Buzzer_BeepCount(1U);
}

static void UI_OpenReset(void)
{
  g_ui.page = (uint8_t)UI_PAGE_FACTORY_RESET;
  g_ui.dialog_item = (uint8_t)UI_DIALOG_BACK;
  Buzzer_BeepCount(1U);
}

/* AUTO TUNE, with the cursor on BACK: START is never where it lands. */
static void UI_ShowTune(void)
{
  g_ui.page = (uint8_t)UI_PAGE_TUNE;
  g_ui.tune_view = (uint8_t)UI_TuneView(app_get_status());
  g_ui.tune_item = (uint8_t)UI_TUNE_BACK;
  g_ui.tune_model = tune_outcome(NULL) != TUNE_SAVED; /* The reason something was kept is with the constants. */
}

static void UI_OpenTune(void)
{
  UI_ShowTune();
  Buzzer_BeepCount(1U);
}

/* The run ended, or the fit did, under the page. A press under way was aimed at what it showed before. */
static void UI_SyncTune(const app_status_t *status)
{
  if (g_ui.page != (uint8_t)UI_PAGE_TUNE || (ui_tune_view_t)g_ui.tune_view == UI_TuneView(status))
    return;
  UI_ShowTune();
  UI_RequestRedraw(true);
}

static void UI_ShowModel(void)
{
  g_ui.page = (uint8_t)UI_PAGE_MODEL;
  g_ui.dialog_item = (uint8_t)UI_DIALOG_BACK;
  memcpy(g_ui.model_shown, settings_get_heat_model(), sizeof g_ui.model_shown);
}

static void UI_OpenModel(void)
{
  UI_ShowModel();
  Buzzer_BeepCount(1U);
}

/* A fit or serial `model` replaced the constants under the page. A press under way was aimed at the old ones. */
static void UI_SyncModel(void)
{
  if (g_ui.page != (uint8_t)UI_PAGE_MODEL ||
      memcmp(g_ui.model_shown, settings_get_heat_model(), sizeof g_ui.model_shown) == 0)
    return;
  UI_ShowModel();
  UI_RequestRedraw(true);
}

static void UI_ToggleFan(void)
{
  app_toggle_fan_force();
  Buzzer_BeepCount(2U);
}

static void UI_LeaveSetup(void)
{
  UI_ShowMainMenu(UI_MENU_SETUP);
  Buzzer_BeepCount(1U);
}

static void UI_ShowMainMenu(ui_menu_item_t item)
{
  g_ui.page = (uint8_t)UI_PAGE_HOME;
  g_ui.edit_mode = UI_EDIT_NONE;
  g_ui.menu_item = (uint8_t)item;
}

/* Always at the selected profile, with the boxes closed. */
static void UI_ShowSelect(void)
{
  g_ui.page = (uint8_t)UI_PAGE_SELECT;
  g_ui.select_id = settings_get_last_profile_id();
  g_ui.boxes_open = false;
}

/* The only two ways a profile is selected on the panel: USE, or EDIT before the editor opens. */
static void UI_SelectShownProfile(void)
{
  (void)profiles_select_id(g_ui.select_id);
  UI_RememberProfile(g_ui.select_id);
}

static bool UI_IsGuardedOkAction(const app_status_t *status)
{
  switch ((ui_page_t)g_ui.page)
  {
    case UI_PAGE_HOME:
      return g_ui.menu_item == (uint8_t)UI_MENU_RUN && status->profile_active == 0U;
    case UI_PAGE_PROFILE_STATUS:
      return g_ui.profile_item == (uint8_t)UI_PROFILE_ITEM_PAUSE && status->profile_paused != 0U;
    case UI_PAGE_RUN:
      return g_ui.run_item == (uint8_t)UI_RUN_ITEM_START && g_ui.edit_mode == UI_EDIT_NONE &&
             status->control_enabled == 0U && status->heat_output_on == 0U;
    case UI_PAGE_TUNE:
      return g_ui.tune_view == (uint8_t)UI_TUNE_READY && g_ui.tune_item == (uint8_t)UI_TUNE_START;
    default:
      return false;
  }
}

static void UI_ShowStoppedHold(void)
{
  g_ui.page = (uint8_t)UI_PAGE_RUN;
  g_ui.run_item = (uint8_t)UI_RUN_ITEM_BACK;
  UI_RequestRedraw(true);
}

void ui_run_finished(bool bake)
{
  Buzzer_Finish();
  if (bake)
    UI_ShowStoppedHold();
}

/* A tune's end is not a run or a bake: the setting does not change its sound. */
void ui_tune_finished(void)
{
  Buzzer_Play(3U, BUZZER_FINISHED_MS);
  UI_ShowTune();
  UI_RequestRedraw(true);
}

static void UI_LeaveTune(void)
{
  g_ui.page = (uint8_t)UI_PAGE_SETUP;
  g_ui.setup_item = UI_SettingIndex(UI_OpenTune);
  Buzzer_BeepCount(1U);
}

static void UI_TuneOk(uint32_t now_ms)
{
  switch ((ui_tune_view_t)g_ui.tune_view)
  {
    case UI_TUNE_RUNNING:
      app_stop_hold(now_ms);
      UI_ShowTune();
      UI_RequestRedraw(true);
      Buzzer_BeepCount(2U);
      break;
    case UI_TUNE_RESULT:
      g_ui.tune_watch = false;
      UI_LeaveTune();
      break;
    case UI_TUNE_FITTING:
      UI_LeaveTune(); /* The fit carries on. */
      break;
    default:
      if (g_ui.tune_item != (uint8_t)UI_TUNE_START)
        UI_LeaveTune();
      else if (app_start_tune(now_ms) != APP_START_OK)
        Buzzer_BeepCount(3U); /* The page says why. */
      else
      {
        UI_ShowRun(false, true);
        Buzzer_BeepCount(2U);
      }
      break;
  }
}

static void UI_AdjustManualHold(int direction, bool repeat)
{
  if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_TIME)
  {
    int step = repeat ? UI_BAKE_REPEAT_MINUTES : 1;
    settings_set_bake_minutes((int)settings_get()->bake_minutes + direction * step);
  }
  else
    app_adjust_hold_target_c_x10(direction * 5);
}

bool ui_editing(void)
{
  return g_ui.edit_mode != UI_EDIT_NONE;
}

static void ButtonScreenChanged(button_debounce_t *btn, bool pressed, uint32_t now_ms)
{
  if (pressed || btn->stable_pressed || btn->last_sample_pressed)
  {
    btn->stable_pressed = 1U;
    btn->held_over = true;
    btn->last_repeat_ms = 0U;
  }
  ButtonUpdate(btn, pressed, now_ms);
}

static void UI_ButtonsScreenChanged(bool up, bool down, bool ok, uint32_t now_ms)
{
  ButtonScreenChanged(&g_ui.up, up, now_ms);
  ButtonScreenChanged(&g_ui.down, down, now_ms);
  ButtonScreenChanged(&g_ui.ok, ok, now_ms);
  g_ui.ok_navigation_overlap = false;
  g_ui.ok_press_ms = now_ms;
}

static void UI_RequestRedraw(bool changed_action)
{
  g_ui.redraw_pending = true;
  if (changed_action)
  {
    g_ui.save_message = NULL;
    UI_ButtonsScreenChanged(ButtonPressed(UP_GPIO_Port, UP_Pin),
                            ButtonPressed(DOWN_GPIO_Port, DOWN_Pin),
                            ButtonPressed(OK_START_GPIO_Port, OK_START_Pin), HAL_GetTick());
  }
}

static void UI_ShowRun(bool reflow, bool started)
{
  if (started && buzzer_finish)
    Buzzer_Play(0U, 0U); /* A long finish beep does not go on into the next run. */
  if (!reflow && started && app_get_status()->tuning)
  {
    g_ui.tune_watch = true;
    g_ui.tune_start_ms = HAL_GetTick();
    UI_ShowTune();
  }
  else if (!reflow && !started && g_ui.page == (uint8_t)UI_PAGE_TUNE)
    UI_ShowTune(); /* A stopped tune stays, and shows what came of it. */
  else if (!reflow)
  {
    g_ui.page = UI_PAGE_RUN;
    g_ui.run_item = started ? UI_RUN_ITEM_START : UI_RUN_ITEM_BACK;
  }
  else if (started)
  {
    g_ui.page = UI_PAGE_PROFILE_STATUS;
    g_ui.profile_item = UI_PROFILE_ITEM_PAUSE;
    g_ui.graph.page = UI_PAGE_COUNT;
  }
  else
    UI_ShowMainMenu(UI_MENU_SELECT);
}

void ui_serial_run_changed(bool reflow, bool started)
{
  /* Serial starts are refused during edits. Keep the selected profile. A stopped hold stays on its page with
   * BACK selected; a stopped profile goes to the main menu. */
  g_ui.menu_item = (uint8_t)UI_MENU_SELECT; /* After any run the cursor is not on RUN. */
  UI_ShowRun(reflow, started);
  UI_RequestRedraw(true);
}

void ui_serial_settings_changed(void)
{
  UI_RequestRedraw(true);
}

/* A selection (selection), or an import or new name for custom slot id; selected_changed when what RUN would
 * start has changed. A press already under way, or aimed at what was shown before, must not act. */
void ui_serial_profile_changed(uint8_t id, bool selection, bool selected_changed)
{
  switch ((ui_page_t)g_ui.page)
  {
    case UI_PAGE_HOME:
      if (selected_changed)
        UI_RequestRedraw(g_ui.menu_item == (uint8_t)UI_MENU_RUN);
      break;

    case UI_PAGE_SELECT:
    {
      uint8_t shown = g_ui.select_id;
      bool boxes = g_ui.boxes_open;
      if (selection || selected_changed)
      {
        UI_ShowSelect();
        g_ui.graph.page = UI_PAGE_COUNT;
        UI_RequestRedraw(selected_changed || boxes || shown != g_ui.select_id);
      }
      else if (id == shown)
      {
        g_ui.boxes_open = false;
        g_ui.graph.page = UI_PAGE_COUNT;
        UI_RequestRedraw(true);
      }
      break;
    }

    case UI_PAGE_EDITOR:
      if (!selected_changed)
        break;
      if (selection)
        UI_ShowSelect(); /* The editor edits the selected profile, which is now another one. */
      else if (profiles_get_profile()->kind == PROFILE_CURVE && g_ui.editor_field > UI_EDITOR_TEMP &&
               g_ui.editor_field < UI_EDITOR_BACK)
        g_ui.editor_field = UI_EDITOR_BACK;
      UI_RequestRedraw(true);
      break;

    case UI_PAGE_RESULT:
    case UI_PAGE_PROFILE_STATUS:
      if (selected_changed)
      {
        UI_ShowMainMenu(UI_MENU_SELECT);
        UI_RequestRedraw(true);
      }
      break;

    default:
      break; /* Nothing on screen names a profile; the main menu reads the selection when it is drawn. */
  }
}

/* UP or DOWN on every page but the editor and the result: move the cursor, or change the value being edited.
 * Returns true when something on the screen may have changed. */
static bool UI_Move(bool up, bool tap, uint16_t repeats)
{
  int next = up ? -1 : 1;   /* Down a list is to the next item, */
  int change = up ? 1 : -1; /* and up is more. */
  bool editing = g_ui.edit_mode != UI_EDIT_NONE;

  switch ((ui_page_t)g_ui.page)
  {
    case UI_PAGE_HOME:
      g_ui.menu_item = (uint8_t)((g_ui.menu_item + UI_MENU_COUNT + next) % UI_MENU_COUNT);
      return true;

    case UI_PAGE_SELECT:
      if (g_ui.boxes_open)
        g_ui.box_item = (uint8_t)((g_ui.box_item + UI_BOX_COUNT + next) % UI_BOX_COUNT);
      else
        g_ui.select_id = (uint8_t)((g_ui.select_id + PROFILE_ID_COUNT + next) % PROFILE_ID_COUNT);
      return true;

    case UI_PAGE_RUN:
    {
      const app_status_t *status = app_get_status();
      if (status->control_enabled != 0U || status->heat_output_on != 0U)
        return false; /* STOP is all there is. */
      if (editing)
        UI_AdjustManualHold(change, !tap);
      else
        g_ui.run_item = (uint8_t)((g_ui.run_item + UI_RUN_ITEM_COUNT + next) % UI_RUN_ITEM_COUNT);
      return true;
    }

    case UI_PAGE_PROFILE_STATUS:
      if (!g_ui.profile_pause_visible)
        return false;
      g_ui.profile_item = (uint8_t)((g_ui.profile_item + 1U) % UI_PROFILE_ITEM_COUNT);
      return true;

    case UI_PAGE_SETUP:
      if (editing)
      {
        const ui_setting_t *setting = &ui_settings[g_ui.setup_item];
        setting->adjust(repeats > UI_FAST_AFTER_REPEATS && setting->fast ? change * setting->fast : change);
        app_refresh_settings_display();
      }
      else
        g_ui.setup_item = (uint8_t)((g_ui.setup_item + UI_SETTING_COUNT + next) % UI_SETTING_COUNT);
      return true;

    case UI_PAGE_TUNE:
      if (g_ui.tune_view == (uint8_t)UI_TUNE_RESULT)
      {
        if (!tap || tune_outcome(NULL) == TUNE_CUT_SHORT)
          return false;
        g_ui.tune_model = !g_ui.tune_model; /* One button, and the result's two views. */
        return true;
      }
      if (g_ui.tune_view != (uint8_t)UI_TUNE_READY)
        return false; /* There is one button. */
      g_ui.tune_item = (uint8_t)((g_ui.tune_item + 1U) % UI_TUNE_ITEM_COUNT);
      return true;

    case UI_PAGE_DIAG:
    case UI_PAGE_FACTORY_RESET:
    case UI_PAGE_MODEL:
      g_ui.dialog_item = (uint8_t)((g_ui.dialog_item + 1U) % UI_DIALOG_COUNT);
      return true;

    default:
      return false;
  }
}

void ui_task(uint32_t now_ms)
{
  Buzzer_Update(now_ms);
  bool down_pressed = ButtonPressed(DOWN_GPIO_Port, DOWN_Pin);
  bool up_pressed = ButtonPressed(UP_GPIO_Port, UP_Pin);
  bool ok_pressed = ButtonPressed(OK_START_GPIO_Port, OK_START_Pin);
  const supervisor_stop_t *stop = supervisor_stop();
  bool stop_changed = stop->cause != STOP_NONE && displayed_stop != stop->cause;
  if (stop_changed)
  {
    UI_AbandonSettingsEdit();
    UI_AbandonProfileEdit();
    displayed_stop = stop->cause;
    UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
  }

  /* Track releases even on pages that do not act on navigation buttons. */
  if (g_ui.up.held_over)
    ButtonUpdate(&g_ui.up, up_pressed, now_ms);
  if (g_ui.down.held_over)
    ButtonUpdate(&g_ui.down, down_pressed, now_ms);

  if (stop->cause != STOP_NONE)
  {
    g_ui.redraw_pending = false;
    if (stop_changed || (stop->cause == STOP_STUCK && now_ms - stop_beep_ms >= 3000U))
    {
      stop_beep_ms = now_ms;
      Buzzer_Play(3U, BUZZER_SHORT_MS);
    }

    if (UI_UpdateOkButton(ok_pressed, now_ms, false) && supervisor_acknowledge())
    {
      displayed_stop = STOP_NONE;
      UI_ShowMainMenu(UI_MENU_SELECT);
      UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
      UI_Render();
    }
    else if (stop_changed || stop_ready != stop->ready)
    {
      stop_ready = stop->ready;
      UI_RenderStop(stop);
    }
    return;
  }

  const app_status_t *status = app_get_status();
  UI_SyncTune(status);
  UI_SyncModel();
  /* Remember overlap from the first raw sample of OK through its debounce. */
  if (!g_ui.ok.stable_pressed && !g_ui.ok.last_sample_pressed)
    g_ui.ok_navigation_overlap = false;
  if (ok_pressed && (up_pressed || down_pressed))
    g_ui.ok_navigation_overlap = true;
  /* UP and DOWN pressed together do nothing. */
  bool combo_pressed = down_pressed && up_pressed && !g_ui.down.held_over && !g_ui.up.held_over;
  bool nav_locked = UI_IsNavigationLocked(status);
  uint8_t locked_page = UI_GetLockedPage(status);
  bool render_live = false;
  if (nav_locked)
    g_ui.menu_item = (uint8_t)UI_MENU_SELECT; /* After any run the cursor is not on RUN. */

  if (nav_locked && g_ui.page == UI_PAGE_EDITOR)
  {
    UI_AbandonProfileEdit();
    g_ui.page = locked_page;
    UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
    UI_Render();
    return;
  }

  if (nav_locked && g_ui.page != locked_page && g_ui.edit_mode == UI_EDIT_NONE)
  {
    if (locked_page == (uint8_t)UI_PAGE_TUNE)
      UI_ShowTune();
    g_ui.page = locked_page;
    if (g_ui.page == UI_PAGE_PROFILE_STATUS)
      render_live = true;
    else
      UI_Render();
  }

  if (g_ui.page == UI_PAGE_PROFILE_STATUS && status->profile_active)
  {
    bool show_pause = status->profile_paused || profiles_can_pause(now_ms);
    if (g_ui.profile_pause_visible != show_pause)
      render_live = true;
    g_ui.profile_pause_visible = show_pause;
    if (!show_pause)
      g_ui.profile_item = UI_PROFILE_ITEM_ABORT;
  }

  if ((g_ui.page == UI_PAGE_RESULT || g_ui.page == UI_PAGE_START || g_ui.page == UI_PAGE_ABOUT) && !nav_locked)
  {
    /* Any key that was not already down when the screen appeared leaves it; the start screen also leaves by itself. */
    bool down = ButtonUpdate(&g_ui.down, down_pressed, now_ms);
    bool up = ButtonUpdate(&g_ui.up, up_pressed, now_ms);
    bool ok = UI_UpdateOkButton(ok_pressed, now_ms, false);
    bool key = down || up || ok;
    if (key || (g_ui.page == UI_PAGE_START && now_ms - g_ui.start_ms >= UI_START_SCREEN_MS))
    {
      UI_ShowMainMenu(g_ui.page == UI_PAGE_ABOUT ? UI_MENU_ABOUT : UI_MENU_SELECT);
      UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
      if (key)
        Buzzer_BeepCount(1U);
      UI_Render();
    }
    else if (g_ui.redraw_pending || (now_ms - g_ui.last_lcd_update_ms) >= UI_LCD_UPDATE_MS)
    {
      UI_Render();
    }
    return;
  }

  if (g_ui.page == UI_PAGE_EDITOR)
  {
    bool ok = UI_UpdateOkButton(ok_pressed, now_ms, false);
    if (combo_pressed)
    {
      if (g_ui.redraw_pending)
        UI_Render();
      return;
    }
    bool down = ButtonUpdate(&g_ui.down, down_pressed, now_ms) || ButtonRepeat(&g_ui.down, now_ms);
    bool up = ButtonUpdate(&g_ui.up, up_pressed, now_ms) || ButtonRepeat(&g_ui.up, now_ms);
    if (ok || up || down)
    {
      g_ui.save_message = NULL;
      /* Reserve flash time before doing any LCD work in this pass. */
      if (ok)
        UI_EditorOk();
      else
        UI_MoveEditor(up ? 1 : -1);
      UI_Render();
    }
    else if (g_ui.redraw_pending)
      UI_Render();
    return;
  }

  bool down_tap = !combo_pressed && ButtonUpdate(&g_ui.down, down_pressed, now_ms);
  bool down_action = !combo_pressed && (down_tap || ButtonRepeat(&g_ui.down, now_ms));
  if (down_action)
  {
    g_ui.save_message = NULL;
    if (UI_Move(false, down_tap, g_ui.down.repeats))
      UI_RequestRedraw(false);
  }
  bool up_tap = !combo_pressed && ButtonUpdate(&g_ui.up, up_pressed, now_ms);
  bool up_action = !combo_pressed && (up_tap || ButtonRepeat(&g_ui.up, now_ms));
  if (up_action)
  {
    g_ui.save_message = NULL;
    if (UI_Move(true, up_tap, g_ui.up.repeats))
      UI_RequestRedraw(false);
  }

  bool ok_guard_active = (now_ms - g_ui.ok_press_ms) <
      (g_ui.page == (uint8_t)UI_PAGE_PROFILE_STATUS ? UI_RESUME_GUARD_MS : UI_START_GUARD_MS);
  bool guarded_action = UI_IsGuardedOkAction(status);
  bool block_heat = guarded_action && (g_ui.ok_navigation_overlap || down_action || up_action);
  if (UI_UpdateOkButton(ok_pressed, now_ms, block_heat) &&
      !block_heat && (!ok_guard_active || !guarded_action))
  {
    g_ui.save_message = NULL;
    switch ((ui_page_t)g_ui.page)
    {
      case UI_PAGE_HOME:
        switch ((ui_menu_item_t)g_ui.menu_item)
        {
          case UI_MENU_SETUP:
            g_ui.page = (uint8_t)UI_PAGE_SETUP;
            g_ui.setup_item = 0U;
            Buzzer_BeepCount(1U);
            break;
          case UI_MENU_BAKE:
            g_ui.run_item = (uint8_t)UI_RUN_ITEM_TARGET;
            g_ui.page = (uint8_t)UI_PAGE_RUN;
            Buzzer_BeepCount(1U);
            break;
          case UI_MENU_SELECT:
            UI_ShowSelect();
            Buzzer_BeepCount(1U);
            break;
          case UI_MENU_RUN:
            app_toggle_profile(now_ms);
            if (app_get_status()->profile_active != 0U)
              UI_ShowRun(true, true);
            Buzzer_BeepCount(2U);
            break;
          case UI_MENU_ABOUT:
            g_ui.page = (uint8_t)UI_PAGE_ABOUT;
            Buzzer_BeepCount(1U);
            break;
          default:
            break;
        }
        if (g_ui.page == UI_PAGE_PROFILE_STATUS)
          render_live = true;
        else
          UI_Render();
        break;

      case UI_PAGE_SELECT:
        if (!g_ui.boxes_open && g_ui.select_id >= PROFILE_BUILTIN_COUNT)
        {
          g_ui.boxes_open = true;
          g_ui.box_item = (uint8_t)UI_BOX_USE;
          Buzzer_BeepCount(1U);
        }
        else if (g_ui.boxes_open && g_ui.box_item == (uint8_t)UI_BOX_BACK)
        {
          g_ui.boxes_open = false;
          Buzzer_BeepCount(1U);
        }
        else if (g_ui.boxes_open && g_ui.box_item == (uint8_t)UI_BOX_EDIT)
        {
          UI_SelectShownProfile();
          g_ui.editor_field = UI_EDITOR_POINT;
          profiles_set_edit_step(0U);
          g_ui.page = (uint8_t)UI_PAGE_EDITOR;
        }
        else
        {
          UI_SelectShownProfile();
          UI_ShowMainMenu(UI_MENU_RUN);
          UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
        }
        UI_Render();
        break;

      case UI_PAGE_SETUP:
      {
        const ui_setting_t *setting = &ui_settings[g_ui.setup_item];
        if (g_ui.edit_mode != UI_EDIT_NONE)
        {
          g_ui.edit_mode = UI_EDIT_NONE;
          settings_save_result_t result = app_save_settings();
          /* A probe's new offset or gain must not be replaced by a fit still running. */
          if (result == SETTINGS_SAVE_WRITTEN && setting->probe != UI_PROBE_NONE && tune_fitting())
            tune_cancel();
          UI_ReportSave(result);
        }
        else if (setting->adjust != NULL)
        {
          UI_BeginSettingsEdit();
          Buzzer_BeepCount(1U);
        }
        else
          setting->ok();
        UI_Render();
        break;
      }

      case UI_PAGE_DIAG:
        if (g_ui.dialog_item == (uint8_t)UI_DIALOG_BACK)
        {
          g_ui.page = (uint8_t)UI_PAGE_SETUP;
          Buzzer_BeepCount(1U);
        }
        else
          Buzzer_BeepCount(storage_diag_test() == 0 ? 1U : 3U);
        UI_Render();
        break;

      case UI_PAGE_FACTORY_RESET:
        if (g_ui.dialog_item == (uint8_t)UI_DIALOG_ACT)
        {
          safety_factory_reset();
        }
        else
        {
          g_ui.page = (uint8_t)UI_PAGE_SETUP;
          Buzzer_BeepCount(1U);
          UI_Render();
        }
        break;

      case UI_PAGE_RUN:
        if (g_ui.edit_mode != UI_EDIT_NONE)
        {
          g_ui.edit_mode = UI_EDIT_NONE;
          UI_ReportSave(app_save_settings());
        }
        else if ((status->control_enabled != 0U) || (status->heat_output_on != 0U))
        {
          app_toggle_heat_force(now_ms);
          UI_ShowRun(false, false);
          Buzzer_BeepCount(2U);
        }
        else if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_TARGET ||
                 g_ui.run_item == (uint8_t)UI_RUN_ITEM_TIME)
        {
          UI_BeginSettingsEdit();
          Buzzer_BeepCount(1U);
        }
        else if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_START)
        {
          app_toggle_heat_force(now_ms);
          UI_ShowRun(false, true);
          Buzzer_BeepCount(2U);
        }
        else
        {
          UI_ShowMainMenu((ui_menu_item_t)g_ui.menu_item);
          Buzzer_BeepCount(1U);
        }
        UI_Render();
        break;

      case UI_PAGE_TUNE:
        UI_TuneOk(now_ms);
        UI_Render();
        break;

      case UI_PAGE_MODEL:
        if (g_ui.dialog_item == (uint8_t)UI_DIALOG_ACT)
        {
          settings_save_result_t result = app_save_heat_model(settings_default_heat_model());
          memcpy(g_ui.model_shown, settings_get_heat_model(), sizeof g_ui.model_shown);
          UI_ReportSave(result);
        }
        else
        {
          g_ui.page = (uint8_t)UI_PAGE_SETUP;
          g_ui.setup_item = UI_SettingIndex(UI_OpenModel);
          Buzzer_BeepCount(1U);
        }
        UI_Render();
        break;

      case UI_PAGE_PROFILE_STATUS:
        /* Consume this press and let the completion transition show the graph. */
        if (status->profile_active == 0U)
          break;
        if (g_ui.profile_item == UI_PROFILE_ITEM_PAUSE &&
            (status->profile_paused || profiles_can_pause(now_ms)))
        {
          app_toggle_profile_pause(now_ms);
          Buzzer_BeepCount(2U);
          render_live = true;
        }
        else
        {
          app_abort_profile();
          UI_ShowRun(true, false);
          UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
          Buzzer_BeepCount(2U);
          UI_Render();
        }
        break;

      default:
        Buzzer_BeepCount(1U);
        UI_Render();
        break;
    }
  }

  if ((g_ui.page == (uint8_t)UI_PAGE_PROFILE_STATUS) && (status->profile_active == 0U) && (nav_locked == 0U))
  {
    if (status->profile_completed != 0U)
    {
      g_ui.page = (uint8_t)UI_PAGE_RESULT;
      UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
    }
    else
    {
      UI_ShowMainMenu(UI_MENU_SELECT);
      UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
    }
    UI_Render();
  }

  if (g_ui.redraw_pending || (now_ms - g_ui.last_lcd_update_ms) >= UI_LCD_UPDATE_MS ||
      (render_live && g_ui.page == UI_PAGE_PROFILE_STATUS))
  {
    UI_Render();
  }
}
