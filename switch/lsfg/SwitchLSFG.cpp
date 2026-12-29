// SPDX-License-Identifier: GPL-3.0-or-later

#include "switch/lsfg/SwitchLSFG.h"
#include "3rdparty/lsfg-shared/public/lsfg/dll.hpp"

#include "common/Console.h"
#include "pcsx2/Host.h"

#include "common/Horizon/Horizon.h"
#ifdef __SWITCH2__
#include "nx2_platform.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>

namespace
{
	std::atomic_bool s_prepared{false};
	std::atomic_bool s_installed{false};
	std::atomic_bool s_available{false};
	std::atomic_bool s_preparing{false};
	std::atomic_bool s_deko3d{false};
	// -1: the session's default (off), 0/1: the quick menu's choice.
	std::atomic_int s_session_override{-1};
	std::atomic_bool s_high_rate_passthrough{false};
	std::atomic_bool s_reset_session{false};
	std::atomic_bool s_in_game{false};
	// Bit 0 is fast forward; the other bits count its transitions.
	std::atomic_uint32_t s_speed_control_state{0};
	std::atomic<float> s_flow_scale{0.5f};
	std::atomic_bool s_performance{true};
	std::atomic_bool s_lsfg4{false};
	std::atomic_bool s_high_refresh{false};
	std::atomic<uint8_t> s_mode{static_cast<uint8_t>(SwitchLSFGMode::Adaptive)};
	std::atomic_uint32_t s_multiplier{2};
	std::atomic_uint32_t s_target_fps{0};
	std::atomic_bool s_fp16{false};
	std::atomic_uint32_t s_last_generated_count{0};

	// Open MAKO post-processing (independent of Lossless.dll / FrameGeneration).
	std::atomic_bool s_mako_scaler{false};
	std::atomic_uint32_t s_mako_sharpness{50};
	std::atomic_bool s_mako_smaa{false};

	float FlowScale(float configured)
	{
		return configured >= 1.0f ? 1.0f : configured >= 0.5f ? 0.5f : 0.25f;
	}

	SwitchLSFGMode ParseMode(const std::string& mode_str)
	{
		if (mode_str == "fixed")
			return SwitchLSFGMode::Fixed;
		return SwitchLSFGMode::Adaptive;
	}

	const char* ModeName(SwitchLSFGMode mode)
	{
		return mode == SwitchLSFGMode::Fixed ? "fixed" : "adaptive";
	}

	bool FileReadable(const char* path)
	{
		std::FILE* file = std::fopen(path, "rb");
		if (!file)
			return false;
		std::fclose(file);
		return true;
	}

	bool Enabled()
	{
		return s_prepared.load(std::memory_order_acquire) && s_session_override.load(std::memory_order_acquire) == 1;
	}

	uint32_t CurrentMaxRefreshHz()
	{
#ifdef __SWITCH2__
		if (nx2DisplayRefreshRate() >= 120 || s_high_refresh.load(std::memory_order_acquire))
			return 120u;
#endif
		return 60u;
	}
} // namespace

const char* SwitchLSFG_DllPath()
{
	return !FileReadable(SWITCH_LSFG_SHARED_DLL_PATH) && FileReadable(SWITCH_LSFG_DLL_PATH) ? SWITCH_LSFG_DLL_PATH :
		SWITCH_LSFG_SHARED_DLL_PATH;
}

bool SwitchLSFG_RunsLsfg4()
{
	// (a DLL that still has half precision is older than LSFG 4)
	static const bool old_dll = lsfg::dll_has_half_precision(SwitchLSFG_DllPath());
	return s_lsfg4.load(std::memory_order_acquire) && !old_dll;
}

