#include "input_movie.h"
#include "host_path.h"
#include "host_pacing.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <utility>
#include <stdexcept>

namespace input_movie
{
	namespace
	{
		constexpr uint8_t magic[] = {'G','B','M','O','V','I','E'};
		constexpr uint8_t digital_version = 1, motion_version = 2, camera_version = 3;
		constexpr size_t header_size = 8 + 4 + 8 + 4 + 4 + 4 + 8 + 4 + 4;
		constexpr size_t checksum_size = 8;
		void append(std::vector<uint8_t>& bytes, uint64_t n, unsigned count)
		{
			for (unsigned i = 0; i < count; ++i) bytes.push_back(uint8_t(n >> (8 * i)));
		}
		uint64_t take(const std::vector<uint8_t>& bytes, size_t& pos, unsigned count)
		{
			if (pos > bytes.size() || count > bytes.size() - pos) throw std::runtime_error("Truncated input movie");
			uint64_t n = 0;
			for (unsigned i = 0; i < count; ++i) n |= uint64_t(bytes[pos++]) << (8 * i);
			return n;
		}
		bool valid_frame(const recording& movie, const frame& f, size_t index)
		{
			const uint64_t nominal = (index + 1) * host_frame_pacer::clocks_per_frame;
			if (f.dots < nominal - movie.phase || f.dots >= nominal - movie.phase + host_frame_pacer::clocks_per_frame)
				return false;
			if (f.motion.has_value() != movie.has_motion()) return false;
			if (movie.sgb) return f.changes.empty() || f.changes.size() == 4;
			return f.changes.size() <= max_changes &&
				std::all_of(f.changes.begin(), f.changes.end(), [](uint8_t v) { return v < 16; });
		}
		bool valid_header(const recording& movie)
		{
			return bool(movie.camera_image) == movie.has_camera() &&
				movie.schema && movie.rom.size && movie.phase < host_frame_pacer::clocks_per_frame &&
				!movie.initial.empty() && movie.initial.size() <= state_storage::max_payload_size &&
				!movie.frames.empty() && movie.frames.size() <= max_frames;
		}
	}

