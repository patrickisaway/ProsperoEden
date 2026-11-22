# What the console's memory calls cost

## The rule

**Map freely, unmap rarely, and do it in big ranges.** On this console giving memory access is cheap (a map, about
2 us) and taking it away is dear (an unmap or a protection change, 26-54 us), and the cost is the call's, not the
pages': one call over 64 units costs what one unit does. Anything that touches guest memory,
the JIT's code caches, shader memory or the swap store should be shaped by that from the start:

- Give access with a new mapping, not with a protection change on an old one.
- Take access away for many neighbours in one call, on a thread that can afford it, never one page at a time on a
  thread the frame waits for.
- To swap a mapping for a reservation use one fixed reserve over it (3-46 us, 23 us for 64 units): an unmap followed
  by a reserve leaves the address free for a moment, and another thread's mapping lands on it.
- Many small changes stay dear; a larger range is what is cheap.

Each use of the rule is still a thing to measure: see what it gave where it was applied, below and in
[critical-path.md](critical-path.md).

Measured on the PS5 Pro on 2026-11-22.

| Call | Cost | |
|---|---|---|
| Map 16 KiB of direct memory at an address of a reservation (`sceKernelMapDirectMemory`, fixed) | 1.6-2.1 us | |
| Change a mapped page's protection (`sceKernelMprotect`), to less | 43 us a call | whatever the size: 64 pages in one call 52 us |
| the same, to more | 26 us a call | |
| Unmap a 16 KiB page | 40-54 us | |

- **What takes access away is dear, what gives it is cheap.** Unmapping and lowering a protection cost 40-54 us a
  call; a new mapping costs about 2 us. The cost is the call's, not the pages': one call over a large range costs
  what one page does.
- **A fixed reserve over a mapping replaces it in one call** (`sceKernelReserveVirtualRange` with the fixed flag):
  the memory is out of reach after it and kept (mapped again, it reads what it held). 3.3, 4.7 and 46 us for one
  unit in three tries; 23 us for 64 mapped units at once.
- Unmaps followed by maps at the same addresses ended the title a moment later, with no crash report: the unmapped
  pages are no longer a reservation, and something else took them.

## What follows from it

- The fastmem window flipped a view's protection whenever the GPU began or ended caching one of its pages: 146,000
  calls in a T-44860 field run, on the guest's threads. Such pages now leave the window for good
  (`Ps5WindowExclude`, [critical-path.md](critical-path.md)).
- Backing a unit on a fault (`vrange_commit` in the payload SDK's `shm.c`) is five calls and 83 us: it maps a view
  to fill the unit, unmaps it (40-54 us), maps the unit at its address, and sets its protection even where that is
  what it was mapped with (26-43 us). What the costs above allow: a stock of zeroed units kept mapped in a
  staging range, so that a fault maps one at
  its address (2 us) instead of mapping a view, filling it and unmapping it; unpacking straight into a stock
  unit's staging view; and cooling a unit by unmapping it and keeping its memory, so that warming it is a map
  (2 us) and not a protection change (26 us). The first and the last are done, below.
- The packing pass makes each unit it looks at read only, then no access or read and write again: two calls of
  this kind a unit, 46,000 units a pass.

## A stock of zeroed units (2026-11-22, on; `EDEN_PS5_OWN_UNITS=0` is the platform library's way)

The packed range's units are backed in `host_memory.cpp` itself (`Ps5Back`), not by the platform library. A helper
thread keeps 512 zeroed 64 KiB units mapped in a staging range (`Ps5StockHelper`): a fault takes one and maps it at
its address, one call of about 2 us, and a unit that comes back with contents is filled through its staging view
first. The slot's view of a taken unit stays until the helper maps the next unit over it; nothing writes through
it meanwhile. A protection the unit already has is not set again.

T-44860 field after a console restart, alternating runs, 150-240 s:

| | The library's units | Own units |
|---|---|---|
| A new unit's fault | 82-97 us | 18-43 us |
| An unpack's fault | 186-208 us | 121-123 us |
| A warm's fault | 116-121 us | 116-124 us |
| Fault time in 90 s, all threads | 13.7, 9.8, 8.2 s | 7.7, 7.7, 7.6 s |
| Average frame | 32.8, 30.4, 26.0 ms | 30.9, 29.5, 27.6 ms |

T-4C3F0 race with own units: 28.0 ms. The frame's average does not move by more than the field's spread; the fault
time does. (Runs since the restart have 43,000-54,000 faults in 90 s, with 0.5-1.7 GiB free, against 13,000 and
2 GiB in the runs before it; not explained.)

## Parked units (2026-11-22, on; `EDEN_PS5_PARK=0` cools by protection as before)

A unit the packing pass cools is parked: one fixed reserve over its mapping (`Ps5UnitProtect`), its direct memory
kept. Its next touch maps that memory back, about 2 us, where a protection change cost 26 us for the unit and as
much again for each of its views in the window. The pass looks at a unit the same way: it parks it and reads it
through a read-only view of its own (`Ps5ScratchView`, 64 side by side, taken away by one reserve), one call where
making the unit read only and then cold were two.

| 150-240 s, per 90 s | T-4C3F0 race, off | on | T-44860 field, off | on |
|---|---|---|---|---|
| A warm's fault | 136-142 us | 16-20 us | 94-131 us | 11-13 us |
| Fault time, all threads | 5.0, 5.0 s | 2.5, 2.5, 2.3, 2.2 s | 12.6, 8.3 s | 7.7, 9.0, 3.9 s |
| Of it, waiting for a unit's lock | 0.87, 0.80 s | 0.21-0.23 s | 1.2-1.7 s | 0.4-0.5 s |
| A pass | 1.4-2.8 s | 0.3-1.3 s | 2.0-6.5 s | 0.8-4.1 s |
| Units unpacked | 12,400, 13,800 | 12,700-15,700 | 14,700-19,000 | 23,600-25,500 |
| Average frame | 28.1, 29.5 ms | 27.8, 28.2, 28.4, 28.1 ms | 34.8, 32.5 ms | 34.0, 33.1, 29.3 ms |

The frame does not move: neither scene's frame waits for these faults any more. More units are unpacked because
the next pass begins 5 s after the last ends, and a shorter pass packs what went untouched for 6 s where it was 8.
A floor of 8 s between the starts of two passes, lifted while memory is short, never applied (memory is short by
that test for the whole of both runs) and was taken out.

Two things a view of a unit's memory needs, both found as crashes 27 s into field runs (a guest thread's fault at
an address near 0x40a610000 that no range of ours held):

- Releasing direct memory unmaps every view of it and leaves those addresses free. A view goes before the memory
  does, by a reserve over it (`Ps5ScratchDrop`).
- A range in which that can still happen (the stock's staging range: a slot shows the unit it last held until the
  next is mapped there) is placed with the guest's ranges from 0x80_0000_0000 up, not where the kernel puts the
  mappings it places itself. Down there another thread's mapping took a freed slot within a pass, and the next
  fixed map over the slot replaced it. Two of four field runs crashed before these two changes; none of three field
  and four race runs with parking after them.
