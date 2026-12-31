/*
 * smash
 * ------
 * Utility to perform various operations with Kicksmash installed in
 * an Amiga.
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
const char *version = "\0$VER: smashftp "VERSION" ("BUILD_DATE") \xA9 Chris Hooper";

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include <ctype.h>
#include <string.h>
#include <clib/dos_protos.h>
#include <clib/timer_protos.h>
#include <time.h>
#include <fcntl.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include "smash_cmd.h"
#include "host_cmd.h"
#include "smashftp_cli.h"
#include "smashftp.h"
#include "readline.h"
#include "cpu_control.h"
#include "sm_msg.h"
#include "sm_file.h"

/*
 * gcc clib2 headers are bad (for example, no stdint definitions) and are
 * not being included by our build.  Because of that, we need to fix up
 * some stdio definitions.
 */
extern struct iob ** __iob;
#undef stdout
#define stdout ((FILE *)__iob[1])

#define VALUE_UNASSIGNED 0xffffffff

#define DIRBUF_SIZE 2000

struct DosLibrary *DOSBase;
struct Device     *TimerBase;

static BPTR save_currentdir = 0;
static char *cwd = NULL;
static handle_t cwd_handle = 0xffffffff;
BOOL __check_abort_enabled = 0;       // Disable gcc clib2 ^C break handling
uint flag_debug = 0;
uint8_t sm_file_active = 0;

static const char cmd_get_help[] =
"Usage:\n"
"    get [path/]<name>               - get file from remote and keep name\n"
"    get [path/]<name> <localname>   - get file from remote & rename locally\n"
"    get [path/]<name> <localdir>    - get file from remote to local dir\n"
"    get <name1> <name2> <name3...>  - get multiple files from remote\n"
"    get [path/]<pat*>               - get remote files matching wildcard\n"
"    get <pat*> <localdir>           - get matching files to local dir\n"
"    get <dir>                       - get remote directory and its contents\n"
"    get <dir> <localdir>            - get remote directory as local dir\n"
"    get -c <name...>                - continue (resume) a partial get\n"
"Options:\n"
"    -c, --continue  resume getting a partial local file (append to it)\n"
"    -r, --recursive directories matching a wildcard are also transferred\n"
"Wildcards '*' (any) and '?' (any one character) may be used in the filename\n"
;

static const char cmd_put_help[] =
"Usage:\n"
"    put [path/]<name>               - send file to remote and keep name\n"
"    put [path/]<name> <remotename>  - send file to remote & rename\n"
"    put [path/]<name> <remotedir>   - send file from local to remote dir\n"
"    put <name1> <name2> <name3...>  - send multiple files to remote dir\n"
"    put [path/]<pat*>               - send local files matching wildcard\n"
"    put <pat*> <remotedir>          - send matching files to remote dir\n"
"    put <dir>                       - send local directory and its contents\n"
"    put <dir> <remotedir>           - send local directory as remote dir\n"
"    put -c <name...>                - continue (resume) a partial put\n"
"Options:\n"
"    -c, --continue  resume sending a partial remote file (append to it)\n"
"    -r, --recursive directories matching a wildcard are also transferred\n"
"Wildcards '*' (any) and '?' (any one character) may be used in the filename\n"
;

const char cmd_time_help[] =
"time cmd <cmd> - measure command execution time\n"
;

static const char *const hmd_types[] = {
    "Unknown", "File", "Dir", "Link", "HLink", "BlockDev", "CharDev",
    "FIFO", "Socket", "Whiteout", "Volume", "VolumeDir"
};
STATIC_ASSERT(ARRAY_SIZE(hmd_types) == HM_TYPE_LAST_ENTRY);

/*
 * is_user_abort
 * -------------
 * Check for user break input (^C)
 */
int
is_user_abort(void)
{
    if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
        return (1);
    return (0);
}

/*
 * clear_user_abort
 * ----------------
 * Clear any pending user abort signal.
 */
void
clear_user_abort(void)
{
    SetSignal(0, SIGBREAKF_CTRL_C);
}

static uint64_t
smash_time(void)
{
    uint64_t usecs;
    if (send_cmd(KS_CMD_UPTIME, NULL, 0, &usecs, sizeof (usecs), NULL))
        return (0);
    return (usecs);
}

#if 0
static void
print_us_diff(uint64_t start, uint64_t end)
{
    uint64_t diff = end - start;
    uint32_t diff2;
    char *scale = "ms";

    if ((diff >> 32) != 0)  // Finished before started?
        diff = 0;
    if (diff >= 100000) {
        diff /= 1000;
        scale = "sec";
    }
    diff2 = diff / 10;
    printf("%u.%02u %s\n", diff2 / 100, diff2 % 100, scale);
}
#endif

char *
ull_to_str(unsigned long long val, char *buf, int bufsize)
{
    char *ptr = buf + bufsize;

    if (ptr == buf)
        return (NULL);  // no space
    *(--ptr) = '\0';

    while (val != 0) {
        if (ptr == buf)
            return (NULL);  // overflow
        *(--ptr) = (val % 10) + '0';
        val /= 10;

    }
    return (ptr);
}

static uint
calc_kb_sec(uint usecs, uint64_t bytes)
{
    if ((bytes >> 32) != 0) {
        bytes >>= 10;
        usecs >>= 20;
    } else if (bytes > 1000000000) {
        usecs >>= 10;
    } else if (bytes < 1000000) {
        bytes <<= 10;
    } else {
        usecs >>= 5;
        bytes <<= 5;
    }
    if (usecs == 0)
        usecs = 1;

    return (((uint32_t) bytes + usecs / 2) / usecs);
}

#if 0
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
        if ((ch == 'y') || (ch == 'Y'))
            return (TRUE);
        if ((ch == 'n') || (ch == 'N'))
            return (FALSE);
        if (!isspace(ch))
            goto ask_again;
    }
    return (FALSE);
}

#endif

#define TICKS_PER_MINUTE (TICKS_PER_SECOND * 60)
#define MINUTES_PER_DAY  (24 * 60)
#define MS_PER_TICK (1000 / TICKS_PER_SECOND)

static rc_t
convert_name_to_time_units(const char *arg, int *units)
{
    int len = strlen(arg);
    if (len == 0)
        return (RC_FAILURE);
    if (strncmp(arg, "sec", len) == 0) {
        *units = 0;
    } else if (strncmp(arg, "minutes", len) == 0) {
        *units = 1;
    } else if (strncmp(arg, "hours", len) == 0) {
        *units = 2;
    } else if ((strncmp(arg, "ms", len) == 0) ||
               (strncmp(arg, "milliseconds", len) == 0)) {
        *units = -1;
    } else if ((strncmp(arg, "useconds", len) == 0) ||
               (strncmp(arg, "microseconds", len) == 0)) {
        *units = -2;
    } else if ((strncmp(arg, "nseconds", len) == 0) ||
               (strncmp(arg, "nanoseconds", len) == 0)) {
        *units = -3;
    } else {
        return (RC_FAILURE);
    }
    return (RC_SUCCESS);
}

int
msleep(uint msec)
{
    while (msec > 1000) {
        Delay(TICKS_PER_SECOND);
        msec -= 1000;
        if (is_user_abort())
            return (1);
    }
    Delay(msec * TICKS_PER_SECOND / 1000);
    return (0);
}

__stdargs int
usleep(useconds_t usec)
{
    return (msleep(usec / 1000));
}

__stdargs unsigned
sleep(unsigned int sec)
{
    return (msleep(sec * 1000));
}

/*
 * unix_time_to_amiga_datestamp
 * -----------------------------
 * Convert UNIX seconds since 1970 to Amiga DateStamp format
 */
void
unix_time_to_amiga_datestamp(uint sec, struct DateStamp *ds)
{
#define UNIX_SEC_TO_AMIGA_SEC (2922 * 24 * 60 * 60)  // 1978 - 1970 = 2922 days
    if (sec >= UNIX_SEC_TO_AMIGA_SEC)
        sec -= UNIX_SEC_TO_AMIGA_SEC;

    ds->ds_Days   = sec / 86400;
    ds->ds_Minute = (sec % 86400) / 60;
    ds->ds_Tick   = (sec % 60) * TICKS_PER_SECOND;
}

static uint32_t
amiga_perms_from_host(uint host_perms)
{
    uint32_t perms;

    perms = ((host_perms & S_IRUSR) ? 0 : FIBF_READ) |
            ((host_perms & S_IWUSR) ? 0 : FIBF_WRITE |
                                          FIBF_DELETE) |
            ((host_perms & S_IXUSR) ? 0 : FIBF_EXECUTE) |

            ((host_perms & S_IRGRP) ? FIBF_GRP_READ    : 0) |
            ((host_perms & S_IWGRP) ? FIBF_GRP_WRITE |
                                      FIBF_GRP_DELETE  : 0) |
            ((host_perms & S_IXGRP) ? FIBF_GRP_EXECUTE : 0) |

            ((host_perms & S_IROTH) ? FIBF_OTR_READ    : 0) |
            ((host_perms & S_IWOTH) ? FIBF_OTR_WRITE |
                                      FIBF_OTR_DELETE  : 0) |
            ((host_perms & S_IXOTH) ? FIBF_OTR_EXECUTE : 0) |

            ((host_perms & S_ISUID) ? FIBF_HOLD   : 0) |  // SUID -> HOLD
            ((host_perms & S_ISGID) ? FIBF_PURE   : 0) |  // SGID -> PURE
            ((host_perms & S_ISVTX) ? FIBF_SCRIPT : 0);   // VTX  -> SCRIPT

    /*
     * Only the base R W E D bits are set = 1 to disable.
     * The rest of the Amiga bits are set = 1 to enable.
     *
     * There are not enough UNIX mode bits to support AMIGA_PERMS_ARCHIVE.
     *
     * Will Map:
     *     Set UID      -> HOLD (resident pure module stays in RAM)
     *     Set GID      -> PURE (re-entrant / re-executable program)
     *     VTX (sticky) -> SCRIPT
     *
     * chmod u+s - set uid (SUID) for HOLD (keep resident modules in memory)
     * chmod g+s - set group id (SGID) for PURE (re-entrant/re-executable)
     * chmod +t  - set sticky (VTX) for SCRIPT
     */

    return (perms);
}

static uint
host_perms_from_amiga(uint amiga_perms)
{
    uint32_t perms;

    perms = ((amiga_perms & FIBF_READ)        ? 0 : S_IRUSR) |
            ((amiga_perms & FIBF_WRITE)       ? 0 : S_IWUSR) |
            ((amiga_perms & FIBF_EXECUTE)     ? 0 : S_IXUSR) |

            ((amiga_perms & FIBF_GRP_READ)    ? S_IRGRP : 0) |
            ((amiga_perms & FIBF_GRP_WRITE)   ? S_IWGRP : 0) |
            ((amiga_perms & FIBF_GRP_EXECUTE) ? S_IXGRP : 0) |

            ((amiga_perms & FIBF_OTR_READ)    ? S_IROTH : 0) |
            ((amiga_perms & FIBF_OTR_WRITE)   ? S_IWOTH : 0) |
            ((amiga_perms & FIBF_OTR_EXECUTE) ? S_IXOTH : 0) |

            ((amiga_perms & FIBF_HOLD)        ? S_ISUID : 0) |
            ((amiga_perms & FIBF_PURE)        ? S_ISGID : 0) |
            ((amiga_perms & FIBF_SCRIPT)      ? S_ISVTX : 0) |
            ((amiga_perms & FIBF_ARCHIVE)     ? 0x10000 : 0);

    return (perms);
}

/* Wildcard support (see below) is needed by cmd_cd() and cmd_lcd() */
static uint has_wildcard(const char *str);
static rc_t wild_first_dir(const char *path, uint is_local, char **name);

static rc_t
cd_remote(const char *nwd)
{
    handle_t      handle;
    uint          rc;
    uint          type;
    char          nbuf[256];
    char         *name;

    rc = sm_fopen(cwd_handle, nwd, HM_MODE_READDIR, &type, 0, &handle);
    if (rc != KM_STATUS_OK) {
        printf("Failed to open %s: %s\n", nwd, smash_err(rc));
        return (RC_FAILURE);
    }
    if (type == HM_TYPE_LINK) {
        /* Need to follow link to determine if it's a directory */
        sm_fclose(handle);
        strcpy(nbuf, nwd);
        strcat(nbuf, "/.");
        rc = sm_fopen(cwd_handle, nbuf, HM_MODE_READDIR, &type, 0, &handle);
        if (rc != KM_STATUS_OK)
            printf("Could not follow link %s: %s\n", nbuf, smash_err(rc));
        return (RC_FAILURE);
    }
    if ((type != HM_TYPE_DIR) && (type != HM_TYPE_VOLUME) &&
        (type != HM_TYPE_VOLDIR)) {
        printf("%s is not a directory (%x)\n", nwd, type);
        sm_fclose(handle);
        return (RC_FAILURE);
    }

    if ((rc = sm_fpath(handle, &name)) != 0) {
        printf("sm_fpath(%s) failed: %s\n", nwd, smash_err(rc));
        sm_fclose(handle);
        return (RC_FAILURE);
    }
    strcpy(nbuf, name);
    name = nbuf;

    if (cwd_handle != 0xffffffff)
        sm_fclose(cwd_handle);
    if (cwd != NULL)
        free(cwd);
    cwd = strdup(name);
    printf("cwd=%s\n", cwd);
    cwd_handle = handle;
    return (RC_SUCCESS);
}

/*
 * cmd_cd
 * ------
 * Change the remote directory. If the directory name contains a wildcard,
 * the first matching directory is used and any other matches are ignored.
 */
rc_t
cmd_cd(int argc, char * const *argv)
{
    rc_t        rc;
    char       *match = NULL;
    const char *nwd = argv[1];

    if (argc == 1) {
        /* Return to top level (volume directory) */
        nwd = "::";
    } else if (has_wildcard(nwd)) {
        rc = wild_first_dir(nwd, 0, &match);
        if (rc != RC_SUCCESS)
            return (rc);
        nwd = match;
    }
    rc = cd_remote(nwd);
    if (match != NULL)
        free(match);
    return (rc);
}

/*
 * Wildcard support
 * ----------------
 * The '*' wildcard matches any sequence of zero or more characters, and
 * the '?' wildcard matches exactly one character. Wildcards are supported
 * only in the final component of a path (the file name), so "*.c",
 * "dir/foo?" and "vol:dir/x*" are valid, but a wildcard in the directory
 * part of a path (as in "a*" followed by "/b") is not supported.
 * The directory entries "." and ".." are never matched by a wildcard.
 *
 * Local (AmigaOS) names are matched without regard to case. Remote names
 * are matched case-sensitively.
 *
 * Wildcards are expanded here, by reading the parent directory and
 * matching the names locally, so no remote (host) support is required.
 * The expanded names are collected into a list before any operation is
 * performed on them, because sm_fread() data is only valid until the
 * next message is exchanged with the host, and because files should not
 * be added, removed, or changed while a directory is being read.
 */
#define WILD_CHAR '*'  // Matches zero or more characters
#define WILD_ONE  '?'  // Matches exactly one character

/* Flags for remote_wild_scan() and local_wild_scan() */
#define WILD_SCAN_QUIET 0x0001  // Do not report errors

typedef rc_t (*wild_cb_t)(void *arg, const char *prefix, const char *name,
                          uint isdir, void *ent);

typedef struct {
    char *we_name;   // Full path of matching entry (malloc'd)
    uint  we_isdir;  // Entry is a directory
} wild_ent_t;

typedef struct {
    wild_ent_t *wl_ent;
    uint        wl_count;
    uint        wl_alloc;
} wild_list_t;

/*
 * has_wildcard
 * ------------
 * Returns non-zero if the string contains a wildcard character.
 */
static uint
has_wildcard(const char *str)
{
    for (; *str != '\0'; str++)
        if ((*str == WILD_CHAR) || (*str == WILD_ONE))
            return (1);
    return (0);
}

static char
wild_lower(char ch)
{
    if ((ch >= 'A') && (ch <= 'Z'))
        return (ch + ('a' - 'A'));
    return (ch);
}

/*
 * wild_match
 * ----------
 * Returns non-zero if str matches the pattern pat, where '*' in pat
 * matches any sequence of characters (including none) and '?' matches
 * exactly one character. This is an iterative match which remembers only
 * the most recent '*' so it can not take exponential time on patterns
 * with many wildcards.
 */
