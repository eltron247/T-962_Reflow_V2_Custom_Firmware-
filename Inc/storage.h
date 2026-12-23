#ifndef STORAGE_H
#define STORAGE_H

#include "main.h"
#include <stdint.h>

#define STORAGE_EEPROM_TOTAL_SIZE_BYTES 256U
#define STORAGE_DIAG_TEST_LEN           8U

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

int storage_read_settings(uint8_t *dst, uint32_t len);
int storage_write_settings(const uint8_t *src, uint32_t len);

const storage_status_t *storage_get_status(void);
void storage_diag_reset(void);
uint8_t storage_diag_has_run(void);
int storage_diag_test(void);

#endif