void SwitchLSFG_ReloadRuntimeSettings()
{
	// Open MAKO post-processing (always live, independent of Lossless.dll).
	s_mako_scaler.store(Host::GetBoolSettingValue("Switch", "MakoScaler", false), std::memory_order_release);
	s_mako_sharpness.store(
		static_cast<uint32_t>(std::clamp(Host::GetIntSettingValue("Switch", "MakoScalerSharpness", 50), 0, 100)),
		std::memory_order_release);
	s_mako_smaa.store(Host::GetBoolSettingValue("Switch", "MakoSMAA", false), std::memory_order_release);

#ifdef __SWITCH2__
	s_flow_scale.store(FlowScale(Host::GetFloatSettingValue("Switch", "FrameGenerationFlowScale", 0.5f)), std::memory_order_release);
#else
	s_flow_scale.store(FlowScale(Host::GetFloatSettingValue("Switch", "FrameGenerationFlowScale", 0.25f)), std::memory_order_release);
#endif
	s_performance.store(Host::GetBoolSettingValue("Switch", "FrameGenerationPerformance", true), std::memory_order_release);
	s_lsfg4.store(Host::GetStringSettingValue("Switch", "FrameGenerationModel", "3") == "4", std::memory_order_release);
	const SwitchLSFGMode mode = ParseMode(Host::GetStringSettingValue("Switch", "FrameGenerationMode", "adaptive"));
	s_mode.store(static_cast<uint8_t>(mode), std::memory_order_release);

	const int configured_mult = Host::GetIntSettingValue("Switch", "FrameGenerationMultiplier", 2);
	s_multiplier.store(static_cast<uint32_t>(std::clamp(configured_mult, 2, 4)), std::memory_order_release);

	const int configured_target = Host::GetIntSettingValue("Switch", "FrameGenerationTargetFps", 0);
#ifdef __SWITCH2__
	s_high_refresh.store(Host::GetBoolSettingValue("Switch", "FrameGeneration120Hz", false), std::memory_order_release);
	const uint32_t target_fps = (configured_target <= 0) ? 0u : static_cast<uint32_t>(std::clamp(configured_target, 40, 120));
#else
	s_high_refresh.store(false, std::memory_order_release);
	const uint32_t target_fps = (configured_target <= 0) ? 0u : static_cast<uint32_t>(std::clamp(configured_target, 40, 60));
#endif
	s_target_fps.store(target_fps, std::memory_order_release);
}

void SwitchLSFG_Configure(bool deko3d)
{
	SwitchLSFG_ReloadRuntimeSettings();

	const bool requested = Host::GetBoolSettingValue("Switch", "FrameGeneration", false);
#ifdef __SWITCH2__
	s_fp16.store(Host::GetBoolSettingValue("Switch", "FrameGenerationFp16", false), std::memory_order_release);
#else
	// Switch 1 (Maxwell SM 53): neither Deko3D (uam) nor Vulkan (mesa-nx NVK/NAK, requires SM >= 70) supports FP16.
	s_fp16.store(false, std::memory_order_release);
#endif

	const char* dll_path = SwitchLSFG_DllPath();
	const bool installed = FileReadable(dll_path);
	s_installed.store(installed, std::memory_order_release);
	s_deko3d.store(deko3d, std::memory_order_release);
	const bool prepared = requested && installed;
	s_prepared.store(prepared, std::memory_order_release);
	s_session_override.store(-1, std::memory_order_release);
	// The Vulkan core knows once its swapchain is attached; the Deko3D/Drako3D core once its shaders are prepared.
	s_available.store(deko3d && prepared, std::memory_order_release);
	s_preparing.store(false, std::memory_order_release);
	s_high_rate_passthrough.store(false, std::memory_order_release);
	s_reset_session.store(false, std::memory_order_release);
	s_speed_control_state.store(0, std::memory_order_release);
	if (requested && !installed)
		WARNING_LOG("LSFG: {} is missing, frame generation stays off", dll_path);
	else if (prepared)
		INFO_LOG("LSFG: prepared ({}, LSFG {} wanted, mode {}, {}x, target {}, flow {}, {}, fp16 {})",
			deko3d ? "DK3D" : "Vulkan", s_lsfg4.load() ? "4" : "3.1", ModeName(static_cast<SwitchLSFGMode>(s_mode.load())),
			s_multiplier.load(), s_target_fps.load(),
			s_flow_scale.load(), s_performance.load() ? "performance" : "quality",
			s_fp16.load() ? "requested" : "off");
}

void SwitchLSFG_SetGameState(bool in_game, bool fast_forward)
{
	s_in_game.store(in_game, std::memory_order_release);
	uint32_t state = s_speed_control_state.load(std::memory_order_relaxed);
	while (((state & 1) != 0) != fast_forward)
	{
		const uint32_t next = ((state + 2) & ~1u) | (fast_forward ? 1u : 0u);
		if (s_speed_control_state.compare_exchange_weak(state, next, std::memory_order_release, std::memory_order_relaxed))
			break;
	}
}

