# GPU trace replay on the console

Lichii's GPU trace ([../nx2/gpu-trace.md](../nx2/gpu-trace.md)) records what the emulated GPU consumed over a
window and replays it with no game. On the console it is the A/B for the GPU threads: the same commands every run,
so a 1% change shows, where a live run cannot separate anything under about 5%.

## Record

    FIELD_LOOPS=150 FIELD_GAME=<game> ps5/tools/field-run.sh NAME 3000 \
        EDEN_NX2_GPU_TRACE=/data/lichii-new/trace EDEN_NX2_GPU_TRACE_PRESENTS=300

then, once the scene is on screen, create `/data/lichii-new/trace/record.now` over FTP. `race-run.sh` takes the same
two variables (`RACE_HOLDS=900` keeps the keys going).

- **The picture freezes while the snapshot is written**: 12-25 minutes for the 3.7-3.9 GB of guest memory the GPU
  can reach (about 2 GB on disk). The game then runs slowly for the 300 presents (about 150 s) and the trace is done
  at the log's `GPU trace: wrote ... (300 presents`.
- Give the run a time far beyond that (3000 s) and end it with `quit.txt` after the `wrote` line. A shutdown that
  is already pending when the snapshot ends gives a trace with 0 presents.
- Traces hold game data: they stay on the console, never in the repository.

## Replay

    REPLAY_TRACE=/data/lichii-new/trace/<trace> ps5/tools/replay-run.sh NAME [debug-env lines...]

The title sees `/data/lichii-new/replay.txt` (the trace's path), skips the menu and the game, replays through its
own window and driver and exits; each present's time lands in `replay/frames.json`. A run takes about 55 s.

The script prints two windows. Compare runs on **frames 150-300**: a replay starts with no compiled pipelines
(about 800 are built in the first half), which the early frames pay for.

Measured on 2026-11-21, the field trace, same build twice: 5.87 s and 5.87 s, median 38.55 and 38.25 ms, the live
field's median.

## What it measures, and what it does not

- The GPU front and back threads and the Vulkan worker, flat out: the cost of a frame's commands. The profilers
  work in a replay (`EDEN_NX2_GPU_PROFILE=1`, `EDEN_PS5_CPU_SAMPLE=44,7`, `EDEN_NX2_BACK_IDLE_TRACE=1`,
  `EDEN_NX2_FAST_DRAW_VERIFY=1`); compare profiled runs with profiled runs.
- Not the guest: no JIT, no game threads, none of their timing. The front waits for the back more than in a game
  (every acquire drains, and the recorded maps wait).
- Not the hitches: guest memory is not packed during a replay, and nothing loads.
- A lever that wins in a replay still gets a live run before it counts. **It usually will not carry over**: the live
  frame follows the game's threads ([critical-path.md](critical-path.md)), and a replay has none.
- `REPLAY_SETTINGS="name=value ..."` sets settings over the defaults (a replay reads no game configuration).
  `EDEN_PS5_REPLAY_CAPTURE=1` writes each frame's picture and hash; a present the renderer does not composite is
  left out. Not yet seen to complete on the console.
- Timings from a replay on a PC say nothing about the console. A PC replay is for the picture (frame hashes, same
  build and driver only) and for a debugger.

## What the first replays showed (the field, 2026-11-21)

- The back thread works about 29 ms of each 38 ms frame; the front waits for it about 60% of the time (acquires
  39%, maps 17%, fence releases 6%); the Vulkan worker is idle 89%.
- The back's time is flat: no function above 8% in a 1 kHz sample.
- Only 26% of draws took the delta path. The last break before a full draw, per frame: a report (`0x6c3`) ~230,
  the macro engine's memory address (`0x155`) ~160, a shader's register count (`0x853`, `0x813`) ~80. With
  Lichii #2394 and #974 ported, 43% of draws qualify and the verify mode found 0 mismatches in 149,272 draws,
  for about 1% of frame time (5.87 to 5.80 s): the draws that moved were already cheap.