static uint
wild_match(const char *pat, const char *str, uint nocase)
{
    const char *star_pat = NULL;  // Pattern position just after last '*'
    const char *star_str = NULL;  // String position last '*' has matched to

    while (*str != '\0') {
        char pch;
        char sch;

        if (*pat == WILD_CHAR) {
            pat++;
            if (*pat == '\0')
                return (1);  // Trailing '*' matches the rest of the string
            star_pat = pat;
            star_str = str;
            continue;
        }
        pch = *pat;
        sch = *str;
        if (nocase) {
            pch = wild_lower(pch);
            sch = wild_lower(sch);
        }
        if ((pch == sch) || (pch == WILD_ONE)) {
            pat++;
            str++;
        } else if (star_pat != NULL) {
            /* Mismatch: let the last '*' consume one more character */
            pat = star_pat;
            str = ++star_str;
        } else {
            return (0);
        }
    }
    while (*pat == WILD_CHAR)
        pat++;
    return (*pat == '\0');
}

/*
 * wild_entry_match
 * ----------------
 * Match a directory entry name against a pattern. The "." and ".."
 * entries never match.
 */
static uint
wild_entry_match(const char *pat, const char *name, uint nocase)
{
    if ((name[0] == '.') &&
        ((name[1] == '\0') || ((name[1] == '.') && (name[2] == '\0'))))
        return (0);
    return (wild_match(pat, name, nocase));
}

/*
 * wild_split
 * ----------
 * Find the final component of a path (the part after the last '/' or ':').
 * The text before the returned pointer is the directory prefix, which
 * retains its trailing separator.
 */
static const char *
wild_split(const char *path)
{
    const char *final = path;
    const char *ptr;

    for (ptr = path; *ptr != '\0'; ptr++)
        if ((*ptr == '/') || (*ptr == ':'))
            final = ptr + 1;
    return (final);
}

static uint
hm_type_is_dir(uint type)
{
    return ((type == HM_TYPE_DIR) || (type == HM_TYPE_VOLUME) ||
            (type == HM_TYPE_VOLDIR));
}

/*
 * wild_prefix
 * -----------
 * Returns a malloc'd copy of the directory prefix of a wild path.
 */
static char *
wild_prefix(const char *path, uint prefixlen)
{
    char *prefix = malloc(prefixlen + 1);

    if (prefix == NULL) {
        printf("malloc(%u) failure\n", prefixlen + 1);
        return (NULL);
    }
    memcpy(prefix, path, prefixlen);
    prefix[prefixlen] = '\0';
    return (prefix);
}

/*
 * wild_dirname
 * ------------
 * Returns a malloc'd name of the directory to be scanned, given the
 * directory prefix of a wild path. For local paths, the prefix is used
 * as-is, except that the trailing slash of "dir/" is removed ("/" alone
 * means the parent directory, so it must be preserved). For remote paths,
 * an empty prefix is the current directory and a prefix ending in '/' has
 * '.' appended to avoid any ambiguity with a trailing slash.
 */
static char *
wild_dirname(const char *path, uint prefixlen, uint is_local)
{
    char *dir = malloc(prefixlen + 2);

    if (dir == NULL) {
        printf("malloc(%u) failure\n", prefixlen + 2);
        return (NULL);
    }
    memcpy(dir, path, prefixlen);
    if (is_local) {
        /* "dir/" -> "dir", but leave "/" and "a//" (parent) references */
        if ((prefixlen > 1) && (dir[prefixlen - 1] == '/') &&
            (dir[prefixlen - 2] != '/') && (dir[prefixlen - 2] != ':'))
            prefixlen--;
    } else {
        if (prefixlen == 0)
            dir[prefixlen++] = '.';
        else if (dir[prefixlen - 1] == '/')
            dir[prefixlen++] = '.';
    }
    dir[prefixlen] = '\0';
    return (dir);
}

static void
wild_list_free(wild_list_t *wl)
{
    uint cur;

    for (cur = 0; cur < wl->wl_count; cur++)
        free(wl->wl_ent[cur].we_name);
    if (wl->wl_ent != NULL)
        free(wl->wl_ent);
    wl->wl_ent   = NULL;
    wl->wl_count = 0;
    wl->wl_alloc = 0;
}

/*
 * wild_list_add
 * -------------
 * Add a name to the list. The list takes ownership of the malloc'd name,
 * even if this function fails.
 */
static rc_t
wild_list_add(wild_list_t *wl, char *name, uint isdir)
{
    if (wl->wl_count >= wl->wl_alloc) {
        uint        nalloc = wl->wl_alloc + 32;
        wild_ent_t *nent   = realloc(wl->wl_ent, nalloc * sizeof (*nent));

        if (nent == NULL) {
            printf("realloc(%u) failure\n", nalloc * sizeof (*nent));
            free(name);
            return (RC_FAILURE);
        }
        wl->wl_ent   = nent;
        wl->wl_alloc = nalloc;
    }
    wl->wl_ent[wl->wl_count].we_name  = name;
    wl->wl_ent[wl->wl_count].we_isdir = isdir;
    wl->wl_count++;
    return (RC_SUCCESS);
}

/*
 * wild_collect_cb
 * ---------------
 * Scan callback which appends the full path of each match to a wild_list_t.
 */
static rc_t
wild_collect_cb(void *arg, const char *prefix, const char *name, uint isdir,
                void *ent)
{
    char *full = malloc(strlen(prefix) + strlen(name) + 1);

    UNUSED(ent);
    if (full == NULL) {
        printf("malloc(%u) failure\n", strlen(prefix) + strlen(name) + 1);
        return (RC_FAILURE);
    }
    strcpy(full, prefix);
    strcat(full, name);
    return (wild_list_add((wild_list_t *) arg, full, isdir));
}

/*
 * wild_check_prefix
 * -----------------
 * Wildcards are only supported in the final path component.
 */
static rc_t
wild_check_prefix(const char *path, uint prefixlen)
{
    uint pos;

    for (pos = 0; pos < prefixlen; pos++) {
        if ((path[pos] == WILD_CHAR) || (path[pos] == WILD_ONE)) {
            printf("Wildcard is only allowed in the final name of a path: "
                   "%s\n", path);
            return (RC_BAD_PARAM);
        }
    }
    return (RC_SUCCESS);
}

/*
 * remote_wild_scan
 * ----------------
 * Reads the remote directory which contains the wildcard in path and
 * calls cb() for each entry which matches. *nmatch is set to the number
 * of matches. The scan stops if cb() returns anything other than
 * RC_SUCCESS, and that value is returned. cb() must not send any remote
 * messages, as this would invalidate the directory entry being provided.
 * Matching ignores case. Errors are not reported if WILD_SCAN_QUIET is
 * set in flags.
 */
static rc_t
remote_wild_scan(const char *path, wild_cb_t cb, void *arg, uint *nmatch,
                 uint flags)
{
    const char *pattern   = wild_split(path);
    uint        prefixlen = pattern - path;
    uint        pos;
    uint        rlen;
    uint        type;
    uint        rc;
    uint8_t    *data;
    char       *prefix;
    char       *dirname;
    handle_t    handle;
    rc_t        scan_rc = RC_SUCCESS;
    hm_fdirent_t *dent;

    *nmatch = 0;
    if ((scan_rc = wild_check_prefix(path, prefixlen)) != RC_SUCCESS)
        return (scan_rc);

    prefix  = wild_prefix(path, prefixlen);
    dirname = wild_dirname(path, prefixlen, 0);
    if ((prefix == NULL) || (dirname == NULL)) {
        scan_rc = RC_FAILURE;
        goto scan_free;
    }

    rc = sm_fopen(cwd_handle, dirname, HM_MODE_READ, &type, 0, &handle);
    if (rc != KM_STATUS_OK) {
        if (!(flags & WILD_SCAN_QUIET))
            printf("Failed to open %s: %s\n", dirname, smash_err(rc));
        scan_rc = RC_FAILURE;
        goto scan_free;
    }
    if (!hm_type_is_dir(type)) {
        if (!(flags & WILD_SCAN_QUIET))
            printf("%s is not a directory (%x)\n", dirname, type);
        sm_fclose(handle);
        scan_rc = RC_FAILURE;
        goto scan_free;
    }

    while (1) {
        rc = sm_fread(handle, DIRBUF_SIZE, (void **) &data, &rlen, 0);
        if ((rlen == 0) && (rc != KM_STATUS_EOF)) {
            if (!(flags & WILD_SCAN_QUIET))
                printf("Dir read of %s failed: %s\n",
                       dirname, smash_err(rc));
            scan_rc = RC_FAILURE;
            break;
        }
        for (pos = 0; pos + sizeof (*dent) <= rlen; ) {
            uint  entlen;
            char *dname;

            dent   = (hm_fdirent_t *)(((uintptr_t) data) + pos);
            entlen = dent->hmd_elen;
            if ((entlen == 0) || (entlen > 256)) {
                if (!(flags & WILD_SCAN_QUIET))
                    printf("Corrupt entlen=%x in directory %s\n",
                           entlen, dirname);
                scan_rc = RC_FAILURE;
                goto scan_done;
            }
            dname = (char *) (dent + 1);
            pos  += sizeof (*dent) + entlen;

            if (wild_entry_match(pattern, dname, 1)) {
                (*nmatch)++;
                scan_rc = cb(arg, prefix, dname, hm_type_is_dir(dent->hmd_type),
                             dent);
                if (scan_rc != RC_SUCCESS)
                    goto scan_done;
            }
            if (is_user_abort()) {
                printf("^C\n");
                scan_rc = RC_USR_ABORT;
                goto scan_done;
            }
        }
        if (rc == KM_STATUS_EOF)
            break;  // End of directory reached
    }
scan_done:
    sm_fclose(handle);
scan_free:
    if (prefix != NULL)
        free(prefix);
    if (dirname != NULL)
        free(dirname);
    return (scan_rc);
}

/*
 * local_wild_scan
 * ---------------
 * Reads the local directory which contains the wildcard in path and calls
 * cb() for each entry which matches (without regard to case). ent is a
 * pointer to the entry's struct FileInfoBlock.
 * See remote_wild_scan() for further information.
 */
static rc_t
local_wild_scan(const char *path, wild_cb_t cb, void *arg, uint *nmatch,
                uint flags)
{
    const char *pattern   = wild_split(path);
    uint        prefixlen = pattern - path;
    char       *prefix;
    char       *dirname;
    const char *showname;
    BPTR        lock;
    rc_t        scan_rc = RC_SUCCESS;
    struct FileInfoBlock fib;

    *nmatch = 0;
    if ((scan_rc = wild_check_prefix(path, prefixlen)) != RC_SUCCESS)
        return (scan_rc);

    prefix  = wild_prefix(path, prefixlen);
    dirname = wild_dirname(path, prefixlen, 1);
    if ((prefix == NULL) || (dirname == NULL)) {
        scan_rc = RC_FAILURE;
        goto scan_free;
    }
    showname = (*dirname == '\0') ? "current directory" : dirname;

    lock = Lock(dirname, ACCESS_READ);
    if (lock == 0) {
        if (!(flags & WILD_SCAN_QUIET))
            printf("Failed to open %s\n", showname);
        scan_rc = RC_FAILURE;
        goto scan_free;
    }
    if (Examine(lock, &fib) == 0) {
        if (!(flags & WILD_SCAN_QUIET))
            printf("%s can not be examined\n", showname);
        scan_rc = RC_FAILURE;
        goto scan_unlock;
    }
    if (fib.fib_DirEntryType < 0) {
        if (!(flags & WILD_SCAN_QUIET))
            printf("%s is not a directory\n", showname);
        scan_rc = RC_FAILURE;
        goto scan_unlock;
    }

    while (ExNext(lock, &fib) != 0) {
        if (wild_entry_match(pattern, fib.fib_FileName, 1)) {
            (*nmatch)++;
            scan_rc = cb(arg, prefix, fib.fib_FileName,
                         (fib.fib_DirEntryType > 0), &fib);
            if (scan_rc != RC_SUCCESS)
                break;
        }
        if (is_user_abort()) {
            printf("^C\n");
            scan_rc = RC_USR_ABORT;
            break;
        }
    }
scan_unlock:
    UnLock(lock);
scan_free:
    if (prefix != NULL)
        free(prefix);
    if (dirname != NULL)
        free(dirname);
    return (scan_rc);
}

/*
 * wild_expand
 * -----------
 * Expands a local (is_local != 0) or remote path into a list of names.
 * A path which does not contain a wildcard is placed in the list as-is
 * (without checking that it exists), so callers may use this function
 * for every file argument. A wildcard which matches nothing is an error.
 *
 * The list must be released with wild_list_free() if this function
 * returns RC_SUCCESS. On failure, the list is already empty.
 */
static rc_t
wild_expand(const char *path, uint is_local, wild_list_t *wl)
{
    uint nmatch = 0;
    rc_t rc;

    wl->wl_ent   = NULL;
    wl->wl_count = 0;
    wl->wl_alloc = 0;

    if (!has_wildcard(path)) {
        char *name = strdup(path);
        if (name == NULL) {
            printf("strdup failure\n");
            return (RC_FAILURE);
        }
        return (wild_list_add(wl, name, 0));
    }

    if (is_local)
        rc = local_wild_scan(path, wild_collect_cb, wl, &nmatch, 0);
    else
        rc = remote_wild_scan(path, wild_collect_cb, wl, &nmatch, 0);

    if ((rc == RC_SUCCESS) && (nmatch == 0)) {
        printf("No match for %s\n", path);
        rc = RC_FAILURE;
    }
    if (rc != RC_SUCCESS)
        wild_list_free(wl);
    return (rc);
}

/*
 * wild_first_dir
 * --------------
 * Expands a local (is_local != 0) or remote wild path and returns, in
 * *name, a malloc'd copy of the first matching directory. All other
 * matches are ignored. Matches which are not directories are skipped.
 * "First" is the order in which the directory is read, which is the same
 * order that "ls" and "lls" show entries. This is used by cd and lcd.
 *
 * The caller must free() *name if this function returns RC_SUCCESS.
 */
static rc_t
wild_first_dir(const char *path, uint is_local, char **name)
{
    wild_list_t wl;
    uint        cur;
    rc_t        rc;

    *name = NULL;
    rc = wild_expand(path, is_local, &wl);
    if (rc != RC_SUCCESS)
        return (rc);

    for (cur = 0; cur < wl.wl_count; cur++) {
        if (wl.wl_ent[cur].we_isdir) {
            *name = wl.wl_ent[cur].we_name;  // Take ownership of the name
            wl.wl_ent[cur].we_name = NULL;
            break;
        }
    }
    wild_list_free(&wl);
    if (*name == NULL) {
        printf("No directories match %s\n", path);
        return (RC_FAILURE);
    }
    return (RC_SUCCESS);
}

typedef struct {
    wild_list_t wl;         // Collected matches
    uint        is_local;   // Names are local (else remote)
    uint        dirs_only;  // Collect only directories (and links)
    uint        no_dot;     // Skip names which begin with '.'
} complete_arg_t;

/*
 * complete_cb
 * -----------
 * Scan callback for complete_names() which collects matching names.
 */
static rc_t
complete_cb(void *arg, const char *prefix, const char *name, uint isdir,
            void *ent)
{
    complete_arg_t *ca = arg;

    if (ca->no_dot && (name[0] == '.'))
        return (RC_SUCCESS);
    if (ca->dirs_only && !isdir) {
        /* A remote link might be a directory, so it is also offered */
        if (ca->is_local ||
            (((hm_fdirent_t *) ent)->hmd_type != HM_TYPE_LINK)) {
            return (RC_SUCCESS);
        }
    }
    return (wild_collect_cb(&ca->wl, prefix, name, isdir, ent));
}

/*
 * complete_names
 * --------------
 * Collects the local (is_local != 0) or remote names which begin with
 * word, for command line completion. Each name returned is word's
 * directory prefix followed by the matching entry name. If dirs_only is
 * set, only directories (and remote links) are returned. Names beginning
 * with '.' are only returned if the final component of word begins with
 * '.'. Names are matched without regard to case.
 *
 * Returns the number of matches. If non-zero, the caller must free()
 * each rm_name and then the *matches array.
 */
uint
complete_names(const char *word, uint is_local, uint dirs_only,
               rl_match_t **matches)
{
    complete_arg_t ca;
    rl_match_t    *list;
    char          *pattern;
    uint           nmatch;
    uint           cur;
    uint           count;
    rc_t           rc;

    *matches = NULL;
    if (has_wildcard(word))
        return (0);
    pattern = malloc(strlen(word) + 2);
    if (pattern == NULL)
        return (0);
    strcpy(pattern, word);
    strcat(pattern, "*");

    ca.wl.wl_ent   = NULL;
    ca.wl.wl_count = 0;
    ca.wl.wl_alloc = 0;
    ca.is_local    = is_local;
    ca.dirs_only   = dirs_only;
    ca.no_dot      = (*wild_split(word) != '.');

    if (is_local) {
        rc = local_wild_scan(pattern, complete_cb, &ca, &nmatch,
                             WILD_SCAN_QUIET);
    } else {
        rc = remote_wild_scan(pattern, complete_cb, &ca, &nmatch,
                              WILD_SCAN_QUIET);
    }
    free(pattern);

    count = ca.wl.wl_count;
    if ((rc != RC_SUCCESS) || (count == 0)) {
        wild_list_free(&ca.wl);
        return (0);
    }
    list = malloc(count * sizeof (*list));
    if (list == NULL) {
        wild_list_free(&ca.wl);
        return (0);
    }
    for (cur = 0; cur < count; cur++) {
        list[cur].rm_name  = ca.wl.wl_ent[cur].we_name;  // Take ownership
        list[cur].rm_isdir = ca.wl.wl_ent[cur].we_isdir;
    }
    free(ca.wl.wl_ent);
    *matches = list;
    return (count);
}

