/*
 * This is free and unencumbered software released into the public domain.
 * See the LICENSE file for additional details.
 *
 * Designed by Chris Hooper in 2024.
 *
 * ---------------------------------------------------------------------
 *
 * Smash utility file and flash commands.
 */

#ifndef _SMASH_FLASH_CLI_H
#define _SMASH_FLASH_CLI_H

/* smash_flash_cli.c */
int cmd_readwrite(int argc, char *argv[]);
int cmd_erase(int argc, char *argv[]);

#endif /* _SMASH_FLASH_CLI_H */
