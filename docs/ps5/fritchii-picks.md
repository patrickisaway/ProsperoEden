# Fritchii picks: the ledger

What was taken from Fritchii v6.1 onto Lichii, where it lives, and what to do with each when Lichii is merged
again. Ranked list and reasons: [fritchii-v6.1-review.md](fritchii-v6.1-review.md).

Rules every pick follows:
- **Global.** No title id, no T-44860-only path. Each behaves the same for every game.
- **Its own switch.** Each is on by default and has one environment switch to turn it off, so a game that
  misbehaves can be told apart from the pick in one run (`debug-env.txt` on the console).
- **Small in upstream files.** Where a pick needs more than a few lines, the code is in a file of its own and the
  upstream file only calls it.
- **Its own commit**, with the Fritchii hash in the subject, so a rebase can drop, re-apply or replace it alone.

## On a Lichii merge

For each row: if Lichii now has the same change (search the identifiers in the "Lichii has it when" column),
take Lichii's and drop ours; otherwise keep ours and resolve the conflict in its favour of Lichii's surrounding code.

| Pick | Files | Off switch | Lichii has it when |
|---|---|---|---|
| GPU page translations cached per thread (Fritchii 85a33019b7, Eglantine b1e650849e) | `memory_manager.cpp` | `EDEN_NX2_NO_TRANSLATION_CACHE=1` | `MemoryManager::GpuToCpuAddress` has a per-thread page cache |
| Signed F32 to S32 in range (#1051) | `floating_point_conversion_integer.cpp`, a test | — | Lichii merges #1051 |
| IR pools give back memory above 64 MiB (c99790b878) | `shader_recompiler/object_pool.h` | `EDEN_NX2_IR_POOL_CAP_MIB=0` | `ReleaseContents` frees oversized pools |
| Current thread from plain thread-locals (#641 via 22710155e4) | `kernel.cpp` | `EDEN_NX2_FAST_TLS=0` | Lichii merges #641's fast TLS |
| Image LRU touched once a frame (fe4feffa4d) | `texture_cache.h`, `image_base.h` | — | `ImageBase` has a last-touch tick |
| No IR verification outside debug accuracies (93423cd43b) | `arm_dynarmic_32.cpp`, `arm_dynarmic_64.cpp` | `EDEN_NX2_JIT_VERIFY=1` keeps it | `DisableVerification` is set by Lichii |
| Bare storage bindings reach 16 MiB (e8b6ea4dd6, CheezyEmu) | `buffer_cache.h` (one constant) | — | the bare cap is 16 MiB or more |
| Write-back set for every game (Lichii's own, gated) | `writeback_switches.h` | off by default; `EDEN_NX2_WRITEBACK_ALL=1` turns it on | — (ours) |
| Fence skips caches with nothing queued (dfe56602c3) | `fence_manager.h`, `buffer_cache_base.h`, `texture_cache_base.h`, `texture_cache.h` (notes at the add sites) | — | `CommitCacheFlushes` skips idle caches |
| GPU page entry words resident only where written (5e538dd7de) | `common/zero_page_array.h` (new), `memory_manager.*` | — | the entry words stop being a zero-filled vector |
| Vector rsqrt estimate with zero lanes inline (864f8bb1d8) | `emit_x64_vector_floating_point.cpp` | `EDEN_NX2_JIT_RSQRT_ZERO=0` | the inline path handles zero lanes |
| PS5: a new image's memory brought back only where read (ours) | `texture_cache.h` (`Ps5WarmGuestBytes`) | — | — (ours) |
| Guest counter read inside the block (e518ec6861) | dynarmic `A64/config.h`, `a64_emit_x64.*`; `core_timing.*`, `core.cpp`, `arm_dynarmic_64.cpp` | `EDEN_NX2_JIT_INLINE_CNTPCT=0` | `EmitA64GetCNTPCT` emits rdtsc |
| Grass during sword swings (#1628, Lichii's own open PR) | `vk_pipeline_cache.*`, `shader_environment.*` | — | Lichii merges #1628: take theirs |
| Collector evicts without a GPU wait (d19509dc7b) | `texture_cache.h` (`RunGarbageCollector`) | only where write-backs are on | the collector queues its downloads |
| Pipeline lookup without Refresh (#166 via 13a51aeca3) | `vk_pipeline_cache_clean.*` (new), two calls in `vk_pipeline_cache.cpp` | `EDEN_NX2_PIPELINE_CLEAN=0`; `..._VERIFY=1` checks | `CurrentGraphicsPipeline` skips `Refresh`. If Lichii changes `FixedPipelineState::Refresh`, update the watch list in `BuildCleanWatch` to match, and run once with `EDEN_NX2_PIPELINE_CLEAN_VERIFY=1` |
| Per-site caches for indirect branches (57c7a88d1e, 8aa8dfdad2, 1507f6f660) | `a64_emit_x64.*` | `EDEN_NX2_JIT_INDIRECT_SLOTS=0` | the fast dispatch hint has per-site slots |

Lichii's own open PRs taken (not merged upstream yet: take Lichii's version when it lands):

| PR | What | Measured on the Pro |
|---|---|---|
| [#2081](https://github.com/zortos293/Lichii/pull/2081) (ed7dd5da5c; not its PGO or doc commits) | Padded render targets looked up at the surface clip, padded blit surfaces, draw write extents, copies of draw-written command list pages | T-474A0, Ingot Isle Cave-In with the NPC talking: 268-281 -> 288-301 frames per 10 s (~27.5 -> ~30 fps, likely its cap), median 35 -> 33 ms, same image. T-4C3F0 race unchanged |
| [#2173](https://github.com/zortos293/Lichii/pull/2173) (d5a899b954; not the Windows commit-room commit) | Constant buffer data memory already holds stays out of the fast draw delta | Measured with #2081 above |
| [#1225](https://github.com/zortos293/Lichii/pull/1225), per core | JIT warm-up | See [jit-warmup.md](jit-warmup.md) |

Already in Lichii, nothing taken: the empty-gather test (`GPUDirtyMemoryManager::MayHavePending`), same-value
register writes dropped on the front (`FrontSkipSame`), the high CPU clock (our `param.json`).

## Not taken yet

| Pick | Why not yet |
|---|---|
| Constant buffer words as one ring block (f29181613a) | Rewrites the GPU split's ring protocol on both threads; Fritchii never measured it ("not measured"). Lichii's back already folds consecutive words into one `CallConstBufferWords`. |
| One JIT code cache for all cores (e3d1b6e591, a26452a833, d1606768fa, ae342ad6d4) | Tried through Lichii's own draft, zortos293/Lichii#2101: the shared mode crashes T-44860 on the console within a minute and the rest costs about 1 fps. Dropped; see [jit-shared-cache.md](jit-shared-cache.md). |

## Measured on the Pro (2026-11-18)

T-44860 the field, the character moving, 120-225 s of each run ([measuring.md](measuring.md)). Before: the latest Lichii
merged, no picks. After: every pick above, write-back for every game off.

| Run | fps | median ms | 99% under ms | worst ms | frames over 100 ms | free MiB min / median |
|---|---|---|---|---|---|---|
| before 1 | 25.8 | 36.3 | 68 | 156 | 9 | 1072 / 1938 |
| before 2 | 25.6 | 36.7 | 66 | 157 | 9 | 918 / 1620 |
| after 1 (pipeline check on) | 25.6 | 35.2 | 74 | 158 | 11 | 1030 / 1710 |
| after 2 | 25.9 | 36.9 | 60 | 131 | 6 | 1100 / 1728 |
| after 3 | 26.3 | 35.4 | 69 | 158 | 7 | 1052 / 1776 |
| write-back for every game | 21.1 | 38.3 | 121 | 332 | 89 | — |

Together the picks are within run-to-run noise: no clear gain, no regression. The fps, medians and hitch counts
overlap across runs. The pipeline lookup check (`EDEN_NX2_PIPELINE_CLEAN_VERIFY=1`) watched 189 register words and
logged no key difference. Write-back for every game costs about 4 fps and ten times the hitches, so it stays off.
