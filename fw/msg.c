/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2024.
 *
 * ---------------------------------------------------------------------
 *
 * Amiga message interface.
 */
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "board.h"
#include "main.h"
#include "printf.h"
#include "uart.h"
#include "irq.h"
#include "clock.h"
#include "config.h"
#include "crc32.h"
#include "kbrst.h"
#include "main.h"
#include "msg.h"
#include "m29f160xt.h"
#include "timer.h"
#include "utils.h"
#include "gpio.h"
#include "usb.h"
#include "version.h"
#include "pin_tests.h"
#include <libopencm3/stm32/dma.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/timer.h>
#include <libopencm3/cm3/nvic.h>

#define SWAP16(x)   __builtin_bswap16(x)
#define SWAP32(x)   __builtin_bswap32(x)
#define SWAP64(x)   __builtin_bswap64(x)

#define FW_READ_MAX 2048  // Maximum bytes per KS_CMD_FW_READ

#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)

/* Flags to ks_reply() */
#define KS_REPLY_RAW    BIT(0)  // Don't emit header or CRC (raw data)
#define KS_REPLY_WE     BIT(1)  // Set up WE to trigger when host drives OE
#define KS_REPLY_WE_RAW (KS_REPLY_RAW | KS_REPLY_WE)

#undef CAPTURE_DMA_SWAP
#ifdef CAPTURE_DMA_SWAP
#define LOG_DMA_CONTROLLER DMA1
#define LOG_DMA_CHANNEL    DMA_CHANNEL5
#define LOG_DMA_NVIC_IRQ   NVIC_TIM2_IRQ
#define LOG_DMA_TIMER      TIM2
#else
#define LOG_DMA_CONTROLLER DMA2
#define LOG_DMA_CHANNEL    DMA_CHANNEL5
#define LOG_DMA_NVIC_IRQ   NVIC_TIM5_IRQ
#define LOG_DMA_TIMER      TIM5
#endif

#define CAPTURE_SW       0
#define CAPTURE_ADDR     1
#define CAPTURE_DATA_LO  2
#define CAPTURE_DATA_HI  3

/* Inline speed-critical functions */
#define dma_get_number_of_data(dma, channel)        DMA_CNDTR(dma, channel)
#define dma_enable_channel(dma, channel) \
                DMA_CCR(dma, channel) |= DMA_CCR_EN
#define dma_disable_channel(dma, channel) \
                DMA_CCR(dma, channel) &= ~DMA_CCR_EN
#define dma_set_peripheral_address(dma, channel, address) \
                DMA_CPAR(dma, channel) = (uint32_t) address
#define dma_set_memory_address(dma, channel, address) \
                DMA_CMAR(dma, channel) = (uint32_t) address
#define dma_set_read_from_memory(dma, channel) \
                DMA_CCR(dma, channel) |= DMA_CCR_DIR
#define dma_set_number_of_data(dma, channel, number) \
                DMA_CNDTR(dma, channel) = number
#define dma_set_peripheral_size(dma, channel, size) \
                DMA_CCR(dma, channel) = (DMA_CCR(dma, channel) & \
                                         ~DMA_CCR_PSIZE_MASK) | size
#define dma_set_memory_size(dma, channel, size) \
                DMA_CCR(dma, channel) = (DMA_CCR(dma, channel) & \
                                         ~DMA_CCR_MSIZE_MASK) | size
#define timer_enable_irq(timer, irq)          TIM_DIER(timer) |= (irq)
#define timer_disable_irq(timer, irq)         TIM_DIER(timer) &= ~(irq)
#define timer_set_dma_on_compare_event(timer) TIM_CR2(timer) &= ~TIM_CR2_CCDS
#define timer_set_ti1_ch1(timer)              TIM_CR2(timer) &= ~TIM_CR2_TI1S
#define nvic_enable_irq(irqn)   NVIC_ISER(irqn / 32) = (1 << (irqn % 32))
#define nvic_disable_irq(irqn)  NVIC_ICER(irqn / 32) = (1 << (irqn % 32))

/* Linker script symbol: value is the firmware image size in flash */
extern uint8_t _fw_size;

extern uint8_t usb_serial_str[32];

static const uint16_t sm_magic[] = { 0x0204, 0x1017, 0x0119, 0x0117 };
static const uint8_t *sm_magic_b = (uint8_t *) sm_magic;
// static const uint16_t reset_magic_32[] = { 0x0000, 0x0001, 0x0034, 0x0035 };
// static const uint16_t reset_magic_16[] = { 0x0002, 0x0003, 0x0068, 0x0069 };

static const uint32_t testpatt_reply[] = {
    0x54534554, 0x54544150, 0x53202d20, 0x54524154,
    0xaaaa5555, 0xcccc3333, 0xeeee1111, 0x66669999,
    0x00020001, 0x00080004, 0x00200010, 0x00800040,
    0x02000100, 0x08000400, 0x20001000, 0x80004000,
    0xfffdfffe, 0xfff7fffb, 0xffdfffef, 0xff7fffbf,
    0xfdfffeff, 0xf7fffbff, 0xdfffefff, 0x7fffbfff,
    0x54534554, 0x54544150, 0x444e4520, 0x68646320,
};

#define REBOOT_MAGIC_NUM 8
static const uint16_t reboot_magic_32[] =
        { 0x0004, 0x0003, 0x0003, 0x0002, 0x0002, 0x0001, 0x0001, 0x0000 };
static const uint16_t reboot_magic_16[] =
        { 0x0007, 0x0006, 0x0005, 0x0004, 0x0003, 0x0002, 0x0001, 0x0000 };
static const uint16_t *reboot_magic;
static uint16_t reboot_magic_end;

static uint64_t ks_timeout_timer = 0;  // timer too frequent complaint message
static uint     ks_timeout_count = 0;  // count of complaint messages

static uint     consumer_spin;
static uint8_t  capture_mode = CAPTURE_ADDR;
static uint8_t  msg_lock;       // Bits !USB 0=atou 1=utoa, !Amiga 2=atou 3=utoa
static uint     consumer_wrap;
static uint     consumer_wrap_last_poll;
static uint     rx_consumer = 0;
uint64_t        amiga_time = 0;           // Seconds and microseconds
static uint64_t expire_update_amiga_app;  // Expiration time for last Amiga app
static uint64_t expire_update_usb_app;    // Expiration time for last USB app
static uint16_t state_amiga_app;          // Amiga app state
static uint16_t state_usb_app;            // USB app state

/* Message interface through Kicksmash between Amiga and USB host */
static uint     prod_atou;      // Producer for Amiga -> USB buffer
static uint     cons_atou;      // Consumer for Amiga -> USB buffer
static uint     prod_utoa;      // Producer for USB buffer -> Amiga
static uint     cons_utoa;      // Consumer for USB buffer -> Amiga
static uint     messages_atou;  // Count of Amiga-to-USB messages
static uint     messages_utoa;  // Count of USB-to-Amiga messages
static uint     messages_amiga; // Messages sent by Amiga
static uint     messages_usb;   // Messages sent by USB Host
static uint     fail_crc_a;     // CRC message failures from Amiga
static uint     fail_crc_u;     // CRC message failures from USB Host
static uint     fail_cmd_a;     // Invalid command failures from Amiga
static uint     fail_cmd_u;     // Invalid command failures from USB Host

/* Buffers for DMA from/to GPIOs and Timer event generation registers */
#define ADDR_BUF_COUNT 1200
#define ALIGN  __attribute__((aligned(16)))
ALIGN volatile uint16_t buffer_rxa_lo[ADDR_BUF_COUNT];
ALIGN volatile uint16_t buffer_rxd[ADDR_BUF_COUNT];
ALIGN volatile uint16_t          buffer_txd_lo[ADDR_BUF_COUNT * 2];
ALIGN volatile uint16_t          buffer_txd_hi[ADDR_BUF_COUNT];

/* The message buffers must be a power-of-2 in size */
ALIGN uint8_t  msg_atou[0x1000];  // Amiga -> USB buffer
ALIGN uint8_t  msg_utoa[0x1000];  // USB -> Amiga buffer

/*
 * snoop_a16_mask
 * --------------
 * Returns the mask of PA4-PA7 bits which carry Amiga address lines A16 and
 * up. On Kicksmash32, these are A16-A19. On Kicksmash16, only PA4-PA5
 * (A16-A17) are address lines: PA6 is not connected and PA7 is SOCKET_CE.
 */
static uint
snoop_a16_mask(void)
{
    return (board_is_ks16 ? 0x0030 : 0x00f0);
}

#ifdef CAPTURE_GPIOS
ALIGN uint16_t buffer_a[ADDR_BUF_COUNT];
ALIGN uint16_t buffer_b[ADDR_BUF_COUNT];
ALIGN uint16_t buffer_c[ADDR_BUF_COUNT];
ALIGN uint16_t buffer_d[ADDR_BUF_COUNT];

static uint
gpio_watch(void)
{
    uint pos = 0;
    uint16_t gpioa;
    uint16_t gpiob;
    uint16_t gpioc;
    uint16_t gpiod;
    uint16_t l_gpioa = 0;
    uint16_t l_gpiob = 0;
    uint16_t l_gpioc = 0;
    uint16_t l_gpiod = 0;

    while (1) {
        gpioa = GPIO_IDR(GPIOA);  // PA0 + A13-A19
        gpiob = GPIO_IDR(GPIOB);  // WE=PB14 OEWE=PB9
        gpioc = GPIO_IDR(GPIOC);  // A0-A15
        gpiod = GPIO_IDR(GPIOD);  // D0-D15
        if ((gpioa != l_gpioa) ||
            (gpiob != l_gpiob) ||
            (gpioc != l_gpioc) ||
            (gpiod != l_gpiod)) {
            buffer_a[pos] = gpioa;
            buffer_b[pos] = gpiob;
            buffer_c[pos] = gpioc;
            buffer_d[pos] = gpiod;
            if (pos++ > 400)
                break;
            l_gpioa = gpioa;
            l_gpiob = gpiob;
            l_gpioc = gpioc;
            l_gpiod = gpiod;
        }
    }
    return (pos);
}

static void
gpio_showbuf(uint count)
{
    uint     pos;
    uint     a16mask = snoop_a16_mask();
    uint16_t last_a = 0;
    uint16_t last_b = 0;
    uint16_t last_c = 0;
    uint16_t last_d = 0;
    uint16_t diff;

    last_a = ~buffer_a[0];
    last_b = ~buffer_b[0];
    last_c = ~buffer_c[0];
    last_d = ~buffer_d[0];
    for (pos = 0; pos < count; pos++) {
        uint printed_a = 0;
        uint16_t a = buffer_a[pos];
        uint16_t b = buffer_b[pos];
        uint16_t c = buffer_c[pos];
        uint16_t d = buffer_d[pos];
        printf(" %04x %04x %04x %04x", a, b, c, d);
        if (a != last_a) {
            diff = a ^ last_a;
            if (diff & FILTER_OE_PIN)
                printf(" S_OE=%u", !!(a & FILTER_OE_PIN));
            if (diff & a16mask) {
                /* A16-A19 (A16-A17 on Kicksmash16) */
                printf(" A=%05x", c | ((a & a16mask) << (16 - 4)));
                printed_a++;
            }
        }
        if (b != last_b) {
            diff = b ^ last_b;
            if (diff & FLASH_OE_PIN)
                printf(" F_OE=%u", !!(b & FLASH_OE_PIN));
            if (diff & FLASH_WE_PIN)
                printf(" WE=%u", !!(b & FLASH_WE_PIN));
            if (diff & FLASH_OEWE_PIN)
                printf(" OEWE=%u", !!(b & FLASH_OEWE_PIN));
        }
        if (c != last_c) {
            if (!printed_a)
                printf(" A=%05x", c | ((a & a16mask) << (16 - 4)));
        }
        if (d != last_d) {
            diff = d ^ last_d;
            printf(" D=%x", d);
        }
        printf("\n");
        last_a = buffer_a[pos];
        last_b = buffer_b[pos];
        last_c = buffer_c[pos];
        last_d = buffer_d[pos];
    }
}
#endif

/*
 * The Amiga-to-USB (atou) and USB-to-Amiga buffers are used to store data
 * which is to be moved between the Amiga and a USB host.
 *
 * Note that data is stored in byte-swapped order (B1 B0 B4 B3 B6 B5...).
 * This is done to help reduce latency in response to Amiga requests for
 * I/O, which are very timing-sensitive. The STM32 DMA hardware delivers
 * data to/from the GPIO ports in a byte-swapped manner.
 *
 * Compute buffer space available   Compute buffer space in use
 * (S-2)-(P-C)&(S-1)                (P-C)&(S-1)
 * 5 ops                            3 ops
 *
 * Producer / consumer scenarios
 *  _ _ _ _ _ _ _ _    _ _ _ _ _ _ _ _    _ _ _ _ _ _ _ _
 * |#|_|_|#|#|#|#|#|  |_|#|#|_|_|_|_|_|  |_|_|_|_|_|_|_|_|
 *    P   C              C   P              C
 *    r   o              o   r              o
 *    o   n              n   o              P
 *    d   s              s   d              R
 *    =   =              =   =              =
 *    1   3              1   3              1
 *
 * (1-3)&7            (3-1)&7            (1-1)&7
 * (0xfe&7)=6 in use  2&7=2 in use       0&7=0 in use
 * 1 available        5 available        7 available
 *
 * First scenario P-C will result in a negative, which is then masked
 * against the total_size - 1. That will yield a positive which is the
 * number of elements in use.
 */
#define SPACE_INUSE_ATOU ((prod_atou - cons_atou) & (sizeof (msg_atou) - 1))
#define SPACE_INUSE_UTOA ((prod_utoa - cons_utoa) & (sizeof (msg_utoa) - 1))
#define SPACE_AVAIL_ATOU (sizeof (msg_atou) - 4 - SPACE_INUSE_ATOU)
#define SPACE_AVAIL_UTOA (sizeof (msg_utoa) - 4 - SPACE_INUSE_UTOA)

/*
 * atou_add() and utoa_add() are called both from the Amiga message
 * interrupt and from the main loop (USB messages, including KS_MSG_ALTBUF
 * sends). Interrupts are masked so that an Amiga message can't be added
 * to the same buffer while a USB message is partly added.
 */
static uint
atou_add(uint len, void *ptr)
{
    uint xlen;
    uint8_t *sptr = ptr;
    uint32_t irq_mask;

    len = (len + 1) & ~1;  // Round up to 16-bit alignment
    irq_mask = cm_mask_interrupts(1);
    if (len > SPACE_AVAIL_ATOU) {
        /*
         * Should never get this failure on Amiga message side, as the
         * caller first checks for sufficient space.
         */
        cm_mask_interrupts(irq_mask);
        return (1);
    }
    xlen = sizeof (msg_atou) - prod_atou;
    if (len <= xlen) {
        memcpy(msg_atou + prod_atou, sptr, len);
    } else {
        memcpy(msg_atou + prod_atou, sptr, xlen);
        memcpy(msg_atou, sptr + xlen, len - xlen);
    }
    prod_atou = (prod_atou + len) & (sizeof (msg_atou) - 1);
    messages_atou++;
    cm_mask_interrupts(irq_mask);
    return (0);
}

