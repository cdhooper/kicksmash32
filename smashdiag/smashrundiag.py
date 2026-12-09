#!/usr/bin/env python3
"""smashrundiag.py - program smashdiag.rom into a KickSmash bank, run it, decode the result.

Usage: ./smashrundiag.py [options] [/dev/ttyACM*]

Steps (each one is printed as it runs):
  1. pick the KickSmash device (argument, or choose from a list)
  2. show the KickSmash ROM banks and pick one for smashdiag.rom
  3. write + verify smashdiag.rom into that bank, name the bank "smashdiag"
  4. make it the current bank and reset the Amiga
  5. wait until the ROM has finished (polls the log; at most 180 s)
  6. capture the KickSmash ROM fetch log ("prom log full")
  7. switch back to the bank that was current before (always, even on error)
  8. run smashdecode.py on the saved log

The Amiga must be powered on. After the run it sits stopped in the diag ROM;
reset or power-cycle it (or use --reboot) to start the original ROM again.
"""
import argparse
import datetime
import glob
import importlib.util
import os
import platform
import re
import shlex
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
BANK_NAME = "smashdiag"


def die(msg):
    print("ERROR: " + msg, file=sys.stderr)
    sys.exit(1)


def check_lock(out, dev):
    if "exclusive lock" in out:
        die("%s is in use by another program (hostsmash, term, ...)."
            " Close it, or pick the right KickSmash." % dev)


def find_hostsmash(path=None, ssh=None):
    """The hostsmash program to run. Order: --hostsmash PATH, the release
    binary for this platform in ../sw/ (hostsmash.linux_x86_64, .pi64, ...),
    a source-tree build in ../sw/objs.<arch>/, then hostsmash on the PATH.
    With --ssh the remote host's own hostsmash is used unless PATH is given."""
    if path:
        return path
    if ssh:
        return "hostsmash"
    sw = os.path.join(HERE, os.pardir, "sw")
    system, mach = platform.system(), platform.machine().lower()
    cands = []
    if system == "Linux":
        rel = {"x86_64": "linux_x86_64", "amd64": "linux_x86_64",
               "armv7l": "pi32", "aarch64": "pi64", "arm64": "pi64"}.get(mach)
        if rel:
            cands.append("hostsmash." + rel)
        cands.append(os.path.join("objs." + mach, "hostsmash"))
    elif system == "Darwin":
        cands += ["hostsmash.mac", os.path.join("objs.mac", "hostsmash")]
    elif system == "Windows":
        bits = "win64" if platform.architecture()[0] == "64bit" else "win32"
        cands += ["hostsmash_%s.exe" % bits, os.path.join("objs." + bits, "hostsmash.exe")]
    for c in cands:
        f = os.path.normpath(os.path.join(sw, c))
        if os.path.isfile(f) and os.access(f, os.X_OK):
            return f
    f = shutil.which("hostsmash")
    if f:
        return f
    die("hostsmash not found (looked in %s and on the PATH);"
        " give it with --hostsmash PATH" % os.path.normpath(sw))


class Smash:
    """Runs hostsmash locally, or on another machine with --ssh HOST."""

    def __init__(self, dev, ssh=None, hostsmash="hostsmash"):
        self.dev, self.ssh, self.hostsmash = dev, ssh, hostsmash

    def _argv(self, args):
        argv = [self.hostsmash, "-d", self.dev] + args
        if self.ssh:
            return ["ssh", self.ssh, " ".join(shlex.quote(a) for a in argv)]
        return argv

    def cmd(self, command, timeout=30):
        """Run one KickSmash CLI command, return its output."""
        p = subprocess.run(self._argv(["-t", command]), stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, errors="replace",
                           timeout=timeout)
        out = p.stdout + p.stderr
        check_lock(out, self.dev)
        return out

    def write_bank(self, rom, bank):
        """Erase, write and verify rom into bank. Returns (ok, output)."""
        p = subprocess.run(self._argv(["-y", "-b", str(bank), "-w", "-v", rom]),
                           stdin=subprocess.DEVNULL, capture_output=True, text=True,
                           errors="replace", timeout=600)
        out = p.stdout + p.stderr
        check_lock(out, self.dev)
        return "Verify success" in out and p.returncode == 0, out

    def last_entry(self):
        """Newest trace entry (ent, romaddr, amigaaddr) via 'prom log 2'.
        Unlike 'prom log full' this does not stop or clear the capture."""
        ents = [(int(m.group(1)), m.group(2), int(m.group(3), 16)) for m in
                re.finditer(r"^\s*(\d+)\s+_?([0-9a-f]+)\s+([0-9a-f]+)\s*$",
                            self.cmd("prom log 2"), re.M)]
        return ents[-1] if ents else None

    def capture_log(self, settle=15):
        """'prom log full' prints ~1200 lines; keep the CLI open while it does."""
        p = subprocess.Popen(self._argv(["-t"]), stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, errors="replace")
        p.stdin.write("prom log full\n")
        p.stdin.flush()
        time.sleep(settle)
        out, _ = p.communicate(timeout=60)    # closes stdin -> hostsmash exits
        return out


