#!/usr/bin/env python3
"""Runs the real clicklat.elf in Unicorn against models of the CH32V307 peripherals, a simulated mouse on USBHS and a
simulated PC on USBFS, and compares every latency the firmware prints with the one that was injected.

The peripheral models follow WCH's headers and examples. This proves the firmware against that reading of the chip, not
against silicon.

Usage: emu.py build/clicklat.elf [scenario...]   scenarios: the t_* functions, without t_; they run in parallel
"""
import heapq
import multiprocessing
import os
import random
import re
import struct
import subprocess
import sys

from unicorn import Uc, UcError, UC_ARCH_RISCV, UC_MODE_RISCV32, UC_HOOK_BLOCK, UC_HOOK_MEM_INVALID
from unicorn.riscv_const import UC_RISCV_REG_PC, UC_RISCV_REG_X0

US = 144
MS = 144000
MF = 18000      # a microframe
NM = "/bin/qmk_toolchain/bin/riscv32-unknown-elf-nm"

MOUSE_RPT = bytes([
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05,
    0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x81, 0x03, 0x05, 0x01,
    0x09, 0x30, 0x09, 0x31, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06, 0xC0, 0xC0])
KBD_RPT = bytes([
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
    0x95, 0x08, 0x81, 0x02, 0xC0])
VENDOR_RPT = bytes([
    0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x11, 0x75, 0x08, 0x95, 0x13, 0x09, 0x01, 0x81, 0x00, 0xC0])
WCH_CSRS = {*range(0x800, 0x810), *range(0xBC0, 0xBD0)}     # unknown to Unicorn
MRET = 0x30200073
HUNG = -1       # a transaction that never ends


def hid_itf(num, sub, proto, rpt, ep, mps, interval):
    return (bytes([9, 4, num, 0, 1, 3, sub, proto, 0]) +
            bytes([9, 0x21, 0x11, 1, 0, 1, 0x22]) + struct.pack("<H", len(rpt)) +
            bytes([7, 5, 0x80 | ep, 3]) + struct.pack("<H", mps) + bytes([interval]))


class Layout:
    """A mouse report: ID byte if rid, lead bytes of X, n buttons, 2 bytes of Y. With an ID, reports of ID 7 come too."""

    def __init__(self, rid, lead, n):
        self.rid, self.lead, self.n, self.size = rid, lead, n, (n + 7) // 8
        self.desc = bytes([0x05, 0x01, 0x09, 0x02, 0xA1, 0x01])
        if rid:
            self.desc += bytes([0x85, 7, 0x06, 0x00, 0xFF, 0x09, 0x01, 0x75, 8, 0x95, 11, 0x81, 0x02, 0x85, rid])
        if lead:
            self.desc += bytes([0x05, 0x01, 0x09, 0x30, 0x75, 8, 0x95, lead, 0x81, 0x06])
        self.desc += bytes([0x05, 0x09, 0x19, 1, 0x29, n, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, n, 0x81, 0x02])
        if n % 8:
            self.desc += bytes([0x95, 8 - n % 8, 0x81, 0x03])
        self.desc += bytes([0x05, 0x01, 0x09, 0x31, 0x75, 8, 0x95, 2, 0x81, 0x06, 0xC0])

    def report(self, btn, k=0):
        """k: any number, for a movement that differs from the last"""
        k = k % 100 + 1
        return bytes([self.rid] * bool(self.rid) + [k] * self.lead) + btn.to_bytes(self.size, "little") + bytes([k, 0])

    def other(self, btn, k=0):
        """The same bytes under the other ID: they mean nothing."""
        return (b"\x07" + self.report(btn, k)[1:]).ljust(12, b"\0")

    def buttons(self, d):
        """-> the buttons as a number, 0 if the report ends before them, None if it has another ID"""
        at = bool(self.rid) + self.lead
        return None if self.rid and d[:1] != bytes([self.rid]) else int.from_bytes(d[at:at + self.size], "little")


class Mouse:
    """Keyboard interface 0, mouse interface 1 on EP2, like many gaming dongles. ep0 packets of mps0 bytes."""

    def __init__(self, speed=1, mps0=64, interval=1, hid=True, vendor=False, boot_ms=0, layout=None):
        self.speed, self.mps0, self.hid, self.boot_ms = speed, mps0, hid, boot_ms
        self.rpt = layout.desc if layout else MOUSE_RPT
        self.buttons = layout.buttons if layout else lambda d: d[1] & 1
        body = (hid_itf(0, 1, 1, KBD_RPT, 1, 8, interval) + hid_itf(1, 0, 0, self.rpt, 2, 16, interval)) if hid \
            else bytes([9, 4, 0, 0, 0, 9, 0, 0, 0])
        if vendor:
            body += hid_itf(2, 0, 0, VENDOR_RPT, 3, 64, interval)
        self.ep1, self.ep1_taken = [], []       # keyboard interface: due times, (taken at, due)
        self.ep3_polls = []
        self.ep3_hangs = 1      # so many transactions never end, then it stalls
        self.cfg = bytes([9, 2]) + struct.pack("<H", 9 + len(body)) + bytes([3 if vendor else 2, 1, 0, 0xA0, 50]) + body
        self.reset()
        self.queue = []         # reports: (ready time, bytes)
        self.ep2_tog = 0
        self.lose_ack = 0       # repeat this many packets, as if our ACK got lost
        self.last = None
        self.log = []

    def reset(self):
        self.reset_at = None    # set by the next token
        self.addr, self.new_addr, self.data, self.tog, self.configured = 0, None, b"", 1, 0
        self.ep2_tog, self.naks, self.requests = 0, 0, []
        self.ep1_tog = 0

    def setup(self, p):
        t, r, v, i, n = struct.unpack("<BBHHH", p)
        self.requests.append((t, r, v, i, n))
        self.tog, self.data, self.stall, self.naks = 1, b"", False, 2
        if (t, r) == (0x80, 6):
            name = "Emu Mouse 8K"
            d = {(1, 0): struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x200, 0, 0, 0, self.mps0, 0x1234, 0xABCD, 1, 0, 2, 0, 1),
                 (2, 0): self.cfg,
                 (3, 2): bytes([2 + 2 * len(name), 3]) + name.encode("utf-16le")}.get((v >> 8, v & 255))
            self.stall = d is None
            self.data = (d or b"")[:n]
        elif (t, r) == (0x81, 6) and v >> 8 == 0x22:
            self.data = [KBD_RPT, self.rpt, VENDOR_RPT][i][:n]
        elif (t, r) == (0x00, 5):
            self.new_addr = v
        elif (t, r) == (0x00, 9):
            self.configured, self.ep2_tog = v, 0
        elif (t, r) == (0x21, 0x0A):
            self.stall = True               # optional request: the firmware must live with a STALL
        elif (t, r) != (0x21, 0x0B):
            self.stall = True

    def token(self, now, pid, ep, addr, tx):
        """-> (answer pid, data)"""
        if self.reset_at is None:
            self.reset_at = now
        if addr != self.addr or now - self.reset_at < self.boot_ms * MS:
            return 0, b""
        if pid == 0xD:
            self.setup(tx)
            return 2, b""
        if ep == 0:
            if self.naks:
                self.naks -= 1
                return 0xA, b""
            if self.stall:
                return 0xE, b""
            if pid == 0x1:
                return 2, b""
            d, self.data = self.data[:self.mps0], self.data[self.mps0:]
            p = 0xB if self.tog else 0x3
            self.tog ^= 1
            if self.new_addr is not None and not d:
                self.addr, self.new_addr = self.new_addr, None
            return p, d
        if not self.configured:
            return 0, b""
        if ep == 1:                         # the keyboard interface
            if self.ep1 and self.ep1[0] <= now:
                self.ep1_taken.append((now, self.ep1.pop(0)))
                self.ep1_tog ^= 1
                return 0x3 if self.ep1_tog else 0xB, bytes(8)
            return 0xA, b""
        if ep == 3:
            self.ep3_polls.append(now)
            return (HUNG, b"") if len(self.ep3_polls) <= self.ep3_hangs else (0xE, b"")
        if self.last and self.lose_ack:
            self.lose_ack -= 1
            return self.last
        if self.queue and self.queue[0][0] <= now:
            _, d = heapq.heappop(self.queue)
            self.last = (0xB if self.ep2_tog else 0x3, d)
            self.ep2_tog ^= 1
            return self.last
        return 0xA, b""


class Pc:
    """Enumerates the serial port, opens it, reads EP3 and sends keys to EP2."""

    def __init__(self):
        self.text, self.keys, self.opened, self.step = b"", [], False, 0
        self.tog = {2: 0, 3: 0}
        self.replies = {}

    def script(self):
        yield "reset"
        yield (0x80, 6, 0x100, 0, 64)
        yield (0x00, 5, 7, 0, 0)
        yield (0x80, 6, 0x100, 0, 18)
        yield (0x80, 6, 0x200, 0, 9)
        yield (0x80, 6, 0x200, 0, 67)
        for i in range(4):
            yield (0x80, 6, 0x300 + i, 0x409 if i else 0, 255)
        yield (0x80, 6, 0x600, 0, 10)       # qualifier: must stall
        yield (0x00, 9, 1, 0, 0)
        yield (0xA1, 0x21, 0, 0, 7)
        yield (0x21, 0x20, 0, 0, 7)
        yield (0xA1, 0x21, 0, 0, 7)


