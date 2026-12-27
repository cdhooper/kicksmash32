/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2020.
 *
 * ---------------------------------------------------------------------
 *
 * EEPROM high level access code for MX29F1615 programmer.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "main.h"
#include "cmdline.h"
#include "prom_access.h"
#include "m29f160xt.h"
#include "printf.h"
#include "uart.h"
#include "timer.h"
#include "crc32.h"
#include "kbrst.h"
#include "config.h"
#include "led.h"
#include "gpio.h"
#include "pin_tests.h"
#include "adc.h"

#define DATA_CRC_INTERVAL 256

static int
warn_amiga_not_in_reset(void)
{
    if (board_is_standalone)
        return (0);

    if (amiga_not_in_reset) {
        printf("Fail: Amiga is not in reset\n");
        return (1);
    }

    if (!v5_stable) {
        printf("Fail: Amiga is not powered on\n");
        return (1);
    }
    return (0);
}

static rc_t
prom_read_32(uint32_t addr, uint width, uint8_t *buf)
{
    uint8_t tbuf[4];

    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

    /* Handle odd start address */
    if (addr & 3) {
        uint copylen = 4 - (addr & 3);

        if (ee_read(addr >> 2, tbuf, 1))
            return (RC_FAILURE);
        if (copylen > width)
            copylen = width;
        memcpy(buf, tbuf + (addr & 3), copylen);
        addr  += copylen;
        buf   += copylen;
        width -= copylen;
    }

    /* Handle main body of data */
    if (ee_read(addr >> 2, buf, width >> 2))
        return (RC_FAILURE);

    /* Handle trailing byte(s) */
    if (width & 3) {
        addr += (width & ~3);
        buf  += (width & ~3);
        if (ee_read(addr >> 2, tbuf, 1))
            return (RC_FAILURE);
        memcpy(buf, tbuf, width & 3);
    }

    return (RC_SUCCESS);
}

static rc_t
prom_read_16(uint32_t addr, uint width, uint8_t *buf)
{
    uint8_t tbuf[2];

    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

    if (addr & 1) {
        /* Handle odd start address */
        if (ee_read(addr >> 1, tbuf, 1))
            return (RC_FAILURE);
        *(buf++) = tbuf[1];
        addr++;
        width--;
    }

    /* Handle main body of data */
    if (ee_read(addr >> 1, buf, width >> 1))
        return (RC_FAILURE);

    if (width & 1) {
        /* Handle odd trailing byte */
        buf  += (width & ~1);
        addr += (width & ~1);
        if (ee_read(addr >> 1, tbuf, 1))
            return (RC_FAILURE);
        *buf = tbuf[0];
    }

    return (RC_SUCCESS);
}

rc_t
prom_read(uint32_t addr, uint width, void *bufp)
{
    uint8_t *buf = (uint8_t *) bufp;

    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

#undef DEBUG_PROM_READ
#ifdef DEBUG_PROM_READ
    int pos;
    for (pos = 0; pos < width; pos++)
        buf[pos] = (uint8_t) (pos + addr);
    return (RC_SUCCESS);
#endif

    ee_enable();

    /* Handle 32-bit mode separate from 16-bit modes */
    if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP))
        return (prom_read_32(addr, width, buf));
    else
        return (prom_read_16(addr, width, buf));
}

static rc_t
prom_write_16(uint32_t addr, uint width, uint8_t *buf)
{
    uint8_t tbuf[2];

    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

    if (addr & 1) {
        /* Handle odd start address */
        if (ee_read(addr >> 1, tbuf, 1))
            return (RC_FAILURE);
        tbuf[1] = *buf;
        if (ee_write(addr >> 1, tbuf, 1))
            return (RC_FAILURE);
        buf++;
        addr++;
        width--;
    }

    /* Handle main body of data */
    if (ee_write(addr >> 1, buf, width >> 1))
        return (RC_FAILURE);

    if (width & 1) {
        /* Handle odd trailing byte */
        buf  += width - 1;
        addr += width;
        if (ee_read(addr >> 1, tbuf, 1))
            return (RC_FAILURE);
        tbuf[0] = *buf;
        if (ee_write(addr >> 1, tbuf, 1))
            return (RC_FAILURE);
    }

    return (RC_SUCCESS);
}

