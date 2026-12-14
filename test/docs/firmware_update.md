# Updating KickSmash firmware

The firmware image is `fw/objs/fw.bin` (building.md). `strings fw.bin |
grep built` shows its build date; `smash -i` or `hostsmash -i` shows the
running one.

## From AmigaOS: smash fwwrite (preferred)

    smashftp get <path>/fw.bin RAM:fw.bin
    smash -y fwwrite RAM:fw.bin

smash loads an updater into the KickSmash's RAM, sends the image over
the message link, and the board restarts with it. The Amiga keeps
running: smash runs from RAM with interrupts masked while the
KickSmash cannot serve ROM data.

- Copy fw.bin to `RAM:` first, so the update does not depend on `home:`.
- Do not close the telnet connection before "Verified": an interrupted
  update leaves the board in its updater (USB ID 0483:df11).
- The hostsmash server reconnects by itself in the updater, but may
  exit after the board restarts; check and restart it. smashftp right
  after the update can fail with "UNAVAIL" for a few seconds.
- The update clears the next-reset bank selection (`smash bank show`).
- The RAM updater (`fw/updater.c`, `fw/updater_msg.c`) contains its own
  copy of the message reply code in `fw/msg.c`. A fix to `msg.c` (16-bit
  byte order, CRC placement, OE pin handling) must also go into
  `updater_msg.c`, or fwwrite breaks on the affected boards. Test fwwrite
  on both a KickSmash32 and a KickSmash16 after touching either file.
- A board still running firmware with a broken updater cannot fix itself
  with fwwrite: install the fixed firmware once with hostsmash.

## From the host: hostsmash

    hostsmash -d <dev> -y -W fw.bin </dev/null

Stop that board's hostsmash server first, and restart it afterwards.
Redirect stdin: hostsmash may otherwise block on a prompt.

hostsmash restarts the KickSmash into its DFU loader and writes the
image over USB DFU. While it does, the KickSmash serves no ROM data, so
an Amiga running Kickstart from ROM usually crashes: reset it
afterwards, or hold it in reset during the update (`reset amiga hold` on
the KickSmash console, then `reset amiga`).

DFU needs USB access to 0483:df11 on that host. Without it hostsmash
reports LIBUSB_ERROR_ACCESS. Install the rule shipped in `fw/udev/`:

    cp fw/udev/70-st-link.rules /etc/udev/rules.d/
    udevadm control --reload-rules && udevadm trigger --subsystem-match=usb

## Recovering a board stuck in the updater or DFU

`lsusb` shows `0483:df11` and smash reports "-7 Msg No Reply":

    hostsmash -y -W fw.bin </dev/null

(without `-d`; it finds the DFU device; make sure only one board is in
DFU), then restart the hostsmash server. If the Amiga froze, reset it
from the KickSmash console or the BEC.

## Bank selection after an update

Because the next-reset bank is cleared, tools that preselect it
(smashtool) fall back to the current bank, which is the running
Kickstart. Check the selected bank before programming.
