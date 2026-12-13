#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Sourced by both real-media tests; both link the codecs built into the PS4 image.
mkdir -p "$out/libchdr-real"
chd_inc=(
  -I"$root/3rdparty/libchdr/include"
  -I"$root/3rdparty/lzma/include"
  -I"$root/ps5/third_party/zlib"
  -I"$root/ps5/third_party/zstd/lib"
)
chd_cflags=(-O2 -DZ7_ST -DZSTD_DISABLE_ASM=1 -DZSTD_LEGACY_SUPPORT=0 -DZSTD_NO_TRACE=1 -w)
objs=()
compile_c() {
  local src=$1
  local base="${src#"$root"/}"
  base="${base%.c}"
  local obj="$out/libchdr-real/${base//\//_}.o"
  if [[ ! -f "$obj" || "$src" -nt "$obj" ]]; then
    "${CC:-clang}" "${chd_cflags[@]}" "${chd_inc[@]}" -c "$src" -o "$obj"
  fi
  objs+=("$obj")
}
for f in "$root"/3rdparty/libchdr/src/*.c; do
  compile_c "$f"
done
compile_c "$root/3rdparty/lzma/src/LzmaDec.c"
for f in adler32.c crc32.c inffast.c inflate.c inftrees.c zutil.c; do
  compile_c "$root/ps5/third_party/zlib/$f"
done
for f in "$root"/ps5/third_party/zstd/lib/common/*.c "$root"/ps5/third_party/zstd/lib/decompress/*.c; do
  compile_c "$f"
done
compile_c "$root/ps5/third_party/lz4/lz4.c"
