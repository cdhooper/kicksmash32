/*
 * msg
 * ---
 * Functions for AmigaOS to send messages to and receive messages from
 * Kicksmash.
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
 */

#include <stdio.h>
#include <stdint.h>
#ifndef STANDALONE
#include <exec/execbase.h>
#endif
#include <memory.h>
#include "crc32.h"
#include "sm_msg.h"
#include "smash_cmd.h"
#include "host_cmd.h"
#include "cpu_control.h"

#define CIAA_TBLO        ADDR8(0x00bfe601)
#define CIAA_TBHI        ADDR8(0x00bfe701)
#define ROM_BASE         0x00f80000  /* Base address of Kickstart ROM */

#if defined(ROMFS) || defined(STANDALONE)
#define SM_ROM_BASE      ROM_BASE
#else
/*
 * Address through which Kicksmash is accessed. This is the Kickstart ROM
 * address, unless sm_rom_alias_open() has set up a cache-inhibited MMU
 * alias of the ROM, in which case it is the alias address. See
 * sm_rom_alias.c.
 */
uintptr_t sm_rom_base = ROM_BASE;
#define SM_ROM_BASE      sm_rom_base
#endif

#define ARRAY_SIZE(x) ((sizeof (x) / sizeof ((x)[0])))

uint smash_cmd_shift = 2;
extern uint flag_debug;

/*
 * Non-zero if the Kickstart ROM is on a 16-bit data bus (Amiga 500, 600,
 * 2000), where ROM A0 is CPU A1 (smash_cmd_shift = 1). There, a 32-bit
 * read is split into two 16-bit ROM bus cycles, so replies are read with
 * 16-bit reads. Values are sent with 16-bit reads on any bus, so that each
 * is a single ROM bus cycle. See sm_rom_bus_detect(). send_cmd_core() takes
 * the bus width from smash_cmd_shift (1 = 16-bit bus), which is always set
 * together with this.
 */
uint sm_rom_bus16 = 0;

#if defined(ROMFS) || defined(STANDALONE)
#define SMASH_REPLY_WAIT 0
#else
/*
 * Additional time (CIA ticks) to wait for a Kicksmash reply, beyond the
 * normal reply wait. This is set by a caller which issues a command that
 * Kicksmash takes a long time to complete before replying, such as
 * KS_CMD_FW_WRITE (flash page erase and program).
 */
uint smash_reply_wait = 0;
#define SMASH_REPLY_WAIT smash_reply_wait
#endif

#ifdef ROMFS
#define crc32 lcrc32
#define cia_ticks lcia_ticks
#define cia_spin lcia_spin

#define TEXT_TO_RAM  __attribute__((section(".text_to_ram")))
#define CONST_TO_RAM const __attribute__((section(".data")))
#else
#define TEXT_TO_RAM
#define CONST_TO_RAM
#endif

#ifdef ROMFS
/*
 * STM32 CRC polynomial (also used in ethernet, SATA, MPEG-2, and ZMODEM)
 *      x^32 + x^26 + x^23 + x^22 + x^16 + x^12 + x^11 + x^10 + x^8 +
 *      x^7 + x^5 + x^4 + x^2 + x + 1
 *
 * The table implements the normal form of 0x04C11DB7. It is in the BSS
 * (RAM, as the ROM is unavailable while talking to Kicksmash), and is
 * filled by lcrc32_init(), which saves 1K of ROM space over a constant
 * table.
 */
uint32_t lcrc32_table[256];

void
lcrc32_init(void)
{
    uint     pos;
    uint     bit;
    uint32_t crc;

    for (pos = 0; pos < 256; pos++) {
        crc = pos << 24;
        for (bit = 0; bit < 8; bit++)
            crc = (crc << 1) ^ ((crc & 0x80000000) ? 0x04c11db7 : 0);
        lcrc32_table[pos] = crc;
    }
}

uint (*esend_cmd_core)(uint16_t cmd, void *arg, uint16_t arglen,
                       void *reply, uint replymax, uint *replyalen) =
                      &send_cmd_core;


