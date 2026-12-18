// SPDX-License-Identifier: GPL-3.0+
// c++ -std=c++20 tests/standalone/switch_pnach_tests.cpp -o switch_pnach_tests

#include "../../switch/cheats/LegacyPnach.h"

#include <cassert>

namespace
{
	using Names = std::vector<std::string>;

	void Check(std::string text, std::string_view expected, const Names& enabled)
	{
		// Enumeration by the Quick Menu and loading on ELF change must agree.
		std::string menu = text;
		LegacyPnach::Normalize(menu, "ABC.pnach");
		Names defaults;
		LegacyPnach::Normalize(text, "ABC.pnach", &defaults);
		assert(text == expected);
		assert(menu == text);
		assert(defaults == enabled);
	}

	void TestLegacy()
	{
		Check("\xef\xbb\xbfgametitle=Game\r\n"
			  "//Money\r\n//patch=1,EE,20000000,extended,00000001\r\n\r\n"
			  "//Fusion count\r\npatch=1,EE,D0000000,extended,0000FFFE\r\n"
			  "patch=1,EE,20000004,extended,00000061\r\n"
			  "//patch=1,EE,20000004,extended,00000000",
			"gametitle=Game\n"
			"[ABC.pnach\\Money]\npatch=1,EE,20000000,extended,00000001\n"
			"[ABC.pnach\\Fusion count]\npatch=1,EE,D0000000,extended,0000FFFE\n"
			"patch=1,EE,20000004,extended,00000061\n",
			{"ABC.pnach\\Fusion count"});

		Check("# Cheats\\HP\r; [NetherSX2-nx disabled] patch=1,EE,00000000,word,1\r"
			  "//patch=1,EE,00000000,word,0\r"
			  "; HP\r  PATCH = 1,EE,00000004,word,2 // player 2\r"
			  "\r// 00000008 00000003\rpatch=1,EE,00000008,word,3",
			"[ABC.pnach\\HP]\npatch=1,EE,00000000,word,1\n"
			"[ABC.pnach\\HP (2)]\npatch=1,EE,00000004,word,2\n"
			"[ABC.pnach\\Unnamed code 1]\npatch=1,EE,00000008,word,3\n",
			{"ABC.pnach\\HP (2)", "ABC.pnach\\Unnamed code 1"});

		Check("//Ammo\n//patch=1,EE,00000000,word,0\npatch=1,EE,00000000,word,1\n",
			"[ABC.pnach\\Ammo]\npatch=1,EE,00000000,word,1\n", {"ABC.pnach\\Ammo"});
	}

	void TestNativeSections()
	{
		const std::string native = "[Crash Fix NA]\n//1\npatch=1,EE,00000000,word,1\n"
								   "//2\npatch=1,EE,00000004,word,2\n"
								   "[Stats\\HP]\ndescription=Unlimited HP\n//patch=1,EE,00000008,word,0\n"
								   "patch=1,EE,00000008,word,1\n";
		Check(native, native, {});
		Check("//Master Code\n//patch=1,EE,0000000C,word,3\n\n" + native,
			"[ABC.pnach\\Master Code]\npatch=1,EE,0000000C,word,3\n" + native, {});
	}

	void TestExtendedSequences()
	{
		Check("//Conditional\npatch=1,EE,E002FAFF,extended,00000000\n\n"
			  "//first\npatch=1,EE,20000004,extended,00000001\n"
			  "//second\npatch=1,EE,20000008,extended,00000002\n"
			  "//Fill\npatch=1,EE,4000000C,extended,00040001\n\n"
			  "//operand\npatch=1,EE,FFFFFFFF,extended,00000000\n",
			"[ABC.pnach\\Conditional]\npatch=1,EE,E002FAFF,extended,00000000\n"
			"patch=1,EE,20000004,extended,00000001\npatch=1,EE,20000008,extended,00000002\n"
			"[ABC.pnach\\Fill]\npatch=1,EE,4000000C,extended,00040001\npatch=1,EE,FFFFFFFF,extended,00000000\n",
			{"ABC.pnach\\Conditional", "ABC.pnach\\Fill"});

		Check("//Pointer\n//patch=1,EE,60000000,extended,00000001\n"
			  "//offsets\n//patch=1,EE,00000003,extended,00000004\n\n"
			  "//patch=1,EE,00000008,extended,0000000C\n"
			  "//Next\npatch=1,EE,20000000,extended,00000001\n",
			"[ABC.pnach\\Pointer]\npatch=1,EE,60000000,extended,00000001\n"
			"patch=1,EE,00000003,extended,00000004\npatch=1,EE,00000008,extended,0000000C\n"
			"[ABC.pnach\\Next]\npatch=1,EE,20000000,extended,00000001\n",
			{"ABC.pnach\\Next"});
	}
} // namespace

int main()
{
	TestLegacy();
	TestNativeSections();
	TestExtendedSequences();
}
