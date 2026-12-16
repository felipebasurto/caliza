// SPDX-FileCopyrightText: 2024 Hans-Kristian Arntzen
// SPDX-License-Identifier: LGPL-3.0+

#include "GSRendererPGS.h"
#include "PGSCacheCheckpoint.h"
#ifdef CALIZA_LAB
#include "caliza/core/lab.h"
#include <algorithm>
#include <cmath>
#endif
#include "GS/GSState.h"
#include "GS.h"
#include "math.hpp"
#include "muglm/muglm_impl.hpp"
#include "shaders/slangmosh.hpp"
#include "PerformanceMetrics.h"
#include "VMManager.h"
#include "command_buffer.hpp"
#include <cerrno>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

// Workaround because msbuild is broken when mixing C and C++ it seems ...
#ifdef _MSC_VER
extern "C" {
#include "volk.c"
}
#endif

#ifdef ORBIS_VULKAN
// PS4 port (AI-assisted): RADV is linked into the eboot; its ICD entry point (the window-system layer's wrapper,
// ps4/ps4_vk_wsi.cpp) stands in for the loader, and the display is VideoOut through VK_KHR_display
// (VKSwapChain.cpp). Needs proper testing on the console.
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char* pName);
VkSurfaceKHR CreateOrbisDisplaySurface(VkInstance instance, VkPhysicalDevice physical_device);
void OrbisGSSetOsdResolution(int source_w, int source_h, int output_w, int output_h);
void OrbisHelperThreadAdd(pthread_t thread);
#include "OrbisDeferredLog.h"
#include "common/Path.h"
#include <vector>
#define PGS_LOG_PRINTF(...) OrbisDeferredPrintf(__VA_ARGS__)
#define PGS_LOG_FLUSH() OrbisDeferredFlush(stdout)
#else
#define PGS_LOG_PRINTF(...) std::printf(__VA_ARGS__)
#define PGS_LOG_FLUSH() std::fflush(stdout)
#endif

using namespace Vulkan;
using namespace ParallelGS;
using namespace Granite;

static void FsrEasuCon(
	float *con0,
	float *con1,
	float *con2,
	float *con3,
	float inputViewportInPixelsX,
	float inputViewportInPixelsY,
	float inputSizeInPixelsX,
	float inputSizeInPixelsY,
	float outputSizeInPixelsX,
	float outputSizeInPixelsY)
{
	// Output integer position to a pixel position in viewport.
	con0[0] = inputViewportInPixelsX / outputSizeInPixelsX;
	con0[1] = inputViewportInPixelsY / outputSizeInPixelsY;
	con0[2] = 0.5f * inputViewportInPixelsX / outputSizeInPixelsX - 0.5f;
	con0[3] = 0.5f * inputViewportInPixelsY / outputSizeInPixelsY - 0.5f;
	con1[0] = 1.0f / inputSizeInPixelsX;
	con1[1] = 1.0f / inputSizeInPixelsY;
	con1[2] = 1.0f / inputSizeInPixelsX;
	con1[3] = -1.0f / inputSizeInPixelsY;
	con2[0] = -1.0f / inputSizeInPixelsX;
	con2[1] = 2.0f / inputSizeInPixelsY;
	con2[2] = 1.0f / inputSizeInPixelsX;
	con2[3] = 2.0f / inputSizeInPixelsY;
	con3[0] = 0.0f / inputSizeInPixelsX;
	con3[1] = 4.0f / inputSizeInPixelsY;
	con3[2] = con3[3] = 0.0f;
}

static void FsrRcasCon(float *con, float sharpness)
{
	sharpness = muglm::exp2(-sharpness);
	uint32_t half = floatToHalf(sharpness);
	con[0] = sharpness;
	uint32_t halves = half | (half << 16);
	memcpy(&con[1], &halves, sizeof(halves));
	con[2] = 0.0f;
	con[3] = 0.0f;
}

