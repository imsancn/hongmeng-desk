#!/usr/bin/env bash
# Git Bash on Windows. Build the single VP8 encode/decode archive used by both roles (historical folder name).
set -euo pipefail
base="$(cd "$(dirname "$0")/.." && pwd)"
home="$(cygpath -u "${HMDESK_TOOL_HOME:-$base/.local}")"
ndk="$(cygpath -m "$home")/sdk/23/native"
llvm="$ndk/llvm/bin"
src="$home/source/libvpx-1.16.0"
out="$home/vpx-ohos-dec"
work="$home/build/vpx-ohos-dec"
make="$home/msys/usr/bin/make.exe"
mkdir -p "$work" "$out/include" "$out/lib"
export PATH="$(cygpath -u "$llvm"):/usr/bin:$PATH"
export CC="$llvm/clang.exe --target=x86_64-linux-ohos --sysroot=$ndk/sysroot -D__MUSL__"
export CXX="$llvm/clang++.exe --target=x86_64-linux-ohos --sysroot=$ndk/sysroot -D__MUSL__ -stdlib=libc++"
export LD="$llvm/clang.exe --target=x86_64-linux-ohos --sysroot=$ndk/sysroot"
export AR="$llvm/llvm-ar.exe" STRIP=llvm-strip AS=clang
export TMPDIR="$(cygpath -m "$work")"
export TMP="$TMPDIR"
cd "$work"
"$src/configure" --target=x86_64-linux-gcc --disable-examples --disable-tools \
  --disable-docs --disable-unit-tests --disable-webm-io --disable-libyuv \
  --enable-pic --enable-static --disable-shared --enable-vp8 --enable-vp8-encoder --enable-vp8-decoder --disable-vp9 \
  --disable-mmx --disable-sse --disable-sse2 --disable-sse3 --disable-ssse3 \
  --disable-sse4_1 --disable-avx --disable-avx2 --disable-avx512 --prefix=/usr/local
"$make" -j6
"$make" install DESTDIR="$work/install"
cp -R "$work/install/usr/local/include/vpx" "$out/include/"
cp "$work/install/usr/local/lib/libvpx.a" "$out/lib/"
cp "$src/LICENSE" "$out/LICENSE"
cp "$src/PATENTS" "$out/PATENTS"
ls -l "$out/lib/libvpx.a"
