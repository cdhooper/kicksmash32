/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2024.
 *
 * ---------------------------------------------------------------------
 *
 * Kicksmash flash identify, read, write, and erase routines, shared by
 * smash, smashtool, and the ROM Switcher.
 *
 * None of these routines print anything. Status is returned to the caller,
 * and details of a failure are left in flash_diag for the caller to report.
 */

#ifndef _SMASH_FLASH_H
#define _SMASH_FLASH_H

#ifndef ROM_BASE
#define ROM_BASE         0x00f80000  /* Base address of Kickstart ROM */
#endif
#ifndef ROM_WINDOW_SIZE
#define ROM_WINDOW_SIZE  (512 << 10) /* 512 KB */
#endif

/* Define to record the flash command sequence (debug) */
#undef DEBUG_FLASH_SEQUENCE

typedef struct {
    uint16_t cb_chipid;   // Chip id code
    uint8_t  cb_bbnum;    // Boot block number (0=Bottom boot)
    uint8_t  cb_bsize;    // Common block size in Kwords (typical 32K)
    uint8_t  cb_ssize;    // Boot block sector size in Kwords (typical 4K)
    uint8_t  cb_map;      // Boot block sector erase map
} chip_blocks_t;

/*
 * Details of the most recent flash operation, for the caller to report.
 */
typedef struct {
    /* write_to_flash() failure */
    uint     fd_bank;          // Bank being programmed
    uint     fd_addr;          // Address within the bank
    uint32_t fd_readback;      // Value read back from flash
    uint32_t fd_expected;      // Value which was to be programmed

    /* flash_id() */
    int      fd_id_rc_cmd;     // Status of the flash ID command
    int      fd_id_rc_read;    // Status of returning flash to read mode
    uint     fd_id_mode;       // 16 or 32 (detected flash width)
    uint     fd_id_bad;        // Non-zero if the ID values were unexpected
    uint32_t fd_id_data[32];   // Raw ID data read from flash
} flash_diag_t;

/*
 * Progress callback for long operations. It is called between flash
 * operations, when flash is in normal read mode and the current bank is
 * restored, so it may update the display and check for user abort.
 * done and total are in bytes. Return 0 to continue, or a non-zero status
 * to stop the operation, which then returns that status.
 */
typedef uint (*flash_progress_t)(uint done, uint total, void *arg);

/* flash_layout() status */
#define FLASH_LAYOUT_OK          0
#define FLASH_LAYOUT_UNKNOWN1    1  // Device 1 not recognized
#define FLASH_LAYOUT_UNKNOWN2    2  // Device 2 not recognized
#define FLASH_LAYOUT_INCOMPAT    3  // Devices have different block layout

extern flash_diag_t flash_diag;
extern uint8_t      flag_conservative_mode;
extern uint32_t     rom_header_expected;

#ifdef DEBUG_FLASH_SEQUENCE
extern uint32_t flash_debugdata[8];
extern uint32_t flash_debugaddr[8];
extern uint8_t  flash_debugcount;
#endif

const char          *ee_id_string(uint32_t id);
const chip_blocks_t *get_chip_block_info(uint32_t chipid);
uint  flash_layout(uint32_t dev1, uint32_t dev2, uint mode,
                   const chip_blocks_t **cbp);
void  rom_get_normal(void);

/* These must be called with interrupts and data cache disabled */
int   flash_cmd_core(uint32_t cmd, void *arg, uint argsize);
int   flash_read_mode(uint expect_rom_signature);

int   flash_id(uint32_t *dev1, uint32_t *dev2, uint *mode);
uint  read_from_flash(uint bank, uint addr, void *buf, uint len);
uint  write_to_flash(uint bank, uint addr, void *buf, uint len);
uint  erase_flash_block(uint bank, uint addr);
uint  get_flash_bsize(const chip_blocks_t *cb, uint flash_addr);
void  flash_erase_bounds(const chip_blocks_t *cb, uint bank,
                         uint *addr, uint *len);
uint  flash_erase_range(const chip_blocks_t *cb, uint bank, uint addr,
                        uint len, flash_progress_t progress, void *arg);

#ifdef ROMFS
void  smash_flash_ram_relocate(uintptr_t ram_base, uintptr_t rom_start);
#endif

#endif /* _SMASH_FLASH_H */
