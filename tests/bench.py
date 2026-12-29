#!/usr/bin/env python3
"""Counts what the interrupts and the main loop of clicklat.elf execute, on the emulated chip of emu.py.

Usage: bench.py a.elf [b.elf ...]       one table; several builds are compared path by path

Instruction and access counts are exact: every executed instruction is seen by a hook and decoded, and the run stops if
  - an instruction does not follow from the one before it (seen twice, or missed), or
  - the decoded loads and stores differ from the memory accesses, or the peripheral accesses from what the models saw.
The cycles are an ESTIMATE from the table below. Nothing here was measured on a chip.
"""
import heapq
import multiprocessing
import os
import random
import struct
import sys

from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MEM_WRITE
from unicorn.riscv_const import UC_RISCV_REG_X0, UC_RISCV_REG_X1

import emu

# ---- cost table: ASSUMPTIONS, not datasheet values and not measured. Cycles at 144 MHz, added up without any overlap ----
CYC_INSTR = 1           # every instruction
CYC_FLASH_FETCH = 0     # extra per instruction fetched from flash: assumes the chip's zero-wait flash area
CYC_RAM_FETCH = 0       # extra per instruction fetched from RAM
CYC_TAKEN = 2           # extra per taken branch, jump, call, return: pipeline refill, no branch prediction
CYC_RAM_LOAD = 1        # extra per load from RAM
CYC_RAM_STORE = 0       # extra per store to RAM
CYC_FLASH_LOAD = 1      # extra per load of a constant from flash
CYC_PER_READ = 6        # extra per peripheral register read: the core waits for the bus
CYC_PER_WRITE = 3       # extra per peripheral register write
CYC_DIV = 16            # extra per div/rem
CYC_IRQ_ENTRY = 12      # hardware stacking and vector fetch, the same number emu.py uses
CYC_IRQ_EXIT = 12       # unstacking, on top of mret

FLASH, RAM, RLD, RST, FLD, PRD, PWR, TAKEN, DIV, HW = range(10)     # HW: cycles of interrupt entry and exit
COST = {FLASH: CYC_INSTR + CYC_FLASH_FETCH, RAM: CYC_INSTR + CYC_RAM_FETCH, RLD: CYC_RAM_LOAD, RST: CYC_RAM_STORE,
        FLD: CYC_FLASH_LOAD, PRD: CYC_PER_READ, PWR: CYC_PER_WRITE, TAKEN: CYC_TAKEN, DIV: CYC_DIV, HW: 1}

MF = 18000              # ticks per microframe
TIM2, USBHS = 44, 85
TIM2_CNT, STK_CNTL = 0x40000024, 0xE000F008
WCH_CSRS = {*range(0x800, 0x810), *range(0xBC0, 0xBD0)}     # unknown to Unicorn
MRET = 0x30200073


def instrs(c):
    return c[FLASH] + c[RAM]


def cycles(c):
    return sum(c[k] * v for k, v in COST.items())


def add(a, b):
    return [x + y for x, y in zip(a, b)]


def sext(v, bits):
    return v - (1 << bits) if v >> (bits - 1) & 1 else v


def bits(w, *fields):
    """Collects (from bit, count, to bit) fields of an immediate."""
    return sum((w >> lo & (1 << n) - 1) << to for lo, n, to in fields)


def decode(w, pc):
    """-> (length, loads, stores, is div, jump target / None / "any")"""
    if w & 3 == 3:
        op, f3 = w & 0x7F, w >> 12 & 7
        if op == 0x6F:
            return 4, 0, 0, 0, pc + sext(bits(w, (21, 10, 1), (20, 1, 11), (12, 8, 12), (31, 1, 20)), 21)
        if op == 0x63:
            return 4, 0, 0, 0, pc + sext(bits(w, (8, 4, 1), (25, 6, 5), (7, 1, 11), (31, 1, 12)), 13)
        if op == 0x67 or w == MRET:
            return 4, 0, 0, 0, "any"
        if op == 0x2F:
            raise AssertionError("atomic instruction at %#x: not supported by bench.py" % pc)
        return 4, int(op in (0x03, 0x07)), int(op in (0x23, 0x27)), int(op == 0x33 and w >> 25 == 1 and f3 >= 4), None
    w &= 0xFFFF
    q, f3 = w & 3, w >> 13
    if q == 1 and f3 in (1, 5):
        return 2, 0, 0, 0, pc + sext(bits(w, (3, 3, 1), (11, 1, 4), (2, 1, 5), (7, 1, 6), (6, 1, 7), (9, 2, 8),
                                          (8, 1, 10), (12, 1, 11)), 12)
    if q == 1 and f3 in (6, 7):
        return 2, 0, 0, 0, pc + sext(bits(w, (3, 2, 1), (10, 2, 3), (2, 1, 5), (5, 2, 6), (12, 1, 8)), 9)
    if q == 2 and f3 == 4 and not w >> 2 & 31 and w >> 7 & 31:
        return 2, 0, 0, 0, "any"
    return 2, int(q != 1 and f3 in (1, 2, 3)), int(q != 1 and f3 >= 5), 0, None


