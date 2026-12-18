// SPDX-License-Identifier: MIT
// Adapted from NetherSX2-nx's source/switch/CheatManager.cpp (1ff13c3).
// Copyright (C) 2021 Andy Nguyen, fgsfds
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#pragma once

#include <algorithm>
#include <charconv>
#include <cctype>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace LegacyPnach
{
	inline std::string_view Trim(std::string_view text)
	{
		const auto first = text.find_first_not_of(" \t\r\n");
		return first == text.npos ? std::string_view{} : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
	}

	inline bool StartsWithNoCase(std::string_view text, std::string_view prefix)
	{
		return text.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), text.begin(),
			[](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
	}

	inline std::string_view NextLine(std::string_view& text)
	{
		const auto end = text.find_first_of("\r\n");
		const auto line = text.substr(0, end);
		text.remove_prefix(line.size());
		if (text.starts_with('\r'))
			text.remove_prefix(1);
		if (text.starts_with('\n'))
			text.remove_prefix(1);
		return Trim(line);
	}

	// A blank line or explanatory comment must not separate an extended condition
	// from its writes, or a multi-line operation from its operand words.
	struct Continuation
	{
		unsigned conditional = 0;
		unsigned operands = 0;
		bool pointer = false;

		bool Pending() const { return conditional || operands; }

		void Consume(std::string_view values)
		{
			if (conditional)
				--conditional;
			const auto field = [&values]() {
				const auto end = values.find(',');
				const auto value = Trim(values.substr(0, end));
				values = end == values.npos ? std::string_view{} : values.substr(end + 1);
				return value;
			};
			field(); // place
			field(); // CPU
			const auto address = field();
			if (field() != "extended" || address.empty())
				return;
			unsigned addr = 0;
			if (std::from_chars(address.data(), address.data() + address.size(), addr, 16).ec != std::errc{})
				return;
			if (operands)
			{
				--operands;
				if (pointer)
				{
					operands = (addr & 0xffff) / 2;
					pointer = false;
				}
				return;
			}
			const unsigned op = addr >> 28;
			if (op == 0xd || op == 0xe)
			{
				unsigned count = (addr >> 16) & 0xff;
				if (op == 0xd)
				{
					const auto data = field();
					unsigned word = 0;
					if (!data.empty())
						std::from_chars(data.data(), data.data() + data.size(), word, 16);
					count = word >> 24;
				}
				conditional = std::max(conditional, count ? count : 1u);
			}
			else if (op == 4 || op == 5 || op == 6 || (addr >> 16) == 0x3040 || (addr >> 16) == 0x3050)
			{
				operands = 1;
				pointer = op == 6;
			}
		}
	};

	// Convert the legacy prefix of a user cheat file in memory. The menu and the
	// runtime then use the same PCSX2 section names, including for mixed files.
	inline void Normalize(std::string& text, std::string_view filename, std::vector<std::string>* defaults = nullptr)
	{
		if (text.starts_with("\xef\xbb\xbf"))
			text.erase(0, 3);
		std::string_view rest(text);

		// Prefer active lines, then lines disabled by NetherSX2. Ordinary commented
		// lines are alternatives (often original values) unless the entire block is off.
		enum class Source { Commented, Managed, Active };
		Source source = Source::Commented;
		std::string output, block;
		std::string_view heading;
		std::unordered_set<std::string> names;
		Continuation continuation;
		unsigned unnamed = 0;
		const auto flush = [&]() {
			if (block.empty())
				return;

			// Scope settings by file so two revisions with a "Money" code don't share a switch.
			for (std::string_view prefix : {"cheats\\", "cheat\\", "patches\\", "patch\\"})
			{
				if (StartsWithNoCase(heading, prefix))
				{
					heading = Trim(heading.substr(prefix.size()));
					break;
				}
			}
			std::string label = heading.empty() ? "Unnamed code " + std::to_string(++unnamed) : std::string(heading);
			std::replace(label.begin(), label.end(), '\\', ' ');
			const std::string base = std::string(filename) + "\\" + label;
			std::string name = base;
			for (unsigned n = 2; !names.insert(name).second; ++n)
				name = base + " (" + std::to_string(n) + ")";
			if (defaults && source == Source::Active)
				defaults->push_back(name);
			output += "[" + name + "]\n";
			output += block;
			block.clear();
			source = Source::Commented;
			heading = {};
			continuation = {};
		};

		while (!rest.empty())
		{
			const auto before = rest;
			auto line = NextLine(rest);
			// Native sections own all the lines following them, including comments.
			if (line.starts_with('['))
			{
				rest = before;
				break;
			}
			if (line.empty())
			{
				if (!continuation.Pending())
					flush();
				continue;
			}

			const bool comment = line.starts_with("//") || line.starts_with('#') || line.starts_with(';');
			if (comment)
				line = Trim(line.substr(line.starts_with("//") ? 2 : 1));
			constexpr std::string_view marker = "[NetherSX2-nx disabled]";
			const bool disabled = comment && StartsWithNoCase(line, marker);
			if (disabled)
				line = Trim(line.substr(marker.size()));
			line = Trim(line.substr(0, line.find("//")));

			const auto equal = line.find('=');
			const auto key = Trim(line.substr(0, equal));
			if (equal != line.npos && key.size() == 5 && StartsWithNoCase(key, "patch"))
			{
				const Source kind = !comment ? Source::Active : disabled ? Source::Managed : Source::Commented;
				if (kind < source)
					continue;
				if (kind > source)
				{
					source = kind;
					block.clear();
					continuation = {};
				}
				const auto values = Trim(line.substr(equal + 1));
				continuation.Consume(values);
				block += "patch=";
				block += values;
				block += '\n';
			}
			else if (comment && !disabled && !line.empty() && !continuation.Pending())
			{
				if (line.size() >= 8 && std::all_of(line.begin(), line.end(),
						[](unsigned char ch) { return std::isxdigit(ch) || std::isspace(ch); }))
					continue;
				flush();
				if (heading.empty())
					heading = line;
			}
			else if (!comment)
			{
				output.append(line).push_back('\n');
			}
		}
		flush();
		if (!names.empty())
		{
			output.append(rest);
			text = std::move(output);
		}
	}
} // namespace LegacyPnach
