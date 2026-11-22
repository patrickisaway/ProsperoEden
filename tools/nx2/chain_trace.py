#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later
"""Where a frame's time goes, from an EDEN_NX2_CHAIN_TRACE file.

Each frame is followed back from its present: the presenting thread ran since it got its core, it got the core
because a thread woke it, that thread ran since ..., back to the present before. A wake by a host thread (a timer,
a service's reply, the GPU) puts the wait itself on the path. The sum of the pieces is the frame time.

    python3 -I tools/nx2/chain_trace.py <file> [--frame N]     N: print that frame's path piece by piece
"""
import struct
import sys
from bisect import bisect_right
from collections import defaultdict

SWITCH, STATE, PRESENT, RUN, FAULT = 1, 2, 3, 4, 5
WAITS = {0x0B: "sleep", 0x18: "sync objects", 0x1A: "lock", 0x1C: "condvar", 0x21: "IPC", 0x22: "IPC", 0x23: "IPC",
         0x34: "address"}


def load(path):
    data = open(path, "rb").read()
    magic, frequency, count, size = struct.unpack_from("<4Q", data)
    assert magic == 0x4E49414843, "not a chain trace"
    events = [e for e in struct.iter_unpack("<QIIIBBH", data[32:32 + 24 * size]) if e[4] != 0]
    events.sort(key=lambda e: e[0])
    return frequency, events


class Thread:
    def __init__(self):
        self.on = []      # times it got a core
        self.off = []     # (time, still runnable) it left its core
        self.yielded = [] # times it left its core still runnable
        self.wake = []    # (time, waker, wait svc) it became runnable from a wait
        self.wait = []    # times it began to wait
        self.run = []     # (end, jit ticks, cached memory ticks, exit)
        self.fault = []   # (time, ticks in guest memory faults before it)


def last(rows, t, key=lambda row: row):
    i = bisect_right(rows, t, key=key)
    return rows[i - 1] if i else None


def follow(threads, thread, t, stop):
    """Pieces (kind, thread, begin, end) from `t` on `thread` back to `stop`."""
    pieces = []
    first = True
    for _ in range(100000):
        if t <= stop or thread not in threads:
            break
        th = threads[thread]
        # (a tick is 32 ns: a thread may leave one core and get another within it)
        on = last(th.on, t if first else t - 1)
        first = False
        if on is None:
            break
        i = bisect_right(th.off, on, key=lambda o: o[0])
        off = th.off[i] if i < len(th.off) and th.off[i][0] <= t else None
        if off is not None:
            # Off its core since `off` (the present's own request, or a wait that ended by a host thread).
            pieces.append(("off core", thread, off[0], t))
            t = off[0]
        pieces.append(("run", thread, on, t))
        wake = last(th.wake, on, key=lambda w: w[0])
        yielded = last(th.yielded, on)
        if yielded is not None and (wake is None or yielded > wake[0]):
            pieces.append(("ready after a yield", thread, yielded, on))
            t = yielded
            continue
        if wake is None:
            break
        pieces.append(("ready", thread, wake[0], on))
        if wake[1] not in (0, thread):
            thread, t = wake[1], wake[0]
            continue
        began = last(th.wait, wake[0])
        if began is None:
            break
        pieces.append(("wait: " + WAITS.get(wake[2], f"svc {wake[2]:#x}"), thread, began, wake[0]))
        t = began
    return [(kind, who, max(begin, stop), end) for kind, who, begin, end in pieces if end > max(begin, stop)]


