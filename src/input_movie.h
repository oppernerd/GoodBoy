#pragma once
#include "state_storage.h"
#include "mbc7.h"
#include "gb_camera.h"
#include <optional>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Host-only input archive. No guest clocks, RTC or mapper implementation.
namespace input_movie
{
	enum class mode { idle, recording, playing, finished, failed };
	struct status
	{
		mode state = mode::idle;
		size_t frames = 0, total = 0;
		bool playback = false;
		std::string error;
		std::optional<uint64_t> expected_hash, actual_hash; // host-only playback result
		bool active() const { return state != mode::idle; }
	};
	struct frame
	{
		uint64_t dots = 0; // relative to the captured instruction boundary
		std::vector<uint8_t> changes; // ordered A..Down transitions, or four SGB player masks
		std::optional<mbc7_motion_sample> motion; // v2, exact source encoding
	};
	inline constexpr size_t max_frames = 1000000, max_changes = 4096;
	inline constexpr size_t max_file_size = 64 * 1024 * 1024;
	inline constexpr size_t frame_header_size = 10, motion_size = 4;
	inline constexpr size_t camera_size = gb_camera_width * gb_camera_height;
	inline size_t frame_wire_size(const frame& f)
	{
		return frame_header_size + (f.motion ? motion_size : 0) + f.changes.size();
	}
	struct recording
	{
		state_storage::rom_identity rom{};
		uint32_t schema = 0, phase = 0;
		uint8_t model = 0, compatibility = 0, mapper = 0;
		bool sgb = false;
		bool has_motion() const { return mapper == 0x22; }
		bool has_camera() const { return mapper == 0xFC; }
		std::shared_ptr<const gb_camera_image> camera_image; // v3, fixed source for the entire movie
		uint64_t final_hash = 0;
		std::vector<uint8_t> initial;
		std::vector<frame> frames;
	};
	// One-shot command-line result, never serialized into a movie.
	enum class verification_code {
		verified, invalid_arguments, invalid_movie, rom_error, rom_mismatch, model_mismatch,
		incompatible_movie, invalid_initial_state, start_failed, playback_failed,
		digest_mismatch, interrupted, host_error
	};
	struct verification_result
	{
		verification_code code = verification_code::host_error;
		std::string error;
		std::optional<uint8_t> model, compatibility;
		size_t frames = 0, total = 0;
		std::optional<uint64_t> expected_hash, actual_hash;
		bool success() const { return code == verification_code::verified; }
	};
	inline verification_result describe_verification(const recording& movie)
	{
		verification_result result;
		result.model = movie.model;
		result.compatibility = movie.compatibility;
		result.total = movie.frames.size();
		result.expected_hash = movie.final_hash;
		return result;
	}
	// Read-only view of the existing archive. Successful inspection checks
	// the same structure/checksum as load(), NOT the guest payload schema,
	// ROM compatibility or the final guest hash (only playback can do so).
	struct inspection
	{
		recording movie;
		unsigned version = 0;
		size_t digital_transitions = 0, motion_samples = 0;
		std::vector<size_t> input_frames; // zero-based frames carrying digital/SGB records
		std::optional<uint64_t> camera_hash;
	};
	bool inspect(const std::filesystem::path& path, inspection& report, std::string& error);

	bool save(const std::filesystem::path& path, const recording& movie, std::string& error);
	bool load(const std::filesystem::path& path, recording& movie, std::string& error);
}
