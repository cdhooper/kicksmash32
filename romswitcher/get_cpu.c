/*
 * get_cpu
 * -------
 * CPU identification for the ROM Switcher (STANDALONE), which has no
 * exec.library AttnFlags to consult.
 *
 * This file is assembled for the 68060 (see Makefile) so that
 * MOVEC of 68010+ control registers can be written as instructions instead
 * of raw opcodes. The code must still run on a 68000, so:
 *   - The file contains only top-level assembly: the compiler generates no
 *     code here which could use 68020+ instructions.
 *   - Every branch has an explicit size (.w here). The assembler, set for
 *     the 68060, may otherwise make a long branch a 68020+ bcc.l / bra.l.
 *   - Every MOVEC is reached only after the probe shows the CPU has it, or
 *     is caught by the Illegal Instruction handler below.
 *
 * Copyright 2026 Chris Hooper. This program and source may be used
 * and distributed freely, for any purpose which benefits the Amiga
 * community. Commercial use of the binary, source, or algorithms requires
 * prior written approval from Chris Hooper <amiga@cdh.eebugs.com>.
 * All redistributions must retain this Copyright notice.
 *
 * DISCLAIMER: THE SOFTWARE IS PROVIDED "AS-IS", WITHOUT ANY WARRANTY.
 * THE AUTHOR ASSUMES NO LIABILITY FOR ANY DAMAGE ARISING OUT OF THE USE
 * OR MISUSE OF THIS UTILITY OR INFORMATION REPORTED BY THIS UTILITY.
 */

/*
 * get_cpu
 * -------
 * Identify the CPU by probing for instructions and control register bits.
 * Returns 68000, 68010, 68020, 68030, 68040, or 68060.
 *
 * The 68000 has no VBR and no CACR, and the 68010 has VBR but no CACR.
 * MOVEC of a control register which the CPU lacks causes an Illegal
 * Instruction exception. While probing, the Illegal Instruction vector
 * (offset 0x10) is pointed at a handler which flags the failure and skips
 * the 4-byte MOVEC instruction. That vector is used from RAM at address
 * 0x10: the 68000 has no VBR, and on later CPUs, VBR is set to 0 for the
 * duration of the probe. Only the Illegal Instruction vector is valid at
 * address 0 during the probe (on a 68010 or later, vectors_init() leaves
 * the rest of that RAM alone), so interrupts must be disabled.
 *
 * On 68020 and later CPUs, the CPU is then identified by which CACR bits
 * can be set:
 *   bit 0  = E  (68020) / EI (68030) instruction cache enable
 *   bit 3  = C  (68020) / CI (68030) clear instruction cache (reads as 0)
 *   bit 8  = ED (68030) data cache enable
 *   bit 11 = CD (68030) clear data cache (reads as 0)
 *   bit 31 = DE (68040 and 68060) data cache enable
 *   bit 9  = FD (68030) freeze data cache
 *   bit 14 = NAI (68060) no allocate mode, instruction cache
 * The 68020 CACR only has bits 3:0.
 *
 * A CPU reset turns the caches off, but does not invalidate what is in
 * them. The instruction cache may still hold code of the ROM image which
 * ran before the reset (a different Kickstart bank, or an older version of
 * this ROM at the same addresses). The probe must therefore never turn on
 * an instruction cache which has not been cleared, or the CPU would
 * execute that old code in place of the instructions following the MOVEC:
 *   - On the 68020 and 68030, the cache is cleared by the same CACR write
 *     which enables it.
 *   - On the 68040 and 68060, the instruction cache enable bit (15) is not
 *     probed at all. The data cache enable bit (31) is enough to tell
 *     these CPUs from a 68020 or 68030, and no data is accessed while it
 *     is set. cache_init() invalidates the caches before enabling them.
 *
 * Registers: d0 = result, d1 = test CACR value, d2 = MOVEC failed flag
 * (saved and restored), a0 = original CACR, a1 = original VBR.
 */
__asm__(
"   .text                                                   \n"
"   .even                                                   \n"
"   .globl  _get_cpu                                      \n"
"_get_cpu:                                                \n"
"   move.l  d2, -(sp)                                       \n"
"   move.l  0x10, -(sp)         \n" // Save Illegal Instruction vector
"   lea     9f(pc), a0                                      \n"
"   move.l  a0, 0x10            \n" // Temporary handler
"   move.l  #68000, d0                                      \n"
"   moveq   #0, d2              \n" // Set by handler if MOVEC fails
"   movec   vbr, a1             \n" // Illegal Instruction on 68000
"   tst.l   d2                                              \n"
"   bne.w   8f                  \n" // No VBR: 68000

"   moveq   #0, d1                                          \n"
"   movec   d1, vbr             \n" // Use RAM vectors
"   move.l  #68010, d0                                      \n"
"   movec   cacr, a0            \n" // Illegal Instruction on 68010
"   tst.l   d2                                              \n"
"   bne.w   7f                  \n" // No CACR: 68010

     /* 68020 or later; a0 holds the original CACR */
"   move.l  #68020, d0                                      \n"
"   move.l  #0x80000909, d1     \n" // 020/030 I enable + clear, 040+ D enable
"   movec   d1, cacr            \n" // Check CACR bits
"   movec   cacr, d1                                        \n"
"   movec   a0, cacr            \n" // Restore CACR
"   tst.l   d1                                              \n"
"   beq.w   7f                  \n" // Unexpected: call it a 68020
"   bpl.w   2f                  \n" // No CACR.DE: 68020 or 68030

"   move.l  #68040, d0          \n" // 68040 or 68060
"   move.l  #0x4000, d1         \n" // CACR.NAI (68060)
"   movec   d1, cacr                                        \n"
"   movec   cacr, d1                                        \n"
"   movec   a0, cacr            \n" // Restore CACR
"   tst.l   d1                                              \n"
"   beq.w   7f                  \n" // No CACR.NAI: 68040
"   move.l  #68060, d0                                      \n"
"   bra.w   7f                                              \n"

"2:                             \n" // 68020 or 68030
"   move.l  #0x0200, d1         \n" // CACR.FD (68030)
"   movec   d1, cacr                                        \n"
"   movec   cacr, d1                                        \n"
"   movec   a0, cacr            \n" // Restore CACR
"   tst.l   d1                                              \n"
"   beq.w   7f                  \n" // No CACR.FD: 68020
"   move.l  #68030, d0                                      \n"

"7:                                                         \n"
"   movec   a1, vbr             \n" // Restore VBR
"8:                                                         \n"
"   move.l  (sp)+, 0x10         \n" // Restore Illegal Instruction vector
"   move.l  (sp)+, d2                                       \n"
"   rts                                                     \n"

"9:                             \n" // Illegal Instruction handler
"   moveq   #1, d2                                          \n"
"   addq.l  #4, 2(sp)           \n" // Skip the 4-byte MOVEC
"   rte                         \n" // 68000 and 68010 frames both work
);