static uint
utoa_add(uint len, void *ptr)
{
    uint xlen;
    uint8_t *sptr = ptr;
    uint32_t irq_mask;

    len = (len + 1) & ~1;  // Round up to 16-bit alignment
    irq_mask = cm_mask_interrupts(1);
    if (len > SPACE_AVAIL_UTOA) {
        cm_mask_interrupts(irq_mask);
        return (1);
    }
    xlen = sizeof (msg_utoa) - prod_utoa;
    if (len <= xlen) {
        memcpy(msg_utoa + prod_utoa, sptr, len);
    } else {
        memcpy(msg_utoa + prod_utoa, sptr, xlen);
        memcpy(msg_utoa, sptr + xlen, len - xlen);
    }
    __asm__ volatile("dmb");
    prod_utoa = (prod_utoa + len) & (sizeof (msg_utoa) - 1);
    messages_utoa++;
    cm_mask_interrupts(irq_mask);
    return (0);
}

/*
 * next_msg_len
 * ------------
 * Returns the length of the next message in the specified circular
 * buffer, or 0 if there is none. If the buffer holds no valid message,
 * its consumer is advanced to the producer to discard the contents.
 *
 * Interrupts are masked while the buffer is checked and discarded, so
 * that a message added by the Amiga message interrupt between the check
 * and the discard is not lost. This function may be called from either
 * the main loop or the Amiga message interrupt.
 */
static uint16_t
next_msg_len(const uint8_t *buf, uint bufsize, volatile uint *prod,
             uint *cons)
{
    uint     len = 0;
    uint     pos;
    uint     count = ARRAY_SIZE(sm_magic);  // No bad magic reported
    uint16_t magic = 0;
    uint32_t irq_mask = cm_mask_interrupts(1);

    if (((*prod - *cons) & (bufsize - 1)) < KS_HDR_AND_CRC_LEN) {
        /* Invalid */
        *cons = *prod;
        goto next_msg_len_end;
    }

    /* Check magic */
    for (pos = *cons, count = 0; count < ARRAY_SIZE(sm_magic); count++) {
        magic = *(const uint16_t *) (buf + pos);
        if (magic != sm_magic[count]) {
            *cons = *prod;
            break;
        }
        pos = (pos + 2) & (bufsize - 1);
    }
    if (count == ARRAY_SIZE(sm_magic)) {
        len = *(const uint16_t *) (buf + pos);
        len = ((len + 3) & ~3) + KS_HDR_AND_CRC_LEN;  // Round up
    }

next_msg_len_end:
    cm_mask_interrupts(irq_mask);
    if ((len == 0) && (count < ARRAY_SIZE(sm_magic)))
        printf("Bad msg %u %04x != %04x\n", count, magic, sm_magic[count]);
    return (len);
}

static uint16_t
atou_next_msg_len(void)
{
    return (next_msg_len(msg_atou, sizeof (msg_atou), &prod_atou, &cons_atou));
}

static uint16_t
utoa_next_msg_len(void)
{
    return (next_msg_len(msg_utoa, sizeof (msg_utoa), &prod_utoa, &cons_utoa));
}

/*
 * oe_input
 * --------
 * Return the current value of the FILTER_OE pin (either 0 or non-zero).
 */
static uint
oe_input(void)
{
    return (GPIO_IDR(FILTER_OE_PORT) & FILTER_OE_PIN);
}

/*
 * oewe_output
 * -----------
 * Drives the OEWE (flash write enable on output enable) pin with the
 * specified value. If this pin is high, when the host drives OE# low,
 * it will result in WE# being driven low.
 */
static void
oewe_output(uint value)
{
    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, value);
}

/*
 * we_enable
 * ---------
 * Enables or disables WE# pin output
 */
static void
we_enable(uint value)
{
    gpio_setmode(FLASH_WE_PORT, FLASH_WE_PIN,
                 (value != 0) ? GPIO_SETMODE_OUTPUT_PPULL_50 :
                                GPIO_SETMODE_INPUT_PULLUPDOWN);
}

/*
 * flash_oe_input
 * --------------
 * Return the current value of the FLASH_OE pin (either 0 or non-zero).
 */
static uint
flash_oe_input(void)
{
    return (GPIO_IDR(FLASH_OE_PORT) & FLASH_OE_PIN);
}

/*
 * address_input
 * -------------
 * Returns the current value present on the address pins. The caller
 * provides the A16 and up mask from snoop_a16_mask().
 */
