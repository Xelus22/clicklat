#!/usr/bin/env python3
"""Prints the results a SELFTEST=1 build left in RAM. Usage: selftest.py dump.bin [dump.bin ...], each a copy of g_self."""
import struct
import sys

PHASES = "no USB", "NAK", "motion", "buttons", "all reports", "edges"
KINDS = "SOF irq", "answer irq", "edge irq", "edge to handler"
for name in sys.argv[1:]:
    w = struct.unpack("<103I", open(name, "rb").read()[:412])
    print(name, "" if w[0] == 0x600D600D else "NOT FINISHED")
    for p, ph in enumerate(PHASES):
        out = ["loop %6.1f cycles" % ((230.4e6 if p == 5 else 28.8e6) / w[1 + p] if w[1 + p] else 0)]
        for k, kind in enumerate(KINDS):
            n, s, lo, hi = w[7 + 4 * (4 * p + k):][:4]
            if n:
                out.append("%s %.1f (%d..%d, n %d)" % (kind, s / n, lo, hi, n))
        print("  %-12s" % ph + " | ".join(out))
