#!/usr/bin/env bash
# PS5 Lichii - link the title and lay out its folder: the link and packaging of PS5_VulkanTemplate's
# ps5/tools/link-title.sh (PS5_Vulkan's RADV release archive and link recipe, its CRT, its native tool, its libc.prx),
# fed by CMake instead of a list of objects.
#
#   link-title.sh PS5_VULKAN_DIR SDK RADV_ARCHIVE -- <CMake's link command line>
#
# ps5/CMakeLists.txt sets it as lichii-ps5's RULE_LAUNCH_LINK, so CMake hands over its whole link line: the
# compiler, the frontend's objects, every static library of Lichii and its packages, and -o <output>. Only the
# objects, the archives and the output are kept; the recipe brings the console's libraries. The result: <output>
# (the linked ELF, for symbols and crash reports) and dist/<title ID>/ (eboot.bin, sce_sys, sce_module/libc.prx).
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
[[ -n ${LINK_TRACE:-} ]] && set -x
vulkan=$1 sdk=$2 archive=$3
shift 3
[[ ${1:-} == -- ]] && shift
shift   # (the compiler driver)
inputs=() output=
while (( $# )); do
    case $1 in
        -o) output=$2; shift ;;
        */libz.a) ;;   # (zlib is in RADV's archive, which is linked whole: one copy)
        *.o | *.obj | *.a) inputs+=("$1") ;;
        *) ;;   # (driver flags, -l and -Wl options: the recipe and the SDK bring the console's own libraries)
    esac
    shift
done
[[ -n $output ]] || { echo "link-title.sh: no -o in the link line" >&2; exit 2; }
ps5=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
root=$(dirname "$ps5")
work="$(dirname "$output")/link"
tool="$vulkan/build/host/ps5-native-tool"
native="$vulkan/tooling/native"
param="$ps5/sce_sys/param.json"
for file in "$archive" "$tool" "$param" "$sdk/bin/prospero-lld" "$vulkan/tools/radv-link.sh" "$vulkan/runtime/libc.prx"; do
    [[ -e $file ]] || { echo "link-title.sh: missing $file" >&2; exit 2; }
done
mkdir -p "$work/obj" "$work/stubs"
cc() { PS5_PAYLOAD_SDK="$sdk" sh "$vulkan/tooling/prospero-clang18" "$@"; }

cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$native/app_crt.cpp" -o "$work/obj/app_crt.o"
stub() {   # RADV calls AGC, for which the SDK has no link stubs
    local library=$1 source=$2
    cc -std=c11 -O2 -fPIC -c "$vulkan/$source" -o "$work/obj/${library}_stub.o"
    "$sdk/bin/prospero-lld" --shared -soname "${library}.prx" -o "$work/stubs/${library}.so" "$work/obj/${library}_stub.o"
}
stub libSceAgc vendor/ps5/sdk/stubs/agc_canary_link_stub.c
stub libSceAgcDriver vendor/ps5/sdk/stubs/agc_driver_canary_link_stub.c

source "$vulkan/tools/radv-link.sh"
radv_link_recipe "$vulkan" "$sdk" "$archive" || exit 2
# (an instrumented build, build.sh: its objects name the profile runtime, found here)
[[ -n ${PS5_PGO_RUNTIME:-} ]] && radv_link_flags+=(-L "$(dirname "$PS5_PGO_RUNTIME")")
if grep -q " T ps5_localeconv$" <<<"$("$sdk/bin/llvm-nm" --defined-only "$sdk/target/lib/libps5platform.a" 2>/dev/null)" &&
        [[ " ${radv_link_flags[*]} " != *" --defsym=localeconv=ps5_localeconv "* ]]; then
    printf '{\n    local:\n        localeconv;\n};\n' > "$work/localeconv-local.map"
    radv_link_flags+=(--defsym=localeconv=ps5_localeconv --version-script "$work/localeconv-local.map")
fi
# Lichii's own uses of libc functions the console lacks or refuses, bound to the platform layer as the recipe binds
# RADV's (local, so nothing is exported). ps5/src/libc_gaps.c has the ones the platform layer lacks.
for name in getpwuid memccpy if_nametoindex getnameinfo isatty setsid; do
    radv_link_flags+=("--defsym=$name=ps5_$name")
done
printf '{\n    local:\n        getpwuid;\n        memccpy;\n        if_nametoindex;\n        timegm;\n        getresuid;\n        getresgid;\n        getnameinfo;\n        isatty;\n        setsid;\n        pathconf;\n        vfork;\n        _setjmp;\n        _longjmp;\n        ___mb_cur_max;\n        chown;\n};\n' \
    > "$work/lichii-local.map"
