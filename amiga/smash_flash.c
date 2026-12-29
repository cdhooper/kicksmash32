/*
 * smash_flash
 * -----------
 * Kicksmash flash identify, read, write, and erase routines, shared by
 * smash, smashtool, and the ROM Switcher.
 *
 * Copyright 2024 Chris Hooper. This program and source may be used
 * and distributed freely, for any purpose which benefits the Amiga
 * community. Commercial use of the binary, source, or algorithms requires
 * prior written approval from Chris Hooper <amiga@cdh.eebugs.com>.
 * All redistributions must retain this Copyright notice.
 *
 * DISCLAIMER: THE SOFTWARE IS PROVIDED "AS-IS", WITHOUT ANY WARRANTY.
 * THE AUTHOR ASSUMES NO LIABILITY FOR ANY DAMAGE ARISING OUT OF THE USE
 * OR MISUSE OF THIS UTILITY OR INFORMATION REPORTED BY THIS UTILITY.
 *
 * None of these routines print anything. Status is returned to the caller,
 * and details of a failure are left in flash_diag.
 *
 * ROM Switcher (ROMFS) build
 * --------------------------
 * While Kicksmash is talking with the flash, or while another bank is
 * temporarily selected, the Kickstart ROM can't be read. Every routine
 * which runs during that time is marked TEXT_TO_RAM, which places it in
 * the section that the ROM Switcher copies to RAM. Those routines must
 * only call each other (all are in this file, so calls are PC-relative)
 * or RAM copies reached through function pointers (esend_cmd_core and
 * ecia_spin). They must not call library code (memcpy, 32-bit multiply
 * and divide helpers, etc), nor use constant tables, as those are in ROM.
 * Code outside this file reaches the RAM routines only through the
 * public wrappers below, which call through e_* function pointers that
 * smash_flash_ram_relocate() points at the RAM copy.
 */

#include <stdint.h>
#include <string.h>
#include "smash_cmd.h"
#include "sm_msg.h"
#include "cpu_control.h"
#include "smash_flash.h"

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(x) ((sizeof (x) / sizeof ((x)[0])))
#endif

#ifdef ROMFS
#define TEXT_TO_RAM    __attribute__((section(".text_to_ram")))
#define send_cmd_core  esend_cmd_core
#define cia_spin       ecia_spin
#define RAM_FN(name)   ram_##name   // Implementation copied to RAM
#define RAM_STATIC     static
#else
#define TEXT_TO_RAM
#define RAM_FN(name)   name
#define RAM_STATIC
#endif

flash_diag_t flash_diag;
uint8_t      flag_conservative_mode = 0;
uint32_t     rom_header_expected;
static uint8_t flag_flash_write_bug = 1;

#ifdef DEBUG_FLASH_SEQUENCE
uint32_t flash_debugdata[8];
uint32_t flash_debugaddr[8];
uint8_t  flash_debugcount;
#endif

typedef struct {
    uint32_t ci_id;       // Vendor code
    char     ci_dev[16];  // ID string for display
} chip_ids_t;
static const chip_ids_t chip_ids[] = {
    { 0x000122D2, "M29F160FT" },   // AMD+others 2MB top boot
    { 0x000122D8, "M29F160FB" },   // AMD+others 2MB bottom boot
    { 0x000122D6, "M29F800FT" },   // AMD+others 1MB top boot
    { 0x00012258, "M29F800FB" },   // AMD+others 1MB bottom boot
    { 0x00012223, "M29F400FT" },   // AMD+others 512K top boot
    { 0x000122ab, "M29F400FB" },   // AMD+others 512K bottom boot
    { 0x000422d2, "M29F160TE" },   // Fujitsu 2MB top boot
    { 0x000422D8, "M29F160TB" },   // Fujitsu 2MB bottom boot
    { 0x00c222D6, "MX29F800CT" },  // Macronix 1MB top boot
    { 0x00c22258, "MX29F800CB" },  // Macronix 1MB bottom boot
    { 0x00c222c4, "MX29LV160CT" }, // Macronix 2MB top boot
    { 0x00c22249, "MX29LV160CB" }, // Macronix 2MB bottom boot
    { 0x002022cc, "M29F160BT" },   // ST-Micro 2MB top boot
    { 0x0020224b, "M29F160BB" },   // ST-Micro 2MB bottom boot
    { 0x002022c4, "M29W160ET" },   // ST-Micro 2MB top boot
    { 0x00202249, "M29W160EB" },   // ST-Micro 2MB bottom boot
    { 0x00000000, "Unknown" },     // Must remain last
};

