// SPDX-License-Identifier: GPL-3.0-or-later
// Private renderer for Caliza's shad-game guest. Uses the same GSInterface
// contract as GSRendererPGS, without a swapchain or a desktop frontend.
#include "protocol.h"
#include "gs_interface.hpp"
#include "context.hpp"
#include "device.hpp"
#include "command_buffer.hpp"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

namespace
{
using namespace ShadPGS;
using namespace Vulkan;
using namespace ParallelGS;
static_assert(sizeof(PrivRegisterState) == Registers);

int channel;
bool exchange_bytes(void* data, size_t bytes, bool writing)
{
	auto* ptr = static_cast<uint8_t*>(data);
	while (bytes)
	{
		const auto n = writing ? send(channel, ptr, bytes, 0) : recv(channel, ptr, bytes, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		ptr += n;
		bytes -= n;
	}
	return true;
}

struct Renderer
{
	Device& dev;
	GSInterface iface;
	ScanoutResult scan{};
	BufferHandle staging;
	uint64_t transfers = 0, passes = 0;
	unsigned frames = 0, images = 0, reused = 0;
	bool delivered = false;
	uint64_t pixel_bytes = 0;

	bool present(unsigned flags)
	{
		iface.flush();
		if (!exchange_bytes(&iface.get_priv_register_state(), Registers, false))
			return false;
		VSyncInfo info{};
		info.phase = flags & Field;
		info.force_progressive = info.anti_blur = true;
		info.adapt_to_internal_horizontal_resolution = info.raw_circuit_scanout = true;
		info.dst_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		info.dst_stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
		info.dst_access = VK_ACCESS_2_TRANSFER_READ_BIT;
		auto stats = iface.consume_flush_stats();
		passes += stats.num_render_passes;
		const bool duplicate = !(flags & Written) && !stats.num_render_passes &&
			!stats.num_copies && scan.image && iface.vsync_can_skip(info);
		if (!duplicate)
		{
			scan = iface.vsync(info);
			delivered = false;
		}
		++frames;
		Response result{};
		if (scan.image && (flags & ReadPixels))
		{
			result = {scan.image->get_width(), scan.image->get_height(), delivered ? 1u : 0u};
			if (scan.image->get_format() != VK_FORMAT_R8G8B8A8_UNORM ||
				!result.width || !result.height || result.width > MaxSide || result.height > MaxSide)
				return false;
		}
		if (!exchange_bytes(&result, sizeof(result), true))
			return false;
		if (!result.width)
			return true;
		// The guest retains its last image. Avoid a fence and a full frame
		// transfer only when this exact scanout has already been delivered.
		if (result.reuse)
		{
			++reused;
			return true;
		}
		const size_t bytes = result.width * result.height * 4;
		if (!staging || staging->get_create_info().size < bytes)
		{
			BufferCreateInfo buffer{};
			buffer.size = bytes;
			buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
			buffer.domain = BufferDomain::CachedHost;
			staging = dev.create_buffer(buffer);
			if (!staging)
				return false;
		}
		auto cmd = dev.request_command_buffer();
		VkBufferImageCopy copy{};
		copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		copy.imageExtent = {result.width, result.height, 1};
		cmd->copy_image_to_buffer(*staging, *scan.image, 1, &copy);
		cmd->buffer_barrier(*staging, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
		Fence fence;
		dev.submit(cmd, &fence);
		if (!fence)
			return false;
		fence->wait();
		auto* data = dev.map_host_buffer(*staging, MEMORY_ACCESS_READ_BIT);
		if (!data)
			return false;
		const bool sent = exchange_bytes(data, bytes, true);
		dev.unmap_host_buffer(*staging, MEMORY_ACCESS_READ_BIT);
		pixel_bytes += bytes;
		delivered = sent;
		++images;
		return sent;
	}

	bool run(unsigned limit)
	{
		GSOptions opts{};
		opts.super_sampling = SuperSampling::X1;
		if (!iface.init(&dev, opts))
			return false;
		std::fprintf(stderr, "[pgs] initialized gpu=%s\n", dev.get_gpu_properties().deviceName);
		std::vector<uint8_t> bytes;
		while (frames < limit)
		{
			Request req{};
			if (!exchange_bytes(&req, sizeof(req), false) || req.value > MaxWords)
				return false;
			switch (req.op)
			{
				case Op::Reset:
					iface.reset_context_state();
					scan = {};
					delivered = false;
					break;
				case Op::Transfer:
					bytes.resize(req.value * 16);
					if (!exchange_bytes(bytes.data(), bytes.size(), false))
						return false;
					iface.gif_transfer(3, bytes.data(), bytes.size());
					transfers += req.value;
					break;
				case Op::ReadFIFO:
					bytes.resize(req.value * 16);
					iface.read_transfer_fifo(bytes.data(), req.value);
					if (!exchange_bytes(bytes.data(), bytes.size(), true))
						return false;
					break;
				case Op::VSync:
					if (!present(req.value))
						return false;
					if (frames % 60 == 0 || frames == limit)
						std::fprintf(stderr, "[pgs] frames=%u images=%u qwords=%llu passes=%llu reused=%u bytes=%llu\n",
							frames, images, (unsigned long long)transfers, (unsigned long long)passes, reused, (unsigned long long)pixel_bytes);
					break;
				default:
					return false;
			}
		}
		dev.wait_idle();
		return true;
	}
};
}

int main(int argc, char** argv)
{
	if (argc != 3)
		return 2;
	const int listener = std::atoi(argv[1]);
	const int frames = std::atoi(argv[2]);
	uint8_t endpoint[18], token[16];
	if (frames < 1 || frames > 30000 || std::fread(endpoint, 1, sizeof(endpoint), stdin) != sizeof(endpoint))
		return 2;
	channel = accept(listener, nullptr, nullptr);
	close(listener);
	if (channel < 0 || !exchange_bytes(token, sizeof(token), false) || std::memcmp(token, endpoint + 2, 16))
		return 3;
	const int yes = 1;
	setsockopt(channel, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
	if (!Vulkan::Context::init_loader(nullptr))
		return 4;
	Vulkan::Context ctx;
	ctx.set_num_thread_indices(1);
	if (!ctx.init_instance_and_device(nullptr, 0, nullptr, 0,
			CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT | CONTEXT_CREATION_ENABLE_DESCRIPTOR_HEAP_BIT |
			CONTEXT_CREATION_ENABLE_DESCRIPTOR_BUFFER_BIT))
		return 5;
	Vulkan::Device device;
	device.set_context(ctx);
	device.init_frame_contexts(4);
	Renderer renderer{device};
	if (!renderer.run(frames))
		return 6;
	std::fprintf(stderr, "[pgs] complete\n");
	return 0;
}
