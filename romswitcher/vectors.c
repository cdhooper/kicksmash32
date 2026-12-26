/*
 * CPU interrupt vectors and handlers.
 *
 * This source file is part of the code base for a simple Amiga ROM
 * replacement sufficient to allow programs using some parts of GadTools
 * to function.
 *
 * Copyright 2025 Chris Hooper. This program and source may be used
 * and distributed freely, for any purpose which benefits the Amiga
 * community. All redistributions must retain this Copyright notice.
 *
 * DISCLAIMER: THE SOFTWARE IS PROVIDED "AS-IS", WITHOUT ANY WARRANTY.
 * THE AUTHOR ASSUMES NO LIABILITY FOR ANY DAMAGE ARISING OUT OF THE USE
 * OR MISUSE OF THIS UTILITY OR INFORMATION REPORTED BY THIS UTILITY.
 */
#include <stdint.h>
#include <string.h>
#include "amiga_chipset.h"
#include "util.h"
#include "audio.h"
#include "serial.h"
#include "vectors.h"
#include "med_cmdline.h"
#include "mouse.h"
#include "reset.h"
#include "screen.h"
#include "sprite.h"
#include "timer.h"
#include "keyboard.h"
#include "printf.h"
#include "main.h"

/*
 * See main.c for the memory map.
 */
#define FULL_STACK_REGS 0x400

/*
 * 68000 support. The 68000 has no VBR, so its vectors are always in RAM at
 * address 0, and its exception stack frame has no format/vector word.
 * Each vector in RAM points to a stub (see vector_stubs_68000), which
 * stores the vector offset in the save area before going to the handler.
 *
 * NO_VBR_FLAG    Byte, nonzero if the CPU has no VBR (68000)
 * FAULT68K_FC    Word, 68000 bus/address error function code + R/W + I/N
 * FAULT68K_ADDR  Long, 68000 bus/address error access address
 * FAULT68K_IR    Word, 68000 bus/address error instruction register
 *
 * These are at the end of the runtime counters area (see main.c).
 */
#define NO_VBR_FLAG     0x107c
#define FAULT68K_FC     0x1070
#define FAULT68K_ADDR   0x1072
#define FAULT68K_IR     0x1076
#define STUB68K_SIZE    10      // Bytes per stub in vector_stubs_68000

#define XSTR(x) STR(x)
#define STR(x)  #x

/*
 * Interrupt and exception handlers are ordinary C functions. Each is
 * entered from a small assembly stub (see VECTOR_WRAP), which is what the
 * CPU vector points to. The handlers must not use the gcc "interrupt"
 * function attribute: gcc 16 generates a jump through an unloaded register
 * when one such function ends by calling another.
 *
 * HANDLER keeps a static handler which is only referenced by its stub.
 */
#define HANDLER __attribute__ ((used))

/*
 * SAVE_FULL_FRAME is the assembly which saves all registers and the
 * exception frame's SR, PC and vector offset to the save area. It must
 * run before anything is pushed on the stack. The vector offset is taken
 * from the CPU exception frame, except on the 68000, where the vector stub
 * has already stored it in the save area.
 */
#define SAVE_FULL_FRAME \
    "   movem.l d0-d7/a0-a7, (" XSTR(FULL_STACK_REGS) ").w          \n" \
    "   move.w  (sp), (" XSTR(FULL_STACK_REGS) " + 0x40).w  \n" /* SR */ \
    "   move.l  2(sp), (" XSTR(FULL_STACK_REGS) " + 0x42).w \n" /* PC */ \
    "   tst.b   (" XSTR(NO_VBR_FLAG) ").w                   \n" /* 68000? */ \
    "   bne.s   1f                                          \n" \
    "   move.w  6(sp), (" XSTR(FULL_STACK_REGS) " + 0x46).w \n" /* Vect */ \
    "1:                                                     \n"

/*
 * This structure has a size of 0x48 bytes, and there are two in memory:
 * The first at 0x400 is the interrupt/exception save area.
 * The second at 0x448 is reserved for snapshots of exception frames.
 * They follow the 68000 vector table (0x000-0x3ff).
 */
typedef struct
__attribute__((packed)) {
    uint32_t d[8];
    uint32_t a[8];
    uint16_t sr;
    uint32_t pc;
    uint16_t vect;
} full_stack_regs_t;

uint vblank_ints;