def list_devices(ssh):
    """KickSmash devices: /dev/serial/by-id names first, else /dev/ttyACM*."""
    pat_id, pat_acm = "/dev/serial/by-id/*KickSmash*", "/dev/ttyACM*"
    if ssh:
        out = subprocess.run(["ssh", ssh, "for f in %s %s; do [ -e \"$f\" ] && "
                              "echo \"$f $(readlink -f $f)\"; done" % (pat_id, pat_acm)],
                             stdin=subprocess.DEVNULL, capture_output=True,
                             text=True).stdout
        pairs = [l.split() for l in out.splitlines() if len(l.split()) == 2]
    else:
        pairs = [(f, os.path.realpath(f)) for f in glob.glob(pat_id) + glob.glob(pat_acm)]
    seen, devs = set(), []
    for name, real in pairs:              # by-id entries come first: keep those
        if real not in seen:
            seen.add(real)
            devs.append((name, real))
    return devs


def choose(prompt, default=None):
    try:
        s = input(prompt + (" [%s]: " % default if default is not None else ": "))
    except EOFError:
        die("no answer (end of input), nothing changed")
    return s.strip() or ("" if default is None else str(default))


def pick_device(args):
    if args.device:
        return args.device
    devs = list_devices(args.ssh)
    if not devs:
        die("no KickSmash found (/dev/serial/by-id/*KickSmash*, /dev/ttyACM*)."
            " Is it plugged in? Give the device as an argument.")
    if len(devs) == 1:
        print("KickSmash device: %s" % devs[0][0])
        return devs[0][0]
    print("KickSmash devices:")
    for i, (name, real) in enumerate(devs):
        print("  %d) %s%s" % (i, name, "" if name == real else "  (%s)" % real))
    while True:
        s = choose("Select device")         # no default: never guess a machine
        if s.isdigit() and int(s) < len(devs):
            return devs[int(s)][0]
        print("  enter a number 0-%d" % (len(devs) - 1))


def parse_banks(text):
    """Parse 'prom bank show' into a list of dicts and the current bank."""
    lines = text.splitlines()
    hdr = next((l for l in lines if l.startswith("Bank") and "Current" in l), None)
    if hdr is None:
        return None, None
    col = {k: hdr.index(k) for k in ("Name", "Merge", "LongReset", "PowerOn",
                                     "Current", "NextReset")}
    banks, current = [], None
    for l in lines:
        m = re.match(r"^(\d+)\s", l)
        if not m:
            continue
        n = int(m.group(1))
        field = lambda a, b: l[col[a]:col[b] if b else None].strip()
        b = dict(num=n, name=l[col["Name"]:col["Merge"]].strip(),
                 merge=field("Merge", "LongReset"),
                 current="*" in field("Current", "NextReset"),
                 line=l)
        if b["current"]:
            current = n
        banks.append(b)
    return banks, current


def pick_bank(args, banks, current):
    print("\nKickSmash ROM banks:")
    for b in banks:
        tag = []
        if b["current"]:
            tag.append("current")
        if b["merge"]:
            tag.append("merged")
        print("  %d  %-16s %s" % (b["num"], b["name"] or "(empty)",
                                 "(" + ", ".join(tag) + ")" if tag else ""))
    nums = [b["num"] for b in banks]
    if args.bank is not None:
        sel = args.bank
    else:
        default = next((b["num"] for b in banks if b["name"] == BANK_NAME), None)
        if default is None:
            default = next((b["num"] for b in reversed(banks)
                            if not b["name"] and not b["merge"] and not b["current"]), None)
        while True:
            s = choose("Bank to use for smashdiag.rom (its contents are overwritten)", default)
            if s.isdigit() and int(s) in nums:
                sel = int(s)
                break
            print("  enter one of: %s" % " ".join(map(str, nums)))
    b = next((b for b in banks if b["num"] == sel), None)
    if b is None:
        die("bank %d does not exist" % sel)
    warn = []
    if b["name"] and b["name"] != BANK_NAME:
        warn.append("bank %d holds \"%s\", which will be erased" % (sel, b["name"]))
    if b["merge"]:
        warn.append("bank %d is part of a merged (multi-bank) ROM" % sel)
    if sel == current:
        warn.append("bank %d is the current bank: afterwards the original ROM is gone"
                    % sel)
    if warn and not args.yes:
        for w in warn:
            print("WARNING: " + w)
        if choose("Continue? (y/n)", "n").lower() not in ("y", "yes"):
            die("cancelled, nothing changed")
    return sel


