#!/usr/bin/env bash
# PS5 Lichii - FFmpeg's avcodec, avfilter, avutil and swscale with dav1d, static, for the console: Lichii's video
# decoding (src/video_core/host1x) asks for H.264, VP8 and VP9, and NX2 titles' movies are AV1 (dav1d), as on
# Lichii's own Linux and Windows builds (externals/ffmpeg/CMakeLists.txt, ffmpeg-ci-av1). The versions are that
# package's: FFmpeg 9.0.2 and dav1d 1.5.4.
#
#   ps5/tools/build-ffmpeg.sh <sdk> <prefix>      skipped when <prefix> holds this script's build already
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
sdk=${1:?sdk} prefix=${2:?prefix}
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
FFMPEG_VER=9.0.2
DAV1D_VER=1.5.4
stamp="$FFMPEG_VER $DAV1D_VER $(sha256sum "$0" | cut -c1-16)"
[[ -f $prefix/.ffmpeg-stamp && $(<"$prefix/.ffmpeg-stamp") == "$stamp" ]] && { echo "ffmpeg: built already ($prefix)"; exit 0; }
nasm=$(command -v nasm) || { echo "nasm is needed (dav1d's and FFmpeg's assembly)" >&2; exit 2; }
host_cc=$(command -v clang) || { echo "clang is needed on the build host" >&2; exit 2; }
downloads="$root/.deps/downloads" build="$root/.deps/build-ffmpeg"
rm -rf -- "$build"
mkdir -p "$build" "$downloads" "$prefix"
export PS5_PAYLOAD_SDK="$sdk"

fetch() {   # url file
    [[ -f $downloads/$2 ]] || { curl -fL --retry 5 --retry-all-errors --proto '=https' -o "$downloads/$2.part" "$1" &&
        mv "$downloads/$2.part" "$downloads/$2"; }
}

# dav1d, with meson and the SDK's compilers
fetch "https://code.videolan.org/videolan/dav1d/-/archive/$DAV1D_VER/dav1d-$DAV1D_VER.tar.gz" "dav1d-$DAV1D_VER.tar.gz"
mkdir -p "$build/dav1d"
tar -xzf "$downloads/dav1d-$DAV1D_VER.tar.gz" -C "$build/dav1d" --strip-components=1
cat > "$build/cross.ini" <<EOF
[binaries]
c = '$sdk/bin/prospero-clang'
cpp = '$sdk/bin/prospero-clang++'
ar = '$sdk/bin/prospero-ar'
strip = '$sdk/bin/prospero-strip'
nasm = '$nasm'

[host_machine]
system = 'freebsd'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'

[built-in options]
default_library = 'static'
c_args = ['-march=znver2', '-fno-omit-frame-pointer']

[properties]
needs_exe_wrapper = true
EOF
meson setup "$build/dav1d-build" "$build/dav1d" --cross-file "$build/cross.ini" --prefix="$prefix" --libdir=lib \
    --buildtype=release -Denable_tools=false -Denable_tests=false -Denable_examples=false > "$build/dav1d.log" 2>&1 ||
    { tail -30 "$build/dav1d.log" >&2; exit 1; }
ninja -C "$build/dav1d-build" install >> "$build/dav1d.log" 2>&1 || { tail -30 "$build/dav1d.log" >&2; exit 1; }

# FFmpeg: the decoders Lichii asks for, the filters its video output uses, swscale's conversions
fetch "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VER.tar.xz" "ffmpeg-$FFMPEG_VER.tar.xz"
mkdir -p "$build/ffmpeg" "$build/empty-libs"
tar -xJf "$downloads/ffmpeg-$FFMPEG_VER.tar.xz" -C "$build/ffmpeg" --strip-components=1
"$sdk/bin/prospero-ar" rc "$build/empty-libs/libm.a"   # (the console's libm is in its libc)
mkdir -p "$prefix/lib/pkgconfig"   # (meson writes no .pc for this cross build; FFmpeg's configure asks pkg-config)
printf 'prefix=%s\nName: dav1d\nDescription: dav1d\nVersion: %s\nLibs: -L%s/lib -ldav1d\nCflags: -I%s/include\n' \
    "$prefix" "$DAV1D_VER" "$prefix" "$prefix" > "$prefix/lib/pkgconfig/dav1d.pc"
(cd "$build/ffmpeg" && PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig" ./configure --prefix="$prefix" \
    --enable-cross-compile --target-os=freebsd --arch=x86_64 --cpu=znver2 \
    --cc="$sdk/bin/prospero-clang" --cxx="$sdk/bin/prospero-clang++" --ar="$sdk/bin/prospero-ar" \
    --ranlib="$sdk/bin/prospero-ranlib" --nm="$sdk/bin/prospero-nm" --x86asmexe="$nasm" --host-cc="$host_cc" \
    --pkg-config=pkg-config --pkg-config-flags=--static \
    --enable-static --disable-shared --enable-pic --disable-programs --disable-doc --disable-debug \
    --disable-autodetect --disable-avdevice --disable-avformat --disable-swresample --disable-network \
    --disable-everything --enable-libdav1d \
    --enable-decoder=h264,vp8,vp9,libdav1d --enable-parser=h264,vp8,vp9,av1 \
    --enable-filter=yadif,scale,format,null \
    --extra-cflags="-fno-omit-frame-pointer" --extra-ldflags="-L$build/empty-libs" > "$build/configure.log" 2>&1) ||
    { tail -30 "$build/configure.log" >&2; tail -40 "$build/ffmpeg/ffbuild/config.log" >&2; exit 1; }
make -C "$build/ffmpeg" -j"$(nproc)" > "$build/make.log" 2>&1 || { tail -30 "$build/make.log" >&2; exit 1; }
make -C "$build/ffmpeg" install > "$build/install.log" 2>&1
printf '%s\n' "$stamp" > "$prefix/.ffmpeg-stamp"
echo "ffmpeg: $FFMPEG_VER with dav1d $DAV1D_VER in $prefix"
