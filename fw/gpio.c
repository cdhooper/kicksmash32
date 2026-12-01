/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2024.
 *
 * ---------------------------------------------------------------------
 *
 * Low level STM32 GPIO access.
 */

#include <stdint.h>
#include "board.h"
#include "main.h"
#include "printf.h"
#include "uart.h"
#include "gpio.h"
#include "timer.h"
#include "utils.h"
#include "m29f160xt.h"
#include "pin_tests.h"
#include "config.h"
#include <string.h>

#ifdef STM32F4
#include <libopencm3/stm32/f4/rcc.h>
#else
#include <libopencm3/stm32/f1/rcc.h>
#endif

#undef DEBUG_GPIO

#define ARRAY_SIZE(x) (int)((sizeof (x) / sizeof ((x)[0])))

#ifdef STM32F1
/**
 * spread8to32() will spread an 8-bit value to odd bits of a 32-bit value
 *
 * This is useful for STM32 registers where the combination of four
 * sequential bits will represent settings for a single GPIO pin.
 *
 * Algorithm
 *     00000000000000000000000011111111  Initial data
 *     00000000000011110000000000001111  (0x000000f0 << 12) | 0x0000000f
 *     00000011000000110000001100000011  (0x000c000c << 6) | 0x00030003
 *     00010001000100010001000100010001  (0x02020202 << 3) | 0x02020202
 */
static uint32_t
spread8to32(uint32_t v)
{
    v = ((v & 0x000000f0) << 12) | (v & 0x0000000f);
    v = ((v & 0x000c000c) << 6) | (v & 0x00030003);
    v = ((v & 0x22222222) << 3) | (v & 0x11111111);
    return (v);
}

#else

/**
 * spread16to32() will spread a 16-bit value to odd bits of a 32-bit value
 *
 * This is useful for STM32 registers where the combination of two
 * sequential bits will represent a mode for a single GPIO pin.
 *
 * Algorithm
 *     00000000000000001111111111111111  Initial data
 *     00000000111111110000000011111111  (0x0000ff00 << 8) | 0x000000ff
 *     00001111000011110000111100001111  (0x00f000f0 << 4) | 0x000f000f
 *     00110011001100110011001100110011  (0x0c0c0c0c << 2) | 0x03030303
 *     01010101010101010101010101010101  (0x22222222 << 1) | 0x11111111
 */
static uint32_t
spread16to32(uint32_t v)
{
    v = ((v & 0x0000ff00) << 8) | (v & 0x000000ff);
    v = ((v & 0x00f000f0) << 4) | (v & 0x000f000f);
    v = ((v & 0x0c0c0c0c) << 2) | (v & 0x03030303);
    v = ((v & 0x22222222) << 1) | (v & 0x11111111);
    return (v);
}
#endif


/*
 * gpio_set_1
 * ----------
 * Drives the specified GPIO bits to 1 values without affecting other bits.
 */
static void
gpio_set_1(uint32_t GPIOx, uint16_t GPIO_Pins)
{
    GPIO_BSRR(GPIOx) = GPIO_Pins;
}

/*
 * gpio_set_0
 * ----------
 * Drives the specified GPIO bits to 0 values without affecting other bits.
 */
static void
gpio_set_0(uint32_t GPIOx, uint16_t GPIO_Pins)
{
    GPIO_BSRR(GPIOx) = GPIO_Pins << 16;
}

/*
 * gpio_setv
 * ---------
 * Sets the specified GPIO bits to 0 or 1 values without affecting other bits.
 */
void
gpio_setv(uint32_t GPIOx, uint16_t GPIO_Pins, int value)
{
    if (value == 0)
        gpio_set_0(GPIOx, GPIO_Pins);
    else
        gpio_set_1(GPIOx, GPIO_Pins);
}

/*
 * gpio_getv
 * ---------
 * Gets the current output values (not input values) of the specified GPIO
 * port and pins.
 */
static uint
gpio_getv(uint32_t GPIOx, uint pin)
{
#ifdef STM32F1
    return (GPIO_ODR(GPIOx) & BIT(pin));
#endif
}

