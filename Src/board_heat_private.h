#ifndef BOARD_HEAT_PRIVATE_H
#define BOARD_HEAT_PRIVATE_H

#include "board.h"

static inline void board_heat_on(void)
{
    HAL_GPIO_WritePin(HEAT_CTRL_GPIO_Port, HEAT_CTRL_Pin, GPIO_PIN_SET);
}

#endif
