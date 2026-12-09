# Smashdiag - dead Amiga diagnostic

Smashdiag finds faults on an Amiga that does not boot. It is a diagnostic
ROM image (`smashdiag.rom`) that you write to a KickSmash bank, plus two host
scripts that run it and explain the results.

The Amiga needs no working display, serial port, keyboard or chip RAM.
Smashdiag reports its results through the KickSmash ROM fetch log. KickSmash
records the address of each of the last ~1200 ROM fetches the CPU makes. The
ROM encodes each result byte in the addresses it fetches from, so the host can
read the results back over USB.

## What it tests

The tests run in this order:

1. Quiets the chipset (interrupts, DMA, CIA timers)
2. CIA-A and CIA-B: timer register write/readback, timers counting,
   interrupt flags
3. Agnus: chip ID, beam counter, VERTB interrupt, DMACON register readback
4. Denise: chip ID (OCS or ECS)
5. Paula: INTENA register readback, serial transmit timing (TBE/TSRE)
6. Gary: ROM overlay (OVL) switch-off
7. Chip RAM data bus (walking 1s and 0s at address $0)
8. Chip RAM address lines A1-A20, and the upper and lower byte lanes
9. Agnus chip RAM decode: whether it decodes 512 KB, 1 MB or 2 MB
10. Chip RAM march test over the whole decoded size
11. Blitter fill at $1000 and at $180000

The ROM keeps all results in CPU registers and does not trust RAM. Every wait
has a timeout. If the CPU hangs on a bus access, the fetch log ends inside
the test that hung, and the decoder names that test. A CPU exception (bus
error, address error, etc.) lands in a per-vector stub, so the decoder can
name the exception too.

At the end the ROM prints one line on the Amiga serial port (9600 8N1):

    KSDIAG d2=fc3f0000 d3=20000000 d4=00005f5a d5=00000000 ...

It then reports the same values through the fetch log and stops. If the
serial port works, you can decode that line instead of the fetch log.

## Screen colours

If the video path works, the screen colour (COLOR00) shows which stage is
running. The ROM sets the colour once at the start of each stage, never
inside a timed or inner loop, so the colours do not change the test results.
If the Amiga hangs, the screen keeps the colour of the stage that hung.

| Colour (RGB) | Stage |
|---|---|
| purple `$606` | display set up, chipset quieted |
| olive `$660` | CIA-A and CIA-B tests |
| teal `$066` | Agnus, Denise and Paula registers |
| orange `$A50` | Paula serial test |
| grey `$555` | OVL off, chip RAM data bus, address lines, decode, byte lanes |
| dark to light blue `$038` `$05A` `$07C` `$09E` | march: pass 1 write, verify, pass 2 write, verify |
| magenta `$A0A` | blitter tests |
| light grey `$AAA` | serial KSDIAG line |
| green `$0F0` | done: every result as expected |
| red `$F00` | done: at least one test failed |

Green or red is a quick summary only. It assumes that all the chip RAM the
Agnus decodes is fitted, and it ignores the Denise ID. Run `smashdecode.py`
for the details. A black screen tells you nothing on its own: the video
path (Denise or Lisa, the video output, the monitor) may be faulty while the
tests run fine.

## Supported machines

The tests work on any Amiga with a 68000 or later CPU. The decoder can name
the failing chip (for example `U22 RAM 256Kx4 D8-D11`) on these boards:

| -b | Board                                                  |
|----|--------------------------------------------------------|
| A  | Amiga 500 Rev 3 or Rev 5 with 512 KB chip RAM          |
| B  | Amiga 500 Rev 6A or 8A with 512 KB chip RAM            |
| C  | Amiga 500 Rev 6A or 8A with 1 MB chip RAM              |
| D  | Amiga 500 Rev 8A with 2 MB chip RAM (stacked RAM hack) |
| E  | Amiga 600 with 1 MB chip RAM                           |
| F  | Amiga 1200 Rev 1 with 2 MB chip RAM                    |
| G  | Amiga 1200 Rev 2 with 2 MB chip RAM                    |
| H  | Amiga 2000 Rev 4 with 512 KB chip RAM (German A2000-A) |
| I  | Amiga 2000 Rev 4.x with 512 KB chip RAM (B2000)        |
| J  | Amiga 2000 Rev 4.x with 1 MB chip RAM (B2000)          |
| K  | Amiga 2000 Rev 6.x with 1 MB chip RAM                  |
| L  | Amiga 3000 with 1 MB chip RAM                          |
| M  | Amiga 3000 with 2 MB chip RAM                          |
| N  | Amiga 4000 with 2 MB chip RAM (SIMM)                   |
| O  | Amiga 4000CR with 2 MB chip RAM                        |
| P  | Amiga 4000T with 2 MB chip RAM                         |
| Q  | Amiga CD32 with 2 MB chip RAM                          |
| R  | Amiga CDTV with 1 MB chip RAM                          |