/*
 * gpio_setmode
 * ------------
 * Sets the complex input/output mode of the GPIO.
 *
 * STM32F1: value specifies the GPIO mode and configuration
 * 0x0 0000: Analog Input
 * 0x4 0100: Floating input (reset state)
 * 0x8 1000: Input with pull-up / pull-down
 * 0xc 1100: Reserved
 * 0x1 0001: Output 10 MHz, Push-Pull
 * 0x5 0101: Output 10 MHz, Open-Drain
 * 0x9 1001: Output 10 MHz, Alt function Push-Pull
 * 0xd 1101: Output 10 MHz, Alt function Open-Drain
 * 0x2 0010: Output 2 MHz, Push-Pull
 * 0x6 0110: Output 2 MHz, Open-Drain
 * 0xa 1010: Output 2 MHz, Alt function Push-Pull
 * 0xe 1110: Output 2 MHz, Alt function Open-Drain
 * 0x3 0011: Output 50 MHz, Push-Pull
 * 0x7 0111: Output 50 MHz, Open-Drain
 * 0xb 1011: Output 50 MHz, Alt function Push-Pull
 * 0xf 1111: Output 50 MHz, Alt function Open-Drain
 */
void
gpio_setmode(uint32_t GPIOx, uint16_t GPIO_Pins, uint value)
{
#ifdef DEBUG_GPIO
    char ch;
    switch ((uintptr_t)GPIOx) {
        case (uintptr_t)GPIOA:
            ch = 'A';
            break;
        case (uintptr_t)GPIOB:
            ch = 'B';
            break;
        case (uintptr_t)GPIOC:
            ch = 'C';
            break;
        case (uintptr_t)GPIOD:
            ch = 'D';
            break;
        case (uintptr_t)GPIOE:
            ch = 'E';
            break;
        case (uintptr_t)GPIOF:
            ch = 'F';
            break;
        default:
            ch = '?';
            break;
    }
    printf(" GPIO%c ", ch);
#endif
#ifdef STM32F1
    if (GPIO_Pins & 0xff) {
        uint32_t pins   = GPIO_Pins & 0xff;
        uint32_t spread = spread8to32(pins);
        uint32_t mask   = spread * 0xf;
        uint32_t newval;
        uint32_t temp;

        newval = spread * (value & 0xf);
        temp = (GPIO_CRL(GPIOx) & ~mask) | newval;

#ifdef DEBUG_GPIO
        printf("CRL v=%02x p=%04x sp=%08lx mask=%08lx %08lx^%08lx=%08lx\n",
               value, GPIO_Pins, spread, mask, GPIO_CRL(GPIOx), temp,
               GPIO_CRL(GPIOx) ^ temp);
#endif
        GPIO_CRL(GPIOx) = temp;
    }
    if (GPIO_Pins & 0xff00) {
        uint32_t pins   = (GPIO_Pins >> 8) & 0xff;
        uint32_t spread = spread8to32(pins);
        uint32_t mask   = spread * 0xf;
        uint32_t newval;
        uint32_t temp;

        newval = spread * (value & 0xf);
        temp   = (GPIO_CRH(GPIOx) & ~mask) | newval;

#ifdef DEBUG_GPIO
        printf("CRH v=%02x p=%04x sp=%08lx mask=%08lx %08lx^%08lx=%08lx\n",
               value, GPIO_Pins, spread, mask, GPIO_CRH(GPIOx), temp,
               GPIO_CRH(GPIOx) ^ temp);
#endif
        GPIO_CRH(GPIOx) = temp;
    }

#else  /* STM32F407 */
    uint32_t spread = spread16to32(GPIO_Pins);
    uint32_t mask   = spread * 0x3;
    uint32_t newval = spread * value;
    GPIO_MODER(GPIOx) = (GPIO_MODER(GPIOx) & ~mask) | newval;
    // XXX: Macros need to be implemented for STM32F4
#endif
}

/*
 * gpio_getmode
 * ------------
 * Get the input/output mode of the specified GPIO pins.
 */
uint
gpio_getmode(uint32_t GPIOx, uint pin)
{
#ifdef STM32F1
    if (pin < 8) {
        uint shift = pin * 4;
        return ((GPIO_CRL(GPIOx) >> shift) & 0xf);
    } else {
        uint shift = (pin - 8) * 4;
        return ((GPIO_CRH(GPIOx) >> shift) & 0xf);
    }
#endif
}

