# Levers: done, dropped, left

Every lever pulled on the PS5 Pro port so far, with what it bought, and the ones still open. Measured in T-44860 of
Time unless a line says otherwise. Details are in the topic files; this is the map.

Where it stands (2026-11-18): the field with the character moving runs about 23.5-25 fps, median frame 38 ms, 99% of
frames under 90-95 ms, 20-27 frames over 100 ms in 100 s, 1.5-2 GB of the 13.5 GB pool free. The goal is a locked
30 fps: a 33 ms frame with no hitches.

## Done and kept

### Memory

| Lever | Result |
|---|---|
| Guest memory backed on touch, 64 KiB units, zero units given back | The base everything else stands on |
| Cold units packed (zstd level 1) into an in-memory store | 2.5:1 on what packs; about 2.7 GB held in 1.1 GB |
| Units that will not pack swapped to the SSD, by content, kept across launches | About 1.4 GB out; a later launch finds its units already there |
| Passes every 5 s while the pool is short, no busy wait | Memory comes back during an area load instead of after it |
| JIT code caches backed as code is written (320 MiB reserved a core) | 1.0-1.2 GB backed of 1.9 GB reserved |
| Smaller fiber stacks, NUP cache, descriptor payloads; heap trimmed every 10 s | Tens to hundreds of MB each |
| BC7 texture store, keyed by the guest bytes' hash, in place of ASTC decoded to RGBA | Quality of BC7 at a quarter of the memory |
| Driver: budget and available memory count the whole shared pool, in 2 MiB pieces | The texture cache plans from real numbers |
| Driver: the heap's usage counted once, not twice (PS5_Mesa 75238ae) | Texture churn 2,000-2,900 to 660-1,700 images per 600 frames |
| A stock of zeroed units mapped by a helper thread ([kernel-calls.md](kernel-calls.md)) | A new unit's fault 82-97 us to 18-43; an unpack's 186-208 to about 122 |
| Cold units parked: a reservation over the mapping, the memory kept | A warm's fault 116-136 us to 11-20; fault time in a race 5.0 s to 2.2-2.5 s per 90 s; a pass a third as long |

Together these took the forest from an out-of-memory crash to running, and the field to 1.5-2 GB free.

### CPU (JIT)

| Lever | Result |
|---|---|
| Inline page-table lookup: the sign-extension shift fixed (every access had taken the slow path) | the forest 4.7 to 15.5 fps |
| Exclusive loads and stores inline through the page table | 15.5 to about 32 fps; boot to the forest 300 s to 80 s |
| Read traps on a bit of the page entry; reactive flushing off | Correct inline reads of GPU-cached pages |
| Code cache 128 to 320 MiB a core | Moving in the field 16.6 to 21.9 fps, frames over 100 ms 327 to 106 |
| Plain page tables for the JIT ([critical-path.md](critical-path.md)) | Race 39 to about 36 ms |
| The fastmem window: stacks, the executable and fresh allocations at their guest addresses; pages the GPU caches left out of it | Race to 28-29 ms, field 38 to 26-31; game code on the race's path 26.7 to 13.2 ms |

### GPU thread and textures

| Lever | Result |
|---|---|
| Lichii build 341 merged (async shaders, bounded pipeline waits, fast-draw fix) | 23.5 to about 25 fps, 99% 106-115 to 97-99 ms |
| Store key hashed before the opaque-block scan | New images scanned at 750 MiB/s, not 260 |
| Store files read with the system's own call in 8 MiB pieces | 92 MiB/s to 1.2 GB/s |
| Our own memcmp for the whole executable ([gpu-thread.md](gpu-thread.md)) | The system's is 5-6 times slower; race 28.2 to about 27.4 ms |

### Hitches

| Lever | Result |
|---|---|
| Stutter trace working on the console, with each frame's fault time | Every slow frame has a named cause |
| Packed and swapped units fetched without the trim mutex | Lock waits 4.6 to 3.0 s per 110 s |
| A new image's units brought back at once by four threads | Frames over 100 ms about 26 to about 22 per 100 s; over 150 ms 10-22 to 10 |

### Features

