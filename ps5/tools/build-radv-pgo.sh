#!/usr/bin/env bash
# PS5 Lichii - RADV built for profile-guided optimisation (docs/ps5/pgo.md), with PS5_Vulkan's own options
# (tools/build-radv.sh release) and its host mesa_clc:
#   ps5/tools/build-radv-pgo.sh gen    an instrumented archive, .deps/radv-pgo-gen/lib/ (PS5_PGO=gen links it)
#   ps5/tools/build-radv-pgo.sh use    built with .deps/ps5-pgo/lichii.profdata, .deps/radv-pgo-use/lib/
# The Mesa fork is ../PS5_Mesa at the revision .deps/radv-release/PROVENANCE.txt names.
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
mode=${1:?gen or use}
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
vulkan="$root/../PS5_Vulkan"
sdk="$root/.deps/native/ps5-payload-sdk"
revision=$(sed -n 's/^revision: //p' "$root/.deps/radv-release/PROVENANCE.txt")
source_tree="$root/.deps/radv-pgo-src"
if [[ $(cat "$source_tree/.revision" 2>/dev/null) != "$revision" ]]; then
    mkdir -p "$source_tree"
    git -C "$root/../PS5_Mesa" archive "$revision" | tar -x -C "$source_tree"
    printf '%s\n' "$revision" > "$source_tree/.revision"
fi
case $mode in
    gen) flags="-fprofile-generate" ;;
    use)
        # (under a name from its contents: a new profile changes the compile commands, so meson rebuilds)
        used="$root/.deps/ps5-pgo/use-$(sha256sum "$root/.deps/ps5-pgo/lichii.profdata" | cut -c1-12).profdata"
        [[ -f $used ]] || cp "$root/.deps/ps5-pgo/lichii.profdata" "$used"
        flags="-fprofile-use=$used -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin" ;;
    *) echo "usage: build-radv-pgo.sh gen|use" >&2; exit 2 ;;
esac
# (both builds at the same depth: the profile names static functions by their source path as compiled)
build="$root/.deps/radv-pgo-$mode/build"
export PATH="$vulkan/.deps/work/radv-clc-bin:$PATH"
constants="$root/.deps/radv-pgo-$mode/constants.ini"
mkdir -p "$(dirname "$build")/lib"
printf "[constants]\nsdk = '%s'\n" "$sdk" > "$constants"
if [[ ! -f $build/build.ninja ]]; then
    meson setup "$build" "$source_tree" --cross-file "$constants" --cross-file "$vulkan/tooling/radv/ps5-cross.ini" \
        -Dvulkan-drivers=amd -Dgallium-drivers= -Dplatforms= -Dradv-winsys=ps5 -Dllvm=disabled -Damd-use-llvm=false \
        -Dvideo-codecs= -Dbuildtype=debugoptimized -Db_ndebug=true -Dglx=disabled -Degl=disabled -Dgbm=disabled \
        -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dzstd=disabled \
        -Dzlib=enabled --force-fallback-for=zlib -Dexpat=disabled -Dxmlconfig=disabled -Dshader-cache=enabled \
        -Dbuild-tests=false -Dvulkan-layers= -Dtools= -Dmesa-clc=system -Dradv-build-id="$revision" \
        -Dc_args="$flags" -Dcpp_args="$flags" -Dc_link_args="-L$root/.deps/ps5-profile-rt" \
        -Dcpp_link_args="-L$root/.deps/ps5-profile-rt" > "$build.setup.log" 2>&1 || { tail -20 "$build.setup.log" >&2; exit 1; }
else
    meson configure "$build" -Dc_args="$flags" -Dcpp_args="$flags" > "$build.setup.log" 2>&1
fi
ninja -C "$build" src/amd/vulkan/libvulkan_radeon.a > "$build.log" 2>&1 ||
    { grep -E "error|FAILED" "$build.log" | head -20 >&2; exit 1; }
cp "$build/src/amd/vulkan/libvulkan_radeon.a" "$(dirname "$build")/lib/libvulkan_radeon.ps5.a"
echo "==> RADV ($mode) at ${revision:0:12}: $(dirname "$build")/lib/libvulkan_radeon.ps5.a"