def main():
    path = sys.argv[1]
    show = int(sys.argv[sys.argv.index("--frame") + 1]) if "--frame" in sys.argv else None
    frequency, events = load(path)
    ms = lambda ticks: 1e3 * ticks / frequency
    threads = defaultdict(Thread)
    presents = []
    for ticks, a, b, c, kind, core, extra in events:
        if kind == SWITCH:
            if a:
                threads[a].off.append((ticks, bool(extra)))
                if extra:
                    threads[a].yielded.append(ticks)
            if b:
                threads[b].on.append(ticks)
        elif kind == STATE:
            if extra & 2 and extra & 1:
                threads[a].wake.append((ticks, b, c))
            if extra & 4:
                threads[a].wait.append(ticks)
        elif kind == PRESENT:
            presents.append((ticks, a))
        elif kind == RUN:
            threads[a].run.append((ticks, c, b, extra))
        elif kind == FAULT:
            threads[a].fault.append((ticks, c))
    print(f"{len(events)} events over {ms(events[-1][0] - events[0][0]) / 1e3:.2f} s, {len(presents)} presents")
    frames = []  # (length ms, {piece name: ms}, {piece name: count})
    for n in range(1, len(presents)):
        (stop, _), (t, thread) = presents[n - 1], presents[n]
        pieces = follow(threads, thread, t, stop)
        totals = defaultdict(float)
        counts = defaultdict(int)
        if n == show:
            print(f"frame {n}: {ms(t - stop):.2f} ms")
        for kind, who, begin, end in pieces:
            totals["path"] += ms(end - begin)
            if kind == "run":
                # JIT runs that ended inside the piece: the rest of it is the kernel's.
                rows = threads[who].run
                runs = rows[bisect_right(rows, begin, key=lambda r: r[0]):bisect_right(rows, end, key=lambda r: r[0])]
                jit = min(sum(r[1] for r in runs), end - begin)
                cached = min(sum(r[2] for r in runs), jit)
                rows = threads[who].fault
                fault = min(sum(r[1] for r in rows[bisect_right(rows, begin, key=lambda r: r[0]):
                                                    bisect_right(rows, end, key=lambda r: r[0])]), jit - cached)
                for name, ticks in (("game code", jit - cached - fault), ("memory faults", fault),
                                    ("cached memory", cached), ("kernel", end - begin - jit)):
                    totals[f"t{who} {name}"] += ms(ticks)
                    totals["all: " + name] += ms(ticks)
                counts[f"t{who} kernel"] += len(runs)
                counts["all: kernel"] += len(runs)
            else:
                totals["all: " + kind] += ms(end - begin)
                counts["all: " + kind] += 1
                if kind.startswith("wait") or kind == "off core":
                    totals[f"t{who} {kind}"] += ms(end - begin)
                    counts[f"t{who} {kind}"] += 1
            if n == show:
                print(f"  {ms(begin - stop):8.3f} to {ms(end - stop):8.3f}  {ms(end - begin):7.3f} ms  t{who} {kind}")
        frames.append((ms(t - stop), totals, counts))
    if not frames:
        return
    frames.sort(key=lambda f: f[0])
    groups = [("all", frames), ("fastest half", frames[:max(len(frames) // 2, 1)]),
              ("slowest tenth", frames[len(frames) - max(len(frames) // 10, 1):])]
    names = sorted({name for _, totals, _ in frames for name in totals},
                   key=lambda k: (not k.startswith("all"), -sum(f[1].get(k, 0) for f in frames)))
    print(f"{len(frames)} frames; per frame, ms (pieces):")
    print(f"  {'':34}" + "".join(f"{label:>22}" for label, _ in groups))
    print(f"  {'frame':34}" + "".join(f"{sum(f[0] for f in group) / len(group):>14.2f}        " for _, group in groups))
    for name in ["path"] + [n for n in names if n != "path"]:
        cells = [(sum(f[1].get(name, 0) for f in group) / len(group), sum(f[2].get(name, 0) for f in group) / len(group))
                 for _, group in groups]
        if max(c[0] for c in cells) >= 0.1:
            print(f"  {name:34}" + "".join(f"{c[0]:>14.2f} {f'({c[1]:.0f})' if c[1] else '':7}" for c in cells))


if __name__ == "__main__":
    main()
