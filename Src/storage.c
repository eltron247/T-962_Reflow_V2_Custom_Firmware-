#include "storage.h"
#include "board.h"
#include "control.h"
#include "profiles.h"
#include "supervisor.h"
#include <string.h>

extern I2C_HandleTypeDef hi2c1;

static storage_status_t g_storage_status = {0};

static void storage_set_status(int result, uint8_t op, uint16_t offset, uint16_t dev_addr, uint16_t mem_addr, uint16_t len)
{
    g_storage_status.last_result = result;
    g_storage_status.last_op = op;
    g_storage_status.last_offset = offset;
    g_storage_status.last_dev_addr = dev_addr;
    g_storage_status.last_mem_addr = mem_addr;
    g_storage_status.last_len = len;
    g_storage_status.mismatch_index = 0U;
    g_storage_status.expected = 0U;
    g_storage_status.actual = 0U;
}

const storage_status_t *storage_get_status(void)
{
    return &g_storage_status;
}

static uint8_t storage_scan_eeprom_addresses(void)
{
    uint8_t mask = 0U;
    for (uint8_t i = 0U; i < 8U; i++)
    {
        uint16_t dev_addr = (uint16_t)(((uint16_t)0x50U + i) << 1);
        if (HAL_I2C_IsDeviceReady(&hi2c1, dev_addr, 2U, 20U) == HAL_OK)
        {
            mask |= (uint8_t)(1U << i);
        }
    }
    return mask;
}

/* Verified external EEPROM access mode for this stock controller board:
 *   - I2C ACK mask is 0x01: only 7-bit address 0x50 responds.
 *   - 8-bit internal word address works in the 0x00-0xFF range.
 *
 * Read the installed 256-byte EEPROM using 8-bit memory addresses.
 * The custom profile is only edited in RAM.
 */
#define EEPROM_BASE_ADDR        (0x50U << 1)
#define EEPROM_PAGE_SIZE        8U
#define EEPROM_TIMEOUT_MS       100U
static const uint16_t g_diag_test_addrs[] = {0x0000U, 0x0060U, 0x00D0U};
static uint8_t g_diag_test_index, g_diag_has_run, g_diag_scan_done;

static uint16_t storage_device_addr_for_offset(uint16_t offset)
{
    (void)offset;
    return EEPROM_BASE_ADDR;
}

static uint16_t storage_mem_addr_for_offset(uint16_t offset)
{
    return (uint16_t)(offset & 0x00FFU);
}

bool storage_read_dump_chunk(uint16_t offset, uint8_t data[STORAGE_DUMP_CHUNK_BYTES])
{
    return HAL_I2C_Mem_Read(&hi2c1, storage_device_addr_for_offset(offset),
                            storage_mem_addr_for_offset(offset), I2C_MEMADD_SIZE_8BIT,
                            data, STORAGE_DUMP_CHUNK_BYTES, 4U) == HAL_OK;
}

int storage_read_bytes(uint16_t base_addr, uint8_t *dst, uint32_t len)
{
    uint32_t offset = 0U;

    if ((dst == NULL) || ((uint32_t)base_addr + len > STORAGE_EEPROM_TOTAL_SIZE_BYTES))
    {
        return -1;
    }

    while (offset < len)
    {
        uint16_t absolute_addr = (uint16_t)(base_addr + offset);
        uint16_t page_remaining = (uint16_t)(EEPROM_PAGE_SIZE - (absolute_addr % EEPROM_PAGE_SIZE));
        uint16_t chunk = (uint16_t)(len - offset);

        if (chunk > page_remaining)
        {
            chunk = page_remaining;
        }

        {
            uint16_t dev_addr = storage_device_addr_for_offset(absolute_addr);
            uint16_t mem_addr = storage_mem_addr_for_offset(absolute_addr);

            if (HAL_I2C_Mem_Read(&hi2c1,
                                 dev_addr,
                                 mem_addr,
                                 I2C_MEMADD_SIZE_8BIT,
                                 &dst[offset],
                                 chunk,
                                 EEPROM_TIMEOUT_MS) != HAL_OK)
            {
                storage_set_status(-1, 'R', absolute_addr, dev_addr, mem_addr, chunk);
                return -1;
            }

            storage_set_status(0, 'R', absolute_addr, dev_addr, mem_addr, chunk);
        }

        offset += chunk;
    }

    return 0;
}

int storage_write_bytes(uint16_t base_addr, const uint8_t *src, uint32_t len)
{
    (void)src;
    storage_set_status(-1, 'W', base_addr, 0U, 0U, (uint16_t)len);
    return -1;
}

