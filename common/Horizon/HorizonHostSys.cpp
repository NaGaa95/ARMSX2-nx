// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// Copyright(c) 2026: PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0+

#include "common/Assertions.h"
#include "common/BitUtils.h"
#include "common/Console.h"
#include "common/Error.h"
#include "common/HostSys.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

#include <malloc.h>

#include "common/Horizon/Horizon.h"
#include "common/Horizon/HorizonFastmem.h"

#ifdef __SWITCH2__
#include "nx2_platform.h"
#endif

namespace
{
	constexpr size_t FASTMEM_AREA_SIZE = 0x100000000ULL;

	enum class AreaBackend
	{
		LibnxSvcMapMemory, // svcMapMemory into the stack-alias region (fallback / jit reservation)
		AliasEager,        // eager svcMapProcessMemory alias of an AliasCodeData segment
		FastmemArena,
	};

	struct HorizonCodeMapping
	{
		Jit jit;
		u8* rx;
		u8* rw;
		size_t size;
	};

	struct HorizonRamMapping
	{
		void* src;
		size_t size;
	};

	struct HorizonSharedMemory
	{
		size_t size;
		bool alias_code_data;
	};

	struct HorizonAreaState
	{
		AreaBackend backend;
		VirtmemReservation* reservation;
	};

	std::mutex s_code_mutex;
	std::map<u8*, HorizonCodeMapping> s_code_mappings;

	std::mutex s_shm_mutex;
	std::map<void*, HorizonSharedMemory> s_shm_handles;
	std::map<void*, HorizonRamMapping> s_ram_mappings;   // LibnxSvcMapMemory mappings
	std::map<void*, HorizonRamMapping> s_alias_mappings; // AliasEager mappings
	std::map<void*, size_t> s_segment_mappings;          // AliasEager maps handed the segment itself

	std::mutex s_area_mutex;
	std::map<u8*, HorizonAreaState> s_areas;

	const HorizonCodeMapping* FindCodeMapping(const void* ptr)
	{
		auto it = s_code_mappings.upper_bound(const_cast<u8*>(static_cast<const u8*>(ptr)));
		if (it == s_code_mappings.begin())
			return nullptr;

		--it;
		const HorizonCodeMapping& mapping = it->second;
		const u8* const address = static_cast<const u8*>(ptr);
		return (address >= mapping.rx && address < (mapping.rx + mapping.size)) ? &mapping : nullptr;
	}

	u32 HorizonProt(const PageProtectionMode& mode)
	{
		if (mode.CanWrite())
			return Perm_Rw;
		if (mode.CanRead())
			return Perm_R;
		return Perm_None;
	}

	// svcSetMemoryPermission changes nothing when the range's pages have more than one permission.
	Result SetMemoryPermission(uptr addr, size_t size, u32 permission)
	{
		Result rc = svcSetMemoryPermission(reinterpret_cast<void*>(addr), size, permission);
		if (R_SUCCEEDED(rc) || size <= __pagesize)
			return rc;

		for (const uptr end = addr + size; addr < end;)
		{
			MemoryInfo info;
			u32 page_info;
			if (R_FAILED(rc = svcQueryMemory(&info, &page_info, addr)))
				return rc;
			const uptr block_end = std::min<uptr>(info.addr + info.size, end);
			if (info.perm != permission &&
				R_FAILED(rc = svcSetMemoryPermission(reinterpret_cast<void*>(addr), block_end - addr, permission)))
			{
				return rc;
			}
			addr = block_end;
		}
		return 0;
	}

#ifndef __SWITCH2__
	// libnx's jitCreate, but with the memory and both views on 2 MiB, so that the code runs from large pages. jitClose
	// releases it.
	Result CreateLargePageJit(Jit* jit, size_t size)
	{
		if (!envIsSyscallHinted(0x4B) || !envIsSyscallHinted(0x4C)) // svcCreateCodeMemory, svcControlCodeMemory
			return jitCreate(jit, size);

		*jit = {};
		jit->type = JitType_CodeMemory;
		jit->size = size;
		jit->src_addr = memalign(HorizonFastmem::LARGE_PAGE_SIZE, size);
		if (!jit->src_addr)
			return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);

		const auto map = [jit, size](void** address, CodeMapOperation operation, u32 permission) {
			virtmemLock();
			*address = HorizonFastmem::FindLargePageAligned(virtmemFindCodeMemory, size, __pagesize);
			const Result rc = svcControlCodeMemory(jit->handle, operation, *address, size, permission);
			virtmemUnlock();
			return rc;
		};

