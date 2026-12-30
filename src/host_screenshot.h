#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "camera_album.h"

// Host file writer, independent of SDL, the frame mailbox and guest state.
namespace host_screenshot
{
	struct result
	{
		std::string path, error;
	};

	// Scale native RGB888 (top-to-bottom) with nearest-neighbor sampling
	// and write a lossless PNG at the supplied physical LCD dimensions.
	// Use a new numbered filename beside rom_path; never overwrite a file.
	result save(const std::string& rom_path, const std::vector<uint8_t>& rgb,
		uint32_t width, uint32_t height);

	// Export a native 160-pixel-wide printer paper image (no LCD palette
	// or window scaling), beside its originating ROM.
	result save_print(const std::string& rom_path, const std::vector<uint8_t>& grayscale);

	// Export an immutable Camera photo (or all active photos as a contact
	// sheet). Same exclusive numbered PNG writer; no guest/palette access.
	result save_camera_photo(const camera_album::album& album, size_t index);
	result save_camera_sheet(const camera_album::album& album);
}
