// Caliza frame-health / black-screen classifier and fault-recovery contract.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <string>

namespace caliza::diag
{
enum class FrameVerdict
{
	Unknown,
	Healthy,
	GpuStoppedProgress,
	PresentFailure,
	CpuStarved,
	LegitimateBlackScene,
};

struct FrameHealthSample
{
	uint64_t gpu_submitted = 0;
	uint64_t gpu_completed = 0;
	double gpu_busy_ms = -1.0;
	uint64_t presents = 0;
	uint64_t present_failures = 0;
	uint64_t gs_draws = 0;
	bool non_black_pixels = true;
	int kstate_running = 0;
	int kstate_ready_starved = 0;
	int kstate_sleep_umtx = 0;
	int kstate_sleep_other = 0;
	int kstate_on_lock = 0;
};

struct FrameDiagnosis
{
	FrameVerdict verdict = FrameVerdict::Unknown;
	std::string code;
	std::string detail;
};

enum class FaultKind
{
	AllocFailure,
	CorruptCache,
	PipelineFailure,
	SubmitFailure,
	PresentFailure,
};

struct FaultRecoveryPlan
{
	FaultKind kind = FaultKind::AllocFailure;
	std::string cause_code;
	std::string log_line;
	std::string recovery_action;
	std::string isolated_backup_path;
	bool safe_video_required = false;
	bool reversible = true;
};

FrameDiagnosis ClassifyFrameHealth(const FrameHealthSample& sample);

FaultRecoveryPlan HandleInjectedFault(FaultKind kind, const std::string& detail,
	const std::string& cache_file_path = "");

bool RevertFaultRecovery(const FaultRecoveryPlan& plan, const std::string& original_cache_path = "");
} // namespace caliza::diag
