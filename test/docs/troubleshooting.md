# Troubleshooting

Failures seen while testing, with their cause and fix. Add new ones.

## smash / smashftp

| Symptom | Cause / fix |
|---------|-------------|
| smashftp "9 UNAVAIL" | hostsmash server not running, or its message service ended after a firmware update or USB re-enumeration. Restart the server. |
| Any `home:` access hangs, or a "Please insert volume home" requester | smashfs is not serving `home:`. Cancel the requester (amiga_access.md), check with `info home:`, use smashftp meanwhile. |
| `smash test` "UPTIME not accurate" or CLOCK failure on a slow Amiga | Older smash assumed `Delay(1)` lasts 20-50 ms; a busy 7 MHz 68000 took ~220 ms. Current smash measures with the EClock (timer.device). |
| `smash test` "Remote message" / "Message buffer" fails now and then | Seen on one 68030 machine with old and new firmware; not investigated. |
| A stray `\r` in program arguments | The command was sent with `\r\n`; send `\n` only over telnet. |

## Firmware updates

| Symptom | Cause / fix |
|---------|-------------|
| `smash fwwrite`: "updater did not start (-7 Msg No Reply)", KickSmash console "OE high timeout" | Updater read the wrong OE pin on older KickSmash32 boards (fixed in fw/updater_msg.c). Install fixed firmware once with hostsmash. |
| `smash fwwrite` on a KickSmash16: "-9 Msg detected bad (CRC)", board left in the updater | Updater's 16-bit reply code lacked the byte-order/CRC fix of fw/msg.c (fixed). Recover with `hostsmash -y -W` (firmware_update.md). |
| `hostsmash -W` twice in a row: "CMD: timeout", "Kicksmash ID failure" | The start of the "CMD>" prompt was lost after reopening the port; hostsmash now asks for the prompt up to 3 times. |
| Every hostsmash command "CMD: timeout", but `-t` works and shows "MD>" | The KickSmash USB output lags one byte. `hostsmash -d <dev> -t reset` (restarts the KickSmash CPU only). |
| `hostsmash -W` LIBUSB_ERROR_ACCESS | No udev rule for DFU on that host (firmware_update.md). |
| The Amiga crashes during `hostsmash -W` | Expected when it runs Kickstart from ROM; reset it, or hold it in reset during the update. |
| smashtool preselects the running Kickstart's bank | The firmware update cleared next-reset; select the bank explicitly. |

## Bank writes from the host

- `hostsmash -b N -w file` ends with an interactive bank-name prompt:
  redirect stdin from /dev/null.
- A host-side bank write resets the Amiga. Changing the current bank
  does not: also send `reset amiga`.
- An image booted with `smash bank nextreset N reboot` that crashes
  stays current, so the Amiga crash-loops: stop the server, then
  `hostsmash -d <dev> -t "prom bank current <good>"` and
  `-t "reset amiga"`.
- 68000 Amigas without hardware autovectoring need a 512 KB image with
  the vector numbers `0018 0019 ... 001F` in its last 16 bytes; all real
  Kickstarts have them.

## Consoles and KVMs

| Symptom | Cause / fix |
|---------|-------------|
| Garbled or dropped characters on a serial console (BEC, KickSmash) | Another program has the same serial port open. Find it (`fuser <dev>`); use a different console meanwhile. |
| Spider KVM: "Maximum number of 25 open sessions reached" | Too many logins; wait for them to expire. kvm_spider_ctl.py reuses a cached session to avoid it. |
| Clicks land beside the target | Mouse acceleration: use kvm_move_pointer.py (keyboard mouse) and check the tip offset. |
| Keyboard mouse does nothing | The BEC swaps Alt and Amiga: use Alt + arrows. |
| Telnet session lost while a program runs | Telnet again and `reterm -a` to reattach. |