static const chip_blocks_t chip_blocks[] = {
    { 0x22D2, 31, 32, 4, 0x71 },  // 01110001 8K 4K 4K 16K (top)
    { 0x22D8,  0, 32, 4, 0x1d },  // 00011101 16K 4K 4K 8K (bottom)
    { 0x22D6, 15, 32, 4, 0x71 },  // 01110001 8K 4K 4K 16K (top)
    { 0x2258,  0, 32, 4, 0x1d },  // 00011101 16K 4K 4K 8K (bottom)
    { 0x22CC, 31, 32, 4, 0x71 },  // 01110001 8K 4K 4K 16K (top)
    { 0x224B,  0, 32, 4, 0x1d },  // 00011101 16K 4K 4K 8K (bottom)
    { 0x22C4, 15, 32, 4, 0x71 },  // 01110001 8K 4K 4K 16K (top)
    { 0x2249,  0, 32, 4, 0x1d },  // 00011101 16K 4K 4K 8K (bottom)
    { 0x0000,  0, 32, 4, 0x1d },  // Default to bottom boot
};

const chip_blocks_t *
get_chip_block_info(uint32_t chipid)
{
    uint16_t cid = (uint16_t) chipid;
    uint pos;

    /* Search for exact match */
    for (pos = 0; pos < ARRAY_SIZE(chip_blocks) - 1; pos++)
        if (chip_blocks[pos].cb_chipid == cid)
            break;

    return (&chip_blocks[pos]);
}

const char *
ee_id_string(uint32_t id)
{
    uint pos;

    for (pos = 0; pos < ARRAY_SIZE(chip_ids) - 1; pos++)
        if (chip_ids[pos].ci_id == id)
            break;

    if (pos == ARRAY_SIZE(chip_ids) - 1) {
        uint16_t cid = id & 0xffff;
        for (pos = 0; pos < ARRAY_SIZE(chip_ids) - 1; pos++)
            if ((chip_ids[pos].ci_id & 0xffff) == cid)
                break;
    }
    return (chip_ids[pos].ci_dev);
}

/*
 * flash_layout
 * ------------
 * Determine the erase block layout from the flash device IDs reported by
 * flash_id(). Returns FLASH_LAYOUT_OK and sets *cbp on success.
 */
uint
flash_layout(uint32_t dev1, uint32_t dev2, uint mode, const chip_blocks_t **cbp)
{
    const chip_blocks_t *cb;
    const chip_blocks_t *cb2;

    *cbp = NULL;
    if (strcmp(ee_id_string(dev1), "Unknown") == 0)
        return (FLASH_LAYOUT_UNKNOWN1);
    if ((mode == 32) && (strcmp(ee_id_string(dev2), "Unknown") == 0))
        return (FLASH_LAYOUT_UNKNOWN2);

    cb = get_chip_block_info(dev1);
    if (mode == 32) {
        cb2 = get_chip_block_info(dev2);
        if ((cb->cb_bbnum != cb2->cb_bbnum) ||
            (cb->cb_bsize != cb2->cb_bsize) ||
            (cb->cb_ssize != cb2->cb_ssize) ||
            (cb->cb_map != cb2->cb_map)) {
            return (FLASH_LAYOUT_INCOMPAT);
        }
    }
    *cbp = cb;
    return (FLASH_LAYOUT_OK);
}

/*
 * rom_get_normal() records the first longword of the running Kickstart
 * ROM, which flash_read_mode() uses to tell that the ROM is readable again.
 */
void
rom_get_normal(void)
{
    rom_header_expected = *VADDR32(ROM_BASE);
}

/*
 * local_memcpy() is a copy which is safe to run from RAM (it doesn't
 * call library code).
 */
TEXT_TO_RAM
static void
local_memcpy(void *dst, const void *src, uint len)
{
    uint32_t       *dst32 = dst;
    const uint32_t *src32 = src;

    if ((((uintptr_t) dst | (uintptr_t) src) & 3) == 0) {
        /* fast mode: both buffers are 32-bit aligned */
        while (len >= 4) {
            *(dst32++) = *(src32++);
            len -= 4;
        }
    }
    if (len > 0) {
        uint8_t       *dst8 = (uint8_t *) dst32;
        const uint8_t *src8 = (const uint8_t *) src32;
        while (len > 0) {
            *(dst8++) = *(src8++);
            len--;
        }
    }
}

/*
 * flash_cmd_core
 * --------------
 * Must be called with interrupts and cache disabled
 *
 * This function will send a command to the flash after setting the
 * transaction up with the Kicksmash CPU.
 */