def end_ranges():
    """ROM addresses where a finished run parks: the final STOP (label
    'done' in smashdiag.lst, plus prefetch) and the exception stubs."""
    sp = importlib.util.spec_from_file_location("smashdecode", os.path.join(HERE, "smashdecode.py"))
    dec = importlib.util.module_from_spec(sp)
    sp.loader.exec_module(dec)
    syms = dict((n, a) for a, n in dec.load_symbols(os.path.join(HERE, "smashdiag.lst")))
    r = [(dec.EXC_BASE, dec.EXC_BASE + 256 * 8)]
    if "done" in syms:
        r.append((syms["done"], syms["done"] + 8))
    return r


def wait_for_end(smash, before, timeout, poll=2.0, stall=3):
    """Poll the newest trace entry until the diag ROM has stopped.
    Done when the CPU parks at the final STOP or an exception stub, or when
    the log stops moving for `stall` polls (CPU hung on a bus access)."""
    ends = end_ranges()
    t0 = time.time()
    started, last, same = False, None, 0
    while True:
        el = time.time() - t0
        if el > timeout:
            print("\r  timeout after %d s, capturing anyway%s" % (el, " " * 20))
            return "timeout"
        cur = smash.last_entry()
        if cur and cur != before:
            started = True
        if started and cur:
            if any(a <= cur[2] < b for a, b in ends):
                print("\r  tests finished after %d s%s" % (el, " " * 20))
                return "done"
            same = same + 1 if cur == last else 0
            if same >= stall:
                print("\r  ROM fetches stopped at $%06x after %d s: the CPU hung or"
                      " crashed%s" % (cur[2], el, " " * 10))
                return "stalled"
        last = cur
        print("\r  tests %s, %3d s " % ("running" if started else "starting", el),
              end="", flush=True)
        time.sleep(poll)