/*
 * crc32() calculates the STM32 32-bit CRC. The advantage of this function
 *         over using hardware available in some STM32 processors is that
 *         this function may be called repeatedly to calculate incremental
 *         CRC values.
 *
 * @param [in]  crc - Initial value which can be used for repeated calls
 *                    or specify 0 to start new calculation.
 * @param [in]  buf - pointer to buffer holding data.
 * @param [in]  len - length of buffer.
 *
 * @return      CRC-32 value.
 */
TEXT_TO_RAM
uint32_t
crc32(uint32_t crc, const void *buf, size_t len)
{
    uint8_t *ptr = (uint8_t *) buf;

    while (len--) {
        /* Normal form calculation */
        crc = (crc << 8) ^ lcrc32_table[(crc >> 24) ^ *(ptr++)];
    }

    return (crc);
}

TEXT_TO_RAM
uint
cia_ticks(void)
{
    uint8_t hi1;
    uint8_t hi2;
    uint8_t lo;

    hi1 = *CIAA_TBHI;
    lo  = *CIAA_TBLO;
    hi2 = *CIAA_TBHI;

    /*
     * The below operation will provide the same effect as:
     *     if (hi2 != hi1)
     *         lo = 0xff;  // rollover occurred
     */
    lo |= (hi2 - hi1);  // rollover of hi forces lo to 0xff value

    return (lo | (hi2 << 8));
}

TEXT_TO_RAM
void
cia_spin(unsigned int ticks)
{
    uint16_t start = cia_ticks();
    uint16_t now;
    uint16_t diff;

    while (ticks != 0) {
        now = cia_ticks();

        diff = start - now;
        if (diff >= ticks)
            break;
        ticks -= diff;
        start = now;
        __asm__ __volatile__("nop");
        __asm__ __volatile__("nop");
    }
}
#endif
void (*ecia_spin)(unsigned int ticks) = cia_spin;

/*
 * rom_wait_recover() waits until the ROM data has been consistent for
 * this long. ROM_RECOVER_MS is used after a failed command.
 * ROM_RECOVER_BUSY_MS is used when Kicksmash refused a message send
 * because its buffer was full (KS_STATUS_BADLEN). That is a normal
 * reply, which happens hundreds of times in a large file put, so the
 * wait is shorter. On a 68060, 2 ms instead of 5 ms makes smashftp put
 * 23% faster (289 -> 355 KB/sec); 1 ms is slower than 2 ms, as more
 * sends are refused.
 */
#define ROM_RECOVER_MS       5
#define ROM_RECOVER_BUSY_MS  2
#define ROM_RECOVER_COUNT(ms) ((ms) * 20)  // Loop iterations of 50 usec

/*
 * rom_wait_recover
 * ----------------
 * Wait until ROM has recovered (Kicksmash is no longer driving data.
 *
 * count is the number of consecutive 50 usec samples for which the ROM
 * data must be consistent.
 */
TEXT_TO_RAM
static void
rom_wait_recover(uint32_t romval, uint count)
{
    const uintptr_t rom_base = SM_ROM_BASE;
    uint     pos;
    uint32_t last = 0;
    uint32_t cur;

    /* Ensure Kicksmash firmware has returned ROM to normal state */
    uint     timeout = 0;
    cia_spin(CIA_USEC(30));

    /* Wait until Kickstart ROM data is consistent for the given time */
    for (pos = 0; pos < count; pos++) {
        cur = *VADDR32(rom_base + 0x15554); // remote addr 0x5555 or 0xaaaa
        if ((last != cur) || (*VADDR32(rom_base) != romval)) {
            if (timeout++ > 200000)
                break;  // Give up after 2 seconds
            pos = 0;
            last = cur;
        }
        cia_spin(CIA_USEC(50));
    }
}

/*
 * rom_wait_normal
 * ---------------
 * Wait until Kicksmash has re-enabled normal ROM access.
 */
TEXT_TO_RAM
static void
rom_wait_normal(uint32_t romval)
{
    const uintptr_t rom_base = SM_ROM_BASE;
    uint timeout = 0;
    while (*VADDR32(rom_base) != romval) {
        if (timeout++ > 1000)
            break;  // Took too long. Oh well!
        cia_spin(2);
    }
}

