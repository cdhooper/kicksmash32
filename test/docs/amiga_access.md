# Running commands on an Amiga

## Telnet shell

Most test Amigas run a telnet shell (Reterm) on port 23 with no login;
the prompt looks like `10.Workbench:> `.

    bin/amiga_telnet_cmd.py <host> <timeout> 'smash -i' 'smash bank show'

sends each command after the previous prompt returns and copies the
output. Exit status 2 means no prompt within the timeout, 3 that an
AmigaOS requester opened.

Pitfalls:

- End commands with `\n` only. `\r\n` passes a stray `\r` as part of the
  last argument.
- Closing the telnet connection while a command runs breaks it (smashftp
  transfers stop; a `smash fwwrite` stops part way and leaves the board in
  its updater). Wait for the prompt before disconnecting.
- Output of programs started with `run` still goes to the telnet console.
  If the connection closes, Reterm queues that output and the program
  blocks. Start background programs with `run <NIL: >NIL: ...`.
- `smash -y` answers smash's y/n prompts; a telnet script cannot.

### Requesters

If a command opens a requester (for example "Please insert volume home"
when smashfs is not serving `home:`), Reterm shows it as a text menu
("Select an item"), and every further line typed answers that menu.
Do not queue commands after one that may block on a volume:

- Check `info home:` on its own first; it reports availability without
  opening a requester. If `home:` is missing, use smashftp, which talks
  to the KickSmash directly.
- To clear a requester, open a new connection, list sessions with
  `reterm -a`, attach to the stuck CLI with `reterm -A <cli>` in the same
  connection and send the menu letter for Cancel (no newline):
  `bin/amiga_telnet_send_raw.py <host> 'reterm -A 11\n' 'E'`
- `reterm -a` also reattaches to a session lost by a dropped connection.

If something will stop the network (e.g. testing a network driver), first
start a shell on the serial port: `mount aux:` then `run reterm aux:`.

## Amigas without a network

Type commands on the console through a KVM (docs/kvm_control.md), e.g.

    bin/kvm_pikvm_ctl.sh <pikvm> line:'smash -i' wait:5 shot:/tmp/s.jpg

and read the screenshot, or redirect output to a file and fetch it with
`smashftp put` (it appears in the hostsmash server's home directory).
Wait for each command to finish before typing the next one.

## Getting files onto the Amiga

- `home:` (smashfs) if mounted: `copy home:<path> RAM:`
- otherwise `smashftp get <path> RAM:<file>`; paths are relative to the
  hostsmash server's `-M home` directory. `smashftp put RAM:<file> <path>`
  sends a file back.

## Resetting a hung Amiga

In order of preference:

1. KickSmash console (through its term socket or `hostsmash -t`): send a
   carriage return first, to leave the message service, then
   `reset amiga`. `reset amiga hold` keeps the Amiga in reset until the
   next `reset amiga`.
2. BEC console: `reset amiga`.
3. Keyboard reset (Ctrl-Amiga-Amiga) through the KVM.

Only reset Amigas you have been given permission to use.