class Frame:
    """What one interrupt, or one pass of the main loop, has executed itself (without interrupts nested in it)."""

    def __init__(self, stop=None, stamp=None):
        self.c = [0] * 10
        self.stop, self.last = stop, None       # the address where it ends; the last instruction
        self.stamp, self.first = stamp, None    # the register read that takes the time; the counts up to and with it


class Chip(emu.Chip):
    """emu.Chip that counts, and that also runs builds with code or the vector table in RAM."""

    def __init__(self, elf, mouse):
        self.hooks, self.code = [], {}
        self.frames, self.loop = [Frame()], None
        self.clear()
        super().__init__(elf, mouse)

    # ---- differences from emu.py for code in RAM ----
    def load(self, elf):
        d = open(elf, "rb").read()
        off, n = struct.unpack_from("<I", d, 28)[0], struct.unpack_from("<H", d, 44)[0]
        for i in range(n):
            ty, po, _, pa, fs, _, flags, _ = struct.unpack_from("<8I", d, off + 32 * i)
            if ty != 1 or not fs:
                continue
            b = bytearray(d[po:po + fs])
            if flags & 1:                       # any segment with code, wherever it is stored
                for a in range(0, len(b) - 3, 2):
                    w = struct.unpack_from("<I", b, a)[0]
                    if w & 0x7F == 0x73 and w >> 12 & 3 and w >> 20 in WCH_CSRS:
                        struct.pack_into("<I", b, a, 0x13 | w & 0xF80)      # li rd, 0
            self.uc.mem_write(pa, bytes(b))

    def word(self, a):
        return int.from_bytes(self.uc.mem_read(a, 2), "little") | int.from_bytes(self.uc.mem_read(a + 2, 2), "little") << 16

    def find_mret(self, a):
        """The first mret from a on. emu.py wants it right behind a 4-byte call; a call from RAM to flash takes 8."""
        for _ in range(4096):
            w = self.word(a)
            if w == MRET:
                return a
            a += 4 if w & 3 == 3 else 2
        raise AssertionError("no mret")

    def boot(self):
        self.stop_at = 1 << 62
        self.run(0, self.find_mret(self.sym["handle_reset"]))
        self.pc_now = self.sym["main"]

    def trig_due(self):
        """The auto-trigger stays off here, so a build may rename its variables."""
        return 1 << 62

    def run(self, pc, until):
        """emu.Chip.run() with find_mret(), and with the frames for counting."""
        uc = self.uc
        while pc != until and self.reset_seen is None:
            if self.t >= self.stop_at and len(self.level_prio) == 1:
                return pc
            uc.emu_start(pc, until)
            pc = uc.reg_read(emu.UC_RISCV_REG_PC)
            while self.ev and self.ev[0][0] <= self.t:
                _, _, fn, a = heapq.heappop(self.ev)
                fn(*a)
                self.idle = 0
            best = self.irq()
            while best and self.reset_seen is None:
                self.idle = 0
                saved = [uc.reg_read(UC_RISCV_REG_X0 + r) for r in range(1, 32)]
                h = self.word(self.sym["vector_table"] + 4 * best[1])
                self.level_prio.append(best[0])
                assert len(self.level_prio) <= 4, "more nesting than the hardware can stack"
                self.t += emu_entry
                self.interrupt(best[1], h, self.find_mret(h))
                self.level_prio.pop()
                for r in [2, 3, 4, 8, 9] + list(range(18, 28)):
                    assert uc.reg_read(UC_RISCV_REG_X0 + r) == saved[r - 1], "handler broke x%d" % r
                for r in range(1, 32):
                    uc.reg_write(UC_RISCV_REG_X0 + r, saved[r - 1])
                self.t += emu_exit
                best = self.irq()
        return pc

    # ---- counting ----
    def clear(self):
        self.isrs, self.passes = [], []         # (kind, frame, microframe); (begin, end, counts)
        self.sofs = 0
        self.seen = [0, 0]                      # peripheral reads and writes the models served
        self.all = [0] * 10
        self.decoded = [0, 0]
        self.pass_begin = None

    def count(self, on):
        """Hooks are slow, so they are only there while something is measured."""
        assert len(self.frames) == 1
        if on and not self.hooks:
            self.clear()
            self.frames = [Frame()]
            self.hooks = [self.uc.hook_add(UC_HOOK_CODE, self.on_code),
                          self.uc.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, self.on_mem)]
        elif not on and self.hooks:
            for h in self.hooks:
                self.uc.hook_del(h)
            self.hooks = []
            a = self.all
            assert self.decoded == [a[RLD] + a[FLD] + a[PRD], a[RST] + a[PWR]], "loads, stores: decoded != seen"
            assert self.seen == [a[PRD], a[PWR]], "peripheral accesses: hook != model"
        self.uc.ctl_flush_tb()                  # blocks translated before do not know the hooks

    def follow(self, f, addr):
        """Checks that addr can follow the last instruction of the frame, and counts a jump."""
        if f.last is None:
            return
        n, _, _, _, target = self.code[f.last]
        if addr != f.last + n:
            assert target == "any" or addr == target, "%#x executed after %#x" % (addr, f.last)
            f.c[TAKEN] += 1
            self.all[TAKEN] += 1

    def on_code(self, uc, addr, size, _):
        f = self.frames[-1]
        if addr == f.stop:                      # the mret is not run; interrupt() counts it
            return
        self.follow(f, addr)
        if len(self.frames) == 1:
            if addr == self.sym["cdc_service"] and self.loop is None:
                self.loop = uc.reg_read(UC_RISCV_REG_X1)            # a pass ends where the loop's last call returns to
            if addr == self.loop:
                if self.pass_begin is not None:
                    self.passes.append((self.pass_begin, self.t, f.c))
                self.pass_begin = self.t
                f = self.frames[0] = Frame()
        i = self.code.get(addr)
        if i is None:
            i = self.code[addr] = decode(self.word(addr), addr)
        assert i[0] == size
        f.last = addr
        where = FLASH if addr < 0x20000000 else RAM
        for c in f.c, self.all:
            c[where] += 1
            c[DIV] += i[3]
        self.decoded[0] += i[1]
        self.decoded[1] += i[2]

    def on_mem(self, uc, access, addr, size, value, _):
        f, wr = self.frames[-1], access == UC_MEM_WRITE
        k = (PWR if wr else PRD) if addr >= 0x40000000 else (RST if wr else RLD) if addr >= 0x20000000 else FLD
        f.c[k] += 1
        self.all[k] += 1
        if f.first is None and addr == f.stamp and not wr:
            f.first = list(f.c)

    def interrupt(self, irq, h, mret):
        if not self.hooks:
            return self.run(h, mret)
        fg, ep = self.hs_fg & self.hs[2], self.hs[0xE0] & 15
        ans, n = self.hs[0x0B] & 15, int.from_bytes(self.hs[0x0C:0x0E], "little")
        f, mf = Frame(mret, {TIM2: TIM2_CNT, USBHS: STK_CNTL}.get(irq)), self.sofs
        f.c[HW] = CYC_IRQ_ENTRY
        self.frames.append(f)
        self.token = False
        self.run(h, mret)
        self.frames.pop()
        self.follow(f, mret)
        f.c[FLASH if mret < 0x20000000 else RAM] += 1
        f.c[TAKEN] += 1
        f.c[HW] += CYC_IRQ_EXIT
        kind = "irq %d" % irq
        if irq == TIM2:
            kind = "edge"
        elif irq == USBHS and fg == 8:
            kind = "sof" if self.token else "sof, no token"
        elif irq == USBHS and fg == 2:
            kind = ("nak" if ep == 2 else "nak other") if ans == 0xA else "other"
            if ep == 2 and ans in (3, 0xB):
                old, new = ([bytes(2)] + [d for _, d in self.completed[-2:]])[-2:]
                kind = "%s %d" % ("move" if old[1] == new[1] else "button", n)
        elif irq == USBHS:
            kind = "flags %#x" % fg
        self.isrs.append((kind, f, mf))

    def sof(self):
        self.sofs += self.sof_on
        super().sof()

    def hs_w(self, uc, off, size, val, base):
        if off == 0x4E0 and val:
            self.token = True
        super().hs_w(uc, off, size, val, base)


