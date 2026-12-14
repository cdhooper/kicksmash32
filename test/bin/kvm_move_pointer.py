#!/usr/bin/env python3
"""
Usage: kvm_move_pointer.py [options] KVMHOST X Y [click]

Move the Amiga mouse pointer to screenshot coordinates X,Y with the
keyboard mouse (Amiga+arrow keys), checking the position with a fresh
screenshot after each round, then optionally left-click (Amiga+Alt).
X,Y are pixels in the screenshot the KVM helper saves (Spider: 960x720,
PiKVM: the streamer resolution). Aim so the true tip lands well inside
the gadget: a click with the tip on the edge of a field misses.

The keyboard mouse is used because absolute moves are distorted by
Amiga mouse acceleration.

Options (defaults come from the lab configuration, <kvmhost>_<KEY>):
  --type spider|pikvm   KVM kind                       (TYPE)
  --mod KEY             mouse modifier: lamiga / alt (Spider) or
                        MetaLeft / AltLeft (PiKVM); use Alt when the
                        BEC swaps Alt and Amiga        (MOUSE_MOD)
  --small DX,DY         pixels per plain tap           (MOUSE_SMALL)
  --big DX,DY           pixels per Shift tap           (MOUSE_BIG)
  --offset DX,DY        pointer tip correction, see
                        kvm_find_pointer.py            (TIP_OFFSET)
  --tol N               close enough, pixels (default 3)
"""
import os
import subprocess
import sys

BIN = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, BIN)
import lab_config            # noqa: E402
import kvm_find_pointer      # noqa: E402
import tempfile              # noqa: E402

DEFAULTS = {
    'spider': dict(mod='lamiga', small='1.1,2.0', big='50,50', offset='12,10'),
    'pikvm': dict(mod='MetaLeft', small='1.0,1.0', big='45,45', offset='0,0'),
}


def pair(s):
    a, b = s.split(',')
    return float(a), float(b)


def main(argv):
    opts = {}
    while argv and argv[0].startswith('--'):
        opts[argv[0][2:]] = argv[1]
        argv = argv[2:]
    if len(argv) < 3:
        sys.exit(__doc__)
    host, tx, ty = argv[0], int(argv[1]), int(argv[2])
    click = argv[3:4] == ['click']
    conf = lab_config.load()

    def opt(name, key):
        v = opts.get(name) or lab_config.get(host, key, conf=conf)
        return v if v else DEFAULTS[kind][name]
    kind = opts.get('type') or lab_config.get(host, 'TYPE', 'spider', conf)
    mod = opt('mod', 'MOUSE_MOD')
    small = pair(opt('small', 'MOUSE_SMALL'))
    big = pair(opt('big', 'MOUSE_BIG'))
    off = tuple(int(v) for v in pair(opt('offset', 'TIP_OFFSET')))
    tol = int(opts.get('tol', 3))

    shot = os.path.join(tempfile.gettempdir(),
                        'kvm_move_pointer_%d.%s' % (os.getpid(),
                                                    'png' if kind == 'spider' else 'jpg'))
    if kind == 'spider':
        tool = [os.path.join(BIN, 'kvm_spider_ctl.py'), '-H', host]
        shift, keys = 'shift', ('right', 'left', 'down', 'up')
        other = 'alt' if mod == 'lamiga' else 'lamiga'
    else:
        tool = [os.path.join(BIN, 'kvm_pikvm_ctl.sh'), host]
        shift, keys = 'ShiftLeft', ('ArrowRight', 'ArrowLeft', 'ArrowDown', 'ArrowUp')
        other = 'AltLeft' if mod == 'MetaLeft' else 'MetaLeft'

    def run(*cmds):
        subprocess.run(tool + list(cmds), stdout=subprocess.DEVNULL, check=True)

    pending = []
    try:
        for it in range(12):
            run(*(pending + ['wait:0.5', 'shot:' + shot]))
            pending = []
            p = kvm_find_pointer.find(shot, off)
            print('round %d pointer %s target %s' % (it, p, (tx, ty)))
            if p is None:
                sys.exit('pointer not found')
            dx, dy = tx - p[0], ty - p[1]
            if abs(dx) <= tol and abs(dy) <= tol:
                if click:
                    run('combo:%s+%s' % (mod, other))
                    print('clicked')
                return 0
            for v, pos, neg, s, b in ((dx, keys[0], keys[1], small[0], big[0]),
                                      (dy, keys[2], keys[3], small[1], big[1])):
                k = pos if v > 0 else neg
                a = abs(v)
                nbig = int(a // b)
                if nbig:
                    pending.append('combo:%s+%s+%s*%d' % (mod, shift, k, nbig))
                    a -= nbig * b
                if a > tol:
                    pending.append('combo:%s+%s*%d' % (mod, k, max(1, int(a / s))))
        sys.exit('did not converge')
    finally:
        if os.path.exists(shot):
            os.remove(shot)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
