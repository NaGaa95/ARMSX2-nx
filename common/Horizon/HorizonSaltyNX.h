// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

// SaltyNX's FPS overlay (NX-FPS, which Status Monitor reads): the frame rate and the internal resolution. The Switch
// only: the Switch 2 has no SaltyNX.
namespace Horizon::SaltyNX
{
#ifndef __SWITCH2__
	void Start();
	void Stop();
	// A presented frame: its internal resolution and graphics API (1 deko3d as NVN, 2 EGL, 3 Vulkan).
	void Frame(u32 width, u32 height, u8 api);
#else
	inline void Start() {}
	inline void Stop() {}
	inline void Frame(u32, u32, u8) {}
#endif
} // namespace Horizon::SaltyNX
