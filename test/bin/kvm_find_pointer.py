#!/usr/bin/env python3
"""
Usage: kvm_find_pointer.py [--offset DX,DY] SCREENSHOT

Print "X Y" of the Amiga mouse pointer in a KVM screenshot, or "none".
It finds the first pixel (top to bottom, left to right) of the default
red Workbench pointer, so it fails with another pointer colour or when
other red pixels sit above the pointer.

That first red pixel is not the pointer's hotspot. --offset DX,DY is
subtracted from it to give the true tip; measured on 960x720 Spider KVM
screenshots it is about 12,10 (see docs/kvm_control.md). Default 0,0.
"""
import sys
from PIL import Image


def find(path, off=(0, 0)):
    im = Image.open(path).convert('RGB')
    w, h = im.size
    px = im.load()
    for y in range(h):
        for x in range(w):
            r, g, b = px[x, y]
            if r > 170 and g < 110 and b < 110:
                return x - off[0], y - off[1]
    return None


if __name__ == '__main__':
    a = sys.argv[1:]
    off = (0, 0)
    if a[:1] == ['--offset']:
        off = tuple(int(v) for v in a[1].split(','))
        a = a[2:]
    if len(a) != 1:
        sys.exit(__doc__)
    p = find(a[0], off)
    print('none' if p is None else '%d %d' % p)
