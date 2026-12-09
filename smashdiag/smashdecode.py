#!/usr/bin/env python3
"""
Decode smashdiag.rom results from a KickSmash ROM fetch trace ("prom log" output)
or from the serial KSDIAG line.

usage: smashdecode.py [-b A-R] <file> [smashdiag.lst]
  -b selects the motherboard for the chip-level summary (asked for when
     stdin is a terminal and -b is not given):
     A = A500 Rev 3/5 512K chipmem, B = Rev 6A/8A 512K chipmem,
     C = Rev 6A/8A 1 MB chipmem, D = Rev 8A 2 MB chipmem stacked-RAM hack,
     E = A600 1 MB chipmem, F = A1200 Rev 1 2 MB chipmem,
     G = A1200 Rev 2 2 MB chipmem, H = A2000 Rev 4 512K chipmem (German
     A2000-A), I = A2000 Rev 4.x 512K chipmem, J = A2000 Rev 4.x 1 MB chipmem,
     K = A2000 Rev 6.x 1 MB chipmem, L = A3000 1 MB chipmem,
     M = A3000 2 MB chipmem, N = A4000 2 MB chipmem (SIMM),
     O = A4000CR 2 MB chipmem, P = A4000T 2 MB chipmem,
     Q = CD32 2 MB chipmem, R = CDTV 1 MB chipmem
  <file> may hold "prom log" output (Ent ROMAddr AmigaAddr), a KSDIAG serial
  line, or both. smashdiag.lst (vasm listing) is used to name the code where the
  trace ends if the report was not reached.
"""
import re
import sys
import os

RPT_BASE = 0xf90000
RPT_COUNT = 40
EXC_BASE = 0xf88000
REGS = ["d2", "d3", "d4", "d5", "d6", "d7", "a3", "a2", "usp", "a4"]

VEC_NAMES = {2: "Bus error", 3: "Address error", 4: "Illegal instruction",
             5: "Zero divide", 6: "CHK", 7: "TRAPV", 8: "Privilege violation",
             9: "Trace", 10: "Line A", 11: "Line F", 15: "Uninitialized int",
             24: "Spurious interrupt"}
for i in range(1, 8):
    VEC_NAMES[24 + i] = "Level %d interrupt autovector" % i
for i in range(16):
    VEC_NAMES[32 + i] = "TRAP #%d" % i

AGNUS = {0x00: "8367 OCS Agnus (PAL, 512K)", 0x10: "8361 OCS Agnus (NTSC, 512K)",
         0x20: "8372/8375 ECS Fat Agnus (PAL, 1M/2M)",
         0x30: "8372/8375 ECS Fat Agnus (NTSC, 1M/2M)",
         0x22: "AGA Alice (PAL)", 0x32: "AGA Alice (NTSC)"}


def bits(v, width=16, prefix="D"):
    return ",".join("%s%d" % (prefix, b) for b in range(width) if v >> b & 1) \
        or "none"


def nibbles(v):
    out = []
    for n in range(4):
        m = v >> (n * 4) & 0xf
        if m:
            out.append("D%d-D%d (mask %x)" % (n * 4, n * 4 + 3, m))
    return out


def load_symbols(lst):
    syms = []
    if lst and os.path.exists(lst):
        for line in open(lst, errors="replace"):
            m = re.match(r"^([0-9A-F]{8}) ([A-Za-z_][\w.]*)$", line.strip())
            if m:
                syms.append((int(m.group(1), 16), m.group(2)))
    syms.sort()
    return syms


def symname(addr, syms):
    if RPT_BASE <= addr < RPT_BASE + RPT_COUNT * 0x400:
        o = addr - RPT_BASE
        return "report table %d slot $%02x" % (o >> 10, (o & 0x3ff) >> 2)
    if EXC_BASE <= addr < EXC_BASE + 256 * 8:
        v = (addr - EXC_BASE) // 8
        return "EXCEPTION vector %d (%s)" % (v, VEC_NAMES.get(v, "?"))
    best = None
    for a, n in syms:
        if a <= addr and n not in ("RPT_BASE", "EXC_BASE", "RAMTOP"):
            best = (a, n)
    if best:
        return "%s+$%x" % (best[1], addr - best[0])
    return "?"


def parse(text):
    addrs = []
    serial = None
    for line in text.splitlines():
        m = re.match(r"^\s*\d+\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s*$", line)
        if m:
            addrs.append(int(m.group(2), 16))
            continue
        m = re.search(r"KSDIAG\s+(.*)", line)
        if m:
            serial = dict(re.findall(r"(\w+)=([0-9A-Fa-f]{8})", m.group(1)))
            serial = {k: int(v, 16) for k, v in serial.items()}
    return addrs, serial


def report_from_trace(addrs):
    """Report byte n = the slot the CPU jumped to in table n. Each jump shows
    up as a run of consecutive slot fetches:
      68000: the slot (word fetches, deduplicated)
      68020/030 on a 32-bit ROM: the slot, then a prefetch of the next one
      CPU cards that fetch 8-byte-aligned pairs (A4000T 68040/060): an even
        value v gives v, v+1; an odd one v-1, v, v+1.
    So a run starting at an odd slot, or a single slot, starts at the value;
    a run of 3+ starting at an even slot holds the value second. After slot
    $ff the next fetch can be slot $00 of the following table: it belongs
    to the same run (prefetch), not to that table."""
    runs = []
    prev = None
    for a in addrs:
        if not RPT_BASE <= a < RPT_BASE + RPT_COUNT * 0x400:
            prev = None
            continue
        o = a - RPT_BASE
        t, v = o >> 10, (o & 0x3ff) >> 2
        if prev == (t, v):
            continue                            # second word of the slot
        if prev and runs and (prev == (t, v - 1) or prev == (t - 1, 0xff) and v == 0):
            runs[-1][1].append(v if prev[0] == t else 0x100)
        else:
            runs.append((t, [v]))
        prev = (t, v)
    vals = {}
    for t, sl in runs:
        if t in vals:
            continue
        if sl[0] % 2 == 0 and len(sl) >= 3:
            vals[t] = sl[1] & 0xff
        else:
            vals[t] = sl[0]
    return vals


def derive(r):
    """Split the report registers into named fields (shared by both reports)."""
    d2, d3, d4, d5, d6, d7, a3, a2, usp, a4 = (r[k] for k in REGS)
    v = dict(d2=d2, d3=d3, d4=d4, d5=d5, d6=d6, d7=d7, a3=a3, a2=a2, usp=usp, a4=a4)
    v.update(cia_a=d2 & 0xff, cia_b=d2 >> 8 & 0xff, flags=d2 >> 16 & 0xff,
             denise=d2 >> 24, vposr=d3 >> 16, dmacon_err=d3 & 0xffff,
             intena_err=d4 >> 16, blit_err=d4 & 0xffff, s0=d5 >> 16, s1=d5 & 0xffff,
             addr_fail=d6 & 0x1fffff, f2=d6 >> 24,
             regions=[d7 >> 16, d7 & 0xffff, a3 >> 16, a3 & 0xffff])
    if v["flags"] & 0x80:
        # 68020+: d7/a3 = per 1 MB bank, [31:16] word+0, [15:0] word+2.
        # Each 512K region gets its bank's folded mask.
        v["halves"] = [[d7 >> 16, d7 & 0xffff], [a3 >> 16, a3 & 0xffff]]
        b0, b1 = (h[0] | h[1] for h in v["halves"])
        v["regions"] = [b0, b0, b1, b1]
    regions = v["regions"]
    v["ram_all"] = v["s0"] | v["s1"] | regions[0] | regions[1] | regions[2] | regions[3]
    # Alias test: does a write to $80000 (A19) / $100000 (A20) land on $0?
    # The ROM marches only the decoded size, so regions above it are untested.
    v["alias19"] = d6 >> 21 & 3
    v["alias20"] = (d6 >> 23 & 1) | (d6 >> 30 & 2)
    v["decode"] = agnus_decode(v["alias19"], v["alias20"])
    v["tested"] = v["decode"] or 4
    good = v["good"] = [m == 0 and i < v["tested"] for i, m in enumerate(regions)]
    addr_fail = v["addr_fail"]
    if v["tested"] < 4 and good[0]:
        # base word overwritten by the aliased A19/A20 tag: not a fault
        addr_fail = v["addr_fail"] = addr_fail & ~1
    # Fewer than 2 MB fitted: clean up to 512K/1M, every region above it bad.
    size_limited = v["size_limited"] = bool(
        addr_fail and (good[0] and not any(good[1:]) or
                       good[:2] == [True, True] and not any(good[2:])))
    # With no march-clean region there is nothing to compare against: a real
    # low address fault aliases every region, so treat failures as real.
    v["addr_data"] = addr_data = 0 if size_limited or not any(good) else sum(
        1 << n for n in range(21) if addr_fail >> n & 1 and not good[tag_region(n)])
    if v.get("halves") and not size_limited:
        # 68020+ layout: judge each tag by its own bank and word half
        # (tag at 1<<n: bank = A20, half = A1)
        hgood = lambda k, h: not v["halves"][k][h] and 2 * k < v["tested"]
        if any(hgood(k, h) for k in (0, 1) for h in (0, 1)):
            v["addr_data"] = addr_data = sum(
                1 << n for n in range(21) if addr_fail >> n & 1 and
                not hgood(int(n == 20), int(n == 1)))
    v["addr_real"] = 0 if size_limited else addr_fail & ~addr_data
    v["reg_err"] = v["dmacon_err"] | v["intena_err"]
    v["cia_err"] = v["cia_a"] | v["cia_b"] << 8
    return v


ALIAS_TXT = {1: "no alias",
             2: "ALIAS (write landed on $000000)",
             3: "inconclusive (too many bad data bits at $0)"}