emu_entry = emu_exit = 12       # time that passes in the emulation, as in emu.py; not part of the counts


def tally(name, k):
    model = getattr(Chip, name)

    def f(self, *a):
        self.seen[k] += bool(self.hooks)
        return model(self, *a)
    setattr(Chip, name, f)


for _p in "tim", "gpio", "dma", "rcc", "hs", "fs", "pfic", "stk":
    tally(_p + "_r", 0)
    tally(_p + "_w", 1)


class Mouse(emu.Mouse):
    """The composite mouse of emu.py (keyboard on EP1, mouse on EP2), with room for 64-byte reports."""

    def __init__(self):
        super().__init__()
        old = bytes([7, 5, 0x82, 3, 16, 0])
        assert self.cfg.count(old) == 1
        self.cfg = self.cfg.replace(old, bytes([7, 5, 0x82, 3, 64, 0]))


def send(c, dt, btn=0, move=True, n=8):
    """A report dt from now. The motion differs each time, so that a build that skips repeats gains nothing from it."""
    c.moved = getattr(c, "moved", 0) + move
    x, y = (c.moved % 23 + 1, -(c.moved % 7) - 1) if move else (0, 0)
    heapq.heappush(c.mouse.queue, (c.t + int(dt), emu.report(btn, x, y).ljust(n, b"\0")))


