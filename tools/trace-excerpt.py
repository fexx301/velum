#!/usr/bin/env python3
"""Readable excerpt of a traceprinter dump around VELUM's user-event markers.

Usage: trace-excerpt.py <traceprinter output> [events before each marker, default 14] [events after, default 4]
One line per kernel event: time relative to the first VELUM marker (us), CPU, the process running on
that CPU, event class and name, key arguments. VELUM markers (USREVENT) are decoded from their data
words when traceprinter shows no STR.
"""
import re
import struct
import sys

path = sys.argv[1]
before = int(sys.argv[2]) if len(sys.argv) > 2 else 14
after = int(sys.argv[3]) if len(sys.argv) > 3 else 4
cps = None
events = []                     # [cycles, cpu, class, event, text]
cur = None
for line in open(path, errors="replace"):
    m = re.match(r"\s*TRACE_CYCLES_PER_SEC:: (\d+)", line)
    if m:
        cps = int(m.group(1))
        continue
    m = re.match(r"t:0x([0-9a-f]+) CPU:(\d+) (\S+)\s+:(\S+)\s*(.*)", line)
    if m:
        cur = [int(m.group(1), 16), int(m.group(2)), m.group(3), m.group(4), m.group(5).strip()]
        events.append(cur)
    elif cur is not None and line.strip() and not line.strip().startswith("info->") and len(cur[4]) < 200:
        cur[4] += ("  " if line.startswith(" ") else "\\n") + line.strip()  # column-0 lines continue a string like "arm\n"

events.sort(key=lambda e: e[0])  # traceprinter prints per-CPU buffers; one timeline needs time order
names = {}                      # pid -> process name
for e in events:
    if e[3] == "PROCCREATE_NAME":
        p, n = re.search(r"\bpid:(\d+)", e[4]), re.search(r"name:(\S+)", e[4])
        if p and n:
            names[p.group(1)] = n.group(1).rsplit("/", 1)[-1]


def decode(text):
    m = re.search(r'STR:"([^"]*)"', text)
    if m:
        return m.group(1).rstrip()  # drop the len % 4 padding space
    words = [int(w, 16) for w in re.findall(r"d\d+:0x([0-9a-f]+)", text)]
    return struct.pack("<%dI" % len(words), *words).split(b"\0")[0].decode(errors="replace").rstrip()


marks = [e for e in events if e[2] == "USREVENT"]
if not marks or not cps:
    sys.exit("no VELUM markers or no cycle rate in " + path)
t0 = marks[0][0]
us = lambda c: (c - t0) * 1e6 / cps
keep = {j for i, e in enumerate(events) if e[2] == "USREVENT" for j in range(i - before, i + after + 1)}
print("# VELUM kernel-trace excerpt from %s: %d events before and %d after each marker; times in us from the first marker" % (path.rsplit("/", 1)[-1], before, after))
print("# markers:")
for m in marks:
    print("#   %+12.1f  %s" % (us(m[0]), decode(m[4])))
running, last = {}, None
for i, (c, cpu, kind, ev, text) in enumerate(events):
    if ev == "THRUNNING":
        p = re.search(r"\bpid:(\d+)", text)
        if p:
            running[cpu] = names.get(p.group(1), "pid " + p.group(1))
    if i not in keep:
        continue
    if last is not None and i != last + 1:
        print("   ...")
    last = i
    body = ">>> VELUM: " + decode(text) if kind == "USREVENT" else re.sub(r"\s+", " ", text)[:110]
    print("%+12.1f  CPU%d  %-16s %-8s %-20s %s" % (us(c), cpu, running.get(cpu, "?")[:16], kind[:8], ev, body))
