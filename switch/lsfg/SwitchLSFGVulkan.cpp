// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from PPSSPP-nx's Common/GPU/Vulkan/SwitchLSFG.cpp and unified onto SwitchLSFGScheduler.

#include "switch/lsfg/SwitchLSFGVulkan.h"
#include "switch/lsfg/SwitchLSFG.h"
#include "switch/lsfg/SwitchLSFGScheduler.h"
#include "switch/lsfg/lsfg_bridge.h"

#include "common/Console.h"

#include "common/Horizon/Horizon.h"
#ifdef __SWITCH2__
#include "nx2_platform.h"
#endif

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

namespace
{
	bool s_device_feature_enabled = false;
	bool s_device_fp16_enabled = false;
	VkInstance s_instance = VK_NULL_HANDLE;
	VkPhysicalDevice s_physical_device = VK_NULL_HANDLE;
	VkDevice s_device = VK_NULL_HANDLE;
	VkQueue s_queue = VK_NULL_HANDLE;
	uint32_t s_queue_family = VK_QUEUE_FAMILY_IGNORED;
	PFN_vkGetInstanceProcAddr s_get_instance_proc_addr = nullptr;

	VkSwapchainKHR s_swapchain = VK_NULL_HANDLE;
	VkExtent2D s_extent{};
	std::vector<VkImage> s_swapchain_images;
	bool s_swapchain_compatible = false;
	LsfgNxRuntime* s_runtime = nullptr;
	bool s_init_attempted = false;
	// Track runtime configuration so changing capacity/flow/perf/fp16 rebuilds cleanly.
	uint32_t s_runtime_capacity = 0;
	float s_runtime_flow_scale = 0.0f;
	bool s_runtime_performance = true;
	bool s_runtime_lsfg4 = false;
	bool s_runtime_fp16 = false;

	// Whether the last present went through the bridge: after passthrough its history is stale.
	bool s_generated_last = false;
	// Docked with the 120 Hz option: kept from the first 50/60 FPS measurement until frame generation stops.
	bool s_high_refresh_requested = false;

	SwitchLSFGScheduler s_scheduler;

	void DestroyRuntime()
	{
		if (!s_runtime)
			return;
		lsfg_nx_destroy(s_runtime);
		s_runtime = nullptr;
		s_runtime_capacity = 0;
	}

	void ResetSwapchain()
	{
		DestroyRuntime();
		s_swapchain = VK_NULL_HANDLE;
		s_extent = {};
		s_swapchain_images.clear();
		s_swapchain_compatible = false;
		s_init_attempted = false;
		s_generated_last = false;
		s_scheduler.Reset();
	}

	double MonotonicSec()
	{
		const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		return static_cast<double>(ns) * 1e-9;
	}

	uint32_t CurrentDisplayRefreshHz()
	{
#ifdef __SWITCH2__
		return static_cast<uint32_t>(std::max(60, nx2DisplayRefreshRate()));
#else
		return 60u;
#endif
	}

	bool TryCreateRuntime(VkQueue queue, const SwitchLSFGState& state, uint32_t capacity)
	{
		const bool allow_fp16 = state.fp16 && s_device_fp16_enabled;
		if (s_runtime &&
			(s_runtime_capacity != capacity || s_runtime_flow_scale != state.flow_scale ||
				s_runtime_performance != state.performance || s_runtime_lsfg4 != state.lsfg4 || s_runtime_fp16 != allow_fp16))
		{
			DestroyRuntime();
			s_init_attempted = false;
		}
		if (s_runtime)
			return true;
		if (s_init_attempted || !s_swapchain_compatible || queue != s_queue || !s_instance || !s_physical_device ||
			!s_device || !s_get_instance_proc_addr || s_swapchain_images.size() < 3)
			return false;

		s_init_attempted = true;
		const LsfgNxCreateInfo info{
			.instance = s_instance,
			.physical_device = s_physical_device,
			.device = s_device,
			.queue = s_queue,
			.queue_family_index = s_queue_family,
			.get_instance_proc_addr = s_get_instance_proc_addr,
			.swapchain = s_swapchain,
			.extent = s_extent,
			.swapchain_images = s_swapchain_images.data(),
			.swapchain_image_count = static_cast<uint32_t>(s_swapchain_images.size()),
			.shader_dll_path = SwitchLSFG_DllPath(),
			.pipeline_cache_path = SWITCH_LSFG_VK_PIPELINE_CACHE,
			.flow_scale = state.flow_scale,
			.performance_mode = state.performance,
			.max_generated_frames = capacity,
			.allow_fp16 = allow_fp16,
			.allow_lsfg4 = state.lsfg4,
		};
		s_runtime = lsfg_nx_create(&info);
		if (s_runtime)
		{
			s_runtime_capacity = capacity;
			s_runtime_flow_scale = state.flow_scale;
			s_runtime_performance = state.performance;
			s_runtime_lsfg4 = state.lsfg4;
			s_runtime_fp16 = allow_fp16;
			INFO_LOG("LSFG: lsfg-vk ready with LSFG {} at {}x{} (cap {}x, flow {}, {}, {})",
				lsfg_nx_uses_lsfg4(s_runtime) ? "4" : "3.1", s_extent.width, s_extent.height, capacity + 1u, state.flow_scale,
				state.performance ? "performance" : "quality", allow_fp16 ? "fp16" : "fp32");
		}
		else
		{
			ERROR_LOG("LSFG: lsfg-vk could not start (Lossless.dll, or the device)");
		}
		return s_runtime != nullptr;
	}
} // namespace

