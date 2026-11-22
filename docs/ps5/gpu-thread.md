# The average: the GPU back thread

**Superseded on 2026-11-21:** the back thread is busy but has slack, and the frame follows the game's threads
([critical-path.md](critical-path.md)). What follows is still what the back thread costs.

the field with the character moving runs at a 38 ms median, not 33. What sets it is the split GPU thread's back half
(`GpuSplit::BackLoop`): about 80% busy in a plain sample, working through about 1,900 draws a frame at about 10 us
of preparation each, with no single hot spot (buffer cache about 12%, dispatch about 10%, 2.1 million methods a
second, most of them constant buffer writes).

## Ruled out as the limit

- **The host GPU.** One run without the Max Resolution patch had the same frame time. Resolution is not a lever
  and stays as it is.
- **The front thread waiting for the back.** With low GPU accuracy and equal acquires decided without a drain, the
  drains fell from 47,000 to 3,000 per 10 s and the frame rate did not move. Both experiments are reverted.
- **Fence timing** (`gpu_fence_behavior` Immediate): no change.
- **Guest CPU.** No guest thread is saturated: the busiest runs 15 ms of a 39 ms frame, and the cores idle about
  half the time. The threads wait on each other and on the GPU.

## The race is the back thread's too (2026-11-22)

With the fastmem window, T-4C3F0's game code on the frame's path fell from 26.7 to 13.2 ms (frame trace, 27.5 ms a
frame), and a wait appeared: in half the frames the game's work is done 16-18 ms in and one thread then waits 6 ms
(up to 12.5) for the GPU side before the present. Per frame: waits ended by host threads 5.4 ms, writes to memory
the GPU caches 2.4, system calls 2.0, ready without a core 1.6, sleeps 1.5, guest memory faults 0.1.

- **Not the host GPU:** busy 8-12 ms a frame (`DKB gpu_frame`), in 75-99 submissions.
- **The front waits for the back** 5.1 s in every 10 (acquire 2.9, safe read 1.5, fence release 0.5, list sync 0.2).
  All 45,700 acquires drain: High GPU accuracy asks for it. Low accuracy lets 31,700 pass and the 2,350 left wait
  as long (front waits 4.4 s): 26.3 ms a frame against 27.6, and not ours to take
  ([dead-ends.md](dead-ends.md)).
- **A 1 kHz sample of the back thread** (`EDEN_PS5_CPU_SAMPLE=150,60`, the value passed whole): 62% our code, with
  nothing over 5% (`FillImageViews` 4.5, `BindHostStageBuffers` 4.0, `ConfigureImpl` 3.9, `UpdateGraphicsBuffers`
  3.6, `GpuToCpuAddress` 3.1; a draw and all under it 47%); asleep or spinning for work 13%; the system library's
  memcpy 5.3% (3% of it uniform data in `BindHostStageBuffers`) and memcmp 2.6%; condition variables 6.6% (2.8
  waiting for fences, 1.5 `SignalFence`'s notify, 1.3 `Scheduler::DispatchWork`'s); emulated thread-local lookups
  1.9% (the toolchain has no native ones: every `thread_local` read is a call); clock reads 5.4%.
- **Clock reads are system calls here.** 3.6 of the 5.4% are the measurement's own: `EDEN_NX2_GUEST_THREAD_STATS`,
  which the run scripts set, turns on the acquire statistics, which time the back's every wait for work; and the
  standard library's `atomic::wait` polls the clock for 64 us before it sleeps. A build without the statistics
  keeps the second only.

### memcmp (`ps5/src/fast_mem.cpp`)

The system library's memcmp compares a byte at a time; its memcpy is good, and the CPU's string copy (`rep movsb`)
is not. On the console, ns a call (`/data/lichii-new/fastmem-probe.txt` checks ours against a byte loop and times
it at each launch it is there):

| Bytes | Its memcmp | Ours, 32 bytes at a time | Its memcpy | `rep movsb` |
|---|---|---|---|---|
| 8 | 14 | 2.9 | 2.4 | |
| 160 | 30 | 6.0 | 5.9 | |
| 2,048 | 218 | 38 | 36 | |
| 8,192 | 856 | 148 | 140 | 1,196 |
| 65,536 | 6,930 | 1,263 | 2,107 | 12,409 |

The executable defines `memcmp` and `bcmp` itself now, hidden (a visible definition becomes an export, which the
converter to the console's format refuses), so all 831 calls in it take ours, the Vulkan driver's included. On the
back thread memcmp went from 2.6% to 1.3% of the samples. The race: 26.6, 27.5, 27.5 and
28.1 ms a frame against 27.8, 28.2, 28.4, 28.1 and 28.7 before, and 28.5 against 30.4 with the sampler running.

## Fast draws

About half the draws lost the cheap delta path because the game writes `vertex_id_base` (register 0x446) before
each one, and nothing a resolve produces reads it. Lichii build 341 has the same fix (#2037). Delta draws doubled
(5,100 to 11,300 a second, verified with no mismatches) but the frame rate stayed within noise. The breakers left:
`clear_report_value` (0x54c), vertex stream 0's first word (0x700), 0x556.

## Open

About 4 ms has to come off the median before a 30 fps cap makes sense. Nothing here has found it yet.
