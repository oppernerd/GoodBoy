#pragma once

#include <cstdint>
#include <string>

namespace options
{
	// Parse once on the main thread, before SDL and the worker start.
	// On failure the previous configuration is left untouched.
	bool parse(int argc, const char* const* argv, std::string& error);
	const char* get(const char* name);
	bool help_requested();
	bool movie_verification_requested(int argc, const char* const* argv);
	void print_help(bool request_console = true);

	struct endpoint
	{
		std::string address;
		uint16_t port = 0;
	};
	bool parse_endpoint(const char* value, endpoint& result, bool numeric_only = false);
}