TEXT_TO_RAM
int
flash_cmd_core(uint32_t cmd, void *arg, uint argsize)
{
    uint32_t addr;
    uint32_t addrs[64];
    uint     retry = 0;
    uint     num_addr;
    uint     pos;
    int      rc;

    rc = send_cmd_core(cmd, arg, argsize, addrs, sizeof (addrs), &num_addr);
    if (rc != 0)
        goto flash_cmd_cleanup;

    /*
     * All Kicksmash flash commands have a similar sequence, where
     * the command is issued to Kicksmash, then Kicksmash will reply
     * with the sequence of addresses to blind read.
     * There is additional work for write and erase, where status must be
     * repeatedly read to poll flash state. It is left to the caller
     * to complete whatever additional polling is necessary and issue
     * the next command to Kicksmash.
     */
    num_addr /= 4;

    cia_spin(CIA_USEC(10));
    if (flag_conservative_mode)
        cia_spin(20);

    /*
     * Kicksmash turns each ROM read cycle after the first into a flash
     * WE strobe. On a 16-bit ROM bus (sm_rom_bus16), each address must
     * be generated with a single 16-bit read: a 32-bit read would be
     * split into two ROM bus cycles, giving the flash an extra write.
     *
     * Kicksmash might not notice the kick off read below, in which case
     * it takes the first address read as the kick off instead. That read
     * is then not a flash write, and returns the idle value which
     * Kicksmash drives on the data pins (all zeros, or all ones with
     * firmware older than 2.0) instead of the data being written. Retry
     * the first address until the write data is seen. Neither idle value
     * is the first data word of any flash command sequence.
     */
    addr = ROM_BASE + ((addrs[0] << smash_cmd_shift) & 0x7ffff);
    (void) *VADDR16(addr);  // Generate OE strobe to kick off DMA
    cia_spin(1);
    if (flag_conservative_mode)
        cia_spin(2);

    if (sm_rom_bus16) {
        for (pos = 0; pos < num_addr; pos++) {
            uint32_t addr = ROM_BASE + ((addrs[pos] << 1) & 0x7ffff);
            uint32_t val  = *VADDR16(addr);  // Generate address on the bus
            if ((pos == 0) && ((val == 0xffff) || (val == 0x0000))) {
                if (retry++ > 5) {
                    rc = MSG_STATUS_NO_REPLY; // Timed out waiting for Kicksmash
                    goto flash_cmd_cleanup;
                }
                pos--;
                continue;
            }
        }
    } else {
        for (pos = 0; pos < num_addr; pos++) {
            uint32_t addr = ROM_BASE + ((addrs[pos] << 2) & 0x7ffff);
            uint32_t val  = *VADDR32(addr);  // Generate address on the bus
            if ((pos == 0) && ((val == 0xffffffff) || (val == 0))) {
                if (retry++ > 5) {
                    rc = MSG_STATUS_NO_REPLY; // Timed out waiting for Kicksmash
                    goto flash_cmd_cleanup;
                }
#ifdef DEBUG_FLASH_SEQUENCE
                if (*ADDR32(0x77820) < retry)
                    *ADDR32(0x77820) = retry;
#endif
                pos--;
                continue;
            }
#ifdef DEBUG_FLASH_SEQUENCE
            /* Debug this particular command sequence */
            if ((cmd == KS_CMD_FLASH_ID) || (cmd == KS_CMD_FLASH_CMD)) {
                if (pos < ARRAY_SIZE(flash_debugdata)) {
                    *ADDR32(0x77800 + pos * 4) = addr;
                    *ADDR32(0x77810 + pos * 4) = val;
                    flash_debugdata[pos] = val;
                    flash_debugaddr[pos] = addr;
                    flash_debugcount = pos + 1;
                }
            }
#endif
        }
    }

flash_cmd_cleanup:
    cia_spin(1);
    if (rc != 0) {
        /* Attempt to drain data and wait for Kicksmash to enable flash */
        for (pos = 0; pos < 500; pos++) {
            (void) *VADDR32(ROM_BASE + 4);
            cia_spin(10);
        }
        /* Wait 10 ms longer */
        for (pos = 0; pos < 10; pos++)
            cia_spin(CIA_USEC(1000));
    }
    return (rc);
}

/*
 * rom_wait_normal() waits until ROM is back in normal mode.
 */
TEXT_TO_RAM
static uint
rom_wait_normal(void)
{
    uint timeout = 0;
    while (*VADDR32(ROM_BASE) != rom_header_expected) {
        if (timeout++ > 100)
            return (1);  // Took too long.
        cia_spin(10);
    }
    return (0);
}

/*
 * flash_read_mode() returns the flash to normal read mode.
 *
 * expect_rom_signature says whether to expect the Kickstart ROM signature
 * at offset 0.
 */
TEXT_TO_RAM
int
flash_read_mode(uint expect_rom_signature)
{
    uint count;
    uint pos;
    int rc = flash_cmd_core(KS_CMD_FLASH_READ, NULL, 0);
    if ((rc != 0) || (expect_rom_signature && rom_wait_normal()))  {
        /* Try harder to restore flash to normal read mode */
        for (count = 0; count < 10; count++) {
            for (pos = 0; pos < 10; pos++)
                (void) *VADDR16(ROM_BASE + 8);
            cia_spin(CIA_USEC(1000));
            if ((flash_cmd_core(KS_CMD_FLASH_READ, NULL, 0) == 0) &&
                ((expect_rom_signature == 0) || (rom_wait_normal() == 0))) {
                rc = 0;
                break;
            }
        }
    }
    return (rc);
}

