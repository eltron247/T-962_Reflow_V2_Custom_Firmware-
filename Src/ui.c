#include "ui.h"
#include "app.h"
#include "control.h"
#include "sensors.h"
#include "board.h"
#include "faults.h"
#include "profiles.h"
#include "settings.h"
#include "storage.h"
#include "supervisor.h"
#include "temps.h"
#include "main.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct
{
  uint8_t stable_pressed;
  uint8_t last_sample_pressed;
  bool held_over;
  uint32_t last_change_ms;
  uint32_t last_repeat_ms;
} button_debounce_t;

typedef enum
{
  UI_PAGE_HOME = 0,
  UI_PAGE_BUILTIN_MENU,
  UI_PAGE_CUSTOM_LIST,
  UI_PAGE_CUSTOM_MENU,
  UI_PAGE_EDITOR,
  UI_PAGE_RUN,
  UI_PAGE_PROFILE,
  UI_PAGE_PROFILE_STATUS,
  UI_PAGE_RUN_GRAPH,
  UI_PAGE_SERVICE,
  UI_PAGE_DIAG,
  UI_PAGE_CALIB,
  UI_PAGE_CAL_LEFT_OFFSET,
  UI_PAGE_CAL_LEFT_GAIN,
  UI_PAGE_CAL_RIGHT_OFFSET,
  UI_PAGE_CAL_RIGHT_GAIN,
  UI_PAGE_TARGET,
  UI_PAGE_DEADBAND,
  UI_PAGE_COOL_MARGIN,
  UI_PAGE_UNITS,
  UI_PAGE_FAN_DUTY,
  UI_PAGE_CASE_FAN,
  UI_PAGE_GRAPH_TEMP_SCALE,
  UI_PAGE_GRAPH_TIME_SCALE,
  UI_PAGE_CONTROL,
  UI_PAGE_FAN,
  UI_PAGE_FACTORY_RESET,
  UI_PAGE_COUNT
} ui_page_t;

typedef enum
{
  UI_HOME_BUILTIN = 0,
  UI_HOME_CUSTOM,
  UI_HOME_MANUAL,
  UI_HOME_COUNT
} ui_home_item_t;

typedef enum
{
  UI_BUILTIN_SN63PB37 = 0,
  UI_BUILTIN_SN60PB40,
  UI_BUILTIN_SAC305,
  UI_BUILTIN_LOWTEMP,
  UI_BUILTIN_NC191AX50,
  UI_BUILTIN_BACK,
  UI_BUILTIN_COUNT
} ui_builtin_item_t;

typedef enum
{
  UI_CUSTOM_RUN = 0,
  UI_CUSTOM_EDIT,
  UI_CUSTOM_BACK,
  UI_CUSTOM_COUNT
} ui_custom_item_t;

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
  UI_PROFILE_ITEM_START = 0,
  UI_PROFILE_ITEM_BACK,
  UI_PROFILE_ITEM_COUNT
} ui_profile_item_t;

typedef enum
{
  UI_SERVICE_DIAG = 0,
  UI_SERVICE_CAL,
  UI_SERVICE_MANUAL,
  UI_SERVICE_SETTINGS,
  UI_SERVICE_RESET,
  UI_SERVICE_COUNT
} ui_service_item_t;

typedef enum
{
  UI_FACTORY_RESET_ITEM_RESET = 0,
  UI_FACTORY_RESET_ITEM_BACK,
  UI_FACTORY_RESET_ITEM_COUNT
} ui_factory_reset_item_t;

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
  int16_t start_c_x10;
  uint16_t elapsed_ds;
} ui_graph_key_t;

typedef struct
{
  char last_button[8];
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
  uint8_t home_item;
  uint8_t builtin_item;
  uint8_t custom_slot;
  uint8_t custom_item;
  uint8_t editor_field;
  uint16_t editor_before;
  uint8_t run_item;
  uint8_t profile_item;
  bool profile_pause_visible;
  ui_graph_key_t graph;
  uint8_t service_item;
  uint8_t factory_reset_item;
  uint8_t service_mode;
  uint8_t graph_view_actual;
  uint8_t force_full_redraw;
  uint8_t combo_armed;
  uint32_t combo_start_ms;
  uint32_t ok_press_ms;
  bool ok_navigation_overlap;
  bool ok_heat_blocked;
  bool redraw_pending;
} ui_state_t;

#define UI_LCD_UPDATE_MS 250U
#define UI_DEBOUNCE_MS   20U
#define UI_RESUME_GUARD_MS 1000U /* A repeated press on PAUSE must not resume. */
#define UI_START_GUARD_MS 400U   /* A double tap must not start heat; a quick select, then start, must. */
#define UI_SERVICE_HOLD_MS 1200U
#define UI_REPEAT_START_MS 500U
#define UI_REPEAT_RATE_MS  100U
#define UI_BAKE_REPEAT_MINUTES 10
#define BUZZER_SHORT_MS 70U
#define BUZZER_FINISHED_MS 300U
#define BUZZER_GAP_MS 90U

#define UI_GRAPH_POST_TOP_Y      8U
#define UI_GRAPH_PREVIEW_TOP_Y   8U
#define UI_GRAPH_PREVIEW_BOTTOM_Y 47U
#ifdef FREEZE_CHECK
#define UI_GRAPH_BOTTOM_Y       47U
#else
#define UI_GRAPH_BOTTOM_Y       63U
#endif
#define UI_GRAPH_MIN_C_X10       0
#define UI_GRAPH_DEFAULT_MAX_C_X10 3500
#define UI_GRAPH_MIN_MAX_C_X10 1000
#define UI_GRAPH_MAX_C_X10    3500
#define UI_GRAPH_FIXED_MIN_MS 60000U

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

#define LCD_CONTROLLER_A    0x01U
#define LCD_CONTROLLER_B    0x02U
#define LCD_CONTROLLER_BOTH (LCD_CONTROLLER_A | LCD_CONTROLLER_B)

static ui_state_t g_ui;

static bool ButtonPressed(GPIO_TypeDef *port, uint16_t pin);
static bool ButtonUpdate(button_debounce_t *btn, bool sample_pressed, uint32_t now_ms);
static bool ButtonRepeat(button_debounce_t *btn, uint32_t now_ms);
static void SafeCopy3(char *dst, const char *src);

static uint8_t buzzer_count;
static uint16_t buzzer_on_ms;
static uint32_t buzzer_start;
static stop_cause_t displayed_stop;
static bool stop_ready;
static uint32_t stop_beep_ms;

static void Buzzer_Play(uint8_t count, uint16_t on_ms)
{
  buzzer_count = count;
  buzzer_on_ms = on_ms;
  buzzer_start = HAL_GetTick();
  board_buzzer_set(count != 0U);
}

static void Buzzer_BeepCount(uint8_t count)
{
  if (buzzer_count == 0U || buzzer_on_ms == BUZZER_SHORT_MS)
    Buzzer_Play(count, BUZZER_SHORT_MS);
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
  uint32_t elapsed = now_ms - buzzer_start;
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
static void LCD_WriteByteAt(uint8_t x, uint8_t page, uint8_t data);
static void LCD_BufferClear(uint8_t buffer[8][128]);
static uint8_t Font5x7_GetColumn(char c, uint8_t col);
static void LCD_BufferWriteChar(uint8_t buffer[8][128], uint8_t x, uint8_t page, char c);
static void LCD_BufferWriteString(uint8_t buffer[8][128], uint8_t x, uint8_t page, const char *s);
static void LCD_BufferWriteStringClipped(uint8_t buffer[8][128], uint8_t x, uint8_t page, const char *s);
static void LCD_BufferInvertPage(uint8_t buffer[8][128], uint8_t page);
static void LCD_BufferSetPixel(uint8_t buffer[8][128], uint8_t x, uint8_t y);
static void LCD_BufferDrawLine(uint8_t buffer[8][128], uint8_t x0, uint8_t y0, uint8_t x1, uint8_t y1);
static void LCD_FlushFull(void);
static void UI_DrawProfileGraph(uint8_t y_top, uint8_t y_bottom, uint32_t total_ms, int16_t start_c_x10);
static void UI_DrawActualGraph(uint8_t y_top, uint8_t y_bottom);
static int UI_WholeDisplayTemp(int16_t c_x10, bool fahrenheit);
static void LCD_FlushDiff(void);

static void FormatProbeTempLine(char *dst, const char *label, int16_t temp_x10, uint8_t units_f);
static void FormatProbeFaultLine(char *dst, const char *label);
static void FormatDiagTripleLine(char *dst, char prefix, uint16_t a, uint16_t b, uint16_t c);
static void FormatDiagTempDualLine(char *dst, char left_prefix, int16_t left_x10, char right_prefix, int16_t right_x10, uint8_t units_f);
static void FormatDiagCjOvenFaultLine(char *dst, const app_status_t *status);
static void FormatDiagStatusLine(char *dst, const app_status_t *status);
static void FormatStorageStatusLine(char *dst);
static void FormatValueLine(char *dst, const char *label, int16_t value_x10, uint8_t units_f);
static void FormatSimpleStateLine(char *dst, const char *label, const char *value);
static void FormatGainLine(char *dst, const char *label, int32_t gain_x1000);
static void FormatHeaderLine(char *dst, const char *title, const app_status_t *status);
static void FormatHomeLine(char *dst, const char *label, uint8_t selected);
static void FormatActionLine(char *dst, const char *label, uint8_t selected);
static void FormatTempOnlyLine(char *dst, const app_status_t *status);
static void FormatManualPvTargetLine(char *dst, const app_status_t *status);
static const char *UI_GetBuiltinItemLabel(uint8_t item);
static const char *UI_GetServiceItemLabel(uint8_t item);
static uint8_t UI_GetServiceItemStartPage(uint8_t item);
static uint8_t UI_GetServicePageGroup(uint8_t page);
static uint8_t UI_GetFirstServiceSubPage(uint8_t group);
static uint8_t UI_GetLastServiceSubPage(uint8_t group);
static uint8_t UI_FindNextServicePage(uint8_t current_page);
static uint8_t UI_FindPrevServicePage(uint8_t current_page);
static void UI_Render(void);
static void UI_RequestRedraw(bool changed_action);
static bool UI_IsServicePage(ui_page_t page);
static void UI_SetServiceMode(bool enabled);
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
    return true;
  }

  return false;
}

