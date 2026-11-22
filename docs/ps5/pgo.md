# Profile-guided optimisation

The GPU threads' time is flat (no function above 8%, [gpu-replay.md](gpu-replay.md)), so the lever is the compiler's:
tell it which paths run, from runs on the console. The profile holds execution counts of the emulator's own
functions and no game data, but it stays out of the repository: it matches one source revision.

## The profile runtime

The console's clang target asks for `libclang_rt.profile_nosubmission.a`, which the payload SDK does not ship. It is LLVM's own
`compiler-rt/lib/profile` (the tag of the host's clang), built with `prospero-clang` into `.deps/ps5-profile-rt/`:
every file but the AIX, Darwin, Fuchsia, GPU, ROCm, Windows and GCDA ones and `InstrProfilingPlatformOther.c`;
`InstrProfilingPlatformLinux.c` with its build-id note section turned off; and a stub for `procctl`, which the
console lacks.

## Collect

    PS5_PGO=gen ps5/tools/build.sh        # build/ps5-pgo-gen, and dist/ gets the instrumented title

Run the replays and a live run of each test with it ([measuring.md](measuring.md)). The title never reaches
`exit()` (it asks the shell to close it), so `main` writes the counters itself at its end; every run merges into
`/data/lichii-new/pgo/lichii-<hash>_0.profraw`. The instrumented title is about a sixth slower.

    llvm-profdata merge -o .deps/ps5-pgo/lichii.profdata <the .profraw>

## Use

Any other `ps5/tools/build.sh` uses `.deps/ps5-pgo/lichii.profdata` when it is there (`PS5_PGO=off` ignores it).

## The driver

RADV is linked into the title, so it takes the same profile: `ps5/tools/build-radv-pgo.sh gen` builds an
instrumented archive (`PS5_PGO=gen` links it when it is there), `... use` builds one with the merged profile, which
every other build then links instead of `.deps/radv-release`. Both use PS5_Vulkan's options and its host
`mesa_clc`, and the Mesa revision `.deps/radv-release/PROVENANCE.txt` names. The driver's commands run on the
Vulkan worker thread, which is idle 88% of the time in the field: expect little from it.

Collect again after a Lichii merge or a large change: functions whose code changed lose their profile.

## Measured (2026-11-21, PS5 Pro)

Profile from the field replay, a live field run and a live race (the race replay runs out of memory, below).

| Test | Before | With the profile |
|---|---|---|
| Field replay, frames 150-300 | 5.80 s, median 38.2 ms | 5.15 and 5.10 s, median 33.6 and 33.2 ms (-12%) |
| Field live, median per 10 s window (one run a side) | 34-45 ms, 201-281 frames | 30-38 ms, 241-326 frames |
| Race live, median (two runs) | 39.5-40.3 ms | about 38.3 ms |
| Race live, frame generation off (one run) | — | about 36.7 ms |

Frame generation costs the game about 1.5 ms a frame in the race (38.3 against 36.7 ms); with it on the log shows
25-27 game frames and 33-35 generated ones a second.

Open: the race trace does not replay. The title aborts about 29 s in with `No memory for the ... image`: the replay
keeps every snapshot blob in memory beside the guest memory it fills from them.