/*
 * is_chmod_mode
 * -------------
 * Determines if the specified string is a chmod/SetProtect mode, and
 * parses the permissions to add and subtract as a result of that
 * specified string.
 *
 * Note that the definition of the owner 'RWED' bits must be inverted
 * when using this function. This was done to simplify the permission
 * setting logic.
 *
 * The function can handle various types of permission strings.
 * Examples:
 *     rewd     Set READ, EXECUTE, WRITE, DELETe and clear everything else.
 *              This is compatible with how the Protect command works.
 *     +r       Set READ permission for owner, group and other.
 *     g-w      Remove WRITE permission for group, leaving others intact.
 *     755      UNIX-style octal permissions (u=rwx g=rx, o=rx).
 *     o=x      Set execute in other group and leave other permissions intact.
 *     +s       Set file's SCRIPT flag (for shell scripts).
 */
static uint
is_chmod_mode(const char *str, uint *add, uint *subtract)
{
    uint mask = 0;
    uint ugomask = 0;
    const char *ptr;
    const char *sstr;
    uint equalsplusminus = 0;
#define SAW_PLUS   '+'
#define SAW_MINUS  '-'
#define SAW_EQUALS '='

    if (*str == '\0')
        return (RC_FAILURE);

    /* Check for [ugoa][=+-][rwexd] */
    for (ptr = str; *ptr != '\0'; ptr++) {
        if (*ptr == 'u') {
            ugomask |= FIBF_READ | FIBF_WRITE | FIBF_EXECUTE | FIBF_DELETE;
        } else if (*ptr == 'g') {
            ugomask |= FIBF_GRP_READ | FIBF_GRP_WRITE | FIBF_GRP_EXECUTE |
                       FIBF_GRP_DELETE;
        } else if (*ptr == 'o') {
            ugomask |= FIBF_OTR_READ | FIBF_OTR_WRITE | FIBF_OTR_EXECUTE |
                       FIBF_OTR_DELETE;
        } else if (*ptr == 'a') {
            ugomask |= FIBF_READ | FIBF_WRITE | FIBF_EXECUTE | FIBF_DELETE |
                       FIBF_GRP_READ | FIBF_GRP_WRITE | FIBF_GRP_EXECUTE |
                       FIBF_GRP_DELETE |
                       FIBF_OTR_READ | FIBF_OTR_WRITE | FIBF_OTR_EXECUTE |
                       FIBF_OTR_DELETE;
        } else {
            break;
        }
    }
    if (ugomask == 0) {
        ugomask = FIBF_READ | FIBF_WRITE | FIBF_EXECUTE | FIBF_DELETE |
                  FIBF_GRP_READ | FIBF_GRP_WRITE | FIBF_GRP_EXECUTE |
                  FIBF_GRP_DELETE |
                  FIBF_OTR_READ | FIBF_OTR_WRITE | FIBF_OTR_EXECUTE |
                  FIBF_OTR_DELETE;
    }
    if ((*ptr == SAW_PLUS) || (*ptr == SAW_MINUS) || (*ptr == SAW_EQUALS)) {
        /* Possibly [ugoa][=+-][rwexd] */
        if (ptr == str)
            str++;  // For the benefit of later "hsparwed" and 4755 code
        equalsplusminus = *ptr;
        for (ptr++; *ptr != '\0'; ptr++) {
            if (*ptr == 'r') {
                mask |= (ugomask & (FIBF_READ | FIBF_GRP_READ | FIBF_OTR_READ));
            } else if (*ptr == 'w') {
                mask |= (ugomask & (FIBF_WRITE | FIBF_GRP_WRITE |
                                    FIBF_OTR_WRITE));
            } else if ((*ptr == 'e') || (*ptr == 'x')) {
                mask |= (ugomask & (FIBF_EXECUTE | FIBF_GRP_EXECUTE |
                                    FIBF_OTR_EXECUTE));
            } else if (*ptr == 'd') {
                mask |= (ugomask & (FIBF_DELETE | FIBF_GRP_DELETE |
                                    FIBF_OTR_DELETE));
            } else {
                break;
            }
        }
        if ((*ptr == '\0') && (ptr != str)) {
            /* Got [ugoa][=+-][rwexd] */
mode_is_good:
            if (mask == 0) {
                return (0);
            }
            switch (equalsplusminus) {
                default:
                case SAW_EQUALS:
                    if (ugomask == 0) {
                        *add      = mask;
                        *subtract = ~mask;
                    } else {
                        *add      = mask & ugomask;
                        *subtract = ~mask & ugomask;
                    }
                    break;
                case SAW_PLUS:
                    *add      |= mask;
                    *subtract &= ~mask;
                    break;
                case SAW_MINUS:
                    *add      &= ~mask;
                    *subtract |= mask;
                    break;
            }
            return (1);
        }
    }

    mask = 0;
    ugomask = 0;

    /* Check for "hsparwed" | "x" SetProtect format */
    for (ptr = str; *ptr != '\0'; ptr++) {
        static const char permstr[] = "hsparwedx";
        char *pos = strchr(permstr, *ptr);
        uint  bit;
        if (pos == NULL)
            break;
        bit = pos - permstr;
        if (bit == 8)
            bit = 1;  // 'x' is the same as 'e'
        else
            bit = 7 - bit;
        mask |= BIT(bit);
    }
    if (*ptr == '\0') {
        /* Made it through entire string -- this is SetProtect format */
        goto mode_is_good;
    }

    mask = 0;

    /* Check for numeric (4755), which must be translated from UNIX format */
    for (sstr = str, ptr = str; *ptr != '\0'; ptr++) {
        if ((ptr - sstr) > 3)
            break;  // too long
        if ((*ptr < '0') || (*ptr > '7'))
            break;  // not octal
        mask <<= 3;
        mask |= (*ptr - '0');
    }
    if (*ptr == '\0') {
        /* Made it through entire string -- this is UNIX format */
        mask = amiga_perms_from_host(mask);  // e.g. 755 -> Amiga fmt
        mask ^= 0x000f;     // Invert bits which take away permission
        goto mode_is_good;
    }

    return (0);  // No match
}

/*
 * chmod_one
 * ---------
 * Applies the permission masks to a single file (local or remote).
 */
static rc_t
chmod_one(const char *name, uint do_remote, uint add, uint subtract)
{
    uint perms;

    if (do_remote) {
        handle_t      handle;
        uint          rlen;
        uint          type;
        uint          krc;
        hm_fdirent_t *dent;

        krc = sm_fopen(cwd_handle, name, HM_MODE_READDIR, &type, 0, &handle);
        if (krc != KM_STATUS_OK) {
            printf("Failed to open %s: %s\n", name, smash_err(krc));
            return (RC_FAILURE);
        }
        krc = sm_fread(handle, DIRBUF_SIZE, (void **) &dent, &rlen, 0);
        if (rlen == 0) {
            printf("Failed to stat remote file %s: %s\n",
                   name, smash_err(krc));
            sm_fclose(handle);
            return (RC_FAILURE);
        }
        perms = dent->hmd_aperms;
        sm_fclose(handle);
    } else {
        struct FileInfoBlock fib;
        BPTR lock = Lock(name, ACCESS_READ);

        if (lock == 0) {
            printf("Failed to lock %s\n", name);
            return (RC_FAILURE);
        }
        if (Examine(lock, &fib) == 0) {
            printf("%s can not be examined\n", name);
            UnLock(lock);
            return (RC_FAILURE);
        }
        UnLock(lock);
        perms = fib.fib_Protection;
    }

    perms ^= 0x0000000f;  // Amiga RWED are inverted for permission
    perms &= ~subtract;
    perms |= add;
    perms ^= 0x0000000f;

    if (do_remote) {
        uint krc = sm_fsetprotect(cwd_handle, name, perms);
        if (krc != KM_STATUS_OK) {
            printf("Failed to set protection on %s: %s\n",
                   name, smash_err(krc));
            return (RC_FAILURE);
        }
    } else {
        if (SetProtection(name, perms) == 0) {
            printf("Failed to set protection on %s\n", name);
            return (RC_FAILURE);
        }
    }
    return (RC_SUCCESS);
}

rc_t
cmd_chmod(int argc, char * const *argv)
{
    /*
     * If there is a match of anything in "hsparwed" for the
     * first arg, then operate in SetProtect mode where this
     * sets all file permissions.
     *
     * If it instead has chmod syntax like 4755 or u+rw, then
     * default to chmod syntax  [ugoa][+-=][rexwd] [+-=][hsparewd x]
     *
     * File names may contain the '*' wildcard.
     */
    uint          do_remote = 0;
    uint          add      = 0;
    uint          subtract = 0;
    int           arg;
    rc_t          rc = RC_SUCCESS;
    rc_t          rc2;

    if ((strcmp(argv[0], "chmod") == 0) ||
        (strncmp(argv[0], "protect", 4) == 0) ||
        (strncasecmp(argv[0], "setprotect", 7) == 0)) {
        do_remote = 1;
    }

    /* Handle parsing mode/permission settings */
    for (arg = 1; arg < argc; arg++)
        if (is_chmod_mode(argv[arg], &add, &subtract) == 0)
            break;

    if ((arg == argc) || ((add == 0) && (subtract == 0))) {
        printf("Need to supply at least one mask and filename\n");
        return (RC_USER_HELP);
    }
    // printf("add=%04x subtract=%04x\n", (uint16_t) add, (uint16_t) subtract);

    /* Remainder of args are filenames, which might include wildcards */
    for (; arg < argc; arg++) {
        uint        cur;
        wild_list_t wl;

        rc2 = wild_expand(argv[arg], !do_remote, &wl);
        if (rc2 != RC_SUCCESS) {
            if (rc2 == RC_USR_ABORT)
                return (rc2);
            rc = RC_FAILURE;
            continue;
        }
        for (cur = 0; cur < wl.wl_count; cur++) {
            rc2 = chmod_one(wl.wl_ent[cur].we_name, do_remote, add, subtract);
            if (rc2 != RC_SUCCESS)
                rc = RC_FAILURE;
        }
        wild_list_free(&wl);
    }
    return (rc);
}


rc_t
cmd_echo(int argc, char * const *argv)
{
    int arg;
    for (arg = 1; arg < argc; arg++) {
        if (arg > 1)
            printf(" ");
        printf("%s", argv[arg]);
    }
    printf("\n");
    return (RC_SUCCESS);
}

rc_t
cmd_debug(int argc, char * const *argv)
{
    UNUSED(argc);
    UNUSED(argv);
    flag_debug++;
    return (RC_SUCCESS);
}

rc_t
cmd_delay(int argc, char * const *argv)
{
    int  value = 0;
    int  units = 0; /* default: seconds */
    int  pos   = 0;
    int  count;
    char *ptr;
    char restore = '\0';

    if (argc <= 1) {
        printf("This command requires an argument: <time>\n");
        return (RC_USER_HELP);
    }
    if (argc > 3) {
        printf("This command requires at most: <time> <h|m|s|ms|us>\n");
        return (RC_USER_HELP);
    }
    for (ptr = argv[1]; *ptr != '\0'; ptr++) {
        if (convert_name_to_time_units(ptr, &units) == RC_SUCCESS) {
            restore = *ptr;
            *ptr = '\0';
            break;
        }
    }

    if ((sscanf(argv[1], "%i%n", &value, &pos) != 1) ||
        (argv[1][pos] != '\0')) {
        printf("Invalid value \"%s\"\n", argv[1]);
        return (RC_BAD_PARAM);
    }

    if (argc > 2) {
        if (convert_name_to_time_units(argv[2], &units) != RC_SUCCESS) {
            printf("Unknown units: %s\n", argv[2]);
            return (RC_USER_HELP);
        }
    }

    switch (units) {
        case 2:  /* hours */
            for (count = 0; count < 3600 * value; count++) {
                sleep(1);
                if (is_user_abort()) {
                    printf("^C\n");
                    return (RC_USR_ABORT);
                }
            }
            break;
        case 1:  /* minutes */
            for (count = 0; count < 60 * value; count++) {
                sleep(1);
                if (is_user_abort()) {
                    printf("^C\n");
                    return (RC_USR_ABORT);
                }
            }
            break;
        case 0:  /* seconds */
            for (count = 0; count < value; count++) {
                sleep(1);
                if (is_user_abort()) {
                    printf("^C\n");
                    return (RC_USR_ABORT);
                }
            }
            break;
        case -1:  /* milliseconds */
            while (value > 1000) {
                sleep(1);
                if (is_user_abort()) {
                    printf("^C\n");
                    return (RC_USR_ABORT);
                }
                value -= 1000;
            }
            usleep(value * 1000);
            break;
        case -2:  /* microseconds */
            usleep(value);
            break;
        case -3:  /* nanoseconds */
            usleep(value / 1000);
            break;
    }
    if (ptr != NULL)
        *ptr = restore;
    return (RC_SUCCESS);
}

static uint
is_dir(const char *name)
{
    BPTR                 lock;
    struct FileInfoBlock fib;

    lock = Lock(name, ACCESS_READ);
    if (lock == 0)
        return (0);

    if (Examine(lock, &fib) == 0) {
        printf("%s can not be examined\n", name);
        UnLock(lock);
        return (0);
    }
    UnLock(lock);

    switch (fib.fib_DirEntryType) {
        case ST_ROOT:
        case ST_USERDIR:
        case ST_SOFTLINK:
        case ST_LINKDIR:
            return (1);
    }
    return (0);
}

static uint
is_remote_dir(const char *name)
{
    handle_t handle;
    uint     rc;
    uint     type;
    char     nbuf[256];

    rc = sm_fopen(cwd_handle, name, HM_MODE_READDIR, &type, 0, &handle);
    if (rc != KM_STATUS_OK)
        return (0);
    sm_fclose(handle);

    if (type == HM_TYPE_LINK) {
        /* Need to follow link to determine if it's a directory */
        strcpy(nbuf, name);
        strcat(nbuf, "/.");
        rc = sm_fopen(cwd_handle, nbuf, HM_MODE_READDIR, &type, 0, &handle);
        if (rc != KM_STATUS_OK)
            return (0);
        sm_fclose(handle);
        return (0);
    }
    if ((type == HM_TYPE_DIR) ||
        (type == HM_TYPE_VOLUME) ||
        (type == HM_TYPE_VOLDIR)) {
        return (1);
    }
    return (0);
}

#if 0
static uint
get_file_size(const char *filename)
{
    struct FileInfoBlock fib;
    BPTR lock;
    fib.fib_Size = VALUE_UNASSIGNED;
    lock = Lock(filename, ACCESS_READ);
    if (lock == 0L) {
        printf("Lock %s failed\n", filename);
        return (VALUE_UNASSIGNED);
    }
    if (Examine(lock, &fib) == 0) {
        printf("Examine %s failed\n", filename);
        UnLock(lock);
        return (VALUE_UNASSIGNED);
    }
    UnLock(lock);
    return (fib.fib_Size);
}
#endif

static uint
get_file_fib(const char *filename, struct FileInfoBlock *fib)
{
    BPTR lock;
    lock = Lock(filename, ACCESS_READ);
    if (lock == 0L) {
        printf("Lock %s failed\n", filename);
        return (1);
    }
    if (Examine(lock, fib) == 0) {
        printf("Examine %s failed\n", filename);
        UnLock(lock);
        return (1);
    }
    UnLock(lock);
    return (0);
}

static uint64_t diff_dstamp(struct DateStamp *ds1, struct DateStamp *ds2);

/*
 * Transfer progress display.  If a transfer runs longer than
 * PROGRESS_DELAY_MS, the amount transferred and percent complete are
 * shown after the file size, then updated in place (using backspaces)
 * every PROGRESS_UPDATE_MS until the transfer finishes.
 */
#define PROGRESS_DELAY_MS  2000
#define PROGRESS_UPDATE_MS 500

typedef struct {
    struct DateStamp start;  // Time transfer started
    uint64_t         next;   // ms (since start) of next display update
    uint64_t         total;  // Total bytes to transfer
    uint             len;    // Length of progress text currently shown
} progress_t;