		Result rc = svcCreateCodeMemory(&jit->handle, jit->src_addr, size);
		if (R_SUCCEEDED(rc))
		{
			rc = map(&jit->rw_addr, CodeMapOperation_MapOwner, Perm_Rw);
			if (R_SUCCEEDED(rc))
			{
				rc = map(&jit->rx_addr, CodeMapOperation_MapSlave, Perm_Rx);
				if (R_SUCCEEDED(rc))
					return rc;
				svcControlCodeMemory(jit->handle, CodeMapOperation_UnmapOwner, jit->rw_addr, size, 0);
			}
			svcCloseHandle(jit->handle);
		}
		free(jit->src_addr);
		return rc;
	}
#endif

	AreaBackend GetAreaBackend(u8* base)
	{
		std::lock_guard lock(s_area_mutex);
		const auto it = s_areas.find(base);
		return (it != s_areas.end()) ? it->second.backend : AreaBackend::LibnxSvcMapMemory;
	}
} // namespace

void HostSys::MemProtect(void* baseaddr, size_t size, const PageProtectionMode& mode)
{
	pxAssertMsg((size & (__pagesize - 1)) == 0, "Size is page aligned");
	if (mode.CanExecute())
	{
		Console.Error("HostSys::MemProtect: execute permission is unsupported on Horizon");
		return;
	}

	if (HorizonFastmem::IsArenaAddress(reinterpret_cast<uptr>(baseaddr), size))
	{
		if (!HorizonFastmem::ProtectArena(baseaddr, size, mode.CanWrite()))
		{
			static bool s_warned = false;
			if (!s_warned)
			{
				Console.Warning("HostSys::MemProtect: failed to update Horizon fastmem protection "
								"(further failures suppressed)");
				s_warned = true;
			}
		}
		return;
	}

	const bool canonical =
		HorizonFastmem::IsCanonicalAddress(reinterpret_cast<uptr>(baseaddr), size);
	if (canonical && !mode.CanWrite() && !HorizonFastmem::PrepareCanonicalProtection(baseaddr, size))
	{
		static bool s_warned = false;
		if (!s_warned)
		{
			Console.Warning("HostSys::MemProtect: failed to unmap Horizon fastmem aliases "
							"(further failures suppressed)");
			s_warned = true;
		}
		return;
	}

	const Result rc = SetMemoryPermission(reinterpret_cast<uptr>(baseaddr), size, HorizonProt(mode));
	if (R_FAILED(rc))
	{
		static bool warned = false;
		if (!warned)
		{
			Console.Warning("HostSys::MemProtect: svcSetMemoryPermission in (%p, 0x%zx) failed: 0x%08x; further failures suppressed",
				baseaddr, size, static_cast<u32>(rc));
			warned = true;
		}
	}
	else if (canonical && mode.CanWrite())
	{
		HorizonFastmem::RestoreCanonicalProtection(baseaddr, size);
	}
}

std::string HostSys::GetFileMappingName(const char* prefix)
{
	return prefix;
}

void* HostSys::CreateSharedMemory(const char* name, size_t size)
{
	(void)name;

	if (u8* const canonical = HorizonFastmem::CreateSegment(size))
	{
		std::lock_guard lock(s_shm_mutex);
		s_shm_handles.emplace(canonical, HorizonSharedMemory{size, true});
		return canonical;
	}

	static bool s_warned = false;
	if (!s_warned)
	{
		if (HorizonFastmem::IsSupported())
			Console.Warning("Horizon fastmem segment allocation failed.");
		else
			Console.Warning("Horizon fastmem unavailable: %s. Using plain shared memory.",
				HorizonFastmem::GetSupportReason());
		s_warned = true;
	}

	void* const backing = memalign(__pagesize, size);
	if (!backing)
		return nullptr;

	std::memset(backing, 0, size);
	std::lock_guard lock(s_shm_mutex);
	s_shm_handles.emplace(backing, HorizonSharedMemory{size, false});
	return backing;
}

void HostSys::DestroySharedMemory(void* ptr)
{
	std::unique_lock lock(s_shm_mutex);
	const auto it = s_shm_handles.find(ptr);
	if (it == s_shm_handles.end())
		return;

	const bool alias_code_data = it->second.alias_code_data;
	s_shm_handles.erase(it);
	lock.unlock();

	if (alias_code_data)
		HorizonFastmem::DestroySegment(static_cast<u8*>(ptr));
	else
		free(ptr);
}

