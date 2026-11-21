# The average: the GPU back thread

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

## Fast draws

About half the draws lost the cheap delta path because the game writes `vertex_id_base` (register 0x446) before
each one, and nothing a resolve produces reads it. Lichii build 341 has the same fix (#2037). Delta draws doubled
(5,100 to 11,300 a second, verified with no mismatches) but the frame rate stayed within noise. The breakers left:
`clear_report_value` (0x54c), vertex stream 0's first word (0x700), 0x556.

## Open

About 4 ms has to come off the median before a 30 fps cap makes sense. Nothing here has found it yet.
