/*
 * smash_flash_cli
 * ---------------
 * Flash read, write, verify, and erase commands for the smash utility.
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
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <clib/dos_protos.h>
#include <dos/dos.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include "smash_cmd.h"
#include "sm_msg.h"
#include "cpu_control.h"
#include "smash.h"
#include "smash_flash.h"
#include "smash_flash_cli.h"

static const char cmd_read_options[] =
    "smash read options\n"
    "   addr <hex>   starting address (-a)\n"
    "   bank <num>   flash bank on which to operate (-b)\n"
    "   dump         save hex/ASCII instead of binary (-d)\n"
    "   file <name>  file where to save content (-f)\n"
    "   len <hex>    length to read in bytes (-l)\n"
    "   swap <mode>  byte swap mode (auto, 1032, 2301, 3210) (-s)\n"
    "   yes          skip prompt (-y)\n";

static const char cmd_write_options[] =
    "smash write options\n"
    "   addr <hex>   starting address (-a)\n"
    "   bank <num>   flash bank on which to operate (-b)\n"
    "   cons         conservative flash write timing mode (-C)\n"
//  "   dump         save hex/ASCII instead of binary (-d)\n"
    "   file <name>  file from which to read (-f)\n"
    "   len <hex>    length to program in bytes (-l)\n"
    "   swap <mode>  byte swap mode (auto, 1032, 2301, 3210) (-s)\n"
    "   yes          skip prompt (-y)\n";

static const char cmd_verify_options[] =
    "smash verify options\n"
    "   addr <hex>   starting address (-a)\n"
    "   bank <num>   flash bank on which to operate (-b)\n"
//  "   dump         save hex/ASCII instead of binary (-d)\n"
    "   file <name>  file to verify against (-f)\n"
    "   len <hex>    length to read in bytes (-l)\n"
    "   swap <mode>  byte swap mode (auto, 1032, 2301, 3210) (-s)\n"
    "   yes          skip prompt (-y)\n";

static const char cmd_erase_options[] =
    "smash erase options\n"
    "   addr <hex>   starting address (-a)\n"
    "   bank <num>   flash bank on which to operate (-b)\n"
    "   len <hex>    length to erase in bytes (-l)\n"
    "   yes          skip prompt (-y)\n";

long_to_short_t long_to_short_erase[] = {
    { "-a", "addr" },
    { "-b", "bank" },
    { "-d", "debug" },
    { "-h", "?" },
    { "-h", "help" },
    { "-l", "len" },
    { "-l", "length" },
    { "-y", "yes" },
};

long_to_short_t long_to_short_readwrite[] = {
    { "-a", "addr" },
    { "-b", "bank" },
    { "-C", "cons" },
    { "-C", "conservative" },
    { "-D", "debug" },
    { "-d", "dump" },
    { "-f", "file" },
    { "-h", "?" },
    { "-h", "help" },
    { "-l", "len" },
    { "-l", "length" },
    { "-s", "swap" },
    { "-y", "yes" },
    { "-r", "read" },
    { "-v", "verify" },
    { "-w", "write" },
};

/*
 * are_you_sure() prompts the user to confirm that an operation is intended.
 *
 * @param  [in]  None.
 *
 * @return       TRUE  - User has confirmed (Y).
 * @return       FALSE - User has denied (N).
 */
int
are_you_sure(const char *prompt)
{
    int ch;
ask_again:
    printf("%s - are you sure? (y/n) ", prompt);
    fflush(stdout);
    while ((ch = getchar()) != EOF) {
        if (is_user_abort())
            return (FALSE);
        if ((ch == 'y') || (ch == 'Y'))
            return (TRUE);
        if ((ch == 'n') || (ch == 'N'))
            return (FALSE);
        if (!isspace(ch) && (ch != '\n'))
            goto ask_again;
    }
    return (FALSE);
}

static uint
get_file_size(const char *filename)
{
    /* Examine() requires a longword-aligned FileInfoBlock */
    static struct FileInfoBlock fb __attribute__((aligned(4)));
    BPTR lock;
    fb.fib_Size = VALUE_UNASSIGNED;
    lock = Lock(filename, ACCESS_READ);
    if (lock == 0L) {
        printf("Lock %s failed\n", filename);
        return (VALUE_UNASSIGNED);
    }
    if (Examine(lock, &fb) == 0) {
        printf("Examine %s failed\n", filename);
        UnLock(lock);
        return (VALUE_UNASSIGNED);
    }
    UnLock(lock);
    return (fb.fib_Size);
}

#define SWAPMODE_AUTO  0xAAAA  // Automatic 32-bit ROM swapping

#define SWAP_TO_ROM    0  // Bytes originated in a file (to be written in ROM)
#define SWAP_FROM_ROM  1  // Bytes originated in ROM (to be written to a file)