def after(c, times):
    """The pass that dealt with each report: the busiest of the one its interrupt fell into and the next."""
    out = []
    for t in times:
        p = [p for p in c.passes if p[1] >= t][:2]
        assert len(p) == 2, "no main loop pass after a report"
        out.append(max((x[2] for x in p), key=instrs))
    return out


def microframes(c):
    s = [[0] * 10 for _ in range(c.sofs + 1)]
    for _, f, mf in c.isrs:
        s[mf] = add(s[mf], f.c)
    return s[1:-1]              # the first and the last are not whole


def measure(elf):
    """-> {path: [counts, ...]}, {kind of interrupt not in the table: how often}"""
    emu.Chip = Chip
    rnd = random.Random(5)
    c = emu.start(elf, Mouse())
    assert b"high speed" in c.pc.text, "the mouse was not found"
    out, isrs = {}, []

    def window(dt):
        c.count(True)
        c.go(dt)
        c.count(False)
        isrs.extend(c.isrs)

    window(300 * MF)
    out["mf idle"] = microframes(c)
    out["loop idle"] = [p[2] for p in c.passes]

    for i in range(303):
        send(c, MF * i)
    c.go(2 * MF)
    window(300 * MF)
    out["mf 8k"] = microframes(c)
    assert sum(k == "move 8" for k, _, _ in c.isrs) >= 299, "not one report per microframe"
    c.go(20 * MF)

    for n, spread in (64, 100), (8, 60):
        t = 0
        for i in range(spread):
            t += rnd.randrange(3 * MF, 5 * MF)
            send(c, t, n=n)
        at = len(c.completed)
        window(t + 5 * MF)
        done = c.completed[at:]
        assert len(done) == spread
        if n == 8:
            out["loop report"] = after(c, [t for t, _ in done])

    press, release, prints = [], [], []
    for i in range(16):                 # hooks only around the edges: the wait for the contact to rest is long
        c.go(60 * emu.MS + rnd.randrange(MF))
        lat = rnd.randrange(2 * MF, 12 * MF)
        text, at = len(c.pc.text), len(c.completed)
        c.at(1000, c.set_pin, 0)
        send(c, 1000 + lat, 1, False)
        window(lat + 5 * MF)
        press += [f.c for k, f, _ in c.isrs if k == "edge"]
        prints += after(c, [t for t, _ in c.completed[at:]])
        c.go(5 * emu.MS)
        assert c.pc.text[text:].count(b"\n") == 1, "a click must print one line"
        c.go(20 * emu.MS + rnd.randrange(MF))
        c.at(1000, c.set_pin, 1)
        send(c, 1000 + lat, 0, False)
        window(lat + 5 * MF)
        release += [f.c for k, f, _ in c.isrs if k == "edge"]
    assert len(press) == len(release) == len(prints) == 16
    out["press"], out["release"], out["loop print"] = press, release, prints

    c.go(100 * emu.MS)
    for i in range(20):                 # button changes in long reports; no edge belongs to them, so nothing is printed
        send(c, 4 * MF * (i + 1), 1 - i % 2, n=64)
    window(85 * MF)
    c.go(100 * emu.MS)
    c.pc.keys.append(b"m")              # timing motion: every report matters
    c.go(100 * emu.MS)
    assert b"timing motion" in c.pc.text, "key m did not switch to motion"
    for i in range(303):
        send(c, MF * i)
    c.go(2 * MF)
    at = len(c.completed)
    c.count(True)                       # not window(): the rows per interrupt are about timing clicks
    c.go(300 * MF)
    c.count(False)
    out["mf 8k all"] = microframes(c)
    out["loop report all"] = after(c, [t for t, _ in c.completed[at:-3]])

    rest = {}
    for k, f, _ in isrs:
        out.setdefault(k, []).append(f.c)
        if f.first:
            out.setdefault("stamp edge" if k == "edge" else "stamp usb", []).append(f.first)
        if k not in ("sof", "nak", "nak other", "move 8", "move 64", "button 8", "button 64", "edge"):
            rest[k] = rest.get(k, 0) + 1
    return out, rest


