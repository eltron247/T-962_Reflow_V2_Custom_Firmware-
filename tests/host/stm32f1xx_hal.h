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
#ifdef FREEZE_CHECK
void __WFI(void);
#endif
typedef struct { uint32_t DEMCR; } host_core_debug_t;
typedef struct { uint32_t CTRL, CYCCNT; } host_dwt_t;
extern host_core_debug_t host_core_debug;
extern host_dwt_t host_dwt;
#define CoreDebug (&host_core_debug)
#define DWT (&host_dwt)
#define CoreDebug_DEMCR_TRCENA_Msk (1U << 24)
#define DWT_CTRL_CYCCNTENA_Msk 1U
#define SystemCoreClock 8000000U
#define uwTick host_tick
#define __get_PRIMASK() 0U
#define __disable_irq() ((void)0)
#define __set_PRIMASK(value) ((void)(value))
#define __DMB() __asm__ volatile ("" ::: "memory")
typedef struct { uint32_t APB1ENR, APB2ENR, CSR, CR; } RCC_TypeDef;
typedef struct { uint32_t KR, PR, RLR, SR; } IWDG_TypeDef;
typedef struct { uint32_t CR; } DBGMCU_TypeDef;
typedef struct { uint32_t PSC, ARR, CCR4, CCMR2, CCER, EGR, CR1; } TIM_TypeDef;
typedef struct { volatile uint32_t SR, DR, BRR, CR1, CR2, CR3; } USART_TypeDef;
extern RCC_TypeDef host_rcc;
extern IWDG_TypeDef host_iwdg;
extern DBGMCU_TypeDef host_dbgmcu;
extern TIM_TypeDef host_tim4;
extern USART_TypeDef host_usart1;
#define RCC (&host_rcc)
#define IWDG (&host_iwdg)
#define DBGMCU (&host_dbgmcu)
#define TIM4 (&host_tim4)
#define USART1 (&host_usart1)
#define USART1_IRQn 37
#define __NVIC_PRIO_BITS 4U
#define USART_SR_PE (1U << 0)
#define USART_SR_FE (1U << 1)
#define USART_SR_NE (1U << 2)
#define USART_SR_ORE (1U << 3)
#define USART_SR_RXNE (1U << 5)
#define USART_SR_TXE (1U << 7)
#define USART_CR1_RE (1U << 2)
#define USART_CR1_TE (1U << 3)
#define USART_CR1_RXNEIE (1U << 5)
#define USART_CR1_TXEIE (1U << 7)
#define USART_CR1_UE (1U << 13)
#define RCC_APB2ENR_USART1EN (1U << 14)
#define RCC_APB2ENR_IOPCEN (1U << 4)
#define RCC_APB1ENR_TIM4EN (1U << 2)
#define RCC_CR_HSION 1U
#define RCC_CR_HSIRDY (1U << 1)
#define RCC_CSR_RMVF (1U << 24)
#define RCC_CSR_PINRSTF (1U << 26)
#define RCC_CSR_PORRSTF (1U << 27)
#define RCC_CSR_SFTRSTF (1U << 28)
#define RCC_CSR_IWDGRSTF (1U << 29)
#define RCC_CSR_WWDGRSTF (1U << 30)
#define RCC_CSR_LPWRRSTF (1U << 31)
#define DBGMCU_CR_DBG_IWDG_STOP (1U << 8)
#define TIM_CCMR2_OC4M_2 (1U << 14)
#define TIM_CCMR2_OC4M_1 (1U << 13)
#define TIM_CCER_CC4E (1U << 12)
#define TIM_EGR_UG 1U
#define TIM_CR1_CEN 1U
extern uint32_t host_tick;
extern uint16_t host_adc[16];
extern uint8_t host_adc_fail[16], host_eeprom[256];
/* A working probe's raw code flickers. With this set, each conversion of the left probe moves one count up or
 * down in turn, which leaves the firmware's filtered value where it was. */
extern int host_adc_flicker;
/* The model-lost stop compares the readings with a thermal model, so it rightly rejects a fixture whose
 * temperatures jump or follow the heater with no lag. Such a fixture sets this; test_heat_model.c, whose ovens
 * have lags, never does. */
extern int host_model_lost_off;
/* Set by tests whose subject starts at the profile's clock: it then starts with the profile, without preheat. */
extern int host_preheat_off;
extern unsigned host_eeprom_reads, host_eeprom_writes, host_resets;
extern unsigned host_adc_polls, host_eeprom_timeout, host_eeprom_len;
extern int host_eeprom_fail, host_eeprom_hang;
extern unsigned host_usart_priority;
extern int host_usart_irq_enabled;
void host_usart_stall(int stalled);
int host_usart_step(void);
void host_usart_receive(uint8_t byte, uint32_t sr);
extern unsigned host_usart_sr_reads, host_usart_dr_reads;
extern uint32_t host_usart_dr_cr1;
uint32_t host_usart_read_sr(void);
uint32_t host_usart_read_dr(void);
#define SERIAL_READ_SR() host_usart_read_sr()
#define SERIAL_READ_DR() host_usart_read_dr()
void NVIC_DisableIRQ(int irq);
unsigned NVIC_GetEnableIRQ(int irq);
void NVIC_ClearPendingIRQ(int irq);
void NVIC_SetPriority(int irq, unsigned priority);
void NVIC_EnableIRQ(int irq);
extern uint8_t host_lcd[8][128];
extern unsigned host_lcd_writes, host_lcd_writes_at_erase;

#define HOST_FLASH_BASE 0x0801F000U
#define HOST_FLASH_SIZE 4096U
#define FLASH_BANK_1 1U
#define FLASH_TYPEERASE_PAGES 0U
#define FLASH_TYPEPROGRAM_HALFWORD 1U
typedef struct { uint32_t TypeErase, Banks, PageAddress, NbPages; } FLASH_EraseInitTypeDef;
/* The chip's flash size register, in KB. */
extern uint16_t host_flash_size_kb;
#define FLASH_SIZE_DATA_REGISTER ((uintptr_t)&host_flash_size_kb)
extern uint8_t host_flash[HOST_FLASH_SIZE];
extern unsigned host_flash_ops, host_flash_cut_at, host_flash_erases, host_flash_programs;
extern unsigned host_flash_corrupt_program, host_flash_fail_program;
extern uint32_t host_flash_last_erase, host_flash_last_program;
extern int host_flash_locked, host_flash_fail_unlock, host_flash_fail_erase;
extern int host_flash_cut_erase_tail, host_flash_heat_low_at_erase;
extern unsigned host_heat_on_writes, host_heat_off_writes, host_flash_heat_off_writes_at_erase;
extern void (*host_flash_power_cut)(void);
void host_flash_reset_controller(void);
extern void (*host_flash_during_erase)(void);
extern void (*host_flash_during_program)(uint16_t value);
extern void (*host_flash_on_read)(void);
const uint8_t *host_flash_address(uint32_t address);
#define STORAGE_FLASH_ADDRESS(address) host_flash_address(address)
HAL_StatusTypeDef HAL_FLASH_Unlock(void);
HAL_StatusTypeDef HAL_FLASH_Lock(void);
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *, uint32_t *);
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t, uint32_t, uint64_t);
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