/*
 * sm_send_msg
 * -----------
 * Sends the magic sequence, length, command, payload, and CRC of a message
 * to KickSmash as reads of the ROM. Each 16-bit value is sent as an
 * address, shifted by shift (1 on a 16-bit ROM bus, 2 on a 32-bit ROM bus).
 * The caller passes a constant shift, so that the compiler can fold the
 * shift into the address calculation. If dc is not NULL, it supplies the
 * message CRC, which is then not calculated here. Returns the message CRC.
 */
static inline __attribute__((always_inline)) uint32_t
sm_send_msg(uintptr_t rom_base, uint16_t cmd, uint16_t arglen,
            const uint16_t *argbuf, const uint shift, sm_crc_defer_t *dc)
{
    uint     pos;
    uint     count;
    uint32_t crc;

    /* Magic sequence: 0x0204 0x1017 0x0119 0x0117 */
    (void) *VADDR16(rom_base + (0x0204 << shift));
    (void) *VADDR16(rom_base + (0x1017 << shift));
    (void) *VADDR16(rom_base + (0x0119 << shift));
    (void) *VADDR16(rom_base + (0x0117 << shift));

    (void) *VADDR16(rom_base + ((uint) arglen << shift));
    if (dc != NULL) {
        crc = dc->dc_send_crc;  // Calculated by the caller: sm_msg_crc()
    } else {
        crc = crc32(0, &arglen, sizeof (arglen));
        crc = crc32(crc, &cmd, sizeof (cmd));
        crc = crc32(crc, argbuf, arglen);
    }
    (void) *VADDR16(rom_base + ((uint) cmd << shift));

    /* Send message payload */
    count = (arglen + 1) / sizeof (uint16_t);
    for (pos = 0; pos < count; pos++)
        (void) *VADDR16(rom_base + ((uint) argbuf[pos] << shift));
    if (pos & 1) {
        /* Pad to 32-bit alignment */
        (void) *VADDR16(rom_base + (0xaaaa << shift));
    }

    /* CRC high and low words */
    (void) *VADDR16(rom_base + ((crc >> 16) << shift));
    (void) *VADDR16(rom_base + ((crc & 0xffff) << shift));

    return (crc);
}

#undef SM_MSG_DEBUG
#ifdef SM_MSG_DEBUG
static uint16_t *dptr;
#endif

/*
 * Reply magic as it is sent by Kicksmash. On a 32-bit ROM bus, Kicksmash
 * drives sm_magic[0] and [2] in the high 16 bits and sm_magic[1] and [3]
 * in the low 16 bits.
 */
#define SM_MAGIC0 0x0204   // Decimal 516
#define SM_MAGIC1 0x1017   // Decimal 4119
#define SM_MAGIC2 0x0119   // Decimal 281
#define SM_MAGIC3 0x0117   // Decimal 279
#define SM_MAGIC01 (((uint32_t) SM_MAGIC0 << 16) | SM_MAGIC1)
#define SM_MAGIC23 (((uint32_t) SM_MAGIC2 << 16) | SM_MAGIC3)

#define WAIT_FOR_MAGIC_LOOPS 128

/* A uint32_t which may be stored at any address in the caller's buffer */
typedef uint32_t __attribute__((may_alias)) sm_u32_t;
typedef uint16_t __attribute__((may_alias)) sm_u16_t;

/*
 * sm_reply_wait
 * -------------
 * Waits after a read which did not continue the reply magic. The wait
 * grows with the number of reads so far, then continues in bounded steps
 * of extra_wait (an extended wait for a slow reply).
 */
static inline __attribute__((always_inline)) void
sm_reply_wait(uint word, uint *extra_wait)
{
    if (word < WAIT_FOR_MAGIC_LOOPS) {
        cia_spin(word);
    } else {
        /* Extended wait for a slow reply */
        uint ticks = (*extra_wait < WAIT_FOR_MAGIC_LOOPS) ?
                     *extra_wait : WAIT_FOR_MAGIC_LOOPS;
        cia_spin(ticks);
        *extra_wait -= ticks;
    }
}