SwitchLSFGState SwitchLSFG_PollState()
{
	SwitchLSFGState state;
	state.enabled = Enabled();
	state.speed_control_state = s_speed_control_state.load(std::memory_order_acquire);
	state.active = state.enabled && s_in_game.load(std::memory_order_acquire) && !(state.speed_control_state & 1);
	state.reset_session = s_reset_session.exchange(false, std::memory_order_acq_rel);
	state.flow_scale = s_flow_scale.load(std::memory_order_acquire);
	state.performance = s_performance.load(std::memory_order_acquire);
	state.lsfg4 = s_lsfg4.load(std::memory_order_acquire);
	state.high_refresh = s_high_refresh.load(std::memory_order_acquire);
	state.mode = static_cast<SwitchLSFGMode>(s_mode.load(std::memory_order_acquire));
	state.multiplier = s_multiplier.load(std::memory_order_acquire);
	state.target_fps = s_target_fps.load(std::memory_order_acquire);
	state.fp16 = s_fp16.load(std::memory_order_acquire);
	return state;
}

SwitchMakoPostConfig SwitchLSFG_GetMakoPostConfig()
{
	SwitchMakoPostConfig cfg;
	cfg.scaler_enabled = s_mako_scaler.load(std::memory_order_acquire);
	cfg.scaler_sharpness = s_mako_sharpness.load(std::memory_order_acquire);
	cfg.smaa_enabled = s_mako_smaa.load(std::memory_order_acquire);
	return cfg;
}

void SwitchLSFG_SetStatus(bool available, bool high_rate, bool preparing)
{
	s_available.store(available && s_prepared.load(std::memory_order_acquire), std::memory_order_release);
	s_high_rate_passthrough.store(available && high_rate, std::memory_order_release);
	s_preparing.store(preparing, std::memory_order_release);
	// Frame generation that cannot run is off again, so the quick menu does not show it on.
	if (!available && s_session_override.load(std::memory_order_acquire) == 1)
		s_session_override.store(0, std::memory_order_release);
}

void SwitchLSFG_SetLastGeneratedCount(uint32_t count)
{
	s_last_generated_count.store(count, std::memory_order_release);
}

uint32_t SwitchLSFG_TakeLastGeneratedCount()
{
	return s_last_generated_count.exchange(0, std::memory_order_acq_rel);
}

bool SwitchLSFG_IsPrepared()
{
	return s_prepared.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsInstalled()
{
	return s_installed.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsAvailable()
{
	return s_available.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsPreparing()
{
	return s_preparing.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsEnabled()
{
	return Enabled();
}

bool SwitchLSFG_IsHighRatePassthrough()
{
	return Enabled() && s_high_rate_passthrough.load(std::memory_order_acquire);
}

bool SwitchLSFG_WantsFp16()
{
	return s_prepared.load(std::memory_order_acquire) && s_fp16.load(std::memory_order_acquire);
}

SwitchLSFGMode SwitchLSFG_GetMode()
{
	return static_cast<SwitchLSFGMode>(s_mode.load(std::memory_order_acquire));
}

uint32_t SwitchLSFG_GetMultiplier()
{
	return s_multiplier.load(std::memory_order_acquire);
}

uint32_t SwitchLSFG_GetTargetFps()
{
	return s_target_fps.load(std::memory_order_acquire);
}

bool SwitchLSFG_DoublesSourceRate(float source_fps)
{
	SwitchLSFGSchedulerConfig cfg;
	cfg.mode = SwitchLSFG_GetMode();
	cfg.multiplier = SwitchLSFG_GetMultiplier();
	cfg.targetFps = SwitchLSFG_GetTargetFps();
	cfg.displayRefreshHz = CurrentMaxRefreshHz();
	return SwitchLSFGScheduler::SupportsSourceRate(source_fps, cfg);
}

bool SwitchLSFG_RequestEnabled(bool enabled, float source_fps)
{
	if (enabled && (!s_available.load(std::memory_order_acquire) || !SwitchLSFG_DoublesSourceRate(source_fps)))
		return false;
	s_session_override.store(enabled ? 1 : 0, std::memory_order_release);
	s_reset_session.store(true, std::memory_order_release);
	return true;
}

void SwitchLSFG_ResetSession()
{
	s_session_override.store(-1, std::memory_order_release);
	s_reset_session.store(true, std::memory_order_release);
}
