/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2024.
 *
 * ---------------------------------------------------------------------
 *
 * Kicksmash firmware identify, read, verify, and write (update) routines,
 * shared by smash and smashtool.
 *
 * None of these routines print anything. Status is returned to the caller,
 * and details of a failure are left in fw_diag for the caller to report.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include "smash_cmd.h"
#include "sm_msg.h"
#include "cpu_control.h"
#include "smash_fw.h"

#ifndef ROM_BASE
#define ROM_BASE          0x00f80000   // Base address of Kickstart ROM
#endif

#define FW_READ_RETRIES   5            // Attempts per firmware read transfer
#define FW_INFO_MAGIC     0x4b534657   // "KSFW" firmware info (fw/main.h)
#define FW_INFO_MIN_SIZE  20           // Minimum firmware info struct size
#define STM32_FLASH_BASE  0x08000000   // Kicksmash flash address of firmware

#define FW_WRITE_RETRIES    5     // Attempts per firmware write transfer
#define FW_WRITE_REPLY_MS   500   // Max time for page erase + program reply
#define FW_REBOOT_SETTLE_MS 50    // Wait before polling a rebooting Kicksmash
#define FW_REBOOT_POLL_MS   10    // Interval between reboot completion checks
#define FW_REBOOT_WAIT_MS   5000  // Max time for Kicksmash to reboot
#define FW_ROM_WAIT_MS      30000 // Max time for ROM to become normal again
#define FW_ROM_STABLE       3     // Consecutive ROM matches required
#define FW_ROM_CHECK_LONGS  64    // ROM longwords compared (256 bytes)
#define FW_CIA_MS(ms)       ((ms) * 716U)  // Milliseconds to CIA ticks

fw_diag_t fw_diag;

/*
 * fw_le32
 * -------
 * Returns the little-endian (STM32 order) 32-bit value at the specified
 * buffer location.
 */
static uint32_t
fw_le32(const uint8_t *buf)
{
    return (buf[0] | (buf[1] << 8) | (buf[2] << 16) |
            ((uint32_t) buf[3] << 24));
}

/*
 * fw_in_updater
 * -------------
 * Returns non-zero if the Kicksmash ID indicates that the firmware updater
 * is running instead of the normal Kicksmash firmware.
 */
int
fw_in_updater(const smash_id_t *id)
{
    return ((id->si_features & SID_FEATURE_FW_UPDATE) != 0);
}

/*
 * fw_id_match
 * -----------
 * Returns TRUE if the firmware identity fields of two smash_id_t match.
 */
int
fw_id_match(const smash_id_t *id1, const smash_id_t *id2)
{
    return ((memcmp(id1->si_ks_version, id2->si_ks_version,
                    sizeof (id1->si_ks_version)) == 0) &&
            (memcmp(id1->si_ks_date, id2->si_ks_date,
                    sizeof (id1->si_ks_date)) == 0) &&
            (memcmp(id1->si_ks_time, id2->si_ks_time, 3) == 0) &&
            (id1->si_size == id2->si_size));
}

/*
 * fw_identify
 * -----------
 * Issue KS_CMD_ID to Kicksmash. Returns the message status, which is
 * 0 on success.
 */
uint
fw_identify(smash_id_t *id)
{
    uint rlen;

    memset(id, 0, sizeof (*id));
    return (send_cmd_retry(KS_CMD_ID, NULL, 0, id, sizeof (*id), &rlen));
}

/*
 * fw_file_identify
 * ----------------
 * Locate the firmware info structure (FW_INFO_MAGIC) in a firmware image
 * read from disk, then fill in the version, build date/time, and size
 * fields of the supplied smash_id_t from it, as KS_CMD_ID would report
 * for that firmware.
 *
 * Returns FW_STATUS_OK on success. Otherwise, the image does not appear
 * to be valid: FW_STATUS_NO_INFO, FW_STATUS_NO_VERSION, or
 * FW_STATUS_BAD_VERSION (the string is then in fw_diag.fwd_version).
 */