static const char *const vector_names[] = {
                            // Vector Address
    NULL,                   // 0     0x00      Reset initial SP
    "Reset",                // 1     0x04      Reset initial PC
    "Bus Error",            // 2     0x08      Bus Error
    "Address Error",        // 3     0x0c      Address Error
    "Illegal Instruction",  // 4     0x10      Illegal Instruction
    "Divide by Zero",       // 5     0x14      Divide by Zero
    "Check Instruction",    // 6     0x18      Check Instruction (CHK, CHK2)
    "TrapV",                // 7     0x1c      Trap (cpTRAPcc, TRAPcc, TRAPV)
    "Privilege Violation",  // 8     0x20      Privilege Violation
    "Instruction Trace",    // 9     0x24      Instruction Trace
    "CPU Line A",           // 10    0x28      Unimplemented Instr (CPU line A)
    "CPU Line F",           // 11    0x2c      Unimplemented Instr (CPU line F)
    NULL,                   // 12    0x30      Unassigned
    "Coprocessor Error",    // 13    0x34      Coprocessor Protocol Violation
    "Format Error",         // 14    0x38      Format Error
    "Uninitialized Int.",   // 15    0x3c      Uninitialized Interrupt
    NULL, NULL, NULL, NULL, // 16    0x40      Unassigned / reserved
    NULL, NULL, NULL,       // ...             Unassigned / reserved
    NULL,                   // 23    0x5c      Unassigned / reserved
    "Spurious Interrupt",   // 24    0x60      Spurious Interrupt (TBE)
    "INT1 DiskBlk",         // 25    0x64      L1 (DSKBLK, SOFTINT)
    "INT2 Ports",           // 26    0x68      L2 (CIA-A, Zorro, onboard SCSI)
    "INT3 VBlank",          // 27    0x6c      L3 (VERTB, COPER, BLIT)
    "INT4 Audio",           // 28    0x70      L4 (AUD0, AUD1, AUD2, AUD3)
    "INT5 Serial",          // 29    0x74      L5 (Serial RBF, DSKSYNC)
    "INT6 CIAB",            // 30    0x78      L6 (EXTER / INTEN, CIA-B)
    "INT7 NMI",             // 31    0x7c      L7 NMI
    NULL, NULL, NULL, NULL, // 32    0x80      Trap #0
    NULL, NULL, NULL, NULL, // ...
    NULL, NULL, NULL, NULL, // 39    0x9c      Trap #7 - (gcc NULL dereference)
    NULL, NULL, NULL,       // ...
    NULL,                   // 47    0xbc      Trap #15
    "FPCP Branch",          // 48    0xc0      FPCP Branch or Set Unordered Cond
    "FPCP Inexact Result",  // 49    0xc4      FPCP Inexact Result
    "FPCP Divide by Zero",  // 50    0xc8      FPCP Divide by Zero
    "FPCP Underflow",       // 51    0xcc      FPCP Underflow
    "FPCP Operand Error",   // 52    0xd0      FPCP Operand Error
    "FPCP Overflow",        // 53    0xd4      FPCP Overflow
    "FPCP NAN",             // 54    0xd8      FPCP Signaling NAN
    NULL,                   // 55    0xdc      Unassigned / reserved
    "MMU Conf Error",       // 56    0xe0      MMU Configuration Error
    "MC68851 Cfg",          // 57    0xe4      MC68851 PMMU Configuration Error
    "MC68851 Ill",          // 58    0xe8      MC68851 PMMU Illegal Operation
    "MC68851 Prt",          // 59    0xec      MC68851 PMMU Protocol Exception
    "FPCP UEF",             // 60    0xf0      UEF / Unimplemented Eff Address
    "Unimplemented Inst",   // 61    0xf4      Unimplemented Integer Instr (060)
                            // ...             Unassigned / reserved
                            // 64    0x100     User Defined Vector #0
                            // ...
                            // 255   0x3fc     User Defined Vector #191
};

static const char *
get_vector_name(uint vector_offset)
{
    static char txtname[32];
    const char *name = NULL;
    uint vec = (vector_offset >> 2) & 0xff;
    if (vec < ARRAY_SIZE(vector_names))
        name = vector_names[vec];
    if (name == NULL) {
        switch (vec) {
            case 32 ...47:
                sprintf(txtname, "Trap #%u", vec - 32);
                break;
            case 64 ...255:
                sprintf(txtname, "User Defined Vector #%u", vec - 64);
                break;
            default:
                sprintf(txtname, "Unknown Interrupt %u", vec);
                break;
        }
        name = txtname;
    }
    return (name);
}