bool SwitchLSFG_WantsTimelineSemaphores()
{
	return SwitchLSFG_IsPrepared();
}

bool SwitchLSFG_PrepareDeviceFeatures(VkPhysicalDevice physical_device, bool timeline_extension,
	VkPhysicalDeviceTimelineSemaphoreFeatures& feature)
{
	s_device_feature_enabled = false;
	if (!SwitchLSFG_IsPrepared() || !timeline_extension)
		return false;

	VkPhysicalDeviceTimelineSemaphoreFeatures supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
	VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &supported};
	vkGetPhysicalDeviceFeatures2(physical_device, &features);
	if (!supported.timelineSemaphore)
		return false;

	feature = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
	feature.timelineSemaphore = VK_TRUE;
	s_device_feature_enabled = true;
	return true;
}

void SwitchLSFG_SetDevice(VkInstance instance, VkPhysicalDevice physical_device, VkDevice device, VkQueue queue,
	uint32_t queue_family, PFN_vkGetInstanceProcAddr get_instance_proc_addr, bool fp16_enabled)
{
	s_instance = instance;
	s_physical_device = physical_device;
	s_device = device;
	s_queue = queue;
	s_queue_family = queue_family;
	s_get_instance_proc_addr = get_instance_proc_addr;
	s_device_fp16_enabled = fp16_enabled;
}

void SwitchLSFG_ResetDevice()
{
	ResetSwapchain();
	SwitchLSFG_SetStatus(false, false);
	s_instance = VK_NULL_HANDLE;
	s_physical_device = VK_NULL_HANDLE;
	s_device = VK_NULL_HANDLE;
	s_queue = VK_NULL_HANDLE;
	s_queue_family = VK_QUEUE_FAMILY_IGNORED;
	s_get_instance_proc_addr = nullptr;
	s_device_feature_enabled = false;
	s_device_fp16_enabled = false;
	s_high_refresh_requested = false;
#ifdef __SWITCH2__
	// The launcher starts at the TV's own resolution.
	if (nx2DisplaySetFrameGeneration(false))
		nx2DisplayReapply();
#endif
}

bool SwitchLSFG_AdjustSwapchainCreateInfo(VkSwapchainCreateInfoKHR& create_info, const VkSurfaceCapabilitiesKHR& capabilities)
{
	if (!SwitchLSFG_IsPrepared() || !s_device_feature_enabled)
		return false;

	constexpr VkImageUsageFlags transfer_usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if ((capabilities.supportedUsageFlags & transfer_usage) != transfer_usage)
		return false;

	VkFormatProperties swapchain_properties{};
	VkFormatProperties rgba_properties{};
	vkGetPhysicalDeviceFormatProperties(s_physical_device, create_info.imageFormat, &swapchain_properties);
	vkGetPhysicalDeviceFormatProperties(s_physical_device, VK_FORMAT_R8G8B8A8_UNORM, &rgba_properties);
	constexpr VkFormatFeatureFlags copy_features = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
	if ((swapchain_properties.optimalTilingFeatures & copy_features) != copy_features ||
		(rgba_properties.optimalTilingFeatures & copy_features) != copy_features)
		return false;

	create_info.imageUsage |= transfer_usage;
	// (clamped: the Switch 2's VI surface has exactly 3 images, and asking for more fails vkCreateSwapchainKHR)
	uint32_t desired_images = create_info.minImageCount + 2;
	if (capabilities.maxImageCount)
		desired_images = std::min(desired_images, capabilities.maxImageCount);
	create_info.minImageCount = std::max(create_info.minImageCount, desired_images);
	create_info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
	return true;
}

