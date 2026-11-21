#!/usr/bin/env bash
# PS5 Lichii - one run on the console: upload what changed in dist/PPSA99010, launch it through the control
# payload (PS5_Vulkan's run-title.py, which checks the console runs nothing first), capture klog until the title's
# shutdown, exit or a crash (symbolised against the linked ELF).
#
#   PS5_HOST=<address> ps5/tools/run.sh NAME [SECONDS]      klog in build/runs/NAME.log, summary in NAME.out
#
# A run that reaches its time ends through the title's own shutdown: /data/lichii-new/quit.txt.
# SPDX-License-Identifier: GPL-3.0-or-later
set -uo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
name=${1:?name} seconds=${2:-240}
vulkan="$root/../PS5_Vulkan"
cd "$root"
mkdir -p build/runs
python3 "$vulkan/tools/deploy-title-folder.py" --always eboot.bin dist/PPSA99010 | tail -1
# At SECONDS a timer writes quit.txt; the run is over at the title's "shutting down" line, and the title is given two
# minutes to finish its shutdown and exit on its own. run-title's kill is only the watchdog for a hang.
python3 - "$vulkan/tools" PPSA99010 "$seconds" "build/runs/$name.log" build/ps5/bin/link/llvm-pie.elf \
    > "build/runs/$name.out" 2>&1 <<'PY'
import importlib.util, io, sys, threading
from ftplib import FTP
tools, title, seconds, output, elf = sys.argv[1], sys.argv[2], float(sys.argv[3]), sys.argv[4], sys.argv[5]
sys.path.insert(0, tools)
import ps5_console
spec = importlib.util.spec_from_file_location("run_title", f"{tools}/run-title.py")
run_title = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run_title)

def quit_title():
    s = ps5_console.load_settings()
    with FTP() as f:
        f.connect(s["host"], s["ftp_port"], timeout=15)
        f.login(s["ftp_user"], s["ftp_password"] or "codex")
        f.storbinary("STOR /data/lichii-new/quit.txt", io.BytesIO(b"quit\n"))
    print(f"quit.txt written at {seconds:.0f} s: the title shuts down", flush=True)

timer = threading.Timer(seconds, quit_title)
timer.daemon = True
timer.start()
run_title.run_title(title, r"\[Lichii\] (shutting down|exit status|stopped by|load: [1-9])|CRASH|Unhandled",
                    seconds + 240, output, (), r"\[Lichii\]|CRITICAL|Critical|crash|fault", elf, exit_grace=120.0)
timer.cancel()
PY
tail -25 "build/runs/$name.out"
