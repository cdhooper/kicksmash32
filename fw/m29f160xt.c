/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2024.
 *
 * ---------------------------------------------------------------------
 *
 * M29F160xT / MX29F800x specific code (read, write, erase, status, etc).
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "board.h"
#include "main.h"
#include "printf.h"
#include "uart.h"
#include "m29f160xt.h"
#include "irq.h"
#include "utils.h"
#include "timer.h"
#include "gpio.h"
#include "usb.h"
#include "smash_cmd.h"
#include "pin_tests.h"
#include "config.h"
#include "kbrst.h"
#include "msg.h"
#include "persist.h"
#include <libopencm3/stm32/dma.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/timer.h>
#include <libopencm3/cm3/nvic.h>

#undef  DEBUG_SIGNALS

#define EE_CHIP_SIZE            (1 << 20)   // 1M words per flash chip (set)
#define MX_ERASE_SECTOR_SIZE    (32 << 10)  // 32K-word blocks

#define MX_STATUS_FAIL_PROGRAM  0x10  // Status code - failed to program
#define MX_STATUS_FAIL_ERASE    0x20  // Status code - failed to erase
#define MX_STATUS_COMPLETE      0x80  // Status code - operation complete

#define EE_MODE_ERASE           0     // Waiting for erase to complete
#define EE_MODE_PROGRAM         1     // Waiting for program to complete

#define EE_STATUS_NORMAL        0     // Normal status
#define EE_STATUS_ERASE_TIMEOUT 1     // Erase timeout
#define EE_STATUS_PROG_TIMEOUT  2     // Program timeout
#define EE_STATUS_ERASE_FAILURE 3     // Erase failure
#define EE_STATUS_PROG_FAILURE  4     // Program failure

/*
 * EE_MODE_32      = 32-bit flash
 * EE_MODE_32_SWAP = 32-bit flash low / high flash swapped
 * EE_MODE_16_LOW  = 16-bit flash low device (bits 0-15)
 */
uint            ee_mode         = EE_MODE_32;
uint            ee_default_mode = EE_MODE_32;
static uint32_t ee_cmd_mask;
static uint32_t ee_addr_shift;
static uint32_t ee_status = EE_STATUS_NORMAL;  // Status from program/erase

static uint32_t ticks_per_20_nsec;
static uint32_t ticks_per_30_nsec;
static uint32_t ticks_per_35_nsec;
static uint64_t ee_last_access = 0;
static bool     ee_enabled = false;
static bool     ee_write_bug = true;
static uint32_t ee_status_addr = 0;  // Chip base address for status polling

/*
 * ee_device_size
 * --------------
 * Returns the size of the flash address space in words. Kicksmash32 has
 * one 1M word chip set (two 16-bit chips side by side). Kicksmash16 has
 * two 1M word 16-bit chips, selected by A20.
 */
static uint32_t
ee_device_size(void)
{
    return (board_is_ks16 ? (EE_CHIP_SIZE * 2) : EE_CHIP_SIZE);
}

/*
 * ee_chip_base
 * ------------
 * Returns the base word address of the flash chip which holds addr.
 * Command unlock cycles and status reads must be directed to that chip.
 */
static uint32_t
ee_chip_base(uint32_t addr)
{
    return (addr & ~(EE_CHIP_SIZE - 1));
}

/*
 * address_output
 * --------------
 * Writes the specified value to the address output pins.
 */
static void
address_output(uint32_t addr)
{
    GPIO_ODR(SOCKET_A0_PORT)   = addr & 0xffff;           // Set A0-A12
    if (board_is_ks16) {
        /* A13-A17=PA1-PA5 A18-A20=PB10-PB12 */
        GPIO_BSRR(SOCKET_A13_PORT) = 0x003e0000 |             // Clear A13-A17
                                     ((addr >> 12) & 0x003e); // Set A13-A17
        GPIO_BSRR(FLASH_A18_PORT)  = 0x1c000000 |             // Clear A18-A20
                                     ((addr >> 8) & 0x1c00);  // Set A18-A20
    } else {
        GPIO_BSRR(SOCKET_A13_PORT) = 0x00fe0000 |             // Clear A13-A19
                                     ((addr >> 12) & 0x00fe); // Set A13-A19
    }
}

#if 0
/*
 * address_input
 * -------------
 * Returns the current value present on the address pins.
 */
static uint32_t
address_input(void)
{
    uint32_t addr = GPIO_IDR(SOCKET_A0_PORT);
    addr |= ((GPIO_IDR(SOCKET_A16_PORT) & 0x00f0) << (16 - 4));
    return (addr);
}
#endif

/*
 * ee_address_override
 * -------------------
 * Override the Flash bank select address lines: A17, A18, and A19 on
 * Kicksmash32, or A18, A19, and A20 on Kicksmash16. Below, A17-A19 refer
 * to the bank select bits on either board.
 *
 * override = 0  Record new override (if suspended, it is applied at restore)
 * override = 1  Temporarily disable override
 * override = 2  Restore previous override
 * override = 3  Force restore previous override (rewrite pin state)
 *
 * bits
 *   0    1=Drive A17
 *   1    1=Drive A18
 *   2    1=Drive A19
 *   3    Unused
 *   4    A17 driven value
 *   5    A18 driven value
 *   6    A19 driven value
 *   7    Unused
 */
void
ee_address_override(uint8_t bits, uint override)
{
    uint           bit;
    static uint8_t old  = 0xff;
    static uint8_t last = 0xff;  // first override call should set I/O state
    static const uint32_t ports32[] =
                          { FLASH_A17_PORT, FLASH_A18_PORT, FLASH_A19_PORT };
    static const uint16_t pins32[]  =
                          { FLASH_A17_PIN,  FLASH_A18_PIN,  FLASH_A19_PIN };
    static const uint32_t ports16[] =
                          { FLASH_A18_PORT, FLASH_A19_PORT, FLASH_A20_PORT };
    static const uint16_t pins16[]  =
                          { FLASH_A18_PIN,  FLASH_A19_PIN,  FLASH_A20_PIN };
    const uint32_t *ports = board_is_ks16 ? ports16 : ports32;
    const uint16_t *pins  = board_is_ks16 ? pins16  : pins32;

    switch (override) {
        default:
        case 0:  // Record new override
            if (old != 0xff) {
                /*
                 * Override is suspended for flash access. Don't drive
                 * the pins now; apply the new value at restore.
                 */
                old = bits;
                return;
            }
            break;
        case 1:  // Temporarily disable override
            if (old == 0xff)
                old = last;
            bits = 0;
            break;
        case 2:  // Restore previous override
            if (old == 0xff)
                return;
            bits = old;
            old = 0xff;
            break;
        case 3:  // Force restore previous override
            /*
             * While suspended, last holds the suspended state (0), so
             * the override to restore is the one saved in old.
             */
            if (old != 0xff) {
                bits = old;
                old = 0xff;
            } else {
                bits = last;
            }
            last = 0xff;  // Force pin state to be rewritten
            break;
    }

    if (bits == last)
        return;

    for (bit = 0; bit < 3; bit++) {
        uint32_t port  = ports[bit];
        uint16_t pin   = pins[bit];
        if (bits & BIT(bit)) {
            /* Drive address pin */
            uint     shift = (bits & BIT(bit + 4)) ? 0 : 16;
            gpio_setmode(port, pin, GPIO_SETMODE_OUTPUT_PPULL_50);
            GPIO_BSRR(port) = pin << shift;
#undef ADDR_OVERRIDE_DEBUG
#ifdef ADDR_OVERRIDE_DEBUG
            if ((override == 0) && (bits != last))
                printf(" A%u=%u", 17 + board_is_ks16 + bit, !shift);
#endif
        } else {
            /* Disable drive */
            gpio_setmode(port, pin, GPIO_SETMODE_INPUT);
#ifdef ADDR_OVERRIDE_DEBUG
            if ((override == 0) && (bits != last))
                printf(" !A%u", 17 + board_is_ks16 + bit);
#endif
        }
    }
#ifdef ADDR_OVERRIDE_DEBUG
    if (override == 0)
        printf("\n");
#endif
    last = bits;
}

