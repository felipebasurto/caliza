#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run the emitted EE instructions on an x86-64 host or under Rosetta.
set -euo pipefail
if (( $# > 1 )); then echo "usage: $0 [raw-little-endian-ee-text]" >&2; exit 2; fi
if (( $# == 1 )) && [[ "$1" != /* ]]; then set -- "$PWD/$1"; fi
cd "$(dirname "$0")/../.."
arch=()
case "$(uname -s)-$(uname -m)" in
  Darwin-*) arch=(-arch x86_64) ;;
  *-x86_64) ;;
  *) echo 'EE execution needs an x86-64 host or Rosetta.' >&2; exit 1 ;;
esac
out=$(mktemp -d)
trap 'rm -f "$out/test-ee" "$out/test-next-use"; rmdir "$out"' EXIT
"${CXX:-clang++}" "${arch[@]}" -std=c++20 -O2 -D_M_X86=1 -DFMT_HEADER_ONLY=1 \
  -I. -I3rdparty/fmt/include ps4/tests/test_jit_codegen_ab.cpp \
  common/emitter/{x86emitter,jmp,movs,groups,fpu,bmi,simd,legacy,legacy_sse}.cpp -o "$out/test-ee"
"$out/test-ee" --ee-bench "$@"
link=(-Wl,--gc-sections)
if [[ $(uname -s) == Darwin ]]; then link=(-Wl,-dead_strip); fi
"${CXX:-clang++}" "${arch[@]}" -std=c++20 -O2 -D_M_X86=1 -DFMT_HEADER_ONLY=1 \
  -I. -Ipcsx2 -I3rdparty/include -I3rdparty/fmt/include -I3rdparty/fast_float/include \
  -ffunction-sections -fdata-sections "${link[@]}" ps4/tests/test_ee_next_use.cpp \
  pcsx2/x86/iCore.cpp -o "$out/test-next-use"
"$out/test-next-use"