/*
 * detect_swapmode() determines the byte swap operation to perform on a ROM
 *                   image when one of the automatic swap mode
 *                   (SWAPMODE_AUTO) has been requested.
 *                   The operation is chosen from the Kickstart ROM header
 *                   at the start of the image, so this function must only
 *                   be called once for an image, with the first bytes of
 *                   that image. The swap mode which is returned is then
 *                   used with execute_swapmode() for all of the image.
 *
 * @param  [in]  buf      - First four bytes of the ROM image.
 * @param  [in]  dir      - Image swap direction (SWAP_TO_ROM or SWAP_FROM_ROM)
 * @param  [in]  swapmode - Requested swap mode (1032, 3210, auto, etc)
 * @return       Swap operation to perform (0123, 1032, 2301, or 3210).
 * @return       VALUE_UNASSIGNED - ROM image format was not recognized.
 */
static void execute_swapmode(uint8_t *buf, uint len, uint swapmode);

/*
 * is_rom_header() reports whether the four bytes are a known Amiga ROM
 *                 header in the order required for the swap direction.
 *                 512K Kickstart ROMs begin with 0x11144ef9 and 256K
 *                 ROMs begin with 0x11114ef9 (as read by the Amiga CPU).
 *                 DiagROM begins with 0x11144447 (or 0x612e4447 for
 *                 2.x beta).
 */
static int
is_rom_header(const uint8_t *buf, uint dir)
{
    static const uint32_t hdrs[] = {
        0x11144ef9,  // 512K Kickstart (2.04+, ROM Switcher)
        0x11114ef9,  // 256K Kickstart (1.3, Logica-Dialoga, AROS)
        0x11144447,  // DiagROM 2.x
        0x612e4447,  // DiagROM 2.x Beta
    };
    uint32_t val;
    uint     pos;

    if (dir == SWAP_TO_ROM)
        val = ((uint32_t) buf[3] << 24) | (buf[2] << 16) |
              (buf[1] << 8) | buf[0];
    else
        val = ((uint32_t) buf[0] << 24) | (buf[1] << 16) |
              (buf[2] << 8) | buf[3];

    for (pos = 0; pos < ARRAY_SIZE(hdrs); pos++)
        if (val == hdrs[pos])
            return (1);
    return (0);
}

static uint
detect_swapmode(const uint8_t *buf, uint dir, uint swapmode)
{
    static const uint16_t modes[] = { 123, 3210, 2301, 1032 };
    uint8_t tbuf[4];
    uint    pos;

    if (swapmode != SWAPMODE_AUTO)
        return (swapmode);  // Not an automatic mode

    for (pos = 0; pos < ARRAY_SIZE(modes); pos++) {
        memcpy(tbuf, buf, sizeof (tbuf));
        execute_swapmode(tbuf, sizeof (tbuf), modes[pos]);
        if (is_rom_header(tbuf, dir)) {
            if (modes[pos] != 123)
                printf("Swap mode %u\n", modes[pos]);
            return (modes[pos]);
        }
    }

    printf("Unrecognized Amiga ROM format: %02x %02x %02x %02x\n"
           "Specify the swap mode (0123, 1032, 2301, or 3210)\n",
           buf[0], buf[1], buf[2], buf[3]);
    return (VALUE_UNASSIGNED);
}

/*
 * execute_swapmode() swaps bytes in the specified buffer according to the
 *                    specified swap operation. An automatic swap mode must
 *                    first be converted to a swap operation by
 *                    detect_swapmode().
 *
 * @param  [io]  buf      - Buffer to modify.
 * @param  [in]  len      - Length of data in the buffer.
 * @param  [in]  swapmode - Swap operation to perform (0123, 3210, etc)
 * @return       None.
 */
static void
execute_swapmode(uint8_t *buf, uint len, uint swapmode)
{
    uint    pos;
    uint8_t temp;

    switch (swapmode) {
        case 0:
        case 123:
        case 0123:
        default:
            return;  // Normal (no swap)
        case 1032:
            /* Swap adjacent bytes in 16-bit words */
            for (pos = 0; pos + 1 < len; pos += 2) {
                temp         = buf[pos + 0];
                buf[pos + 0] = buf[pos + 1];
                buf[pos + 1] = temp;
            }
            return;
        case 2301:
            /* Swap adjacent (16-bit) words */
            for (pos = 0; pos + 3 < len; pos += 4) {
                temp         = buf[pos + 0];
                buf[pos + 0] = buf[pos + 2];
                buf[pos + 2] = temp;
                temp         = buf[pos + 1];
                buf[pos + 1] = buf[pos + 3];
                buf[pos + 3] = temp;
            }
            return;
        case 3210:
            /* Swap bytes in 32-bit longs */
            for (pos = 0; pos + 3 < len; pos += 4) {
                temp         = buf[pos + 0];
                buf[pos + 0] = buf[pos + 3];
                buf[pos + 3] = temp;
                temp         = buf[pos + 1];
                buf[pos + 1] = buf[pos + 2];
                buf[pos + 2] = temp;
            }
            return;
    }
}