/*
 * address_output_enable
 * ---------------------
 * Enables the address pins for output.
 */
static void
address_output_enable(void)
{
    ee_address_override(0, 1);  // Suspend A19-A18-A17 override

    /* A0-A12=PC0-PC12 A13-A19=PA1-PA7 */
    GPIO_CRL(SOCKET_A0_PORT)  = 0x33333333;  // Output Push-Pull
    GPIO_CRH(SOCKET_A0_PORT)  = 0x00033333;  // Not PC13-PC15 (weak drive)
    if (board_is_ks16) {
        /*
         * A13-A17=PA1-PA5. PA6 is not connected and PA7 is SOCKET_CE,
         * so leave those as input. Flash A18-A20 are only on PB10-PB12.
         */
        GPIO_CRL(SOCKET_A13_PORT) = 0x44333338;  // PA0=FILTER_OE = Input PU
        gpio_setmode(FLASH_A18_PORT,
                     FLASH_A18_PIN | FLASH_A19_PIN | FLASH_A20_PIN,
                     GPIO_SETMODE_OUTPUT_PPULL_50);
    } else {
        GPIO_CRL(SOCKET_A13_PORT) = 0x33333338;  // PA0=FILTER_OE = Input PU
    }
}

/*
 * address_output_disable
 * ----------------------
 * Reverts the address pins back to input (don't drive).
 */
void
address_output_disable(void)
{
    /* A0-A12=PC0-PC12 A13-A19=PA1-PA7 */
    if (board_is_standalone) {
        GPIO_CRL(SOCKET_A0_PORT)   = 0x88888888;  // Input Pull-Up / Pull-Down
        GPIO_CRH(SOCKET_A0_PORT)   = 0x44488888;  // Not PC13-PC15
        GPIO_CRL(SOCKET_A13_PORT)  = 0x88888888;  // PA0=FILTER_OE = Input PU
        GPIO_ODR(SOCKET_A0_PORT)   = 0x0000;      // Pull down A0-A12
        GPIO_BSRR(SOCKET_A13_PORT) = 0x003e0000;  // Pull down A13-A17
    } else {
        GPIO_CRL(SOCKET_A0_PORT)   = 0x44444444;  // Input
        GPIO_CRH(SOCKET_A0_PORT)   = 0x44444444;
        GPIO_CRL(SOCKET_A13_PORT)  = 0x44444448;  // PA0=FILTER_OE = Input PU
    }
    ee_address_override(0, 3);  // Restore previous A19-A18-A17 override
}

/*
 * data_output
 * -----------
 * Writes the specified value to the data output pins.
 */
void
data_output(uint32_t data)
{
    GPIO_ODR(FLASH_D0_PORT)  = data;                      // Set D0-D15
    GPIO_ODR(FLASH_D16_PORT) = (data >> 16);              // Set D16-D31
}

/*
 * data_input
 * ----------
 * Returns the current value present on the data pins.
 */
static uint32_t
data_input(void)
{
    /*
     * Board Rev 2+
     *
     * D0-D15  = PD0-PD15
     * D16-D15 = PE0-PE15
     */
    return (GPIO_IDR(FLASH_D0_PORT) | (GPIO_IDR(FLASH_D16_PORT) << 16));
}

/*
 * data_output_enable
 * ------------------
 * Enables the data pins for output.
 */
void
data_output_enable(void)
{
    GPIO_CRL(FLASH_D0_PORT)  = 0x33333333; // Output Push-Pull
    GPIO_CRH(FLASH_D0_PORT)  = 0x33333333;
    GPIO_CRL(FLASH_D16_PORT) = 0x33333333;
    GPIO_CRH(FLASH_D16_PORT) = 0x33333333;
}

/*
 * data_output_disable
 * -------------------
 * Reverts the data pins back to input (don't drive).
 */
void
data_output_disable(void)
{
    /* D0-D15 = PD0-PD15, D16-D31=PE0-PE15 */
    GPIO_CRL(FLASH_D0_PORT)  = 0x88888888; // Input Pull-Up / Pull-Down
    GPIO_CRH(FLASH_D0_PORT)  = 0x88888888;
    GPIO_CRL(FLASH_D16_PORT) = 0x88888888;
    GPIO_CRH(FLASH_D16_PORT) = 0x88888888;
    data_output(0);
}

/*
 * we_output
 * ---------
 * Drives the WE# (flash write enable) pin with the specified value.
 */
static void
we_output(uint value)
{
#ifdef DEBUG_SIGNALS
    printf(" WE=%d", value);
#endif
    gpio_setv(FLASH_WE_PORT, FLASH_WE_PIN, value);
}

/*
 * we_enable
 * ---------
 * Enables or disables WE# pin output
 */
static void
we_enable(uint value)
{
    gpio_setmode(FLASH_WE_PORT, FLASH_WE_PIN, GPIO_SETMODE_OUTPUT_PPULL_50);
}

/*
 * oe_output
 * ---------
 * Drives the OE# (flash output enable) pin with the specified value.
 */
void
oe_output(uint value)
{
#ifdef DEBUG_SIGNALS
    printf(" OE=%d", value);
#endif
    gpio_setv(FLASH_OE_PORT, FLASH_OE_PIN, value);
}

/*
 * oe_output_enable
 * ----------------
 * Enable drive of the FLASH_OE pin, which is flash output enable OE#.
 */
void
oe_output_enable(void)
{
    /* FLASH_OE = PB13 */
    GPIO_CRH(FLASH_OE_PORT) = (GPIO_CRH(FLASH_OE_PORT) & 0xff0fffff) |
                              0x00100000;  // Output

//  gpio_setmode(FLASH_OE_PORT, FLASH_OE_PIN, GPIO_SETMODE_OUTPUT_PPULL_50);
}

/*
 * oe_output_disable
 * -----------------
 * Disable drive of the FLASH_OE pin, which is flash output enable OE#.
 */
void
oe_output_disable(void)
{
    /* FLASH_OE = PB13 */
    GPIO_CRH(FLASH_OE_PORT) = (GPIO_CRH(FLASH_OE_PORT) & 0xff0fffff) |
                              0x00400000;  // Input

//  gpio_setmode(FLASH_OE_PORT, FLASH_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);
}

