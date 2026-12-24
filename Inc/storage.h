#ifndef STORAGE_H
#define STORAGE_H

#include <stdbool.h>
#include <stdint.h>

#define STORAGE_EEPROM_TOTAL_SIZE_BYTES 256U
#define STORAGE_DUMP_CHUNK_BYTES 8U
/* HAL's fixed BUSY timeout is 25 ms. Allow for tick granularity and overhead. */
#define STORAGE_DUMP_BUDGET_MS 30U

bool storage_read_dump_chunk(uint16_t offset, uint8_t data[STORAGE_DUMP_CHUNK_BYTES]);
#define STORAGE_DIAG_TEST_LEN           8U

/* The store is the last four 1 KB pages of the 128 KB flash. The linker script keeps the program below it, and
 * the image marker (storage.c) carries these two values for the script that flashes the image. */
#define STORAGE_STORE_ADDR 0x0801F000U
#define STORAGE_STORE_SIZE 0x1000U
/* A chip that reports less flash than this gets no store write. */
#define STORAGE_FLASH_MIN_KB 128U

#define SETTINGS_PAGE_SIZE   1024U
#define SETTINGS_SLOT_A_ADDR STORAGE_STORE_ADDR
#define SETTINGS_SLOT_B_ADDR (STORAGE_STORE_ADDR + SETTINGS_PAGE_SIZE)
#define SETTINGS_FLASH_BODY_SIZE 44U
/* The optional extension after a settings record's valid mark: 20 bytes and their CRC-32. */
#define SETTINGS_FLASH_TAIL_SIZE 24U
#define PROFILE_SLOT_A_ADDR (STORAGE_STORE_ADDR + 2U * SETTINGS_PAGE_SIZE)
#define PROFILE_SLOT_B_ADDR (STORAGE_STORE_ADDR + 3U * SETTINGS_PAGE_SIZE)
#define PROFILE_FLASH_BODY_SIZE 956U

typedef enum
{
    STORAGE_SAVE_FAILED,
    STORAGE_SAVE_WRITTEN,
    STORAGE_SAVE_UNCHANGED
} storage_save_result_t;

/* Scope a serial save to a control-cycle deadline. End reports lateness only. */
bool storage_serial_save_begin(uint32_t deadline, bool profile_record);
bool storage_serial_save_end(void);

typedef bool (*storage_record_check_t)(const void *data);

typedef struct
{
    int last_result;
    uint8_t last_op;
    uint16_t last_offset;
    uint16_t last_dev_addr;
    uint16_t last_mem_addr;
    uint16_t last_len;
    uint16_t mismatch_index;
    uint8_t expected;
    uint8_t actual;
} storage_status_t;

int storage_read_bytes(uint16_t base_addr, uint8_t *dst, uint32_t len);
int storage_write_bytes(uint16_t base_addr, const uint8_t *src, uint32_t len);

bool storage_load_record(uint32_t slot_a, uint32_t version, void *data,
                         storage_record_check_t check);
storage_save_result_t storage_save_record(uint32_t slot_a, uint32_t version,
                                          const void *data, storage_record_check_t check);
/* A record may carry an extension with its own CRC-32 in the same page. The record's valid mark commits both.
 * Firmware that does not know the extension reads the record as before. */
bool storage_load_extension(uint32_t slot_a, uint32_t version, void *extension, uint32_t len);
storage_save_result_t storage_save_record_with_extension(uint32_t slot_a, uint32_t version, const void *data,
                                                         const void *extension, uint32_t extension_len,
                                                         storage_record_check_t check);
int storage_write_flash_page(uint32_t address, const void *body, uint32_t len,
                             uint16_t valid_mark);

/* The flash size the chip reports, in KB. When it is too small every write above returns a failure. */
uint16_t storage_flash_size_kb(void);
bool storage_flash_too_small(void);

const storage_status_t *storage_get_status(void);
void storage_diag_reset(void);
uint8_t storage_diag_has_run(void);
int storage_diag_test(void);

#endif
