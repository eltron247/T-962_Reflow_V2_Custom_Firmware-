#include "main.h"
#include "serial_log.h"
#include "storage.h"
#include <string.h>

GPIO_TypeDef host_gpio[3] = {{.IDR = 0xffff}, {.IDR = 0xffff}, {.IDR = 0xffff}};
ADC_HandleTypeDef hadc1;
I2C_HandleTypeDef hi2c1;
RCC_TypeDef host_rcc = {.CR = RCC_CR_HSION | RCC_CR_HSIRDY};
IWDG_TypeDef host_iwdg;
DBGMCU_TypeDef host_dbgmcu;
TIM_TypeDef host_tim4;
USART_TypeDef host_usart1;
uint32_t host_tick;
host_core_debug_t host_core_debug;
host_dwt_t host_dwt;
uint16_t host_adc[16];
uint8_t host_adc_fail[16], host_eeprom[256];
unsigned host_eeprom_reads, host_eeprom_writes, host_resets;
unsigned host_adc_polls, host_eeprom_timeout, host_eeprom_len;
int host_eeprom_fail, host_eeprom_hang;
unsigned host_usart_priority;
int host_usart_irq_enabled;
static int usart_stalled;
unsigned host_usart_sr_reads, host_usart_dr_reads;
uint32_t host_usart_dr_cr1;
static int usart_sr_read;

void NVIC_DisableIRQ(int irq) { if (irq == USART1_IRQn) host_usart_irq_enabled = 0; }
unsigned NVIC_GetEnableIRQ(int irq) { return irq == USART1_IRQn && host_usart_irq_enabled; }
void NVIC_ClearPendingIRQ(int irq) {}
void NVIC_SetPriority(int irq, unsigned priority)
{
    if (irq == USART1_IRQn)
        host_usart_priority = priority;
}
void NVIC_EnableIRQ(int irq)
{
    if (irq != USART1_IRQn)
        return;
    host_usart_irq_enabled = 1;
    if ((USART1->CR1 & USART_CR1_RXNEIE) && (USART1->SR & USART_SR_RXNE))
        USART1_IRQHandler();
}

void host_usart_stall(int stalled)
{
    usart_stalled = stalled;
    USART1->SR = stalled ? 0U : USART_SR_TXE;
}

uint32_t host_usart_read_sr(void)
{
    ++host_usart_sr_reads;
    usart_sr_read = 1;
    return USART1->SR;
}

uint32_t host_usart_read_dr(void)
{
    ++host_usart_dr_reads;
    host_usart_dr_cr1 = USART1->CR1;
    USART1->SR &= ~USART_SR_RXNE;
    if (usart_sr_read)
        USART1->SR &= ~(USART_SR_ORE | USART_SR_NE | USART_SR_FE | USART_SR_PE);
    usart_sr_read = 0;
    return USART1->DR;
}

void host_usart_receive(uint8_t byte, uint32_t sr)
{
    usart_sr_read = 0;
    USART1->DR = byte;
    USART1->SR = sr;
    USART1_IRQHandler();
}

int host_usart_step(void)
{
    if (usart_stalled)
        return -1;
    USART1->SR |= USART_SR_TXE;
    if (!host_usart_irq_enabled || !(USART1->CR1 & USART_CR1_TXEIE))
        return -1;
    USART1->DR = 0x100U;
    USART1_IRQHandler();
    if (USART1->DR == 0x100U)
        return -1;
    USART1->SR &= ~USART_SR_TXE;
    return (int)USART1->DR;
}

uint8_t host_lcd[8][128];
unsigned host_lcd_writes, host_lcd_writes_at_erase;
static uint8_t lcd_page[2], lcd_column[2];