/*
 * gpio_num_to_gpio
 * ----------------
 * Convert the specified GPIO number to its respective port address.
 */
uint32_t
gpio_num_to_gpio(uint num)
{
    static const uint32_t gpios[] = {
        GPIOA, GPIOB, GPIOC, GPIOD, GPIOE, GPIOF
    };
    return (gpios[num]);
}

char *
gpio_to_str(uint32_t port, uint16_t pin)
{
    uint gpio;
    uint bit;
    static char name[8];
    static const uint32_t gpios[] = {
        GPIOA, GPIOB, GPIOC, GPIOD, GPIOE, GPIOF
    };
    for (gpio = 0; gpio < ARRAY_SIZE(gpios); gpio++)
        if (gpios[gpio] == port)
            break;
    for (bit = 0; bit < 16; bit++)
        if (pin & BIT(bit))
            break;
    sprintf(name, "P%c%u", gpio + 'A', bit);
    return (name);
}

#ifdef STM32F1
static const char * const gpio_mode_short[] = {
    "A", "O1", "O2", "O5",      // AnalogI, Output {10, 2, 50} MHz
    "I", "OD1", "OD2", "OD5",   // Input, Output Open Drain
    "PUD", "AO1", "AO2", "AO5", // Input Pull Up/Down, AF Output
    "Rsv", "AD1", "AD2", "AD5", // Reserved, AF OpenDrain
};

static const char * const gpio_mode_long[] = {
    "Analog Input", "O10 Output 10MHz", "O2 Output 2MHz", "O5 Output 50MHz",
    "Input", "OD10 Open Drain 10MHz",
        "OD2 Open Drain 2MHz", "OD5 Open Drain 50MHz",
    "PUD", "AO10 AltFunc Output 10MHz",
        "AO2 AltFunc Output 2MHz", "AO5 AltFunc Output 50MHz",
    "Rsv", "AD1 AltFunc Open Drain 10MHz",
        "AD2 AltFunc Open Drain 2MHz", "AD5 AltFunc Open Drain 50MHz",
};
#endif

typedef struct {
    char    name[12];
    char    board_type;
    char    board_rev_min;
    char    board_rev_max;
    uint8_t port : 4;
    uint8_t pin  : 4;
} gpio_names_t;

#define BOARD_TYPE_ALL  0
#define BOARD_TYPE_KS32 1
#define BOARD_TYPE_KS16 2

#define GPIO_A 0
#define GPIO_B 1
#define GPIO_C 2
#define GPIO_D 3
#define GPIO_E 4

/*
 * GPIO names, by board type and board revision (inclusive range).
 * Kicksmash32 Rev 6 and earlier: PA0 was SOCKET_OE (no OE gate),
 * PB15 was FLASH_RB, and PB1 was FLASH_RP.
 */