static rc_t
prom_write_32(uint32_t addr, uint width, uint8_t *buf)
{
    uint8_t tbuf[4];  // One 32-bit flash word

    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

    if (addr & 3) {
        /* Handle odd start address */
        uint copylen = 4 - (addr & 3);

        if (ee_read(addr >> 2, tbuf, 1))
            return (RC_FAILURE);
        if (copylen > width)
            copylen = width;
        memcpy(tbuf + (addr & 3), buf, copylen);
        if (ee_write(addr >> 2, tbuf, 1))
            return (RC_FAILURE);
        addr  += copylen;
        buf   += copylen;
        width -= copylen;
    }

    /* Handle main body of data */
    if (ee_write(addr >> 2, buf, width >> 2))
        return (RC_FAILURE);

    /* Handle trailing byte(s) */
    if (width & 3) {
        addr += width;
        buf  += (width & ~3);
        if (ee_read(addr >> 2, tbuf, 1))
            return (RC_FAILURE);
        memcpy(tbuf, buf, width & 3);
        if (ee_write(addr >> 2, tbuf, 1))
            return (RC_FAILURE);
    }

    return (RC_SUCCESS);
}

rc_t
prom_write(uint32_t addr, uint width, void *bufp)
{
    rc_t rc;
    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

    ee_enable();
    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, 1);  // Write LED on
    if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP))
        rc = prom_write_32(addr, width, bufp);
    else
        rc = prom_write_16(addr, width, bufp);
    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, 0);  // Write LED off
    return (rc);
}

rc_t
prom_erase(uint mode, uint32_t addr, uint32_t len)
{
#define DO_PROM_ERASE
#ifdef DO_PROM_ERASE
    rc_t rc;
    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

    ee_enable();
    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, 1);  // Write LED on
    if ((ee_mode == EE_MODE_32) || (ee_mode == EE_MODE_32_SWAP))
        rc = ee_erase(mode, addr >> 2, len >> 2, 1);
    else
        rc = ee_erase(mode, addr >> 1, len >> 1, 1);
    gpio_setv(FLASH_OEWE_PORT, FLASH_OEWE_PIN, 0);  // Write LED off
    return (rc);
#else
    return (RC_SUCCESS);
#endif
}

void
prom_cmd(uint32_t addr, uint32_t cmd)
{
    if (warn_amiga_not_in_reset())
        return;

    ee_enable();
    ee_cmd(addr, cmd);
}

rc_t
prom_id(void)
{
    uint32_t part1;
    uint32_t part2;

    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

    ee_enable();
    ee_id(&part1, &part2);

    switch (ee_mode) {
        case EE_MODE_16_LOW:
            if (!board_is_ks16) {
                printf("%08lx %s\n", part1, ee_id_string(part1));
                break;
            }
            /* Kicksmash16 has two 16-bit flash chips */
            /* FALLTHROUGH */
        case EE_MODE_32:
        case EE_MODE_32_SWAP:
            printf("%08lx %08lx %s %s\n",
                   part1, part2, ee_id_string(part1), ee_id_string(part2));
            break;
    }
    return (RC_SUCCESS);
}

/*
 * getchar_wait() waits up to the specified number of milliseconds for a
 *                character from the host. Returns -1 on timeout.
 */
static int
getchar_wait(uint msec)
{
    int      ch;
    uint64_t timeout = timer_tick_plus_msec(msec);

    while ((ch = getchar()) == -1)
        if (timer_tick_has_elapsed(timeout))
            break;

    return (ch);
}

static rc_t
check_crc(uint32_t crc, uint spos, uint epos)
{
    int      ch;
    int      puts_rc;
    rc_t     rc = RC_SUCCESS;
    char     errbuf[80];
    size_t   pos;
    uint32_t compcrc;

    for (pos = 0; pos < sizeof (compcrc); pos++) {
        ch = getchar_wait(1000);
        if (ch == -1) {
            sprintf(errbuf, "Receive timeout waiting for CRC %08lx at 0x%x\n",
                   crc, epos);
            rc = RC_TIMEOUT;
            break;
        }
        ((uint8_t *)&compcrc)[pos] = ch;
    }
    if ((rc == RC_SUCCESS) && (crc != compcrc)) {
        sprintf(errbuf, "Received CRC %08lx doesn't match %08lx at 0x%x-0x%x\n",
               compcrc, crc, spos, epos);
        rc = RC_FAILURE;
    }

    puts_rc = puts_binary(&rc, 1);
    if (rc != RC_SUCCESS) {
        printf("%s", errbuf);
    } else if (puts_rc != 0) {
        rc = RC_TIMEOUT;
    }
    return (rc);
}

