# Controlling an Amiga through a KVM

A KVM is needed for GUI tests (smashtool), for Amigas without a network,
and to see why an Amiga stopped responding.

## Helpers

- `bin/kvm_spider_ctl.py -H <kvm> cmd...` (Lantronix Spider): `shot:`,
  `type:`, `key:`, `combo:`, `move:`, `click:`, `wait:`, `sync`.
  Screenshots are scaled to 960x720.
- `bin/kvm_pikvm_ctl.sh <kvm> cmd...` (PiKVM HTTP API): `shot:`, `type:`,
  `line:`, `key:`, `combo:`, `wait:`. Key names are JS codes
  (`MetaLeft`, `AltLeft`, `ArrowRight`, `KeyP`, `Enter`).
- `bin/kvm_find_pointer.py [--offset DX,DY] shot` prints the pointer tip.
- `bin/kvm_move_pointer.py <kvm> X Y [click]` moves the pointer to X,Y
  (screenshot pixels) and optionally clicks.

Logins come from `<kvm>_USER` / `<kvm>_PASS` in `local_hosts.conf`.

## The keyboard mouse

Absolute pointer moves and clicks sent by a KVM land in the wrong place
on an Amiga, because Intuition applies mouse acceleration. Use the
keyboard mouse instead:

- Amiga + arrow key moves the pointer a little (about 1-3 screenshot
  pixels per tap, depending on the axis and screen mode).
- Shift + Amiga + arrow moves it about 50 pixels.
- Left Amiga + left Alt is a left click; Left Amiga + right Alt is a
  right click (menus).
- Some BEC keyboard converters are set to swap Alt and Amiga. If
  Amiga + arrow does nothing, use Alt + arrow, click with Alt + Amiga,
  and send Right-Amiga shortcuts as right Alt.

`kvm_move_pointer.py` closes the loop: screenshot, find the pointer,
send taps, repeat. Measured step sizes per KVM go in `local_hosts.conf`
(`MOUSE_SMALL`, `MOUSE_BIG`); wrong values only cost extra rounds.

Before clicking a gadget, make sure the pointer tip is well inside it:
with the tip on the edge of a string gadget, the click misses. Check
with a screenshot when it matters.

## Finding the pointer

`kvm_find_pointer.py` returns the first red pixel of the default
Workbench pointer. That pixel is not the hotspot: on 960x720 Spider
screenshots the true tip is about 12 pixels left and 10 pixels above it
(`--offset 12,10`, config key `TIP_OFFSET`). Measure it for a new KVM by
moving the pointer onto a known edge.

## Reading text in screenshots

Screenshots are small and blurry; crop and enlarge the area of interest
(e.g. with PIL: `im.crop(box).resize(...)`) before reading text. To
watch a progress bar, poll screenshots and test pixels at its end.

## Lantronix Spider

- At most 25 open sessions, and no logout request. Logging in on every
  run locks out all logins for an hour or more. `kvm_spider_ctl.py`
  caches its session id in `~/.cache/kvm_spider_ctl_<kvm>.session` and
  reuses it; do not remove that cache between runs.
- One `kvm_spider_ctl.py` call is one websocket session; very long
  `wait:` values (90 s) inside one call time it out. Use separate calls.
- Keys go to the active window: click into it first.

## PiKVM

- The snapshot API returns JSON ("UnavailableError") while the streamer
  wakes up; `kvm_pikvm_ctl.sh shot:` retries.
- Typed text (`type:`/`line:`) is sent slowly; wait for each command to
  finish before typing the next, or type-ahead can be lost.