static void
irq_show_regs_at(full_stack_regs_t *regs)
{
    uint32_t *sp;
    uint32_t sp_reg;
    uint32_t pc_reg;
    uint16_t sr_reg;
    uint16_t vector_offset;
    uint reg;
    uint x;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
#if defined(__GNUC__) && (__GNUC__ >= 7)
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif

    sp_reg = regs->a[7];
    if ((sp_reg < 0x01000) || (sp_reg > 0x10000)) {
        /* Fixup A7 past SR and PC */
        sp_reg = get_sp();
    }
    pc_reg = regs->pc;
    sr_reg = regs->sr;
    vector_offset = regs->vect;
    vblank_ints = 0;
    printf("%s\n", get_vector_name(vector_offset));
    printf("  SP %08x  PC %08x  SR %04x  Vect %04x",
           sp_reg, pc_reg, sr_reg, vector_offset);
    vblank_ints = 0;
    if (*VADDR8(NO_VBR_FLAG)) {
        /*
         * 68000 stack frame: SR and PC (6 bytes). For a bus or address
         * error, the vector stub has removed the extra access information
         * (8 bytes) from the frame and saved it.
         */
        if ((vector_offset == 0x08) || (vector_offset == 0x0c)) {
            printf("  Addr %08x  FC %04x  IR %04x",
                   *VADDR32(FAULT68K_ADDR), *VADDR16(FAULT68K_FC),
                   *VADDR16(FAULT68K_IR));
        }
        sp_reg += 6;
    } else switch (vector_offset >> 12) {
        default:
            /* Invalid format */
            break;
        case 0:
            /*
             * Four-word stack frame
             * =======================
             *
             * Exception (Fmt $0)   PC points to
             * -------------------- -----------------------------------------
             * Interrupt            Next Instruction
             * Format Error         RTE or FRESTORE instruction
             * TRAP #N              Next Instruction
             * Illegal Instruction  Illegal Instruction
             * A-Line Instruction   A-Line Instruction
             * F-Line Instruction   F-Line Instruction
             * Privilege Violation  Instruction causing Violation
             * FP Pre-Instruction   Floating-Point Instruction
             * Unimplemented Int    Unimplemented Integer Instruction
             * Unimplemented Addr   Instruction that used Effective Address
             */
            sp_reg += 8;
            break;
        case 2:
        case 3:
            /*
             * Six-word stack frame
             * ====================
             *
             * Exception (Fmt $2)   PC points to
             * -------------------- -----------------------------------------
             * CHK, CHK2, TRAPcc,   Next Instruction
             * TRAPV, Trace, or
             * Zero Divide
             *
             * Unimplemented FP Ins Next Instruction
             *
             * Address Error        Instruction that caused the error
             *
             *
             * Exception (Fmt $3)   PC points to
             * -------------------- -----------------------------------------
             * FP Post-Instruction  Next Instruction
             */
            printf("  Addr %08x", *ADDR32(sp_reg + 8));
            sp_reg += 12;
            break;
        case 4:
            /*
             * Eight-word stack frame
             * ======================
             *
             * Exception (Fmt $4)      PC points to
             * --------------------    --------------------------------------
             * Data or Instruction     Next Instruction
             * Access Fault (ATC/BERR)
             * BERR Read               Faulting instruction
             * BERR Write              Next Instruction on push/store
             *                         otherwise, Faulting Instruction
             *
             * FP Disabled Exception   Next Instruction
             */
            printf("  Addr %08x  Fault %08x",
                   *ADDR32(sp_reg + 8), *ADDR32(sp_reg + 12));
            sp_reg += 16;
            break;
    }
    printf("\n  Ax ");
    for (reg = 0; reg < ARRAY_SIZE(regs->a); reg++) {
        vblank_ints = 0;
        if (reg != 0)
            printf(" ");
        printf("%08x", regs->a[reg]);
    }
    printf("\n  Dx ");
    for (reg = 0; reg < ARRAY_SIZE(regs->d); reg++) {
        vblank_ints = 0;
        if (reg != 0)
            printf(" ");
        printf("%08x", regs->d[reg]);
    }
#pragma GCC diagnostic pop
    printf("\n");

    sp = (void *)(uintptr_t) sp_reg;
    for (x = 0; x < 32; x++) {
        vblank_ints = 0;
        if ((x & 7) == 0)
            printf("\n ");
        printf(" %08x", *(sp++));
    }
    printf("\n");
}

void
irq_show_regs(uint which)
{
    full_stack_regs_t *regs;

    if (which == 1)
        regs = (full_stack_regs_t *)((uintptr_t) FULL_STACK_REGS) + 1;
    else
        regs = (full_stack_regs_t *)(uintptr_t) FULL_STACK_REGS;

    irq_show_regs_at(regs);
}

static void Default(void);
void reset_hi(void);
__attribute__((noinline)) void irq_debugger(full_stack_regs_t *regs);

static void
Except_report(void)
{
    SAVE_A4();
    GET_A4();
    INT_COUNTER(0)++;  // 0x1000

    full_stack_regs_t *regsave = (void *)(uintptr_t) FULL_STACK_REGS;
    full_stack_regs_t regs;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
#if defined(__GNUC__) && (__GNUC__ >= 7)
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif
    memcpy(&regs, regsave, sizeof (regs));  // Capture last frame
#pragma GCC diagnostic pop
    irq_debugger(&regs);
    RESTORE_A4();
}

