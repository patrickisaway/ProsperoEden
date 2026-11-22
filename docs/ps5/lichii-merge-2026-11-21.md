# Lichii nx2 merged on 2026-11-21 (20a16f0914, past build-366)

109 commits. What mattered on the console:

- **Inline guest counter.** Lichii's port (#2315) replaced the Fritchii pick e518ec6861. Upstream it is opt-in; on
  the PS5 it stays on unless `EDEN_NX2_JIT_INLINE_CNTPCT=0`.
- **Render follower** (#2319) is off: #2350 made it opt-in after it slowed T-44860 upstream. Not tried here; it
  would take a core from the guest.
- **`std::atomic_ref`** is missing from the PS5's libc++: upstream's fastmem fault counters use the compiler builtin
  on the console.
- **Frame generation** was renamed from FSR3 to optical flow; MihawkGen sits beside it under the new names.

## Numbers

Scripted runs, untraced, counted as in [measuring.md](measuring.md).

| Run | Before | After |
|---|---|---|
| T-4C3F0 race, 120-256 s, median | 40-41 ms | 39.5-40.3 ms |
| T-4C3F0 race, frames over 50 ms | 61-94 | 44-55 |
| T-4C3F0 race, frames over 100 ms | 1-2 | 2 (7 in the first run on the new build) |
| T-44860 field, 120-225 s, frames over 100 ms | about 13 | 7 (one run) |

No faster, somewhat fewer mid-size hitches. The race-start hitch (630-730 ms) is unchanged.

## A boot crash this turned up

T-4C3F0 sometimes stayed on its title screen: 3 of 13 scripted runs, two of them before the merge. A page
entry holds host minus guest address and 0 reads as no pointer; the PS5's guest memory was backed from
0x10_0000_0000, where the game's heap also lies, so a block could be backed at its own address
(`Mapped memory page without a pointer @ 0x1189c000a9`, then the game calls through a null pointer). The ranges now
start at 0x80_0000_0000, past the 39-bit guest space.

Open: one run of four after that fix crashed at boot on a null read (`Unmapped read 0x10 at pc 0x80ef4eb8`), with no
mapping assert. Not seen before the merge; not reproduced in the next two runs.
Seen again on 2026-11-22 in three race boots of about forty-five (`Unmapped read 0x10 at pc 0x80e17eb8` 31-36 s
in, then a jump to address 0): the same instruction, 0xdd000 lower since the executable's load address is rounded to
16 KiB. The title runs on, on its title screen at 60 frames a second or without presenting, and the scripts report
such a run as finished: a race that averages 16.7 ms, or has no frame times after 41 s, is this.