void
ee_set_mode(uint new_mode)
{
    if (board_is_ks16)
        new_mode = EE_MODE_16_LOW;  // Kicksmash16 flash is only 16-bit
    else if ((new_mode != EE_MODE_16_LOW) && (new_mode != EE_MODE_32_SWAP))
        new_mode = EE_MODE_32;  // Unsupported modes fall back to 32-bit
    ee_mode = new_mode;
    persist.sp_ee_mode = new_mode;  // Updater replies in the same mode
    if (ee_mode == EE_MODE_16_LOW) {
        ee_cmd_mask = 0x0000ffff;  // 16-bit low
        ee_addr_shift = 1;
        msg_mode(16);
    } else {
        ee_cmd_mask = 0xffffffff;  // 32-bit
        ee_addr_shift = 2;
        msg_mode(32);
    }
}

/*
 * ee_enable
 * ---------
 * Enables drivers to the EEPROM device, including OE# and WE#.
 * Data lines are left floating.
 */
void
ee_enable(void)
{
    if (ee_enabled)
        return;
    address_output(0);
    address_output_enable();
    we_output(1);  // WE# disabled
    oe_output(1);
    oe_output_enable();
    data_output_disable();
    ee_enabled = true;
    ee_read_mode();
    ee_last_access = timer_tick_get();
    ee_set_mode(ee_mode);
}

/*
 * ee_disable
 * ----------
 * Tri-states all address and data lines to the device.
 */
void
ee_disable(void)
{
    if (ee_enabled == false)
        return;
    we_output(1);
    oe_output_disable();
    address_output_disable();
    data_output_disable();
    timer_delay_usec(50);
    ee_enabled = false;
    ee_last_access = 0;
}

/*
 * ee_read_word
 * ------------
 * Performs a single address read, with appropriate timing.
 *
 * M29F160xT read timing waveform
 *
 *   Address  ####<------Address Stable------->#########
 *            ________                        __________
 *   CE#              \______________________/
 *            ______________                  __________
 *   OE#                    \________________/
 *
 *            High-Z                               High-Z
 *   DATA-OUT ~~~~~~~~~~~~~~~~~~~<-Data Out Valid->~~~~~~
 *
 * M29F160xT timing notes
 *   tRC  - Address valid to Next Address valid  (min 55ns)
 *   tACC - Address stable to Data Out Valid     (max 55ns)
 *   tLZ  - CE Low to Output Transition          (max 0ns)
 *   tCE  - CE low to Data Out Valid             (max 55ns)
 *   tOLZ - OE low to Output Transition          (min 0ns)
 *   tOE  - OE low to Data Out Valid             (max 20ns)
 *   tHZ  - CE high to Data OUT High-Z           (max 15ns)
 *   tDF  - OE high to Data OUT High-Z           (max 15ns)
 *   tOH  - OE high to Data Out no longer valid  (min 0ns)
 *
 * Timing comparison with M29F800CB
 *       MXIC        Micron
 *      M29F800CB   M29F160FT
 * tOE   30ns        20ns        Time to valid read data following OE low
 * tAA   70ns        55ns        Time to valid read data following address
 * tDF   20ns        15ns        Time to HiZ after OE high
 */
static void
ee_read_word(uint32_t addr, uint32_t *data)
{
    address_output(addr);
    address_output_enable();
    oe_output(0);
    oe_output_enable();
    timer_delay_ticks(ticks_per_30_nsec);  // Wait for tOE
//  timer_delay_usec(10);
    *data = data_input();
    oe_output(1);
    oe_output_disable();
    timer_delay_ticks(ticks_per_20_nsec);  // Wait for tDF
#ifdef DEBUG_SIGNALS
    printf(" RWord[%lx]=%08lx", addr, *data);
#endif
}

/*
 * ee_read
 * -------
 * Reads the specified number of words from the EEPROM device.
 */
int
ee_read(uint32_t addr, void *datap, uint count)
{
    if (addr + count > ee_device_size())
        return (1);

    if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
        uint32_t *data = datap;

        disable_irq();
        while (count-- > 0)
            ee_read_word(addr++, data++);
        enable_irq();
    } else {
        uint16_t *data = datap;

        disable_irq();
        while (count-- > 0) {
            uint32_t value;
            ee_read_word(addr++, &value);
            if (ee_mode == EE_MODE_16_LOW)
                (*data++) = (uint16_t) value;
            else
                (*data++) = value >> 16;
        }
        enable_irq();
    }

    return (0);
}

/*
 * ee_write_word
 * -------------
 * Performs a single address write, with appropriate timing.
 *
 * M29F160xT write timing waveform
 *
 *   Address  ####<------Address Stable----->##########
 *            ___                                     _
 *   CE#         \___________________________________/
 *            ________                        _________
 *   WE#              \______________________/
 *            _________________________________________
 *   OE#
 *   ADDR     High-Z<~~~~~~Valid~~~~~~~~~~~~~~~~>High-Z
 *   DATA     ~~~~~~~~~~~~~<----Data In Valid--->~~~~~~
 *
 * Address is latched on the falling edge of CE/WE.
 * Data is latched on the rising edge of CE/WE
 *
 * M29F160xT timing notes
 *   tWC   - Address Valid to Next Address Valid  (min 55ns)
 *   tCS   - CE Low to WE Low                     (min 0ns)
 *   tWP   - WE Low to WE High                    (min 30ns)
 *   tDS   - Input Valid to WE High               (min 20ns)
 *   tDH   - WE High to Input Transition          (min 0ns)
 *   tCH   - WE High to CE High                   (min 0us)
 *   tWPH  - WE High to WE Low                    (min 15us)
 *   tAS   - Address Valid to WE Low              (min 0us)
 *   tAH   - WE Low to address invalid            (min 30us)
 *   tGHWL - OE High to WE Low                    (min 0us)
 *   tOEH  - WE High to OE Low                    (min 0us)
 *   tBUSY - Program/Erase Valid to RB# Low       (max 20us)
 *
 * M29F160xT
 *   Address lines are latched at the falling edge of WE#
 *   Data lines are latched at the rising edge of WE#
 *   OE# must remain high during the entire bus operation
 *
 * Timing comparison with M29F800CB
 *       MXIC        Micron
 *      M29F800CB   M29F160FT
 * tWP   35ns        30ns        WE pulse width (low-to-high minimum)
 * tDS   30ns        20ns        Data valid to WE high
 * tAS   0ns         0ns         Address setup to WE low
 */
static void
ee_write_word(uint32_t addr, uint32_t data)
{
#ifdef DEBUG_SIGNALS
    printf(" WWord[%lx]=%08lx", addr, data);
#endif
    address_output(addr);

    oe_output(1);
    oe_output_enable();

    we_output(0);
    we_enable(1);

    data_output(data & ee_cmd_mask);
    data_output_enable();

    timer_delay_ticks(ticks_per_35_nsec);  // tWP=35ns tDS=30ns
    we_output(1);
    data_output_disable();
    oe_output_disable();
}

/*
 * ee_cmd
 * ------
 * Sends a command to the EEPROM device.
 */