/*
 * Except() is the processor Exception handler vector.
 */
HANDLER static void
Except(void)
{
    full_stack_regs_t *regs = (void *)(uintptr_t) FULL_STACK_REGS;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
#if defined(__GNUC__) && (__GNUC__ >= 7)
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif
    memcpy(regs + 1, regs, sizeof (*regs));  // Capture regs to exception save
#pragma GCC diagnostic pop
    Except_report();
}

HANDLER static void
Default(void)
{
    INT_COUNTER(6)++;  // 0x1018
    INT_COUNTER(8)++;  // 0x1020
    if (INT_COUNTER(8) == 100) {
        /*
         * This counter is normally cleared by the regular polling loop.
         * If the polling loop is not making progress, such as due to a
         * spurious interrupt storm, then this counter will reach the
         * limit which triggers entry here.
         */
        Except_report();
    }
}

HANDLER void
Audio(void)
{
    /* Clear audio interrupts */
    *INTREQ = INTREQ_AUD0 | INTREQ_AUD1 | INTREQ_AUD2 | INTREQ_AUD3;
//  *INTENA = INTENA_AUD0 | INTENA_AUD1 | INTENA_AUD2 | INTENA_AUD3; // Disable

    SAVE_A4();
    GET_A4();
    INT_COUNTER(4)++;  // 0x1010
    audio_handler();
    RESTORE_A4();
}

HANDLER void
DiskBlk(void)
{
    INT_COUNTER(1)++;  // 0x1004
    Default();
}

HANDLER void
Ports(void)
{
    uint8_t st;
    *INTREQ  = INTREQ_PORTS;  // clear interrupt
    st = *CIAA_ICR;

    INT_COUNTER(2)++;  // 0x1008

    /*
     * If additional interrupts are handled by this routine in the
     * future, keyboard_irq() will need to change because it's
     * greedy with spin loops.
     */
    if (st & CIA_ICR_TA) {
        *CIAA_ICR = CIA_ICR_TA;  // Disable Timer interrupt
        *COLOR00 = 0xdcc;  // Yellow background !YAY DEBUG!
    }
    if (st & CIA_ICR_SP) {
        /* Keyboard serial input */
        SAVE_A4();
        GET_A4();
        keyboard_irq();
        RESTORE_A4();
    }
}

