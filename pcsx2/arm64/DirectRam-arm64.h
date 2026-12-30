// SPDX-FileCopyrightText: 2026 yaps2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "Config.h"

// Memory accesses of the EE recompiler where fastmem cannot run (kaiHEN on the Switch 2: no page faults, no mirrors).
//   Ram      the address is checked to be in the first 32 MB, and used as it is
//   Lookup   through the vtlb's table: the scratchpad, the uncached mirrors, remapped pages
//   Softmem  hardware registers
// Every access starts as Ram; one that goes elsewhere is done by a call, and its block is compiled again.
namespace DirectRam
{
	enum class Access : u8
	{
		Softmem,
		Lookup,
		Ram,
		Fastmem,
	};

	enum class Miss : u8
	{
		Read8,
		Read8Signed,
		Read16,
		Read16Signed,
		Read32,
		Read32Signed,
		Read64,
		Read128,
		Write8,
		Write16,
		Write32,
		Write64,
		Write128,
		Count,
	};

	// How the access of the instruction at guest_pc is to be compiled.
	Access GetAccess(u32 guest_pc);

	// The code cache is about to be generated from nothing: looks at how the RAM is mapped now.
	void Reset();
	// The vtlb changed a page of the first 32 MB.
	void NoteMapping(u32 vaddr);
	// Whether code was generated for another mapping of the RAM than the present one, and has to go.
	bool IsStale();

	// Generates the routines that carry out an access that is not to the RAM (or, for Lookup, to a hardware register).
	//   In:  w9 the address, w8 the guest pc, x10 or q30 the value to write
	//   Out: x8 or q30 the value read. Every other register but x9, x10, x16, x17 and the flags is kept.
	void EmitMissStubs();
	const void* GetMissStub(Miss miss);
} // namespace DirectRam

#define CHECK_DIRECT_RAM \
	(EmuConfig.Cpu.Recompiler.EnableEE && EmuConfig.Cpu.Recompiler.EnableDirectRam && !EmuConfig.Cpu.Recompiler.EnableFastmem)