uint
fw_file_identify(const uint8_t *buf, uint buf_size, smash_id_t *id)
{
    uint        off;
    uint        vptr_off;
    uint        str_off = 0;
    uint        ver[2];
    uint        date[3];
    uint        time[3];
    uint32_t    fi_struct_size;
    uint32_t    fi_fw_size = 0;
    const char *str;
    const char *built;

    if (buf_size < FW_INFO_MIN_SIZE)
        return (FW_STATUS_NO_INFO);
    for (off = 0; off + FW_INFO_MIN_SIZE <= buf_size; off += 4) {
        if (fw_le32(buf + off) != FW_INFO_MAGIC)
            continue;
        fi_struct_size = fw_le32(buf + off + 4);
        fi_fw_size     = fw_le32(buf + off + 16);
        if ((fw_le32(buf + off + 8) == STM32_FLASH_BASE + off) &&
            (fi_struct_size >= FW_INFO_MIN_SIZE) &&
            (fi_fw_size <= buf_size) &&
            (off + fi_struct_size <= fi_fw_size)) {
            break;
        }
    }
    if (off + FW_INFO_MIN_SIZE > buf_size)
        return (FW_STATUS_NO_INFO);

    /* fi_version_str is the flash address of a pointer to version_str */
    vptr_off = fw_le32(buf + off + 12) - STM32_FLASH_BASE;
    if ((vptr_off > buf_size - 4) ||
        ((str_off = fw_le32(buf + vptr_off) - STM32_FLASH_BASE) >=
         buf_size) ||
        (memchr(buf + str_off, '\0', buf_size - str_off) == NULL)) {
        return (FW_STATUS_NO_VERSION);
    }

    /* Format: "Version 2.1+ built YYYY-MM-DD HH:MM:SS" */
    str = (const char *) buf + str_off;
    built = strstr(str, " built ");
    if ((sscanf(str, "Version %u.%u", &ver[0], &ver[1]) != 2) ||
        (built == NULL) ||
        (sscanf(built, " built %u-%u-%u %u:%u:%u", &date[0], &date[1],
                &date[2], &time[0], &time[1], &time[2]) != 6)) {
        fw_diag.fwd_version = str;
        return (FW_STATUS_BAD_VERSION);
    }

    memset(id, 0, sizeof (*id));
    id->si_ks_version[0] = ver[0];
    id->si_ks_version[1] = ver[1];
    id->si_ks_date[0]    = date[0] / 100;
    id->si_ks_date[1]    = date[0] % 100;
    id->si_ks_date[2]    = date[1];
    id->si_ks_date[3]    = date[2];
    id->si_ks_time[0]    = time[0];
    id->si_ks_time[1]    = time[1];
    id->si_ks_time[2]    = time[2];
    id->si_size          = fi_fw_size;
    return (FW_STATUS_OK);
}

/*
 * fw_read_chunk
 * -------------
 * Read up to FW_READ_CHUNK bytes of Kicksmash firmware at the specified
 * offset using KS_CMD_FW_READ. The reply header is placed at the start of
 * rbuf, which must be FW_READ_BUF_SIZE bytes, followed by the data.
 * Kicksmash may return less data than requested.
 *
 * Returns the number of bytes read, or 0 on failure. Following a failure,
 * fw_diag.fwd_rc is the message status, or is 0 if the reply was bad.
 * fw_diag.fwd_retries is incremented for each transfer which is retried.
 */
uint
fw_read_chunk(uint offset, uint fw_size, uint8_t *rbuf)
{
    ks_fw_rw_t  req;
    ks_fw_rw_t *rhdr = (ks_fw_rw_t *) rbuf;
    uint        rlen = 0;
    uint        len;
    uint        rc = 0;
    uint        tries;

    memset(&req, 0, sizeof (req));
    req.kfrw_offset = offset;
    len = fw_size - offset;
    if (len > FW_READ_CHUNK)
        len = FW_READ_CHUNK;
    req.kfrw_size = len;

    fw_diag.fwd_offset = offset;

    /* Reads have no side effects, so retry any failure */
    for (tries = 0; tries < FW_READ_RETRIES; tries++) {
        rc = send_cmd_retry(KS_CMD_FW_READ, &req, sizeof (req),
                            rbuf, FW_READ_BUF_SIZE, &rlen);
        if (rc == 0)
            break;
        fw_diag.fwd_retries++;
    }
    fw_diag.fwd_rc = rc;
    if (rc != 0)
        return (0);

    len = rhdr->kfrw_size;
    if ((rlen < sizeof (*rhdr)) || (len == 0) ||
        (len > rlen - sizeof (*rhdr)) || (len > fw_size - offset) ||
        (rhdr->kfrw_offset != offset)) {
        fw_diag.fwd_rlen    = rlen;
        fw_diag.fwd_roffset = rhdr->kfrw_offset;
        fw_diag.fwd_rsize   = len;
        return (0);
    }
    return (len);
}

/*
 * fw_verify_image
 * ---------------
 * Read the Kicksmash firmware with KS_CMD_FW_READ and compare it with
 * the firmware image in memory.
 *
 * Returns FW_STATUS_OK if the firmware matches. FW_STATUS_MISMATCH is
 * returned if it differs, with the number of bytes which differ and the
 * offset of the first in fw_diag.
 */
