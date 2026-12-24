#include "storage.h"
#include "board.h"
#include "control.h"
#include "profiles.h"
#include "serial_log.h"
#include "supervisor.h"
#include <string.h>

extern I2C_HandleTypeDef hi2c1;

static storage_status_t g_storage_status = {0};

/* The image marker, which the flash script reads at file offset 0x110 to learn where this image keeps its store:
 * "T962", the store's address and size, and the NOT of the XOR of those three. The linker script places it at
 * 0x08000110, just after the vector table. */
#define IMAGE_MARKER_MAGIC 0x32363954U
const uint32_t storage_image_marker[4] __attribute__((section(".image_marker"), used)) = {
    IMAGE_MARKER_MAGIC, STORAGE_STORE_ADDR, STORAGE_STORE_SIZE,
    ~(IMAGE_MARKER_MAGIC ^ STORAGE_STORE_ADDR ^ STORAGE_STORE_SIZE)
};
_Static_assert(STORAGE_STORE_SIZE == 4U * SETTINGS_PAGE_SIZE, "the store is four pages");

uint16_t storage_flash_size_kb(void)
{
    return *(const volatile uint16_t *)FLASH_SIZE_DATA_REGISTER;
}

bool storage_flash_too_small(void)
{
    return storage_flash_size_kb() < STORAGE_FLASH_MIN_KB;
}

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

/* Both record formats are version, sequence, payload, CRC-32, valid mark.
 * The words use the STM32's little-endian byte order, as in settings v9.
 */
#define RECORD_HEADER_SIZE (2U * sizeof(uint32_t))
#define RECORD_OVERHEAD (RECORD_HEADER_SIZE + sizeof(uint32_t))
#define RECORD_VALID_MARK 0xA55AU
#define MAX_FLASH_BODY_SIZE PROFILE_FLASH_BODY_SIZE

#define FLASH_ERASE_MAX_US 40000U
#define FLASH_HALFWORD_MAX_US 70U
#define FLASH_CHARGE_MS(body_size) \
    ((FLASH_ERASE_MAX_US + ((body_size) / 2U + 1U) * FLASH_HALFWORD_MAX_US + 999U) / 1000U)

_Static_assert(PROFILE_FLASH_BODY_SIZE % 2U == 0U, "unaligned profile record");
_Static_assert(PROFILE_FLASH_BODY_SIZE + sizeof(uint16_t) <= SETTINGS_PAGE_SIZE, "profile record too large");
_Static_assert(SETTINGS_FLASH_BODY_SIZE <= MAX_FLASH_BODY_SIZE, "settings record too large");
_Static_assert(FLASH_CHARGE_MS(SETTINGS_FLASH_BODY_SIZE) == 42U, "settings charge changed");
_Static_assert(FLASH_CHARGE_MS(PROFILE_FLASH_BODY_SIZE) == 74U, "profile charge changed");
/* A stored heat model adds 12 halfwords, under 1 ms. */
_Static_assert(FLASH_CHARGE_MS(SETTINGS_FLASH_BODY_SIZE + SETTINGS_FLASH_TAIL_SIZE) == 43U,
               "settings charge with its extension changed");
_Static_assert(SETTINGS_FLASH_BODY_SIZE + sizeof(uint16_t) + SETTINGS_FLASH_TAIL_SIZE <= SETTINGS_PAGE_SIZE,
               "settings extension too large");

static uint8_t g_record_body[MAX_FLASH_BODY_SIZE];
static bool serial_save, serial_save_late;
static uint32_t serial_save_deadline;

static uint32_t flash_body_size(uint32_t address)
{
    switch (address)
    {
        case SETTINGS_SLOT_A_ADDR:
        case SETTINGS_SLOT_B_ADDR:
            return SETTINGS_FLASH_BODY_SIZE;
        case PROFILE_SLOT_A_ADDR:
        case PROFILE_SLOT_B_ADDR:
            return PROFILE_FLASH_BODY_SIZE;
        default:
            return 0U;
    }
}