static void
progress_start(progress_t *prog, uint64_t total)
{
    DateStamp(&prog->start);
    prog->next  = PROGRESS_DELAY_MS;
    prog->total = total;
    prog->len   = 0;
}

static void
progress_erase(progress_t *prog)
{
    uint count;
    if (prog->len == 0)
        return;
    for (count = 0; count < prog->len; count++)
        putchar('\b');
    for (count = 0; count < prog->len; count++)
        putchar(' ');
    for (count = 0; count < prog->len; count++)
        putchar('\b');
    prog->len = 0;
    fflush(stdout);
}

static void
progress_update(progress_t *prog, uint64_t pos)
{
    struct DateStamp now;
    uint64_t elapsed;
    uint64_t total = prog->total;
    uint64_t spos  = pos;
    uint     percent;
    uint     len;
    uint     count;
    char     buf[40];

    DateStamp(&now);
    elapsed = diff_dstamp(&now, &prog->start);
    if (elapsed < prog->next)
        return;
    prog->next = elapsed + PROGRESS_UPDATE_MS;

    /* Scale down to avoid 64-bit divide and 32-bit multiply overflow */
    while ((total >> 24) != 0) {
        total >>= 1;
        spos  >>= 1;
    }
    percent = (total == 0) ? 100 : ((uint) spos * 100) / (uint) total;
    if (percent > 100)
        percent = 100;

    sprintf(buf, " %u KB  %u%%", (uint) (pos >> 10), percent);
    len = strlen(buf);

    for (count = 0; count < prog->len; count++)
        putchar('\b');
    fputs(buf, stdout);
    /* Blank any leftover characters from a longer previous display */
    if (len < prog->len) {
        for (count = len; count < prog->len; count++)
            putchar(' ');
        for (count = len; count < prog->len; count++)
            putchar('\b');
    }
    prog->len = len;
    fflush(stdout);
}

/*
 * local_file_size
 * ---------------
 * Gets the size of a local file. Returns 0 on success, or 1 if the
 * file does not exist or can not be examined.
 */
static uint
local_file_size(const char *filename, uint64_t *size)
{
    BPTR                 lock;
    struct FileInfoBlock fib;

    lock = Lock(filename, ACCESS_READ);
    if (lock == 0L)
        return (1);
    if (Examine(lock, &fib) == 0) {
        UnLock(lock);
        return (1);
    }
    UnLock(lock);
    *size = (uint) fib.fib_Size;
    return (0);
}

/*
 * remote_file_stat
 * ----------------
 * Gets the size, Amiga protection bits, and modification time of a
 * remote file. Returns KM_STATUS_OK on success, or the failure status.
 * Any of size, perms, or mtime may be NULL if not wanted.
 */
static uint
remote_file_stat(const char *name, uint64_t *size, uint *perms, uint *mtime)
{
    uint          rc;
    uint          type;
    uint          rlen;
    handle_t      handle;
    hm_fdirent_t *dent;

    rc = sm_fopen(cwd_handle, name, HM_MODE_READDIR, &type, 0, &handle);
    if (rc != KM_STATUS_OK)
        return (rc);

    rc = sm_fread(handle, DIRBUF_SIZE, (void **) &dent, &rlen, 0);
    if (rlen == 0) {
        sm_fclose(handle);
        return ((rc == KM_STATUS_OK) ? KM_STATUS_FAIL : rc);
    }
    if (size != NULL)
        *size = ((uint64_t) dent->hmd_size_hi << 32) | dent->hmd_size_lo;
    if (perms != NULL)
        *perms = dent->hmd_aperms;
    if (mtime != NULL)
        *mtime = dent->hmd_mtime;
    sm_fclose(handle);
    return (KM_STATUS_OK);
}

/*
 * print_size
 * ----------
 * Displays a transfer size in bytes or KB.
 */
static void
print_size(uint64_t size)
{
    if (size < 1000000)
        printf("(%u bytes) ", (uint) size);
    else
        printf("(%u KB) ", (uint) ((size + 512) >> 10));
}

#define RESUME_CHECK_LEN 1024  // Bytes compared at each end before resume

/*
 * resume_compare_range
 * --------------------
 * Compares len bytes at offset pos of the open remote and local files.
 * Returns 0 if they match, 1 if they differ, or 2 on a read failure.
 */
static uint
resume_compare_range(handle_t handle, FILE *fp, uint64_t pos, uint len)
{
    uint     rc;
    uint     rlen;
    uint     got;
    uint8_t *data;
    static uint8_t lbuf[RESUME_CHECK_LEN];  // Static: keep off small stack

    if ((fseek(fp, (long) pos, SEEK_SET) != 0) ||
        (fread(lbuf, 1, len, fp) != len)) {
        printf("Failed to read local file at pos %x\n", (uint) pos);
        return (2);
    }
    rc = sm_fseek(handle, SEEK_OFFSET_BEGINNING, pos, NULL, NULL,
                  HM_SEEK_FLAG_NOEXTEND);
    if (rc != KM_STATUS_OK)
        return (2);
    for (got = 0; got < len; got += rlen) {
        rc = sm_fread(handle, len - got, (void **) &data, &rlen, 0);
        if (rlen == 0) {
            printf("Failed to read remote file at pos %x: %s\n",
                   (uint) (pos + got), smash_err(rc));
            return (2);
        }
        if (rlen > len - got)
            rlen = len - got;
        if (memcmp(data, lbuf + got, rlen) != 0)
            return (1);
    }
    return (0);
}

/*
 * resume_check
 * ------------
 * Before resuming a transfer, verifies that the first and last
 * RESUME_CHECK_LEN bytes of the len bytes already transferred are the
 * same in the remote and local files. Returns RC_SUCCESS if they match.
 */
static rc_t
resume_check(const char *remote, const char *local, uint64_t len)
{
    uint     rc;
    uint     type;
    uint     clen = RESUME_CHECK_LEN;
    handle_t handle;
    FILE    *fp;

    if (len == 0)
        return (RC_SUCCESS);
    if (clen > len)
        clen = len;

    rc = sm_fopen(cwd_handle, remote, HM_MODE_READ, &type, 0, &handle);
    if (rc != KM_STATUS_OK) {
        printf("\nFailed to open %s for read: %s\n", remote, smash_err(rc));
        return (RC_FAILURE);
    }
    fp = fopen(local, "r");
    if (fp == NULL) {
        printf("\nFailed to open %s for read\n", local);
        sm_fclose(handle);
        return (RC_FAILURE);
    }
    rc = resume_compare_range(handle, fp, 0, clen);
    if ((rc == 0) && (len > clen))
        rc = resume_compare_range(handle, fp, len - clen, clen);
    fclose(fp);
    sm_fclose(handle);

    if (rc == 1) {
        printf("\nContents of %s and %s differ; can not continue\n",
               remote, local);
    }
    return ((rc == 0) ? RC_SUCCESS : RC_FAILURE);
}

/*
 * get_file
 * --------
 * Gets a single remote file. If resume is set and the local file exists,
 * the transfer continues from the end of the local file.
 */
static rc_t
get_file(const char *src, const char *dst, uint resume)
{
    int      bytes;
    uint     diff;
    uint     type;
    uint     rc;
    uint     rlen;
    uint     fileperms;
    uint     filemtime;
    uint     buflen = 32768;
    handle_t handle;
    uint8_t *data;
    uint64_t pos = 0;
    uint64_t start_pos = 0;
    uint64_t filesize = 0;
    uint64_t time_start;
    uint64_t time_end;
    BPTR     fh;
    progress_t prog;
    struct DateStamp datestamp;

    rc = remote_file_stat(src, &filesize, &fileperms, &filemtime);
    if (rc != KM_STATUS_OK) {
        printf("Failed to stat remote file %s: %s\n", src, smash_err(rc));
        return (RC_FAILURE);
    }

    if (is_user_abort()) {
        printf("^C\n");
        return (RC_USR_ABORT);
    }
    if (resume && (local_file_size(dst, &start_pos) != 0))
        start_pos = 0;  // Local file does not exist: get the whole file

    printf("Get %s as %s ", src, dst);
    print_size(filesize);
    if (resume && (start_pos != 0)) {
        if (start_pos > filesize) {
            printf("\nLocal file %s is larger than remote; can not "
                   "continue\n", dst);
            return (RC_FAILURE);
        }
        if (resume_check(src, dst, start_pos) != RC_SUCCESS)
            return (RC_FAILURE);
        if (start_pos == filesize) {
            printf("already complete\n");
            return (RC_SUCCESS);
        }
        printf("continue at %u KB ", (uint) ((start_pos + 512) >> 10));
    }
    fflush(stdout);

    rc = sm_fopen(cwd_handle, src, HM_MODE_READ, &type, 0, &handle);
    if (rc != KM_STATUS_OK) {
        printf("Failed to open %s for read: %s\n", src, smash_err(rc));
        return (RC_FAILURE);
    }
    if (start_pos != 0) {
        uint64_t new_pos;
        rc = sm_fseek(handle, SEEK_OFFSET_BEGINNING, start_pos, &new_pos,
                      NULL, HM_SEEK_FLAG_NOEXTEND);
        if ((rc != KM_STATUS_OK) || (new_pos != start_pos)) {
            printf("Failed to seek %s to %u\n", src, (uint) start_pos);
            sm_fclose(handle);
            return (RC_FAILURE);
        }
        /* Continue: append to the existing local file */
        fh = Open((STRPTR) dst, MODE_OLDFILE);
        if ((fh != 0) && (Seek(fh, 0, OFFSET_END) < 0)) {
            Close(fh);
            fh = 0;
        }
    } else {
        fh = Open((STRPTR) dst, MODE_NEWFILE);
    }
    if (fh == 0) {
        printf("Failed to open %s for write\n", dst);
        sm_fclose(handle);
        return (RC_FAILURE);
    }
    pos = start_pos;

    rc = RC_SUCCESS;
    progress_start(&prog, filesize);
    time_start = smash_time();
    while (pos < filesize) {
        if (is_user_abort()) {
            printf("^C\n");
            Close(fh);
            sm_fclose(handle);
            return (RC_USR_ABORT);
        }
        rc = sm_fread(handle, buflen, (void **) &data, &rlen, 0);
        if (rlen == 0) {
failed_to_read:
            if (rc == KM_STATUS_EOF) {
                rc = KM_STATUS_OK;
            } else {
                printf("Failed to read %s at pos %x: %s\n",
                       src, (uint) pos, smash_err(rc));
            }
            break;
        }
        if (flag_debug)
            printf("got %u bytes\n", rlen);
        bytes = Write(fh, data, rlen);
        if (bytes < (int) rlen) {
            printf("Failed to write all bytes to %s at pos %x\n",
                   dst, (uint) pos);
            rc = RC_FAILURE;
            break;
        }
        pos += rlen;
        if (rc != RC_SUCCESS)
            goto failed_to_read;
        progress_update(&prog, pos);
    }
    time_end = smash_time();
    progress_erase(&prog);
    diff = (uint) (time_end - time_start);
    if (flag_debug)
        printf("%u usec  ", diff);
    printf(" %u KB/sec\n", calc_kb_sec(diff, pos - start_pos));
    Close(fh);
    sm_fclose(handle);

    if (SetProtection(dst, fileperms) == 0)
        printf("Failed to set protection on %s\n", dst);
    unix_time_to_amiga_datestamp(filemtime, &datestamp);
    if (SetFileDate(dst, &datestamp) == 0)
        printf("Failed to set date on %s\n", dst);

    if (rc == KM_STATUS_EOF)
        rc = 0;
    return (rc);
}

static rc_t put_file(const char *src, const char *dst, uint resume);
rc_t mkdir_work(const char *name, uint flag_path);
rc_t lmkdir_work(const char *name, uint flag_path);

/* A directory which is waiting to be transferred by xfer_tree() */
typedef struct tree_dir {
    struct tree_dir *td_next;
    char            *td_src;  // Source directory (malloc'd)
    char            *td_dst;  // Destination directory (malloc'd)
} tree_dir_t;

/*
 * path_join
 * ---------
 * Returns a malloc'd path of name within dir. A separator is added only
 * if dir does not already end with one. An empty dir is the current
 * directory.
 */
static char *
path_join(const char *dir, const char *name)
{
    uint  dirlen = strlen(dir);
    char *path   = malloc(dirlen + strlen(name) + 2);

    if (path == NULL) {
        printf("malloc(%u) failure\n", dirlen + strlen(name) + 2);
        return (NULL);
    }
    memcpy(path, dir, dirlen);
    if ((dirlen > 0) && (dir[dirlen - 1] != '/') && (dir[dirlen - 1] != ':'))
        path[dirlen++] = '/';
    strcpy(path + dirlen, name);
    return (path);
}

/*
 * tree_basename
 * -------------
 * Returns a malloc'd copy of the final name in a directory path, without
 * any trailing slash. The name is empty if the path has no final name
 * (examples: "Work:", "/", ".", and "..").
 */
static char *
tree_basename(const char *path)
{
    uint        len = strlen(path);
    const char *ptr;
    char       *name;

    while ((len > 0) && (path[len - 1] == '/'))
        len--;
    for (ptr = path + len; ptr > path; ptr--)
        if ((ptr[-1] == '/') || (ptr[-1] == ':'))
            break;
    len -= ptr - path;
    if (((len == 1) && (ptr[0] == '.')) ||
        ((len == 2) && (ptr[0] == '.') && (ptr[1] == '.')))
        len = 0;

    name = malloc(len + 1);
    if (name == NULL) {
        printf("malloc(%u) failure\n", len + 1);
        return (NULL);
    }
    memcpy(name, ptr, len);
    name[len] = '\0';
    return (name);
}

typedef struct {
    wild_list_t tc_wl;        // Collected names
    uint        tc_is_local;  // Scan is of a local directory
} tree_collect_t;

/*
 * tree_collect_cb
 * ---------------
 * Scan callback which appends the name (not the full path) of each file
 * and directory to a wild_list_t. Objects which can not be transferred
 * (devices, sockets, local soft links, etc) are skipped. A remote link
 * is transferred as the file it refers to.
 */
static rc_t
tree_collect_cb(void *arg, const char *prefix, const char *name, uint isdir,
                void *ent)
{
    tree_collect_t *tc = (tree_collect_t *) arg;
    char           *copy;

    UNUSED(prefix);
    if (tc->tc_is_local) {
        struct FileInfoBlock *fib = ent;
        if (fib->fib_DirEntryType == ST_SOFTLINK) {
            printf("Skipping soft link %s\n", name);
            return (RC_SUCCESS);
        }
    } else {
        hm_fdirent_t *dent = ent;
        if (!isdir && (dent->hmd_type != HM_TYPE_FILE) &&
            (dent->hmd_type != HM_TYPE_LINK) &&
            (dent->hmd_type != HM_TYPE_HLINK)) {
            printf("Skipping non-file %s\n", name);
            return (RC_SUCCESS);
        }
    }
    copy = strdup(name);
    if (copy == NULL) {
        printf("strdup failure\n");
        return (RC_FAILURE);
    }
    return (wild_list_add(&tc->tc_wl, copy, isdir));
}

/*
 * tree_dir_push
 * -------------
 * Adds a directory to the list of those waiting to be transferred. The
 * list takes ownership of the malloc'd src and dst names, even if this
 * function fails. Returns the new entry, or NULL on failure.
 */
static tree_dir_t *
tree_dir_push(tree_dir_t **where, char *src, char *dst)
{
    tree_dir_t *td = NULL;

    if ((src != NULL) && (dst != NULL))
        td = malloc(sizeof (*td));
    if (td == NULL) {
        if ((src != NULL) && (dst != NULL))
            printf("malloc(%u) failure\n", sizeof (*td));
        if (src != NULL)
            free(src);
        if (dst != NULL)
            free(dst);
        return (NULL);
    }
    td->td_src  = src;
    td->td_dst  = dst;
    td->td_next = *where;
    *where = td;
    return (td);
}

/*
 * xfer_tree
 * ---------
 * Transfers a directory and everything below it: from the remote to the
 * local Amiga (is_put == 0), or from the local Amiga to the remote.
 *
 * If dst is NULL or ".", the directory is created with the same name in
 * the current destination directory. Otherwise, dst is the destination
 * directory itself (it is created if it does not exist, and is added to
 * if it does), unless into is set, in which case the directory is created
 * with the same name inside of dst. Repeating a transfer thus has the
 * same destination, which is what allows it to be resumed.
 *
 * Directories are not walked by recursion, as the Amiga stack is small.
 * Instead, a list of directories remaining to be transferred is kept.
 * A file which fails to transfer does not stop the transfer of the rest.
 */