uint
fw_verify_image(const uint8_t *fbuf, uint fw_size, fw_progress_t progress,
                void *arg)
{
    uint8_t *rbuf;
    uint     offset;
    uint     pos;
    uint     len;
    uint     status = FW_STATUS_OK;

    memset(&fw_diag, 0, sizeof (fw_diag));
    rbuf = AllocMem(FW_READ_BUF_SIZE, MEMF_PUBLIC);
    if (rbuf == NULL)
        return (FW_STATUS_NO_MEM);

    for (offset = 0; offset < fw_size; offset += len) {
        if ((progress != NULL) && progress(offset, fw_size, arg)) {
            status = FW_STATUS_STOPPED;
            break;
        }
        len = fw_read_chunk(offset, fw_size, rbuf);
        if (len == 0) {
            status = (fw_diag.fwd_rc != 0) ? FW_STATUS_MSG :
                                             FW_STATUS_BAD_REPLY;
            break;
        }
        for (pos = 0; pos < len; pos++) {
            if (rbuf[sizeof (ks_fw_rw_t) + pos] != fbuf[offset + pos]) {
                if (fw_diag.fwd_miscompares++ == 0)
                    fw_diag.fwd_first_bad = offset + pos;
            }
        }
    }
    FreeMem(rbuf, FW_READ_BUF_SIZE);

    if (status == FW_STATUS_OK) {
        if (progress != NULL)
            (void) progress(fw_size, fw_size, arg);
        if (fw_diag.fwd_miscompares != 0)
            status = FW_STATUS_MISMATCH;
    }
    return (status);
}

/*
 * fw_write_image
 * --------------
 * Send a firmware image to the Kicksmash firmware updater, which must
 * already be running (see fw_reboot()), with KS_CMD_FW_WRITE.
 *
 * Returns FW_STATUS_OK on success. On any failure, the updater is still
 * running and the firmware in Kicksmash flash is incomplete.
 */
uint
fw_write_image(const uint8_t *fbuf, uint fw_size, fw_progress_t progress,
               void *arg)
{
    ks_fw_rw_t  rhdr;
    ks_fw_rw_t *req;
    uint8_t    *wbuf;
    uint        wbuf_size = sizeof (ks_fw_rw_t) + FW_WRITE_CHUNK;
    uint        offset;
    uint        rlen;
    uint        len;
    uint        rc = 0;
    uint        tries;
    uint        status = FW_STATUS_OK;

    memset(&fw_diag, 0, sizeof (fw_diag));
    wbuf = AllocMem(wbuf_size, MEMF_PUBLIC);
    if (wbuf == NULL)
        return (FW_STATUS_NO_MEM);

    req = (ks_fw_rw_t *) wbuf;
    for (offset = 0; offset < fw_size; offset += len) {
        if ((progress != NULL) && progress(offset, fw_size, arg)) {
            status = FW_STATUS_STOPPED;
            break;
        }
        len = fw_size - offset;
        if (len > FW_WRITE_CHUNK)
            len = FW_WRITE_CHUNK;
        memset(req, 0, sizeof (*req));
        req->kfrw_offset = offset;
        req->kfrw_size = len;
        memcpy(wbuf + sizeof (*req), fbuf + offset, len);
        fw_diag.fwd_offset = offset;

        /*
         * The updater erases each flash page which begins within the
         * write area, then programs the data, before it replies.
         * Writes may safely be repeated.
         */
        for (tries = 0; tries < FW_WRITE_RETRIES; tries++) {
            smash_reply_wait = FW_CIA_MS(FW_WRITE_REPLY_MS);
            rc = send_cmd_retry(KS_CMD_FW_WRITE, wbuf, sizeof (*req) + len,
                                &rhdr, sizeof (rhdr), &rlen);
            smash_reply_wait = 0;
            if (rc == 0)
                break;
            fw_diag.fwd_retries++;
        }
        fw_diag.fwd_rc = rc;
        if (rc != 0) {
            status = FW_STATUS_MSG;
            break;
        }
        if ((rlen < sizeof (rhdr)) || (rhdr.kfrw_offset != offset) ||
            (rhdr.kfrw_size != len)) {
            fw_diag.fwd_rlen    = rlen;
            fw_diag.fwd_roffset = rhdr.kfrw_offset;
            fw_diag.fwd_rsize   = rhdr.kfrw_size;
            status = FW_STATUS_BAD_REPLY;
            break;
        }
    }
    FreeMem(wbuf, wbuf_size);

    if ((status == FW_STATUS_OK) && (progress != NULL))
        (void) progress(fw_size, fw_size, arg);
    return (status);
}

static uint32_t fw_rom_snap[FW_ROM_CHECK_LONGS];

/*
 * fw_irq_mask_all
 * ---------------
 * Raise the CPU interrupt priority mask to level 7, returning the
 * previous status register. Must be called in Supervisor state.
 */