/*
 * Progress state for erase_progress()
 */
typedef struct {
    uint dot_count;   // Chunks since the last dot was printed
    uint dot_iters;   // Chunks per dot
    uint tlen;        // Bytes not yet counted toward a chunk
    uint last_done;   // Bytes complete at the previous call
} erase_progress_t;

/*
 * erase_progress() prints a dot for every dot_iters chunks of MAX_CHUNK
 * bytes erased, and stops the erase if the user has pressed ^C.
 */
static uint
erase_progress(uint done, uint total, void *arg)
{
    erase_progress_t *ep = arg;
    (void) total;

    ep->tlen += done - ep->last_done;
    ep->last_done = done;
    if (ep->tlen >= MAX_CHUNK) {
        while (ep->tlen >= MAX_CHUNK) {
            ep->tlen -= MAX_CHUNK;
            if (++ep->dot_count == ep->dot_iters) {
                ep->dot_count = 0;
                printf(".");
            }
        }
        fflush(stdout);
    }
    if (is_user_abort())
        return (2);
    return (0);
}

static int
erase_flash(uint bank, uint addr, uint len, uint flag_yes)
{
    bank_info_t info;
    uint        rc;
    uint        rlen;
    uint        bank_sub;
    uint        bank_size;
    uint32_t    flash_dev1;
    uint32_t    flash_dev2;
    uint        dot_max;
    uint        mode = 0;
    uint64_t    time_start;
    uint64_t    time_end;
    erase_progress_t ep;
    const chip_blocks_t *cb;

    rc = send_cmd(KS_CMD_BANK_INFO, NULL, 0, &info, sizeof (info), &rlen);
    if (rc != 0) {
        printf("Failed to get bank information: %s\n", smash_err(rc));
        return (rc);
    }

    bank_sub  = info.bi_merge[bank] & 0x0f;
    bank_size = ((info.bi_merge[bank] + 0x10) & 0xf0) << 15;  // size in bytes
    if (bank_sub != 0) {
        printf("Bank %u is part of a merged bank, but is not the "
               "first (use %u)\n", bank, bank - bank_sub);
        return (1);
    }

    if (addr >= bank_size) {
        /* Without this, the erase would land in the following bank */
        printf("Address 0x%x is beyond the end of the bank (size 0x%x)\n",
               addr, bank_size);
        return (1);
    }
    if (len == VALUE_UNASSIGNED) {
        /* Get length from size of bank */
        len = bank_size - addr;
    } else if (len == 0) {
        /* A zero length would compute an end address before the start */
        printf("Nothing to erase (length is 0)\n");
        return (1);
    } else if (len > bank_size) {
        printf("Specified length 0x%x is greater than bank size 0x%x\n",
               len, bank_size);
        return (1);
    } else if (len > bank_size - addr) {  // No 32-bit overflow of addr + len
        printf("Specified address + length (0x%x) overflows bank (size 0x%x)\n",
               addr + len, bank_size);
        return (1);
    }

    /* Acquire flash id to get block erase zones */
    rc = smash_flash_id(&flash_dev1, &flash_dev2, &mode);
    if (rc != 0) {
        printf("Flash id failure (%s)\n", smash_err(rc));
        return (rc);
    }
    if (flag_debug) {
        if (mode == 16)
            printf("    %08x %s", flash_dev1, ee_id_string(flash_dev1));
        else
            printf("    %08x %08x %s %s", flash_dev1, flash_dev2,
                   ee_id_string(flash_dev1), ee_id_string(flash_dev2));
        printf(" (%u-bit mode)\n", mode);
    }

    switch (flash_layout(flash_dev1, flash_dev2, mode, &cb)) {
        case FLASH_LAYOUT_OK:
            break;
        case FLASH_LAYOUT_UNKNOWN1:
            printf("Failed to identify device 1 (%08x)\n", flash_dev1);
            return (MSG_STATUS_BAD_DATA);
        case FLASH_LAYOUT_UNKNOWN2:
            printf("Failed to identify device 2 (%08x)\n", flash_dev2);
            return (MSG_STATUS_BAD_DATA);
        default:
            printf("    Failure: flash device IDs are not compatible "
                   "(%08x %08x)\n", flash_dev1, flash_dev2);
            return (MSG_STATUS_BAD_DATA);
    }

    if (flag_debug)
        printf("pre saddr=%x len=%x\n", bank * ROM_WINDOW_SIZE + addr, len);

    /* Expand the area to whole erase blocks */
    flash_erase_bounds(cb, bank, &addr, &len);

    printf("Erase bank=%u addr=%x len=%x\n", bank, addr, len);
    if ((!flag_yes) && (!are_you_sure("Proceed"))) {
        return (1);
    }

    memset(&ep, 0, sizeof (ep));
    ep.dot_iters = 1;
    dot_max = (len + MAX_CHUNK - 1) / MAX_CHUNK;
    while (dot_max > 50) {
        dot_max >>= 1;
        ep.dot_iters <<= 1;
    }
    printf("Progress [%*s]\rProgress [", dot_max, "");
    fflush(stdout);

    time_start = smash_time();

    rc = flash_erase_range(cb, bank, addr, len, erase_progress, &ep);
    if (rc == 2) {
        return (rc);  // User abort
    } else if (rc != 0) {
        printf("\nKicksmash failure (%s)\n", smash_err(rc));
    } else {
        while (ep.tlen >= MAX_CHUNK) {
            ep.tlen -= MAX_CHUNK;
            if (++ep.dot_count == ep.dot_iters) {
                ep.dot_count = 0;
                printf(".");
            }
        }
        time_end = smash_time();
        printf("]\nErase complete in ");
        print_us_diff(time_start, time_end);
    }
    return (rc);
}

