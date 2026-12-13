/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2024.
 *
 * ---------------------------------------------------------------------
 *
 * Declarations shared between smash.c and smash_flash_cli.c
 */

#ifndef _SMASH_H
#define _SMASH_H

/*
 * gcc clib2 headers are bad (for example, no stdint definitions) and are
 * not being included by our build.  Because of that, we need to fix up
 * some stdio definitions.
 */
extern struct iob ** __iob;
#undef stdout
#define stdout ((FILE *)__iob[1])

#define ROM_BASE         0x00f80000  /* Base address of Kickstart ROM */
#define CIAA_PRA         VADDR8(0x00bfe001)
#define CIAA_PRA_OVERLAY BIT(0)
#define CIAA_PRA_LED     BIT(1)

#define VALUE_UNASSIGNED 0xffffffff

#define ROM_WINDOW_SIZE   (512 << 10)  // 512 KB
#define MAX_CHUNK         (16 << 10)   // 16 KB

typedef struct {
    const char *const short_name;
    const char *const long_name;
} long_to_short_t;

/* smash.c */
extern struct DosLibrary *DOSBase;
extern uint    flag_debug;
extern uint8_t flag_yes;

BOOL        is_user_abort(void);
const char *long_to_short(const char *ptr, long_to_short_t *ltos,
                          uint ltos_count);
void        print_us_diff(uint64_t start, uint64_t end);
uint64_t    smash_time(void);
int         smash_flash_id(uint32_t *dev1, uint32_t *dev2, uint *mode);

#endif /* _SMASH_H */