def agnus_decode(c19, c20):
    """Chip RAM size the Agnus decodes, in 512K units, or None if unknown."""
    if c19 == 2 and c20 in (2, 3):
        return 1
    if c19 == 1 and c20 == 2:
        return 2
    if c19 == 1 and c20 == 1:
        return 4
    return None


def tag_region(n):
    # Tag for line n (bit 0 = base word at $0) lives at 1<<n, i.e. in 512K
    # region (1<<n)>>19. A tag in a region the march found bad can fail from
    # data errors alone ($A5xx tags use D8-D15 and low bits), so only a
    # failing tag in a march-clean region proves an address-line fault.
    return min((1 << n if n else 0) >> 19, 3)


CPU_INFO = None     # set by main() from the trace: (class, description)
BOARD = None        # set by main(): -b letter, for board-aware diagnosis text


def cpu_from_trace(addrs, a4=None):
    """Guess the CPU class from how it fetches ROM around the report jumps.
    68000/68010: fetches words (+2 steps); after 'jmp (a5)' it continues at
    the next word after the call site. 68020/68030 (and up): fetches longs on
    a 32-bit ROM and its instruction pipe re-fetches the call site's long
    after each jump. The serial poll count (a4) gives the CPU loop speed
    relative to a 7.09 MHz 68000 (~189 polls per 9600 baud char)."""
    if not addrs:
        return None
    jumps = refetch = 0
    for i in range(2, len(addrs) - 3):
        a = addrs[i]
        if RPT_BASE <= a < RPT_BASE + RPT_COUNT * 0x400 and \
                not RPT_BASE <= addrs[i - 1] < RPT_BASE + RPT_COUNT * 0x400:
            # first fetch of a report slot; find the first ROM fetch after it
            j = i + 1
            while j < len(addrs) and RPT_BASE <= addrs[j] < RPT_BASE + RPT_COUNT * 0x400:
                j += 1
            if j >= len(addrs):
                break
            jumps += 1
            # 020/030 re-fetch the call site's long; 040/060 the 8-byte
            # aligned pair holding it. A 68000 continues past the call site.
            if 0 <= addrs[i - 1] - addrs[j] <= 8:
                refetch += 1
    steps = [b - a for a, b in zip(addrs, addrs[1:]) if 0 < b - a <= 4]
    w2, w4 = steps.count(2), steps.count(4)
    rom = "32-bit" if w4 > 4 * w2 else "16-bit" if w2 > 4 * w4 else "?"
    if jumps < 8:
        return None
    frac = refetch / jumps
    if frac < 0.2:
        cls, txt = "68000", "68000 or 68010"
    elif frac > 0.8:
        cls, txt = "68020", "68020 or later (020/030/040/060: pipeline refetch after jumps)"
    else:
        return None
    txt += ", %s ROM fetches" % rom
    if a4 is not None:
        sf, c2 = a4 >> 24, a4 >> 12 & 0xfff
        if c2 and not sf & 0xc0:
            x = c2 / 189.0
            txt += ", loop speed %.1fx a 7 MHz 68000" % x
    return cls, txt