static void lcd_latch(void)
{
    uint32_t pins = GPIOC->ODR;
    uint8_t data = (uint8_t)pins; /* LCD DB0 through DB7 are PC0 through PC7. */
    for (unsigned chip = 0; chip < 2; ++chip) {
        if (!(pins & (chip == 0 ? LCD_CSA_Pin : LCD_CSB_Pin)))
            continue;
        if (pins & LCD_RS_Pin) {
            ++host_lcd_writes;
            host_lcd[lcd_page[chip]][64U * chip + lcd_column[chip]] = data;
            lcd_column[chip] = (lcd_column[chip] + 1U) & 63U;
        } else if ((data & 0xF8U) == 0xB8U) {
            lcd_page[chip] = data & 7U;
        } else if ((data & 0xC0U) == 0x40U) {
            lcd_column[chip] = data & 63U;
        }
    }
}

uint8_t host_flash[HOST_FLASH_SIZE] = {[0 ... HOST_FLASH_SIZE - 1] = 0xFF};
uint16_t host_flash_size_kb = 128;
unsigned host_flash_ops, host_flash_cut_at, host_flash_erases, host_flash_programs;
unsigned host_flash_corrupt_program, host_flash_fail_program;
uint32_t host_flash_last_erase, host_flash_last_program;
int host_flash_locked = 1, host_flash_fail_unlock, host_flash_fail_erase;
int host_flash_cut_erase_tail, host_flash_heat_low_at_erase;
unsigned host_heat_on_writes, host_heat_off_writes, host_flash_heat_off_writes_at_erase;
void (*host_flash_power_cut)(void);
void (*host_flash_during_erase)(void);
void (*host_flash_during_program)(uint16_t value);
void (*host_flash_on_read)(void);

void host_flash_reset_controller(void)
{
    host_flash_locked = 1;
    host_flash_during_erase = host_flash_on_read = NULL;
    host_flash_during_program = NULL;
    host_flash_cut_at = 0;
    host_flash_ops = 0;
    host_flash_erases = 0;
    host_flash_programs = 0;
    host_flash_last_erase = 0;
    host_flash_last_program = 0;
    host_flash_corrupt_program = 0;
    host_flash_fail_program = 0;
    host_flash_fail_unlock = 0;
    host_flash_fail_erase = 0;
}

static int flash_cut_here(void)
{
    return ++host_flash_ops == host_flash_cut_at;
}

const uint8_t *host_flash_address(uint32_t address)
{
    if (flash_cut_here())
        host_flash_power_cut();
    if (host_flash_on_read)
        host_flash_on_read();
    return host_flash + (address - HOST_FLASH_BASE);
}

