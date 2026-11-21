# What the slow frames wait for: guest memory coming back

## The mechanism

The pool is short in the field, so the packer (`Ps5TrimZeroUnits`, `src/common/host_memory.cpp`) cools every 64 KiB
unit of guest memory, and packs (zstd) or swaps out (to the SSD) the ones not touched for a pass. A touch faults and
`Ps5CommitOnTouch` brings the unit back. That is what gives the 1.5-2 GB of free memory, and it has a price: memory
the game no longer touches is exactly what the GPU threads read again, a texture's source bytes and a mesh's
buffers, the moment new terrain is first drawn.

## Measured (the field, the character moving, 110 s)

All threads, about 15 s of fault time:

| What the fault did | Count | Time | Each |
|---|---|---|---|
| Unpacked a unit (zstd) | 21,000-24,000 | 2.8-3.3 s | 134 us |
| Read a unit back from the swap store | 7,000-10,000 | 2.8-5.0 s | 395-500 us |
| Waited for the trim mutex | | 2.8-4.6 s | |
| Warmed a cooled unit | 30,000-34,000 | 1.1-1.3 s | 38 us |
| Backed a new unit | 16,000-47,000 | 0.9-3.0 s | 58 us |

The GPU back thread alone: about 25,000 faults and 5 s, of them 12,000 unpacks and 6,000 reads back (1.1 GB).
By caller: 47% `TextureCache::UploadImageContents`, 26% `TextureCache::JoinImages` (the scan), 19%
`BufferCache::UploadModifiedMemory`.