static uint32_t flash_tail_size(uint32_t address)
{
    return address == SETTINGS_SLOT_A_ADDR || address == SETTINGS_SLOT_B_ADDR ? SETTINGS_FLASH_TAIL_SIZE : 0U;
}

static bool flash_allowed(void)
{
    const profile_status_t *profile = profiles_get_status();
    return !(HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin) &&
           !profile->active && !profile->paused && !control_get_status()->enabled &&
           supervisor_stop()->cause == STOP_NONE &&
           (RCC->CR & (RCC_CR_HSION | RCC_CR_HSIRDY)) == (RCC_CR_HSION | RCC_CR_HSIRDY);
}

static bool serial_flash_ready(uint32_t now, uint32_t charge)
{
    flash_reservation_t status = supervisor_flash_status(now, charge);
    if (status == FLASH_REFUSED)
        return false;
    serial_save_late = status == FLASH_LATE || (int32_t)(now - serial_save_deadline) >= 0;
    return !serial_save_late;
}

bool storage_serial_save_begin(uint32_t deadline, bool profile_record)
{
    serial_save_deadline = deadline;
    serial_save_late = false;
    serial_save = true;
    uint32_t charge = FLASH_CHARGE_MS(profile_record ? PROFILE_FLASH_BODY_SIZE :
                                      SETTINGS_FLASH_BODY_SIZE + SETTINGS_FLASH_TAIL_SIZE);
    return flash_allowed() && serial_flash_ready(HAL_GetTick(), charge);
}

bool storage_serial_save_end(void)
{
    serial_save = false;
    return serial_save_late;
}

static bool program_halfwords(uint32_t address, const uint8_t *bytes, uint32_t len)
{
    for (uint32_t i = 0; i < len; i += 2U)
    {
        uint16_t halfword = (uint16_t)bytes[i] | ((uint16_t)bytes[i + 1U] << 8);
        bool rx_enabled = serial_rx_before_flash();
        HAL_StatusTypeDef status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, address + i, halfword);
        serial_rx_after_flash(rx_enabled);
        if (status != HAL_OK)
            return false;
    }
    return true;
}

static int write_page(uint32_t address, const void *body, uint32_t len, const uint8_t *tail,
                      uint32_t tail_len, uint16_t valid_mark)
{
    int result = -1;
    if (len == 0U || len != flash_body_size(address) || (tail_len && tail_len != flash_tail_size(address)) ||
        body == NULL || valid_mark == UINT16_MAX || !flash_allowed() || storage_flash_too_small())
        goto lock;
    uint32_t tail_address = address + len + sizeof(uint16_t);

    /* DS5319 (STM32F103x8/xB): 40 ms max erase plus 70 us per halfword,
     * including the commit mark. Round up: settings 42 ms (43 with a stored heat model), profiles 74 ms.
     * IWDG minimum is 64 x (1249 + 1) / 60000 Hz = 1.333 s. The supervisor
     * caps elapsed time plus reserved stalls at 500 ms since the last feed,
     * leaving room for the 250 ms control cadence and sensing within the
     * 1000 ms cycle limit. CRC and payload checks run before the reservation
     * with SysTick running, so their CPU time is included in elapsed time.
     * The writer never feeds the IWDG.
     */
    uint32_t now = HAL_GetTick();
    uint32_t charge = FLASH_CHARGE_MS(len + tail_len);
    if ((serial_save && !serial_flash_ready(now, charge)) ||
        !supervisor_reserve_flash_time(now, charge))
        goto lock;
    if (HAL_FLASH_Unlock() != HAL_OK)
        goto lock;

    /* SysTick interrupts coalesce while code fetches from busy flash.
     * CYCCNT continues counting while the core is stalled.
     */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    uint32_t flash_ticks = HAL_GetTick();
    uint32_t flash_cycles = DWT->CYCCNT;

    FLASH_EraseInitTypeDef erase = {
        .TypeErase = FLASH_TYPEERASE_PAGES,
        .Banks = FLASH_BANK_1,
        .PageAddress = address,
        .NbPages = 1U
    };
    uint32_t page_error;
    board_heat_off();
    bool rx_enabled = serial_rx_before_flash();
    HAL_StatusTypeDef status = HAL_FLASHEx_Erase(&erase, &page_error);
    serial_rx_after_flash(rx_enabled);
    if (status != HAL_OK || page_error != UINT32_MAX)
        goto finished;

    if (!program_halfwords(address, body, len) || !program_halfwords(tail_address, tail, tail_len))
        goto finished;

    const uint8_t *flash = STORAGE_FLASH_ADDRESS(address);
    if (memcmp(flash, body, len) != 0 || flash[len] != 0xFFU || flash[len + 1U] != 0xFFU ||
        (tail_len && memcmp(STORAGE_FLASH_ADDRESS(tail_address), tail, tail_len) != 0))
        goto finished;

    /* The verified commit mark decides which record the loader will use. */
    rx_enabled = serial_rx_before_flash();
    (void)HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, address + len, valid_mark);
    serial_rx_after_flash(rx_enabled);

    flash = STORAGE_FLASH_ADDRESS(address);
    if (flash[len] == (uint8_t)valid_mark && flash[len + 1U] == (uint8_t)(valid_mark >> 8) &&
        memcmp(flash, body, len) == 0)
        result = 0;

