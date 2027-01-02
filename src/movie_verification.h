#pragma once
#include "frontend_session.h"
#include "host_path.h"
#include "options.h"
#include <cstdio>
#include <exception>
#include <string_view>

// CLI presentation only: the worker owns all guest state and uses the
// existing input-movie reader, restore, input dispatch and final digest.
namespace movie_verification
{
	using input_movie::verification_code;
	using input_movie::verification_result;

	inline verification_result from_arguments(int argc, const char* const* argv)
	{
		verification_result result;
		try
		{
			if (!options::parse(argc, argv, result.error) || !options::get("verify-movie"))
			{
				result.code = verification_code::invalid_arguments;
				if (result.error.empty()) result.error = "--verify-movie is required.";
				return result;
			}
			input_movie::recording movie;
			if (!input_movie::load(host_path_from_utf8(options::get("verify-movie")), movie, result.error))
			{
				result.code = verification_code::invalid_movie;
				return result;
			}
			result = input_movie::describe_verification(movie);
			if (movie.model > uint8_t(hardware_model::sgb1) ||
				movie.compatibility > uint8_t(compatibility_request::dmg))
			{
				result.code = verification_code::invalid_movie;
				result.error = "Invalid recorded hardware model or compatibility mode.";
				return result;
			}
			// Use the recorded physical revision, never per-ROM preferences
			// or current auto-selection. Request IDs include the leading auto.
			static_assert(unsigned(hardware_request::sgb1) == unsigned(hardware_model::sgb1) + 1);
			const auto model = hardware_request(movie.model + 1);
			const auto compat = compatibility_request(movie.compatibility);
			if (!valid_hardware_request(model, compat))
			{
				result.code = verification_code::invalid_movie;
				result.error = "Recorded compatibility mode requires CGB hardware.";
				return result;
			}
			hardware_request requested = hardware_request::automatic;
			compatibility_request requested_compat = compat;
			if (const auto* value = options::get("model")) parse_hardware_request(value, requested);
			if (const auto* value = options::get("compat")) parse_compatibility_request(value, requested_compat);
			if ((requested != hardware_request::automatic && requested != model) || requested_compat != compat)
			{
				result.code = verification_code::model_mismatch;
				result.error = "Requested hardware configuration differs from the recording.";
				return result;
			}
			prepared_cartridge cart;
			if (!cart_prepare(options::get("rom"), model, compat, cart, &result.error))
			{
				result.code = verification_code::rom_error;
				return result;
			}
			return frontend_session::verify_movie(std::move(cart), std::move(movie));
		}
		catch (const std::exception& error)
		{
			result.code = verification_code::host_error;
			result.error = error.what();
			return result;
		}
	}

	inline const char* code_name(verification_code code)
	{
		switch (code)
		{
			case verification_code::verified: return "verified";
			case verification_code::invalid_arguments: return "invalid_arguments";
			case verification_code::invalid_movie: return "invalid_movie";
			case verification_code::rom_error: return "rom_error";
			case verification_code::rom_mismatch: return "rom_mismatch";
			case verification_code::model_mismatch: return "model_mismatch";
			case verification_code::incompatible_movie: return "incompatible_movie";
			case verification_code::invalid_initial_state: return "invalid_initial_state";
			case verification_code::start_failed: return "start_failed";
			case verification_code::playback_failed: return "playback_failed";
			case verification_code::digest_mismatch: return "digest_mismatch";
			case verification_code::interrupted: return "interrupted";
			default: return "host_error";
		}
	}

	inline std::string quote(std::string_view value)
	{
		std::string out = "\"";
		constexpr char hex[] = "0123456789abcdef";
		for (size_t i = 0; i < value.size(); ++i)
		{
			const auto c = static_cast<unsigned char>(value[i]);
			if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
			else if (c < 0x20)
			{
				out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15];
			}
			else if (c < 0x80) out += char(c);
			else
			{
				// Keep valid UTF-8 paths, but never let a platform error
				// string containing invalid bytes produce malformed JSON.
				const size_t n = c >= 0xC2 && c <= 0xDF ? 2 :
					c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
				bool valid = n && n <= value.size() - i;
				for (size_t j = 1; valid && j < n; ++j)
				{
					const auto b = static_cast<unsigned char>(value[i + j]);
					valid = b >= 0x80 && b <= 0xBF;
					if (j == 1) valid = valid && !(c == 0xE0 && b < 0xA0) && !(c == 0xED && b >= 0xA0) &&
						!(c == 0xF0 && b < 0x90) && !(c == 0xF4 && b >= 0x90);
				}
				if (valid) { out.append(value.substr(i, n)); i += n - 1; }
				else out += "\\ufffd";
			}
		}
		out += '"';
		return out;
	}

	inline std::string digest(std::optional<uint64_t> hash)
	{
		if (!hash) return "null";
		char buffer[17];
		std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(*hash));
		return quote(buffer);
	}

	inline std::string json(const verification_result& result)
	{
		return "{\"format\":\"goodboy-movie-verification-v1\",\"status\":" + quote(code_name(result.code)) +
			",\"ok\":" + (result.success() ? "true" : "false") +
			",\"model\":" + (result.model && *result.model <= uint8_t(hardware_model::sgb1) ?
				quote(hardware_model_name(hardware_model(*result.model))) : "null") +
			",\"compatibility\":" + (result.compatibility && *result.compatibility <= uint8_t(compatibility_request::dmg) ?
				quote(compatibility_request_name(compatibility_request(*result.compatibility))) : "null") +
			",\"frames\":" + std::to_string(result.frames) +
			",\"total_frames\":" + std::to_string(result.total) +
			",\"expected_digest\":" + digest(result.expected_hash) +
			",\"actual_digest\":" + digest(result.actual_hash) +
			",\"error\":" + (result.error.empty() ? "null" : quote(result.error)) + "}\n";
	}

	// stdout contains exactly one JSON line in normal and Debug builds.
	inline int write_result(FILE* stream, const verification_result& result)
	{
		const auto line = json(result);
		const bool written = std::fwrite(line.data(), 1, line.size(), stream) == line.size() &&
			std::fflush(stream) == 0;
		return result.success() && written ? 0 : 1;
	}
}