bool HostSys::DiscardSharedMemory(void* ptr, size_t offset, size_t size)
{
	(void)ptr;
	(void)offset;
	(void)size;
	return false;
}

void HostSys::DiscardMemory(void* ptr, size_t size)
{
	// (no way to hand heap pages back to Horizon one by one)
	std::memset(ptr, 0, size);
}

size_t HostSys::GetRuntimePageSize()
{
	return 0x1000;
}

size_t HostSys::GetRuntimeCacheLineSize()
{
	return 64;
}

void* HostSys::JitGetWritablePointer(void* exec_ptr)
{
	std::lock_guard lock(s_code_mutex);
	if (const HorizonCodeMapping* mapping = FindCodeMapping(exec_ptr))
		return mapping->rw + (static_cast<u8*>(exec_ptr) - mapping->rx);

	return exec_ptr;
}

void HostSys::FlushInstructionCache(void* address, u32 size)
{
#ifdef __SWITCH2__
	// kaiHEN: a Jit's RW view is a staging copy, and code becomes executable once published to its RX view.
	if (size == 0 || nx2JitPublishRx(address, size))
		return;
	{
		// Code kaiHEN refused to publish would run as zeros or stale bytes: stop here, with a log line.
		std::lock_guard lock(s_code_mutex);
		if (FindCodeMapping(address))
			pxFailRel("kaiHEN refused to publish recompiled code");
	}
#endif
	char* const rx = static_cast<char*>(address);
	char* rw = rx;
	{
		std::lock_guard lock(s_code_mutex);
		if (const HorizonCodeMapping* mapping = FindCodeMapping(address))
			rw = reinterpret_cast<char*>(mapping->rw + (reinterpret_cast<u8*>(rx) - mapping->rx));
	}

	__builtin___clear_cache(rw, rw + size);
	if (rw != rx)
		__builtin___clear_cache(rx, rx + size);
}

SharedMemoryMappingArea::SharedMemoryMappingArea(u8* base_ptr, size_t size, size_t num_pages)
	: m_base_ptr(base_ptr)
	, m_size(size)
	, m_num_pages(num_pages)
{
}

SharedMemoryMappingArea::~SharedMemoryMappingArea()
{
	pxAssertRel(m_num_mappings == 0, "No mappings left");

	HorizonAreaState state{AreaBackend::LibnxSvcMapMemory, nullptr};
	bool found = false;
	{
		std::lock_guard lock(s_area_mutex);
		const auto it = s_areas.find(m_base_ptr);
		if (it != s_areas.end())
		{
			state = it->second;
			s_areas.erase(it);
			found = true;
		}
	}
	if (!found)
		return;

	if (state.backend == AreaBackend::FastmemArena)
	{
		if (!HorizonFastmem::DestroyArena(m_base_ptr, m_size))
			pxFailRel("Failed to release Horizon fastmem area");
		return;
	}

	virtmemLock();
	virtmemRemoveReservation(state.reservation);
	virtmemUnlock();
}

std::unique_ptr<SharedMemoryMappingArea> SharedMemoryMappingArea::Create(size_t size, bool jit, uptr fixed_base_hint)
{
	pxAssertRel(Common::IsAlignedPow2(size, __pagesize), "Size is page aligned");
	(void)fixed_base_hint;

	if (!jit && HorizonFastmem::IsSupported())
	{
		// (the vtlb's window plus its guard: eager aliases of every page would exhaust the kernel's resources)
		if (size >= FASTMEM_AREA_SIZE)
		{
			if (u8* const base = HorizonFastmem::CreateArena(size))
			{
				std::lock_guard lock(s_area_mutex);
				s_areas.emplace(base, HorizonAreaState{AreaBackend::FastmemArena, nullptr});
				return std::unique_ptr<SharedMemoryMappingArea>(
					new SharedMemoryMappingArea(base, size, size / __pagesize));
			}
		}
		else
		{
			virtmemLock();
			void* const base = virtmemFindAslr(size, 0);
			VirtmemReservation* const reservation =
				base ? virtmemAddReservation(base, size) : nullptr;
			virtmemUnlock();
			if (base && reservation)
			{
				std::lock_guard lock(s_area_mutex);
				s_areas.emplace(static_cast<u8*>(base), HorizonAreaState{AreaBackend::AliasEager, reservation});
				return std::unique_ptr<SharedMemoryMappingArea>(
					new SharedMemoryMappingArea(static_cast<u8*>(base), size, size / __pagesize));
			}
		}
	}

	virtmemLock();
	void* const base = virtmemFindStack(size, 0);
	VirtmemReservation* const reservation = base ? virtmemAddReservation(base, size) : nullptr;
	virtmemUnlock();
	if (!base || !reservation)
	{
		Console.Error("SharedMemoryMappingArea::Create: failed to reserve 0x%zx bytes", size);
		return nullptr;
	}

	{
		std::lock_guard lock(s_area_mutex);
		s_areas.emplace(static_cast<u8*>(base), HorizonAreaState{AreaBackend::LibnxSvcMapMemory, reservation});
	}
	return std::unique_ptr<SharedMemoryMappingArea>(new SharedMemoryMappingArea(static_cast<u8*>(base), size, size / __pagesize));
}

