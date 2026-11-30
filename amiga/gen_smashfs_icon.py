#!/usr/bin/env python3
"""
Generate smashfs.info, a Workbench tool icon for smashfs.

This writes a classic (OS 2.x/3.x compatible) DiskObject file:
    struct DiskObject   (78 bytes, with embedded struct Gadget)
    struct Image        (20 bytes) followed by its bitplane data
    tool types          (ULONG array size, then ULONG length + string each)

The image uses the standard 4-color Workbench palette, drawn below as
text so it can be edited directly:
    '.' = 0 (background grey)   '#' = 1 (black)
    'o' = 2 (white)             'b' = 3 (blue)

The picture shows an Amiga hard drive (left) connected by a cable to the
host computer running hostsmash (right).

Usage: gen_smashfs_icon.py [output.info]
"""

import struct
import sys

IMAGE = """
................................................
..##################............................
..#ooooooooooooooo##.........###############....
..#o..............##.........#oooooooooooo##....
..#o.bbbbbbbbbb...##.........#o..........o##....
..#o..............##.........#o.bbbbbbbb.o##....
..#o.bbbbbbbbbb...##.........#o.b......b.o##....
..#o..............##.........#o.b.oooo.b.o##....
..#o..........b.#.##.........#o.b......b.o##....
..#o..............##.........#o.bbbbbbbb.o##....
..#ooooooooooooooo##.........#o..........o##....
..##################.........#oooooooooooo##....
...#################..........##############....
.........bb.......................##............
.........bb.......................##............
.........bbbbbbbbbbbbbbbbbbbbbbbbbbb............
.............................###############....
.............................#oooooooooooo##....
.............................#o.......b.oo##....
..............................##############....
"""

TOOLTYPES = [
    "(DEBUG)",          # Debug output to a console window (-d)
    "(DEBUG=SERIAL)",   # Debug output to the serial port (-dd)
    "(TIMELIMIT)",      # Limit runtime to 240 seconds (-t)
]

STACK_SIZE = 8192
DEPTH = 2

NO_ICON_POSITION = 0x80000000
WBTOOL = 3
GFLG_GADGIMAGE = 0x0004
GFLG_GADGBACKFILL = 0x0001
GACT_RELVERIFY = 0x0001
GACT_IMMEDIATE = 0x0002
GTYP_BOOLGADGET = 0x0001
WB_DISKREVISION = 1

PIXEL = {'.': 0, '#': 1, 'o': 2, 'b': 3}


def parse_image(text):
    rows = text.strip('\n').split('\n')
    width = len(rows[0])
    for n, r in enumerate(rows):
        if len(r) != width:
            sys.exit(f"IMAGE row {n} is {len(r)} wide, expected {width}")
    return width, len(rows), [[PIXEL[c] for c in r] for r in rows]


def planar(width, height, pixels):
    row_bytes = ((width + 15) // 16) * 2
    planes = []
    for p in range(DEPTH):
        plane = bytearray(row_bytes * height)
        for y in range(height):
            for x in range(width):
                if (pixels[y][x] >> p) & 1:
                    plane[y * row_bytes + x // 8] |= 0x80 >> (x % 8)
        planes.append(bytes(plane))
    return b''.join(planes)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "smashfs.info"
    width, height, pixels = parse_image(IMAGE)

    d = bytearray()
    # struct DiskObject
    d += struct.pack('>HH', 0xE310, 1)              # do_Magic, do_Version
    # struct Gadget do_Gadget
    d += struct.pack('>I', 0)                       # NextGadget
    d += struct.pack('>hhhh', 0, 0, width, height)  # Left, Top, Width, Height
    d += struct.pack('>H', GFLG_GADGIMAGE | GFLG_GADGBACKFILL)  # Flags
    d += struct.pack('>H', GACT_RELVERIFY | GACT_IMMEDIATE)     # Activation
    d += struct.pack('>H', GTYP_BOOLGADGET)         # GadgetType
    d += struct.pack('>I', 1)                       # GadgetRender (present)
    d += struct.pack('>I', 0)                       # SelectRender (none)
    d += struct.pack('>I', 0)                       # GadgetText
    d += struct.pack('>I', 0)                       # MutualExclude
    d += struct.pack('>I', 0)                       # SpecialInfo
    d += struct.pack('>H', 0)                       # GadgetID
    d += struct.pack('>I', WB_DISKREVISION)         # UserData
    d += struct.pack('>BB', WBTOOL, 0)              # do_Type, pad
    d += struct.pack('>I', 0)                       # do_DefaultTool
    d += struct.pack('>I', 1 if TOOLTYPES else 0)   # do_ToolTypes (present)
    d += struct.pack('>II', NO_ICON_POSITION, NO_ICON_POSITION)
    d += struct.pack('>I', 0)                       # do_DrawerData
    d += struct.pack('>I', 0)                       # do_ToolWindow
    d += struct.pack('>i', STACK_SIZE)              # do_StackSize
    assert len(d) == 78

    # struct Image (GadgetRender)
    d += struct.pack('>hhhhh', 0, 0, width, height, DEPTH)
    d += struct.pack('>I', 1)                       # ImageData (present)
    d += struct.pack('>BB', (1 << DEPTH) - 1, 0)    # PlanePick, PlaneOnOff
    d += struct.pack('>I', 0)                       # NextImage
    d += planar(width, height, pixels)

    # Tool types
    if TOOLTYPES:
        d += struct.pack('>I', (len(TOOLTYPES) + 1) * 4)
        for tt in TOOLTYPES:
            s = tt.encode('latin-1') + b'\0'
            d += struct.pack('>I', len(s)) + s

    with open(out, 'wb') as f:
        f.write(d)
    print(f"Wrote {out}: {width}x{height}, {len(d)} bytes, "
          f"{len(TOOLTYPES)} tool types")


if __name__ == '__main__':
    main()