void storage_diag_reset(void)
{
    g_diag_test_index = 0U;
    g_diag_has_run = 0U;
    g_diag_scan_done = 0U;
    memset(&g_storage_status, 0, sizeof(g_storage_status));
}

uint8_t storage_diag_has_run(void)
{
    return g_diag_has_run;
}

int storage_diag_test(void)
{
    g_diag_has_run = 1U;

    if (g_diag_scan_done == 0U)
    {
        uint8_t mask = storage_scan_eeprom_addresses();
        g_diag_scan_done = 1U;
        storage_set_status(0, 'S', mask, 0U, 0U, 0U);
        return 0;
    }

    uint16_t test_addr = g_diag_test_addrs[g_diag_test_index];
    g_diag_test_index++;
    if (g_diag_test_index >= (sizeof(g_diag_test_addrs) / sizeof(g_diag_test_addrs[0])))
    {
        g_diag_test_index = 0U;
    }

    uint8_t buf[STORAGE_DIAG_TEST_LEN];
    return storage_read_bytes(test_addr, buf, sizeof buf);
}

/* Host tests supply a memory mapping for the same MCU addresses. */
#ifndef STORAGE_FLASH_ADDRESS
#define STORAGE_FLASH_ADDRESS(address) ((const uint8_t *)(uintptr_t)(address))
#endif

void storage_read_settings_page(uint32_t address, void *dst, uint32_t len)
{
    memcpy(dst, STORAGE_FLASH_ADDRESS(address), len);
}

int storage_write_settings_page(uint32_t address, const void *body, uint32_t len,
                                uint16_t valid_mark)
{
    int result = -1;
    const profile_status_t *profile = profiles_get_status();

    if ((address != SETTINGS_SLOT_A_ADDR && address != SETTINGS_SLOT_B_ADDR) ||
        body == NULL || len != SETTINGS_FLASH_BODY_SIZE || valid_mark == UINT16_MAX ||
        (HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin) != 0U ||
        profile->active || profile->paused || control_get_status()->enabled ||
        supervisor_stop()->cause != STOP_NONE ||
        (RCC->CR & (RCC_CR_HSION | RCC_CR_HSIRDY)) != (RCC_CR_HSION | RCC_CR_HSIRDY))
        goto lock;

    /* DS5319 (STM32F103x8/xB): 40 ms max page erase + (46 / 2) half-words
     * x 70 us max = 41.61 ms. IWDG minimum: 64 x (1249 + 1) / 60000 Hz
     * = 1.333 s. The supervisor allows a 1000 ms cycle. Charge 42 ms
     * per save even if SysTick loses ticks while flash stalls the CPU.
     * The write budget caps time since the last normal feed at 500 ms
     * through this write, leaving margin for the 250 ms control cadence
     * and sensing before the next feed. The write never feeds the IWDG.
     */
    if (!supervisor_reserve_flash_time(HAL_GetTick(), 42U) || HAL_FLASH_Unlock() != HAL_OK)
        goto lock;

    FLASH_EraseInitTypeDef erase = {
        .TypeErase = FLASH_TYPEERASE_PAGES,
        .Banks = FLASH_BANK_1,
        .PageAddress = address,
        .NbPages = 1U
    };
    uint32_t page_error;
    board_heat_off();
    if (HAL_FLASHEx_Erase(&erase, &page_error) != HAL_OK || page_error != UINT32_MAX)
        goto lock;

    const uint8_t *bytes = body;
    for (uint32_t i = 0; i < len; i += 2U)
    {
        uint16_t halfword = (uint16_t)bytes[i] | ((uint16_t)bytes[i + 1U] << 8);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, address + i, halfword) != HAL_OK)
            goto lock;
    }

    const uint8_t *flash = STORAGE_FLASH_ADDRESS(address);
    if (memcmp(flash, body, len) != 0 || flash[len] != 0xFFU || flash[len + 1U] != 0xFFU)
        goto lock;

    if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, address + len, valid_mark) != HAL_OK)
        goto lock;

    flash = STORAGE_FLASH_ADDRESS(address);
    if (flash[len] == (uint8_t)valid_mark && flash[len + 1U] == (uint8_t)(valid_mark >> 8) &&
        memcmp(flash, body, len) == 0)
        result = 0;

lock:
    if (HAL_FLASH_Lock() != HAL_OK)
        result = -1;
    return result;
}
