#!/usr/bin/env bash
# PS5 Lichii - T-44860's scripted field run (docs/ps5/measuring.md): six A presses through the menus into the field
# save, then the character runs a loop. Writes build/runs/NAME-eden.txt and prints the frame-time lines; count 120-225 s.
#   FIELD_GAME=<path on the console> ps5/tools/field-run.sh NAME [SECONDS] [debug-env lines...]
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
name=$1; seconds=${2:-240}; shift 2 || shift $#
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
host=${PS5_HOST:-192.168.50.115}
ftp="ftp://$host:2121/data/lichii-new"
keys="W:25000 $(for i in $(seq 6); do printf 'A:200 W:5000 '; done)W:50000 $(for i in $(seq ${FIELD_LOOPS:-12}); do printf 'LS:0,1:5000 LS:1,1:3000 LS:1,0:3000 LS:0,-1:5000 LS:-1,0:3000 W:1000 '; done)"
printf '%s\n' "$keys" | curl -s --max-time 10 -T - "$ftp/game-keys.txt"
{ printf 'EDEN_NX2_GUEST_THREAD_STATS=1\n'; for line in "$@"; do printf '%s\n' "$line"; done; } |
    curl -s --max-time 10 -T - "$ftp/debug-env.txt"
printf '%s\n' "${FIELD_GAME:?the path of the game on the console}" | curl -s --max-time 10 -T - "$ftp/launch.txt"
cd "$root"
PS5_HOST=$host bash ps5/tools/run.sh "$name" "$seconds" >/dev/null 2>&1 || true
grep -a '^run \|^crash:' "build/runs/$name.out" | head -3
curl -s --max-time 60 -o "build/runs/$name-eden.txt" "$ftp/data/lichii/log/eden_log.txt"
for x in game-keys.txt launch.txt quit.txt debug-env.txt; do
    curl -s --max-time 5 -Q "DELE /data/lichii-new/$x" "ftp://$host:2121/" >/dev/null 2>&1 || true
done
grep -a 'Frame times over' "build/runs/$name-eden.txt" |
    sed 's/^\[ *\([0-9]*\)\.[0-9]*\].*: \([0-9]*\) frames, median \([0-9]*\) ms.*worst \([0-9]*\) ms; \([0-9]*\) over 50 ms, \([0-9]*\) over 100.*/\1s: \2 frames, median \3, worst \4, >100 ms \6/'
