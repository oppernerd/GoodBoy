#pragma once
#include <cstdio>
#include <string>

namespace host_console
{
#if defined(_WIN32) && defined(GOODBOY_GUI_SUBSYSTEM)
	// Called once, before argument parsing or starting the worker.
	void initialize();
	// Explicit help/tracing may need output even without a parent terminal.
	void request_output(bool output, bool errors);
	bool stdout_available();
	bool stderr_available();
	// Desktop errors are queued by the worker and displayed on the main thread.
	std::string take_errors();
	void show_error_dialog(const char* message);
	// Keep an explicitly requested console readable on early failure or help exit.
	void finish(bool failure, bool help);
	void error(const char* format, ...);
#else
	inline void initialize() {}
	inline void request_output(bool, bool) {}
	inline bool stdout_available() { return true; }
	inline bool stderr_available() { return true; }
	inline std::string take_errors() { return {}; }
	inline void show_error_dialog(const char* message) { std::fprintf(stderr, "%s\n", message); }
	inline void finish(bool, bool) {}
#endif
}

// Actual errors use stderr when available, otherwise a native desktop
// dialog. Only explicitly requested help/traces may allocate a console.
#if defined(_WIN32) && defined(GOODBOY_GUI_SUBSYSTEM)
#define errorprintf(...) (host_console::error(__VA_ARGS__))
#else
#define errorprintf(...) (std::fprintf(stderr, __VA_ARGS__))
#endif