void
ee_cmd(uint32_t addr, uint32_t cmd)
{
    uint32_t ccmd = cmd;

    ee_last_access = timer_tick_get();

    switch (ee_mode) {
        case EE_MODE_32:
        case EE_MODE_32_SWAP:
            if ((cmd >> 16) == 0)
                cmd |= (cmd << 16);
            break;
        case EE_MODE_16_LOW:
            break;
    }

    if ((ccmd & 0xffff) == 0)
        ccmd >>= 16;

    /* Check for a command which doesn't require an unlock sequence */
    switch (ccmd & 0xffff) {
        case 0x98:  // Read CFI Query
        case 0xf0:  // Read/Reset
        case 0xb0:  // Erase Suspend
        case 0x30:  // Erase Resume
            ee_write_word(addr, cmd);
            break;
        default: {
            uint32_t base = ee_chip_base(addr);
            disable_irq();
            ee_write_word(base | 0x00555, 0x00aa00aa);
            ee_write_word(base | 0x002aa, 0x00550055);
            ee_write_word(addr, cmd);
            enable_irq();
            break;
        }
    }

    timer_delay_usec(2);   // Wait for command to complete
}

/*
 * ee_status_clear
 * ---------------
 * Resets any error status on the MX29F160xT part(s), returning the
 * flash array to normal read mode.
 */
void
ee_status_clear(void)
{
    uint32_t base;

    for (base = 0; base < ee_device_size(); base += EE_CHIP_SIZE)
        ee_cmd(base, 0x00f000f0);
    ee_read_mode();
}

/*
 * ee_wait_for_done_status
 * -----------------------
 * Will poll the EEPROM part waiting for an erase or programming cycle to
 * complete. For the MX29F160xT, this is done by watching whether Q6
 * continues to toggle. Indefinite toggling indicates timeout.
 */
static int
ee_wait_for_done_status(uint32_t timeout_usec, int verbose, int mode)
{
    uint     iters = 0;
    uint     report_time = 0;
    uint64_t start;
    uint64_t now;
    uint32_t status;
    uint32_t cstatus;
    uint32_t lstatus = 0;
    uint64_t usecs = 0;
    int      same_count = 0;
    int      see_fail_count = 0;

    start = timer_tick_get();
    while ((usecs < timeout_usec) || (iters++ < 4)) {
        now = timer_tick_get();
        usecs = timer_tick_to_usec(now - start);
        ee_read_word(ee_status_addr, &status);
        status &= ee_cmd_mask;

        cstatus = status;
        /* Filter out checking of status which is already done */
        if (((cstatus ^ lstatus) & 0x0000ffff) == 0)
            cstatus &= ~0x0000ffff;
        if (((cstatus ^ lstatus) & 0xffff0000) == 0)
            cstatus &= ~0xffff0000;

        if (status == lstatus) {
            if (same_count++ >= 1) {
                /* Same for 2 tries */
                if (verbose) {
                    report_time = usecs / 1000000;
                    printf("\r%08lx %c%c %u sec", status,
                           ((cstatus & 0xffff0000) == 0) ? '.' : '?',
                           ((cstatus & 0x0000ffff) == 0) ? '.' : '?',
                           report_time);
                    printf("    Done\n");
                }
                ee_status = EE_STATUS_NORMAL;
                return (0);
            }
        } else {
            if (same_count) {
                /*
                 * Read a different status value after flash status stopped
                 * updating. This should not happen unless a flash data line
                 * is floating or the flash is somehow responding to OE from
                 * phantom sources.
                 */
                printf("S");
                same_count = 0;
            }
            lstatus = status;
        }

        if (cstatus & (BIT(5) | BIT(5 + 16)))  // Program / erase failure
            if (see_fail_count++ > 5)
                break;

        if (verbose) {
            /* Update once a second */
            if (report_time < usecs / 1000000) {
                report_time = usecs / 1000000;
                printf("\r%08lx %c%c %u sec", status,
                       ((cstatus & 0xffff0000) == 0) ? '.' : '?',
                       ((cstatus & 0x0000ffff) == 0) ? '.' : '?',
                       report_time);
            }
        }
    }
    if (verbose) {
        report_time = usecs / 1000000;
        printf("\r%08lx %c%c %u.%03u sec", status,
               ((cstatus & 0xffff0000) == 0) ? '.' : '?',
               ((cstatus & 0x0000ffff) == 0) ? '.' : '?',
               report_time, (uint) ((usecs - report_time * 1000000) / 1000));
    }

    if (cstatus & (BIT(5) | BIT(5 + 16))) {
        /* Program / erase failure */
        ee_status = (mode == EE_MODE_ERASE) ? EE_STATUS_ERASE_FAILURE :
                                              EE_STATUS_PROG_FAILURE;
        printf("    %s Failure\n",
               (mode == EE_MODE_ERASE) ? "Erase" : "Program");
        ee_status_clear();
        return (1);
    }

    ee_status = (mode == EE_MODE_ERASE) ? EE_STATUS_ERASE_TIMEOUT :
                                          EE_STATUS_PROG_TIMEOUT;
    ee_read_word(0x000000000, &status);
    printf("    %s Timeout (cstatus=%08x status=%08x)\n",
           (mode == EE_MODE_ERASE) ? "Erase" : "Program",
           (uint) cstatus, (uint) status);
    ee_status_clear();
    return (1);
}

/*
 * ee_program_word
 * ---------------
 * Writes a single word to the EEPROM.
 */
static int
ee_program_word(uint32_t addr, uint32_t word)
{
    uint32_t base = ee_chip_base(addr);

    ee_status_addr = base;
    disable_irq();
    ee_write_word(base | 0x00555, 0x00aa00aa);
    ee_write_word(base | 0x002aa, 0x00550055);
    ee_write_word(base | 0x00555, 0x00a000a0);
    ee_write_word(addr, word);
    if (ee_write_bug && (((addr & 0xff) == 0x55) || ((addr & 0xff) == 0x56)))
        ee_read_mode();  // Prevent bug where data gets interpreted as command
    enable_irq();

    return (ee_wait_for_done_status(360, 0, EE_MODE_PROGRAM));
}

/*
 * ee_write() will program <count> words to EEPROM, starting at the
 *            specified address. It automatically uses page program
 *            to speed up programming. After each page is written,
 *            it is read back to verify that programming was successful.
 */
int
ee_write(uint32_t addr, void *datap, uint count)
{
    int      rc;
    uint     wordsize;
    uint8_t *data = datap;
    uint32_t value;
    uint32_t rvalue;
    uint32_t xvalue;

    if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP))
        wordsize = 4;
    else
        wordsize = 2;

    if (addr + count > ee_device_size())
        return (1);

    while (count > 0) {
        int try_count = 0;
try_again:
        switch (ee_mode) {
            default:
            case EE_MODE_32:
            case EE_MODE_32_SWAP:
                value = *(uint32_t *) data;
                break;
            case EE_MODE_16_LOW:
                value = *(uint16_t *) data;
                break;
        }
        rc = ee_program_word(addr, value);
        if (rc != 0) {
            if (try_count++ < 2) {
#ifdef DEBUG_SIGNALS
                printf("Program failed -- trying again at 0x%lx\n",
                       addr << ee_addr_shift);
#endif
                goto try_again;
            }
            printf("  Program failed at 0x%lx\n", addr << ee_addr_shift);
            return (3);
        }

        /* Verify write was successful */
        ee_read_word(addr, &rvalue);
        xvalue = (value ^ rvalue) & ee_cmd_mask;
        if (xvalue != 0) {
            /* Mismatch */
            if ((try_count++ < 2) && ((xvalue & ~rvalue) == 0)) {
                /* Can try again -- bits are not 0 which need to be 1 */
#ifdef DEBUG_SIGNALS
                printf("Program mismatch -- trying again at 0x%lx\n",
                       addr << ee_addr_shift);
#endif
                goto try_again;
            }
            printf("  Program mismatch at 0x%lx\n", addr << ee_addr_shift);
            printf("      wrote=%08lx read=%08lx\n", value, rvalue);
            return (4);
        }

        count--;
        addr++;
        data += wordsize;
    }

    ee_read_mode();
    return (0);
}