void GSRendererPGS::render_fsr(CommandBuffer &cmd, const ImageView &view)
{
	cmd.image_barrier(*fsr_render_target,
		VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

	RenderPassInfo rp = {};
	rp.num_color_attachments = 1;
	rp.color_attachments[0] = &fsr_render_target->get_view();
	rp.store_attachments = 1u << 0;

	cmd.begin_render_pass(rp);
	{
		struct Constants
		{
			float params[4][4];
		} constants;


		auto width = float(view.get_image().get_width());
		auto height = float(view.get_image().get_height());
		auto *params = cmd.allocate_typed_constant_data<Constants>(1, 0, 1);
		FsrEasuCon(constants.params[0], constants.params[1], constants.params[2], constants.params[3],
			width, height, width, height, cmd.get_viewport().width, cmd.get_viewport().height);
		*params = constants;

		struct Push
		{
			float width, height;
		} push;

		push.width = cmd.get_viewport().width;
		push.height = cmd.get_viewport().height;
		cmd.push_constants(&push, 0, sizeof(push));

		const vec2 vertex_data[] = { vec2(-1.0f, -1.0f), vec2(-1.0f, 3.0f), vec2(3.0f, -1.0f) };
		memcpy(cmd.allocate_vertex_data(0, sizeof(vertex_data), sizeof(vec2)), vertex_data, sizeof(vertex_data));
		cmd.set_vertex_attrib(0, 0, VK_FORMAT_R32G32_SFLOAT, 0);

		cmd.set_texture(0, 0, view, StockSampler::NearestClamp);

		cmd.set_program(upscale_program);
		cmd.set_opaque_state();
		cmd.set_depth_test(false, false);
		cmd.draw(3);
	}
	cmd.end_render_pass();

	cmd.image_barrier(*fsr_render_target,
		VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

void GSRendererPGS::render_rcas(CommandBuffer &cmd, const ImageView &view,
                                float offset_x, float offset_y,
                                float width, float height)
{
	struct Constants
	{
		float params[4];
		int32_t range[4];
	} constants;

	FsrRcasCon(constants.params, 0.5f);
	constants.range[0] = 0;
	constants.range[1] = 0;
	constants.range[2] = int(view.get_view_width()) - 1;
	constants.range[3] = int(view.get_view_height()) - 1;
	auto *params = cmd.allocate_typed_constant_data<Constants>(1, 0, 1);
	*params = constants;

	const vec2 vertex_data[] = { vec2(-1.0f, -1.0f), vec2(-1.0f, 3.0f), vec2(3.0f, -1.0f) };
	memcpy(cmd.allocate_vertex_data(0, sizeof(vertex_data), sizeof(vec2)), vertex_data, sizeof(vertex_data));
	cmd.set_vertex_attrib(0, 0, VK_FORMAT_R32G32_SFLOAT, 0);
	cmd.set_srgb_texture(0, 0, view);
	cmd.set_sampler(0, 0, Vulkan::StockSampler::NearestClamp);
	cmd.set_opaque_state();
	cmd.set_depth_test(false, false);
	cmd.set_program(sharpen_program);

	struct Push
	{
		float width, height;
	} push;

	push.width = width;
	push.height = height;
	cmd.push_constants(&push, 0, sizeof(push));

	cmd.set_viewport({ offset_x, offset_y, width, height, 0.0f, 1.0f });
	cmd.draw(3);
}

void GSRendererPGS::render_blit(CommandBuffer &cmd, const ImageView &view,
                                float offset_x, float offset_y,
                                float width, float height)
{
	cmd.set_srgb_texture(0, 0, view);
	cmd.set_sampler(0, 0, GSConfig.LinearPresent != GSPostBilinearMode::Off ?
	                      Vulkan::StockSampler::LinearClamp : Vulkan::StockSampler::NearestClamp);
	cmd.set_opaque_state();
	cmd.set_depth_test(false, false);
	cmd.set_program(blit_program);

	cmd.set_viewport({ offset_x, offset_y, width, height, 0.0f, 1.0f });
	cmd.draw(3);
}

GSRendererPGS::GSRendererPGS(u8 *basemem)
	: priv(reinterpret_cast<PrivRegisterState *>(basemem))
{
	wsi.set_backbuffer_format(BackbufferFormat::sRGB);
}

u8 *GSRendererPGS::GetRegsMem()
{
	return reinterpret_cast<u8 *>(priv);
}

struct ParsedSuperSampling
{
	SuperSampling super_sampling;
	bool ordered;
};

#ifdef ORBIS_VULKAN
// PS4 port: feeds the settings log's per-minute perf line and the [threads] load
// measurements, which live in the HW renderer's OSD path that paraLLEl-GS never runs.
void OrbisGSPerfTickExternal();
// PS4 port: registers the calling thread as the GS slot of the CPU pinning (GSRenderer.cpp). The HW
// renderer does it from its OSD path, which paraLLEl-GS never runs, so the GS thread stayed on the
// whole process mask ([pin] slot gs ... rc=-1) and could land on the EE's or the VU's core.
void OrbisCpuSample(int slot);

extern bool OrbisFlag(const char *name);

// PS4 port: persistent pipeline cache. Granite implements the Vulkan side
// (Device::init_pipeline_cache/get_pipeline_cache_data, with the driver's pipelineCacheUUID
// inside the blob, so a Mesa rebuild invalidates old copies by itself) but the standalone
// build compiles its filesystem backend out, so the integration feeds the blob. Stutter
// evidence: [pgs] boot logs show "Stalled compile" warnings of 30-320 ms the first time a
// pipeline variant is needed; with the cache those variants are already compiled driverside.
// flags/nopgscache disables persistence for A/B testing on the console. Needs proper
// testing on the console.
static std::string pgs_pipeline_cache_path()
{
	return Path::Combine(EmuFolders::Cache, "pgs_pipeline_cache.bin");
}

static bool pgs_pipeline_cache_enabled()
{
	static const bool enabled = !OrbisFlag("nopgscache");
	return enabled;
}

// Size of the last blob written (or loaded), so the periodic check only writes when this
// session compiled something new. The writer thread updates it only after the rename succeeds.
static std::atomic<size_t> s_pgs_cache_saved_size{0};
static PGSCacheCheckpoint s_pgs_checkpoint;

static void pgs_load_pipeline_cache(Vulkan::Device &dev)
{
	if (!pgs_pipeline_cache_enabled())
		return;
	s_pgs_checkpoint = {};
	const std::string path = pgs_pipeline_cache_path();
	std::vector<u8> data;
	if (FILE *f = std::fopen(path.c_str(), "rb"))
	{
		std::fseek(f, 0, SEEK_END);
		const long size = std::ftell(f);
		std::fseek(f, 0, SEEK_SET);
		if (size > 0 && size <= 64 * 1024 * 1024)
		{
			data.resize(static_cast<size_t>(size));
			if (std::fread(data.data(), 1, data.size(), f) != data.size())
				data.clear();
		}
		std::fclose(f);
	}
	// A cache object must exist even on the first boot (no file yet), or nothing this
	// session compiles is recorded and there would never be anything to save.
	if (dev.init_pipeline_cache(data.empty() ? nullptr : data.data(), data.size()))
	{
		s_pgs_cache_saved_size.store(dev.get_pipeline_cache_size(), std::memory_order_relaxed);
		std::printf("[pgs] pipeline cache: %s, %zu bytes in %s\n", data.empty() ? "starting fresh" : "loaded", data.size(),
			path.c_str());
	}
	else
		std::printf("[pgs] pipeline cache: vkCreatePipelineCache failed; pipelines are not persisted\n");
	std::fflush(stdout);
}

// vkGetPipelineCacheData is inherently racy while compile threads add variants: the size can
// grow between the size query and the data query. Retry a few times with a fresh size instead
// of dropping the whole save ("Failed to get pipeline cache data" in Granite otherwise).
static bool pgs_snapshot_pipeline_cache(Vulkan::Device &dev, std::vector<u8> &data, size_t &size, bool periodic)
{
	for (unsigned attempt = 0; attempt < 4; attempt++)
	{
		size = dev.get_pipeline_cache_size();
		if (!s_pgs_checkpoint.ShouldSnapshot(size, s_pgs_cache_saved_size.load(std::memory_order_relaxed),
				periodic && attempt == 0))
			return false;

		data.assign(size, 0);
		if (dev.get_pipeline_cache_data(data.data(), size))
			return true;
	}
	std::printf("[pgs] pipeline cache: snapshot did not stabilize; save skipped\n");
	std::fflush(stdout);
	return false;
}

static bool pgs_write_cache_file(const std::vector<u8> &data)
{
	const std::string path = pgs_pipeline_cache_path();
	const std::string tmp = path + ".tmp";
	FILE *f = std::fopen(tmp.c_str(), "wb");
	if (!f)
		return false;
	const bool write_ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
	if (std::fclose(f) != 0 || !write_ok)
	{
		std::remove(tmp.c_str());
		return false;
	}
	return std::rename(tmp.c_str(), path.c_str()) == 0;
}

// The blob can be tens of MiB. The GS thread only snapshots it into memory; the file write,
// close and atomic rename happen here so disk latency does not become GS/renderer latency.
// The object is intentionally leaked: the process may exit through the console's re-exec path
// without running the renderer destructor, and a detached writer must never use a destroyed
// condition variable. Saves are infrequent (about once per 30 s, only when the blob changed).
struct PGSPipelineCacheWriter
{
	PGSPipelineCacheWriter()
	{
		std::thread t([this]() { Run(); });
#ifdef ORBIS_VULKAN
		OrbisHelperThreadAdd(t.native_handle());
#endif
		t.detach();
	}

	void Submit(std::vector<u8> &&data, const char *reason)
	{
		std::lock_guard<std::mutex> lock(mutex);
		pending = std::move(data);
		why = reason ? reason : "new pipelines";
		has_pending = true;
		cv.notify_one();
	}

	void WaitIdle()
	{
		std::unique_lock<std::mutex> lock(mutex);
		done_cv.wait(lock, [this]() { return !has_pending && !active; });
	}

	void Run()
	{
		for (;;)
		{
			std::vector<u8> data;
			std::string reason;
			{
				std::unique_lock<std::mutex> lock(mutex);
				cv.wait(lock, [this]() { return has_pending; });
				data = std::move(pending);
				pending.clear();
				reason = why;
				has_pending = false;
				active = true;
			}

			const bool ok = pgs_write_cache_file(data);
			{
				std::lock_guard<std::mutex> lock(mutex);
				active = false;
				if (ok)
					s_pgs_cache_saved_size.store(data.size(), std::memory_order_relaxed);
				done_cv.notify_all();
			}
			if (ok)
				PGS_LOG_PRINTF("[pgs] pipeline cache: saved %zu bytes (%s)\n", data.size(), reason.c_str());
			else
				PGS_LOG_PRINTF("[pgs] pipeline cache: write or rename failed (%s, errno %d)\n", reason.c_str(), errno);
			PGS_LOG_FLUSH();
		}
	}

	std::mutex mutex;
	std::condition_variable cv;
	std::condition_variable done_cv;
	std::vector<u8> pending;
	std::string why;
	bool has_pending = false;
	bool active = false;
};

// Only the GS thread creates/submits/waits. A clean cache needs no detached
// helper or stack allocation, including on the renderer shutdown path.
static PGSPipelineCacheWriter *s_pgs_writer = nullptr;

static void pgs_save_pipeline_cache(Vulkan::Device &dev, const char *why, bool periodic = false)
{
	if (!pgs_pipeline_cache_enabled())
		return;
	// A periodic write may already contain the final version. Wait for its
	// rename before deciding whether a forced save needs another full copy.
	if (!periodic && s_pgs_writer)
		s_pgs_writer->WaitIdle();
	std::vector<u8> data;
	size_t size = 0;
	if (!pgs_snapshot_pipeline_cache(dev, data, size, periodic) || size == s_pgs_cache_saved_size.load(std::memory_order_relaxed))
		return;
	if (!s_pgs_writer)
		s_pgs_writer = new PGSPipelineCacheWriter();
	s_pgs_writer->Submit(std::move(data), why);
}

static void pgs_wait_pipeline_cache_writes()
{
	if (s_pgs_writer)
		s_pgs_writer->WaitIdle();
}
#endif

// PS4 port: the Caliza "Resolution" menu writes upscale_multiplier, which paraLLEl-GS does
// not use - its image quality control is super sampling. When pgsSuperSampling is not set
// in the ini (0), derive the closest visual equivalent from the menu value: Nx linear
// resolution is ~N^2 samples per pixel, so 2x -> X4, 3x -> X8, 4x and up -> X16. An explicit
// pgsSuperSampling ini value always wins (1=X2 vertical, 2=X4, 3=X4 ordered, 4=X8, 5=X16),
// which keeps the cheaper X2 mode reachable for testing on the console.
static u8 effective_super_sampling_setting()
{
#ifdef CALIZA_LAB
	if (caliza::lab::Instance().Compatibility())
		return 0; // 1x for this diagnostic launch only
#endif
	if (GSConfig.PGSSuperSampling != 0)
		return GSConfig.PGSSuperSampling;
	const float m = GSConfig.UpscaleMultiplier;
	if (m >= 3.5f)
		return 5;
	if (m >= 2.5f)
		return 4;
	if (m >= 1.5f)
		return 2;
	return 0;
}

static ParsedSuperSampling parse_super_sampling_options(u8 super_sampling)
{
	ParsedSuperSampling parsed = {};

	if (super_sampling > 5)
		super_sampling = 5;

	parsed.ordered = super_sampling == 3;

	if (super_sampling >= 3)
		super_sampling--;
	parsed.super_sampling = SuperSampling(1u << super_sampling);

	return parsed;
}

#ifdef ORBIS_VULKAN
extern bool OrbisFlag(const char* name);

// PS4 port: flags/pgsts turns on parallel-gs's own GPU timestamps (per render pass), logged in
// the [pgs] stats line as ms per window. The query consumption is non-blocking by design, so a
// winsys that never signals them cannot hang the GS thread (it only grows the pending deque
// slowly, which is acceptable for a diagnostic flag). Needs proper testing on the console.
static bool pgs_gpu_timestamps_enabled()
{
	static const bool enabled = OrbisFlag("pgsts");
	return enabled;
}

// GPU timestamp work accumulated while flags/pgsts is active. The per-second
// ticker diffs this monotonic counter; it is work time summed across compute
// stages, not a fence or CPU wait proxy.
std::atomic<u64> g_orbis_pgs_gpu_work_ns{0};
#endif

bool GSRendererPGS::Init()
{
#ifdef ORBIS_VULKAN
	// PS4 port (AI-assisted): flags/pgssync makes Granite flush every submission alone, wait for it and log it to
	// stderr ([pgs-sync]), so a GPU hang names the last command buffer the GPU didn't finish. Slow; diagnosis only.
	Vulkan::granite_submit_trace = OrbisFlag("pgssync");
	std::printf("[pgs] submit trace (flags/pgssync): %s\n", Vulkan::granite_submit_trace ? "on" : "off");
	std::fflush(stdout);
#endif
	// Always force the reload, since the other backends may clobber the volk pointers.
#ifdef ORBIS_VULKAN
	if (!Context::init_loader(vk_icdGetInstanceProcAddr, true))
		return false;
#else
	if (!Context::init_loader(nullptr, true))
		return false;
#endif

	wsi.set_platform(this);
	wsi.set_frame_duplication_aware(true);
	bool ret = wsi.init_simple(1, {});
	if (!ret)
		return false;

#ifdef ORBIS_VULKAN
	pgs_load_pipeline_cache(wsi.get_device());
#endif

	// We will cycle through many memory contexts per frame most likely.
#ifdef ORBIS_VULKAN
	// 24 contexts gives ~1.5-2 frames of headroom after raising MinimumPrimitivesForFlush.
	// Escape hatches: flags/pgs12ctx (Ronda 2/3 default) or flags/pgs32ctx.
	const unsigned frame_contexts = OrbisFlag("pgs32ctx") ? 32u : (OrbisFlag("pgs12ctx") ? 12u : 24u);
	wsi.get_device().init_frame_contexts(frame_contexts);
	std::printf("[pgs] frame contexts: %u (flags/pgs12ctx, flags/pgs32ctx)\n", frame_contexts);
	std::fflush(stdout);
#else
	wsi.get_device().init_frame_contexts(12);
#endif

	ResourceLayout layout;
	Shaders<> suite(wsi.get_device(), layout, 0);
	upscale_program = wsi.get_device().request_program(suite.upscale_vert, suite.upscale_frag);
	sharpen_program = wsi.get_device().request_program(suite.sharpen_vert, suite.sharpen_frag);
	blit_program = wsi.get_device().request_program(suite.quad, suite.blit);

	GSOptions opts = {};
	opts.vram_size = GSLocalMemory::m_vmsize;
#ifdef ORBIS_VULKAN
	// Device-local VRAM (GARLIC) is the fast path. An empty flags/pgsonion file selects the
	// CPU-coherent path (ONION) so the two can be compared on the same package.
	opts.prefer_device_local_vram = !OrbisFlag("pgsonion");
	opts.prefer_device_local_attribute_scratch = OrbisFlag("pgsgarlicattr");
	opts.enable_extended_simple_variants = OrbisFlag("pgsshaderexp");
	opts.enable_no_fog_dither_date = !OrbisFlag("pgsnoshaderopt");
	std::printf("[pgs] vram mode: %s (flags/pgsonion)\n", opts.prefer_device_local_vram ? "GARLIC" : "ONION");
	std::printf("[pgs] attribute scratch: %s (flags/pgsgarlicattr)\n",
	    opts.prefer_device_local_attribute_scratch ? "device-local+staging" : "default");
	std::printf("[pgs] no-fog-dither-date: %s (flags/pgsnoshaderopt)\n",
	    opts.enable_no_fog_dither_date ? "on" : "off");
	std::printf("[pgs] extended simple variants: %s (flags/pgsshaderexp)\n",
	    opts.enable_extended_simple_variants ? "on" : "off");
	std::fflush(stdout);
#endif

	auto parsed = parse_super_sampling_options(effective_super_sampling_setting());
	opts.super_sampling = parsed.super_sampling;
	opts.ordered_super_sampling = parsed.ordered;

	opts.dynamic_super_sampling = true;
	opts.super_sampled_textures = GSConfig.PGSSuperSampleTextures != 0;
	if (!iface.init(&wsi.get_device(), opts))
		return false;

#ifdef CALIZA_LAB
	caliza::lab::Instance().SetPGS(true);
	if (caliza::lab::Instance().Compatibility())
		std::printf("[lab] paraLLEl-GS compatibility trial: 1x, synced readbacks, no blend demotion or promotion\n");
#endif
	current_super_sampling = opts.super_sampling;
	current_ordered_super_sampling = opts.ordered_super_sampling;
	current_super_sample_textures = opts.super_sampled_textures;

	Hacks hacks;
	hacks.disable_mipmaps = GSConfig.PGSDisableMipmaps != 0;
	hacks.unsynced_readbacks = GSConfig.PGSDisableReadbackSync != 0;
	hacks.backbuffer_promotion = GSConfig.PGSSharpBackbuffer != 0;
	hacks.allow_blend_demote = GSConfig.PGSBlendDemotion != 0;
#ifdef ORBIS_VULKAN
	hacks.fast_msaa = OrbisFlag("pgsmsaa");
	hacks.coarse_tile_bias = OrbisFlag("pgstilewide") ? 1 : 0;
#endif
#ifdef CALIZA_LAB
	if (caliza::lab::Instance().Compatibility())
	{
		hacks.unsynced_readbacks = false;
		hacks.allow_blend_demote = false;
		hacks.backbuffer_promotion = false;
	}
#endif
	iface.set_hacks(hacks);

	return true;
}

void GSRendererPGS::Reset(bool /*hardware_reset*/)
{
	iface.reset_context_state();

#ifdef ORBIS_VULKAN
	if (pgs_gpu_timestamps_enabled())
	{
		DebugMode dbg = {};
		dbg.timestamps = true;
		iface.set_debug_mode(dbg);
		static bool s_pgsts_logged = false;
		if (!s_pgsts_logged)
		{
			s_pgsts_logged = true;
			std::printf("[pgs] GPU timestamps enabled (flags/pgsts)\n");
			std::fflush(stdout);
		}
	}
#endif
}

#ifdef ORBIS_VULKAN
void GSRendererPGS::SavePipelineCache(const char *why)
{
	pgs_save_pipeline_cache(wsi.get_device(), why);
	// Explicit saves happen when the VM is stopping or the renderer is going away. Unlike the
	// periodic gameplay save, these must include the background disk write before returning.
	pgs_wait_pipeline_cache_writes();
}

GSRendererPGS::~GSRendererPGS()
{
#ifdef CALIZA_LAB
	caliza::lab::Instance().SetPGS(false);
	if (lab_fence)
		caliza::lab::Instance().PublishFrame(0, 0, {});
#endif
	// PS4 port: keep the pipelines this session compiled for the next boot. Vulkan object
	// teardown happens after this in the member destructors, so the device is still valid.
	pgs_save_pipeline_cache(wsi.get_device(), "renderer closed");
	pgs_wait_pipeline_cache_writes();
}
#endif

void GSRendererPGS::UpdateConfig()
{
	auto parsed = parse_super_sampling_options(effective_super_sampling_setting());

	if (parsed.super_sampling != current_super_sampling || parsed.ordered != current_ordered_super_sampling ||
	    current_super_sample_textures != bool(GSConfig.PGSSuperSampleTextures))
	{
		iface.set_super_sampling_rate(parsed.super_sampling, parsed.ordered, GSConfig.PGSSuperSampleTextures != 0);
#ifdef ORBIS_VULKAN
		std::printf("[pgs] super sampling X%u%s (upscale_multiplier=%.1f, pgsSuperSampling=%u)\n",
			unsigned(parsed.super_sampling), parsed.ordered ? " ordered" : "", GSConfig.UpscaleMultiplier,
			unsigned(GSConfig.PGSSuperSampling));
		std::fflush(stdout);
#endif
		current_super_sampling = parsed.super_sampling;
		current_ordered_super_sampling = parsed.ordered;
		current_super_sample_textures = GSConfig.PGSSuperSampleTextures != 0;
	}

	Hacks hacks;
	hacks.disable_mipmaps = GSConfig.PGSDisableMipmaps != 0;
	hacks.unsynced_readbacks = GSConfig.PGSDisableReadbackSync != 0;
	hacks.backbuffer_promotion = GSConfig.PGSSharpBackbuffer != 0;
	hacks.allow_blend_demote = GSConfig.PGSBlendDemotion != 0;
#ifdef ORBIS_VULKAN
	hacks.fast_msaa = OrbisFlag("pgsmsaa");
	hacks.coarse_tile_bias = OrbisFlag("pgstilewide") ? 1 : 0;
#endif
#ifdef CALIZA_LAB
	if (caliza::lab::Instance().Compatibility())
	{
		hacks.unsynced_readbacks = false;
		hacks.allow_blend_demote = false;
		hacks.backbuffer_promotion = false;
	}
#endif
	iface.set_hacks(hacks);
}

int GSRendererPGS::GetSaveStateSize(int version)
{
	return GSState::GetSaveStateSize(version);
}

static void write_data(u8*& dst, const void* src, size_t size)
{
	memcpy(dst, src, size);
	dst += size;
}

template <typename T>
static void write_reg(u8*& data, T t)
{
	write_data(data, &t, sizeof(t));
}

static void read_data(const u8*& src, void* dst, size_t size)
{
	memcpy(dst, src, size);
	src += size;
}

template <typename T>
static void read_reg(const u8*& src, T &t)
{
	read_data(src, &t, sizeof(t));
}

int GSRendererPGS::Freeze(freezeData* data, bool sizeonly)
{
	constexpr uint32_t version = 8; // v9 doesn't add anything meaningful for us.
	if (sizeonly)
	{
		data->size = GetSaveStateSize(version);
		return 0;
	}

	if (!data->data || data->size < GetSaveStateSize(version))
		return -1;

	const void *vram = iface.map_vram_read(0, GSLocalMemory::m_vmsize);
	auto &regs = iface.get_register_state();

	u8 *ptr = data->data;

	write_reg(ptr, version);
	write_reg(ptr, regs.prim);
	write_reg(ptr, regs.prmodecont);
	write_reg(ptr, regs.texclut);
	write_reg(ptr, regs.scanmsk);
	write_reg(ptr, regs.texa);
	write_reg(ptr, regs.fogcol);
	write_reg(ptr, regs.dimx);
	write_reg(ptr, regs.dthe);
	write_reg(ptr, regs.colclamp);
	write_reg(ptr, regs.pabe);
	write_reg(ptr, regs.bitbltbuf);
	write_reg(ptr, regs.trxdir);
	write_reg(ptr, regs.trxpos);
	write_reg(ptr, regs.trxreg);
	write_reg(ptr, regs.trxreg); // Dummy value

	for (const auto &ctx : regs.ctx)
	{
		write_reg(ptr, ctx.xyoffset);
		write_reg(ptr, ctx.tex0);
		write_reg(ptr, ctx.tex1);
		write_reg(ptr, ctx.clamp);
		write_reg(ptr, ctx.miptbl_1_3);
		write_reg(ptr, ctx.miptbl_4_6);
		write_reg(ptr, ctx.scissor);
		write_reg(ptr, ctx.alpha);
		write_reg(ptr, ctx.test);
		write_reg(ptr, ctx.fba);
		write_reg(ptr, ctx.frame);
		write_reg(ptr, ctx.zbuf);
	}

	write_reg(ptr, regs.rgbaq);
	write_reg(ptr, regs.st);
	write_reg(ptr, regs.uv.words[0]);
	write_reg(ptr, regs.fog.words[0]);
	// XYZ register, fill with dummy.
	write_reg(ptr, Reg64<XYZBits>{0});

	write_reg(ptr, UINT32_MAX); // Dummy GIFReg
	write_reg(ptr, UINT32_MAX);

	// Dummy transfer X/Y
	write_reg(ptr, uint32_t(0));
	write_reg(ptr, uint32_t(0));

	// v9 adds a lot more dummy stuff here which we don't care about

	write_data(ptr, vram, GSLocalMemory::m_vmsize);

	// 4 GIF paths
	for (int i = 0; i < 4; i++)
	{
		auto gif_path = iface.get_gif_path(i);
		gif_path.tag.NLOOP -= gif_path.loop;
		write_data(ptr, &gif_path.tag, sizeof(gif_path.tag));
		write_reg(ptr, gif_path.reg);
	}

	// internal_Q
	write_reg(ptr, regs.internal_q);
	return 0;
}

int GSRendererPGS::Defrost(freezeData* data)
{
	constexpr uint32_t expected_version = 8; // v9 doesn't add anything meaningful for us.

	if (!data || !data->data || data->size == 0)
		return -1;

	if (data->size < GetSaveStateSize(expected_version))
		return -1;

	const u8* ptr = data->data;
	auto &regs = iface.get_register_state();

	u32 version;
	read_reg(ptr, version);

	if (version != expected_version && version != GSState::STATE_VERSION)
	{
		Console.Error("GS: Savestate version is incompatible.  Load aborted.");
		return -1;
	}

	if (data->size < GetSaveStateSize(version))
		return -1;

	read_reg(ptr, regs.prim);
	read_reg(ptr, regs.prmodecont);
	read_reg(ptr, regs.texclut);
	read_reg(ptr, regs.scanmsk);
	read_reg(ptr, regs.texa);
	read_reg(ptr, regs.fogcol);
	read_reg(ptr, regs.dimx);
	read_reg(ptr, regs.dthe);
	read_reg(ptr, regs.colclamp);
	read_reg(ptr, regs.pabe);
	read_reg(ptr, regs.bitbltbuf);
	read_reg(ptr, regs.trxdir);
	read_reg(ptr, regs.trxpos);
	read_reg(ptr, regs.trxreg);
	// Dummy value
	ptr += sizeof(uint64_t);

	for (auto &ctx : regs.ctx)
	{
		read_reg(ptr, ctx.xyoffset);
		read_reg(ptr, ctx.tex0);
		read_reg(ptr, ctx.tex1);
		read_reg(ptr, ctx.clamp);
		read_reg(ptr, ctx.miptbl_1_3);
		read_reg(ptr, ctx.miptbl_4_6);
		read_reg(ptr, ctx.scissor);
		read_reg(ptr, ctx.alpha);
		read_reg(ptr, ctx.test);
		read_reg(ptr, ctx.fba);
		read_reg(ptr, ctx.frame);
		read_reg(ptr, ctx.zbuf);
	}

	read_reg(ptr, regs.rgbaq);
	read_reg(ptr, regs.st);
	read_reg(ptr, regs.uv.words[0]);
	read_reg(ptr, regs.fog.words[0]);
	// XYZ register, fill with dummy.
	ptr += sizeof(uint64_t);

	// Dummy GIFReg
	ptr += 2 * sizeof(uint32_t);

	// Dummy transfer X/Y
	ptr += 2 * sizeof(uint32_t);

	if (version >= 9)
	{
		// Dummy transfer params. Just skip those until we know what to do about them.
		ptr += GetSaveStateSize(version) - GetSaveStateSize(expected_version);
	}

	void *vram = iface.map_vram_write(0, GSLocalMemory::m_vmsize);
	read_data(ptr, vram, GSLocalMemory::m_vmsize);
	iface.end_vram_write(0, GSLocalMemory::m_vmsize);

	// 4 GIF paths
	for (int i = 0; i < 4; i++)
	{
		auto gif_path = iface.get_gif_path(i);
		gif_path.tag.NLOOP -= gif_path.loop;
		read_data(ptr, &gif_path.tag, sizeof(gif_path.tag));
		gif_path.loop = 0;
		read_reg(ptr, gif_path.reg);
	}

	// internal_Q
	read_reg(ptr, iface.get_register_state().internal_q);

	iface.clobber_register_state();
	return 0;
}

#ifdef ORBIS_VULKAN
namespace
{
struct PGSBlackGuardState
{
	u32 consecutive = 0;
	bool alerted = false;
	u32 shown0 = 0, noimg = 0, int0 = 0, begin = 0, present = 0;
	u32 win_shown0 = 0, win_noimg = 0, win_int0 = 0, win_begin = 0, win_present = 0;
	u64 compile_fail_win50 = 0, submit_fail_win50 = 0;
};

PGSBlackGuardState s_pgs_black;

void pgs_black_note_frame(bool begin_failed, bool present_failed, bool no_image, bool internal_zero,
                          u32 render_passes, u32 internal_width, u32 internal_height)
{
	const bool bad = begin_failed || present_failed || no_image || internal_zero;
	if (!bad)
	{
		if (s_pgs_black.alerted)
		{
			PGS_LOG_PRINTF("[pgs-black] recovered after %u bad vsyncs internal=%ux%u render_passes=%u\n",
				s_pgs_black.consecutive, internal_width, internal_height, render_passes);
			PGS_LOG_FLUSH();
		}
		s_pgs_black.consecutive = 0;
		s_pgs_black.alerted = false;
		s_pgs_black.shown0 = s_pgs_black.noimg = s_pgs_black.int0 = 0;
		s_pgs_black.begin = s_pgs_black.present = 0;
		return;
	}

	s_pgs_black.consecutive++;
	// Causes are independent, not a priority chain: one vsync can fail begin
	// and still have no game image, and the counters must describe both facts.
	if (begin_failed)
	{
		s_pgs_black.begin++;
		s_pgs_black.win_begin++;
	}
	if (present_failed)
	{
		s_pgs_black.present++;
		s_pgs_black.win_present++;
	}
	if (internal_zero)
	{
		s_pgs_black.int0++;
		s_pgs_black.win_int0++;
	}
	if (no_image)
	{
		s_pgs_black.noimg++;
		s_pgs_black.win_noimg++;
	}
	if (no_image || internal_zero)
	{
		s_pgs_black.shown0++;
		s_pgs_black.win_shown0++;
	}

	if (s_pgs_black.consecutive == 150 ||
	    (s_pgs_black.consecutive > 150 && (s_pgs_black.consecutive - 150) % 250 == 0))
	{
		PGS_LOG_PRINTF("[pgs-black] ALERT%s consecutive_bad_vsyncs=%u shown0=%u noimg=%u int0=%u begin=%u present=%u compile_fail_win50=%llu submit_fail_win50=%llu render_passes=%u\n",
			s_pgs_black.alerted ? " still_black" : "", s_pgs_black.consecutive,
			s_pgs_black.shown0, s_pgs_black.noimg, s_pgs_black.int0, s_pgs_black.begin, s_pgs_black.present,
			static_cast<unsigned long long>(s_pgs_black.compile_fail_win50),
			static_cast<unsigned long long>(s_pgs_black.submit_fail_win50), render_passes);
		PGS_LOG_FLUSH();
		s_pgs_black.alerted = true;
	}
}
}
#endif

void GSRendererPGS::VSync(u32 field, bool registers_written)
{
#ifdef ORBIS_VULKAN
	OrbisCpuSample(1);
#endif
	if (dump)
	{
		if (dump->VSync(field, dump_frames == 0, reinterpret_cast<GSPrivRegSet *>(priv)))
			dump.reset();
		else if (dump_frames != 0)
			dump_frames--;
	}

	iface.flush();
	iface.get_priv_register_state() = *priv;

	VSyncInfo info = {};

	info.phase = field;

	// Apparently this is needed for some games. It's set by game-fixes.
	// I assume this problem exists at a higher level than whatever GS controls, so we'll just
	// apply this hack too.
	if (GSConfig.InterlaceMode != GSInterlaceMode::Automatic)
		info.phase ^= (static_cast<int>(GSConfig.InterlaceMode) - 2) & 1;

	info.anti_blur = GSConfig.PCRTCAntiBlur;
	info.force_progressive = true;
	info.overscan = GSConfig.PCRTCOverscan;
	info.crtc_offsets = GSConfig.PCRTCOffsets;
	info.dst_access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
	info.dst_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	info.dst_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	// The scaling blur is technically a blur ...
	info.adapt_to_internal_horizontal_resolution = GSConfig.PCRTCAntiBlur;
	info.raw_circuit_scanout = true;
	info.high_resolution_scanout = GSConfig.PGSHighResScanout != 0;

	auto stats = iface.consume_flush_stats();
#ifdef ORBIS_VULKAN
	if (pgs_gpu_timestamps_enabled())
	{
		static double s_gpu_work_prev[int(TimestampType::Count)] = {};
		static bool s_gpu_work_prev_valid = false;
		double cur[int(TimestampType::Count)];
		double delta = 0.0;
		for (int i = 0; i < int(TimestampType::Count); i++)
		{
			cur[i] = iface.get_accumulated_timestamps(TimestampType(i));
			if (s_gpu_work_prev_valid && cur[i] >= s_gpu_work_prev[i])
				delta += cur[i] - s_gpu_work_prev[i];
		}
		if (s_gpu_work_prev_valid && delta > 0.0)
			g_orbis_pgs_gpu_work_ns.fetch_add(static_cast<u64>(delta * 1e9 + 0.5), std::memory_order_relaxed);
		for (int i = 0; i < int(TimestampType::Count); i++)
			s_gpu_work_prev[i] = cur[i];
		s_gpu_work_prev_valid = true;
	}
	// PS4 port (AI-assisted): once every 50 vsyncs, how many reached the display. Needs proper testing on the console.
	static u32 s_pgs_vs = 0, s_pgs_rp = 0, s_pgs_noimg = 0, s_pgs_nobegin = 0, s_pgs_shown = 0, s_pgs_skip = 0;
	static u64 s_pgs_total_shown = 0;
	s_pgs_vs++;
	s_pgs_rp += stats.num_render_passes;
	static u32 s_diag_ss = 0, s_diag_1x = 0, s_diag_alias = 0, s_diag_step = 0;
	static u32 s_diag_simple = 0, s_diag_fastmsaa = 0, s_diag_qclear = 0;
	static u32 s_diag_spec_simple = 0, s_diag_spec_notex = 0, s_diag_spec_nomip = 0, s_diag_spec_nofdd = 0;
	static u32 s_diag_specp_simple = 0, s_diag_specp_notex = 0, s_diag_specp_nomip = 0, s_diag_specp_nofdd = 0;
	static u32 s_diag_reasons[8] = {};
	static u32 s_diag_pressure[6] = {};
	s_diag_ss += stats.num_super_sample_dispatches;
	s_diag_1x += stats.num_single_sample_dispatches;
	s_diag_alias += stats.num_fb_z_alias;
	s_diag_step += stats.num_single_primitive_step;
	s_diag_simple += stats.num_simple_family_dispatches;
	s_diag_fastmsaa += stats.num_fast_msaa_dispatches;
	s_diag_qclear += stats.num_qword_clear_dispatches;
	s_diag_spec_simple += stats.num_simple_shading_passes;
	s_diag_spec_notex += stats.num_simple_no_texture_passes;
	s_diag_spec_nomip += stats.num_simple_no_mip_eligible_passes;
	s_diag_spec_nofdd += stats.num_no_fog_dither_date_eligible_passes;
	s_diag_specp_simple += stats.num_simple_shading_primitives;
	s_diag_specp_notex += stats.num_simple_no_texture_primitives;
	s_diag_specp_nomip += stats.num_simple_no_mip_eligible_primitives;
	s_diag_specp_nofdd += stats.num_no_fog_dither_date_eligible_primitives;
	for (int i = 0; i < 8; i++)
		s_diag_reasons[i] += stats.num_flush_reasons[i];
	for (int i = 0; i < 6; i++)
		s_diag_pressure[i] += stats.num_pressure_causes[i];
	static u32 s_pgs_cache_vs = 0;
	s_pgs_cache_vs++;
	// Every ~30 s: written only when the session compiled new pipelines since the last write.
	// The renderer's destructor is not reached on the console (back to the library re-executes
	// the eboot, closing the app kills the process), so this is the main save path.
	if (s_pgs_cache_vs >= 1500)
	{
		s_pgs_cache_vs = 0;
		pgs_save_pipeline_cache(wsi.get_device(), "new pipelines", true);
	}
	if (s_pgs_vs >= 50)
	{
		PGS_LOG_PRINTF("[pgs] last %u vsyncs: shown=%u (with game image %u) skipped_dup=%u begin_frame_failed=%u render_passes=%u | total shown %llu\n",
			s_pgs_vs, s_pgs_shown, s_pgs_shown - s_pgs_noimg, s_pgs_skip, s_pgs_nobegin, s_pgs_rp, (unsigned long long)s_pgs_total_shown);
		if (pgs_gpu_timestamps_enabled())
		{
			// GPU ms per pass over the window (accumulated counters, diffed). If the winsys never
			// signals timestamps these stay 0.0, which is itself the diagnostic.
			static double s_prev[int(TimestampType::Count)] = {};
			double cur[int(TimestampType::Count)];
			for (int i = 0; i < int(TimestampType::Count); i++)
				cur[i] = iface.get_accumulated_timestamps(TimestampType(i));
			PGS_LOG_PRINTF("[pgs-ts] gpu ms: shading=%.1f binning=%.1f tri=%.1f upload=%.1f copy=%.1f sync=%.1f palette=%.1f readback=%.1f vsync=%.1f heur=%.1f clear=%.1f\n",
				(cur[int(TimestampType::Shading)] - s_prev[int(TimestampType::Shading)]) * 1000.0,
				(cur[int(TimestampType::Binning)] - s_prev[int(TimestampType::Binning)]) * 1000.0,
				(cur[int(TimestampType::TriangleSetup)] - s_prev[int(TimestampType::TriangleSetup)]) * 1000.0,
				(cur[int(TimestampType::TextureUpload)] - s_prev[int(TimestampType::TextureUpload)]) * 1000.0,
				(cur[int(TimestampType::CopyVRAM)] - s_prev[int(TimestampType::CopyVRAM)]) * 1000.0,
				(cur[int(TimestampType::SyncHostToVRAM)] - s_prev[int(TimestampType::SyncHostToVRAM)]) * 1000.0,
				(cur[int(TimestampType::PaletteUpdate)] - s_prev[int(TimestampType::PaletteUpdate)]) * 1000.0,
				(cur[int(TimestampType::Readback)] - s_prev[int(TimestampType::Readback)]) * 1000.0,
				(cur[int(TimestampType::VSync)] - s_prev[int(TimestampType::VSync)]) * 1000.0,
				(cur[int(TimestampType::SingleSampleHeuristic)] - s_prev[int(TimestampType::SingleSampleHeuristic)]) * 1000.0,
				(cur[int(TimestampType::QwordClear)] - s_prev[int(TimestampType::QwordClear)]) * 1000.0);
			for (int i = 0; i < int(TimestampType::Count); i++)
				s_prev[i] = cur[i];
		}
		static u64 s_prev_fence_wait_ns = 0;
		const u64 fence_ns = wsi.get_device().get_accumulated_fence_wait_ns();
		const u64 fence_delta = fence_ns >= s_prev_fence_wait_ns ? fence_ns - s_prev_fence_wait_ns : 0;
		s_prev_fence_wait_ns = fence_ns;
		static u64 s_prev_queue_submits = 0;
		const u64 queue_submits = wsi.get_device().get_accumulated_queue_submits();
		const u64 submits_delta = queue_submits >= s_prev_queue_submits ? queue_submits - s_prev_queue_submits : 0;
		s_prev_queue_submits = queue_submits;
		static u64 s_prev_compile_fail = 0, s_prev_submit_fail = 0;
		const u64 compile_total = wsi.get_device().get_accumulated_pipeline_compile_failures();
		const u64 submit_total = wsi.get_device().get_accumulated_queue_submit_failures();
		const u64 compile_delta = compile_total >= s_prev_compile_fail ? compile_total - s_prev_compile_fail : 0;
		const u64 submit_delta = submit_total >= s_prev_submit_fail ? submit_total - s_prev_submit_fail : 0;
		s_prev_compile_fail = compile_total;
		s_prev_submit_fail = submit_total;
		s_pgs_black.compile_fail_win50 = compile_delta;
		s_pgs_black.submit_fail_win50 = submit_delta;
		const auto reason = [](FlushReason why) {
			const int i = int(why);
			return (i >= 0 && i < 8) ? s_diag_reasons[i] : 0u;
		};
		PGS_LOG_PRINTF("[pgs-diag] submits=%llu fence_wait_ms=%.1f ss_disp=%u 1x_disp=%u simplefam_disp=%u fastmsaa_disp=%u qclear_disp=%u compile_fail=%llu submit_fail=%llu spec_simple=%u spec_notex=%u spec_nomip=%u spec_nofdd=%u specp_simple=%u specp_notex=%u specp_nomip=%u specp_nofdd=%u alias=%u step=%u reasons=sub:%u,tex:%u,copy:%u,ovf:%u,fbp:%u,host:%u,pres:%u pcause=prims:%u,rp:%u,img:%u,scratch:%u,copies:%u,pal:%u black=shown0:%u,noimg:%u,int0:%u,begin:%u,present:%u,consec:%u\n", 
			static_cast<unsigned long long>(submits_delta), static_cast<double>(fence_delta) / 1e6,
			s_diag_ss, s_diag_1x, s_diag_simple, s_diag_fastmsaa, s_diag_qclear,
			static_cast<unsigned long long>(compile_delta), static_cast<unsigned long long>(submit_delta),
			s_diag_spec_simple, s_diag_spec_notex, s_diag_spec_nomip, s_diag_spec_nofdd,
			s_diag_specp_simple, s_diag_specp_notex, s_diag_specp_nomip, s_diag_specp_nofdd,
			s_diag_alias, s_diag_step,
			reason(FlushReason::SubmissionFlush), reason(FlushReason::TextureHazard), reason(FlushReason::CopyHazard),
			reason(FlushReason::Overflow), reason(FlushReason::FBPointer), reason(FlushReason::HostAccess),
			reason(FlushReason::PressureFlush),
			s_diag_pressure[0], s_diag_pressure[1], s_diag_pressure[2], s_diag_pressure[3], s_diag_pressure[4], s_diag_pressure[5],
			s_pgs_black.win_shown0, s_pgs_black.win_noimg, s_pgs_black.win_int0,
			s_pgs_black.win_begin, s_pgs_black.win_present, s_pgs_black.consecutive);
		if (compile_delta || submit_delta)
		{
			PGS_LOG_PRINTF("[pgs-black] ALERT pipeline/submit failure compile_fail_win50=%llu submit_fail_win50=%llu consecutive_bad_vsyncs=%u\n",
				static_cast<unsigned long long>(compile_delta), static_cast<unsigned long long>(submit_delta), s_pgs_black.consecutive);
		}
		s_diag_ss = s_diag_1x = s_diag_alias = s_diag_step = 0;
		s_diag_simple = s_diag_fastmsaa = s_diag_qclear = 0;
		s_diag_spec_simple = s_diag_spec_notex = s_diag_spec_nomip = s_diag_spec_nofdd = 0;
		s_diag_specp_simple = s_diag_specp_notex = s_diag_specp_nomip = s_diag_specp_nofdd = 0;
		s_pgs_black.win_shown0 = s_pgs_black.win_noimg = s_pgs_black.win_int0 = 0;
		s_pgs_black.win_begin = s_pgs_black.win_present = 0;
		for (int i = 0; i < 8; i++)
			s_diag_reasons[i] = 0;
		for (int i = 0; i < 6; i++)
			s_diag_pressure[i] = 0;
		PGS_LOG_FLUSH();
		s_pgs_vs = s_pgs_rp = s_pgs_noimg = s_pgs_nobegin = s_pgs_shown = s_pgs_skip = 0;
	}
#endif
	bool frame_is_duped = !registers_written && stats.num_render_passes == 0 && stats.num_copies == 0 && iface.vsync_can_skip(info);

	// Don't waste GPU time scanning out the same thing twice.
	if (!frame_is_duped || !vsync.image)
		vsync = iface.vsync(info);
#ifdef CALIZA_LAB
	// A static menu may skip every subsequent present, including our fence poll.
	capture_lab_frame();
#endif

	// Experimental heuristic. If running on an iGPU / APU, we're quite wary about draining the GPU for work
	// in GPU bound scenarios. This should keep the GPU better fed at the cost of a little more latency.
	if (wsi.get_device().get_gpu_properties().deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU &&
	    frame_is_duped && !GSConfig.SkipDuplicateFrames)
	{
		wsi.set_next_present_is_duplicated();
	}

	if (GSConfig.SkipDuplicateFrames && has_presented_in_current_swapchain && frame_is_duped)
	{
#ifdef ORBIS_VULKAN
		s_pgs_skip++;
#endif
		PerformanceMetrics::Update(false, false, true);
		return;
	}

	if (vsync.image)
	{
		last_internal_width = vsync.internal_width;
		last_internal_height = vsync.internal_height;
		if (vsync.high_resolution_scanout)
		{
			last_internal_width *= 2;
			last_internal_height *= 2;
		}
	}

	if (!present(frame_is_duped))
	{
#ifdef ORBIS_VULKAN
		s_pgs_nobegin++;
		pgs_black_note_frame(true, false, !vsync.image,
			vsync.image && (vsync.internal_width == 0 || vsync.internal_height == 0), stats.num_render_passes,
			last_internal_width, last_internal_height);
#endif
		return;
	}
#ifdef ORBIS_VULKAN
	s_pgs_shown++;
	s_pgs_total_shown++;
	OrbisGSPerfTickExternal();
	if (!vsync.image)
		s_pgs_noimg++;
	pgs_black_note_frame(false, last_present_end_frame_failed, !vsync.image,
		vsync.image && (vsync.internal_width == 0 || vsync.internal_height == 0), stats.num_render_passes,
		last_internal_width, last_internal_height);
	if (s_pgs_total_shown == 1)
	{
		std::printf("[pgs] first image sent to the display (game image: %s, internal %ux%u)\n", vsync.image ? "yes" : "no",
			last_internal_width, last_internal_height);
		std::fflush(stdout);
	}
#endif

	PerformanceMetrics::Update(registers_written, stats.num_render_passes != 0, false);
}

#ifdef CALIZA_LAB
void GSRendererPGS::capture_lab_frame()
{
	auto& lab = caliza::lab::Instance();
	constexpr unsigned width = 640, height = 480;
	auto& dev = wsi.get_device();
	if (lab_fence)
	{
		if (!lab_fence->wait_timeout(0))
			return;
		std::vector<uint32_t> pixels;
		if (const void* data = dev.map_host_buffer(*lab_buffer, MEMORY_ACCESS_READ_BIT))
		{
			const auto* rgba = static_cast<const uint32_t*>(data);
			pixels.assign(rgba, rgba + width * height);
			dev.unmap_host_buffer(*lab_buffer, MEMORY_ACCESS_READ_BIT);
		}
		lab_fence.reset();
		lab_target.reset();
		lab_buffer.reset();
		lab.PublishFrame(width, height, std::move(pixels));
		return;
	}

	if (!lab.TakeRequest())
		return;
	if (!vsync.image || !vsync.internal_width || !vsync.internal_height || !vsync.mode_width || !vsync.mode_height)
		return lab.PublishFrame(0, 0, {});

	// Sample the scanout like present(). Neither the scanout nor VideoOut
	// needs TRANSFER_SRC. The sRGB target encodes the linear blit for PNG.
	float aspect = GetCurrentAspectRatioFloat(priv->smode1.CMOD == 0);
	aspect *= (float(vsync.internal_width) / vsync.mode_width) / (float(vsync.internal_height) / vsync.mode_height);
	if (!(aspect > 0.0f) || !std::isfinite(aspect))
		return lab.PublishFrame(0, 0, {});
	const float w = std::clamp(std::round(height * aspect), 1.0f, float(width));
	const float h = std::clamp(std::round(width / aspect), 1.0f, float(height));

	auto info = ImageCreateInfo::render_target(width, height, VK_FORMAT_R8G8B8A8_SRGB);
	info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	lab_target = dev.create_image(info);
	BufferCreateInfo buffer = {};
	buffer.size = width * height * 4;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	buffer.domain = BufferDomain::CachedHost;
	lab_buffer = dev.create_buffer(buffer);
	if (!lab_target || !lab_buffer)
	{
		lab_target.reset();
		lab_buffer.reset();
		return lab.PublishFrame(0, 0, {});
	}

	auto cmd = dev.request_command_buffer();
	cmd->image_barrier(*lab_target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
		VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
	RenderPassInfo rp = {};
	rp.num_color_attachments = 1;
	rp.color_attachments[0] = &lab_target->get_view();
	rp.clear_attachments = rp.store_attachments = 1;
	cmd->begin_render_pass(rp);
	render_blit(*cmd, vsync.image->get_view(), std::round((width - w) / 2), std::round((height - h) / 2), w, h);
	cmd->end_render_pass();
	cmd->image_barrier(*lab_target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
	VkBufferImageCopy copy = {};
	copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	copy.imageExtent = {width, height, 1};
	cmd->copy_image_to_buffer(*lab_buffer, *lab_target, 1, &copy);
	cmd->buffer_barrier(*lab_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
	dev.submit(cmd, &lab_fence);
	if (!lab_fence)
		lab.PublishFrame(0, 0, {});
}
#endif

bool GSRendererPGS::present(bool frame_is_duped)
{
	last_present_end_frame_failed = false;
	if (!has_wsi_begin_frame)
		has_wsi_begin_frame = wsi.begin_frame();
	if (!has_wsi_begin_frame)
		return false;

	auto &dev = wsi.get_device();

	float vp_offset_x = 0.0f;
	float vp_offset_y = 0.0f;
	float vp_width = 0.0f;
	float vp_height = 0.0f;

	if (GSConfig.LinearPresent != GSPostBilinearMode::BilinearSharp || !vsync.image)
		fsr_render_target.reset();

	bool fsr_render_is_valid = frame_is_duped && bool(fsr_render_target);

	if (vsync.image)
	{
		uint32_t fsr_width = dev.get_swapchain_view().get_view_width();
		uint32_t fsr_height = dev.get_swapchain_view().get_view_height();
		uint32_t new_width = fsr_width;
		uint32_t new_height = fsr_height;

		float display_aspect = float(fsr_width) / float(fsr_height);
		float game_aspect = GetCurrentAspectRatioFloat(priv->smode1.CMOD == 0);

		float horizontal_scanout_ratio = float(vsync.internal_width) / float(vsync.mode_width);
		float vertical_scanout_ratio = float(vsync.internal_height) / float(vsync.mode_height);
		game_aspect *= horizontal_scanout_ratio / vertical_scanout_ratio;

		if (display_aspect > game_aspect)
			new_width = uint32_t(std::round(float(fsr_height) * game_aspect));
		else
			new_height = uint32_t(std::round(float(fsr_width) / game_aspect));

		// This won't preserve the aspect ratio necessarily, but eh.
		if (GSConfig.IntegerScaling)
		{
			new_width -= new_width % vsync.image->get_width();
			new_height -= new_height % vsync.image->get_height();
			if (new_width == 0)
				new_width = fsr_width;
			if (new_height == 0)
				new_height = fsr_height;
		}

		vp_offset_x = std::round(0.5f * float(fsr_width - new_width));
		fsr_width = new_width;
		vp_offset_y = std::round(0.5f * float(fsr_height - new_height));
		fsr_height = new_height;

		// Safeguard against ridiculous situations.
		if (!fsr_width)
			fsr_width = 1;
		if (!fsr_height)
			fsr_height = 1;

		vp_width = float(fsr_width);
		vp_height = float(fsr_height);

		if (GSConfig.LinearPresent == GSPostBilinearMode::BilinearSharp)
		{
			if (!fsr_render_target || fsr_render_target->get_width() != fsr_width || fsr_render_target->get_height() != fsr_height)
			{
				auto fsr_info = ImageCreateInfo::render_target(fsr_width, fsr_height, VK_FORMAT_R8G8B8A8_UNORM);
				fsr_info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
				fsr_info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
				fsr_info.misc |= IMAGE_MISC_MUTABLE_SRGB_BIT;
				fsr_render_target = dev.create_image(fsr_info);
				fsr_render_is_valid = false;
			}
		}
	}

#ifdef ORBIS_VULKAN
	OrbisGSSetOsdResolution(vsync.image ? int(vsync.internal_width) : 0,
		vsync.image ? int(vsync.internal_height) : 0,
		int(std::round(vp_width)), int(std::round(vp_height)));
	prepare_osd_overlay(); // first: it drives the shared CPU-side composition of all the panels
	prepare_pause_overlay();
	prepare_bezel_overlay();
	prepare_challenge_icons();
	prepare_qr_overlay();
#endif
	auto cmd = dev.request_command_buffer();
	// No need to do the upscaling twice when duping frames.
	if (vsync.image && fsr_render_target && !fsr_render_is_valid)
		render_fsr(*cmd, vsync.image->get_view());
	cmd->begin_render_pass(dev.get_swapchain_render_pass(SwapchainRenderPass::ColorOnly));
	if (vsync.image)
	{
		// The RCAS pass is basically free.
		if (fsr_render_target)
			render_rcas(*cmd, fsr_render_target->get_view(), vp_offset_x, vp_offset_y, vp_width, vp_height);
		else
			render_blit(*cmd, vsync.image->get_view(), vp_offset_x, vp_offset_y, vp_width, vp_height);
	}
#ifdef ORBIS_VULKAN
	draw_bezel_overlay(*cmd);
	draw_pause_overlay(*cmd);
	draw_osd_overlay(*cmd);
	draw_challenge_icons(*cmd);
	draw_qr_overlay(*cmd); // last: over everything, as in the GSDevice path
#endif
	cmd->end_render_pass();
	dev.submit(cmd);

	last_present_end_frame_failed = !wsi.end_frame();
	has_wsi_begin_frame = false;
	// For pacing purposes.
	has_wsi_begin_frame = wsi.begin_frame();
	has_presented_in_current_swapchain = true;
	return true;
}

#ifdef ORBIS_VULKAN
// PS4 port (AI-assisted): the pause menu over paraLLEl-GS, which has no GSDevice for OrbisPauseMenuDraw. Needs proper
// testing on the console.
bool OrbisPauseMenuPanelPixels(int height, const uint32_t** px, int* w, int* h, uint32_t* dim, uint64_t* revision);
void OrbisGSPrepareOsdExternal();
bool OrbisBezelOverlayPixels(const uint32_t** px, int* w, int* h, uint32_t* gen);
int OrbisChallengeIconPixels(int max, const uint32_t** px, int* w, int* h, uint32_t* gen);
void OrbisQrPrepareExternal(int window_height);
bool OrbisQrOverlayPixels(const uint32_t** px, int* w, int* h, uint64_t* rev);
bool OrbisOsdOverlayPixels(int swapchain_height,
                           const uint32_t** pill_px, int* pill_w, int* pill_h, uint64_t* pill_rev,
                           const uint32_t** box_px, int* box_w, int* box_h, uint64_t* box_rev,
                           int* pill_stride, int* box_stride);

// Outside the render pass: the panel and the dim layer as images, uploaded again only when they change.
void GSRendererPGS::prepare_pause_overlay()
{
	auto &dev = wsi.get_device();
	const uint32_t *px = nullptr;
	int w = 0, h = 0;
	uint32_t dim = 0;
	uint64_t revision = 0;
	pause_visible = OrbisPauseMenuPanelPixels(int(dev.get_swapchain_view().get_view_height()), &px, &w, &h, &dim, &revision);
	if (!pause_visible)
		return;
	// The panel's colours are display (sRGB) values and the backbuffer is sRGB: read them back as sRGB.
	if (!pause_dim || pause_dim_color != dim)
	{
		const ImageInitialData init = { &dim, 0, 0 };
		pause_dim = dev.create_image(ImageCreateInfo::immutable_2d_image(1, 1, VK_FORMAT_R8G8B8A8_SRGB), &init);
		pause_dim_color = dim;
	}
	if (!pause_panel || pause_revision != revision)
	{
		const ImageInitialData init = { px, 0, 0 };
		pause_panel = dev.create_image(
			ImageCreateInfo::immutable_2d_image(unsigned(w), unsigned(h), VK_FORMAT_R8G8B8A8_SRGB), &init);
		pause_revision = revision;
	}
}

// Inside the swapchain pass, after the game: the dim over the whole screen, then the panel at the left edge.
void GSRendererPGS::draw_pause_overlay(CommandBuffer &cmd)
{
	if (!pause_visible || !pause_panel || !pause_dim)
		return;
	const auto &view = wsi.get_device().get_swapchain_view();
	cmd.set_opaque_state();
	cmd.set_depth_test(false, false);
	cmd.set_blend_enable(true);
	cmd.set_blend_factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
	                      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
	cmd.set_blend_op(VK_BLEND_OP_ADD);
	cmd.set_program(blit_program);
	cmd.set_texture(0, 0, pause_dim->get_view(), StockSampler::NearestClamp);
	cmd.set_viewport({ 0.0f, 0.0f, float(view.get_view_width()), float(view.get_view_height()), 0.0f, 1.0f });
	cmd.draw(3);
	cmd.set_texture(0, 0, pause_panel->get_view(), StockSampler::NearestClamp);
	cmd.set_viewport({ 0.0f, 0.0f, float(pause_panel->get_width()), float(pause_panel->get_height()), 0.0f, 1.0f });
	cmd.draw(3);
}
#endif

// The RetroAchievements challenge badges: CPU pixels per badge in GSRenderer.cpp, one image
// per badge here, re-uploaded only when the generation bumps (downloads finish rarely).
void GSRendererPGS::prepare_challenge_icons()
{
	const uint32_t *px[MaxChallengeIcons] = {};
	int w[MaxChallengeIcons] = {}, h[MaxChallengeIcons] = {};
	uint32_t gen = 0;
	const int n = OrbisChallengeIconPixels(MaxChallengeIcons, px, w, h, &gen);
	if (n == 0)
	{
		for (auto &img : challenge_icons)
			img.reset();
		challenge_icon_count = 0;
		challenge_icons_generation = gen;
		return;
	}
	if (gen == challenge_icons_generation && unsigned(n) == challenge_icon_count)
		return;
	auto &dev = wsi.get_device();
	const unsigned count = unsigned(std::min(n, int(MaxChallengeIcons)));
	for (unsigned i = 0; i < count; i++)
	{
		const ImageInitialData init = { px[i], 0, 0 };
		challenge_icons[i] = dev.create_image(
			ImageCreateInfo::immutable_2d_image(unsigned(w[i]), unsigned(h[i]), VK_FORMAT_R8G8B8A8_SRGB), &init);
	}
	for (unsigned i = count; i < MaxChallengeIcons; i++)
		challenge_icons[i].reset();
	challenge_icon_count = count;
	challenge_icons_generation = gen;
}

// Bottom right corner, newest on the left, same layout as the GSDevice draw (OrbisDrawChallengeIcons).
void GSRendererPGS::draw_challenge_icons(CommandBuffer &cmd)
{
	if (!challenge_icon_count)
		return;
	const auto &view = wsi.get_device().get_swapchain_view();
	const float ww = float(view.get_view_width()), wh = float(view.get_view_height());
	const float k = wh / 2160.0f;
	const float size = floorf(112.0f * k), gap = floorf(16.0f * k), margin = floorf(48.0f * k);
	const float y0 = wh - margin - size;
	float x1 = ww - margin;
	cmd.set_opaque_state();
	cmd.set_depth_test(false, false);
	cmd.set_blend_enable(true);
	cmd.set_blend_factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
	                      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
	cmd.set_blend_op(VK_BLEND_OP_ADD);
	cmd.set_program(blit_program);
	for (unsigned i = 0; i < challenge_icon_count; i++)
	{
		if (!challenge_icons[i])
			continue;
		cmd.set_texture(0, 0, challenge_icons[i]->get_view(), StockSampler::LinearClamp);
		cmd.set_viewport({ x1 - size, y0, size, size, 0.0f, 1.0f });
		cmd.draw(3);
		x1 -= size + gap;
	}
}

// The bezel (PNG overlay over the whole screen, alpha-blended) is loaded asynchronously into
// CPU pixels in GSRenderer.cpp; here it becomes an image once per (re)load or settings change.
void GSRendererPGS::prepare_bezel_overlay()
{
	const uint32_t *px = nullptr;
	int w = 0, h = 0;
	uint32_t gen = 0;
	if (!OrbisBezelOverlayPixels(&px, &w, &h, &gen))
	{
		bezel_image.reset();
		bezel_generation = 0;
		return;
	}
	if (bezel_image && bezel_generation == gen)
		return;
	const ImageInitialData init = { px, 0, 0 };
	bezel_image = wsi.get_device().create_image(
		ImageCreateInfo::immutable_2d_image(unsigned(w), unsigned(h), VK_FORMAT_R8G8B8A8_SRGB), &init);
	bezel_generation = gen;
}

// Full-screen, over the game and under the pause menu and the OSD, as in the GSDevice path.
void GSRendererPGS::draw_bezel_overlay(CommandBuffer &cmd)
{
	if (!bezel_image)
		return;
	const auto &view = wsi.get_device().get_swapchain_view();
	cmd.set_opaque_state();
	cmd.set_depth_test(false, false);
	cmd.set_blend_enable(true);
	cmd.set_blend_factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
	                      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
	cmd.set_blend_op(VK_BLEND_OP_ADD);
	cmd.set_program(blit_program);
	cmd.set_texture(0, 0, bezel_image->get_view(), StockSampler::LinearClamp);
	cmd.set_viewport({ 0.0f, 0.0f, float(view.get_view_width()), float(view.get_view_height()), 0.0f, 1.0f });
	cmd.draw(3);
}

// The settings QR panel is CPU-composed in GSRenderer.cpp once per showing; here it becomes an
// image when the revision changes. The composition is driven from the OSD prepare hook's frame.
void GSRendererPGS::prepare_qr_overlay()
{
	const uint32_t* px = nullptr;
	int w = 0, h = 0;
	uint64_t rev = 0;
	if (!OrbisQrOverlayPixels(&px, &w, &h, &rev))
	{
		qr_image.reset();
		qr_revision = 0;
		return;
	}
	if (qr_image && qr_revision == rev)
		return;
	// Already tightly packed, and create_image copies the initial data synchronously.
	const ImageInitialData init = { px, 0, 0 };
	qr_image = wsi.get_device().create_image(
		ImageCreateInfo::immutable_2d_image(unsigned(w), unsigned(h), VK_FORMAT_R8G8B8A8_SRGB), &init);
	qr_revision = rev;
}

// Same layout as the GSDevice draw (OrbisDrawQrPanel): flush to the right edge minus a small
// margin, vertically centered. Drawn last, over everything, as in the GSDevice path.
void GSRendererPGS::draw_qr_overlay(CommandBuffer& cmd)
{
	if (!qr_image)
		return;
	const auto& view = wsi.get_device().get_swapchain_view();
	const float ww = float(view.get_view_width());
	const float whf = float(view.get_view_height());
	const float x1 = ww - 60.0f * whf / 2160.0f;
	const float x0 = x1 - float(qr_image->get_width());
	const float y0 = std::floor((whf - float(qr_image->get_height())) * 0.5f);
	cmd.set_opaque_state();
	cmd.set_depth_test(false, false);
	cmd.set_blend_enable(true);
	cmd.set_blend_factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
	                      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
	cmd.set_blend_op(VK_BLEND_OP_ADD);
	cmd.set_program(blit_program);
	cmd.set_texture(0, 0, qr_image->get_view(), StockSampler::NearestClamp);
	cmd.set_viewport({ x0, y0, float(qr_image->get_width()), float(qr_image->get_height()), 0.0f, 1.0f });
	cmd.draw(3);
}

// The OSD (toast pills, fps/loads box) is CPU-composed in GSRenderer.cpp even without a GSDevice;
// here the composed subrects are packed tightly and re-uploaded only when their revision changes.
void GSRendererPGS::prepare_osd_overlay()
{
	OrbisGSPrepareOsdExternal();
	OrbisQrPrepareExternal(int(wsi.get_device().get_swapchain_view().get_view_height()));
	const uint32_t *pill_px = nullptr, *box_px = nullptr;
	int pill_w = 0, pill_h = 0, box_w = 0, box_h = 0, pill_stride = 0, box_stride = 0;
	uint64_t pill_rev = 0, box_rev = 0;
	auto &dev = wsi.get_device();
	if (!OrbisOsdOverlayPixels(int(dev.get_swapchain_view().get_view_height()),
			&pill_px, &pill_w, &pill_h, &pill_rev, &box_px, &box_w, &box_h, &box_rev, &pill_stride, &box_stride))
	{
		osd_pill.reset();
		osd_box.reset();
		return;
	}

	const auto upload_subrect = [this](Vulkan::Device& dev, const uint32_t* src, int stride, int w, int h) {
		osd_staging.resize(size_t(w) * size_t(h));
		for (int y = 0; y < h; y++)
			memcpy(osd_staging.data() + size_t(y) * size_t(w), src + size_t(y) * size_t(stride), size_t(w) * sizeof(uint32_t));
		const ImageInitialData init = { osd_staging.data(), 0, 0 };
		return dev.create_image(ImageCreateInfo::immutable_2d_image(unsigned(w), unsigned(h), VK_FORMAT_R8G8B8A8_SRGB), &init);
	};

	if (pill_px)
	{
		if (!osd_pill || osd_pill_revision != pill_rev || int(osd_pill->get_width()) != pill_w)
		{
			osd_pill = upload_subrect(dev, pill_px, pill_stride, pill_w, pill_h);
			osd_pill_revision = pill_rev;
		}
	}
	else
		osd_pill.reset();

	if (box_px)
	{
		if (!osd_box || osd_box_revision != box_rev || int(osd_box->get_width()) != box_w || int(osd_box->get_height()) != box_h)
		{
			osd_box = upload_subrect(dev, box_px, box_stride, box_w, box_h);
			osd_box_revision = box_rev;
		}
	}
	else
		osd_box.reset();
}

// Same layout as the GSDevice path (OrbisGLOSD): the toast pill centered at the top, the
// fps/loads box at the top right. Drawn after the pause panel so toasts stay visible over it.
void GSRendererPGS::draw_osd_overlay(CommandBuffer &cmd)
{
	if (!osd_pill && !osd_box)
		return;
	const auto &view = wsi.get_device().get_swapchain_view();
	const float ww = float(view.get_view_width());
	cmd.set_opaque_state();
	cmd.set_depth_test(false, false);
	cmd.set_blend_enable(true);
	cmd.set_blend_factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
	                      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
	cmd.set_blend_op(VK_BLEND_OP_ADD);
	cmd.set_program(blit_program);
	if (osd_pill)
	{
		const float px0 = (ww - float(osd_pill->get_width())) * 0.5f;
		cmd.set_texture(0, 0, osd_pill->get_view(), StockSampler::NearestClamp);
		cmd.set_viewport({ px0, 28.0f, float(osd_pill->get_width()), float(osd_pill->get_height()), 0.0f, 1.0f });
		cmd.draw(3);
	}
	if (osd_box)
	{
		const float bx0 = ww - 28.0f - float(osd_box->get_width());
		cmd.set_texture(0, 0, osd_box->get_view(), StockSampler::NearestClamp);
		cmd.set_viewport({ bx0, 28.0f, float(osd_box->get_width()), float(osd_box->get_height()), 0.0f, 1.0f });
		cmd.draw(3);
	}
}

void GSRendererPGS::PresentCurrentFrame()
{
	// The idle re-presents while the VM is paused (MTGS): the last scanout again, under the pause menu.
	if (!vsync.image && !has_presented_in_current_swapchain)
		return;
	present(true);
}

void GSRendererPGS::Transfer(const u8* mem, u32 size)
{
	size *= 16;
	iface.gif_transfer(3, mem, size);
	if (dump)
		dump->Transfer(3, mem, size);
}

void GSRendererPGS::ReadFIFO(u8 *mem, u32 size)
{
	iface.read_transfer_fifo(mem, size);
	if (dump)
		dump->ReadFIFO(size);
}

void GSRendererPGS::GetInternalResolution(int *width, int *height)
{
	*width = int(last_internal_width);
	*height = int(last_internal_height);
}

bool GSRendererPGS::UpdateWindow()
{
	iface.flush();

	std::optional<WindowInfo> window = Host::AcquireRenderWindow(true);
	if (window.has_value())
	{
		window_info = window.value();
		wsi.deinit_surface_and_swapchain();
		return wsi.init_surface_swapchain();
	}
	else
		return false;
}

void GSRendererPGS::ResizeWindow(int width, int height, float /*scale*/)
{
	resize = true;
	window_info.surface_width = width;
	window_info.surface_height = height;
	// TODO: No idea what to do about scale.
}

const WindowInfo &GSRendererPGS::GetWindowInfo() const
{
	return window_info;
}

void GSRendererPGS::SetVSyncMode(GSVSyncMode mode, bool /*allow_present_throttle*/)
{
	if (mode == GSVSyncMode::FIFO)
		wsi.set_present_mode(PresentMode::SyncToVBlank);
	else if (mode == GSVSyncMode::Mailbox)
		wsi.set_present_mode(PresentMode::UnlockedNoTearing);
	else
		wsi.set_present_mode(PresentMode::UnlockedMaybeTear);
	// Unknown what allow_present_throttle means.
}

VkSurfaceKHR GSRendererPGS::create_surface(VkInstance instance, VkPhysicalDevice gpu)
{
	if (window_info.type == WindowInfo::Type::Surfaceless)
	{
		std::optional<WindowInfo> window = Host::AcquireRenderWindow(true);
		if (window.has_value())
			window_info = window.value();
	}

	if (window_info.type == WindowInfo::Type::Surfaceless)
		return VK_NULL_HANDLE;

#ifdef ORBIS_VULKAN
	return CreateOrbisDisplaySurface(instance, gpu);
#endif

#if defined(X11_API)
	if (window_info.type == WindowInfo::Type::X11)
	{
		VkXlibSurfaceCreateInfoKHR info = { VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR };
		info.dpy = static_cast<Display *>(window_info.display_connection);
		info.window = reinterpret_cast<Window>(window_info.window_handle);
		VkSurfaceKHR surface;
		if (vkCreateXlibSurfaceKHR(instance, &info, nullptr, &surface) == VK_SUCCESS)
			return surface;
	}
#endif
#if defined(WAYLAND_API)
	if (window_info.type == WindowInfo::Type::Wayland)
	{
		VkWaylandSurfaceCreateInfoKHR info = { VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR };
		info.display = static_cast<wl_display *>(window_info.display_connection);
		info.surface = static_cast<wl_surface *>(window_info.window_handle);
		VkSurfaceKHR surface;
		if (vkCreateWaylandSurfaceKHR(instance, &info, nullptr, &surface) == VK_SUCCESS)
			return surface;
	}
#endif
#if defined(_WIN32)
	if (window_info.type == WindowInfo::Type::Win32)
	{
		VkWin32SurfaceCreateInfoKHR info = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
		info.hwnd = static_cast<HWND>(window_info.window_handle);
		VkSurfaceKHR surface;
		if (vkCreateWin32SurfaceKHR(instance, &info, nullptr, &surface) == VK_SUCCESS)
			return surface;
	}
#endif

	return VK_NULL_HANDLE;
}

void GSRendererPGS::destroy_surface(VkInstance instance, VkSurfaceKHR surface)
{
	WSIPlatform::destroy_surface(instance, surface);
}

std::vector<const char *> GSRendererPGS::get_instance_extensions()
{
	return {
		VK_KHR_SURFACE_EXTENSION_NAME,
#if defined(ORBIS_VULKAN)
		VK_KHR_DISPLAY_EXTENSION_NAME,
#endif
#if defined(X11_API)
		VK_KHR_XLIB_SURFACE_EXTENSION_NAME,
#endif
#if defined(WAYLAND_API)
		VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME,
#endif
#if defined(_WIN32)
		VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
#endif
	};
}

std::vector<const char *> GSRendererPGS::get_device_extensions()
{
	return { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
}

bool GSRendererPGS::alive(WSI &)
{
	return true;
}

uint32_t GSRendererPGS::get_surface_width()
{
	return window_info.surface_width;
}

uint32_t GSRendererPGS::get_surface_height()
{
	return window_info.surface_height;
}

void GSRendererPGS::poll_input()
{
	// Dummy, we don't care about input here.
}

void GSRendererPGS::poll_input_async(Granite::InputTrackerHandler *)
{
	// Dummy, we don't care about input here.
}

void GSRendererPGS::event_swapchain_destroyed()
{
	WSIPlatform::event_swapchain_destroyed();
	has_wsi_begin_frame = false;
	has_presented_in_current_swapchain = false;
}

void GSRendererPGS::QueueSnapshot(const std::string &path, u32 gsdump_frames)
{
	freezeData fd = {0, nullptr};
	Freeze(&fd, true);
	fd.data = new u8[fd.size];
	Freeze(&fd, false);

	if (GSConfig.GSDumpCompression == GSDumpCompressionMethod::Uncompressed)
	{
		dump = GSDumpBase::CreateUncompressedDump(path, VMManager::GetDiscSerial(),
		                                          VMManager::GetDiscCRC(), 0, 0,
		                                          nullptr, fd, reinterpret_cast<GSPrivRegSet *>(priv));
	}
	else if (GSConfig.GSDumpCompression == GSDumpCompressionMethod::LZMA)
	{
		dump = GSDumpBase::CreateXzDump(path, VMManager::GetDiscSerial(),
		                                VMManager::GetDiscCRC(), 0, 0,
		                                nullptr, fd, reinterpret_cast<GSPrivRegSet *>(priv));
	}
	else
	{
		dump = GSDumpBase::CreateZstDump(path, VMManager::GetDiscSerial(),
		                                 VMManager::GetDiscCRC(), 0, 0,
		                                 nullptr, fd, reinterpret_cast<GSPrivRegSet *>(priv));
	}

	dump_frames = gsdump_frames;
	delete[] fd.data;
}

const VkApplicationInfo *GSRendererPGS::get_application_info()
{
	static const VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr,
	                                       "pcsx2", 0, "Granite", 0, VK_API_VERSION_1_3 };
	return &app;
}
