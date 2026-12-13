#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
cd "$(dirname "$0")/../.."
out=$(mktemp -d "${TMPDIR:-/tmp}/caliza-bench.XXXXXX")
trap 'rm -rf "$out"' EXIT
build() {
  local src=$1 name=$2
  shift 2
  "${CXX:-clang++}" -std=c++17 -O2 -Wall -Wextra -Wno-unused-function -pthread -I"$src" "$@" \
    tests/caliza/bench_library.cpp "$src"/caliza/core/{ui_model,settings_schema,catalog_model,backend,storage,data_root}.cpp \
    "$src"/ps5/frontend/{fe_covers,fe_text,fe_i18n}.cpp -o "$out/$name"
}
variants=(current)
if [[ -n "${BASELINE:-}" ]]; then
  # Compile the original sources without changing the working tree.
  git archive "$BASELINE" caliza/core ps5/frontend | tar -x -C "$out"
  build "$out" baseline -DCALIZA_BASELINE
  variants=(baseline current)
fi
build . current
for ((run=1; run<=${RUNS:-3}; ++run)); do
  for variant in "${variants[@]}"; do
    echo "$variant run=$run"
    "$out/$variant" frames "${GAMES:-4096}"
    "$out/$variant" choices "${GAMES:-4096}"
    "$out/$variant" scan "${SCAN_GAMES:-1000}"
  done
done