void SwitchLSFG_AttachSwapchain(VkSwapchainKHR swapchain, VkExtent2D extent, const VkImage* images, uint32_t image_count,
	bool compatible)
{
	ResetSwapchain();
	s_swapchain = swapchain;
	s_extent = extent;
	s_swapchain_compatible = compatible && image_count >= 3;
	if (images && image_count)
		s_swapchain_images.assign(images, images + image_count);
	SwitchLSFG_SetStatus(s_swapchain_compatible, false);
}

void SwitchLSFG_DetachSwapchain(VkSwapchainKHR swapchain)
{
	if (swapchain && swapchain == s_swapchain)
		ResetSwapchain();
}

bool SwitchLSFG_Present(VkQueue queue, const VkPresentInfoKHR& present_info, bool new_picture, VkResult& result)
{
	const SwitchLSFGState state = SwitchLSFG_PollState();
	if (state.reset_session)
	{
		DestroyRuntime();
		s_init_attempted = false;
		s_scheduler.Reset();
	}

	const uint32_t display_hz = CurrentDisplayRefreshHz();
	SwitchLSFGSchedulerConfig sched_cfg;
	sched_cfg.mode = state.mode;
	sched_cfg.multiplier = state.multiplier;
	sched_cfg.targetFps = state.target_fps;
	sched_cfg.displayRefreshHz = display_hz;
	s_scheduler.Configure(sched_cfg);

	const bool generated_last = std::exchange(s_generated_last, false);
	if (!s_swapchain_compatible || present_info.swapchainCount != 1 || !present_info.pSwapchains ||
		present_info.pSwapchains[0] != s_swapchain)
		return false;

	const SwitchLSFGFramePlan plan = s_scheduler.Evaluate(
		MonotonicSec(), state.active, new_picture, state.speed_control_state, state.reset_session);

	// Docked with the 120 Hz option, a 50/60 FPS game moves the output to 120 Hz (1440p or 1080p) while frame generation
	// is on; the resize reaches the swapchain through Host::BeginPresentFrame.
	if (!state.enabled || !state.high_refresh)
		s_high_refresh_requested = false;
	else if (state.active && plan.smoothedSourceFps >= 44.0f)
		s_high_refresh_requested = true;
#ifdef __SWITCH2__
	if (nx2DisplaySetFrameGeneration(s_high_refresh_requested))
		nx2DisplayReapply();
#endif

	if (!state.active)
	{
		if (!state.enabled)
		{
			DestroyRuntime();
			s_init_attempted = false;
		}
		SwitchLSFG_SetStatus(true, false);
		return false;
	}

	SwitchLSFG_SetStatus(true, plan.highRatePassthrough);
	if (!plan.updateHistory)
		return false;

	const uint32_t capacity = SwitchLSFGScheduler::RequiredGeneratedCapacity(sched_cfg);
	const bool fresh_runtime = !s_runtime;
	if (!TryCreateRuntime(queue, state, capacity))
	{
		SwitchLSFG_SetStatus(false, false);
		return false;
	}
	if (!fresh_runtime && (!generated_last || plan.resetHistory))
		lsfg_nx_reset_history(s_runtime);

	uint32_t generated_presented = 0;
	if (lsfg_nx_present(s_runtime, queue, &present_info,
			plan.count > 0u ? plan.timestamps.data() : nullptr, plan.count, &generated_presented, &result))
	{
		if (result == VK_ERROR_INITIALIZATION_FAILED)
		{
			// The bridge failed inside the present: frame generation goes off, and the swapchain is rebuilt.
			ERROR_LOG("LSFG: frame generation failed, turned off");
			DestroyRuntime();
			SwitchLSFG_SetStatus(false, false);
			SwitchLSFG_SetLastGeneratedCount(0);
			result = VK_ERROR_OUT_OF_DATE_KHR;
			return true;
		}
		SwitchLSFG_SetLastGeneratedCount(generated_presented);
		s_generated_last = true;
		return true;
	}

	SwitchLSFG_SetLastGeneratedCount(0);
	SwitchLSFG_SetStatus(false, false);
	return false;
}