finished:
    {
        uint32_t elapsed = (DWT->CYCCNT - flash_cycles) / (SystemCoreClock / 1000U);
        uint32_t primask = __get_PRIMASK();
        __disable_irq();
        uint32_t observed = HAL_GetTick() - flash_ticks;
        if (elapsed > observed)
            uwTick += elapsed - observed;
        __set_PRIMASK(primask);
    }

lock:
    if (HAL_FLASH_Lock() != HAL_OK)
        result = -1;
    return result;
}

int storage_write_flash_page(uint32_t address, const void *body, uint32_t len,
                             uint16_t valid_mark)
{
    return write_page(address, body, len, NULL, 0U, valid_mark);
}

static uint32_t record_crc(const uint8_t *bytes, uint32_t len)
{
    uint32_t crc = UINT32_MAX;
    for (uint32_t i = 0; i < len; ++i)
    {
        crc ^= bytes[i];
        for (unsigned j = 0; j < 8U; ++j)
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0U);
    }
    return ~crc;
}

static bool record_is_valid(const uint8_t *record, uint32_t len, uint32_t version,
                            storage_record_check_t check)
{
    uint16_t mark;
    uint32_t stored_version, crc;
    uint32_t crc_offset = len - sizeof(crc);
    memcpy(&mark, record + len, sizeof(mark));
    memcpy(&stored_version, record, sizeof(stored_version));
    memcpy(&crc, record + crc_offset, sizeof(crc));
    return mark == RECORD_VALID_MARK && stored_version == version &&
           crc == record_crc(record, crc_offset) &&
           (check == NULL || check(record + RECORD_HEADER_SIZE));
}

static const uint8_t *newest_record(uint32_t slot_a, uint32_t slot_b, uint32_t len,
                                    uint32_t version, storage_record_check_t check,
                                    uint32_t *target, uint32_t *sequence)
{
    const uint8_t *a = STORAGE_FLASH_ADDRESS(slot_a);
    const uint8_t *b = STORAGE_FLASH_ADDRESS(slot_b);
    bool valid_a = record_is_valid(a, len, version, check);
    bool valid_b = record_is_valid(b, len, version, check);
    uint32_t seq_a, seq_b;
    memcpy(&seq_a, a + sizeof(uint32_t), sizeof(seq_a));
    memcpy(&seq_b, b + sizeof(uint32_t), sizeof(seq_b));

    /* Serial number comparison also handles wrap from UINT32_MAX to zero. */
    if (valid_b && (!valid_a || seq_b - seq_a < 0x80000000U))
    {
        *target = slot_a;
        *sequence = seq_b + 1U;
        return b;
    }
    *target = valid_a ? slot_b : slot_a;
    *sequence = valid_a ? seq_a + 1U : 1U;
    return valid_a ? a : NULL;
}

static uint32_t second_slot(uint32_t slot_a)
{
    switch (slot_a)
    {
        case SETTINGS_SLOT_A_ADDR: return SETTINGS_SLOT_B_ADDR;
        case PROFILE_SLOT_A_ADDR: return PROFILE_SLOT_B_ADDR;
        default: return 0U;
    }
}