static uint32_t
address_input(uint a16mask)
{
    uint32_t addr = GPIO_IDR(SOCKET_A0_PORT);
    addr |= ((GPIO_IDR(SOCKET_A16_PORT) & a16mask) << (16 - 4));
    return (addr);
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

static void
config_dma(uint32_t dma, uint32_t channel, uint to_periph, uint mode,
           volatile void *dst, volatile void *src, uint32_t wraplen)
{
    dma_disable_channel(dma, channel);
    dma_channel_reset(dma, channel);
    dma_set_peripheral_address(dma, channel, (uintptr_t)dst);
    dma_set_memory_address(dma, channel, (uintptr_t)src);
    if (to_periph)
        dma_set_read_from_memory(dma, channel);
    else
        dma_set_read_from_peripheral(dma, channel);
    dma_set_number_of_data(dma, channel, wraplen);
    dma_disable_peripheral_increment_mode(dma, channel);
    dma_enable_memory_increment_mode(dma, channel);
    switch (mode) {
        case 8:
            dma_set_peripheral_size(dma, channel, DMA_CCR_PSIZE_8BIT);
            dma_set_memory_size(dma, channel, DMA_CCR_MSIZE_8BIT);
            break;
        case 16:
            dma_set_peripheral_size(dma, channel, DMA_CCR_PSIZE_16BIT);
            dma_set_memory_size(dma, channel, DMA_CCR_MSIZE_16BIT);
            break;
        default: // 32
            dma_set_peripheral_size(dma, channel, DMA_CCR_PSIZE_32BIT);
            dma_set_memory_size(dma, channel, DMA_CCR_MSIZE_32BIT);
            break;
    }
    dma_enable_circular_mode(dma, channel);
    dma_set_priority(dma, channel, DMA_CCR_PL_VERY_HIGH);

    dma_enable_channel(dma, channel);
}

static void
config_tim5_ch1_dma(bool verbose)
{
    if (verbose) {
        memset((void *) buffer_rxa_lo, 0, sizeof (buffer_rxa_lo));
//      printf("Addr lo capture %08x (t5c1) 16-bit\n",
//             (uintptr_t) buffer_rxa_lo);
    }

#ifdef CAPTURE_DMA_SWAP
    /* DMA from address GPIOs A16-A31 to memory */
    config_dma(DMA2, DMA_CHANNEL5, 0, 16,
               &GPIO_IDR(SOCKET_A16_PORT),
               buffer_rxd, ADDR_BUF_COUNT);
#else
#undef DMA_DEBUG
#ifdef DMA_DEBUG
    /* DMA from local variable to GPIO B, alternating PB5 low and high */
    static uint16_t values[2] = { BIT(5), 0 };
    config_dma(DMA2, DMA_CHANNEL5, 1, 16, &GPIO_ODR(BOOT0_PORT), values, 2);
#else
    /* DMA from address GPIOs A0-A15 to memory */
    config_dma(DMA2, DMA_CHANNEL5, 0, 16,
               &GPIO_IDR(SOCKET_A0_PORT),
               buffer_rxa_lo, ADDR_BUF_COUNT);
#endif
#endif

    /* Set up TIM5 CH1 to trigger DMA based on external PA0 pin */
    timer_disable_oc_output(TIM5, TIM_OC1);

#ifdef CAPTURE_DMA_SWAP
    /* Enable capture compare CC1 DMA */
    timer_enable_irq(TIM5, TIM_DIER_CC1DE);
#else
    /* Enable capture compare CC1 DMA and interrupt */
    timer_enable_irq(TIM5, TIM_DIER_CC1DE | TIM_DIER_CC1IE);
#endif

    timer_set_ti1_ch1(TIM5);               // Capture input from channel 1 only

    timer_set_oc_polarity_low(TIM5, TIM_OC1);
    timer_set_oc_value(TIM5, TIM_OC1, 0);

    /* Select the Input and set the filter off */
    TIM5_CCMR1 &= ~(TIM_CCMR1_CC1S_MASK | TIM_CCMR1_IC1F_MASK);
    TIM5_CCMR1 |= TIM_CCMR1_CC1S_IN_TI1 | TIM_CCMR1_IC1F_OFF;

    TIM5_SMCR = TIM_SMCR_ECE;       // external clock mode 2 (ETR input)

    /*
     * TIM5
     * PA0  TIM5_CH1      Filter    Polarity   Trigger  Clock
     *      CC1S_IN_TI1   IC1F_OFF  CCER_CC1P  TI1FP1   ECE
     *                    None      High       TI1      ETR(2)
     *
     * TIM2
     * PA0  TIM2_CH1_ETR  Filter    Polarity   Trigger  Clock
     *      CC1S_IN_TI1   IC1F_OFF  !CCER_CC1P          ECE
     *                    None      Low                 ETR(2)
     *
     * TIM3
     *                            ITR1|ITR2    ECM1
     *
     * Ext clock mode 1 = external input pin (TIx)
     * Ext clock mode 2 = external trigger input (ETR)
     */
}

static void
config_tim2_ch1_dma(bool verbose)
{
    volatile void *src;

    if (verbose) {
        memset((void *) buffer_rxd, 0, sizeof (buffer_rxd));
//      printf("Addr hi capture %08x (t2c1) 16-bit\n",
//             (uintptr_t) buffer_rxd);
    }

    timer_disable_oc_output(TIM2, TIM_OC1);

    /* Word-wide DMA from data GPIOs D0-D15 to memory */
    switch (capture_mode) {
        default:
#ifdef CAPTURE_DMA_SWAP
        case CAPTURE_ADDR:
            src = &GPIO_IDR(SOCKET_A0_PORT);
            break;
#else
        case CAPTURE_ADDR:
            src = &GPIO_IDR(SOCKET_A16_PORT);
            break;
#endif
        case CAPTURE_DATA_LO:
            src = &GPIO_IDR(FLASH_D0_PORT);
            break;
        case CAPTURE_DATA_HI:
            src = &GPIO_IDR(FLASH_D16_PORT);
            break;
    }
#ifdef CAPTURE_DMA_SWAP
    config_dma(DMA1, DMA_CHANNEL5, 0, 16, src, buffer_rxa_lo, ADDR_BUF_COUNT);
#else
    config_dma(DMA1, DMA_CHANNEL5, 0, 16, src, buffer_rxd, ADDR_BUF_COUNT);
#endif

    timer_set_ti1_ch1(TIM2);        // Capture input from channel 1 only

    if (capture_mode == CAPTURE_ADDR)
        timer_set_oc_polarity_low(TIM2, TIM_OC1);
    else
        timer_set_oc_polarity_high(TIM2, TIM_OC1);

    /* Select the Input and set the filter off */
    TIM2_CCMR1 &= ~(TIM_CCMR1_CC1S_MASK | TIM_CCMR1_IC1F_MASK);
    TIM2_CCMR1 |= TIM_CCMR1_CC1S_IN_TI1 | TIM_CCMR1_IC1F_OFF;

    TIM2_SMCR = // TIM_SMCR_ETP      | // falling edge detection
                TIM_SMCR_ECE      | // external clock mode 2 (ETR input)
                TIM_SMCR_ETPS_OFF | // no prescaler
                TIM_SMCR_ETF_OFF;   // no filter
    TIM2_DIER = 0;
#ifdef CAPTURE_DMA_SWAP
    /* Enable capture compare CC1 DMA and interrupt */
    timer_enable_irq(TIM2, TIM_DIER_CC1DE | TIM_DIER_CC1IE);
#else
    /* Enable capture compare CC1 DMA */
    timer_enable_irq(TIM2, TIM_DIER_CC1DE);
#endif

    timer_set_dma_on_compare_event(TIM2);  // DMA on CCx event occurs
#define DISABLE_TIM2_DMA
#ifdef DISABLE_TIM2_DMA
    dma_disable_channel(DMA1, DMA_CHANNEL5);
#endif
}

static void
configure_oe_capture_rx(bool verbose)
{
    consumer_wrap = 0;
    rx_consumer = 0;
    config_tim2_ch1_dma(verbose);
    config_tim5_ch1_dma(verbose);

    /*
     * Not enough memory bandwidth on at least one CPU I have to have both
     * DMAs active and STM32 keep up with the Amiga. That particular STM32
     * does not have DFU, so it might be a remarked STM32F103 or something
     * else.
     */
#ifdef DISABLE_TIM2_DMA
    dma_disable_channel(DMA1, DMA_CHANNEL5);  // TIM2
#endif
    TIM_CCER(LOG_DMA_TIMER) |= TIM_CCER_CC1E;  // timer_enable_oc_output()
}

/*
 * ks_reply
 * --------
 * This function sends a reply message to the Amiga host operating system.
 * It will disable flash output and drive data lines directly from the STM32.
 * This routine is called from interrupt context.
 *
 * flags  - message send flags
 *          0               - normal message; encapsulate with header + CRC
 *          KS_REPLY_RAW    - do not encapsulate the message with header + CRC
 *          KS_REPLY_WR     - enable flash write latch during transfer
 *          KS_REPLY_WR_RAW - do not encapsulate and enable flash write latch
 * status - reply status, stored in the cmd field of the message header.
 * rlen1  - Length of the reply message (first part).
 *          This length may be zero if the reply is just status.
 * rbuf1  - Reply message buffer (first part).
 * rlen2  - Length of the second part of the reply message (optional).
 * rbuf2  - Second part of the reply message buffer (optional).
 */
static void
ks_reply(uint flags, uint status, uint rlen1, const void *rbuf1,
         uint rlen2, const void *rbuf2)
{
    uint      count;
    uint      pos = 0;
    uint      dma_left;
    uint      dma_last;
    uint16_t  rlen = rlen1 + rlen2;
    const char *timeout_msg = NULL;

    /*
     * Configure DMA hardware to drive data pins from RAM when OE goes high
     *
     * In 32-bit mode, we need to copy the 16-bit high word of each 32-bit
     * long to a buffer and then DMA that to the D16-D31 output data register.
     * The D0-D15 values can be DMA as 32-bit values from the source buffer,
     * as the output data register does nothing with writes to the upper
     * 16 bits.
     *
     * In 16-bit mode, we just need to do 16-bit DMA from the source
     * data to the D0-D15 data register.
     */

    /* Stop timer DMA triggers */
    TIM_CCER(TIM2) = 0;  // Disable everything
    TIM_CCER(TIM5) = 0;

    if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
        /*
         * For 32-bit mode, separate low and high 16 bits as they are
         * driven out by separate DMA engines (TIM5 and TIM2).
         */
        uint32_t *rbp;
        uint32_t  val;
        uint      rlen1_odd = (rlen1 + 1) & 2;
        /*
         * Calculation for rlen alignment:
         *     (rlen1 & 3) == 0: EVEN (ends on 32-bit boundary)
         *     (rlen1 & 3) == 1: ODD
         *     (rlen1 & 3) == 2: ODD
         *     (rlen1 & 3) == 3: EVEN (ends on 32-bit boundary)
         */
        if (flags & KS_REPLY_RAW) {
            /* Raw message -- send without header or CRC */
            uint16_t *txl = (uint16_t *)buffer_txd_lo;
            uint16_t *txh = (uint16_t *)buffer_txd_hi;

            if (ee_mode == EE_MODE_32_SWAP) {
                txl = (uint16_t *)buffer_txd_hi;
                txh = (uint16_t *)buffer_txd_lo;
            }

            /* Copy first chunk */
            rbp = (uint32_t *) rbuf1;
            rlen1 = (rlen1 + 3) / 4;
            for (count = rlen1; count != 0; count--) {
                val = *(rbp++);
                *(txh++) = (uint16_t) val;
                *(txl++) = val >> 16;
            }
            if (rlen2 != 0) {
                uint32_t *rbp2 = (uint32_t *) rbuf2;
                uint      rlen2_odd = (rlen2 + 1) & 2;

                rlen2 = (rlen2 + 3) / 4;

                if (rlen1_odd == 0) {
                    /* First chunk was even multiple of 4 bytes */
                    for (count = rlen2; count != 0; count--) {
                        val = *(rbp2++);
                        *(txh++) = (uint16_t) val;
                        *(txl++) = val >> 16;
                    }
                } else {
                    /* First chunk was not even multiple of 4 bytes */
                    txl--;   // Fixup first chunk overrun

                    for (count = rlen2; count != 0; count--) {
                        val = *(rbp2++);
                        *(txl++) = (uint16_t) val;
                        *(txh++) = val >> 16;
                    }
                    if (rlen2_odd)
                        txh--;          // Odd first + odd second = even
                }
            }
            pos = (rlen + 3) / 4;
        } else {
            /* Encapsulate reply data in header + CRC */
            uint16_t *txl = (uint16_t *)buffer_txd_lo;
            uint16_t *txh = (uint16_t *)buffer_txd_hi;
            uint32_t crc;
            for (count = 0; count < ARRAY_SIZE(sm_magic); ) {
                *(txh++) = sm_magic[count++];
                *(txl++) = sm_magic[count++];
            }
            *(txh++) = rlen;
            *(txl++) = status;
            rbp = (uint32_t *) rbuf1;
            crc = crc32r(0, &rlen, 2);
            crc = crc32r(crc, &status, 2);
            crc = crc32(crc, rbuf1, rlen1);

            if ((rlen2 != 0) && (rlen1 & 1)) {
                /*
                 * The first chunk ends in the middle of a 16-bit word,
                 * so the second chunk is not aligned. Copy one byte at
                 * a time (this is rare: wrapped console output).
                 */
                const uint8_t *src1 = rbuf1;
                const uint8_t *src2 = rbuf2;
                uint8_t        b[4];
                uint           bpos;

                crc = crc32(crc, rbuf2, rlen2);
                for (count = 0; count < rlen; count += 4) {
                    for (bpos = 0; bpos < 4; bpos++) {
                        uint i = count + bpos;
                        b[bpos] = (i < rlen1) ? src1[i] :
                                  (i < rlen)  ? src2[i - rlen1] : 0;
                    }
                    *(txh++) = (b[0] << 8) | b[1];
                    *(txl++) = (b[2] << 8) | b[3];
                }
                goto encap_add_crc;
            }

            for (count = (rlen1 + 3) / 4; count > 0; count--) {
                val = *(rbp++);
                *(txh++) = (val << 8)  | ((val >> 8) & 0x00ff);
                *(txl++) = (val >> 24) | ((val >> 8) & 0xff00);
            }
            if (rlen2 != 0) {
                uint rlen2_odd = (rlen2 + 1) & 2;

                crc = crc32(crc, rbuf2, rlen2);
                rbp = (uint32_t *) rbuf2;
                if (rlen1_odd == 0) {
                    /* First chunk was even multiple of 4 bytes */
                    for (count = (rlen2 + 3) / 4; count > 0; count--) {
                        val = *(rbp++);
                        *(txh++) = (val << 8)  | ((val >> 8) & 0x00ff);
                        *(txl++) = (val >> 24) | ((val >> 8) & 0xff00);
                    }
                } else {
                    /* First chunk was not even multiple of 4 bytes */
                    txl--;   // Fixup first chunk overrun

                    for (count = (rlen2 + 3) / 4; count > 0; count--) {
                        val = *(rbp++);
                        *(txl++) = (val << 8)  | ((val >> 8) & 0x00ff);
                        *(txh++) = (val >> 24) | ((val >> 8) & 0xff00);
                    }
                    if (rlen2_odd) {
                        txh--;              // Odd first + odd second = even
                    } else {
                        *(txl++) = 0xaaaa;  // Align for CRC
                    }
                }
            } else if (rlen1_odd) {
                txl[-1] = 0xbbbb;  // Alignment data (DEBUG)
            }
encap_add_crc:
            *(txh++) = crc >> 16;
            *(txl++) = (uint16_t) crc;
            pos = (rlen + 3 + KS_HDR_AND_CRC_LEN) / 4;
        }

        /* TIM5 DMA drives low 16 bits */
        dma_disable_channel(DMA2, DMA_CHANNEL5);  // TIM5
        dma_set_peripheral_address(DMA2, DMA_CHANNEL5,
                                   (uintptr_t) &GPIO_ODR(FLASH_D0_PORT));
        dma_set_memory_address(DMA2, DMA_CHANNEL5, (uintptr_t)buffer_txd_lo);
        dma_set_read_from_memory(DMA2, DMA_CHANNEL5);
        dma_set_number_of_data(DMA2, DMA_CHANNEL5, pos + 1);
        dma_set_peripheral_size(DMA2, DMA_CHANNEL5, DMA_CCR_PSIZE_16BIT);
        dma_set_memory_size(DMA2, DMA_CHANNEL5, DMA_CCR_MSIZE_16BIT);
        DMA_CCR(DMA2, DMA_CHANNEL5) &= ~DMA_CCR_CIRC;
        dma_enable_channel(DMA2, DMA_CHANNEL5);

        /* TIM2 DMA drives high 16 bits */
        dma_disable_channel(DMA1, DMA_CHANNEL5);  // TIM2
        dma_set_peripheral_address(DMA1, DMA_CHANNEL5,
                                   (uintptr_t) &GPIO_ODR(FLASH_D16_PORT));
        dma_set_memory_address(DMA1, DMA_CHANNEL5, (uintptr_t)buffer_txd_hi);
        dma_set_read_from_memory(DMA1, DMA_CHANNEL5);
        dma_set_number_of_data(DMA1, DMA_CHANNEL5, pos + 1);
        dma_set_peripheral_size(DMA1, DMA_CHANNEL5, DMA_CCR_PSIZE_16BIT);
        dma_set_memory_size(DMA1, DMA_CHANNEL5, DMA_CCR_MSIZE_16BIT);
        DMA_CCR(DMA1, DMA_CHANNEL5) &= ~DMA_CCR_CIRC;
        dma_enable_channel(DMA1, DMA_CHANNEL5);
    } else {
        /* For 16-bit mode, a single DMA engine can be used */
        if (flags & KS_REPLY_RAW) {
            memcpy((void *)buffer_txd_lo, rbuf1, rlen1);
            if (rlen2 != 0) {
                memcpy(((uint8_t *)buffer_txd_lo) + rlen1, rbuf2, rlen2);
            }
            pos = (rlen + 1) / 2;
        } else {
            uint32_t crc;
            memcpy((void *)buffer_txd_lo, sm_magic, sizeof (sm_magic));
            pos = sizeof (sm_magic) / 2;
            buffer_txd_lo[pos++] = rlen;
            buffer_txd_lo[pos++] = status;
            crc = crc32r(0, &rlen, 2);
            crc = crc32r(crc, &status, 2);
            crc = crc32(crc, rbuf1, rlen1);
            crc = crc32(crc, rbuf2, rlen2);

            /* Copy data in Amiga (big endian) byte order, as 32-bit mode */
            uint8_t *dst = (uint8_t *) &buffer_txd_lo[pos];
            for (count = 0; count < rlen1; count++)
                dst[count ^ 1] = ((const uint8_t *) rbuf1)[count];
            for (count = 0; count < rlen2; count++)
                dst[(rlen1 + count) ^ 1] = ((const uint8_t *) rbuf2)[count];

            /* Amiga expects CRC after data rounded up to a 32-bit boundary */
            pos += ((rlen + 3) & ~3) / 2;
            buffer_txd_lo[pos++] = crc >> 16;
            buffer_txd_lo[pos++] = (uint16_t) crc;
        }

        /* TIM5 DMA drives low 16 bits */
        dma_disable_channel(DMA2, DMA_CHANNEL5);  // TIM5
        dma_set_peripheral_address(DMA2, DMA_CHANNEL5,
                                   (uintptr_t) &GPIO_ODR(FLASH_D0_PORT));
        dma_set_memory_address(DMA2, DMA_CHANNEL5, (uintptr_t)buffer_txd_lo);
        dma_set_read_from_memory(DMA2, DMA_CHANNEL5);
        dma_set_number_of_data(DMA2, DMA_CHANNEL5, pos + 1);
        dma_set_peripheral_size(DMA2, DMA_CHANNEL5, DMA_CCR_PSIZE_16BIT);
        dma_set_memory_size(DMA2, DMA_CHANNEL5, DMA_CCR_MSIZE_16BIT);
        DMA_CCR(DMA2, DMA_CHANNEL5) &= ~DMA_CCR_CIRC;
        dma_enable_channel(DMA2, DMA_CHANNEL5);

        dma_disable_channel(DMA1, DMA_CHANNEL5);  // TIM2
    }

    /* FLASH_OE=1 disables flash from driving data pins */
    oe_output(1);
    oe_output_enable();  // Enable override of FLASH_OE

    /*
     * Board rev 3 and higher have external bus tranceiver, so STM32 can
     * always drive data bus so long as FLASH_OE is disabled.
     */
    data_output_enable();  // Drive data pins

    if (flags & KS_REPLY_WE)
        we_enable(0);      // Pull up WE instead of driving it high

    disable_irq();

    /*
     * Wait for the next Amiga ROM read to end (OE rising edge).
     *
     * OE low must not be detected by polling the pin: the Amiga's OE pulse
     * can be shorter than a pass through a polling loop, so the pulse
     * could be missed. That is harmless for a normal reply (the Amiga
     * just reads again), but a flash command sequence (KS_REPLY_WE)
     * follows a single kick off read, and if that read is missed, all
     * data written to the flash is one cycle late. The TIM5 CH1 capture
     * flag is used instead to latch the edge. The capture DMA request is
     * disabled while doing this, so the edge does not advance the DMA.
     */
    TIM_DIER(TIM5) &= ~TIM_DIER_CC1DE;
    TIM_CCER(TIM5) = TIM_CCER_CC1E;  // Capture OE rising edge
    TIM_SR(TIM5) = 0;                // Clear capture flag
    count = 0;
    while ((TIM_SR(TIM5) & TIM_SR_CC1IF) == 0) {
        if (count++ > 100000) {
            TIM_CCER(TIM5) = 0;
            TIM_SR(TIM5) = 0;
            TIM_DIER(TIM5) |= TIM_DIER_CC1DE;
            enable_irq();
            timeout_msg = "OE low timeout\n";
            goto oe_reply_end;
        }
    }
    TIM_CCER(TIM5) = 0;
    TIM_SR(TIM5) = 0;
    TIM_DIER(TIM5) |= TIM_DIER_CC1DE;

    /* Wait for OE to go high before enabling DMA */
    count = 0;
    while ((oe_input() == 0) || (flash_oe_input() == 0)) {
        if (count++ > 100000) {
            enable_irq();
            timeout_msg = "OE high timeout\n";
            goto oe_reply_end;
        }
    }

    if (flags & KS_REPLY_WE)
        oewe_output(1);  // Allow FILTER_OE to drive WE

    if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
        TIM2_EGR = TIM_EGR_CC1G;         // Generate first DMA trigger
        TIM5_EGR = TIM_EGR_CC1G;         // Generate first DMA trigger
        TIM_CCER(TIM2) = TIM_CCER_CC1E;  // Enable DMA, rising edge
        TIM_CCER(TIM5) = TIM_CCER_CC1E;  // Enable DMA, rising edge
    } else {
        TIM5_EGR = TIM_EGR_CC1G;         // Generate first DMA trigger
        TIM_CCER(TIM5) = TIM_CCER_CC1E;  // Enable DMA, rising edge
    }
    enable_irq();

#ifdef CAPTURE_GPIOS
    if (flags & KS_REPLY_RAW) {
        count = gpio_watch();
    } else {
#endif
    dma_last = dma_get_number_of_data(DMA2, DMA_CHANNEL5);

    while (dma_last != 0) {
        dma_left = dma_get_number_of_data(DMA2, DMA_CHANNEL5);
        if (dma_last == dma_left) {
            for (count = 0; dma_last == dma_left; count++) {
                if (count > 100000) {
                    if (flags & KS_REPLY_WE)
                        oewe_output(0);  // Disconnect FILTER_OE from WE
                    data_output_disable();
                    oe_output_disable();

                    if (timer_tick_has_elapsed(ks_timeout_timer))
                        ks_timeout_count = 0;
                    if (ks_timeout_count++ < 4)
                        printf(" KS timeout 0: %u reads left\n", dma_left);
                    ks_timeout_timer = timer_tick_plus_msec(1000);
                    goto oe_reply_end;
                }
                __asm__ volatile("dmb");
                /* DMA2 (TIM5) is used in both 16-bit and 32-bit modes */
                dma_left = dma_get_number_of_data(DMA2, DMA_CHANNEL5);
            }
        }
        dma_last = dma_left;
    }
#ifdef CAPTURE_GPIOS
}
#endif

oe_reply_end:
    if (flags & KS_REPLY_WE)
        oewe_output(0);    // Disconnect FILTER_OE from WE

    data_output_disable(); // Stop driving data lines
    oe_output_disable();   // Stop doing override of FLASH_OE

    configure_oe_capture_rx(false);
    timer_set_oc_polarity_low(TIM5, TIM_OC1);

    nvic_enable_irq(LOG_DMA_NVIC_IRQ);
    data_output(0x00000000);    // Return to pull-down of data pins

    /*
     * Report a timeout only now that the flash is driving the data pins
     * again. Console output can be slow, and the Amiga is not able to
     * read its ROM while Kicksmash holds the data pins.
     */
    if (timeout_msg != NULL) {
        if (timer_tick_has_elapsed(ks_timeout_timer))
            ks_timeout_count = 0;
        if (ks_timeout_count++ < 4)
            printf("%s", timeout_msg);
        ks_timeout_timer = timer_tick_plus_msec(1000);
    }

#ifdef CAPTURE_GPIOS
    if (flags & KS_REPLY_RAW)
        gpio_showbuf(count);
#endif
}