On an Amiga 2000 Rev 4.x or 6.x, jumper J101 selects whether the second
512 KB of motherboard RAM is chip RAM (1 MB chip) or slow RAM at $C00000
(512 KB chip). Smashdiag tests only chip RAM, so with 512 KB chip RAM the
second bank is not tested.

The Amiga 1200 Rev 2, 4000CR, 4000T and CD32 have 32-bit chip RAM made of
four 512Kx8 chips, one per byte lane, so the report names one chip per lane
(D31-D24, D23-D16, D15-D8, D7-D0).

The Amiga 1200 Rev 1 (Rev 1 to 1D) has four 256Kx16 chips instead: U16
(D31-D16) and U17 (D15-D0) for the first 1 MB, U18 and U19 for the second.
The other chip numbers are the same as on Rev 2. The schematic does not
show which RAS line selects the first 1 MB; the decoder assumes U16/U17.

The Amiga 4000 (desktop) has its chip RAM on a 72-pin SIMM in socket U261,
so a RAM fault names the SIMM, the failing byte lane (CAS line) and the
socket pins of the failing bits. After a RAM fault, the summary also lists
what to check: first the SIMM and its socket (reseat, clean, bent or
corroded pins, broken latches, try a known-good SIMM), then the parts that
drive the socket:

* a dead byte lane: U212 (22V10) and the 33 ohm resistor on that CAS line
  (R231-R234)
* a dead 1 MB bank: U212 RAS lines (R235/R236), U213 (16L8) write enable
  (R211), and jumper J213 (CHIPRAM SIZE) set to 2M
* single data bits: the DRD traces from the socket to U250 (Bridgette),
  U211 (Alice) and U450 (Lisa)
* address lines: U216 (74F841) latch and R240-R248, U212 for CMA9

These come from the Rev B schematic and have not been run on a real
Amiga 4000.

On other boards, leave out `-b`: the report then lists RAM failures by
address and data bit instead of by chip.

## Files

The release has these files in its `smashdiag/` directory:

* `smashdiag.rom` - the 512 KB diagnostic ROM image
* `smashdiag.lst` - the assembler listing. The decoder uses it to name the
  code where the CPU stopped. Keep it next to `smashdecode.py`.
* `smashrundiag.py` - writes the ROM, runs it, captures the log and decodes it
* `smashdecode.py` - decodes a captured fetch log or a KSDIAG serial line

Both scripts need Python 3. `smashrundiag.py` also needs `hostsmash`.

## Quick start (Linux)

1. Connect the KickSmash USB-C port to the host PC.
2. Power on the Amiga.
3. Run the script:

       cd smashdiag
       ./smashrundiag.py -b C

`smashrundiag.py` does the following:

1. Finds the KickSmash. If it finds more than one, it asks which to use.
2. Shows the ROM banks and asks which bank to overwrite.
3. Writes and verifies `smashdiag.rom` in that bank and names the bank
   "smashdiag".
4. Selects that bank and resets the Amiga.
5. Polls the fetch log until the ROM has finished (180 seconds at most).
   Bad or missing RAM makes the march test slower, up to 30-60 seconds.
6. Saves the fetch log to `diag_YYYYmmdd_HHMMSS.log`.
7. Switches back to the bank that was current before, even if an error
   occurred.
8. Runs `smashdecode.py` on the saved log.

The Amiga stays stopped in the diagnostic ROM afterwards. Reset it to start
the original ROM again, or pass `--reboot` to have the script reset it.

