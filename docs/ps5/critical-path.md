# What the frame waits for: a causal test

Measured on 2026-11-21 on the PS5 Pro, profile build. **The live frame follows the game's own threads, not the GPU
threads.** Everything in [gpu-thread.md](gpu-thread.md) and [gpu-replay.md](gpu-replay.md) measures the GPU
threads' cost, which is real but is not what sets the frame rate.

## The test

A thread that is busy most of the time is not thereby the one the frame waits for. The test: burn a fixed time in
one place every frame and see whether the frame grows by it. `src/common/ps5_debug_delay.h`, off unless set
(`debug-env.txt`):

| Switch | Burns |
|---|---|
| `EDEN_PS5_DELAY_BACK_US=<us>` | once a frame on the GPU back thread (`RasterizerVulkan::TickFrame`) |
| `EDEN_PS5_DELAY_FRONT_US=<us>` | once a frame on the GPU front thread |
| `EDEN_PS5_DELAY_PRESENT_US=<us>` | in the game's present call (`PresentClientBuffer`) |
| `EDEN_PS5_DELAY_SVC_US=<us>` | in every system call the game makes |

A delay that lengthens the frame shows the place is on the critical path. It does not promise the same gain from
making the place faster: something else may limit a millisecond later.

## Results

Average frame over the scored window, one run each. Five runs of one build in the race gave 38.3-39.9 ms, so less
than about 1.5 ms is noise; the field varies more.

| Delay | T-4C3F0 race | T-44860 field |
|---|---|---|
| none | 39.9 ms | 38.1 ms |
| back thread, 4 ms a frame | 39.2 | 38.1 |
| front thread, 4 ms a frame | 38.9 | 39.6 |
| present call, 4 ms a frame | 40.8 | 36.9 |
| every system call, 10 us | **44.1** | **41.6** |

- Four milliseconds of waste a frame on either GPU thread is absorbed: they have slack (the back is idle 7-10 ms
  of a field frame).
- The system call delay put about 2.3 ms a frame on each busy game thread in the race (about 215 calls each) and
  the frame grew 4.2 ms: the threads' time adds up along a chain of hand-offs. In the field (340-390 calls a
  thread) it put 3-4 ms on each and the frame grew 3.5 ms.

## What agrees with it

- Immediate fences (`gpu_fence_behavior=1`) halve the field replay (5.13 to 2.59 s, median 33.5 to 16.9 ms), and
  low accuracy does the same (2.73 s). Live, neither changes anything: field 29-37 ms a window as before, race
  37.4 against 37.6 ms. No flashes seen in one four-minute pass. No default was changed.
- The profile build gave 12% in the replay and about 4% in the live race.
- Lichii's render follower (`EDEN_NX2_RENDER_FOLLOWER=1`): field replay 6.01 against 5.13 s. Off, as upstream has it.
- Lichii #1447 (draw templates kept across frames) was ported and dropped: its gain is on the GPU threads.

## Where the game threads' time is

Race: the five busiest threads run 16-21 ms of game code under the JIT each frame and 0.5-0.8 ms in the kernel
(115-215 calls). Field: 9-12 ms of game code and about 1.3 ms in the kernel (340-390 calls), the rest waiting on
each other.

The JIT has no direct memory access on the console (`page_table->fastmem_arena` is null: the log's `x64 fastmem`
lines count 0 on every core). Every guest load and store is an inline page table lookup, and a block is several
times the size it is on a PC (hence the 320 MiB code caches).

## Direct memory access: the two measurements

`ps5platform/shm.h` allows one direct-memory object at several addresses, and names a fastmem window as a use.

**How much guest memory could be mirrored** (`EDEN_PS5_MAP_ALIGN=1`: every mapping whose guest address and backing
offset differ by a multiple of the console's 16 KiB page; cumulative over a run):

| | Lines up | Does not |
|---|---|---|
| T-4C3F0 race | 13,051 MiB | 197 MiB |
| T-44860 field | 13,022 MiB | 542 MiB |

The heap lines up (1 GiB blocks at 2 MiB-aligned addresses). What does not is the game executable's own data
area: blocks of 4-32 MiB at `0x8033b000` (T-4C3F0) and `0x8082f000` (T-44860). An instruction that touches it would
fall back to the lookup for good; how much traffic that is has not been measured.

**What the frame pays for the lookup's length** (`EDEN_PS5_JIT_LOOKUP_PAD=<n>`: n one-cycle steps more on every
A64 lookup). The lookup is about 12 instructions with three or four branches, 9-10 cycles before the load.