TEXT_TO_RAM
static uint
send_cmd_core_retry(uint16_t cmd, void *arg, uint16_t arglen,
                    void *reply, uint replymax, uint *replyalen)
{
    uint rc;
    uint tries = 5;

    do {
        rc = send_cmd_core(cmd, arg, arglen, reply, replymax, replyalen);
        if ((rc != 0) &&
            (cmd != KS_CMD_FLASH_READ) && (cmd != KS_CMD_FLASH_CMD) &&
            (cmd != KS_CMD_FLASH_ERASE) && (cmd != KS_CMD_FLASH_WRITE)) {
            flash_read_mode(1);
        }
        if ((rc != MSG_STATUS_BAD_CRC) &&
            (rc != MSG_STATUS_NO_REPLY) &&
            (rc != KS_STATUS_CRC)) {
            break;
        }
    } while (--tries > 0);
    return (rc);
}

/*
 * flash_id_data
 * -------------
 * Put flash in identify mode, capture the ID data, and return flash to
 * read mode. The status of each step is left in flash_diag.
 */
TEXT_TO_RAM
static int
RAM_FN(flash_id_data)(uint32_t *data, uint data_count)
{
    uint pos;
    int  rc1;
    int  rc2;

    SUPERVISOR_STATE_ENTER();
    INTERRUPTS_DISABLE();
    CACHE_DISABLE_DATA();
    MMU_DISABLE();

#undef TEST_CMD_FLASH_CMD
#ifdef TEST_CMD_FLASH_CMD
    uint32_t values[] = { 0x00555, 0x002aa, 0x00555,
                          0x00aa00aa, 0x00550055, 0x00900090 };
    rc1 = flash_cmd_core(KS_CMD_FLASH_CMD, values, sizeof (values));
#else
    rc1 = flash_cmd_core(KS_CMD_FLASH_ID, NULL, 0);
#endif
    /* Workaround for cold STM32 not releasing OEWE in time */
    (void) *VADDR16(ROM_BASE + 32);
    (void) *VADDR16(ROM_BASE + 36);
    (void) *VADDR16(ROM_BASE + 40);
    (void) *VADDR16(ROM_BASE + 44);
    cia_spin(CIA_USEC(5));

    /* Get flash ID data */
    for (pos = 0; pos < data_count; pos++)
        data[pos] = *VADDR32(ROM_BASE + pos * 4);

    rc2 = flash_read_mode(1);

    CACHE_FLUSH();
    MMU_RESTORE();
    CACHE_RESTORE_STATE();
    INTERRUPTS_ENABLE();
    SUPERVISOR_STATE_EXIT();

    flash_diag.fd_id_rc_cmd  = rc1;
    flash_diag.fd_id_rc_read = rc2;
    return (rc1 ? rc1 : rc2);
}

/*
 * flash_rd() reads one flash unit at the specified CPU address. On a
 * 16-bit ROM bus (sm_rom_bus16), this must be a single 16-bit read: a
 * 32-bit read is split into two ROM bus cycles, and Kicksmash turns
 * every ROM read cycle following a flash command into a flash WE strobe.
 */
static inline __attribute__((always_inline)) uint32_t
flash_rd(uint addr)
{
    if (sm_rom_bus16)
        return (*VADDR16(addr));
    return (*VADDR32(addr));
}

TEXT_TO_RAM
static int
wait_for_flash_done(uint addr, uint erase_mode, uint32_t expected)
{
    uint32_t status;
    uint32_t cstatus = 0;
    uint32_t lstatus;
    uint     spins = erase_mode ? 1000000 : 50000; // 1 sec or 50ms
    uint     spin_count = 0;
    int      same_count = 0;
    int      see_fail_count = 0;

    if (sm_rom_bus16)
        expected &= 0xffff;  // Status is a single 16-bit flash word

    cia_spin(2);
    lstatus = flash_rd(addr);
    while (spin_count < spins) {
        status = flash_rd(addr);

        cstatus = status;
        /* Filter out checking of status which is already done */
        if (((cstatus ^ lstatus) & 0x0000ffff) == 0)
            cstatus &= ~0x0000ffff;
        if (((cstatus ^ lstatus) & 0xffff0000) == 0)
            cstatus &= ~0xffff0000;

        if (status == lstatus) {
            if (same_count++ >= 1) {
                /* Same for 2 tries */
                if (status == expected) {
                    return (0);  // Done
                }
                /* Something went wrong -- block protected? */
                return (MSG_STATUS_PRG_FAIL);
            }
        } else {
            same_count = 0;
            lstatus = status;
        }

        if (cstatus & (BIT(5) | BIT(5 + 16)))  // Program / erase failure
            if (see_fail_count++ > 5)
                break;
        __asm__ __volatile__("nop");
        cia_spin(1);
    }

    if (cstatus & (BIT(5) | BIT(5 + 16))) {
        /* Program / erase failure */
        return (MSG_STATUS_PRG_FAIL);
    }

    /* Program / erase timeout */
    return (MSG_STATUS_PRG_TMOUT);
}

