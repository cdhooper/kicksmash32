/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2024.
 *
 * ---------------------------------------------------------------------
 *
 * Config area management (non-volatile storage)
 */

#ifndef _CONFIG_H
#define _CONFIG_H

#include "smash_cmd.h"

#define CF_OEWE_PIN_SHOW    0x00000001  // Show measured speed of OEWE pin test
#define CF_POWER_OFF_OLD    0x00000002  // Old Amiga power off scheme
#define CF_OE_GATE          0x00000004  // Has output enable OR gate
#define CF_NO_RAPID_RESET   0x00000008  // Disable rapid reset -> long reset
#define CF_IS_KS16          0x00000010  // Board is Kicksmash16 variant

typedef struct {
    uint32_t    magic;      // Structure magic
    uint32_t    crc;        // Structure CRC
    uint16_t    size;       // Structure size in bytes
    uint8_t     valid;      // Structure record is valid
    uint8_t     version;    // Structure version
    bank_info_t bi;         // Flash bank information
    uint8_t     ee_mode;    // Flash mode (0=32-bit, 1=16-bit, 2=16-bit hi)
    char        name[16];   // Unique name for this board
    uint8_t     led_level;  // Power LED brightness (0 to 100)
    uint8_t     board_rev;  // Board revision
    uint8_t     unused[25]; // Unused
    uint32_t    seq;        // Record sequence number (newest is highest)
    uint32_t    flags;      // Runtime flags
    uint8_t     nv_mem[32]; // Non-volatile storage for Amiga
} config_t;

extern config_t config;

#define BOARD_STATE_ALERT       0x00000001  // Alert condition
#define BOARD_STATE_STANDALONE  0x00000002  // Board is stand-alone
#define BOARD_STATE_OFF         0x00000004  // Amiga is powered off
#define BOARD_STATE_IN_RESET    0x00000008  // Amiga is in reset
#define BOARD_STATE_NO_KBRST    0x00000010  // KBRST not connected
#define BOARD_STATE_NO_A17      0x00000020  // A17 not connected
#define BOARD_STATE_NO_A18      0x00000040  // A18 not connected
#define BOARD_STATE_NO_A19      0x00000080  // A19 not connected
#define BOARD_STATE_NO_FLASH0   0x00000100  // Flash0 bad/missing
#define BOARD_STATE_NO_FLASH1   0x00000200  // Flash1 bad/missing
#define BOARD_STATE_BAD_FLASH   0x00000400  // Flash ID test failed
#define BOARD_STATE_NO_A20      0x00000800  // A20 not connected (Kicksmash16)
extern uint32_t board_state;

void config_updated(void);
void config_poll(void);
void config_read(void);

int  config_set_bank_name(uint bank, const char *comment);
int  config_set_bank_longreset(uint8_t *banks);
int  config_set_bank_merge(uint bank_start, uint bank_end, uint flag_unmerge);
uint config_check_bank_merge(uint bank_start, uint bank_end, uint flag_unmerge,
                             uint *badbank);
#define BANK_MERGE_ERR_MERGED     1  // Bank is already merged
#define BANK_MERGE_ERR_NOT_MERGED 2  // Bank is not merged
#define BANK_MERGE_ERR_PARTIAL    3  // Range is not one whole merged group
int  config_set_bank(uint bank, uint set_cur, uint set_poweron, uint set_reset);
void config_bank_show(void);
void config_name(const char *name);
void config_set_led(uint value);

#define STM32FLASH_FLAG_AUTOERASE 1

#endif /* _CONFIG_H */