Useful options:

* `-B N` - use bank N without asking
* `--no-write` - the bank already holds `smashdiag.rom`, so just run it
* `-y` - don't ask for confirmation
* `-o FILE` - save the log as FILE
* `--ssh HOST` - run `hostsmash` on HOST, where the KickSmash is plugged in.
  The ROM path must also be valid on HOST.
* `--hostsmash PATH` - the `hostsmash` program to use

If you don't give `--hostsmash`, the script uses the first of these it finds:

1. The release binary for this platform in `../sw/`, for example
   `hostsmash.linux_x86_64` or `hostsmash.pi64`
2. A source tree build in `../sw/objs.<arch>/`
3. `hostsmash` on the PATH

## Running by hand (macOS, Windows, or any host)

`smashrundiag.py` finds KickSmash devices only on Linux. On macOS you can give
the device on the command line instead. On any other host, use `hostsmash`
directly. In the commands below, replace `DEV` with your KickSmash device and
`N` with a bank you can overwrite.

    hostsmash -d DEV -y -b N -w -v smashdiag.rom
    hostsmash -d DEV -t "prom bank name N smashdiag"
    hostsmash -d DEV -t "prom bank current N"
    hostsmash -d DEV -t "reset amiga"

Wait about 90 seconds. Then capture the log. Use the interactive form shown
here, because `-t "<command>"` cuts off long output:

    hostsmash -d DEV -t
    prom log full

Copy all of the output into a file, then exit `hostsmash`. `prom log full`
clears the log, so capture it only once per run. Put the original bank back
with `hostsmash -d DEV -t "prom bank current <original bank>"`.

Then decode the file:

    python3 smashdecode.py -b C prom_log.txt

## Reading the results

`smashdecode.py` takes either file:

* the `prom log` output, which has the columns `Ent ROMAddr AmigaAddr`
* a file that contains the KSDIAG serial line

It prints a detailed report for each subsystem, then a summary. Here is a
summary from an Amiga 500 Rev 8A with 2 MB chip RAM, after U22 and U23 and
the chips stacked on them were removed:

    Summary (Amiga 500 Rev 8A with 2 MB chipmem (stacked chip hack))
        OK    U1 CPU 68000                         ran all tests; ...
        OK    U7 CIA-A 8520                        timers, ICR OK
        OK    U8 CIA-B 8520                        timers, ICR OK
        OK    U2 Agnus 8375                        PAL ECS, decodes 2 MB, DMA OK
        OK    U3 Paula 8364                        serial TBE/TSRE OK, INTENA OK
        OK    U4 Denise 8373                       ECS (DENISEID $fc)
        OK    U5 Gary 5719                         OVL OK
        OK    Chip RAM data bus                    D0-D15 OK at $0
        ...
        FAIL  U22 RAM 256Kx4 B1 D8-D11             all 4 bits bad: dead, not selected ...
        FAIL  U23 RAM 256Kx4 B1 D12-D15            all 4 bits bad: dead, not selected ...

How to read it:

* If the trace stops before the report, the decoder names the test that
  was running and the bus access that hung. An exception stub means the CPU
  took that exception during the named test.
* Chip RAM data errors can look like address line errors. The address test
  writes tags that use data bits D8-D15, so bad data bits corrupt the tags.
  The decoder reports an address line as faulty only when its tag lies in a
  512 KB region that passed the march test. It reports any other address
  line failure as possibly caused by the data errors.
* On a 68020 or later CPU (such as an Amiga 3000), the march test records
  failures separately for each 32-bit word half. This lets the decoder name
  each 256Kx4 chip.

## Limits

* D15 of the chip data bus is tested only through chip RAM, because no
  custom chip register covers it.
* A chip select line that is left floating, such as an unwired CAS pin on a
  stacked RAM chip, can behave like a missing chip. It can also corrupt
  other reads on the chip bus. The ROM cannot tell these cases apart.

## Building

`make` in the `smashdiag/` directory assembles `smashdiag.asm` with vasm
(`vasmm68k_mot`). Set `VASM=/path/to/vasmm68k_mot` to use a different
assembler. The top-level `make` also builds it.
