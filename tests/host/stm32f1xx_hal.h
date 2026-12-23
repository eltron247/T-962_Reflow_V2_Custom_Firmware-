#ifndef HOST_HAL_H
#define HOST_HAL_H
#include <stdint.h>

typedef struct { uint32_t CRL, CRH, IDR, ODR, BSRR; } GPIO_TypeDef;
extern GPIO_TypeDef host_gpio[3];
#define GPIOA (&host_gpio[0])
#define GPIOB (&host_gpio[1])
#define GPIOC (&host_gpio[2])
#define GPIO_PIN_0 (1U << 0)
#define GPIO_PIN_1 (1U << 1)
#define GPIO_PIN_2 (1U << 2)
#define GPIO_PIN_3 (1U << 3)
#define GPIO_PIN_4 (1U << 4)
#define GPIO_PIN_5 (1U << 5)
#define GPIO_PIN_6 (1U << 6)
#define GPIO_PIN_7 (1U << 7)
#define GPIO_PIN_8 (1U << 8)
#define GPIO_PIN_9 (1U << 9)
#define GPIO_PIN_10 (1U << 10)
#define GPIO_PIN_11 (1U << 11)
#define GPIO_PIN_12 (1U << 12)
#define GPIO_PIN_13 (1U << 13)
#define GPIO_PIN_14 (1U << 14)
#define GPIO_PIN_15 (1U << 15)
typedef enum { GPIO_PIN_RESET, GPIO_PIN_SET } GPIO_PinState;
typedef enum { HAL_OK, HAL_ERROR } HAL_StatusTypeDef;
typedef struct { uint32_t Pin, Mode, Pull, Speed; } GPIO_InitTypeDef;
typedef struct { unsigned channel; } ADC_HandleTypeDef;
typedef struct { unsigned unused; } I2C_HandleTypeDef;
typedef struct { uint32_t Channel, Rank, SamplingTime; } ADC_ChannelConfTypeDef;
#define GPIO_MODE_ANALOG 0
#define GPIO_NOPULL 0
#define ADC_CHANNEL_0 0
#define ADC_CHANNEL_2 2
#define ADC_CHANNEL_6 6
#define ADC_REGULAR_RANK_1 1
#define ADC_SAMPLETIME_239CYCLES_5 0
#define I2C_MEMADD_SIZE_8BIT 1
#define __NOP() ((void)0)
typedef struct { uint32_t APB1ENR, APB2ENR, CSR; } RCC_TypeDef;
typedef struct { uint32_t KR, PR, RLR, SR; } IWDG_TypeDef;
typedef struct { uint32_t CR; } DBGMCU_TypeDef;
typedef struct { uint32_t PSC, ARR, CCR4, CCMR2, CCER, EGR, CR1; } TIM_TypeDef;
extern RCC_TypeDef host_rcc;
extern IWDG_TypeDef host_iwdg;
extern DBGMCU_TypeDef host_dbgmcu;
extern TIM_TypeDef host_tim4;
#define RCC (&host_rcc)
#define IWDG (&host_iwdg)
#define DBGMCU (&host_dbgmcu)
#define TIM4 (&host_tim4)
#define RCC_APB2ENR_IOPCEN (1U << 4)
#define RCC_APB1ENR_TIM4EN (1U << 2)
#define RCC_CSR_RMVF (1U << 24)
#define RCC_CSR_SFTRSTF (1U << 28)
#define RCC_CSR_IWDGRSTF (1U << 29)
#define RCC_CSR_WWDGRSTF (1U << 30)
#define DBGMCU_CR_DBG_IWDG_STOP (1U << 8)
#define TIM_CCMR2_OC4M_2 (1U << 14)
#define TIM_CCMR2_OC4M_1 (1U << 13)
#define TIM_CCER_CC4E (1U << 12)
#define TIM_EGR_UG 1U
#define TIM_CR1_CEN 1U
extern uint32_t host_tick;
extern uint16_t host_adc[16];
extern uint8_t host_adc_fail[16], host_eeprom[256];
extern unsigned host_eeprom_writes, host_resets;
uint32_t HAL_GetTick(void);
void HAL_Delay(uint32_t ms);
void HAL_GPIO_Init(GPIO_TypeDef *, GPIO_InitTypeDef *);
void HAL_GPIO_WritePin(GPIO_TypeDef *, uint16_t, GPIO_PinState);
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *, uint16_t);
HAL_StatusTypeDef HAL_ADC_ConfigChannel(ADC_HandleTypeDef *, ADC_ChannelConfTypeDef *);
HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef *);
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef *);
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef *, uint32_t);
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef *);
HAL_StatusTypeDef HAL_I2C_IsDeviceReady(I2C_HandleTypeDef *, uint16_t, uint32_t, uint32_t);
HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *, uint16_t, uint16_t, uint16_t, uint8_t *, uint16_t, uint32_t);
HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *, uint16_t, uint16_t, uint16_t, uint8_t *, uint16_t, uint32_t);
void NVIC_SystemReset(void);
#endif