static void
execute_cmd(uint16_t cmd, uint16_t cmd_len)
{
    uint cons_s;

    switch ((uint8_t) cmd) {
        case KS_CMD_NULL:
            /* Do absolutely nothing (discard command) */
            break;
        case KS_CMD_NOP:
            /* Do nothing but reply */
            ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            break;  // End processing
        case KS_CMD_ID: {
            /* Send KickSmash identification and configuration */
            smash_id_t reply;
            uint temp[3];
            uint pos = 0;
            memset(&reply, 0, sizeof (reply));
            sscanf(version_str + 8, "%u.%u%n", &temp[0], &temp[1], &pos);
            reply.si_ks_version[0] = SWAP16(temp[0]);
            reply.si_ks_version[1] = SWAP16(temp[1]);
            if (pos == 0)
                pos = 18;
            else
                pos += 8 + 7;
            sscanf(version_str + pos, "%04u-%02u-%02u",
                   &temp[0], &temp[1], &temp[2]);
            reply.si_ks_date[0] = temp[0] / 100;
            reply.si_ks_date[1] = temp[0] % 100;
            reply.si_ks_date[2] = temp[1];
            reply.si_ks_date[3] = temp[2];
            pos += 11;
            sscanf(version_str + pos, "%02u:%02u:%02u",
                   &temp[0], &temp[1], &temp[2]);
            reply.si_ks_time[0] = temp[0];
            reply.si_ks_time[1] = temp[1];
            reply.si_ks_time[2] = temp[2];
            reply.si_ks_time[3] = 0;
            /* A 24-character serial fills si_serial[] with no NIL */
            strncpy(reply.si_serial, (const char *)usb_serial_str,
                    sizeof (reply.si_serial));
            reply.si_rev       = SWAP16(0x0002);     // Protocol version 0.2
            reply.si_features  = SWAP16(0x0007);     // Features
            reply.si_usbid     = SWAP32(0x12091610); // Matches USB ID
            reply.si_mode      = ee_mode;
            reply.si_cpu       = is_gd32;
            reply.si_usbdev    = usb_current_address();
            reply.si_cpufreq   = clock_get_hclk() / 1000000;
            reply.si_cpufreq   = SWAP16(reply.si_cpufreq);
            reply.si_busfreq   = clock_get_apb2() / 1000000;
            reply.si_busfreq   = SWAP16(reply.si_busfreq);
            reply.si_state     = SWAP32(board_state);
            reply.si_size      = SWAP32((uintptr_t) &_fw_size);
            reply.si_board     = board_is_ks16 ? KS_BOARD_KS16 : KS_BOARD_KS32;
            reply.si_board_rev = config.board_rev;
            strcpy(reply.si_name, config.name);
            memset(reply.si_unused, 0, sizeof (reply.si_unused));
            ks_reply(0, KS_STATUS_OK, sizeof (reply), &reply, 0, NULL);
            break;
        }
        case KS_CMD_UPTIME: {
            uint64_t now = timer_tick_get();
            uint64_t usec = timer_tick_to_usec(now);
            usec = SWAP64(usec);  // Big endian format
            ks_reply(0, KS_STATUS_OK, sizeof (usec), &usec, 0, NULL);
            break;
        }
        case KS_CMD_TESTPATT: {
            /* Send special data pattern (for test / diagnostic) */
            ks_reply(0, KS_STATUS_OK, sizeof (testpatt_reply),
                     &testpatt_reply, 0, NULL);
            break;
        }
        case KS_CMD_LOOPBACK: {
            /* Answer back with loopback data (for test / diagnostic) */
            uint8_t *buf1;
            uint8_t *buf2;
            uint len1;
            uint len2;
            uint raw_len = cmd_len + KS_HDR_AND_CRC_LEN;  // Magic+len+cmd+CRC
            raw_len = (raw_len + 3) & ~3;                 // round up

            /* Compute start of raw message */
            cons_s = rx_consumer - (raw_len - 2 + 1) / 2;
            if ((int) cons_s >= 0) {
                /* Send data doesn't wrap */
                len1 = raw_len;
                buf1 = (uint8_t *) &buffer_rxa_lo[cons_s];
                ks_reply(KS_REPLY_RAW, 0, len1, buf1, 0, NULL);
            } else {
                /* Send data from end of buffer + beginning of buffer */
                cons_s += ARRAY_SIZE(buffer_rxa_lo);

                len1 = (ARRAY_SIZE(buffer_rxa_lo) - cons_s) * 2;
                buf1 = (uint8_t *) &buffer_rxa_lo[cons_s];

                len2 = raw_len - len1;
                buf2 = (uint8_t *) buffer_rxa_lo;
                ks_reply(KS_REPLY_RAW, 0, len1, buf1, len2, buf2);
            }
            break;
        }
        case KS_CMD_FLASH_READ: {
            /* Send command sequence for flash read array command */
            uint32_t addr = SWAP32(0x00555);
            ks_reply(0, KS_STATUS_OK, sizeof (addr), &addr, 0, NULL);
            if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
                uint32_t data = 0x00f000f0;
                ks_reply(KS_REPLY_WE_RAW, 0, sizeof (data), &data, 0, NULL);
            } else {
                uint16_t data = 0x00f0;
                ks_reply(KS_REPLY_WE_RAW, 0, sizeof (data), &data, 0, NULL);
            }
            break;
        }
        case KS_CMD_FLASH_CMD: {
            /* Send a custom command to flash */
            uint32_t  values[32];
            uint16_t *valuep = (uint16_t *)values;
            uint      count;
            uint      datalen;
            uint      copylen;
            uint      pos;

            if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
                count = cmd_len / 8;  // 32-bit data
                datalen = count * 4;
            } else {
                count = cmd_len / 6;  // 16-bit data
                datalen = count * 2;
            }

            /* 32-bit addresses followed by data must fit in values[] */
            copylen = count * 4 + datalen;
            if ((copylen > sizeof (values)) || (count == 0)) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }

            /* Compute start of message payload */
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);

            /* Capture addresses and data */
            for (pos = 0; pos < copylen / 2; pos++) {
                *(valuep++) = buffer_rxa_lo[cons_s];
                if (++cons_s == ARRAY_SIZE(buffer_rxa_lo))
                    cons_s = 0;
            }

            /* Swap addresses */
            for (pos = 0; pos < count; pos++) {
                uint32_t value = (values[pos] << 16) | (values[pos] >> 16);
                values[pos] = SWAP32(value);
            }

            /* Swap data */
            if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
                for (pos = 0; pos < count; pos++) {
                    uint32_t value = values[pos + count];
                    values[pos + count] = (value << 16) | (value >> 16);
                }
            }

            /*
             * First half of values are addresses to generate.
             * Second half of values are data to apply.
             */
            ks_reply(0, KS_STATUS_OK, count * 4, &values[0], 0, NULL);
            ks_reply(KS_REPLY_WE_RAW, 0, datalen, &values[count], 0, NULL);

#undef FLASH_CMD_DEBUG
#ifdef FLASH_CMD_DEBUG
            printf("FLASH_CMD: count=%u\n", count);
            for (pos = 0; pos < count; pos++)
                printf("%08lx = %08lx\n", values[pos], values[pos + count]);