/*
 * read_from_flash
 * ---------------
 * Copy len bytes from the specified address of a flash bank. The bank
 * is temporarily selected for the copy.
 */
TEXT_TO_RAM
RAM_STATIC uint
RAM_FN(read_from_flash)(uint bank, uint addr, void *buf, uint len)
{
    uint rc;
    uint rc2;
    uint16_t bankarg = bank;
    SUPERVISOR_STATE_ENTER();
    INTERRUPTS_DISABLE();
    CACHE_DISABLE_DATA();
    MMU_DISABLE();

    rc = send_cmd_core_retry(KS_CMD_BANK_SET | KS_BANK_SETTEMP,
                             &bankarg, sizeof (bankarg), NULL, 0, NULL);
    cia_spin(6);
    local_memcpy(buf, (void *) (ROM_BASE + addr), len);

    /* Don't OR status codes together; that produces a meaningless code */
    rc2 = send_cmd_core_retry(KS_CMD_BANK_SET | KS_BANK_UNSETTEMP,
                              &bankarg, sizeof (bankarg), NULL, 0, NULL);
    if (rc == 0)
        rc = rc2;
    cia_spin(CIA_USEC(1000));

    CACHE_FLUSH();
    MMU_RESTORE();
    CACHE_RESTORE_STATE();
    INTERRUPTS_ENABLE();
    SUPERVISOR_STATE_EXIT();
    return (rc);
}

/*
 * write_to_flash
 * --------------
 * Program len bytes at the specified address of a flash bank. The area
 * must have been previously erased. The bank is temporarily selected for
 * the write. On failure, details are left in flash_diag.
 */
TEXT_TO_RAM
RAM_STATIC uint
RAM_FN(write_to_flash)(uint bank, uint addr, void *buf, uint len)
{
    uint rc;
    uint rc2;
    uint xlen;
    uint cmd_tries = 0;
    uint write_tries = 0;
    uint8_t *xbuf = buf;
    uint16_t bankarg = bank;
    uint32_t fail_data = 0;
    uint32_t wdata = 0;
    uint16_t wdata16;
    uint unit = sm_rom_bus16 ? 2 : 4;  // Flash programming unit (bytes)

    SUPERVISOR_STATE_ENTER();
    INTERRUPTS_DISABLE();
    CACHE_DISABLE_DATA();
    MMU_DISABLE();

    /* Switch to flash bank to be programmed */
    rc = send_cmd_core_retry(KS_CMD_BANK_SET | KS_BANK_SETTEMP,
                             &bankarg, sizeof (bankarg), NULL, 0, NULL);
    cia_spin(CIA_USEC(100));
    if (rc != 0) {
        goto write_give_up;
    }

    /* Write flash data */
    while (len > 0) {
        xlen = len;
        if (xlen > unit)
            xlen = unit;

        /*
         * Always program a full flash unit (32-bit, or 16-bit on a 16-bit
         * ROM bus). A final partial value is padded with the bytes already
         * in flash, which programming leaves unchanged. This keeps the
         * comparison and status polling below from using bytes beyond the
         * end of the source buffer.
         */
        if (sm_rom_bus16) {
            if (xlen < 2)
                wdata16 = *VADDR16(ROM_BASE + addr);
            local_memcpy(&wdata16, xbuf, xlen);
            wdata = wdata16;
        } else {
            if (xlen < 4)
                wdata = *VADDR32(ROM_BASE + addr);
            local_memcpy(&wdata, xbuf, xlen);
        }

        /*
         * A typical Kickstart ROM has 0xffffffff values. This can
         * improve flash write performance by about 4%.
         */
        if (wdata == flash_rd(ROM_BASE + addr))
            goto skip_write;  // Destination already has value

        if (sm_rom_bus16)
            rc = flash_cmd_core(KS_CMD_FLASH_WRITE, &wdata16, sizeof (wdata16));
        else
            rc = flash_cmd_core(KS_CMD_FLASH_WRITE, &wdata, sizeof (wdata));
        if (rc != 0) {
            uint count;
            for (count = 0; count < 10; count++) {
                flash_rd(ROM_BASE + addr);  // Generate address for write
                cia_spin(10);
            }
            flash_read_mode(0);
            if (cmd_tries++ < 5)
                continue;  // Try again
            break;         // Give up
        }
        cmd_tries = 0;

        flash_rd(ROM_BASE + addr);  // Generate address for write
        flash_rd(ROM_BASE + addr);  // Generate address for write
        rc = wait_for_flash_done(ROM_BASE + addr, 0, wdata);
        if (rc != 0) {
            if (write_tries++ < 5) {
                /*
                 * Try again after forcing read mode and verifying that
                 * the same or more bits are set in the destination.
                 */
                flash_read_mode(1);  // Force "try hard"
                cia_spin(10);
                if ((wdata & flash_rd(ROM_BASE + addr)) == wdata) {
                    continue;  // Retry
                }
            }
            break;
        }
        if (flag_flash_write_bug &&
            ((addr & 0xff) == (sm_rom_bus16 ? 0xaa : 0x54))) {
            /*
             * 0x1554 (0xaaa on a 16-bit ROM bus) and variants.
             * Some flash parts have a bug where writes to the 0xAAA
             * offset and variants could get interpreted as a command,
             * potentially corrupting flash. Work around this by
             * stomping on the false "command" with a READ command.
             */
            flash_read_mode(0);
        }
        if (flag_conservative_mode &&
            ((flash_rd(ROM_BASE + addr) != wdata) ||
             (flash_rd(ROM_BASE + addr) != wdata))) {
            rc = MSG_STATUS_MISMATCH;
            break;
        }
        write_tries = 0;

skip_write:
        len  -= xlen;
        xbuf += xlen;
        addr += xlen;
    }
    cia_spin(CIA_USEC(10));
    if (rc != 0)
        fail_data = flash_rd(ROM_BASE + addr);

    /* Restore flash to read mode */
    rc2 = flash_read_mode(1);  // Force "try harder"
    if (rc == 0)
        rc = rc2;
    cia_spin(CIA_USEC(10));

write_give_up:
    /* Return to "current" flash bank */
    rc2 = send_cmd_core_retry(KS_CMD_BANK_SET | KS_BANK_UNSETTEMP,
                              &bankarg, sizeof (bankarg), NULL, 0, NULL);
    if (rc == 0)
        rc = rc2;
    cia_spin(CIA_USEC(1000));

    CACHE_FLUSH();
    MMU_RESTORE();
    CACHE_RESTORE_STATE();
    INTERRUPTS_ENABLE();
    SUPERVISOR_STATE_EXIT();

    if (rc != 0) {
        flash_diag.fd_bank     = bank;
        flash_diag.fd_addr     = addr;
        flash_diag.fd_readback = fail_data;
        flash_diag.fd_expected = wdata;
    }
    return (rc);
}

