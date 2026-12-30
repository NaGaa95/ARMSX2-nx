// SPDX-FileCopyrightText: 2026 yaps2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "arm64/DirectRam-arm64.h"
#include "arm64/iR5900-arm64.h"
#include "arm64/AsmHelpers.h"
#include "Memory.h"
#include "R5900.h"
#include "vtlb.h"

#include <algorithm>
#include <array>
#include <vector>

namespace a64 = vixl::aarch64;

using namespace vtlb_private;

namespace DirectRam
{
	static constexpr u32 NUM_PAGES = Ps2MemSize::MainRam / VTLB_PAGE_SIZE;
	// A game that keeps changing its mind about the RAM's pages stays without Ram accesses.
	static constexpr u32 MAX_RETURNS = 8;

	// What the generated code relies on: the first 32 MB of the address space are the RAM.
	static bool s_in_place = false;
	static bool s_mapping_changed = true;
	static u32 s_returns = 0;

	// (sorted)
	static std::vector<u32> s_lookup_pcs;
	static std::vector<u32> s_softmem_pcs;

	static std::array<const void*, static_cast<size_t>(Miss::Count)> s_miss_stubs{};

	static bool IsRamInPlace()
	{
		if (!CHECK_DIRECT_RAM || !vtlbdata.vmap)
			return false;
		const uptr ram = reinterpret_cast<uptr>(eeMem->Main);
		return std::all_of(vtlbdata.vmap, vtlbdata.vmap + NUM_PAGES, [ram](const VTLBVirtual& page) { return page.raw() == ram; });
	}

	static bool Contains(const std::vector<u32>& pcs, u32 guest_pc)
	{
		return std::binary_search(pcs.begin(), pcs.end(), guest_pc);
	}

	static bool Add(std::vector<u32>& pcs, u32 guest_pc)
	{
		const auto it = std::lower_bound(pcs.begin(), pcs.end(), guest_pc);
		if (it != pcs.end() && *it == guest_pc)
			return false;
		pcs.insert(it, guest_pc);
		return true;
	}

	Access GetAccess(u32 guest_pc)
	{
		if (CHECK_FASTMEM)
			return vtlb_IsFaultingPC(guest_pc) ? Access::Softmem : Access::Fastmem;
		if (!CHECK_DIRECT_RAM || Contains(s_softmem_pcs, guest_pc))
			return Access::Softmem;
		return (s_in_place && !Contains(s_lookup_pcs, guest_pc)) ? Access::Ram : Access::Lookup;
	}

	void Reset()
	{
		s_mapping_changed = false;
		s_in_place = IsRamInPlace();
		s_lookup_pcs.clear();
		s_softmem_pcs.clear();
	}

	void NoteMapping(u32 vaddr)
	{
		if (vaddr < Ps2MemSize::MainRam)
			s_mapping_changed = true;
	}

	bool IsStale()
	{
		if (!s_mapping_changed)
			return false;
		s_mapping_changed = false;
		if (IsRamInPlace() == s_in_place)
			return false;
		return s_in_place || s_returns++ < MAX_RETURNS;
	}

	// The instruction at guest_pc went to an address its code is not made for: its next code will be.
	static void Learn(u32 addr, u32 guest_pc)
	{
		// (what a handler that reports the access looks at)
		cpuRegs.pc = guest_pc;
		cpuRegs.code = memRead32(guest_pc);

		const bool handler = vtlbdata.vmap[addr >> VTLB_PAGE_BITS].isHandler(addr);
		// guest_pc is the instruction after the access, or the access itself in a delay slot.
		if (Add(handler ? s_softmem_pcs : s_lookup_pcs, guest_pc))
			Cpu->Clear(guest_pc - 4, 2);
	}

	template <typename T, typename Result>
	static u64 Read(u32 addr, u32 guest_pc)
	{
		Learn(addr, guest_pc);
		return static_cast<u64>(static_cast<Result>(vtlb_memRead<T>(addr)));
	}

	template <typename T>
	static void Write(u32 addr, u32 guest_pc, u64 value)
	{
		Learn(addr, guest_pc);
		vtlb_memWrite<T>(addr, static_cast<T>(value));
	}

