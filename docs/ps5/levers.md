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

Together these took the forest from an out-of-memory crash to running, and the field to 1.5-2 GB free.

### CPU (JIT)

| Lever | Result |
|---|---|
| Inline page-table lookup: the sign-extension shift fixed (every access had taken the slow path) | the forest 4.7 to 15.5 fps |
| Exclusive loads and stores inline through the page table | 15.5 to about 32 fps; boot to the forest 300 s to 80 s |
| Read traps on a bit of the page entry; reactive flushing off | Correct inline reads of GPU-cached pages |
| Code cache 128 to 320 MiB a core | Moving in the field 16.6 to 21.9 fps, frames over 100 ms 327 to 106 |

### GPU thread and textures

| Lever | Result |
|---|---|
| Lichii build 341 merged (async shaders, bounded pipeline waits, fast-draw fix) | 23.5 to about 25 fps, 99% 106-115 to 97-99 ms |
| Store key hashed before the opaque-block scan | New images scanned at 750 MiB/s, not 260 |
| Store files read with the system's own call in 8 MiB pieces | 92 MiB/s to 1.2 GB/s |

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
| Low GPU accuracy; drain-free equal acquires; immediate fences | The front thread's waits are not the limit |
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

### Average frame (38 ms, 33 needed; no lead yet)

| Lever | Expected | Risk |
|---|---|---|
| Fast-draw breakers left: `clear_report_value`, vertex stream stride, 0x556 | A few percent of the back thread | Correctness of queries |
| Constant buffer words sent to the back as one block (Fritchii f29181613a; same-value register writes are already dropped by Lichii's `FrontSkipSame`) | A share of 1.36 million constant words a second | Medium |
| Pipeline lookup without `Refresh` (Fritchii 13a51aeca3 chain) | About 1 us of the 10 us a draw | Medium |
| The latest Lichii (#2116, #2118: fast draws kept across our named breakers) | Unmeasured | Low |
| Clock reads and emulated thread-locals on hot paths | About 1-2% each where they are found | Low |
| JIT quality (register allocation, flags, traces) | The guest's 13-15 ms of each frame | Large work |
| A critical-chain trace: who waits for whom within one frame | Tells which of the above matters | None |

The ranked list of Fritchii v6.1 picks is in [fritchii-v6.1-review.md](fritchii-v6.1-review.md).

### Memory (more room is what lets the texture cache stop churning)

| Lever | Expected |
|---|---|
| What holds the title's 2.1 GB heap (profile exists, not yet acted on) | Hundreds of MB if something is oversized |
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