HANDLER static void
VBlank(void)
{
    SAVE_A4();
    GET_A4();

    static uint16_t mouse_quad_last = 0xffff;
    uint16_t mouse_quad_cur;
    uint entered_on_time = (*VHPOSR >> 8) < 4;
    static uint8_t cop_miss;

    /*
     * The main job of this function is to the reset the bitplane and
     * sprite DMA pointers. This operation must be done at each vertical
     * blank. These two operations are also done by the Copper. It is
     * implemented this way in the ROM Switcher so that if either interrupt
     * service stops (CPU hang) or the Copper stops (Agnus register
     * corruption or severe memory fetch failures) that video continues
     * to be updated.
     */
    if (*ADKCONR & 0x0400) {
        /* Copper is running */
        *ADKCON = 0x0400;  // Clear "Copper is alive"
        cop_miss = 0;
        *COLOR01 = 0x000;  // Black when VBlank and Copper are working
    } else {
        /*
         * A single miss is normal on a fast CPU: this handler can run
         * before the Copper has reached its "alive" write in the current
         * frame, right after having cleared the previous frame's flag.
         * Two misses in a row mean the Copper really stopped. The counter
         * saturates so a long outage cannot wrap it back to a single miss.
         * Either way this handler ran, so override the Copper's Dark
         * Violet unless the Copper is gone.
         */
        if (cop_miss < 2)
            cop_miss++;

        /* Assign copper color when Copper is not working */
        *COLOR01 = (cop_miss >= 2) ? 0x721 : 0x000;
    }

    /* Bitplane pointers are normally updated by the Copper */
    if (entered_on_time) {
        *BPL1PT = BITPLANE_0_BASE;  // Bitplane 0 base address
        *BPL2PT = BITPLANE_1_BASE;  // Bitplane 1 base address
        *BPL3PT = BITPLANE_2_BASE;  // Bitplane 2 base address
    }

    *INTREQ = INTREQ_VERTB;
    INT_COUNTER(3)++;  // 0x100c

    uint32_t sr = irq_disable();
    uint16_t cur = eclk_ticks();
    uint16_t diff = eclk_last_update - cur;
    timer_tick_base += diff;
    eclk_last_update = cur;
    irq_restore(sr);

    int8_t move_x;
    int8_t move_y;
    mouse_quad_cur = *VADDR16(JOY0DAT);  // mouse X and Y counters
    if (mouse_quad_last == 0xffff)
        mouse_quad_last = mouse_quad_cur;
    move_x = (mouse_quad_cur & 0xff) - (mouse_quad_last & 0xff);
    move_y = (mouse_quad_cur >> 8) - (mouse_quad_last >> 8);
    mouse_x += move_x * 2;
    mouse_y += move_y;
    if (mouse_x < 0)
        mouse_x = 0;
    if (mouse_x > SCREEN_WIDTH - 1)
        mouse_x = SCREEN_WIDTH - 1;
    if (mouse_y < 0)
        mouse_y = 0;
    if (mouse_y > SCREEN_HEIGHT + 8)
        mouse_y = SCREEN_HEIGHT + 8;
    mouse_quad_last = mouse_quad_cur;

    /*
     * The first 32-bit word of the sprite data:
     *     Bit 31-24  Bits 0-7 of VSTART
     *     Bit 16-23  Bits 1-8 of HSTART
     *     Bit 15-8   Bits 0-7 of VSTOP
     *     Bit 7      Attach this odd # sprite to previous even # sprite
     *     Bit 6-3    Unused
     *     Bit 2      Bit 8 of VSTART
     *     Bit 1      Bit 8 of VSTOP
     *     Bit 0      Bit 0 of HSTART
     */

    /* Position mouse pointer */
    uint x_start = mouse_x / 2 + 0x80 + MOUSE_SPRITE_XOFFSET;
    uint y_start = mouse_y + 0x2c;
    uint y_end   = y_start + MOUSE_SPRITE_HEIGHT;

    /* Mouse pointer */
    if (sprite0_data != NULL) {
        sprite0_data[0] = sprite_calcpos(x_start, y_start, y_end);

        /* Position cursor */
        if (cursor_visible) {
            if (cursor_visible == 1) {
                x_start = cursor_x_start / 2 + cursor_x * 4 + 0x80;
                y_start = cursor_y_start + cursor_y * 8 + 0x2c;
            } else {
                x_start = dbg_cursor_x * 4 + 0x80;
                y_start = dbg_cursor_y * 8 + 0x2c;
            }
            y_end = y_start + 8;
            sprite1_data[0] = sprite_calcpos(x_start, y_start, y_end);
        } else {
            sprite1_data[0] = 0x00000000;
        }

        /* Sprite pointers are normally updated by the Copper */
        if (entered_on_time) {
            *SPR0PTH = (uintptr_t) sprite0_data;
            *SPR1PTH = (uintptr_t) spritex_data;
            *SPR2PTH = (uintptr_t) sprite1_data;
            *SPR3PTH = (uintptr_t) spritex_data;
            *SPR4PTH = (uintptr_t) spritex_data;
            *SPR5PTH = (uintptr_t) spritex_data;
            *SPR6PTH = (uintptr_t) spritex_data;
            *SPR7PTH = (uintptr_t) spritex_data;
        }
    }

    if (vblank_ints++ > 180) {  // 3 seconds
        printf("\nStuck?\n");
        full_stack_regs_t *regsave = (void *)(uintptr_t) FULL_STACK_REGS;
        full_stack_regs_t regs;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
#if defined(__GNUC__) && (__GNUC__ >= 7)
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif
        memcpy(&regs, regsave, sizeof (regs));  // Capture VBlank entry frame
#pragma GCC diagnostic pop
        irq_debugger(&regs);
    }
    RESTORE_A4();
}

/*
 * Null copper list
 *
 * cp = null_mode_copper_list = alloc_chipmem(sizeof(cop_t) * 4);
 * CMOVE(cp, R_COLOR00, 0x0000);   // background is black
 * CMOVE(cp, R_BPLCON0, 0x0000);   // no planes to fetch from
 * CWAIT(cp, 255, 255);    // COPEND
 * CWAIT(cp, 255, 255);    // COPEND really
 *
 * // install this list and turn DMA on
 * custom.cop1lc = PREP_DMA_MEM(null_mode_copper_list);
 * custom.copjmp1 = 0;
 * custom.dmacon = DMAF_SETCLR | DMAF_MASTER | DMAF_RASTER | DMAF_COPPER;
 */

/* Serial() is Amiga interrupt L5 (Serial RBF, DSKSYNC) */
HANDLER void
Serial(void)
{
    SAVE_A4();
    GET_A4();
    INT_COUNTER(5)++;  // 0x1014
    serial_poll();
    RESTORE_A4();
}

/*
 * NMI() is Amiga interrupt L7 (Non-Maskable Interrupt)
 */
HANDLER void
NMI(void)
{
    INT_COUNTER(7)++;  // 0x101c
    Default();
}