bool storage_load_record(uint32_t slot_a, uint32_t version, void *data,
                         storage_record_check_t check)
{
    uint32_t slot_b = second_slot(slot_a);
    if (slot_b == 0U)
        return false;

    uint32_t len = flash_body_size(slot_a);
    uint32_t target, sequence;
    const uint8_t *record = newest_record(slot_a, slot_b, len, version, check, &target, &sequence);
    if (record == NULL)
        return false;

    memcpy(data, record + RECORD_HEADER_SIZE, len - RECORD_OVERHEAD);
    return true;
}

/* The extension after this record, or NULL when the page holds none with a good CRC. */
static const uint8_t *record_extension(const uint8_t *record, uint32_t len, uint32_t extension_len)
{
    const uint8_t *extension = record + len + sizeof(uint16_t);
    uint32_t crc;
    memcpy(&crc, extension + extension_len, sizeof(crc));
    return crc == record_crc(extension, extension_len) ? extension : NULL;
}

bool storage_load_extension(uint32_t slot_a, uint32_t version, void *extension, uint32_t len)
{
    uint32_t slot_b = second_slot(slot_a);
    if (slot_b == 0U || len + sizeof(uint32_t) != flash_tail_size(slot_a))
        return false;

    uint32_t record_len = flash_body_size(slot_a);
    uint32_t target, sequence;
    const uint8_t *record = newest_record(slot_a, slot_b, record_len, version, NULL, &target, &sequence);
    const uint8_t *stored = record ? record_extension(record, record_len, len) : NULL;
    if (stored == NULL)
        return false;

    memcpy(extension, stored, len);
    return true;
}

storage_save_result_t storage_save_record(uint32_t slot_a, uint32_t version,
                                          const void *data, storage_record_check_t check)
{
    return storage_save_record_with_extension(slot_a, version, data, NULL, 0U, check);
}

storage_save_result_t storage_save_record_with_extension(uint32_t slot_a, uint32_t version, const void *data,
                                                         const void *extension, uint32_t extension_len,
                                                         storage_record_check_t check)
{
    uint32_t slot_b = second_slot(slot_a);
    uint32_t tail_size = flash_tail_size(slot_a);
    if (slot_b == 0U || (check != NULL && !check(data)) ||
        (extension_len && extension_len + sizeof(uint32_t) != tail_size))
        return STORAGE_SAVE_FAILED;

    uint32_t len = flash_body_size(slot_a);
    uint32_t payload_len = len - RECORD_OVERHEAD;
    uint32_t target, sequence;
    const uint8_t *record = newest_record(slot_a, slot_b, len, version, check, &target, &sequence);
    if (record != NULL && memcmp(data, record + RECORD_HEADER_SIZE, payload_len) == 0)
    {
        const uint8_t *stored = tail_size ? record_extension(record, len, tail_size - sizeof(uint32_t)) : NULL;
        if (extension_len ? stored != NULL && memcmp(stored, extension, extension_len) == 0 : stored == NULL)
            return STORAGE_SAVE_UNCHANGED;
    }

    uint8_t *body = g_record_body;
    uint32_t header[] = {version, sequence};
    memcpy(body, header, sizeof(header));
    memcpy(body + RECORD_HEADER_SIZE, data, payload_len);
    uint32_t crc_offset = len - sizeof(uint32_t);
    uint32_t crc = record_crc(body, crc_offset);
    memcpy(body + crc_offset, &crc, sizeof(crc));
    uint8_t tail[SETTINGS_FLASH_TAIL_SIZE];
    if (extension_len)
    {
        memcpy(tail, extension, extension_len);
        crc = record_crc(tail, extension_len);
        memcpy(tail + extension_len, &crc, sizeof(crc));
    }
    return write_page(target, body, len, tail, extension_len ? tail_size : 0U, RECORD_VALID_MARK) == 0
           ? STORAGE_SAVE_WRITTEN : STORAGE_SAVE_FAILED;
}