/*
 * probe_swapmode() converts an automatic swap mode (SWAPMODE_AUTO) to
 *                  the swap operation to use for an entire read, write,
 *                  or verify. The ROM header at the start of the image
 *                  is probed once, here. Following chunks of the image
 *                  do not start with a ROM header, so they must not be
 *                  probed.
 *
 *                  A read probes the image which is in flash. A write or
 *                  verify probes the image which is in the file.
 *
 * @param  [in]  readmode - Non-zero if flash is being read to a file.
 * @param  [in]  filename - File to probe when not reading from flash.
 * @param  [in]  bank     - Flash bank to probe when reading from flash.
 * @param  [in]  addr     - Starting address within the flash bank.
 * @param  [in]  swapmode - Requested swap mode (0123, 3210, auto, etc)
 * @return       Swap operation to perform (0123, 1032, 2301, or 3210).
 * @return       VALUE_UNASSIGNED - failure, or ROM image was not recognized.
 */
static uint
probe_swapmode(uint readmode, const char *filename, uint bank, uint addr,
               uint swapmode)
{
    uint32_t hdr = 0;  // read_from_flash() copies 32-bit values
    uint     rc;

    if (swapmode != SWAPMODE_AUTO)
        return (swapmode);  // Not an automatic mode

    if (readmode) {
        /* The ROM header is at the start of the (first) bank */
        (void) addr;
        rc = read_from_flash(bank, 0, &hdr, sizeof (hdr));
        if (rc != 0) {
            printf("Kicksmash failure (%s)\n", smash_err(rc));
            return (VALUE_UNASSIGNED);
        }
    } else {
        FILE *file = fopen(filename, "r");
        int   bytes;

        if (file == NULL) {
            printf("Failed to open \"%s\", for read\n", filename);
            return (VALUE_UNASSIGNED);
        }
        bytes = fread(&hdr, 1, sizeof (hdr), file);
        fclose(file);
        if (bytes < (int) sizeof (hdr)) {
            printf("Failed to read %u bytes from %s\n",
                   (uint) sizeof (hdr), filename);
            return (VALUE_UNASSIGNED);
        }
    }
    swapmode = detect_swapmode((uint8_t *) &hdr, SWAP_FROM_ROM, swapmode);
    if ((swapmode == VALUE_UNASSIGNED) && readmode) {
        /*
         * A bank which is blank or does not hold a Kickstart image
         * can still be read (backed up). Copy it as-is.
         */
        printf("Reading without byte swap (swap 0123)\n");
        swapmode = 123;
    }
    return (swapmode);
}

/*
 * cmd_readwrite
 * -------------
 * Read from flash and write to file or read from file and write to flash.
 */