	static r128 Read128(u32 addr, u32 guest_pc)
	{
		Learn(addr, guest_pc);
		return vtlb_memRead128(addr);
	}

	static void Write128(u32 addr, u32 guest_pc, r128 value)
	{
		Learn(addr, guest_pc);
		vtlb_memWrite128(addr, value);
	}

	static const void* EmitMissStub(const void* function, bool is_write, bool is_quad)
	{
		// The registers of the allocator, the pins and the link register; x8, x16 and x17 are scratch, x18 is the
		// system's, and a called function keeps the others.
		static constexpr std::array<int, 16> gprs = {0, 1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 30};
		static constexpr u32 QUADS = 128;
		static constexpr u32 RESULT = QUADS + 32 * 16;
		static constexpr u32 FRAME = RESULT + 16;

		const void* const stub = armGetCurrentCodePointer();
		const auto registers = [](bool store) {
			for (size_t i = 0; i < gprs.size(); i += 2)
			{
				const a64::MemOperand mem(a64::sp, static_cast<s64>(i * 8));
				if (store)
					armAsm->Stp(armXRegister(gprs[i]), armXRegister(gprs[i + 1]), mem);
				else
					armAsm->Ldp(armXRegister(gprs[i]), armXRegister(gprs[i + 1]), mem);
			}
			for (int i = 0; i < 32; i += 2)
			{
				const a64::MemOperand mem(a64::sp, static_cast<s64>(QUADS + i * 16));
				if (store)
					armAsm->Stp(a64::QRegister(i), a64::QRegister(i + 1), mem);
				else
					armAsm->Ldp(a64::QRegister(i), a64::QRegister(i + 1), mem);
			}
		};

		armAsm->Sub(a64::sp, a64::sp, FRAME);
		registers(true);

		armAsm->Mov(a64::w1, RWSCRATCH);
		armAsm->Mov(a64::w0, a64::w9);
		if (is_write && is_quad)
			armAsm->Mov(a64::q0.V16B(), RQSCRATCH.V16B());
		else if (is_write)
			armAsm->Mov(a64::x2, a64::x10);

		armFlushCycleDelta();
		armFlushEEPinsBeforeVtlbCall();
		armEmitCall(function);
		if (!is_write && is_quad)
			armAsm->Str(a64::q0, a64::MemOperand(a64::sp, QUADS + RQSCRATCH.GetCode() * 16));
		else if (!is_write)
			armAsm->Str(a64::x0, a64::MemOperand(a64::sp, RESULT));
		armReloadCycleDelta();

		registers(false);
		if (!is_write && !is_quad)
			armAsm->Ldr(RXSCRATCH, a64::MemOperand(a64::sp, RESULT));
		armAsm->Add(a64::sp, a64::sp, FRAME);
		armAsm->Ret();
		return stub;
	}

	void EmitMissStubs()
	{
		const auto emit = [](Miss miss, auto* function, bool is_write, bool is_quad = false) {
			s_miss_stubs[static_cast<size_t>(miss)] = EmitMissStub(reinterpret_cast<const void*>(function), is_write, is_quad);
		};
		emit(Miss::Read8, &Read<mem8_t, u8>, false);
		emit(Miss::Read8Signed, &Read<mem8_t, s8>, false);
		emit(Miss::Read16, &Read<mem16_t, u16>, false);
		emit(Miss::Read16Signed, &Read<mem16_t, s16>, false);
		emit(Miss::Read32, &Read<mem32_t, u32>, false);
		emit(Miss::Read32Signed, &Read<mem32_t, s32>, false);
		emit(Miss::Read64, &Read<mem64_t, u64>, false);
		emit(Miss::Read128, &Read128, false, true);
		emit(Miss::Write8, &Write<mem8_t>, true);
		emit(Miss::Write16, &Write<mem16_t>, true);
		emit(Miss::Write32, &Write<mem32_t>, true);
		emit(Miss::Write64, &Write<mem64_t>, true);
		emit(Miss::Write128, &Write128, true, true);
	}

	const void* GetMissStub(Miss miss)
	{
		return s_miss_stubs[static_cast<size_t>(miss)];
	}
} // namespace DirectRam
