// SPDX-License-Identifier: GPL-3.0+
// c++ -std=c++20 tests/standalone/switch_input_tests.cpp -o switch_input_tests

#include "../../switch/app/SwitchInput.h"

#include <algorithm>
#include <cassert>
#include <initializer_list>

using namespace SwitchInput;

static void TestRoutes()
{
	PadPorts ports;
	// PS2 pad indices: 1A, 2A, 1B, 1C, 1D, 2B, 2C, 2D.
	const auto check = [&](unsigned mask, std::initializer_list<unsigned> expected, unsigned guest = NO_PAD) {
		ports.SetConnected(mask);
		const auto routes = ports.GetRoutes(guest);
		assert(routes.guest == guest);
		assert(std::equal(expected.begin(), expected.end(), routes.local.begin()));
		for (auto slot = expected.size(); slot < NUM_PLAYERS; ++slot)
			assert(routes.local[slot] == NO_PAD);
	};
	check(0x03, {0, 1});
	check(0x1f, {0, 1, 2, 3, 4});
	check(0xe3, {0, 1, 5, 6, 7});
	check(0xff, {0, 1, 2, 3, 4, 5, 6, 7});
	check(0xe3, {0, 5, 6, 7}, 1);
	check(0xe3, {1, 5, 6, 7}, 0);
	check(0xa1, {0, 5, 7});
	assert(ports.GetRoutes(1).guest == NO_PAD);
}

static void TestRumble()
{
	PadPorts ports;
	ports.SetConnected(0xe3);
	ports.SetRumble(5, 42);
	ports.SetRumble(6, 17);
	assert(ports.GetRumble(ports.GetRoutes().local[2]) == 42);
	ports.SetRumble(1, 23);
	assert(ports.GetRumble(ports.GetRoutes(1).guest) == 23);
	assert(ports.GetRumble(ports.GetRoutes(0).local[0]) == 23);

	// Disconnect 2B while rumbling, then reconnect after a late motor update.
	ports.SetConnected(0xc3);
	assert(ports.GetRumble(5) == 0);
	assert(ports.GetRumble(ports.GetRoutes().local[2]) == 17);
	ports.SetRumble(5, 99);
	ports.SetConnected(0xe3);
	assert(ports.GetRumble(5) == 0);
	ports.SetConnected(0x03);
	assert(ports.GetRumble(6) == 0);
	assert(ports.GetRumble(NO_PAD) == 0);
}

static void TestTurbo()
{
	constexpr unsigned L3 = 1, R3 = 2, ZL = 4, ZR = 8, A = 16;
	for (unsigned chord : {R3, L3 | R3, ZL | ZR | R3})
	{
		TurboHotkey hotkey;
		const auto poll = [&](unsigned held, bool toggle, unsigned game) {
			const bool pressed = hotkey.Update(held, chord);
			assert(pressed == toggle);
			assert((held & ~hotkey.consumed) == game);
		};
		const unsigned partial = chord & ~R3;
		poll(0, false, 0);
		poll(partial, false, partial);
		poll(chord, true, 0);
		poll(chord | A, false, A);
		poll(partial | A, false, A);
		if (partial)
			poll(chord, false, 0); // Rolling back onto the full chord should not toggle again.
		poll(0, false, 0);
		poll(chord, true, 0);
		poll(R3, false, 0);
		poll(0, false, 0);
		poll(partial, false, partial);
	}

	TurboHotkey hotkey;
	assert(!hotkey.Update(R3, 0) && !hotkey.consumed);
	assert(!hotkey.Update(R3, R3)); // Binding changed while held.
	assert(!hotkey.Update(R3, R3));
	assert(!hotkey.Update(0, R3));
	assert(hotkey.Update(R3, R3));
}

int main()
{
	TestRoutes();
	TestRumble();
	TestTurbo();
}
