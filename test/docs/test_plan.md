# KickSmash test plan

What to test on each Amiga after changing the firmware or the Amiga
tools, how to run it, and how to record the results.

## Before testing

1. Build the tools and firmware (building.md) and install the new
   smash, smashftp, smashfs and smashtool on each Amiga (usually
   `SYS:Util`).
2. Make sure each Amiga's hostsmash server is running and `smash -i`
   works.
3. If the firmware changed, install it first (`kstest_run.sh -t fwwrite`).

## Tests

| Test | How | Pass when |
|------|-----|-----------|
| Message link | `smash test -l 10` (kstest_basic) | every pass reports PASS |
| smashftp get | 300000-byte file `ftp_src.bin` (kstest_basic) | exit status 0 |
| smashftp put | the file is sent back (kstest_basic) | host `cmp` matches the original |
| smash bank read/write/verify | the Kickstart in bank `RB` is copied to the scratch bank, verified, read back (kstest_basic) | `smash verify` passes and host `cmp` of the readback matches |
| smash fwwrite | `smash -y fwwrite` (kstest_fwwrite) | "Verified"; `smash -i` shows the new build date |
| smashtool | GUI, manual (below) | "programmed and verified", "matches", host `cmp` |
| smashnet | manual, see smashnet_test.md | DHCP address, ping without loss, telnet and smashftp over it |
| hostsmash firmware update | `hostsmash -d <dev> -y -W fw.bin`, manual (below) | update verified, board comes back |

The scratch bank (4 by default) is overwritten. kstest_basic saves its
previous contents as `<amiga>_bank_orig.rom` in the test directory.
"Read and write firmware in a bank" means a Kickstart ROM image in a
KickSmash bank; KickSmash's own firmware is covered by the fwwrite tests.

## Scripted tests

    bin/kstest_run.sh [-t basic|fwwrite|all] [-n] <amiga>...

For each Amiga it copies the scripts from `amiga/` and `ftp_src.bin` to
`KSTEST_LOCAL_DIR`, runs them on the Amiga (telnet, or typed through a
PiKVM), waits for the Amiga's log to come back through smashftp,
prints a PASS/FAIL line per step plus host-side compare checks, and
appends them to `<amiga>_summary.txt` in `KSTEST_LOCAL_DIR`. Per-step
output is in `<amiga>_basic.txt` / `<amiga>_fwwrite.txt`.

Timing: about 1.5 minutes for kstest_basic on a fast 68060, about
15-20 minutes on a 7 MHz 68000 (a 512 KB bank write alone takes ~10
minutes there). Set `<amiga>_TIMEOUT` accordingly.

The scripts can also be run by hand on the Amiga:

    execute kstest_basic <name> <romsrc-bank> [BANK=4] [BIN=SYS:Util/] [CDIR=C:] [DIR=kstest]
    execute kstest_fwwrite <name> <fw-path> [BIN=...] [CDIR=...] [DIR=...]

`CDIR` must hold Delete and Wait (a boot floppy may lack them; point it
at a C directory on `home:`).

## Manual: smashtool

Uses the KVM (kvm_control.md).

1. On the Amiga: `smash bank nextreset 4` (smashtool preselects the
   next-reset bank; after a firmware update nextreset is cleared and it
   preselects the current bank, i.e. the running Kickstart), then
   `run >NIL: <NIL: SYS:Util/smashtool`. Note the old nextreset first
   (`smash bank show`) to restore it afterwards.
2. Check in a screenshot that bank 4 is selected; click it if not.
3. Put a ROM image path (e.g. one copied to `RAM:`) in the file field,
   with the pointer tip well inside the field, and press Program
   (Right-Amiga+P). Expect "Bank 4 programmed and verified".
4. Read the bank to another file (e.g. `RAM:st_read.rom`), Verify, and
   expect "matches". `smashftp put` the read file and `cmp` it on the
   host with the source image.
5. Quit, restore nextreset, delete the RAM: files.

## Manual: hostsmash -W

On the host that owns the KickSmash port: stop the hostsmash server,
run `hostsmash -d <dev> -y -W fw.bin </dev/null`, then restart the
server. Expect the update to verify. The Amiga crashes if it is running
from ROM while the KickSmash reboots (see firmware_update.md); be ready
to reset it.

## Recording results

Keep a table of test x Amiga with PASS / FAIL, and for each failure the
symptom, cause and fix (or that it is open). List environment changes
made during testing (restarted servers, udev rules, edited scripts), so
the next tester knows the state of the lab.