/*
 * VECTOR_WRAP(func) generates the stub _func, which the CPU enters for an
 * interrupt or exception. It saves the full register frame, calls the C
 * handler func() with the registers that a C function may modify
 * preserved, and returns from the exception.
 */
#define VECTOR_WRAP(func)                                               \
    void _##func(void);                                                 \
    __asm__(                                                            \
    "   .text                                                   \n"     \
    "   .even                                                   \n"     \
    "   .globl  __" #func "                                     \n"     \
    "__" #func ":                                               \n"     \
    SAVE_FULL_FRAME                                                     \
    "   movem.l d0-d1/a0-a1, -(sp)                              \n"     \
    "   jbsr    _" #func "                                      \n"     \
    "   movem.l (sp)+, d0-d1/a0-a1                              \n"     \
    "   rte                                                     \n")
#define VECTOR(func) _##func

VECTOR_WRAP(Audio);
VECTOR_WRAP(VBlank);
VECTOR_WRAP(DiskBlk);
VECTOR_WRAP(Ports);
VECTOR_WRAP(Serial);
VECTOR_WRAP(NMI);
VECTOR_WRAP(Default);
VECTOR_WRAP(Except);

/*
 *  Vector Address Function  Description
 *  0      0                 Reset initial SP (not used with VBR)
 *  1      4       reset_hi  Reset initial PC (not used with VBR)
 *  2      8       BusErr    Bus Error
 *  3      c       AddrErr   Address Error
 *  4      10      IllInst   Illegal Instruction
 *  5      14      DivZero   Divide by Zero
 *  6      18      ChkInst   Check Instruction (CHK, CHK2)
 *  7      1c      TrapV     Trap Vector (cpTRAPcc, TRAPcc, TRAPV)
 *  8      20      PrivVio   Privilege Violation
 *  9      24      Trace     Instruction Trace
 *  10     28      ExLineA   Unimplemented Instruction (FPU line A)
 *  11     2c      ExLineF   Unimplemented Instruction (FPU line F)
 *  12     30      ?         Unassigned
 *  13     34      CopErr    Coprocessor Protocol Violation
 *  14     38      FmtErr    Format Error
 *  15     3c      UninitI   Uninitialized Interrupt
 *  ...                      Unassigned / reserved
 *  24     60      SpurIRQ   Spurious Interrupt (TBE)
 *  25     64      DiskBlk   L1 (DSKBLK, SOFTINT)
 *  26     68      Ports     L2 (CIA-A, Zorro, onboard SCSI)
 *  27     6c      VBlank    L3 (VERTB, COPER, BLIT)
 *  28     70      Audio     L4 (AUD0, AUD1, AUD2, AUD3)
 *  29     74      Serial    L5 (Serial RBF, DSKSYNC)
 *  30     78      Int6      L6 (EXTER / INTEN, CIA-B)
 *  31     7c      NMI       L7 NMI
 *  32     80                Trap #0
 *  ...                      Traps #1..#6
 *  39     9c                Trap #7 - generated by gcc for NULL dereference
 *  ...                      Traps #8..#14
 *  47     bc                Trap #15
 *  48     c0                FPCP Branch or Set on Unordered Condition
 *  49     c4                FPCP Inexact Result
 *  50     c8                FPCP Divide by Zero
 *  51     cc                FPCP Underflow
 *  52     d0                FPCP Operand Error
 *  53     d4                FPCP Overflow
 *  54     d8                FPCP Signaling NAN
 *  55     dc                Unassigned / reserved
 *  56     e0                MMU Configuration Error
 *  57     e4                MC68851-specific PMMU Configuration Error
 *  58     e8                MC68851-specific PMMU Illegal Operation
 *  59     ec                MC68851-specific PMMU Protocol Exception
 *  60     f0                FPCP UEF / Unimplemented Effective Address
 *  61     f4                Unimplemented integer instruction (68060)
 *  ...                      Unassigned / reserved
 *  64     100               User Defined Vector #0
 *  ...
 *  255    3fc               User Defined Vector #191
 */
__attribute__ ((section (".text"), aligned(8)))
const void *vectors[] =
{
    VECTOR(Default), VECTOR(Default), VECTOR(Except),  VECTOR(Except),  // 0
    VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  // 4
    VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  // 8
    VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  // 12
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 16
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 20
    VECTOR(Default), VECTOR(DiskBlk), VECTOR(Ports),   VECTOR(VBlank),  // 24
    VECTOR(Audio),   VECTOR(Serial),  VECTOR(Default), VECTOR(NMI),     // 28
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 32
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 36
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 40
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 44
    VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  // 48
    VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  // 52
    VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  VECTOR(Except),  // 56
    VECTOR(Except),  VECTOR(Except),  VECTOR(Default), VECTOR(Default), // 60

    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 64
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 68
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 72
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 76
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 80
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 84
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 88
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 92
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 96
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 100
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 104
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 108
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 112
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 116
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 120
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 124

    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 128
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 132
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 136
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 140
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 144
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 148
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 152
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 156
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 160
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 164
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 168
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 172
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 176
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 180
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 184
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 188

    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 192
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 196
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 200
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 204
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 208
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 212
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 216
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 220
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 224
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 228
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 232
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 236
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 240
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 244
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 248
    VECTOR(Default), VECTOR(Default), VECTOR(Default), VECTOR(Default), // 252
};

