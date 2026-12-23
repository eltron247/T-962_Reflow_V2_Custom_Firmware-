#include "main.h"
#include <string.h>

GPIO_TypeDef host_gpio[3] = {{.IDR = 0xffff}, {.IDR = 0xffff}, {.IDR = 0xffff}};
ADC_HandleTypeDef hadc1;
I2C_HandleTypeDef hi2c1;
RCC_TypeDef host_rcc;
IWDG_TypeDef host_iwdg;
DBGMCU_TypeDef host_dbgmcu;
TIM_TypeDef host_tim4;
uint32_t host_tick;
uint16_t host_adc[16];
uint8_t host_adc_fail[16], host_eeprom[256];
unsigned host_eeprom_writes, host_resets;

uint32_t HAL_GetTick(void) { return host_tick; }
void HAL_Delay(uint32_t ms) { host_tick += ms; }
void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *config) {}
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state)
{
    if (state == GPIO_PIN_SET)
        port->ODR |= pin;
    else
        port->ODR &= ~pin;
}

GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin)
{
    return (port->IDR & pin) ? GPIO_PIN_SET : GPIO_PIN_RESET;
}

HAL_StatusTypeDef HAL_ADC_ConfigChannel(ADC_HandleTypeDef *adc, ADC_ChannelConfTypeDef *config)
{
    adc->channel = config->Channel;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef *adc) { return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef *adc) { return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef *adc, uint32_t timeout)
{
    return host_adc_fail[adc->channel] ? HAL_ERROR : HAL_OK;
}
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef *adc) { return host_adc[adc->channel]; }
HAL_StatusTypeDef HAL_I2C_IsDeviceReady(I2C_HandleTypeDef *i2c, uint16_t addr, uint32_t tries, uint32_t timeout)
{
    return addr == (0x50U << 1) ? HAL_OK : HAL_ERROR;
}
HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *i2c, uint16_t addr, uint16_t offset,
                                  uint16_t format, uint8_t *data, uint16_t len, uint32_t timeout)
{
    if (offset + len > sizeof host_eeprom)
        return HAL_ERROR;
    memcpy(data, host_eeprom + offset, len);
    return HAL_OK;
}
HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *i2c, uint16_t addr, uint16_t offset,
                                   uint16_t format, uint8_t *data, uint16_t len, uint32_t timeout)
{
    if (offset + len > sizeof host_eeprom)
        return HAL_ERROR;
    ++host_eeprom_writes;
    memcpy(host_eeprom + offset, data, len);
    return HAL_OK;
}
void NVIC_SystemReset(void)
{
    GPIOC->ODR = (GPIOC->ODR & ~(GPIOC->BSRR >> 16)) | (GPIOC->BSRR & 0xffffU);
    GPIOC->BSRR = 0;
    RCC->CSR = RCC_CSR_SFTRSTF;
    ++host_resets;
}
