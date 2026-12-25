/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2024.
 *
 * ---------------------------------------------------------------------
 *
 * Pin tests for board connectivity and soldering issues.
 */

#include <stdint.h>
#include "board.h"
#include "main.h"
#include "printf.h"
#include "uart.h"
#include "gpio.h"
#include "pin_tests.h"
#include "m29f160xt.h"
#include "timer.h"
#include "utils.h"
#include "config.h"
#include "usb.h"
#include "cmdline.h"
#include "prom_access.h"
#include "led.h"
#include "irq.h"
#include "persist.h"

#include <libopencm3/stm32/timer.h>

uint8_t  board_is_standalone = 0;
uint8_t  kbrst_in_amiga = 0;
uint8_t  board_is_ks16 = 0;

/*
 * ks16_follows
 * ------------
 * Drive one KS16 detect pin to the specified value while the other pin is
 * weakly pulled to the opposite value. Returns 1 if the other pin follows
 * the driven value.
 */
static uint
ks16_follows(uint16_t drive_pin, uint16_t sense_pin, uint value)
{
    uint got;

    gpio_setv(KS16_DETECT_PORT, sense_pin, !value);
    gpio_setmode(KS16_DETECT_PORT, sense_pin, GPIO_SETMODE_INPUT_PULLUPDOWN);
    gpio_setv(KS16_DETECT_PORT, drive_pin, value);
    gpio_setmode(KS16_DETECT_PORT, drive_pin, GPIO_SETMODE_OUTPUT_PPULL_2);
    timer_delay_usec(2);
    got = !!gpio_get(KS16_DETECT_PORT, sense_pin);
    gpio_setmode(KS16_DETECT_PORT, drive_pin, GPIO_SETMODE_INPUT_PULLUPDOWN);

    return (got == value);
}

/*
 * ks16_detect
 * -----------
 * Detect whether this is a Kicksmash16 board and set or clear CF_IS_KS16.
 * On Kicksmash16, PE8 and PE14 are connected together through a 2.2k
 * resistor. On Kicksmash32, they are FLASH_D24 and FLASH_D30, which are
 * not connected to each other.
 *
 * On a Kicksmash32 in a running Amiga, the flash may be driving D24 and
 * D30 (Amiga ROM reads assert FLASH_OE through R7). Each pin is driven
 * only briefly, and all checks must pass over several rounds, so the
 * flash can't produce a false match.
 *
 * This must be called after config_read() because that replaces the
 * config flags, and before anything that depends on the board type.
 */
static void
ks16_detect(void)
{
    uint round;
    uint pass = 0;

#define KS16_DETECT_ROUNDS 4
    for (round = 0; round < KS16_DETECT_ROUNDS; round++) {
        pass += ks16_follows(KS16_DETECT1_PIN, KS16_DETECT2_PIN, 1);
        pass += ks16_follows(KS16_DETECT1_PIN, KS16_DETECT2_PIN, 0);
        pass += ks16_follows(KS16_DETECT2_PIN, KS16_DETECT1_PIN, 1);
        pass += ks16_follows(KS16_DETECT2_PIN, KS16_DETECT1_PIN, 0);
    }

    /* Restore weak pull down */
    gpio_setv(KS16_DETECT_PORT, KS16_DETECT1_PIN | KS16_DETECT2_PIN, 0);
    gpio_setmode(KS16_DETECT_PORT, KS16_DETECT1_PIN | KS16_DETECT2_PIN,
                 GPIO_SETMODE_INPUT_PULLUPDOWN);

    board_is_ks16 = (pass == KS16_DETECT_ROUNDS * 4);
    persist.sp_is_ks16 = board_is_ks16;  // Updater needs bank select pins
    if (board_is_ks16) {
        config.flags |= CF_IS_KS16;
        printf("Kicksmash16\n");
    } else {
        config.flags &= ~CF_IS_KS16;
    }
}


#define PIN_EXT_PULLDOWN 0  // Pin is externally pulled down
#define PIN_EXT_PULLUP   1  // Pin is externally pulled up
#define PIN_INPUT        2  // Pin should float (nothing else drives it)

#define FS_PD            0  // Final state: Pull down
#define FS_PU            1  // Final state: Pull up
#define FS_IN            2  // Final state: Input
#define FS_0             3  // Final state: Drive to 0

typedef struct {
    char     name[12];
    uint32_t port;
    uint16_t pin;
    uint8_t  final_state;
    uint8_t  type;
} pin_config_t;

static const pin_config_t pin_config[] =
{
    /* In Kicksmash Rev 10, KBRST affects FILTER_OE and FLASH OE */
//  { "KBRST",      KBRST_PORT,      KBRST_PIN,      FS_PD, PIN_INPUT },
//  { "FLASH_RB",   FLASH_RB_PORT,   FLASH_RB_PIN,   FS_PU, PIN_INPUT },
    { "FLASH_WE",   FLASH_WE_PORT,   FLASH_WE_PIN,   FS_PU, PIN_EXT_PULLUP },
    { "FLASH_OE",   FLASH_OE_PORT,   FLASH_OE_PIN,   FS_PU, PIN_INPUT },
    { "FLASH_A18",  FLASH_A18_PORT,  FLASH_A18_PIN,  FS_PD, PIN_INPUT },
    { "FLASH_A19",  FLASH_A19_PORT,  FLASH_A19_PIN,  FS_PD, PIN_INPUT },
    { "SOCKET_D31", SOCKET_D31_PORT, SOCKET_D31_PIN, FS_IN, PIN_INPUT },
    { "FILTER_OE",  FILTER_OE_PORT,  FILTER_OE_PIN,  FS_PU, PIN_INPUT },
    { "FLASH_OEWE", FLASH_OEWE_PORT, FLASH_OEWE_PIN, FS_0,  PIN_EXT_PULLDOWN },
    { "BOOT1",      GPIOB,           GPIO2,          FS_IN, PIN_EXT_PULLDOWN },
    /* USB-C host may pull these low */
//  { "USB_CC1",    USB_CC1_PORT,    USB_CC1_PIN,    FS_IN, PIN_EXT_PULLDOWN },
//  { "USB_CC2",    USB_CC2_PORT,    USB_CC2_PIN,    FS_IN, PIN_EXT_PULLDOWN },
};

