# One JIT code cache for all cores: tried, not taken (2026-11-18)

The lever: the six guest cores share one x64 code cache instead of six copies (T-44860: 1.1-1.2 GiB of code caches
backed, mostly the same blocks). Fritchii has it (e3d1b6e591, a26452a833, d1606768fa, ae342ad6d4) on its own block
link format. Lichii has its own draft, [zortos293/Lichii#2101](https://github.com/zortos293/Lichii/pull/2101)
(e288078d8b, a port of Tasa's series), written for Lichii's code, so that is the one to take.

## What was done

- #2101 cherry-picked onto `lichii-opus5.5`, with our picks fitted: the inline counter's pause slot and its
  fallback's callbacks read from the JIT state, the per-site indirect branch slots off with a shared cache (a slot is
  two words another core could see half written), and the compiler's atomic store where the PS5's libc++ has no
  `atomic_ref`.
- PC: dynarmic_tests 145/145; the PR's `jit_shared_cache_tests` passes, also in a variant with the console's JIT
  config (page table without fastmem, page table exclusives, read traps, Auto accuracy).
- The port is kept as `deliverables/patches/jit-shared-cache-port.patch` (not in git).

## What the console showed

| Run (T-44860, the field script) | Result |
|---|---|
| Shared, 1 GiB (3 runs) | Never reaches gameplay. From about 45-55 s: reads of unmapped guest addresses (a pointer missing its top bits, `0xe1d0014` at pc `0x82ed7340`), then guest code at address 0. Code caches 140-150 MiB backed instead of ~1.15 GiB. |
| Shared, inline counter off | The same |
| Shared, 512 MiB | The same (not the 1 GiB size, nor `PS5_PACK_MIN_RANGE`) |
| Per-core caches with #2101's other changes (2 runs) | Plays. 24.3 and 25.2 fps, 11 and 17 frames over 100 ms in 110 s, against 25.9 and 26.3 fps, 6 and 7 without it. No gain, possibly 1 fps of cost from reading per-core values through the JIT state. |

So #2101's shared mode breaks on our tree and the rest costs more than it gives: dropped.

## Where to look next

- The failure is a race between cores, not the code layout: it comes at a different time each run, and a single
  core's tests and four PC threads pass. Candidates not yet ruled out: Lichii calling `InvalidateCacheRange` on all
  six Jits from one thread while they run (the test has one writer); guest `IC IVAU` invalidating one core's Jit
  only; code patched while another core runs it (4-byte relinks are aligned, but check every patch kind).
- To reproduce off the console, extend `jit_shared_cache_tests` with what T-44860 does at its title screen: several guest
  threads per Jit (context switches), halts from other threads, and invalidations of code that is running.
- Recheck when Lichii merges #2101: if it lands with fixes, take Lichii's version and test again.
