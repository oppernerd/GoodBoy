#include "host_console.h"
#include "options.h"
#include "hardware_model.h"
#include "host_lookup.h"

#include <cstdio>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace options
{
namespace
{
	enum class kind { text, address, decimal, bounded, model, compatibility, motion, flag };
	struct definition
	{
		const char* name;
		const char* value;
		kind type;
		unsigned min, max;
		const char* description;
	};
	constexpr definition definitions[] = {
		{"rom", "PATH", kind::text, 0, 0, "Open a ROM directly (alternatively supply a positional ROM path)."},
		{"verify-movie", "PATH", kind::text, 0, 0, "Verify an offline input movie against the supplied ROM; JSON result and exit status."},
		{"allow-invalid-header", nullptr, kind::flag, 0, 0, "Allow diagnostic ROMs with invalid headers; save files are still rejected."},
		{"model", "auto|dmg|dmg-0|dmg-a|dmg-b|dmg-c|cgb|cgb-0|cgb-a|cgb-b|cgb-c|cgb-d|cgb-e|sgb1|sgb2|mgb", kind::model, 0, 0, "Select physical revision (auto from ROM header; dmg = DMG-B; cgb = CGB-C; sgb = sgb2; sgb1 = original NTSC Super Game Boy; mgb = Game Boy Pocket)."},
		{"compat", "auto|force|dmg", kind::compatibility, 0, 0, "CGB compatibility override: force retains CGB boot A; dmg sets A=01 (default auto)."},
		{"motion", "auto|sensor|stick|off", kind::motion, 0, 0, "MBC7 tilt input (default auto: prefer accelerometer, otherwise stick)."},
		{"max-recovery-overspeed", "PERCENT", kind::decimal, 0, 0, "Override saved maximum recovery percentage above 100% (default 15)."},
		{"bgb-listen", "IP:PORT", kind::address, 0, 0, "Listen for a BGB-compatible link peer."},
		{"bgb-connect", "HOST:PORT", kind::address, 0, 0, "Connect to a BGB-compatible listener."},
		{"bgb-trace", "LEVEL", kind::bounded, 0, 3, "Link logging level (default 0)."},
		{"bgb-wire-offset-512", "0|1", kind::bounded, 0, 1, "Diagnostic wire-clock offset (default 0)."},
		{"bgb-lead-ms", "MS", kind::bounded, 0, 5000, "Catch-up lead allowance (default two frames)."},
		{"bgb-stall-lead-ms", "MS", kind::bounded, 0, 5000, "Stall lead threshold (default six frames)."},
		{"bgb-pace-wait-ms", "MS", kind::bounded, 0, 100, "Peer service slice (default 10; 0 disables peer pacing)."},
		{"bgb-stall-timeout-ms", "MS", kind::bounded, 1, 10000, "Peer gate no-progress watchdog (default 250)."},
		{"bgb-reply-timeout-ms", "MS", kind::bounded, 1, 10000, "Mandatory serial reply deadline (default 250)."},
		{"bgb-send-timeout-ms", "MS", kind::bounded, 1, 10000, "Transport send deadline (default 250)."},
		{"sdl-renderer", nullptr, kind::flag, 0, 0, "Use the compatibility SDL_Renderer backend for this launch."},
		{"help", nullptr, kind::flag, 0, 0, "Show this help and exit."}
	};

	std::unordered_map<std::string, std::string> values;

	bool digits(const std::string& value)
	{
		return !value.empty() && value.find_first_not_of("0123456789") == std::string::npos;
	}

	bool bounded(const std::string& value, unsigned min, unsigned max, unsigned& result)
	{
		if (!digits(value)) return false;
		unsigned n = 0;
		for (char c : value)
		{
			const unsigned digit = unsigned(c - '0');
			if (n > (std::numeric_limits<unsigned>::max() - digit) / 10) return false;
			n = n * 10 + digit;
			if (n > max) return false;
		}
		if (n < min) return false;
		result = n;
		return true;
	}
}

bool parse_endpoint(const char* value, endpoint& result, bool numeric_only)
{
	if (!value) return false;
	const std::string text(value);
	if (text.empty() || text.size() > 262) return false;
	const bool bracketed = text.front() == '[';
	const auto colon = bracketed ? text.find(']') : text.find(':');
	if (colon == std::string::npos || colon == 0) return false;
	if (bracketed && (colon + 1 >= text.size() || text[colon + 1] != ':')) return false;
	const auto address = bracketed ? text.substr(1, colon - 1) : text.substr(0, colon);
	unsigned port;
	if (!bounded(text.substr(colon + (bracketed ? 2 : 1)), 1, 65535, port)) return false;
	host_lookup::address numeric;
	const bool is_numeric = host_lookup::numeric(address, numeric);
	if (bracketed ? (!is_numeric || !numeric.ipv6) : (is_numeric ? numeric.ipv6 :
		(numeric_only || !host_lookup::valid_hostname(address)))) return false;
	result = {address, static_cast<uint16_t>(port)};
	return true;
}

bool parse(int argc, const char* const* argv, std::string& error)
{
	error.clear();
	std::unordered_map<std::string, std::string> next;
	bool positional_only = false;
	for (int i = 1; i < argc; ++i)
	{
		const std::string arg = argv[i];
		if (!positional_only && arg == "--")
		{
			positional_only = true;
			continue;
		}
		if (positional_only || arg.empty() || arg[0] != '-')
		{
			if (arg.empty()) { error = "Empty ROM path"; return false; }
			if (next.count("rom"))
			{
				error = "Specify only one ROM path (positional or -rom PATH)";
				return false;
			}
			next.emplace("rom", arg);
			continue;
		}
		const auto name = arg.substr(arg.size() > 1 && arg[1] == '-' ? 2 : 1);
		const definition* def = nullptr;
		for (const auto& candidate : definitions)
			if (name == candidate.name) { def = &candidate; break; }
		if (!def) { error = "Unknown option: " + arg; return false; }
		if (next.count(name))
		{
			error = name == "rom" ? "Specify only one ROM path (positional or -rom PATH)" : "Duplicate option: " + arg;
			return false;
		}
		if (def->type == kind::flag) { next.emplace(name, "1"); continue; }
		if (i + 1 >= argc || !argv[i+1] || !*argv[i+1])
		{
			error = "Missing value for " + arg; return false;
		}
		std::string value = argv[++i];
		if (def->type == kind::address)
		{
			endpoint ep;
			if (!parse_endpoint(value.c_str(), ep, name == "bgb-listen"))
			{ error = "Invalid network endpoint for " + arg; return false; }
		}
		else if (def->type == kind::model)
		{
			hardware_request request;
			if (!parse_hardware_request(value, request))
			{ error = "Invalid model for " + arg + " (expected auto, dmg, dmg-0/a/b/c, cgb, cgb-0/a/b/c/d/e, sgb1, sgb2, or mgb)"; return false; }
		}
		else if (def->type == kind::compatibility)
		{
			compatibility_request request;
			if (!parse_compatibility_request(value, request))
			{ error = "Invalid compatibility for " + arg + " (expected auto, force, or dmg)"; return false; }
		}
		else if (def->type == kind::motion)
		{
			if (value != "auto" && value != "sensor" && value != "stick" && value != "off")
			{ error = "Invalid motion mode for " + arg + " (expected auto, sensor, stick, or off)"; return false; }
		}
		else if (def->type == kind::decimal)
		{
			if (!digits(value)) { error = "Expected a nonnegative decimal integer for " + arg; return false; }
		}
		else if (def->type == kind::bounded)
		{
			unsigned n;
			if (!bounded(value, def->min, def->max, n))
			{
				error = "Invalid value for " + arg + " (expected " +
					std::to_string(def->min) + ".." + std::to_string(def->max) + ")";
				return false;
			}
			// Canonical decimal form also preserves the existing exact
			// string checks for trace level and the 512-second offset.
			value = std::to_string(n);
		}
		else if (value[0] == '-')
		{
			// A literal filename starting with '-' can use ./ or an absolute path.
			error = "Missing path for " + arg; return false;
		}
		next.emplace(name, std::move(value));
	}
	if (next.count("verify-movie"))
	{
		if (!next.count("rom")) { error = "--verify-movie requires a ROM path."; return false; }
		for (const auto& entry : next)
			if (entry.first != "verify-movie" && entry.first != "rom" && entry.first != "model" &&
				entry.first != "compat" && entry.first != "allow-invalid-header")
			{ error = "Option --" + entry.first + " cannot be used with --verify-movie."; return false; }
	}
	if (next.count("bgb-listen") && next.count("bgb-connect"))
	{
		error = "Specify only one of -bgb-listen and -bgb-connect";
		return false;
	}
	hardware_request model = hardware_request::automatic;
	compatibility_request compatibility = compatibility_request::automatic;
	if (next.count("model")) parse_hardware_request(next.at("model"), model);
	if (next.count("compat")) parse_compatibility_request(next.at("compat"), compatibility);
	if (!valid_hardware_request(model, compatibility))
	{
		error = "-compat force/dmg requires CGB hardware; cannot combine with an explicit DMG, MGB or SGB2 model";
		return false;
	}
	values.swap(next);
	return true;
}

const char* get(const char* name)
{
	const auto it = values.find(name);
	return it == values.end() ? nullptr : it->second.c_str();
}

bool movie_verification_requested(int argc, const char* const* argv)
{
	for (int i = 1; i < argc; ++i)
	{
		const std::string_view arg = argv[i];
		if (arg == "--") break;
		if (arg == "--verify-movie" || arg == "-verify-movie") return true;
	}
	return false;
}

bool help_requested() { return get("help") != nullptr; }

void print_help(bool request_console)
{
	if (request_console) host_console::request_output(true, false);
	if (!host_console::stdout_available()) return;
	std::puts("Usage: GoodBoy [options] [ROM]");
	for (const auto& def : definitions)
		std::printf("  -%-27s %-8s %s\n", def.name, def.value ? def.value : "", def.description);
	std::puts("Both single and double hyphen option names are accepted.");
	std::puts("Supply one ROM path, either as a positional argument or with -rom PATH.");
	std::puts("Use -- before a positional filename starting with a hyphen.");
}
}