Per slow frame (the stutter trace's `faults=all:..,back:..`):

| Frame | Frames | Average | GPU back thread in faults |
|---|---|---|---|
| 100-150 ms | 21 | 117 ms | 47 ms |
| over 150 ms | 22 | 247 ms | 135 ms (up to 325 ms in one frame) |

More than half of each worst frame is the GPU thread bringing guest memory back.

## What I changed

1. **A unit's bytes are fetched without the trim mutex** (`Ps5FetchUnit`, `Ps5PutBack`). The handler copies the
   packed bytes or notes the swap slot under the mutex, decompresses or reads outside it into one of eight scratch
   buffers, and puts the unit back under the mutex only if it is still packed as it was (`Ps5PackState::moves`
   counts a unit's packs). Lock waits fell by a third (4.6 to 3.0 s). Frame times did not change by this alone.
2. **A new image's units are brought back at once** (`Ps5WarmUnits`, called from `TextureCache::JoinImages`): one
   address every 64 KiB of the image's GPU range names its units (its pages are scattered, a contiguous span is
   rarely there), the packed and swapped-out ones go on a list, and three helper threads and the caller touch them.
   Nothing waits for a helper. Two traced runs: frames over 150 ms 10 and 10 (22 before, 10-22 across earlier
   runs), over 100 ms 18 and 25 (24-43), the GPU back thread's fault time 3.3-3.9 s (5.1-5.5).

Untraced, four runs with both changes: 27, 20, 20 and 23 frames over 100 ms in 100 s (23-29 over seven runs before,
26 on average), 99% of frames under 90-95 ms (95-107). The median stays at 38 ms. A modest gain, not the end of it.

The host test (`ps5/tests/pack/run.sh`) has four readers over the same cold units and one of them asking for them
ahead, so several faults land on one packed or swapped-out unit.

## What did not help

- Keeping a unit's back-off level when it is packed (so one that comes back is left alone longer): 20,000 unpacks
  against 21,000 in a four-minute run. Most of what comes back in such a run was packed once, at boot.
- Fewer lock waits alone (change 1).

## 2026-11-18: by site, and the texture store memo

The stutter trace now splits the GPU thread's faults by site (`back_sites` in `Nx2StutterMemory`). Traced runs,
frames over 100 ms, per frame: texture scan 30-36 ms (nearly all reads back from the swap store, ~0.77 ms each),
texture upload 23-31 ms, buffer upload 16-26 ms (unpacks; nothing brings them back ahead), other 4-8 ms.

- **Texture store memo** (`TextureStoreMemo`, on; `EDEN_NX2_TEXTURE_STORE_MEMO=0` turns it off): an ASTC image whose
  64 KiB units are all in the swap store gets a key from their content hashes, which the swap store keeps, so no
  read. The key maps to the texture store key the scan found, kept in `<cache>/texture-store-memo.bin` between
  launches. In a later session the image's scan and the reads back from the SSD are skipped: scan faults 25.6 to
  2.3 ms per slow frame, swap-ins on all threads 77 to 19 ms. Untraced, two runs off and four on: 99% of frames
  under 105 vs 86-95 ms, the worst frame 671-679 vs 203-355 ms; the count of frames over 100 ms and fps unchanged.
  Hashing every image's units in memory cost about 2 ms on the median frame; taking only wholly swapped images
  missed most of an area change's images (they share a unit with memory in use). Images with at least half their
  units in the swap store take part: scan faults 2.9 ms per slow frame, traced slow frames 28 to 18.
- **More warm helpers** (`EDEN_PS5_WARM_HELPERS=8`): lock waits doubled, faults no shorter. The trim mutex is the
  limit, not the SSD; there are also only eight scratch buffers for fetches outside the mutex.
- **The pass steps aside from faults** (`EDEN_PS5_PASS_YIELD=1`, off): the GPU thread's fault time per slow frame
  halves (90 to 38 ms), lock waits 53 to 17 ms, but free memory falls from ~1.6 to ~0.9 GB and frames over 100 ms
  rise (28 to 43, traced). The packing it delays comes back as more faults later.
- Scans that repeat an earlier one in the same session are rare (0-20%): a per-session memo would not pay.

- **A lock per 64 units instead of the one trim mutex** (`Ps5UnitLock`, 1024 hashed mutexes; the pack store's
  allocation has its own): lock waits per slow frame 35 to 13-20 ms on all threads. A fault with no scratch buffer
  free tries again rather than fetching under its lock. Host pack test 6 of 6 under UBSan.
- **Store read-ahead** (`EDEN_NX2_TEXTURE_STORE_AHEAD=1`) tried again with these: a 1 s frame at the area change.
  Stays off.

## Where the slow frames are now

In every run, the 130-140 s window of the script holds the worst frame and 7-18 of the frames over 100 ms; the rest
of the window has 1-2 per 10 s. It is an area change: in its worst frame the game reads 36 MiB from its RomFS, the
GPU thread makes 186 images (469 ms in `image_create`, 99 ms of store reads, 156 ms bringing guest memory back), and
the packing pass packs 2,046 units because the pool runs short as the area's images arrive.

### Area change: what was done

- Runs of units swapped out together (consecutive slots: the swap store only appends) are read back at once, up to
  2 MiB a read, by the warm call itself (`Ps5WarmUnits`); buffer uploads ask for their units ahead like images.
  Untraced: frames over 100 ms 16 and 16 (20-24), 99% under 82-88 ms.
- Images and buffers of two units or more are warmed (was eight): an area's images are mostly small. 13 frames over
  100 ms traced and untraced.

Left in the area change's worst frame (~300-350 ms, ~90 images): store file reads one after another on the GPU
thread (~80 ms for 64 files), image creation itself, and the game's own RomFS reads (~22 MiB in the frame).

### Store reads at the area change

The read-ahead (`EDEN_NX2_TEXTURE_STORE_AHEAD=1`) froze one frame for 1.8-2.1 s three times a run. Timed sites
around each step of the store upload (`store_open`, `store_upload`, ...) showed the GPU thread blocked in whatever
file call it was making (opening a store file, reading its header, closing it), and each freeze began as the
read-ahead saved its order file: a write and rename on the console's `/data` stops every other file operation for
about 2 s. The order is now saved only when the session ends. Also: the reader reads in 1 MiB pieces and waits while
a load reads its own file, and queues 8 files after each load (24 read five times what was used).

Untraced, read-ahead on: frames over 100 ms 12 and 15 (13 off), 99% under 79-83 ms (84), worst 253-256 ms (301),
the area change's worst frame 189-196 ms (301); the median 39.7-41.0 ms (38.7) and ~190 MiB held. On by default since
2026-11-18 (`EDEN_NX2_TEXTURE_STORE_AHEAD=0` turns it off).

### Learned prefetch (`EDEN_PS5_PREFETCH=1`, off)

Each session records the packed and swapped-out units its faults bring back (unit index in the guest's memory, ms
since the first), saved at shutdown to `<cache>/swap/fault-order.bin`; the next session, a fault on a recorded unit
brings back ahead what followed it within 10 s. On T-4C3F0 (`ps5/tools/race-run.sh`, four racing sessions in a row) only
26-49% of the units a session brought back sat where the last session's did, and it brought back 300-1,300 units
ahead of the ~5,000 the race start needs: the race start's worst frame stayed at 715-746 ms. A unit's place in the
guest's memory is not stable enough between launches.

By contents instead (the pass hashes each unit it packs or swaps out, as the swap store does, and a table maps the
hash to the unit holding it): no better. Three racing sessions after a recording one: 29-32% of the faults were on
contents the last session also brought back, 418-1,909 units brought ahead, the race start's worst frame 643-787 ms
(715-746 without). A 64 KiB unit mixes the course's data with live game state (pointers, timers), so its bytes
differ between launches even where the course data does not. Both stay in the tree, off.

T-4C3F0's race start, split (traced): ~980 images made in its worst frame, ~530 ms of the GPU thread with the faults
inside it (~250 ms), 2,100-2,800 units unpacked on all threads (decompression 74 us each, the commit 53 us).

## Still open

- `commit_copy` (mapping the unit with its bytes) is still under the trim mutex, about 70 us a unit: a floor of
  about 70 ms for a thousand units however many threads fetch them.
- The buffer cache's uploads (16-26 ms per slow frame) are not brought back ahead; they are many small ranges.
- Memory is the root: the JIT's six code caches hold ~1.1 GB, mostly the same code; a shared cache (dropped for
  now, [jit-shared-cache.md](jit-shared-cache.md)) would leave ~0.8 GB less to pack.
- The guest's own threads take the other 70% of the fault time. Nothing here addresses that.
- Two traps: a condition variable with waiters cannot be destroyed at exit (the helpers wait on an atomic), and
  `mcontext` field names differ between the console and the host test.