static int
check_rc(uint pos)
{
    /*
     * Allow the host up to 1 second to send the status byte. A shorter
     * wait (this was 200 ms) can expire if the host PC stalls briefly,
     * which fails the EEPROM read or verify.
     */
    int ch = getchar_wait(1000);
    if (ch == -1) {
        printf("Receive timeout waiting for rc at 0x%x\n", pos);
        return (RC_TIMEOUT);
    }
    if (ch != 0) {
        printf("Remote sent error %d at 0x%x\n", ch, pos);
        return (RC_FAILURE);
    }
    return (RC_SUCCESS);
}

/*
 * prom_read_binary() reads data from an EEPROM and writes it to the host.
 *                    Every 256 bytes, a rolling CRC value is expected back
 *                    from the host.
 */
rc_t
prom_read_binary(uint32_t addr, uint32_t len)
{
    rc_t     rc;
    __attribute__((aligned(16)))
    uint8_t  buf[256];
    uint32_t crc = 0;
    uint     crc_next = DATA_CRC_INTERVAL;
    uint32_t cap_pos[4];
    uint     cap_count = 0;
    uint     cap_prod  = 0;  // producer
    uint     cap_cons  = 0;  // consumer
    uint     pos = 0;

    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

    ee_enable();
    while (len > 0) {
        uint32_t tlen = sizeof (buf);
        if (tlen > len)
            tlen = len;
        if (tlen > crc_next)
            tlen = crc_next;
        rc = prom_read(addr, tlen, buf);
        if (puts_binary(&rc, 1)) {
            printf("Status send timeout at %lx\n", addr + pos);
            return (RC_TIMEOUT);
        }
        if (rc != RC_SUCCESS)
            return (rc);
        if (puts_binary(buf, tlen)) {
            printf("Data send timeout at %lx\n", addr + pos);
            return (RC_TIMEOUT);
        }

        crc = crc32(crc, buf, tlen);
        crc_next -= tlen;
        addr     += tlen;
        len      -= tlen;
        pos      += tlen;

        if (cap_count >= ARRAY_SIZE(cap_pos)) {
            /* Verify received RC */
            cap_count--;
            if (check_rc(cap_pos[cap_cons]))
                return (RC_FAILURE);
            if (++cap_cons >= ARRAY_SIZE(cap_pos))
                cap_cons = 0;
        }

        if (crc_next == 0) {
            /* Send and record the current CRC value */
            if (puts_binary(&crc, sizeof (crc))) {
                printf("Data send CRC timeout at %lx\n", addr + pos);
                return (RC_TIMEOUT);
            }
            cap_pos[cap_prod] = pos;
            if (++cap_prod >= ARRAY_SIZE(cap_pos))
                cap_prod = 0;
            cap_count++;
            crc_next = DATA_CRC_INTERVAL;
        }
        led_poll();  // Blink power LED if it needs to be blinked
    }
    if (crc_next != DATA_CRC_INTERVAL) {
        /* Send CRC for last partial segment */
        if (puts_binary(&crc, sizeof (crc)))
            return (RC_TIMEOUT);
    }

    /* Verify trailing CRC packets */
    cap_prod += ARRAY_SIZE(cap_pos) - cap_count;
    if (cap_prod >= ARRAY_SIZE(cap_pos))
        cap_prod -= ARRAY_SIZE(cap_pos);

    while (cap_count-- > 0) {
        if (check_rc(cap_pos[cap_cons]))
            return (1);
        if (++cap_cons >= ARRAY_SIZE(cap_pos))
            cap_cons = 0;
    }

    if (crc_next != DATA_CRC_INTERVAL) {
        /* Verify CRC for last partial segment */
        if (check_rc(pos))
            return (RC_FAILURE);
    }
    return (RC_SUCCESS);
}