#endif
            break;
        }
        case KS_CMD_FLASH_ID: {
            /* Send command sequence to put it in identify mode */
            static const uint32_t addr[] = {
                SWAP32(0x00555), SWAP32(0x002aa), SWAP32(0x00555)
            };
            ks_reply(0, KS_STATUS_OK, sizeof (addr), &addr, 0, NULL);
            if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
                static const uint32_t data[] = {
                    0x00aa00aa, 0x00550055, 0x00900090
                };
                ks_reply(KS_REPLY_WE_RAW, 0, sizeof (data), &data, 0, NULL);
            } else {
                static const uint16_t data[] = {
                    0x00aa, 0x0055, 0x0090
                };
                ks_reply(KS_REPLY_WE_RAW, 0, sizeof (data), &data, 0, NULL);
            }
            break;
        }
        case KS_CMD_FLASH_WRITE: {
            /* Send command sequence to perform flash write */
            static const uint32_t addr[] = {
                SWAP32(0x00555), SWAP32(0x002aa), SWAP32(0x00555)
            };
            uint32_t wdata;

            /* Compute start of message payload */
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);

            if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
                if (cmd_len != 4) {
                    ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }
                wdata = buffer_rxa_lo[cons_s];
                cons_s++;
                if (cons_s == ARRAY_SIZE(buffer_rxa_lo))
                    cons_s = 0;
                wdata |= (buffer_rxa_lo[cons_s] << 16);
            } else {
                if (cmd_len != 2) {
                    ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }
                wdata = buffer_rxa_lo[cons_s];
            }

            ks_reply(0, KS_STATUS_OK, sizeof (addr), &addr, 0, NULL);
            if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
                static uint32_t data[] = {
                    0x00aa00aa, 0x00550055, 0x00a000a0, 0
                };
                data[3] = wdata;
                ks_reply(KS_REPLY_WE_RAW, 0, sizeof (data), &data, 0, NULL);
            } else {
                static uint16_t data[] = {
                    0x00aa, 0x0055, 0x00a0, 0
                };
                data[3] = wdata;
                ks_reply(KS_REPLY_WE_RAW, 0, sizeof (data), &data, 0, NULL);
            }
            break;
        }
        case KS_CMD_FLASH_ERASE: {
            static const uint32_t addr[] = {
                SWAP32(0x00555), SWAP32(0x002aa), SWAP32(0x00555),
                SWAP32(0x00555), SWAP32(0x002aa),
            };
            if (cmd_len != 0) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }
            ks_reply(0, KS_STATUS_OK, sizeof (addr), &addr, 0, NULL);
            if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP)) {
                static const uint32_t data[] = {
                    0x00aa00aa, 0x00550055, 0x00800080,
                    0x00aa00aa, 0x00550055, 0x00300030,
                };
                ks_reply(KS_REPLY_WE_RAW, 0, sizeof (data), &data, 0, NULL);
            } else {
                static const uint16_t data[] = {
                    0x00aa, 0x0055, 0x0080,
                    0x00aa, 0x0055, 0x0030
                };
                ks_reply(KS_REPLY_WE_RAW, 0, sizeof (data), &data, 0, NULL);
            }
            break;
        }
        case KS_CMD_SET: {
            if (cmd & KS_SET_NAME) {
                uint pos;
                if (cmd_len != 16) {
                    ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }

                /* Compute start of message payload */
                cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
                if ((int) cons_s < 0)
                    cons_s += ARRAY_SIZE(buffer_rxa_lo);
                memset(config.name, 0, sizeof (config.name));
                for (pos = 0; pos < sizeof (config.name); pos += 2) {
                    config.name[pos + 0] = buffer_rxa_lo[cons_s] >> 8;
                    if (config.name[pos + 0] == '\0')
                        break;
                    config.name[pos + 1] = buffer_rxa_lo[cons_s];
                    if (config.name[pos + 1] == '\0')
                        break;
                    if (++cons_s == ARRAY_SIZE(buffer_rxa_lo))
                        cons_s = 0;
                }
                config.name[sizeof (config.name) - 1] = '\0';
                ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
                config_updated();
            } else if (cmd & KS_SET_NV) {
                /* First byte is start position and second is count */
                uint8_t pos;
                uint8_t count;
                uint8_t tcount;

                /* Compute start of message payload */
                cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
                if ((int) cons_s < 0)
                    cons_s += ARRAY_SIZE(buffer_rxa_lo);
                pos   = buffer_rxa_lo[cons_s] >> 8;
                count = buffer_rxa_lo[cons_s];
                if (pos + count > sizeof (config.nv_mem)) {
                    ks_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
                    break;
                }
                if (cmd_len < 2 + count) {
                    /* Message does not contain all the data bytes */
                    ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }
                for (tcount = count; tcount > 0; tcount--) {
                    if (++cons_s == ARRAY_SIZE(buffer_rxa_lo))
                        cons_s = 0;
                    config.nv_mem[pos++] = buffer_rxa_lo[cons_s] >> 8;
                    if (--tcount == 0)
                        break;
                    config.nv_mem[pos++] = buffer_rxa_lo[cons_s];
                }
                ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
                config_updated();
#if 0
                printf("NVM now:");
                for (pos = 0; pos < 32; pos++)
                    printf(" %02x", config.nv_mem[pos]);
                printf("\n");
#endif
            } else {
                ks_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
            }
            break;
        }
        case KS_CMD_GET: {
            if (cmd & KS_GET_NV) {
                /* First byte is start position and second is count */
                uint8_t  pos;
                uint8_t  count;
                uint32_t nvbuf[sizeof (config.nv_mem) / 4];

                if (cmd_len < 2) {
                    ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }
                /* Compute start of message payload */
                cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
                if ((int) cons_s < 0)
                    cons_s += ARRAY_SIZE(buffer_rxa_lo);
                pos   = buffer_rxa_lo[cons_s] >> 8;
                count = buffer_rxa_lo[cons_s];
                if (pos + count > sizeof (config.nv_mem)) {
                    ks_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
                    break;
                }
                /* Reply is rounded up to uint32_t, so pad with zeros */
                memset(nvbuf, 0, sizeof (nvbuf));
                memcpy(nvbuf, config.nv_mem + pos, count);
                count = (count + 3) & ~3;  // Round up to uint32_t
                ks_reply(0, KS_STATUS_OK, count, nvbuf, 0, NULL);
#if 0
                printf("get nv pos=%u count=%u: %02x %02x [%02x]\n",
                       pos, count,
                       config.nv_mem[pos], config.nv_mem[pos + 1],
                       buffer_rxa_lo[cons_s]);
#endif
            } else {
                ks_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
            }
            break;
        }
        case KS_CMD_CONS_OUTPUT: {
            /* Output from Kicksmash */
            uint8_t *buf;
            uint16_t len;
            uint     maxlen;

            if (cmd_len < 2) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);
            maxlen = buffer_rxa_lo[cons_s];
            len = ami_get_output(&buf, maxlen);
            ks_reply(0, KS_STATUS_OK, len, buf, 0, NULL);
            break;
        }
        case KS_CMD_CONS_INPUT: {
            /* Keystroke input to Kicksmash */
            uint pos;

            /* Compute start of message payload */
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);
            for (pos = 0; pos < cmd_len; pos++) {
                uint16_t v = buffer_rxa_lo[cons_s];
                ami_rb_put(v >> 8);
                if (++pos < cmd_len) {
                    ami_rb_put((uint8_t) v);
                }
                if (++cons_s == ARRAY_SIZE(buffer_rxa_lo))
                    cons_s = 0;
            }
            ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            break;
        }
        case KS_CMD_FW_UNLOCK:
            /* Reply, then reboot into the updater */
            ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            timer_delay_usec(100);
            reset_dfu(0);
            break;
        case KS_CMD_FW_LOCK:
            /* Already locked */
            ks_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
            break;
        case KS_CMD_FW_READ: {
            ks_fw_rw_t req;
            uint16_t   adata[3];
            uint32_t   offset;
            uint32_t   len;
            uint       pos;

            if (cmd_len < sizeof (req)) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }

            /* Compute start of message payload */
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);
            for (pos = 0; pos < ARRAY_SIZE(adata); pos++) {
                adata[pos] = buffer_rxa_lo[cons_s];
                if (++cons_s == ARRAY_SIZE(buffer_rxa_lo))
                    cons_s = 0;
            }
            offset = (adata[0] << 16) | adata[1];
            len    = adata[2];
            if (offset >= fw_info.fi_fw_size) {
                ks_reply(0, KS_STATUS_FAIL, 0, NULL, 0, NULL);
                break;
            }
            if (len > FW_READ_MAX)
                len = FW_READ_MAX;
            if (len > fw_info.fi_fw_size - offset)
                len = fw_info.fi_fw_size - offset;
            memset(&req, 0, sizeof (req));
            req.kfrw_offset = SWAP32(offset);
            req.kfrw_size   = SWAP16(len);
            ks_reply(0, KS_STATUS_OK, sizeof (req), &req,
                     len, (const void *) (FLASH_BASE + offset));
            break;
        }
        case KS_CMD_FW_WRITE:
            ks_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
            break;
        case KS_CMD_BANK_INFO:
            /* Get bank info */
            ks_reply(0, KS_STATUS_OK, sizeof (config.bi), &config.bi, 0, NULL);
            break;
        case KS_CMD_BANK_SET: {
            /* Set ROM bank (options in high bits of command) */
            uint16_t bank;

            /* Compute start of message payload */
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);
            bank = buffer_rxa_lo[cons_s];

            if (cmd_len != 2) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }
            if (bank >= ROM_BANKS) {
                ks_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
                break;
            }
            ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            if (cmd & KS_BANK_REBOOT) {
                kbrst_amiga(0, 0);  // Amiga taken out of reset later
            }
            if (cmd & KS_BANK_SETCURRENT) {
                ee_set_bank(bank);
            }
            if (cmd & KS_BANK_SETTEMP) {
                ee_address_override((bank << 4) | 0x7, 0);
            }
            if (cmd & KS_BANK_UNSETTEMP) {
                /* Restore current bank without losing a pending nextreset */
                uint8_t nextreset = config.bi.bi_bank_nextreset;
                ee_set_bank(config.bi.bi_bank_current);
                config.bi.bi_bank_nextreset = nextreset;
            }
            if (cmd & KS_BANK_SETRESET) {
                config.bi.bi_bank_nextreset = bank;
            }
            if (cmd & KS_BANK_SETPOWERON) {
                config.bi.bi_bank_poweron = bank;
                config_updated();
            }
            break;
        }
        case KS_CMD_BANK_MERGE: {
            /* Merge or unmerge multiple ROM banks */
            uint     bank;
            uint8_t  bank_start;  // first bank number
            uint8_t  bank_end;    // last bank number
            uint     banks_add;   // additional banks past first

            /* Compute start of message payload */
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);
            bank = buffer_rxa_lo[cons_s];

            if (cmd_len != 2) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }
            bank_start = (uint8_t) bank;
            bank_end   = bank >> 8;
            banks_add  = bank_end - bank_start;

            /*
             * Bank range must be within 0 to max bank.
             * Bank sizes must be a power of 2 (1, 2, 4, 8).
             * Two-bank ranges must start with an even bank number.
             * Four-bank ranges must start with either bank 0 or 4.
             * Eight-bank ranges must start with bank 0.
             */
            if ((bank_start > bank_end) || (bank_end >= ROM_BANKS) ||
                ((banks_add != 0) && (banks_add != 1) &&
                 (banks_add != 3) && (banks_add != 7)) ||
                ((banks_add == 1) && (bank_start & 1)) ||
                ((banks_add == 3) && (bank_start != 0) && (bank_start != 4)) ||
                ((banks_add == 7) && (bank_start != 0))) {
                ks_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
                break;
            }
            if (config_check_bank_merge(bank_start, bank_end,
                                        cmd & KS_BANK_UNMERGE, &bank) != 0) {
                ks_reply(0, KS_STATUS_FAIL, 0, NULL, 0, NULL);
                break;
            }
            ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            for (bank = bank_start; bank <= bank_end; bank++) {
                if (cmd & KS_BANK_UNMERGE) {
                    config.bi.bi_merge[bank] = 0;
                } else {
                    config.bi.bi_merge[bank] = (banks_add << 4) |
                                               (bank - bank_start);
                }
            }
            config_updated();
            break;
        }
        case KS_CMD_BANK_NAME: {
            /* Set bank name (description) for the specified bank */
            uint16_t bank;
            uint     slen;
            uint     pos = 0;
            uint8_t *ptr;

            /* Compute start of message payload */
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);
            bank = buffer_rxa_lo[cons_s];
            slen = cmd_len - 2;
            if (bank >= ROM_BANKS) {
                ks_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
                break;
            }
            if (slen > sizeof (config.bi.bi_name[0])) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }
            ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            memset(config.bi.bi_name[bank], 0, sizeof (config.bi.bi_name[0]));
            while (slen > 0) {
                if (++cons_s >= ARRAY_SIZE(buffer_rxa_lo))
                    cons_s = 0;
                ptr = (uint8_t *) &buffer_rxa_lo[cons_s];
                config.bi.bi_name[bank][pos++] = ptr[1];
                config.bi.bi_name[bank][pos++] = ptr[0];

                if (slen == 1)
                    slen = 0;
                else
                    slen -= 2;
            }
            config.bi.bi_name[bank][sizeof (config.bi.bi_name[0]) - 1] = '\0';
            config_updated();
            break;
        }
        case KS_CMD_BANK_LRESET: {
            /* Update long reset sequence of banks */
            uint    bank;
            uint8_t banks[ROM_BANKS];

            /* Compute start of message payload */
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);
            if (cmd_len != sizeof (config.bi.bi_longreset_seq)) {
                /*
                 * All bytes of sequence must be specified.
                 * Unused sequence bytes at the end are 0xff.
                 */
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }
            for (bank = 0; bank < ROM_BANKS; bank += 2) {
                banks[bank + 0] = buffer_rxa_lo[cons_s] >> 8;
                banks[bank + 1] = (uint8_t) buffer_rxa_lo[cons_s];
                if (++cons_s >= ARRAY_SIZE(buffer_rxa_lo))
                    cons_s = 0;
            }
            for (bank = 0; bank < ROM_BANKS; bank++) {
                if (banks[bank] == 0xff)
                    continue;
                if (banks[bank] >= ROM_BANKS)
                    break;  // Invalid position
                if ((config.bi.bi_merge[banks[bank]] & 0x0f) != 0)
                    break;  // Not start of bank
            }
            if (bank < ROM_BANKS) {
                ks_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
                break;
            }
            ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            memcpy(config.bi.bi_longreset_seq, banks, ROM_BANKS);
            config_updated();
            break;
        }
        case KS_CMD_MSG_STATE: {
            uint16_t reply[2];
            if (cmd & KS_MSG_STATE_SET) {
                uint16_t mask;
                uint16_t state;
                uint16_t expire = 10000;  // 10 seconds
                if ((cmd_len != 4) && (cmd_len != 6)) {
                    ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }

                /* Compute start of message payload */
                cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
                if ((int) cons_s < 0)
                    cons_s += ARRAY_SIZE(buffer_rxa_lo);
                mask = buffer_rxa_lo[cons_s];
                if (++cons_s >= ARRAY_SIZE(buffer_rxa_lo))
                    cons_s = 0;
                state = buffer_rxa_lo[cons_s];
                if (cmd_len == 6) {
                    if (++cons_s >= ARRAY_SIZE(buffer_rxa_lo))
                        cons_s = 0;
                    expire = buffer_rxa_lo[cons_s];
                }
                state_amiga_app = (state_amiga_app & ~mask) | (state & mask);
                expire_update_amiga_app = timer_tick_plus_msec(expire);
            }
            if (timer_tick_has_elapsed(expire_update_amiga_app))
                state_amiga_app = 0;
            if (timer_tick_has_elapsed(expire_update_usb_app))
                state_usb_app = 0;
            reply[0] = SWAP16(state_amiga_app);
            reply[1] = SWAP16(state_usb_app);
            ks_reply(0, KS_STATUS_OK, sizeof (reply), &reply, 0, NULL);
            break;
        }
        case KS_CMD_MSG_INFO: {
            smash_msg_info_t reply;
            uint16_t         avail_atou;
            uint16_t         avail_utoa;
            uint16_t         inuse_atou;
            uint16_t         inuse_utoa;

            if (msg_lock & BIT(2)) {
                inuse_atou = 0;
                avail_atou = 0;
            } else {
                inuse_atou = SPACE_INUSE_ATOU;
                avail_atou = SPACE_AVAIL_ATOU;
                if (avail_atou >= KS_HDR_AND_CRC_LEN)
                    avail_atou -= KS_HDR_AND_CRC_LEN;
                else
                    avail_atou = 0;
            }

            if (msg_lock & BIT(3)) {
                inuse_utoa = 0;
                avail_utoa = 0;
            } else {
                inuse_utoa = SPACE_INUSE_UTOA;
                avail_utoa = SPACE_AVAIL_UTOA;
                if (avail_utoa >= KS_HDR_AND_CRC_LEN)
                    avail_utoa -= KS_HDR_AND_CRC_LEN;
                else
                    avail_utoa = 0;
            }

            if (timer_tick_has_elapsed(expire_update_amiga_app))
                state_amiga_app = 0;
            if (timer_tick_has_elapsed(expire_update_usb_app))
                state_usb_app = 0;

            reply.smi_atou_inuse  = SWAP16(inuse_atou);
            reply.smi_atou_avail  = SWAP16(avail_atou);
            reply.smi_utoa_inuse  = SWAP16(inuse_utoa);
            reply.smi_utoa_avail  = SWAP16(avail_utoa);
            reply.smi_state_amiga = SWAP16(state_amiga_app);
            reply.smi_state_usb   = SWAP16(state_usb_app);
            memset(reply.smi_unused, 0, sizeof (reply.smi_unused));
            ks_reply(0, KS_STATUS_OK, sizeof (reply), &reply, 0, NULL);
            break;
        }
        case KS_CMD_MSG_SEND: {
            uint raw_len = cmd_len + KS_HDR_AND_CRC_LEN;  // Magic+len+cmd+CRC
            uint8_t *buf1;
            uint8_t *buf2;
            uint len1;
            uint len2;
            uint rc;
            raw_len = (raw_len + 3) & ~3;  // round up

            /* Compute start of raw message */
            cons_s = rx_consumer - (raw_len - 2 + 1) / 2;

            if (!(cmd & KS_MSG_OVERRIDE) &&
                ((!(cmd & KS_MSG_ALTBUF) && (msg_lock & BIT(2))) ||
                  ((cmd & KS_MSG_ALTBUF) && (msg_lock & BIT(3))))) {
                ks_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
                break;
            }
            if ((!(cmd & KS_MSG_ALTBUF) && (raw_len > SPACE_AVAIL_ATOU)) ||
                 ((cmd & KS_MSG_ALTBUF) && (raw_len > SPACE_AVAIL_UTOA))) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }

            if ((int) cons_s >= 0) {
                /* Receive data doesn't wrap */
                len1 = raw_len;
                buf1 = (uint8_t *) &buffer_rxa_lo[cons_s];
                if ((cmd & KS_MSG_ALTBUF) == 0) {
                    rc = atou_add(len1, buf1);
                } else {
                    rc = utoa_add(len1, buf1);
                }
                len2 = 0;
            } else {
                /* Send data from end of buffer + beginning of buffer */
                cons_s += ARRAY_SIZE(buffer_rxa_lo);

                len1 = (ARRAY_SIZE(buffer_rxa_lo) - cons_s) * 2;
                buf1 = (uint8_t *) &buffer_rxa_lo[cons_s];

                len2 = raw_len - len1;
                buf2 = (uint8_t *) buffer_rxa_lo;

                if ((cmd & KS_MSG_ALTBUF) == 0) {
                    rc = atou_add(len1, buf1);
                    if (rc == 0) {
                        rc = atou_add(len2, buf2);
                        messages_atou--;
                    }
                } else {
                    rc = utoa_add(len1, buf1);
                    if (rc == 0) {
                        rc = utoa_add(len2, buf2);
                        messages_utoa--;
                    }
                }
            }
            if (rc == 0) {
                uint16_t val = *(uint16_t *)buf1;
                if (val != 0x0204)
                    printf("MSG corrupt v=%x\n", val);
            }
            if (rc != 0) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
            } else {
#if 0
                /*
                 * XXX: This code never worked because the size transferred
                 *      is only 2 bytes.
                 */
                uint16_t space_avail;
                if ((cmd & KS_MSG_ALTBUF) == 0)
                    space_avail = SPACE_AVAIL_ATOU;
                else
                    space_avail = SPACE_AVAIL_UTOA;
                ks_reply(0, KS_STATUS_OK, sizeof (space_avail), &space_avail,
                         0, NULL);
#else
                ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
#endif
            }
#ifdef UMSG_DEBUG
            char sbuf[16];
            sprintf(sbuf, " AS%u", len1 + len2);
            uart_puts(sbuf);
