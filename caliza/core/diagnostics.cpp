// Caliza frame-health / black-screen classifier and fault-recovery contract.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "caliza/core/diagnostics.h"

#include <cstdio>
#include <filesystem>
#include <system_error>

namespace fs = std::filesystem;

namespace caliza::diag
{
FrameDiagnosis ClassifyFrameHealth(const FrameHealthSample& sample)
{
	if (sample.gpu_submitted == 0 && sample.gpu_completed == 0 && sample.presents == 0 &&
		sample.present_failures == 0 && sample.gs_draws == 0 && sample.kstate_running == 0 &&
		sample.kstate_ready_starved == 0 && sample.kstate_on_lock == 0)
	{
		return {FrameVerdict::Unknown, "unknown", "insufficient telemetry"};
	}

	if (sample.gpu_submitted > sample.gpu_completed &&
		(sample.gpu_busy_ms == 0.0 || (sample.presents == 0 && sample.gpu_completed == 0)))
	{
		return {FrameVerdict::GpuStoppedProgress, "gpu_stalled",
			"GPU submissions exceed completions without GPU progress"};
	}

	if (sample.present_failures > 0 ||
		(sample.presents == 0 && sample.gpu_completed > 0 && sample.gs_draws > 0))
	{
		return {FrameVerdict::PresentFailure, "present_failure",
			"GPU completed work but presentation failed or did not advance"};
	}

	if (sample.kstate_on_lock > 0 ||
		(sample.kstate_ready_starved > 0 && sample.kstate_running == 0 && sample.presents == 0))
	{
		return {FrameVerdict::CpuStarved, "cpu_starved",
			"threads are ready without cores or blocked on kernel locks"};
	}

	if (sample.presents > 0 && sample.present_failures == 0 &&
		sample.gpu_submitted <= sample.gpu_completed &&
		(sample.gs_draws == 0 || !sample.non_black_pixels))
	{
		return {FrameVerdict::LegitimateBlackScene, "legitimate_black_scene",
			"GPU and presentation are advancing while scene output is black"};
	}

	return {FrameVerdict::Healthy, "healthy", "CPU, GPU, and presentation are advancing"};
}

FaultRecoveryPlan HandleInjectedFault(FaultKind kind, const std::string& detail,
	const std::string& cache_file_path)
{
	FaultRecoveryPlan plan;
	plan.kind = kind;
	plan.reversible = true;

	switch (kind)
	{
		case FaultKind::AllocFailure:
			plan.cause_code = "fault_alloc";
			plan.recovery_action = "arm_safe_video_1x_and_abort_frame";
			plan.safe_video_required = true;
			break;
		case FaultKind::CorruptCache:
			plan.cause_code = "fault_corrupt_cache";
			plan.recovery_action = "quarantine_cache_and_rebuild_cold";
			plan.safe_video_required = false;
			if (!cache_file_path.empty())
			{
				std::error_code ec;
				if (fs::exists(cache_file_path, ec))
				{
					const std::string backup = cache_file_path + ".corrupt.bak";
					fs::remove(backup, ec);
					fs::rename(cache_file_path, backup, ec);
					if (!ec)
						plan.isolated_backup_path = backup;
				}
			}
			break;
		case FaultKind::PipelineFailure:
			plan.cause_code = "fault_pipeline";
			plan.recovery_action = "arm_safe_video_software_fallback";
			plan.safe_video_required = true;
			break;
		case FaultKind::SubmitFailure:
			plan.cause_code = "fault_submit";
			plan.recovery_action = "signal_fence_and_arm_safe_video";
			plan.safe_video_required = true;
			break;
		case FaultKind::PresentFailure:
			plan.cause_code = "fault_present";
			plan.recovery_action = "recreate_swapchain_or_arm_safe_video";
			plan.safe_video_required = true;
			break;
	}

	char buf[256];
	std::snprintf(buf, sizeof(buf), "[diag] cause=%s action=%s safe_video=%d detail=%s",
		plan.cause_code.c_str(), plan.recovery_action.c_str(), plan.safe_video_required ? 1 : 0,
		detail.empty() ? "-" : detail.c_str());
	plan.log_line = buf;
	return plan;
}

bool RevertFaultRecovery(const FaultRecoveryPlan& plan, const std::string& original_cache_path)
{
	if (!plan.reversible)
		return false;
	if (plan.isolated_backup_path.empty() || original_cache_path.empty())
		return true;
	std::error_code ec;
	if (!fs::exists(plan.isolated_backup_path, ec))
		return false;
	fs::remove(original_cache_path, ec);
	fs::rename(plan.isolated_backup_path, original_cache_path, ec);
	return !ec;
}
} // namespace caliza::diag
