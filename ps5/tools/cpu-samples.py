#!/usr/bin/env python3
# PS5 Lichii - reads cpu-samples.bin (ps5/src/cpu_sample.cpp): where each sampled thread's host time went.
#
#   ps5/tools/cpu-samples.py cpu-samples.bin [ELF or "nm -C --defined-only" listing] [rows]
#
# The ELF must be the one that ran (build/ps5/bin/link/llvm-pie.elf, before any rebuild).
# SPDX-License-Identifier: GPL-3.0-or-later
import bisect
import collections
import re
import struct
import subprocess
import sys

ROLES = ["core0", "core1", "core2", "core3", "core4", "core5", "single", "gpu_command", "gpu_back", "vk_worker"]


def symbols(source):
    if source.endswith(".elf"):
        text = subprocess.run(["llvm-nm", "-C", "--defined-only", source], capture_output=True, text=True).stdout
    else:
        text = open(source).read()
    table = []
    for line in text.splitlines():
        parts = line.split(" ", 2)
        if len(parts) == 3 and parts[1] in "tTwW":
            table.append((int(parts[0], 16), parts[2]))
    table.sort()
    return table


def main():
    data = open(sys.argv[1], "rb").read()
    table = symbols(sys.argv[2] if len(sys.argv) > 2 else "build/ps5/bin/link/llvm-pie.elf")
    rows = int(sys.argv[3]) if len(sys.argv) > 3 else 25
    keys = [address for address, _ in table]
    magic, anchor = struct.unpack_from("<QQ", data, 0)
    assert magic == 0x31504D4153355350, "not a cpu-samples.bin"
    slide = anchor - next(address for address, name in table if name == "CpuSampleStart()")
    low, high = keys[0], keys[-1] + 0x10000

    def name(address):
        address -= slide
        if not low <= address < high:
            return None
        symbol = table[bisect.bisect_right(keys, address) - 1][1]
        return re.sub(r"\(.*", "", re.sub(r"<.*", "", symbol))[-64:]

    by_role = collections.defaultdict(collections.Counter)
    callers = collections.defaultdict(collections.Counter)
    for offset in range(16, len(data) - 47, 48):
        role, rip, *stack = struct.unpack_from("<QQ4Q", data, offset)
        where = name(rip)
        chain = [n for n in (name(a) for a in stack if a) if n]
        if where is None:
            # Outside the ELF: the JIT's code, or a system library called from the ELF.
            where = f"[outside {rip >> 28:#x}xxxxxxx]" + (f" < {chain[0]}" if chain else "")
        elif chain:
            callers[where][chain[0]] += 1
        by_role[ROLES[role]][where] += 1
    for role in sorted(by_role):
        counts = by_role[role]
        total = sum(counts.values())
        print(f"== {role}: {total} samples")
        for where, count in counts.most_common(rows):
            top = callers[where].most_common(1)
            via = f"   (mostly from {top[0][0]})" if top and not where.startswith("[") else ""
            print(f"  {100 * count / total:5.1f}%  {where}{via}")


if __name__ == "__main__":
    main()
