#pragma once
#include "cpu_instructions.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <stdint.h>
#include <string_view>

// A copied, linear disassembly of mapped storage, not a prediction of
// the CPU bus during DMA, HALT overlap or an interrupt entry.
struct cpu_disassembly_line
{
	uint16_t address = 0;
	uint8_t length = 1, valid = 0;
	std::array<uint8_t, 3> bytes{};
	std::array<char, 32> mnemonic{};
	bool operator==(const cpu_disassembly_line&) const = default;
};

inline constexpr unsigned cpu_disassembly_lines = 18;

inline void cpu_disassembly_byte(char (&text)[3], uint8_t value, bool valid)
{
	constexpr char hex[] = "0123456789ABCDEF";
	text[0] = valid ? hex[value >> 4] : '?';
	text[1] = valid ? hex[value & 15] : '?';
	text[2] = '\0';
}

// Reader returns false for dynamic/unobservable device registers or
// undriven storage; they must never be sampled just to populate the UI.
template<typename Read>
cpu_disassembly_line cpu_disassemble(uint16_t address, Read read)
{
	cpu_disassembly_line line;
	line.address = address;
	const auto sample = [&](unsigned i) {
		uint8_t value = 0;
		if (read(uint16_t(address + i), value))
		{
			line.bytes[i] = value;
			line.valid |= uint8_t(1u << i);
		}
	};
	sample(0);
	if (!(line.valid & 1))
	{
		std::snprintf(line.mnemonic.data(), line.mnemonic.size(), "DB ??");
		return line;
	}

	const uint8_t opcode = line.bytes[0];
	const auto& instruction = instructions[opcode];
	// STOP has a second byte even though the executor handles it itself.
	// Calculate in a wide type and cap the result to the SM83's byte buffer.
	// Sample only the two possible operand slots, even if metadata is invalid.
	const unsigned length = opcode == 0x10 ? 2u : 1u + instruction.operand_length;
	line.length = uint8_t(std::min(length, unsigned(line.bytes.size())));
	if (line.length >= 2) sample(1);
	if (line.length >= 3) sample(2);

	if (opcode == 0xCB)
	{
		std::snprintf(line.mnemonic.data(), line.mnemonic.size(), "%s",
			line.valid & 2 ? cb_instructions[line.bytes[1]].disassembly : "CB ??");
		return line;
	}
	if (!instruction.execute)
	{
		std::snprintf(line.mnemonic.data(), line.mnemonic.size(), "DB $%02X ; illegal", unsigned(opcode));
		return line;
	}

	// Normalize the few execution-table labels that are ambiguous or
	// inaccurate as assembly; leave the executor and its tables untouched.
	std::string_view mnemonic = instruction.disassembly;
	switch (opcode)
	{
	case 0x03: mnemonic = "INC BC"; break;
	case 0x07: mnemonic = "RLCA"; break;
	case 0x08: mnemonic = "LD (nn),SP"; break;
	case 0x0F: mnemonic = "RRCA"; break;
	case 0x10: mnemonic = "STOP n"; break;
	case 0x17: mnemonic = "RLA"; break;
	case 0x1F: mnemonic = "RRA"; break;
	case 0xE9: mnemonic = "JP HL"; break;
	case 0xF8: mnemonic = "LD HL,SPd"; break;
	default: break;
	}

	if (line.length == 1)
	{
		std::snprintf(line.mnemonic.data(), line.mnemonic.size(), "%.*s", int(mnemonic.size()), mnemonic.data());
		return line;
	}

	char operand[12]{}, lo[3]{}, hi[3]{};
	cpu_disassembly_byte(lo, line.bytes[1], (line.valid & 2) != 0);
	cpu_disassembly_byte(hi, line.bytes[2], (line.valid & 4) != 0);
	const bool relative = opcode == 0x18 || opcode == 0x20 || opcode == 0x28 || opcode == 0x30 || opcode == 0x38;
	const bool signed_operand = opcode == 0xE8 || opcode == 0xF8;
	if (relative)
	{
		const int displacement = line.bytes[1] < 128 ? int(line.bytes[1]) : int(line.bytes[1]) - 256;
		if (line.valid & 2)
			std::snprintf(operand, sizeof(operand), "$%04X", unsigned(uint16_t(int(address) + 2 + displacement)));
		else std::snprintf(operand, sizeof(operand), "$????");
	}
	else if (signed_operand)
	{
		const int displacement = line.bytes[1] < 128 ? int(line.bytes[1]) : int(line.bytes[1]) - 256;
		if (line.valid & 2)
			std::snprintf(operand, sizeof(operand), "%c$%02X", displacement < 0 ? '-' : '+',
				unsigned(displacement < 0 ? -displacement : displacement));
		else std::snprintf(operand, sizeof(operand), "?");
	}
	else if (line.length == 3)
		std::snprintf(operand, sizeof(operand), "$%s%s", hi, lo);
	else if (opcode == 0xE0 || opcode == 0xF0)
		std::snprintf(operand, sizeof(operand), "$FF%s", lo);
	else
		std::snprintf(operand, sizeof(operand), "$%s", lo);

	const std::string_view token = signed_operand ? "d" : line.length == 3 ? "nn" : "n";
	const auto pos = mnemonic.find(token);
	if (pos == std::string_view::npos)
		std::snprintf(line.mnemonic.data(), line.mnemonic.size(), "%.*s %s", int(mnemonic.size()), mnemonic.data(), operand);
	else
	{
		const auto tail = mnemonic.substr(pos + token.size());
		std::snprintf(line.mnemonic.data(), line.mnemonic.size(), "%.*s%s%.*s",
			int(pos), mnemonic.data(), operand, int(tail.size()), tail.data());
	}
	return line;
}
