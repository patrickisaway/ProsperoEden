# Texture cache

## The driver reported twice its memory

`radv_query_heap_info` on the PS5 filled both `allocated_vram` and `allocated_vram_vis` with what the driver holds,
and a device without dedicated VRAM adds the two: `VK_EXT_memory_budget` reported 8 GiB used with 4 GiB allocated.
Lichii's texture cache compares that with the heap's size and collected as if the heap were nearly full: 2,000 to
2,900 images made again every 600 frames. Fixed in PS5_Mesa 75238ae4db3; after it, 660 to 1,700.

## Why it still churns

Only 1.5 to 1.9 GB of the 13.5 GB pool is free in the field, and the game's own memory grows into the same pool.
An image unused for 150 frames is deleted, and the character's loop comes back to it about 550 frames later.

`EDEN_NX2_TC_LOG=1` shows where new image views come from: about half are for a descriptor the game wrote the frame
before (new textures, with one frame of warning), half for a descriptor older than 300 frames (an image the
collector deleted).

Keeping images longer does not work as a setting:
- `MinEvictionAge` 1800 with the aggressive VRAM mode ran the pool out of memory in one run of two, and the cache
  then thrashed far worse.
- The same age only while the budget has 1 GiB of headroom was safe in three runs and changed nothing: the headroom
  is rarely there.

The lever is free memory, not the age.

## The BC7 store

ASTC images whose BC7 copy is in `texture-store/` are uploaded from the file, keyed by a hash of the guest bytes.
- The scan for opaque ASTC blocks (about 260 MiB/s) only runs for images the store does not hold; the hash alone
  runs at about 750 MiB/s.
- The console's storage gives about 1.2 GB/s in total however many threads read. Reading one file in four parts
  gained nothing.

## Read-ahead (on by default; `EDEN_NX2_TEXTURE_STORE_AHEAD=0` turns it off)

`vk_texture_store_ahead.h`: each load queues the files that followed it in last session's order
(`texture-store/order.bin`), read by one thread into 192 MiB. 92% of loads then take a file already read and 1,024
uploads spend about 330 ms reading instead of 1 s. At first frames over 100 ms did not change (guest memory faults
were the limit then) and it stayed off; once those were cut and its order saves moved to session end (they froze a
frame for ~2 s), it took the worst frame from 301 to ~255 ms and was turned on (2026-11-18). See
guest-memory-faults.md.