radv_link_flags+=(--version-script "$work/lichii-local.map")
# One group for Lichii's archives and the recipe's (they need each other in both directions); lld refuses nested
# groups, so the recipe's own group markers go.
recipe_inputs=()
for input in "${radv_link_inputs[@]}"; do
    case $input in --start-group | --end-group) ;; *) recipe_inputs+=("$input") ;; esac
done
exported() {   # every name the modules a title loads export
    for library in "$sdk"/target/lib/*.so "$work/stubs/libSceAgc.so" "$work/stubs/libSceAgcDriver.so"; do
        case ${library##*/} in libkernel_sys.so | libScePosixForWebKit.so) continue ;; esac
        "$sdk/bin/llvm-nm" -D --defined-only "$library" 2>/dev/null | awk '{ print $NF }'
    done | sort -u
}
link() {
    "$sdk/bin/prospero-lld" "${radv_linker_script[@]}" --eh-frame-hdr "${radv_link_flags[@]}" \
        --version-script "$native/app-symbols.map" --exclude-libs=ALL --gc-sections --error-limit=0 \
        -e _start -o "$work/llvm-pie.elf" -Map="$work/llvm-pie.map" "$@" \
        "$work/obj/app_crt.o" --start-group "${inputs[@]}" "${recipe_inputs[@]}" --end-group \
        "$work/stubs/libSceAgc.so" "$work/stubs/libSceAgcDriver.so" \
        --as-needed "$sdk"/target/lib/*.so
}
link
# A weak reference nothing defines (zstd's tracing hooks, ZSTD_trace_*) is a dynamic import the native tool refuses;
# it means "absent": bound to 0, as Hookshot's PS5 link does.
weak=$(comm -23 <("$sdk/bin/llvm-nm" -D --undefined-only "$work/llvm-pie.elf" | awk '$1 == "w" { sub(/@.*/, "", $2); print $2 }' | sort -u) \
    <(exported))
if [[ -n $weak ]]; then
    printf -- '--defsym=%s=0\n' $weak > "$work/weak.rsp"
    link "@$work/weak.rsp"
fi
null_imports=$(comm -23 \
    <("$sdk/bin/llvm-nm" -D --undefined-only "$work/llvm-pie.elf" | awk '$1 == "U" { sub(/@.*/, "", $2); print $2 }' | sort -u) \
    <(for library in "$sdk"/target/lib/*.so "$work/stubs/libSceAgc.so" "$work/stubs/libSceAgcDriver.so"; do
        case ${library##*/} in libkernel_sys.so | libScePosixForWebKit.so) continue ;; esac
        "$sdk/bin/llvm-nm" -D --defined-only "$library" 2>/dev/null | awk '{ print $NF }'
    done | sort -u))
if [[ -n $null_imports ]]; then
    echo "link-title.sh: imports that no module a title loads exports (null at run time): ${null_imports//$'\n'/ }" >&2
    echo "link-title.sh: bind them to the platform layer (PS5_Vulkan's tools/radv-link.sh)" >&2
    exit 1
fi
"$tool" link --in "$work/llvm-pie.elf" --out "$work/eboot.elf" \
    --stub-dir "$sdk/target/lib" --stub "$work/stubs/libSceAgc.so" --stub "$work/stubs/libSceAgcDriver.so" \
    --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf

title_id=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "$param")
app="$root/dist/$title_id"
mkdir -p "$app/sce_sys" "$app/sce_module"
"$tool" self --sign --in "$work/eboot.elf" --out "$app/eboot.bin" --magic 0x1D3D154F
"$tool" self --inspect --file "$app/eboot.bin" > /dev/null
cp "$param" "$ps5/sce_sys/icon0.png" "$app/sce_sys/"
# The menu's document, stylesheet, fonts and images (ps5/menu/ui), read from the app folder at run time
rm -rf "$app/ui"
cp -r "$ps5/menu/ui" "$app/ui"
# MihawkGen's network, read from the title's own folder (Vulkan::MihawkGenChain).
if [[ -n ${PS5_LICHII_MIHAWKGEN:-} && -f $PS5_LICHII_MIHAWKGEN/framegen/models/network.fgw ]]; then
    mkdir -p "$app/mihawkgen"
    cp "$PS5_LICHII_MIHAWKGEN/framegen/models/network.fgw" "$app/mihawkgen/network.fgw"
fi
(cd "$vulkan/runtime" && sha256sum --check --strict --quiet libc.prx.sha256)
cp "$vulkan/runtime/libc.prx" "$app/sce_module/libc.prx"
cp "$work/llvm-pie.elf" "$output"
revision=$(sed -n 's/^revision: //p' "$(dirname "$(dirname "$archive")")/PROVENANCE.txt" 2>/dev/null || true)
printf '==> %s: %s (eboot.bin %s bytes; RADV %s)\n' "$title_id" "$app" "$(stat -c %s "$app/eboot.bin")" "${revision:0:11}"