int
cmd_readwrite(int argc, char *argv[])
{
    bank_info_t info;
    const char *ptr;
    const char *filename = NULL;
    uint64_t    time_start;
    uint64_t    time_end;
    int         arg;
    int         pos;
    int         bytes;
    uint        flag_dump = 0;
    uint        addr = VALUE_UNASSIGNED;
    uint        bank = VALUE_UNASSIGNED;
    uint        len  = VALUE_UNASSIGNED;
    uint        start_addr;
    uint        start_bank;
    uint        start_len;
    uint        orig_addr;
    uint        file_is_stdio = 0;
    uint        rlen;
    uint        rc = 1;
    uint        bank_sub;
    uint        bank_size;
    FILE       *file = NULL;
    uint        swapmode = SWAPMODE_AUTO;  // auto swap
    uint        writemode = 0;
    uint        verifymode = 0;
    uint        readmode = 0;
    uint        dot_count = 1;
    uint        dot_iters = 1;
    uint        dot_max;
    uint8_t    *buf;
    uint8_t    *vbuf = NULL;

    /* First Just determine the read/write/verify mode */
    for (arg = 0; arg < argc; arg++) {
        ptr = long_to_short(argv[arg], long_to_short_readwrite,
                            ARRAY_SIZE(long_to_short_readwrite));
        if (*ptr == '-') {
            for (++ptr; *ptr != '\0'; ptr++) {
                switch (*ptr) {
                    case 'r':  // read
                        readmode = 1;
                        break;
                    case 'v':  // verify
                        verifymode = 1;
                        break;
                    case 'w':  // write
                        writemode = 1;
                        break;
                }
            }
        }
    }

    for (arg = 1; arg < argc; arg++) {
        ptr = long_to_short(argv[arg], long_to_short_readwrite,
                            ARRAY_SIZE(long_to_short_readwrite));
        if (*ptr == '-') {
            for (++ptr; *ptr != '\0'; ptr++) {
                switch (*ptr) {
                    case 'a':  // addr
                        if (++arg >= argc) {
                            printf("smash %s %s requires an option\n",
                                   argv[0], ptr);
                            goto usage;
                        }
                        pos = 0;
                        if ((sscanf(argv[arg], "%x%n", &addr, &pos) != 1) ||
                            (pos == 0) || (argv[arg][pos] != '\0')) {
                            printf("Invalid argument \"%s\" for %s %s\n",
                                   argv[arg], argv[0], ptr);
                            goto usage;
                        }
                        break;
                    case 'b':  // bank
                        if (++arg >= argc) {
                            printf("smash %s %s requires an option\n",
                                   argv[0], ptr);
                            goto usage;
                        }
                        pos = 0;
                        if ((sscanf(argv[arg], "%x%n", &bank, &pos) != 1) ||
                            (pos == 0) || (argv[arg][pos] != '\0') ||
                            (bank >= ROM_BANKS)) {
                            printf("Invalid argument \"%s\" for %s %s\n",
                                   argv[arg], argv[0], ptr);
                            goto usage;
                        }
                        break;
                    case 'C':  // conservative
                        flag_conservative_mode ^= 1;
                        break;
                    case 'D':  // debug
                        flag_debug++;
                        break;
                    case 'd':  // dump
                        flag_dump++;
                        break;
                    case 'f':  // file
                        if (++arg >= argc) {
                            printf("smash %s %s requires an option\n",
                                   argv[0], ptr);
                            goto usage;
                        }
                        filename = argv[arg];
                        if (strcmp(filename, "-") == 0)
                            file_is_stdio++;
                        break;
                    case 'h':  // help
                        rc = 0;
usage:
                        if (writemode)
                            printf("%s", cmd_write_options);
                        else if (readmode)
                            printf("%s", cmd_read_options);
                        else
                            printf("%s", cmd_verify_options);
                        return (rc);
                    case 'l':  // length
                        if (++arg >= argc) {
                            printf("smash %s %s requires an option\n",
                                   argv[0], ptr);
                            goto usage;
                        }
                        pos = 0;
                        if ((sscanf(argv[arg], "%x%n", &len, &pos) != 1) ||
                            (pos == 0) || (argv[arg][pos] != '\0')) {
                            printf("Invalid argument \"%s\" for %s %s\n",
                                   argv[arg], argv[0], ptr);
                            goto usage;
                        }
                        break;
                    case 's':  // swap
                        if (++arg >= argc) {
                            printf("smash %s %s requires an option\n",
                                   argv[0], ptr);
                            goto usage;
                        }
                        if (strcasecmp(argv[arg], "auto") == 0) {
                            swapmode = SWAPMODE_AUTO;
                            break;
                        }
                        pos = 0;
                        if ((sscanf(argv[arg], "%u%n", &swapmode, &pos) != 1) ||
                            (pos == 0) || (argv[arg][pos] != '\0') ||
                            ((swapmode != 123) && (swapmode != 1032) &&
                             (swapmode != 2301) && (swapmode != 3210))) {
                            printf("Invalid argument \"%s\" for %s %s\n",
                                   argv[arg], argv[0], ptr);
                            printf("Use auto, 0123, 1032, 2301, or 3210\n");
                            return (1);
                        }
                        break;
                    case 'v':  // verify
                        verifymode++;
                        break;
                    case 'y':  // yes
                        flag_yes++;
                        break;
                    default:
                        printf("Unknown argument %s \"-%s\"\n",
                               argv[0], ptr);
                        goto usage;
                }
            }
        } else {
            printf("Unknown argument %s \"%s\"\n",
                   argv[0], ptr);
            goto usage;
        }
    }
    if (filename == NULL) {
        if (flag_dump) {
            file_is_stdio++;
            filename = "-";
        } else {
            printf("You must supply a filename");
            if (readmode)
                printf(" or - for stdout");
            printf("\n");
            goto usage;
        }
    }
    if (bank == VALUE_UNASSIGNED) {
        printf("You must supply a bank number\n");
        goto usage;
    }
    if (flag_dump && !file_is_stdio) {
        printf("Can only dump ASCII text to stdout\n");
        return (1);
    }
    if (addr == VALUE_UNASSIGNED)
        addr = 0;

    rc = send_cmd(KS_CMD_BANK_INFO, NULL, 0, &info, sizeof (info), &rlen);
    if (rc != 0) {
        printf("Failed to get bank information: %d %s\n",
               rc, smash_err(rc));
        return (rc);
    }
    bank_sub  = info.bi_merge[bank] & 0x0f;
    bank_size = ((info.bi_merge[bank] + 0x10) & 0xf0) << 15;  // size in bytes
    if (bank_sub != 0) {
        printf("Bank %u is part of a merged bank, but is not the "
               "first (use %u)\n", bank, bank - bank_sub);
        return (1);
    }

    if (addr >= bank_size) {
        printf("Address 0x%x is beyond the end of the bank (size 0x%x)\n",
               addr, bank_size);
        return (1);
    }
    if (writemode && ((addr & 3) != 0)) {
        /* Flash is programmed in 32-bit units */
        printf("Write address 0x%x must be a multiple of 4\n", addr);
        return (1);
    }
    if (len == VALUE_UNASSIGNED) {
        if (readmode) {
            /* Get length from the remaining size of the bank */
            len = bank_size - addr;
        } else {
            /* Get length from size of file */
            len = get_file_size(filename);
            if (len == VALUE_UNASSIGNED) {
                return (1);
            }
        }
    }
    if (len == 0) {
        /* For write, erase_flash() can't handle a zero length */
        printf("Nothing to do (length is 0)\n");
        return (1);
    } else if (len > bank_size) {
        printf("Length 0x%x is greater than bank size 0x%x\n",
               len, bank_size);
        return (1);
    } else if (len > bank_size - addr) {  // No 32-bit overflow of addr + len
        printf("Length 0x%x + address overflows bank (size 0x%x)\n",
               addr + len, bank_size);
        return (1);
    }

    if ((!readmode || verifymode) && file_is_stdio) {
        printf("STDIO not supported for this mode\n");
        return (1);
    }

    if (writemode) {
        printf("Write bank=%u addr=%x len=%x from ", bank, addr, len);
        if (file_is_stdio)
            printf("stdin");
        else
            printf("file=\"%s\"", filename);
        printf("\n");
    } else {
        if (readmode)
            printf("Read");
        else
            printf("Verify");
        printf(" bank=%u addr=%x len=%x ", bank, addr, len);
        if (readmode)
            printf("to ");
        else
            printf("matches ");
        if (file_is_stdio)
            printf("stdout");
        else
            printf("file=\"%s\"", filename);
        if (flag_dump)
            printf(" (ASCII dump)");
        printf("\n");
    }

    /*
     * An automatic swap mode is converted here, once, to the swap operation
     * which is then used for every chunk of the read, write, and verify.
     */
    swapmode = probe_swapmode(readmode, filename, bank, addr, swapmode);
    if (swapmode == VALUE_UNASSIGNED)
        return (1);

    if ((!flag_yes) && (!file_is_stdio || (flag_dump && (len >= 0x1000))) &&
        (!are_you_sure("Proceed"))) {
        return (1);
    }

    buf = AllocMem(MAX_CHUNK, MEMF_PUBLIC);
    if (buf == NULL) {
        printf("Failed to allocate 0x%x bytes\n", MAX_CHUNK);
        return (1);
    }
    if (verifymode) {
        vbuf = AllocMem(MAX_CHUNK, MEMF_PUBLIC);
        if (vbuf == NULL) {
            printf("Failed to allocate 0x%x bytes\n", MAX_CHUNK);
            FreeMem(buf, MAX_CHUNK);
            return (1);
        }
    }

    if (file_is_stdio) {
        file = stdout;
    } else {
        char *filemode;
        if (writemode || !readmode)
            filemode = "r";
        else if (readmode && verifymode)
            filemode = "w+";
        else
            filemode = "w";

        file = fopen(filename, filemode);
        if (file == NULL) {
            printf("Failed to open \"%s\", for %s\n", filename,
                   readmode ? "write" : "read");
            rc = 1;
            goto fail_end;
        }
    }

    rc = 0;


    if (writemode) {
        /*
         * erase_flash() requires the first bank of a merged range and
         * the offset within that range, so it must be called before
         * bank and addr are converted to a ROM window bank below.
         */
        if (flag_yes || are_you_sure("Erase area before write")) {
            if (erase_flash(bank, addr, len, 1)) {
                rc = 1;
                goto fail_end;
            }
        }
    }

    orig_addr = addr;  // Offset within the (possibly merged) bank
    bank += addr / ROM_WINDOW_SIZE;
    addr &= (ROM_WINDOW_SIZE - 1);

    start_bank = bank;
    start_addr = addr;
    start_len = len;

    dot_max = (len + MAX_CHUNK - 1) / MAX_CHUNK;
    while (dot_max > 50) {
        dot_max >>= 1;
        dot_iters <<= 1;
    }
    if (readmode || writemode) {
        time_start = smash_time();
        dot_count = 0;
        if (!file_is_stdio) {
            printf("Progress [%*s]\rProgress [", dot_max, "");
            fflush(stdout);
        }
        while (len > 0) {
            uint xlen = len;
            if (xlen > MAX_CHUNK)
                xlen = MAX_CHUNK;
            if (xlen > ROM_WINDOW_SIZE - addr) {
                xlen = ROM_WINDOW_SIZE - addr;
            }

            if (writemode) {
                /* Read from file */
                bytes = fread(buf, 1, xlen, file);
                if (bytes < (int) xlen) {
                    printf("\nFailed to read %u bytes from %s\n",
                           xlen, filename);
                    rc = 1;
                    break;
                }
            } else {
                /* Read from flash */
                rc = read_from_flash(bank, addr, buf, xlen);
                if (rc != 0) {
                    printf("\nKicksmash failure (%s)\n", smash_err(rc));
                    break;
                }
            }

            execute_swapmode(buf, xlen, swapmode);

            if (writemode) {
                /* Write to flash */
                rc = write_to_flash(bank, addr, buf, xlen);
                if (rc != 0) {
                    printf("\nWrite failure at %05x readback=%08x "
                           "file=%08x ", flash_diag.fd_addr,
                           flash_diag.fd_readback, flash_diag.fd_expected);
                    printf("\nKicksmash failure (%s)\n", smash_err(rc));
                    break;
                }
            } else {
                /* Output to file or stdout */
                if (file_is_stdio) {
                    /* Offset continues past each 512K ROM window */
                    dump_memory((uint32_t *)buf, xlen,
                                orig_addr + (start_len - len));
                } else {
                    bytes = fwrite(buf, 1, xlen, file);
                    if (bytes < (int) xlen) {
                        printf("\nFailed to write all bytes to %s\n", filename);
                        rc = 1;
                        break;
                    }
                }
            }
            if ((!file_is_stdio) && (++dot_count == dot_iters)) {
                dot_count = 0;
                printf(".");
                fflush(stdout);
            }
            if (is_user_abort()) {
                rc = 2;
                goto fail_end;
            }

            len  -= xlen;
            addr += xlen;
            if (addr >= ROM_WINDOW_SIZE) {
                addr -= ROM_WINDOW_SIZE;
                bank++;
            }
        }
        if (!file_is_stdio && (rc == 0)) {
            time_end = smash_time();
            printf("]\n%s complete in ", writemode ? "Write" : "Read");
            print_us_diff(time_start, time_end);
        }
    }

    if (verifymode && (rc == 0)) {
        time_start = smash_time();
        dot_count = 0;
        if (!file_is_stdio) {
            printf("  Verify [%*s]\r  Verify [", dot_max, "");
            fflush(stdout);
        }

        /* Restart positions */
        fseek(file, 0, SEEK_SET);
        bank = start_bank;
        addr = start_addr;
        len  = start_len;

        while (len > 0) {
            uint xlen = len;
            if (xlen > MAX_CHUNK)
                xlen = MAX_CHUNK;
            if (xlen > ROM_WINDOW_SIZE - addr) {
                xlen = ROM_WINDOW_SIZE - addr;
            }

            /* Read from file */
            bytes = fread(vbuf, 1, xlen, file);
            if (bytes < (int) xlen) {
                printf("\nFailed to read %u bytes from %s\n", xlen, filename);
                rc = 1;
                break;
            }

            /* Read from flash */
            rc = read_from_flash(bank, addr, buf, xlen);
            if (rc != 0) {
                printf("\nKicksmash failure (%s)\n", smash_err(rc));
                break;
            }
            execute_swapmode(buf, xlen, swapmode);

            if (memcmp(buf, vbuf, xlen) != 0) {
                uint pos;
                uint32_t *buf1 = (uint32_t *) buf;
                uint32_t *buf2 = (uint32_t *) vbuf;
                printf("\nVerify failure at bank %x address %x\n", bank, addr);
                for (pos = 0; pos < xlen / 4; pos++) {
                    if (buf1[pos] != buf2[pos]) {
                        if (rc++ < 5) {
                            printf("    %05x: %08x != file %08x\n",
                                   addr + pos * 4, buf1[pos], buf2[pos]);
                        }
                    }
                }
                /* Compare a trailing partial longword byte by byte */
                for (pos = xlen & ~3; pos < xlen; pos++) {
                    if (buf[pos] != vbuf[pos]) {
                        if (rc++ < 5) {
                            printf("    %05x: %02x != file %02x\n",
                                   addr + pos, buf[pos], vbuf[pos]);
                        }
                    }
                }
                printf("    %u miscompares in this block\n", rc);
                if (rc == 0)
                    rc = 1;  // memcmp() differed; never report success
                goto fail_end;
            }
            if ((!file_is_stdio) && (++dot_count == dot_iters)) {
                dot_count = 0;
                printf(".");
                fflush(stdout);
            }

            len  -= xlen;
            addr += xlen;
            if (addr >= ROM_WINDOW_SIZE) {
                addr -= ROM_WINDOW_SIZE;
                bank++;
            }
        }
        if (!file_is_stdio && (rc == 0)) {
            time_end = smash_time();
            printf("]\n%s complete in ", "Verify");
            print_us_diff(time_start, time_end);
        }
    }

fail_end:
    if ((file != NULL) && !file_is_stdio)
        fclose(file);
    FreeMem(buf, MAX_CHUNK);
    if (vbuf != NULL)
        FreeMem(vbuf, MAX_CHUNK);
    return (rc);
}

