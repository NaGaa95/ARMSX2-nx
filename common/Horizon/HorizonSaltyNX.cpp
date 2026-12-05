// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "common/Horizon/HorizonSaltyNX.h"

#ifndef __SWITCH2__
#include "common/Horizon/Horizon.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>

namespace
{
	constexpr u32 MAGIC = 0x465053;
	constexpr size_t PAGE_SIZE = 0x1000;
	// Current NX-FPS extends the 174-byte block with performance counters.
	constexpr u64 ALLOCATION_SIZE = 310;

	struct ResolutionCalls
	{
		u16 width, height, calls;
	} __attribute__((packed));

	struct FpsBlock
	{
		u32 magic;
		u8 fps;
		float average;
		bool active;
		u8 locked, mode, zero_sync, patch, api;
		u32 ticks[10];
		u8 buffers, set_buffers, active_buffers, set_active_buffers, display_sync;
		ResolutionCalls render[8], viewport[8];
		bool original_refresh, no_docked_60, suspend;
		u8 refresh;
		float read_speed;
		u8 locked_docked;
		u64 frame_number;
		s8 expected_buffers;
	} __attribute__((packed));
	static_assert(sizeof(FpsBlock) == 174);
	static_assert(offsetof(FpsBlock, ticks) == 15);
	static_assert(offsetof(FpsBlock, render) == 60);
	static_assert(offsetof(FpsBlock, frame_number) == 165);

	Thread s_publisher{};
	UEvent s_wake{};
	bool s_running = false;
	std::atomic<bool> s_stopping{false};
	std::atomic<u64> s_frame_count{0}, s_previous_tick{0};
	std::atomic<u32> s_resolution{0};
	std::atomic<u8> s_api{0};
	std::array<std::atomic<u32>, 10> s_frame_ticks{};
	SharedMemory s_shared{};
	u8* s_page = nullptr;
	volatile FpsBlock* s_block = nullptr;

	volatile FpsBlock* FindBlock()
	{
		if (!s_page)
			return nullptr;
		for (size_t offset = 0; offset + sizeof(FpsBlock) <= PAGE_SIZE; offset += 4)
		{
			u32 value;
			std::memcpy(&value, s_page + offset, sizeof(value));
			if (value == MAGIC)
				return reinterpret_cast<volatile FpsBlock*>(s_page + offset);
		}
		return nullptr;
	}

	// True when the process has no session left for SaltySD and sm must give its own up for the attach.
	bool MakeSessionRoom(bool early)
	{
		u64 raw = 0;
		if (R_FAILED(svcGetInfo(&raw, InfoType_ResourceLimit, INVALID_HANDLE, 0)))
			return false;
		const Handle limit = static_cast<Handle>(raw);
		s64 current = 0, maximum = 0;
		bool room = R_FAILED(svcGetResourceLimitCurrentValue(&current, limit, LimitableResource_Sessions)) ||
					R_FAILED(svcGetResourceLimitLimitValue(&maximum, limit, LimitableResource_Sessions)) ||
					current < maximum;
		if (!room && envIsSyscallHinted(0x7E))
			room = R_SUCCEEDED(svcSetResourceLimitLimitValue(limit, LimitableResource_Sessions, maximum + 4));
		svcCloseHandle(limit);
		return !room && early;
	}

	// SaltySD's shared page, and this process's NX-FPS block in it.
	void Attach(bool early = false)
	{
		if ((s_block = FindBlock()))
			return;
		const bool release_sm = MakeSessionRoom(early);
		if (release_sm)
			smExit();
		for (const char* name : {"SaltySD", "InjectServ"})
		{
			Handle handle = INVALID_HANDLE;
			if (R_FAILED(svcConnectToNamedPort(&handle, name)))
				continue;
			Service service{};
			service.session = handle;
			if (!s_page)
			{
				Handle memory = INVALID_HANDLE;
				const Result result = serviceDispatch(&service, 7, .in_send_pid = true,
					.out_handle_attrs = {SfOutHandleAttr_HipcCopy}, .out_handles = &memory);
				if (R_SUCCEEDED(result))
				{
					shmemLoadRemote(&s_shared, memory, PAGE_SIZE, Perm_Rw);
					if (R_SUCCEEDED(shmemMap(&s_shared)))
						s_page = static_cast<u8*>(shmemGetAddr(&s_shared));
					else
						shmemClose(&s_shared);
				}
			}
			s_block = FindBlock();
			if (s_page && !s_block)
			{
				u64 offset = 0;
				if (R_SUCCEEDED(serviceDispatchInOut(&service, 6, ALLOCATION_SIZE, offset, .in_send_pid = true)) &&
					offset <= PAGE_SIZE - ALLOCATION_SIZE && offset % 4 == 0)
				{
					std::memset(s_page + offset, 0, ALLOCATION_SIZE);
					s_block = reinterpret_cast<volatile FpsBlock*>(s_page + offset);
					s_block->magic = MAGIC;
				}
			}
			const u64 zero = 0;
			serviceDispatchIn(&service, 0, zero, .in_send_pid = true);
			svcCloseHandle(handle);
			if (s_block)
				break;
		}
		if (release_sm)
			smInitialize();
	}