static rc_t
xfer_tree(const char *src, const char *dst, uint resume, uint is_put,
          uint into)
{
    tree_dir_t *head = NULL;
    char       *base;
    char       *top;
    rc_t        rc = RC_SUCCESS;
    uint        nfiles = 0;
    uint        ndirs = 0;
    uint        nfailed = 0;

    base = tree_basename(src);
    if (base == NULL)
        return (RC_FAILURE);
    if ((dst == NULL) || (strcmp(dst, ".") == 0))
        top = strdup(base);
    else if (into)
        top = path_join(dst, base);
    else
        top = strdup(dst);
    free(base);
    if (tree_dir_push(&head, strdup(src), top) == NULL)
        return (RC_FAILURE);

    while (head != NULL) {
        tree_dir_t    *td  = head;
        tree_dir_t   **ins;
        tree_collect_t tc;
        char          *pattern;
        uint           cur;
        uint           nmatch;
        rc_t           rc2;

        head = td->td_next;
        ins  = &head;  // Subdirectories are handled next, in order found

        memset(&tc, 0, sizeof (tc));
        tc.tc_is_local = is_put;

        /* Create the destination directory, if it does not exist */
        if (td->td_dst[0] != '\0') {
            if (is_put) {
                if (!is_remote_dir(td->td_dst))
                    rc2 = mkdir_work(td->td_dst, 0);
                else
                    rc2 = RC_SUCCESS;
            } else {
                if (!is_dir(td->td_dst))
                    rc2 = lmkdir_work(td->td_dst, 0);
                else
                    rc2 = RC_SUCCESS;
            }
            if (rc2 != RC_SUCCESS) {
                rc = RC_FAILURE;
                nfailed++;
                goto next_dir;
            }
        }
        ndirs++;

        /* Get the names of everything in the source directory */
        pattern = path_join(td->td_src, "*");
        if (pattern == NULL) {
            rc = RC_FAILURE;
            goto next_dir;
        }
        if (is_put)
            rc2 = local_wild_scan(pattern, tree_collect_cb, &tc, &nmatch, 0);
        else
            rc2 = remote_wild_scan(pattern, tree_collect_cb, &tc, &nmatch, 0);
        free(pattern);
        if (rc2 != RC_SUCCESS) {
            rc = rc2;
            nfailed++;
            if (rc2 == RC_USR_ABORT)
                goto next_dir;
            /* Files found before the failure are still transferred */
        }

        for (cur = 0; cur < tc.tc_wl.wl_count; cur++) {
            char *esrc = path_join(td->td_src, tc.tc_wl.wl_ent[cur].we_name);
            char *edst = path_join(td->td_dst, tc.tc_wl.wl_ent[cur].we_name);

            if (tc.tc_wl.wl_ent[cur].we_isdir) {
                tree_dir_t *ntd = tree_dir_push(ins, esrc, edst);
                if (ntd == NULL) {
                    rc = RC_FAILURE;
                    break;
                }
                ins = &ntd->td_next;
                continue;
            }
            if ((esrc == NULL) || (edst == NULL)) {
                rc2 = RC_FAILURE;
            } else if (is_put) {
                rc2 = put_file(esrc, edst, resume);
            } else {
                rc2 = get_file(esrc, edst, resume);
            }
            if (esrc != NULL)
                free(esrc);
            if (edst != NULL)
                free(edst);
            nfiles++;
            if (rc2 != RC_SUCCESS) {
                rc = rc2;
                if (rc2 == RC_USR_ABORT)
                    break;
                nfailed++;
            }
        }
next_dir:
        wild_list_free(&tc.tc_wl);
        free(td->td_src);
        free(td->td_dst);
        free(td);
        if (rc == RC_USR_ABORT)
            break;
    }

    /* Release anything which remains following an abort */
    while (head != NULL) {
        tree_dir_t *td = head;
        head = td->td_next;
        free(td->td_src);
        free(td->td_dst);
        free(td);
    }
    if (rc != RC_USR_ABORT) {
        printf("%s %s: %u file%s in %u director%s", is_put ? "Put" : "Get",
               src, nfiles, (nfiles == 1) ? "" : "s",
               ndirs, (ndirs == 1) ? "y" : "ies");
        if (nfailed != 0)
            printf(", %u failure%s", nfailed, (nfailed == 1) ? "" : "s");
        printf("\n");
        if (nfailed != 0)
            rc = RC_FAILURE;
    }
    return (rc);
}

static rc_t
get_files(const char *src, const char *dst, uint resume, uint multi)
{
    rc_t     rc;
    handle_t handle;
    uint     type;
    uint     recursive = 0;

    if (is_remote_dir(src))
        return (xfer_tree(src, dst, resume, 0, multi));

    if ((dst == NULL) || (strcmp(dst, ".") == 0)) {
        /* Need to trim dst file name from src name */
        for (dst = src; *dst != '\0'; dst++)
            ;
        if (dst > src)
            dst--;
        if (*dst == '/') {
            printf("%s is not a remote directory\n", src);
            return (RC_FAILURE);
        }
        for (; dst > src; dst--)
            if ((dst[-1] == '/') || (dst[-1] == ':'))
                break;
    }

    rc = sm_fopen(cwd_handle, src, HM_MODE_READ, &type, 0, &handle);
    if (rc != KM_STATUS_OK) {
        printf("Failed to open %s: %s\n", src, smash_err(rc));
        return (RC_FAILURE);
    }
    if (type != HM_TYPE_FILE) {
        printf("Can not yet get non-file: %s (%x)\n", src, type);
        sm_fclose(handle);
        return (RC_FAILURE);
    }

    if (is_dir(dst) || (strcmp(dst, ".") == 0)) {
        /* Single or multiple file get */
        uint  dstlen  = strlen(dst);
        char *dstpath = malloc(dstlen + 256);
        uint  srclen  = strlen(src);
        char *srcpath = malloc(srclen + 256);
        char *srcname = (char *)src;
        if ((dstpath == NULL) || (srcpath == NULL)) {
            printf("malloc(%u) failure\n", dstlen + 256);
            if (dstpath != NULL)
                free(dstpath);
            if (srcpath != NULL)
                free(srcpath);
            return (RC_FAILURE);
        }
        memcpy(dstpath, dst, dstlen);
        if (dstlen > 0) {
            if ((dstpath[dstlen - 1] != ':') && (dstpath[dstlen - 1] != '/'))
                dstpath[dstlen++] = '/';
        }
        dstpath[dstlen] = '\0';

        memcpy(srcpath, src, srclen);
        srcpath[srclen] = '\0';
#if 0
        if (src_is_dir) {
            srcpath[srclen++] = '/';
            srcpath[srclen] = '\0';

            srcname = dir_next(handle, dirbuf);
            strcpy(srcpath + srclen, srcname);
        } else
#endif
        // Assume single file for now
        if (!recursive) {
            char *ptr;
            for (ptr = srcname; *ptr != '\0'; ptr++)
                ;
            for (--ptr; ptr > srcname; ptr--) {
                if ((ptr[-1] == '/') || (ptr[-1] == ':'))
                    break;
            }
            if (srcname < ptr)
                srcname = ptr;
            strcpy(dstpath + dstlen, srcname);
        }
        strcpy(dstpath + dstlen, srcname);

        rc = get_file(srcpath, dstpath, resume);
        free(dstpath);
        free(srcpath);
        sm_fclose(handle);
    } else {
        /* Simple file get */
        sm_fclose(handle);
        if ((type == HM_TYPE_DIR) || (type == HM_TYPE_VOLDIR)) {
            printf("Source %s is a directory but destination %s "
                   "does not exist\n", src, dst);
            return (RC_FAILURE);
        }
        rc = get_file(src, dst, resume);
    }
    return (rc);
}

rc_t
cmd_get(int argc, char * const *argv)
{
    int         arg;
    int         nnames = 0;
    int         nsrc;
    rc_t        rc = RC_SUCCESS;
    rc_t        rc2;
    const char *dst = NULL;
    const char *names[MAX_ARGS];
    uint        resume = 0;
    uint        recursive = 0;

    /* "reget" is an alias for "get -c" */
    if (strncmp(argv[0], "re", 2) == 0)
        resume = 1;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (strcmp(ptr, "--continue") == 0) {
            resume = 1;
        } else if (strcmp(ptr, "--recursive") == 0) {
            recursive = 1;
        } else if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    case 'c':  // Continue (resume) a partial transfer
                    case 'z':  // Hidden alias for -c
                        resume = 1;
                        break;
                    case 'r':  // Recursive: wildcards also match dirs
                        recursive = 1;
                        break;
                    default:
                        printf("Unknown argument -%s\n", ptr);
                        printf(cmd_get_help);
                        return (RC_BAD_PARAM);
                }
            }
        } else if (nnames < MAX_ARGS) {
            names[nnames++] = ptr;
        }
    }
    if (nnames == 0) {
        printf(cmd_get_help);
        return (RC_BAD_PARAM);
    }

    /*
     * Determine the local destination, if there is one:
     *     get <src> <dst>           dst is a local file name or directory
     *     get <src...> <localdir>   last name is a local directory
     * A name which contains a wildcard is always a source.
     */
    nsrc = nnames;
    if ((nnames == 2) && !has_wildcard(names[1])) {
        dst  = names[1];
        nsrc = 1;
    } else if ((nnames > 2) && !has_wildcard(names[nnames - 1]) &&
               is_dir(names[nnames - 1])) {
        dst  = names[nnames - 1];
        nsrc = nnames - 1;
    }

    for (arg = 0; arg < nsrc; arg++) {
        uint        cur;
        uint        did_get = 0;
        uint        stop = 0;
        uint        wild = has_wildcard(names[arg]);
        wild_list_t wl;

        rc2 = wild_expand(names[arg], 0, &wl);
        if (rc2 != RC_SUCCESS) {
            if (rc2 == RC_USR_ABORT)
                return (rc2);
            rc = RC_FAILURE;
            continue;
        }
        if ((dst != NULL) && (wl.wl_count > 1) &&
            (strcmp(dst, ".") != 0) && !is_dir(dst)) {
            printf("Destination %s must be a directory to get multiple "
                   "files\n", dst);
            wild_list_free(&wl);
            return (RC_FAILURE);
        }

        for (cur = 0; cur < wl.wl_count; cur++) {
            if (wild && wl.wl_ent[cur].we_isdir && !recursive)
                continue;  // Dirs matched by wildcard need -r
            did_get++;
            rc2 = get_files(wl.wl_ent[cur].we_name, dst, resume,
                            wild || (nsrc > 1));
            if (rc2 != RC_SUCCESS) {
                rc = rc2;
                if ((rc2 == RC_USR_ABORT) || !wild) {
                    stop = 1;  // Explicit names stop at first failure
                    break;
                }
            }
        }
        wild_list_free(&wl);
        if (stop)
            return (rc);
        if (wild && (did_get == 0)) {
            printf("No files match %s\n", names[arg]);
            rc = RC_FAILURE;
        }
    }
    return (rc);
}

rc_t
cmd_history(int argc, char * const *argv)
{
    UNUSED(argc);
    UNUSED(argv);
    history_show();
    return (RC_SUCCESS);
}

rc_t
cmd_ignore(int argc, char * const *argv)
{
    if (argc <= 1) {
        printf("error: ignore command requires command to execute\n");
        return (RC_USER_HELP);
    }
    (void) cmd_exec_argv(argc - 1, argv + 1);
    return (RC_SUCCESS);
}

/*
 * cmd_lcd
 * -------
 * Change the local directory. If the directory name contains a wildcard,
 * the first matching directory is used and any other matches are ignored.
 */
rc_t
cmd_lcd(int argc, char * const *argv)
{
    BPTR        old_lock;
    BPTR        new_lock;
    rc_t        rc;
    char       *match = NULL;
    const char *name;

    if (argc != 2)
        return (RC_USER_HELP);

    name = argv[1];
    if (has_wildcard(name)) {
        rc = wild_first_dir(name, 1, &match);
        if (rc != RC_SUCCESS)
            return (rc);
        name = match;
    }

    new_lock = Lock(name, SHARED_LOCK);
    if (new_lock == 0L) {
        printf("Failed to access %s\n", name);
        rc = RC_FAILURE;
    } else {
        old_lock = CurrentDir(new_lock);
        if (save_currentdir == 0)
            save_currentdir = old_lock;
        else
            UnLock(old_lock);
        rc = RC_SUCCESS;
    }
    if (match != NULL)
        free(match);
    return (rc);
}

/*
 * remote_quotes
 * -------------
 * Remove surrounding quotes, if present.
 */
static char *
remove_quotes(char *line)
{
    char *ptr = line;
    if (*ptr == '"') {
        int len = strlen(line) - 1;
        if (len >= 0 && ptr[len] == '"') {
            ptr[len] = '\0';
            ptr++;
        }
    }
    return (ptr);
}

/*
 * XXX: Eventually make eval_cmdline_expr() able to evaluate variables
 *      directly (including index variables). That would eliminate the
 *      need for this function.
 */
static char *
loop_index_substitute(char *src, int value, int count, int loop_level)
{
    char   valbuf[10];
    int    vallen  = sprintf(valbuf, "%x", value);
    size_t newsize = strlen(src) + vallen * count + 1;
    char  *nstr    = malloc(newsize);
    char  *dptr    = nstr;
    char   varstr[4] = "$a";

    varstr[1] += loop_level;  // $a, $b, $c, etc.
    if (nstr == NULL)
        return (strdup(src));

    while (*src != '\0') {
        char *ptr = strstr(src, varstr);
        int   len;
        if (ptr == NULL) {
            /* Nothing more */
            strcpy(dptr, src);
            break;
        }
        len = ptr - src;
        memcpy(dptr, src, len);
        src = ptr + 2;
        dptr += len;
        strcpy(dptr, valbuf);
        dptr += vallen;
    }
    dptr = eval_cmdline_expr(nstr);
    free(nstr);

    return (dptr);
}

static int
loop_index_count(char *src, int loop_level)
{
    int   count = 0;
    char  varstr[4] = "$a";
    varstr[1] += loop_level;  // $a, $b, $c, etc.

    while (*src != '\0') {
        src = strstr(src, varstr);
        if (src == NULL)
            break;
        count++;
        src++;
    }
    return (count);
}

rc_t
cmd_loop(int argc, char * const *argv)
{
    int     count;
    int     cur;
    int     nargc = 0;
    int     index_uses;
    char   *nargv[128];
    char   *ptr;
    char   *cmd;
    char   *cmdline;
    rc_t    rc = RC_SUCCESS;
    static uint loop_level = 0;  // for nested loops

    if (argc <= 2) {
        printf("error: loop command requires count and command to execute\n");
        return (RC_USER_HELP);
    }
    if ((rc = scan_int(argv[1], &count)) != RC_SUCCESS)
        return (rc);
    cmdline = cmd_string_from_argv(argc - 2, argv + 2);
    if (cmdline == NULL)
        return (RC_FAILURE);
    cmd = remove_quotes(cmdline);
    index_uses = loop_index_count(cmd, loop_level);
    if (index_uses == 0)
        nargc = make_arglist(cmd, nargv);

    for (cur = 0; cur < count; cur++) {
        if (index_uses > 0) {
            if (cur != 0)
                free_arglist(nargc, nargv);
            ptr = loop_index_substitute(cmd, cur, index_uses, loop_level);
            nargc = make_arglist(ptr, nargv);
            free(ptr);
        }
        loop_level++;
        rc = cmd_exec_argv(nargc, nargv);
        loop_level--;
        if (rc != RC_SUCCESS) {
            if (rc == RC_USER_HELP)
                rc = RC_FAILURE;
            goto finish;
        }
        if (is_user_abort()) {
            printf("^C\n");
            rc = RC_USR_ABORT;
            break;
        }
    }
finish:
    free(cmdline);
    free_arglist(nargc, nargv);
    return (rc);
}

rc_t
cmd_lpwd(int argc, char * const *argv)
{
    struct Process *this_proc = (struct Process *) FindTask(NULL);
    BPTR            lock;
    char            name[256];
    UNUSED(argc);
    UNUSED(argv);
    if ((this_proc == NULL) || ((lock = this_proc->pr_CurrentDir) == 0)) {
        printf("Unknown\n");
        return (RC_FAILURE);
    }

    if (NameFromLock(lock, name, sizeof (name)) == 0) {
        printf("NameFromLock failed\n");
        return (RC_FAILURE);
    }
    printf("%s\n", name);
    return (RC_SUCCESS);
}

