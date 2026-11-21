# JIT warm-up (Lichii PR #1225, per core)

What it is: each launch records, per guest core, the blocks the JIT compiles in the game's code image
(`<cache>/lichii/jit/<program id>-<build id>.blocks`); the next launch compiles them on each core's host thread while
that core idles, before the game reaches them. Taken from zortos293/Lichii#1225 (open) with two changes:

- **Per core.** #1225 queues every block for every core, so each code cache would grow toward all of a game's code.
  Entries name their core (bits 48-50; file version 2) and each core precompiles its own.
- **24 MiB kept free, not 128.** The PS5's 320 MiB caches keep a quarter (80 MiB) for cold code, which the free space
  counts: at 128 every core stopped before its first block.

T-4C3F0 (`ps5/tools/race-run.sh`, 100-255 s, untraced), the second session onward:

| | median | frames over 50 ms | over 100 ms after 120 s |
|---|---|---|---|
| without (3 runs) | 39.0-41.8 ms | 108-171 | 2-3 |
| with (2 runs) | 35.2-37.7 ms | 56-75 | 1 |

The ~110 ms frame at ~216 s every earlier run had is gone. T-4C3F0 lists ~1.78 million blocks; the six cores compile them
in the first ~30 s, during boot and the title. Cost: ~150 MiB more code across the caches, ~120 MiB of heap for the
list; free memory in the race 1.25-1.9 GB against 2.1 GB. Not changed by it: the race start (106-117 s), where the
course loads.

Seen once and not explained: a session (the first warm one, before the 24 MiB fix, when nothing was precompiled) ran
the whole race at ~1 fps; it did not recur.