	void Publish()
	{
		if (!s_block || s_block->magic != MAGIC)
			return;
		const u64 frequency = armGetSystemTickFreq();
		const u64 frames = s_frame_count.load(std::memory_order_acquire);
		const u64 last = s_previous_tick.load(std::memory_order_relaxed);
		const bool recent = last && armGetSystemTick() - last < frequency;
		u64 sum = 0;
		u32 count = 0;
		for (const std::atomic<u32>& sample : s_frame_ticks)
		{
			const u32 ticks = sample.load(std::memory_order_relaxed);
			if (ticks)
			{
				sum += ticks;
				count++;
			}
		}
		const float average = (recent && sum) ? static_cast<float>(static_cast<double>(frequency) * count / sum) : 0.0f;
		const u32 estimate = (average > 0.0f) ? static_cast<u32>(average + 0.5f) : 0;
		s_block->fps = static_cast<u8>(std::min(estimate, 255u));
		s_block->average = average;
		s_block->frame_number = frames;
		s_block->api = s_api.load(std::memory_order_relaxed);
		const u32 fallback = estimate ? static_cast<u32>(frequency / estimate) : static_cast<u32>(frequency);
		for (size_t i = 0; i < s_frame_ticks.size(); i++)
		{
			const u32 ticks = s_frame_ticks[i].load(std::memory_order_relaxed);
			s_block->ticks[i] = (recent && ticks) ? ticks : fallback;
		}
		for (u32 i = 1; i < 8; i++)
		{
			s_block->render[i].calls = 0;
			s_block->viewport[i].calls = 0;
		}
		if (const u32 size = s_resolution.load(std::memory_order_relaxed))
		{
			const u16 width = static_cast<u16>(size);
			const u16 height = static_cast<u16>(size >> 16);
			const u16 calls = static_cast<u16>(std::clamp(estimate, 1u, 65534u));
			s_block->render[0].width = width;
			s_block->render[0].height = height;
			s_block->render[0].calls = calls;
			s_block->viewport[0].width = width;
			s_block->viewport[0].height = height;
			s_block->viewport[0].calls = calls;
		}
		s_block->active = true;
	}

	void Run(void*)
	{
		Horizon::RunCallingThreadInBackground();
		u32 attempts = 0;
		while (!s_stopping.load(std::memory_order_acquire))
		{
			if ((!s_block || s_block->magic != MAGIC) && attempts++ % 20 == 0)
				Attach();
			Publish();
			waitSingle(waiterForUEvent(&s_wake), 50'000'000);
		}
		if (s_block && s_block->magic == MAGIC)
			s_block->active = false;
	}
} // namespace

void Horizon::SaltyNX::Start()
{
	if (s_running)
		return;
	s_frame_count.store(0, std::memory_order_relaxed);
	s_previous_tick.store(0, std::memory_order_relaxed);
	s_resolution.store(0, std::memory_order_relaxed);
	s_api.store(0, std::memory_order_relaxed);
	for (std::atomic<u32>& ticks : s_frame_ticks)
		ticks.store(0, std::memory_order_relaxed);
	Attach(true);
	s_stopping.store(false, std::memory_order_relaxed);
	ueventCreate(&s_wake, true);
	if (R_SUCCEEDED(threadCreate(&s_publisher, Run, nullptr, nullptr, 0x8000, 0x3B, -2)))
	{
		if (R_SUCCEEDED(threadStart(&s_publisher)))
			s_running = true;
		else
			threadClose(&s_publisher);
	}
	if (!s_running && s_page)
	{
		shmemClose(&s_shared);
		s_page = nullptr;
		s_block = nullptr;
	}
}

void Horizon::SaltyNX::Stop()
{
	if (!s_running)
		return;
	s_stopping.store(true, std::memory_order_release);
	ueventSignal(&s_wake);
	threadWaitForExit(&s_publisher);
	threadClose(&s_publisher);
	if (s_page)
		shmemClose(&s_shared);
	s_page = nullptr;
	s_block = nullptr;
	s_running = false;
}

void Horizon::SaltyNX::Frame(u32 width, u32 height, u8 api)
{
	const u64 now = armGetSystemTick();
	const u64 previous = s_previous_tick.exchange(now, std::memory_order_relaxed);
	const u64 index = s_frame_count.fetch_add(1, std::memory_order_acq_rel);
	if (previous && now > previous)
	{
		s_frame_ticks[index % s_frame_ticks.size()].store(
			static_cast<u32>(std::min<u64>(now - previous, UINT32_MAX)), std::memory_order_relaxed);
	}
	if (width && height)
		s_resolution.store(std::min(width, 65535u) | (std::min(height, 65535u) << 16), std::memory_order_relaxed);
	s_api.store(api, std::memory_order_relaxed);
}
#endif