| Lever | State |
|---|---|
| Performance overlay (ProsperoEden's chip) | Built; first console runs under way |
| Frame generation: Lichii's path built for the PS5, MihawkGen as a type, 60 fps target | Built; first console runs under way |

## Tried and dropped

Each with its reason in [dead-ends.md](dead-ends.md) or the topic file.

| Lever | Why |
|---|---|
| Link-time optimisation | The game breaks at boot |
| Low GPU accuracy; drain-free equal acquires; immediate fences | The front thread's waits are not the limit. Low accuracy again on 2026-11-22, with the back thread the limit: 1.3 ms, and it changes queries and fence timing |
| Draw templates (Lichii #1447); a floor on the time between packing passes | [dead-ends.md](dead-ends.md), [kernel-calls.md](kernel-calls.md) |
| Lower resolution | The host GPU is not the limit; resolution stays |
| Driver's unified heap | Vulkan fails to start |
| Store files read in four parts | Storage gives 1.2 GB/s in total |
| Keeping unused textures longer (by age, or gated on headroom) | Out of memory, or no gain: the pool is the limit |
| Texture store read-ahead from last session's order | Works (92% of loads), no fewer slow frames; kept, off by default |
| Packer keeps a unit's back-off level | No effect in a four-minute run |
| BC7 repack of the game's own files | More game memory, crashed a load; the store replaced it |
| BC1 for opaque textures | Ruled out: quality comes first |

## Left to do

### Hitches (the cause is known: guest memory coming back, see [guest-memory-faults.md](guest-memory-faults.md))

| Lever | Expected | Risk |
|---|---|---|
| `commit_copy` outside the trim mutex (per-unit state) | Lifts the floor of about 70 us a unit that four threads still share | Delicate: the fault handler |
| Bring the buffer cache's uploads back ahead too | The fifth of the GPU thread's faults not covered yet | Low |
| The guest threads' own faults (70% of all fault time) | Unknown; needs a per-thread look like the GPU thread's | Medium |
| Leave alone what the GPU reads again (texture and mesh source ranges) | Fewer faults at the source, at a cost in free memory | Needs measuring |
| A longer test than four minutes, with a character that does not die | Shows whether faults fade once boot-time packing has come back | None |

### Average frame (2026-11-22: race 27.4 ms uncapped, its slow frames 33-36; the GPU back thread is the limit in both games)

| Lever | Expected | Risk |
|---|---|---|
| The back thread's thin costs ([gpu-thread.md](gpu-thread.md)): uniform data copies 3%, notifies of other threads 2.8%, emulated thread-locals 1.9%, clock reads about 1.5%, allocations 1.3% | Up to 8% of the thread, 1-1.5 ms a frame | Low |
| Acquires that pass without a drain at High accuracy | At most the 1.3 ms Low accuracy gave | Medium |
| Part of a draw's preparation on the Vulkan worker (idle 73%) | The largest, several ms | High: draw ordering |
| Fast-draw breakers left: `clear_report_value`, vertex stream stride, 0x556 | A few percent of the back thread | Correctness of queries |
| Constant buffer words sent to the back as one block (Fritchii f29181613a; same-value register writes are already dropped by Lichii's `FrontSkipSame`) | A share of 1.36 million constant words a second | Medium |
| Pipeline lookup without `Refresh` (Fritchii 13a51aeca3 chain) | About 1 us of the 10 us a draw | Medium |
| JIT quality (register allocation, flags, traces) | The guest's 13 ms of each frame | Large work |

Native 60 is out of reach by tuning: the game side's chain is about 22 ms a frame and the back thread's work about
23, against 16.7. 60 on screen is frame generation over a locked 30.

The ranked list of Fritchii v6.1 picks is in [fritchii-v6.1-review.md](fritchii-v6.1-review.md).

### Memory (more room is what lets the texture cache stop churning)

| Lever | Expected |
|---|---|
| What holds the title's 2.1 GB heap (profile exists, not yet acted on) | Hundreds of MB if something is oversized |
| One JIT code cache shared by the cores (Lichii #2101, open upstream) | Most of 780 MiB of JIT tables and about 1 GB of code caches; the race's load runs short of memory in three runs of eleven |
| 2 MiB slab allocation in the SDK | Less fragmentation of what the GPU can take |
| Upload staging buffers bounded | A few hundred MB at peaks |
| Telling the game it has less memory (the memory layout setting) | Untested |

### Robustness

| Item | State |
|---|---|
| Crash at shutdown (`BufferCache::WriteMemory` in teardown) and a shutdown hang | Seen several times, not fixed |
| Crash in `~KernelCore` when a launch fails | Not fixed |
| Play time file cannot be written (`play_time/` missing) | Seen in the log, not looked at |

### After the frame rate holds

| Lever | Note |
|---|---|
| A 30 fps cap | Only once the uncapped rate is safely above 30 |
| Frame generation to 60 | Needs the cost of a generated frame measured on the console first |
| Other areas and other games | Only the field has been measured since build 341 |
