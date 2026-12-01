# KickSmash32

KickSmash32 is a Kickstart ROM replacement module for the Amiga 3000 and Amiga 4000 computer systems. There are other versions here for the Amiga 1200, 3000T, 4000T, and 4000CR. [KickSmash16](#kicksmash16), a version for 16-bit Amigas such as the Amiga 500, 600, and 2000, is in development.

Features include:

* In-system programming via an Amiga command line (smash) and GUI (smashtool)
* Out-of-system programming (USB-C) via a Linux/Windows/macOS command line utility (hostsmash)
* Up to 8 independent flash banks
* Configurable ROM bank switching on long reboot or cold power-on
* Optional host file service to the Amiga over the USB-C link (smashfs and smashftp)
* Optional host network sharing to the Amiga (smashnet.device)

<IMG SRC="photos/2024_11_07_kicksmash32_rev5_profile_view_2.jpg" WIDTH="50%">

All hardware, firmware, and software is open source.

**New to KickSmash on Windows? Start with the [Getting Started on Windows guide](doc/getting_started_windows.md)** -- an end-to-end, copy-paste walkthrough from USB cable to a flashed, configured board.

View files in the doc directory for complete documentation.

-------------------------------------------------------

## KickSmash16

KickSmash16 is a version of KickSmash for 16-bit Amigas. It is in
development. Hardware design files for revision 2 are in the
[16_rev2](16_rev2) directory, and known issues with that revision are in
[16_rev2/errata.txt](16_rev2/errata.txt).

<IMG SRC="16_rev2/kicksmash16_rev2_photo_view_top.jpg" WIDTH="40%">

* Two 16-bit flash parts (M29F160FT), 4 MB total, for 8 banks of 512 KB
* Banks are selected with A18, A19, and A20. A17 is an ordinary ROM
  address input on KickSmash16, not a bank select line.
* Bank merging is supported. Merged banks larger than 512 KB need extra
  wiring from the A18, A19, and A20 headers to higher CPU address lines.
* KickSmash16 uses the same firmware as KickSmash32. The firmware detects
  KickSmash16 automatically and runs the flash in 16-bit mode.
* The firmware can't detect the board revision, so set it once from the
  KickSmash command line: `set board_rev 2`
* hostsmash, smash, smashtool, and the ROM switcher include KickSmash16
  support. hostsmash automatically byte swaps standard Kickstart ROM
  images for 16-bit flash.

-------------------------------------------------------

## [Amiga GUI](doc/AMIGAGUI.md)
[![smashtool](doc/smashtool_window_partial.jpg?raw=true "smashtool")](doc/AMIGAGUI.md)

SmashTool is a graphical utility for the Amiga which lets you program and
switch to Kicksmash banks. It provides an easy to use alternative to the
smash command line.

-------------------------------------------------------

## [Amiga CLI](doc/AMIGACLI.md)
[![smash bank show](doc/smash_bank_show.jpg?raw=true "smash bank show")](doc/AMIGACLI.md)

The smash utility is used to interact with Kicksmash, including writing
Kickstart ROM images and switching to them. The smashftp program can be
used to transfer files with your host PC. The smashfs program will
automatically mount volumes exported from your host PC.

See [doc/AMIGACLI.md](doc/AMIGACLI.md) for usage examples.

-------------------------------------------------------

## [ROM Switcher](doc/SWITCHER.md)
The ROM switcher is either a stand-alone ROM image or a Kickstart module
which, when linked with your favorite (3.1.4+ recommended) Kickstart image,
will provide a list of ROM images and allow you to pick which one to use.
It's recommended that you include the ROM switcher in your LongReset list.
<BR>
[![rom switcher](doc/rom_switcher_teaser.jpg?raw=true "rom switcher")](doc/SWITCHER.md)

See [doc/SWITCHER.md](doc/SWITCHER.md) for examples.

-------------------------------------------------------

## [Development Environment](doc/DEVENV.md)

[![make](doc/linux_make.jpg?raw=true "make")](doc/DEVENV.md)

Instructions for building Kicksmash firmware, Amiga utilities,
and host programs are
[available in doc/DEVENV.md](doc/DEVENV.md).

-------------------------------------------------------

## [Which Kicksmash do I need?](doc/WHICH.md)
<A HREF="doc/WHICH.md">
<IMG SRC="photos/all_kicksmash_pcbs.jpg" WIDTH="60%">
</A>

Commodore produced a variety of Amiga machines over the years.
Unlike the Zorro slot, one thing that they did not standardize is the
location, orientation, and spacing of the ROM socket(s) in the machine.
Very few of the Amiga models have a compatible layout. In fact the only
two are the Amiga 3000 and the original Amiga 4000.

[See doc/WHICH.md](doc/WHICH.md) for a guide on which KickSmash you
should choose based on your Amiga model.

-------------------------------------------------------

## [Yes, there is FAQ](doc/FAQ.txt)

But it may not have the answers you seek. Check the doc directory
for additional information (any txt file). Here are some:

* [Hardware Build](doc/hw_build.txt)
* [Hardware Programming](doc/hw_programming.txt)
* [Hardware Installation](doc/hw_install.txt)
* [Software Build](doc/sw_build.txt)
* [Software installation](doc/sw_install.txt)
* [Hostsmash Utility, for your host PC](doc/sw_hostsmash.txt)
* [Kicksmash Firmware](doc/sw_kicksmash.txt)
* [AmigaOS Smash Utility](doc/sw_smash.txt)
* [AmigaOS SmashFS](doc/sw_smashfs.txt)
* [AmigaOS SmashFS for Kickstart ROM](doc/sw_smashfsrom.txt)
* [AmigaOS SmashFTP](doc/sw_smashftp.txt)
* [USB Cable options](doc/usb_cables.txt)
* [Windows Notes](doc/windows_notes.txt)