static const gpio_names_t gpio_names[] = {
    { "FILTER_OE",   BOARD_TYPE_KS32,  7, 99, GPIO_A, 0 },  // After OE gate
    { "FILTER_OE",   BOARD_TYPE_KS16,  0, 99, GPIO_A, 0 },
    { "SOCKET_OE",   BOARD_TYPE_KS32,  0,  6, GPIO_A, 0 },  // Direct from Amiga
    { "SOCKET_D31",  BOARD_TYPE_KS32,  0, 99, GPIO_B, 12 },
    { "FLASH_A20",   BOARD_TYPE_KS16,  0, 99, GPIO_B, 12 }, // Bank, chip select
    { "A20",         BOARD_TYPE_KS16,  0, 99, GPIO_B, 12 },
    { "LED",         BOARD_TYPE_ALL,   0, 99, GPIO_B, 8 },
    { "KBRST",       BOARD_TYPE_ALL,   0, 99, GPIO_B, 4 },
    { "BOOT0",       BOARD_TYPE_ALL,   0, 99, GPIO_B, 5 },
    { "A0",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 0 },
    { "A1",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 1 },
    { "A2",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 2 },
    { "A3",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 3 },
    { "A4",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 4 },
    { "A5",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 5 },
    { "A6",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 6 },
    { "A7",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 7 },
    { "A8",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 8 },
    { "A9",          BOARD_TYPE_ALL,   0, 99, GPIO_C, 9 },
    { "A10",         BOARD_TYPE_ALL,   0, 99, GPIO_C, 10 },
    { "A11",         BOARD_TYPE_ALL,   0, 99, GPIO_C, 11 },
    { "A12",         BOARD_TYPE_ALL,   0, 99, GPIO_C, 12 },
    { "A13",         BOARD_TYPE_ALL,   0, 99, GPIO_C, 13 },
    { "A14",         BOARD_TYPE_ALL,   0, 99, GPIO_C, 14 },
    { "A15",         BOARD_TYPE_ALL,   0, 99, GPIO_C, 15 },
    { "A13B",        BOARD_TYPE_ALL,   0, 99, GPIO_A, 1 },
    { "A14B",        BOARD_TYPE_ALL,   0, 99, GPIO_A, 2 },
    { "A15B",        BOARD_TYPE_ALL,   0, 99, GPIO_A, 3 },
    { "A16",         BOARD_TYPE_ALL,   0, 99, GPIO_A, 4 },
    { "FLASH_A17",   BOARD_TYPE_KS32,  0, 99, GPIO_A, 5 },
    { "SOCKET_A17",  BOARD_TYPE_ALL,   0, 99, GPIO_A, 5 },
    { "A17",         BOARD_TYPE_ALL,   0, 99, GPIO_A, 5 },
    { "SOCKET_A18",  BOARD_TYPE_KS32,  0, 99, GPIO_A, 6 },
    { "SOCKET_A19",  BOARD_TYPE_KS32,  0, 99, GPIO_A, 7 },
    { "SOCKET_CE",   BOARD_TYPE_KS16,  0, 99, GPIO_A, 7 },  // Input to OE gate
    { "CE",          BOARD_TYPE_KS16,  0, 99, GPIO_A, 7 },
    { "D0",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 0 },
    { "D1",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 1 },
    { "D2",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 2 },
    { "D3",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 3 },
    { "D4",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 4 },
    { "D5",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 5 },
    { "D6",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 6 },
    { "D7",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 7 },
    { "D8",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 8 },
    { "D9",          BOARD_TYPE_ALL,   0, 99, GPIO_D, 9 },
    { "D10",         BOARD_TYPE_ALL,   0, 99, GPIO_D, 10 },
    { "D11",         BOARD_TYPE_ALL,   0, 99, GPIO_D, 11 },
    { "D12",         BOARD_TYPE_ALL,   0, 99, GPIO_D, 12 },
    { "D13",         BOARD_TYPE_ALL,   0, 99, GPIO_D, 13 },
    { "D14",         BOARD_TYPE_ALL,   0, 99, GPIO_D, 14 },
    { "D15",         BOARD_TYPE_ALL,   0, 99, GPIO_D, 15 },
    { "D16",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 0 },
    { "D17",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 1 },
    { "D18",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 2 },
    { "D19",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 3 },
    { "D20",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 4 },
    { "D21",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 5 },
    { "D22",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 6 },
    { "D23",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 7 },
    { "D24",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 8 },
    { "D25",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 9 },
    { "D26",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 10 },
    { "D27",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 11 },
    { "D28",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 12 },
    { "D29",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 13 },
    { "D30",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 14 },
    { "D31",         BOARD_TYPE_KS32,  0, 99, GPIO_E, 15 },
    { "KS16_DET1",   BOARD_TYPE_KS16,  0, 99, GPIO_E, 8 },  // 2.2k to KS16_DET2
    { "KS16_DET2",   BOARD_TYPE_KS16,  0, 99, GPIO_E, 14 },
    { "FLASH_A18",   BOARD_TYPE_ALL,   0, 99, GPIO_B, 10 },
    { "A18",         BOARD_TYPE_ALL,   0, 99, GPIO_B, 10 },
    { "FLASH_A19",   BOARD_TYPE_ALL,   0, 99, GPIO_B, 11 },
    { "A19",         BOARD_TYPE_ALL,   0, 99, GPIO_B, 11 },
    { "OEWE",        BOARD_TYPE_ALL,   0, 99, GPIO_B, 9 },
    { "FLASH_OEWE",  BOARD_TYPE_ALL,   0, 99, GPIO_B, 9 },
    { "FLASH_OE",    BOARD_TYPE_ALL,   0, 99, GPIO_B, 13 },
    { "OE",          BOARD_TYPE_ALL,   0, 99, GPIO_B, 13 },
    { "FLASH_WE",    BOARD_TYPE_ALL,   0, 99, GPIO_B, 14 },
    { "WE",          BOARD_TYPE_ALL,   0, 99, GPIO_B, 14 },
    { "FLASH_RP",    BOARD_TYPE_KS32,  0,  6, GPIO_B, 1 },
    { "RP",          BOARD_TYPE_KS32,  0,  6, GPIO_B, 1 },
    { "SOCKET_OE",   BOARD_TYPE_KS32,  7, 99, GPIO_B, 15 }, // Before OE gate
    { "SOCKET_OE",   BOARD_TYPE_KS16,  0, 99, GPIO_B, 15 },
    { "FLASH_RB",    BOARD_TYPE_KS32,  0,  6, GPIO_B, 15 },
    { "RB",          BOARD_TYPE_KS32,  0,  6, GPIO_B, 15 },
    { "SENSE_V5",    BOARD_TYPE_ALL,   0, 99, GPIO_B, 0 },
    { "USB_CC1",     BOARD_TYPE_ALL,   0, 99, GPIO_A, 8 },
    { "USB_V5",      BOARD_TYPE_ALL,   0, 99, GPIO_A, 9 },
    { "USB_CC2",     BOARD_TYPE_ALL,   0, 99, GPIO_A, 10 },
    { "USB_DM",      BOARD_TYPE_ALL,   0, 99, GPIO_A, 11 },
    { "USB_DP",      BOARD_TYPE_ALL,   0, 99, GPIO_A, 12 },
    { "CONS_TX",     BOARD_TYPE_ALL,   0, 99, GPIO_B, 6 },
    { "CONS_RX",     BOARD_TYPE_ALL,   0, 99, GPIO_B, 7 },
};

