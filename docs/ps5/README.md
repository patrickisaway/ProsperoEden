# PS5 port: findings

What I measured on the PS5 Pro while bringing T-44860 (NX2) to a steady frame rate, one topic a file.
Each file is short on purpose: add to the one a finding belongs to, or start a new one, and list it here.

Games are named by a code made from their program id: `T-`, the id's second digit, then digits 5 to 8, so
`0400486024DEC000` is T-44860. The guest console is NX2, its predecessor NX1.

| File | What it holds |
|---|---|
| [lichii-merge-2026-11-21.md](lichii-merge-2026-11-21.md) | The merge of Lichii nx2 past build-366: what changed for the console, numbers, and the title-screen crash it turned up |
| [levers.md](levers.md) | Every lever so far: done, dropped and left to do |
| [fritchii-v6.1-review.md](fritchii-v6.1-review.md) | What to cherry-pick from Fritchii v6.1, what to leave, and what in it breaks other games |
| [jit-warmup.md](jit-warmup.md) | JIT warm-up from last session's blocks, per core (Lichii #1225): T-4C3F0 numbers, memory |
| [jit-shared-cache.md](jit-shared-cache.md) | One JIT code cache for all cores (Lichii #2101): what broke on the console, what to try next |
| [fritchii-picks.md](fritchii-picks.md) | The Fritchii changes taken onto Lichii: files, off switches, what to do on a Lichii merge |
| [critical-path.md](critical-path.md) | What the frame waits for: the delay test and the frame trace, the JIT's plain tables and fastmem window, and which thread sets the frame in each game |
| [kernel-calls.md](kernel-calls.md) | **The rule for anything that maps memory on the console: map freely, unmap rarely, do it in big ranges.** What each call costs (map, protect, unmap, reserve), and what follows for the window, faults and the packer |
| [gpu-replay.md](gpu-replay.md) | GPU trace replay on the console: recording, replaying, what it measures, the first findings |
| [pgo.md](pgo.md) | Profile-guided optimisation: the profile runtime for the console, collecting, using |
| [measuring.md](measuring.md) | The field test, the numbers to report, and the traps in measuring |
| [diagnostics.md](diagnostics.md) | The switches and the summary scripts |
| [gpu-thread.md](gpu-thread.md) | Why the average sits near 38 ms a frame |
| [texture-cache.md](texture-cache.md) | Texture churn, the driver's memory report, the BC7 store and its read-ahead |
| [guest-memory-faults.md](guest-memory-faults.md) | What the slow frames wait for: packed and swapped guest memory |
| [dead-ends.md](dead-ends.md) | What I tried that did not help, and why |
| [overlay-and-frame-generation.md](overlay-and-frame-generation.md) | The performance overlay, MihawkGen and the 60 fps target: what was added and what is untested |