u8* SharedMemoryMappingArea::Map(void* file_handle, size_t file_offset, void* map_base, size_t map_size, const PageProtectionMode& mode)
{
	pxAssert(static_cast<u8*>(map_base) >= m_base_ptr && static_cast<u8*>(map_base) < (m_base_ptr + m_size));

	if (mode.CanExecute())
	{
		Jit jit;
#ifdef __SWITCH2__
		const Result create_result = jitCreate(&jit, map_size);
#else
		const Result create_result = CreateLargePageJit(&jit, map_size);
#endif
		if (R_FAILED(create_result))
		{
			Console.Error("SharedMemoryMappingArea::Map: %zu bytes of code memory failed: 0x%08x", map_size, create_result);
			return nullptr;
		}
#ifndef __SWITCH2__
		// (kaiHEN maps the RX view from the start; a transition would publish the whole region. Each block is
		// published when it is flushed instead.)
		const Result transition_result = jitTransitionToExecutable(&jit);
		if (R_FAILED(transition_result))
		{
			Console.Error("SharedMemoryMappingArea::Map: jitTransitionToExecutable() failed: 0x%08x", transition_result);
			jitClose(&jit);
			return nullptr;
		}
#endif

		u8* const rx = static_cast<u8*>(jitGetRxAddr(&jit));
		u8* const rw = static_cast<u8*>(jitGetRwAddr(&jit));
		{
			std::lock_guard lock(s_code_mutex);
			[[maybe_unused]] const auto it = s_code_mappings.emplace(rx, HorizonCodeMapping{jit, rx, rw, map_size}).first;
#ifdef __SWITCH2__
			// (a std::map node: the Jit stays at this address until Unmap)
			nx2JitRegister(&it->second.jit);
#endif
		}
		DevCon.WriteLn("SharedMemoryMappingArea::Map: %zu MiB of code, RX %p, RW %p", map_size >> 20, rx, rw);
		m_num_mappings++;
		return rx;
	}

	switch (GetAreaBackend(m_base_ptr))
	{
		case AreaBackend::FastmemArena:
		{
			u8* const result = HorizonFastmem::MapArena(
				file_handle, file_offset, static_cast<u8*>(map_base), map_size, mode.CanWrite());
			if (result)
				m_num_mappings++;
			return result;
		}

		case AreaBackend::AliasEager:
		{
			if (!file_handle)
			{
				Console.Error("SharedMemoryMappingArea::Map: anonymous mappings are unsupported on the Horizon alias path");
				return nullptr;
			}

			u8* const source = static_cast<u8*>(file_handle) + file_offset;
			// Main RAM is used through the segment itself: an svcMapProcessMemory alias can never be write-protected, and
			// recompiled code is guarded by write-protecting main RAM, which has to catch DMA writes too.
			if (HorizonProt(mode) == Perm_Rw && HorizonFastmem::IsCanonicalAddress(reinterpret_cast<uptr>(source), map_size))
			{
				std::lock_guard lock(s_shm_mutex);
				s_segment_mappings.emplace(source, map_size);
				m_num_mappings++;
				return source;
			}

			const Result map_result = svcMapProcessMemory(map_base, envGetOwnProcessHandle(),
				reinterpret_cast<u64>(source), map_size);
			if (R_FAILED(map_result))
			{
				Console.Error("SharedMemoryMappingArea::Map: svcMapProcessMemory(%p, %p, 0x%zx) failed: 0x%08x",
					map_base, source, map_size, map_result);
				return nullptr;
			}
			if (HorizonProt(mode) != Perm_Rw)
				svcSetMemoryPermission(map_base, map_size, HorizonProt(mode));

			{
				std::lock_guard lock(s_shm_mutex);
				s_alias_mappings.emplace(map_base, HorizonRamMapping{source, map_size});
			}
			m_num_mappings++;
			return static_cast<u8*>(map_base);
		}

		case AreaBackend::LibnxSvcMapMemory:
		default:
		{
			if (!file_handle)
			{
				Console.Error("SharedMemoryMappingArea::Map: anonymous non-executable mappings are unsupported on Horizon");
				return nullptr;
			}

			u8* const source = static_cast<u8*>(file_handle) + file_offset;
			const Result map_result = svcMapMemory(map_base, source, map_size);
			if (R_FAILED(map_result))
			{
				Console.Error("SharedMemoryMappingArea::Map: svcMapMemory(%p, %p, 0x%zx) failed: 0x%08x", map_base, source, map_size, map_result);
				return nullptr;
			}
			if (HorizonProt(mode) != Perm_Rw)
				svcSetMemoryPermission(map_base, map_size, HorizonProt(mode));

			{
				std::lock_guard lock(s_shm_mutex);
				s_ram_mappings.emplace(map_base, HorizonRamMapping{source, map_size});
			}
			m_num_mappings++;
			return static_cast<u8*>(map_base);
		}
	}
}