/*
 * sm_recv_reply16
 * ---------------
 * Receives the reply magic, length, status, data, and CRC of a KickSmash
 * reply on a 16-bit ROM bus, where each read gets one reply word.
 *
 * replylen is set to the reply length from Kicksmash, crc to the CRC of the
 * reply length and status, and replycrc to the CRC sent by Kicksmash.
 * Returns the reply status.
 */
static inline __attribute__((always_inline)) uint
sm_recv_reply16(uintptr_t rom_base, uint16_t *replybuf, uint replymax,
                uint *replyalen, uint32_t rombase_value, uint *replylen_p,
                uint32_t *crc_p, uint32_t *replycrc_p)
{
    uint      pos;
    uint      word;
    uint      magic = 0;
    uint      replylen = 0;
    uint      replystatus = 0;
    uint      replyround;
    uint32_t  crc = 0;
    uint32_t  replycrc = 0;
    uint16_t  val;
    uint16_t  sm_magic[] = { SM_MAGIC0, SM_MAGIC1, SM_MAGIC2, SM_MAGIC3 };
    uint      extra_wait = SMASH_REPLY_WAIT;
    uint      got_magic = 0;

    /* Find reply magic, length, and status */
    for (word = 0; (word < WAIT_FOR_MAGIC_LOOPS) || (extra_wait != 0);
         word++) {
        if ((word >= WAIT_FOR_MAGIC_LOOPS) && (extra_wait != 0))
            extra_wait--;  // Bound the extended wait in all cases
        /*
         * One ROM bus cycle per read. Kicksmash starts driving the
         * reply at the end of the first read cycle it sees, which is
         * too soon after for the second half of a 32-bit read.
         */
        val = *VADDR16(rom_base + 0x1110); // remote addr 0x0888
        if ((flag_debug > 2) && (replybuf != NULL) && (word < (replymax / 2))) {
            replybuf[word] = val;  // Just for debug on failure (-d flag)
        }

        if (magic < ARRAY_SIZE(sm_magic)) {
            if (val != sm_magic[magic]) {
                /* This word might begin a new magic sequence */
                magic = (val == sm_magic[0]) ? 1 : 0;
                if (magic == 0)
                    sm_reply_wait(word, &extra_wait);
                continue;
            }
        } else if (magic < ARRAY_SIZE(sm_magic) + 1) {
            replylen = val;     // Reply length
            crc = crc32(0, &val, sizeof (val));
        } else if (magic < ARRAY_SIZE(sm_magic) + 2) {
            replystatus = val;  // Reply status
            crc = crc32(crc, &val, sizeof (val));
            word++;
            got_magic = 1;
            break;
        }
        magic++;
    }
    *replylen_p = replylen;
    *crc_p = crc;

    if (!got_magic) {
        /* Did not see reply magic */
        if (replyalen != NULL) {
            *replyalen = word * 2;
            if (*replyalen > replymax)
                *replyalen = replymax;
        }
        rom_wait_recover(rombase_value, ROM_RECOVER_COUNT(ROM_RECOVER_MS));
        return (MSG_STATUS_NO_REPLY);
    }

    if (replyalen != NULL)
        *replyalen = replylen;

    replyround = (replylen + 3) & ~3;  // Round up reply length to long

    if ((replybuf != NULL) && (replyround > replymax)) {
        if (replyalen != NULL) {
            *replyalen = replylen;
            if (*replyalen > replymax)
                *replyalen = replymax;
        }
        return (MSG_STATUS_BAD_LENGTH);
    }

    /*
     * Response is valid so far; read data, which is padded to a 32-bit
     * boundary, then the 32-bit CRC.
     */
    {
        /*
         * This code runs with the CPU caches disabled, so keep its state
         * in registers: use locals which do not have their address taken
         * (val does, for the CRC).
         */
        uint      replymin = (replybuf == NULL) ? 0 :
                             (replymax < replylen) ? replymax : replylen;
        uint16_t *rbuf = replybuf;

        /* Reply data which fits in the caller's buffer */
        for (pos = 0; pos < replymin; pos += 2)
            *(rbuf++) = *VADDR16(rom_base);

        /* Discard data which doesn't fit, and padding */
        for (; pos < replyround; pos += 2)
            (void) *VADDR16(rom_base + 2);

        /* CRC high and low 16 bits */
        replycrc = *VADDR16(rom_base);
        replycrc = (replycrc << 16) | *VADDR16(rom_base);
    }
    *replycrc_p = replycrc;
    return (replystatus);
}