/*
 * gpio_name_applies
 * -----------------
 * Returns true if the specified GPIO name table entry applies to the
 * running board type and revision.
 */
static uint
gpio_name_applies(const gpio_names_t *gn)
{
    uint type = board_is_ks16 ? BOARD_TYPE_KS16 : BOARD_TYPE_KS32;

    if ((gn->board_type != BOARD_TYPE_ALL) && (gn->board_type != type))
        return (0);
    if ((config.board_rev < gn->board_rev_min) ||
        (config.board_rev > gn->board_rev_max))
        return (0);
    return (1);
}

/*
 * gpio_name_match
 * ---------------
 * Convert a text name for a GPIO to the actual port and pin used.
 * This function returns 0 on match and non-zero on failure to match.
 */
uint
gpio_name_match(const char **namep, uint16_t pins[NUM_GPIO_BANKS])
{
    const char *name = *namep;
    const char *ptr;
    uint cur;
    uint len;
    uint wildcard = 0;
    uint matched = 0;
    for (ptr = name; *ptr != ' '; ptr++) {
        if (((*ptr < '0') || ((*ptr > '9') && (*ptr < 'A')) ||
             (*ptr > 'z') || ((*ptr > 'Z') && (*ptr < 'a'))) &&
            (*ptr != '_')) {
            break;  // Not alphanumeric
        }
    }
    len = ptr - name;
    if (strncmp(name, "?", len) == 0) {
        printf("GPIO names\n ");
        for (cur = 0; cur < ARRAY_SIZE(gpio_names); cur++)
            if (gpio_name_applies(&gpio_names[cur]))
                printf(" %s", gpio_names[cur].name);
        printf("\n");
        return (1);
    }
    if (*ptr == '*') {
        ptr++;
        wildcard = 1;
    }

    for (cur = 0; cur < ARRAY_SIZE(gpio_names); cur++) {
        if (!gpio_name_applies(&gpio_names[cur]))
            continue;
        if ((strncasecmp(name, gpio_names[cur].name, len) == 0) &&
            (wildcard || (gpio_names[cur].name[len] == '\0'))) {
            uint port = gpio_names[cur].port;
            if (port >= NUM_GPIO_BANKS)
                return (1);
            pins[port] |= BIT(gpio_names[cur].pin);
            matched++;
        }
    }
    if (matched == 0)
        return (1);  // No match
    *namep = ptr;
    return (0);
}

