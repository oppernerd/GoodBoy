#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Host file writer, independent of SDL, the frame mailbox and guest state.
namespace host_screenshot
{
	struct result
	{
		std::string path, error;
	};

	// Write native RGB888 (top-to-bottom) as a lossless PNG beside rom_path.
	// Use a new numbered filename, never truncate an existing path.
	result save(const std::string& rom_path, const std::vector<uint8_t>& rgb);
}