static inline uint16_t
fw_irq_mask_all(void)
{
    uint16_t sr;
    __asm__ __volatile__("move.w %%sr, %0\n\t"
                         "ori.w  #0x0700, %%sr"
                         : "=d" (sr) : : "cc", "memory");
    return (sr);
}

/*
 * fw_irq_restore
 * --------------
 * Restore the CPU status register saved by fw_irq_mask_all().
 */
static inline void
fw_irq_restore(uint16_t sr)
{
    __asm__ __volatile__("move.w %0, %%sr" : : "d" (sr) : "cc", "memory");
}

/*
 * fw_rom_snapshot
 * ---------------
 * Record the start of the Kickstart ROM, for comparison by fw_rom_matches().
 */
static void
fw_rom_snapshot(void)
{
    uint pos;

    for (pos = 0; pos < FW_ROM_CHECK_LONGS; pos++)
        fw_rom_snap[pos] = *VADDR32(ROM_BASE + pos * 4);
}

/*
 * fw_rom_matches
 * --------------
 * Returns non-zero if the start of the Kickstart ROM matches the
 * snapshot taken by fw_rom_snapshot().
 */
static int
fw_rom_matches(void)
{
    uint pos;

    for (pos = 0; pos < FW_ROM_CHECK_LONGS; pos++)
        if (*VADDR32(ROM_BASE + pos * 4) != fw_rom_snap[pos])
            return (0);
    return (1);
}

/*
 * fw_reboot
 * ---------
 * Send KS_CMD_FW_UNLOCK (enter the firmware updater) or KS_CMD_FW_LOCK
 * (leave the updater and start the new firmware). Either command causes
 * the Kicksmash CPU to reset. While Kicksmash reboots, which takes some
 * hundreds of milliseconds, its address lines which select the ROM bank
 * are not driven, so the Kickstart ROM contents can't be trusted. No
 * Kickstart ROM code may execute until Kicksmash has finished, so this
 * function runs from start to finish in Supervisor state with all
 * interrupts masked, and with the data cache and MMU disabled. It only
 * spins on the CIA timer and talks to Kicksmash.
 *
 * Completion requires that the start of the ROM matches its contents
 * from before the command, and that KS_CMD_ID reports the expected mode
 * (updater or normal firmware). If Kicksmash doesn't finish rebooting
 * in time, this function still waits for the ROM to be normal again
 * before returning, as returning earlier would crash the Amiga.
 *
 * Returns 0 on success, otherwise an error code.
 */
uint
fw_reboot(uint16_t cmd, int want_updater, smash_id_t *id)
{
    uint     rc;
    uint     rc2 = MSG_STATUS_NO_REPLY;
    uint     waited;
    uint     stable = 0;
    uint     rlen;
    uint16_t sr;

    SUPERVISOR_STATE_ENTER();
    INTERRUPTS_DISABLE();
    CACHE_DISABLE_DATA();
    MMU_DISABLE();
    sr = fw_irq_mask_all();

    /* Nothing below may call Kickstart ROM code */
    fw_rom_snapshot();
    rc = send_cmd_core(cmd, NULL, 0, NULL, 0, NULL);
    if (rc == 0) {
        cia_spin(FW_CIA_MS(FW_REBOOT_SETTLE_MS));
        rc = MSG_STATUS_NO_REPLY;
        for (waited = FW_REBOOT_SETTLE_MS; waited < FW_REBOOT_WAIT_MS;
             waited += FW_REBOOT_POLL_MS) {
            if (!fw_rom_matches()) {
                stable = 0;
            } else if (++stable >= FW_ROM_STABLE) {
                memset(id, 0, sizeof (*id));
                rc2 = send_cmd_core(KS_CMD_ID, NULL, 0, id, sizeof (*id),
                                    &rlen);
                if ((rc2 == 0) &&
                    (!fw_in_updater(id) == !want_updater) &&
                    fw_rom_matches()) {
                    rc = 0;
                    break;
                }
                if (rc2 == 0)
                    rc2 = MSG_STATUS_BAD_DATA;  // Not yet in expected mode
            }
            cia_spin(FW_CIA_MS(FW_REBOOT_POLL_MS));
        }
        if (rc != 0)
            rc = rc2;

        /* Never return to Kickstart code until the ROM is normal */
        for (waited = 0, stable = 0;
             (stable < FW_ROM_STABLE) && (waited < FW_ROM_WAIT_MS);
             waited += FW_REBOOT_POLL_MS) {
            stable = fw_rom_matches() ? stable + 1 : 0;
            cia_spin(FW_CIA_MS(FW_REBOOT_POLL_MS));
        }
    }

    fw_irq_restore(sr);
    CACHE_FLUSH();
    MMU_RESTORE();
    CACHE_RESTORE_STATE();
    INTERRUPTS_ENABLE();
    SUPERVISOR_STATE_EXIT();
    return (rc);
}