/*
 * sm_recv_reply32
 * ---------------
 * Receives the reply magic, length, status, data, and CRC of a KickSmash
 * reply on a 32-bit ROM bus. Kicksmash always aligns the reply magic,
 * length + status, data, and CRC to 32 bits, so every read gets two
 * reply words, the first in the high 16 bits.
 *
 * replylen is set to the reply length from Kicksmash, crc to the CRC of the
 * reply length and status, and replycrc to the CRC sent by Kicksmash.
 * Returns the reply status.
 */
static inline __attribute__((always_inline)) uint
sm_recv_reply32(uintptr_t rom_base, void *replybuf, uint replymax,
                uint *replyalen, uint32_t rombase_value, uint *replylen_p,
                uint32_t *crc_p, uint32_t *replycrc_p)
{
    uint      count;
    uint      word;
    uint      magic = 0;
    uint      replylen;
    uint      replyround;
    uint32_t  val32 = 0;
    uint32_t  hdr;
    uint      extra_wait = SMASH_REPLY_WAIT;
    uint      got_magic = 0;

    /* Find reply magic, then length + status */
    for (word = 0; (word < WAIT_FOR_MAGIC_LOOPS) || (extra_wait != 0);
         word++) {
        if ((word >= WAIT_FOR_MAGIC_LOOPS) && (extra_wait != 0))
            extra_wait--;  // Bound the extended wait in all cases
        val32 = *VADDR32(rom_base + 0x1110); // remote addr 0x0444
        if ((flag_debug > 2) && (replybuf != NULL) &&
            (word < (replymax / 4))) {
            /* Just for debug on failure (-d flag) */
            ((sm_u32_t *) replybuf)[word] = val32;
        }

        if (magic == 0) {
            if (val32 == SM_MAGIC01) {
                magic = 1;
                continue;
            }
        } else if (magic == 1) {
            if (val32 == SM_MAGIC23) {
                magic = 2;
                continue;
            }
            /* This value might begin a new magic sequence */
            if (val32 == SM_MAGIC01)
                continue;
            magic = 0;
        } else {
            /* Reply length in high 16 bits, status in low 16 bits */
            got_magic = 1;
            break;
        }
        sm_reply_wait(word, &extra_wait);
    }

    if (!got_magic) {
        /* Did not see reply magic */
        *replylen_p = 0;
        if (replyalen != NULL) {
            *replyalen = word * 4;
            if (*replyalen > replymax)
                *replyalen = replymax;
        }
        rom_wait_recover(rombase_value, ROM_RECOVER_COUNT(ROM_RECOVER_MS));
        return (MSG_STATUS_NO_REPLY);
    }

    hdr = val32;  // Memory order (68K): length, then status
    *crc_p = crc32(0, &hdr, sizeof (hdr));
    replylen = val32 >> 16;
    *replylen_p = replylen;

    if (replyalen != NULL)
        *replyalen = replylen;

    replyround = (replylen + 3) & ~3;  // Round up reply length to long

    if ((replybuf != NULL) && (replyround > replymax)) {
        if (replyalen != NULL) {
            *replyalen = replylen;
            if (*replyalen > replymax)
                *replyalen = replymax;
        }
        return (MSG_STATUS_BAD_LENGTH);
    }

    /*
     * Response is valid so far; read data, which is padded to a 32-bit
     * boundary, then the 32-bit CRC. Data is read 32 bits at a time.
     * Callers may rely on their buffer past the reply data (rounded up
     * to 16 bits) being left alone, so the padding is not stored.
     */
    count = replyround / 4;
    if (replybuf != NULL) {
        /* replyround <= replymax was checked above, so replylen fits */
        sm_u32_t *rbuf = replybuf;
        uint      tail = replylen & 3;
        uint      full = replylen / 4;

        count -= full;
        for (; full != 0; full--)
            *(rbuf++) = *VADDR32(rom_base);
        if (tail != 0) {
            /* Last 1 to 3 bytes of data, then padding */
            uint32_t  v32 = *VADDR32(rom_base);
            sm_u16_t *rbuf16 = (sm_u16_t *) rbuf;

            count--;
            *(rbuf16++) = v32 >> 16;
            if (tail == 3)
                *rbuf16 = (uint16_t) v32;
        }
    }
    for (; count != 0; count--)
        (void) *VADDR32(rom_base);
    *replycrc_p = *VADDR32(rom_base);

    return ((uint16_t) val32);  // Reply status
}