/*
 * erase_flash_block
 * -----------------
 * Erase the flash block which includes the specified address of a bank.
 */
TEXT_TO_RAM
RAM_STATIC uint
RAM_FN(erase_flash_block)(uint bank, uint addr)
{
    uint rc;
    uint rc1;
    uint count;
    uint cmd_tries = 0;
    uint erase_tries = 0;
    uint16_t bankarg = bank;

    SUPERVISOR_STATE_ENTER();
    INTERRUPTS_DISABLE();
    CACHE_DISABLE_DATA();
    MMU_DISABLE();

    /* Switch to flash bank to be erased */
    rc = send_cmd_core_retry(KS_CMD_BANK_SET | KS_BANK_SETTEMP,
                             &bankarg, sizeof (bankarg), NULL, 0, NULL);
    cia_spin(CIA_USEC(100));
    if (rc != 0)
        goto erase_give_up;  // Never erase if the bank could not be selected

    /* Send erase command */
try_erase_again:
    while (cmd_tries++ < 5) {
        rc = flash_cmd_core(KS_CMD_FLASH_ERASE, NULL, 0);
        if (rc == 0)
            break;
        for (count = 0; count < 10; count++) {
            flash_rd(ROM_BASE + addr);  // Generate address for erase
            cia_spin(5);
        }
        flash_read_mode(0);
    }

    if (rc == 0) {
        flash_rd(ROM_BASE + addr);  // Generate address for erase
        rc = wait_for_flash_done(ROM_BASE + addr, 1, 0xffffffff);
        if (rc != 0) {
            if (erase_tries++ < 5) {
                /*
                 * Try again after forcing read mode.
                 */
                (void) flash_read_mode(0);
                cia_spin(10);
                cmd_tries = 0;
                goto try_erase_again;
            }
        }
    }
    /* Restore flash to read mode */
    rc1 = flash_read_mode(1);  // Force "try harder"
    if (rc == 0)
        rc = rc1;

    cia_spin(CIA_USEC(10));

erase_give_up:
    /* Return to "current" flash bank */
    rc1 = send_cmd_core_retry(KS_CMD_BANK_SET | KS_BANK_UNSETTEMP,
                              &bankarg, sizeof (bankarg), NULL, 0, NULL);
    if (rc == 0)
        rc = rc1;
    cia_spin(CIA_USEC(1000));

    CACHE_FLUSH();
    MMU_RESTORE();
    CACHE_RESTORE_STATE();
    INTERRUPTS_ENABLE();
    SUPERVISOR_STATE_EXIT();
    return (rc);
}

