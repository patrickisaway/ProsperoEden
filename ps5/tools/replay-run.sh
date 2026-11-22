#!/usr/bin/env bash
# PS5 Lichii - replay a GPU trace on the console (docs/nx2/gpu-trace.md): no game, the same commands every run.
# Prints the frame times from replay/frames.json; build/runs/NAME-eden.txt gets the log.
#   REPLAY_TRACE=<trace's path on the console> ps5/tools/replay-run.sh NAME [debug-env lines...]
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
name=$1; shift
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
host=${PS5_HOST:-192.168.50.115}
ftp="ftp://$host:2121/data/lichii-new"
{ for line in "$@"; do printf '%s\n' "$line"; done; } | curl -s --max-time 10 -T - "$ftp/debug-env.txt"
# REPLAY_SETTINGS="name=value name=value": settings over the defaults (a replay reads no game configuration)
[ -z "${REPLAY_SETTINGS:-}" ] || printf '%s\n' $REPLAY_SETTINGS | curl -s --max-time 10 -T - "$ftp/settings-override.txt"
printf '%s\n' "${REPLAY_TRACE:?the path of the trace on the console}" | curl -s --max-time 10 -T - "$ftp/replay.txt"
cd "$root"
PS5_HOST=$host bash ps5/tools/run.sh "$name" "${REPLAY_SECONDS:-1200}" >/dev/null 2>&1 || true
grep -a '^run \|^crash:\|exit status' "build/runs/$name.out" | head -3
curl -s --max-time 60 -o "build/runs/$name-eden.txt" "$ftp/data/lichii/log/eden_log.txt"
curl -s --max-time 60 -o "build/runs/$name-frames.json" "$ftp/replay/frames.json"
for x in replay.txt quit.txt debug-env.txt settings-override.txt; do
    curl -s --max-time 5 -Q "DELE /data/lichii-new/$x" "ftp://$host:2121/" >/dev/null 2>&1 || true
done
python3 -I - "build/runs/$name-frames.json" <<'PY'
import json, sys
data = json.load(open(sys.argv[1]))["frames"]
frames = [f["ms"] for f in data]
if data and "hash" in data[0]:  # (EDEN_PS5_REPLAY_CAPTURE=1: the pictures, to compare two builds or settings)
    import hashlib
    for first in (0, 150):
        digest = hashlib.sha256("".join(f["hash"] for f in data[first:]).encode()).hexdigest()[:16]
        print(f"pictures {first}-{len(data)}: {digest} ({len(set(f['hash'] for f in data[first:]))} distinct)")
for first in (10, 150):  # (the early frames build pipelines: compare runs on the later ones)
    ms = sorted(frames[first:])
    print(f"frames {first}-{len(frames)}: total {sum(ms)/1000:.2f} s, mean {sum(ms)/len(ms):.2f} ms, "
          f"median {ms[len(ms)//2]:.2f}, 90% {ms[len(ms)*9//10]:.2f}, worst {ms[-1]:.1f}")
PY