#endif
            break;
        }
        case KS_CMD_MSG_RECEIVE: {
            uint     len;
            uint     len1;
            uint     len2;
            uint8_t *buf1;
            uint8_t *buf2;

            if (!(cmd & KS_MSG_OVERRIDE) &&
                ((((cmd & KS_MSG_ALTBUF) == 0) && (msg_lock & BIT(3))) ||
                 (((cmd & KS_MSG_ALTBUF) != 0) && (msg_lock & BIT(2))))) {
                ks_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
                break;
            }

            if ((cmd & KS_MSG_ALTBUF) == 0) {
                len = utoa_next_msg_len();
                len1 = sizeof (msg_utoa) - cons_utoa;
                if (len1 > len) {
                    /* Send data doesn't wrap */
                    len1 = len;
                    len2 = 0;
                } else {
                    /* Send data from end + beginning of circular buffer */
                    len2 = len - len1;
                }
                buf1 = msg_utoa + cons_utoa;
                buf2 = msg_utoa;
            } else {
                len = atou_next_msg_len();
                len1 = sizeof (msg_atou) - cons_atou;
                if (len1 > len) {
                    /* Send data doesn't wrap */
                    len1 = len;
                    len2 = 0;
                } else {
                    /* Send data from end + beginning of circular buffer */
                    len2 = len - len1;
                }
                buf1 = msg_atou + cons_atou;
                buf2 = msg_atou;
            }
            if (len == 0) {
                ks_reply(0, KS_STATUS_NODATA, 0, NULL, 0, NULL);
                break;
            }

            ks_reply(KS_REPLY_RAW, 0, len1, buf1, len2, buf2);
            if ((cmd & KS_MSG_ALTBUF) == 0)
                cons_utoa = (cons_utoa + len) & (sizeof (msg_utoa) - 1);
            else
                cons_atou = (cons_atou + len) & (sizeof (msg_atou) - 1);
#ifdef UMSG_DEBUG
            char sbuf[16];
            sprintf(sbuf, " AR%u", len1 + len2);
            uart_puts(sbuf);
            if (len2 != 0)
                uart_putchar('*');
#endif
            break;
        }
        case KS_CMD_MSG_LOCK: {
            uint lockbits;

            if (cmd_len < 2) {
                ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }
            /* Compute start of message payload */
            cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
            if ((int) cons_s < 0)
                cons_s += ARRAY_SIZE(buffer_rxa_lo);
            lockbits = buffer_rxa_lo[cons_s];

            if (cmd & KS_MSG_UNLOCK) {
                msg_lock &= ~lockbits;
            } else {
                if (!(cmd & KS_MSG_OVERRIDE) &&
                    (((lockbits & BIT(0)) && (msg_lock & BIT(2))) ||
                     ((lockbits & BIT(1)) && (msg_lock & BIT(3))))) {
                    /* Attempted to lock resource owned by the other side */
                    ks_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
                    break;
                }
                msg_lock |= lockbits;
            }
            ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            break;
        }
        case KS_CMD_MSG_FLUSH:
            if (!(cmd & KS_MSG_OVERRIDE) &&
                ((((cmd & KS_MSG_ALTBUF) == 0) && (msg_lock & BIT(3))) ||
                 (((cmd & KS_MSG_ALTBUF) != 0) && (msg_lock & BIT(2))))) {
                ks_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
                break;
            }
            if (cmd & KS_MSG_ALTBUF)
                cons_atou = prod_atou;
            else
                cons_utoa = prod_utoa;  // default: flush "my" receive buffer
            ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            break;
        case KS_CMD_CLOCK: {
            uint64_t  now  = timer_tick_get();
            uint64_t  usec = timer_tick_to_usec(now);

            if (cmd & (KS_CLOCK_SET | KS_CLOCK_SET_IFNOT)) {
                uint     pos;
                uint16_t adata[4];
                uint32_t t_usec;
                uint32_t t_sec;

                if (cmd_len != 8) {
                    ks_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }

                /* Compute start of message payload */
                cons_s = rx_consumer - (cmd_len + 3) / 4 * 2 - 1;
                if ((int) cons_s < 0)
                    cons_s += ARRAY_SIZE(buffer_rxa_lo);
                for (pos = 0; pos < 4; pos++) {
                    adata[pos] = buffer_rxa_lo[cons_s];
                    if (++cons_s == ARRAY_SIZE(buffer_rxa_lo))
                        cons_s = 0;
                }
                t_sec  = (adata[0] << 16) | adata[1];
                t_usec = (adata[2] << 16) | adata[3];
                if (((cmd & KS_CLOCK_SET_IFNOT) == 0) || (amiga_time == 0))
                    amiga_time = t_sec * 1000000ULL + t_usec - usec;
                ks_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            } else {
                uint am_time[2];
                if (amiga_time == 0) {
                    am_time[0] = 0;
                    am_time[1] = 0;
                } else {
                    uint64_t both   = usec + amiga_time;
                    uint32_t t_usec = both % 1000000;
                    uint32_t t_sec  = both / 1000000;
                    am_time[0] = SWAP32(t_sec);
                    am_time[1] = SWAP32(t_usec);
                }
                ks_reply(0, KS_STATUS_OK, sizeof (am_time), &am_time, 0, NULL);
            }
            break;
        }
        default:
            /* Unknown command */
            ks_reply(0, KS_STATUS_UNKCMD, 0, NULL, 0, NULL);
            fail_cmd_a++;
            printf("KS cmd %x?\n", cmd);
            break;
    }
}

/*
 * fast_magic_search() looks for the next occurrence of the start of the
 *                     magic address sequence for when an Amiga program
 *                     wants to send a message to Kicksmash.
 *
 * The algorithm is implemented in a manner to reduce the SRAM bandwidth
 * required so that the DMA engine has lower latency. This is done by
 * fetching a 32-bit value at a time, and then comparing the entire
 * value against the first two 16-bit magic values, or the high 16 bits
 * against the first 16-bit magic value. Since a single fetch is done,
 * and the loop is small, memory bandwidth should be lower.
 */
static inline uint
fast_magic_search(uint prod)
{
    uint count;
    uint32_t *ptr;

    if (rx_consumer & 1) {
        /* Not 32-bit aligned */
        if (buffer_rxa_lo[rx_consumer] == sm_magic[0])
            return (0);  // found
        else
            return (1);  // not found
    }

    if (prod > rx_consumer)
        count = prod - rx_consumer;
    else
        count = ARRAY_SIZE(buffer_rxa_lo) - rx_consumer;

    ptr = (void *) &buffer_rxa_lo[rx_consumer];
    while (count > 1) {
        uint32_t value = *ptr;
        if (value == (((uint32_t) sm_magic[1] << 16) | sm_magic[0])) {
            return (0);
        }
        if ((value >> 16) == sm_magic[0]) {
            rx_consumer++;
            return (0);
        }
        count       -= 2;
        rx_consumer += 2;
        if (rx_consumer >= ARRAY_SIZE(buffer_rxa_lo))
            rx_consumer -= ARRAY_SIZE(buffer_rxa_lo);
        ptr++;
    }

    if (count == 1) {
        /* Not 32-bit aligned */
        if (buffer_rxa_lo[rx_consumer] == sm_magic[0])
            return (0);  // found
        else
            return (1);  // not found
    }

    rx_consumer--;  // Back up, since it will be incremented later
    return (1);
}

/*
 * process_addresses
 * -----------------
 * Walk the ring of captured ROM addresses to detect and act upon commands
 * from the running operating system. This routine is called from interrupt
 * context.
 */
static inline void
process_addresses(void)
{
    static uint     cons_start = 0;
    static uint     magic_pos = 0;
    static uint16_t len = 0;
    static uint16_t cmd = 0;
    static uint16_t cmd_len = 0;
    static uint32_t crc;
    static uint32_t crc_rx;
    uint            dma_left;
    uint            prod;

new_cmd:
    dma_left = dma_get_number_of_data(LOG_DMA_CONTROLLER, LOG_DMA_CHANNEL);
    prod     = ARRAY_SIZE(buffer_rxa_lo) - dma_left;

new_cmd_post:
    while (rx_consumer != prod) {
        switch (magic_pos) {
            case 0:
                if (fast_magic_search(prod))
                    break;
                magic_pos = 1;
                break;
            case 1:
            case 2:
            case 3:  // 1 ... ARRAY_SIZE(sm_magic) - 1
                /* Magic phase */
                if (buffer_rxa_lo[rx_consumer] != sm_magic[magic_pos]) {
                    magic_pos = 0;  // No match
                    break;
                }
                magic_pos++;
                break;
            case ARRAY_SIZE(sm_magic):
                /* Length phase */
                messages_amiga++;
                cons_start = rx_consumer;
                cmd_len = buffer_rxa_lo[rx_consumer];
                if (cmd_len >= sizeof (buffer_rxa_lo) - 16) {
                    printf("BAD msg len=%04x\n", cmd_len);
                    magic_pos = 0;  // Invalid length
                    break;
                }
                len = (cmd_len + 3) / 4 * 2;  // Even number of 16-bit words
                magic_pos++;
                break;
            case ARRAY_SIZE(sm_magic) + 1:
                /* Command phase */
                cmd = buffer_rxa_lo[rx_consumer];
                if (len == 0)
                    magic_pos++;  // Skip following Data Phase
                magic_pos++;
                break;
            case ARRAY_SIZE(sm_magic) + 2:
                /* Data phase */
                len--;
                if (unlikely(len == 0))
                    magic_pos++;
                break;
            case ARRAY_SIZE(sm_magic) + 3:
                /* Top half of CRC */
                crc_rx = buffer_rxa_lo[rx_consumer] << 16;
                magic_pos++;
                break;
            case ARRAY_SIZE(sm_magic) + 4:
                /* Bottom half of CRC */
                crc_rx |= buffer_rxa_lo[rx_consumer];
                uint len1 = cmd_len + 4;
                uint32_t ncrc;

                /* Stop timer DMA triggers */
                TIM_CCER(TIM2) = 0;
                TIM_CCER(TIM5) = 0;

                if (len1 > sizeof (buffer_rxa_lo) - cons_start * 2) {
                    uint len2;
                    len1 = sizeof (buffer_rxa_lo) - cons_start * 2;
                    len2 = cmd_len - len1 + 4;
                    ncrc = crc32s(0, (void *) &buffer_rxa_lo[cons_start], len1);
                    ncrc = crc32s(ncrc, (void *) buffer_rxa_lo, len2);
                } else {
                    ncrc = crc32s(0, (void *) &buffer_rxa_lo[cons_start], len1);
                }
                crc = ncrc;
                if (crc_rx != crc) {
                    uint16_t error[2];
                    error[0] = KS_STATUS_CRC;
                    error[1] = crc;
                    /* First capture the log */
                    static uint16_t tempcap[16];
                    uint c = rx_consumer;
                    int pos;
                    for (pos = ARRAY_SIZE(tempcap) - 1; pos >= 0; pos--) {
                        tempcap[pos] = buffer_rxa_lo[c];
                        if (c-- == 0)
                            c = ARRAY_SIZE(buffer_rxa_lo) - 1;
                    }
                    ks_reply(0, KS_STATUS_CRC, sizeof (error), &error, 0, NULL);
                    fail_crc_a++;

                    printf("cmd=%x l=%04x CRC %08lx != calc %08lx\n",
                           cmd, cmd_len, crc_rx, crc);
                    for (pos = 0; pos < ARRAY_SIZE(tempcap); pos++) {
                        printf(" %04x", tempcap[pos]);
                        if (((pos & 0xf) == 0xf) &&
                            (pos != ARRAY_SIZE(tempcap) - 1))
                            printf("\n");
                    }
                    printf("\n");
                } else {
                    /* Execution phase */
                    execute_cmd(cmd, cmd_len);
                }

                magic_pos = 0;  // Restart magic detection

                /* Clobber magic so it doesn't get executed again */
                if (cons_start == 0)
                    cons_start = ARRAY_SIZE(buffer_rxa_lo) - 1;
                else
                    cons_start--;
                buffer_rxa_lo[cons_start] = 0;
#if 0
                /*
                 * XXX: Branching back to new_cmd makes a huge performance
                 *      difference in IOPS. I don't understand why. It seems
                 *      to be the increment of rx_consumer causing slowness.
                 */
                if (++rx_consumer == ARRAY_SIZE(buffer_rxa_lo)) {
                    rx_consumer = 0;
                }
#endif
                goto new_cmd;
                break;
            default:
                printf("?");
                magic_pos = 0;  // Restart magic detection
                break;
        }

        if (++rx_consumer == ARRAY_SIZE(buffer_rxa_lo)) {
            rx_consumer = 0;
            if (++consumer_wrap - consumer_wrap_last_poll > 1) {
                /*
                 * Spinning too much in interrupt context.
                 * Disable interrupt -- it will be re-enabled in msg_poll().
                 */
                nvic_disable_irq(LOG_DMA_NVIC_IRQ);
                consumer_spin++;
                return;
            }
        }
    }

    dma_left = dma_get_number_of_data(LOG_DMA_CONTROLLER, LOG_DMA_CHANNEL);
    prod = ARRAY_SIZE(buffer_rxa_lo) - dma_left;
    if (rx_consumer != prod)
        goto new_cmd_post;
}

void
tim2_isr(void)
{
    TIM_SR(TIM2) = 0;  /* Clear all TIM2 interrupt status */

    process_addresses();
}

void
tim5_isr(void)
{
    TIM_SR(TIM5) = 0;  /* Clear all TIM5 interrupt status */

    process_addresses();
}

int
address_log_replay(uint max)
{
    int  rc = 0;
    uint dma_left;
    uint prod;
    uint cons;
    uint addr;
    uint data;
    uint count = 0;
    bool full = (max == (uint) -1);
#if 0
    uint flags = TIM_SR(TIM5) & TIM_DIER(TIM5);
    TIM_SR(TIM5) = ~flags;  /* Clear interrupt */
#endif

    if (full) {
        nvic_disable_irq(LOG_DMA_NVIC_IRQ);
        TIM_CCER(TIM2) = 0;  // Disable everything
        TIM_CCER(TIM5) = 0;
    }
    dma_left = dma_get_number_of_data(LOG_DMA_CONTROLLER, LOG_DMA_CHANNEL);
    prod = ARRAY_SIZE(buffer_rxa_lo) - dma_left;

    if (prod >= ARRAY_SIZE(buffer_rxa_lo)) {
        printf("Invalid producer=%x left=%x\n", prod, dma_left);
        rc = 1;
        goto end_snoop;
    }
    if (max == 0x999) {  // magic value
        printf("T2C1=%04x %08lx->%08lx addrbuf_hi=%08x\n"
               "T5C1=%04x %08lx->%08lx addrbuf_lo=%08x\n"
               "Wrap=%u  Spin=%u\n"
               "KS CMD       Amiga=%-8u  USB=%u\n"
               "KS CRC Fail  Amiga=%-8u  USB=%u\n"
               "KS Unk CMD   Amiga=%-8u  USB=%u\n"
               "Message count AtoU=%-8u UtoA=%u\n"
               "Message Prod  AtoU=%-8u UtoA=%u\n"
               "Message Cons  AtoU=%-8u UtoA=%u\n"
               "Message Buf   AtoU=%08x UtoA=%08x\n",
               (uint) DMA_CNDTR(DMA1, DMA_CHANNEL5),
               DMA_CPAR(DMA1, DMA_CHANNEL5), DMA_CMAR(DMA1, DMA_CHANNEL5),
               (uintptr_t)buffer_rxd,
               (uint) DMA_CNDTR(DMA2, DMA_CHANNEL5),
               DMA_CPAR(DMA2, DMA_CHANNEL5), DMA_CMAR(DMA2, DMA_CHANNEL5),
               (uintptr_t)buffer_rxa_lo,
               consumer_wrap, consumer_spin, messages_amiga, messages_usb,
               fail_crc_a, fail_crc_u, fail_cmd_a, fail_cmd_u,
               messages_atou, messages_utoa, prod_atou, prod_utoa,
               cons_atou, cons_utoa, (uintptr_t)msg_atou, (uintptr_t)msg_utoa);
        consumer_wrap = 0;
        consumer_spin = 0;
        messages_amiga = 0;
        messages_usb = 0;
        messages_atou = 0;
        messages_utoa = 0;
        fail_crc_a = 0;
        fail_crc_u = 0;
        fail_cmd_a = 0;
        fail_cmd_u = 0;
        goto end_snoop;
    }
    if (max > ARRAY_SIZE(buffer_rxa_lo) - 1)
        max = ARRAY_SIZE(buffer_rxa_lo) - 1;

    cons = prod - max;
    if (cons >= ARRAY_SIZE(buffer_rxa_lo)) {
        if (consumer_wrap == 0) {
            cons = 0;
            if (prod == 0) {
                printf("No log entries\n");
                goto end_snoop;
            }
        } else {
            cons += ARRAY_SIZE(buffer_rxa_lo);  // Fix negative wrap
        }
    }

    printf("Ent ROMAddr AmigaAddr");
    if (capture_mode == CAPTURE_DATA_LO)
        printf(" DataLo");
    else if (capture_mode == CAPTURE_DATA_HI)
        printf(" DataHi");
    printf("\n");

    uint is_32bit = (ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP);
    uint a16mask = snoop_a16_mask();
    while (cons != prod) {
        uint amigaaddr;
        addr = buffer_rxa_lo[cons];
        data = buffer_rxd[cons];
        if (capture_mode == CAPTURE_ADDR) {
            addr |= ((data & a16mask) << (16 - 4));
            amigaaddr = is_32bit ? (addr << 2) : (addr << 1);
            if (is_32bit && (addr & BIT(16)))
                amigaaddr |= 0x00e00000;
            else
                amigaaddr |= 0x00f80000;
            printf("%3u %05x   %05x\n", cons, addr, amigaaddr);
        } else {
            amigaaddr = is_32bit ? (addr << 2) : (addr << 1);
            amigaaddr |= 0x00f80000;
            printf("%3u _%04x   %05x     %04x\n", cons, addr, amigaaddr, data);
        }
        cons++;
        if (cons >= ARRAY_SIZE(buffer_rxa_lo))
            cons = 0;
        if (count++ > max) {
            printf("bug: count=%u cons=%x prod=%x\n", count, cons, prod);
            break;
        }
    }
end_snoop:
    if (full) {
        nvic_enable_irq(LOG_DMA_NVIC_IRQ);
        configure_oe_capture_rx(false);
    }
    return (rc);
}