static void SafeCopy3(char *dst, const char *src)
{
  uint32_t i;
  for (i = 0U; i < 3U && src[i] != '\0'; i++)
  {
    dst[i] = src[i];
  }
  for (; i < 3U; i++)
  {
    dst[i] = ' ';
  }
  dst[3] = '\0';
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

static void LCD_WriteByteAt(uint8_t x, uint8_t page, uint8_t data)
{
  uint8_t controller = (x < 64U) ? LCD_CONTROLLER_A : LCD_CONTROLLER_B;
  uint8_t local_x = (x < 64U) ? x : (uint8_t)(x - 64U);
  LCD_Command((uint8_t)(0xB8U | (page & 0x07U)), controller);
  LCD_Command((uint8_t)(0x40U | (local_x & 0x3FU)), controller);
  LCD_Data(data, controller);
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
    case ':': return (col == 1U || col == 3U) ? 0x24U : 0x00U;
    case '/': return (uint8_t[]){0x20,0x10,0x08,0x04,0x02}[col];
    case '-': return (col == 2U) ? 0x08U : 0x00U;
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

static void LCD_BufferWriteStringClipped(uint8_t buffer[8][128], uint8_t x, uint8_t page, const char *s)
{
  uint8_t len = 0U;
  uint8_t width;

  while (s[len] != '\0')
  {
    len++;
  }

  width = (uint8_t)(len * 6U);
  if ((width != 0U) && (x > (uint8_t)(128U - width)))
  {
    x = (uint8_t)(128U - width);
  }

  LCD_BufferWriteString(buffer, x, page, s);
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

static uint32_t UI_PostRunGraphTotalMs(uint32_t total_ms)
{
  uint8_t extra_pct = settings_get_graph_time_scale_extra_percent();

  if (total_ms == 0U)
  {
    total_ms = UI_GRAPH_FIXED_MIN_MS;
  }

  total_ms = (total_ms * (uint32_t)(100U + extra_pct)) / 100U;

  if (total_ms < UI_GRAPH_FIXED_MIN_MS)
  {
    total_ms = UI_GRAPH_FIXED_MIN_MS;
  }

  return total_ms;
}

static void UI_DrawProfileGraph(uint8_t y_top, uint8_t y_bottom, uint32_t total_ms, int16_t start_c_x10)
{
  const profile_t *profile = profiles_get_profile();
  int16_t min_c_x10;
  int16_t max_c_x10;
  uint8_t x;
  uint8_t last_x = 0U;
  uint8_t last_y = 0U;
  uint8_t have_last = 0U;

  if (total_ms == 0U)
  {
    total_ms = profiles_get_total_duration_ms(profile);
  }
  if (total_ms == 0U)
  {
    total_ms = 1U;
  }

  UI_GetGraphScale(profile, start_c_x10, &min_c_x10, &max_c_x10);

  for (x = 0U; x < 128U; x++)
  {
    uint32_t elapsed_ms = ((uint32_t)x * total_ms) / 127U;
    int16_t target_c_x10 = profiles_get_curve_target_c_x10(profile, elapsed_ms, start_c_x10);
    uint8_t y = UI_GraphY(target_c_x10, min_c_x10, max_c_x10, y_top, y_bottom);

    if (have_last != 0U)
    {
      LCD_BufferDrawLine(g_ui.lcd_back, last_x, last_y, x, y);
    }
    last_x = x;
    last_y = y;
    have_last = 1U;
  }

  if (profile->kind != PROFILE_STEPS)
    return;

  /* Profile preview labels: mark the end of each profile step using the
   * same short left-facing reference tick as the completed ACTUAL graph.
   * The marker is offset a couple pixels away from the plotted curve so the
   * profile line and marker line do not merge visually.
   */
  {
    uint8_t step;
    uint32_t elapsed_ms = 0U;
    uint8_t step_count = profiles_segment_count(profile);

    for (step = 0U; step < step_count; step++)
    {
      char label[6];
      uint8_t marker_x;
      uint8_t marker_y;
      uint8_t label_page;
      uint8_t y;

      profile_step_t segment = profiles_segment(profile, step);
      elapsed_ms += segment.duration_ms;
      marker_x = (elapsed_ms >= total_ms) ? 127U : (uint8_t)((elapsed_ms * 127U) / total_ms);
      y = UI_GraphY(segment.target_c_x10, min_c_x10, max_c_x10, y_top, y_bottom);
      x = (marker_x > 15U) ? (uint8_t)(marker_x - 15U) : 0U;

      (void)snprintf(label, sizeof(label), "%d", (int)(segment.target_c_x10 / 10));

      if (step == (uint8_t)(step_count - 1U))
      {
        marker_y = (y <= (uint8_t)(y_bottom - 2U)) ? (uint8_t)(y + 2U) : y;
        label_page = (uint8_t)((marker_y >> 3U) + 1U);
        if (label_page > (y_bottom >> 3U))
          label_page = y_bottom >> 3U;
      }
      else
      {
        marker_y = (y >= (uint8_t)(y_top + 2U)) ? (uint8_t)(y - 2U) : y;
        label_page = (uint8_t)(marker_y >> 3U);
      }

      LCD_BufferDrawLine(g_ui.lcd_back, x, marker_y, marker_x, marker_y);
      LCD_BufferWriteStringClipped(g_ui.lcd_back, x, label_page, label);
    }
  }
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
  LCD_Small(0U, 58U, fahrenheit ? "F" : "C", false);

  for (uint32_t ms = 0U; ms <= total_ms; ms += step_ms)
  {
    uint8_t x = UI_PlotX(ms, total_ms);
    snprintf(tiny, sizeof tiny, "%u", (unsigned)(ms / 60000U));
    int left = x - LCD_SmallWidth(tiny) / 2;
    int limit = (int)UI_PLOT_RIGHT + 1 - LCD_SmallWidth(tiny);
    if (left > limit)
      left = limit;
    LCD_BufferSetPixel(g_ui.lcd_back, x, UI_AXIS_Y + 1U);
    LCD_Small((uint8_t)left, 58U, tiny, false);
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
    LCD_BufferSetPixel(g_ui.lcd_back, UI_AXIS_X - 1U, y);
    for (uint32_t ms = step_ms; ms <= total_ms; ms += step_ms)
      LCD_BufferSetPixel(g_ui.lcd_back, UI_PlotX(ms, total_ms), y);
  }
}

static void UI_DrawLiveGraph(const app_run_trace_t *trace, bool fahrenheit)
{
  const profile_t *profile = profiles_get_profile();
  int16_t start = profiles_get_status()->start_c_x10;
  int16_t min_c_x10, max_c_x10;
  UI_GetGraphScale(profile, start, &min_c_x10, &max_c_x10);
  if (trace->peak_c_x10 > max_c_x10)
    max_c_x10 = trace->peak_c_x10;

  uint32_t now = trace->live_latest.elapsed_ds * 100U;
  uint32_t remaining = trace->nominal_duration_ms - trace->live_profile_ms;
  uint32_t total = now + remaining;
  if (total == 0U)
    total = 1U;
  UI_DrawGraphFrame(min_c_x10, max_c_x10, total, fahrenheit);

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

  /* Start the forecast at the nominal curve's current position. A rising
   * look-ahead aim and the nominal curve can differ at this boundary. */
  if (remaining != 0U)
  {
    last_aim_y = UI_PlotY(profiles_get_curve_target_c_x10(profile, trace->live_profile_ms, start),
                         min_c_x10, max_c_x10);
    uint32_t end_ms = 0U;
    uint8_t segments = profiles_segment_count(profile);
    for (uint8_t i = 0; i < segments; ++i)
    {
      profile_step_t segment = profiles_segment(profile, i);
      end_ms += segment.duration_ms;
      if (end_ms <= trace->live_profile_ms)
        continue;
      uint8_t x = UI_PlotX(now + end_ms - trace->live_profile_ms, total);
      uint8_t y = UI_PlotY(segment.target_c_x10, min_c_x10, max_c_x10);
      UI_LivePlotLine(last_x, last_aim_y, x, y, true);
      last_x = x;
      last_aim_y = y;
    }
  }
}

static void UI_DrawActualGraph(uint8_t y_top, uint8_t y_bottom)
{
  const profile_t *profile = profiles_get_profile();
  const app_run_trace_t *trace = app_get_run_trace();
  int16_t min_c_x10;
  int16_t max_c_x10;
  uint32_t total_ms = UI_PostRunGraphTotalMs(trace->nominal_duration_ms);
  if (total_ms < trace->total_elapsed_ms)
    total_ms = trace->total_elapsed_ms;
  uint8_t last_x = 0U;
  uint8_t last_y = 0U;
  uint8_t have_last = 0U;

  UI_GetGraphScale(profile, profiles_get_status()->start_c_x10, &min_c_x10, &max_c_x10);

  for (uint16_t i = 0U; i <= trace->live_count; ++i)
  {
    const app_live_sample_t *sample = i < trace->live_count ? &trace->live[i] : &trace->live_latest;
    if (sample->measured_c_x10 == INT16_MIN)
    {
      have_last = 0U;
      continue;
    }
    uint32_t elapsed_ms = i < trace->live_count ? sample->elapsed_ds * 100U : trace->total_elapsed_ms;
    uint8_t x = (uint8_t)((elapsed_ms * 127U) / total_ms);
    uint8_t y = UI_GraphY(sample->measured_c_x10, min_c_x10, max_c_x10, y_top, y_bottom);

    if (have_last != 0U)
    {
      LCD_BufferDrawLine(g_ui.lcd_back, last_x, last_y, x, y);
    }
    else
    {
      LCD_BufferSetPixel(g_ui.lcd_back, x, y);
    }

    last_x = x;
    last_y = y;
    have_last = 1U;
  }

  {
    uint8_t step;

    /* Mark each target-crossing on the ACTUAL graph with a short horizontal
     * tick that extends 15 pixels left from the exact hit point. The tick's
     * right end is the measured target-hit point. Labels are left-justified
     * at the tick start; only the final setpoint label is placed below.
     */
    for (step = 0U; step < PROFILE_MAX_STEPS; step++)
    {
      if (trace->target_hit_valid[step] != 0U)
      {
        char label[6];
        uint32_t elapsed_ms = trace->target_hit_elapsed_ms[step];
        uint8_t x = (elapsed_ms >= total_ms) ? 127U : (uint8_t)((elapsed_ms * 127U) / total_ms);
        uint8_t y = UI_GraphY(trace->target_hit_c_x10[step], min_c_x10, max_c_x10, y_top, y_bottom);
        uint8_t x0 = (x > 15U) ? (uint8_t)(x - 15U) : 0U;
        uint8_t page;
        uint8_t marker_y = y;

        (void)snprintf(label, sizeof(label), "%d", (int)(trace->target_hit_c_x10[step] / 10));

        if (step == profiles_segment_count(profile) - 1U)
        {
          marker_y = (y <= (uint8_t)(y_bottom - 2U)) ? (uint8_t)(y + 2U) : y;
          page = (uint8_t)((marker_y >> 3U) + 1U);
          if (page > 7U)
          {
            page = 7U;
          }
        }
        else
        {
          marker_y = (y >= (uint8_t)(y_top + 2U)) ? (uint8_t)(y - 2U) : y;

          /* Use the row above the tick when it fits below the header. */
          page = marker_y >= 16U ? (uint8_t)((marker_y >> 3U) - 1U) : 2U;
        }

        LCD_BufferDrawLine(g_ui.lcd_back, x0, marker_y, x, marker_y);
        LCD_BufferWriteStringClipped(g_ui.lcd_back, x0, page, label);
      }
    }
  }
}

#ifdef FREEZE_CHECK
static void LCD_DrawFreezeCheck(void)
{
  /* Leave columns 0 through 53 free for the longest save message, and a graph screen's side column free. */
  LCD_BufferWriteString(g_ui.lcd_back, g_ui.page == UI_PAGE_PROFILE_STATUS ? 36U : 56U, 7U, "FREEZE CHECK");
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

static void LCD_FlushFull(void)
{
  uint8_t page;
  uint8_t x;
#ifdef FREEZE_CHECK
  LCD_DrawFreezeCheck();
#endif
  for (page = 0U; page < 8U; page++)
  {
    for (x = 0U; x < 128U; x++)
    {
      LCD_WriteByteAt(x, page, g_ui.lcd_back[page][x]);
      g_ui.lcd_front[page][x] = g_ui.lcd_back[page][x];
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

static void FormatProbeTempLine(char *dst, const char *label, int16_t temp_x10, uint8_t units_f)
{
  uint16_t absv;
  uint16_t whole;
  uint8_t idx = 0U;

  dst[idx++] = label[0];
  dst[idx++] = ' ';

  if (temp_x10 < 0)
  {
    dst[idx++] = '-';
    absv = (uint16_t)(-temp_x10);
  }
  else
  {
    absv = (uint16_t)temp_x10;
  }

  whole = absv / 10U;
  if (whole >= 100U)
  {
    dst[idx++] = (char)('0' + (whole / 100U) % 10U);
  }
  if (whole >= 10U)
  {
    dst[idx++] = (char)('0' + (whole / 10U) % 10U);
  }
  dst[idx++] = (char)('0' + (whole % 10U));
  dst[idx++] = units_f ? 'F' : 'C';
  dst[idx] = '\0';
}


static void FormatProbeFaultLine(char *dst, const char *label)
{
  dst[0] = label[0];
  dst[1] = ' ';
  dst[2] = 'F';
  dst[3] = 'A';
  dst[4] = 'U';
  dst[5] = 'L';
  dst[6] = 'T';
  dst[7] = '\0';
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

static void FormatDiagCjOvenFaultLine(char *dst, const app_status_t *status)
{
  char fault_buf[8];
  char temp_buf[20];
  int16_t cj_x10 = status->temps.cj_display_x10;
  int16_t cj_abs = (cj_x10 < 0) ? (int16_t)(-cj_x10) : cj_x10;
  uint8_t copy_len;

  FormatDiagStatusLine(fault_buf, status);

  if (status->temps.oven_avg_valid != 0U)
  {
    int16_t oven_x10 = status->temps.oven_avg_display_x10;
    int16_t oven_abs = (oven_x10 < 0) ? (int16_t)(-oven_x10) : oven_x10;
    (void)snprintf(temp_buf, sizeof(temp_buf), "C%d.%1d O%d.%1d",
                   (int)(cj_x10 / 10),
                   (int)(cj_abs % 10),
                   (int)(oven_x10 / 10),
                   (int)(oven_abs % 10));
  }
  else
  {
    (void)snprintf(temp_buf, sizeof(temp_buf), "C%d.%1d O---.-",
                   (int)(cj_x10 / 10),
                   (int)(cj_abs % 10));
  }

  copy_len = (uint8_t)strlen(temp_buf);
  if (copy_len > 12U)
  {
    copy_len = 12U;
  }

  memcpy(dst, temp_buf, copy_len);
  dst[copy_len++] = ' ';

  {
    uint8_t fault_len = (uint8_t)strlen(fault_buf);
    if (fault_len > (uint8_t)(19U - copy_len))
    {
      fault_len = (uint8_t)(19U - copy_len);
    }
    memcpy(&dst[copy_len], fault_buf, fault_len);
    copy_len = (uint8_t)(copy_len + fault_len);
  }

  dst[copy_len] = ' ';
}

static void FormatDiagStatusLine(char *dst, const app_status_t *status)
{
  uint8_t pos = 0U;

  if (status->fault_bits == 0U)
  {
    dst[pos++] = 'O';
    dst[pos++] = 'K';
  }
  else
  {
    if ((status->fault_bits & FAULT_LEFT_SENSOR) != 0U) { dst[pos++] = 'L'; }
    if ((status->fault_bits & FAULT_RIGHT_SENSOR) != 0U) { dst[pos++] = 'R'; }
    if ((status->fault_bits & FAULT_CJ_SENSOR) != 0U) { dst[pos++] = 'C'; }
    if ((status->fault_bits & FAULT_OVERTEMP) != 0U) { dst[pos++] = 'O'; }
    if ((status->fault_bits & FAULT_NO_TEMP_RISE) != 0U) { dst[pos++] = 'N'; }
    if ((status->fault_bits & FAULT_STORAGE_INVALID) != 0U) { dst[pos++] = 'S'; }
  }

  dst[pos] = '\0';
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

static void FormatValueLine(char *dst, const char *label, int16_t value_x10, uint8_t units_f)
{
  uint16_t absv;
  uint16_t whole;
  uint16_t frac;

  if (value_x10 < 0)
  {
    absv = (uint16_t)(-value_x10);
    (void)snprintf(dst, 20U, "%s -%u.%u%c", label,
                   (unsigned int)(absv / 10U),
                   (unsigned int)(absv % 10U),
                   units_f ? 'F' : 'C');
  }
  else
  {
    whole = (uint16_t)value_x10 / 10U;
    frac = (uint16_t)value_x10 % 10U;
    (void)snprintf(dst, 20U, "%s %u.%u%c", label,
                   (unsigned int)whole,
                   (unsigned int)frac,
                   units_f ? 'F' : 'C');
  }
}

static void FormatSimpleStateLine(char *dst, const char *label, const char *value)
{
  (void)snprintf(dst, 20U, "%s %s", label, value);
}

static void FormatGainLine(char *dst, const char *label, int32_t gain_x1000)
{
  uint32_t abs_gain;
  uint32_t whole;
  uint32_t frac;

  if (gain_x1000 < 0)
  {
    abs_gain = (uint32_t)(-gain_x1000);
    whole = abs_gain / 1000U;
    frac = abs_gain % 1000U;
    (void)snprintf(dst, 20U, "%s -%lu.%03lu", label,
                   (unsigned long)whole,
                   (unsigned long)frac);
  }
  else
  {
    whole = (uint32_t)gain_x1000 / 1000U;
    frac = (uint32_t)gain_x1000 % 1000U;
    (void)snprintf(dst, 20U, "%s %lu.%03lu", label,
                   (unsigned long)whole,
                   (unsigned long)frac);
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
  g_ui.page = (uint8_t)UI_PAGE_HOME;
  g_ui.graph.page = UI_PAGE_COUNT;
  uint8_t id = settings_get_last_profile_id();
  if (profiles_select_id(id))
  {
    g_ui.home_item = UI_HOME_CUSTOM;
    g_ui.custom_slot = id - PROFILE_BUILTIN_COUNT;
    g_ui.builtin_item = PROFILE_BUILTIN_SAC305;
  }
  else
  {
    g_ui.home_item = UI_HOME_BUILTIN;
    g_ui.builtin_item = id;
  }
  g_ui.custom_item = (uint8_t)UI_CUSTOM_RUN;
  g_ui.run_item = (uint8_t)UI_RUN_ITEM_TARGET;
  g_ui.profile_item = (uint8_t)UI_PROFILE_ITEM_START;
  SafeCopy3(g_ui.last_button, "---");
  LCD_Init();
  board_buzzer_init();
  buzzer_count = 0U;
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

static void FormatProfilePvTargetLine(char *dst, const app_status_t *status)
{
  uint16_t pv_abs = (status->profile_current_display_x10 < 0) ? 0U : (uint16_t)status->profile_current_display_x10;
  uint16_t tv_abs = (status->profile_target_display_x10 < 0) ? 0U : (uint16_t)status->profile_target_display_x10;

  snprintf(dst, 20U, "PV%u.%u%c TV%u.%u%c",
           (unsigned int)(pv_abs / 10U),
           (unsigned int)(pv_abs % 10U),
           status->display_units_f ? 'F' : 'C',
           (unsigned int)(tv_abs / 10U),
           (unsigned int)(tv_abs % 10U),
           status->display_units_f ? 'F' : 'C');
}


static void FormatManualPvTargetLine(char *dst, const app_status_t *status)
{
  uint16_t pv_abs = (status->control_temp_display_x10 < 0) ? 0U : (uint16_t)status->control_temp_display_x10;
  uint16_t tg_abs = (status->control_target_display_x10 < 0) ? 0U : (uint16_t)status->control_target_display_x10;

  (void)snprintf(dst, 20U, "PV%u.%u%c TG%u.%u%c",
                 (unsigned int)(pv_abs / 10U),
                 (unsigned int)(pv_abs % 10U),
                 status->display_units_f ? 'F' : 'C',
                 (unsigned int)(tg_abs / 10U),
                 (unsigned int)(tg_abs % 10U),
                 status->display_units_f ? 'F' : 'C');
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

static void UI_DrawEditor(void)
{
  const profile_t *profile = profiles_get_profile();
  bool curve = profile->kind == PROFILE_CURVE;
  uint8_t point = profiles_get_edit_step();
  uint32_t total_ms = profiles_get_total_duration_ms(profile);
  uint32_t elapsed_ms = 0U;
  uint8_t x = 2U;
  uint8_t y = UI_GraphY(curve ? profile->values[0] * 10U : PROFILE_AMBIENT_C_X10,
                        0, 2600, 2U, 45U);
  uint8_t marker_x = x;
  uint8_t marker_y = y;

  for (uint8_t i = 0; i < profiles_segment_count(profile); ++i)
  {
    profile_step_t step = profiles_segment(profile, i);
    elapsed_ms += step.duration_ms;
    uint8_t next_x = 2U + elapsed_ms * 123U / total_ms;
    uint8_t next_y = UI_GraphY(step.target_c_x10, 0, 2600, 2U, 45U);
    LCD_BufferDrawLine(g_ui.lcd_back, x, y, next_x, next_y);
    x = next_x;
    y = next_y;
    if (point == i + (curve ? 1U : 0U))
    {
      marker_x = x;
      marker_y = y;
    }
  }

  for (int dy = -2; dy <= 2; ++dy)
    for (int dx = -2; dx <= 2; ++dx)
      LCD_BufferSetPixel(g_ui.lcd_back, marker_x + dx, marker_y + dy);

  char line[20];
  const char *label = line;
  switch (g_ui.editor_field)
  {
    case UI_EDITOR_POINT:
      snprintf(line, sizeof line, "POINT %u/%u", (unsigned)(point + !curve),
               (unsigned)(profile->count - curve));
      break;
    case UI_EDITOR_TEMP:
    {
      uint16_t temp = UI_EditorValue() * (curve ? 10U : 1U);
      bool fahrenheit = settings_get()->display_units_f;
      if (fahrenheit)
        temp = temps_c_to_f_x10(temp);
      snprintf(line, sizeof line, "TEMP %u.%u%c", temp / 10U, temp % 10U, fahrenheit ? 'F' : 'C');
      break;
    }
    case UI_EDITOR_TIME:
      snprintf(line, sizeof line, "TIME %uS", (unsigned)UI_EditorValue());
      break;
    case UI_EDITOR_ADD:
      label = profile->count == PROFILE_MAX_STEPS ? "ADD (MAX 8)" : "ADD";
      break;
    case UI_EDITOR_DELETE:
      label = profile->count == 1U ? "DELETE (MIN 1)" : "DELETE";
      break;
    default:
      label = "BACK";
      break;
  }
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, label);
  if (g_ui.edit_mode == UI_EDIT_PROFILE)
    LCD_BufferInvertPage(g_ui.lcd_back, 6U);
}

static void FormatHeaderLine(char *dst, const char *title, const app_status_t *status)
{
  char temp_part[10];
  int16_t disp_x10;
  int16_t whole;
  int16_t frac;

  if (status->temps.oven_avg_valid != 0U)
  {
    disp_x10 = status->temps.oven_avg_display_x10;
    whole = disp_x10 / 10;
    frac = disp_x10 % 10;
    if (frac < 0)
    {
      frac = (int16_t)(-frac);
    }
    (void)snprintf(temp_part, sizeof(temp_part), "%3d.%1d%c",
                   whole,
                   frac,
                   status->display_units_f ? 'F' : 'C');
  }
  else
  {
    (void)snprintf(temp_part, sizeof(temp_part), "FAULT");
  }

  (void)snprintf(dst, 20U, "%-11.11s%8.8s", title, temp_part);
}

static void FormatTempOnlyLine(char *dst, const app_status_t *status)
{
  char temp_part[10];
  int16_t disp_x10;
  int16_t whole;
  int16_t frac;

  if (status->temps.oven_avg_valid != 0U)
  {
    disp_x10 = status->temps.oven_avg_display_x10;
    whole = disp_x10 / 10;
    frac = disp_x10 % 10;

    if (frac < 0)
    {
      frac = (int16_t)(-frac);
    }

    (void)snprintf(temp_part, sizeof(temp_part), "%3d.%1d%c",
                   whole,
                   frac,
                   status->display_units_f ? 'F' : 'C');
  }
  else
  {
    (void)snprintf(temp_part, sizeof(temp_part), "FAULT");
  }

  (void)snprintf(dst, 20U, "%19.19s", temp_part);
}

static void FormatHomeLine(char *dst, const char *label, uint8_t selected)
{
  uint8_t i = 0U;
  (void)selected;

  dst[0] = ' ';
  dst[1] = ' ';

  while ((i < 17U) && (label[i] != '\0'))
  {
    dst[2U + i] = label[i];
    i++;
  }

  while (i < 17U)
  {
    dst[2U + i] = ' ';
    i++;
  }

  dst[19] = '\0';
}

static void FormatActionLine(char *dst, const char *label, uint8_t selected)
{
  (void)snprintf(dst, 20U, "%c %-16.16s", selected ? '>' : ' ', label);
}

static const char *UI_GetBuiltinItemLabel(uint8_t item)
{
  switch ((ui_builtin_item_t)item)
  {
    case UI_BUILTIN_SN63PB37: return "63/37 LEADED";
    case UI_BUILTIN_SN60PB40: return "60/40 LEADED";
    case UI_BUILTIN_SAC305:   return "SAC305 LF";
    case UI_BUILTIN_LOWTEMP:  return "LOWTEMP LF";
    case UI_BUILTIN_NC191AX50:return "NC191AX50";
    case UI_BUILTIN_BACK:
    default:                  return "BACK";
  }
}

static const char *UI_GetServiceItemLabel(uint8_t item)
{
  switch (item)
  {
    case UI_SERVICE_DIAG: return "DIAGNOSTICS";
    case UI_SERVICE_CAL: return "CALIBRATION";
    case UI_SERVICE_MANUAL: return "MANUAL OUT";
    case UI_SERVICE_SETTINGS: return "SETTINGS";
    case UI_SERVICE_RESET: return "FACTORY RESET";
    default: return "SERVICE";
  }
}

static uint8_t UI_GetServiceItemStartPage(uint8_t item)
{
  switch (item)
  {
    case UI_SERVICE_DIAG: return (uint8_t)UI_PAGE_DIAG;
    case UI_SERVICE_CAL: return (uint8_t)UI_PAGE_CALIB;
    case UI_SERVICE_MANUAL: return (uint8_t)UI_PAGE_CONTROL;
    case UI_SERVICE_SETTINGS: return (uint8_t)UI_PAGE_TARGET;
    case UI_SERVICE_RESET: return (uint8_t)UI_PAGE_FACTORY_RESET;
    default: return (uint8_t)UI_PAGE_SERVICE;
  }
}

static uint8_t UI_GetServicePageGroup(uint8_t page)
{
  switch ((ui_page_t)page)
  {
    case UI_PAGE_SERVICE:
    case UI_PAGE_DIAG:
      return UI_SERVICE_DIAG;
    case UI_PAGE_CALIB:
    case UI_PAGE_CAL_LEFT_OFFSET:
    case UI_PAGE_CAL_LEFT_GAIN:
    case UI_PAGE_CAL_RIGHT_OFFSET:
    case UI_PAGE_CAL_RIGHT_GAIN:
      return UI_SERVICE_CAL;
    case UI_PAGE_CONTROL:
    case UI_PAGE_FAN:
      return UI_SERVICE_MANUAL;
    case UI_PAGE_TARGET:
    case UI_PAGE_DEADBAND:
    case UI_PAGE_COOL_MARGIN:
    case UI_PAGE_UNITS:
    case UI_PAGE_FAN_DUTY:
    case UI_PAGE_CASE_FAN:
    case UI_PAGE_GRAPH_TEMP_SCALE:
    case UI_PAGE_GRAPH_TIME_SCALE:
      return UI_SERVICE_SETTINGS;
    case UI_PAGE_FACTORY_RESET:
      return UI_SERVICE_RESET;
    default:
      return UI_SERVICE_COUNT;
  }
}

static uint8_t UI_GetFirstServiceSubPage(uint8_t group)
{
  switch (group)
  {
    case UI_SERVICE_DIAG:     return (uint8_t)UI_PAGE_DIAG;
    case UI_SERVICE_CAL:      return (uint8_t)UI_PAGE_CALIB;
    case UI_SERVICE_MANUAL:   return (uint8_t)UI_PAGE_CONTROL;
    case UI_SERVICE_SETTINGS: return (uint8_t)UI_PAGE_TARGET;
    case UI_SERVICE_RESET:    return (uint8_t)UI_PAGE_FACTORY_RESET;
    default:                  return (uint8_t)UI_PAGE_SERVICE;
  }
}

static uint8_t UI_GetLastServiceSubPage(uint8_t group)
{
  switch (group)
  {
    case UI_SERVICE_DIAG:     return (uint8_t)UI_PAGE_DIAG;
    case UI_SERVICE_CAL:      return (uint8_t)UI_PAGE_CAL_RIGHT_GAIN;
    case UI_SERVICE_MANUAL:   return (uint8_t)UI_PAGE_FAN;
    case UI_SERVICE_SETTINGS: return (uint8_t)UI_PAGE_GRAPH_TIME_SCALE;
    case UI_SERVICE_RESET:    return (uint8_t)UI_PAGE_FACTORY_RESET;
    default:                  return (uint8_t)UI_PAGE_SERVICE;
  }
}

static uint8_t UI_FindNextServicePage(uint8_t current_page)
{
  uint8_t group = UI_GetServicePageGroup(current_page);
  uint8_t last;

  if (current_page == (uint8_t)UI_PAGE_SERVICE)
  {
    return UI_GetServiceItemStartPage(g_ui.service_item);
  }

  if (group >= UI_SERVICE_COUNT)
  {
    return (uint8_t)UI_PAGE_SERVICE;
  }

  last = UI_GetLastServiceSubPage(group);
  if (current_page >= last)
  {
    return (uint8_t)UI_PAGE_SERVICE;
  }

  return (uint8_t)(current_page + 1U);
}

static uint8_t UI_FindPrevServicePage(uint8_t current_page)
{
  uint8_t group = UI_GetServicePageGroup(current_page);
  uint8_t first;

  if (current_page == (uint8_t)UI_PAGE_SERVICE)
  {
    return UI_GetServiceItemStartPage(g_ui.service_item);
  }

  if (group >= UI_SERVICE_COUNT)
  {
    return (uint8_t)UI_PAGE_SERVICE;
  }

  first = UI_GetFirstServiceSubPage(group);
  if (current_page <= first)
  {
    return (uint8_t)UI_PAGE_SERVICE;
  }

  return (uint8_t)(current_page - 1U);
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
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, run_stop ? sides[stop->side] : "");
  LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, stop->ready ? "PRESS OK" : "CAUSE STILL PRESENT");
  LCD_FlushDiff();
}

/* True when lcd_back already holds this graph. Otherwise its area is cleared for drawing. */
static bool UI_KeepGraph(const ui_graph_key_t *key)
{
  const ui_graph_key_t *drawn = &g_ui.graph;
  if (drawn->page == key->page && drawn->units_f == key->units_f && drawn->temp_scale == key->temp_scale &&
      drawn->id == key->id && drawn->start_c_x10 == key->start_c_x10 && drawn->elapsed_ds == key->elapsed_ds)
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

static void UI_DrawRunPage(const app_status_t *status)
{
  const app_run_trace_t *trace = app_get_run_trace();
  bool fahrenheit = status->display_units_f;

  const ui_graph_key_t key = {
    .page = UI_PAGE_PROFILE_STATUS,
    .units_f = fahrenheit,
    .temp_scale = settings_get_graph_temp_scale_extra_percent(),
    .elapsed_ds = trace->live_latest.elapsed_ds,
  };
  if (!UI_KeepGraph(&key))
    UI_DrawLiveGraph(trace, fahrenheit);

  if (status->profile_paused)
    LCD_BufferWriteName(0U, 0U, "PAUSED");
  else if (profiles_get_status()->preheating)
    LCD_BufferWriteName(0U, 0U, "PREHEAT");
  else
    LCD_BufferWriteName(0U, 0U, profiles_get_profile()->name);

  char tiny[12];
  LCD_Small(UI_SIDE_X, 1U, fahrenheit ? "SET F" : "SET C", false);
  UI_SideValue(1U, true, UI_WholeDisplayTemp(trace->live_latest.aim_c_x10, fahrenheit));
  LCD_Small(UI_SIDE_X, 17U, fahrenheit ? "ACT F" : "ACT C", false);
  bool measured = trace->live_latest.measured_c_x10 != INT16_MIN;
  UI_SideValue(3U, measured,
               measured ? UI_WholeDisplayTemp(trace->live_latest.measured_c_x10, fahrenheit) : 0);
  uint32_t seconds = (trace->nominal_duration_ms - trace->live_profile_ms + 999U) / 1000U;
  if (seconds > 5999U)
    seconds = 5999U; /* 99:59 fills the column; the longest profile is 80 minutes. */
  snprintf(tiny, sizeof tiny, "%u:%02u", (unsigned)(seconds / 60U), (unsigned)(seconds % 60U));
  LCD_Small((uint8_t)(UI_SIDE_X + (UI_SIDE_WIDTH - LCD_SmallWidth(tiny)) / 2U), 33U, tiny, false);

  g_ui.profile_pause_visible = status->profile_paused || profiles_can_pause(HAL_GetTick());
  if (!g_ui.profile_pause_visible)
    g_ui.profile_item = UI_PROFILE_ITEM_BACK;
  else if (status->profile_paused)
    UI_DrawBox(40U, 13U, g_ui.profile_item == UI_PROFILE_ITEM_START, "RE-", "SUME");
  else
    UI_DrawBox(40U, 13U, g_ui.profile_item == UI_PROFILE_ITEM_START, "PAUSE", NULL);
  UI_DrawBox(55U, 9U, g_ui.profile_item == UI_PROFILE_ITEM_BACK, "ABORT", NULL);
}

static void UI_Render(void)
{
  g_ui.redraw_pending = false;
  char line[36];
  const app_status_t *status = app_get_status();
  const settings_data_t *settings = settings_get();

  if (g_ui.page == UI_PAGE_PROFILE_STATUS)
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
      FormatTempOnlyLine(line, status);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, line);
      FormatHomeLine(line, "BUILT-IN PROFILES", (g_ui.home_item == (uint8_t)UI_HOME_BUILTIN) ? 1U : 0U);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      if (g_ui.home_item == (uint8_t)UI_HOME_BUILTIN)
      {
        LCD_BufferInvertPage(g_ui.lcd_back, 2U);
      }
      FormatHomeLine(line, "CUSTOM PROFILE", (g_ui.home_item == (uint8_t)UI_HOME_CUSTOM) ? 1U : 0U);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      if (g_ui.home_item == (uint8_t)UI_HOME_CUSTOM)
      {
        LCD_BufferInvertPage(g_ui.lcd_back, 4U);
      }
      FormatHomeLine(line, "MANUAL TARGET", (g_ui.home_item == (uint8_t)UI_HOME_MANUAL) ? 1U : 0U);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, line);
      if (g_ui.home_item == (uint8_t)UI_HOME_MANUAL)
      {
        LCD_BufferInvertPage(g_ui.lcd_back, 6U);
      }
      break;

    case UI_PAGE_BUILTIN_MENU:
    case UI_PAGE_CUSTOM_LIST:
    {
      bool custom = g_ui.page == UI_PAGE_CUSTOM_LIST;
      uint8_t selected = custom ? g_ui.custom_slot : g_ui.builtin_item;
      uint8_t count = custom ? PROFILE_CUSTOM_SLOTS + 1U : UI_BUILTIN_COUNT;
      uint8_t window_start = selected < 2U ? 0U : selected - 1U;
      if (window_start > count - 3U)
        window_start = count - 3U;

      FormatHeaderLine(line, custom ? "CUSTOM" : "BUILT-IN", status);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, line);

      for (uint8_t row = 0U; row < 3U; row++)
      {
        uint8_t item = window_start + row;
        uint8_t page = 2U + row * 2U;
        if (custom && item < PROFILE_CUSTOM_SLOTS)
          LCD_BufferWriteName(12U, page, profiles_get_slot_name(item));
        else
          LCD_BufferWriteString(g_ui.lcd_back, 12U, page, custom ? "BACK" : UI_GetBuiltinItemLabel(item));
        if (selected == item)
          LCD_BufferInvertPage(g_ui.lcd_back, page);
      }
      break;
    }

    case UI_PAGE_CUSTOM_MENU:
      LCD_BufferWriteName(0U, 0U, profiles_get_profile()->name);
      FormatTempOnlyLine(line, status);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 1U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 12U, 2U, "RUN");
      if (g_ui.custom_item == UI_CUSTOM_RUN) LCD_BufferInvertPage(g_ui.lcd_back, 2U);
      LCD_BufferWriteString(g_ui.lcd_back, 12U, 4U, "EDIT");
      if (g_ui.custom_item == UI_CUSTOM_EDIT) LCD_BufferInvertPage(g_ui.lcd_back, 4U);
      LCD_BufferWriteString(g_ui.lcd_back, 12U, 6U, "BACK");
      if (g_ui.custom_item == UI_CUSTOM_BACK) LCD_BufferInvertPage(g_ui.lcd_back, 6U);
      break;

    case UI_PAGE_EDITOR:
      UI_DrawEditor();
      break;

    case UI_PAGE_SERVICE:
    {
      uint8_t first_item = 0U;
      uint8_t row_item;
      uint8_t row;

      if (g_ui.service_item >= 3U)
      {
        first_item = (uint8_t)(g_ui.service_item - 3U);
      }

      for (row = 0U; row < 4U; row++)
      {
        row_item = (uint8_t)(first_item + row);
        if (row_item < UI_SERVICE_COUNT)
        {
          LCD_BufferWriteString(g_ui.lcd_back, 12U, (uint8_t)(row * 2U), UI_GetServiceItemLabel(row_item));
          if (g_ui.service_item == row_item)
          {
            LCD_BufferInvertPage(g_ui.lcd_back, (uint8_t)(row * 2U));
          }
        }
      }
      break;
    }

    case UI_PAGE_FACTORY_RESET:
      FormatHeaderLine(line, "RESET", status);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, "RESTORE DEFAULTS?");
      FormatActionLine(line, "RESET ALL", (g_ui.factory_reset_item == (uint8_t)UI_FACTORY_RESET_ITEM_RESET) ? 1U : 0U);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      if (g_ui.factory_reset_item == (uint8_t)UI_FACTORY_RESET_ITEM_RESET) LCD_BufferInvertPage(g_ui.lcd_back, 4U);
      FormatActionLine(line, "BACK", (g_ui.factory_reset_item == (uint8_t)UI_FACTORY_RESET_ITEM_BACK) ? 1U : 0U);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, line);
      if (g_ui.factory_reset_item == (uint8_t)UI_FACTORY_RESET_ITEM_BACK) LCD_BufferInvertPage(g_ui.lcd_back, 6U);
      break;

    case UI_PAGE_RUN:
      FormatHeaderLine(line, status->tuning ? "AUTO TUNE" : "MAN HOLD", status);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, line);
      FormatManualPvTargetLine(line, status);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);

      if ((status->control_enabled != 0U) || (status->heat_output_on != 0U))
      {
        g_ui.run_item = (uint8_t)UI_RUN_ITEM_START;
        FormatActionLine(line, status->tuning ? "STOP TUNE" : "STOP HOLD", 1U);
        LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
        LCD_BufferInvertPage(g_ui.lcd_back, 4U);
        const char *timer = status->tuning ? "TUNING" : "HOLD ACTIVE";
        if (status->bake_warming_up)
          timer = "WARMING UP";
        else if (status->bake_remaining_s != 0U)
        {
          uint16_t seconds = status->bake_remaining_s;
          snprintf(line, sizeof line, "LEFT %02u:%02u:%02u",
                   (unsigned)(seconds / 3600U), (unsigned)(seconds / 60U % 60U),
                   (unsigned)(seconds % 60U));
          timer = line;
        }
        LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, timer);
      }
      else
      {
        if (settings->bake_minutes == 0U)
          LCD_BufferWriteString(g_ui.lcd_back, 0U, 3U, "TIME OFF");
        else
        {
          snprintf(line, sizeof line, "TIME %u MIN", (unsigned)settings->bake_minutes);
          LCD_BufferWriteString(g_ui.lcd_back, 0U, 3U, line);
        }
        if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_TARGET) LCD_BufferInvertPage(g_ui.lcd_back, 2U);
        if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_TIME) LCD_BufferInvertPage(g_ui.lcd_back, 3U);

        if (g_ui.edit_mode != UI_EDIT_NONE)
        {
          LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, "UP/DN ADJUST");
          LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, "OK SAVE");
          break;
        }
        FormatActionLine(line, "START HOLD", (g_ui.run_item == (uint8_t)UI_RUN_ITEM_START) ? 1U : 0U);
        LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
        if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_START) LCD_BufferInvertPage(g_ui.lcd_back, 4U);

        memset(line, ' ', 19U);
        line[19] = '\0';
        (void)memcpy(&line[15], "BACK", 4U);
        LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, line);
        if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_BACK) LCD_BufferInvertPage(g_ui.lcd_back, 6U);
      }
      break;

    case UI_PAGE_DIAG:
      FormatDiagTripleLine(line, 'A', status->temps.left_raw, status->temps.right_raw, status->temps.cj_raw);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, line);
      FormatDiagTripleLine(line, 'F', status->temps.left_filtered_raw, status->temps.right_filtered_raw, status->temps.cj_filtered_raw);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      FormatDiagTempDualLine(line, 'L', status->temps.left_display_x10, 'R', status->temps.right_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      FormatStorageStatusLine(line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, line);
      break;

    case UI_PAGE_CALIB:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "CAL LIVE");
      if ((status->fault_bits & FAULT_LEFT_SENSOR) != 0U)
      {
        FormatProbeFaultLine(line, "L");
      }
      else
      {
        FormatProbeTempLine(line, "L", status->temps.left_display_x10, status->display_units_f);
      }
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      if ((status->fault_bits & FAULT_RIGHT_SENSOR) != 0U)
      {
        FormatProbeFaultLine(line, "R");
      }
      else
      {
        FormatProbeTempLine(line, "R", status->temps.right_display_x10, status->display_units_f);
      }
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, "NEXT L/R CAL");
      break;

    case UI_PAGE_CAL_LEFT_OFFSET:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "CAL L OFFSET");
      FormatValueLine(line, "LO", settings->left_offset_c_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      FormatProbeTempLine(line, "L", status->temps.left_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "UPDN ADJ OK" : "OK EDIT");
      break;

    case UI_PAGE_CAL_LEFT_GAIN:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "CAL L GAIN");
      FormatGainLine(line, "LG", settings->left_gain_x1000);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      FormatProbeTempLine(line, "L", status->temps.left_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "UPDN ADJ OK" : "OK EDIT");
      break;

    case UI_PAGE_CAL_RIGHT_OFFSET:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "CAL R OFFSET");
      FormatValueLine(line, "RO", settings->right_offset_c_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      FormatProbeTempLine(line, "R", status->temps.right_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "UPDN ADJ OK" : "OK EDIT");
      break;

    case UI_PAGE_CAL_RIGHT_GAIN:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "CAL R GAIN");
      FormatGainLine(line, "RG", settings->right_gain_x1000);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      FormatProbeTempLine(line, "R", status->temps.right_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "UPDN ADJ OK" : "OK EDIT");
      break;

    case UI_PAGE_TARGET:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "SET TARGET");
      FormatValueLine(line, "TG", status->control_target_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, g_ui.edit_mode ? "UPDN ADJUST" : "OK EDIT");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "OK SAVE" : "MENU TARGET");
      break;

    case UI_PAGE_DEADBAND:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "SET DEADBAND");
      FormatValueLine(line, "DB", status->control_deadband_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, g_ui.edit_mode ? "UPDN ADJUST" : "OK EDIT");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "OK SAVE" : "MENU DBAND");
      break;

    case UI_PAGE_COOL_MARGIN:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "SET COOLMRG");
      FormatValueLine(line, "CM", status->control_cool_margin_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, g_ui.edit_mode ? "UPDN ADJUST" : "OK EDIT");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "OK SAVE" : "MENU COOL");
      break;

    case UI_PAGE_UNITS:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "SET UNITS");
      FormatSimpleStateLine(line, "UN", status->display_units_f ? "FAHR" : "CELS");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, g_ui.edit_mode ? "UPDN TOGGLE" : "OK EDIT");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "OK SAVE" : "UP/DN BACK");
      break;

    case UI_PAGE_FAN_DUTY:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "SET FAN DUTY");
      (void)snprintf(line, sizeof(line), "DUTY %3u%%", (unsigned int)status->profile_fan_duty_percent);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, g_ui.edit_mode ? "UPDN ADJUST" : "OK EDIT");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "OK SAVE" : "UP/DN BACK");
      break;

    case UI_PAGE_CASE_FAN:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "SET CASE FAN");
      FormatValueLine(line, "CF", status->case_fan_cj_setpoint_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      FormatSimpleStateLine(line, "OUT", status->case_fan_output_on ? "ON" : "OFF");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "OK SAVE" : "OK EDIT");
      break;



    case UI_PAGE_GRAPH_TEMP_SCALE:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "SET GRAPH TEMP");
      (void)snprintf(line, sizeof(line), "TEMP +%3u%%", (unsigned int)settings_get_graph_temp_scale_extra_percent());
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, g_ui.edit_mode ? "UPDN ADJUST" : "OK EDIT");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "OK SAVE" : "UP/DN BACK");
      break;

    case UI_PAGE_GRAPH_TIME_SCALE:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "SET GRAPH TIME");
      (void)snprintf(line, sizeof(line), "TIME +%3u%%", (unsigned int)settings_get_graph_time_scale_extra_percent());
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, g_ui.edit_mode ? "UPDN ADJUST" : "OK EDIT");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, g_ui.edit_mode ? "OK SAVE" : "UP/DN BACK");
      break;

    case UI_PAGE_CONTROL:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "CONTROL");
      FormatSimpleStateLine(line, "CTL", status->control_enabled ? "ON" : "OFF");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      FormatValueLine(line, "PV", status->control_temp_display_x10, status->display_units_f);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, "OK TOGGLE");
      break;

    case UI_PAGE_FAN:
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "MANUAL FAN");
      FormatSimpleStateLine(line, "FAN", status->fan_forced_on ? "ON" : "OFF");
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 2U, line);
      FormatDiagStatusLine(line, status);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 4U, line);
      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, "OK TOGGLE");
      break;


    case UI_PAGE_PROFILE:
    {
      uint32_t total_ms = profiles_get_total_duration_ms(profiles_get_profile());

      LCD_BufferWriteName(0U, 0U, profiles_get_profile()->name);
      if (settings_get_last_profile_id() < PROFILE_BUILTIN_COUNT)
        LCD_BufferWriteString(g_ui.lcd_back, 80U, 0U, "UNTESTED");

      int16_t start_c_x10 = status->profile_active ? profiles_get_status()->start_c_x10 :
                            status->temps.oven_avg_valid ? status->temps.oven_avg_c_x10 : PROFILE_AMBIENT_C_X10;
      UI_DrawProfileGraph(UI_GRAPH_PREVIEW_TOP_Y, UI_GRAPH_PREVIEW_BOTTOM_Y, total_ms, start_c_x10);

      LCD_BufferWriteString(g_ui.lcd_back, 0U, 6U, status->profile_active ? "ABORT" : "START");
      LCD_BufferWriteString(g_ui.lcd_back, 96U, 6U, "BACK");
      {
        uint8_t x_start = (g_ui.profile_item == (uint8_t)UI_PROFILE_ITEM_START) ? 0U : 90U;
        uint8_t x_end = (g_ui.profile_item == (uint8_t)UI_PROFILE_ITEM_START) ? 42U : 128U;
        uint8_t x;
        for (x = x_start; x < x_end; x++)
        {
          g_ui.lcd_back[6][x] = (uint8_t)(~g_ui.lcd_back[6][x]);
        }
      }
      break;
    }

    case UI_PAGE_RUN_GRAPH:
      if (g_ui.graph_view_actual != 0U)
      {
        const app_run_trace_t *trace = app_get_run_trace();
        bool fahrenheit = status->display_units_f;
        char unit = fahrenheit ? 'F' : 'C';
        char peak[8] = "--";
        if (trace->peak_c_x10 != INT16_MIN)
          snprintf(peak, sizeof peak, "%d%c", UI_WholeDisplayTemp(trace->peak_c_x10, fahrenheit), unit);
        snprintf(line, sizeof line, "PK %s >%d%c %luS", peak,
                 UI_WholeDisplayTemp(trace->melting_c_x10, fahrenheit), unit,
                 (unsigned long)(trace->above_melt_ms / 1000U));
        LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, line);
        UI_DrawActualGraph(UI_GRAPH_POST_TOP_Y, UI_GRAPH_BOTTOM_Y);
      }
      else
      {
        LCD_BufferWriteString(g_ui.lcd_back, 0U, 0U, "PROFILE");
        uint32_t planned_ms = profiles_get_total_duration_ms(profiles_get_profile());
        UI_DrawProfileGraph(UI_GRAPH_POST_TOP_Y, UI_GRAPH_BOTTOM_Y, UI_PostRunGraphTotalMs(planned_ms),
                            profiles_get_status()->start_c_x10);
      }
      break;

    case UI_PAGE_PROFILE_STATUS:
      UI_DrawRunPage(status);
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

  if (g_ui.force_full_redraw != 0U)
  {
    g_ui.force_full_redraw = 0U;
    LCD_FlushFull();
  }
  else
  {
    LCD_FlushDiff();
  }
}


