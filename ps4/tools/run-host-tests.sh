#!/usr/bin/env bash
# Run the committed host-side validation tests that do not require a PS4.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-$(mktemp -d /tmp/ps4sx2-host-tests.XXXXXX)}"
mkdir -p "$OUT"
CXX="${CXX:-c++}"
run_py() { echo "== $1 =="; python3 "$ROOT/$2"; }
run_cpp() {
  local name="$1" src="$2"; shift 2
  echo "== $name =="
  "$CXX" -std=c++17 -Wall -Wextra "$@" "$ROOT/$src" -o "$OUT/$name"
  "$OUT/$name"
}
run_cpp test_fg_pacing ps5/coreorbis/tests/fgpacing/test_fg_pacing.cpp -I"$ROOT/ps5/coreorbis/orbis-shims"
run_cpp test_kbm_map ps5/coreorbis/tests/kbm/test_kbm_map.cpp -I"$ROOT/ps5/coreorbis/orbis-shims"
run_cpp test_pad_map ps5/coreorbis/tests/padmap/test_pad_map.cpp -I"$ROOT/ps5/coreorbis/orbis-shims"
run_cpp test_pad_protocol ps4/tests/test_pad_protocol.cpp -std=c++20 -O2 -pthread -DORBIS_VULKAN=1 \
  -DFMT_HEADER_ONLY=1 -Wno-unused-parameter -Wno-missing-field-initializers \
  -I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/3rdparty/include" -I"$ROOT/3rdparty/fmt/include" -I"$ROOT/3rdparty/fast_float/include" \
  "$ROOT"/pcsx2/SIO/Pad/{PadBase,PadDualshock2,PadGuitar,PadNegcon,PadJogcon,PadPopn}.cpp "$ROOT/pcsx2/StateWrapper.cpp"
run_cpp test_dirent ps5/coreorbis/tests/dirent/test_dirent.cpp -I"$ROOT/ps5/coreorbis/orbis-shims"
run_cpp test_texture_roots ps5/coreorbis/tests/textures/textures_test.cpp -I"$ROOT/ps5/coreorbis/orbis-shims"
run_cpp test_patchdl ps5/coreorbis/tests/patchdl/test_patchdl.cpp -I"$ROOT/ps5/frontend" "$ROOT/ps5/frontend/fe_patchdl.cpp"
run_cpp test_modern_controls ps5/coreorbis/tests/modern_controls/test_modern_controls.cpp -I"$ROOT/ps5/frontend" "$ROOT/ps5/frontend/fe_modern_controls.cpp"
run_cpp test_wsi_decision ps4/tests/test_wsi_decision.cpp -I"$ROOT/ps4/include"
run_cpp test_spu2_pcm_cache ps4/tests/test_spu2_pcm_cache.cpp
run_cpp test_cdvd_subq ps4/tests/test_cdvd_subq.cpp -I"$ROOT"
echo '== game compatibility =='
"$CXX" -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
  -I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/3rdparty/fmt/include" -I"$ROOT/3rdparty/fast_float/include" \
  "$ROOT/ps4/tests/test_game_compat.cpp" "$ROOT/pcsx2/SPU2/RegTable.cpp" -o "$OUT/test_game_compat"
"$OUT/test_game_compat" "$ROOT/bin/resources/GameIndex.yaml"
run_cpp test_ps4_cpu_diag ps4/tests/test_ps4_cpu_diag.cpp
run_cpp test_ps4_perf_non_speedhack ps4/tests/test_ps4_perf_non_speedhack.cpp
run_cpp test_mtvu_transport ps4/tests/test_mtvu_transport.cpp -std=c++20 -O3 -pthread -I"$ROOT" "$ROOT/common/AlignedMalloc.cpp"
run_cpp test_ps4_emu_adoptions ps4/tests/test_ps4_emu_adoptions.cpp -O2 -I"$ROOT"
run_cpp test_ps4_runtime_ab ps4/tests/test_ps4_runtime_ab.cpp -O2 -pthread
run_cpp test_vk_drawpath_ab ps4/tests/test_vk_drawpath_ab.cpp -O2
run_cpp test_vk_pipeline_cache_store ps4/tests/test_vk_pipeline_cache_store.cpp -I"$ROOT"
run_cpp test_gs_page_layout ps4/tests/test_gs_page_layout.cpp -O2 -I"$ROOT"
run_cpp test_jit_prof ps4/tests/test_jit_prof.cpp -std=c++20 -O2 -pthread -I"$ROOT" "$ROOT/ps4/ps4_jit_prof.cpp"
run_cpp test_crashlog_return_addr ps4/tests/test_crashlog_return_addr.cpp -O2 -I"$ROOT"
run_cpp test_jit_codegen_ab ps4/tests/test_jit_codegen_ab.cpp -std=c++20 -O2 -Wno-unused-parameter -Wno-unused-function -D_M_X86=1 -DFMT_HEADER_ONLY=1 -I"$ROOT" -I"$ROOT/3rdparty/fmt/include" "$ROOT/common/emitter/x86emitter.cpp" "$ROOT/common/emitter/jmp.cpp" "$ROOT/common/emitter/movs.cpp" "$ROOT/common/emitter/groups.cpp" "$ROOT/common/emitter/fpu.cpp" "$ROOT/common/emitter/bmi.cpp" "$ROOT/common/emitter/simd.cpp" "$ROOT/common/emitter/legacy.cpp" "$ROOT/common/emitter/legacy_sse.cpp"
run_cpp test_statewrapper_bounds ps4/tests/test_statewrapper_bounds.cpp -std=c++20 -Wno-unused-parameter -I"$ROOT" -I"$ROOT/3rdparty/fmt/include" "$ROOT/pcsx2/StateWrapper.cpp"
run_py package_stage_validator ps4/tools/test_validate_package_stage.py
run_py savestate_validator ps4/tools/test_validate_savestate.py
run_py console_log_analyzer ps4/tools/test_analyze_console_logs.py
run_py run_analyzer ps4/tools/test_analyze_run.py
run_py console_smoke_runner ps4/tools/test_smoke_console.py
run_py caliza_lab ps4/tools/test_caliza_lab.py
run_py caliza_agent ps4/tools/test_caliza_agent.py
run_py ipu_output ps4/tools/test_ipu_output.py
run_py calizactl ps4/tools/test_calizactl.py
run_py caliza_gym ps4/tools/test_caliza_gym.py
run_py shad_ee ps4/tools/test_shad_ee.py
run_py shad_game ps4/tools/test_shad_game.py
node "$ROOT/ps4/tools/test_lab_start.cjs"
echo '== shell_tool_syntax =='
for script in \
  "$ROOT/ps4/build-shad-pgs.sh" \
  "$ROOT/ps4/build-ps4.sh" \
  "$ROOT/ps4/make-pkg.sh" \
  "$ROOT/ps4/tools/collect-console-logs.sh" \
  "$ROOT/ps4/tools/measure_pgs_shader_stats.sh" \
  "$ROOT/ps4/tools/audit_pgs_regression.sh" \
  "$ROOT/ps4/tools/test_spu2mix_harness.sh"; do
  bash -n "$script"
done
echo 'shell syntax: PASS'
echo "host test binaries: $OUT"