static void
print_daytime(struct DateStamp *dstamp)
{
    char datebuf[32];
    char timebuf[32];
    uint   Tflag = 1;
    struct DateTime dtime;
    struct DateStamp todaystamp;

    dtime.dat_Stamp.ds_Days   = dstamp->ds_Days;
    dtime.dat_Stamp.ds_Minute = dstamp->ds_Minute;
    dtime.dat_Stamp.ds_Tick   = dstamp->ds_Tick;
    if (Tflag)
        dtime.dat_Format      = FORMAT_CDN;
    else
        dtime.dat_Format      = FORMAT_DOS;
    dtime.dat_Flags           = 0x0;
    dtime.dat_StrDay          = NULL;
    dtime.dat_StrDate         = datebuf;
    dtime.dat_StrTime         = timebuf;
    DateToStr(&dtime);
    DateStamp(&todaystamp);

    if (datebuf[0] == '0')              /* remove date leading zero */
        datebuf[0] = ' ';

    if (datebuf[0] == '-') {
show_blank:
        printf("            ");
    } else if (Tflag) {
        int day;
        int month;
        int year;
        if (sscanf(datebuf, "%d-%d-%d", &day, &month, &year) != 3)
            goto show_blank;
        if (year >= 70)
            year += 1900;
        else
            year += 2000;
        printf("%4d-%02d-%02d %s", year, month, day, timebuf);
    } else if ((dtime.dat_Stamp.ds_Days + 274 > todaystamp.ds_Days) &&
               (dtime.dat_Stamp.ds_Days < todaystamp.ds_Days + 91)) {
        /* It's over about nine months old; show year and no time */
        printf("%-3.3s %2.2s %5.5s", datebuf + 3,
                datebuf, timebuf);
    } else {
        printf("%-3.3s %2.2s  %d%.2s", datebuf + 3, datebuf,
                (datebuf[7] > '6') ? 19 : 20, datebuf + 7);
    }
}

static void
print_amiga_perms(uint perms, uint style, uint hmd_type)
{
    uint bit;
    if (style == 0) {
        /* Amiga style permissions */
        char permstr[] = "hsparwed ";
        perms ^= 0xf0;  // top bits are 'flag set' when 1
        for (bit = 0; bit <= 7; bit++)
            if (perms & BIT(bit))
                permstr[7 - bit] = '-';
        printf(permstr);
    } else {
        /* UNIX style */
        uint uperms = host_perms_from_amiga(perms);
        char utype[]   = "?-dlbcpswvD";
        char permstr[] = "-rwxrwxrwx ";
        if (hmd_type < sizeof (utype) - 1)
            permstr[0] = utype[hmd_type];  // 'd' for directory, etc
        for (bit = 0; bit < 9; bit++)
            if ((uperms & BIT(bit)) == 0)
                permstr[9 - bit] = '-';
        if (uperms & S_ISUID)
            permstr[3] = (permstr[3] == '-') ? 'S' : 's';
        if (uperms & S_ISGID)
            permstr[6] = (permstr[6] == '-') ? 'S' : 's';
        if (uperms & 0x10000)
            permstr[7] = (permstr[7] == '-') ? 'A' : 'a';  // Archived
        if (uperms & S_ISVTX)
            permstr[9] = (permstr[9] == '-') ? 'T' : 't';
        printf(permstr);
    }
}

#define LS_FLAG_LONG       0x0001  // long listing
#define LS_FLAG_ATIME      0x0002  // show last access time
#define LS_FLAG_CTIME      0x0004  // show creation time
#define LS_FLAG_ALL        0x0008  // show . and ..
#define LS_FLAG_DIR        0x0010  // show simple Amiga dir format
#define LS_FLAG_LIST       0x0020  // long Amiga list format
#define LS_FLAG_CLASSIFY   0x0040  // classify names (add / to dirs)
#define LS_FLAG_DIRENT     0x0080  // show directory entry


static uint
amiga_dir_type_to_hmd_type(LONG entry_type)
{
    switch (entry_type) {
        case ST_ROOT:
            return (HM_TYPE_VOLDIR);
        case ST_USERDIR:
        case ST_SOFTLINK:
            return (HM_TYPE_DIR);
        case ST_LINKDIR:
            return (HM_TYPE_LINK);
        case ST_FILE:
            return (HM_TYPE_FILE);
        case ST_LINKFILE:
            return (HM_TYPE_LINK);
        case ST_PIPEFILE:
            return (HM_TYPE_FIFO);
        default:
            return (HM_TYPE_UNKNOWN);
    }
}

static void
lls_show_fib(struct FileInfoBlock *fib, uint flags)
{
    uint noslash = 0;
    char filesize[32];
    const char *dname = fib->fib_FileName;
    uint hmd_type = amiga_dir_type_to_hmd_type(fib->fib_DirEntryType);
    char *cname;

    if ((dname[0] == '.') &&
        (dname[1] == '\0' || (dname[1] == '.' && dname[2] == '\0'))) {
        if ((flags & LS_FLAG_ALL) == 0)
            return;
        noslash = 1;
    }
    sprintf(filesize, "%8u", fib->fib_Size);
    if (flags & LS_FLAG_LIST) {
        /* Amiga "list" format */
        int namelen = strlen(dname);
        int filesizelen;
        int namemax;

        if ((hmd_type < ARRAY_SIZE(hmd_types)) && (hmd_type != HM_TYPE_FILE))
            strcpy(filesize, hmd_types[hmd_type]);
        filesizelen = strlen(filesize);
        namemax = 38 - filesizelen;
        if ((flags & LS_FLAG_LONG) && (namemax < namelen))
            namemax = namelen;
        printf("%-*.*s %s ", namemax, namemax, dname, filesize);
        print_amiga_perms(fib->fib_Protection, 0, hmd_type);
        print_daytime(&fib->fib_Date);
    } else if (flags & LS_FLAG_LONG) {
        /* Unix "ls -l" format */
        print_amiga_perms(fib->fib_Protection, 1, hmd_type);
        printf("%s ", filesize);
        print_daytime(&fib->fib_Date);
        printf(" %s", dname);
    } else {
        /* UNIX "ls" format */
        printf("%s", dname);
    }
    cname = fib->fib_Comment;
    if (flags & LS_FLAG_LONG) {
        if (hmd_type == HM_TYPE_VOLDIR) {
            printf(":");
        } else if (hmd_type == HM_TYPE_DIR) {
            if ((flags & LS_FLAG_CLASSIFY) && (noslash == 0))
                printf("/");
        } else if (hmd_type == HM_TYPE_LINK) {
            printf(" -> %s", cname);
        } else if (cname[0] != '\0') {
            printf("\n: %s", cname);
        }
    } else {
        if (hmd_type == HM_TYPE_DIR) {
            if ((flags & LS_FLAG_CLASSIFY) && (noslash == 0))
                printf("/");
        } else if (hmd_type == HM_TYPE_LINK) {
            if (flags & LS_FLAG_CLASSIFY)
                printf("@");
        }
    }
    printf("\n");
}

static rc_t
lls_wild_cb(void *arg, const char *prefix, const char *name, uint isdir,
            void *ent)
{
    UNUSED(prefix);
    UNUSED(name);
    UNUSED(isdir);
    lls_show_fib((struct FileInfoBlock *) ent, *(uint *) arg);
    return (RC_SUCCESS);
}

/*
 * lls_show_wild
 * -------------
 * Show local directory entries which match a wildcard. Like the AmigaDOS
 * DIR command, matching directories are shown as entries, not descended.
 */
static rc_t
lls_show_wild(const char *name, uint flags)
{
    uint nmatch = 0;
    rc_t rc = local_wild_scan(name, lls_wild_cb, &flags, &nmatch, 0);

    if ((rc == RC_SUCCESS) && (nmatch == 0)) {
        printf("No match for %s\n", name);
        rc = RC_FAILURE;
    }
    return (rc);
}

static rc_t
lls_show(const char *name, uint flags)
{
    BPTR lock;
    uint isdir = 0;
    struct FileInfoBlock fib;

    if (has_wildcard(name))
        return (lls_show_wild(name, flags));

    lock = Lock(name, ACCESS_READ);
    if (lock == 0) {
        printf("Failed to open %s\n", name);
        return (RC_FAILURE);
    }
    if (Examine(lock, &fib) == 0) {
        printf("%s can not be examined\n", name);
        UnLock(lock);
        return (RC_FAILURE);
    }
    switch (fib.fib_DirEntryType) {
        case ST_ROOT:
        case ST_USERDIR:
        case ST_SOFTLINK:
        case ST_LINKDIR:
            isdir = 1;
            break;
    }

    if (isdir && ((flags & LS_FLAG_DIRENT) == 0)) {
        while (ExNext(lock, &fib) != 0) {
            lls_show_fib(&fib, flags);
        }
    } else {
        lls_show_fib(&fib, flags);
    }
    UnLock(lock);
    return (RC_SUCCESS);
}

rc_t
cmd_lls(int argc, char * const *argv)
{
    int arg;
    rc_t rc = RC_SUCCESS;
    rc_t rc2;
    uint flags = 0;
    uint did_show = 0;

    if ((strcmp(argv[0], "llist") == 0) || (strcmp(argv[0], "!list") == 0))
        flags |= LS_FLAG_LIST;
    else if ((strcmp(argv[0], "ldir") == 0) || (strcmp(argv[0], "!dir") == 0))
        flags |= LS_FLAG_DIR;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    case 'a':
                    case 'A':
                        flags |= LS_FLAG_ALL;  // all
                        break;
                    case 'd':
                        flags |= LS_FLAG_DIRENT;    // directory entry
                        break;
                    case 'F':
                        flags |= LS_FLAG_CLASSIFY;  // classify ( dir/ )
                        break;
                    case 'l':
                        flags |= LS_FLAG_LONG;   // long (Unix ls -l))
                        break;
                    case 'L':
                        flags |= LS_FLAG_LIST;   // list (Amiga list)
                        break;
                    default:
                        printf("Unknown argument -%s\n"
                               "Usage:\n", ptr);
                        printf("    %s -A  - show . and ..\n"
                               "    %s -d  - show directory itself instead "
                                            "of contents\n"
                               "    %s -l  - show long listing with file "
                                            "size and date\n",
                               argv[0], argv[0], argv[0]);
                        return (RC_BAD_PARAM);
                }
            }
        }
    }

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr != '-') {
            did_show++;
            rc2 = lls_show(ptr, flags);
            if (rc == RC_SUCCESS)
                rc = rc2;
        }
    }
    if (did_show == 0) {
        rc2 = lls_show("", flags);
        if (rc == RC_SUCCESS)
            rc = rc2;
    }
    return (rc);
}

static uint
show_dirent(hm_fdirent_t *dent, uint flags)
{
    uint  noslash = 0;
    uint  entlen = dent->hmd_elen;
    char *dname  = (char *) (dent + 1);
    char *cname;
    struct DateStamp ds;
    uint sec;
    char filesize[32];

    if (entlen > 256) {
        printf("Corrupt entlen=%x for %.20s\n", entlen, dname);
        return (0);
    }
    if ((dname[0] == '.') &&
        (dname[1] == '\0' || (dname[1] == '.' && dname[2] == '\0'))) {
        if ((flags & LS_FLAG_ALL) == 0)
            return (entlen);
        noslash = 1;
    }
    if (flags & (LS_FLAG_LIST | LS_FLAG_LONG)) {
        /* Work around fact clib2 can't print 64-bit values */
        char buf[32];
        uint64_t val = ((uint64_t) dent->hmd_size_hi << 32) |
                       dent->hmd_size_lo;
        sprintf(filesize, "%10s", ull_to_str(val, buf, sizeof (buf)));

        if (flags & LS_FLAG_CTIME)
            sec = dent->hmd_ctime;
        else if (flags & LS_FLAG_ATIME)
            sec = dent->hmd_atime;
        else
            sec = dent->hmd_mtime;
        unix_time_to_amiga_datestamp(sec, &ds);
    }

    if (flags & LS_FLAG_LIST) {
        /* Amiga "list" format */
        int namelen = strlen(dname);
        int filesizelen;
        int namemax;

        if ((dent->hmd_type < ARRAY_SIZE(hmd_types)) &&
            (dent->hmd_type != HM_TYPE_FILE))
            strcpy(filesize, hmd_types[dent->hmd_type]);
        filesizelen = strlen(filesize);

        namemax = 38 - filesizelen;
        if ((flags & LS_FLAG_LONG) && (namemax < namelen))
            namemax = namelen;
        printf("%-*.*s %s ", namemax, namemax, dname, filesize);
        print_amiga_perms(dent->hmd_aperms, 0, dent->hmd_type);
        print_daytime(&ds);
    } else if (flags & LS_FLAG_LONG) {
        /* Unix "ls -l" format */
        print_amiga_perms(dent->hmd_aperms, 1, dent->hmd_type);
        printf("%s ", filesize);
        print_daytime(&ds);
        printf(" %s", dname);
    } else {
        /* UNIX "ls" format */
        printf("%s", dname);
    }
    cname = dname + strlen(dname) + 1;
    if (flags & LS_FLAG_LONG) {
        if (dent->hmd_type == HM_TYPE_DIR) {
            if ((flags & LS_FLAG_CLASSIFY) && (noslash == 0))
                printf("/");
        } else if (dent->hmd_type == HM_TYPE_LINK) {
            printf(" -> %s", cname);
        } else if (cname[0] != '\0') {
            printf("\n: %s", cname);
        }
    } else {
        if (dent->hmd_type == HM_TYPE_DIR) {
            if ((flags & LS_FLAG_CLASSIFY) && (noslash == 0))
                printf("/");
        } else if (dent->hmd_type == HM_TYPE_LINK) {
            if (flags & LS_FLAG_CLASSIFY)
                printf("@");
        }
    }
    printf("\n");
    return (entlen);
}

static rc_t
ls_wild_cb(void *arg, const char *prefix, const char *name, uint isdir,
           void *ent)
{
    UNUSED(prefix);
    UNUSED(name);
    UNUSED(isdir);
    (void) show_dirent((hm_fdirent_t *) ent, *(uint *) arg);
    return (RC_SUCCESS);
}

/*
 * ls_show_wild
 * ------------
 * Show remote directory entries which match a wildcard. Matching
 * directories are shown as entries (as with "ls -d"), not descended.
 */
static rc_t
ls_show_wild(const char *name, uint flags)
{
    uint nmatch = 0;
    rc_t rc = remote_wild_scan(name, ls_wild_cb, &flags, &nmatch, 0);

    if ((rc == RC_SUCCESS) && (nmatch == 0)) {
        printf("No match for %s\n", name);
        rc = RC_FAILURE;
    }
    return (rc);
}

static rc_t
ls_show(const char *name, uint flags)
{
    handle_t handle;
    uint     type;
    uint     rlen;
    uint     pos;
    uint     rc;
    uint     open_mode = HM_MODE_READ;
    uint     entlen;
    uint8_t *data;
    hm_fdirent_t *dent;

    if (has_wildcard(name))
        return (ls_show_wild(name, flags));

    if (flags & LS_FLAG_DIRENT) {
        /* Open file or dir as directory entry (like STAT) */
        open_mode = HM_MODE_READDIR;
        open_mode |= HM_MODE_NOFOLLOW;
    }

    /* Open directory */
try_open_again:
    rc = sm_fopen(cwd_handle, name, open_mode, &type, 0, &handle);

    if ((handle == 0) && ((open_mode & HM_MODE_DIR) == 0)) {
        // Might need to open as dir entries to show files which can not
        // be opened (FIFO, BDEV, file with no read permission, etc.)
        // (Wildcards are handled before this point by ls_show_wild().)
        /* Open as directory entries */
        open_mode = HM_MODE_READDIR;
        goto try_open_again;
    }
    if (rc != KM_STATUS_OK) {
        printf("Failed to open %s: %s\n", name, smash_err(rc));
        return (RC_FAILURE);
    }
    if (((type != HM_TYPE_DIR) && (type != HM_TYPE_VOLDIR)) &&
        ((open_mode & HM_MODE_DIR) == 0)) {
//      printf("not a dir (%u)\n", type);
        sm_fclose(handle);
        open_mode = HM_MODE_READDIR;
        goto try_open_again;
    }
    while (1) {
        rc = sm_fread(handle, DIRBUF_SIZE, (void **) &data, &rlen, 0);
        if ((rlen == 0) && (rc != KM_STATUS_EOF)) {
            printf("Dir read failed: %s\n", smash_err(rc));
            goto ls_fail;
        }
#ifdef LS_DUMP_READ
        dump_memory(data, rlen, VALUE_UNASSIGNED);
#endif
        for (pos = 0; pos < rlen; ) {
            dent = (hm_fdirent_t *)(((uintptr_t) data) + pos);
            entlen = show_dirent(dent, flags);
            if (entlen == 0)
                break;
            pos += sizeof (*dent) + entlen;

            if (is_user_abort()) {
                printf("^C\n");
                sm_fclose(handle);
                return (RC_USR_ABORT);
            }
        }
        if (rc == KM_STATUS_EOF) {
            rc = RC_SUCCESS;
            break;  // End of directory reached
        }
    }
ls_fail:
    sm_fclose(handle);
    if (rc == 0)
        return (RC_SUCCESS);
    else
        return (RC_FAILURE);
}