static bool UI_IsServicePage(ui_page_t page)
{
  switch (page)
  {
    case UI_PAGE_SERVICE:
    case UI_PAGE_DIAG:
    case UI_PAGE_CALIB:
    case UI_PAGE_CAL_LEFT_OFFSET:
    case UI_PAGE_CAL_LEFT_GAIN:
    case UI_PAGE_CAL_RIGHT_OFFSET:
    case UI_PAGE_CAL_RIGHT_GAIN:
    case UI_PAGE_TARGET:
    case UI_PAGE_DEADBAND:
    case UI_PAGE_COOL_MARGIN:
    case UI_PAGE_UNITS:
    case UI_PAGE_FAN_DUTY:
    case UI_PAGE_CASE_FAN:
    case UI_PAGE_GRAPH_TEMP_SCALE:
    case UI_PAGE_GRAPH_TIME_SCALE:
    case UI_PAGE_CONTROL:
    case UI_PAGE_FAN:
    case UI_PAGE_FACTORY_RESET:
      return true;

    default:
      return false;
  }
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

  return (uint8_t)UI_PAGE_RUN;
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
      g_ui.page = UI_PAGE_CUSTOM_MENU;
      break;
  }
}

static void UI_SetServiceMode(bool enabled)
{
  UI_AbandonSettingsEdit();
  UI_AbandonProfileEdit();
  g_ui.service_mode = enabled ? 1U : 0U;
  g_ui.edit_mode = UI_EDIT_NONE;

  if (g_ui.service_mode != 0U)
  {
    g_ui.service_item = (uint8_t)UI_SERVICE_DIAG;
    g_ui.page = (uint8_t)UI_PAGE_SERVICE;
    SafeCopy3(g_ui.last_button, "SRV");
  }
  else
  {
    if (UI_IsServicePage((ui_page_t)g_ui.page))
    {
      g_ui.page = (uint8_t)UI_PAGE_HOME;
    }
    profiles_select_id(settings_get_last_profile_id());
    SafeCopy3(g_ui.last_button, "RUN");
  }
}