| Pad | T-4C3F0 race | T-44860 field |
|---|---|---|
| 0 | 39.4 ms | 35.6 ms |
| 6 | 42.8 (+3.4) | 40.9 (+5.3) |
| 12 | 46.1 (+6.7) | — |

About 0.56 ms of race frame a step, and linear. If removing steps saves what adding them costs, direct access is
on the order of 5 ms a frame in the race and at least that in the field (one field run a side; the field's
baseline alone ran 35.6-38.1 ms today). That is an extrapolation in the other direction from what was measured.

## The window as built (2026-11-21, `EDEN_PS5_FASTMEM=1`, off by default)

What the console grants (`ps5/src/fastmem_probe.cpp`, run by `/data/lichii-new/fastmem-probe.txt`): a 512 GiB
reservation; a second view of a backed unit, by the direct offset `sceKernelVirtualQuery` names (start, end,
offset); one 16 KiB page of a unit at any page of the window; a view's protection changed alone; 12 us to make and
remove a view. Every fault is SIGSEGV, and `mc_err` bit 1 says write.

How it is built (`src/common/host_memory.cpp`, "The fastmem window"):

- The window's place is reserved once, low (0x24_0000_0000 on the Pro), and the touch-backed ranges are handed
  out above it (0xa4_0000_0000 up). Direct memory maps only between about 0x10_0000_0000 and 0x100_0000_0000, the
  ranges must be past 0x80_0000_0000, and a range reserved at a hint takes the place of what was reserved there.
- A window page is a view of the DRAM page mapped there, made at its first touch. A DRAM page may be shown at
  several addresses. A view follows its unit (`Ps5UnitProtect`, `Ps5UnitGiveBack`): removed before the unit is
  given back, packed or swapped out, no access while it is cold, read only while the pass looks at it.
- The guest's protection (pages the GPU caches, read traps) is the least of its four 4 KiB pages'. Read traps keep
  their page table bit as well, for instructions that fell back.
- dynarmic uses its POSIX handler on the console, and asks `dynarmic_fault_prehook` first: guest memory touched
  at its own address goes to `Ps5CommitOnTouch`, a window page not shown yet is shown and the access made again.

Measured:

| | Off | On |
|---|---|---|
| T-4C3F0 race, average frame | 39.0 ms | 39.2 ms (one run; a second crashed at 55 s) |
| T-44860 field, medians a window | 30-38 ms | 31-43 ms |

No gain yet. Of 3.7 million faults in the window in a field run, 3.6 million were at addresses with no mapping
shown, each one an instruction sent back to the lookup for good: about 80% in the stack region (0x10_9000_0000
to 0x11_0000_0000) and 18% in the executable's data (0x8000_0000 to 0x8800_0000). A stack is heap memory the game
maps again at an address of its own choosing, so its address and its DRAM offset differ by a multiple of 16 KiB
one time in four. The heap is shown, and game code on the busiest threads ran 10-15% shorter in the field.

Open:

- **Stacks and the executable's data.** The guest's kernel is ours: `MapMemory` could move the pages to DRAM that
  lines up with the new address, and a mapping at an address that is not a multiple of 16 KiB could start with
  single pages up to the next one.
- **A crash**: `GPU Protection fault ... Unmapped page access, addr 0xa54ac72000`, 55 s into a race. The address is
  inside the DRAM's range in the new layout: the layout and the driver's own mappings collide somewhere.
- Views are made a page at a time (a query and a map each), and the pass's cooling costs a protection change a
  unit more than before.

## Plain tables for the JIT (2026-11-22, on)

The lookup itself was most of what the padding measured. `Common::PageTable::fast` is a second table only the JIT
reads: a plain host-minus-guest word a page, 0 for "take the slow path", reads at `fast[page]` and writes at
`fast[fast_pages + page]`. `Core::Memory` writes it wherever it changes an entry (`SyncFast`, `ZeroFast`): a page the
GPU caches is 0 for writes, a read-trapped page 0 for reads. The JIT then loads the word and tests it; the marked
bit test, the mask and the sign extension (two shifts) are gone (`page_table_write_displacement` in dynarmic's
config). It needs no alignment, so it covers stacks and the executable's data like everything else.

T-4C3F0 race, alternating runs of one build, average frame:

| Plain tables | Entries (`EDEN_PS5_JIT_FAST_TABLE=0`) |
|---|---|
| 35.7, 36.3 ms | 39.2, 39.0 ms |

T-44860 field: 35.6 ms on average, medians 32-34 ms a window (35.6-38.1 ms before, one run each).