class Chip:
    def __init__(self, elf, mouse):
        self.t = 0
        self.ev, self.seq = [], 0
        self.mouse, self.pc = mouse, Pc()
        self.regs = {}
        self.pending, self.enabled = set(), set()
        self.level_prio = [0x100]
        self.reset_seen = None
        self.idle = 0
        self.fast = 1
        self.slow = 1           # > 1: the main loop is busy, interrupts are as quick as ever
        self.owed = 0           # rest of a slow block that an event interrupted
        self.sym = {}
        for line in subprocess.check_output([NM, elf], text=True).splitlines():
            a, _, n = line.split()
            self.sym[n] = int(a, 16)
        uc = self.uc = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
        uc.mem_map(0, 0x20000)
        uc.mem_map(0x20000000, 0x8000)
        self.load(elf)
        for base, size, rd, wr in (
                (0x40000000, 0x1000, self.tim_r, self.tim_w), (0x40010000, 0x1000, self.gpio_r, self.gpio_w),
                (0x40020000, 0x1000, self.dma_r, self.dma_w), (0x40021000, 0x1000, self.rcc_r, self.rcc_w), (0x40023000, 0x1000, self.hs_r, self.hs_w),
                (0x50000000, 0x1000, self.fs_r, self.fs_w), (0xE000E000, 0x1000, self.pfic_r, self.pfic_w),
                (0xE000F000, 0x1000, self.stk_r, self.stk_w), (0x1FFFF000, 0x1000, self.uid_r, self.bad_w)):
            uc.mmio_map(base, size, rd, base, wr, base)
        uc.hook_add(UC_HOOK_BLOCK, self.on_block)
        uc.hook_add(UC_HOOK_MEM_INVALID, self.on_invalid)
        # peripherals
        self.pin, self.trig = 1, 1
        self.trig_log = []
        self.cc = {1: 0, 2: 0}
        self.cc_flags = 0
        self.gpio = {}
        self.lamp = None        # level driven onto PB0; None = not wired, the pull resistor decides
        self.odr_b = 0
        self.t3_on, self.t3_t0, self.t3_cnt, self.t3_psc = False, 0, 0, 0
        self.t3_cc, self.t3_flags = {3: 0, 4: 0}, 0
        self.dma = {2: [0, 0, 0, 0], 3: [0, 0, 0, 0]}       # CFGR, CNTR, PADDR, MADDR
        self.dma_len = {2: 0, 3: 0}
        self.cnt_read = False
        self.hs = bytearray(0x100)
        self.hs_fg = self.hs_attach = 0
        self.hs_busy = self.sof_on = False
        self.mf = 0
        self.fs = bytearray(0x100)
        self.fs_fg = 0
        self.fs_wait = None
        self.pc_gen = None
        self.after_sof = []     # from the start of a (micro)frame to the mouse's poll
        self.completed = []     # (time, data) of accepted mouse reports
        self.stk_on = False

    def load(self, elf):
        d = open(elf, "rb").read()
        off, n = struct.unpack_from("<I", d, 28)[0], struct.unpack_from("<H", d, 44)[0]
        for i in range(n):
            ty, po, _, pa, fs, _, flags, _ = struct.unpack_from("<8I", d, off + 32 * i)
            if ty != 1 or not fs:
                continue
            b = bytearray(d[po:po + fs])
            if flags & 1:                       # code, in flash or on its way to RAM
                for a in range(0, len(b) - 3, 2):
                    w = struct.unpack_from("<I", b, a)[0]
                    if w & 0x7F == 0x73 and w >> 12 & 3 and w >> 20 in WCH_CSRS:
                        struct.pack_into("<I", b, a, 0x13 | w & 0xF80)      # li rd, 0
            self.uc.mem_write(pa, bytes(b))

    def word(self, a):
        return int.from_bytes(self.uc.mem_read(a, 2), "little") | int.from_bytes(self.uc.mem_read(a + 2, 2), "little") << 16

    def find_mret(self, a):
        """The first mret from a on: how far it is depends on where the code before it runs and what it calls."""
        for _ in range(4096):
            w = self.word(a)
            if w == MRET:
                return a
            a += 4 if w & 3 == 3 else 2
        raise AssertionError("no mret")

    # ---- scheduling ----
    def at(self, dt, fn, *a):
        self.seq += 1
        heapq.heappush(self.ev, (self.t + max(1, int(dt)), self.seq, fn, a))

    def on_block(self, uc, addr, size, _):
        dt = max(1, size // 3)
        if self.slow > 1 and len(self.level_prio) == 1:
            # a slow block must not jump over events, or they all get the time of its end and lose their order
            end = self.t + (self.owed or dt * self.slow)
            due = self.ev[0][0] if self.ev else end
            dt = max(0, min(end, due) - self.t)
            self.owed = end - self.t - dt
        self.t += dt
        if addr == self.sym["cdc_service"] and len(self.level_prio) == 1:
            self.idle += 1
            if self.idle > 2 and self.ev and self.ev[0][0] > self.t and self.fast:
                self.t = max(self.t, min(self.ev[0][0], self.trig_due()))   # main loop only waits: skip ahead
        if (self.ev and self.ev[0][0] <= self.t) or self.irq():
            uc.emu_stop()

    def trig_due(self):
        """When the main loop will act on the auto-trigger by itself (it polls the clock)."""
        def var(name, size=4):
            return int.from_bytes(self.uc.mem_read(self.sym[name], size), "little")
        down = var("trig_down", 1)
        if not down and not var("trig_en", 1):
            return 1 << 62
        left = (var("trig_t") + (60 * MS if down else var("trig_wait")) - self.t) & 0xFFFFFFFF
        return self.t + left if left < 1 << 31 else 1 << 62

    def on_invalid(self, uc, acc, addr, size, val, _):
        print("invalid access %#x at pc %#x" % (addr, uc.reg_read(UC_RISCV_REG_PC)))
        return False

    def irq(self):
        best = None
        for i in self.pending & self.enabled:
            p = self.regs.get(0xE000E400 + i, 0) & 0xC0
            if p < self.level_prio[-1] and (best is None or p < best[0]):
                best = (p, i)
        return best

    def run(self, pc, until):
        """Runs from pc to until (an address), taking interrupts on the way."""
        uc = self.uc
        while pc != until and self.reset_seen is None:
            if self.t >= self.stop_at and len(self.level_prio) == 1:
                return pc
            uc.emu_start(pc, until)
            pc = uc.reg_read(UC_RISCV_REG_PC)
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
                self.t += 12
                self.run(h, self.find_mret(h))
                self.level_prio.pop()
                callee = [2, 3, 4, 8, 9] + list(range(18, 28))
                for r in callee:
                    assert uc.reg_read(UC_RISCV_REG_X0 + r) == saved[r - 1], "handler broke x%d" % r
                for r in range(1, 32):
                    uc.reg_write(UC_RISCV_REG_X0 + r, saved[r - 1])
                self.t += 12
                best = self.irq()
        return pc

    def boot(self):
        self.stop_at = 1 << 62
        self.run(0, self.find_mret(self.sym["handle_reset"]))
        self.pc_now = self.sym["main"]

    def go(self, dt):
        self.stop_at = self.t + int(dt)
        self.at(dt, lambda: None)
        self.pc_now = self.run(self.pc_now, 0xFFFFFFFE)
        assert self.reset_seen is None, "firmware reset itself: " + str(self.reset_seen)

    # ---- plain registers ----
    def bad_w(self, uc, off, size, val, base):
        raise AssertionError("write to %#x" % (base + off))

    def uid_r(self, uc, off, size, base):
        return {0x7E8: 0x01234567, 0x7EC: 0x89ABCDEF, 0x7F0: 0x0BADF00D}[off]

    def rcc_r(self, uc, off, size, base):
        v = self.regs.get(base + off, 0x83 if off == 0 else 0)
        if off == 0:
            v |= (v & 1) << 1 | (v & 1 << 16) << 1 | (v & 1 << 24) << 1
        if off == 4:
            v = v & ~0xC | (v & 3) << 2
        return v

    def rcc_w(self, uc, off, size, val, base):
        self.regs[base + off] = val

    def pfic_r(self, uc, off, size, base):
        return 0

    def pfic_w(self, uc, off, size, val, base):
        if off == 0x48:
            assert val == 0xBEEF0080
            self.reset_seen = [hex(x) for x in struct.unpack("<3I", uc.mem_read(self.sym["g_fault"], 12))]
            uc.emu_stop()
        elif 0x100 <= off < 0x120:
            self.enabled |= {(off - 0x100) * 8 + b for b in range(32) if val >> b & 1}
        elif 0x180 <= off < 0x1A0:
            self.enabled -= {(off - 0x180) * 8 + b for b in range(32) if val >> b & 1}
        else:
            assert 0x400 <= off < 0x500 and size == 1
            self.regs[base + off] = val

    def stk_r(self, uc, off, size, base):
        assert off == 8 and self.stk_on
        # not between two reads of TIM3's counter: the firmware repeats those until they agree
        self.t += 300 if self.idle == 0 and len(self.level_prio) == 1 and self.fast == 2 and not self.cnt_read else 3
        self.cnt_read = False
        return self.t & 0xFFFFFFFF

    def stk_w(self, uc, off, size, val, base):
        if off == 0:
            self.stk_on = val == 5

    # ---- TIM2 / GPIO ----
    def tim_r(self, uc, off, size, base):
        if off >= 0x400:
            return self.tim3_r(off - 0x400)
        if off == 0x10:
            return self.cc_flags
        if off == 0x24:
            self.t += 4
            return self.t & 0xFFFF
        assert off in (0x34, 0x38), hex(off)
        ch = 1 if off == 0x34 else 2
        self.cc_flags &= ~(1 << ch)
        if not self.cc_flags & 6:
            self.pending.discard(44)
        return self.cc[ch]

    def tim_w(self, uc, off, size, val, base):
        if off >= 0x400:
            return self.tim3_w(off - 0x400, size, val)
        if off == 0x10:
            self.cc_flags &= val
            if not self.cc_flags & 6:
                self.pending.discard(44)
        self.regs[base + off] = val

    def set_pin(self, lvl):
        if lvl == self.pin:
            return
        self.pin = lvl
        ccer = self.regs.get(0x40000020, 0)
        assert self.regs.get(0x40000018) == 0x3231 and self.regs.get(0x40000000) == 1
        for ch in (1, 2):
            falling = ccer >> (4 * ch - 3) & 1
            if ccer >> (4 * ch - 4) & 1 and falling == (lvl == 0):
                if self.cc_flags >> ch & 1:
                    self.cc_flags |= 0x100 << ch
                self.cc[ch] = self.t & 0xFFFF
                self.cc_flags |= 1 << ch
                self.pending.add(44)

    def gpio_r(self, uc, off, size, base):
        if off == 0x808:
            return self.pin
        if off == 0xC08:
            return self.pb0()
        return self.gpio.get(off, 0x44444444)

    def gpio_w(self, uc, off, size, val, base):
        if off >= 0xC00:
            assert self.clock(0x18, 3), "GPIOB has no clock"
            before = self.pb0()
            if off in (0xC10, 0xC14):
                hi, lo = (val & 0xFFFF, val >> 16) if off == 0xC10 else (0, val)
                self.odr_b = self.odr_b & ~lo | hi          # set wins
            self.gpio[off] = val
            self.lamp_edge(before, self.pb0())
            return
        self.gpio[off] = val
        if off in (0x810, 0x814) and val & 2:
            lvl = int(off == 0x810)
            if lvl != self.trig:
                self.trig = lvl
                self.trig_log.append((self.t, lvl))
                self.on_trig(lvl)

    def on_trig(self, lvl):
        pass

    # ---- TIM3 and DMA1: the lamp on PB0 ----
    def clock(self, reg, bit):
        return self.regs.get(0x40021000 + reg, 0) >> bit & 1

    def pb0(self):
        if self.lamp is not None:
            return self.lamp
        return self.odr_b & 1 if self.gpio.get(0xC00, 0x44444444) & 15 == 8 else 0

    def t3_now(self):
        """Counts from the last UG, not in step with SysTick; the prescaler in use is the one loaded by UG."""
        if self.t3_on:
            return self.t3_cnt + (self.t - self.t3_t0) // (self.t3_psc + 1) & 0xFFFF
        return self.t3_cnt

    def tim3_r(self, off):
        if off == 0x24:
            self.t += 4
            self.cnt_read = True
            return self.t3_now()
        if off == 0x10:
            return self.t3_flags
        if off in (0x3C, 0x40):
            return self.t3_take(3 if off == 0x3C else 4)
        return self.regs.get(0x40000400 + off, 0)

    def tim3_w(self, off, size, val):
        assert size == 2 and self.clock(0x1C, 1), "TIM3 has no clock"
        ccer = self.regs.get(0x40000420, 0)
        if off == 0x10:
            self.t3_flags &= val
        elif off == 0x14 and val & 1:
            self.t3_cnt, self.t3_t0, self.t3_psc = 0, self.t, self.regs.get(0x40000428, 0)
        elif off == 0x1C:
            assert not ccer & 0x1100, "CCxS is read-only while the channel is on"
        elif off == 0x00:
            self.t3_cnt, self.t3_t0, self.t3_on = self.t3_now(), self.t, bool(val & 1)
        self.regs[0x40000400 + off] = val

    def t3_take(self, ch):
        self.t3_flags &= ~(1 << ch)
        return self.t3_cc[ch]

    def dma_reg(self, off):
        ch, reg = divmod(off - 8, 20)
        assert ch in (1, 2) and reg % 4 == 0 and reg < 16, "DMA1 offset %#x" % off
        return ch + 1, reg // 4

    def dma_r(self, uc, off, size, base):
        ch, reg = self.dma_reg(off)
        return self.dma[ch][reg]

    def dma_w(self, uc, off, size, val, base):
        ch, reg = self.dma_reg(off)
        assert size == 4 and self.clock(0x14, 0), "DMA1 has no clock"
        assert reg == 0 or not self.dma[ch][0] & 1, "DMA registers are read-only while the channel is on"
        self.dma[ch][reg] = val
        if reg == 1:
            self.dma_len[ch] = val

    def dma_request(self, ch):
        """One transfer from a peripheral to memory."""
        cfgr, left, src, dst = self.dma[ch]
        if not cfgr & 1 or not left:
            return
        assert cfgr & ~0x3000 == 0x05A1, "DMA: circular, 16 bit on both sides, only memory counts up"
        n = self.dma_len[ch]
        assert n == 64 and dst % 2 == 0 and 0x20000000 <= dst <= 0x20008000 - 2 * n
        assert src in (0x4000043C, 0x40000440), "DMA source %#x" % src
        val = self.t3_take(3 if src == 0x4000043C else 4)
        self.uc.mem_write(dst + 2 * (n - left), struct.pack("<H", val))
        self.dma[ch][1] = left - 1 or n         # circular: reloads at once

    def set_lamp(self, lvl):
        before, self.lamp = self.pb0(), lvl
        self.lamp_edge(before, self.pb0())

    def lamp_edge(self, before, lvl):
        if lvl == before or not self.t3_on:
            return
        reg = lambda off: self.regs.get(0x40000400 + off, 0)
        ccer = reg(0x20)
        if not ccer:
            return
        assert reg(0x1C) == 0x3231 and ccer in (0x3100, 0x1300) and reg(0x00) == 1, "TIM3 capture setup"
        assert self.t3_psc == 143 and reg(0x2C) == 0xFFFF and reg(0x0C) == 0x1800, "TIM3 time base, DMA requests"
        assert self.gpio[0xC00] & 15 == 8 and self.odr_b & 1 == (ccer == 0x1300), "PB0 pulled towards dark"
        assert self.dma[2][2:3] + self.dma[3][2:3] == [0x4000043C, 0x40000440], "DMA channel 2 = CH3, 3 = CH4"
        assert abs(self.dma[2][3] - self.dma[3][3]) >= 128, "DMA buffers overlap"
        for ch in (3, 4):
            falling = ccer >> (4 * ch - 3) & 1
            if ccer >> (4 * ch - 4) & 1 and falling == (lvl == 0):
                if self.t3_flags >> ch & 1:
                    self.t3_flags |= 0x100 << ch
                self.t3_cc[ch] = self.t3_now()
                self.t3_flags |= 1 << ch
                if reg(0x0C) >> (8 + ch) & 1:
                    self.dma_request(ch - 1)    # manual, table 11-2

    # ---- USBHS, host ----
    def attach(self, on=1):
        self.hs_attach = on
        if on:
            self.mouse.reset()
        self.hs_fg |= 1
        self.hs_irq()

    def hs_irq(self):
        if self.hs_fg & self.hs[2]:
            self.pending.add(85)
        else:
            self.pending.discard(85)

    def sof(self):
        if not self.sof_on:
            return
        step = 1 if self.mouse.speed == 1 else 8
        self.mf = (self.mf + step) & 0x3FFF
        self.sof_t = self.t
        self.hs_fg |= 8
        self.hs_irq()
        self.next_sof = self.t + 18000 * step
        self.at(18000 * step, self.sof)

    def hs_r(self, uc, off, size, base):
        off -= 0x400
        if off == 0x04:
            return self.mf >> 3 | (self.mf & 7) << 13
        if off == 0x08:
            return self.mouse.speed
        if off == 0x09:
            pres = self.sof_on and self.next_sof - self.t < 2 * US
            return self.hs_attach << 1 | (0 if self.hs_busy else 0x20) | (0x80 if pres else 0)
        if off == 0x0A:
            return self.hs_fg
        return int.from_bytes(self.hs[off:off + size], "little")

    def hs_w(self, uc, off, size, val, base):
        off -= 0x400
        if off == 0x0A:
            self.hs_fg &= ~val
            self.hs_irq()
            return
        self.hs[off:off + size] = val.to_bytes(size, "little")
        if off == 0x01:
            if val & 1:
                self.mouse.reset()
                assert not val & 0x80
            if val & 0x80 and not self.sof_on:
                self.sof_on = True
                self.next_sof = self.t + 18000
                self.at(18000, self.sof)
            elif not val & 0x80:
                self.sof_on = False
        elif off == 0x02:
            self.hs_irq()
        elif off == 0xE0 and val:
            assert self.sof_on and not self.hs_busy, "token without SOF or while busy"
            assert not self.hs_fg & 2, "token while the transfer flag is still set"
            assert self.hs[0] == 0xA9 and self.hs[0x10] == 0x08 and self.hs[0x12] == 0x04
            self.hs_busy = True
            pid, ep = val >> 4, val & 15
            if ep == 2:
                self.after_sof.append(self.t - self.sof_t)
            tx = bytes(uc.mem_read(int.from_bytes(self.hs[0x64:0x68], "little"), 8)) if pid == 0xD else b""
            if pid == 0xD:
                assert self.hs[0xE4] == 8 and self.hs[0xE6] == 0
            ans, d = self.mouse.token(self.t, pid, ep, self.hs[3], tx) if self.hs_attach else (0, b"")
            if ans == HUNG:
                return
            us = (1.0 + len(d) * 0.02 if self.mouse.speed == 1 else 12 + len(d) * 0.7) if ans else 3
            self.at(us * US, self.hs_done, ans, d, ep)
        elif off == 0xE0:
            self.hs_busy = False            # the firmware gave up on it

    def hs_done(self, ans, d, ep):
        self.hs_busy = False
        ok = ans in (3, 0xB) and (ans == 0xB) == bool(self.hs[0xE3] & 8)
        self.hs[0x0B] = ans | (0x40 if ok else 0)
        self.hs[0x0C:0x0E] = struct.pack("<H", len(d))
        maxlen = struct.unpack_from("<H", self.hs, 0xA0)[0]
        assert len(d) <= maxlen, "%d bytes into a %d byte buffer" % (len(d), maxlen)
        if ans in (3, 0xB) and d:
            self.uc.mem_write(int.from_bytes(self.hs[0x24:0x28], "little"), d)
        if ok and ep == 2:
            self.completed.append((self.t, d))
        self.hs_fg |= 2
        self.hs_irq()

    # ---- USBFS, device ----
    def fs_r(self, uc, off, size, base):
        if off == 6:
            return self.fs_fg | 0x28	# SIE free and frame timer: also set on the real chip
        return int.from_bytes(self.fs[off:off + size], "little")

    def fs_w(self, uc, off, size, val, base):
        if off == 6:
            self.fs_fg &= ~val
            if not self.fs_fg:
                self.pending.discard(83)
            return
        self.fs[off:off + size] = val.to_bytes(size, "little")
        if off == 1 and val == 0x81:
            assert self.fs[0] == 0x29 and self.fs[2] == 7
            self.pc_gen = self.pc.script()
            self.at(1 * MS, self.pc_next)

    def fs_token(self, tok, ep, data=b"", tog=0):
        """One transaction from the PC. -> False if the device NAKs, else delivers it; IN returns the data."""
        c = self.fs[0x32 + 4 * ep] if tok == 0x20 else self.fs[0x33 + 4 * ep]
        dma = int.from_bytes(self.fs[0x10 + 4 * ep:0x14 + 4 * ep], "little")
        if self.fs_fg:
            return None
        if tok != 0x30:
            if c & 3 == 2:
                return None
            if c & 3 == 3:
                return "stall"
        st, out = tok | ep, True
        if tok == 0x20:
            n = struct.unpack_from("<H", self.fs, 0x30 + 4 * ep)[0]
            assert bool(c & 4) == bool(tog), "EP%d IN toggle" % ep
            out = bytes(self.uc.mem_read(dma, n))
        else:
            if tok == 0x30 or bool(c & 4) == bool(tog):
                st |= 0x40
                self.uc.mem_write(dma, data or b"")
            self.fs[8:10] = struct.pack("<H", len(data))
        if tok == 0x30:		# read back on a real CH32V307: junk in the endpoint bits, no toggle bit, length not updated
            st = 0xBB
            self.fs[8:10] = struct.pack("<H", 239)
        self.fs[7] = st
        self.fs_fg |= 2
        self.pending.add(83)
        return out

    def retry(self, k, *a):
        r = self.fs_token(*a)
        if r is None:
            self.at(20 * US, self.retry, k, *a)
        else:
            self.at(20 * US, k, r)

    def pc_next(self, _=None):
        step = next(self.pc_gen, None)
        if step is None:
            self.at(100 * US, self.pc_poll)
        elif step == "reset":
            self.fs_fg |= 1
            self.pending.add(83)
            self.at(1 * MS, self.pc_next)
        else:
            self.pc_control(step, self.pc_next)

    def pc_control(self, req, done, out=bytes([0, 0x84, 3, 0, 0, 0, 8])):
        n, got = req[4], []

        def data_in(r, tog):
            if r == "stall":
                self.pc.replies.setdefault(req[:3], []).append("stall")
                return done()
            got.append(r)
            if len(r) == 64 and sum(map(len, got)) < n:
                return self.retry(lambda x: data_in(x, tog ^ 1), 0x20, 0, b"", tog ^ 1)
            self.pc.replies.setdefault(req[:3], []).append(b"".join(got))
            self.retry(done, 0x00, 0, b"", 1)

        def after_setup(_):
            if req[0] & 0x80:
                self.retry(lambda x: data_in(x, 1), 0x20, 0, b"", 1)
            elif n:
                self.retry(lambda x: self.retry(done, 0x20, 0, b"", 1), 0x00, 0, out, 1)
            else:
                self.retry(done, 0x20, 0, b"", 1)
        self.retry(after_setup, 0x30, 0, struct.pack("<BBHHH", *req), 0)

    def open_port(self):
        self.pc.opened = True
        self.pc.want_dtr = True

    def pc_poll(self, _=None):
        pc = self.pc
        if getattr(pc, "want_dtr", False):
            pc.want_dtr = False
            return self.pc_control((0x21, 0x22, 3, 0, 0), self.pc_poll)
        if pc.opened:
            if pc.keys:
                k = pc.keys[0]
                if self.fs_token(0x00, 2, k, pc.tog[2]):
                    pc.keys.pop(0)
                    pc.tog[2] ^= 1
                return self.at(200 * US, self.pc_poll)
            r = self.fs_token(0x20, 3, b"", pc.tog[3])
            if r is not None:
                assert 0 < len(r) < 64
                pc.tog[3] ^= 1
                pc.text += r
        self.at(200 * US, self.pc_poll)


def samples(text):
    """The sample lines as numbers; an empty hidden time is None."""
    out = []
    for ln in text.decode().split("\r\n"):
        if ln[:1].isdigit():
            f = ln.split(",")
            assert len(f) == 7, "sample line " + ln
            out.append(list(map(float, f[:6])) + [float(f[6]) if f[6] else None])
    return out


OUT, FAILS = [], []


def check(ok, what):
    OUT.append("  %-4s %s" % ("ok" if ok else "FAIL", what))
    if not ok:
        FAILS.append(what)
    return ok


def start(elf, mouse, dtr=True):
    c = Chip(elf, mouse)
    c.fast = 2
    c.boot()
    c.attach()
    if dtr:
        c.open_port()
    c.go(400 * MS)
    c.fast = 1
    return c


def report(btn, x=0, y=0):
    return struct.pack("<BBhh", 1, btn, x, y)


def click(c, dt, lat_us, bounce=(), hold_ms=30, truth=None):
    """Schedules a press dt ticks from now; the mouse has the report ready lat_us later."""
    def press():
        truth.append(c.t)
        c.set_pin(0)
        heapq.heappush(c.mouse.queue, (c.t + int(lat_us * US), report(1)))
        for k, b in enumerate(bounce):
            c.at(b, c.set_pin, (k + 1) & 1)
        c.at(hold_ms * MS, release)

    def release():
        c.set_pin(1)
        for k, b in enumerate(bounce):
            c.at(b, c.set_pin, k & 1)
        heapq.heappush(c.mouse.queue, (c.t + int(lat_us * US), report(0)))
    truth = truth if truth is not None else []
    c.at(dt, press)
    return truth


def pressed(c, since=0):
    out, prev = [], 0
    for t, d in c.completed:
        b = c.mouse.buttons(d)
        if b is None:
            continue
        if b and not prev and t >= since:
            out.append(t)
        prev = b
    return out


def compare(c, truth, what, tol=0.3):
    got, rep = samples(c.pc.text), pressed(c)
    want = [(r - e) / US for e, r in zip(truth, rep)]
    err = [g[1] - w for g, w in zip(got, want)]
    check(len(got) == len(truth) == len(rep) and max(map(abs, err), default=9) <= tol,
          "%s: %d clicks, %d printed, error %.2f..%.2f us" % (what, len(truth), len(got), min(err, default=9),
                                                               max(err, default=9)))
    return got, want


def moving(c, layout, n, holds, step=1, still=False, other=None):
    """n reports from a moving mouse, one each step microframes. holds: (first report, end, buttons); they may overlap.
    PA0 follows each hold, 700 us ahead, unless it has a 4th item. still: only reports with a change, and that only in the buttons.
    other(i, buttons): the buttons a report with another ID seems to have, half a step before each. -> presses"""
    truth, last, t0 = [], 0, c.t + MS
    for i in range(n):
        b = 0
        for h in holds:
            b |= h[2] if h[0] <= i < h[1] else 0
        t = t0 + i * step * MF
        if other:
            heapq.heappush(c.mouse.queue, (t - step * MF // 2, layout.other(other(i, b), i)))
        if b != last or not still:
            heapq.heappush(c.mouse.queue, (t, layout.report(b, 0 if still else i)))
        last = b
    for h in holds:
        if len(h) == 3:
            c.at(t0 + h[0] * step * MF - c.t - 700 * US, lambda: (truth.append(c.t), c.set_pin(0)))
            c.at(t0 + h[1] * step * MF - c.t - 700 * US, c.set_pin, 1)
    return truth


def fresh(c):
    c.completed, c.pc.text = [], b""


def status(c, what, **want):
    """Presses 's' and compares the counters. None: anything above 0."""
    c.pc.text = b""
    c.pc.keys.append(b"s")
    c.go(20 * MS)
    m = re.search(r"# n (?P<n>\d+),.* without report (?P<missed>\d+), reports without \w+ (?P<orphan>\d+)\r\n# usb: reports "
                  r"(?P<reports>\d+),.* errors (?P<errors>\d+), repeats (?P<repeats>\d+), overruns (?P<overruns>\d+)\r",
                  c.pc.text.decode())
    got = {k: int(m[k]) for k in want} if m else {}
    check(m and all(got[k] == v if v is not None else got[k] > 0 for k, v in want.items()),
          "%s: %s" % (what, ", ".join("%s %d" % x for x in got.items()) or "no status lines"))


def layouts(elf, *which, speed=1):
    """Each click is another button; first the mouse moves all the time, then not at all."""
    for what, a in which:
        lay = Layout(*a)
        c = start(elf, Mouse(layout=lay, speed=speed))
        step = (2 if lay.rid else 1) * (1 if speed == 1 else 8)
        ms = 8 / step                           # reports per ms
        holds = [(int((10 + 40 * i) * ms), int((30 + 40 * i) * ms), 1 << b) for i, b in enumerate((0, lay.n - 1, lay.n // 2))]
        # what the other ID shows is what the mouse says next: taken for the mouse's, it hides the change
        runs = []
        for still in False, True:
            runs.append(moving(c, lay, int(130 * ms), holds, step, still, (lambda i, b: b) if lay.rid else None))
            c.go(140 * MS)
        compare(c, sum(runs, []), what)
        status(c, what, n=6, missed=0, orphan=0, reports=len(c.completed), errors=0, overruns=0)


def t_layouts_id(elf, rnd):
    """buttons behind a report ID, other IDs in between"""
    layouts(elf, ("byte 1", (3, 0, 5)), ("16 buttons", (3, 0, 16)), ("second word", (3, 4, 8)),
            ("two words", (3, 2, 16)))


def t_layouts(elf, rnd):
    """reports without an ID, buttons in other places"""
    layouts(elf, ("byte 0", (0, 0, 5)), ("16 buttons", (0, 0, 16)), ("second word", (0, 5, 8)), ("third word", (0, 8, 16)),
            ("two words", (0, 3, 16)))


def t_fullspeed(elf, rnd):
    """full-speed mouse that moves"""
    layouts(elf, ("byte 0", (0, 0, 8)), ("second word", (3, 4, 8)), ("two words", (0, 3, 16)), speed=0)


def t_short(elf, rnd):
    """reports that end before the last button"""
    for what, a in ("byte 0", (0, 0, 16)), ("two words", (3, 2, 16)):
        lay = Layout(*a)
        c = start(elf, Mouse(layout=lay))
        truth = moving(c, lay, 1000, [(80, 240, 0x100), (600, 700, 0x100)])
        for i in range(120, 124):               # between two of the others
            heapq.heappush(c.mouse.queue, (c.t + MS + i * MF + MF // 2, lay.report(0x100)[:-3]))
        c.go(160 * MS)
        s, rep = samples(c.pc.text), pressed(c)
        # the button seems to be up in each of them, and pressed again right after it
        check(len(rep) == 6 and len(s) == 2 and abs(s[0][1] - (rep[0] - truth[0]) / US) < .3 and
              abs(s[1][1] - (rep[5] - truth[1]) / US) < .3, "%s: both clicks right, %d presses in the reports" % (what, len(rep)))
        status(c, what, n=2, missed=0, orphan=4, reports=len(c.completed), overruns=0)


def t_second(elf, rnd):
    """a second button while one is held; press and release in consecutive reports"""
    lay = Layout(3, 0, 5)
    for still in False, True:
        what = "still" if still else "moving"
        c = start(elf, Mouse(layout=lay))
        truth = moving(c, lay, 1500, [(80, 400, 1), (160, 240, 2, "no pin"), (320, 480, 4, "no pin"), (800, 960, 2),
                                      (1200, 1300, 1)], still=still)
        c.go(200 * MS)
        compare(c, truth, what + ", second button held")
        fresh(c)
        truth = moving(c, lay, 1500, [(i, i + 1, 1 << i % 5) for i in range(80, 1480, 81)], still=still)
        c.go(200 * MS)
        compare(c, truth, what + ", held for one report")
        status(c, what, n=len(truth) + 3, missed=0, orphan=0, overruns=0)


def t_overflow(elf, rnd):
    """main loop stalled for longer than the queue lasts"""
    lay = Layout(3, 0, 5)
    c = start(elf, Mouse(layout=lay))
    taken = 0

    def stall(holds):
        nonlocal taken
        fresh(c)
        truth = moving(c, lay, 800, holds)
        c.go(5 * MS)
        c.slow = 20000
        c.go(60 * MS)
        c.slow = 1
        c.go(60 * MS)
        taken += len(c.completed)
        return truth
    truth = stall([(100, 400, 1)])
    compare(c, truth, "only movement piles up")
    status(c, "only movement", n=1, reports=taken, overruns=0)
    stall([(200, 400, 1)] + [(i, i + 1, 4, "no pin") for i in range(60, 480, 2)])
    status(c, "another button chatters", reports=taken, overruns=None)
    c.go(600 * MS)
    fresh(c)
    truth = moving(c, lay, 1500, [(i, i + 160, 1) for i in range(80, 1300, 400)])
    c.go(200 * MS)
    compare(c, truth, "afterwards")


def t_modes(elf, rnd):
    """to timing motion and back while a button is held"""
    lay = Layout(3, 0, 5)
    c = start(elf, Mouse(layout=lay))
    for still in False, True:
        for what, a, b in ("held all the time", 10, 100), ("released in between", 10, 50), ("pressed in between", 50, 110):
            what += ", still" if still else ", moving"
            truth = moving(c, lay, 1500, [(a * 8, b * 8, 1), (1200, 1360, 1)], still=still)
            c.at(30 * MS, c.pc.keys.append, b"m")
            c.at(80 * MS, c.pc.keys.append, b"m")
            c.go(130 * MS)
            check(c.pc.text.count(b"timing motion") == 1 == c.pc.text.split(b"timing motion")[-1].count(b"timing clicks"),
                  what + ": there and back")
            fresh(c)
            c.go(70 * MS)
            compare(c, truth[1:], what)
            fresh(c)


def t_modes_id(elf, rnd):
    """a button held while other IDs come and every report is wanted for a while"""
    lay = Layout(3, 0, 5)
    for what, keys in ("dump", (b"d",)), ("motion and back", (b"m", b"m")):
        c = start(elf, Mouse(layout=lay))
        truth = moving(c, lay, 1500, [(80, 800, 1), (1200, 1360, 1)], still=True, other=lambda i, b: 0)
        for i, k in enumerate(keys):
            c.at((30 + 50 * i) * MS, c.pc.keys.append, k)
        c.go(130 * MS)
        fresh(c)
        c.go(70 * MS)
        compare(c, truth[1:], what + ": the click after it")


def t_dump(elf, rnd):
    """'d' prints raw reports"""
    lay = Layout(3, 0, 5)
    c = start(elf, Mouse(layout=lay))
    for what, n, step, holds in (("moving", 200, 1, []), ("with a click", 200, 1, [(14, 100, 1)]), ("1 kHz", 40, 8, [])):
        fresh(c)
        c.pc.keys.append(b"d")
        c.go(MS)
        truth = moving(c, lay, n, holds, step, other=lambda i, b: b)
        c.go(60 * MS)
        got = [bytes.fromhex(x) for x in re.findall(r"# report ([^\r]*)\r\n", c.pc.text.decode())]
        check(got == [d for _, d in c.completed[:16]], "%s: %d lines, the first 16 of %d reports" % (what, len(got), len(c.completed)))
        if holds:
            compare(c, truth, what)


def t_enumerate(elf, rnd):
    """enumeration, both ports"""
    c = start(elf, Mouse())
    txt = c.pc.text.decode()
    check('device 1234:ABCD "Emu Mouse 8K", high speed, interface 1, polled every 125 us, 5 buttons, report ID 1' in txt,
          "finds the mouse behind a keyboard interface")
    check(not [r for r in c.mouse.requests if r[0] & 0x60], "no SET_IDLE or SET_PROTOCOL, which upset some receivers")
    prio = [c.regs.get(0xE000E400 + i, 0) >> 6 for i in (44, 85, 83)]
    check(prio == sorted(set(prio)), "click input preempts mouse USB, which preempts PC USB")
    r = c.pc.replies
    cfg = r[(0x80, 6, 0x200)][-1]
    walk, p = 0, 0
    while p < len(cfg):
        p += cfg[p]
        walk += 1
    check(len(cfg) == 67 == cfg[2] and p == 67 and walk == 10, "PC side: configuration descriptor is well formed")
    check(r[(0x80, 6, 0x303)][0][2:].decode("utf-16le") == "0123456789ABCDEF0BADF00D", "PC side: serial = chip ID")
    check(r[(0x80, 6, 0x600)] == ["stall"], "PC side: qualifier request stalls")
    check(r[(0xA1, 0x21, 0)] == [bytes([0, 0xC2, 1, 0, 0, 0, 8]), bytes([0, 0x84, 3, 0, 0, 0, 8])],
          "PC side: line coding is stored")


def t_clean(elf, rnd):
    """high-speed mouse, 8 kHz"""
    c = start(elf, Mouse())
    truth, t = [], 10 * MS
    for i in range(30):
        click(c, t, rnd.uniform(100, 4000), truth=truth)
        t += rnd.randrange(80 * MS, 90 * MS)
    c.go(t + 50 * MS)
    got, want = compare(c, truth, "clean clicks")
    n = len(want)
    if n and got:
        avg = sum(want) / n
        sd = (sum((w - avg) ** 2 for w in want) / n) ** .5
        check(abs(got[-1][2] - avg) < 1 and abs(got[-1][3] - sd) < 1 and abs(got[-1][4] - min(want)) < 1 and
              abs(got[-1][5] - max(want)) < 1, "average, stdev, min, max")
    check(c.hs_attach == 1 and len(c.completed) == 60, "every report was taken exactly once")


def t_bounce(elf, rnd):
    """bouncing contacts"""
    c = start(elf, Mouse())
    truth, t = [], 10 * MS
    for i in range(30):
        n = 2 * rnd.randrange(1, 6)
        b = sorted(rnd.sample(range(12, 90 if i % 2 else 300 * US), n))    # half of them faster than an interrupt
        click(c, t, rnd.uniform(400, 3000), bounce=b, truth=truth)
        t += 90 * MS
    c.go(t)
    compare(c, truth, "press and release bounce")
    c.pc.keys.append(b"s")
    c.go(20 * MS)
    check("clicks without report 0, reports without click 0" in c.pc.text.decode(), "no phantom clicks")


def t_awkward(elf, rnd):
    """moving mouse, lost ACKs, missed click, negative latency"""
    c = start(elf, Mouse())
    truth = []
    for i in range(3000):                       # 8 kHz of motion for 375 ms, button held from 1000 to 1400
        heapq.heappush(c.mouse.queue, (c.t + 18000 * i, report(int(1000 <= i < 1400), 3, -2)))
    c.at(18000 * 1000 - 700 * US, lambda: (truth.append(c.t), c.set_pin(0)))
    c.at(18000 * 1400, c.set_pin, 1)
    c.at(18000 * 500, lambda: setattr(c.mouse, "lose_ack", 3))
    c.go(400 * MS)
    compare(c, truth, "click while moving at 8 kHz")
    c.at(10 * MS, c.set_pin, 0)                 # the mouse never reports this one
    c.at(30 * MS, c.set_pin, 1)
    c.go(600 * MS)
    check("click without a report" in c.pc.text.decode(), "missed click is reported")
    heapq.heappush(c.mouse.queue, (c.t, report(1)))
    c.at(500 * US, c.set_pin, 0)
    c.at(40 * MS, c.set_pin, 1)
    c.go(60 * MS)
    s = samples(c.pc.text)
    check(len(s) == 2 and -510 < s[-1][1] < -370, "report before the edge gives %s us" % (s[-1][1] if s else None))
    c.pc.keys.append(b"s")
    c.go(20 * MS)
    txt = c.pc.text.decode()
    check("repeats 3" in txt and "errors 0" in txt and "overruns 0" in txt, "repeated packets are recognised")


def t_receiver(elf, rnd):
    """receiver with keepalive reports on a second endpoint and a broken third one"""
    c = start(elf, Mouse(vendor=True))
    m = c.mouse
    m.ep1 = [c.t + 3 * MS * i for i in range(300)]
    c.after_sof.clear()
    truth, t = [], 10 * MS
    for i in range(10):
        click(c, t, rnd.uniform(100, 4000), truth=truth)
        t += rnd.randrange(80 * MS, 90 * MS)
    c.go(1000 * MS)
    compare(c, truth, "clicks")
    late = max((a - b for a, b in m.ep1_taken), default=0) / US
    check(len(m.ep1_taken) == 300 and late < 130, "all 300 keepalives taken, at most %.0f us late" % late)
    check(len(m.ep3_polls) == 2, "a hung transaction is abandoned, a stalled endpoint left alone")
    after = [t / US for t in c.after_sof] or [9]
    # anything polled before the mouse would add 1 us or more
    check(len(after) > 7900 and max(after) < 1.5, "mouse polled in each microframe, %.2f..%.2f us after its start" % (
        min(after), max(after)))
    c.pc.keys.append(b"s")
    c.go(20 * MS)
    check("reports 20, " in c.pc.text.decode() and "errors 0, repeats 0" in c.pc.text.decode(), "counters show the mouse only")


def t_dead(elf, rnd):
    """receiver with an endpoint that never answers"""
    m = Mouse(vendor=True)
    m.ep3_hangs = 1 << 30
    c = start(elf, m)
    c.after_sof.clear()
    c.go(500 * MS)
    check(len(m.ep3_polls) == 3 and len(c.after_sof) > 3990, "given up after %d tries, then %d mouse polls in 500 ms" % (
        len(m.ep3_polls), len(c.after_sof)))


def t_glitch(elf, rnd):
    """unplugged just before polling starts; connect flag while attached; dead endpoint at full speed"""
    for us in 100, 115, 130:
        c = Chip(elf, Mouse())
        c.fast = 2
        c.boot()
        orig = c.mouse.setup

        def setup(p):
            orig(p)
            if p[1] == 6 and p[3] == 0x22 and p[4] == 1:        # the last request of the enumeration
                c.at(us * US, c.attach, 0)
        c.mouse.setup = setup
        c.attach()
        c.open_port()
        c.go(420 * MS)
        check("no device on P6" in c.pc.text.decode().split("Emu Mouse")[-1], "unplug %d us after the last request is noticed" % us)
    c = start(elf, Mouse(speed=0))
    sof = c.sof

    def both():
        c.hs_fg |= 1
        sof()
    c.go(20 * MS)
    c.sof = both
    c.after_sof.clear()
    c.go(50 * MS)
    check(len(c.after_sof) >= 49, "a connect flag costs no poll: %d in 50 ms" % len(c.after_sof))
    m = Mouse(speed=0, vendor=True)
    m.ep3_hangs = 1 << 30
    start(elf, m)
    gaps = [(b - a) / MS for a, b in zip(m.ep3_polls, m.ep3_polls[1:])]
    check(len(gaps) == 2 and max(gaps) < 3.1, "a dead endpoint costs 2 polls each time")


def t_busy(elf, rnd):
    """main loop far behind, presses right after the 5 ms of rest"""
    c = start(elf, Mouse())
    truth, t = [], 10 * MS
    for i in range(20):
        click(c, t, 300, hold_ms=10, truth=truth)
        t += 15 * MS + rnd.randrange(20 * US, 200 * US)
    c.slow = 300
    c.go(t)
    c.slow = 1
    c.go(50 * MS)
    compare(c, truth, "clicks 5 ms apart")


def t_optical(elf, rnd):
    """optical switch: the line pulses while the button is held"""
    c = start(elf, Mouse())
    truth, t = [], 10 * MS
    for i in range(10):
        def press(lat, gaps):
            truth.append(c.t)
            heapq.heappush(c.mouse.queue, (c.t + int(lat * US), report(1)))
            at = 0
            for g in gaps:                      # low for 45 us, then high until the next strobe
                c.at(max(1, at), c.set_pin, 0)
                c.at(at + 45 * US, c.set_pin, 1)
                at += g
            heapq.heappush(c.mouse.queue, (c.t + at + int(lat * US), report(0)))
        gaps = [125 * US] * 80 if i % 2 else [8 * MS] * 5       # every slot, or a slow light-sleep strobe
        lat = 20000 if i in (4, 8) else rnd.uniform(300, 1500)          # still waking up: several strobes before the report
        c.at(t, press, lat, gaps)
        t += 110 * MS
    c.go(t)
    compare(c, truth, "clicks")
    c.pc.keys.append(b"s")
    c.go(20 * MS)
    check("clicks without report 0, reports without click 0" in c.pc.text.decode(), "pulses are not taken for clicks")


def t_motion(elf, rnd):
    """motion latency from the sensor's MOTION pin"""
    c = start(elf, Mouse())
    c.pc.keys += [b"t", b"m"]
    c.go(20 * MS)
    txt = c.pc.text.decode()
    check("timing motion | auto-trigger off" in txt.split("# input")[-1], "'m' selects motion and stops the auto-trigger")
    starts, first = [], []

    def move(lat, gaps):
        """The pin falls when there is motion and rises when the mouse reads the sensor; each read becomes a report."""
        starts.append(c.t)
        at = 0
        for g in gaps:
            c.at(max(1, at), c.set_pin, 0)
            c.at(at + 60 * US, c.set_pin, 1)
            heapq.heappush(c.mouse.queue, (c.t + at + int(lat * US), report(0, 2, -1)))
            at += g
        heapq.heappush(c.mouse.queue, (c.t + at + int(lat * US), report(0)))
    t = 60 * MS
    for i in range(8):
        # fast swipe, then a crawl whose gaps are longer than a click's rest time and shorter than the latency below
        gaps = [125 * US] * 60 + ([rnd.randrange(6 * MS, 30 * MS) for _ in range(4)] if i % 2 else [])
        c.at(t, move, rnd.uniform(400, 3000) if i != 5 else 25000, gaps)
        t += 260 * MS
    # a click while resting is a report without movement
    c.at(t - 80 * MS, lambda: heapq.heappush(c.mouse.queue, (c.t, report(1))))
    c.at(t - 60 * MS, lambda: heapq.heappush(c.mouse.queue, (c.t, report(0))))
    c.go(t)
    for s in starts:
        first.append(next(tm for tm, d in c.completed if tm > s and any(d[2:6])))
    got, want = samples(c.pc.text), [(b - a) / US for a, b in zip(starts, first)]
    err = [g[1] - w for g, w in zip(got, want)]
    check(len(got) == len(starts) and max(map(abs, err)) <= .3, "%d movements, %d printed, error %.2f..%.2f us" % (
        len(starts), len(got), min(err, default=9), max(err, default=9)))
    c.at(60 * MS, c.set_pin, 0)                 # the sensor woke up but nothing was reported
    c.at(61 * MS, c.set_pin, 1)
    c.go(620 * MS)
    c.pc.keys.append(b"s")
    c.go(20 * MS)
    txt = c.pc.text.decode()
    check("# movement without a report within 500 ms" in txt and "movements without report 1, reports without edge 0" in txt,
          "a movement without a report is counted")
    n = len(samples(c.pc.text))
    c.slow = 300                                # reports pile up; the one with the movement is older than the edge
    for i in range(12):
        c.go(80 * MS + rnd.randrange(300 * US))
        heapq.heappush(c.mouse.queue, (c.t, report(0)))
        heapq.heappush(c.mouse.queue, (c.t + 18000, report(0, 1)))
        c.at(18000 + 160 * US, c.set_pin, 0)
        c.at(18000 + 260 * US, c.set_pin, 1)
    c.slow = 1
    c.go(100 * MS)
    check(len(samples(c.pc.text)) == n, "a report from before the edge is never paired with it")


def t_trigger(elf, rnd):
    """commands and auto-trigger"""
    c = start(elf, Mouse())
    c.pc.text = b""
    c.pc.keys += [b"c", b"t"]
    c.on_trig = lambda lvl: (c.at(5, c.set_pin, lvl),
                             heapq.heappush(c.mouse.queue, (c.t + 1000 * US, report(1 - lvl))))
    c.go(2500 * MS)
    s = samples(c.pc.text)
    gaps = [(b[0] - a[0]) / MS for a, b in zip(c.trig_log[::2], c.trig_log[2::2])]
    check(len(s) >= 9 and all(990 < x[1] < 1200 for x in s), "auto-trigger clicks by itself: %d samples" % len(s))
    check(min(gaps) > 190 and max(gaps) < 260 and len({round(g * 1000 % 125) for g in gaps}) > 5,
          "period %.0f..%.0f ms, not locked to USB frames" % (min(gaps), max(gaps)))
    c.pc.keys.append(b"t")
    c.go(300 * MS)
    n = len(c.trig_log)
    c.go(300 * MS)
    check(len(c.trig_log) == n and c.trig == 1, "auto-trigger stops and releases the line")
    c.pc.keys.append(b"t")
    while c.trig:
        c.go(5 * MS)
    c.attach(0)
    c.go(1 * MS)
    c.attach(1)
    c.go(5 * MS)
    check(c.trig == 1, "the line is released before a new device is enumerated")


def t_replug(elf, rnd):
    """unplug, replug as a full-speed mouse with 8-byte endpoint 0"""
    c = start(elf, Mouse())
    c.attach(0)
    c.go(50 * MS)
    check("no device on P6" in c.pc.text.decode().split("Emu Mouse")[-1], "unplug is noticed")
    c.mouse = Mouse(speed=0, mps0=8, interval=1)
    c.completed = []
    c.attach(1)
    c.at(30 * MS, c.set_pin, 0)                 # the mouse powers up: its switch line moves
    c.at(60 * MS, c.set_pin, 1)
    c.fast = 2
    c.go(400 * MS)
    c.fast = 1
    check("full speed, interface 1, polled every 1000 us" in c.pc.text.decode(), "enumerates again")
    c.pc.text = b""
    truth, t = [], 10 * MS
    for i in range(10):
        click(c, t, rnd.uniform(100, 4000), truth=truth)
        t += rnd.randrange(80 * MS, 90 * MS)
    c.go(t + 50 * MS)
    compare(c, truth, "clicks at 1 kHz")
    c.pc.keys.append(b"s")
    c.go(20 * MS)
    check("clicks without report 0, " in c.pc.text.decode(), "edges from before it was ready are forgotten")


def t_slowstart(elf, rnd):
    """receiver that needs 350 ms after every reset before it answers"""
    c = start(elf, Mouse(boot_ms=350))
    c.fast = 2
    c.go(800 * MS)
    check('"Emu Mouse 8K", high speed' in c.pc.text.decode(), "it is found")


def t_hub(elf, rnd):
    """a hub instead of a mouse; terminal opened late; earlier crash"""
    c = Chip(elf, Mouse(hid=False))
    c.uc.mem_write(c.sym["g_fault"], struct.pack("<3I", 0xFA017C1C, 5, 0x1234))
    c.fast = 2
    c.boot()
    c.attach()
    c.go(1000 * MS)
    check(c.pc.text == b"", "nothing is sent while the port is closed")
    c.open_port()
    c.go(100 * MS)
    txt = c.pc.text.decode()
    check("not usable: no HID interface (hubs are not supported)" in txt, "buffered text arrives, with the reason")
    check(txt.startswith("# previous run crashed: mcause 00000005, mepc 00001234"), "an earlier crash is reported")


RECV, RECOVER = 14, 50          # us the switch's receiver needs after light on and light off


class Optical:
    """A switch whose lamp drives PB0 and whose receiver drives PA0. The finger presses when it wants; the receiver only
    sees that while the lamp is lit. cut: it needs the light for all of its delay, else it answers even if the lamp went
    dark meanwhile."""

    def __init__(self, c, rnd, active=1, lit=24, period=125, cut=True):
        self.c, self.rnd, self.active, self.cut = c, rnd, active, cut
        self.lit_us, self.period = lit, period
        self.lit = self.pressed = self.on = False
        self.gen = self.tok = 0
        self.presses, self.edges = [], []       # true times, and when PA0 first showed them
        self.lat = None
        self.light(False)

    def light(self, on):
        self.lit = on
        self.c.set_lamp(self.active if on else 1 - self.active)
        self.update()

    def update(self):
        on = self.lit and self.pressed
        if on == self.on:
            return
        self.on = on
        self.tok += 1
        self.c.at((RECV if on else RECOVER) * US, self.answer, on, self.tok)

    def answer(self, on, tok):
        if tok != self.tok and (self.cut or not on):
            return
        self.c.set_pin(0 if on else 1)
        if on and self.lat is not None:         # the mouse firmware sees the press now, not earlier
            self.edges.append(self.c.t)
            heapq.heappush(self.c.mouse.queue, (self.c.t + int(self.lat * US), report(1)))
            self.lat = None
            self.c.at(self.hold, self.release)
            self.seen()

    def seen(self):
        pass

    def pulse(self, lit=None, period=None, delay=1):
        """Starts pulsing, or changes the rhythm; the next pulse comes after the delay."""
        self.lit_us, self.period = lit or self.lit_us, period or self.period
        self.gen += 1
        self.c.at(delay, self.pulse_on, self.gen)

    def pulse_on(self, gen):
        if gen == self.gen:
            self.light(True)
            self.c.at(self.lit_us * US, self.pulse_off, gen)
            self.c.at(self.period * US, self.pulse_on, gen)

    def pulse_off(self, gen):
        self.light(False)

    def steady(self, on):
        self.gen += 1
        self.light(on)

    def click(self, dt, lat):
        def press():
            self.presses.append(self.c.t)
            self.lat, self.pressed = lat, True
            self.hold = self.rnd.randrange(10 * MS, 13 * MS)
            self.update()
        self.c.at(dt, press)

    def release(self):
        self.pressed = False
        self.update()
        heapq.heappush(self.c.mouse.queue, (self.c.t + 400 * US, report(0)))

    def clicks(self, n, lo=24, hi=30):
        """n clicks at random moments, lo..hi ms apart. -> when the last one is over"""
        t = 0
        for i in range(n):
            t += self.rnd.randrange(lo * MS, hi * MS)
            self.click(t, self.rnd.uniform(300, 2000))
        self.c.go(t + 25 * MS)


def lamp_setup(c, keys, state):
    """Presses 'o' some times and drops what was printed before."""
    for _ in range(keys):
        c.pc.keys.append(b"o")
    c.go(20 * MS)
    txt = c.pc.text.decode()
    c.pc.text = b""
    ok = ("# switch lamp PB0: " + state) in txt.split("# input PA0: ")[-1]
    check(ok and txt.rstrip().endswith("n,latency_us,avg_us,stdev_us,min_us,max_us,hidden_us"),
          "'o' x %d: %s, new header" % (keys, state.rstrip(", ")))


def windows(c, sw, what, limit, first=0):
    """Every press must lie in the window printed for it. -> samples, true latencies"""
    s, rep = samples(c.pc.text), pressed(c, sw.presses[0])
    n = len(sw.presses)
    if not check(n == len(sw.edges) == len(rep) == len(s), "%s: %d presses, %d printed" % (what, n, len(s))):
        return [], []
    true = [(r - p) / US for p, r in zip(sw.presses, rep)]
    err = max(abs(x[1] - (r - e) / US) for x, e, r in zip(s, sw.edges, rep))
    check(err <= .3, "%s: latency counted from the PA0 edge, error at most %.2f us" % (what, err))
    known = [(x, t) for x, t in list(zip(s, true))[first:]]
    if check(all(x[6] is not None for x, _ in known), "%s: hidden time known for all %d" % (what, len(known))):
        # two captures in 1 us steps go into it, each off by less than one step; printing rounds
        early = max(t - x[1] - x[6] for x, t in known)
        late = max(x[1] - t for x, t in known)
        width = max(x[6] for x, _ in known)
        check(early <= 2.1 and late <= .1, "%s: press inside the window, %.1f us from its early end at the closest" % (
            what, -early))
        check(width <= limit + 2.1, "%s: window at most %.1f us, allowed %.1f" % (what, width, limit))
    return s, true


def t_hidden(elf, rnd):
    """optical switch with a pulsed lamp: where the press really was"""
    c = start(elf, Mouse())
    sw = Optical(c, rnd)
    sw.pulse()
    c.go(5 * MS)
    lamp_setup(c, 1, "lit = high, ")
    sw.clicks(160)
    s, true = windows(c, sw, "125 us lamp", 125 + 2 * RECV)
    if not s or any(x[6] is None for x in s):
        return
    n = len(s)
    # A press is unseen for "dead" of each period (dark, or too little light left), the rest is seen at once. So
    # edge - press is RECV + U with U uniform in 0..dead with probability dead / period, else 0.
    dead = 125 - 24 + RECV
    low = RECV + dead ** 2 / 250
    sd = (dead ** 3 / 375 - (dead ** 2 / 250) ** 2) ** .5
    tol = 4 * sd / n ** .5                      # wrong once in 16,000 seeds
    bias = abs(low - (101 / 2 + RECV + (24 - RECV) ** 2 / 250))     # half the window is not exactly the mean of that
    mean = lambda v: sum(v) / len(v)
    raw, best, true = mean([x[1] for x in s]), mean([x[1] + x[6] / 2 for x in s]), mean(true)
    check(abs(best - true) <= tol + bias, "mean of latency + hidden/2 is off by %.1f us, allowed %.1f" % (
        best - true, tol + bias))
    check(abs(true - raw - low) <= tol, "raw mean reads %.1f us low, expected %.1f +- %.1f" % (true - raw, low, tol))
    c.pc.text = b""
    c.pc.keys.append(b"s")
    c.go(20 * MS)
    m = re.search(r"# input PA0: [^\r]*\r\n# switch lamp PB0: lit = high, pulse every (\d+\.\d) us \| hidden time avg "
                  r"(\d+\.\d) us over (\d+) clicks\r\n", c.pc.text.decode())
    check(m and abs(float(m[1]) - 125) <= 1 and abs(float(m[2]) - mean([x[6] for x in s])) <= .11 and int(m[3]) == n,
          "status line: " + (m[0].split("\r\n")[1] if m else "missing"))


def t_hidden_low(elf, rnd):
    """optical switch, lit = low, receiver that answers after the lamp went dark"""
    c = start(elf, Mouse())
    sw = Optical(c, rnd, active=0, cut=False)
    sw.pulse()
    c.go(5 * MS)
    lamp_setup(c, 2, "lit = low, ")
    sw.clicks(50)
    windows(c, sw, "lit = low", 125 + 2 * RECV + 24)    # the edge can come 24 us later in the pulse
    c.pc.text = b""
    lamp_setup(c, 1, "not used")
    sw.presses, sw.edges = [], []
    sw.clicks(3)
    s = samples(c.pc.text)
    check(len(s) == 3 and all(x[6] is None for x in s), "not used: hidden time is empty")


def t_hidden_sleep(elf, rnd):
    """optical switch in light sleep: one pulse in 128 ms"""
    c = start(elf, Mouse())
    sw = Optical(c, rnd)
    sleep = lambda: sw.pulse(50, 128000, rnd.randrange(1 * MS, 128 * MS))
    sleep()
    lamp_setup(c, 1, "lit = high, ")
    c.go(300 * MS)
    c.pc.keys.append(b"s")
    c.go(20 * MS)
    check("pulse every 128000." in c.pc.text.decode() or "pulse every 127999." in c.pc.text.decode(), "status line")

    def wake():                                 # the press wakes the mouse; it sleeps again soon after the release
        c.at(60 * US, sw.pulse, 24, 125)
        c.at(20 * MS, sleep)
    sw.seen = wake
    for i in range(14):
        sw.click(rnd.randrange(130 * MS, 260 * MS), rnd.uniform(3000, 9000))
        for _ in range(45):
            c.go(10 * MS)
            if len(sw.edges) > i:
                break
        c.go(21 * MS)
    s, true = windows(c, sw, "light sleep", 128000 + 2 * RECV)
    wide = [x[6] for x in s if x[6]]
    check(wide and max(wide) > 70000, "windows longer than the 65 ms capture wrap: up to %.0f us" % max(wide, default=0))


def t_hidden_steady(elf, rnd):
    """optical switch with a steady lamp, and one that starts late"""
    c = start(elf, Mouse())
    sw = Optical(c, rnd)
    sw.steady(True)
    lamp_setup(c, 1, "lit = high, no pulses")
    sw.clicks(5)
    s = samples(c.pc.text)
    check(len(s) == 5 and all(x[6] == 0 for x in s), "lit since before the start: hidden 0.0")
    sw.steady(False)
    c.go(100 * MS)
    c.pc.text = b""
    sw.steady(True)
    c.go(1 * MS)
    sw.clicks(5)
    s = samples(c.pc.text)
    check(len(s) == 5 and all(x[6] == 0 for x in s), "turned on once: hidden 0.0")
    sw.steady(False)
    c.go(1 * MS)
    lamp_setup(c, 3, "lit = high, no pulses")
    sw.presses, sw.edges = [], []
    sw.click(30 * MS, 700)
    sw.pulse(delay=60 * MS)                     # the very first pulse shows a press of 30 ms ago
    c.go(120 * MS)
    s = samples(c.pc.text)
    check(len(s) == 1 and s[0][6] is None, "dark since the start: first click unknown")
    sw.clicks(5)
    windows(c, sw, "after that", 125 + 2 * RECV, first=1)


def t_hidden_modes(elf, rnd):
    """optical switch: auto-trigger, motion mode, replugged mouse"""
    c = start(elf, Mouse())
    sw = Optical(c, rnd)
    sw.pulse()
    lamp_setup(c, 1, "lit = high, ")
    c.pc.keys.append(b"t")
    c.on_trig = lambda lvl: (c.at(5, c.set_pin, lvl),
                             heapq.heappush(c.mouse.queue, (c.t + 1000 * US, report(1 - lvl))))
    c.go(1300 * MS)
    s = samples(c.pc.text)
    check(len(s) >= 4 and all(x[6] is None for x in s), "auto-trigger: hidden time is empty")
    c.pc.keys.append(b"t")
    c.go(200 * MS)
    c.pc.text = b""
    sw.clicks(3)
    windows(c, sw, "auto-trigger off again", 125 + 2 * RECV)
    c.pc.keys.append(b"m")
    c.go(100 * MS)
    c.pc.text = b""
    c.at(1, c.set_pin, 0)
    c.at(60 * US, c.set_pin, 1)
    heapq.heappush(c.mouse.queue, (c.t + 1000 * US, report(0, 2, 1)))
    c.go(20 * MS)
    s = samples(c.pc.text)
    check(len(s) == 1 and s[0][6] is None, "motion: hidden time is empty")
    c.pc.keys.append(b"m")
    c.go(100 * MS)

    for lit_during_boot in (False, True):       # power off, then on: dark or lit for a while, then pulses
        sw.steady(False)
        c.attach(0)
        c.go(150 * MS)
        c.mouse = Mouse()
        c.completed, c.pc.text = [], b""
        sw.presses, sw.edges = [], []
        c.attach(1)
        if lit_during_boot:
            c.at(20 * MS, sw.steady, True)
            c.at(60 * MS, sw.steady, False)
        c.at(80 * MS, sw.pulse, 24, 125)
        c.fast = 2
        for _ in range(500):
            c.go(1 * MS)
            if b"# device" in c.pc.text:
                break
        c.fast = 1
        c.go(6 * MS)                            # PA0 must have rested
        sw.click(rnd.randrange(125 * US), 500)
        c.go(40 * MS)
        sw.clicks(4)
        windows(c, sw, "replugged", 125 + 2 * RECV)


def t_web(elf, rnd):
    """what the firmware prints, read by the web page"""
    c = start(elf, Mouse())
    t = 10 * MS
    for i in range(12):
        click(c, t, rnd.uniform(300, 2000))
        t += 90 * MS
    c.go(t)
    c.at(10 * MS, c.set_pin, 0)                 # one the mouse does not report
    c.at(40 * MS, c.set_pin, 1)
    c.go(600 * MS)
    for key in b"s", b"t", b"d", b"t", b"m", b"s":
        c.pc.keys.append(key)
        c.go(20 * MS)
    c.attach(0)
    c.go(20 * MS)
    session = os.path.join(os.path.dirname(elf), "session.txt")
    open(session, "wb").write(c.pc.text)
    here = os.path.dirname(os.path.abspath(__file__))
    try:
        p = subprocess.run(["node", os.path.join(here, "web.mjs"), session], capture_output=True, text=True)
    except FileNotFoundError:
        OUT.append("  skip node is not installed")
        return
    check(p.returncode == 0, "page parser: " + (p.stdout.strip() if p.returncode == 0 else p.stderr.strip()[-600:]))


def scenario(job):
    name, elf = job
    fn = globals()[name]
    try:
        fn(elf, random.Random(5))
    except (AssertionError, UcError) as e:
        check(False, "stopped: %r" % e)
    return fn.__doc__, OUT, len(FAILS)


def main():
    names = [n for n in globals() if n.startswith("t_")]
    pick = [n for n in names if n[2:] in sys.argv[2:]] or names
    bad = 0
    with multiprocessing.Pool(min(len(pick), max(1, (os.cpu_count() or 2) - 1)), maxtasksperchild=1) as pool:
        for title, out, fails in pool.imap(scenario, [(n, sys.argv[1]) for n in pick], chunksize=1):
            print("\n".join([title] + out), flush=True)
            bad += fails
    print("emulated: %d failed" % bad)
    return bool(bad)


if __name__ == "__main__":
    sys.exit(main())