/*
 * ee_read_mode
 * ------------
 * Sends a command to put the EEPROM chip back in the startup read mode.
 */
void
ee_read_mode(void)
{
    uint32_t base;

    timer_delay_usec(1);  // Wait for WE to rise
    for (base = 0; base < ee_device_size(); base += EE_CHIP_SIZE)
        ee_cmd(base | 0x00555, 0x00f000f0);
}

typedef struct {
    uint16_t cv_id;       // Vendor code
    char     cv_vend[12]; // Vendor string
} chip_vendors_t;

static const chip_vendors_t chip_vendors[] = {
    { 0x0001, "AMD" },      // AMD, Alliance, ST, Micron, others
    { 0x0004, "Fujitsu" },
    { 0x0020, "ST" },
    { 0x00c2, "Macronix" }, // MXIC
    { 0x0000, "Unknown" },  // Must remain last
};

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

typedef struct {
    uint16_t cb_chipid;   // Chip id code
    uint8_t  cb_bbnum;    // Boot block number (0=Bottom boot)
    uint8_t  cb_bsize;    // Common block size in Kwords (typical 32K)
    uint8_t  cb_ssize;    // Boot block sector size in Kwords (typical 4K)
    uint8_t  cb_map;      // Boot block sector erase map
} chip_blocks_t;

static const chip_blocks_t chip_blocks[] = {
    { 0x22D2, 31, 32, 4, 0x71 },  // 01110001 8K 4K 4K 16K (top)
    { 0x22D8,  0, 32, 4, 0x1d },  // 00011101 16K 4K 4K 8K (bottom)
    { 0x22D6, 15, 32, 4, 0x71 },  // 01110001 8K 4K 4K 16K (top)
    { 0x2258,  0, 32, 4, 0x1d },  // 00011101 16K 4K 4K 8K (bottom)
    { 0x22C4, 31, 32, 4, 0x71 },  // 01110001 8K 4K 4K 16K (top)
    { 0x22CC, 31, 32, 4, 0x71 },  // 01110001 8K 4K 4K 16K (top)
    { 0x2223,  7, 32, 4, 0x71 },  // 01110001 8K 4K 4K 16K (top)
    { 0x2249,  0, 32, 4, 0x1d },  // 00011101 16K 4K 4K 8K (bottom)
    { 0x0000,  0, 32, 4, 0x1d },  // Default to bottom boot
};

/*
 * get_chip_block_info
 * -------------------
 * Returns a pointer to the chip erase block information for the specified
 * chipid. This function will never return NULL. If no match is found, the
 * last (default) element in the structure above is returned.
 */
static const chip_blocks_t *
get_chip_block_info(uint32_t chipid)
{
    uint16_t cid = (uint16_t) chipid;
    uint16_t mfgid = (chipid >> 16);
    uint pos;

    /* Search for exact match */
    for (pos = 0; pos < ARRAY_SIZE(chip_blocks) - 1; pos++)
        if (chip_blocks[pos].cb_chipid == cid)
            break;

    /*
     * M29F160FT has bug where a write of 0x0090 to 0x55 gets interpreted
     * as a command to enter ID mode.
     *
     * Macronix MX29F800CBTI interprets bug workaround as a write to flash!
     */
    if (mfgid == 0x00c2)
        ee_write_bug = false;
    else
        ee_write_bug = true;
//  printf("chip=%lx mfgid=%x bug=%x\n", chipid, mfgid, ee_write_bug);

    return (&chip_blocks[pos]);
}

/*
 * ee_erase
 * --------
 * Will erase the entire chip, individual blocks, or sequential groups
 * of blocks.
 *
 * A non-zero length erases all sectors making up the address range
 * of addr to addr + length - 1. This means that it's possible that
 * more than the specified length will be erased, but that never too
 * few sectors will be erased. A minimum of one sector will always
 * be erased.
 *
 * EEPROM erase MX_ERASE_MODE_CHIP erases the entire device.
 * EEPROM erase MX_ERASE_MODE_SECTOR erases a 32K-word (64KB) sector.
 *
 * Return values
 *  0 = Success
 *  1 = Erase Timeout
 *  2 = Erase failure
 *  3 = Erase rejected by device (low VPP?)
 *
 * M29F160
 *     Block erase time:      8 sec max
 *     Word Program time:     256 us max
 *     Erase/Program Cycles:  100000 per block
 *
 * MX29F800
 *     Chip erase time:       32 sec max
 *     Block erase time:      15 sec max
 *     Word Program time:     360 us max
 *     Chip programming time: 3 sec typical
 *     Erase/Program Cycles:  100000 min
 *
 * @param [in]  mode=MX_ERASE_MODE_CHIP   - The entire chip is to be erased.
 * @param [in]  mode=MX_ERASE_MODE_SECTOR - One or multiple sectors are to be
 *                                          erased.
 * @param [in]  addr    - The address to erased (if MX_ERASE_MODE_SECTOR).
 * @param [in]  len     - The length to erased (if MX_ERASE_MODE_SECTOR). Note
 *                        that the erase area is always rounded up to the next
 *                        full sector size. A length of 0 will still erase a
 *                        single sector.
 * @param [in]  verbose - Report the accumulated time as the erase progresses.
 */
