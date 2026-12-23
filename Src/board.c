#include "board.h"
#ifdef FREEZE_CHECK
#include "freeze_check.h"
#endif

#define FAN_ACTIVE_LEVEL      GPIO_PIN_SET
#define CASE_FAN_ACTIVE_LEVEL GPIO_PIN_SET

static inline GPIO_PinState board_pin_inactive(GPIO_PinState active)
{
  return (active == GPIO_PIN_SET) ? GPIO_PIN_RESET : GPIO_PIN_SET;
}

void board_heat_off(void)
{
  HAL_GPIO_WritePin(HEAT_CTRL_GPIO_Port, HEAT_CTRL_Pin, GPIO_PIN_RESET);
#ifdef FREEZE_CHECK
  freeze_check_heat_off();
#endif
}

void board_fan_set(bool on)
{
  HAL_GPIO_WritePin(FAN_CTRL_GPIO_Port, FAN_CTRL_Pin,
                    on ? FAN_ACTIVE_LEVEL : board_pin_inactive(FAN_ACTIVE_LEVEL));
}

void board_case_fan_set(bool on)
{
  HAL_GPIO_WritePin(OPT_CH3_OUT_GPIO_Port, OPT_CH3_OUT_Pin,
                    on ? CASE_FAN_ACTIVE_LEVEL : board_pin_inactive(CASE_FAN_ACTIVE_LEVEL));
}

void board_buzzer_init(void)
{
  RCC->APB1ENR |= RCC_APB1ENR_TIM4EN;
  (void)RCC->APB1ENR;
  TIM4->PSC = 0U;
  TIM4->ARR = 2856U; /* 8 MHz timer clock, approximately 2.8 kHz. */
  TIM4->CCR4 = 0U;
  TIM4->CCMR2 = TIM_CCMR2_OC4M_2 | TIM_CCMR2_OC4M_1;
  TIM4->CCER = TIM_CCER_CC4E;
  TIM4->EGR = TIM_EGR_UG;
  TIM4->CR1 = TIM_CR1_CEN;
}

void board_buzzer_set(bool on)
{
  TIM4->CCR4 = on ? 1428U : 0U;
}

void board_all_outputs_off(void)
{
  board_heat_off();
  board_fan_set(false);
  board_case_fan_set(false);
  if (RCC->APB1ENR & RCC_APB1ENR_TIM4EN)
    board_buzzer_set(false);
}
