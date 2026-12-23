#include "storage.h"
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

static void storage_set_verify_mismatch(uint16_t index, uint8_t expected, uint8_t actual)
{
    g_storage_status.mismatch_index = index;
    g_storage_status.expected = expected;
    g_storage_status.actual = actual;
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
 *   - 16-bit internal word address corrupts low-address writes.
 *
 * Treat the installed EEPROM as a 256-byte, single-address, 8-bit-addressed
 * device. This keeps all persistence strictly in the external EEPROM and does
 * not use STM32 flash as a fallback.
 */
#define EEPROM_BASE_ADDR        (0x50U << 1)
#define EEPROM_PAGE_SIZE        8U
#define EEPROM_TIMEOUT_MS       100U
#define EEPROM_WRITE_DELAY_MS   10U

static const uint16_t g_diag_test_addrs[] = {
    0x0000U, /* read-only sanity check */
    0x0060U, /* write/read/restore test outside firmware settings/profile slots */
    0x00D0U  /* write/read/restore test inside upper EEPROM range */
};
static uint8_t g_diag_test_index = 0U;
static uint8_t g_diag_has_run = 0U;
static uint8_t g_diag_scan_done = 0U;
static uint8_t g_diag_pattern_toggle = 0U;

static uint16_t storage_device_addr_for_offset(uint16_t offset)
{
    (void)offset;
    return EEPROM_BASE_ADDR;
}

static uint16_t storage_mem_addr_for_offset(uint16_t offset)
{
    return (uint16_t)(offset & 0x00FFU);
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
    uint32_t offset = 0U;

    if ((src == NULL) || ((uint32_t)base_addr + len > STORAGE_EEPROM_TOTAL_SIZE_BYTES))
    {
        return -1;
    }

    while (offset < len)
    {
        uint16_t absolute_addr = (uint16_t)(base_addr + offset);
        uint16_t page_offset = (uint16_t)(absolute_addr % EEPROM_PAGE_SIZE);
        uint16_t page_remaining = (uint16_t)(EEPROM_PAGE_SIZE - page_offset);
        uint16_t chunk = (uint16_t)(len - offset);

        if (chunk > page_remaining)
        {
            chunk = page_remaining;
        }

        {
            uint16_t dev_addr = storage_device_addr_for_offset(absolute_addr);
            uint16_t mem_addr = storage_mem_addr_for_offset(absolute_addr);

            if (HAL_I2C_Mem_Write(&hi2c1,
                                  dev_addr,
                                  mem_addr,
                                  I2C_MEMADD_SIZE_8BIT,
                                  (uint8_t *)&src[offset],
                                  chunk,
                                  EEPROM_TIMEOUT_MS) != HAL_OK)
            {
                storage_set_status(-2, 'W', absolute_addr, dev_addr, mem_addr, chunk);
                return -1;
            }

            storage_set_status(0, 'W', absolute_addr, dev_addr, mem_addr, chunk);
        }

        HAL_Delay(EEPROM_WRITE_DELAY_MS);

        {
            uint8_t verify[EEPROM_PAGE_SIZE];
            uint16_t dev_addr = storage_device_addr_for_offset(absolute_addr);
            uint16_t mem_addr = storage_mem_addr_for_offset(absolute_addr);

            if (HAL_I2C_Mem_Read(&hi2c1,
                                 dev_addr,
                                 mem_addr,
                                 I2C_MEMADD_SIZE_8BIT,
                                 verify,
                                 chunk,
                                 EEPROM_TIMEOUT_MS) != HAL_OK)
            {
                storage_set_status(-3, 'V', absolute_addr, dev_addr, mem_addr, chunk);
                return -1;
            }

            if (memcmp(verify, &src[offset], chunk) != 0)
            {
                storage_set_status(-4, 'V', absolute_addr, dev_addr, mem_addr, chunk);
                for (uint16_t i = 0U; i < chunk; i++)
                {
                    if (verify[i] != src[offset + i])
                    {
                        storage_set_verify_mismatch((uint16_t)(absolute_addr + i), src[offset + i], verify[i]);
                        break;
                    }
                }
                return -1;
            }

            storage_set_status(0, 'V', absolute_addr, dev_addr, mem_addr, chunk);
        }

        offset += chunk;
    }

    return 0;
}

void storage_diag_reset(void)
{
    g_diag_test_index = 0U;
    g_diag_has_run = 0U;
    g_diag_scan_done = 0U;
    g_diag_pattern_toggle = 0U;
    memset(&g_storage_status, 0, sizeof(g_storage_status));
}

uint8_t storage_diag_has_run(void)
{
    return g_diag_has_run;
}

static int storage_diag_write_restore(uint16_t test_addr)
{
    uint8_t before[STORAGE_DIAG_TEST_LEN];
    uint8_t pattern[STORAGE_DIAG_TEST_LEN];
    uint8_t after[STORAGE_DIAG_TEST_LEN];
    uint8_t base = (g_diag_pattern_toggle == 0U) ? 0x5AU : 0xA5U;

    for (uint8_t i = 0U; i < STORAGE_DIAG_TEST_LEN; i++)
    {
        pattern[i] = (uint8_t)(base ^ (uint8_t)(i * 0x11U));
    }
    g_diag_pattern_toggle ^= 1U;

    if (storage_read_bytes(test_addr, before, STORAGE_DIAG_TEST_LEN) != 0)
    {
        storage_set_status(-5, 'T', test_addr, storage_device_addr_for_offset(test_addr), storage_mem_addr_for_offset(test_addr), STORAGE_DIAG_TEST_LEN);
        return -1;
    }

    if (storage_write_bytes(test_addr, pattern, STORAGE_DIAG_TEST_LEN) != 0)
    {
        return -1;
    }

    if (storage_read_bytes(test_addr, after, STORAGE_DIAG_TEST_LEN) != 0)
    {
        storage_set_status(-6, 'T', test_addr, storage_device_addr_for_offset(test_addr), storage_mem_addr_for_offset(test_addr), STORAGE_DIAG_TEST_LEN);
        (void)storage_write_bytes(test_addr, before, STORAGE_DIAG_TEST_LEN);
        return -1;
    }

    if (memcmp(after, pattern, STORAGE_DIAG_TEST_LEN) != 0)
    {
        storage_set_status(-7, 'T', test_addr, storage_device_addr_for_offset(test_addr), storage_mem_addr_for_offset(test_addr), STORAGE_DIAG_TEST_LEN);
        for (uint8_t i = 0U; i < STORAGE_DIAG_TEST_LEN; i++)
        {
            if (after[i] != pattern[i])
            {
                storage_set_verify_mismatch((uint16_t)(test_addr + i), pattern[i], after[i]);
                break;
            }
        }
        (void)storage_write_bytes(test_addr, before, STORAGE_DIAG_TEST_LEN);
        return -1;
    }

    if (storage_write_bytes(test_addr, before, STORAGE_DIAG_TEST_LEN) != 0)
    {
        return -1;
    }

    storage_set_status(0, 'T', test_addr, storage_device_addr_for_offset(test_addr), storage_mem_addr_for_offset(test_addr), STORAGE_DIAG_TEST_LEN);
    return 0;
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

    if (test_addr == 0x0000U)
    {
        uint8_t buf[STORAGE_DIAG_TEST_LEN];
        if (storage_read_bytes(test_addr, buf, STORAGE_DIAG_TEST_LEN) != 0)
        {
            storage_set_status(-5, 'T', test_addr, storage_device_addr_for_offset(test_addr), storage_mem_addr_for_offset(test_addr), STORAGE_DIAG_TEST_LEN);
            return -1;
        }
        storage_set_status(0, 'T', test_addr, storage_device_addr_for_offset(test_addr), storage_mem_addr_for_offset(test_addr), STORAGE_DIAG_TEST_LEN);
        return 0;
    }

    return storage_diag_write_restore(test_addr);
}

int storage_read_settings(uint8_t *dst, uint32_t len)
{
    return storage_read_bytes(0x0000U, dst, len);
}

int storage_write_settings(const uint8_t *src, uint32_t len)
{
    return storage_write_bytes(0x0000U, src, len);
}