static const char *
gpio_to_name(int port, int pin)
{
    uint cur;
    for (cur = 0; cur < ARRAY_SIZE(gpio_names); cur++) {
        if ((port == gpio_names[cur].port) && (pin == gpio_names[cur].pin) &&
            gpio_name_applies(&gpio_names[cur]))
            return (gpio_names[cur].name);
    }
    return (NULL);
}

/*
 * gpio_show
 * ---------
 * Display current values and input/output state of GPIOs.
 */
void
gpio_show(int whichport, int pins)
{
    int port;
    int pin;
    uint mode;
    uint print_all = (whichport < 0) && (pins == 0xffff);

    if (print_all) {
        if (board_is_ks16) {
            printf("Socket OE=PB15 CE=PA7 FILTER_OE=PA0 LED=PB8 KBRST=PB4\n"
                   "Socket A0-A15=PC0-PC15 A13-A17=PA1-PA5\n"
                   "Flash  D0-D15=PD0-PD15 A18-A20=PB10-PB12\n"
                   "Flash  OE=PB13 WE=PB14 OEWE=PB9 KS16_DET=PE8,PE14\n");
        } else if (config.board_rev <= 6) {
            printf("Socket OE=PA0 LED=PB8 KBRST=PB4\n"
                   "Socket A0-A15=PC0-PC15 A13-A19=PA1-PA7 D31=PB12\n"
                   "Flash  D0-D15=PD0-PD15 D16-D31=PE0-PE15\n"
                   "Flash  A18=PB10 RP=PB1 RB=PB15\n"
                   "Flash  A19=PB11 OE=PB13 WE=PB14 OEWE=PB9\n");
        } else {
            printf("Socket OE=PB15 FILTER_OE=PA0 LED=PB8 KBRST=PB4\n"
                   "Socket A0-A15=PC0-PC15 A13-A19=PA1-PA7 D31=PB12\n"
                   "Flash  D0-D15=PD0-PD15 D16-D31=PE0-PE15\n"
                   "Flash  A18=PB10 A19=PB11 OE=PB13 WE=PB14 OEWE=PB9\n");
        }
        printf("USB    V5=PA9 CC1=PA8 CC2=PA10 DM=PA11 DP=PA12\n");
        printf("\nMODE  ");
        for (pin = 15; pin >= 0; pin--)
            printf("%4d", pin);
        printf("\n");
    }

    for (port = 0; port < 5; port++) {
        uint32_t gpio = gpio_num_to_gpio(port);
        if ((whichport >= 0) && (port != whichport))
            continue;
        if (print_all)
            printf("GPIO%c ", 'A' + port);
        for (pin = 15; pin >= 0; pin--) {
            const char *mode_txt;
            if ((BIT(pin) & pins) == 0)
                continue;
            mode = gpio_getmode(gpio, pin);
#ifdef STM32F1
            if (print_all) {
                mode_txt = gpio_mode_short[mode];
                if (mode == GPIO_SETMODE_INPUT_PULLUPDOWN)
                    mode_txt = gpio_getv(gpio, pin) ? "PU" : "PD";
            } else {
                mode_txt = gpio_mode_long[mode];
                if (mode == GPIO_SETMODE_INPUT_PULLUPDOWN)
                    mode_txt = gpio_getv(gpio, pin) ? "Input PU" : "Input PD";
            }
#endif
            /* Pull-up or pull down depending on output register state */
            if (print_all) {
                printf("%4s", mode_txt);
            } else {
                const char *name;
                char mode_extra[8];
                uint pinstate = !!(gpio_get(gpio, BIT(pin)));
                mode_extra[0] = '\0';
                if ((gpio_getmode(gpio, pin) & 3) != 0) {
                    /* Output */
                    uint outval = !!gpio_getv(gpio, pin);
                    if (outval != pinstate)
                        sprintf(mode_extra, "=%d>", outval);
                }
                printf("P%c%d=%s (%s%d)",
                        'A' + port, pin, mode_txt, mode_extra, pinstate);
                name = gpio_to_name(port, pin);
                if (name != NULL)
                    printf(" %s", name);
                printf("\n");
            }
        }
        if (print_all)
            printf("\n");
    }

    if (!print_all)
        return;

    printf("\nState ");
    for (pin = 15; pin >= 0; pin--)
        printf("%4d", pin);
    printf("\n");

    for (port = 0; port < 5; port++) {
        uint32_t gpio = gpio_num_to_gpio(port);
        printf("GPIO%c ", 'A' + port);
        for (pin = 15; pin >= 0; pin--) {
            uint pinstate = !!(gpio_get(gpio, BIT(pin)));
            if ((gpio_getmode(gpio, pin) & 3) != 0) {
                /* Not in an input mode */
                uint outval = !!gpio_getv(gpio, pin);
                if (outval != pinstate) {
                    printf(" %d>%d", outval, pinstate);
                    continue;
                }
            }
            printf("%4d", pinstate);
        }
        printf("\n");
    }
}

