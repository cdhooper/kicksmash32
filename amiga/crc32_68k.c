/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2026.
 *
 * ---------------------------------------------------------------------
 *
 * CRC-32 calculator for Motorola 68000 family CPUs.
 *
 * This replaces ../fw/crc32.c in the AmigaOS programs. It computes the
 * same CRC (STM32 polynomial 0x04C11DB7, normal form), but handles four
 * bytes per loop instead of one ("slicing by 4"), using four 256-entry
 * tables. The same code is used for all CPUs. Measured on a 2016 byte
 * buffer, in KB/sec:
 *                      byte at a time (C)   this code
 *     68000  7 MHz               37            124
 *     68040 25 MHz             1221           1864
 *     68060 50 MHz             5278           6539
 */

#include <stddef.h>
#include <stdint.h>
#include "crc32.h"

/*
 * crc32_tab[0..255] is the usual byte-at-a-time table, which gives the
 * CRC change caused by the top byte of the CRC. Each following table
 * gives the change caused by a byte which is one position further from
 * the end of a 4-byte group. The tables are generated at the first use,
 * which saves 4K of program file size.
 */
uint32_t crc32_tab[4 * 256] __attribute__((aligned(8)));

void crc32_init(void);

void
crc32_init(void)
{
    unsigned int pos;
    unsigned int bit;
    uint32_t     crc;

    for (pos = 0; pos < 256; pos++) {
        crc = (uint32_t) pos << 24;
        for (bit = 0; bit < 8; bit++)
            crc = (crc << 1) ^ ((crc & 0x80000000) ? 0x04c11db7 : 0);
        crc32_tab[pos] = crc;
    }

    /*
     * The final entry is written last, and is not zero, so it also
     * tells crc32() that the tables are complete. If two tasks get here
     * at the same time, both write the same values.
     */
    for (pos = 256; pos < 4 * 256; pos++) {
        crc = crc32_tab[pos - 256];
        crc32_tab[pos] = (crc << 8) ^ crc32_tab[crc >> 24];
    }
}

/*
 * crc32() calculates the STM32 32-bit CRC. This function may be called
 *         repeatedly to calculate incremental CRC values.
 *
 * @param [in]  crc - Initial value which can be used for repeated calls
 *                    or specify 0 to start new calculation.
 * @param [in]  buf - pointer to buffer holding data.
 * @param [in]  len - length of buffer.
 *
 * @return      CRC-32 value.
 *
 * Buffers of less than 8 bytes are done a byte at a time, without the
 * setup that the main loop needs. Most Kicksmash messages are that
 * small (a 4-byte header, or a few bytes of data), and for those the
 * setup would take longer than the calculation.
 *
 * Main loop: the CRC is exclusive-ORed with the next four data bytes.
 * Each byte of the result then selects one entry from one of the four
 * tables, and the new CRC is the exclusive-OR of those four entries.
 *
 * A table offset is a byte value times 4. Shifts are slow on the 68000
 * (2 clocks per bit position), so instead of shifting each byte down
 * and then multiplying it by 4, the value is rotated left by 2. This
 * puts one byte at bits 2-9 of the low word, where masking it with
 * 0x3fc gives the table offset directly. SWAP then gives the byte which
 * was 16 bits above it. A rotate right by 8 and another SWAP give the
 * other two.
 *
 * The buffer may start at an odd address. One byte is done first in that
 * case, so that the 68000 can read the remainder as longwords.
 */
__asm__(
"       .text\n"
"       .even\n"
"       .globl  _crc32\n"
"_crc32:\n"
"       lea     _crc32_tab,a1\n"
"       tst.l   4092(a1)\n"            // Final table entry: tables complete?
"       bne.s   0f\n"
"       jsr     _crc32_init\n"
"       lea     _crc32_tab,a1\n"
"0:     move.l  4(sp),d0\n"            // CRC
"       move.l  8(sp),a0\n"            // Buffer
"       move.l  12(sp),d1\n"           // Length
"       cmp.l   #8,d1\n"
"       bcc.s   10f\n"
"       tst.w   d1\n"                  // Short buffer: byte at a time
"       beq.s   12f\n"
"       move.l  d2,-(sp)\n"
"11:    rol.l   #8,d0\n"               // Top CRC byte to the bottom
"       moveq   #0,d2\n"
"       move.b  (a0)+,d2\n"
"       eor.b   d0,d2\n"               // Table index
"       clr.b   d0\n"                  // CRC is now shifted left by 8
"       add.w   d2,d2\n"
"       add.w   d2,d2\n"
"       move.l  (a1,d2.w),d2\n"
"       eor.l   d2,d0\n"
"       subq.w  #1,d1\n"
"       bne.s   11b\n"
"       move.l  (sp)+,d2\n"
"12:    rts\n"
"10:    movem.l d2-d5/a2-a4,-(sp)\n"
"       move.l  a1,a4\n"               // Table for byte 3 of group (last)
"       lea     1024(a4),a3\n"          // Table for byte 2
"       lea     1024(a3),a2\n"          // Table for byte 1
"       lea     1024(a2),a1\n"          // Table for byte 0 (first)
"       move.w  #0x3fc,d5\n"            // Table offset mask
"       move.l  a0,d3\n"
"       btst    #0,d3\n"
"       beq.s   1f\n"
"       tst.l   d1\n"
"       beq.s   7f\n"
"       bsr.s   8f\n"                   // Odd address: do one byte
"       subq.l  #1,d1\n"
"1:     move.l  d1,d4\n"
"       lsr.l   #2,d4\n"                // Number of 4-byte groups
"       beq.s   5f\n"
"       subq.l  #1,d4\n"
"       swap    d4\n"                   // Upper 16 bits of count for outer loop
"2:     swap    d4\n"
"3:     move.l  (a0)+,d3\n"
"       eor.l   d3,d0\n"
"       rol.l   #2,d0\n"
"       move.w  d0,d2\n"
"       and.w   d5,d2\n"
"       move.l  (a4,d2.w),d3\n"         // Byte 3
"       swap    d0\n"
"       move.w  d0,d2\n"
"       and.w   d5,d2\n"
"       move.l  (a2,d2.w),d2\n"         // Byte 1
"       eor.l   d2,d3\n"
"       ror.l   #8,d0\n"
"       move.w  d0,d2\n"
"       and.w   d5,d2\n"
"       move.l  (a1,d2.w),d2\n"         // Byte 0
"       eor.l   d2,d3\n"
"       swap    d0\n"
"       and.w   d5,d0\n"
"       move.l  (a3,d0.w),d0\n"         // Byte 2
"       eor.l   d3,d0\n"
"       dbra    d4,3b\n"
"       swap    d4\n"
"       dbra    d4,2b\n"
"5:     and.w   #3,d1\n"                // Remaining 0 to 3 bytes
"       beq.s   7f\n"
"6:     bsr.s   8f\n"
"       subq.w  #1,d1\n"
"       bne.s   6b\n"
"7:     movem.l (sp)+,d2-d5/a2-a4\n"
"       rts\n"
"8:     rol.l   #8,d0\n"                // One byte: top CRC byte to the bottom
"       moveq   #0,d2\n"
"       move.b  (a0)+,d2\n"
"       eor.b   d0,d2\n"                // Table index
"       clr.b   d0\n"                   // CRC is now shifted left by 8
"       add.w   d2,d2\n"
"       add.w   d2,d2\n"
"       move.l  (a4,d2.w),d2\n"
"       eor.l   d2,d0\n"
"       rts\n"
);