#ifdef ROMFS
/*
 * Code outside the RAM copy reaches the RAM routines through these
 * pointers. Until smash_flash_ram_relocate() is called, they point at
 * the ROM copy.
 */
static int  (*e_flash_id_data)(uint32_t *data, uint data_count) =
            ram_flash_id_data;
static uint (*e_read_from_flash)(uint bank, uint addr, void *buf, uint len) =
            ram_read_from_flash;
static uint (*e_write_to_flash)(uint bank, uint addr, void *buf, uint len) =
            ram_write_to_flash;
static uint (*e_erase_flash_block)(uint bank, uint addr) =
            ram_erase_flash_block;

/*
 * smash_flash_ram_relocate
 * ------------------------
 * Point the RAM routine wrappers at the copy of the .text_to_ram section
 * at ram_base, which was copied from rom_start.
 */
void
smash_flash_ram_relocate(uintptr_t ram_base, uintptr_t rom_start)
{
#define RELOCATE(ptr, fn) ptr = (void *) (ram_base + ((uintptr_t) fn - rom_start))
    RELOCATE(e_flash_id_data,     ram_flash_id_data);
    RELOCATE(e_read_from_flash,   ram_read_from_flash);
    RELOCATE(e_write_to_flash,    ram_write_to_flash);
    RELOCATE(e_erase_flash_block, ram_erase_flash_block);
#undef RELOCATE
}

static int
flash_id_data(uint32_t *data, uint data_count)
{
    return (e_flash_id_data(data, data_count));
}

uint
read_from_flash(uint bank, uint addr, void *buf, uint len)
{
    return (e_read_from_flash(bank, addr, buf, len));
}

uint
write_to_flash(uint bank, uint addr, void *buf, uint len)
{
    return (e_write_to_flash(bank, addr, buf, len));
}

uint
erase_flash_block(uint bank, uint addr)
{
    return (e_erase_flash_block(bank, addr));
}
#endif /* ROMFS */

/*
 * flash_id
 * --------
 * Acquire the ID of the flash parts, which also determines whether flash
 * is operating in 16-bit or 32-bit mode. The raw ID data is left in
 * flash_diag. MSG_STATUS_BAD_DATA is returned if the ID values are not
 * as expected.
 */
int
flash_id(uint32_t *dev1, uint32_t *dev2, uint *mode)
{
    uint     is16 = 0;  // Flash is 16-bit
    uint32_t *data = flash_diag.fd_id_data;
    int      rc;

    *dev1 = 0;
    *dev2 = 0;
    flash_diag.fd_id_bad  = 0;
    flash_diag.fd_id_mode = 0;

    rc = flash_id_data(data, ARRAY_SIZE(flash_diag.fd_id_data));

    if (flash_diag.fd_id_rc_cmd == 0) {
        /*
         * Validation for a recognized flash device is done by
         * get_chip_block_info(). The code just needs to determine
         * whether it's a 16-bit or 32-bit device.
         */
        uint flash_mode;
        uint16_t device;
        const chip_blocks_t *cb;

        if ((data[0x0] != 0x00000000) && (data[0x0] != 0xffffffff) &&
            (data[0x1] != 0x00000000) && (data[0x1] != 0xffffffff) &&
            (data[0x2] == 0x00000000) &&
            ((uint16_t) data[0x1] == (data[1] >> 16))) {
            /* flash is 32-bit */
            flash_mode = 32;
            device = data[1] & 0xffff;
            cb = get_chip_block_info(device);
            if ((cb->cb_chipid == 0) ||  // Unknown chip
                (data[0x4] != data[0x0]) || (data[0x5] != data[0x1]) ||
                (data[0x8] != data[0x0]) || (data[0x9] != data[0x1]) ||
                (data[0xc] != data[0x0]) || (data[0xd] != data[0x1])) {
                flash_diag.fd_id_bad = 1;
                rc = MSG_STATUS_BAD_DATA;  // Unexpected ID values
            }
        } else {
            /* flash is 16-bit */
            flash_mode = 16;
            is16 = 1;
            device = data[0] & 0xffff;
            cb = get_chip_block_info(device);
            if ((cb->cb_chipid == 0) ||  // Unknown chip
                (data[0x2] != data[0x0]) || (data[0x3] != data[0x1]) ||
                (data[0x4] != data[0x0]) || (data[0x5] != data[0x1]) ||
                (data[0x6] != data[0x0]) || (data[0x7] != data[0x1])) {
                flash_diag.fd_id_bad = 1;
                rc = MSG_STATUS_BAD_DATA;  // Unexpected ID values
            }
        }
        flash_diag.fd_id_mode = flash_mode;
        if (mode != NULL)
            *mode = flash_mode;

        if ((flash_mode == 16) || sm_rom_bus16)
            smash_cmd_shift = 1;
        else
            smash_cmd_shift = 2;
    }
    if (is16) {
        /*
         * 16-bit flash: each 32-bit read holds two consecutive flash
         * words, so data[0] is the manufacturer (high) and device (low).
         */
        *dev1 = data[0];
        *dev2 = 0;
    } else {
        *dev1 = (data[0] << 16) | ((uint16_t) data[1]);
        *dev2 = (data[0] & 0xffff0000) | (data[1] >> 16);
    }

    return (rc);
}