/*
 * bus_snoop
 * ---------
 * Capture bus address and/or data values which occur during Amiga
 * fetches of Kickstart ROM.
 *
 * This function either uses DMA hardware to do captures or the CPU will
 * directly poll GPIOs. The advantage of polling is that the full address
 * and data values can be captured. The disadvantage of polling is that
 * multiple fast accesses can be missed by software.
 */
void
bus_snoop(uint mode)
{
    uint     last_oe = 1;
    uint     count = 0;
    uint     cons = 0;
    uint     prod = 0;
    uint     oprod = 0;
    uint     no_data = 0;
    uint32_t cap_addr[32];
    uint32_t cap_data[32];
    uint     a16mask = snoop_a16_mask();

    if (mode != CAPTURE_SW)
        printf("Press any key to exit\n");

    address_output_disable();
    if (mode != CAPTURE_SW) {
        /* Use hardware DMA for capture */
        uint dma_left;
        capture_mode = mode;
        configure_oe_capture_rx(false);
        TIM_CCER(TIM2) |= TIM_CCER_CC1E;  // timer_enable_oc_output()
        dma_left = dma_get_number_of_data(LOG_DMA_CONTROLLER, LOG_DMA_CHANNEL);
        prod = ARRAY_SIZE(buffer_rxa_lo) - dma_left;
        if (prod > ARRAY_SIZE(buffer_rxa_lo))
            prod = 0;
        cons = prod;

        while (1) {
            if ((count++ & 0x0fff) == 0) {
                usb_poll();
                if (getchar() > 0)
                    break;
            }
            dma_left = dma_get_number_of_data(LOG_DMA_CONTROLLER,
                                              LOG_DMA_CHANNEL);
            prod = ARRAY_SIZE(buffer_rxa_lo) - dma_left;
            if (prod > ARRAY_SIZE(buffer_rxa_lo))
                prod = 0;
            if (cons != prod) {
                while (cons != prod) {
                    uint addr = buffer_rxa_lo[cons];
                    uint data = buffer_rxd[cons];
                    if (mode == CAPTURE_ADDR) {
                        addr |= ((data & a16mask) << (16 - 4));
                        printf(" %05x", addr);
                    } else {
                        printf(" %04x[%04x]", addr, data);
                    }
                    cons++;
                    if (cons >= ARRAY_SIZE(buffer_rxa_lo))
                        cons = 0;
                    if ((count++ & 0x0fff) == 0) {
                        usb_poll();
                        if (getchar() > 0)
                            goto snoop_abort;
                    }
                }
                printf("\n");
            }
        }
snoop_abort:
        return;
    }

    nvic_disable_irq(LOG_DMA_NVIC_IRQ);
    while (1) {
        if (oe_input() == 0) {
            /* Capture address on falling edge of OE */
            if (last_oe == 1) {
                uint32_t nprod = prod + 1;
                if (nprod >= ARRAY_SIZE(cap_addr))
                    nprod = 0;
                if (nprod != cons) {
                    /* FIFO has space, capture address */
                    oprod = prod;
                    prod = nprod;
                    no_data = 0;
                }
                last_oe = 0;
            }
            cap_addr[oprod] = address_input(a16mask);  // Capture address
            cap_data[oprod] = data_input();     // Capture data
        } else {
            /* Capture data on rising edge of OE */
            if (last_oe == 0) {
                last_oe = 1;
                continue;
            }
        }
        if ((count++ & 0x0fff) == 0) {
            usb_poll();
            if (getchar() > 0)
                break;
        }
        if ((no_data++ & 0x1ff) != 0)
            continue;
        if (cons != prod) {
            while (cons != prod) {
                printf(" %lx[%08lx]", cap_addr[cons], cap_data[cons]);
                if (++cons >= ARRAY_SIZE(cap_addr))
                    cons = 0;
            }
            printf("\n");
        }
    }
    nvic_enable_irq(LOG_DMA_NVIC_IRQ);
    printf("\n");
}

void
msg_poll(void)
{
    if (consumer_wrap_last_poll != consumer_wrap) {
        consumer_wrap_last_poll = consumer_wrap;
        /*
         * Re-enable message interrupt if it was disabled during
         * interrupt processing due to excessive time.
         */
        nvic_enable_irq(LOG_DMA_NVIC_IRQ);
    }
}

void
msg_mode(uint mode)
{
    if (mode == 16)
        reboot_magic = reboot_magic_16;
    else
        reboot_magic = reboot_magic_32;
    reboot_magic_end = reboot_magic[0];
}

static uint8_t usb_msg_buffer[2048];

static void
usb_msg_reply(uint flags, uint status, uint rlen1, const void *rbuf1,
              uint rlen2, const void *rbuf2)
{
    uint rlen = rlen1 + rlen2;

    if (flags & KS_REPLY_RAW) {
        /* raw mode sends an already constructed message */
        if (rlen1 != 0) {
            if (puts_binary(rbuf1, rlen1))
                printf("puts_binary %u fail\n", rlen1);
        }
        if (rlen2 != 0) {
            if (puts_binary(rbuf2, rlen2))
                printf("puts_binary %u fail\n", rlen2);
        }
    } else {
        uint16_t data[2];
        uint32_t crc;
        if (puts_binary(sm_magic, sizeof (sm_magic)))
            printf("puts_binary %u fail\n", sizeof (sm_magic));
        data[0] = rlen;
        data[1] = status;
        crc = crc32s(0, data, sizeof (data));
        if (puts_binary(data, sizeof (data)))
            printf("puts_binary %u fail\n", sizeof (data));
        if (rlen1 != 0) {
            if (puts_binary(rbuf1, rlen1))
                printf("puts_binary %u fail\n", rlen1);
            crc = crc32s(crc, rbuf1, rlen1);
        }
        if (rlen2 != 0) {
            if (puts_binary(rbuf2, rlen2))
                printf("puts_binary %u fail\n", rlen2);
            crc = crc32s(crc, rbuf2, rlen2);
        }
        crc = (crc << 16) | (crc >> 16);  // Convert to match Amiga format
        if (puts_binary(&crc, sizeof (crc)))
            printf("puts_binary %u fail\n", sizeof (crc));
    }
}

static void
execute_usb_cmd(uint16_t cmd, uint16_t cmd_len, uint8_t *rawbuf)
{
    uint8_t *buf = rawbuf + 12;
    switch ((uint8_t) cmd) {
        case KS_CMD_NULL:
            /* Do absolutely nothing (discard command) */
            break;
        case KS_CMD_NOP:
            /* Do nothing but reply */
            usb_msg_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            break;  // End processing
        case KS_CMD_ID: {
            /* Send KickSmash identification and configuration */
            smash_id_t reply;
            uint temp[3];
            int  pos = 0;
            memset(&reply, 0, sizeof (reply));
            sscanf(version_str + 8, "%u.%u%n", &temp[0], &temp[1], &pos);
            reply.si_ks_version[0] = SWAP16(temp[0]);
            reply.si_ks_version[1] = SWAP16(temp[1]);
            if (pos == 0)
                pos = 18;
            else
                pos += 8 + 7;
            sscanf(version_str + pos, "%04u-%02u-%02u",
                   &temp[0], &temp[1], &temp[2]);
            reply.si_ks_date[0] = temp[0] / 100;
            reply.si_ks_date[1] = temp[0] % 100;
            reply.si_ks_date[2] = temp[1];
            reply.si_ks_date[3] = temp[2];
            pos += 11;
            sscanf(version_str + pos, "%02u:%02u:%02u",
                   &temp[0], &temp[1], &temp[2]);
            reply.si_ks_time[0] = temp[0];
            reply.si_ks_time[1] = temp[1];
            reply.si_ks_time[2] = temp[2];
            reply.si_ks_time[3] = 0;
            /* A 24-character serial fills si_serial[] with no NIL */
            strncpy(reply.si_serial, (const char *)usb_serial_str,
                    sizeof (reply.si_serial));
            reply.si_rev       = SWAP16(0x0002);     // Protocol version 0.2
            reply.si_features  = SWAP16(0x0007);     // Features
            reply.si_usbid     = SWAP32(0x12091610); // Matches USB ID
            reply.si_mode      = ee_mode;
            reply.si_cpu       = is_gd32;
            reply.si_usbdev    = usb_current_address();
            reply.si_cpufreq   = clock_get_hclk() / 1000000;
            reply.si_cpufreq   = SWAP16(reply.si_cpufreq);
            reply.si_busfreq   = clock_get_apb2() / 1000000;
            reply.si_busfreq   = SWAP16(reply.si_busfreq);
            reply.si_state     = SWAP32(board_state);
            reply.si_size      = SWAP32((uintptr_t) &_fw_size);
            reply.si_board     = board_is_ks16 ? KS_BOARD_KS16 : KS_BOARD_KS32;
            reply.si_board_rev = config.board_rev;
            strcpy(reply.si_name, config.name);
            memset(reply.si_unused, 0, sizeof (reply.si_unused));
            usb_msg_reply(0, KS_STATUS_OK, sizeof (reply), &reply, 0, NULL);
            break;
        }
        case KS_CMD_UPTIME: {
            uint64_t now = timer_tick_get();
            uint64_t usec = timer_tick_to_usec(now);
            usec = SWAP64(usec);  // Big endian format
            usb_msg_reply(0, KS_STATUS_OK, sizeof (usec), &usec, 0, NULL);
            break;
        }
        case KS_CMD_TESTPATT: {
            /* Send special data pattern (for test / diagnostic) */
            usb_msg_reply(0, KS_STATUS_OK, sizeof (testpatt_reply),
                          &testpatt_reply, 0, NULL);
            break;
        }
        case KS_CMD_LOOPBACK: {
            uint raw_len = cmd_len + KS_HDR_AND_CRC_LEN;  // Magic+len+cmd+CRC
            usb_msg_reply(1, 0, raw_len, rawbuf, 0, NULL);
            break;
        }
        case KS_CMD_SET:
            if (cmd & KS_SET_NAME) {
                if (cmd_len != 16) {
                    usb_msg_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }
                config_name((char *)buf);
                usb_msg_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            } else {
                usb_msg_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
            }
            break;
        case KS_CMD_FW_UNLOCK:
            usb_msg_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            timer_delay_msec(50);
            reset_dfu(0);
            break;
        case KS_CMD_FW_LOCK:
            /* Already locked */
            usb_msg_reply(0, KS_STATUS_BADARG, 0, NULL, 0, NULL);
            break;
        case KS_CMD_FW_READ: {
            ks_fw_rw_t req;
            uint32_t offset;
            uint32_t len;

            if (cmd_len < sizeof (req)) {
                usb_msg_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }
            /* Request is not 32-bit aligned in the input buffer */
            memcpy(&req, buf, sizeof (req));
            offset = SWAP32(req.kfrw_offset);
            len    = SWAP16(req.kfrw_size);
            if (offset >= fw_info.fi_fw_size) {
                usb_msg_reply(0, KS_STATUS_FAIL, 0, NULL, 0, NULL);
                break;
            }
            if (len > FW_READ_MAX)
                len = FW_READ_MAX;
            if (len > fw_info.fi_fw_size - offset)
                len = fw_info.fi_fw_size - offset;
            req.kfrw_size = SWAP16(len);
            usb_msg_reply(0, KS_STATUS_OK, sizeof (req), &req,
                      len, (const void *) (FLASH_BASE + offset));
            break;
        }
        case KS_CMD_FW_WRITE:
            usb_msg_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
            break;
        case KS_CMD_BANK_INFO:
            /* Get bank info */
            usb_msg_reply(0, KS_STATUS_OK, sizeof (config.bi),
                          &config.bi, 0, NULL);
            break;
        case KS_CMD_MSG_STATE: {
            uint16_t reply[2];
            if (cmd & KS_MSG_STATE_SET) {
                uint16_t mask;
                uint16_t state;
                uint16_t expire = 10000;  // 10 seconds
                if ((cmd_len != 4) && (cmd_len != 6)) {
                    usb_msg_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }
                mask = (buf[0] << 8) | buf[1];
                state = (buf[2] << 8) | buf[3];
                if (cmd_len == 6) {
                    expire = (buf[4] << 8) | buf[5];
                }
                state_usb_app = (state_usb_app & ~mask) | (state & mask);
                expire_update_usb_app = timer_tick_plus_msec(expire);
            }
            if (timer_tick_has_elapsed(expire_update_amiga_app))
                state_amiga_app = 0;
            if (timer_tick_has_elapsed(expire_update_usb_app))
                state_usb_app = 0;
            reply[0] = SWAP16(state_amiga_app);
            reply[1] = SWAP16(state_usb_app);
            usb_msg_reply(0, KS_STATUS_OK, sizeof (reply), &reply, 0, NULL);
            break;
        }
        case KS_CMD_MSG_INFO: {
            smash_msg_info_t reply;
            uint16_t         avail_atou;
            uint16_t         avail_utoa;
            uint16_t         inuse_atou;
            uint16_t         inuse_utoa;

            if (msg_lock & BIT(0)) {
                inuse_atou = 0;
                avail_atou = 0;
            } else {
                inuse_atou = SPACE_INUSE_ATOU;
                avail_atou = SPACE_AVAIL_ATOU;
                if (avail_atou >= KS_HDR_AND_CRC_LEN)
                    avail_atou -= KS_HDR_AND_CRC_LEN;
                else
                    avail_atou = 0;
            }

            if (msg_lock & BIT(1)) {
                inuse_utoa = 0;
                avail_utoa = 0;
            } else {
                inuse_utoa = SPACE_INUSE_UTOA;
                avail_utoa = SPACE_AVAIL_UTOA;
                if (avail_utoa >= KS_HDR_AND_CRC_LEN)
                    avail_utoa -= KS_HDR_AND_CRC_LEN;
                else
                    avail_utoa = 0;
            }

            if (timer_tick_has_elapsed(expire_update_amiga_app))
                state_amiga_app = 0;
            if (timer_tick_has_elapsed(expire_update_usb_app))
                state_usb_app = 0;

            reply.smi_atou_inuse  = SWAP16(inuse_atou);
            reply.smi_atou_avail  = SWAP16(avail_atou);
            reply.smi_utoa_inuse  = SWAP16(inuse_utoa);
            reply.smi_utoa_avail  = SWAP16(avail_utoa);
            reply.smi_state_amiga = SWAP16(state_amiga_app);
            reply.smi_state_usb   = SWAP16(state_usb_app);
            memset(reply.smi_unused, 0, sizeof (reply.smi_unused));
            usb_msg_reply(0, KS_STATUS_OK, sizeof (reply), &reply, 0, NULL);
            break;
        }
        case KS_CMD_MSG_SEND: {
            uint64_t new_expire;
            uint rc;
            uint raw_len = cmd_len + KS_HDR_AND_CRC_LEN;  // Magic+len+cmd+CRC
            raw_len = (raw_len + 3) & ~3;                 // round up

            if (!(cmd & KS_MSG_OVERRIDE) &&
                ((((cmd & KS_MSG_ALTBUF) == 0) && (msg_lock & BIT(1))) ||
                 (((cmd & KS_MSG_ALTBUF) != 0) && (msg_lock & BIT(0))))) {
                usb_msg_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
                break;
            }
            if ((cmd & KS_MSG_ALTBUF) == 0)
                rc = utoa_add(raw_len, rawbuf);
            else
                rc = atou_add(raw_len, rawbuf);
            if (rc != 0)
                usb_msg_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
            else
                usb_msg_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);

            /* Extend state expiration when transfer in progress */
            new_expire = timer_tick_plus_msec(1000);
            if (expire_update_usb_app < new_expire)
                expire_update_usb_app = new_expire;
#ifdef UMSG_DEBUG
            char sbuf[16];
//          sprintf(sbuf, " US%u,%u", raw_len, SPACE_INUSE_UTOA);
            sprintf(sbuf, " US%u", raw_len);
            uart_puts(sbuf);
#endif
            break;
        }
        case KS_CMD_MSG_RECEIVE: {
            uint64_t new_expire;
            uint     len;
            uint     len1;
            uint     len2;
            uint8_t *buf1;
            uint8_t *buf2;

            if (!(cmd & KS_MSG_OVERRIDE) &&
                ((((cmd & KS_MSG_ALTBUF) == 0) && (msg_lock & BIT(0))) ||
                 (((cmd & KS_MSG_ALTBUF) != 0) && (msg_lock & BIT(1))))) {
                usb_msg_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
                break;
            }

            if ((cmd & KS_MSG_ALTBUF) == 0) {
                len = atou_next_msg_len();
                len1 = sizeof (msg_atou) - cons_atou;
                if (len1 > len) {
                    /* Send data doesn't wrap */
                    len1 = len;
                    len2 = 0;
                } else {
                    /* Send data from end + beginning of circular buffer */
                    len2 = len - len1;
                }
                buf1 = msg_atou + cons_atou;
                buf2 = msg_atou;
            } else {
                len = utoa_next_msg_len();
                len1 = sizeof (msg_utoa) - cons_utoa;
                if (len1 > len) {
                    /* Send data doesn't wrap */
                    len1 = len;
                    len2 = 0;
                } else {
                    /* Send data from end + beginning of circular buffer */
                    len2 = len - len1;
                }
                buf1 = msg_utoa + cons_utoa;
                buf2 = msg_utoa;
            }
            if (len == 0) {
                usb_msg_reply(0, KS_STATUS_NODATA, 0, NULL, 0, NULL);
                break;
            }

            usb_msg_reply(KS_REPLY_RAW, 0, len1, buf1, len2, buf2);
            if ((cmd & KS_MSG_ALTBUF) == 0)
                cons_atou = (cons_atou + len) & (sizeof (msg_atou) - 1);
            else
                cons_utoa = (cons_utoa + len) & (sizeof (msg_utoa) - 1);

            /* Extend state expiration when transfer in progress */
            new_expire = timer_tick_plus_msec(1000);
            if (expire_update_usb_app < new_expire)
                expire_update_usb_app = new_expire;
#ifdef UMSG_DEBUG
            char sbuf[16];
            sprintf(sbuf, " UR%u", len1 + len2);
            uart_puts(sbuf);
            if (len2 != 0)
                uart_putchar('*');
#endif
            break;
        }
        case KS_CMD_MSG_LOCK: {
            uint lockbits;

            if (cmd_len < 2) {
                usb_msg_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                break;
            }
            lockbits = (buf[0] << 8) | buf[1];
            if (cmd & KS_MSG_UNLOCK) {
                msg_lock &= ~lockbits;
            } else {
                if (!(cmd & KS_MSG_OVERRIDE) &&
                    (((lockbits & BIT(2)) && (msg_lock & BIT(0))) ||
                     ((lockbits & BIT(3)) && (msg_lock & BIT(1))))) {
                    /* Attempted to lock resource owned by the other side */
                    usb_msg_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
                    break;
                }
                msg_lock |= lockbits;
            }
            usb_msg_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            break;
        }
        case KS_CMD_MSG_FLUSH:
            if (!(cmd & KS_MSG_OVERRIDE) &&
                ((((cmd & KS_MSG_ALTBUF) == 0) && (msg_lock & BIT(0))) ||
                 (((cmd & KS_MSG_ALTBUF) != 0) && (msg_lock & BIT(1))))) {
                usb_msg_reply(0, KS_STATUS_LOCKED, 0, NULL, 0, NULL);
                break;
            }
            if ((cmd & KS_MSG_ALTBUF) == 0)
                cons_atou = prod_atou;  // default: flush "my" receive buffer
            else
                cons_utoa = prod_utoa;
            usb_msg_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            break;
        case KS_CMD_CLOCK: {
            uint64_t  now  = timer_tick_get();
            uint64_t  usec = timer_tick_to_usec(now);
            uint32_t  am_time[2];

            if (cmd & (KS_CLOCK_SET | KS_CLOCK_SET_IFNOT)) {
                uint32_t t_usec;
                uint32_t t_sec;

                if (cmd_len != 8) {
                    usb_msg_reply(0, KS_STATUS_BADLEN, 0, NULL, 0, NULL);
                    break;
                }
                memcpy(am_time, buf, sizeof (am_time));
                t_sec  = am_time[0];
                t_usec = am_time[1];
                if (((cmd & KS_CLOCK_SET_IFNOT) == 0) || (amiga_time == 0))
                    amiga_time = t_sec * 1000000ULL + t_usec - usec;
                usb_msg_reply(0, KS_STATUS_OK, 0, NULL, 0, NULL);
            } else {
                if (amiga_time == 0) {
                    am_time[0] = 0;
                    am_time[1] = 0;
                } else {
                    uint64_t both   = usec + amiga_time;
                    uint32_t t_usec = both % 1000000;
                    uint32_t t_sec  = both / 1000000;
                    am_time[0] = t_sec;
                    am_time[1] = t_usec;
                }
                usb_msg_reply(0, KS_STATUS_OK, sizeof (am_time), &am_time,
                              0, NULL);
            }
            break;
        }
        default:
            fail_cmd_u++;
            break;
    }
}

