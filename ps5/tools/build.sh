#!/usr/bin/env bash
# PS5 Lichii - cross-build Lichii for the console: the pinned payload SDK, the console's FFmpeg, OpenSSL and zlib from
# pacbrew, then Lichii's own CMake with ps5/cmake/ps5-toolchain.cmake into build/ps5. Lichii's other dependencies come
# from its CPM packages, built from source for the console.
#
#   ps5/tools/build.sh [targets...]      default: the emulator's libraries
#
# RADV is linked from .deps/radv-release, built from my Mesa fork at 28dd4221551 or later (its memory budget counts
# the whole pool and every free 2 MiB piece of it, which the texture cache plans from):
#   cd ../PS5_Vulkan && PS5_MESA_REVISION=<revision> bash tools/build-radv.sh release
#   then copy its .deps/native/radv-release to .deps/radv-release here
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$root"
sdk=$(bash ps5/tools/setup-sdk.sh)
prefix="$root/.deps/ps5-prefix"
bash ps5/tools/build-ffmpeg.sh "$sdk" "$prefix"

# OpenSSL 3.5 and zlib built for the console by ps5-payload-dev's pacbrew (v0.40.2)
pacbrew="$root/.deps/pacbrew/opt/ps5-payload-sdk/target/user/homebrew"
if [[ ! -f $pacbrew/lib/libcrypto.a ]]; then
    archive="$root/.deps/downloads/ps5-payload-dev-pacbrew-0.40.2.tar.gz"
    [[ -f $archive ]] || curl -fL --retry 5 -o "$archive" \
        https://github.com/ps5-payload-dev/pacbrew-repo/releases/download/v0.40.2/ps5-payload-dev.tar.gz
    echo "a85f65de418a8e6a898c6c3e3c870d50fff7618a200e4dd59ea9692af6ecec4d  $archive" | sha256sum -c --quiet
    mkdir -p "$root/.deps/pacbrew"
    tar -xzf "$archive" -C "$root/.deps/pacbrew"
fi
for lib in libssl.a libcrypto.a libz.a; do cp -u "$pacbrew/lib/$lib" "$prefix/lib/"; done
mkdir -p "$prefix/include"
cp -ru "$pacbrew/include/openssl" "$prefix/include/"
cp -u "$pacbrew/include/zlib.h" "$pacbrew/include/zconf.h" "$prefix/include/"

export PS5_PAYLOAD_SDK="$sdk" PS5_LICHII_DEPS="$prefix"
export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig" PKG_CONFIG_PATH= PKG_CONFIG_SYSROOT_DIR=
# MihawkGen's frame generation, built from the checkout beside this repository at the revision the port was made
# against (PS5_MIHAWKGEN names another; without one the title has the built-in generator only).
mihawkgen="${PS5_MIHAWKGEN:-$root/../PS5_MihawkGen}"
mihawkgen_revision=c57232a9f16bcb6df5fe07c9bb631518f2b1cc0e
if [[ $(git -C "$mihawkgen" rev-parse HEAD 2>/dev/null) != "$mihawkgen_revision" ]]; then
    echo "note: no PS5_MihawkGen at $mihawkgen_revision in $mihawkgen: building without MihawkGen" >&2
    mihawkgen=
