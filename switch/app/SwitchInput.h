// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace SwitchInput
{
	inline constexpr unsigned NUM_PLAYERS = 8;
	inline constexpr unsigned NO_PAD = NUM_PLAYERS;

	struct PadRoutes
	{
		// Indexed by physical Npad, with the GameShare guest handled separately.
		std::array<unsigned, NUM_PLAYERS> local;
		unsigned guest = NO_PAD;
	};

	class PadPorts
	{
	public:
		// Called on the CPU thread after the core has applied multitaps and controller types.
		void SetConnected(unsigned mask)
		{
			for (unsigned pad = 0; pad < NUM_PLAYERS; ++pad)
			{
				if (!(mask & (1u << pad)))
					m_rumble[pad].store(0, std::memory_order_relaxed);
			}
			m_connected.store(mask, std::memory_order_release);
		}

		PadRoutes GetRoutes(unsigned guest_pad = NO_PAD) const
		{
			const unsigned mask = m_connected.load(std::memory_order_acquire);
			PadRoutes routes;
			routes.local.fill(NO_PAD);
			unsigned slot = 0;
			// PCSX2 orders pads as 1A, 2A, 1B-D, 2B-D. Only local, connected pads consume an Npad.
			for (unsigned pad = 0; pad < NUM_PLAYERS; ++pad)
			{
				if (!(mask & (1u << pad)))
					continue;
				if (pad == guest_pad)
					routes.guest = pad;
				else
					routes.local[slot++] = pad;
			}
			return routes;
		}

		void SetRumble(unsigned pad, std::uint32_t strength)
		{
			if (pad < NUM_PLAYERS && (m_connected.load(std::memory_order_relaxed) & (1u << pad)))
				m_rumble[pad].store(strength, std::memory_order_relaxed);
		}

		std::uint32_t GetRumble(unsigned pad) const
		{
			return pad < NUM_PLAYERS ? m_rumble[pad].load(std::memory_order_relaxed) : 0;
		}

	private:
		std::atomic<unsigned> m_connected{0};
		std::array<std::atomic<std::uint32_t>, NUM_PLAYERS> m_rumble{};
	};

	struct TurboHotkey
	{
		std::uint64_t binding = 0;
		std::uint64_t consumed = 0;

		// Keep the whole chord out of the game until its last button is released.
		bool Update(std::uint64_t held, std::uint64_t mask)
		{
			const bool changed = binding != mask;
			binding = mask;
			if (changed || !(held & consumed))
				consumed = 0;
			if (!mask || consumed || (held & mask) != mask)
				return false;

			consumed = mask;
			return !changed;
		}
	};
} // namespace SwitchInput