/*
 * Number of vectors defined by the CPU (0-63), which on a 68000 (no VBR)
 * each have a stub in vector_stubs_68000. Vectors 64-255 are user vectors,
 * which only a vectored interrupt can reach. No Amiga hardware supplies a
 * user vector number, so on a 68000 they go to vector_irq_rom_68000.
 */
#define RAM_VECTORS 64

/*
 * vector_stubs_68000
 * ------------------
 * One 10-byte stub per vector, used only on the 68000. The 68000 exception
 * frame does not say which vector was taken, so each stub stores its
 * vector offset where SAVE_FULL_FRAME() would have saved it from the
 * frame, then branches to common code which jumps to the handler in
 * vectors[]. No registers are modified before the handler is entered.
 *
 * A 68000 bus or address error (vectors 2 and 3) stacks 8 bytes of access
 * information below the SR and PC. The common code saves that information
 * and removes it from the stack, so that the handler sees (and returns
 * with RTE through) a normal SR + PC frame. Returning will resume at the
 * stacked PC, which on the 68000 is only near the faulting instruction.
 */
__asm__(
"   .text                                                   \n"
"   .even                                                   \n"
"_vector_stubs_68000:                                       \n"
"   .set    vecoff, 0                                       \n"
"   .rept   " XSTR(RAM_VECTORS) "                           \n"
"   move.w  #vecoff, (" XSTR(FULL_STACK_REGS) " + 0x46).w   \n"
"   bra.w   _vector_stub_common_68000                       \n"
"   .set    vecoff, vecoff + 4                              \n"
"   .endr                                                   \n"
"_vector_stub_common_68000:                                 \n"
"   cmpi.w  #0x10, (" XSTR(FULL_STACK_REGS) " + 0x46).w     \n"
"   bhs.s   1f                                              \n"
"   move.w  (sp), (" XSTR(FAULT68K_FC) ").w                 \n"
"   move.l  2(sp), (" XSTR(FAULT68K_ADDR) ").w              \n"
"   move.w  6(sp), (" XSTR(FAULT68K_IR) ").w                \n"
"   addq.l  #8, sp                \n" // Remove access information
"1:                                                         \n"
"   subq.l  #4, sp                \n" // Space for handler address
"   move.l  a0, -(sp)                                       \n"
"   movea.w (" XSTR(FULL_STACK_REGS) " + 0x46).w, a0        \n"
"   adda.l  #_vectors, a0                                   \n"
"   move.l  (a0), 4(sp)           \n" // Handler address from vectors[]
"   move.l  (sp)+, a0                                       \n"
"   rts                           \n" // Go to handler
);
extern const char vector_stubs_68000[];

/*
 * vector_irq_rom_68000
 * --------------------
 * On the A1000, A500 and A2000, the 68000 interrupt acknowledge cycle is
 * not autovectored by hardware. The CPU reads the vector number from ROM
 * at 0xfffff0 + 2 * level, which is the last 16 bytes of the ROM image.
 * If the image doesn't have the vector numbers 24-31 there (such as an
 * image shorter than 512K, followed by erased flash which reads 0xff),
 * the CPU takes whatever vector the ROM data gives.
 *
 * All user vectors (64-255, including 255 for erased flash) point here. A user vector can only be reached by a
 * vectored interrupt, and when the 68000 accepts an interrupt it sets the
 * SR interrupt mask to that interrupt's level. That level selects the
 * autovector stub, so the interrupt is handled normally. Registers are
 * not modified. INT_COUNTER(12) counts these interrupts.
 */
#define IRQ_ROM_COUNTER    0x1030  // INT_COUNTER(12)
__asm__(
"   .text                                                   \n"
"   .even                                                   \n"
"_vector_irq_rom_68000:                                     \n"
"   addq.l  #1, (" XSTR(IRQ_ROM_COUNTER) ").w               \n"
"   subq.l  #4, sp                \n" // Space for stub address
"   move.l  d0, -(sp)                                       \n"
"   move.w  sr, d0                                          \n"
"   andi.l  #0x0700, d0           \n" // Level being serviced << 8
"   lsr.w   #7, d0                \n" // Level * 2
"   move.w  d0, -(sp)                                       \n"
"   lsl.w   #2, d0                \n" // Level * 8
"   add.w   (sp)+, d0             \n" // Level * 10 (STUB68K_SIZE)
"   addi.l  #_vector_stubs_68000 + 24 * " XSTR(STUB68K_SIZE) ", d0 \n"
"   move.l  d0, 4(sp)                                       \n"
"   move.l  (sp)+, d0                                       \n"
"   rts                           \n" // Go to autovector stub
);
extern const char vector_irq_rom_68000[];