int
ee_erase(uint mode, uint32_t addr, uint32_t len, int verbose)
{
    int rc = 0;
    int timeout;
    uint32_t part1;
    uint32_t part2;
    const chip_blocks_t *cb;

    if (mode > MX_ERASE_MODE_SECTOR) {
        printf("BUG: Invalid erase mode %d\n", mode);
        return (1);
    }
    if ((len == 0) || (mode == MX_ERASE_MODE_CHIP))
        len = 1;

    /* Figure out if this is a top boot or bottom boot part */
    ee_id(&part1, &part2);
    cb = get_chip_block_info(part1);

    ee_status_clear();
    while (len > 0) {
        uint32_t base;

        if (addr >= ee_device_size()) {
            /* Exceeded the address range of the EEPROM */
            rc = 1;
            break;
        }

        /* Unlock and status are directed to the chip which holds addr */
        base = ee_chip_base(addr);
        ee_status_addr = base;

        disable_irq();
        ee_write_word(base | 0x00555, 0x00aa00aa);
        ee_write_word(base | 0x002aa, 0x00550055);
        ee_write_word(base | 0x00555, 0x00800080);
        ee_write_word(base | 0x00555, 0x00aa00aa);
        ee_write_word(base | 0x002aa, 0x00550055);

        if (mode == MX_ERASE_MODE_CHIP) {
            ee_write_word(base | 0x00555, 0x00100010);
            usb_mask_interrupts();
            enable_irq();
            timeout = 32000000;  // 32 seconds

            /* Kicksmash16: erase the next chip after this one completes */
            addr = base + EE_CHIP_SIZE;
            len  = (addr < ee_device_size()) ? 1 : 0;
        } else {
            /* Block erase (supports multiple blocks) */
//          int bcount = 0;
            timeout = 1000000;  // 1 second
            enable_irq();
            while (len > 0) {
                uint32_t bsize = cb->cb_bsize << 10;
                uint32_t coff  = addr - base;  // Offset within chip
                uint     bnum  = coff / bsize;
                uint32_t send;  // End address of the sector holding addr
                uint32_t sleft; // Words from addr to the end of the sector

                if ((addr >= ee_device_size()) ||
                    (ee_chip_base(addr) != base)) {
                    /*
                     * Don't wrap to the start of the device. The outer
                     * loop will report the failure, or will unlock the
                     * next chip (Kicksmash16) after this erase completes.
                     */
                    break;
                }
                send = (addr & ~(bsize - 1)) + bsize;
                if (bnum == cb->cb_bbnum) {
                    /* Boot block has variable block size */
                    uint soff = coff - bnum * bsize;
                    uint snum = soff / (cb->cb_ssize << 10);
                    uint smap = cb->cb_map;
                    uint32_t sstart = base + bnum * bsize +
                                      snum * (cb->cb_ssize << 10);
#ifdef ERASE_DEBUG
                    printf("bblock soff=%x snum=%x s_map=%x\n", soff, snum, smap);
#endif
                    bsize = 0;
                    do {
                        bsize += (cb->cb_ssize << 10);
                        snum++;
                        if (smap & BIT(snum))
                            break; // At next block
#ifdef ERASE_DEBUG
                        printf("   smap=%x bsize=%lx\n", smap, bsize);
#endif
                    } while (snum < 8);
                    send = sstart + bsize;
#ifdef ERASE_DEBUG
                    printf(" bb sector %lx\n", bsize);
#endif
                }
#ifdef ERASE_DEBUG
                else {
                    printf(" normal block %lx\n", bsize);
                }
#endif

#ifdef ERASE_DEBUG
                printf("->ee_erase %lx %x\n", send - bsize, bsize);
#else
                ee_write_word(send - bsize, 0x00300030);  // Sector start
#endif

                timeout += 1000000;  // Add 1 second per block

                /*
                 * Only count the part of the sector at or after addr,
                 * so that an unaligned start address doesn't cause the
                 * last sector of the range to be skipped.
                 */
                sleft = send - addr;
                if (len <= sleft) {
                    /* Nothing left to do -- allow erase to start */
                    len = 0;
                    break;
                }
                len  -= sleft;
                addr  = send;  // Advance to the next sector
#if 0
                if (bcount++ > 8)  // Limit count of simultaneous block erases
                    break;
#endif
            }
        }
        usb_unmask_interrupts();

        timer_delay_usec(100);  // tBAL (Word Access Load Time)

        rc = ee_wait_for_done_status(timeout, verbose, EE_MODE_ERASE);
        if (rc != 0)
            break;
    }

    ee_read_mode();
    return (rc);
}

/*
 * ee_id
 * -----
 * Queries and reports the current chip ID values.
 *
 * M29F160FB chip id should be 0x000122D8
 *         (0x0001=Micron and 0x22D8=M29F160 bottom boot)
 * M29F160FT chip id should be 0x000122D2
 *         (0x0001=Micron and 0x22D2=M29F160 top boot)
 * MX29F800CB chip id should be 0x00c22258
 *         (0x00c2=MXID and 0x2258=MX29F800 bottom boot)
 *
 * This function requires no arguments.
 *
 * @return      The manufacturer (high) and device code (low).
 *              Note that if there are two EEPROM devices, then the
 *              Upper 16 bits of the high and low values will contain
 *              the manufacturer and device code of the second part.
 *              On Kicksmash16, part2 is read from the second flash chip
 *              (the upper EE_CHIP_SIZE words of the address space).
 */
void
ee_id(uint32_t *part1, uint32_t *part2)
{
    uint32_t low;
    uint32_t high;

    ee_cmd(0x00555, 0x00900090);
    ee_read_word(0x00000, &low);
    ee_read_word(0x00001, &high);
    ee_read_mode();

    *part1 = (low << 16) | ((uint16_t) high);
    *part2 = (low & 0xffff0000) | (high >> 16);

    if (board_is_ks16) {
        /* Kicksmash16: the second flash chip is above the first */
        ee_cmd(EE_CHIP_SIZE | 0x00555, 0x00900090);
        ee_read_word(EE_CHIP_SIZE | 0x00000, &low);
        ee_read_word(EE_CHIP_SIZE | 0x00001, &high);
        ee_read_mode();
        *part2 = (low << 16) | ((uint16_t) high);
    }
}

const char *
ee_vendor_string(uint32_t id)
{
    uint16_t vid = id >> 16;
    uint     pos;

    for (pos = 0; pos < ARRAY_SIZE(chip_vendors) - 1; pos++)
        if (chip_vendors[pos].cv_id == vid)
            break;
    return (chip_vendors[pos].cv_vend);
}

const char *
ee_id_string(uint32_t id)
{
    uint pos;

    for (pos = 0; pos < ARRAY_SIZE(chip_ids) - 1; pos++)
        if (chip_ids[pos].ci_id == id)
            break;

    if (pos == ARRAY_SIZE(chip_ids)) {
        uint16_t cid = id & 0xffff;
        for (pos = 0; pos < ARRAY_SIZE(chip_ids) - 1; pos++)
            if ((chip_ids[pos].ci_id & 0xffff) == cid)
                break;
    }
    return (chip_ids[pos].ci_dev);
}

/*
 * ee_poll() monitors the EEPROM for last access and automatically cuts
 *           drivers to it after being idle for more than 1 second.
 *
 * This function requires no arguments.
 *
 * @return      None.
 */
void
ee_poll(void)
{
    if (ee_last_access != 0) {
        uint64_t usec = timer_tick_to_usec(timer_tick_get() - ee_last_access);
        if (usec > 100000) {  // 100 ms
            ee_disable();
        }
    }
}

/*
 * ee_test_chip() checks pins of the flash part(s) which start at the
 *                specified flash word address.
 *
 * In 32-bit mode, part1 and part2 are the interleaved low and high 16-bit
 * parts. In 16-bit mode, only part1 is tested and part2 is ignored.
 * On Kicksmash16, this is called once for each flash chip, with base
 * set to the start of that chip and name set to the chip's name.
 */