rc_t
cmd_ls(int argc, char * const *argv)
{
    int arg;
    rc_t rc = RC_SUCCESS;
    rc_t rc2;
    uint flags = 0;
    uint did_show = 0;

    if (strcmp(argv[0], "list") == 0)
        flags |= LS_FLAG_LIST;
    else if (strcmp(argv[0], "dir") == 0)
        flags |= LS_FLAG_DIR;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    case 'a':
                    case 'A':
                        flags |= LS_FLAG_ALL;  // all
                        break;
                    case 'c':
                        flags |= LS_FLAG_CTIME;  // creation time
                        flags |= LS_FLAG_LONG;   // long
                        break;
                    case 'd':
                        flags |= LS_FLAG_DIRENT;    // directory entry
                        break;
                    case 'F':
                        flags |= LS_FLAG_CLASSIFY;  // classify ( dir/ )
                        break;
                    case 'l':
                        flags |= LS_FLAG_LONG;   // long (Unix ls -l))
                        break;
                    case 'L':
                        flags |= LS_FLAG_LIST;   // list (Amiga list)
                        break;
                    case 'u':
                        flags |= LS_FLAG_ATIME;  // access time
                        flags |= LS_FLAG_LONG;   // long
                        break;
                    default:
                        printf("Unknown argument -%s\n"
                               "Usage:\n", ptr);
                        printf("    %s -A  - show . and ..\n"
                               "    %s -c  - show file creation time\n"
                               "    %s -d  - show directory itself instead "
                                            "of contents\n"
                               "    %s -l  - show long listing with file "
                                            "size and date\n"
                               "    %s -u  - show file last access time\n",
                               argv[0], argv[0], argv[0], argv[0], argv[0]);
                        return (RC_BAD_PARAM);
                }
            }
        }
    }
    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr != '-') {
            did_show++;
            rc2 = ls_show(ptr, flags);
            if (rc == RC_SUCCESS)
                rc = rc2;
        }
    }
    if (did_show == 0) {
        rc2 = ls_show(".", flags);
        if (rc == RC_SUCCESS)
            rc = rc2;
    }
    return (rc);
}

rc_t
lmkdir_work(const char *name, uint flag_path)
{
    BPTR lock;
    lock = CreateDir(name);
    if (lock == 0) {
        rc_t rc = RC_FAILURE;
        if (flag_path) {
            char *tname = strdup(name);
            char *ptr = tname;

            if (tname == NULL)
                return (RC_FAILURE);

            /* Go to end of name string */
            while (*ptr != '\0')
                ptr++;

            /* Remove final directory element and try again */
            while (--ptr > tname) {
                if (*ptr == '/') {
                    *ptr = '\0';
                    rc = lmkdir_work(tname, flag_path);
                    break;
                }
            }
            free(tname);
            if (rc == RC_SUCCESS) {
                lock = CreateDir(name);
                if (lock == 0)
                    return (RC_FAILURE);
                UnLock(lock);
                return (RC_SUCCESS);
            }
        }
        if (rc != RC_SUCCESS) {
            lock = Lock(name, ACCESS_READ);
            printf("Failed to create %s", name);
            if (lock != 0)
                printf(": object exists");
            printf("\n");
            if (lock != 0)
                UnLock(lock);
        }
        return (rc);
    }
    UnLock(lock);
    return (RC_SUCCESS);
}

#ifdef ALLOW_CREATE_LINK
rc_t
cmd_ln(int argc, char * const *argv)
{
    int arg;
    const char *name_tgt = NULL;
    const char *name     = NULL;
    uint do_remote = 0;
    uint flag_hard_link = 0;
    rc_t rc;

    if ((strcmp(argv[0], "ln") == 0) || (strcmp(argv[0], "makelink") == 0))
        do_remote = 1;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    case 'h':
                        flag_hard_link++;
                        break;
                    case 's':
                        /* soft link (symlink) is default */
                        break;
                    default:
                        printf("Unknown argument -%s\n"
                               "Usage:\n", ptr);
                        printf("    %s <tgt> <new>\n", argv[0]);
                        return (RC_BAD_PARAM);
                }
            }
        }
    }
    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr != '-') {
            if (name_tgt == NULL) {
                name_tgt = ptr;
            } else if (name == NULL) {
                name = ptr;
            } else {
                printf("Too many arguments to %s: '%s' '%s' and '%s'\n",
                       argv[0], name_tgt, name, ptr);
                return (RC_FAILURE);
            }
        }
    }
    if (name == NULL) {
        printf("Need to supply a target name and a new filename\n");
        return (RC_USER_HELP);
    }
    if (do_remote) {
        uint linktype = flag_hard_link ? HM_TYPE_HLINK : HM_TYPE_LINK;
        rc = sm_fcreate(cwd_handle, name, name_tgt, linktype, 0);
        if (rc != RC_SUCCESS) {
            printf("Failed to link %s to existing %s: %s\n",
                   name, name_tgt, smash_err(rc));
        }
    } else {
        rc = RC_SUCCESS;
        BPTR dest;
        if (flag_hard_link) {
            dest = Lock(name_tgt, SHARED_LOCK);
        } else {
            dest = (BPTR) name_tgt;
            if (dest == 0) {
                printf("Failed to open %s\n", name_tgt);
                return (RC_FAILURE);
            }
        }
        if (MakeLink(name, dest, !flag_hard_link) == 0) {
            printf("Failed to create link %s to %s\n", name, name_tgt);
            rc = RC_FAILURE;
        }
    }
    return (rc);
}
#endif /* ALLOW_CREATE_LINK */

rc_t
cmd_lrm(int argc, char * const *argv)
{
    int arg;
    uint did_rm = 0;
    rc_t rc = RC_SUCCESS;
    rc_t rc2;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    default:
                        printf("Unknown argument -%s\n"
                               "Usage:\n", ptr);
                        printf("    %s <path...>\n", argv[0]);
                        return (RC_BAD_PARAM);
                }
            }
        }
    }
    for (arg = 1; arg < argc; arg++) {
        const char *name = argv[arg];
        if (*name != '-') {
            uint        cur;
            uint        nrm = 0;
            uint        wild = has_wildcard(name);
            wild_list_t wl;

            did_rm++;
            rc2 = wild_expand(name, 1, &wl);
            if (rc2 != RC_SUCCESS) {
                if (rc2 == RC_USR_ABORT)
                    return (rc2);
                rc = RC_FAILURE;
                continue;
            }
            for (cur = 0; cur < wl.wl_count; cur++) {
                const char *fname = wl.wl_ent[cur].we_name;
                BPTR lock;
                struct FileInfoBlock fib;

                if (wild && wl.wl_ent[cur].we_isdir)
                    continue;  // Directories matched by wildcard are skipped
                nrm++;

                lock = Lock(fname, SHARED_LOCK);
                if (lock == 0) {
                    printf("Failed to lock %s\n", fname);
                    rc = RC_FAILURE;
                    continue;
                }
                if (Examine(lock, &fib) == 0) {
                    printf("Failed to examine %s\n", fname);
                    UnLock(lock);
                    rc = RC_FAILURE;
                    continue;
                }
                UnLock(lock);
                if (fib.fib_DirEntryType >= 0) {
                    printf("%s is not a file\n", fname);
                    rc = RC_FAILURE;
                    continue;
                }

                if (DeleteFile(fname) == 0) {
                    printf("Failed to delete %s\n", fname);
                    rc = RC_FAILURE;
                    continue;
                }
            }
            wild_list_free(&wl);
            if (wild && (nrm == 0)) {
                printf("No files match %s\n", name);
                rc = RC_FAILURE;
            }
        }
    }
    if (did_rm == 0) {
        printf("Need to supply at least one filename to delete\n");
        return (RC_USER_HELP);
    }
    return (rc);
}

rc_t
lrmdir_work(const char *name, uint flag_path)
{
    BPTR lock;
    struct FileInfoBlock fib;

    lock = Lock(name, SHARED_LOCK);
    if (lock == 0) {
        printf("Failed to lock %s\n", name);
        return (RC_FAILURE);
    }
    if (Examine(lock, &fib) == 0) {
        printf("Failed to examine %s\n", name);
        UnLock(lock);
        return (RC_FAILURE);
    }
    UnLock(lock);

    if (fib.fib_DirEntryType < 0) {
        printf("%s is not a directory\n", name);
        return (RC_FAILURE);
    }

    if (DeleteFile(name) == 0) {
        printf("Failed to delete %s\n", name);
        return (RC_FAILURE);
    }

    if (flag_path) {
        rc_t rc = RC_SUCCESS;
        char *ptr;
        char *tname = strdup(name);

        if (tname == NULL)
            return (RC_FAILURE);
        for (ptr = tname; *ptr != '\0'; ptr++)
            ;
        for (--ptr; ptr > tname; ptr--) {
            if (*ptr == '/') {
                *ptr = '\0';
                rc = lrmdir_work(tname, 0);
                if (rc != RC_SUCCESS)
                    break;
            }
        }
        free(tname);
    }
    return (RC_SUCCESS);
}

rc_t
cmd_lrmdir(int argc, char * const *argv)
{
    int  arg;
    rc_t rc;
    rc_t rc_all = RC_SUCCESS;
    uint flag_path = 0;
    uint did_rmdir = 0;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    case 'p':
                        flag_path++;  // delete full path
                        break;
                    default:
                        printf("Unknown argument -%s\n"
                               "Usage:\n", ptr);
                        printf("    %s [-p] <path...>\n", argv[0]);
                        return (RC_BAD_PARAM);
                }
            }
        }
    }
    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr != '-') {
            uint        cur;
            uint        nrm = 0;
            uint        wild = has_wildcard(ptr);
            wild_list_t wl;

            did_rmdir++;
            rc = wild_expand(ptr, 1, &wl);
            if (rc != RC_SUCCESS) {
                if (rc == RC_USR_ABORT)
                    return (rc);
                rc_all = RC_FAILURE;
                continue;
            }
            for (cur = 0; cur < wl.wl_count; cur++) {
                if (wild && !wl.wl_ent[cur].we_isdir)
                    continue;  // Files matched by wildcard are skipped
                nrm++;
                rc = lrmdir_work(wl.wl_ent[cur].we_name, flag_path);
                if (rc != RC_SUCCESS) {
                    rc_all = RC_FAILURE;
                    if (!wild) {
                        wild_list_free(&wl);
                        return (rc);  // Explicit names stop at first failure
                    }
                }
            }
            wild_list_free(&wl);
            if (wild && (nrm == 0)) {
                printf("No directories match %s\n", ptr);
                rc_all = RC_FAILURE;
            }
        }
    }
    if (did_rmdir == 0) {
        printf("Need to supply at least one directory to delete\n");
        return (RC_USER_HELP);
    }
    return (rc_all);
}

rc_t
mkdir_work(const char *name, uint flag_path)
{
    rc_t rc;

    rc = sm_fcreate(cwd_handle, name, "", HM_TYPE_DIR, 0);
    if (rc != RC_SUCCESS) {
        if (flag_path) {
            char *tname = strdup(name);
            char *ptr = tname;

            if (tname == NULL)
                return (RC_FAILURE);

            /* Go to end of name string */
            while (*ptr != '\0')
                ptr++;

            /* Remove final directory element and try again */
            while (--ptr > tname) {
                if (*ptr == '/') {
                    *ptr = '\0';
                    rc = mkdir_work(tname, flag_path);
                    break;
                }
            }
            free(tname);
            if (rc == RC_SUCCESS) {
                rc = sm_fcreate(cwd_handle, name, "", HM_TYPE_DIR, 0);
                if (rc != RC_SUCCESS)
                    return (rc);
                return (RC_SUCCESS);
            }
        }
        if (rc != RC_SUCCESS) {
            printf("Failed to create %s: %s\n", name, smash_err(rc));
        }
        return (rc);
    }
    return (RC_SUCCESS);
}

/*
 * cmd_mkdir
 * ---------
 * This function handles both local (lmkdir) and remote (mkdir) commands.
 */
rc_t
cmd_mkdir(int argc, char * const *argv)
{
    int  arg;
    rc_t rc;
    uint flag_path = 0;
    uint did_mkdir = 0;
    uint do_remote = 0;

    if ((strcmp(argv[0], "mkdir") == 0) || (strcmp(argv[0], "makedir") == 0))
        do_remote = 1;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    case 'p':
                        flag_path++;  // create full path
                        break;
                    default:
                        printf("Unknown argument -%s\n"
                               "Usage:\n", ptr);
                        printf("    %s [-p] <path...>\n", argv[0]);
                        return (RC_BAD_PARAM);
                }
            }
        }
    }
    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr != '-') {
            did_mkdir++;
            if (do_remote)
                rc = mkdir_work(ptr, flag_path);
            else
                rc = lmkdir_work(ptr, flag_path);
            if (rc != RC_SUCCESS)
                return (rc);
        }
    }
    if (did_mkdir == 0) {
        printf("Need to supply at least one directory to create\n");
        return (RC_USER_HELP);
    }
    return (RC_SUCCESS);
}

/*
 * mv_one
 * ------
 * Rename or move a single local or remote object.
 */
static rc_t
mv_one(const char *name_old, const char *name_new, uint do_remote)
{
    if (do_remote) {
        /* sm_frename() reports any failure */
        if (sm_frename(cwd_handle, name_old, cwd_handle, name_new) !=
            KM_STATUS_OK)
            return (RC_FAILURE);
    } else {
        if (Rename(name_old, name_new) == 0) {
            printf("Failed to rename %s to %s\n", name_old, name_new);
            return (RC_FAILURE);
        }
    }
    return (RC_SUCCESS);
}

/*
 * same_path
 * ---------
 * Returns non-zero if two paths are the same, ignoring trailing slashes.
 */
static uint
same_path(const char *a, const char *b)
{
    uint alen = strlen(a);
    uint blen = strlen(b);

    while ((alen > 1) && (a[alen - 1] == '/'))
        alen--;
    while ((blen > 1) && (b[blen - 1] == '/'))
        blen--;
    return ((alen == blen) && (strncmp(a, b, alen) == 0));
}

/*
 * mv_wild
 * -------
 * Move all objects which match the wildcard in name_old. If name_new is a
 * directory, each object is moved into it and keeps its name. Otherwise
 * name_new is the new name, which only makes sense for a single match.
 * A matching directory is never moved into itself (so "mv * dir" is
 * safe when dir matches the wildcard).
 */
static rc_t
mv_wild(const char *name_old, const char *name_new, uint do_remote)
{
    uint        cur;
    uint        newisdir;
    rc_t        rc;
    rc_t        rc_all = RC_SUCCESS;
    wild_list_t wl;

    rc = wild_expand(name_old, !do_remote, &wl);
    if (rc != RC_SUCCESS)
        return (rc);

    newisdir = do_remote ? is_remote_dir(name_new) : is_dir(name_new);
    if ((wl.wl_count > 1) && !newisdir) {
        printf("Destination %s must be a directory to move multiple "
               "files\n", name_new);
        wild_list_free(&wl);
        return (RC_FAILURE);
    }

    for (cur = 0; cur < wl.wl_count; cur++) {
        const char *src = wl.wl_ent[cur].we_name;

        if (!newisdir) {
            rc = mv_one(src, name_new, do_remote);
        } else {
            const char *srcname = wild_split(src);
            uint        newlen  = strlen(name_new);
            char       *dstbuf;

            if (same_path(src, name_new))
                continue;  // Do not move a directory into itself
            dstbuf = malloc(newlen + strlen(srcname) + 2);
            if (dstbuf == NULL) {
                printf("malloc(%u) failure\n", newlen + strlen(srcname) + 2);
                rc_all = RC_FAILURE;
                break;
            }
            strcpy(dstbuf, name_new);
            if ((newlen > 0) && (dstbuf[newlen - 1] != '/') &&
                (dstbuf[newlen - 1] != ':'))
                dstbuf[newlen++] = '/';
            strcpy(dstbuf + newlen, srcname);
            rc = mv_one(src, dstbuf, do_remote);
            free(dstbuf);
        }
        if (rc != RC_SUCCESS)
            rc_all = RC_FAILURE;  // Keep going: later files may succeed
        if (is_user_abort()) {
            printf("^C\n");
            rc_all = RC_USR_ABORT;
            break;
        }
    }
    wild_list_free(&wl);
    return (rc_all);
}