/*
 * gpio_assign
 * -----------
 * Assign a GPIO input/output state or output value according to the
 * user-specified string.
 */
void
gpio_assign(int whichport, int pins, const char *assign)
{
    uint mode;
    uint gpio;
    if (*assign == '?') {
        printf("Valid modes:");
        for (mode = 0; mode < ARRAY_SIZE(gpio_mode_short); mode++)
            printf(" %s", gpio_mode_short[mode]);
        printf(" 0 1 A I O PU PD\n");
        return;
    }
    gpio = gpio_num_to_gpio(whichport);
    for (mode = 0; mode < ARRAY_SIZE(gpio_mode_short); mode++) {
        if (strcasecmp(gpio_mode_short[mode], assign) == 0) {
            gpio_setmode(gpio, pins, mode);
            return;
        }
    }
    if (pins == 0xffff) {
        int pos = 0;
        uint value;
        if ((sscanf(assign, "%x%n", &value, &pos) == 1) && (pos > 2)) {
            /* At least two digits */
            GPIO_ODR(gpio) = value;
            return;
        }
    }
    switch (*assign) {
        case 'a':
        case 'A':
            if (assign[1] == '\0') {
                gpio_setmode(gpio, pins, GPIO_SETMODE_INPUT_ANALOG);
                return;
            }
            break;
        case 'i':
        case 'I':
            if (assign[1] == '\0') {
                gpio_setmode(gpio, pins, GPIO_SETMODE_INPUT);
                return;
            }
            break;
        case 'o':
        case 'O':
            if (assign[1] == '\0') {
                gpio_setmode(gpio, pins, GPIO_SETMODE_OUTPUT_PPULL_10);
                return;
            }
            break;
        case '0':
            if (assign[1] == '\0') {
                uint pin;
                gpio_setv(gpio, pins, 0);
change_to_output:
                for (pin = 0; pin < 16; pin++) {
                    if ((pins & BIT(pin)) == 0)
                        continue;
                    mode = gpio_getmode(gpio, pin);
                    if ((mode & 3) == 0) {
                        /* Currently an input mode -- default to 10MHz Output */
                        gpio_setmode(gpio, BIT(pin),
                                     GPIO_SETMODE_OUTPUT_PPULL_10);
                    }
                }
                return;
            }
            break;
        case '1':
            if (assign[1] == '\0') {
                gpio_setv(gpio, pins, 1);
                goto change_to_output;
            }
            break;
        case 'p':
        case 'P':
            if (assign[2] == '\0') {
                switch (assign[1]) {
                    case 'u':
                    case 'U':
                        gpio_setmode(gpio, pins, GPIO_SETMODE_INPUT_PULLUPDOWN);
                        gpio_setv(gpio, pins, 1);
                        return;
                    case 'd':
                    case 'D':
                        gpio_setmode(gpio, pins, GPIO_SETMODE_INPUT_PULLUPDOWN);
                        gpio_setv(gpio, pins, 0);
                        return;
                    default:
                        break;
                }
            }
            break;
        default:
            break;
    }

    printf("Invalid mode %s for GPIO\n", assign);
}

/*
 * gpio_init
 * ---------
 * Initialize most board GPIO states.
 */