	bool save(const std::filesystem::path& path, const recording& movie, std::string& error)
	{
		try
		{
			if (!valid_header(movie)) throw std::runtime_error("Empty or invalid input movie");
			std::vector<uint8_t> bytes(std::begin(magic), std::end(magic));
			bytes.push_back(movie.has_camera() ? camera_version :
				movie.has_motion() ? motion_version : digital_version);
			append(bytes, movie.rom.size, 4);
			append(bytes, movie.rom.hash, 8);
			append(bytes, movie.schema, 4);
			append(bytes, movie.phase, 4);
			append(bytes, movie.model, 1);
			append(bytes, movie.compatibility, 1);
			append(bytes, movie.mapper, 1);
			append(bytes, movie.sgb, 1);
			append(bytes, movie.final_hash, 8);
			append(bytes, movie.initial.size(), 4);
			append(bytes, movie.frames.size(), 4);
			// Only Camera v3 has this fixed-size header extension.
			// Keep the initial guest payload and frame records unchanged.
			if (movie.camera_image)
				bytes.insert(bytes.end(), movie.camera_image->begin(), movie.camera_image->end());
			bytes.insert(bytes.end(), movie.initial.begin(), movie.initial.end());
			for (size_t i = 0; i < movie.frames.size(); ++i)
			{
				const auto& f = movie.frames[i];
				if (!valid_frame(movie, f, i) || bytes.size() + frame_wire_size(f) + checksum_size > max_file_size)
					throw std::runtime_error("Invalid input movie frame or size limit exceeded");
				append(bytes, f.dots, 8);
				append(bytes, f.changes.size(), 2);
				if (f.motion)
				{
					append(bytes, f.motion->x, 2);
					append(bytes, f.motion->y, 2);
				}
				bytes.insert(bytes.end(), f.changes.begin(), f.changes.end());
			}
			append(bytes, state_storage::hash(bytes.data(), bytes.size()), checksum_size);
			// Exclusive creation, including on Windows, prevents accidental
			// overwrites of ROMs, saves, other movies or filesystem aliases.
#ifdef _WIN32
			auto* file = _wfopen(path.c_str(), L"wbx");
#else
			auto* file = std::fopen(path.c_str(), "wbx");
#endif
			if (!file) throw std::runtime_error("Input movie needs a new, unused output filename");
			const bool written = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
			const bool closed = std::fclose(file) == 0;
			if (!written || !closed) throw std::runtime_error("Could not write complete input movie (incomplete file retained)");
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}

	bool load(const std::filesystem::path& path, recording& movie, std::string& error)
	{
		try
		{
			std::ifstream file(path, std::ios::binary | std::ios::ate);
			if (!file) throw std::runtime_error("Could not open input movie");
			const auto length = file.tellg();
			if (length < std::streamoff(header_size + checksum_size) || length > std::streamoff(max_file_size))
				throw std::runtime_error("Invalid input movie size");
			std::vector<uint8_t> bytes(static_cast<size_t>(length));
			file.seekg(0);
			if (!file.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())) ||
				!std::equal(std::begin(magic), std::end(magic), bytes.begin()) ||
				(bytes[sizeof(magic)] != digital_version && bytes[sizeof(magic)] != motion_version &&
				 bytes[sizeof(magic)] != camera_version))
				throw std::runtime_error("Unsupported or damaged input movie");
			size_t end = bytes.size() - checksum_size, pos = end;
			if (take(bytes, pos, checksum_size) != state_storage::hash(bytes.data(), end))
				throw std::runtime_error("Input movie checksum mismatch");
			bytes.resize(end);
			const bool motion = bytes[sizeof(magic)] == motion_version;
			const bool camera = bytes[sizeof(magic)] == camera_version;
			pos = sizeof(magic) + 1;
			recording next;
			next.rom.size = uint32_t(take(bytes, pos, 4));
			next.rom.hash = take(bytes, pos, 8);
			next.schema = uint32_t(take(bytes, pos, 4));
			next.phase = uint32_t(take(bytes, pos, 4));
			next.model = uint8_t(take(bytes, pos, 1));
			next.compatibility = uint8_t(take(bytes, pos, 1));
			next.mapper = uint8_t(take(bytes, pos, 1));
			if (motion != next.has_motion() || camera != next.has_camera())
				throw std::runtime_error("Invalid input movie peripheral format");
			const auto sgb = take(bytes, pos, 1);
			if (sgb > 1) throw std::runtime_error("Invalid input movie input format");
			next.sgb = sgb != 0;
			next.final_hash = take(bytes, pos, 8);
			const size_t initial_size = size_t(take(bytes, pos, 4));
			const size_t frame_count = size_t(take(bytes, pos, 4));
			// Validate the full fixed image, guest payload and minimum
			// event records before allocating or copying image data.
			const size_t image_size = camera ? camera_size : 0;
			if (image_size > end - pos) throw std::runtime_error("Truncated input movie Camera image");
			if (!initial_size || initial_size > state_storage::max_payload_size || initial_size > end - pos - image_size ||
				!frame_count || frame_count > max_frames || frame_count > (end - pos - image_size - initial_size) / (frame_header_size + (motion ? motion_size : 0)))
				throw std::runtime_error("Invalid input movie lengths");
			if (camera)
			{
				auto image = std::make_shared<gb_camera_image>();
				std::copy_n(bytes.begin() + pos, camera_size, image->begin());
				next.camera_image = std::move(image);
				pos += camera_size;
			}
			next.initial.assign(bytes.begin() + pos, bytes.begin() + pos + initial_size);
			pos += initial_size;
			next.frames.reserve(frame_count);
			for (size_t i = 0; i < frame_count; ++i)
			{
				frame f;
				f.dots = take(bytes, pos, 8);
				const size_t n = size_t(take(bytes, pos, 2));
				if (motion)
				{
					const auto x = uint16_t(take(bytes, pos, 2));
					const auto y = uint16_t(take(bytes, pos, 2));
					f.motion = mbc7_motion_sample{x, y};
				}
				if (n > max_changes || n > end - pos) throw std::runtime_error("Invalid input movie frame length");
				f.changes.assign(bytes.begin() + pos, bytes.begin() + pos + n);
				pos += n;
				if (!valid_frame(next, f, i)) throw std::runtime_error("Invalid input movie timestamp or event");
				next.frames.push_back(std::move(f));
			}
			if (pos != end || !valid_header(next)) throw std::runtime_error("Invalid input movie contents");
			movie = std::move(next);
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}
	bool inspect(const std::filesystem::path& path, inspection& report, std::string& error)
	{
		try
		{
			inspection next;
			if (!load(path, next.movie, error)) return false;
			const auto& movie = next.movie;
			next.version = movie.has_camera() ? camera_version :
				movie.has_motion() ? motion_version : digital_version;
			for (size_t i = 0; i < movie.frames.size(); ++i)
			{
				const auto& f = movie.frames[i];
				if (!f.changes.empty())
				{
					next.input_frames.push_back(i);
					if (!movie.sgb) next.digital_transitions += f.changes.size();
				}
				if (f.motion) ++next.motion_samples;
			}
			if (movie.camera_image)
				next.camera_hash = state_storage::hash(movie.camera_image->data(), movie.camera_image->size());
			report = std::move(next);
			error.clear();
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}

}