/*
 * cmd_erase
 * ---------
 * Erase flash
 */
int
cmd_erase(int argc, char *argv[])
{
    const char *ptr;
    uint        addr = VALUE_UNASSIGNED;
    uint        bank = VALUE_UNASSIGNED;
    uint        len  = VALUE_UNASSIGNED;
    uint        rc = 1;
    int         arg;
    int         pos;

    for (arg = 1; arg < argc; arg++) {
        ptr = long_to_short(argv[arg], long_to_short_erase,
                            ARRAY_SIZE(long_to_short_erase));
        if (*ptr == '-') {
            for (++ptr; *ptr != '\0'; ptr++) {
                switch (*ptr) {
                    case 'a':  // addr
                        if (++arg >= argc) {
                            printf("smash %s %s requires an option\n",
                                   argv[0], ptr);
                            goto usage;
                        }
                        pos = 0;
                        if ((sscanf(argv[arg], "%x%n", &addr, &pos) != 1) ||
                            (pos == 0) || (argv[arg][pos] != '\0')) {
                            printf("Invalid argument \"%s\" for %s %s\n",
                                   argv[arg], argv[0], ptr);
                            goto usage;
                        }
                        break;
                    case 'b':  // bank
                        if (++arg >= argc) {
                            printf("smash %s %s requires an option\n",
                                   argv[0], ptr);
                            goto usage;
                        }
                        pos = 0;
                        if ((sscanf(argv[arg], "%x%n", &bank, &pos) != 1) ||
                            (pos == 0) || (argv[arg][pos] != '\0') ||
                            (bank >= ROM_BANKS)) {
                            printf("Invalid argument \"%s\" for %s %s\n",
                                   argv[arg], argv[0], ptr);
                            goto usage;
                        }
                        break;
                    case 'd':  // debug
                        flag_debug++;
                        break;
                    case 'h':  // help
                        rc = 0;
usage:
                        printf("%s", cmd_erase_options);
                        return (rc);
                    case 'l':  // length
                        if (++arg >= argc) {
                            printf("smash %s %s requires an option\n",
                                   argv[0], ptr);
                            goto usage;
                        }
                        pos = 0;
                        if ((sscanf(argv[arg], "%x%n", &len, &pos) != 1) ||
                            (pos == 0) || (argv[arg][pos] != '\0')) {
                            printf("Invalid argument \"%s\" for %s %s\n",
                                   argv[arg], argv[0], ptr);
                            goto usage;
                        }
                        break;
                    case 'y':  // yes
                        flag_yes++;
                        break;
                    default:
                        printf("Unknown argument %s \"-%s\"\n",
                               argv[0], ptr);
                        goto usage;
                }
            }
        } else {
            printf("Unknown argument %s \"%s\"\n",
                   argv[0], ptr);
            goto usage;
        }
    }

    if (bank == VALUE_UNASSIGNED) {
        printf("You must supply a bank number\n");
        goto usage;
    }
    if (addr == VALUE_UNASSIGNED)
        addr = 0;

    return (erase_flash(bank, addr, len, flag_yes));
}
