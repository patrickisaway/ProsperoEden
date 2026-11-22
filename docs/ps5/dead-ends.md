# Dead ends

Tried, measured, and dropped. Each line says why, so nobody spends a day on it again.

| What | Result |
|---|---|
| Link-time optimisation (`CMAKE_INTERPROCEDURAL_OPTIMIZATION`) | The game breaks at boot (emulated program break at 21 s). Not investigated further |
| RADV's unified heap (`radv_enable_unified_heap_on_apu=true`) | Vulkan initialisation fails in Lichii |
| Low GPU accuracy | Fewer front-thread drains, same frame rate; High stays for correctness |
| Equal semaphore acquires decided without a drain | Drains 47,000 to 3,000 per 10 s, same frame rate |
| Immediate fences | Same frame rate |
| Lower resolution | Same frame time: the host GPU is not the limit |
| Store files read in four parts at once | Storage is the limit at about 1.2 GB/s in total |
| Longer texture retention, by age alone or gated on headroom | Out of memory, or no gain (texture-cache.md) |
| Phase timers in the texture cache's hot functions | Slowed the game by a third (measuring.md) |
| Longer spins before the GPU split's threads sleep (2026-11-21) | The back sleeps ~43,000 times a second in a replay, and PAUSE is a few cycles on Zen 2, so each spin step was made 8, 32 and 128 pauses: field replay 5.24, 5.45 and 6.51 s against 5.22 s. Worse the longer it spins |
| The GPU front and back threads pinned to a logical processor each (2026-11-21) | The title may use 13 (`scePthreadGetaffinity`: 0x1fff). Front on 0 with back on 2, 1 or 8: 5.64, 6.12 and 6.11 s against 5.22 s unpinned. The console's scheduler places them better |
| A look before sleeping at the forced fence wait (`WaitPendingFences`, 150 and 500 us) (2026-11-21) | 5.10-5.13 s with and without. The back is blocked there 5.6% of a live frame (about 680 waits a second, ~90 us each), and that is the host GPU finishing what was flushed, not the cost of a sleep and a wake |
| Draw templates kept across frames (Lichii #1447, open upstream), ported twice (2026-11-21, 2026-11-22) | Field replay 34.2-34.3 ms a frame without, 34.4-34.5 with; live field 28.5 and 30.2 ms without, 28.6 and 29.9 with, when the GPU back thread was the field's limit |
| Collecting a guest write instead of waiting for the buffer cache's lock when it is busy (2026-11-22) | The lock is busy for most tries: pages stayed cached, asks went from 2.2 to 25 million a run; race unchanged ([critical-path.md](critical-path.md)) |
| Clearing a reallocated unit in place instead of giving it back (2026-11-22; left on, `EDEN_PS5_CLEAR_GIVE_BACK=1` is the old way) | New-unit faults 5.8 to 1.7 s per 90 s, unpacks and swap-ins up by as much: 400 MiB more stays backed |
| Low GPU accuracy, so that acquires pass without draining the split, measured again once the race's game code had halved (2026-11-22) | Race 26.3 ms against 27.6, one pair. The front's waits for the back hardly fall (4.4 s per 10 s against 5.1): 31,700 acquires pass, and the 2,350 left wait as long as 37,000 did, because the back thread is busy 93% of the time. It also changes queries and fence timing, so it is not ours to take |

## Known and not fixed

- A crash at shutdown (`BufferCache::WriteMemory` during teardown) and a shutdown hang, each seen a few times.
- A crash in `~KernelCore` when a launch fails.