HAL_StatusTypeDef HAL_FLASH_Unlock(void)
{
    if (flash_cut_here())
        host_flash_power_cut();
    if (host_flash_fail_unlock)
        return HAL_ERROR;
    host_flash_locked = 0;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASH_Lock(void)
{
    if (flash_cut_here())
        host_flash_power_cut();
    host_flash_locked = 1;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *erase, uint32_t *page_error)
{
    uint32_t address = erase->PageAddress;
    if (host_flash_locked || erase->TypeErase != FLASH_TYPEERASE_PAGES ||
        erase->Banks != FLASH_BANK_1 || erase->NbPages != 1 ||
        address < HOST_FLASH_BASE || address >= HOST_FLASH_BASE + HOST_FLASH_SIZE ||
        address % SETTINGS_PAGE_SIZE != 0)
        return HAL_ERROR;

    ++host_flash_erases;
    if (host_flash_during_erase)
        host_flash_during_erase();
    host_lcd_writes_at_erase = host_lcd_writes;
    host_flash_last_erase = address;
    host_flash_heat_low_at_erase = (HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin) == 0U;
    host_flash_heat_off_writes_at_erase = host_heat_off_writes;
    *page_error = address;
    uint8_t *page = host_flash + (address - HOST_FLASH_BASE);
    if (flash_cut_here()) {
        if (host_flash_cut_erase_tail)
            page += SETTINGS_PAGE_SIZE / 2U;
        memset(page, 0xFF, SETTINGS_PAGE_SIZE / 2U);
        host_flash_power_cut();
    }
    if (host_flash_fail_erase)
        return HAL_ERROR;
    memset(page, 0xFF, SETTINGS_PAGE_SIZE);
    *page_error = UINT32_MAX;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uint32_t address, uint64_t value)
{
    if (host_flash_locked || type != FLASH_TYPEPROGRAM_HALFWORD || value > UINT16_MAX ||
        address < HOST_FLASH_BASE || address >= HOST_FLASH_BASE + HOST_FLASH_SIZE ||
        (address & 1U) != 0U)
        return HAL_ERROR;
    uint8_t *bytes = host_flash + (address - HOST_FLASH_BASE);
    if (bytes[0] != 0xFF || bytes[1] != 0xFF)
        return HAL_ERROR;

    if (host_flash_during_program)
        host_flash_during_program((uint16_t)value);
    ++host_flash_programs;
    host_flash_last_program = address;
    int cut = flash_cut_here();
    if (cut)
        value |= 0xAAAAU; /* Program a subset of the intended zero bits. */
    if (host_flash_programs == host_flash_fail_program)
        return HAL_ERROR;
    if (host_flash_programs == host_flash_corrupt_program)
        value |= value + 1U; /* Leave the first intended zero bit erased. */
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    if (cut)
        host_flash_power_cut();
    return HAL_OK;
}

uint32_t HAL_GetTick(void) { return host_tick; }
void HAL_Delay(uint32_t ms) { host_tick += ms; }
void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *config) {}
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state)
{
    if (state == GPIO_PIN_SET) {
        if (port == HEAT_CTRL_GPIO_Port && pin == HEAT_CTRL_Pin)
            ++host_heat_on_writes;
        port->ODR |= pin;
    } else {
        if (port == LCD_E_GPIO_Port && pin == LCD_E_Pin && (port->ODR & pin))
            lcd_latch();
        if (port == HEAT_CTRL_GPIO_Port && pin == HEAT_CTRL_Pin)
            ++host_heat_off_writes;
        port->ODR &= ~pin;
    }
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
    ++host_adc_polls;
    return host_adc_fail[adc->channel] ? HAL_ERROR : HAL_OK;
}
int host_adc_flicker;
int host_model_lost_off;
bool __real_heat_model_lost(void);
bool __wrap_heat_model_lost(void) { return !host_model_lost_off && __real_heat_model_lost(); }
int host_preheat_off;
bool __real_control_preheated(float rise_c_s);
bool __wrap_control_preheated(float rise_c_s)
{
    return host_preheat_off || __real_control_preheated(rise_c_s);
}
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef *adc)
{
    static uint32_t held = UINT32_MAX;
    static int phase;
    uint32_t code = host_adc[adc->channel];

    if (!host_adc_flicker || adc->channel != ADC_CHANNEL_0 || code >= 4094U)
        return code;
    if (code != held) {
        /* A new reading is exact, so a filter that starts on it starts where the test put it. */
        held = code;
        phase = 0;
        return code;
    }
    phase ^= 1;
    return phase ? code + 1U : code ? code - 1U : code;
}
HAL_StatusTypeDef HAL_I2C_IsDeviceReady(I2C_HandleTypeDef *i2c, uint16_t addr, uint32_t tries, uint32_t timeout)
{
    return addr == (0x50U << 1) ? HAL_OK : HAL_ERROR;
}
HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *i2c, uint16_t addr, uint16_t offset,
                                  uint16_t format, uint8_t *data, uint16_t len, uint32_t timeout)
{
    ++host_eeprom_reads;
    host_eeprom_timeout = timeout;
    host_eeprom_len = len;
    if (host_eeprom_hang)
        host_tick += timeout + 1U;
    if (host_eeprom_fail || host_eeprom_hang || addr != (0x50U << 1) ||
        format != I2C_MEMADD_SIZE_8BIT || offset + len > sizeof host_eeprom)
        return HAL_ERROR;
    memcpy(data, host_eeprom + offset, len);
    return HAL_OK;
}
HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *i2c, uint16_t addr, uint16_t offset,
                                   uint16_t format, uint8_t *data, uint16_t len, uint32_t timeout)
{
    ++host_eeprom_writes;
    if (offset + len > sizeof host_eeprom)
        return HAL_ERROR;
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