Guest cores idle cheaply already (`EDEN_NX2_IDLE_STATS=1`): 80% of idle periods end in the 100 us poll, and a
blocked core runs 7 us (p50) and 15 us (p99) after its interrupt.

## The frame, followed back from its present (2026-11-22)

`EDEN_NX2_CHAIN_TRACE` (AGENTS.md) records every switch, wake-up with its waker, JIT run and present;
`tools/nx2/chain_trace.py` walks each frame back from the present: the presenting thread ran since it got its core,
it got the core because a thread woke it, and so on to the present before. A wake by a host thread (a timer, a
service's reply) puts the wait itself on the path. Traced runs are a few percent slower. Per frame, ms:

| On the path | T-44860 field | its slowest tenth | T-4C3F0 race |
|---|---|---|---|
| Frame | 37.3-38.2 | 56-57 | 36.9 |
| Game code under the JIT | 23.6-24.3 | 27-33 | 26.7 |
| Writes to memory the GPU caches | 3.6-3.7 | 6.7-6.9 | 2.1 |
| System calls (520-730 a frame) | 2.5-2.6 | 2.4-2.7 | 2.6 |
| Ready without a core | 2.9-3.5 | 5.5-5.7 | 3.3 |
| Sleeps the game asked for | 2.0-2.5 | 7.1-8.8 | 1.6 |
| Service calls (the presenting thread's) | 0.8-1.4 | 0.7-0.9 | 0.7 |
| Guest memory faults | 0.6 | 4.0 | - |

- The game code is a chain through twelve threads in the field (1-3 ms each) and six in the race (3-4 ms each):
  no thread is busy, and the frame is still their sum.
- **The game does not pace itself.** Field frames of 30 ms occur with no sleep in them: a 30 fps cap is ours to
  add, or the game runs fast once frames are shorter.
- The presenting thread sleeps in 1 ms steps after it has submitted a frame, until the GPU side is done: under
  1 ms in most frames, 6-8 ms in the slowest tenth. Those frames wait for the GPU threads.
- The game's short sleeps are what it asks for: 20 us (97% of 1.4 million in a field run), delivered in 22-25.
- Guest cores idle cheaply (above), and stopping the packing passes after 120 s changed the field by 1 ms.

### Guest memory faults (the field)

A sampled profile (`EDEN_PS5_CPU_SAMPLE`) has the guest cores 52% in JIT code, 28% idle and 20% elsewhere, 5% of
it in the fault handler. In 90 s of the field: 124,000-130,000 faults taking 14-15 s on all threads together (new
units 5.8 s, unpacks 3.0 s, reads back from the swap store 2.2 s, warms 2.1-2.3 s). On the frame's path that is
0.6 ms on average and 4 ms in the slowest tenth: stutter, not the average.

- **Clearing in place** (a backed, warm unit the guest reallocates is zeroed with a memset instead of given back and
  faulted in again; `EDEN_PS5_CLEAR_GIVE_BACK=1` is the old way): new-unit faults 69,000-71,000 to 20,000-23,000
  (5.8 to 1.7 s), 65,000 of them were units cleared for the guest. But about 400 MiB more stays backed, and
  unpacks rose to 3.9-4.5 s and reads back to 4.3-5.1 s: 13.0-14.7 s of faults against 14.1-14.6 s. The pool is
  the limit; a fault saved by holding memory comes back as another.
- A new unit costs 83 us: one lock for all commits and five system calls a unit (`vrange_commit` in the payload
  SDK's `shm.c`: allocate, map a view to fill, unmap it, map at the address, protect).

### Writes to memory the GPU caches

A field run makes 85 million such writes (18,500 a frame), 2.2 million of which ask the GPU about their page under
the buffer cache's lock (`RasterizerVulkan::OnCPUWrite`); the asking takes 14 s in a run, 6.7 us each, which is the
wait for a lock the GPU back thread holds through each draw.

- **Collecting the write instead of waiting when the lock is busy** was tried and dropped: the lock is busy for
  most tries, so pages stayed cached and the asks went to 25 million and the writes to 97-114 million (race: 5.5-7
  to 14-15 million). Field 34.8 and 34.3 against 36.7 and 34.9 ms; race 35.4 and 35.9 against 35.4 and 35.5 ms.

## The window with everything the JIT touches in it (2026-11-22, on; `EDEN_PS5_FASTMEM=0` turns it off)

Over the plain tables, the window as it was (the heap alone) made the race slower: 37.4 against 35.6 ms, and one
run of two aborted. 2.3 million accesses fell on memory it did not show, each one a fault and a recompiled block.
What it took, in the order found:

1. **Stacks.** A stack is memory the game maps again at an address of its choosing (`svcMapMemory`), so address and
   memory line up on 16 KiB one time in four. `Core::Memory::MapMemoryRegion` now moves such a mapping
   (`t_exclusive_mapping`, set by the kernel around it): each guest page gets its place in a console page past the
   DRAM (`HostMemory::Ps5ArenaMapPart`, 4 GiB reserved after the DRAM in the same touch-backed range), its bytes are
   copied there and copied back when it is unmapped.
2. **One console page for each 16 KiB of guest addresses**, whatever mappings its four guest pages belong to. With a
   block of moved pages for each mapping, two stacks that met inside 16 KiB had two console pages for one window
   page: the window showed the first, and the second stack's accesses went into the first one's padding. The game
   stopped at the menus.
3. **A window page is shown only where its guest pages agree**: a mapping that covers it whole and lines up, or
   moved pages. Anything else leaves it dead (`Ps5WindowPage::dead`) until all its pages are unmapped, and its
   accesses take the tables.
4. **Exclusives fall back to the tables, not the callbacks.** `page_table_exclusive_access` was off whenever there
   was a fastmem pointer; an exclusive whose memory the window did not show then went through the global monitor.
   Race game code was 12% slower with the window on until this (40.6 ms a frame, 36.7 after).
5. **The executable at a multiple of 16 KiB.** Its load address is `0x80000000` plus a random number of 4 KiB
   pages, so three times in four none of it lined up: 460,000 instructions fell back on it in a race. The offset is
   rounded down to 16 KiB on the console (`deconstructed_rom_directory.cpp`).
6. **A 256 GiB window at 0xa0_0000_0000** (`Common::Ps5WindowBits`). The Vulkan driver keeps its device memory
   in 256 GiB from 0x40_0000_0000 (`RADV_PS5_REGION_BASE`), and a reservation at a hint replaces what was reserved
   there: a window at 0x24_0000_0000 took the places of the driver's buffers, 512 GiB of it (a GPU fault in a race)
   and 256 GiB of it ("No memory for a staging buffer" and an abort, two races in nine; the driver logs `a buffer
   piece's range ... is in use`). Above the touch-backed ranges, which start at 0x80_0000_0000, nothing else lives
   up to about 0x100_0000_0000, where direct memory stops mapping. 128 GiB would be too small: T-44860's heap is at
   0x21_0620_0000.
7. **The kernel's view of a moved page.** The emulated kernel has no table of its own: it takes a page's physical
   address from the host pointer in `Common::PageTable` (`KPageTableBase::ContinueTraversal`). For a moved page
   that named the console page, `svcUnmapMemory`'s check against its source failed, and T-44860, which maps and
   unmaps such memory while it loads, stopped presenting 40 s in. `Core::Memory::Memory::OwnPhysical` gives the
   kernel the guest's own page.
8. **Fresh allocations** (`svcMapPhysicalMemory`: `separate_heap` in `MapMemoryRegion`) are moved too, unless they
   are whole 16 KiB pages that line up: nothing to copy in, nothing to copy back. T-44860 maps them a few pages at a
   time, side by side; with only those out of line moved, 172,000 of its 256,000 fallbacks were on the 16 KiB where
   a moved one met one that was not.
9. **A view takes its parts' protection again whenever they change** (`Ps5WindowReapply`). A page whose part was
   protected, unmapped and mapped again kept a view with no access under records that said read and write: each
   access faulted 64 times before it fell back, 955,000 faults in a field run.
10. Memory the GPU maps stays where it is: `DeviceMemoryManager::Map` asks `Memory::KeepInPlace` first, and so does
    `svcMapMemory` for its source. The guest's own pages of a moved range are given back while it is moved, and the
    packing pass looks at the moved pages like the rest.

`EDEN_PS5_FASTMEM_MOVE=0` turns the moving off alone (the control that found 7).

| | Window off | Window on |
|---|---|---|
| T-4C3F0 race, average frame | 35.9, 35.8 ms | 30.3, 32.1, 31.6 ms |
| its busiest worker's game code a frame | 17.3 ms | 8.8 ms |
| T-44860 field, 150-240 s, average frame | 36.5 ms | 33.3, 37.1, 35.0 ms |
| its medians a window | 33-36 ms | 28-37 ms |
| its game code, nine busiest threads | 68 ms | 44 ms |

Fallbacks left in a field run: 62,000 instructions (256,000 before 8), 36,000 of them on memory put back in place
for the GPU or an alias. In a race: 20,000.

Not done: a look at the picture (only frame times were read). On by default since the six runs below.

Six more runs with the window at 0xa0_0000_0000, alternating, none crashed or hung: races 33.2, 32.0 and 29.4 ms,
the field 34.7, 36.0 and 33.5 ms over 150-240 s.

### The field with the window: the GPU back thread sets the frame

The field's frame did not follow its game code. Traced with the window on (per frame, on the path): game code 16.7
ms (23.5 without the window), sleeps 7.2 ms of which 6.4 are the presenting thread's, writes to memory the GPU caches
6.3 ms (3.6), system calls 2.9, ready 2.6, service calls 1.8, faults 0.9.

- The presenting thread submits the frame 22-30 ms in and then sleeps in 1 ms steps for 8-10 ms, in nearly every
  frame (six sleeps on average; one or two without the window). Frame lengths with those sleeps spread from 30 to
  48 ms and drift against a 33.3 ms grid: it waits for the GPU side, it does not pace.
- The delay test again, window on: 4 ms a frame on the GPU back thread, 37.5 ms against 33.5-36.0; on the front,
  34.7. Without the window the same delay changed nothing (above). The back thread is on the path now.
- `EDEN_NX2_GPU_PROFILE=1`: the back thread is busy 920-935 ms a second in the field (waiting for work 56-72), with
  the profile's own cost in it: methods 229 ms (2.4 million a second), bind stage buffers 95, update buffers 57,
  fence 54, configure 50, draw 43, pipeline lookup 36, read handles 30, compute buffers 25.
- Immediate fences (`gpu_fence_behavior=1`) with the window: 34.5 ms against 33.5. Not the fence waits.

So the field replay ([gpu-replay.md](gpu-replay.md)) measures what limits the field again, and what was dropped for
having no live effect (draw templates, Lichii #1447) is worth measuring again.

The cached-memory cost rose because a page the GPU starts or stops caching is a protection change of its view, a
system call on the guest thread (146,000 calls in a field run; 1,500 in a race). Not fixed: such pages could stay
out of the window for good.

### Pages the GPU caches leave the window (2026-11-22)

A protection change costs 26-43 us a call on the console whatever its size ([kernel-calls.md](kernel-calls.md)),
and the window made one for a view each time the GPU began or ended caching one of its pages: 146,000 calls in a
field run, on the guest's threads and on the GPU back thread, which marks the pages. Such pages now leave the window
until they are unmapped (`Ps5WindowExclude`; the page table's marks decide their accesses, as without a window):
210 calls in a run, 104,000-125,000 window pages out, 66,000-77,000 instructions fallen back on them.

| | Before | After |
|---|---|---|
| T-44860 field, traced: frame | 39.3 ms | 30.2 ms |
| its cached-memory writes on the path | 6.3 ms | 2.5 ms |
| its presenting thread's sleeps | 6.4 ms | 3.9 ms |
| its slowest tenth of frames | 59.7 ms | 39.1 ms |
| T-44860 field, 150-240 s | 33.3-37.1 ms (six runs) | 29.7, 36.1, 30.2, 28.6, 28.5 and 29.9 ms |
| T-4C3F0 race | 29.4-33.2 ms (six runs) | 28.9 ms |

The second field run had every thread's game code up by a fifth (54 against 45.5 ms over the nine busiest): a
heavier scene or another path, not the window, whose counts were the same in both.

Four more field runs: 30.2, 28.6, 28.5 and 29.9 ms over 150-240 s, medians 27-29 ms a window, 90% of frames under
29-33 ms, 99% under 35-79 ms; of about 3,000 frames a run, 20 over 50 ms and 2 to 4 over 100 ms.

Lichii #1447 (draw templates) again, merged over today's tree with `EDEN_NX2_DRAW_TEMPLATE=0` as its control: the
field replay 34.2 and 34.3 ms a frame without it, 34.5 and 34.4 with it; the four field runs above are two of each
(28.5 and 30.2 without, 28.6 and 29.9 with). Nothing either way: dropped again.

### A 30 fps limit (`EDEN_NX2_FPS_LIMIT=30`, or the frame limit setting)

T-44860 presents at a 60 Hz interval and does not pace itself, so the limit is ours. With it, the field over 150-240
s: 292-300 frames in each 10 s, the median and 90% of frames at 33 ms in every window, 99% under 35-95 ms, 18 frames
of 2,977 over 50 ms and 4 over 100 ms. Traced (262 frames): 227 at 32-33 ms, 19 shorter ones catching up after a
long one, 16 over 34 ms, one over 50 ms.