void
gpio_init(void)
{
    rcc_periph_clock_enable(RCC_GPIOA);
    rcc_periph_clock_enable(RCC_GPIOB);
    rcc_periph_clock_enable(RCC_GPIOC);
    rcc_periph_clock_enable(RCC_GPIOD);
    rcc_periph_clock_enable(RCC_GPIOE);
    rcc_periph_clock_enable(RCC_AFIO);

    /*
     * Pin            Default State  Override state     Description
     * KBRST          INPUT, PD      OUTPUT 0           Amiga in reset
     * FLASH_RP       INPUT, PU
     * FLASH_RB       INPUT, PU
     * FLASH_WE       OUTPUT 1       0 if writing       Flash write enable
     * FLASH_OE       INPUT          0 if reading
     * FILTER_OE      INPUT, PU      x
     * SOCKET_A0-A19  INPUT          OUTPUT if !KBRST
     * FLASH_D0-D31   INPUT          OUTPUT if FILTER_OE & !FLASH_OE
     * USB_CC1-CC2    INPUT          OUTPUT if USB reset desired
     */

    /*
     * Weak pull-down on Amiga reset, used to detect if Amiga KBRST wire
     * is properly connected. Need another means to detect whether Amiga
     * is connected.
     */
    gpio_setv(KBRST_PORT, KBRST_PIN, 0);
    gpio_setmode(KBRST_PORT, KBRST_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    /*
     * RP high takes the devices out of reset
     * RB1 is busy status (0=Busy) for the low flash part (D0-D15)
     * RB2 is busy status (0=Busy) for the high flash part (D16-D31)
     */
    gpio_setv(FLASH_RP_PORT, FLASH_RP_PIN | FLASH_RB_PIN, 1);
    gpio_setmode(FLASH_RP_PORT, FLASH_RP_PIN | FLASH_RB_PIN,
                 GPIO_SETMODE_INPUT_PULLUPDOWN);

    /* Deassert flash WE# (write enable) */
    gpio_setv(FLASH_WE_PORT, FLASH_WE_PIN, 1);
    gpio_setmode(FLASH_WE_PORT, FLASH_WE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    /* Deassert flash OEWE (WE# follows socket OE#) */
    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, 0);
    gpio_setmode(FLASH_OEWE_PORT, FLASH_OEWE_PIN, GPIO_SETMODE_OUTPUT_PPULL_50);

    /* Amiga D31 is connected to allow sensing of 16-bit or 32-bit mode */
    gpio_setv(SOCKET_D31_PORT, SOCKET_D31_PIN, 1);
    gpio_setmode(SOCKET_D31_PORT, SOCKET_D31_PIN, GPIO_SETMODE_INPUT);

    /* Weakly pull up socket OE# (output enable) */
    gpio_setv(FILTER_OE_PORT, FILTER_OE_PIN, 1);
    gpio_setmode(FILTER_OE_PORT, FILTER_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    /* Weakly pull up flash OE# (output enable) */
    gpio_setv(FLASH_OE_PORT, FLASH_OE_PIN, 1);
    gpio_setmode(FLASH_OE_PORT, FLASH_OE_PIN, GPIO_SETMODE_INPUT_PULLUPDOWN);

    /* Give flash A18 and A19 weak pull down */
    gpio_setv(FLASH_A18_PORT, FLASH_A18_PIN | FLASH_A19_PIN, 0);
    gpio_setmode(FLASH_A18_PORT, FLASH_A18_PIN | FLASH_A19_PIN,
                 GPIO_SETMODE_INPUT_PULLUPDOWN);

    /* Give D0-D31 weak pull down */
    gpio_setv(FLASH_D0_PORT,  0xffff, 0);
    gpio_setv(FLASH_D16_PORT, 0xffff, 0);
    gpio_setmode(FLASH_D0_PORT,  0xffff, GPIO_SETMODE_INPUT_PULLUPDOWN);
    gpio_setmode(FLASH_D16_PORT, 0xffff, GPIO_SETMODE_INPUT_PULLUPDOWN);

    rcc_periph_clock_enable(RCC_AFIO);
    AFIO_MAPR |= AFIO_MAPR_SWJ_CFG_FULL_SWJ_NO_JNTRST;
    ee_disable();
}