def interpret(r):
    v = derive(r)
    d2, d3, d4, d5, d6, d7, a3, a2, usp, a4 = (r[k] for k in REGS)
    out = []
    p = out.append
    cia_a, cia_b, flags, denise = v["cia_a"], v["cia_b"], v["flags"], v["denise"]
    vposr, dmacon_err = v["vposr"], v["dmacon_err"]
    intena_err, blit_err = v["intena_err"], v["blit_err"]
    s0, s1 = v["s0"], v["s1"]
    addr_fail, f2 = v["addr_fail"], v["f2"]
    regions, ram_all, good = v["regions"], v["ram_all"], v["good"]
    size_limited, addr_data, addr_real = v["size_limited"], v["addr_data"], v["addr_real"]

    if CPU_INFO:
        p("== CPU (from the ROM fetch pattern) ==")
        p("  %s" % CPU_INFO[1])
    p("== CIAs (on CPU data bus: CIA-A = D0-D7, CIA-B = D8-D15) ==")
    for name, err, cnt, icr, base in (("CIA-A (U7, $BFE001)", cia_a, 0, 1, 0),
                                      ("CIA-B (U8, $BFD000)", cia_b, 2, 3, 8)):
        ok = not err and flags >> cnt & 1 and flags >> icr & 1
        p("  %-20s %s  timer-reg data err: %s  timer counts: %s  ICR flag: %s" % (
            name, "OK  " if ok else "FAIL", bits(err << base) if err else "none",
            "yes" if flags >> cnt & 1 else "NO", "yes" if flags >> icr & 1 else "NO"))
        if err == 0xff and not flags >> cnt & 1:
            p("     -> chip not responding / not selected (check socket, /CS, E clock)")
        elif not flags >> cnt & 1:
            p("     -> registers respond but timer does not count: no E clock (Agnus/68000 E)")

    p("== Agnus / Denise / Paula (on chip data bus, behind CPU<->chip buffers) ==")
    aid = vposr >> 8 & 0x7f
    p("  VPOSR = $%04x  Agnus ID $%02x: %s" % (vposr, aid, AGNUS.get(aid, "unknown")))
    if vposr == 0xffff or (vposr == 0x0000 and not flags & 0x10):
        p("     -> VPOSR looks like a floating bus: Agnus register reads not working")
    p("  Beam counter moving: %s   VERTB from Agnus seen by Paula: %s" % (
        "yes" if flags & 0x10 else "NO", "yes" if flags & 0x20 else "NO"))
    p("  DENISEID low byte = $%02x  (%s)" % (
        denise, "8373 ECS Denise" if denise == 0xfc else "4203 AGA Lisa" if denise == 0xf8
        else "OCS Denise (no ID register) or no response"))
    p("  DMACON (Agnus) readback err bits: %s" % bits(dmacon_err))
    p("  INTENA (Paula) readback err bits: %s" % bits(intena_err))

    p("== Paula serial (two chars at 9600, polled TBE/TSRE) ==")
    sf, c2, c3 = a4 >> 24, a4 >> 12 & 0xfff, a4 & 0xfff
    chk = [(0, "idle: TSRE=1", True), (1, "idle: TBE=1", True),
           (2, "1st char: TBE back to 1 quickly (moved to shifter)", True),
           (3, "1st char: TSRE=0 while shifting", True),
           (4, "2nd write: TBE=0 (buffer full)", True),
           (5, "2nd write: TSRE=0 (still shifting)", True),
           (6, "TBE timeout", False), (7, "TSRE timeout", False)]
    for b, txt, want in chk:
        got = bool(sf >> b & 1)
        p("  %-52s %s" % (txt, "OK" if got == want else "FAIL"))
    # one 10-bit char at 9600 = 1042 us; ~40 CPU clocks/poll at 7.09 MHz
    p("  polls 2nd write->TBE: %d (~%d us)   TBE->TSRE: %d (~%d us)"
      "   [one char = 1042 us]" % (c2, c2 * 40 / 7.09, c3, c3 * 40 / 7.09))
    if not sf >> 6 & 1 and not sf >> 7 & 1 and c2 and c3:
        ratio = c3 / c2
        p("  TBE->TSRE / write->TBE ratio %.2f (expect ~1.0: each is one char)%s" %
          (ratio, "" if 0.7 < ratio < 1.4 else "  <- SUSPECT"))
    p("== Overlay ==")
    p("  OVL %s" % ("STUCK: ROM still mapped at $0 after CIA-A PA0=0 (CIA-A PA0 / Gary)"
                    if flags & 0x40 else "cleared OK"))

    p("== Chip RAM data bus (word at $0, walking 1s/0s) ==")
    p("  bits stuck/reading 0: %s" % bits(s0))
    p("  bits stuck/reading 1: %s" % bits(s1))
    sh = [b for b in range(16) if (s0 | s1) >> b & 1]
    p("== Byte lanes ==")
    p("  even byte (UDS, D8-D15): %s   odd byte (LDS, D0-D7): %s" % (
        "FAIL" if f2 & 1 else "OK", "FAIL" if f2 & 2 else "OK"))
    p("== Chip RAM address lines (tag at $0 and at 1<<n) ==")
    if addr_fail:
        p("  failing: %s" % bits(addr_fail & ~1, 21, "A") + (
            " + base word" if addr_fail & 1 else ""))
        src = addr_fail if size_limited else addr_real
        hi = [n for n in range(19, 21) if src >> n & 1]
        lo = [n for n in range(1, 19) if src >> n & 1]
        if addr_data:
            rg = sorted({tag_region(n) for n in range(21) if addr_data >> n & 1})
            p("     -> %s: tag%s in RAM region%s %s, which the march found bad; these"
              " can be data errors, not address faults" % (
                  bits(addr_data & ~1, 21, "A") + (" + base" if addr_data & 1 else ""),
                  "s" if addr_data & (addr_data - 1) else "", "s" if len(rg) > 1 else "",
                  ", ".join("$%06x-$%06x" % (i * 0x80000, i * 0x80000 + 0x7ffff)
                            for i in rg)))
            ok = [n for n in range(1, 21) if not addr_fail >> n & 1]
            if ok:
                p("     -> %s pass%s (tag in a clean region): address decoding works there" %
                  (",".join("A%d" % n for n in ok), "" if len(ok) > 1 else "es"))
        if hi and not lo:
            p("     -> only A19/A20: RAM above %dK aliases. Agnus/Gary configured for less"
              " chip RAM, or the stacked RAM bank select (RAS/CAS) is not working" %
              (512 if 19 in hi else 1024))
        if lo:
            p("     -> low address lines fail: DRAM multiplexed address (Agnus DRA0-8),"
              " RAS/CAS, or a bad RAM chip on that row/column")
    else:
        p("  all A1-A20 OK, 2 MB decodes uniquely")
    p("== Agnus chip RAM decode (write $FFFF at $080000 / $100000, $0000 at $0) ==")
    p("  $080000 (A19): %s" % ALIAS_TXT[v["alias19"]])
    p("  $100000 (A20): %s" % ALIAS_TXT[v["alias20"]])
    dec = v["decode"]
    if dec:
        p("     -> Agnus decodes %s of chip RAM%s" % (
            {1: "512K", 2: "1 MB", 4: "2 MB"}[dec],
            {1: " (OCS 8370/8371, or ECS set for 512K)",
             2: " (8372A, or 8375 strapped for 1 MB)",
             4: " (8375 / 8372B)"}[dec]))
    elif v["alias19"] == 2 and v["alias20"] == 1:
        p("     -> A19 aliases but A20 does not: unexpected, check A19/DRA wiring")
    else:
        p("     -> cannot tell")
    halves = v.get("halves")
    if halves:
        p("== Chip RAM march (addr and ~addr over 2 MB), fail bits per 1 MB bank"
          " and word half (CPU 68020+) ==")
    else:
        p("== Chip RAM march (addr and ~addr over 2 MB), fail bits per 512K ==")
    for i, m in enumerate(regions if not halves else []):
        if i >= v["tested"]:
            p("  $%06x-$%06x: not tested (Agnus does not decode it)" % (
                i * 0x80000, i * 0x80000 + 0x7ffff))
            continue
        p("  $%06x-$%06x: %s%s" % (i * 0x80000, i * 0x80000 + 0x7ffff,
                                   bits(m) if m else "OK",
                                   ("   nibbles: " + "; ".join(nibbles(m))) if m else ""))
    for k, hm in enumerate(halves or []):
        if 2 * k >= v["tested"]:
            p("  $%06x-$%06x: not tested (Agnus does not decode it)" % (
                k << 20, (k << 20) + 0xfffff))
            continue
        for h, m in enumerate(hm):
            p("  $%06x-$%06x word+%d: %s%s" % (
                k << 20, (k << 20) + 0xfffff, 2 * h, bits(m) if m else "OK",
                ("   nibbles: " + "; ".join(nibbles(m))) if m else ""))
    if a2 != 0xffffffff:
        p("  first failure at $%06x, XOR $%08x (pass %d)" % (a2, usp, 2 if f2 & 0x40 else 1))
    p("== Blitter (Agnus DMA writes $5A5A) ==")
    p("  @$001000: %s%s   @$180000: %s" % (
        "TIMEOUT " if f2 & 4 else "", "DATA ERR" if f2 & 8 else "OK",
        "skipped (not decoded)" if v["tested"] < 4 else
        ("TIMEOUT " if f2 & 0x10 else "") + ("DATA ERR" if f2 & 0x20 else "OK")))
    if blit_err:
        p("  blitter data err bits: %s" % bits(blit_err))

    p("== Diagnosis ==")
    reg_err, cia_err = v["reg_err"], v["cia_err"]
    if not ram_all and not addr_fail and not reg_err and not cia_err and not f2 & 0x3f:
        p("  Everything tested passed. If Kickstart still fails, look past chip RAM:"
          " ROM data bus, slow/fast RAM, floppy/keyboard, or interrupts.")
    if cia_err & ram_all:
        p("  Bits %s fail on BOTH the CIAs (CPU side) and chip RAM: CPU data bus"
          " fault (68000 socket, trace, or ROM/CIA loading the line)." % bits(cia_err & ram_all))
    if reg_err & ram_all & ~cia_err:
        p("  Bits %s fail on custom-chip registers AND chip RAM but not the CIAs:"
          " chip data bus / CPU<->chip data buffers (74x245), not a single RAM." %
          bits(reg_err & ram_all & ~cia_err))
    ram_only = ram_all & ~reg_err & ~cia_err
    kind = BOARDS[BOARD][2] if BOARD else None
    a3k = kind in WIDE
    rname = lambda i: "$%06x-$%06x" % (i * 0x80000, i * 0x80000 + 0x7ffff)
    if a3k:
        # 32-bit chip RAM: per 1 MB bank (A20) and word half
        units = []
        for k in range(v["tested"] // 2 or 1):
            span = "$%06x-$%06x" % (k << 20, (k << 20) + 0xfffff)
            for h in (0, 1):
                units.append(("%s word+%d" % (span, 2 * h), v["halves"][k][h], (k, h)))
        uword = "bank and word half"
    else:
        units = [(rname(i), regions[i], i) for i in range(v["tested"])]
        uword = "512K region"

    def chipname(u, n, m):
        """RAM chip for nibble n (A3000 / x4 boards) at unit u, if known."""
        if kind == "lanes":
            k, h = u
            lanes = LANE_CHIPS[BOARD]
            return "U%d" % lanes[2 * h + 1 - n // 2]
        if kind == "x16":
            return "U%d" % X16_CHIPS[BOARD][u] if u < len(X16_CHIPS[BOARD]) else None
        if kind == "x16w":
            k, h = u
            pair = X16W_CHIPS[BOARD][k]
            return "U%d" % pair[h]
        if kind == "simm":
            k, h = u
            return "U261 SIMM CAS%d" % SIMM_CAS[2 * h + 1 - n // 2][0]
        if a3k:
            k, h = u
            drd, lud = A3K_CHIPS[k]
            return "U%d" % ((drd if h == 0 else lud) + n)
        if kind == "x1":
            u0 = X1_CHIPS[BOARD].get(u)
            return u0 and ",".join("U%d" % (u0 + b) for b in range(16) if m >> b & 1)
        if kind == "x4":
            c = [lab.split()[0] + (" (stacked)" if st else "")
                 for reg, cm, lab, st, _ in ram_chips(BOARD)
                 if reg == u and cm == 0xf << (n * 4)]
            return c[0] if c else None
        return None

    if ram_only and not addr_real and not size_limited:
        for n in range(4):
            nm = 0xf << (n * 4)
            if not ram_only & nm:
                continue
            where = [x for x in units if x[1] & nm]
            if len(where) == len(units) and len(units) > 1:
                p("  D%d-D%d fail in every %s, registers OK: shared RAM data path for"
                  " that nibble (%s), or every chip of that nibble." % (
                      n * 4, n * 4 + 3, uword,
                      "data buffers / resistor packs" if a3k else
                      "resistor pack / trace; or the chip all regions share if"
                      " stacked chips are paralleled"))
            elif where:
                clean = [x for x in units if not x[1] & nm]
                what = ("the 512Kx8 RAM chip for that byte lane" if kind == "lanes" else
                        "the 256Kx16 RAM chip for that bank and word" if kind == "x16w" else
                        "the SIMM (or its socket) for that byte lane" if kind == "simm" else
                        "the 256Kx16 RAM chip of that region" if kind == "x16" else
                        "the 256Kx4 RAM chip for that nibble" if a3k else
                        "a 41256 RAM chip for each bad bit" if kind == "x1" else
                        "a RAM chip (x4 DRAM for that nibble) or its stacked solder"
                        " joints" if BOARD == "D" else
                        "a RAM chip (x4 DRAM for that nibble)")
                if clean:
                    p("  D%d-D%d fail in %s, clean in %s: the shared data path is OK,"
                      " so %s:" % (n * 4, n * 4 + 3, ", ".join(x[0] for x in where),
                                   ", ".join(x[0] for x in clean), what))
                else:
                    p("  D%d-D%d fail in %s, registers OK: most likely %s:" %
                      (n * 4, n * 4 + 3, ", ".join(x[0] for x in where), what))
                for name, mask, u in where:
                    m = mask & nm
                    c = chipname(u, n, m)
                    p("      %s: %s%s%s" % (name, bits(m),
                                         " (all 4 bits: chip dead / not selected /"
                                         " not driving)" if m == nm else "",
                                         " -> %s" % c if c else ""))
        if addr_data:
            p("  Address-line failures are explained by the bad RAM regions (A-line"
              " tags sit in them); fix the RAM first, then re-run.")
    if size_limited and v["tested"] < 4:
        p("  Agnus decodes %dK of chip RAM (alias test); the ROM tested only that"
          " much. If more chip RAM is fitted: Agnus type or its 1M/2M jumper." %
          (v["tested"] * 512))
    elif size_limited:
        size = 512 if not good[1] else 1024
        p("  Chip RAM below %dK is clean; above it nothing answers / aliases:"
          " this machine has %dK of chip RAM visible. Expected? If 2 MB is fitted,"
          " check Agnus 2M jumper/Gary config and the extra RAM bank's RAS/CAS." %
          (size, size))
    elif addr_real:
        if any(good):
            p("  Address line(s) %s fail with their tag in a march-clean region: real"
              " addressing fault. March fail bits are mostly aliasing; fix addressing"
              " first." % bits(addr_real & ~1, 21, "A"))
        else:
            p("  Address line(s) %s fail and every %s fails the march, so"
              " address and data faults cannot be told apart. Suspect addressing"
              " first (aliasing corrupts every region)." % (
                  bits(addr_real & ~1, 21, "A"), "RAM bank" if a3k else "512K region"))
    for flag, i, at in ((8, 0, "$001000"), (0x20, 3, "$180000")):
        if f2 & flag and not good[i]:
            p("  Blitter data error at %s is in bad RAM %s%s." % (
                at, ("bank %d" % (i // 2)) if a3k else "region " + rname(i), "; blitter OK in the other test, so Agnus DMA works"
                if not f2 & (0x28 ^ flag) else ""))
    if f2 & 0x14:
        p("  Blitter never finished: Agnus DMA/clock problem.")
    return out


# ---------------------------------------------------------------------------
# Board-specific summary
#
# Chip designators from the schematics: A500 #312511-02 Rev 5 and #312511-03
# Rev 6A/7 (Commodore_A500_System_Schematics.pdf), A500+ #312813 Rev 1 (A500+
# Service Manual; same layout as the A500 Rev 8A). All revisions: U1 68000,
# U2 Agnus, U3 Paula, U4 Denise, U5 Gary, U6 ROM, U7 CIA-A (D0-D7, _INT2),
# U8 CIA-B (D8-D15, _INT6).
# Rev 3/5: U16-U23 = D0-D7, U24-U31 = D8-D15, one 41256 (256Kx1) per bit
#   (DI pin 2, DO pin 14), 512K.
# Rev 6A/8A: XX4256 (256Kx4), U16/U20 D0-3, U17/U21 D4-7, U18/U22 D8-11,
#   U19/U23 D12-15. U16-U19 = $000000 (_RAS0), U20-U23 = $080000 (not
#   loaded on 512K boards). Data pins 1,2,18,19 carry D3,D1,D0,D2 of the
#   chip's nibble. Stacked 2 MB hack: piggyback on U16-U19 = $100000, on
#   U20-U23 = $180000 (pin 17 CAS -> U32 74F139 CAS(1)).
# A3000 (schematic #313311, A3000_schematics.pdf): U100 68030, U180/U181 ROM
#   (EPROM option U182/U183), U350 CIA-A (OVL, _CIA0), U300 CIA-B (_CIA1),
#   U205 8372 Fat Agnus, U400 Paula, U450 Denise, U110 Gary.
#   Chip RAM is 32 bits wide: 16 x 256Kx4 (U259-U274), one RAS (_CRAS),
#   eight CAS lines CCAS0-7 from PALs U202/U203. CPU D31-D16 (word at
#   addr+0, A1=0) = DRD bus via U253/U254; CPU D15-D0 (word at addr+2, A1=1)
#   = LUD bus via U255/U256 (Agnus reaches LUD through the U257/U258 bridge).
#   Bank 0 (CCAS0,1,4,5): DRD U259-U262, LUD U263-U266.
#   Bank 1 (CCAS2,3,6,7): DRD U267-U270, LUD U271-U274.
#   Columns carry nibbles 0-3, 4-7, 8-11, 12-15 left to right; chip pins
#   1,2,19,18 = nibble bits 0,1,2,3. A 1 MB board must have its bank at $0
#   contiguous, so bank select = A20 (1 MB per bank); which physical bank is
#   at $0 is set by the PAL equations, not shown: bank 0 = CCAS0/1/4/5
#   (confirmed on amiga3 by removing chips). The 68020+ march keeps fail
#   bits per bank and word half, so each failing nibble names one chip.
# A2000-A (German, schematic #380710 in the A500/A2000 Technical Reference
#   Manual): U1 68000, U2 ROM, U10 CIA-A (PD0-PD7, OVL), U11 CIA-B
#   (PD8-PD15), U50 8361/8367 Agnus, U55 Paula, U76 8362 Denise. No Gary:
#   PAL U26 (PALEN) decodes the ROM and uses OVL. RAM 512K, 41256 (256Kx1):
#   U34-U41 = D0-D7, U42-U49 = D8-D15 (DI pin 2, DO pin 14).
# B2000 Rev 4.x (schematic #312726 in the same manual): U100 68000, U101
#   Fat Agnus, U102 Gary, U200 Paula, U201 Denise, U300 CIA-A (OVL, LED),
#   U301 CIA-B, U500 ROM. RAM 41256: _RAS0 ($000000) U501-U508 = D0-D7,
#   U509-U516 = D8-D15; _RAS1 ($080000, or slow RAM at $C00000 when J101
#   is NORMAL) U517-U524 = D0-D7, U525-U532 = D8-D15.
# A2000 Rev 6.x (A2000_R6_schematics.pdf, #312721): same chip numbers as
#   Rev 4; RAM XX4256 (256Kx4): _RAS0 U501-U504, _RAS1 U505-U508, columns
#   D0-3, D4-7, D8-11, D12-15; pins 1,2,18,19 = nibble bits 0,1,2,3.
#   J101 (Agnus A19 input) selects 1 MB chip RAM on Rev 4.x and Rev 6.x.
# A600 (A600_R2_schematics.pdf, #364811 Rev 2): U1 68000, U2 8375 Agnus,
#   U3 Paula, U4 8373 Denise, U5 Gayle (OVL), U6 ROM, U7 CIA-A, U8 CIA-B.
#   RAM 256Kx16: U16 on _RAS0 ($000000), U17 on _RAS1 ($080000); UCAS =
#   D8-D15, LCAS = D0-D7.
# CDTV (CDTV_schematics.pdf, #252605 Rev A): U51 68000, U44 8372 Fat Agnus,
#   U4 Paula, U8 8362 Denise, U12 Gary, U13 Kickstart ROM, U9 CIA-A (OVL,
#   LED), U10 CIA-B. RAM XX4256 ZIP: U65-U68 on _RAS0, U69-U72 on _RAS1,
#   columns D0-3, D4-7, D8-11, D12-15; I/O1-I/O4 = pins 6, 7, 3, 4.
# 32-bit AGA boards, one bank of four 512Kx8 chips (one RAS, CAS per byte
#   lane), so $000000 and $100000 are the same four chips:
#   A1200 (A1200_schematics_R2.pdf, Rev 2 PCB): U1 68EC020, U2 Alice, U3
#     Paula, U4 Lisa, U5 Gayle, U6A/U6B ROM, U7 CIA-A, U8 CIA-B, U20
#     Budgie (bus bridge); RAM U16 D31-24, U17 D23-16, U18 D15-8, U19 D7-0.
#   CD32 (CD32_R4_schematics.pdf): U1 68EC020, U2 Alice, U3 Paula, U4 Lisa,
#     U5 Akiko (CIA functions, OVL, bridge), U6 ROM; RAM U16-U19 as A1200.
#   A4000CR (A4000CR_Rd_schematics.pdf): U100 68030, U150 Gary, U175/U176
#     ROM, U211 Alice, U400 Paula, U450 Lisa, U350 CIA-A, U300 CIA-B, U250
#     Bridgette; RAM U260 D31-24, U261 D23-16, U262 D15-8, U263 D7-0.
#   A4000T (A4000T_R4_schematics.pdf): CPU on a CPU card, U150 Gary,
#     U175/U176 ROM, U200 Alice, U500 Paula, U450 Lisa, U550 CIA-A, U560
#     CIA-B; RAM U260-U263 as A4000CR.
# A1200 Rev 1 to 1D (A1200_schematics_R1.pdf, "A1200 Rev 1->1d PCB"): same
#   chip numbers as Rev 2 (U1-U8, U6A/U6B, Budgie U20), but chip RAM is four
#   256Kx16 (UCAS/LCAS): U16 D31-D16 and U17 D15-D0 on _BRAS(0), U18 D31-D16
#   and U19 D15-D0 on _BRAS(1) ("U18-19 Optional"). _BRAS(0) at $000000 and
#   _BRAS(1) at $100000 is assumed (Budgie decodes it; not shown).
# A4000 Rev B (A4000_Rb_schematics.pdf, #364836): CPU on a card in CN651,
#   U150 Gary, U175/U176 ROM, U211 Alice 8374, U400 Paula, U450 Lisa, U350
#   CIA-A, U300 CIA-B, U250 Bridgette (CPU D <-> DRD buffer). Chip RAM is a
#   72-pin x32 SIMM in socket U261. Upstream (sheet 6): U216 74F841 latches
#   DRA -> CMA0-8 via R240-R248; U212 22V10 makes CMA9 (R237), _CCAS(0-3)
#   (R231-R234) and _CRAS(0/1) (R235/R236) from Alice _CCAS/_CCRAS and the
#   data strobes, J213 = CHIPRAM SIZE (2M/8M); U213 16L8 makes _BCWE (R211).
#   _CCAS(0) -> SIMM CAS3 pin 42 = D31-D24, _CCAS(1) -> CAS2 pin 41 = D23-D16,
#   _CCAS(2) -> CAS1 pin 43 = D15-D8, _CCAS(3) -> CAS0 pin 40 = D7-D0;
#   _CRAS(0) -> RAS0/RAS2 pins 44/34, _CRAS(1) -> RAS1/RAS3 pins 45/33,
#   _BCWE -> WE pin 47, OE pin 11 grounded. SIMM data pins in SIMM_PINS.
# ---------------------------------------------------------------------------

BOARDS = {
    "A": ("Amiga 500 Rev 3 or Rev 5 with 512 KB chipmem", 1, "x1"),
    "B": ("Amiga 500 Rev 6A or 8A with 512 KB chipmem", 1, "x4"),
    "C": ("Amiga 500 Rev 6A or 8A with 1 MB chipmem", 2, "x4"),
    "D": ("Amiga 500 Rev 8A with 2 MB chipmem (stacked chip hack)", 4, "x4"),
    "E": ("Amiga 600 with 1 MB chipmem", 2, "x16"),
    "F": ("Amiga 1200 Rev 1 with 2 MB chipmem", 4, "x16w"),
    "G": ("Amiga 1200 Rev 2 with 2 MB chipmem", 4, "lanes"),
    "H": ("Amiga 2000 Rev 4 with 512 KB chipmem", 1, "x1"),
    "I": ("Amiga 2000 Rev 4.x with 512 KB chipmem", 1, "x1"),
    "J": ("Amiga 2000 Rev 4.x with 1 MB chipmem", 2, "x1"),
    "K": ("Amiga 2000 Rev 6.x with 1 MB chipmem", 2, "x4"),
    "L": ("Amiga 3000 with 1 MB chipmem", 2, "a3k"),
    "M": ("Amiga 3000 with 2 MB chipmem", 4, "a3k"),
    "N": ("Amiga 4000 with 2 MB chipmem", 4, "simm"),
    "O": ("Amiga 4000CR with 2 MB chipmem", 4, "lanes"),
    "P": ("Amiga 4000T with 2 MB chipmem", 4, "lanes"),
    "Q": ("Amiga CD32 with 2 MB chipmem", 4, "lanes"),
    "R": ("Amiga CDTV with 1 MB chipmem", 2, "x4"),
}
AGA = ("F", "G", "N", "O", "P", "Q")
WIDE = ("a3k", "lanes", "x16w", "simm")   # 32-bit chip RAM, 68020+ march layout
# 256Kx4 boards: region -> U# of the D0-D3 chip (D4-7 is U# + 1, ...)
X4_BASES = {"B": (16, 20), "C": (16, 20), "D": (16, 20, 16, 20),
            "K": (501, 505), "R": (65, 69)}
X16_CHIPS = {"E": (16, 17)}   # 256Kx16: region -> U#
# 32-bit boards with one 512Kx8 chip per byte lane: D31-24, D23-16, D15-8, D7-0
LANE_CHIPS = {"G": (16, 17, 18, 19), "Q": (16, 17, 18, 19),
              "O": (260, 261, 262, 263), "P": (260, 261, 262, 263)}
# stock CPU class from the trace ("68000" or "68020"), name; None = CPU card
STOCK_CPU = {"F": ("68020", "68EC020"), "G": ("68020", "68EC020"),
             "L": ("68020", "68030"), "M": ("68020", "68030"), "N": None,
             "O": ("68020", "68030"), "P": None, "Q": ("68020", "68EC020")}
# 32-bit boards with 256Kx16 chips: 1 MB bank -> (U# word+0 D31-D16, U# word+2)
X16W_CHIPS = {"F": ((16, 17), (18, 19))}
# A4000 chip RAM SIMM: CPU data bit -> 72-pin SIMM pin (sheet 6)
SIMM_PINS = dict(zip(range(32), (2, 4, 6, 8, 20, 22, 24, 26,
                                  49, 51, 53, 55, 57, 61, 63, 65,
                                  3, 5, 7, 9, 21, 23, 25, 27,
                                  50, 52, 54, 56, 58, 60, 62, 64)))
# byte lane (0 = D31-D24 .. 3 = D7-D0) -> (SIMM CAS, its pin, U212 resistor)
SIMM_CAS = {0: (3, 42, "R231"), 1: (2, 41, "R232"), 2: (1, 43, "R233"),
            3: (0, 40, "R234")}
# board-specific upstream parts for chip RAM data and address bus faults
BUS_HINTS = {
    "N": {"data": "DRD bus: U250 Bridgette, U211 Alice, U450 Lisa, DRD traces",
          "addr": "U211 Alice DRA -> U216 74F841 latch -> R240-R248 (CMA0-8), U212"
                  " 22V10 (CMA9 via R237, RAS/CAS), J213 CHIPRAM SIZE = 2M, U261"
                  " SIMM socket address pins"},
}
A2000 = ("H", "I", "J", "K")
# 256Kx1 boards: region -> U# of the D0 chip (D<b> is U# + b)
X1_CHIPS = {"A": {0: 16}, "H": {0: 34}, "I": {0: 501}, "J": {0: 501, 1: 517}}
PIN4256_A2000 = {0: 1, 1: 2, 2: 18, 3: 19}  # A2000 Rev 6: nibble bit -> pin
PINS4 = {"K": PIN4256_A2000, "R": {0: 6, 1: 7, 2: 3, 3: 4}}   # R: CDTV ZIP
BOARD_NAMES = {
    "E": {"cpu": "U1 CPU 68000", "rom": "U6 ROM", "ciaa": "U7 CIA-A 8520",
          "ciab": "U8 CIA-B 8520", "agnus": "U2 Agnus", "paula": "U3 Paula 8364",
          "denise": "U4 Denise", "gary": "U5 Gayle",
          "custom": "U2 Agnus / U3 Paula", "ram": "Chip RAM"},
    "G": {"cpu": "U1 CPU 68EC020", "rom": "U6A/U6B ROM", "ciaa": "U7 CIA-A 8520",
          "ciab": "U8 CIA-B 8520", "agnus": "U2 Alice", "paula": "U3 Paula 8364",
          "denise": "U4 Lisa", "gary": "U5 Gayle",
          "custom": "U2 Alice / U3 Paula", "ram": "Chip RAM"},
    "N": {"cpu": "CN651 CPU card", "rom": "U175/U176 ROM",
          "ciaa": "U350 CIA-A 8520", "ciab": "U300 CIA-B 8520", "agnus": "U211 Alice",
          "paula": "U400 Paula 8364", "denise": "U450 Lisa", "gary": "U150 Gary",
          "custom": "U211 Alice / U400 Paula", "ram": "Chip RAM"},
    "O": {"cpu": "U100 CPU 68030", "rom": "U175/U176 ROM",
          "ciaa": "U350 CIA-A 8520", "ciab": "U300 CIA-B 8520", "agnus": "U211 Alice",
          "paula": "U400 Paula 8364", "denise": "U450 Lisa", "gary": "U150 Gary",
          "custom": "U211 Alice / U400 Paula", "ram": "Chip RAM"},
    "P": {"cpu": "CPU card", "rom": "U175/U176 ROM",
          "ciaa": "U550 CIA-A 8520", "ciab": "U560 CIA-B 8520", "agnus": "U200 Alice",
          "paula": "U500 Paula 8364", "denise": "U450 Lisa", "gary": "U150 Gary",
          "custom": "U200 Alice / U500 Paula", "ram": "Chip RAM"},
    "Q": {"cpu": "U1 CPU 68EC020", "rom": "U6 ROM", "ciaa": "U5 Akiko (CIA-A)",
          "ciab": "U5 Akiko (CIA-B)", "agnus": "U2 Alice", "paula": "U3 Paula 8364",
          "denise": "U4 Lisa", "gary": "U5 Akiko (OVL)",
          "custom": "U2 Alice / U3 Paula", "ram": "Chip RAM"},
    "R": {"cpu": "U51 CPU 68000", "rom": "U13 ROM", "ciaa": "U9 CIA-A 8520",
          "ciab": "U10 CIA-B 8520", "agnus": "U44 Agnus", "paula": "U4 Paula 8364",
          "denise": "U8 Denise", "gary": "U12 Gary",
          "custom": "U44 Agnus / U4 Paula", "ram": "Chip RAM"},
}
BOARD_NAMES["F"] = BOARD_NAMES["G"]       # A1200 Rev 1: same designators
A2000_NAMES = {"cpu": "U100 CPU 68000", "rom": "U500 ROM",
               "ciaa": "U300 CIA-A 8520", "ciab": "U301 CIA-B 8520",
               "agnus": "U101 Agnus", "paula": "U200 Paula 8364",
               "denise": "U201 Denise", "gary": "U102 Gary 5719",
               "custom": "U101 Agnus / U200 Paula", "ram": "Chip RAM"}
A2000A_NAMES = {"cpu": "U1 CPU 68000", "rom": "U2 ROM",
                "ciaa": "U10 CIA-A 8520", "ciab": "U11 CIA-B 8520",
                "agnus": "U50 Agnus", "paula": "U55 Paula 8364",
                "denise": "U76 Denise", "gary": "U26 PALEN (ROM/OVL decode)",
                "custom": "U50 Agnus / U55 Paula", "ram": "Chip RAM"}
PIN_A3K = {0: 1, 1: 2, 2: 19, 3: 18}        # nibble bit -> A3000 256Kx4 pin
A3K_CHIPS = {0: (259, 263), 1: (267, 271)}  # bank -> (first DRD, first LUD) U#
A3K_NAMES = {"cpu": "U100 CPU 68030", "rom": "U180/U181 ROM",
             "ciaa": "U350 CIA-A 8520", "ciab": "U300 CIA-B 8520",
             "agnus": "U205 Agnus", "paula": "U400 Paula 8364",
             "denise": "U450 Denise", "gary": "U110 Gary",
             "custom": "U205 Agnus / U400 Paula", "ram": "Chip RAM"}
PIN4256 = {0: 18, 1: 2, 2: 19, 3: 1}        # nibble bit -> XX4256 pin

HANG_CHIP = {"quiet_custom": "custom", "quiet_cia": "ciaa", "test_ciaa": "ciaa",
             "test_ciab": "ciab", "test_agnus_id": "agnus", "test_beam": "agnus",
             "test_dmacon": "agnus", "test_blit_lo": "agnus",
             "test_blit_hi": "agnus", "blit_test": "agnus",
             "test_denise_id": "denise", "test_vertb": "paula",
             "test_intena": "paula", "test_serial": "paula",
             "serial_out": "paula", "putc": "paula", "puts": "paula",
             "hex8": "paula", "verdict": "custom", "ovl_off": "gary", "test_databus": "ram",
             "test_addr": "ram", "addr_check": "ram", "test_bytelanes": "ram",
             "test_march": "ram", "march_w1": "ram", "march_v1": "ram",
             "march_w2": "ram", "march_v2": "ram", "march_done": "ram",
             "mfail": "ram", "vectors_to_ram": "ram"}
CHIP_NAME = {"cpu": "U1 CPU 68000", "rom": "U6 ROM", "ciaa": "U7 CIA-A 8520",
             "ciab": "U8 CIA-B 8520", "agnus": "U2 Agnus", "paula": "U3 Paula 8364",
             "denise": "U4 Denise", "gary": "U5 Gary 5719",
             "custom": "U2 Agnus / U3 Paula", "ram": "Chip RAM"}


def lines(mask):
    """A-line mask (bit 0 = base word) as ranges: 'A1-A18 + base'."""
    out, n = [], 1
    while n < 21:
        if mask >> n & 1:
            e = n
            while e + 1 < 21 and mask >> (e + 1) & 1:
                e += 1
            out.append("A%d" % n if e == n else "A%d-A%d" % (n, e))
            n = e
        n += 1
    if mask & 1:
        out.append("base")
    return ",".join(out) if len(out) < 2 or not mask & 1 else \
        ",".join(out[:-1]) + " + base"


def abort():
    """^C at a prompt: a terminal with ECHOCTL has already shown the "^C"."""
    try:
        import termios
        lflag = termios.tcgetattr(sys.stdin.fileno())[3]
        echoed = lflag & termios.ECHO and lflag & termios.ECHOCTL
    except Exception:           # no termios (Windows), not a terminal
        echoed = False
    print(" Abort" if echoed else "^C Abort")
    sys.exit(1)


def ask_board():
    print("Identify the motherboard configuration:")
    for k in sorted(BOARDS):
        print("    %s. %s" % (k, BOARDS[k][0]))
    while True:
        try:
            a = input("> ").strip().upper()
        except EOFError:
            return None
        except KeyboardInterrupt:
            abort()
        if a in BOARDS or a == "":
            return a or None
        print("Enter one of %s (or empty to skip chip names)" % ",".join(sorted(BOARDS)))


def ram_chips(board):
    """(region, bit mask, label, stacked, x1) for every RAM chip expected."""
    if board is None:
        return [(i, 0xf << (n * 4), "RAM $%06x D%d-D%d" % (i * 0x80000, n * 4, n * 4 + 3),
                 False, False) for i in range(4) for n in range(4)]
    _, nreg, kind = BOARDS[board]
    if kind == "x1":
        return [(i, 1 << b, "U%d RAM 256Kx1 B%d D%d" % (u0 + b, i, b), False, True)
                for i, u0 in sorted(X1_CHIPS[board].items()) for b in range(16)]
    if kind == "x16":
        return [(i, 0xffff, "U%d RAM 256Kx16 B%d D0-D15" % (X16_CHIPS[board][i], i),
                 False, False) for i in range(nreg)]
    out = []
    for i in range(nreg):
        base = X4_BASES[board][i]
        for n in range(4):
            out.append((i, 0xf << (n * 4), "U%d RAM 256Kx4 B%d D%d-D%d%s" % (
                base + n, i, n * 4, n * 4 + 3, " (stacked)" if i >= 2 else ""),
                i >= 2, False))
    return out


def summary(r, board):
    v = derive(r)
    rows = []
    row = lambda st, chip, state="": rows.append((st, chip, state))
    nreg = BOARDS[board][1] if board else 4
    regions, good, f2, flags = v["regions"], v["good"], v["f2"], v["flags"]
    ram_all, reg_err, cia_err = v["ram_all"], v["reg_err"], v["cia_err"]
    at0 = v["s0"] | v["s1"]
    rname = lambda i: "$%06x" % (i * 0x80000)
    kb = lambda n: "%d MB" % (n // 2) if n >= 2 else "512K"

    # CPU / ROM: the report exists, so the 68000 ran the whole ROM.
    cpu_bus = cia_err & ram_all
    if cpu_bus:
        row("FAIL", CHIP_NAME["cpu"], "%s fail on CIAs AND chip RAM: CPU data bus"
            " (68000 socket / trace)" % bits(cpu_bus))
    else:
        state = "ran all tests"
        if CPU_INFO:
            state += "; trace: " + CPU_INFO[1]
            stock = STOCK_CPU.get(board, ("68000", "68000")) if board else None
            if stock and CPU_INFO[0] != stock[0]:
                state += "; not the stock %s CPU: accelerator?" % stock[1]
        row("OK", CHIP_NAME["cpu"], state)
    row("OK", CHIP_NAME["rom"], "diag ROM runs")

    for key, err, cnt, icr, base in (("ciaa", v["cia_a"], 0, 1, 0),
                                     ("ciab", v["cia_b"], 2, 3, 8)):
        bad = []
        if err == 0xff and not flags >> cnt & 1:
            bad.append("not responding (socket, /CS, E clock)")
        else:
            if err:
                bad.append("register data %s bad" % bits(err << base))
            if not flags >> cnt & 1:
                bad.append("timer not counting (E clock)")
        if not flags >> icr & 1 and not (err == 0xff and not flags >> cnt & 1):
            bad.append("ICR flag not set")
        row("FAIL" if bad else "OK", CHIP_NAME[key],
            "; ".join(bad) if bad else "timers, ICR OK")

    # Agnus
    vposr = v["vposr"]
    aid = vposr >> 8 & 0x7f
    pal = "NTSC" if aid & 0x10 else "PAL"
    if aid in (0x00, 0x10):
        aname, astate = ("8370" if pal == "NTSC" else "8371"), "%s 512K" % pal
        if board == "H":
            aname = "8361" if pal == "NTSC" else "8367"
    elif aid in (0x20, 0x30):
        aname, astate = "8372A/8375", "%s ECS" % pal
    elif aid in (0x22, 0x23, 0x32, 0x33):
        aname, astate = "8374", "%s AGA" % pal
    else:
        aname, astate = "?", "ID $%02x unknown" % aid
    bad, warn = [], []
    # $0000 is a valid PAL OCS (8367/8371) VPOSR; only the beam test tells
    if vposr == 0xffff or (vposr == 0x0000 and not flags & 0x10):
        bad.append("VPOSR $%04x: not responding" % vposr)
    if not flags & 0x10:
        bad.append("beam counter not moving")
    if v["dmacon_err"]:
        bad.append("DMACON %s bad" % bits(v["dmacon_err"]))
    if f2 & 0x14:
        bad.append("blitter never finished")
    if f2 & 8 and good[0]:
        bad.append("blitter wrote bad data to clean RAM at $001000")
    if f2 & 0x20 and nreg == 4 and good[3] and v["decode"] in (None, 4):
        bad.append("blitter wrote bad data to clean RAM at $180000")
    if not flags & 0x20:
        warn.append("VERTB not seen by Paula")
    dec = v["decode"]
    if dec:
        if aid in (0x20, 0x30):
            aname = {1: "8372A/8375", 2: "8372A", 4: "8375"}[dec]
            if BOARDS.get(board, ("", 0, ""))[2] == "a3k":
                aname = "8372B" if dec == 4 else "8372A/B"
        astate += ", decodes %s" % kb(dec)
        if dec < nreg:
            bad.append("Agnus decodes only %s chip RAM, config needs %s (Agnus type"
                       " or its %s jumper)" % (kb(dec), kb(nreg),
                                              "J101 1 MB" if board in A2000 else "1M/2M"))
    elif v["alias19"] == 2 and v["alias20"] == 1:
        warn.append("A19 aliases to $0 but A20 does not: check A19/DRA wiring")
    elif nreg > 1 and aid in (0x00, 0x10):
        bad.append("OCS Agnus addresses only 512K chip RAM")
    elif nreg == 4 and aid in (0x20, 0x30) and regions[2] == regions[3] == 0xffff:
        astate += " (2 MB needs 8375 or 8372B)"
    if not bad:
        astate += ", DMA OK"
    row("FAIL" if bad else "WARN" if warn else "OK", "%s %s" % (CHIP_NAME["agnus"], aname),
        "; ".join([astate] + bad + warn))

    # Paula
    sf = v["a4"] >> 24
    chk = [(0, "idle TSRE", True), (1, "idle TBE", True), (2, "TBE after 1st char", True),
           (3, "TSRE while shifting", True), (4, "TBE with buffer full", True),
           (5, "TSRE on 2nd char", True), (6, "TBE timeout", False),
           (7, "TSRE timeout", False)]
    bad = [txt for b, txt, want in chk if bool(sf >> b & 1) != want]
    bad = (["serial: " + ", ".join(bad)] if bad else [])
    if v["intena_err"]:
        bad.append("INTENA %s bad" % bits(v["intena_err"]))
    row("FAIL" if bad else "OK", CHIP_NAME["paula"],
        "; ".join(bad) if bad else "serial TBE/TSRE OK, INTENA OK")

    # Denise
    den = v["denise"]
    aga = board in AGA
    want_id, want_chip = (0xf8, "4203") if aga else (0xfc, "8373")
    if den == 0xfc and not aga:
        row("OK", CHIP_NAME["denise"] + " 8373", "ECS (DENISEID $fc)")
    elif den == 0xf8 and aga:
        row("OK", CHIP_NAME["denise"] + " 4203", "AGA (DENISEID $f8)")
    elif aga:
        diff = (den ^ want_id) & 0xff
        row("FAIL" if diff & ~reg_err else "?", CHIP_NAME["denise"] + " 4203",
            "DENISEID $%02x, expected $f8%s" % (den, ": chip data bus %s bad" % bits(diff)
                                                if not diff & ~reg_err else ""))
    else:
        diff = (den ^ want_id) & 0xff
        if diff and not diff & ~reg_err:
            row("?", CHIP_NAME["denise"], "DENISEID $%02x: likely %s seen through bad"
                " chip data bus %s" % (den, want_chip, bits(diff)))
        else:
            row("?", CHIP_NAME["denise"] + " 8362", "DENISEID $%02x: OCS (no ID register,"
                " not testable) or not responding" % den)

    row("FAIL" if flags & 0x40 else "OK", CHIP_NAME["gary"],
        "OVL stuck: ROM still at $0 (Gary or CIA-A PA0)" if flags & 0x40 else "OVL OK")

    # Chip RAM data bus: bits bad on registers and RAM, a nibble bad in every
    # bank, or a byte lane failing although its RAM chips are clean.
    bus = reg_err & ram_all & ~cia_err
    shared = 0
    if nreg > 1:
        for n in range(4):
            nm = 0xf << (n * 4)
            common = nm
            if v.get("halves"):
                # every bank AND both word halves: a fault in one chip per
                # bank (different halves) is not a shared data path
                for k in range(max(nreg // 2, 1)):
                    common &= v["halves"][k][0] & v["halves"][k][1]
            else:
                for i in range(nreg):
                    common &= regions[i]
            shared |= common
    bad, warn = [], []
    if bus:
        bad.append("%s bad on Agnus/Paula registers AND RAM: chip data bus / buffers%s"
                   % (bits(bus), " (%s)" % BUS_HINTS[board]["data"]
                      if board in BUS_HINTS else ""))
    if shared & ~bus:
        warn.append("%s bad in every bank: shared data path (resistor pack, trace)"
                    " more likely than every chip" % bits(shared & ~bus))
    if f2 & 1 and not (regions[0] | at0) & 0xff00:
        bad.append("even byte (UDS, D8-D15) write fails: _CASU / UDS")
    if f2 & 2 and not (regions[0] | at0) & 0x00ff:
        bad.append("odd byte (LDS, D0-D7) write fails: _CASL / LDS")
    st = "FAIL" if bad else "WARN" if warn else "OK"
    msg = bad + warn
    if not msg:
        msg = ["D0-D15 OK at $0"] if not at0 else [
            "%s bad at $0, explained by bank 0 RAM chips" % bits(at0)]
    row(st, "Chip RAM data bus", "; ".join(msg))

    # Chip RAM address bus. Lines at or above the configured size alias by design.
    exp_bits = 18 + nreg.bit_length()          # 19, 20, 21
    fail = v["addr_fail"] & ((1 << exp_bits) - 1)
    dec = v["decode"]
    short = dec is not None and dec < nreg        # Agnus decodes less than fitted
    if short:
        # lines above the decoded size alias onto $0 (and overwrite the base tag)
        dec_bits = 18 + dec.bit_length()
        alias_mask = ((1 << exp_bits) - 1) & ~((1 << dec_bits) - 1)
        fail &= ~alias_mask & ~1
    real = sum(1 << n for n in range(exp_bits) if fail >> n & 1 and good[tag_region(n)])
    amb = fail & ~real
    bad, warn, note = [], [], []
    if short:
        bad.append("%s alias%s to $0: Agnus decodes only %s" % (
            lines(alias_mask), "" if alias_mask & (alias_mask - 1) else "es", kb(dec)))
    if real:
        bad.append("%s fail with tag in clean RAM: addressing fault (%s)" % (
            lines(real), BUS_HINTS[board]["addr"] if board in BUS_HINTS else
            "Agnus DRA, RAS/CAS"))
    for n in (19, 20):
        if amb >> n & 1:
            code = v["alias%d" % n]
            if code == 1:
                # alias test proved the line decodes; the tag failed only
                # because it sits in RAM the march found bad (see RAM rows)
                note.append("A%d decodes (no alias); its tag at $%06x is in bad RAM"
                            % (n, 1 << n))
            else:
                bad.append("A%d or RAM above %s bad" % (n, kb(1 << (n - 19))))
    low = amb & ((1 << 19) - 1)
    if low:
        warn.append("%s fail but tags sit in bad RAM: likely data errors, re-test"
                    " after the RAM fix" % lines(low))
    if not bad and not warn:
        msg = "A1-A%d OK" % (exp_bits - 1) if not note else "addressing OK"
        if exp_bits < 21:
            msg += " (A%s not used with %s)" % (
                "19/A20" if exp_bits == 19 else "20", kb(nreg))
        warn = [msg]
        st = "OK"
    else:
        st = "FAIL" if bad else "WARN"
    row(st, "Chip RAM address bus", "; ".join(bad + warn + note))

    # RAM chips
    addr_low_real = real & ((1 << 19) - 1)
    if board and BOARDS[board][2] == "a3k":
        a3k_ram_rows(v, row, nreg, at0, shared, reg_err | cia_err, addr_low_real,
                     dec if short else None)
        chips = []
    elif board and BOARDS[board][2] in WIDE:
        wide_ram_rows(v, row, board, at0, shared, reg_err | cia_err, addr_low_real,
                      dec if short else None)
        chips = []
    else:
        chips = ram_chips(board)
    for i, m, label, stacked, x1 in chips:
        b = (regions[i] | (at0 if i == 0 else 0)) & m
        if short and i >= dec:
            row("--", label, "not addressable: Agnus decodes only %s" % kb(dec))
            continue
        if not b:
            row("OK", label)
            continue
        if not b & ~(reg_err | cia_err):
            row("?", label, "%s bad, also bad on chipset registers: bus fault, not"
                " this chip" % bits(b))
            continue
        if addr_low_real:
            row("?", label, "%s bad, but address lines fail: fix addressing first" % bits(b))
            continue
        if x1:
            st, msg = "FAIL", "%s bad (DI pin 2, DO pin 14)" % bits(b)
        elif b == m:
            st, msg = "FAIL", "all %d bits bad: dead, not selected (RAS/CAS) or not" \
                " driving" % bin(m).count("1")
            if stacked:
                below = i - 2
                bb = (regions[below] | (at0 if below == 0 else 0)) & m
                if not bb:
                    # chip below works: shared pins OK, only CAS(1) differs
                    msg += "; chip below OK: check piggyback pin 17 CAS wire"
                elif bb == m:
                    msg += "; chip below fails too: stack missing/dead, or shared"\
                           " RAS/power pins"
                else:
                    msg += "; chip below also bad (%s)" % bits(bb)
        elif board is None or BOARDS[board][2] == "x16":
            st, msg = "FAIL", "%s bad" % bits(b)
        else:
            st = "FAIL"
            msg = "%s bad (pin%s %s)" % (bits(b), "s" if b & (b - 1) else "", ",".join(
                str(PINS4.get(board, PIN4256)[k]) for k in range(4) if b >> (k + (m.bit_length() - 4)) & 1))
        if b & shared:
            st, msg = "?", msg + "; same bits bad in every bank (see data bus)"
        if v["a2"] != 0xffffffff and v["a2"] >> 19 == i and v["usp"] & m:
            msg += "; first fail $%06x" % v["a2"]
        row(st, label, msg)

    # RAM answering beyond the configured size
    if board:
        for i in range(nreg, 4):
            if good[i]:
                row("NOTE", "RAM %s-$%06x" % (rname(i), i * 0x80000 + 0x7ffff),
                    "works, but config %s has no RAM there: wrong configuration?" % board)
    return rows


def wide_chips(board):
    """32-bit chip RAM parts other than the A3000's: (label, banks, word half,
    bit mask within the word). banks None = the part spans every 1 MB bank (one RAS).
    Word half h: 0 = word at addr+0 (CPU D31-D16), 1 = addr+2 (D15-D0)."""
    kind, out = BOARDS[board][2], []
    if kind == "x16w":
        for k, pair in enumerate(X16W_CHIPS[board]):
            for h in (0, 1):
                out.append(("U%d RAM 256Kx16 B%d D%s" % (pair[h], k, ("31-D16", "15-D0")[h]),
                            [k], h, 0xffff))
        return out
    for lane in range(4):
        hi = 31 - 8 * lane
        if kind == "simm":
            cas, pin, _ = SIMM_CAS[lane]
            label = "U261 SIMM D%d-D%d (CAS%d pin %d)" % (hi, hi - 7, cas, pin)
        else:
            label = "U%d RAM 512Kx8 D%d-D%d" % (LANE_CHIPS[board][lane], hi, hi - 7)
        out.append((label, None, lane // 2, 0xff00 if lane % 2 == 0 else 0x00ff))
    return out


def wide_ram_rows(v, row, board, at0, shared, bus_err, addr_low_real, dec):
    """One row per RAM part of a 32-bit board: four 512Kx8 chips (one per
    byte lane, one RAS: $000000 and $100000 are the same chips), four
    256Kx16 (one per 1 MB bank and word half) or a SIMM (one row per byte
    lane). The march keeps fail bits per 1 MB bank and word half."""
    halves = v["halves"]
    a2, usp = v["a2"], v["usp"]
    kind = BOARDS[board][2]
    nbank = max(v["tested"] // 2, 1)
    span = lambda k: "$%06x-$%06x" % (k << 20, (k << 20) + 0xfffff)
    # SIMM banks with all 32 bits bad: not selected at all (RAS, WE)
    dead = [k for k in range(nbank) if halves[k][0] & halves[k][1] == 0xffff]
    up = []                           # SIMM: upstream parts worth checking
    for label, banks, h, m in wide_chips(board):
        cpu = lambda b: b << 16 if h == 0 else b      # word bits -> CPU D31-D0
        if banks and dec is not None and 2 * banks[0] >= dec:
            row("--", label, "not addressable: Alice decodes only %s" % (
                "1 MB" if dec >= 2 else "512K"))
            continue
        mine, where, first = 0, [], None
        for k in (banks or range(nbank)):
            if k >= nbank:
                continue
            known = at0 & m if k == 0 and h == 0 else 0
            if a2 != 0xffffffff and a2 >> 20 == k:
                ff = ((usp >> 16) if h == 0 else usp) & m
                if ff and first is None:
                    first = a2 + 2 * h
                known |= ff
            bad = halves[k][h] & m | known
            if bad:
                where.append(span(k))
            mine |= bad
        if not mine:
            note = "" if dec is None or banks else "; only %s tested (Alice decodes %s)" % (
                span(0), "1 MB" if dec >= 2 else "512K")
            row("OK", label, note[2:])
            continue
        fail = mine
        if not fail & ~bus_err:
            row("?", label, "%s bad, also bad on chipset registers: bus fault, not"
                " this chip" % bits(cpu(fail), 32))
            continue
        if addr_low_real:
            row("?", label, "%s bad, but address lines fail: fix addressing first"
                % bits(cpu(fail), 32))
            continue
        nb = bin(m).count("1")
        why = ""
        if mine == m:
            msg = "all %d bits bad" % nb
            if kind == "simm":
                cas, pin, res = SIMM_CAS[2 * h + (m == 0xff)]
                if all(w in [span(k) for k in dead] for w in where):
                    why = "; whole SIMM bank dead (see below)"
                else:
                    why = "; SIMM, or CAS%d not reaching it (U212 _CCAS -> %s -> socket" \
                          " pin %d)" % (cas, res, pin)
                    up.append("_CCAS -> %s -> pin %d" % (res, pin))
            else:
                why = ": dead, not selected (%s) or not driving" % (
                    "RAS, UCAS/LCAS" if kind == "x16w" else "CAS")
        elif kind == "simm":
            pins = [SIMM_PINS[b] for b in range(32) if cpu(mine) >> b & 1]
            msg = "%s bad (SIMM pin%s %s)" % (bits(cpu(mine), 32), "s" if len(pins) > 1
                                             else "", ",".join(map(str, pins)))
            up.append("pin%s %s" % ("s" if len(pins) > 1 else "", ",".join(map(str, pins))))
        else:
            msg = "%s bad" % bits(cpu(mine), 32)
        if not banks:
            msg += " in %s" % " and ".join(where)
        msg += why
        if first is not None:
            msg += "; first fail $%06x" % first
        st = "FAIL"
        if mine & shared:
            st, msg = "?", msg + "; same bits bad in every bank (see data bus)"
        row(st, label, msg)
    if kind != "simm" or not (up or dead):
        return
    # SIMM: the socket first, then the parts that drive it
    for k in dead:
        row("CHECK", "U261 SIMM %s" % span(k), "all 32 bits dead, SIMM not selected"
            " there: _CRAS(0)/(1) (U212 22V10 -> R235/R236 -> socket pins 44/34,"
            " 45/33), _BCWE (U213 16L8 -> R211 -> pin 47), J213 CHIPRAM SIZE = 2M")
    row("CHECK", "U261 SIMM socket", "reseat the SIMM, clean its contacts and the"
        " socket, look for bent or corroded socket pins and broken latches; then try"
        " a known-good 72-pin 2 MB FPM SIMM")
    parts = []
    if [u for u in up if u.startswith("_CCAS")]:
        parts.append("U212 22V10 (%s)" % ", ".join(u for u in up if u.startswith("_CCAS")))
    pins = [u for u in up if u.startswith("pin")]
    if pins:
        parts.append("the DRD traces from socket %s to U250 Bridgette, U211 Alice"
                     " (D0-D15) and U450 Lisa" % "; ".join(pins))
    if dead:
        parts.append("U212 _CRAS, U213 _BCWE")
    row("CHECK", "Upstream of U261", "if a good SIMM fails the same way: " +
        "; ".join(parts))


def a3k_ram_rows(v, row, nreg, at0, shared, bus_err, addr_low_real, dec):
    """A3000: one row per 256Kx4 chip. The march keeps fail bits per 1 MB
    bank and word half: word+0 = DRD chip, word+2 = LUD chip. The data bus
    test at $0 (word+0 of bank 0) and the first-fail XOR add to that."""
    a2, usp = v["a2"], v["usp"]
    for k in range(nreg // 2):
        drd0, lud0 = A3K_CHIPS[k]
        for h, n in [(h, n) for h in (0, 1) for n in range(4)]:
            m = 0xf << (n * 4)
            known = [at0 & m if k == 0 else 0, 0]       # [DRD, LUD] bits
            if a2 != 0xffffffff and a2 >> 20 == k:
                known[0] |= (usp >> 16) & m
                known[1] |= usp & m
            known[0] |= v["halves"][k][0] & m
            known[1] |= v["halves"][k][1] & m
            fail = known[0] | known[1]
            u = drd0 + n if h == 0 else lud0 + n
            other = drd0 + n if h else lud0 + n
            label = "U%d RAM 256Kx4 B%d D%d-D%d word+%d" % (u, k, n * 4, n * 4 + 3, 2 * h)
            if dec is not None and 2 * k >= dec:
                row("--", label, "not addressable: Agnus decodes only %s" % (
                    "%d MB" % (dec // 2) if dec >= 2 else "512K"))
                continue
            if not fail:
                row("OK", label)
                continue
            if not fail & ~bus_err:
                row("?", label, "%s bad, also bad on chipset registers: bus fault,"
                    " not this chip" % bits(fail))
                continue
            if addr_low_real:
                row("?", label, "%s bad, but address lines fail: fix addressing"
                    " first" % bits(fail))
                continue
            mine = known[h]
            if not mine:
                row("OK", label, "%s bad in bank %d is on U%d" % (bits(fail), k, other))
                continue
            pins = ",".join(str(PIN_A3K[j]) for j in range(4) if mine >> (j + n * 4) & 1)
            st = "FAIL"
            msg = ("all 4 bits bad: dead, not selected (CAS) or not driving"
                   if mine == m else "%s bad (pin%s %s)" % (
                       bits(mine), "s" if mine & (mine - 1) else "", pins))
            if a2 != 0xffffffff and a2 >> 20 == k and \
                    ((usp >> 16) if h == 0 else usp) & m:
                msg += "; first fail $%06x" % (a2 + 2 * h)
            if fail & shared:
                st, msg = "?", msg + "; same bits bad in every bank (see data bus)"
            row(st, label, msg)


def old_report(r, board):
    """Why the report is not in the current format, or None."""
    v = derive(r)
    if not v["alias19"] or not v["alias20"]:
        return "no Agnus alias test, it comes from an older smashdiag.rom"
    if board and BOARDS[board][2] in WIDE and not v.get("halves"):
        return ("68000 march layout on a 32-bit board: wrong board selected,"
                " or an older smashdiag.rom")
    return None


def hang_rows(routine, prev_test):
    """Summary when the report was never reached."""
    key = HANG_CHIP.get(routine)
    if key is None and routine.startswith("EXCEPTION"):
        return [("FAIL", CHIP_NAME["cpu"], "%s during %s" % (routine, prev_test or "?"))]
    if routine == "cia_test":
        key = "ciab" if prev_test == "test_ciab" else "ciaa"
    if key is None:
        return [("?", CHIP_NAME["cpu"], "stopped in %s" % routine)]
    return [("OK", CHIP_NAME["cpu"], "ran up to %s" % routine),
            ("OK", CHIP_NAME["rom"], "diag ROM runs"),
            ("HANG", CHIP_NAME[key], "CPU stopped in %s: bus access never completed"
             " (no DTACK) or chip not responding" % routine)]


def print_rows(board, rows):
    print()
    print("Summary" + (" (%s)" % BOARDS[board][0] if board else
                       " (no board selected: RAM shown by address)"))
    w = max(len(c) for _, c, _ in rows)
    for st, chip, state in rows:
        print(("    %-5s %-*s  %s" % (st, w, chip, state)).rstrip())


def main():
    args = sys.argv[1:]
    board = None
    if len(args) >= 2 and args[0] == "-b":
        board = args[1].upper()
        if board not in BOARDS:
            print("-b must be one of %s" % ",".join(sorted(BOARDS)))
            sys.exit(1)
        args = args[2:]
    if not args or args[0] in ("-h", "--help"):
        print(__doc__)
        sys.exit(0 if args else 1)
    try:                                # before asking for the board
        with open(args[0], errors="replace") as f:
            text = f.read()
    except OSError as e:
        print("%s: %s" % (args[0], e.strerror))
        sys.exit(1)
    if board is None and sys.stdin.isatty():
        board = ask_board()
        print()
    global BOARD
    BOARD = board
    if board and BOARDS[board][2] == "a3k":
        CHIP_NAME.update(A3K_NAMES)
    elif board == "H":
        CHIP_NAME.update(A2000A_NAMES)
    elif board in A2000:
        CHIP_NAME.update(A2000_NAMES)
    elif board in BOARD_NAMES:
        CHIP_NAME.update(BOARD_NAMES[board])
    lst = args[1] if len(args) > 1 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "smashdiag.lst")
    syms = load_symbols(lst)
    addrs, serial = parse(text)
    r = None
    hang = None
    if addrs:
        vals = report_from_trace(addrs)
        if len(vals) == RPT_COUNT and sorted(vals) == list(range(RPT_COUNT)):
            r = {}
            for i, k in enumerate(REGS):
                r[k] = (vals[i * 4] << 24 | vals[i * 4 + 1] << 16 |
                        vals[i * 4 + 2] << 8 | vals[i * 4 + 3])
            print("Trace: full report found (%d entries)." % len(addrs))
        else:
            print("Trace: report %s (%d of %d bytes). Trace ends in:" % (
                "not reached" if not vals else "incomplete", len(vals), RPT_COUNT))
            last = None
            tail = []
            for a in addrs:
                n = symname(a, syms)
                base = n.split("+")[0]
                if base != last:
                    tail.append((a, n))
                    last = base
            for a, n in tail[-15:]:
                print("  $%06x  %s" % (a, n))
            print("  The last routine above is where the CPU stopped fetching ROM.")
            print("  A test_*/quiet_* routine = hung on that bus access (no DTACK).")
            if not vals and tail:
                names = [n.split("+")[0] for _, n in tail]
                tests = [n for n in names[:-1] if n.startswith("test_")]
                hang = (names[-1], tests[-1] if tests else None)
    if serial and all(k in serial for k in REGS):
        if r is None:
            print("Using serial KSDIAG line.")
            r = serial
        elif r != serial:
            print("WARNING: serial and trace values differ; using trace.")
    if r:
        global CPU_INFO
        CPU_INFO = cpu_from_trace(addrs, r.get("a4"))
        print(" ".join("%s=%08x" % (k, r[k]) for k in REGS))
        old = old_report(r, board)
        if old:
            print("%s: cannot decode this report: %s." % (args[0], old))
            sys.exit(1)
        print("\n".join(interpret(r)))
        print_rows(board, summary(r, board))
    elif hang:
        print_rows(board, hang_rows(*hang))

if __name__ == "__main__":
    main()