static int
ee_test_chip(uint32_t base, uint32_t part1, uint32_t part2,
             const chip_blocks_t *cb, const char *name)
{
    uint32_t addr;
    uint     block;
    uint32_t check_mask;
    uint32_t val;
    uint32_t valmask;
    uint64_t zerodata;
    uint     pos;
    uint     check_base;
    uint     wcount;
    int      rc = 0;

    if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
        valmask = 0xffffffff;
        wcount  = sizeof (zerodata) / sizeof (uint32_t);
    } else {
        /* Upper data pins are not connected to flash in 16-bit mode */
        valmask = 0x0000ffff;
        wcount  = sizeof (zerodata) / sizeof (uint16_t);
        part2   = 0;
    }

    /*
     * Read Autoselect address 0x3 while pulling high all data pins.
     * The value should always be 0x0000000 unless a flash part is not
     * populated or pins are not making contact.
     */
    ee_cmd(base | 0x00555, 0x00900090);
    data_output_disable();    // set pull-up or pull-down
    data_output(0xffffffff);  // pull high
    ee_read_word(base | 0x3, &val);
    ee_read_mode();
    val &= valmask;

    /* ST M29W160Ex parts have a non-zero value at word 3 */
    if ((part1 == 0x002022c4) || (part1 == 0x00202249))  //  M29W160Ex
        val &= ~0x00000001;
    if ((part2 == 0x002022c4) || (part2 == 0x00202249))  //  M29W160Ex
        val &= ~0x00010000;

    if (val != 0x00000000) {
        printf("%s%sFlash data %0*lx should be %0*x.\n"
               "Bits floating or stuck:", name, (*name != '\0') ? " " : "",
               (valmask >> 16) ? 8 : 4, val, (valmask >> 16) ? 8 : 4, 0);
        for (pos = 0; pos < 32; pos++)
            if (val & BIT(pos)) {
                uint npos;
                printf(" %u", pos);
                for (npos = pos; npos < 32; npos++)
                    if ((val & BIT(npos + 1)) == 0)
                        break;
                if (pos != npos) {
                    printf("-%u", npos);
                    pos = npos;
                }
            }
        printf("\n");
        return (1);
    }

    /* Verify that no blocks are locked */
    ee_cmd(base | 0x00555, 0x00900090);
    for (block = 0, addr = 0; addr < EE_CHIP_SIZE; ) {
        uint bsize = cb->cb_bsize << 10;
        uint bnum  = addr / bsize;

        if (bnum == cb->cb_bbnum) {
            /* Boot block has variable block size */
            uint soff = addr - bnum * bsize;

            uint snum = soff / (cb->cb_ssize << 10);
            uint smap = cb->cb_map;
            bsize = 0;
            do {
                bsize += (cb->cb_ssize << 10);
                snum++;
                if (smap & BIT(snum))
                    break; // At next block
            } while (snum < 8);
        }
        ee_read_word(base + addr + 2, &val);
        val &= valmask;
        if ((val == 0x00000001) ||
            (val == 0x00010000) ||
            (val == 0x00010001)) {
            if (rc++ == 0)
                printf("%s%sFlash blocks locked: ",
                       name, (*name != '\0') ? " " : "");
            printf(" 0x%x:", block);
            if (val == 0x00000001)
                printf("01");
            else if (val == 0x00010000)
                printf("10");
            else
                printf("11");
            rc++;
        } else if (val != 0x0000) {
            printf("%s%sInvalid flash block lock status addr=%06lx block=%x "
                   "status=%08lx\n", name, (*name != '\0') ? " " : "",
                   base + addr, block, val);
            ee_read_mode();
            return (1);
        }

        addr += bsize;
        block++;
    }
    if (rc != 0)
        printf("\n");

    /*
     * Put the flash in CFI Query mode. In this mode, the vendor-specific
     * structure is at words 0x0 - 0xf and CFI area starts at 0x10.
     *
     * ST M29F160FT
     * 000000: 00010001 22d222d2 ffffffff ffffffff . . ."."........
     * 000010: ffffffff ffffffff ffffffff ffffffff ................
     * 000020: ffffffff ffffffff ffffffff ffffffff ................
     * 000030: ffffffff ffffffff ffffffff ffffffff ................
     * 000040: 00510051 00520052 00590059 00020002 Q Q R R Y Y . .
     * 000050: 00000000 00400040 00000000 00000000     @ @
     * 000060: 00000000 00000000 00000000 00450045             E E
     * 000070: 00550055 00000000 00000000 00030003 U U         . .
     * 000080: 00000000 000a000a 00000000 00040004             . .
     * 000090: 00000000 00030003 00000000 00150015     . .     . .
     * 0000a0: 00020002 00000000 00000000 00000000 . .
     * 0000b0: 00040004 00000000 00000000 00400040 . .         @ @
     * 0000c0: 00000000 00010001 00000000 00200020     . .
     * 0000d0: 00000000 00000000 00000000 00800080             . .
     * 0000e0: 00000000 001e001e 00000000 00000000     . .
     * 0000f0: 00010001 ffffffff ffffffff ffffffff . . ............
     * 000100: 00500050 00520052 00490049 00310031 P P R R I I 1 1
     * 000110: 00300030 00000000 00020002 00010001 0 0     . . . .
     * ...
     * 000230: ffffffff 00410041 00340034 004b004b ....A A 4 4 K K
     * 000240: 00430043 ffffffff 4e114e11 4e114e11 C C .....N.N.N.N
     * 000250: ffffffff ffffffff ffffffff ffffffff ................
     * ...
     * 000340: bbbbbbbb b00ab00a ffffffff ffffffff .... . .........
     * ...
     * 000430: ffffffff ffffffff ffffffff ffffffff ................
     * 000440: 00510051 00520052 00590059 00020002 Q Q R R Y Y . .
     * 000450: 00000000 00400040 00000000 00000000     @ @
     *
     * ST M29W160EB
     * 000000: 00200020 22492249 ffffffff ffffffff     I"I"........
     * 000010: ffffffff ffffffff ffffffff ffffffff ................
     * 000020: ffffffff ffffffff ffffffff ffffffff ................
     * 000030: ffffffff ffffffff ffffffff ffffffff ................
     * 000040: 00510051 00520052 00590059 00020002 Q Q R R Y Y . .
     * 000050: 00000000 00400040 00000000 00000000     @ @
     * 000060: 00000000 00000000 00000000 00270027             ' '
     * 000070: 00360036 00000000 00000000 00040004 6 6         . .
     * 000080: 00000000 000a000a 00000000 00040004             . .
     * 000090: 00000000 00030003 00000000 00150015     . .     . .
     * 0000a0: 00020002 00000000 00000000 00000000 . .
     * 0000b0: 00040004 00000000 00000000 00400040 . .         @ @
     * 0000c0: 00000000 00010001 00000000 00200020     . .
     * 0000d0: 00000000 00000000 00000000 00800080             . .
     * 0000e0: 00000000 001e001e 00000000 00000000     . .
     * 0000f0: 00010001 ffffffff ffffffff ffffffff . . ............
     * 000100: 00500050 00520052 00490049 00310031 P P R R I I 1 1
     * 000110: 00300030 00000000 00020002 00010001 0 0     . . . .
     * 000120: 00010001 00040004 00000000 00000000 . . . .
     * 000130: 00000000 ffffffff ffffffff 00020002     ......... .
     * 000140: ffffffff ffffffff ffffffff ffffffff ................
     * ...
     * 000240: 00440044 ffffffff 410a410a 410a410a D D .... A A A A
     * ...
     * 000340: 00000000 00000000 00000000 001e001e             . .
     * ...
     * 000430: ffffffff ffffffff ffffffff ffffffff ................
     * 000440: 00510051 00520052 00590059 00020002 Q Q R R Y Y . .
     * 000450: 00000000 00400040 00000000 00000000     @ @
     * 000460: 00000000 00000000 00000000 00270027             ' '
     *
     * Fujitsu M29F160TE
     * 000000: 00000000 00000000 00000000 00000000
     * 000010: 00000000 00000000 00000000 00000000
     * 000020: 00000000 00000000 00000000 00000000
     * 000030: 00000000 00000000 00000000 00000000
     * 000040: 00510051 00520052 00590059 00020002 Q Q R R Y Y . .
     * 000050: 00000000 00400040 00000000 00000000     @ @
     * 000060: 00000000 00000000 00000000 00450045             E E
     * 000070: 00550055 00000000 00000000 00040004 U U         . .
     * 000080: 00000000 000a000a 00000000 00050005             . .
     * 000090: 00000000 00040004 00000000 00150015     . .     . .
     * 0000a0: 00020002 00000000 00000000 00000000 . .
     * 0000b0: 00040004 00000000 00000000 00400040 . .         @ @
     * 0000c0: 00000000 00010001 00000000 00200020     . .
     * 0000d0: 00000000 00000000 00000000 00800080             . .
     * 0000e0: 00000000 001e001e 00000000 00000000     . .
     * 0000f0: 00010001 00000000 00000000 00000000 . .
     * 000100: 00500050 00520052 00490049 00310031 P P R R I I 1 1
     * 000110: 00310031 00000000 00020002 00010001 1 1     . . . .
     * 000120: 00010001 00040004 00000000 00000000 . . . .
     * 000130: 00000000 00000000 00000000 00030003             . .
     * 000140: 00510051 00520052 00590059 00020002 Q Q R R Y Y . .
     * 000150: 00000000 00400040 00000000 00000000     @ @
     *
     * Other addresses at powers of 2 should not shadow address 0x10.
     * This allows code to test the lower address pins on most parts.
     */
    check_base = 0x10;
    if ((part1 == 0x000422d2) || (part2 == 0x000422d2)) {
        /* M29F160xE */
        check_mask = 0x0000003f; // CFI wrap starts at A6
    } else {
        /* M29F160FT and M29W160EB */
        check_mask = 0x000000ff;
    }

    /* ee_read() count is in flash words, not bytes */
    ee_cmd(base | 0x55, 0x98);
    ee_read(base + check_base, &zerodata, wcount);
    check_mask &= ~check_base;
    for (pos = 0; pos < 24; pos++) {
        uint64_t data;
        if ((check_mask & BIT(pos)) == 0)
            continue;  // Not checking this bit
        ee_read(base + check_base + BIT(pos), &data, wcount);
        if (data == zerodata) {
            printf("FAIL: %s%sCFI wrap at A%d (%016llx)\n",
                   name, (*name != '\0') ? " " : "", pos, data);
            rc++;
        }
    }

    ee_read_mode();
    return (rc);
}