bool SharedMemoryMappingArea::Unmap(void* map_base, size_t map_size, bool is_file)
{
	(void)is_file;

	// Executable (Jit-backed) region?
	{
		std::unique_lock lock(s_code_mutex);
		const auto it = s_code_mappings.find(static_cast<u8*>(map_base));
		if (it != s_code_mappings.end())
		{
#ifdef __SWITCH2__
			nx2JitUnregister(&it->second.jit);
#endif
			Jit jit = it->second.jit;
			s_code_mappings.erase(it);
			lock.unlock();
			const Result result = jitClose(&jit);
			if (R_FAILED(result))
				Console.Error("SharedMemoryMappingArea::Unmap: jitClose(%p, 0x%zx) failed: 0x%08x", map_base, map_size, result);
			m_num_mappings--;
			return true;
		}
	}

	switch (GetAreaBackend(m_base_ptr))
	{
		case AreaBackend::FastmemArena:
		{
			if (!HorizonFastmem::UnmapArena(static_cast<u8*>(map_base), map_size))
				return false;
			m_num_mappings--;
			return true;
		}

		case AreaBackend::AliasEager:
		{
			std::unique_lock lock(s_shm_mutex);
			if (const auto segment = s_segment_mappings.find(map_base); segment != s_segment_mappings.end())
			{
				const size_t size = segment->second;
				s_segment_mappings.erase(segment);
				lock.unlock();
				svcSetMemoryPermission(map_base, size, Perm_Rw);
				m_num_mappings--;
				return true;
			}

			const auto it = s_alias_mappings.find(map_base);
			if (it == s_alias_mappings.end())
				return false;
			const HorizonRamMapping mapping = it->second;
			s_alias_mappings.erase(it);
			lock.unlock();

			svcSetMemoryPermission(map_base, mapping.size, Perm_Rw);
			virtmemLock();
			const Result result = svcUnmapProcessMemory(map_base, envGetOwnProcessHandle(),
				reinterpret_cast<u64>(mapping.src), mapping.size);
			virtmemUnlock();
			if (R_FAILED(result))
			{
				Console.Error("SharedMemoryMappingArea::Unmap: svcUnmapProcessMemory(%p, %p, 0x%zx) failed: 0x%08x",
					map_base, mapping.src, mapping.size, result);
			}
			m_num_mappings--;
			return true;
		}

		case AreaBackend::LibnxSvcMapMemory:
		default:
		{
			std::unique_lock lock(s_shm_mutex);
			const auto it = s_ram_mappings.find(map_base);
			if (it == s_ram_mappings.end())
				return false;
			const HorizonRamMapping mapping = it->second;
			s_ram_mappings.erase(it);
			lock.unlock();

			svcSetMemoryPermission(map_base, mapping.size, Perm_Rw);
			virtmemLock();
			const Result result = svcUnmapMemory(map_base, mapping.src, mapping.size);
			virtmemUnlock();
			if (R_FAILED(result))
			{
				Console.Error("SharedMemoryMappingArea::Unmap: svcUnmapMemory(%p, %p, 0x%zx) failed: 0x%08x",
					map_base, mapping.src, mapping.size, result);
			}
			m_num_mappings--;
			return true;
		}
	}
}

bool PageFaultHandler::Install(Error* error)
{
	(void)error;
	return HorizonFastmem::HasResumableFaultHandler();
}

bool PageFaultHandler::InstallSecondaryThread()
{
	return HorizonFastmem::HasResumableFaultHandler();
}
