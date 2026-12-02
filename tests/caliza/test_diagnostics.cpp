// Host tests for Caliza's frame-health / black-screen classifier and fault-recovery paths.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "caliza/core/diagnostics.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace
{
int g_failures = 0;

void Check(bool ok, const char* msg)
{
	if (ok)
		std::cout << "  ok    " << msg << "\n";
	else
	{
		std::cerr << "  FAIL  " << msg << "\n";
		++g_failures;
	}
}
} // namespace

int main()
{
	using namespace caliza::diag;

	// 1. Healthy presentation with non-black pixels.
	{
		FrameHealthSample s;
		s.gpu_submitted = 60;
		s.gpu_completed = 60;
		s.gpu_busy_ms = 220.0;
		s.presents = 60;
		s.gs_draws = 1200;
		s.non_black_pixels = true;
		s.kstate_running = 2;
		const FrameDiagnosis d = ClassifyFrameHealth(s);
		Check(d.verdict == FrameVerdict::Healthy && d.code == "healthy", "healthy frame sample");
	}

	// 2. GPU stopped progressing (submitted > completed with 0 presents / 0 completed).
	{
		FrameHealthSample s;
		s.gpu_submitted = 12;
		s.gpu_completed = 0;
		s.gpu_busy_ms = 980.0;
		s.presents = 0;
		s.gs_draws = 400;
		s.non_black_pixels = false;
		const FrameDiagnosis d = ClassifyFrameHealth(s);
		Check(d.verdict == FrameVerdict::GpuStoppedProgress && d.code == "gpu_stalled",
			"GPU hang / stopped progress classified accurately");
	}

	// 3. Present failure (GPU completed work, WSI present fails with 0 presents).
	{
		FrameHealthSample s;
		s.gpu_submitted = 30;
		s.gpu_completed = 30;
		s.presents = 0;
		s.present_failures = 4;
		s.gs_draws = 300;
		const FrameDiagnosis d = ClassifyFrameHealth(s);
		Check(d.verdict == FrameVerdict::PresentFailure && d.code == "present_failure",
			"WSI present failure classified distinctly from GPU hang");
	}

	// 4. Legitimate black scene (GPU completed, presents > 0, no present failures, pixels all black).
	{
		FrameHealthSample s;
		s.gpu_submitted = 60;
		s.gpu_completed = 60;
		s.presents = 60;
		s.present_failures = 0;
		s.gs_draws = 12;
		s.non_black_pixels = false;
		const FrameDiagnosis d = ClassifyFrameHealth(s);
		Check(d.verdict == FrameVerdict::LegitimateBlackScene && d.code == "legitimate_black_scene",
			"legitimate black scene (cutscene fade) distinguished from GPU hang / present failure");
	}

	// 5. CPU starvation (ready threads starved, zero progress).
	{
		FrameHealthSample s;
		s.gpu_submitted = 0;
		s.gpu_completed = 0;
		s.presents = 0;
		s.kstate_ready_starved = 3;
		const FrameDiagnosis d = ClassifyFrameHealth(s);
		Check(d.verdict == FrameVerdict::CpuStarved && d.code == "cpu_starved",
			"CPU thread starvation classified accurately");
	}

	// 6. Unknown / idle state.
	{
		FrameHealthSample s;
		const FrameDiagnosis d = ClassifyFrameHealth(s);
		Check(d.verdict == FrameVerdict::Unknown && d.code == "unknown",
			"idle zero sample returns Unknown");
	}

	// 7. Injected fault tests: AllocFailure, PipelineFailure, SubmitFailure, PresentFailure, and reversible CorruptCache.
	{
		const FaultRecoveryPlan p_alloc = HandleInjectedFault(FaultKind::AllocFailure, "dmem OOM 16MiB");
		Check(p_alloc.cause_code == "fault_alloc" && p_alloc.safe_video_required && p_alloc.reversible &&
			p_alloc.log_line.find("cause=fault_alloc") != std::string::npos,
			"alloc failure logs cause and keeps recovery reversible");

		const FaultRecoveryPlan p_pipe = HandleInjectedFault(FaultKind::PipelineFailure, "SPIR-V compile failed");
		Check(p_pipe.cause_code == "fault_pipeline" && p_pipe.safe_video_required && p_pipe.reversible,
			"pipeline failure arms safe_video_required");

		const FaultRecoveryPlan p_sub = HandleInjectedFault(FaultKind::SubmitFailure, "amdgpu cs submit -EINVAL");
		Check(p_sub.cause_code == "fault_submit" && p_sub.safe_video_required && p_sub.reversible,
			"submit failure arms safe_video_required");

		const FaultRecoveryPlan p_pres = HandleInjectedFault(FaultKind::PresentFailure, "sceVideoOutSubmitFlip -1");
		Check(p_pres.cause_code == "fault_present" && p_pres.safe_video_required && p_pres.reversible,
			"present failure arms safe_video_required");

		// Real temp file corrupt cache quarantine + revert round-trip.
		char tmpl[] = "/tmp/caliza-diag-test-XXXXXX";
		char* dir = mkdtemp(tmpl);
		Check(dir != nullptr, "created temp dir for corrupt cache test");
		if (dir)
		{
			const std::string cache_path = std::string(dir) + "/radv_cache.bin";
			{
				std::ofstream out(cache_path, std::ios::binary);
				out << "BAD_CACHE_MAGIC";
			}
			const FaultRecoveryPlan p_cache = HandleInjectedFault(FaultKind::CorruptCache, "bad CRC32", cache_path);
			Check(p_cache.cause_code == "fault_corrupt_cache" && p_cache.reversible &&
				p_cache.isolated_backup_path == cache_path + ".corrupt.bak",
				"corrupt cache generates quarantine backup plan");
			struct stat st{};
			Check(stat(cache_path.c_str(), &st) != 0 && stat(p_cache.isolated_backup_path.c_str(), &st) == 0,
				"corrupt cache moved aside into .corrupt.bak");
			Check(RevertFaultRecovery(p_cache, cache_path), "RevertFaultRecovery succeeded");
			Check(stat(cache_path.c_str(), &st) == 0 && stat(p_cache.isolated_backup_path.c_str(), &st) != 0,
				"corrupt cache restored cleanly by RevertFaultRecovery");
			(void)unlink(cache_path.c_str());
			(void)rmdir(dir);
		}
	}

	if (g_failures != 0)
	{
		std::cerr << "test_diagnostics: " << g_failures << " failure(s)\n";
		return 1;
	}
	std::cout << "test_diagnostics: PASS\n";
	return 0;
}
