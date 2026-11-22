# Diagnostics

Switches go in `/data/lichii-new/debug-env.txt` as `NAME=value` lines; settings in `settings-override.txt` as
`setting=value`. Both are read at launch. Remove them after a run.

| Switch | What it logs |
|---|---|
| `EDEN_NX2_GUEST_THREAD_STATS=1` | Frame-time distribution and each guest thread's time, every 10 s |
| `EDEN_NX2_STUTTER_TRACE=1` with `EDEN_NX2_STUTTER_MS=60`, `EDEN_NX2_STUTTER_DETAIL_MS=80` | Every actor in each slow frame; see [Stutter trace lines](#stutter-trace-lines). Add `EDEN_NX2_GUEST_THREAD_STATS=1` for the guest line |
| `EDEN_NX2_TC_LOG=1` | Texture cache: images made and deleted per 600 frames, thresholds, each heap's size, usage and budget, how long a descriptor was in the table before its first draw |
| `EDEN_NX2_GPU_PROFILE=1` | Time by zone on each GPU thread, methods a second, fast-draw counts |
| `EDEN_NX2_CHAIN_TRACE=/data/lichii-new/chain.bin` (with the thread stats; `_AT=<seconds>` after the first present, default 150) | The last 8 s of scheduler events, for `tools/nx2/chain_trace.py`: each frame followed back from its present, so what is on the frame's path and what is not ([critical-path.md](critical-path.md)) |
| `EDEN_NX2_BACK_IDLE_TRACE=1` | How long the GPU back thread had nothing to run, and what the front was doing |
| `EDEN_PS5_CPU_SAMPLE=<start s>,<seconds>` | A 1 kHz sample of the guest cores and GPU threads to `cpu-samples.bin` (`ps5/tools/cpu-samples.py`) |
| `EDEN_NX2_FAST_DRAW_VERIFY=1`, `EDEN_NX2_ACQUIRE_VERIFY=1` | Check a fast path against the full one and count mismatches |
| `EDEN_NX2_TEXTURE_STORE_AHEAD=0` | Turns the texture store's read-ahead off (on by default; see guest-memory-faults.md) |
| `EDEN_NX2_TEXTURE_STORE_MEMO=0` | Turns the texture store memo off (see guest-memory-faults.md) |
| `EDEN_PS5_DELAY_BACK_US`, `_FRONT_US`, `_PRESENT_US`, `_SVC_US` | Burn that many microseconds a frame (or a system call): the causal test in [critical-path.md](critical-path.md) |
| `EDEN_PS5_REPLAY_CAPTURE=1` | A replay writes every frame as a PNG with its hash (slow) instead of timing them ([gpu-replay.md](gpu-replay.md)) |
| `EDEN_PS5_FASTMEM=0` | Turns the JIT's fastmem window off (it is on; [critical-path.md](critical-path.md)); `EDEN_PS5_FASTMEM_MOVE=0` keeps the window and moves nothing into it. Its fault counts go to klog every 16,384 faults |
| `EDEN_PS5_OWN_UNITS=0`, `EDEN_PS5_PARK=0` | Guest memory units backed by the platform library as before (no stock, no parking); cold units cooled by protection, not parked ([kernel-calls.md](kernel-calls.md)) |
| `EDEN_PS5_MAP_ALIGN=1`, `EDEN_PS5_JIT_LOOKUP_PAD=<n>` | How much guest memory lines up on 16 KiB; n more steps on every JIT page table lookup |
| `EDEN_PS5_PASS_YIELD=1`, `EDEN_PS5_WARM_HELPERS=<n>` | Experiments on the packing pass and the warm helpers (see guest-memory-faults.md) |

Always in the log: `PS5 memory pass` (the packer's time and lock holds), `PS5 memory: guest ...` (packed, swapped,
read back) and `PS5 guest memory faults since the last line` (count, time, lock wait, by kind).

## Stutter trace lines

Frames over `EDEN_NX2_STUTTER_MS` get `Nx2Stutter`; frames over `EDEN_NX2_STUTTER_DETAIL_MS` also get the rest, all
with the same `frame=` number:

| Line | Actor | What it holds |
|---|---|---|
| `Nx2Stutter` | GPU threads | Time by category summed over front, back and VulkanWorker; each one's busy time; pipelines built; JIT blocks compiled; guest memory fault time, all threads and the back thread |
| `Nx2StutterDetail` | GPU threads | Each thread's eight largest zones (ms/calls); the rare sites that ran (count x ms: device memory, staging, buffers, images, collectors, downloads, `Scheduler::Finish`, `store_read`, `guest_warm`); every site run over 2 ms with its thread, length and start (`@+ms` after the previous present) |
| `Nx2StutterHost` | Every named host thread | CPU time in the frame by thread name (`namexN` for a pool), busiest first, then the total. Wall time minus a thread's CPU time is its time waiting or not scheduled |
| `Nx2StutterMemory` | Guest memory layer (PS5) | Faults by kind (`unpack`, `swap_in`, `cold`, `new`: count x ms), their wait for the trim mutex, the back thread's, the longest single fault; the packing pass's lock holds, its longest hold, its waits, packing and swap time; units packed, unpacked, warmed, swapped out and in, and brought back by the warm helpers |
| `Nx2StutterGuest` | Guest threads and cores | The busiest guest threads, the presenting one and those kept 2 ms or more from a core: time on a core (game code, counter polling, hint spin, GPU-cached memory and its read-backs, kernel and SVC count), time ready without a core, waits by kind (ms x count); per core the JIT's time, exits by reason, C++ lookups and blocks compiled |
| `Nx2StutterIo` | Guest file reads | Storage (RomFS) and file reads: count, MiB, time, the longest |

Times land where they end: a guest thread's time on a core when it leaves the core, a wait when it ends, a fault
when it returns. A wait that spans frames counts in the frame it ends in.

## Scripts

- `ps5/tools/stutter-actors.py <log> [from to] [min ms]`: every actor's part, averaged over the frames of at least
  `min ms` (default 100) between `from` and `to` s (default 120-225).
- `ps5/tools/stutter-summary.py <log>`: slow frames between 120 and 225 s from a stutter-trace log.
- `ps5/tools/fault-summary.py <log>`: guest memory faults by kind over the same window.
- `ps5/tools/stutter-faults.py <log>`: for the frames over 100 and 150 ms, how much was texture work and how much
  was guest memory faults.
- `ps5/tools/cpu-samples.py <cpu-samples.bin> <nm listing of the ELF that ran>`.

The GPU profile and the back idle trace inflate what they measure (the back thread looked 93% busy with them,
about 80% in a plain sample).
