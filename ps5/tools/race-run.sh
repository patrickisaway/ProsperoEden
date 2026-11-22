#!/usr/bin/env bash
# PS5 Lichii - T-4C3F0's scripted race, the repeatable hitch test: from the title, L+R and A, then A held 3 s
# at a time through the menus (Grand Prix, the first character), and on through the race (accelerate; the game's steering assist keeps the
# kart on the track). The race starts at about 105 s. Writes build/runs/NAME-eden.txt and prints the frame-time lines.
#   RACE_GAME=<path on the console> ps5/tools/race-run.sh NAME [SECONDS] [debug-env lines...]     (e.g. EDEN_NX2_STUTTER_TRACE=1)
# A Grand Prix writes the T-4C3F0 save: RACE_SAVE=<a backup's Play/account.sav> puts it back before the run, so every run
# starts from the same save.
set -euo pipefail
name=$1; seconds=${2:-260}; shift 2 || shift $#
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
host=${PS5_HOST:-192.168.50.115}
ftp="ftp://$host:2121/data/lichii-new"
if [ -n "${RACE_SAVE:-}" ]; then
    curl -s --max-time 60 -T "$RACE_SAVE" \
        "ftp://$host:2121/data/lichii-new/data/lichii/nand/user/save/0000000000000000/388D0F00D51036CE5D70C5C9AD927D46/0400C3F00006E000/Play/account.sav"
fi
# (L+R and A in turn until ~52 s: the world map and the title sometimes wait for L+R, the controller prompt; then A
# alone, before the character select, where L and R would move the cursor)
keys="W:30000 $(for i in $(seq 6); do printf 'L+R:300 W:1500 A:300 W:1500 '; done)$(for i in $(seq ${RACE_HOLDS:-68}); do printf 'A:3000 W:150 '; done)"
printf '%s\n' "$keys" | curl -s --max-time 10 -T - "$ftp/game-keys.txt"
{ printf 'EDEN_NX2_GUEST_THREAD_STATS=1\n'; for line in "$@"; do printf '%s\n' "$line"; done; } |
    curl -s --max-time 10 -T - "$ftp/debug-env.txt"
printf '%s\n' "${RACE_GAME:?the path of the game on the console}" | curl -s --max-time 10 -T - "$ftp/launch.txt"
cd "$root"
PS5_HOST=$host bash ps5/tools/run.sh "$name" "$seconds" >/dev/null 2>&1 || true
grep -a '^run \|^crash:' "build/runs/$name.out" | head -3
curl -s --max-time 60 -o "build/runs/$name-eden.txt" "$ftp/data/lichii/log/eden_log.txt"
for x in game-keys.txt launch.txt quit.txt debug-env.txt; do
    curl -s --max-time 5 -Q "DELE /data/lichii-new/$x" "ftp://$host:2121/" >/dev/null 2>&1 || true
done
grep -a 'Frame times over' "build/runs/$name-eden.txt" |
    sed 's/^\[ *\([0-9]*\)\.[0-9]*\].*: \([0-9]*\) frames, median \([0-9]*\) ms.*worst \([0-9]*\) ms; \([0-9]*\) over 50 ms, \([0-9]*\) over 100.*/\1s: median \3, worst \4, >100 ms \6/'