/*
 * sm_start_reply
 * --------------
 * Tells KickSmash to begin handling the message just sent, and waits for
 * it to be ready to send the reply.
 */
static inline __attribute__((always_inline)) void
sm_start_reply(uintptr_t rom_base, uint16_t arglen, uint replymax)
{
    /* Extra read to kick off handling */
    cia_spin(2);
    (void) *VADDR16(rom_base + 0x1554);  // remote addr 0x0555 or 0x0aaa

    /*
     * Delay to prevent reads before Kicksmash has set up DMA hardware
     * with the data to send. This is necessary so that the two DMA
     * engines on 32-bit Amigas are started in a synchronized manner.
     * Might need more delay on a faster CPU.
     *
     * A3000 68030-25:  10 spins minimum
     * A3000 A3660 50M: 30 spins minimum
     */
    cia_spin((arglen >> 3) + (replymax >> 5));
//  cia_spin(100);  // XXX Debug delay for brief KS output
}

/*
 * send_cmd_core
 * -------------
 * Sends a message to KickSmash. This is done by generating a "magic"
 * sequence of reads at the ROM address, followed by the CRC-protected
 * message.
 *
 * This function assumes interrupts are already disabled by the caller,
 * and that rom_base reaches the physical ROM without the data cache:
 * either through the cache-inhibited alias set up by sm_rom_alias_open(),
 * or with the data cache and MMU disabled by the caller.
 *
 * smash_cmd_shift selects the ROM bus width: 1 is a 16-bit ROM bus
 * (ROM A0 is CPU A1, one reply word per read), and 2 is a 32-bit ROM
 * bus (ROM A0 is CPU A2, two reply words per read).
 *
 * cmd is the message command to send.
 * arg is a pointer to optional data to send.
 * arglen is the length of optional data to send.
 * reply is a pointer to a buffer for optional reply data.
 *     If reply is NULL, reply data will be received and discarded.
 * replylen is the length of the reply buffer.
 *
 */