/*
 * get_flash_bsize
 * ---------------
 * Return the size in bytes of the erase block which includes the
 * specified flash address (bank * ROM_WINDOW_SIZE + offset).
 */
uint
get_flash_bsize(const chip_blocks_t *cb, uint flash_addr)
{
    uint flash_bsize = cb->cb_bsize << (10 + smash_cmd_shift);
    uint flash_bnum;

    /*
     * Kicksmash16 has two flash chips, each 1M words, selected by A20.
     * Block numbers (and the boot block) are relative to the chip.
     */
    flash_addr &= (1 << (20 + smash_cmd_shift)) - 1;
    flash_bnum = flash_addr / flash_bsize;
    if (flash_bnum == cb->cb_bbnum) {
        /*
         * Boot block area has variable sub-block size.
         *
         * The map is 8 bits which are arranged in order such that Bit 0
         * represents the first sub-block and Bit 7 represents the last
         * sub-block.
         *
         * If a given bit is 1, this is the start of an erase block.
         * If a given bit is 0, then it is a continuation of the previous
         * bit's erase block.
         */
        uint bboff = flash_addr & (flash_bsize - 1);
        uint bsnum = (bboff / cb->cb_ssize) >> (10 + smash_cmd_shift);
        uint first_snum = bsnum;
        uint last_snum = bsnum;
        uint smap = cb->cb_map;

        /* Find first bit of this map */
        while (first_snum > 0) {
            if (smap & BIT(first_snum))  // Found base
                break;
            first_snum--;
        }
        while (++last_snum < 8) {
            if (smap & BIT(last_snum))  // Found next base
                break;
        }
        flash_bsize = (cb->cb_ssize * (last_snum - first_snum)) <<
                      (10 + smash_cmd_shift);
    }
    return (flash_bsize);
}

/*
 * flash_erase_bounds
 * ------------------
 * Expand the specified area (addr is the offset within the first bank of a
 * possibly merged bank) to whole erase blocks.
 */
void
flash_erase_bounds(const chip_blocks_t *cb, uint bank, uint *addr, uint *len)
{
    uint flash_start_addr  = bank * ROM_WINDOW_SIZE + *addr;
    uint flash_end_addr    = bank * ROM_WINDOW_SIZE + *addr + *len - 1;
    uint flash_start_bsize = get_flash_bsize(cb, flash_start_addr);
    uint flash_end_bsize   = get_flash_bsize(cb, flash_end_addr);

    /* Round start address down and end address up, then compute length */
    flash_start_addr = flash_start_addr & ~(flash_start_bsize - 1);
    flash_end_addr   = (flash_end_addr | (flash_end_bsize - 1)) + 1;
    *len  = flash_end_addr - flash_start_addr;
    *addr = *addr & ~(flash_start_bsize - 1);
}

/*
 * flash_erase_range
 * -----------------
 * Erase the flash blocks which include the specified area. addr is the
 * offset within the first bank of a possibly merged bank. The progress
 * function (if not NULL) is called after each block is erased; if it
 * returns non-zero before the erase is complete, the erase stops and
 * that value is returned.
 */
uint
flash_erase_range(const chip_blocks_t *cb, uint bank, uint addr, uint len,
                  flash_progress_t progress, void *arg)
{
    uint rc = 0;
    uint total;

    if (len == 0)
        return (0);

    flash_erase_bounds(cb, bank, &addr, &len);
    bank += addr / ROM_WINDOW_SIZE;
    addr &= (ROM_WINDOW_SIZE - 1);

    total = len;
    while (len > 0) {
        uint xlen = get_flash_bsize(cb, bank * ROM_WINDOW_SIZE + addr);

        rc = erase_flash_block(bank, addr);
        if (rc != 0)
            break;

        if (xlen > len)
            xlen = len;  // Never underflow the remaining length
        len  -= xlen;
        addr += xlen;
        if (addr >= ROM_WINDOW_SIZE) {
            addr -= ROM_WINDOW_SIZE;
            bank++;
        }
        if (progress != NULL) {
            rc = progress(total - len, total, arg);
            if ((rc != 0) && (len > 0))
                break;
            rc = 0;
        }
    }
    return (rc);
}
