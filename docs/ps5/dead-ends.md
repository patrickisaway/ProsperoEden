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

## Known and not fixed

- A crash at shutdown (`BufferCache::WriteMemory` during teardown) and a shutdown hang, each seen a few times.
- A crash in `~KernelCore` when a launch fails.
