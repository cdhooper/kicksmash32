# Lab notes (example)

Copy to `local_lab_notes.md` (not committed) and describe your own lab.
Agents read this file before testing, so write down anything that is
not obvious: which machines may be crashed or reset without asking,
which serial port belongs to what, and quirks found while testing.
Machine-readable settings go in `local_hosts.conf`.

## Connection overview

Full connection details (hosts, devices, term sockets, KVM logins):
`~/lab/amiga_hosts.txt`

## Machines

| Amiga | Model / CPU | KickSmash | OS | hostsmash server | Shell | KVM |
|-------|-------------|-----------|----|------------------|-------|-----|
| myamiga1 | A3000 68060 | KS32 rev 4 | 3.2.1 | labhost `/dev/serial/by-id/usb-eebugs_KickSmash_Prg_XXXX-if00` | telnet | Spider spider1 |
| mya500 | A500 68000 | KS16 rev 6 | 3.2 floppy | pi1 | none: type via PiKVM | PiKVM pikvm1 |

Start a server:

    ssh labhost 'setsid nohup hostsmash -d /dev/serial/by-id/usb-eebugs_KickSmash_Prg_XXXX-if00 -M home /home/me </dev/null >/tmp/hostsmash_myamiga1.log 2>&1 & disown'

## Permissions

- myamiga1 may be crashed and reset for debugging without asking.
- Ask before using mya500.

## Quirks

- mya500: its keyboard interface swaps Alt and Amiga
  (keyboard mouse = Alt + arrows).
  Its boot floppy has no Delete or Wait; `CDIR` points to `home:wb/C/`.
- spider1: keep the session cache; it locks out after 25 logins.

## Current state

Write down lasting changes made while testing (restarted servers,
temporary builds, udev rules), with the date.