/*
 * prom_write_binary() takes binary input from an application via the serial
 *                     console and writes that to the EEPROM. Every 256 bytes,
 *                     a rolling 8-bit CRC value is sent back to the host.
 *                     This is so the host knows that the data was received
 *                     correctly. Incorrectly received data will still be
 *                     written to the EEPROM.
 */
rc_t
prom_write_binary(uint32_t addr, uint32_t len)
{
    uint8_t  buf[128];
    int      ch;
    rc_t     rc;
    uint64_t timeout;
    uint32_t crc = 0;
    uint32_t saddr = addr;
    uint     crc_next = DATA_CRC_INTERVAL;

    if (warn_amiga_not_in_reset())
        return (RC_BUSY);

    ee_enable();
    while (len > 0) {
        uint32_t tlen    = len;
        uint32_t rem     = addr & (sizeof (buf) - 1);
        uint32_t pos;
        uint8_t *ptr = buf;

        if (tlen > sizeof (buf) - rem)
            tlen = sizeof (buf) - rem;

        timeout = timer_tick_plus_msec(1000);
        for (pos = 0; pos < tlen; pos++) {
            while ((ch = getchar()) == -1)
                if (timer_tick_has_elapsed(timeout)) {
                    printf("Data receive timeout at %lx\n", addr + pos);
                    rc = RC_TIMEOUT;
                    goto fail_send;
                }
            timeout = timer_tick_plus_msec(1000);
            *(ptr++) = ch;
            crc = crc32(crc, ptr - 1, 1);
            if (--crc_next == 0) {
                rc = check_crc(crc, saddr, addr + pos + 1);
                if (rc != RC_SUCCESS)
                    goto fail_send;

                crc_next = DATA_CRC_INTERVAL;
                saddr = addr + pos + 1;
            }
        }
#define DO_PROM_WRITE
#ifdef DO_PROM_WRITE
        rc = prom_write(addr, tlen, buf);
        if (rc != RC_SUCCESS)
            goto fail_send;
#elif 0
        {
            uint cur;
            for (cur = 0; cur < tlen; cur += 4) {
                uint32_t maddr = addr & 0x7ffff;
                uint32_t value = __builtin_bswap32(*(uint32_t *) (buf + cur));
                if (value != maddr + cur) {
                    printf("Bad value %08lx at %lx, expected %08lx\n",
                           value, addr + cur, maddr + cur);
                    rc = RC_FAILURE;
                    goto fail_send;
                }
            }
        }
#endif
        addr += tlen;
        len  -= tlen;
        led_poll();  // Blink power LED if it needs to be blinked
    }
    if (crc_next != DATA_CRC_INTERVAL) {
        rc = check_crc(crc, saddr, addr);
    } else {
        rc = RC_SUCCESS;
    }
fail_send:
    if (puts_binary(&rc, 1)) {
        if (rc == RC_SUCCESS)
            rc = RC_TIMEOUT;
        timeout = timer_tick_plus_msec(2000);
        while (!timer_tick_has_elapsed(timeout))
            (void) getchar();       // Discard input
    }
    return (rc);
}

rc_t
prom_test(void)
{
    return (ee_test());
}

void
prom_show_mode(void)
{
    const char *mode;

    switch (config.ee_mode) {
        case EE_MODE_32:
            mode = "32-bit";
            break;
        case EE_MODE_16_LOW:
            mode = "16-bit low";
            break;
        case EE_MODE_AUTO:
            mode = "auto";
            break;
        case EE_MODE_32_SWAP:
            mode = "32-bit swap";
            break;
        default:
            mode = "unknown";
            break;
    }
    printf("%d = %s", config.ee_mode, mode);

    if (config.ee_mode == EE_MODE_AUTO) {
        switch (ee_mode) {
            case 0:
                mode = "32-bit";
                break;
            case 1:
                mode = "16-bit low";
                break;
            case 3:
                mode = "auto";
                break;
            case 4:
                mode = "32-bit swap";
                break;
            default:
                mode = "unknown";
                break;
        }
        printf(" (%s)", mode);
    }
}

void
prom_mode(uint mode)
{
    ee_disable();
    if (mode != EE_MODE_AUTO)
        ee_set_mode(mode);
    if (config.ee_mode != mode) {
        config.ee_mode = mode;
        config_updated();
    }
}