rc_t
cmd_mv(int argc, char * const *argv)
{
    int arg;
    const char *name_old = NULL;
    const char *name_new = NULL;
    uint do_remote = 0;

    if ((strcmp(argv[0], "mv") == 0) || (strncmp(argv[0], "rename", 3) == 0))
        do_remote = 1;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    default:
                        printf("Unknown argument -%s\n"
                               "Usage:\n", ptr);
                        printf("    %s <old> <new>\n", argv[0]);
                        return (RC_BAD_PARAM);
                }
            }
        }
    }
    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr != '-') {
            if (name_old == NULL) {
                name_old = ptr;
            } else if (name_new == NULL) {
                name_new = ptr;
            } else {
                printf("Too many arguments to %s: '%s' '%s' and '%s'\n",
                       argv[0], name_old, name_new, ptr);
                return (RC_FAILURE);
            }
        }
    }
    if (name_new == NULL) {
        printf("Need to supply a filename to rename and new name\n");
        return (RC_USER_HELP);
    }
    if (has_wildcard(name_new)) {
        printf("Wildcard is not allowed in the new name: %s\n", name_new);
        return (RC_BAD_PARAM);
    }
    if (has_wildcard(name_old))
        return (mv_wild(name_old, name_new, do_remote));
    return (mv_one(name_old, name_new, do_remote));
}

static uint64_t
diff_dstamp(struct DateStamp *ds1, struct DateStamp *ds2)
{
    struct DateStamp ds_val;
    ds_val.ds_Days   = ds1->ds_Days   - ds2->ds_Days;
    ds_val.ds_Minute = ds1->ds_Minute - ds2->ds_Minute;
    ds_val.ds_Tick   = ds1->ds_Tick   - ds2->ds_Tick;
    if (ds_val.ds_Tick < 0) {
        ds_val.ds_Tick += TICKS_PER_MINUTE;
        ds_val.ds_Minute--;
    }
    if (ds_val.ds_Minute < 0) {
        ds_val.ds_Minute += MINUTES_PER_DAY;
        ds_val.ds_Days--;
    }
    return ((uint64_t) ds_val.ds_Tick * MS_PER_TICK +
            (uint64_t) ds_val.ds_Minute * 60 * 1000 +
            (uint64_t) ds_val.ds_Days * 24 * 60 * 60 * 1000);
}

/*
 * put_file
 * --------
 * Sends a single local file to the remote. If resume is set and the
 * remote file exists, the transfer continues from the end of the
 * remote file.
 */
static rc_t
put_file(const char *src, const char *dst, uint resume)
{
    int      bytes;
    uint     diff;
    uint     filesize;
    uint     rc;
    uint     rlen;
    uint     type;
    uint     buflen = 32768;
    uint     mode = HM_MODE_WRITE | HM_MODE_CREATE | HM_MODE_TRUNC;
    char    *bufptr;
    char    *bufdata;
    BPTR     fh;
    handle_t handle;
    uint64_t pos = 0;
    uint64_t start_pos = 0;
    uint64_t time_start;
    uint64_t time_end;
    progress_t prog;
    struct FileInfoBlock fib;

    if (get_file_fib(src, &fib)) {
        printf("Failed to open %s for STAT\n", src);
        return (RC_FAILURE);
    }

    filesize = fib.fib_Size;

    if (resume) {
        if (remote_file_stat(dst, &start_pos, NULL, NULL) != KM_STATUS_OK)
            start_pos = 0;  // Remote file does not exist: put whole file
        if (start_pos > filesize) {
            printf("Remote file %s is larger than local; can not "
                   "continue\n", dst);
            return (RC_FAILURE);
        }
        if (start_pos != 0) {
            printf("Put %s as %s ", src, dst);
            print_size(filesize);
            if (resume_check(dst, src, start_pos) != RC_SUCCESS)
                return (RC_FAILURE);
            if (start_pos == filesize) {
                printf("already complete\n");
                return (RC_SUCCESS);
            }
            printf("continue at %u KB ", (uint) ((start_pos + 512) >> 10));
        }
        if (start_pos != 0)
            mode &= ~HM_MODE_TRUNC;
    }

    fh = Open((STRPTR) src, MODE_OLDFILE);
    if (fh == 0) {
        printf("Failed to open %s for read\n", src);
        return (RC_FAILURE);
    }

    rc = sm_fopen(cwd_handle, dst, mode, &type, fib.fib_Protection, &handle);
    if (rc != KM_STATUS_OK) {
        printf("Failed to open %s for write: %s\n", dst, smash_err(rc));
        Close(fh);
        return (RC_FAILURE);
    }
    if (start_pos != 0) {
        uint64_t new_pos;
        rc = sm_fseek(handle, SEEK_OFFSET_BEGINNING, start_pos, &new_pos,
                      NULL, HM_SEEK_FLAG_NOEXTEND);
        if ((rc != KM_STATUS_OK) || (new_pos != start_pos) ||
            (Seek(fh, (LONG) start_pos, OFFSET_BEGINNING) < 0)) {
            printf("Failed to seek %s to %u\n", dst, (uint) start_pos);
            Close(fh);
            sm_fclose(handle);
            return (RC_FAILURE);
        }
        pos = start_pos;
    }
    bufptr = malloc(buflen + sizeof (hm_freadwrite_t));
    if (bufptr == NULL) {
        printf("Failed to allocate %u bytes\n",
               buflen + sizeof (hm_freadwrite_t));
        Close(fh);
        sm_fclose(handle);
        return (RC_FAILURE);
    }
    bufdata = bufptr + sizeof (hm_freadwrite_t);
    if (start_pos == 0) {
        printf("Put %s as %s ", src, dst);
        print_size(filesize);
    }
    fflush(stdout);

    rc = RC_SUCCESS;
    progress_start(&prog, filesize);
    time_start = smash_time();
    while (pos < filesize) {
        if (is_user_abort()) {
            printf("^C\n");
            free(bufptr);
            Close(fh);
            sm_fclose(handle);
            return (RC_USR_ABORT);
        }
        rlen = buflen;
        if (rlen > filesize - pos)
            rlen = filesize - pos;
        bytes = Read(fh, bufdata, rlen);
        if (bytes < (int) rlen) {
            printf("Failed to read all bytes from %s at pos %x\n",
                   src, (uint) pos);
            rc = RC_FAILURE;
            break;
        }
        rc = sm_fwrite(handle, bufptr, bytes, 1, 0);
        if (rc != KM_STATUS_OK) {
            printf("Remote write %s failed at pos %x: %s\n",
                   dst, (uint) pos, smash_err(rc));
            rc = RC_FAILURE;
            break;
        }

        pos += bytes;
        progress_update(&prog, pos);
    }

    time_end = smash_time();
    progress_erase(&prog);
    diff = (uint) (time_end - time_start);
    if (flag_debug)
        printf("%u usec  ", diff);
    printf(" %u KB/sec\n", calc_kb_sec(diff, pos - start_pos));
    free(bufptr);
    Close(fh);
    sm_fclose(handle);
    return (rc);
}

static rc_t
put_files(const char *src, const char *dst, uint resume, uint multi)
{
    rc_t     rc;
    char    *dstbuf = NULL;

    if (is_dir(src))
        return (xfer_tree(src, dst, resume, 1, multi));

    if (dst == NULL) {
        /* Need to trim dst file name from src name */
        for (dst = src; *dst != '\0'; dst++)
            ;
        if (dst > src)
            dst--;
        if (*dst == '/') {
            printf("%s is not a directory\n", src);
            return (RC_FAILURE);
        }
        for (; dst > src; dst--)
            if ((dst[-1] == '/') || (dst[-1] == ':'))
                break;
    }
    if (is_remote_dir(dst)) {
        /* Put into remote directory using only the name part of src */
        const char *srcname = wild_split(src);
        uint dstlen = strlen(dst);
        uint alloclen = dstlen + strlen(srcname) + 2;
        dstbuf = malloc(alloclen);
        if (dstbuf == NULL) {
            printf("malloc(%u) failure\n", alloclen);
            return (RC_FAILURE);
        }
        strcpy(dstbuf, dst);
        if ((dstlen > 0) && (dstbuf[dstlen - 1] != '/') &&
                            (dstbuf[dstlen - 1] != ':')) {
            dstbuf[dstlen++] = '/';
        }
        strcpy(dstbuf + dstlen, srcname);
        dst = dstbuf;
    }

    /* Simple file put (for now) */
    rc = put_file(src, dst, resume);

    if (dstbuf != NULL)
        free(dstbuf);

    return (rc);
}

rc_t
cmd_put(int argc, char * const *argv)
{
    int         arg;
    int         nnames = 0;
    int         nsrc;
    rc_t        rc = RC_SUCCESS;
    rc_t        rc2;
    const char *dst = NULL;
    const char *names[MAX_ARGS];
    uint        resume = 0;
    uint        recursive = 0;

    /* "reput" is an alias for "put -c" */
    if (strncmp(argv[0], "re", 2) == 0)
        resume = 1;

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (strcmp(ptr, "--continue") == 0) {
            resume = 1;
        } else if (strcmp(ptr, "--recursive") == 0) {
            recursive = 1;
        } else if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    case 'c':  // Continue (resume) a partial transfer
                    case 'z':  // Hidden alias for -c
                        resume = 1;
                        break;
                    case 'r':  // Recursive: wildcards also match dirs
                        recursive = 1;
                        break;
                    default:
                        printf("Unknown argument -%s\n", ptr);
                        printf(cmd_put_help);
                        return (RC_BAD_PARAM);
                }
            }
        } else if (nnames < MAX_ARGS) {
            names[nnames++] = ptr;
        }
    }

    if (is_user_abort()) {
        printf("^C\n");
        return (RC_USR_ABORT);
    }

    if (nnames == 0) {
        printf(cmd_put_help);
        return (RC_BAD_PARAM);
    }

    /*
     * Determine the remote destination, if there is one:
     *     put <src> <dst>            dst is a remote file name or directory
     *     put <src...> <remotedir>   last name is a remote directory
     * A name which contains a wildcard is always a source.
     */
    nsrc = nnames;
    if ((nnames == 2) && !has_wildcard(names[1])) {
        dst  = names[1];
        nsrc = 1;
    } else if ((nnames > 2) && !has_wildcard(names[nnames - 1]) &&
               is_remote_dir(names[nnames - 1])) {
        dst  = names[nnames - 1];
        nsrc = nnames - 1;
    }

    for (arg = 0; arg < nsrc; arg++) {
        uint        cur;
        uint        did_put = 0;
        uint        stop = 0;
        uint        wild = has_wildcard(names[arg]);
        wild_list_t wl;

        rc2 = wild_expand(names[arg], 1, &wl);
        if (rc2 != RC_SUCCESS) {
            if (rc2 == RC_USR_ABORT)
                return (rc2);
            rc = RC_FAILURE;
            continue;
        }
        if ((dst != NULL) && (wl.wl_count > 1) && !is_remote_dir(dst)) {
            printf("Destination %s must be a remote directory to put "
                   "multiple files\n", dst);
            wild_list_free(&wl);
            return (RC_FAILURE);
        }

        for (cur = 0; cur < wl.wl_count; cur++) {
            if (wild && wl.wl_ent[cur].we_isdir && !recursive)
                continue;  // Dirs matched by wildcard need -r
            did_put++;
            rc2 = put_files(wl.wl_ent[cur].we_name, dst, resume,
                            wild || (nsrc > 1));
            if (rc2 != RC_SUCCESS) {
                rc = rc2;
                if ((rc2 == RC_USR_ABORT) || !wild) {
                    stop = 1;  // Explicit names stop at first failure
                    break;
                }
            }
        }
        wild_list_free(&wl);
        if (stop)
            return (rc);
        if (wild && (did_put == 0)) {
            printf("No files match %s\n", names[arg]);
            rc = RC_FAILURE;
        }
    }
    return (rc);
}

rc_t
cmd_pwd(int argc, char * const *argv)
{
    UNUSED(argc);
    UNUSED(argv);
    printf("%s\n", cwd);
    return (RC_SUCCESS);
}

#define RM_TYPE_ANY  0
#define RM_TYPE_FILE 1
#define RM_TYPE_DIR  2

static rc_t
rm_object(const char *name, uint rm_type)
{
    uint rc;
    uint type;
    handle_t handle;

    if (rm_type != RM_TYPE_ANY) {
        rc = sm_fopen(cwd_handle, name, HM_MODE_READDIR, &type, 0, &handle);
        if (rc != KM_STATUS_OK) {
            printf("Failed to open %s: %s\n", name, smash_err(rc));
            return (RC_FAILURE);
        }

        if ((rm_type == RM_TYPE_FILE) &&
            ((type == HM_TYPE_DIR) || (type == HM_TYPE_VOLUME) ||
             (type == HM_TYPE_VOLDIR))) {
            printf("%s is not a file (%x)\n", name, type);
            sm_fclose(handle);
            return (RC_FAILURE);
        }
        if ((rm_type == RM_TYPE_DIR) &&
            (type != HM_TYPE_DIR) && (type != HM_TYPE_VOLUME) &&
            (type != HM_TYPE_VOLDIR)) {
            printf("%s is not a directory (%x)\n", name, type);
            sm_fclose(handle);
            return (RC_FAILURE);
        }
        sm_fclose(handle);
    }
    return (sm_fdelete(cwd_handle, name));
}

rc_t
cmd_rm(int argc, char * const *argv)
{
    int arg;
    uint rm_type;
    uint did_rm = 0;
    rc_t rc = RC_SUCCESS;
    rc_t rc2;

    if (strncmp(argv[0], "delete", 3) == 0)
        rm_type = RM_TYPE_ANY;
    else if (strcmp(argv[0], "rmdir") == 0)
        rm_type = RM_TYPE_DIR;
    else
        rm_type = RM_TYPE_FILE;  // "rm"

    for (arg = 1; arg < argc; arg++) {
        const char *ptr = argv[arg];
        if (*ptr == '-') {
            while (*(++ptr) != '\0') {
                switch (*ptr) {
                    default:
                        printf("Unknown argument -%s\n"
                               "Usage:\n", ptr);
                        printf("    %s <path...>\n", argv[0]);
                        return (RC_BAD_PARAM);
                }
            }
        }
    }
    for (arg = 1; arg < argc; arg++) {
        const char *name = argv[arg];
        if (*name != '-') {
            uint        cur;
            uint        nrm = 0;
            uint        wild = has_wildcard(name);
            wild_list_t wl;

            did_rm++;
            rc2 = wild_expand(name, 0, &wl);
            if (rc2 != RC_SUCCESS) {
                if (rc2 == RC_USR_ABORT)
                    return (rc2);
                rc = RC_FAILURE;
                continue;
            }
            for (cur = 0; cur < wl.wl_count; cur++) {
                /* Wildcards only remove entries of the requested type */
                if (wild) {
                    if ((rm_type == RM_TYPE_FILE) && wl.wl_ent[cur].we_isdir)
                        continue;
                    if ((rm_type == RM_TYPE_DIR) && !wl.wl_ent[cur].we_isdir)
                        continue;
                }
                nrm++;
                rc2 = rm_object(wl.wl_ent[cur].we_name, rm_type);
                if (rc == RC_SUCCESS)
                    rc = rc2;
            }
            wild_list_free(&wl);
            if (wild && (nrm == 0)) {
                printf("No %s match %s\n",
                       (rm_type == RM_TYPE_DIR) ? "directories" : "files",
                       name);
                rc = RC_FAILURE;
            }
        }
    }
    if (did_rm == 0) {
        printf("Need to supply at least one filename to delete\n");
        return (RC_USER_HELP);
    }
    return (rc);
}

rc_t
cmd_time(int argc, char * const *argv)
{
    struct DateStamp stime;
    struct DateStamp etime;
    rc_t     rc;

    if ((argc <= 2) || (strcmp(argv[1], "cmd") != 0)) {
        printf("error: time command requires cmd and command to execute\n");
        return (RC_USER_HELP);
    }
    argv += 2;
    argc -= 2;

    DateStamp(&stime);
    rc = cmd_exec_argv(argc, argv);
    DateStamp(&etime);
    printf("%u ms\n", (uint)diff_dstamp(&etime, &stime));
    if (rc == RC_USER_HELP)
        rc = RC_FAILURE;

    return (rc);
}

rc_t
cmd_version(int argc, char * const *argv)
{
    UNUSED(argc);
    UNUSED(argv);
    printf("%s\n", version + 7);
    return (RC_SUCCESS);
}

int
main(int argc, char *argv[])
{
    int rc;
    char *cmdbuf;

    cwd = strdup("");

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds="
    SysBase = *(struct ExecBase **)4UL;
#pragma GCC diagnostic pop


    cpu_control_init();  // cpu_type, SysBase
    sm_rom_bus_detect(); // 16-bit or 32-bit ROM bus

    cmdbuf = cmd_string_from_argv(argc - 1, argv + 1);

    if (cmdbuf == NULL) {
        rc = cmdline();
    } else {
        rc = cmd_exec_string(cmdbuf);
        free(cmdbuf);
    }
    if (cwd != NULL)
        free(cwd);
    if (cwd_handle != 0xffffffff)
        sm_fclose(cwd_handle);
    if (save_currentdir != 0) {
        BPTR old_lock = CurrentDir(save_currentdir);
        UnLock(old_lock);
    }
    sm_file_exit();
    exit(rc);
}
