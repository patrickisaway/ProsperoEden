# Fritchii v6.1: what to cherry-pick

Reviewed 2026-11-18. Lichii stays the base; Fritchii (github.com/Frizti/Fritchii, tag `fritchii-v6.1` =
`e0f673a4ea`) is a source of single changes only. A change is taken only if it is general (works for any game),
fits the PS5 and keeps the picture as it is.

Nothing here has been built or run yet. Every number is Fritchii's own, measured in T-44860 on a desktop PC (7800X3D,
RTX 4080), not on the PS5.

## The shape of it

- Fritchii split from Lichii on 2026-11-05 (`27226d2568`) and has merged nothing from it since: 1,584 commits of its
  own (1,297 by Frizti) against 798 Lichii commits up to build 341. Its `texture_cache.h` alone is 5,600 lines
  apart. **Almost nothing cherry-picks cleanly**; most items are hand ports.
- Fritchii turns most of its work on from a table of environment switches in its Qt frontend (`BuiltinSwitches[]`
  in `src/yuzu/main.cpp`), not in the engine. A port has to make the "on" path its own default.
- Several of its headline wins already came to us through Lichii itself (upstream #1531 recompiler round, hardware
  idle waits, precise timers, the shader-pop-in and compute-skip work, same-value register writes dropped).
- Many of its memory wins rest on T-44860's habit of making a new render target every frame, and several of those are
  what caused its bugs (black flashes, text garbage). Those are the "bugs with other games" in the code.

## Take

Ranked by what they should do for us. Effort: S = an hour or two, M = a day, L = several days.