ROWS = (("sof", "USBHS irq: SOF, polls the mouse"), ("nak", "USBHS irq: mouse NAK, polls next EP"),
        ("nak other", "USBHS irq: other EP NAK"), ("move 8", "USBHS irq: 8-byte report, motion"),
        ("button 8", "USBHS irq: 8-byte report, button"), ("move 64", "USBHS irq: 64-byte report, motion"),
        ("button 64", "USBHS irq: 64-byte report, button"), ("press", "TIM2 irq: press edge"),
        ("release", "TIM2 irq: release edge"), ("stamp usb", "USBHS entry to STK_CNTL read"),
        ("stamp edge", "TIM2 entry to CNT read"), ("mf idle", "all irqs per 125 us, idle"),
        ("mf 8k", "all irqs per 125 us, 8000 reports/s"), ("mf 8k all", "  the same while timing motion"),
        ("loop idle", "main loop pass: idle"), ("loop report", "main loop pass: motion report"),
        ("loop report all", "  the same while timing motion"), ("loop print", "main loop pass: prints a click"))


def span(v):
    return "%5d %7.1f %5d" % (min(v), sum(v) / len(v), max(v))


def main():
    elves = sys.argv[1:]
    if not elves:
        sys.exit(__doc__)
    with multiprocessing.Pool(min(len(elves), os.cpu_count() or 1)) as pool:
        res = pool.map(measure, elves, chunksize=1)
    for k, e in enumerate(elves):
        print("%s = %s" % (chr(65 + k), e))
    print("\n%-43s %4s %19s  %6s %6s  %5s %5s %5s  %5s %5s %6s  %19s %6s" % (
        "", "", "instructions", "in", "in", "RAM", "RAM", "flash", "perip", "perip", "taken", "~cycles (estimate)", "vs A"))
    print("%-41s %6s %5s %7s %5s  %6s %6s  %5s %5s %5s  %5s %5s %6s  %5s %7s %5s" % (
        "path", "runs", "min", "mean", "max", "flash", "RAM", "load", "store", "load", "read", "write", "jumps", "min", "mean",
        "max"))
    for key, title in ROWS:
        base = None
        for k, (out, _) in enumerate(res):
            head = "%-39s %s" % (title if k == 0 else "", chr(65 + k))
            v = out.get(key)
            if not v:
                print(head + "      - never happened")
                continue
            m = [sum(x) / len(v) for x in zip(*v)]
            cyc = [cycles(x) for x in v]
            mean = sum(cyc) / len(cyc)
            base = mean if k == 0 else base
            print("%s %6d %s  %6.1f %6.1f  %5.1f %5.1f %5.1f  %5.1f %5.1f %6.1f  %s %6s" % (
                head, len(v), span([instrs(x) for x in v]), m[FLASH], m[RAM], m[RLD], m[RST], m[FLD], m[PRD], m[PWR],
                m[TAKEN], span(cyc), "%+.0f%%" % (100 * mean / base - 100) if k and base else ""))
    print("\nColumns without min/max are means. Interrupts include call and mret; cycles also %d + %d for entry and exit." % (
        CYC_IRQ_ENTRY, CYC_IRQ_EXIT))
    print("Report interrupts also poll the next endpoint. The rows are for timing clicks except the two that say timing motion.")
    print("Main loop passes exclude the interrupts in them. Cycle costs are assumptions, see the top of bench.py.")
    for k, (_, rest) in enumerate(res):
        if rest:
            print("%s, interrupts not listed above: %s" % (chr(65 + k), ", ".join("%s x%d" % x for x in sorted(rest.items()))))


if __name__ == "__main__":
    main()
