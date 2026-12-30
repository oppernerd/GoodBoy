#pragma once

#include <bit>
#include "cart.h"

// Both Super Game Boy revisions transmit six header packets before
// entering the cartridge. Each packet has a fixed identifier, an
// eight-bit additive checksum and fourteen data bytes (zero-padded
// in the last packet). A set bit takes four fewer T-clocks to send
// than a clear bit. The final LY polling loop quantizes the handoff
// phase to a 32-T-clock window.
//
// Model the resulting divider phase directly, without executing boot
// firmware or scheduling SNES-side activity. The fixed packet bits
// and polling overhead are folded into the reference origin; retain
// GoodBoy's shared two-T-clock divider alignment.
inline uint16_t sgb_boot_divider(const cart_header_struct& header)
{
	static_assert(sizeof(cart_header_struct) == 0x50);
	const auto* bytes = reinterpret_cast<const unsigned char*>(&header);
	unsigned set_bits = 0;
	for (unsigned offset = 4; offset < sizeof(header); offset += 14)
	{
		unsigned checksum = 0;
		for (unsigned i = offset; i < offset + 14 && i < sizeof(header); ++i)
		{
			checksum += bytes[i];
			set_bits += std::popcount(unsigned(bytes[i]));
		}
		set_bits += std::popcount(checksum & 0xFFu);
	}
	return uint16_t(0xD842u + 4u * ((7u - (set_bits & 7u)) & 7u));
}