static inline __attribute__((always_inline)) uint
send_cmd_core_impl(uint16_t cmd, void *arg, uint16_t arglen,
                   void *reply, uint replymax, uint *replyalen,
                   sm_crc_defer_t *dc)
{
    const uintptr_t rom_base = SM_ROM_BASE;
    uint32_t  crc = 0;
    uint32_t  replycrc = 0;
    uint      replylen = 0;
    uint      replystatus;
    uint16_t *argbuf = arg;
    uint32_t  rombase_value = *VADDR32(rom_base);

    /*
     * Each case expands sm_send_msg() and sm_recv_reply16/32() for one ROM bus
     * width, so the shift and the bus width are constants within them.
     */
    if (smash_cmd_shift == 1) {
        (void) sm_send_msg(rom_base, cmd, arglen, argbuf, 1, dc);
        sm_start_reply(rom_base, arglen, replymax);
        replystatus = sm_recv_reply16(rom_base, reply, replymax, replyalen,
                                      rombase_value, &replylen, &crc,
                                      &replycrc);
    } else {
        (void) sm_send_msg(rom_base, cmd, arglen, argbuf, 2, dc);
        sm_start_reply(rom_base, arglen, replymax);
        replystatus = sm_recv_reply32(rom_base, reply, replymax, replyalen,
                                      rombase_value, &replylen, &crc,
                                      &replycrc);
    }

    /* Cleanup */
    if (((cmd & 0xff) == KS_CMD_MSG_SEND) &&
        (replystatus == KS_STATUS_BADLEN)) {
        /* Kicksmash buffer is full: the caller will send again */
        rom_wait_recover(rombase_value,
                         ROM_RECOVER_COUNT(ROM_RECOVER_BUSY_MS));
    } else if ((replystatus & 0xffffff00) != 0) {
        /* Wait until ROM is accessible again */
        rom_wait_recover(rombase_value, ROM_RECOVER_COUNT(ROM_RECOVER_MS));
    }

    if (((replystatus & 0xffff0000) == 0) && (replystatus != KS_STATUS_CRC)) {
        if (dc != NULL) {
            /* The caller checks the reply CRC: sm_reply_crc_check() */
            dc->dc_check     = 1;
            dc->dc_hdr_crc   = crc;
            dc->dc_reply_crc = replycrc;
            dc->dc_reply_len = replylen;
        } else if ((crc = crc32(crc, reply, replylen)) != replycrc) {
#ifdef SM_MSG_DEBUG
            *VADDR32(0x7770000) = crc;
            *VADDR32(0x7770004) = replycrc;
            *(dptr++) = crc >> 16;
            *(dptr++) = crc;
            *(dptr++) = 0;
            *(dptr++) = 0;
            *(dptr++) = 0xdead;
            *(dptr++) = 0xdead;
#endif
            rom_wait_normal(rombase_value);
            return (MSG_STATUS_BAD_CRC);
        }
    }

    /* Wait for ROM to be normal unless it's a flash operation */
    if ((cmd & 0xf0) != KS_CMD_FLASH_READ)
        rom_wait_normal(rombase_value);
    return (replystatus);
}

TEXT_TO_RAM
uint
send_cmd_core(uint16_t cmd, void *arg, uint16_t arglen,
              void *reply, uint replymax, uint *replyalen)
{
    return (send_cmd_core_impl(cmd, arg, arglen, reply, replymax, replyalen,
                               NULL));
}

#if !defined(ROMFS) && !defined(STANDALONE)
/*
 * send_cmd_core_dcrc
 * ------------------
 * This is send_cmd_core() with the CRC calculations done by the caller,
 * so that they need not run with the data cache off and interrupts
 * disabled. They are a large part of the message time: with the data
 * cache off, a 68040 only calculates about 680 KB/sec.
 *
 * Before the call, set dc->dc_send_crc = sm_msg_crc() and dc->dc_check = 0.
 * After the call (and after the cache is back on), the return value must
 * be passed through sm_reply_crc_check().
 *
 * Not for flash commands, which need the ROM state handling that
 * send_cmd_core() does when the reply CRC is bad.
 */
uint
send_cmd_core_dcrc(uint16_t cmd, void *arg, uint16_t arglen,
                   void *reply, uint replymax, uint *replyalen,
                   sm_crc_defer_t *dc)
{
    return (send_cmd_core_impl(cmd, arg, arglen, reply, replymax, replyalen,
                               dc));
}

/*
 * sm_msg_crc
 * ----------
 * Calculates the CRC of a message to send: length, command, and data.
 */
uint32_t
sm_msg_crc(uint16_t cmd, const void *arg, uint16_t arglen)
{
    uint32_t crc;
    uint16_t hdr[2];

    hdr[0] = arglen;
    hdr[1] = cmd;
    crc = crc32(0, hdr, sizeof (hdr));
    return (crc32(crc, arg, arglen));
}

/*
 * sm_reply_crc_check
 * ------------------
 * Checks the CRC of the reply received by send_cmd_core_dcrc(). Returns
 * rc (that function's return value), or MSG_STATUS_BAD_CRC if the CRC
 * does not match.
 */
uint
sm_reply_crc_check(uint rc, const sm_crc_defer_t *dc, const void *reply)
{
    if (dc->dc_check &&
        (crc32(dc->dc_hdr_crc, reply, dc->dc_reply_len) != dc->dc_reply_crc)) {
        return (MSG_STATUS_BAD_CRC);
    }
    return (rc);
}
#endif
