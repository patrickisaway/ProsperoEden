#!/usr/bin/env bash
# Builds and runs pack_test.cpp on the host against the PS5 block of src/common/host_memory.cpp (needs libzstd).
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
awk 'NR>=41 && /^#ifdef __PROSPERO__/{on=1} on{print} on && /^} \/\/ namespace Common$/{getline; print; exit}' \
    "$here/../../../src/common/host_memory.cpp" | sed 's/uc->uc_mcontext.mc_rip/uc->uc_mcontext.gregs[REG_RIP]/' >"$out/block.inc"
clang++ -std=c++20 -O1 -g -fsanitize=undefined -DFMT_HEADER_ONLY -I"$here/inc" -I"$out" -I"$here/../../../src" "$here/pack_test.cpp" -o "$out/pack_test" -lpthread -lzstd
# Twice over one swap store: the second run finds there what the first wrote.
export XDG_CACHE_HOME="$out/cache"
mkdir -p "$XDG_CACHE_HOME"
EDEN_PS5_PREFETCH=1 "$out/pack_test"
EDEN_PS5_PREFETCH=1 "$out/pack_test"
