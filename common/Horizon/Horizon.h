// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// Copyright(c) 2026: PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#define u128 nx_u128
#define s128 nx_s128
// (libounce brings elf.h in, Elfheader.h has its own)
#define Elf32_Sym nx_Elf32_Sym
#define Elf32_Rel nx_Elf32_Rel
#include <switch.h>
#undef u128
#undef s128
#undef Elf32_Sym
#undef Elf32_Rel

namespace Horizon
{
	u64 GetProcessCoreMask();
	// The core kept for explicit assignment (input polling, the GS back thread): core 3 on the Switch, where the
	// system shares it, and the last core of the process on the Switch 2 (six cores, mask 0x3f).
	u64 GetSpareCoreMask();
	// The cores general threads run on: every core of the process but the spare one.
	u64 GetApplicationCoreMask();
	// Keeps the calling thread on the application cores, at its normal priority.
	void ReserveCore3ForCallingThread();
	// Moves the calling thread to the spare core, at this priority when one is given (0 highest, 63 lowest), else at
	// its normal one. The threads there each take their own priority: Horizon never preempts between equal ones.
	bool PinCallingThreadToCore3(s32 priority = -1);
	// A helper thread: every core including the spare one, below every emulation thread. Without a spare core (an
	// applet), as ReserveCore3ForCallingThread.
	void RunCallingThreadInBackground();

	// Lazily brings up the BSD socket
	bool EnsureNetworkInitialized();
	// Closes the sockets and SSL services (the Switch 2 core, before the launcher runs in this process).
	void ShutdownNetwork();

	// Init logging
	void BreadcrumbInit(const char* report_dir);
	void Breadcrumb(const char* message);
	void BreadcrumbShutdown();
	void ExitTrace(const char* message);

	void AuditHeapToExitTrace(const char* when);
} // namespace Horizon