/* True if port and pin match the named signal (name##_PORT, name##_PIN) */
#define PIN_IS(port, pin, name) \
    (((port) == name##_PORT) && ((pin) == name##_PIN))

/* True if port and pin are FILTER_OE or FLASH_OE (follow OE gate inputs) */
#define PIN_IS_OE(port, pin) \
    (PIN_IS(port, pin, FILTER_OE) || PIN_IS(port, pin, FLASH_OE))

/*
 * pin_data_count
 * --------------
 * Returns the number of flash data pins (D0-D31 on Kicksmash32, D0-D15
 * on Kicksmash16).
 */
static uint
pin_data_count(void)
{
    return (board_is_ks16 ? 16 : 32);
}

/*
 * pin_count
 * ---------
 * Returns the total number of pins verified by pin_tests(): the pin_config[]
 * table, the flash data pins, A0-A15, and PA4-PA7.
 */
static uint
pin_count(void)
{
    return (ARRAY_SIZE(pin_config) + pin_data_count() + 16 + 4);
}

static const char *
pin_config_get(uint pos, uint32_t *port, uint16_t *pin, char *buf)
{
    if (pos < ARRAY_SIZE(pin_config)) {
        *port = pin_config[pos].port;
        *pin  = pin_config[pos].pin;
        if (board_is_ks16 && PIN_IS(*port, *pin, SOCKET_D31))
            return ("FLASH_A20");  // Kicksmash16 has no D31
        return (pin_config[pos].name);
    }
    pos -= ARRAY_SIZE(pin_config);
    if (pos < 16) {
        /* D0-D15 */
        *port = FLASH_D0_PORT;
        *pin  = BIT(pos);
        sprintf(buf, "D%u", pos);
        return (buf);
    }
    pos -= 16;
    if ((pos < 16) && !board_is_ks16) {
        /* D16-D31 */
        *port = FLASH_D16_PORT;
        *pin  = BIT(pos);
        sprintf(buf, "D%u", pos + 16);
        return (buf);
    }
    if (!board_is_ks16)
        pos -= 16;
    if (pos < 16) {
        /* A0-A15 */
        *port = SOCKET_A0_PORT;
        *pin  = BIT(pos);
        sprintf(buf, "A%u", pos);
        return (buf);
    }
    pos -= 16;
    if (pos < 4) {
        /* A16-A19 (Kicksmash16: A16, A17, PA6 not connected, SOCKET_CE) */
        static const char * const ks16_names[] = { "A16", "A17", "PA6", "CE" };
        *port = SOCKET_A16_PORT;
        *pin  = SOCKET_A16_PIN << pos;
        if (board_is_ks16)
            return (ks16_names[pos]);
        sprintf(buf, "A%u", pos + 16);
        return (buf);
    }
    printf("BUG: pin_config_get(%u)\n", pin_count() + pos - 4);
    *port = 0;
    *pin = 0;
    return (NULL);
}

typedef struct {
    uint32_t port1;
    uint16_t pin1;
    uint32_t port2;
    uint16_t pin2;
} pin_pair_t;

/*
 * Pins which are connected to each other through a resistor. The first
 * PIN_LINKED_ALL entries apply to all boards; the rest are Kicksmash32
 * only (on Kicksmash16, PA6 is not connected and PA7 is SOCKET_CE).
 */
static const pin_pair_t pin_linked[] =
{
    { FLASH_OE_PORT,  FLASH_OE_PIN,  FILTER_OE_PORT,  FILTER_OE_PIN },
    { FLASH_A18_PORT, FLASH_A18_PIN, SOCKET_A18_PORT, SOCKET_A18_PIN },
    { FLASH_A19_PORT, FLASH_A19_PIN, SOCKET_A19_PORT, SOCKET_A19_PIN },
};
#define PIN_LINKED_ALL 1

/*
 * pins_are_linked
 * ---------------
 * Returns true if the two pins are connected to each other through a
 * resistor, so driving one is expected to affect the other.
 */
static uint
pins_are_linked(uint32_t port1, uint16_t pin1, uint32_t port2, uint16_t pin2)
{
    uint cur;

    uint count = board_is_ks16 ? PIN_LINKED_ALL : ARRAY_SIZE(pin_linked);

    for (cur = 0; cur < count; cur++) {
        const pin_pair_t *pp = &pin_linked[cur];
        if (((port1 == pp->port1) && (pin1 == pp->pin1) &&
             (port2 == pp->port2) && (pin2 == pp->pin2)) ||
            ((port1 == pp->port2) && (pin1 == pp->pin2) &&
             (port2 == pp->port1) && (pin2 == pp->pin1))) {
            return (1);
        }
    }
    return (0);
}

/*
 * check_board_standalone
 * ----------------------
 * Checks whether this board is installed in an Amiga and sets
 * board_is_standalone to FALSE if it is.
 */
void
check_board_standalone(void)
{
    uint     pass;
    uint     d31_conn;
    uint     addr_conn;
    uint16_t addr_pins;  // A0-A15 pins detected as connected
    int      rc;
    uint64_t timeout;
    uint16_t got;
    uint16_t got2;
    uint16_t saw;
    uint     armed;
    uint16_t conn;
    uint     bit;
    uint     bfirst;     // First bank select address line (A17 or A18)
    uint32_t bport;      // GPIO port of bank select lines
    uint16_t bpins[3];   // GPIO pins of bank select lines
    uint16_t bmask;      // All bank select line pins
    static const uint32_t no_addr_state[] = {
        BOARD_STATE_NO_A17, BOARD_STATE_NO_A18,
        BOARD_STATE_NO_A19, BOARD_STATE_NO_A20,
    };

    ks16_detect();

    /*
     * Test if KBRST is connected. If connected, pin should be high
     * regardless of STM32 pull-down.
     */
    gpio_setv(KBRST_PORT, KBRST_PIN, 0);
    gpio_setmode(KBRST_PORT, KBRST_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);
    timer_delay_msec(1);
    got = gpio_get(KBRST_PORT, KBRST_PIN);
    if (got != 0) {
        /*
         * Pin is high even though it's being pulled down -- there must
         * be an external pull-up.
         */
        kbrst_in_amiga = true;
    } else {
        /* Pin is low -- try pulling up */
        gpio_setv(KBRST_PORT, KBRST_PIN, 1);
        timer_delay_msec(1);
        got = gpio_get(KBRST_PORT, KBRST_PIN);
        if (got == 0) {
            printf("Amiga in reset\n");
            kbrst_in_amiga = true;
        } else {
            kbrst_in_amiga = false;
        }
        gpio_setv(KBRST_PORT, KBRST_PIN, 0);
        timer_delay_msec(1);
    }

    /*
     * Test whether address lines are connected
     *
     * A pin is connected if, in either pass, it did not follow the
     * pull-down (pass 0) or pull-up (pass 1), or it followed the pull
     * and was later seen opposite to it (toggling). addr_pins accumulates
     * connected pins across both passes, so lines held static at a mix
     * of high and low values are also detected.
     */
    usb_poll();
    gpio_setmode(SOCKET_A0_PORT, 0xffff, GPIO_SETMODE_INPUT_PULLUPDOWN);
    conn = 0;
    addr_pins = 0;

    for (pass = 0; pass <= 1; pass++) {
        gpio_setv(SOCKET_A0_PORT, 0xffff, pass);
        timeout = timer_tick_plus_msec(2);
        armed = 0;
        while (timer_tick_has_elapsed(timeout) == false) {
            got = gpio_get(SOCKET_A0_PORT, 0xffff);
            if (pass == 1)
                got ^= 0xffff;
            if (armed & got) {
                conn = 1;  // armed pin is opposite of pull-up or pull-down
                addr_pins |= armed & got;
                break;     // can stop now
            }
            /* Arm any GPIOs which are in the same state as pull-up/down */
            armed |= (uint16_t) ~got;
        }
        if (__builtin_popcount(armed) <= 4) {
            /*
             * Most address lines didn't arm within the timeout period:
             * must be connected to the Amiga.
             */
            conn = 1;
        }
        /* Pins which never followed the pull are connected */
        addr_pins |= (uint16_t) ~armed;
        if (__builtin_popcount(addr_pins) >= 12) {
            /* Most address lines are connected across both passes */
            conn = 1;
        }
        if (conn)
            break;
    }
    addr_conn = conn ? 1 : 0;
    gpio_setmode(SOCKET_A0_PORT, 0xffff, GPIO_SETMODE_INPUT);

    if (addr_conn && !board_is_ks16) {
        /*
         * Test whether D31 is connected to the Amiga.
         * Kicksmash16 has no D31 (PB12 is FLASH_A20).
         *
         * In the first test (0), pull D31 pin low and wait for up to
         * 2 ms for the pin to go high. If the pin was not seen low,
         * then the pin is connected.
         *
         * In the second pass (1), set D31 pin high and wait for up to
         * 2 ms for the pin to go high. If the pin was not seen high,
         * then the pin is connected.
         *
         * The test will finish sooner (armed) if the state is first the
         * same and then opposite of whether the pin is pulled low or high.
         */
        gpio_setmode(SOCKET_D31_PORT, SOCKET_D31_PIN,
                     GPIO_SETMODE_INPUT_PULLUPDOWN);
        conn = 0;

        usb_poll();
        for (pass = 0; pass <= 1; pass++) {
            gpio_setv(SOCKET_D31_PORT, SOCKET_D31_PIN, pass);
            timeout = timer_tick_plus_msec(2);
            armed = 0;
            while (timer_tick_has_elapsed(timeout) == false) {
                got = gpio_get(SOCKET_D31_PORT, SOCKET_D31_PIN);
                if (pass == 1)
                    got ^= SOCKET_D31_PIN;
                if (got) {
                    if (armed) {
                        conn = 1;  // pin is opposite of pull-up or pull-down
                        break;     // can stop now
                    }
                } else {
                    /* In the set pull-up or pull-down state */
                    armed = 1;
                }
            }
            if (armed == 0) {
                /* Didn't arm within timeout period -- must be connected */
                conn = 1;
            }
            if (conn)
                break;
        }
        d31_conn = conn ? 1 : 0;

        /* Leave D31 floating (as set by gpio_init) so it is not pulled */
        gpio_setv(SOCKET_D31_PORT, SOCKET_D31_PIN, 1);
        gpio_setmode(SOCKET_D31_PORT, SOCKET_D31_PIN, GPIO_SETMODE_INPUT);
    } else {
        d31_conn = 0;
    }

    /*
     * Test whether the bank select address lines are connected to the
     * Amiga. On Kicksmash32, these are A17, A18, and A19 (sensed at
     * PA5-PA7). On Kicksmash16, A17 is a required socket address input,
     * and the bank select lines are A18, A19, and A20 (PB10-PB12, which
     * connect to the Amiga through R9, R8, and R16).
     *
     * In the first test (0), set all pins high and wait for up to
     * 10 ms for the pins to go high. If a pin was not seen high or
     * last read was not high, then the pin is connected.
     *
     * In the second pass (1), set all pins low and wait for up to
     * 10 ms for the pins to go low. If a pin was not seen low or
     * last read was not low, then the pin is connected.
     *
     * The test will finish sooner (armed) if the state is first the
     * same and then opposite of whether the pin is pulled low or high.
     */
    if (board_is_ks16) {
        bfirst   = 18;
        bport    = FLASH_A18_PORT;
        bpins[0] = FLASH_A18_PIN;
        bpins[1] = FLASH_A19_PIN;
        bpins[2] = FLASH_A20_PIN;
    } else {
        /* PB10 and PB11 share the A18 and A19 nets with PA6 and PA7 */
        gpio_setmode(FLASH_A18_PORT, FLASH_A18_PIN | FLASH_A19_PIN,
                     GPIO_SETMODE_INPUT);
        bfirst   = 17;
        bport    = SOCKET_A16_PORT;
        bpins[0] = FLASH_A17_PIN;
        bpins[1] = SOCKET_A18_PIN;
        bpins[2] = SOCKET_A19_PIN;
    }
    bmask = bpins[0] | bpins[1] | bpins[2];
    gpio_setmode(bport, bmask, GPIO_SETMODE_INPUT_PULLUPDOWN);
    conn = 0;

    for (pass = 0; pass <= 1; pass++) {
        gpio_setv(bport, bmask, pass);
        armed = 0;
        timeout = timer_tick_plus_msec(10);
        while (timer_tick_has_elapsed(timeout) == false) {
            uint igot;
            got = gpio_get(bport, bmask);
            if (pass == 0) {
                igot = got;
                got ^= bmask;
            } else {
                igot = got ^ bmask;
            }

            /* Arm if got is same as pull-up or pull-down */
            armed |= got;

            /* Mark connected if armed and got is opposite of expected */
            conn |= (armed & igot);

            /* If all are connected, then stop early */
            if ((conn & bmask) == bmask)
                break;
        }
        /* Anything which didn't arm within timeout period is connected */
        conn |= (armed ^ bmask);

        if (kbrst_in_amiga)
            break;  // Only run pass 0
    }
    printf("Connected: ");
    if (addr_conn)
        printf("A0-A16 ");
    for (bit = 0; bit < ARRAY_SIZE(bpins); bit++) {
        if (!(conn & bpins[bit])) {
            board_state |= no_addr_state[bfirst - 17 + bit];
            putchar('!');
        }
        printf("A%u ", bfirst + bit);
    }
    if (!board_is_ks16) {
        if (!d31_conn)
            putchar('!');
        printf("D31 ");
    }
    if (!kbrst_in_amiga) {
        board_state |= BOARD_STATE_NO_KBRST;
        putchar('!');
    }
    printf("KBRST");
    usb_poll();

    if (kbrst_in_amiga)
        persist.sp_in_amiga = 1;

    if (addr_conn || kbrst_in_amiga) {
        printf("\n");
        goto in_amiga;  // Can't do further tests in a running Amiga
    }

    if (d31_conn || (conn & bmask)) {
        printf("\n");
        if (d31_conn)
            printf("%s connected but KBRST is not\n", "D31");
        for (bit = 0; bit < ARRAY_SIZE(bpins); bit++)
            if (conn & bpins[bit])
                printf("A%u connected but KBRST is not\n", bfirst + bit);
        led_alert(1);
        goto in_amiga;
    }

    /*
     * Detect which flash parts are installed (default bus mode)
     *
     * This is done by applying a weak pull-down (pass 0) or
     * pull-up (pass 1) to the data pins and then briefly driving
     * flash output enable. If any pins differ from the pull-up
     * or pull-down value, then it is assumed there is a flash
     * part on those pins. This is not foolproof; if there is a
     * board fault, this can cause false detection.
     */
    gpio_setmode(FLASH_D0_PORT, 0xffff, GPIO_SETMODE_INPUT_PULLUPDOWN);
    gpio_setmode(FLASH_D16_PORT, 0xffff, GPIO_SETMODE_INPUT_PULLUPDOWN);
    saw = 0;
    if (board_is_ks16) {
        /*
         * Kicksmash16: both flash chips are on D0-D15. Flash0 is
         * selected by A20=0 and Flash1 by A20=1.
         */
        uint chip;
        gpio_setmode(FLASH_A20_PORT, FLASH_A20_PIN,
                     GPIO_SETMODE_OUTPUT_PPULL_2);
        for (chip = 0; chip <= 1; chip++) {
            gpio_setv(FLASH_A20_PORT, FLASH_A20_PIN, chip);
            for (pass = 0; pass <= 1; pass++) {
                gpio_setv(FLASH_D0_PORT, 0xffff, pass);
                timer_delay_msec(1);
                oe_output(0);
                oe_output_enable();
                got = gpio_get(FLASH_D0_PORT, 0xffff);
                if (pass == 1)
                    got = ~got;
                oe_output_disable();
                if (got != 0)
                    saw |= BIT(chip);
            }
        }
        gpio_setv(FLASH_A20_PORT, FLASH_A20_PIN, 0);
        gpio_setmode(FLASH_A20_PORT, FLASH_A20_PIN,
                     GPIO_SETMODE_INPUT_PULLUPDOWN);
    } else {
        for (pass = 0; pass <= 1; pass++) {
            gpio_setv(FLASH_D0_PORT, 0xffff, pass);
            gpio_setv(FLASH_D16_PORT, 0xffff, pass);
            timer_delay_msec(1);
            oe_output(0);
            oe_output_enable();
            got  = gpio_get(FLASH_D0_PORT, 0xffff);
            got2 = gpio_get(FLASH_D16_PORT, 0xffff);
            if (pass == 1) {
                got = ~got;
                got2 = ~got2;
            }
            oe_output_disable();
            if (got != 0)
                saw |= BIT(0);
            if (got2 != 0)
                saw |= BIT(1);
        }
    }
    oe_output(1);

    if ((saw & BIT(0)) == 0)
        board_state |= BOARD_STATE_NO_FLASH0;
    if ((saw & BIT(1)) == 0)
        board_state |= BOARD_STATE_NO_FLASH1;

    if (saw & BIT(0)) {
        if (saw & BIT(1)) {
            printf(" Flash0 Flash1\n");
            ee_default_mode = EE_MODE_32;
        } else {
            printf(" Flash0 !Flash1\n");
            ee_default_mode = EE_MODE_16_LOW;
        }
    } else if (saw & BIT(1)) {
        printf(" !Flash0 Flash1 (NOT NORMAL)\n");
        ee_default_mode = EE_MODE_32;
        board_state |= BOARD_STATE_BAD_FLASH;
        led_alert(1);
    } else {
        ee_default_mode = EE_MODE_32;
        printf(" !Flash0 !Flash1 NO FLASH DETECTED\n");
        led_alert(1);
    }

    if (kbrst_in_amiga) {
        /*
         * If upper data lines are not connected to Amiga, then set the
         * flash default mode to 16-bit.
         */
        if (!d31_conn) {
            /* D31 floats -- probably a 16-bit Amiga */
            if (ee_default_mode == EE_MODE_32)
                ee_default_mode = EE_MODE_16_LOW;
        }
    }

    if (config.ee_mode != EE_MODE_AUTO) {
        ee_set_mode(config.ee_mode);
    } else {
        ee_set_mode(ee_default_mode);
    }

    /* Set pullup and test */
    gpio_setmode(SOCKET_A0_PORT, 0xffff, GPIO_SETMODE_INPUT_PULLUPDOWN);
    gpio_setv(SOCKET_A0_PORT, 0xffff, 1);
    gpio_setv(SOCKET_A13_PORT, 0x000e, 1);  // PA1-PA3 = A13-A15
    timer_delay_msec(1);
    got = gpio_get(SOCKET_A0_PORT, 0xffff);
    if (got != 0xffff) {
        printf("A0-A15 pullup got %04x\n", got);
        led_alert(1);
        goto in_amiga;
    }

    /* Set pulldown and test */
    gpio_setv(SOCKET_A0_PORT, 0xffff, 0);
    gpio_setv(SOCKET_A13_PORT, 0x000e, 0);  // PA1-PA3 = A13-A15
    timer_delay_msec(1);
    got = gpio_get(SOCKET_A0_PORT, 0xffff);
    if (got != 0x0000) {
        printf("A0-A15 pulldown got %04x\n", got);
        led_alert(1);
in_amiga:
        /* Set address lines as floating input */
        gpio_setmode(SOCKET_A0_PORT, 0xffff, GPIO_SETMODE_INPUT);
        gpio_setmode(SOCKET_A13_PORT, 0x00fe, GPIO_SETMODE_INPUT);
        if (!kbrst_in_amiga) {
            /*
             * KBRST is not connected. Weakly pull it up so that an
             * OE gate (FILTER_OE = SOCKET_OE | SOCKET_CE | ~KBRST) does
             * not see the Amiga as held in reset and block flash reads.
             */
            gpio_setv(KBRST_PORT, KBRST_PIN, 1);
            gpio_setmode(KBRST_PORT, KBRST_PIN,
                         GPIO_SETMODE_INPUT_PULLUPDOWN);
        }
        board_is_standalone = false;
        board_state &= ~BOARD_STATE_STANDALONE;
        return;
    }

    board_is_standalone = true;
    board_state |= BOARD_STATE_STANDALONE;
    rc = pin_tests(0, 0);
    if (rc == 0)
        rc = prom_test();
    if (rc != 0)
        led_alert(1);
}


/*
 * Fast routines for benchmarking pin state change
 */
static uint
gpio_get_fast(uint32_t port, uint16_t pin)
{
    return (GPIO_IDR(port) & pin);
}

static void
gpio_set_1_fast(uint32_t GPIOx, uint16_t GPIO_Pins)
{
    GPIO_BSRR(GPIOx) = GPIO_Pins;
}

static void
gpio_set_0_fast(uint32_t GPIOx, uint16_t GPIO_Pins)
{
    GPIO_BSRR(GPIOx) = GPIO_Pins << 16;
}

#define timer_tick_get_fast() TIM_CNT(TIM1)


/*
 * pin_test_oewe
 * -------------
 * Verify interaction between OE, WE, and OEWE pins.
 */
static uint
pin_test_oewe(uint verbose)
{
    uint count;
    uint32_t ticks_to_1_total = 0;
    uint32_t ticks_to_0_total = 0;
    uint32_t ticks_overhead = 0;
    uint16_t start;
    uint64_t nsec_0;
    uint64_t nsec_1;
    uint32_t oe_port;
    uint16_t oe_pin;

    /* Set default state for OE, WE, and OEWE */
    gpio_setv(FLASH_OE_PORT, FLASH_OE_PIN, 1);
    gpio_setmode(FLASH_OE_PORT, FLASH_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    if (config.flags & CF_OE_GATE) {
        /*
         * Active component driving FILTER_OE -- drive its SOCKET_OE input
         * and hold the other inputs inactive (KBRST high, SOCKET_CE low).
         */
        oe_port = SOCKET_OE_PORT;
        oe_pin  = SOCKET_OE_PIN;

        gpio_setv(KBRST_PORT, KBRST_PIN, 1);  // Pull up KBRST
        gpio_setmode(KBRST_PORT, KBRST_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

        if (board_is_ks16) {
            gpio_setv(KS16_SOCKET_CE_PORT, KS16_SOCKET_CE_PIN, 0);
            gpio_setmode(KS16_SOCKET_CE_PORT, KS16_SOCKET_CE_PIN,
                         GPIO_SETMODE_INPUT_PULLUPDOWN);
        }
    } else {
        oe_port = FILTER_OE_PORT;
        oe_pin  = FILTER_OE_PIN;
    }
    gpio_setv(oe_port, oe_pin, 1);  // Pull up OE
    gpio_setmode(oe_port, oe_pin, GPIO_SETMODE_INPUT_PULLUPDOWN);

    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, 1);
    gpio_setmode(FLASH_OEWE_PORT, FLASH_OEWE_PIN,
                 GPIO_SETMODE_INPUT_PULLUPDOWN);

    gpio_setv(FLASH_WE_PORT, FLASH_WE_PIN, 1);
    gpio_setmode(FLASH_WE_PORT, FLASH_WE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    /* Allow rise time */
    timer_delay_msec(10);

    /* Socket OE should be high */
    if (gpio_get(FILTER_OE_PORT, FILTER_OE_PIN) == 0) {
        printf("FAIL FILTER_OE is low -- check for short\n");
        return (1);
    }

    /* Flash OEWE has external pull-down */
    if (gpio_get(FLASH_OEWE_PORT, FLASH_OEWE_PIN) != 0) {
        printf("FAIL FLASH_OEWE is high -- check R10 and R13 pull-down\n");
        return (1);
    }

    /* Flash WE should be high */
    if (gpio_get(FLASH_WE_PORT, FLASH_WE_PIN) == 0) {
        printf("FAIL FLASH_WE is low -- check Q2/Q3\n");
        return (1);
    }

    /* Even when pulled down by STM32, WE should be high */
    gpio_setv(FLASH_WE_PORT, FLASH_WE_PIN, 0);
    if (gpio_get(FLASH_WE_PORT, FLASH_WE_PIN) == 0) {
        printf("FAIL FLASH_WE is low -- check R11 pull-up\n");
        return (1);
    }

    gpio_setv(FILTER_OE_PORT, FILTER_OE_PIN, 1);
    gpio_setmode(FILTER_OE_PORT, FILTER_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    if (config.flags & CF_OE_GATE) {
        gpio_setv(oe_port, oe_pin, 1);

        gpio_setv(FLASH_OE_PORT, FLASH_OE_PIN, 0);
        gpio_setmode(FLASH_OE_PORT, FLASH_OE_PIN, GPIO_SETMODE_OUTPUT_PPULL_10);
    } else {
        /* Drive OE low */
        gpio_setv(oe_port, oe_pin, 0);
    }
    gpio_setmode(oe_port, oe_pin, GPIO_SETMODE_OUTPUT_PPULL_2);
    timer_delay_msec(1);

    /* FLASH_OE should be low because FILTER_OE is driving it */
    if (gpio_get(FLASH_OE_PORT, FLASH_OE_PIN) != 0) {
        printf("FAIL FLASH_OE is high -- check R7\n");
        return (1);
    }

    /* Drive OE high */
    gpio_setv(oe_port, oe_pin, 1);

    /* Drive FLASH_OE high */
    gpio_setv(FLASH_OE_PORT, FLASH_OE_PIN, 1);
    gpio_setmode(FLASH_OE_PORT, FLASH_OE_PIN, GPIO_SETMODE_OUTPUT_PPULL_10);

    /* Enable OEWE (flash write LED turns on) */
    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, 1);
    gpio_setmode(FLASH_OEWE_PORT, FLASH_OEWE_PIN, GPIO_SETMODE_OUTPUT_PPULL_2);

    /* FLASH_WE should still be high because FILTER_OE is high */
    if (gpio_get(FLASH_WE_PORT, FLASH_WE_PIN) == 0) {
        printf("FAIL FLASH_WE is low -- check Q3\n");
        return (1);
    }

    /* Drive OE low */
    gpio_setv(oe_port, oe_pin, 0);
    timer_delay_usec(2);

    /* FLASH_WE should be low because FILTER_OE is low */
    if (gpio_get(FLASH_WE_PORT, FLASH_WE_PIN) != 0) {
        printf("FAIL FLASH_WE is high -- check Q2/Q3\n");
        return (1);
    }

    /* Drive OE high */
    gpio_setv(oe_port, oe_pin, 1);
    timer_delay_msec(10);

    /* FLASH_WE should be high because FILTER_OE is high */
    if (gpio_get(FLASH_WE_PORT, FLASH_WE_PIN) == 0) {
        printf("FAIL FLASH_WE is low -- check Q2/Q3\n");
        return (1);
    }

    /* Measure time it takes for loop to execute */
    disable_irq();
    (void) timer_tick_get_fast();
    for (count = 0; count < 1000; count++) {
        start = timer_tick_get_fast();
        gpio_set_1_fast(oe_port, oe_pin);
        (void) gpio_get_fast(FLASH_WE_PORT, FLASH_WE_PIN);
        __asm("nop");  // operation: "!= 0"
        ticks_overhead += (uint16_t) (timer_tick_get_fast() - start);
    }
    enable_irq();

    /* Measure time it takes for Q2 and Q3 to react */
    disable_irq();
    for (count = 0; count < 1000; count++) {
        /* Time to low */
        start = timer_tick_get_fast();
        gpio_set_0_fast(oe_port, oe_pin);
        while (gpio_get_fast(FLASH_WE_PORT, FLASH_WE_PIN) != 0)
            ;
        ticks_to_0_total += (uint16_t) (timer_tick_get_fast() - start);

        /* Time to high */
        start = timer_tick_get_fast();
        gpio_set_1_fast(oe_port, oe_pin);
        while (gpio_get_fast(FLASH_WE_PORT, FLASH_WE_PIN) == 0)
            ;
        ticks_to_1_total += (uint16_t) (timer_tick_get_fast() - start);
    }
    enable_irq();

    ticks_to_0_total -= ticks_overhead;
    ticks_to_1_total -= ticks_overhead;
    nsec_0 = timer_tick_to_usec(ticks_to_0_total * 1000 / count);
    nsec_1 = timer_tick_to_usec(ticks_to_1_total * 1000 / count);

#undef DEBUG_PIN_SPEED_TEST
#ifdef DEBUG_PIN_SPEED_TEST
    printf("FLASH_WE overhead ticks=%lu  usec=%llu\n",
           ticks_overhead, timer_tick_to_usec(ticks_overhead));
#endif

#define NSEC_0_FAIL 400
#define NSEC_1_FAIL 250
    if ((nsec_0 > NSEC_0_FAIL) || (nsec_1 > NSEC_1_FAIL)) {
        printf("Pin test failure\n");
        printf("%4s FILTER_OE -> FLASH_WE time to 0 = %llu nsec\n",
               (nsec_0 > NSEC_0_FAIL) ? "FAIL" : "", nsec_0);
        printf("%4s FILTER_OE -> FLASH_WE time to 1 = %llu nsec\n",
               (nsec_1 > NSEC_1_FAIL) ? "FAIL" : "", nsec_1);
        return (1);
    }

    if (verbose || (config.flags & CF_OEWE_PIN_SHOW)) {
        printf("FLASH_WE time to 0 = %llu nsec\n", nsec_0);
        printf("FLASH_WE time to 1 = %llu nsec\n", nsec_1);
    }

    /* Set default state for OE, WE, and OEWE */
    gpio_setv(FLASH_OE_PORT, FLASH_OE_PIN, 1);
    gpio_setmode(FLASH_OE_PORT, FLASH_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    gpio_setv(oe_port, oe_pin, 1);
    gpio_setmode(oe_port, oe_pin, GPIO_SETMODE_INPUT_PULLUPDOWN);

    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, 1);
    gpio_setmode(FLASH_OEWE_PORT, FLASH_OEWE_PIN,
                 GPIO_SETMODE_INPUT_PULLUPDOWN);

    gpio_setv(FLASH_WE_PORT, FLASH_WE_PIN, 1);
    gpio_setmode(FLASH_WE_PORT, FLASH_WE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    return (0);
}

/*
 * flash_data_mask
 * ---------------
 * Returns the mask of flash data pins present on this board.
 */
static uint32_t
flash_data_mask(void)
{
    return (board_is_ks16 ? 0x0000ffff : 0xffffffff);
}

/*
 * flash_data_pull
 * ---------------
 * Weakly pull the flash data pins up (1) or down (0).
 */
static void
flash_data_pull(uint value)
{
    gpio_setv(FLASH_D0_PORT, 0xffff, value);
    if (!board_is_ks16)
        gpio_setv(FLASH_D16_PORT, 0xffff, value);
}

/*
 * flash_data_get
 * --------------
 * Returns the current value of the flash data pins present on this board.
 */
static uint32_t
flash_data_get(void)
{
    uint32_t data = gpio_get(FLASH_D0_PORT, 0xffff);
    if (!board_is_ks16)
        data |= (gpio_get(FLASH_D16_PORT, 0xffff) << 16);
    return (data);
}

/*
 * print_data_pins
 * ---------------
 * Show the names of the data pins which are set in mask.
 */
static void
print_data_pins(const char *msg, uint32_t mask)
{
    uint pin;

    printf("%s", msg);
    for (pin = 0; pin < 32; pin++)
        if (mask & BIT(pin))
            printf(" D%u", pin);
    printf("\n");
}

/*
 * pin_test_flash_data
 * -------------------
 * Verify connection between STM32 and flash through the data pins.
 * On Kicksmash16, each of the two 16-bit flash chips (selected by A20)
 * is tested.
 */
static uint
pin_test_flash_data(uint verbose)
{
    uint32_t data;
    uint32_t dmask = flash_data_mask();
    uint     errs = 0;
    uint     chip;
    uint     chips = board_is_ks16 ? 2 : 1;

    /* Disable OEWE */
    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, 0);
    gpio_setmode(FLASH_OEWE_PORT, FLASH_OEWE_PIN, GPIO_SETMODE_OUTPUT_PPULL_2);

    /* Set Flash to not drive data lines */
    gpio_setv(FLASH_OE_PORT, FLASH_OE_PIN, 1);
    gpio_setmode(FLASH_OE_PORT, FLASH_OE_PIN, GPIO_SETMODE_OUTPUT_PPULL_10);

    /* Pull up data lines */
    gpio_setmode(FLASH_D0_PORT, 0xffff, GPIO_SETMODE_INPUT_PULLUPDOWN);
    if (!board_is_ks16)
        gpio_setmode(FLASH_D16_PORT, 0xffff, GPIO_SETMODE_INPUT_PULLUPDOWN);
    flash_data_pull(1);
    timer_delay_msec(1);

    data = flash_data_get();
    if (data != dmask) {
        print_data_pins("FAIL: Data stuck low:", ~data & dmask);
        errs++;
    }

    /* Pull down data lines */
    flash_data_pull(0);
    timer_delay_msec(1);

    data = flash_data_get();
    if (data != 0) {
        print_data_pins("FAIL: Data stuck high:", data);
        errs++;
    }

    if (errs)
        return (1);

    if (board_is_ks16)
        gpio_setmode(FLASH_A20_PORT, FLASH_A20_PIN, GPIO_SETMODE_OUTPUT_PPULL_2);

    for (chip = 0; chip < chips; chip++) {
        uint32_t floating = dmask;

        if (board_is_ks16)
            gpio_setv(FLASH_A20_PORT, FLASH_A20_PIN, chip);  // Select chip

        /* Pull down data lines and set Flash to drive data lines */
        flash_data_pull(0);
        gpio_setv(FLASH_OE_PORT, FLASH_OE_PIN, 0);
        timer_delay_usec(1);

        data = flash_data_get();

        /* Any bits which are 1 are not floating */
        floating &= ~data;

        /* Pull up data lines */
        flash_data_pull(1);
        timer_delay_msec(1);

        data = flash_data_get();

        /* Any bits which are 0 are not floating */
        floating &= data;

        /* Stop Flash from driving data lines */
        gpio_setv(FLASH_OE_PORT, FLASH_OE_PIN, 1);

        if (floating) {
            if (board_is_ks16)
                printf("FAIL: Flash%u", chip);
            else
                printf("FAIL:");
            print_data_pins(" Data from flash floating:", floating);
            errs++;
        }
    }
    gpio_setmode(FLASH_OE_PORT, FLASH_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);
    if (board_is_ks16) {
        gpio_setv(FLASH_A20_PORT, FLASH_A20_PIN, 0);
        gpio_setmode(FLASH_A20_PORT, FLASH_A20_PIN,
                     GPIO_SETMODE_INPUT_PULLUPDOWN);
    }

    return (errs);
}

/*
 * oe_gate_read
 * ------------
 * Set the OE gate (U11) inputs and return the FILTER_OE value. FILTER_OE
 * is only sensed (weak pull-up), never driven, because when the gate is
 * bypassed (J1 on Kicksmash32, R17 on Kicksmash16), it is directly
 * connected to SOCKET_OE. SOCKET_CE only reaches the STM32 on Kicksmash16.
 */
static uint
oe_gate_read(uint socket_oe, uint socket_ce, uint kbrst)
{
    gpio_setv(SOCKET_OE_PORT, SOCKET_OE_PIN, socket_oe);
    if (board_is_ks16)
        gpio_setv(KS16_SOCKET_CE_PORT, KS16_SOCKET_CE_PIN, socket_ce);
    gpio_setv(KBRST_PORT, KBRST_PIN, kbrst);
    timer_delay_usec(50);
    return (!!gpio_get(FILTER_OE_PORT, FILTER_OE_PIN));
}

/*
 * test_new_style_socket_oe
 * ------------------------
 * Determine whether FILTER_OE is driven by an OE gate and set CF_OE_GATE.
 *
 * Kicksmash32 Rev 10 and Kicksmash16 have either an OE gate (U11 and a
 * KBRST inverter) or a bypass (J1 on Kicksmash32, R17 on Kicksmash16).
 * With the gate, FILTER_OE = SOCKET_OE | SOCKET_CE | ~KBRST. With the
 * bypass, FILTER_OE follows SOCKET_OE. On older Kicksmash32 boards,
 * FILTER_OE is the Amiga OE directly and PB15 was FLASH_RB, so nothing
 * drives FILTER_OE in a standalone board.
 *
 *                     Gate  Bypass  Older
 *   OE=0 CE=0 KBRST=1   0     0       1
 *   OE=0 CE=0 KBRST=0   1     0       1
 *   OE=0 CE=1 KBRST=1   1     0       1    (Kicksmash16 only)
 *   OE=1 CE=0 KBRST=1   1     1       1
 */
static void
test_new_style_socket_oe(void)
{
    uint got_low;
    uint got_kbrst;
    uint got_ce;
    uint got_oe;

    config.flags &= ~CF_OE_GATE;

    gpio_setv(FILTER_OE_PORT, FILTER_OE_PIN, 1);  // FILTER_OE weak pull-up
    gpio_setmode(FILTER_OE_PORT, FILTER_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);
    gpio_setv(SOCKET_OE_PORT, SOCKET_OE_PIN, 0);
    gpio_setmode(SOCKET_OE_PORT, SOCKET_OE_PIN, GPIO_SETMODE_OUTPUT_PPULL_2);
    gpio_setv(KBRST_PORT, KBRST_PIN, 1);  // KBRST is inverted into OR gate
    gpio_setmode(KBRST_PORT, KBRST_PIN, GPIO_SETMODE_OUTPUT_PPULL_2);
    if (board_is_ks16) {
        gpio_setv(KS16_SOCKET_CE_PORT, KS16_SOCKET_CE_PIN, 0);
        gpio_setmode(KS16_SOCKET_CE_PORT, KS16_SOCKET_CE_PIN,
                     GPIO_SETMODE_OUTPUT_PPULL_2);
    }

    got_low   = oe_gate_read(0, 0, 1);
    got_kbrst = oe_gate_read(0, 0, 0);
    got_ce    = board_is_ks16 ? oe_gate_read(0, 1, 1) : got_kbrst;
    got_oe    = oe_gate_read(1, 0, 1);

    if (!got_low && got_kbrst && got_ce && got_oe) {
        config.flags |= CF_OE_GATE;
        printf("New style OE\n");
    } else if (!got_low && !got_kbrst && !got_ce && got_oe) {
        printf("OE gate bypass\n");
    } else if (board_is_ks16 || !got_low) {
        printf("OE gate unexpected: LOW=%u KBRST=%u CE=%u OE=%u\n",
               got_low, got_kbrst, got_ce, got_oe);
    }

    /* Restore state */
    gpio_setv(KBRST_PORT, KBRST_PIN, 0);
    gpio_setmode(KBRST_PORT, KBRST_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);
    if (board_is_ks16) {
        gpio_setmode(KS16_SOCKET_CE_PORT, KS16_SOCKET_CE_PIN,
                     GPIO_SETMODE_INPUT);
    }

    /* On older boards, SOCKET_OE_PIN was FLASH_RB */
    gpio_setv(SOCKET_OE_PORT, SOCKET_OE_PIN, 1);
    gpio_setmode(SOCKET_OE_PORT, SOCKET_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);
}

/*
 * pin_tests
 * ---------
 * Performs stand-alone board pin tests.
 */
uint
pin_tests(uint verbose, uint force)
{
    uint     pass;
    uint     cur;
    char     buf0[8];
    char     buf1[8];
    uint     fail = 0;
    uint32_t curport;
    uint16_t curpin;
    const char *curname;

    /* Perform data bus tests */
    if ((board_is_standalone == false) && (force == 0)) {
        printf("This test may only be performed on a stand-alone board\n");
        return (RC_SUCCESS);
    }

    /*
     * The tests below reconfigure the flash pins, so release them first.
     * Otherwise, a recent flash access (such as "prom id") leaves
     * ee_enable() believing the pins are still set up, and the following
     * prom_test() would then talk to the flash with the pins misconfigured.
     */
    ee_disable();

    /* Make FILTER_OE an input pull-up */
    gpio_setv(FILTER_OE_PORT, FILTER_OE_PIN, 1);
    gpio_setmode(FILTER_OE_PORT, FILTER_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    /* Set alternate A13 | A14 | A15 to be input */
    gpio_setmode(SOCKET_A13_PORT, GPIO1 | GPIO2 | GPIO3, GPIO_SETMODE_INPUT);

    test_new_style_socket_oe();

    /*
     * Stand-alone test:
     *  Pull all SOCKET_A0-A15 high, wait 1 ms
     *  If all SOCKET_A0-A15 signals are not high, we are in a system
     *  Pull all SOCKET_A0-A15 low, wait 1 ms
     *  If all SOCKET_A0-A15 signals are not low, we are in a system
     */
    /* If board is standalone, can test data and address pins */
    /* Set all data pins PU and test */
    /* Set all data pins PD and test */

    /*
     * Set one pin at a time drive high or drive low and verify that no
     * other pins are affected.
     *
     * This test is driven partially by the pin_config[] table, which
     * specifies the pins to test and expected behavior of those pins.
     * All 32 FLASH_D* pins and all 20 SOCKET_A* pins are also verified.
     * This is accomplished in the loops by adding 32 and 19 to the
     * number of elements in the pin_config[] table.
     */
    for (pass = 0; pass < 2; pass++) {
        uint     state;
        uint     check;
        uint32_t checkport;
        uint16_t checkpin;
        const char *checkname;

        /* Set all pins as input pull-up or pull-down */
        for (cur = 0; cur < pin_count(); cur++) {
            curname = pin_config_get(cur, &curport, &curpin, buf0);
            gpio_setmode(curport, curpin, GPIO_SETMODE_INPUT_PULLUPDOWN);
            if ((pass == 0) && PIN_IS_OE(curport, curpin))
                continue;  // Don't set FLASH_OE or FILTER_OE low
            gpio_setv(curport, curpin, !pass);
        }

        usb_poll();

        /* Verify pins made it to the expected state */
        for (cur = 0; cur < pin_count(); cur++) {
            curname = pin_config_get(cur, &curport, &curpin, buf0);
            state = !!gpio_get(curport, curpin);
            if (cur < ARRAY_SIZE(pin_config)) {
                uint type = pin_config[cur].type;
                if (((state == 0) && type == PIN_EXT_PULLDOWN) ||
                    ((state == 1) && type == PIN_EXT_PULLUP)) {
                    /* Okay to ignore */
                    continue;
                }
                if (((state == 1) && type == PIN_EXT_PULLDOWN) ||
                    ((state == 0) && type == PIN_EXT_PULLUP)) {
                    /*
                     * External pull-up or pull-down is always stronger than
                     * STM32 internal pull-up or pull-down (~30k).
                     */
                    if (fail++ == 0)
                        printf("FAIL pin short tests\n");
                    printf("%-4s %s has external pull-%s but state is %u\n",
                           gpio_to_str(curport, curpin), curname,
                           (type == PIN_EXT_PULLUP) ? "up" : "down",
                           state);
                    continue;
                }
            }
            if ((config.flags & CF_OE_GATE) && PIN_IS_OE(curport, curpin)) {
                /*
                 * FLASH_OE and FILTER_OE follow OR gate inputs,
                 * so don't bother checking these.
                 */
                continue;
            }
            if ((pass == 1) &&
                (((cur >= ARRAY_SIZE(pin_config)) &&
                  (cur < ARRAY_SIZE(pin_config) + pin_data_count())) ||
                 (!board_is_ks16 && PIN_IS(curport, curpin, SOCKET_D31)))) {
                /* Don't bother checking data pins when they are driven */
                continue;
            }

            if (state != !pass) {
                if (fail++ == 0)
                    printf("FAIL pin short tests\n");
                printf("  %-4s %s did not go %s (%u)\n",
                       gpio_to_str(curport, curpin),
                       curname, !pass ? "high" : "low", !pass);
            }
        }

        timer_delay_usec(1);
        for (cur = 0; cur < pin_count(); cur++) {
            curname = pin_config_get(cur, &curport, &curpin, buf0);
            if (PIN_IS(curport, curpin, FLASH_A18)) {
                /*
                 * I don't know why this is necessary. FILTER_OE=1 briefly
                 * when FLASH_A18=1 otherwise.
                 */
                timer_delay_usec(1);
            }

            usb_poll();

            /* Set one pin the opposite of the others */
            gpio_setv(curport, curpin, pass);
            gpio_setmode(curport, curpin, GPIO_SETMODE_OUTPUT_PPULL_2);

#if 1
            if (PIN_IS(curport, curpin, FLASH_OE)) {
                if (config.flags & CF_OE_GATE) {
                    gpio_setv(SOCKET_OE_PORT, SOCKET_OE_PIN, 1);
                }
                timer_delay_msec(100);
            }
#else
            timer_delay_msec(1);
#endif

            /* Check other pins for wrong state */
            for (check = 0; check < pin_count(); check++) {
                if (check == cur)
                    continue;

                checkname = pin_config_get(check, &checkport, &checkpin, buf1);

                state = !!gpio_get(checkport, checkpin);
                if (state != !pass) {
                    if (check < ARRAY_SIZE(pin_config)) {
                        uint type = pin_config[check].type;
                        if (((state == 0) && type == PIN_EXT_PULLDOWN) ||
                            ((state == 1) && type == PIN_EXT_PULLUP)) {
                            /* Okay to ignore */
                            continue;
                        }
                    }
                    if (pins_are_linked(curport, curpin,
                                        checkport, checkpin)) {
                        /* Pins are connected by a resistor */
                        continue;
                    }
                    if ((pass == 0) &&
                        PIN_IS(curport, curpin, FLASH_RP) &&
                        PIN_IS(checkport, checkpin, FLASH_RB)) {
                        /* FLASH_RP=0 causes FLASH_RB=0 */
                        continue;
                    }
                    if ((pass == 1) &&
                        PIN_IS(curport, curpin, FLASH_RP) &&
                        ((checkport == FLASH_D0_PORT) ||
                         (checkport == FLASH_D16_PORT))) {
                        /* FLASH_RP=1 drives data pins */
                        continue;
                    }
                    if ((pass == 0) &&
                        PIN_IS(curport, curpin, FLASH_WE) &&
                        PIN_IS_OE(checkport, checkpin)) {
                        /*
                         * FLASH_WE causes flash to drive FLASH_OE,
                         * which is connected to FILTER_OE
                         */
                        continue;
                    }
                    if ((pass == 1) &&
                        PIN_IS(curport, curpin, FLASH_OEWE) &&
                        PIN_IS(checkport, checkpin, FILTER_OE)) {
                        /*
                         * FLASH_OEWE high enables MOSFET which can allow
                         * FLASH_WE (pulled high by LED) to strongly pull
                         * FILTER_OE high.
                         */
                        continue;
                    }
                    if (((checkport == FLASH_D0_PORT) ||
                         (checkport == FLASH_D16_PORT)) &&
                        (gpio_get(FLASH_OE_PORT, FLASH_OE_PIN) == 0)) {
                        /*
                         * FLASH_OE will cause flash to drive data pins.
                         */
                        continue;
                    }
                    if (!board_is_ks16 &&
                        PIN_IS(checkport, checkpin, SOCKET_D31) &&
                        ((gpio_get(FILTER_OE_PORT, FILTER_OE_PIN) == 0) ||
                         PIN_IS(curport, curpin, FILTER_OE) ||
                         PIN_IS(curport, curpin, FLASH_D31))) {
                        /*
                         * FILTER_OE will cause buffers to drive SOCKET_D31
                         * Transition of FILTER_OE could also mean
                         * indeterminate SOCKET_D31. FLASH_D31 can affect
                         * SOCKET_D31 if FILTER_OE=0.
                         */
                        continue;
                    }
                    if ((config.flags & CF_OE_GATE) &&
                        PIN_IS_OE(checkport, checkpin)) {
                        /*
                         * FLASH_OE and FILTER_OE follow OR gate inputs,
                         * so don't bother checking these.
                         */
                        continue;
                    }

                    if (fail++ == 0)
                        printf("FAIL pin short tests\n");
                    printf("  %-4s %s=%u caused ",
                           gpio_to_str(curport, curpin), curname, pass);
                    printf("%-4s %s=%u\n",
                           gpio_to_str(checkport, checkpin), checkname, state);
                    if (fail == 1)
                        gpio_show(-1, 0xffff);
                }
            }

            /* Restore pin back to pull-up / pull-down */
            gpio_setv(curport, curpin, !pass);
            gpio_setmode(curport, curpin, GPIO_SETMODE_INPUT_PULLUPDOWN);
        }
    }

    usb_poll();

    /* Test OE, WE, and OEWE interaction */
    fail += pin_test_oewe(verbose);

    /* Test Flash D* pins */
    fail += pin_test_flash_data(verbose);

    if (fail)
        return (RC_FAILURE);

    /* Restore all pins to input pull-up/pull-down and final state */
    for (cur = 0; cur < pin_count(); cur++) {
        uint final = FS_PD;  // default to pull-down
        uint mode = GPIO_SETMODE_INPUT_PULLUPDOWN;
        curname = pin_config_get(cur, &curport, &curpin, buf0);
        if (cur < ARRAY_SIZE(pin_config)) {
            final = pin_config[cur].final_state;
            switch (final) {
                case FS_IN:
                    final = 0;
                    mode = GPIO_SETMODE_INPUT;
                    break;
                case FS_0:
                    final = 0;
                    mode = GPIO_SETMODE_OUTPUT_PPULL_2;
                    break;
            }
        }
        gpio_setv(curport, curpin, final);
        gpio_setmode(curport, curpin, mode);
    }

    return (fail ? RC_FAILURE : RC_SUCCESS);
}
