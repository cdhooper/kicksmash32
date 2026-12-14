# Lab setup

How a test Amiga is connected, and how the local configuration is kept.
Your own machines are described in `../local_lab_notes.md` and
`../local_hosts.conf` (see the `sample_local_*` files).

## Connections of one test Amiga

| Link | Used for |
|------|----------|
| KickSmash USB (CDC ACM, `/dev/serial/by-id/usb-eebugs_KickSmash_Prg_<serial>-if00`) on a Linux host | hostsmash: the server for smashftp/smashfs, bank writes, firmware updates, the KickSmash console |
| Network (telnet to a shell, e.g. Reterm) | Running commands on the Amiga; the normal way to test |
| Amiga serial port | Serial console (`AUX:`), Kickstart debug output |
| BEC (keyboard/mouse converter) serial console | `reset amiga`, typing on the Amiga keyboard |
| KickSmash serial console (some boards) | KickSmash CLI when USB is busy |
| KVM (Lantronix Spider or PiKVM) | Screen, keyboard and mouse: GUI tests, crashed or network-less Amigas |

Serial ports are usually shared with `term` servers on the host that owns
the port (`term -S /tmp/<name>.sock <device>`); clients attach with
`term -C /tmp/<name>.sock`. Only one program may own a serial port: a
second one opening the same device garbles both (see troubleshooting.md).

## hostsmash server

smashftp and smashfs on the Amiga need a hostsmash server on the host
that owns the KickSmash USB port:

    hostsmash -d /dev/serial/by-id/usb-eebugs_KickSmash_Prg_<serial>-if00 -M home <dir> &

`-M home <dir>` exports `<dir>` as the Amiga volume `home:` (smashfs)
and is the root for smashftp paths. The test helpers assume the test
directory (`KSTEST_LOCAL_DIR`) is visible below it as
`KSTEST_REMOTE_DIR`, e.g. the same home directory shared over NFS.

Rules:

- Check `pgrep -a hostsmash` before starting one or before any other
  hostsmash command for that board: two programs on one KickSmash port
  garble its CLI.
- Stop a server by PID. `pkill -f <pattern>` run through `ssh host '...'`
  also matches (and kills) that ssh shell.
- Start it detached when going through ssh, or it dies with the session:
  `setsid nohup hostsmash ... </dev/null >/tmp/hostsmash_<amiga>.log 2>&1 & disown`
- After a KickSmash firmware update or USB re-enumeration the server's
  message service can stop (smashftp says "9 UNAVAIL"); restart it.

## Local configuration

- `local_hosts.conf`: KEY=VALUE settings read by `bin/lab_config.py`,
  `bin/kstest_run.sh` and the KVM helpers: where test data lives, how
  each Amiga is reached, where its tools are installed, which bank holds
  a Kickstart to copy, and KVM logins and keyboard-mouse step sizes. The
  keys are explained in `sample_local_hosts.conf`. Keep it `chmod 600`.
  Set `KSTEST_CONF` to use another file.
- `local_lab_notes.md`: free-form notes per machine (model, CPU,
  KickSmash revision, OS, which host runs its server, its quirks).

Neither file is committed (`local_*` is in `.gitignore`).