def main():
    ap = argparse.ArgumentParser(
        description="Program smashdiag.rom into a KickSmash bank, run it on the Amiga,"
        " capture the ROM fetch log and decode the test results.")
    ap.add_argument("device", nargs="?", help="KickSmash device, e.g. /dev/ttyACM0"
                    " (asks if omitted)")
    ap.add_argument("-B", "--bank", type=int, help="bank for smashdiag.rom (asks if omitted)")
    ap.add_argument("-r", "--rom", default=os.path.join(HERE, "smashdiag.rom"),
                    help="ROM image (default: smashdiag.rom next to this script)")
    ap.add_argument("-b", "--board", choices=list("ABCDEFGHIJKLMNOPQR"), type=str.upper,
                    help="board type for smashdecode.py: A500 A Rev3/5 512K,"
                    " B Rev6A/8A 512K, C 6A/8A 1MB, D 8A 2MB stacked; E A600 1MB;"
                    " A1200 F Rev1 2MB, G Rev2 2MB; A2000 H Rev4 (German) 512K,"
                    " I Rev4.x 512K, J Rev4.x 1MB, K Rev6.x 1MB; A3000 L 1MB, M 2MB;"
                    " N A4000 2MB SIMM; O A4000CR 2MB; P A4000T 2MB; Q CD32 2MB;"
                    " R CDTV 1MB. smashdecode.py asks if omitted")
    ap.add_argument("-w", "--wait", type=int, default=180,
                    help="maximum seconds to wait for the tests (default 180);"
                    " the script stops waiting as soon as the ROM has finished")
    ap.add_argument("-o", "--out", help="log file (default diag_YYYYmmdd_HHMMSS.log)")
    ap.add_argument("--no-write", action="store_true",
                    help="skip programming: the bank already holds smashdiag.rom")
    ap.add_argument("--reboot", action="store_true",
                    help="reset the Amiga into the original bank at the end")
    ap.add_argument("-y", "--yes", action="store_true", help="do not ask to confirm")
    ap.add_argument("--ssh", metavar="HOST",
                    help="run hostsmash on HOST (KickSmash plugged in there; the ROM"
                    " path must be valid on HOST)")
    ap.add_argument("--hostsmash", metavar="PATH",
                    help="hostsmash program to run (default: the release binary in"
                    " ../sw/ for this platform, else hostsmash on the PATH)")
    args = ap.parse_args()
    hostsmash = find_hostsmash(args.hostsmash, args.ssh)

    rom = os.path.abspath(args.rom)
    if not args.no_write:
        if not os.path.isfile(rom):
            die("%s not found (run make)" % rom)
        if os.path.getsize(rom) != 512 * 1024:
            die("%s is not a 512K image" % rom)
        asm = os.path.join(os.path.dirname(rom), "smashdiag.asm")
        if os.path.exists(asm) and os.path.getmtime(asm) > os.path.getmtime(rom):
            print("WARNING: smashdiag.asm is newer than %s (run make?)" % os.path.basename(rom))

    smash = Smash(pick_device(args), args.ssh, hostsmash)
    print("Using %s%s" % (hostsmash, " on " + args.ssh if args.ssh else ""))
    out = smash.cmd("prom bank show")
    banks, orig = parse_banks(out)
    if not banks:
        die("could not read the bank list from KickSmash:\n" + out)
    if orig is None:
        die("KickSmash shows no current bank:\n" + out)
    bank = pick_bank(args, banks, orig)
    print("\nAbout to use KickSmash %s%s:" % (smash.dev, " on " + args.ssh if args.ssh else ""))
    if not args.no_write:
        print("  - put that Amiga in reset, erase bank %d and write %s"
              % (bank, os.path.basename(rom)))
    print("  - switch to bank %d, reset the Amiga, run the tests (up to %d s)" % (bank, args.wait))
    print("  - switch back to bank %d" % orig)
    if not args.yes and choose("Proceed? (y/n)", "n").lower() not in ("y", "yes"):
        die("cancelled, nothing changed")

    log = os.path.abspath(args.out or datetime.datetime.now().strftime(
        "diag_%Y%m%d_%H%M%S.log"))
    switched = False
    try:
        if not args.no_write:
            print("\nWriting %s to bank %d (erase, write, verify)..." % (rom, bank))
            ok, wout = smash.write_bank(rom, bank)
            if not ok:
                if "not powered" in wout:
                    die("the Amiga is not powered on. Switch it on and try again.")
                die("programming failed:\n" + wout[-2000:])
            print("  verify OK")
            smash.cmd("prom bank name %d %s" % (bank, BANK_NAME))

        before = smash.last_entry()            # old log contents, pre-reset
        print("Switching to bank %d and resetting the Amiga..." % bank)
        switched = True
        smash.cmd("prom bank current %d" % bank)
        r = smash.cmd("reset amiga")
        if "not powered" in r.lower():
            die("the Amiga is not powered on. Switch it on and try again.")

        wait_for_end(smash, before, args.wait)

        print("Capturing the ROM fetch log...")
        text = smash.capture_log()
        with open(log, "w") as f:
            f.write(text)
        n = sum(1 for l in text.splitlines() if re.match(r"^\s*\d+\s+[0-9a-f]+\s+f[0-9a-f]{5}", l))
        print("  %d trace entries saved to %s" % (n, log))
        if n < 100:
            print("WARNING: the log looks empty; was the Amiga running?")
    finally:
        if switched:
            print("Switching back to original bank %d..." % orig)
            smash.cmd("prom bank current %d" % orig)
            if args.reboot:
                smash.cmd("reset amiga")
                print("  Amiga reset into bank %d" % orig)
            else:
                print("  done. The Amiga is stopped in the diag ROM; reset it to boot"
                      " bank %d again." % orig)

    print("\nDecoding:\n")
    cmd = [sys.executable, os.path.join(HERE, "smashdecode.py")]
    if args.board:
        cmd += ["-b", args.board]
    cmd.append(log)
    lst = os.path.join(HERE, "smashdiag.lst")
    if os.path.exists(lst):
        cmd.append(lst)
    child = subprocess.Popen(cmd)
    while True:
        try:
            return child.wait()
        except KeyboardInterrupt:
            pass        # ^C also reached smashdecode.py, which says "Abort"


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit("\ninterrupted")