static bool UI_IsGuardedOkAction(const app_status_t *status)
{
  switch ((ui_page_t)g_ui.page)
  {
    case UI_PAGE_PROFILE:
      return g_ui.profile_item == (uint8_t)UI_PROFILE_ITEM_START && status->profile_active == 0U;
    case UI_PAGE_PROFILE_STATUS:
      return g_ui.profile_item == (uint8_t)UI_PROFILE_ITEM_START && status->profile_paused != 0U;
    case UI_PAGE_CONTROL:
      return status->control_enabled == 0U && status->heat_output_on == 0U;
    case UI_PAGE_RUN:
      return g_ui.run_item == (uint8_t)UI_RUN_ITEM_START && g_ui.edit_mode == UI_EDIT_NONE &&
             status->control_enabled == 0U && status->heat_output_on == 0U;
    default:
      return false;
  }
}

void ui_run_finished(bool bake)
{
  Buzzer_Play(3U, BUZZER_FINISHED_MS);
  if (bake)
  {
    g_ui.page = (uint8_t)UI_PAGE_RUN;
    g_ui.run_item = (uint8_t)UI_RUN_ITEM_BACK;
    UI_RequestRedraw(true);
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
  g_ui.combo_armed = 0U;
  g_ui.combo_start_ms = 0U;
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
  if (reflow)
  {
    g_ui.page = started ? UI_PAGE_PROFILE_STATUS : UI_PAGE_PROFILE;
    g_ui.profile_item = started ? UI_PROFILE_ITEM_START : UI_PROFILE_ITEM_BACK;
    g_ui.graph.page = UI_PAGE_COUNT;
  }
  else
  {
    g_ui.page = UI_PAGE_RUN;
    g_ui.run_item = started ? UI_RUN_ITEM_START : UI_RUN_ITEM_BACK;
  }
}

void ui_serial_run_changed(bool reflow, bool started)
{
  /* Serial starts are refused during edits. Keep the selected profile. */
  g_ui.service_mode = 0U;
  UI_ShowRun(reflow, started);
  SafeCopy3(g_ui.last_button, started ? "GO " : reflow ? "ABT" : "STP");
  UI_RequestRedraw(true);
}

void ui_serial_settings_changed(void)
{
  UI_RequestRedraw(true);
}

void ui_serial_profile_changed(uint8_t id, bool selection, bool selected_changed)
{
  bool custom = id >= PROFILE_BUILTIN_COUNT;
  bool profile_page = g_ui.page == UI_PAGE_PROFILE || g_ui.page == UI_PAGE_CUSTOM_MENU ||
                      g_ui.page == UI_PAGE_EDITOR || g_ui.page == UI_PAGE_RUN_GRAPH ||
                      g_ui.page == UI_PAGE_PROFILE_STATUS;
  bool changed_action = false;
  bool redraw = false;
  if (selection)
  {
    uint8_t home = custom ? UI_HOME_CUSTOM : UI_HOME_BUILTIN;
    uint8_t builtin = custom ? PROFILE_BUILTIN_SAC305 : id;
    uint8_t slot = custom ? id - PROFILE_BUILTIN_COUNT : 0U;
    changed_action = (g_ui.page == UI_PAGE_HOME && home != g_ui.home_item) ||
                     (g_ui.page == UI_PAGE_BUILTIN_MENU && builtin != g_ui.builtin_item) ||
                     (g_ui.page == UI_PAGE_CUSTOM_LIST && slot != g_ui.custom_slot);
    redraw = changed_action;
    g_ui.home_item = home;
    g_ui.builtin_item = builtin;
    g_ui.custom_slot = slot;
  }
  else if (g_ui.page == UI_PAGE_CUSTOM_LIST)
  {
    redraw = true;
    changed_action = g_ui.custom_slot == id - PROFILE_BUILTIN_COUNT;
  }

  if (selected_changed && profile_page)
  {
    if (selection || g_ui.page == UI_PAGE_RUN_GRAPH || g_ui.page == UI_PAGE_PROFILE_STATUS)
    {
      g_ui.page = custom ? UI_PAGE_CUSTOM_MENU : UI_PAGE_PROFILE;
      g_ui.custom_item = UI_CUSTOM_RUN;
      g_ui.profile_item = UI_PROFILE_ITEM_START;
    }
    else if (g_ui.page == UI_PAGE_EDITOR && profiles_get_profile()->kind == PROFILE_CURVE &&
             g_ui.editor_field > UI_EDITOR_TEMP && g_ui.editor_field < UI_EDITOR_BACK)
    {
      g_ui.editor_field = UI_EDITOR_BACK;
    }
    changed_action = redraw = true;
  }
  if (redraw)
    UI_RequestRedraw(changed_action);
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
      g_ui.page = (uint8_t)UI_PAGE_HOME;
      g_ui.edit_mode = UI_EDIT_NONE;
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
  /* Remember overlap from the first raw sample of OK through its debounce. */
  if (!g_ui.ok.stable_pressed && !g_ui.ok.last_sample_pressed)
    g_ui.ok_navigation_overlap = false;
  if (ok_pressed && (up_pressed || down_pressed))
    g_ui.ok_navigation_overlap = true;
  bool combo_pressed = down_pressed && up_pressed && !g_ui.down.held_over && !g_ui.up.held_over;
  bool nav_locked = UI_IsNavigationLocked(status);
  uint8_t locked_page = UI_GetLockedPage(status);
  bool render_live = false;

  if (nav_locked && g_ui.page == UI_PAGE_EDITOR)
  {
    UI_AbandonProfileEdit();
    g_ui.page = locked_page;
    UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
    UI_Render();
    return;
  }

  if ((nav_locked != 0U) && (g_ui.page != locked_page) && (g_ui.edit_mode == UI_EDIT_NONE))
  {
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
      g_ui.profile_item = UI_PROFILE_ITEM_BACK;
  }

  if (combo_pressed && (nav_locked == 0U))
  {
    if (g_ui.combo_start_ms == 0U)
    {
      g_ui.combo_start_ms = now_ms;
      g_ui.combo_armed = 1U;
    }
    else if ((g_ui.combo_armed != 0U) && ((now_ms - g_ui.combo_start_ms) >= UI_SERVICE_HOLD_MS))
    {
      g_ui.save_message = NULL;
      bool leaving_editor = g_ui.page == UI_PAGE_EDITOR;
      UI_SetServiceMode(g_ui.service_mode == 0U);
      g_ui.combo_armed = 0U;
      Buzzer_BeepCount(2U);
      UI_Render();
      if (leaving_editor)
      {
        /* Require release before OK can act on the service menu. */
        ButtonScreenChanged(&g_ui.ok, ok_pressed, now_ms);
        return;
      }
    }
  }
  else
  {
    g_ui.combo_start_ms = 0U;
    g_ui.combo_armed = 0U;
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

  if (g_ui.page == (uint8_t)UI_PAGE_RUN_GRAPH)
  {
    if (!combo_pressed && (ButtonUpdate(&g_ui.down, down_pressed, now_ms) || ButtonRepeat(&g_ui.down, now_ms)))
    {
      g_ui.graph_view_actual ^= 1U;
      g_ui.force_full_redraw = 1U;
      UI_Render();
    }

    if (!combo_pressed && (ButtonUpdate(&g_ui.up, up_pressed, now_ms) || ButtonRepeat(&g_ui.up, now_ms)))
    {
      g_ui.graph_view_actual ^= 1U;
      g_ui.force_full_redraw = 1U;
      UI_Render();
    }

    if (UI_UpdateOkButton(ok_pressed, now_ms, false))
    {
      g_ui.page = (uint8_t)UI_PAGE_HOME;
      g_ui.profile_item = (uint8_t)UI_PROFILE_ITEM_START;
      SafeCopy3(g_ui.last_button, "EXT");
      Buzzer_BeepCount(1U);
      UI_Render();
    }

    if (g_ui.redraw_pending || (now_ms - g_ui.last_lcd_update_ms) >= UI_LCD_UPDATE_MS)
    {
      g_ui.last_lcd_update_ms = now_ms;
      UI_Render();
    }

    return;
  }

  bool down_tap = !combo_pressed && ButtonUpdate(&g_ui.down, down_pressed, now_ms);
  bool down_action = !combo_pressed && (down_tap || ButtonRepeat(&g_ui.down, now_ms));
  if (down_action)
  {
    g_ui.save_message = NULL;
    if (g_ui.edit_mode != UI_EDIT_NONE)
    {
      switch ((ui_page_t)g_ui.page)
      {
        case UI_PAGE_FACTORY_RESET:
        if (g_ui.factory_reset_item == (uint8_t)UI_FACTORY_RESET_ITEM_RESET)
        {
          safety_factory_reset();
        }
        else
        {
          g_ui.page = (uint8_t)UI_PAGE_SERVICE;
          SafeCopy3(g_ui.last_button, "BAK");
          Buzzer_BeepCount(1U);
          UI_Render();
        }
        break;

        case UI_PAGE_RUN:
          UI_AdjustManualHold(-1, !down_tap);
          break;
        case UI_PAGE_TARGET:
          app_adjust_hold_target_c_x10(-5);
          break;
        case UI_PAGE_DEADBAND:
          app_adjust_deadband_c_x10(-5);
          break;
        case UI_PAGE_COOL_MARGIN:
          app_adjust_cool_margin_c_x10(-5);
          break;
        case UI_PAGE_CAL_LEFT_OFFSET:
          app_adjust_left_cal_offset_c_x10(-1);
          break;
        case UI_PAGE_CAL_LEFT_GAIN:
          app_adjust_left_cal_gain_x1000(-1);
          break;
        case UI_PAGE_CAL_RIGHT_OFFSET:
          app_adjust_right_cal_offset_c_x10(-1);
          break;
        case UI_PAGE_CAL_RIGHT_GAIN:
          app_adjust_right_cal_gain_x1000(-1);
          break;
        case UI_PAGE_UNITS:
          app_toggle_display_units();
          break;
        case UI_PAGE_FAN_DUTY:
          app_adjust_profile_fan_duty_percent(-1);
          break;
        case UI_PAGE_CASE_FAN:
          app_adjust_case_fan_cj_setpoint_c_x10(-5);
          break;
        case UI_PAGE_GRAPH_TEMP_SCALE:
        {
          uint8_t value = settings_get_graph_temp_scale_extra_percent();
          value = (value >= 5U) ? (uint8_t)(value - 5U) : 0U;
          settings_set_graph_temp_scale_extra_percent(value);
          break;
        }
        case UI_PAGE_GRAPH_TIME_SCALE:
        {
          uint8_t value = settings_get_graph_time_scale_extra_percent();
          value = (value >= 5U) ? (uint8_t)(value - 5U) : 0U;
          settings_set_graph_time_scale_extra_percent(value);
          break;
        }
        default:
          break;
      }
      SafeCopy3(g_ui.last_button, "DEC");
      UI_Render();
    }
    else if ((nav_locked != 0U) && (g_ui.page == (uint8_t)UI_PAGE_PROFILE_STATUS))
    {
      if (g_ui.profile_pause_visible)
        g_ui.profile_item = (uint8_t)((g_ui.profile_item + 1U) % UI_PROFILE_ITEM_COUNT);
      SafeCopy3(g_ui.last_button, "NXT");
      render_live = true;
    }
    else if (nav_locked != 0U)
    {
      SafeCopy3(g_ui.last_button, "LCK");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_HOME)
    {
      g_ui.home_item = (uint8_t)((g_ui.home_item + 1U) % UI_HOME_COUNT);
      SafeCopy3(g_ui.last_button, "NXT");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_BUILTIN_MENU)
    {
      g_ui.builtin_item = (uint8_t)((g_ui.builtin_item + 1U) % UI_BUILTIN_COUNT);
      SafeCopy3(g_ui.last_button, "NXT");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_CUSTOM_LIST)
    {
      g_ui.custom_slot = (g_ui.custom_slot + 1U) % (PROFILE_CUSTOM_SLOTS + 1U);
      SafeCopy3(g_ui.last_button, "NXT");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_CUSTOM_MENU)
    {
      g_ui.custom_item = (uint8_t)((g_ui.custom_item + 1U) % UI_CUSTOM_COUNT);
      SafeCopy3(g_ui.last_button, "NXT");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_RUN)
    {
      g_ui.run_item = (uint8_t)((g_ui.run_item + 1U) % UI_RUN_ITEM_COUNT);
      SafeCopy3(g_ui.last_button, "NXT");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_PROFILE)
    {
      g_ui.profile_item = (uint8_t)((g_ui.profile_item + 1U) % UI_PROFILE_ITEM_COUNT);
      SafeCopy3(g_ui.last_button, "NXT");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_SERVICE)
    {
      g_ui.service_item = (uint8_t)((g_ui.service_item + 1U) % UI_SERVICE_COUNT);
      SafeCopy3(g_ui.last_button, "NXT");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_FACTORY_RESET)
    {
      g_ui.factory_reset_item = (uint8_t)((g_ui.factory_reset_item + 1U) % UI_FACTORY_RESET_ITEM_COUNT);
      SafeCopy3(g_ui.last_button, "NXT");
      UI_Render();
    }
    else if (g_ui.service_mode != 0U)
    {
      g_ui.page = UI_FindNextServicePage(g_ui.page);
      SafeCopy3(g_ui.last_button, "NXT");
      UI_Render();
    }
  }

  bool up_tap = !combo_pressed && ButtonUpdate(&g_ui.up, up_pressed, now_ms);
  bool up_action = !combo_pressed && (up_tap || ButtonRepeat(&g_ui.up, now_ms));
  if (up_action)
  {
    g_ui.save_message = NULL;
    if (g_ui.edit_mode != UI_EDIT_NONE)
    {
      switch ((ui_page_t)g_ui.page)
      {
        case UI_PAGE_FACTORY_RESET:
        if (g_ui.factory_reset_item == (uint8_t)UI_FACTORY_RESET_ITEM_RESET)
        {
          safety_factory_reset();
        }
        else
        {
          g_ui.page = (uint8_t)UI_PAGE_SERVICE;
          SafeCopy3(g_ui.last_button, "BAK");
          Buzzer_BeepCount(1U);
          UI_Render();
        }
        break;

        case UI_PAGE_RUN:
          UI_AdjustManualHold(1, !up_tap);
          break;
        case UI_PAGE_TARGET:
          app_adjust_hold_target_c_x10(5);
          break;
        case UI_PAGE_DEADBAND:
          app_adjust_deadband_c_x10(5);
          break;
        case UI_PAGE_COOL_MARGIN:
          app_adjust_cool_margin_c_x10(5);
          break;
        case UI_PAGE_CAL_LEFT_OFFSET:
          app_adjust_left_cal_offset_c_x10(1);
          break;
        case UI_PAGE_CAL_LEFT_GAIN:
          app_adjust_left_cal_gain_x1000(1);
          break;
        case UI_PAGE_CAL_RIGHT_OFFSET:
          app_adjust_right_cal_offset_c_x10(1);
          break;
        case UI_PAGE_CAL_RIGHT_GAIN:
          app_adjust_right_cal_gain_x1000(1);
          break;
        case UI_PAGE_UNITS:
          app_toggle_display_units();
          break;
        case UI_PAGE_FAN_DUTY:
          app_adjust_profile_fan_duty_percent(1);
          break;
        case UI_PAGE_CASE_FAN:
          app_adjust_case_fan_cj_setpoint_c_x10(5);
          break;
        case UI_PAGE_GRAPH_TEMP_SCALE:
        {
          uint8_t value = settings_get_graph_temp_scale_extra_percent();
          value = (value <= 95U) ? (uint8_t)(value + 5U) : 100U;
          settings_set_graph_temp_scale_extra_percent(value);
          break;
        }
        case UI_PAGE_GRAPH_TIME_SCALE:
        {
          uint8_t value = settings_get_graph_time_scale_extra_percent();
          value = (value <= 95U) ? (uint8_t)(value + 5U) : 100U;
          settings_set_graph_time_scale_extra_percent(value);
          break;
        }
        default:
          break;
      }
      SafeCopy3(g_ui.last_button, "INC");
      UI_Render();
    }
    else if ((nav_locked != 0U) && (g_ui.page == (uint8_t)UI_PAGE_PROFILE_STATUS))
    {
      if (g_ui.profile_pause_visible)
        g_ui.profile_item = (uint8_t)((g_ui.profile_item + 1U) % UI_PROFILE_ITEM_COUNT);
      SafeCopy3(g_ui.last_button, "PRV");
      render_live = true;
    }
    else if (nav_locked != 0U)
    {
      SafeCopy3(g_ui.last_button, "LCK");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_HOME)
    {
      if (g_ui.home_item > 0U)
      {
        g_ui.home_item--;
      }
      else
      {
        g_ui.home_item = (uint8_t)(UI_HOME_COUNT - 1U);
      }
      SafeCopy3(g_ui.last_button, "PRV");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_BUILTIN_MENU)
    {
      if (g_ui.builtin_item > 0U) g_ui.builtin_item--; else g_ui.builtin_item = (uint8_t)(UI_BUILTIN_COUNT - 1U);
      SafeCopy3(g_ui.last_button, "PRV");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_CUSTOM_LIST)
    {
      g_ui.custom_slot = g_ui.custom_slot > 0U ? g_ui.custom_slot - 1U : PROFILE_CUSTOM_SLOTS;
      SafeCopy3(g_ui.last_button, "PRV");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_CUSTOM_MENU)
    {
      if (g_ui.custom_item > 0U) g_ui.custom_item--; else g_ui.custom_item = (uint8_t)(UI_CUSTOM_COUNT - 1U);
      SafeCopy3(g_ui.last_button, "PRV");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_RUN)
    {
      if (g_ui.run_item > 0U) g_ui.run_item--; else g_ui.run_item = (uint8_t)(UI_RUN_ITEM_COUNT - 1U);
      SafeCopy3(g_ui.last_button, "PRV");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_PROFILE)
    {
      if (g_ui.profile_item > 0U) g_ui.profile_item--; else g_ui.profile_item = (uint8_t)(UI_PROFILE_ITEM_COUNT - 1U);
      SafeCopy3(g_ui.last_button, "PRV");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_SERVICE)
    {
      if (g_ui.service_item > 0U)
      {
        g_ui.service_item--;
      }
      else
      {
        g_ui.service_item = (uint8_t)(UI_SERVICE_COUNT - 1U);
      }
      SafeCopy3(g_ui.last_button, "PRV");
      UI_Render();
    }
    else if (g_ui.page == (uint8_t)UI_PAGE_FACTORY_RESET)
    {
      if (g_ui.factory_reset_item > 0U)
      {
        g_ui.factory_reset_item--;
      }
      else
      {
        g_ui.factory_reset_item = (uint8_t)(UI_FACTORY_RESET_ITEM_COUNT - 1U);
      }
      SafeCopy3(g_ui.last_button, "PRV");
      UI_Render();
    }
    else if (g_ui.service_mode != 0U)
    {
      g_ui.page = UI_FindPrevServicePage(g_ui.page);
      SafeCopy3(g_ui.last_button, "PRV");
      UI_Render();
    }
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
      case UI_PAGE_RUN_GRAPH:
        g_ui.page = (uint8_t)UI_PAGE_HOME;
        g_ui.profile_item = (uint8_t)UI_PROFILE_ITEM_START;
        SafeCopy3(g_ui.last_button, "EXT");
        Buzzer_BeepCount(1U);
        UI_Render();
        break;

      case UI_PAGE_HOME:
        if (g_ui.home_item == (uint8_t)UI_HOME_BUILTIN)
        {
          g_ui.page = (uint8_t)UI_PAGE_BUILTIN_MENU;
          SafeCopy3(g_ui.last_button, "BIN");
        }
        else if (g_ui.home_item == (uint8_t)UI_HOME_CUSTOM)
        {
          g_ui.page = UI_PAGE_CUSTOM_LIST;
          SafeCopy3(g_ui.last_button, "CUS");
        }
        else
        {
          g_ui.run_item = (uint8_t)UI_RUN_ITEM_TARGET;
          g_ui.page = (uint8_t)UI_PAGE_RUN;
          SafeCopy3(g_ui.last_button, "MAN");
        }
        Buzzer_BeepCount(1U);
        UI_Render();
        break;

      case UI_PAGE_BUILTIN_MENU:
        if (g_ui.builtin_item == (uint8_t)UI_BUILTIN_BACK)
        {
          g_ui.page = (uint8_t)UI_PAGE_HOME;
          uint8_t id = settings_get_last_profile_id();
          g_ui.builtin_item = id < PROFILE_BUILTIN_COUNT ? id : PROFILE_BUILTIN_SAC305;
          SafeCopy3(g_ui.last_button, "BAK");
          Buzzer_BeepCount(1U);
        }
        else
        {
          profiles_select_id(g_ui.builtin_item);
          UI_RememberProfile(g_ui.builtin_item);
          g_ui.profile_item = (uint8_t)UI_PROFILE_ITEM_START;
          g_ui.page = (uint8_t)UI_PAGE_PROFILE;
          SafeCopy3(g_ui.last_button, "SEL");
        }
        UI_Render();
        break;

      case UI_PAGE_CUSTOM_LIST:
        if (g_ui.custom_slot == PROFILE_CUSTOM_SLOTS)
        {
          g_ui.page = UI_PAGE_HOME;
          uint8_t id = settings_get_last_profile_id();
          g_ui.custom_slot = id < PROFILE_BUILTIN_COUNT ? 0U : id - PROFILE_BUILTIN_COUNT;
          Buzzer_BeepCount(1U);
        }
        else
        {
          uint8_t id = PROFILE_BUILTIN_COUNT + g_ui.custom_slot;
          profiles_select_id(id);
          UI_RememberProfile(id);
          g_ui.custom_item = UI_CUSTOM_RUN;
          g_ui.page = UI_PAGE_CUSTOM_MENU;
        }
        UI_Render();
        break;

      case UI_PAGE_CUSTOM_MENU:
        if (g_ui.custom_item == (uint8_t)UI_CUSTOM_BACK)
        {
          g_ui.page = UI_PAGE_CUSTOM_LIST;
          SafeCopy3(g_ui.last_button, "BAK");
        }
        else if (g_ui.custom_item == (uint8_t)UI_CUSTOM_RUN)
        {
          g_ui.profile_item = (uint8_t)UI_PROFILE_ITEM_START;
          g_ui.page = (uint8_t)UI_PAGE_PROFILE;
          SafeCopy3(g_ui.last_button, "RUN");
        }
        else
        {
          g_ui.editor_field = UI_EDITOR_POINT;
          profiles_set_edit_step(0U);
          g_ui.page = (uint8_t)UI_PAGE_EDITOR;
          SafeCopy3(g_ui.last_button, "EDT");
        }
        Buzzer_BeepCount(1U);
        UI_Render();
        break;

      case UI_PAGE_DIAG:
        if (storage_diag_test() == 0)
        {
          SafeCopy3(g_ui.last_button, "EOK");
          Buzzer_BeepCount(1U);
        }
        else
        {
          SafeCopy3(g_ui.last_button, "EER");
          Buzzer_BeepCount(3U);
        }
        UI_Render();
        break;

      case UI_PAGE_SERVICE:
        g_ui.page = UI_GetServiceItemStartPage(g_ui.service_item);
        if (g_ui.page == (uint8_t)UI_PAGE_DIAG)
        {
          storage_diag_reset();
        }
        if (g_ui.page == (uint8_t)UI_PAGE_FACTORY_RESET)
        {
          g_ui.factory_reset_item = (uint8_t)UI_FACTORY_RESET_ITEM_BACK;
        }
        SafeCopy3(g_ui.last_button, "GO ");
        Buzzer_BeepCount(1U);
        UI_Render();
        break;

      case UI_PAGE_FACTORY_RESET:
        if (g_ui.factory_reset_item == (uint8_t)UI_FACTORY_RESET_ITEM_RESET)
        {
          safety_factory_reset();
        }
        else
        {
          g_ui.page = (uint8_t)UI_PAGE_SERVICE;
          SafeCopy3(g_ui.last_button, "BAK");
          Buzzer_BeepCount(1U);
          UI_Render();
        }
        break;

      case UI_PAGE_TARGET:
      case UI_PAGE_DEADBAND:
      case UI_PAGE_COOL_MARGIN:
      case UI_PAGE_CAL_LEFT_OFFSET:
      case UI_PAGE_CAL_LEFT_GAIN:
      case UI_PAGE_CAL_RIGHT_OFFSET:
      case UI_PAGE_CAL_RIGHT_GAIN:
      case UI_PAGE_UNITS:
      case UI_PAGE_FAN_DUTY:
      case UI_PAGE_CASE_FAN:
      case UI_PAGE_GRAPH_TEMP_SCALE:
      case UI_PAGE_GRAPH_TIME_SCALE:
        if (g_ui.edit_mode != UI_EDIT_NONE)
        {
          g_ui.edit_mode = UI_EDIT_NONE;
          UI_ReportSave(app_save_settings());
          if ((g_ui.service_mode == 0U) && ((ui_page_t)g_ui.page == UI_PAGE_TARGET))
          {
            g_ui.page = (uint8_t)UI_PAGE_RUN;
            g_ui.run_item = (uint8_t)UI_RUN_ITEM_TARGET;
          }
        }
        else
        {
          UI_BeginSettingsEdit();
          SafeCopy3(g_ui.last_button, "EDT");
          Buzzer_BeepCount(1U);
        }
        UI_Render();
        break;

      case UI_PAGE_CONTROL:
        app_toggle_heat_force(now_ms);
        SafeCopy3(g_ui.last_button, "CTL");
        Buzzer_BeepCount(2U);
        UI_Render();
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
          SafeCopy3(g_ui.last_button, "STP");
          Buzzer_BeepCount(2U);
        }
        else if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_TARGET ||
                 g_ui.run_item == (uint8_t)UI_RUN_ITEM_TIME)
        {
          UI_BeginSettingsEdit();
          SafeCopy3(g_ui.last_button, g_ui.run_item == (uint8_t)UI_RUN_ITEM_TIME ? "TIM" : "TGT");
          Buzzer_BeepCount(1U);
        }
        else if (g_ui.run_item == (uint8_t)UI_RUN_ITEM_START)
        {
          app_toggle_heat_force(now_ms);
          UI_ShowRun(false, true);
          SafeCopy3(g_ui.last_button, "GO ");
          Buzzer_BeepCount(2U);
        }
        else
        {
          g_ui.page = (uint8_t)UI_PAGE_HOME;
          SafeCopy3(g_ui.last_button, "BAK");
          Buzzer_BeepCount(1U);
        }
        UI_Render();
        break;

      case UI_PAGE_FAN:
        app_toggle_fan_force();
        SafeCopy3(g_ui.last_button, "FAN");
        Buzzer_BeepCount(2U);
        UI_Render();
        break;

      case UI_PAGE_PROFILE:
      case UI_PAGE_PROFILE_STATUS:
      {
        if (g_ui.page == (uint8_t)UI_PAGE_PROFILE_STATUS)
        {
          /* Consume this press and let the completion transition show the graph. */
          if (status->profile_active == 0U)
            break;
          if (g_ui.profile_item == UI_PROFILE_ITEM_START &&
              (status->profile_paused || profiles_can_pause(now_ms)))
          {
            bool was_paused = status->profile_paused;
            app_toggle_profile_pause(now_ms);
            SafeCopy3(g_ui.last_button, was_paused ? "RES" : "PAU");
            Buzzer_BeepCount(2U);
          }
          else
          {
            app_abort_profile();
            UI_ShowRun(true, false);
            SafeCopy3(g_ui.last_button, "ABT");
            Buzzer_BeepCount(2U);
          }
        }
        else if ((g_ui.profile_item == (uint8_t)UI_PROFILE_ITEM_BACK) && (status->profile_active == 0U))
        {
          g_ui.page = (settings_get_last_profile_id() < PROFILE_BUILTIN_COUNT) ? (uint8_t)UI_PAGE_BUILTIN_MENU : (uint8_t)UI_PAGE_CUSTOM_MENU;
          SafeCopy3(g_ui.last_button, "BAK");
          Buzzer_BeepCount(1U);
        }
        else
        {
          uint8_t was_active = app_get_status()->profile_active;
          app_toggle_profile(now_ms);
          if ((was_active == 0U) && (app_get_status()->profile_active != 0U))
          {
            UI_ShowRun(true, true);
          }
          else if ((was_active != 0U) && (app_get_status()->profile_active == 0U))
          {
            g_ui.page = (uint8_t)UI_PAGE_PROFILE;
          }
          SafeCopy3(g_ui.last_button, "PRF");
          Buzzer_BeepCount(2U);
        }
        if (g_ui.page == UI_PAGE_PROFILE_STATUS)
          render_live = true;
        else
          UI_Render();
        break;
      }

      default:
        SafeCopy3(g_ui.last_button, "OK ");
        Buzzer_BeepCount(1U);
        UI_Render();
        break;
    }
  }

  if ((g_ui.page == (uint8_t)UI_PAGE_PROFILE_STATUS) && (status->profile_active == 0U) && (nav_locked == 0U))
  {
    if (status->profile_completed != 0U)
    {
      g_ui.graph_view_actual = 1U;
      g_ui.force_full_redraw = 1U;
      g_ui.page = (uint8_t)UI_PAGE_RUN_GRAPH;
      UI_ButtonsScreenChanged(up_pressed, down_pressed, ok_pressed, now_ms);
    }
    else
    {
      g_ui.page = (uint8_t)UI_PAGE_PROFILE;
    }
    UI_Render();
  }

  if (g_ui.redraw_pending || (now_ms - g_ui.last_lcd_update_ms) >= UI_LCD_UPDATE_MS ||
      (render_live && g_ui.page == UI_PAGE_PROFILE_STATUS))
  {
    g_ui.last_lcd_update_ms = now_ms;
    UI_Render();
  }
}
