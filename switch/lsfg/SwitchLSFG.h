// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "switch/lsfg/SwitchLSFGScheduler.h"

#include <cstdint>

// LSFG frame generation and open MAKO post-processing on Nintendo Switch & Switch 2 cores:
// lsfg-vk behind lsfg_bridge on the Vulkan core (SwitchLSFGVulkan.h), lsfg-deko3d on the
// Deko3D / Drako3D core (deko3d/). Frame-generation shaders come from the user's Lossless.dll
// at runtime (never bundled); open MAKO Scaler and SMAA work independently of Lossless.dll.

// The DLL and the caches, on the SD card (newlib's default device). The DLL is looked for in the folder homebrew shares
// first, then in ARMSX2-nx's own.
inline constexpr const char* SWITCH_LSFG_SHARED_DLL_PATH = "/config/lsfg/Lossless.dll";
inline constexpr const char* SWITCH_LSFG_DLL_PATH = "/switch/armsx2-nx/lsfg/Lossless.dll";
#ifdef __SWITCH2__
inline constexpr const char* SWITCH_LSFG_VK_PIPELINE_CACHE = "/switch/armsx2-nx/cache/lsfg-vk-pipeline-cache.bin";
inline constexpr const char* SWITCH_LSFG_DEKO_CACHE_ROOT = "/switch/armsx2-nx/cache/drako3d/lsfg-1";
#else
// (one SD card serves both consoles, whose GPUs take other shaders and pipelines)
inline constexpr const char* SWITCH_LSFG_VK_PIPELINE_CACHE = "/switch/armsx2-nx/cache/lsfg-vk-pipeline-cache-switch.bin";
inline constexpr const char* SWITCH_LSFG_DEKO_CACHE_ROOT = "/switch/armsx2-nx/cache/deko3d/lsfg-1";
#endif

// The DLL in use: the shared one, or ARMSX2-nx's own when only that one is there.
const char* SwitchLSFG_DllPath();
// LSFG 4 is chosen and Lossless.dll is new enough to have it. Performance mode does nothing for it.
bool SwitchLSFG_RunsLsfg4();

// Reads the launcher's settings and checks for the DLL. The Vulkan core calls it before it creates its Vulkan instance.
void SwitchLSFG_Configure(bool deko3d);

// Re-reads runtime-changeable LSFG and MAKO post-processing settings (called when changed in the quick menu).
void SwitchLSFG_ReloadRuntimeSettings();

// The game's state at each present (GS thread): running with the quick menu closed, and in fast forward.
void SwitchLSFG_SetGameState(bool in_game, bool fast_forward);

// What the renderer reads at each present.
struct SwitchLSFGState
{
	bool enabled = false; // prepared and on for this session
	bool active = false; // enabled, in game and not in fast forward
	bool reset_session = false; // a new session started: drop the history and the source measurement
	uint32_t speed_control_state = 0; // changes with every fast-forward transition
	float flow_scale = 0.5f; // the optical-flow resolution: 0.25, 0.5 or 1
	bool performance = true;
	bool lsfg4 = false; // LSFG 4 if Lossless.dll has it, else LSFG 3.1
	bool high_refresh = false; // the 120 Hz Docked Mode option (Switch 2)
	SwitchLSFGMode mode = SwitchLSFGMode::Adaptive;
	uint32_t multiplier = 2; // 2..4 (Fixed multiplier or Adaptive max multiplier)
	uint32_t target_fps = 0; // 0 = auto display refresh, or 50/60/90/120
	bool fp16 = false; // request FP16 shaders where supported (falls back safely to FP32)
};
SwitchLSFGState SwitchLSFG_PollState();

// Open MAKO post-processing settings (completely independent of LSFG / Lossless.dll).
struct SwitchMakoPostConfig
{
	bool scaler_enabled = false;
	uint32_t scaler_sharpness = 50; // 0..100
	bool smaa_enabled = false;
};
SwitchMakoPostConfig SwitchLSFG_GetMakoPostConfig();

// The renderer's verdict: whether it can generate (setup, shaders), whether the game runs at the display's rate on its
// own (native-rate passthrough), and whether the Deko3D/Drako3D shaders are still being prepared.
void SwitchLSFG_SetStatus(bool available, bool high_rate, bool preparing = false);

// Tracks how many generated frames were actually presented during the most recent EndPresentFrame
// (used on Switch 1 so SaltyNX reports real + generated output FPS accurately).
void SwitchLSFG_SetLastGeneratedCount(uint32_t count);
uint32_t SwitchLSFG_TakeLastGeneratedCount();

bool SwitchLSFG_IsPrepared();
bool SwitchLSFG_IsInstalled();
bool SwitchLSFG_IsAvailable();
bool SwitchLSFG_IsPreparing();
bool SwitchLSFG_IsEnabled();
bool SwitchLSFG_IsHighRatePassthrough();
bool SwitchLSFG_WantsFp16();
SwitchLSFGMode SwitchLSFG_GetMode();
uint32_t SwitchLSFG_GetMultiplier();
uint32_t SwitchLSFG_GetTargetFps();
// Whether frame generation supports a game running at source_fps (covers PAL 25/50 FPS & NTSC 30/60 FPS).
bool SwitchLSFG_DoublesSourceRate(float source_fps);
// The quick menu's switch. False when it cannot be turned on (unavailable, or unsupported rate).
bool SwitchLSFG_RequestEnabled(bool enabled, float source_fps);
// A game started or ended: frame generation is off again.
void SwitchLSFG_ResetSession();