/*
 * vbr_set
 * -------
 * Set the CPU Vector Base Register. Returns 0 if the CPU has no VBR
 * (68000), in which case the vectors in RAM at address 0 are used.
 *
 * The 68000 takes an Illegal Instruction exception on MOVEC. The vector
 * for that exception at address 0x10 is temporarily pointed at a handler
 * which flags the failure and skips the MOVEC instruction. A 68010 or
 * later CPU executes the MOVEC without an exception, so it doesn't matter
 * where its VBR pointed before (a soft reset doesn't clear VBR).
 *
 * This must be called with interrupts disabled, and does not use globals
 * (it runs before globals_init()).
 */
static uint
vbr_set(const void *vbr)
{
    uint no_vbr;

    __asm__ __volatile__(
        "move.l  0x10, -(sp)    \n\t"  // Save Illegal Instruction vector
        "lea     9f(pc), a0     \n\t"
        "move.l  a0, 0x10       \n\t"  // Temporary handler
        "moveq   #0, %0         \n\t"
        "move.l  %1, d0         \n\t"
        ".long   0x4e7b0801     \n\t"  // movec d0,vbr: Illegal Inst on 68000
        "bra.s   8f             \n"
        "9:                     \n\t"  // Illegal Instruction handler
        "moveq   #1, %0         \n\t"  // No VBR (68000)
        "addq.l  #4, 2(sp)      \n\t"  // Skip the 4-byte MOVEC
        "rte                    \n"
        "8:                     \n\t"
        "move.l  (sp)+, 0x10"          // Restore Illegal Instruction vector
        : "=&d" (no_vbr)
        : "r" (vbr)
        : "d0", "a0", "memory", "cc");

    return (!no_vbr);
}

void
vectors_init(void *base)
{
    volatile uint32_t *ram_vectors = base;
    uint vec;
    uint have_vbr;

    /*
     * VECTOR_BASE_IN_RAM copies all 256 vectors to base (address 0).
     */
#undef VECTOR_BASE_IN_RAM
#ifdef VECTOR_BASE_IN_RAM
    memcpy(base, vectors, sizeof (vectors));
    have_vbr = vbr_set(base);     // Set up vector base in RAM
#else
    have_vbr = vbr_set(vectors);  // Set up vector base in ROM
#endif

    if (!have_vbr) {
        /*
         * No VBR (68000): the CPU always uses vectors at address 0,
         * so base must be 0. Vectors 0 and 1 (reset SP and PC) are only
         * read from ROM.
         */
        for (vec = 2; vec < RAM_VECTORS; vec++) {
            ram_vectors[vec] = (uintptr_t) vector_stubs_68000 +
                               vec * STUB68K_SIZE;
        }
        /* Vectored interrupts with a bad vector number from ROM */
        for (vec = RAM_VECTORS; vec < 256; vec++)
            ram_vectors[vec] = (uintptr_t) vector_irq_rom_68000;
    }
    *VADDR8(NO_VBR_FLAG) = !have_vbr;

    memset((void *)&INT_COUNTER(0), 0, 10 * 4);  // Wipe interrupt counters
    INT_COUNTER(12) = 0;
}

__attribute__((noinline))
void
irq_debugger(full_stack_regs_t *regs)
{
    extern uint8_t serial_active;

    if (INT_COUNTER(9) < 4) {
        /* Allow up to four stacked exceptions */
        INT_COUNTER(9)++;
        vblank_ints = 0;
        serial_active = 1;

        irq_show_regs_at(regs);
        printf("Forcing cmdline...\n");
        debug_cmdline();
        INT_COUNTER(9)--;
    } else {
        /* Give up */
        uint count;
        uint delay;
        INT_COUNTER(10) = regs->pc;
        INT_COUNTER(11) = regs->vect;
        *COLOR00 = 0xf00;   // Red screen of death
        *CIAA_DDRA = 0x03;  // CIA LED+OVL=output
        for (count = 0; count < 20; count++) {
            *CIAA_PRA = 0x00;         // Set power LED bright
            for (delay = 0; delay < 40000; delay++)
                (void) *CIAA_PRA;   // about 50 ms
            *CIAA_PRA = 0x02;         // Set power LED dim
            for (delay = 0; delay < 40000; delay++)
                (void) *CIAA_PRA;   // about 50 ms
        }
        reset_cpu();
    }
}