/*
 * ee_test() checks that all pins of flash parts are connected and that
 *           the flash parts can be identified.
 *
 * Kicksmash16 has two 16-bit flash chips at different addresses (selected
 * by A20), so each is identified and tested separately.
 */
int
ee_test(void)
{
    const chip_blocks_t *cb1;
    const chip_blocks_t *cb2;
    const char *id1;
    const char *id2;
    uint32_t part1;
    uint32_t part2;
    int rc = 0;

    /* Verify flash parts can be identified */
    ee_enable();
    ee_id(&part1, &part2);
    cb1 = get_chip_block_info(part1);
    cb2 = get_chip_block_info(part2);
    id1 = ee_id_string(part1);
    id2 = ee_id_string(part2);

    if ((ee_mode == EE_MODE_16_LOW) && !board_is_ks16) {
        if ((strcmp(id1, "Unknown") == 0) ||
            (cb1->cb_chipid == 0)) {
            printf("FAIL: ");
            rc = 1;
        }
        printf("Prom %08lx %s\n", part1, id1);
    } else {
        /* 32-bit mode or Kicksmash16 (two parts) */
        if ((strcmp(id1, "Unknown") == 0) ||
            (strcmp(id2, "Unknown") == 0) ||
            (cb1->cb_chipid == 0) ||
            (cb2->cb_chipid == 0)) {
            printf("FAIL: ");
            rc = 1;
        }
        printf("Prom %08lx %08lx %s %s\n", part1, part2, id1, id2);
    }
    if (board_is_ks16) {
        /* Test each chip which could be identified */
        if ((strcmp(id1, "Unknown") != 0) && (cb1->cb_chipid != 0))
            rc += ee_test_chip(0, part1, 0, cb1, "Flash0");
        if ((strcmp(id2, "Unknown") != 0) && (cb2->cb_chipid != 0))
            rc += ee_test_chip(EE_CHIP_SIZE, part2, 0, cb2, "Flash1");
        return (rc);
    }
    if (rc != 0)
        return (rc);

    return (ee_test_chip(0, part1, part2, cb1, ""));
}

void
ee_set_bank(uint8_t bank)
{
    uint8_t oldbank = config.bi.bi_bank_current;
    /*
     * bi_merge tells what bits of A17, A18, and A19 to force.
     * If the width of the bank is 8, then none are forced.
     * If the width of the bank is 4, then A19 is forced.
     * If the width of the bank is 2, then A19 and A18 are forced.
     * If the width of the bank is 1, then A19, A18, and A17 are forced.
     */
    switch (config.bi.bi_merge[bank] >> 4) {
        case 0:  // 512KB bank (width 1)
            ee_address_override((bank << 4) | 0x7, 0);
            break;
        case 1:  // 1MB bank (width 2)
            ee_address_override((bank << 4) | 0x6, 0);
            break;
        case 3:  // 2MB bank (width 4)
            ee_address_override((bank << 4) | 0x4, 0);
            break;
        case 7:  // 4MB bank (width 8)
            ee_address_override((bank << 4) | 0x0, 0);
            break;
    }
    persist.sp_bank_current = bank;
    persist.sp_bank_merge = config.bi.bi_merge[bank];

    config.bi.bi_bank_current = bank;
    config.bi.bi_bank_nextreset = 0xff;
    if (bank != oldbank)
        printf("Bank select %u %s\n", bank, config.bi.bi_name[bank]);
}

void
ee_update_bank_at_reset(void)
{
    if ((config.bi.bi_bank_nextreset != 0xff) &&
        (config.bi.bi_bank_nextreset != config.bi.bi_bank_current)) {
        printf("nextreset bank %u\n", config.bi.bi_bank_nextreset);
        ee_set_bank(config.bi.bi_bank_nextreset);
    } else {
        ee_set_bank(config.bi.bi_bank_current);
    }
}

void
ee_update_bank_at_poweron(void)
{
    ee_set_bank(config.bi.bi_bank_poweron);
}

void
ee_update_bank_at_longreset(void)
{
    uint bank;
    uint cur = config.bi.bi_bank_current;
    uint nextbank = ROM_BANKS;
    for (bank = 0; bank < ROM_BANKS; bank++) {
        if (cur == config.bi.bi_longreset_seq[bank]) {
            /* Switch to the next bank in the sequence */
            nextbank = bank + 1;
            break;
        }
    }
    if ((nextbank == ROM_BANKS) ||
        (config.bi.bi_longreset_seq[nextbank] >= ROM_BANKS)) {
        /* Not in the reset sequence list. Just choose the first bank. */
        nextbank = 0;
    }
    bank = config.bi.bi_longreset_seq[nextbank];
    if (bank >= ROM_BANKS)
        bank = config.bi.bi_bank_poweron;
    if (bank >= ROM_BANKS)
        bank = 0;
    printf("longreset bank %u\n", bank);
    ee_set_bank(bank);
}

void
ee_init(void)
{
    ticks_per_20_nsec  = timer_nsec_to_tick(20);
    ticks_per_30_nsec  = timer_nsec_to_tick(30);
    ticks_per_35_nsec  = timer_nsec_to_tick(35);

    ee_set_mode(ee_mode);
}
