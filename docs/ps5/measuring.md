# Measuring the field

## The test

T-44860 loads from a save in the field (only the field slots are on the console) and a key script
runs the character around a loop: six A presses to get through the menus, a wait, then repeats of
`LS:0,1:5000 LS:1,1:3000 LS:1,0:3000 LS:0,-1:5000 LS:-1,0:3000 W:1000`. The run goes through `ps5/tools/run.sh`
and ends through the title's own shutdown.

Run 240 s and count only 120-225 s. The character often dies around 225 s; after that the scene is quiet and flatters every
number. Figures I reported over 210 s before I noticed this were too good.

On 2026-11-22 the field also changed state at a different moment in each run: about 1 GiB more guest memory backed
(30,000 to 46,000 units a pass) and frames near 34 ms where they had been 26-31, at 150 s in two runs, at 205 s in
one, and not within 240 s in three. It does not follow the frame count. Until what happens on screen is known, compare
field runs only where the passes' unit counts agree, and take frame times from T-4C3F0.

## T-4C3F0: the repeatable one

`ps5/tools/race-run.sh NAME` boots T-4C3F0 and holds A 3 s at a time from the title through a Grand Prix on its first
circuit; the steering assist keeps the kart on the track, so runs differ only by items. The race starts at ~105 s;
measure 100-255 s. Untraced, three runs: median 39.5-41.9 ms, 2-3 frames over 100 ms after 120 s, the same hitches
at the same moments (race start 106-117 s up to ~680 ms, ~110 ms at ~216 s, one of 120-150 ms in 136-159 s). Back
up the T-4C3F0 save first (`0400C3F00006E000`): the Grand Prix writes it.

The circuit's load (80-90 s) is where memory is shortest: direct memory free in over 1,500 holes, the largest under
100 MiB in the worst runs. Three of eleven runs on 2026-11-22 logged `No memory for the ... image` there (8-10 images skipped), and
one of those ended in an abort on the GPU's back thread at 88 s (2026-11-22, not looked into). Discard such a run.

## What to report

From `EDEN_NX2_GUEST_THREAD_STATS=1` ("Frame times over" lines, one per 10 s): frames per 10 s, median, 90%, 99%
and the count over 100 ms, weighted by frames over the window. Two runs a side at least: the character meets different
monsters and takes different turns, so single runs differ by a few frames over 100 ms either way.

Baseline on 2026-11-18 (PS5_Lichii ea55433899, PS5_Mesa 75238ae4db3): about 23.5 fps, median 38.6 ms, 99% under
about 100 ms, about 26 frames over 100 ms in 100 s.

## Traps

- **Reading the clock is expensive on the console.** Two `steady_clock::now()` calls in
  `TextureCache::RefreshContents` (thousands of calls a frame) took the median from 41 to 54 ms. Time only what runs
  a few times a frame, or count instead.
- **A write and rename on `/data` stops every file operation for ~2 s**, on every thread: the GPU thread opening a
  texture store file waited that long while another thread saved a 16 KiB file. Writing on another thread is not
  enough; save at session end.
- **The stutter trace costs a few ms a frame** (median 42-44 ms with it, 38-39 without): compare traced runs with
  traced runs.
- **Environment switches read before `main` do not see `debug-env.txt`**, which the title applies in `main`.
  A static initialiser that calls `getenv` gets nothing; read at first use.