| # | What | Fritchii commits | Fritchii's number | Effort | Note |
|---|---|---|---|---|---|
| 0 | **Merge the latest Lichii first** (52 commits past build 341) | upstream `nx2` | — | S-M | Not Fritchii, but aimed at the same thread: keeps fast draws across vertex stream and occlusion changes (#2116, #2118, our named breakers), cheaper sync notes (#2160), inline `CurrentTick` (#2161), shared pipeline layouts (#2164). Two conflicts (SPIR-V context, a test). |
| 1 | Pipeline lookup without `Refresh`: compare the watched registers, patch only what changed | 13a51aeca3, 43edbc73ee, 55bba8812c, f37d573b92, 6269978850, 208cb2579e, ec3df1fb79 (~12) | ~1 us a draw of our ~10; 0 key mismatches in 594,768 checks | M | The best per-draw cut found. Port its check mode with it: a missed register gives a wrong pipeline. |
| 2 | One JIT code cache for all six cores | e3d1b6e591, a26452a833, d1606768fa, ae342ad6d4 | ~1 GB RAM, a quarter less load stutter | L | We back 1.0-1.2 GB of code caches. A rebuild on our #1531 link format, not a pick; our inline exclusives need the per-core state through r15 too. Watch games that invalidate code often (one lock, IC IALLU halts every core). |
| 3 | Guest clock (CNTPCT) read inside compiled code | e518ec6861 | +2 fps | M | The console's TSC is invariant (log: "invariant true"), so it applies. |
| 4 | Constant buffer words sent to the back as one block | f29181613a (without its memory-stage part) | back 7.27 → 6.99 us a draw (as part of a group) | M-L | Aims at our method mix (1.36 M constant words/s). |
| 5 | Collector downloads without a GPU wait (EXP121) | d19509dc7b, a308f9f4b2 | 2-3 ms stalls gone; 0 mismatches over 481 | M | Extend our own `AsyncOverlapDownload` rather than port. Count the evictions first. |
| 6 | Bind address memo + per-thread GPU page translation cache | e83056a916, 85a33019b7 (applies cleanly) | address translation ~30 ms/s on the back | S | |
| 7 | Image LRU touched once a frame | fe4feffa4d | 8.30 → 8.02 us a draw | S | |
| 8 | Fence commit and gather fast paths | dfe56602c3, 02eb7cb486 | 5.3 + 4.4 ms/s of lock time | S | |
| 9 | Skip dynarmic's IR verification pass outside debug accuracy | 93423cd43b | compile time (shorter compile hitches) | S | 13 lines, small conflict. |
| 10 | GPU page-table entry words on touch-backed memory | from 5e538dd7de | ~120 MiB resident | S | Reimplement with `Ps5ReserveBackedOnTouch`. |
| 11 | Thread-locals from plain copies (EDEN_NX2_FAST_TLS) | 22710155e4 (applies cleanly) | not measured on a console | S | A/B on the console. |
| 12 | Storage bindings by bare pointer reach 16 MiB, not 8 | e8b6ea4dd6 (CheezyEmu port) | fixes square tiles in mist and foam | S | Correctness, no memory cost. |
| 13 | IR pool memory returned after each shader job | c99790b878 (applies cleanly) | ~1.2 GB estimated, not measured | S | Measure the heap with and without. |
| 14 | Signed F32 → S32 conversion kept in range (#1051) | eba45b151a (applies cleanly) | correctness | S | |
| 15 | Grass vanishing during sword swings (#1628) | 0e4bed82a9 | correctness | M | Or take it from the Lichii PR. |
| 16 | Indirect branch cache per site; rsqrt zero lanes inline | 57c7a88d1e, 8aa8dfdad2, 1507f6f660; 864f8bb1d8 | estimated 1.5-2% and 0.3-0.4% of guest time | M / S | Estimates only. |

Also cheap, no Fritchii code: set `EDEN_NX2_GC_DOWNLOAD_OVERLAPS=1` (Lichii's own fix for the same text and UI
garbage, today on only for one game) and see what it costs.

## Later

| What | Commits | Why later |
|---|---|---|
| A display stall drops a queued frame instead of stopping emulation (EXP70) | 4033cb16e4, fe6e51e928 | Small, but collides with our frame generation present path. |
| Even frame pacing with present-wait | 53ba1b2c7a, 3636a107c6, `vk_host_pacer.*` | Only once 30 fps holds; needs present_wait in our window system. |
| Fewer read-back waits where reads cluster (EXP112) | 3dc93fa61f, 625017fc74, a7930b255d | Great Fairy fountain 52 → 71 fps; unknown for the field. Count the read runs there first. |
| Warm compiles and a per-title block list compiled at launch | b0d0ff43f7, 7147facb77, ac836ee9d5, ca375ef4fb | Only with the shared code cache: without it every core holds all the code (~400 MiB a core). |
| Vulkan worker spins 20 us before sleeping | a8e6ff33bb, 164897daa5 | 1-2% on the back, at the cost of a core while it spins; we have 8 cores for 6 guest cores and 3 GPU threads. |
| Large cleared depth targets not uploaded (EXP56) | f93124a6b8, 6129793a6b | Assumes the part outside the colour area is never read; off by default if taken. |

## Skip

| What | Why |
|---|---|
| The third GPU thread ("one follower") | ~200 commits plus a ~190-commit memory stage, ~20k new lines, 150 hook sites; no measurement of it alone; device losses on AMD's driver; needs a spare core. A design reference at most. |
| Kill-hitch read-backs on their own queue | Needs a second queue running alongside graphics; ours is served from one ring. |
| Render-target relocation, cold sweep, superseded and covered retire, image and depth pools (EXP42/43/58/64) | Built on T-44860's per-frame targets; relocation ships an T-44860-only shape list shared by every game; these caused the black flashes and garbled text; the pools cost memory. |
| Shadow sizes rounded to steps (the pot room fix) | A built-in T-44860 game patch. |
| Semaphore and acquire shortcuts, QMD release prediction, macro DMA read narrowing (SEM_FAST, ACQUIRE_PRECHECK, EXP12/13, EXP10/120/122/126) | Front-thread waits are not our limit (tried); each changes general behaviour on an T-44860-only test. |
| T-44860 macro handlers, T-44860 present poll, wide affinity for T-44860 | Keyed on T-44860. |
| Pipeline eviction above 8,000 | Up to ~3.6 GB of driver memory. |
| Small-card mode, budget-following limits | Desktop cards; we already follow the budget, and small-card mode drops resolution. |
| Thread pinning and priority, Windows memory trims, focus and QoS | Windows only, or already in Lichii. |
| PGO | No code to pick; a desktop profile does not carry over. Our own would need an instrumented console run. |

## Fritchii changes that can break other games

General code, on by default, tuned on T-44860 only:
- File read pacing turned off (`EDEN_NX2_READ_THROTTLE=0`, e1c7514de7): the pacing was the fix for video freezes elsewhere.
- Docked, GPU video decoding and 8 GB memory as defaults for every game (8998e9e6c8).
- Render-target relocation (1735a6fd13), with its guard list in one file for all games (8a8132d948).
- Early deletes without a download: cold sweep (8ccfd05519), EXP58 (f549632af9), EXP64 (e11a4dffb9), covered retire (74d767aac5).
- Skipped uploads: EXP56 (6129793a6b), EXP78 stale skip (4ef5bd76d4).
- Acquires answered from words a queued write may still change (SEM_FAST=2, ACQUIRE_PRECHECK=2), predicted compute releases (EXP12/13), narrowed macro DMA reads.
- Pages unread for 16 frames no longer downloaded at fences (EXP69=4, EXP81=16).
- Uniform compare skips that never found a change in T-44860 (EXP9=3, BANK_FLAGGED).
- 16 MiB default thread stacks (4ed86ebb3d).

## Found in our own tree on the way

`TextureCache::JoinImages` calls `Ps5WarmUnits` for every new image of 512 KiB or more before it decides whether
the image is uploaded at all. Render targets a clear overwrites whole, images copied whole from overlaps and stale
images then have their guest memory unpacked or backed for nothing. Move the call to after that decision.