void
msg_usb_service(void)
{
    uint     ch;
    uint     len = 0;
    uint     len_rounded = 0;
    uint     pos = 0;
    uint32_t crc;

    while (1) {
        ch = getchar();
        if ((int)ch == -1) {
            /* Timeout will clobber received data and reset */
            uint64_t timeout = timer_tick_plus_msec(200);
            while ((int)(ch = getchar()) == -1) {
                main_poll();
                if (timer_tick_has_elapsed(timeout)) {
                    pos = 0;
                    break;
                }
            }
            if ((int)ch == -1) {
                continue;
            }
        }
        usb_msg_buffer[pos] = ch;
        switch (pos) {
            case 0:  // Magic start
                if ((ch == 0x3) || (ch == '\n') || (ch == '\r'))
                    return;  // Abort received ^C, LF, or CR
                /* FALLTHROUGH */
            case 1:  // Magic
            case 2:  // Magic
            case 3:  // Magic
            case 4:  // Magic
            case 5:  // Magic
            case 6:  // Magic
            case 7:  // Magic
                if (ch != sm_magic_b[pos])
                    pos = 0;
                else
                    pos++;
                break;
            case 8:  // Length phase 1
                messages_usb++;
                len = ch;
                pos++;
                break;
            case 9:  // Length phase 2
                len |= (ch << 8);
                len_rounded = (len + 3) & ~3;
                if (len > sizeof (usb_msg_buffer) - 16) {
                    /* Bad length */
                    pos = 0;
                    break;
                }
                pos++;
                break;
            case 10:  // Command phase 1
            case 11:  // Command phase 2
                pos++;
                break;
            default: {  // Data and CRC phase
                uint32_t crc_rx;
                uint     cmd;
                if (pos != len_rounded + 15) {
                    /*
                     * More data pending. Take what is already waiting
                     * in the input ring buffer in one step, leaving the
                     * final CRC byte to be received above.
                     */
                    pos++;
                    pos += cons_rb_get_buf(usb_msg_buffer + pos,
                                           len_rounded + 15 - pos);
                    break;
                }

                /*
                 * Last byte of CRC received. CRC region begins after
                 * sm_magic (8 bytes) and includes length (2) + cmd (2).
                 */
                crc = crc32s(0, usb_msg_buffer + 8, len + 4);
                cmd = usb_msg_buffer[10] | (usb_msg_buffer[11] << 8);
                crc_rx = (usb_msg_buffer[12 + 1 + len_rounded] << 24) |
                         (usb_msg_buffer[12 + 0 + len_rounded] << 16) |
                         (usb_msg_buffer[12 + 3 + len_rounded] << 8) |
                         (usb_msg_buffer[12 + 2 + len_rounded]);
                if (crc != crc_rx) {
                    uint16_t error[2];
                    error[0] = KS_STATUS_CRC;
                    error[1] = crc;
                    usb_msg_reply(0, KS_STATUS_CRC, sizeof (error),
                                  &error, 0, NULL);
                    fail_crc_u++;
                    printf("Ucmd=%x l=%04x CRC %08lx != calc %08lx\n",
                           cmd, len, crc_rx, crc);
                    pos = 0;
                    break;
                }
                execute_usb_cmd(cmd, len, usb_msg_buffer);

                pos = 0;
                break;
            }
        }
    }
}

void
msg_shutdown(void)
{
    nvic_disable_irq(LOG_DMA_NVIC_IRQ);
    timer_disable_irq(TIM2, TIM_DIER_CC1IE);
    timer_disable_irq(TIM5, TIM_DIER_CC1IE);
    dma_disable_channel(DMA1, DMA_CHANNEL5);  // TIM2
    dma_disable_channel(DMA2, DMA_CHANNEL5);  // TIM5
}

void
msg_init(void)
{
    /*
     * Configure DMA on FILTER_OE going low
     *
     * ---------------- STM32F1 Table 78 lists DMA1 channels ----------------
     * CH1      CH2       CH3       CH4       CH5        CH6       CH7
     * ADC1     -         -         -         -          -         -
     * -        SPI1_RX   SPI1_TX   SPI2_RX   SPI2_TX    -         -
     *                              I2S2_RX   I2S2_TX
     * -        USART3_TX USART3_RX USART1_TX USART1_RX  USART2_RX USART2_TX
     * -        -         -         I2C2_TX   I2C2_RX    I2C1_TX   I2C1_RX
     * -        TIM1_CH1  -         TIM1_CH4  TIM1_UP    TIM1_CH3  -
     *                              TIM1_COM
     *                              TIM1_TRIG
     * TIM2_CH3 TIM2_UP   -         -         TIM2_CH1   -         TIM2_CH2
     *                                                             TIM2_CH4
     * -        TIM3_CH3  TIM3_CH4  -         -          TIM3_CH1  -
     *                    TIM3_UP                        TIM3_TRIG
     * TIM4_CH1 -         -         TIM4_CH2  TIM4_CH3   -         TIM4_UP
     *
     *
     * ---------------- STM32F1 Table 79 lists DMA2 channels ----------------
     * CH1       CH2       CH3       CH4       CH5
     * -         -         -         -         -
     * SPI_RX    SPI_TX    -         -         -
     * I2S3_RX   I2S3_TX   -         -         -
     * -         -         UART4_RX  -         UART4_TX
     * -         -         -         SDIO      -
     * TIM5_CH4  TIM5_CH3  -         TIM5_CH2  TIM5_CH1
     * TIM5_TRIG TIM5_UP
     * -         -         TIM6_UP   -         -
     *                     DAC_CH1
     * -         -         -         TIM7_UP   -
     *                               DAC_CH2
     * TIM8_CH3  TIM8_CH4  TIM8_CH1  -         TIM8_CH2
     *           TIM8_UP   TIM8_TRIG
     *                     TIM8_COM
     *
     * PA0: WKUP/USART2_CTS, ADC12_IN0/TIM2_CH1_ETR, TIM5_CH1/ETH_MII_CRS_WKUP
     *
     * DMA1 Channel 1 used by ADC1
     * DMA1 Channel 5 used by TIM2_TRG (ROM OE DMA from ext pin)
     * DMA2 Channel 5 used by TIM5_CH1 (ROM OE DMA from ext pin)
     * DMA2 Channel 6 used by TIM3     (slave of TIM2 or TIM5)
     *
     * Only one channel may be active per stream.
     */

    /*
     * 2023-12-22
     * Read-from-STM32 sequence:
     *      Setup (as soon as OE high after command determined)
     *              Set flash WE high
     *              Set flash OE high
     *              Set data pins to output
     *              Set up DMA from reply buffer
     *      OE high
     *              loop_count--
     *              If loop_count == 0
     *                  Disable DMA
     *                  Set data pins to input
     *                  Flash OE = input
     *              else
     *                  write data pins
     * Write to flash sequence
     *      Setup (as soon as OE high after command determined)
     *              Set flash WE input pullup
     *              Set flash OEWE high
     *              Set flash OE high
     *              Set data pins to output
     *              Set up DMA from reply buffer
     *      OE high
     *              loop_count--
     *              If loop_count == 0
     *                  Disable DMA
     *                  Set data pins to input
     *                  Flash OEWE = low
     *                  Flash OE = input
     *              else
     *                  write data pins
     */
    rcc_periph_clock_enable(RCC_DMA1);
    rcc_periph_clock_enable(RCC_DMA2);

    rcc_periph_clock_enable(RCC_TIM2);
    rcc_periph_clock_enable(RCC_TIM5);

    rcc_periph_reset_pulse(RST_TIM2);
    rcc_periph_reset_pulse(RST_TIM5);

//  timer_clear_flag(TIM5, TIM_SR(TIM5) & TIM_DIER(TIM5));
    nvic_set_priority(LOG_DMA_NVIC_IRQ, 0x20);
    nvic_enable_irq(LOG_DMA_NVIC_IRQ);

    capture_mode = CAPTURE_ADDR;
    configure_oe_capture_rx(true);
#ifdef DMA_DEBUG
    gpio_setv(BOOT0_PORT, BOOT0_PIN, 0);
    gpio_setmode(BOOT0_PORT, BOOT0_PIN, GPIO_SETMODE_OUTPUT_PPULL_50);
#endif
}
