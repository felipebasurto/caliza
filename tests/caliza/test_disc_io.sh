#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$root"
out=${CALIZA_TEST_OUT:-/tmp/caliza-tests}
source "$root/tests/caliza/build-disc-codecs.sh"
link=(-Wl,--gc-sections)
if [[ "$(uname -s)" == Darwin ]]; then link=(-Wl,-dead_strip); fi
if [[ -n "${SANITIZE:-}" ]]; then link+=("-fsanitize=$SANITIZE" -fno-omit-frame-pointer); fi
"${CXX:-clang++}" -std=c++20 -O1 -pthread -ffunction-sections -fdata-sections \
  -I. -Ipcsx2 -I3rdparty/include -I3rdparty/fmt/include -I3rdparty/fast_float/include -I3rdparty/ccc/src \
  -Ips5/third_party/lz4 "${chd_inc[@]}" tests/caliza/test_disc_io.cpp \
  pcsx2/CDVD/{InputIsoFile,OutputIsoFile,CDVDisoReader,CDVDcommon,IsoReader,ThreadedFileReader,FlatFileReader,ChdFileReader,BlockdumpFileReader,CsoFileReader}.cpp \
  pcsx2/{Elfheader,SourceLog}.cpp ps5/coreorbis/orbis-shims/ProsperoCDVD.cpp ps5/frontend/fe_games.cpp \
  common/{FileSystem,Error,StringUtil,SmallString}.cpp 3rdparty/fmt/src/format.cc "${objs[@]}" "${link[@]}" -o "$out/test_disc_io"
python3 tests/caliza/test_disc_io.py "$out/test_disc_io"