fi
export PS5_LICHII_MIHAWKGEN="$mihawkgen"
build="$root/build/ps5"
# Profile-guided optimisation (docs/ps5/pgo.md). PS5_PGO=gen builds an instrumented title in build/ps5-pgo-gen and
# puts it in dist/ (run it, fetch its .profraw files, merge them into .deps/ps5-pgo/lichii.profdata); any other
# build uses that profile when the file is there.
pgo_link=()
# RADV: the release archive, or ps5/tools/build-radv-pgo.sh's for the same mode when it has been built
radv="$root/.deps/radv-release/lib/libvulkan_radeon.ps5.a"
flags="-fno-omit-frame-pointer -ffunction-sections -fdata-sections -march=znver2"
profile="$root/.deps/ps5-pgo/lichii.profdata"
if [[ ${PS5_PGO:-} == gen ]]; then
    build="$root/build/ps5-pgo-gen"
    flags+=" -fprofile-generate"
    # (the console target's objects name the runtime themselves, as libclang_rt.profile_nosubmission.a)
    [[ -f $root/.deps/radv-pgo-gen/lib/libvulkan_radeon.ps5.a ]] && radv="$root/.deps/radv-pgo-gen/lib/libvulkan_radeon.ps5.a"
    export PS5_PGO_RUNTIME="$root/.deps/ps5-profile-rt/libclang_rt.profile_nosubmission.a"
    pgo_link=(-DCMAKE_EXE_LINKER_FLAGS="-L$root/.deps/ps5-profile-rt")
    [[ -f $PS5_PGO_RUNTIME ]] || { echo "build.sh: no $PS5_PGO_RUNTIME (docs/ps5/pgo.md)" >&2; exit 2; }
elif [[ -f $profile && ${PS5_PGO:-} != off ]]; then
    # (under a name from its contents: a new profile changes every compile command, so everything is rebuilt)
    used="$root/.deps/ps5-pgo/use-$(sha256sum "$profile" | cut -c1-12).profdata"
    [[ -f $used ]] || cp "$profile" "$used"
    profile=$used
    [[ -f $root/.deps/radv-pgo-use/lib/libvulkan_radeon.ps5.a ]] && radv="$root/.deps/radv-pgo-use/lib/libvulkan_radeon.ps5.a"
    flags+=" -fprofile-use=$profile -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin"
fi
cmake -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$root/ps5/cmake/ps5-toolchain.cmake" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="$flags" -DCMAKE_CXX_FLAGS="$flags" "${pgo_link[@]}" -DENABLE_LTO=OFF -DLICHII_PS5=ON \
    -DCPM_SOURCE_CACHE="$root/.deps/cpm" \
    -DENABLE_QT=OFF -DLICHII_CMD=OFF -DLICHII_ROOM=OFF -DLICHII_ROOM_STANDALONE=OFF -DLICHII_TESTS=OFF \
    -DBUILD_TESTING=OFF -DDYNARMIC_TESTS=OFF -DENABLE_OPENGL=OFF -DENABLE_CUBEB=OFF -DENABLE_WEB_SERVICE=OFF \
    -DENABLE_LSFG=ON -DLICHII_MIHAWKGEN="$mihawkgen" -DENABLE_RESHADE=OFF -DENABLE_UPDATE_CHECKER=OFF -DENABLE_LIBUSB=OFF -DLICHII_CRASH_DUMPS=OFF \
    -DUSE_DISCORD_PRESENCE=OFF -DENABLE_WERROR=OFF -DLICHII_DOWNLOAD_TIME_ZONE_DATA=ON \
    -DLICHII_USE_BUNDLED_FFMPEG=OFF -DLICHII_USE_EXTERNAL_FFMPEG=OFF \
    -DLICHII_USE_BUNDLED_OPENSSL=OFF -DOPENSSL_ROOT_DIR="$prefix" -DOPENSSL_USE_STATIC_LIBS=ON \
    -DZLIB_ROOT="$prefix" -DLICHII_USE_BUNDLED_SDL3=OFF -DSDL3_FORCE_BUNDLED=ON \
    -DCPMUTIL_FORCE_BUNDLED=ON -DOpenSSL_FORCE_SYSTEM=ON -DZLIB_FORCE_SYSTEM=ON -DFFmpeg_FORCE_SYSTEM=ON \
    -DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF \
    -DSDL_RENDER=OFF -DSDL_GPU=OFF -DSDL_VULKAN=OFF -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF \
    -DDYNARMIC_ENABLE_NO_EXECUTE_SUPPORT=OFF \
    -DLICHII_PS5_VULKAN="$root/../PS5_Vulkan" -DLICHII_PS5_RADV_ARCHIVE="$radv"
targets=("$@")
(( ${#targets[@]} )) || targets=(lichii-ps5)
cmake --build "$build" --target "${targets[@]}" -j "$(nproc)"
