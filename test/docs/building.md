# Building and installing

## Amiga tools (amiga/)

Cross-compiled with m68k-amigaos-gcc; the Makefile's error message names
the compiler release it expects. Add its `bin` directory to PATH:

    cd amiga && PATH=$PATH:/opt/<amiga-gcc>/bin make

Objects from two different compilers do not link together (e.g.
undefined `__amigaos_udivmodsi4`): `make clean` when switching.
The programs are built for 68000, so one binary runs on every Amiga.

Install on each Amiga (usually to `SYS:Util`), from `home:` or with
smashftp:

    copy home:<repo>/amiga/smash home:<repo>/amiga/smashftp home:<repo>/amiga/smashfs home:<repo>/amiga/smashtool SYS:Util/

A running smashfs keeps its file busy: stop it first (running a second
smashfs stops the first) or install under a new name.

## Firmware (fw/)

    cd fw && make

builds `fw/objs/fw.bin`. `make dfu` / `make flash` program a board
attached to this host over DFU / ST-Link; for boards in Amigas use
firmware_update.md.

## hostsmash (sw/)

    cd sw && make

builds `sw/objs.<arch>/hostsmash`. It needs the libusb-1.0 headers for
DFU (`-W`). To build on another machine (e.g. an aarch64 PiKVM), copy
`sw/` and the `fw/*.h`, `fw/*.c` it includes to a scratch directory
there and run make; a build without the old `usb.h` header works with
`make USB_HDR=` plus an empty `usb.h` on the include path.
